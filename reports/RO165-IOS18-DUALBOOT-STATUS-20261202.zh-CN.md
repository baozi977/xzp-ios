# XZPIOS `ro165` 里程碑状态报告（2026-12-02）

- **目标设备**：Sony Xperia XZ Premium (`SO-04J` / `MSM8998`)
- **目标系统**：iOS 18.7.10 (`22H374`) / Darwin 24.6.0 (`xnu-11417.140.69`)
- **运行方式**：单次临时 `fastboot boot`，不刷写 Android `boot` / `FOTA` 分区，`loader_return_after=900` 自动返回 Android

## 1. 关键里程碑回顾：`ro144` 原生 Metal GPU 验收

- `run_id`：`3f0bed8577934774b3ee54b8ca89b55f`
- `boot_sha256`：`ba6bc95c24651abc0c345a739c82469c179052b0d5aede6399dfc477251fb310`
- 修正设备树中断触发类型为高电平后，系统与显式 Metal 均识别同一 Adreno 540（`registry=4294967704`）。
- 6 项硬件基础测试（blit / fence / shader / render state / IOSurface / small CA）与 `1080×1920` 8 帧 CoreAnimation 离屏全像素（`16,588,800` 像素，shader 提交 `58 -> 74`，0 错误）全部通过。
- 脱敏收据见 [evidence/ro144-metal-gpu/gpu-acceptance.json](../evidence/ro144-metal-gpu/gpu-acceptance.json)。

## 2. `ro165` 持久化双系统与五项定向修复

`ro165` 在 24 GiB 持久化 APFS 双系统基线上一次性整合五项问题修复：

1. **键盘卡死与系统高负载**：
   - 在 `kernel/sony/SonyAksLabState.inc` 允许 `sony_m2_persist=1` 下响应实验室 AKS 状态；在 `SystemOS` `.09` 补丁对应入口（`trustcache_entries=5`，`.17` 未改动）。
   - 实机 CDC 命中：`SONY_AKS_LAB_STATE caller=transparencyd selector=7 handle=0 status=4`。
2. **音量键与截屏快捷键无响应**：
   - `uefi/SonyProbe/SonyUsbRetainedTree.h` 将 `SpmiIrq` 修正为电平触发 `{358, 1}`，并注入 `qcom,pmic-rtc` 与实测 `qcom,pmic-rtc-utc-offset=1767456576`。
   - 更新 `QcomPMICRTC`、`QcomPMIC`（中断排空日志）与 `QcomButtons`（HID 输入事件日志）。
   - 实机内核日志确认：`QcomPMICRTC: IORTC ready`（`IORTC wait timed out=0`）、`QcomPMIC: interrupt domain ready (11 sources, 3 buttons)`、`QcomButtons` 共记录 56 条原生 HID 日志，实测覆盖电源键 `0x1`、音量加 `0x2`、音量减 `0x4` 及组合按压。
3. **设置应用图标缺失**：
   - 在 `build_apfs_ro165.py` 中对 `Preferences.app/Assets.car` 与 `MultitaskingAndGesturesSettings.bundle/Assets.car` 执行 BOM `idiom=2 -> 0` 调整，补齐 `Preferences.app/AppIcon60x60@3x.png` 与 20 个 `DisplayAndBrightnessSettings.framework/*.ca` 符号链接，经 `apfsck` 与 `verify_ro165.go` 回读确认。
4. **后台卡片空白**：
   - `kernel/patches/kern_descrip.c.patch` 为 `sony_m2_persist=1` 下的非 `MNT_CPROTECT` 挂载点提供 `F_SETPROTECTIONCLASS` / `F_GETPROTECTIONCLASS` 回退，消除 `SplashBoard` 快照 0 字节写入失败。
5. **短信应用弹窗死循环**：
   - 在 `com.apple.MobileSMS.plist` 预置 13 项 `ChatKit` 引导完成键，不修改 `.05` 子缓存。

## 3. `ro165` 产物与实机验收摘要

- **run_id**：`0f19ecee84394ad7a7a3be33e8b4f10a`
- **内核 SHA-256**：`b346ff6b1cf0d94e147e5cb8b6ef341eb4bf6ba573ae9d69c187d2f97f392ff2`
- **SystemOS 衍生 SHA-256**：`4e4d86ba99206e70dc047ac3864d9139f6791b6bff7f07d71b75394b821acb73`
- **驱动集合 SHA-256**：`06ddffef68ed6fab5771a30b5eb8084adc054676a6caea2b3533b035dc0b0a9e`（10 模块 TrustCache：`656c93e89765ba5ae67cb2de8d35b15c9ffda16f2873d22cee362243290b0b55`）
- **24 GiB APFS SHA-256**：`e27681a623333ea7343a3230de9c771ccf56834e9db234f1d7833a4cef43f88c`（`25,769,803,776` B，`apfsck_passed=true`）
- **UEFI `boot.img` SHA-256**：`39a03a53c3001e557f3d903b7fc57aea4d120c19471b7a3a6340ce98b4f458b8`（`image_end=0x827a7750`，`qemu_passed=true`）
- **实机运行结果**：`passed=true`，`boot_partition_written=false`，`apps=35`，`mig=1`，`elapsed=281.9s`，`metalctl` Adreno 540 就绪；900s 自动返回 Android 后 `boot` / `FOTA` / `fixture` 哈希前后一致，`pstore`、`kernel-log` 与 `return-frame.png` 完整保存。
- 脱敏收据见 [evidence/ro165-dualboot/verified-result.json](../evidence/ro165-dualboot/verified-result.json)。
