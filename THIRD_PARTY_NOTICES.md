# Third-Party Notices

Per-file notices prevail. No blanket relicensing of upstream work is intended.

- **Apple XNU (`xnu-11417.140.69` / Darwin 24.6.0)**: https://github.com/apple-oss-distributions/xnu — Apple Public Source License 2.0 (`LICENSES/APSL-2.0.txt`) and per-file notices. Full XNU kernel source, Apple SDKs, IPSWs, dyld shared caches, ProgressUI artwork, and Apple binaries are not bundled; only unified `.patch` diffs and original Sony platform modules are distributed here.
- **MI6 iOS (MSM8998 / `sagit` iOS 18 base)**: Used as the upstream Snapdragon 835 (`SDM835`) XNU / IOKit driver and APFS bring-up base. Upstream driver modifications are distributed as unified `.patch` diffs under `drivers/patches/`; original module notices and licenses remain governed by upstream.
- **UniXNU**: https://github.com/UniXNU/UniXNU (commit `0fc0fc1f9ddd0fbd4787738afef38667df5e0a95`) and `UniXNU-sheng` — BSD-2-Clause-Patent (`LICENSES/UniXNU-LICENSE`).
- **EDK II**: https://github.com/tianocore/edk2 — BSD-2-Clause-Patent and per-file notices. Core EDK II packages are obtained separately.
- **HackiOS Kernel / Userland**: https://github.com/oosexgang/hackios-xnu-kernel and https://github.com/oosexgang/hackios-xnu-userland — MIT / APSL-2.0 (`LICENSES/HackiOS-Kernel-LICENSE`, `LICENSES/HackiOS-Userland-LICENSE`).
- **Mesa / QcomMTL Userland**: Built separately against the user's own iOS 18 SDK and local toolchain; no compiled binaries are bundled in this repository.
