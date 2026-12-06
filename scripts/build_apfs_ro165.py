#!/usr/bin/env python3
from __future__ import annotations
import hashlib, json, os, plistlib, shutil, struct, subprocess, sys
from pathlib import Path

M2 = Path('/opt/xzpios-lab/ios18/m2-20261031')
M0 = Path('/opt/xzpios-lab/ios18/m0-20261029/source')
RO163 = M2 / 'dualboot-24g-ro163-20261201'
RO164 = M2 / 'dualboot-24g-ro164-20261202'
W = M2 / 'dualboot-24g-ro165-20261202'
RAW_ASSETS = W / 'raw-assets'
P2 = Path('/opt/xzpios/out/ios18-m2')
GO_BIN = '/opt/xzpios/tools/go/bin/go'
APFSCK_BIN = '/opt/xzpios/source/apfsprogs/apfsck/apfsck'

EXPECTED_M0_SHA = 'd654dbf8207e60310c7aca6be505d4f2977dfbd2bee0f6dbeb1f06887fd5fefd'
EXPECTED_BYTES = 24576 * 1024 * 1024
EXPECTED_MTL_SHA = '79a571045ca2059adfedee7b4f2d4988b5540c29a4dab63c3842716bd419dceb'
APFS_SRC = P2 / 'decoded/094-32804-038.dmg'
APFS_APP = P2 / 'decoded/094-32850-038.dmg'
PREBOOT_OV = P2 / 'preboot-plan-v1/preboot-overlay'
IDENTITY = P2 / 'ios18-m2.apfs.json'
SYSOS = W / 'systemos-ro165/SystemOS-ro165.dmg'
SYSOS_MANIFEST = W / 'systemos-ro165/manifest.json'
OUT_APFS = W / 'ios18-dual-24g-ro165.apfs'
OUT_ZST = W / 'ios18-dual-24g-ro165.apfs.zst'

def sha_file(p: Path) -> str:
    with p.open('rb') as f: return hashlib.file_digest(f, 'sha256').hexdigest()

def m0_tree():
    h = hashlib.sha256(); cnt = 0
    for sub in ('drivers', 'tools/gpuctl', 'scripts'):
        for p in sorted(x for x in (M0 / sub).rglob('*') if x.is_file()):
            h.update(p.relative_to(M0).as_posix().encode('utf-8') + b'\0')
            h.update(hashlib.sha256(p.read_bytes()).digest()); cnt += 1
    return cnt, h.hexdigest()

def main() -> int:
    assert m0_tree() == (734, EXPECTED_M0_SHA)
    r163 = json.loads((RO163 / 'step3-apfs-summary.json').read_text(encoding='utf-8'))
    sysos_meta = json.loads(SYSOS_MANIFEST.read_text(encoding='utf-8'))
    assert r163['passed'] and sysos_meta['passed'] and sysos_meta['trustcache_entries'] == 5
    assert sha_file(SYSOS) == sysos_meta['derived_sha256'] == '4e4d86ba99206e70dc047ac3864d9139f6791b6bff7f07d71b75394b821acb73'

    W.mkdir(parents=True, exist_ok=True)
    tool_dir = W / 'apfs-tool'
    sys_stage = W / 'system-overlay'
    dat_stage = W / 'data-overlay'
    for d in (tool_dir, sys_stage, dat_stage):
        if d.exists(): shutil.rmtree(d)
    shutil.copytree(RO163 / 'apfs-tool', tool_dir, symlinks=True)
    (tool_dir / 'verify_ro163.go').unlink(missing_ok=True)
    tool_bin = tool_dir / 'apfs-image-ro163'
    assert tool_bin.is_file()

    shutil.copytree(RO164 / 'system-overlay', sys_stage, symlinks=True)
    shutil.copytree(RO164 / 'data-overlay', dat_stage, symlinks=True)

    symlinks = [
        ('System/Library/PrivateFrameworks/TextInputUI.framework/KBLayouts_iPhone.dat', 'KBLayouts_iPad.dat'),
        ('System/Library/PreferenceBundles/AccountSettings/AppleAccountSettings.bundle/chevron-down.png', 'chevron-down~ipad.png'),
        ('System/Library/PreferenceBundles/AccountSettings/AppleAccountSettings.bundle/chevron-up.png', 'chevron-up~ipad.png'),
    ]
    for rel, target in symlinks:
        assert os.readlink(sys_stage / rel) == target

    def patch_bom_idiom(raw: bytes, expected_counts: dict[tuple[int, int], int]) -> bytes:
        buf = bytearray(raw)
        assert buf[:8] == b'BOMStore'
        _, _, ioff, _, voff, _ = struct.unpack_from('>6I', buf, 8)
        vcnt, = struct.unpack_from('>I', buf, voff)
        pos = voff + 4; vmap = {}
        for _ in range(vcnt):
            blk, nlen = struct.unpack_from('>IB', buf, pos)
            vmap[buf[pos+5:pos+5+nlen].decode('latin1')] = blk
            pos += 5 + nlen
        def blk_span(idx): return struct.unpack_from('>II', buf, ioff + 4 + 8*idx)
        kaddr, _ = blk_span(vmap['KEYFORMAT'])
        kcnt, = struct.unpack_from('<I', buf, kaddr + 8)
        kfmt = struct.unpack_from(f'<{kcnt}I', buf, kaddr + 12)
        idiom_idx, scale_idx = kfmt.index(15), kfmt.index(12)
        rt_addr, _ = blk_span(vmap['RENDITIONS'])
        sig, _, root_blk, _, _ = struct.unpack_from('>4sIIII', buf, rt_addr)
        assert sig == b'tree'
        raddr, _ = blk_span(root_blk)
        is_leaf, cnt, _, _ = struct.unpack_from('>HHII', buf, raddr)
        assert is_leaf == 1
        for i in range(cnt):
            _, key_blk = struct.unpack_from('>II', buf, raddr + 12 + 8*i)
            ka, _ = blk_span(key_blk)
            cur_idiom, = struct.unpack_from('<H', buf, ka + 2*idiom_idx)
            if cur_idiom == 2:
                struct.pack_into('<H', buf, ka + 2*idiom_idx, 0)
        seen = []; counts = {}
        for i in range(cnt):
            _, key_blk = struct.unpack_from('>II', buf, raddr + 12 + 8*i)
            ka, ks = blk_span(key_blk)
            kb = bytes(buf[ka:ka+ks])
            if seen: assert kb > seen[-1], f'BOM key order fail at {i}'
            seen.append(kb)
            tup = struct.unpack_from(f'<{ks//2}H', kb, 0)
            k = (tup[idiom_idx], tup[scale_idx])
            counts[k] = counts.get(k, 0) + 1
        assert counts == expected_counts, (counts, expected_counts)
        return bytes(buf)

    pref_car_dst = sys_stage / 'Applications/Preferences.app/Assets.car'
    pref_car_dst.parent.mkdir(parents=True, exist_ok=True)
    pref_car_dst.write_bytes(patch_bom_idiom((RAW_ASSETS / 'Applications__Preferences.app__Assets.car').read_bytes(), {(0, 1): 4, (0, 2): 1}))
    pref_car_sha = sha_file(pref_car_dst)

    mg_car_dst = sys_stage / 'System/Library/PreferenceBundles/MultitaskingAndGesturesSettings.bundle/Assets.car'
    mg_car_dst.parent.mkdir(parents=True, exist_ok=True)
    mg_car_dst.write_bytes(patch_bom_idiom((RAW_ASSETS / 'System__Library__PreferenceBundles__MultitaskingAndGesturesSettings.bundle__Assets.car').read_bytes(), {(0, 1): 6, (0, 2): 6}))
    mg_car_sha = sha_file(mg_car_dst)

    icon_bytes = (RAW_ASSETS / 'Preferences__AppIcon76x76@2x~ipad.png').read_bytes()
    assert icon_bytes[:8] == b'\x89PNG\r\n\x1a\n' and b'IHDR' in icon_bytes
    pref_icon3x_dst = sys_stage / 'Applications/Preferences.app/AppIcon60x60@3x.png'
    pref_icon3x_dst.write_bytes(icon_bytes)
    pref_icon3x_sha = sha_file(pref_icon3x_dst)

    db_dir = 'System/Library/PrivateFrameworks/Settings/DisplayAndBrightnessSettings.framework'
    ca_symlinks = []
    for base in ('Classic-Standard', 'Classic-Zoomed', 'Modern-Dense', 'Modern-Standard', 'Modern-Zoomed'):
        for mod in ('', '-RTL', '-Dark', '-RTL-Dark'):
            name = f'{base}{mod}.ca'
            target = f'{base}{mod}~ipad.ca'
            dst = sys_stage / db_dir / name
            dst.parent.mkdir(parents=True, exist_ok=True)
            dst.unlink(missing_ok=True)
            os.symlink(target, dst)
            assert os.readlink(dst) == target
            ca_symlinks.append((f'{db_dir}/{name}', target))

    prefs_dir = dat_stage / 'mobile/Library/Preferences'
    prefs_dir.mkdir(parents=True, exist_ok=True)
    assert not (prefs_dir / '.GlobalPreferences.plist').exists(), 'must not overwrite .GlobalPreferences.plist'
    assist_plist_dst = prefs_dir / 'com.apple.assistant.support.plist'
    assist_plist_dst.write_bytes(plistlib.dumps({'Dictation Enabled': False, 'Dictation Allowed': False}, fmt=plistlib.FMT_BINARY))
    assist_plist_sha = sha_file(assist_plist_dst)

    sms_plist_dst = prefs_dir / 'com.apple.MobileSMS.plist'
    sms_plist_dst.write_bytes(plistlib.dumps({
        'HasShownPrivacyAtFirstLaunch': True,
        'didShowWhatsNewMOC': True,
        'DisableMOCWelcomeScreen': True,
        'DisableWhatsNewScreen': True,
        'AlwaysShowWhatsNewScreen': False,
        'whatsNewInMessagesVersion': 5,
        'LastShownAppleIntelligenceOnboardingVersion': 100,
        'AlwaysShowAppleIntelligenceOnboarding': False,
        'NicknameOnboardingVersion': 100,
        'AlwaysShowNicknameOnboarding': False,
        'SyndicationOnboardingVersion': 100,
        'AlwaysShowSyndicationOnboarding': False,
        'CollaborationOnboardingVersion': 100,
    }, fmt=plistlib.FMT_BINARY))
    sms_plist_sha = sha_file(sms_plist_dst)
    symlinks.extend(ca_symlinks)

    mtl_staged = sys_stage / 'System/Library/Extensions/QcomMTLDriver.bundle/QcomMTLDriver'
    assert sha_file(mtl_staged) == EXPECTED_MTL_SHA
    helper_sha = sha_file(sys_stage / 'usr/local/bin/sony-ui-control')
    wpctl_sha = sha_file(sys_stage / 'usr/local/bin/wallpaperctl')
    tm_sha = sha_file(dat_stage / 'mobile/Media/sony-touch-monitor')
    assert wpctl_sha == r163['wallpaperctl']['sha256']

    tmp_out = W / 'ios18-dual-24g-ro165.apfs.tmp'
    for p in (OUT_APFS, OUT_ZST, tmp_out, Path(str(tmp_out) + '.json'), Path(str(tmp_out) + '.fstab')):
        p.unlink(missing_ok=True)

    cmd = [
        str(tool_bin),
        '--source', str(APFS_SRC),
        '--output', str(tmp_out),
        '--system-min-mib', '6528',
        '--data-free-mib', '2048',
        '--container-mib', '24576',
        '--extra-role-volumes',
        '--cryptex-os', str(SYSOS),
        '--cryptex-app', str(APFS_APP),
        '--system-overlay', str(sys_stage),
        '--data-overlay', str(dat_stage),
        '--preboot-overlay', str(PREBOOT_OV),
        '--preboot-uuid', '64A592D2-1052-5C05-9814-D509D23703D2',
        '--identity-report', str(IDENTITY),
        '--initialize-persona',
        '--development-setup-complete',
    ]
    print('Creating 24 GiB ro165 APFS container (6 volumes)...', flush=True)
    subprocess.run(cmd, check=True, timeout=1200)
    tmp_out.replace(OUT_APFS)
    Path(str(tmp_out) + '.json').replace(Path(str(OUT_APFS) + '.json'))
    Path(str(tmp_out) + '.fstab').replace(Path(str(OUT_APFS) + '.fstab'))

    assert OUT_APFS.stat().st_size == EXPECTED_BYTES
    report = json.loads(Path(str(OUT_APFS) + '.json').read_text(encoding='utf-8'))
    assert report['container_bytes'] == EXPECTED_BYTES
    assert report['cryptex_images']['SystemOS.dmg']['sha256'] == sysos_meta['derived_sha256']
    assert report['shared_free_bytes'] >= 12 * 1024**3

    print('Running apfsck -c -w...', flush=True)
    ck = subprocess.run([APFSCK_BIN, '-c', '-w', str(OUT_APFS)], capture_output=True, text=True, timeout=600)
    (W / 'apfsck-ro165.txt').write_text(ck.stdout + ck.stderr, encoding='utf-8')
    assert ck.returncode == 0, f'apfsck failed rc={ck.returncode}: {ck.stdout} {ck.stderr}'

    print('Running verify_ro165.go...', flush=True)
    verifier = tool_dir / 'verify_ro165.go'
    mig_app_rel = 'System/Library/DataClassMigrators/SystemAppMigrator.migrator/SystemAppMigrator'
    mig_sb_rel = 'System/Library/DataClassMigrators/SpringBoard.migrator/SpringBoard'
    go_code = f'''package main
import (
  "crypto/sha256"
  "encoding/hex"
  "encoding/json"
  "fmt"
  "io/fs"
  "os"
  "strings"
  "github.com/deploymenttheory/go-apfs-v2/pkg/apfs"
)
func must[T any](v T, err error) T {{ if err != nil {{ panic(err) }}; return v }}
func shaBytes(b []byte) string {{ s := sha256.Sum256(b); return hex.EncodeToString(s[:]) }}
func main() {{
  f := must(os.Open({json.dumps(str(OUT_APFS))}))
  defer f.Close()
  c := must(apfs.Open(f, nil))
  defer c.Close()
  sys := must(c.VolumeBySelector("system"))
  dat := must(c.VolumeBySelector("data"))
  pre := must(c.VolumeBySelector("preboot"))
  xart := must(c.VolumeBySelector("xART"))
  upd := must(c.VolumeBySelector("Update"))
  hw := must(c.VolumeBySelector("Hardware"))
  if xart.Superblock.Role != apfs.VolumeRoleXART || upd.Superblock.Role != apfs.VolumeRoleUpdate || hw.Superblock.Role != apfs.VolumeRoleHardware {{
    panic("unexpected role volumes")
  }}
  fstab := string(must(sys.ReadFile("private/etc/fstab")))
  for _, line := range []string{{
    "UUID=64A592D2-1052-5C05-9814-D509D23703D2 /private/preboot apfs ro,nosuid,nodev 0 0",
    "UUID=F8732E2C-21F9-4216-B8F2-93B289C980D1 / apfs ro 0 1",
    "UUID=AAC71DB8-8962-4566-91B5-8E1F189900A3 /private/var apfs rw,nosuid,nodev 0 2",
  }} {{ if !strings.Contains(fstab, line) {{ panic("missing fstab: " + line) }} }}
  _ = must(pre.FileEntryByPath("Cryptexes"))
  if shaBytes(must(sys.ReadFile("System/Library/Extensions/QcomMTLDriver.bundle/QcomMTLDriver"))) != {json.dumps(EXPECTED_MTL_SHA)} {{ panic("QcomMTLDriver sha mismatch") }}
  if shaBytes(must(sys.ReadFile("usr/local/bin/sony-ui-control"))) != {json.dumps(helper_sha)} {{ panic("helper sha mismatch") }}
  if shaBytes(must(dat.ReadFile("mobile/Media/sony-touch-monitor"))) != {json.dumps(tm_sha)} {{ panic("touch monitor sha mismatch") }}
  if shaBytes(must(sys.ReadFile("usr/local/bin/wallpaperctl"))) != {json.dumps(wpctl_sha)} {{ panic("wallpaperctl sha mismatch") }}
  if shaBytes(must(sys.ReadFile("Applications/Preferences.app/Assets.car"))) != {json.dumps(pref_car_sha)} {{ panic("Preferences Assets.car sha mismatch") }}
  if shaBytes(must(sys.ReadFile("Applications/Preferences.app/AppIcon60x60@3x.png"))) != {json.dumps(pref_icon3x_sha)} {{ panic("Preferences AppIcon60x60@3x.png sha mismatch") }}
  if shaBytes(must(sys.ReadFile("System/Library/PreferenceBundles/MultitaskingAndGesturesSettings.bundle/Assets.car"))) != {json.dumps(mg_car_sha)} {{ panic("Multitasking Assets.car sha mismatch") }}
  if shaBytes(must(dat.ReadFile("mobile/Library/Preferences/com.apple.assistant.support.plist"))) != {json.dumps(assist_plist_sha)} {{ panic("assistant plist sha mismatch") }}
  if shaBytes(must(dat.ReadFile("mobile/Library/Preferences/com.apple.MobileSMS.plist"))) != {json.dumps(sms_plist_sha)} {{ panic("MobileSMS plist sha mismatch") }}
  for _, caBase := range []string{{"Classic-Standard", "Classic-Zoomed", "Modern-Dense", "Modern-Standard", "Modern-Zoomed"}} {{
    for _, mod := range []string{{"", "-RTL", "-Dark", "-RTL-Dark"}} {{
      lp := "System/Library/PrivateFrameworks/Settings/DisplayAndBrightnessSettings.framework/" + caBase + mod + ".ca"
      wt := caBase + mod + "~ipad.ca"
      if got := must(sys.Readlink(lp)); got != wt {{ panic(fmt.Sprintf("ca symlink %s got %q want %q", lp, got, wt)) }}
    }}
  }}
  if shaBytes(must(sys.ReadFile({json.dumps(mig_app_rel)}))) != {json.dumps(r163['migrators']['SystemAppMigrator']['sha256'])} {{ panic("SystemAppMigrator sha mismatch") }}
  if shaBytes(must(sys.ReadFile({json.dumps(mig_sb_rel)}))) != {json.dumps(r163['migrators']['SpringBoard.migrator']['sha256'])} {{ panic("SpringBoard.migrator sha mismatch") }}
  links := map[string]string{{
    "System/Library/PrivateFrameworks/TextInputUI.framework/KBLayouts_iPhone.dat": "KBLayouts_iPad.dat",
    "System/Library/PreferenceBundles/AccountSettings/AppleAccountSettings.bundle/chevron-down.png": "chevron-down~ipad.png",
    "System/Library/PreferenceBundles/AccountSettings/AppleAccountSettings.bundle/chevron-up.png": "chevron-up~ipad.png",
  }}
  for p, want := range links {{
    got := must(sys.Readlink(p))
    if got != want {{ panic(fmt.Sprintf("symlink %s got %q want %q", p, got, want)) }}
  }}
  _ = must(sys.FileEntryByPath("System/Library/PrivateFrameworks/TextInputUI.framework/KBLayouts_iPad.dat"))
  _ = must(sys.FileEntryByPath("System/Library/PreferenceBundles/ConferenceRegistrationSettings.bundle/icon@2x.png"))
  apps := must(fs.ReadDir(dat, "staged_system_apps"))
  if len(apps) != 36 {{ panic("expected 36 staged apps") }}
  out := map[string]any{{"passed": true, "symlinks_verified": len(links), "staged_app_count": len(apps)}}
  fmt.Println(string(must(json.MarshalIndent(out, "", "  "))))
}}
'''
    verifier.write_text(go_code, encoding='utf-8')
    go_env = dict(os.environ, GOTOOLCHAIN='local', GOMAXPROCS='4', GOMODCACHE='/opt/xzpios/go/pkg/mod', GOPROXY='off')
    vr = subprocess.run([GO_BIN, 'run', str(verifier)], cwd=str(tool_dir), env=go_env, capture_output=True, text=True, timeout=180)
    if vr.returncode != 0:
        print('VERIFY_RO165 ERR:', vr.stdout, vr.stderr); vr.check_returncode()
    readback = json.loads(vr.stdout)

    print('Compressing ios18-dual-24g-ro165.apfs -> .zst (-T4 -3)...', flush=True)
    tmp_zst = W / 'ios18-dual-24g-ro165.apfs.zst.tmp'
    tmp_zst.unlink(missing_ok=True)
    subprocess.run(['/usr/bin/zstd', '-T4', '-3', '-f', str(OUT_APFS), '-o', str(tmp_zst)], check=True, timeout=900)
    tmp_zst.replace(OUT_ZST)

    assert m0_tree() == (734, EXPECTED_M0_SHA)
    summary = {
        'passed': True,
        'image': str(OUT_APFS), 'bytes': OUT_APFS.stat().st_size, 'image_sha256': report['image_sha256'],
        'zst_path': str(OUT_ZST), 'zst_bytes': OUT_ZST.stat().st_size, 'zst_sha256': sha_file(OUT_ZST),
        'shared_free_bytes': report['shared_free_bytes'], 'systemos_sha256': sysos_meta['derived_sha256'],
        'apfsck_passed': True, 'readback': readback, 'symlinks': symlinks, 'm0_tree_sha256': EXPECTED_M0_SHA,
    }
    (W / 'ro165-apfs-summary.json').write_text(json.dumps(summary, indent=2) + '\n', encoding='utf-8')
    step3_sum = dict(summary, migrators=r163['migrators'], wallpaperctl=r163['wallpaperctl'], systemos_sha256=sysos_meta['derived_sha256'])
    (W / 'step3-apfs-summary.json').write_text(json.dumps(step3_sum, indent=2) + '\n', encoding='utf-8')
    print(json.dumps(summary, indent=2), flush=True)
    return 0

if __name__ == '__main__': raise SystemExit(main())