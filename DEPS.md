# Dependency & Upstream Guide (`ro176u`)

Every build/test dependency required to reproduce XZPIOS `ro176u` from scratch is pinned in [`upstreams.lock.json`](upstreams.lock.json) or vendored directly in this repository.

## 1. Vendored In-Repo (No External Download Needed)

| Component | Path | Why Vendored |
|---|---|---|
| `go-apfs-v2` (v0.18.0 + write patches) | `third_party/go-apfs-v2/` | Original GitHub URL returns HTTP 404 |
| `apfs-tool`, `delta-ops`, `verify-apfs` | `tools/{apfs-tool,delta-ops,verify-apfs}/` | Go APFS container builders & verifiers using local `third_party/go-apfs-v2` |
| SonyProbe UEFI static library sources (11 units) | `uefi/SonyProbe/libs/{SonyFreshDisplay,SonyNpaCapture,SonyOsmBridge,SonyProbeWatchdog}` + `build_libs.py` | Previously shipped only binary `.lib` archives |
| Sony kernel/driver additions & host tests | `kernel/sony/`, `drivers/sony/`, `drivers/tests/` | Full source for all custom Sony kexts/shims & ASan+UBSan tests |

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
2. **iOS 18.7.10 (22H374) Cryptex SystemOS DMG (`XZPIOS_IPSW_DMG`)**: `094-33089-038.dmg`, SHA-256 `617c55c3c1b27944a976ae1be22a88068a1e62a157610ddc13d8c8a849e16192` (plus base APFS/App DMG + `pid1.macho`).
3. **Stock SO-04J Android `boot.img` (`XZPIOS_STOCK_BOOT`)**: SHA-256 `4cd49393897e42ffdc488b17f85aebadfe2e24282fe23e01bb06efdce0e16ca8` (extracted from device Android `boot` partition; provides base header + 4 DTBs).
4. **Qualcomm Adreno 540 GPU Firmware (`XZPIOS_GPU_FW_DIR`)**:
   - `gpu-zap.bin` (`18,404` B, SHA-256 `4fad820d29d4ea81c06a31c0e944237e493436854632a8c3af71fc1a89005ea0`): extracted from stock Android `/vendor/firmware/a540_zap.*` ELF image.
   - `gpu-firmware.bin` (`48,312` B, SHA-256 `dc2fc3d00aef4f29d579d54dba72e0cec2be88db308c138c968f37b7a74b6b2a`): Adreno 540 PFP/PM4 microcode from stock Android `/vendor/firmware`.
   - When building `uefi/SonyProbe/libs/`, `build_libs.py --edk2-dir "$XZPIOS_EDK2_DIR" --sagit-dir "$XZPIOS_PATCHED/ios_sagit" --gpu-firmware-dir "$XZPIOS_GPU_FW_DIR" --output-dir uefi/SonyProbe` passes `-Wa,-I,$XZPIOS_GPU_FW_DIR` so `SonyGpuFirmware.S` embeds them via `.incbin` (or pass `--allow-stub-firmware` for offline compile verification).
5. **Device-Specific Generated Headers**:
   - `uefi/SonyProbe/SonyFiles.h`: generated at provisioning time from `FIEMAP` extents on `/data/xzpios/ios18-dual-24g.apfs` (`scripts/provision_phone_linux.py`; see `SonyFiles.h.example`).
   - `uefi/SonyProbe/SonyFixture.h`: generated from device `/data/xzpios-stage4/read-fixture.bin` (`SonyFixture.h.example`).
   - `uefi/SonyProbe/SonyBootLogoPixels.h`: user-extracted ProgressUI RGB565/BGRA logo array (`SonyBootLogoPixels.h.example`).
   - `uefi/SonyProbe/SonyPasWatchdogRun.h` and `kernel/sony/bsd/dev/M2Expected.h` (`.example` templates provided; `kernel/sony/bsd/dev/M2Expected.h` ships zero-safe disabled defaults).
