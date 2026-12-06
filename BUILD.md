# 构建与复现说明（`ro165`）

本仓库为纯源码发布包。脚本中的 `/opt/xzpios-lab`、`/opt/xzpios` 与 `<DEVICE_SERIAL>` 为脱敏占位，构建前需映射为本机实际路径。

## 前置依赖（需自行合法获取）

1. **上游源码基线**：按 [upstreams.lock.json](upstreams.lock.json) 准备 `apple-oss-distributions/xnu`（`xnu-11417.140.69`）、MSM8998 iOS 18 驱动基线（`m0`）、EDK II 与 UniXNU。
2. **SDK 与工具链**：Linux `x86_64` 宿主环境，LLVM/Clang 18、`cctools`/`ld64` 交叉工具链、Go（用于 `verify_ro165.go`）、Python 3、`aarch64-linux-gnu-gcc` 与 `iPhoneOS18.6.sdk`。
3. **Apple 系统输入**：用户自行获取的 `iOS 18.7.10 (22H374)` IPSW / 基础 APFS 与 `SystemOS` 镜像（本仓库不分发任何 Apple 二进制或资源）。

## 六阶段构建流水线

1. **内核构建 (`scripts/build_persist_kernel_ro165.py`)**
   - 将 `kernel/sony/` 模块与 `kernel/patches/` 中的 16 个统一补丁应用到隔离内核工作副本。
   - 包含 `SonyAksLabState.inc`（允许 `sony_m2_persist=1` 下响应 `transparencyd` AKS 查询）以及 `kern_descrip.c` 中受 `sony_m2_persist=1` 门控的非 `MNT_CPROTECT` `F_SETPROTECTIONCLASS` / `F_GETPROTECTIONCLASS` 回退。
   - 构建完成后自动恢复原始 `m0` 源码树并核对树哈希。

2. **SystemOS `dyld_shared_cache` 补丁 (`scripts/build_systemos_ro165.py`)**
   - 仅修改 `['09', '15', '25', '40', '54']` 5 个子缓存并生成 5 项 `desktop-trust-cache-ro165.bin`，保持 `.17` 未改动。

3. **驱动集合与 10 模块 TrustCache (`scripts/build_collection_ro165.py`)**
   - 应用 `drivers/sony/` 与 `drivers/patches/`（含 `QcomPMICRTC`、`QcomPMIC`、`QcomButtons`、`QcomUSB`、`SonyNativeDisplay`、`SonyRMIHID`、`QcomRPM`、`QcomSCM`）。
   - 链接 `kernelcache.m2-ro`，替换 10 模块 `trustcache.bin` 的第 5 模块，并经 `scripts/verify_integrated_policy.py` 与栈帧预算审计（`QcomGPU::submitNative` 链栈深与 `QcomUSB` 栈深检查）。

4. **24 GiB 持久化双系统 APFS (`scripts/build_apfs_ro165.py`)**
   - 生成 `ios18-dual-24g-ro165.apfs` 及 `.zst` 压缩包，应用 `Preferences.app` / `MultitaskingAndGesturesSettings.bundle` 资产修补、`DisplayAndBrightnessSettings.framework/*.ca` 符号链接及偏好预置。
   - 通过 `apfsck` 与 `scripts/verify_ro165.go` 回读验证。

5. **目标机分区下发与 UEFI 固件构建 (`scripts/provision_phone_linux.py` → `scripts/build_firmware_ro165.py`)**
   - `provision_phone_linux.py` 将 24 GiB 容器写入目标设备 `/data/xzpios/ios18-dual-24g.apfs`，只读测绘目标机实际 UFS 物理区段并生成设备专属的 `SonyFiles.h` 与 `SonyFixture.h`（不可跨机复用；见 `uefi/SonyProbe/SonyFiles.h.example`）。
   - 如需本地开机图标，参照 `uefi/SonyProbe/SonyBootLogoPixels.h.example` 从本地素材生成 `SonyBootLogoPixels.h`。
   - `build_firmware_ro165.py` 写入设备树 `SpmiIrq = {358, 1}`、`qcom,pmic-rtc` 与实测 UTC 偏移，编译 `uefi/SonyProbe/`，强制通过 QEMU 往返烟雾测试后再打包 `boot.img`（`image_top < 0x83200000`）。

6. **单次临时启动与回收 (`scripts/launch_ro165_linux.py`)**
   - 仅执行一次 `fastboot boot boot.img`（不写 `boot` 分区），经 Apple USB CDC 收集实时遥测并在 `loader_return_after=900` 自动返回 Android 后校验 `boot`/`FOTA`/`fixture` 哈希及 `pstore`。
