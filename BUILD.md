# XZPIOS Build & Verification Guide (`ro176u`)

Every path is configured via environment variables in [`scripts/env.example`](scripts/env.example) (`scripts/env_config.py`), with zero hardcoded build-machine paths.

## 1. Prerequisites & Upstream Setup

1. Configure your environment:
   ```bash
   cp scripts/env.example .env
   # edit .env paths, then:
   set -a && source .env && set +a
   ```
2. Fetch and verify pinned open-source upstreams:
   ```bash
   python3 scripts/fetch_upstreams.py --verify-only   # if pre-mirrored
   python3 scripts/fetch_upstreams.py                 # clone/download & SHA-256 check
   ```
   > Note: `go-apfs-v2` is already vendored in `third_party/go-apfs-v2/` (upstream GitHub repo returns HTTP 404).
3. Verify host tools and all user-supplied proprietary inputs (`iPhoneOS18.6.sdk`, base OS/SystemOS/App DMGs, `kernelcache.release.ipad7c.macho`, 3 IPSW TrustCaches, `pid1.macho`, Procursus `bash` + 4 dylibs, stock `boot.img`, `gpu-zap.bin`, `gpu-firmware.bin`):
   ```bash
   python3 scripts/check_inputs.py --require-proprietary
   ```
   See [`DEPS.md`](DEPS.md) for extraction steps and exact SHA-256 checksums.

## 2. Offline Verification (No Phone or Proprietary Apple Blobs Needed for Gates 1-4)

1. **Apply patches cleanly to upstream trees**:
   ```bash
   python3 scripts/apply_patches.py \
     --upstreams-dir "$XZPIOS_UPSTREAMS" \
     --patched-dir "$XZPIOS_PATCHED"
   ```
   - `kernel`: applies `ios_sagit/scripts/kernel_patch_stack.py` onto clean `xnu-11417.140.69` (unless `--kernel-base-stacked` is passed), overlays `kernel/sony/`, and applies the 30 patches in `kernel/patches/series`.
   - `drivers` + `toolchain`: overlays `drivers/sony/` onto clean `ios_sagit@898998cf`, applies all 18 patches in `drivers/patches/series` and `toolchain/patches/ios_sagit-toolchain.patch`.
   - `mesa`: applies `toolchain/patches/mesa-24.3.4-glibc-const.patch`.
   - `uefi`: overlays `uefi/SonyProbe/` onto clean `edk2-msm8998`.

2. **Run host unit tests (ASan + UBSan)**:
   ```bash
   python3 scripts/run_host_tests.py --standalone
   python3 scripts/run_host_tests.py --all --patched-sagit "$XZPIOS_PATCHED/ios_sagit"
   ```

3. **Build vendored Go APFS tools offline**:
   ```bash
   for d in tools/apfs-tool tools/delta-ops tools/verify-apfs; do
     (cd "$d" && GOTOOLCHAIN=local go build ./...)
   done
   ```

4. **Compile SonyProbe UEFI static libraries from C/C++/ASM sources**:
   ```bash
   python3 uefi/SonyProbe/libs/build_libs.py \
     --edk2-dir "$XZPIOS_EDK2_DIR" \
     --sagit-dir "$XZPIOS_PATCHED/ios_sagit" \
     --gpu-firmware-dir "$XZPIOS_GPU_FW_DIR" \
     --output-dir uefi/SonyProbe
   # Or pass --allow-stub-firmware for compile-only verification without device blobs
   ```

## 3. Full `ro176u` Pipeline (Requires Proprietary Apple/Sony Inputs)

1. Build persistent XNU kernel (`_sony_m2_image_*`, `_ufshc_*`, CDC console):
   ```bash
   python3 scripts/build_persist_kernel.py
   ```
2. Patch iOS 18.7.10 (`22H374`) Cryptex `SystemOS` DMG + 5-entry `dyld_shared_cache` TrustCache (`.09`, `.15`, `.25`, `.40`, `.54`; `.17` untouched) using the in-repo `tools/systemos-patches/` suite:
   ```bash
   python3 scripts/build_systemos.py
   ```
3. Build Mesa 24.3.4 IR3 `QcomGPUCompiler.dylib` + `.air`/`default.qmetallib` first (required once before `build_metal_ro176.py`), then build `ro176` `QcomMTLDriver` + `metalctl` + 3-entry `gpu.trustcache`:
   ```bash
   python3 scripts/build_metal_compiler.py
   python3 scripts/build_metal_ro176.py --verify-compiler-pin
   ```
4. Build the 24 GiB 6-volume APFS image (`--stage-overlays` stages migrators, XZP wallpapers, `wallpaperctl`/`sony-touch-monitor`/`sony-ui-control`, `extra-tools.trustcache`, Preferences/Multitasking BOM idiom fixes, `.ca` symlinks, debug launchd plist, `SDM835.Default.plist`, and Data preferences; or pass pre-built overlays with `--system-overlay`/`--data-overlay`), run `apfsck -c -w` and `tools/verify-apfs`, and compress `.zst`:
   ```bash
   python3 scripts/build_apfs.py --stage-overlays --extracted-originals /path/to/extracted-base-os --preboot-overlay ... --identity-report ...
   ```
5. Assemble the 10-module `trustcache.bin` (modules `0..2` IPSW static, `3` `pid1`, `4` shell+launchd, `5` SystemOS dyld caches, `6..7` touch/ui controls, `8` `gpu.trustcache`, `9` `extra-tools.trustcache`), then link kernelcache collection (`QcomGPU` stack budget `submitNative=448`, `retireJobs=208`, `finishJob=496`, total `1152`) & verify policy invariants (`build_collection_ro176.py` calls `retained_collection_worker.py` + `verify_integrated_policy.py`):
   ```bash
   python3 scripts/build_trustcache.py \
     --touch-monitor ... --ui-control ... --extra-tools-trustcache ... \
     --shell-dir ... --out "$XZPIOS_WORK/ro176-collection/trustcache.bin"
   python3 scripts/build_collection_ro176.py --trustcache "$XZPIOS_WORK/ro176-collection/trustcache.bin"
   ```
6. Provision onto SO-04J over USB 3.0 `adb` (without touching `boot` or `FOTA`) to measure physical `FIEMAP` extents (`SonyFiles.h`):
   ```bash
   python3 scripts/provision_phone_linux.py --candidate ro176u
   ```
7. Compile UEFI firmware (`SonyProbe/libs/build_libs.py` + `uefi/tools/build_worker.py`), verify 10-module trustcache + QEMU kernel log + aux decode in `qemu-system-aarch64`, and repack single temporary `boot.img`:
   ```bash
   python3 scripts/build_firmware_ro176u.py \
     --sony-files-h ... --sony-fixture-h ... --sony-logo-h ...
   ```
8. Dispatch single temporary `fastboot boot boot.img`, collect CDC/Metal/pstore telemetry, and verify automatic return to Android:
   ```bash
   python3 scripts/launch_ro176u_unattended.py
   ```
