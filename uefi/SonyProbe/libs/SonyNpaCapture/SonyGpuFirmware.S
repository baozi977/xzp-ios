.section .rodata
.balign 16
.global gpu_zap_blob,gpu_zap_end
gpu_zap_blob:
.incbin "gpu-zap.bin"
gpu_zap_end:
.balign 16
.global gpu_firmware_blob,gpu_firmware_end
gpu_firmware_blob:
.incbin "gpu-firmware.bin"
gpu_firmware_end:
