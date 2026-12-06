# XZPIOS

Sony Xperia XZ Premium (`SO-04J` / `MSM8998` / Snapdragon 835) 原生 **XNU 24.6.0 (`xnu-11417.140.69`) + iOS 18.7.10 (`22H374`)** 持久化双系统移植源码仓（当前里程碑：`ro165`）。

本仓库仅发布开源自研代码、相对上游的统一补丁、构建/校验脚本与脱敏实机验收收据，不包含 Apple 二进制、IPSW、SDK、`dyld_shared_cache` 或设备专属分区表。

---

## 当前实机进展（`ro144` → `ro165`）

通过单次临时 `fastboot boot`（不刷写 Android `boot` / `FOTA` 分区）引导自定义 EDK2 `SonyProbe` UEFI，再接管硬件并启动原生 XNU 24.6 与 `/data/xzpios/ios18-dual-24g.apfs` 24 GiB 持久化双系统镜像；定时到期或异常触发后自动回退至 Android 并保全 `pstore` 日志。

| 子系统 | 状态 | 实机验证依据 |
|---|---|---|
| **CPU / SMP / 调度** | 已验证 | 8 核 Kryo 280 (`cpus=8`) + XNU Clutch 调度器稳定运行，`ro165` 900s 实机运行 `passed=true` |
| **UFS / 24 GiB 持久化 APFS 双系统** | 已验证 | 原生 `redwood_ufshc` 读写 `/data/xzpios/ios18-dual-24g.apfs`（25,769,803,776 B，227 extents，`apfsck` 通过），`persist_proof=1` |
| **Adreno 540 原生 Metal GPU** | 已验证 | `ro144` 通过系统/显式设备发现、blit/fence/shader/render/IOSurface 与 1080×1920 8 帧 CoreAnimation 离屏全像素（16,588,800 像素）校验；`ro165` `metalctl` 实时就绪 (`Adreno 540`, `registry=4294967679`) |
| **显示与触摸** | 已验证 | 1080×1920 原生扫描输出 (`SonyNativeDisplay`) + Synaptics RMI4 触摸 (`SonyRMIHID`) |
| **SpringBoard 桌面与系统服务** | 已验证 | `ro165` 35 个应用就绪 (`mig=1`, `apps=35`, `281.9s`)；`SonyAksLabState` 实机拦截 `transparencyd` (`selector=7 -> status=4`)；`SystemOS` `.09` 补丁与 10 模块 TrustCache 加载 |
| **PMIC RTC 与实体按键 HID** | 已验证 | `QcomPMICRTC` 实机挂起真实壁钟（`IORTC wait timed out=0`）；`QcomSPMI` 电平触发 (`{358, 1}`) + `QcomPMIC`（11 中断源 / 3 按键）+ `QcomButtons` 实机记录 56 条原生 HID 事件（Power `0x1` / Vol+ `0x2` / Vol- `0x4`） |
| **USB CDC 调试控制台** | 已验证 | `/dev/ttyACM0` 双向控制台 `pong2` 握手通过，`usb_terminate_sync_hits=0`、`usb_thread_timed_out_hits=0` |
| **受控返回 Android** | 已验证 | `boot_partition_written=false`，返回前后 Android `boot` / `FOTA` / `fixture` SHA-256 严格一致，`pstore` / `kernel-log` / `return-frame.png` 完整回收 |
| **音频 / Wi-Fi / 蓝牙 / 基带 / 相机** | 未完成 | 尚未接入对应驱动 |

详细里程碑技术说明见 [reports/RO165-IOS18-DUALBOOT-STATUS-20261202.zh-CN.md](reports/RO165-IOS18-DUALBOOT-STATUS-20261202.zh-CN.md)，脱敏收据见：
- `ro144` 原生 Metal GPU 验收：[evidence/ro144-metal-gpu/gpu-acceptance.json](evidence/ro144-metal-gpu/gpu-acceptance.json)
- `ro165` 双系统全链路验收：[evidence/ro165-dualboot/verified-result.json](evidence/ro165-dualboot/verified-result.json)

---

## 仓库结构

| 目录 | 内容 |
|---|---|
| `kernel/sony/` | 自研 XNU 平台模块（`redwood_ufshc`、`sony_m1_return`、`sony_boot_record`、`sony_watchdog_core`、`sony_m2_readprobe`、`SonyAksLabState` 等） |
| `kernel/patches/` | 相对 `xnu-11417.140.69` / `m0` 基线的 16 个内核统一补丁（含非 `MNT_CPROTECT` 下 `F_SETPROTECTIONCLASS` 回退、`pe_serial` CDC 输出、8 核 SMP/Clutch 等） |
| `kernel/tests/` | 内核逻辑宿主单元测试（`test_sony_aks_lab_state.cpp`、`test_retained_aks_log.c`） |
| `drivers/sony/` | Sony 专属 IOKit 驱动源码与头文件（`SonyNativeDisplay`、`SonyRMIHID`、`SonyUFSImage`、`QcomUSB` 控制台、`QcomRPM` / `QcomSCM` 交接） |
| `drivers/patches/` | 相对 MSM8998 基线的 35 个驱动统一补丁（含 `ro165` 的 `QcomPMICRTC`、`QcomPMIC`、`QcomButtons` 与 `QcomUSB`/`SonyNativeDisplay`/`SonyRMIHID`/`QcomRPM`/`QcomSCM`） |
| `drivers/tests/` | 驱动协议与边界条件宿主单元测试 |
| `uefi/SonyProbe/` | EDK2 `SonyProbe` 引导固件源码（含 `XnuBoot.h`、`SonyUsbRetainedTree.h`、`ResidentApp.c`、`UniXNU` 菜单与占位模板） |
| `uefi/tools/` | UEFI/AUX 传输解码、内存布局审计与 QEMU 证据解析工具 |
| `scripts/` | `ro165` 六阶段构建、APFS 校验、手机下发与实机单次启动回收脚本（路径已脱敏为 `/opt/xzpios-lab` 与 `/opt/xzpios`） |
| `reports/` | 阶段里程碑技术报告 |
| `evidence/` | 脱敏 JSON 验收收据 |

---

## 构建与复现

完整六阶段构建与依赖说明见 [BUILD.md](BUILD.md)，上游依赖版本见 [upstreams.lock.json](upstreams.lock.json)。

## 许可

XZPIOS 原创代码采用 [MIT License](LICENSE)；上游派生代码与补丁保留各自原始许可证，详见 [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md) 与 `LICENSES/`。
