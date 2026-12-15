# XZPIOS `ro176u` GPU / Metal / 双系统状态报告（2026-12-14）

- **目标设备**：Sony Xperia XZ Premium（`SO-04J` / `G8141` / `MSM8998` / Adreno 540）
- **目标系统**：iOS 18.7.10（`22H374`）/ Darwin 24.6.0（`xnu-11417.140.69`）
- **运行方式**：单次临时 `fastboot boot boot.img`（`boot_partition_written=false`），`loader_return_after=900` 自动返回 Android 并保留 24 GiB 持久化 APFS 双系统容器
- **遥测收据**：[`evidence/ro176u-gpu-dualboot/ro176u-final-report.json`](../evidence/ro176u-gpu-dualboot/ro176u-final-report.json)

## 1. 本阶段交付内容

1. **Adreno 540 频率与 NoC 带宽提升（`uefi/SonyProbe/SonyGpuProviders.h`）**：
   - 将 GPU 工作点由 `596 MHz @ 968 mV` 提升至 `670 MHz @ 1,024 mV`（`Power={1, 670000048, 1024000, 0}`、`Roots` 与 `Supplies` root3 上限同步设为 `670067049`）。
   - 将 GPU NoC 交接配置更新为 `6.4 GB/s`（`avg=6400000000`）/ BIMC `1803.9 MHz` 峰值（`peak=14431200000`）。
2. **`QcomGPU` / `QcomMTL` 管线与 GMEM 优化**：
   - `QcomGPU` 集成选择性 GMEM tile-cull、`mov_px`、片上 BGRA RMW/spill 诊断、retained L2/L3 页表批处理，以及 `submitNative`（448 B）/ `retireJobs`（208 B）/ `finishJob`（496 B）栈帧预算控制（`panic_chain_sum=1152 B`）。
   - `QcomMTLDriver` 合入 Fix 1A（`MetalTexture.h` `minImageBytes` 对齐修正）与 Fix 12C（`MaxPipelinedQueueJobs=4`、`MaxCommandBufferOperations=2048`、`1ms` completion 唤醒、`SubmissionNotifiedErrorStatus`）。
3. **显示与触控驱动改进**：
   - `SonyNativeDisplay` 集成 MSM8998 命令模式 TearCheck 与双周期 TE 相位锁、direct async swap 隔离及电源状态重入保护。
   - `SonyRMIHID` 集成 `/dev/sony_touch_ctl` 注入通道与懒加载恢复逻辑。

## 2. `ro176u` 实机无值守验收与真机反馈摘要

- **`run_id`**：`631b41c63232431a80935e7c35f6ce1d`
- **`boot_sha256`**：`5c74c1d4e94bf044fbef05c3c449d7a7f64731691299e201ced42a3d35e6f95a`
- **内核集合 `collection_sha256`**：`8fa0dc99eb22d7a92fcf18ba837ebb0715110f31260ff0711811cb051b33a204`（10 模块 TrustCache：`5ec9004375a0099c1635964607aa7ff892a06ca4cd36439fedc446673c7821fa`）
- **`QcomMTLDriver` SHA-256**：`5de866d5cc3ab94732b35e7156fc3832b90def6bed0ecec5577ee328243d0555`（CDHash `24bfbeac9712105ab4a0e8601fda5623ca7d86d5`）
- **`metalctl` 验证**：
  - `--system info`：`Adreno 540 registry=4294967693 max-buffer=67108864 discovery=Metal.framework`，`rc=0`。
  - `--system gmem-test`：`GMEM_TEST passed`（水平/垂直 tile、clear/load、BGRA store、RGBA16F 只读采样与守卫对齐 BYPASS），`rc=0`。
  - `--system ca-render-probe 1080 1920 iosurface`：8 帧 `1080×1920` 全像素准确（`pixels_correct=2073600`，`unchanged=0`），`rc=0`。
  - `--system gmem-bgra-audit`：`bgra_rmw_clear`、`bgra_rmw_load`、`bgra_culled_partial` 均 `ok=1`；`multi_row_store_edge` (`tiled=1`) 仍报告 `mismatch before=4 after=4`，导致 `gmem_bgra_audit.ok=false`（`rc=1`）。
- **内核与存储安全**：
  - `gpu_clean=true`：`smmu_context_fault_hits=0`、`dma_quarantine_hits=0`、`m2c_stackshot_data_hits=0`、`usb_terminate_sync_hits=0`、`usb_thread_timed_out_hits=0`、`primary_clear_intent7_count=0`、`gpu_notification_malformed_hits=0`。
  - `storage_ok=true`、`hashes_intact=true`：自动返回 Android 后 `boot`、`FOTA` 与 `fixture` 哈希与启动前完全一致，`pstore` 成功解码 `423,584 B` 内核日志与 `12,752 B` 返回 PNG。
  - `stage-cpu-d/e/f` 末行计数：`dmafb=0`、`qblk=0/0/0/0`、`adef=0/0`、`gmem_p=1275`、`gmem_rmw=10702`、`mov_px=5949`、`edge=131/1110`。

## 3. 已知未解决实机问题（待后续阶段继续）

1. **未达稳定 60 Hz 流畅显示**：真机高负载滑动窗口期间 `SONY_CADENCE_METRICS` 下滑至 `fps10=101..103 real_fps10=101..103`（约 10 FPS，`gt50=51`）及多处 `stalls`，UI 手感仍明显达不到 60 Hz。
2. **控制中心渲染缺陷**：控制中心面板左上/右上边角存在渲染异常。
3. **设置页图标白色占位**：Settings 中部分图标仍显示为纯白色方块，需继续排查 `Assets.car` / 图标渲染路径。
4. **`multi_row_store_edge` 4 像素差异**：`metalctl --system gmem-bgra-audit` 的 `multi_row_store_edge` 测试仍差 4 像素（`before=4 after=4`）。
