/* SPDX-License-Identifier: BSD-2-Clause */
#ifndef SONY_USB_BOOT_LOG_FORMAT_H
#define SONY_USB_BOOT_LOG_FORMAT_H

#define SONY_USB_BOOT_LOG_PROPERTY "sony,uefi-boot-log"
#define SONY_USB_BOOT_LOG_SIGNATURE 0x4c425553u /* SUBL */
#define SONY_USB_BOOT_LOG_BYTES 32768u

typedef struct {
    unsigned signature;
    unsigned used;
    unsigned dropped;
    unsigned checksum;
    unsigned char bytes[SONY_USB_BOOT_LOG_BYTES];
} SonyUsbBootLogPacket;

static inline unsigned SonyUsbBootLogFNV(const unsigned char *bytes, unsigned length)
{
    unsigned value = 2166136261u;
    for (unsigned i = 0; i < length; ++i) value = (value ^ bytes[i]) * 16777619u;
    return value;
}

static inline int SonyUsbBootLogValid(const SonyUsbBootLogPacket *packet, unsigned size)
{
    return packet && size == sizeof(*packet) && packet->signature == SONY_USB_BOOT_LOG_SIGNATURE &&
        packet->used && packet->used <= SONY_USB_BOOT_LOG_BYTES &&
        packet->checksum == SonyUsbBootLogFNV(packet->bytes, packet->used);
}
#endif
