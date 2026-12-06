"""Compile the Sony serial-to-CDC path into the local SDM835 XNU."""

import argparse
import hashlib
import importlib.util
import json
import shutil
import subprocess
import sys
from pathlib import Path


D = Path(__file__).resolve().parent
LAB = D.parents[1]
sys.path.insert(0, str(LAB / 'm1-20261029'))
from lab_context import P, env, run
import os
env["LD_LIBRARY_PATH"]="/opt/xzpios/tools/kext-compat-noble/root/usr/lib/x86_64-linux-gnu:"+env["LD_LIBRARY_PATH"]
os.environ.update(env)


parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument('--mux-stackshots', action='store_true')
options = parser.parse_args()
pe = P / 'kernel/pexpert/arm/pe_serial.c'
original = pe.read_bytes()
usb_ring = P / 'kernel/pexpert/pexpert/arm/usb_console.h'
original_ring = usb_ring.read_bytes()
process_monitor = P / 'kernel/bsd/dev/sony_m2_readprobe.c'
replay = D / 'SonyUsbBootLogFormat.h'
replay_header = pe.with_name(replay.name)
retained_filter = D / 'SonyRetainedAksLog.h'
return_source = P / 'kernel/osfmk/arm64/sony_m1_return.c'
filter_header = return_source.with_name(retained_filter.name)
return_original = return_source.read_bytes() if retained_filter.is_file() else None
lab_aks_policy = D / 'SonyAksLabState.inc'
user_client = P / 'kernel/iokit/Kernel/IOUserClient.cpp'
user_client_original = user_client.read_bytes() if lab_aks_policy.is_file() else None
verify_setup = (D / 'verify-preseeded-setup.enabled').is_file()
setup_original = process_monitor.read_bytes() if verify_setup else None
installed_aks_headers = []
result = {'status': 'running', 'physical_usb_tested': False}


def sha(raw):
    return hashlib.sha256(raw).hexdigest()


def edit(source, anchor, value):
    assert source.count(anchor) == 1, anchor
    return source.replace(anchor, value)


def verified_setup_profile(source):
    source = edit(source, 'm2_prepare_initial_setup(mount_t data_mount, unsigned char *scratch, vfs_context_t context)',
                  'm2_prepare_initial_setup(mount_t data_mount, unsigned char *scratch, vfs_context_t context, bool preseeded)')
    start = source.index('    for (unsigned i', source.index('m2_prepare_initial_setup('))
    stop = source.index('\n\n    for (unsigned i', start)
    original_preflight = source[start:stop]
    source = source[:start] + '    if (!preseeded) {\n' + ''.join(
        '    ' + line if line.strip() else line for line in original_preflight.splitlines(keepends=True)
    ) + '\n    }' + source[stop:]
    start = source.index('        const int write_mode = FWRITE | O_CREAT | O_EXCL | O_NOFOLLOW;', start)
    stop = source.index('\n\n        error = vnode_open(preference->path, FREAD', start)
    original_write = source[start:stop]
    source = source[:start] + '        if (!preseeded) {\n' + ''.join(
        '    ' + line if line.strip() else line for line in original_write.splitlines(keepends=True)
    ) + '\n        }' + source[stop:]
    source = edit(source, '        close_error = vnode_close(file, FREAD, context);',
                  '        int close_error = vnode_close(file, FREAD, context);')
    source = edit(source, '  if (setup_profile != 1) return EINVAL;\n  error = m2_prepare_initial_setup(mp, buffer, ctx);',
                  '  if (setup_profile != 1 && setup_profile != 2) return EINVAL;\n'
                  '  error = m2_prepare_initial_setup(mp, buffer, ctx, setup_profile == 2);')
    return edit(source, '  printf("M2C_SETUP_PROFILE_END error=%d target=volatile-data\\n", error);',
                '  printf("M2C_SETUP_PROFILE_END error=%d target=volatile-data preseeded=%d\\n", error, setup_profile == 2);')


source = original.decode()
source = edit(source, 'static struct usb_console_buffer usb_console;\n', '''static struct usb_console_buffer usb_console;
static char sony_usb_run[33];
static bool sony_usb_tx_started;
static bool sony_usb_live_queued;

static void
sony_usb_console_select(void)
{
    const DeviceTreeNode *chosen;
    const char *run;
    unsigned length;
    if (SecureDTFindNodeWithStringProperty("name", "chosen", &chosen) != kSuccess ||
        SecureDTGetProperty(chosen, "sony-usb-cdc-run", (const void **)&run, &length) != kSuccess ||
        length != sizeof(sony_usb_run) || run[32] != '\\0')
        return;
    for (unsigned i = 0; i < 32; ++i) {
        if (!((run[i] >= '0' && run[i] <= '9') || (run[i] >= 'a' && run[i] <= 'f')))
            return;
    }
    memcpy(sony_usb_run, run, sizeof(sony_usb_run));
    usb_console_select(&usb_console, true);
    const char *prefix = "SONY_USB_CDC_EARLY run=";
    for (const char *p = prefix; *p; ++p)
        usb_console_putc(&usb_console, *p);
    for (const char *p = sony_usb_run; *p; ++p)
        usb_console_putc(&usb_console, *p);
    usb_console_putc(&usb_console, '\\n');
}
''')
source = edit(source, 'return usb_console_read_tx(&usb_console, bytes, count);', '''unsigned copied = usb_console_read_tx(&usb_console, bytes, count);
    if (copied) {
        __atomic_store_n(&sony_usb_tx_started, true, __ATOMIC_RELEASE);
        return copied;
    }

    /* Offer the live marker after the normal backlog has been drained.
     * The CDC client only calls this while pumping its active data endpoint.
     */
    static const char prefix[] = "SONY_USB_CDC_LIVE run=";
    const unsigned bytes_needed = sizeof(prefix) - 1 + sizeof(sony_usb_run);
    if (!bytes || count < bytes_needed || !usb_console.selected ||
        !__atomic_load_n(&usb_console.online, __ATOMIC_ACQUIRE) ||
        !__atomic_load_n(&sony_usb_tx_started, __ATOMIC_ACQUIRE) ||
        __atomic_exchange_n(&sony_usb_live_queued, true, __ATOMIC_ACQ_REL))
        return 0;
    memcpy(bytes, prefix, sizeof(prefix) - 1);
    memcpy((char *)bytes + sizeof(prefix) - 1, sony_usb_run, sizeof(sony_usb_run) - 1);
    ((char *)bytes)[bytes_needed - 1] = '\\n';
    return bytes_needed;''')
source = edit(source, '    uart_initted = true; serial_do_transmit = 1; return 1;',
              '    if (!uart_initted) sony_usb_console_select();\n'
              '    uart_initted = true;\n    serial_do_transmit = 1;\n    return 1;')
source = edit(source, '    (void)poll; xzpios_m1_log_putc(c);',
              '    (void)poll;\n    xzpios_m1_log_putc(c);\n    usb_console_putc(&usb_console, c);')
source = edit(source, '    while (*str) xzpios_m1_log_putc(*str++);',
              '    while (*str) uart_putc_options(*str++, true);')
if replay.is_file():
    source = edit(source, 'static struct usb_console_buffer usb_console;',
                  '#include "SonyUsbBootLogFormat.h"\nstatic struct usb_console_buffer usb_console;')
    source = edit(source, 'static void\nsony_usb_console_select(void)', '''static void
sony_usb_console_literal(const char *message)
{
    while (*message) usb_console_putc(&usb_console, *message++);
}

static void
sony_usb_console_hex32(unsigned value)
{
    static const char digits[] = "0123456789abcdef";
    for (int shift = 28; shift >= 0; shift -= 4)
        usb_console_putc(&usb_console, digits[(value >> shift) & 15]);
}

static void
sony_usb_console_select(void)''')
    source = edit(source, '    usb_console_select(&usb_console, true);', '''    usb_console_select(&usb_console, true);
    const SonyUsbBootLogPacket *log = NULL;
    unsigned log_size = 0;
    if (SecureDTGetProperty(chosen, SONY_USB_BOOT_LOG_PROPERTY, (const void **)&log, &log_size) == kSuccess &&
        SonyUsbBootLogValid(log, log_size)) {
        sony_usb_console_literal("SONY_USB_UEFI_BEGIN run=");
        sony_usb_console_literal(sony_usb_run);
        sony_usb_console_literal(" bytes=");
        sony_usb_console_hex32(log->used);
        sony_usb_console_literal(" dropped=");
        sony_usb_console_hex32(log->dropped);
        sony_usb_console_literal(" fnv=");
        sony_usb_console_hex32(log->checksum);
        usb_console_putc(&usb_console, '\\n');
        for (unsigned i = 0; i < log->used; ++i) usb_console_putc(&usb_console, log->bytes[i]);
        sony_usb_console_literal("\\nSONY_USB_UEFI_END\\n");
    }''')

monitor_original = None
if options.mux_stackshots:
    assert replay.is_file(), 'USBMux diagnosis requires the retained USB console baseline'
    monitor_original = process_monitor.read_bytes()
    monitor = edit(monitor_original.decode(), 'pid_t commcenter,keybag;', 'pid_t commcenter,keybag,lockdown,fairplay;')
    monitor = edit(monitor, ' if(!strcmp(name,"keybagd"))sample->keybag=pid;',
                   ''' if(!strcmp(name,"keybagd"))sample->keybag=pid;
 if(!strcmp(name,"lockdownd"))sample->lockdown=pid;
 if(!strcmp(name,"fairplayd.A2"))sample->fairplay=pid;''')
    monitor = edit(monitor, ' m2_late_service_snapshots(&sample,ns);', ''' m2_late_service_snapshots(&sample,ns);
 if(sample.tick==12||sample.tick==31){
  uint32_t enabled=0;
  if(PE_parse_boot_argn("sony_usb_mux_snapshots",&enabled,sizeof(enabled))&&enabled==1){
   printf("SONY_USB_MUX_SNAPSHOT tick=%u lockdown=%d fairplay=%d keybag=%d\\n",
          sample.tick,sample.lockdown,sample.fairplay,sample.keybag);
   if(sample.lockdown>0)m2_native_stackshot_bounded(sample.lockdown,sample.tick,24*1024);
   if(sample.fairplay>0)m2_native_stackshot_bounded(sample.fairplay,sample.tick,24*1024);
  }
 }''')

replay_installed = False
filter_installed = False
try:
    if setup_original is not None:
        assert not options.mux_stackshots
        assert b"M2P_RETURN_FLUSH" in setup_original
        result['verify_preseeded_setup_sha256'] = sha(setup_original)
    if user_client_original is not None:
        assert retained_filter.is_file()
        subprocess.run(['/usr/bin/g++', '-std=c++17', '-Wall', '-Wextra', '-Werror',
                        D / 'test_sony_aks_lab_state.cpp', '-o', D / 'test_sony_aks_lab_state'], check=True, timeout=45)
        subprocess.run([D / 'test_sony_aks_lab_state'], check=True, timeout=20)
        for name in ('SonyAksLabState.h', 'SonyAksLabState.inc'):
            destination = user_client.with_name(name)
            with destination.open('xb') as output:
                installed_aks_headers.append(destination)
                output.write((D / name).read_bytes())
        original_client = edit(user_client_original.decode(), '#include <pexpert/pexpert.h>',
                               '#include <pexpert/pexpert.h>\n#include <pexpert/device_tree.h>')
        anchor = 'IOReturn\nIOUserClient::callExternalMethod('
        patched = edit(original_client, anchor, '#include "SonyAksLabState.inc"\n\n' + anchor)
        patched = edit(patched, '\treturn ret;\n}\n\nMIG_SERVER_ROUTINE IOReturn\nIOUserClient2022::externalMethod(',
                       '\treturn sony_aks_lab_transparency_state(this, selector, args, ret);\n}\n\n'
                       'MIG_SERVER_ROUTINE IOReturn\nIOUserClient2022::externalMethod(')
        user_client.write_text(patched)
        result['transparencyd_lock_state_sha256'] = sha(patched.encode())
    if return_original is not None:
        subprocess.run(['/usr/bin/gcc', '-std=c11', '-O2', '-Wall', '-Wextra', '-Werror',
                        '-fsanitize=address,undefined', '-fno-sanitize-recover=all', '-fno-pie', '-no-pie',
                        D / 'test_retained_aks_log.c', '-o', D / 'test_retained_aks_log'], check=True, timeout=45)
        subprocess.run([D / 'test_retained_aks_log'], check=True, timeout=30)
        with filter_header.open('xb') as output:
            filter_installed = True
            output.write(retained_filter.read_bytes())
        text = edit(return_original.decode(), '#include "SonyReturnMap.h"',
                    '#include "SonyReturnMap.h"\n#include "SonyRetainedAksLog.h"')
        text = edit(text, 'void xzpios_m1_log_putc(char c)\n{', '''static struct SonyRetainedAksLog retained_aks;

static void xzpios_retained_emit(char c)
{
    ++xzpios_log_total;
    if (xzpios_m1_log_len < sizeof(xzpios_m1_log) - 160) xzpios_m1_log[xzpios_m1_log_len++] = c;
    else ++xzpios_log_dropped;
}

void xzpios_m1_log_putc(char c)
{''')
        text = edit(text, '''    if (c != '\\r') {
        ++xzpios_log_total;
        if (xzpios_m1_log_len < sizeof(xzpios_m1_log) - 160) xzpios_m1_log[xzpios_m1_log_len++] = c;
        else ++xzpios_log_dropped;
    }''', '    sony_retained_aks_putc(&retained_aks, c, xzpios_retained_emit);')
        text = edit(text, '    char footer[160];', '''    sony_retained_aks_flush(&retained_aks, xzpios_retained_emit);
    char coalesced[128];
    int count = snprintf(coalesced, sizeof(coalesced),
        "\\nXZPIOS_LOG_COALESCED source=AppleSEPKeyStore repeated_lines=%llu\\n",
        retained_aks.suppressed);
    if (count > 0 && (unsigned)count < sizeof(coalesced)) {
        for (int i = 0; i < count; ++i) xzpios_retained_emit(coalesced[i]);
    }
    char footer[160];''')
        return_source.write_text(text)
        result['retained_aks_log_sha256'] = sha(retained_filter.read_bytes())
        compat = Path.home() / 'xzpios/tools/kext-compat-noble/root/usr/lib/x86_64-linux-gnu'
        assert (compat / 'libxml2.so.2').is_file()
        env['LD_LIBRARY_PATH'] += ':' + str(compat)
    (D / 'pe_serial.original.c').write_bytes(original)
    (D / 'pe_serial.sony-cdc.c').write_text(source)
    pe.write_text(source)
    if replay.is_file():
        with replay_header.open('xb') as output:
            replay_installed = True
            output.write(replay.read_bytes())
        usb_ring.write_text(edit(original_ring.decode(), '#define USB_CONSOLE_TX_BYTES 65536u',
                                 '#define USB_CONSOLE_TX_BYTES (1024u * 1024u)'))
    if monitor_original is not None:
        (D / 'sony_m2_readprobe.original.c').write_bytes(monitor_original)
        (D / 'sony_m2_readprobe.sony-mux.c').write_text(monitor)
        process_monitor.write_text(monitor)
    spec = importlib.util.spec_from_file_location('sony_xnu_toolchain', P / 'scripts/toolchain.py')
    tc = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(tc)
    assert tc.KERNEL_FILE == 'mach.development.sdm835'
    run(['make', '-C', tc.SRC, '-j3', 'build', *tc.make_args(3)], timeout=1500,
        log=D / 'kernel-build.log')
    config = tc.CONFIG / (tc.KERNEL_FILE + '.unstripped')
    assert config.is_file()
    output = D / 'mach.development.sdm835.unstripped'
    shutil.copy2(config, output)
    data = output.read_bytes()
    exports = subprocess.check_output([str(tc.BIN / 'arm-apple-darwin11-nm'), '-j', '-U',
                                       str(output)], env=env, text=True)
    for label in ('_ml_usb_console_read_tx', '_ml_usb_console_write_rx', '_ml_usb_console_set_enabled'):
        assert label in exports.splitlines()
    for tag in (b'SONY_USB_CDC_EARLY run=', b'SONY_USB_CDC_LIVE run=', b'sony-usb-cdc-run'):
        assert tag in data
    if replay.is_file():
        assert b'SONY_USB_UEFI_BEGIN run=' in data and b'sony,uefi-boot-log' in data
        result['firmware_replay_header_sha256'] = sha(replay.read_bytes())
    if monitor_original is not None:
        assert b'SONY_USB_MUX_SNAPSHOT tick=' in data and b'sony_usb_mux_snapshots' in data
        result['mux_stackshots'] = True
        result['mux_stackshot_source_sha256'] = sha(monitor.encode())
    if filter_installed:
        assert b'XZPIOS_LOG_COALESCED source=AppleSEPKeyStore' in data
    if user_client_original is not None:
        assert b'SONY_AKS_LAB_STATE caller=transparencyd selector=7 handle=0 status=4' in data
    if setup_original is not None:
        assert b'M2C_SETUP_PROFILE_END error=%d target=%s preseeded=%d' in data
        assert b'M2P_RETURN_FLUSH' in data
    result.update(status='complete', passed=True, kernel_sha256=sha(data),
                  source_sha256=sha(source.encode()), original_source_sha256=sha(original))
except BaseException as error:
    result.update(status='failed', error=repr(error))
    raise
finally:
    pe.write_bytes(original)
    if replay_installed:
        usb_ring.write_bytes(original_ring)
        replay_header.unlink()
    if monitor_original is not None:
        process_monitor.write_bytes(monitor_original)
    if setup_original is not None:
        process_monitor.write_bytes(setup_original)
    if filter_installed:
        return_source.write_bytes(return_original)
        filter_header.unlink()
    if user_client_original is not None:
        user_client.write_bytes(user_client_original)
    for header in installed_aks_headers:
        header.unlink()
    result['production_source_restored'] = (pe.read_bytes() == original and usb_ring.read_bytes() == original_ring and
                                            (monitor_original is None or process_monitor.read_bytes() == monitor_original) and
                                            (setup_original is None or process_monitor.read_bytes() == setup_original) and
                                            (return_original is None or return_source.read_bytes() == return_original) and
                                            (user_client_original is None or user_client.read_bytes() == user_client_original))
    (D / 'result.json').write_text(json.dumps(result, indent=2) + '\n')
