# XZPIOS — Sony Xperia XZ Premium (`SO-04J` / `G8141` / `MSM8998`) Dual-Boot iOS 18 Bring-Up

在未修改 Android `boot` 与 `FOTA` 分区、不丢失 Android 双系统环境的前提下，通过单次临时 `fastboot boot boot.img` 在 **Sony Xperia XZ Premium (`SO-04J` / `G8141`, Snapdragon 835 / Adreno 540)** 上运行 **iOS 18.7.10 (`22H374` / `xnu-11417.140.69`)**，启用持久化 24 GiB APFS 块存储与 Adreno 540 原生 Metal GPU，并在 `loader_return_after=900` 到期后自动恢复 Android。

当前仓库已同步至 **`ro176u`**（2026-12-14），并补齐此前缺失的上游依赖清单、UEFI 静态库源码、`go-apfs-v2` 离线源码、通用参数化脚本与 `ASan+UBSan` 宿主机测试套件。

## 当前实机状态（`ro176u`）

- **已验证通过**：
  - 持久化 24 GiB APFS 双系统读写正常（`boot_partition_written=false`，Android `boot`/`FOTA`/`fixture` 哈希前后一致，`storage_ok=true`）。
  - Adreno 540 @ 670 MHz / 1,024 mV（BIMC 1803.9 MHz / EBI 6.4 GB/s NoC）就绪，`gpu_clean=true`（0 SMMU 上下文异常、0 DMA 隔离报错、0 stackshot 泄漏）。
  - `metalctl --system gmem-test` 与 `--system ca-render-probe 1080 1920 iosurface`（8 帧 `1080×1920` 共 `16,588,800` 像素）逐像素通过。
  - SpringBoard、控制中心、通知中心、设置、App 切换器、触控（`/dev/sony_touch_ctl`）、实体按键与 `pstore` 自动回退采集完整跑通。
- **已知待解决问题（实机尚存在）**：
  - `metalctl --system gmem-bgra-audit` 中 `multi_row_store_edge` (`tiled=1`) 存在 4 像素差异（`before=4 after=4`，`rc=1`）。
  - 实际 UI 高负载切换下扫描输出帧率跌落至 ~10 FPS（`SONY_CADENCE_METRICS fps10=101..103 real_fps10=101..103`），未稳定达到真 60 Hz。
  - 控制中心顶角区域存在渲染破损，设置界面部分图标仍呈白色未渲染状态。

详细遥测记录与根因分析见 [`reports/RO176U-GPU-METAL-DUALBOOT-20261214.zh-CN.md`](reports/RO176U-GPU-METAL-DUALBOOT-20261214.zh-CN.md) 与 [`evidence/ro176u-gpu-dualboot/`](evidence/ro176u-gpu-dualboot/)。

## 依赖自洽性说明（修复 `ro165` 无法复现问题）

1. **完整锁定上游依赖**：[`upstreams.lock.json`](upstreams.lock.json) 与 [`DEPS.md`](DEPS.md) 明确锁定 `xnu-11417.140.69`、`MC-XiaoXiao/ios_sagit@898998cf`、`edk2-msm8998@ace27110` 及其 11 个子模块、`edk2@e7aac7fc`、`brotli@f4153a09`、`mesa-24.3.4@769e5146`、`UniXNU`、`HackiOS`、`apfsprogs` 及所有主机构建 tarball 与专有固件输入哈希。
2. **补丁可干净重放**：`kernel/patches/`（30 个补丁）、`drivers/patches/`（18 个 `ro176` 补丁，已并入 `GMEMDiagnostics.h` 与 JSON vtable 修复）与 `toolchain/patches/`（含 `ios_sagit-toolchain.patch` 与 `mesa-24.3.4-glibc-const.patch`）均基于非堆叠干净上游基线生成并校验 0 拒绝，且 `M2Expected.h` 默认零值不再阻断编译。
3. **补齐 SystemOS 离线修补链与源码化工具**：[`tools/systemos-patches/`](tools/systemos-patches/) 完整提供 `.09`/`.15`/`.25`/`.40`/`.54` 共享缓存修补逻辑、`services.py` 与 3 份 ARM64 `.S` 源码（`keybag_data_policy.S`、`keybag_aks_policy.S`、`onboarding_template_fallback.S`，由 LLVM 18 现场汇编，不再依赖硬编码机器码）；[`drivers/abi/`](drivers/abi/)、[`drivers/sony/tools/`](drivers/sony/tools/) 与 [`overlays/system/`](overlays/system/) 补齐 ABI 声明、`wallpaperctl.mm`/`sony_touch_monitor.cpp`/`sony_ui_control.mm` 及串口调试 LaunchDaemon 配置。
4. **内置已失效上游 `go-apfs-v2` 与全套 Go 工具**：由于原 `deploymenttheory/go-apfs-v2` 返回 HTTP 404，本仓库在 [`third_party/go-apfs-v2/`](third_party/go-apfs-v2/) 完整随附 MIT 源码及写支持补丁，并上传 [`tools/apfs-tool/`](tools/apfs-tool/)、[`tools/delta-ops/`](tools/delta-ops/) 与 [`tools/verify-apfs/`](tools/verify-apfs/)。
5. **移除 `.lib` 二进制，补齐 UEFI 与 GPU 编译器组装脚本**：[`uefi/SonyProbe/libs/`](uefi/SonyProbe/libs/) 包含全部 11 个 C/C++/ASM 源码单元及 `build_libs.py` 编译脚本；[`scripts/build_metal_compiler.py`](scripts/build_metal_compiler.py) 与 [`scripts/build_trustcache.py`](scripts/build_trustcache.py) 分别补齐 `QcomGPUCompiler.dylib`/`.air`/`.qmetallib` 与 10 模块 `trustcache.bin` 的首次全离线重建链路。
6. **消除私有环境硬编码与补齐专有校验**：全部脚本统一通过 [`scripts/env_config.py`](scripts/env_config.py) 读取环境变量（参考 [`scripts/env.example`](scripts/env.example)），并通过 [`scripts/check_inputs.py`](scripts/check_inputs.py) 对全部 7 大类用户自备专有文件做 SHA-256 校验。

## 快速开始（离线可立即验证部分）

```bash
# 1. 运行宿主机 ASan+UBSan 单元测试（不依赖 Apple IPSW/SDK 或手机）
python3 scripts/run_host_tests.py --standalone

# 2. 离线编译 Go APFS 工具链
for d in tools/apfs-tool tools/delta-ops tools/verify-apfs; do
  (cd "$d" && GOTOOLCHAIN=local go build ./...)
done

# 3. 拉取并校验开源上游、打补丁及运行全量测试（详见 BUILD.md）
python3 scripts/check_inputs.py
python3 scripts/fetch_upstreams.py
python3 scripts/apply_patches.py --upstreams-dir "$XZPIOS_UPSTREAMS" --patched-dir "$XZPIOS_PATCHED"
python3 scripts/run_host_tests.py --all --patched-sagit "$XZPIOS_PATCHED/ios_sagit"
```

## 许可证与专有声明

XZPIOS 原创代码采用 [MIT License](LICENSE)；上游派生代码、补丁、`Mesa 24.3.4`、`go-apfs-v2` 与 `apfsprogs` 等保留各自原始许可证，详见 [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md) 与 [`LICENSES/`](LICENSES/)。仓库不包含任何 Apple IPSW/SDK/`dyld_shared_cache`、高通专有固件二进制、机器密钥或设备专属头部数据。
