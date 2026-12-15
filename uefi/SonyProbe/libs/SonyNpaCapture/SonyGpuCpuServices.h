// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include <Uefi.h>
#include <Protocol/Cpu.h>
#ifdef __cplusplus
extern "C" {
#endif
EFI_STATUS sony_gpu_cpu_services(EFI_BOOT_SERVICES *,EFI_CPU_ARCH_PROTOCOL **);
#ifdef __cplusplus
}
#endif
