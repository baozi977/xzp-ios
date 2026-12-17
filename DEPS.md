# Dependency & Upstream Guide (`ro176u`)

Every build/test dependency required to reproduce XZPIOS `ro176u` from scratch is pinned in [`upstreams.lock.json`](upstreams.lock.json) or vendored directly in this repository.

## 1. Vendored In-Repo (No External Download Needed)

| Component | Path | Why Vendored |
|---|---|---|
| `go-apfs-v2` (v0.18.0 + write patches) | `third_party/go-apfs-v2/` | Original GitHub URL returns HTTP 404 |
| `apfs-tool`, `delta-ops`, `verify-apfs` | `tools/{apfs-tool,delta-ops,verify-apfs}/` | Go APFS container builders & verifiers using local `third_party/go-apfs-v2` |
| SonyProbe UEFI static library sources (11 units) | `uefi/SonyProbe/libs/{SonyFreshDisplay,SonyNpaCapture,SonyOsmBridge,SonyProbeWatchdog}` + `build_libs.py` | Previously shipped only binary `.lib` archives |
| SystemOS & migrator patch suite | `tools/systemos-patches/` (`services.py`, `.09/.15/.25/.40/.54` cache patchers, 3 ARM64 `.S` sources) | Reconstructs patched `SystemOS.dmg`, migrators, and `desktop-trust-cache.bin` via LLVM 18 without precompiled hex blobs |
| Sony kernel/driver additions, ABI specs & userland tools | `kernel/sony/`, `drivers/sony/`, `drivers/abi/`, `drivers/tests/`, `overlays/system/` | Full source for all custom Sony kexts/shims, `wallpaperctl`/`sony-touch-monitor`/`sony-ui-control`, launchd plists & ASan+UBSan tests |

## 2. Pinned Open-Source Upstreams (`scripts/fetch_upstreams.py`)

| Component | Upstream / Tag / Commit | SHA-256 / Verification |
|---|---|---|
| Apple XNU | `apple-oss-distributions/xnu` `xnu-11417.140.69` | `6ec42735d647976a429331cdc73a35e8f3889b56c251397c05989a59063dc251` |
| `ios_sagit` base | `MC-XiaoXiao/ios_sagit` @ `898998cf1b74ea103e0c16d6dc0016822d8d644b` | `m0_tree_count=734`, `d654dbf8...` |
| `edk2-msm8998` | `edk2-porting/edk2-msm8998` @ `ace27110b9b9b6c591387d50cf748ec646402b4a` | archive `154704b8...` (+ 11 pinned submodules) |
| `edk2` | `tianocore/edk2` @ `e7aac7fc137e247edad22f7ee53b9a1fba227397` | archive `76b3a5f5...` |
| `brotli` | `google/brotli` @ `f4153a09f87cbb9c826d8fc12c74642bb2d879ea` | archive `6d6cacce...` |
| Mesa | `gitlab.freedesktop.org/mesa/mesa` `mesa-24.3.4` (`769e51468b49b2a42f0a0eaf71cf9eed5ff4e5de`) | Patched via `toolchain/patches/mesa-24.3.4-glibc-const.patch` |
| `UniXNU` | `UniXNU/UniXNU` @ `0fc0fc1f9ddd0fbd4787738afef38667df5e0a95` | BSD-2-Clause-Patent |
| `HackiOS` | `hackios-xnu-kernel` (`d82c64a3...`), `hackios-xnu-userland` (`a79ff077...`) | Reference APSL/MIT patches |
| `apfsprogs` | `linux-apfs/apfsprogs` @ `3721463ba7f539e532907bc1d10ed5b9a97d0449` | GPL-2.0 (`apfsck`) |
| Build tarballs | `cctools-port`, `host-dispatch`, `tcsh`, `unifdef`, `bootstrap_cmds`, `libdispatch`, `libplatform`, `AvailabilityVersions`, `compiler-rt`, `ipsw` v3.1.710, `go` 1.27.2 | Exact SHA-256 in `upstreams.lock.json` |

## 3. Host Linux x86_64 Build Dependencies

- OS packages: `python3`, `git`, `gcc`, `g++`, `make`, `cmake`, `meson`, `ninja-build`, `pigz`, `zstd`, `p7zip-full`, `qemu-system-aarch64`, `adb`, `fastboot`.
- Compilers: Clang/LLVM 18.1.8 (kernel & kexts), LLVM 23 / `libLLVM-23` (Mesa IR3 JIT shader compiler), `clang --target=aarch64-none-elf` + `aarch64-linux-gnu-gcc` 9 (UEFI EDK2 + SonyProbe `libs/`), Go 1.27.2 (`tools/`).

## 4. User-Supplied Proprietary Inputs (Not Redistributed)

Check presence and hashes automatically via `python3 scripts/check_inputs.py`.

1. **iOS 18 SDK (`XZPIOS_IOS_SDK`)**: `iPhoneOS18.6.sdk` (from Xcode on macOS or release archive SHA-256 `e654ecf1c841a908a09b39f663249bdcc05468b4d10f998e0d29800a5337a9b7`).
2. **iOS 18.7.10 (22H374) Base OS APFS DMG (`XZPIOS_BASE_OS_DMG`)**: `094-32804-038.dmg` (`6,845,104,128` B, SHA-256 `be43bec0cdde80a0153c2f80b26b7a4c429ef3eace828f318f81d051b813820c`).
3. **iOS 18.7.10 (22H374) Cryptex SystemOS DMG (`XZPIOS_IPSW_DMG`)**: `094-33089-038.dmg` (`3,963,617,280` B, SHA-256 `617c55c3c1b27944a976ae1be22a88068a1e62a157610ddc13d8c8a849e16192`).
4. **iOS 18.7.10 (22H374) Cryptex AppOS DMG (`XZPIOS_APP_DMG`)**: `094-32850-038.dmg` (`16,777,216` B, SHA-256 `41172b47944cfa57a7d0545a719799ae6c1a7a87ec2583f2f9e49fad4ea03c78`).
5. **Reference iPad7c Kernelcache (`XZPIOS_NATIVE_KC`)**: `kernelcache.release.ipad7c.macho` (`48,562,176` B, SHA-256 `aa65c36c486a8b5cb1d7a2d565d1d6b3cc228b3c172f8c69c5da664ee19832cf`).
6. **IPSW TrustCaches (`XZPIOS_TRUSTCACHE_DIR`)**:
   - `094-32804-038.dmg.aea.trustcache` (`67,969` B, SHA-256 `61ce2dc95d72d33f19dcff3de858e4001742593d728239d205e3669794bcebc2`; raw 2,830 entries `67,944` B SHA-256 `3bf654972211d6a261d2c9f0413f041791970db5ca8f023003e9358d2f8c4fa9`).
   - `094-33089-038.dmg.aea.trustcache` (`2,183` B, SHA-256 `3a2be619e7a566b368d13155e2666cbfd1908ddadc4dbae6fa100ab40d421cd5`; raw 89 entries `2,160` B SHA-256 `061586ed659ede35c50c1bf1505989c7d83bc8e09745bac0d5140fc5fa033a12`).
   - `094-32850-038.dmg.trustcache` (`767` B, SHA-256 `458035c802f845b5730701be49b6a3b737d1b58adf568f713075c7933a34132a`; raw 30 entries `744` B SHA-256 `54ee250049c3416ad35b1b9d828689b8ee6fa479304d635651a01336c5760087`).
7. **PID 1 Mach-O (`XZPIOS_PID1_MACHO`)**: `pid1.macho` (`40,960` B, SHA-256 `11ad9e1e03ab4516c75843da8f7c8aadf267a403f0412b45441f58bf2a546e7d`; `macho` CDHash module input for `trustcache.bin` module 3).
8. **ARM64 Shell & Dylibs (`XZPIOS_SHELL_OVERLAY_DIR`)**: Procursus `iphoneos-arm64/1700` packages (`bash` 5.2.21, `libreadline8` 8.2.0-1, `libncursesw6` 6.4, `libiosexec1` 1.3.1, `ncurses-term` 6.4):
   - `usr/bin/bash` (`802,112` B, SHA-256 `50f1a1259ebdcc25453ef53c750aedb52d58eb5053d247bd51b692eb2a29fe68`)
   - `usr/lib/libhistory.8.dylib` (`89,824` B, SHA-256 `6e8af1c0ca707bd0f6e4558c1f5748c7d7152f284efacecfde469fd5da244ea7`)
   - `usr/lib/libiosexec.1.dylib` (`70,880` B, SHA-256 `9d8f0b10be02f9829854e11dc4a86f70dbfd0f0322f3a3a996716e4d38214391`)
   - `usr/lib/libncursesw.6.dylib` (`340,752` B, SHA-256 `2bf1d9a18007f19225f50e9aa73388e301140a33aefe2e7e3186692c3bae15db`)
   - `usr/lib/libreadline.8.dylib` (`298,336` B, SHA-256 `0d9df24d0f6cc19931d8d51ffdd6e2c6717ec8c5893119791d34b1e3ffa6ea5a`)
9. **Stock SO-04J Android `boot.img` (`XZPIOS_STOCK_BOOT`)**: SHA-256 `4cd49393897e42ffdc488b17f85aebadfe2e24282fe23e01bb06efdce0e16ca8` (extracted from device Android `boot` partition; provides base header + 4 DTBs).
10. **Qualcomm Adreno 540 GPU Firmware (`XZPIOS_GPU_FW_DIR`)**:
   - `gpu-zap.bin` (`18,404` B, SHA-256 `4fad820d29d4ea81c06a31c0e944237e493436854632a8c3af71fc1a89005ea0`): extracted from stock Android `/vendor/firmware/a540_zap.*` ELF image.
   - `gpu-firmware.bin` (`48,312` B, SHA-256 `dc2fc3d00aef4f29d579d54dba72e0cec2be88db308c138c968f37b7a74b6b2a`): Adreno 540 PFP/PM4 microcode from stock Android `/vendor/firmware`.
   - When building `uefi/SonyProbe/libs/`, `build_libs.py --edk2-dir "$XZPIOS_EDK2_DIR" --sagit-dir "$XZPIOS_PATCHED/ios_sagit" --gpu-firmware-dir "$XZPIOS_GPU_FW_DIR" --output-dir uefi/SonyProbe` passes `-Wa,-I,$XZPIOS_GPU_FW_DIR` so `SonyGpuFirmware.S` embeds them via `.incbin` (or pass `--allow-stub-firmware` for offline compile verification).
11. **Device-Specific Generated Headers**:
   - `uefi/SonyProbe/SonyFiles.h`: generated at provisioning time from `FIEMAP` extents on `/data/xzpios/ios18-dual-24g.apfs` (`scripts/provision_phone_linux.py`; see `SonyFiles.h.example`).
   - `uefi/SonyProbe/SonyFixture.h`: generated from device `/data/xzpios-stage4/read-fixture.bin` (`SonyFixture.h.example`).
   - `uefi/SonyProbe/SonyBootLogoPixels.h`: user-extracted ProgressUI RGB565/BGRA logo array (`SonyBootLogoPixels.h.example`).
   - `uefi/SonyProbe/SonyPasWatchdogRun.h` and `kernel/sony/bsd/dev/M2Expected.h` (`.example` templates provided; `kernel/sony/bsd/dev/M2Expected.h` ships zero-safe disabled defaults).
