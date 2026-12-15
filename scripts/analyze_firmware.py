#!/usr/bin/env python3
"""Offline, standard-library-only analysis of previously acquired boot/FDT files.

Never invokes ADB, a shell, binaries from an image, or an image's init scripts.
Inputs are read without modification. Outputs are confined to RUN_DIR/analysis.
"""
from __future__ import annotations

import argparse
import gzip
import hashlib
import io
import json
import re
import struct
import sys
import zlib
from datetime import datetime, timedelta, timezone
from pathlib import Path

MAX_INPUT = 512 * 1024 * 1024
MAX_EXPANDED = 256 * 1024 * 1024
FDT_MAGIC = b"\xd0\x0d\xfe\xed"
SENSITIVE_PROPERTY = re.compile(
    r"serial|imei|meid|mac[-_]addr(?:ess)?|rng[-_]seed|kaslr[-_]seed|(?:^|[-_])secret",
    re.I,
)
MAC = re.compile(r"(?<![0-9a-f])(?:[0-9a-f]{2}[:-]){5}[0-9a-f]{2}(?![0-9a-f])", re.I)
IDENTIFIER_ARGUMENT = re.compile(
    r"\b((?:androidboot\.)?(?:serialno|serial_number|serial|imei|meid|"
    r"(?:wifi|bt)?mac(?:addr|address)?))=([^\s\x00]+)", re.I
)


def redact(value: str) -> str:
    value = IDENTIFIER_ARGUMENT.sub(lambda m: m.group(1) + "=<redacted>", value)
    return MAC.sub("<redacted-mac>", value)


def sha256(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def align(value: int, boundary: int) -> int:
    return (value + boundary - 1) // boundary * boundary


def cstring(data: bytes) -> str:
    return data.split(b"\0", 1)[0].decode("utf-8", "replace")


def read_input(path: Path) -> bytes:
    if path.stat().st_size > MAX_INPUT:
        raise ValueError(f"input exceeds {MAX_INPUT} bytes")
    return path.read_bytes()


def checked_span(data: bytes, offset: int, length: int, label: str) -> bytes:
    if offset < 0 or length < 0 or offset > len(data) or length > len(data) - offset:
        raise ValueError(f"{label}: range outside image (offset={offset}, size={length})")
    return data[offset:offset + length]


def gzip_member(data: bytes) -> tuple[bytes, bytes]:
    """Validate one gzip member including CRC; return output and following bytes."""
    dec = zlib.decompressobj(16 + zlib.MAX_WBITS)
    result = dec.decompress(data, MAX_EXPANDED + 1)
    if len(result) > MAX_EXPANDED or dec.unconsumed_tail:
        raise ValueError("gzip expansion exceeds analysis limit")
    if not dec.eof:
        raise ValueError("truncated or incomplete gzip member")
    return result, dec.unused_data


def cpio_inventory(data: bytes, recovery_metadata: bool = False) -> dict:
    """Read newc metadata only; do not extract or execute any archive members."""
    offset = 0
    names = []
    key_names = []
    magisk = []
    twrp = []
    recovery = []
    selected_files = []
    allowed_properties = {
        "ro.twrp.version", "ro.product.device", "ro.product.model", "ro.product.name",
        "ro.build.display.id", "ro.build.fingerprint", "ro.build.version.release",
        "ro.build.version.sdk", "ro.build.date", "ro.build.date.utc",
    }
    has_trailer = False
    while offset < len(data):
        if len(names) >= 200000:
            raise ValueError("cpio member limit exceeded")
        header = checked_span(data, offset, 110, "cpio header")
        if header[:6] not in (b"070701", b"070702"):
            raise ValueError(f"unsupported/invalid cpio magic at 0x{offset:x}")
        try:
            fields = [int(header[6 + 8 * i:14 + 8 * i], 16) for i in range(13)]
        except ValueError as exc:
            raise ValueError("invalid cpio hexadecimal field") from exc
        size, namesize = fields[6], fields[11]
        if not 1 <= namesize <= 4096:
            raise ValueError("invalid cpio member name length")
        raw_name = checked_span(data, offset + 110, namesize, "cpio name")
        if not raw_name.endswith(b"\0"):
            raise ValueError("unterminated cpio member name")
        name = raw_name[:-1].decode("utf-8", "replace")
        content_offset = align(offset + 110 + namesize, 4)
        checked_span(data, content_offset, size, "cpio content")
        offset = align(content_offset + size, 4)
        if name == "TRAILER!!!":
            has_trailer = True
            break
        names.append(name)
        lowered = name.lower().lstrip("./")
        # Default: filename evidence only. For FOTAKernel, inspect only the
        # explicitly allowed fstab/flags files and selected public properties.
        normalized = name[2:] if name.startswith("./") else name
        allowed_names = {"system/etc/recovery.fstab", "system/etc/twrp.flags", "prop.default", "default.prop"}
        if recovery_metadata and normalized in allowed_names and fields[1] & 0o170000 == 0o100000:
            file_result = {"name": normalized, "size": size}
            if size > 131072:
                file_result["error"] = "metadata file exceeds 128KiB limit"
            else:
                content = data[content_offset:content_offset + size]
                file_result["sha256"] = sha256(content)
                text = content.decode("utf-8", "replace")
                if normalized in {"prop.default", "default.prop"}:
                    properties = {}
                    for line in text.splitlines():
                        if "=" in line and not line.lstrip().startswith("#"):
                            key, value = line.split("=", 1)
                            if key.strip() in allowed_properties:
                                properties[key.strip()] = redact(value.strip())
                    file_result["selected_properties"] = properties
                else:
                    file_result["text"] = redact(text)
                    rows = []
                    for line in text.splitlines():
                        line = line.split("#", 1)[0].strip()
                        if not line:
                            continue
                        columns = line.split()
                        rows.append({"columns": [redact(c) for c in columns],
                                     "line": redact(line)})
                    file_result["entries"] = rows
            selected_files.append(file_result)
        if re.search(r"(?:^|/)(?:init(?:[./_-].*)?|default\.prop|prop\.default|"
                     r"fstab[^/]*|recovery[^/]*|twrp[^/]*|magisk[^/]*|"
                     r"\.backup|\.magisk)(?:/|$)", lowered):
            if len(key_names) < 160:
                key_names.append(redact(name))
        if "magisk" in lowered or lowered == ".backup/.magisk":
            magisk.append(redact(name))
        if "twrp" in lowered:
            twrp.append(redact(name))
        if lowered in ("sbin/recovery", "system/bin/recovery", "init.recovery.rc") or "/recovery" in lowered:
            recovery.append(redact(name))
    if not has_trailer:
        raise ValueError("cpio trailer missing")
    result = {
        "format": "newc", "member_count": len(names), "trailer_found": has_trailer,
        "key_member_names": key_names,
        "clues": {"magisk": magisk[:40], "twrp": twrp[:40], "recovery": recovery[:40]},
        "clue_limit": "Names are clues; they do not establish a working recovery or root implementation.",
        "archive_members_extracted": False,
    }
    if recovery_metadata:
        clues = []
        for file_result in selected_files:
            for row in file_result.get("entries", []):
                if any(c == "/recovery" for c in row["columns"]):
                    clues.append({"source_file": file_result["name"], "line": row["line"],
                                  "references_FOTAKernel": "FOTAKernel" in row["line"]})
        result["selected_recovery_metadata"] = {
            "source": "FOTAKernel.img ramdisk",
            "files": selected_files,
            "ro_twrp_version": next((f.get("selected_properties", {}).get("ro.twrp.version")
                                     for f in selected_files if "ro.twrp.version" in f.get("selected_properties", {})), None),
            "version_limit": "No ro.twrp.version means the exact TWRP version is not established. A build display ID or placeholder Android version is not a TWRP version.",
            "recovery_partition_mapping_clues": clues,
            "limit": "Static fstab/properties show intended mappings and claimed versions; no recovery startup or restore was tested.",
            "content_policy": "Only system/etc/recovery.fstab, system/etc/twrp.flags and allowlisted properties from prop.default/default.prop inspected. No key contents read or extracted.",
        }
    return result


def analyze_ramdisk(data: bytes, recovery_metadata: bool = False) -> dict:
    result = {"compressed_size": len(data), "sha256": sha256(data)}
    if not data:
        return {**result, "format": "empty"}
    try:
        if data.startswith(b"\x1f\x8b"):
            # Ramdisks may use concatenated gzip members. GzipFile validates CRC.
            with gzip.GzipFile(fileobj=io.BytesIO(data)) as stream:
                expanded = stream.read(MAX_EXPANDED + 1)
            if len(expanded) > MAX_EXPANDED:
                raise ValueError("ramdisk expansion exceeds analysis limit")
            result["compression"] = "gzip"
        elif data.startswith((b"070701", b"070702")):
            expanded = data
            result["compression"] = "none"
        else:
            return {**result, "format": "unrecognized or unsupported compression", "magic_hex": data[:16].hex()}
        result["expanded_size"] = len(expanded)
        result["inventory"] = cpio_inventory(expanded, recovery_metadata=recovery_metadata)
    except (ValueError, EOFError, OSError, zlib.error) as exc:
        result["error"] = redact(str(exc))
    return result


def parse_boot(data: bytes, recovery_metadata: bool = False) -> tuple[dict, bytes]:
    if data[:8] != b"ANDROID!":
        raise ValueError("Android boot magic missing; Sony ELF/other formats require a separate parser")
    checked_span(data, 0, 1632, "boot v0 header")
    fields = struct.unpack_from("<10I", data, 8)
    kernel_size, kernel_addr, ramdisk_size, ramdisk_addr, second_size, second_addr, tags_addr, page_size, version, os_version = fields
    if version not in (0, 1, 2):
        raise ValueError(f"unsupported boot header version {version}; do not interpret it as v0")
    header_min = (1632, 1648, 1660)[version]
    checked_span(data, 0, header_min, "boot header")
    if page_size < header_min or page_size > 65536 or page_size & (page_size - 1):
        raise ValueError(f"invalid boot image page size: {page_size}")
    kernel_offset = page_size
    ramdisk_offset = kernel_offset + align(kernel_size, page_size)
    second_offset = ramdisk_offset + align(ramdisk_size, page_size)
    after_second = second_offset + align(second_size, page_size)
    components = {}
    for name, offset, size, address in (
        ("kernel", kernel_offset, kernel_size, kernel_addr),
        ("ramdisk", ramdisk_offset, ramdisk_size, ramdisk_addr),
        ("second", second_offset, second_size, second_addr),
    ):
        chunk = checked_span(data, offset, size, name)
        components[name] = {"offset": offset, "offset_hex": hex(offset), "size": size,
                            "header_load_address": hex(address), "sha256": sha256(chunk)}
    if not kernel_size:
        raise ValueError("boot image has empty kernel")
    result = {
        "format": "Android boot image", "header_version": version,
        "header_minimum_bytes": header_min, "page_size": page_size,
        "image_size": len(data), "image_sha256": sha256(data),
        "board_name": redact(cstring(data[48:64])),
        "cmdline": redact(cstring(data[64:576]) + cstring(data[608:1632])),
        "tags_header_address": hex(tags_addr), "components": components,
        "address_limit": "Addresses are copied from this Android header, not validated XNU load addresses.",
    }
    os_num = os_version >> 11
    patch_num = os_version & 2047
    result["os_version"] = {
        "packed": hex(os_version),
        "version": f"{(os_num >> 14) & 127}.{(os_num >> 7) & 127}.{os_num & 127}" if os_num else None,
        "patch_level": f"{2000 + (patch_num >> 4):04d}-{patch_num & 15:02d}" if patch_num else None,
        "limit": "Header metadata need not equal the installed Android version.",
    }
    if version >= 1:
        dtbo_size, dtbo_offset, header_size = struct.unpack_from("<IQI", data, 1632)
        if header_size < header_min or header_size > page_size:
            raise ValueError(f"invalid v{version} declared header size {header_size}")
        result["header_size"] = header_size
        if dtbo_size:
            if dtbo_offset < after_second:
                raise ValueError("recovery DTBO overlaps earlier payloads")
            dtbo = checked_span(data, dtbo_offset, dtbo_size, "recovery_dtbo")
            components["recovery_dtbo"] = {"offset": dtbo_offset, "offset_hex": hex(dtbo_offset), "size": dtbo_size, "sha256": sha256(dtbo)}
            after_second = align(dtbo_offset + dtbo_size, page_size)
    if version >= 2:
        dtb_size, dtb_addr = struct.unpack_from("<IQ", data, 1648)
        dtb = checked_span(data, after_second, dtb_size, "dtb")
        components["dtb"] = {"offset": after_second, "offset_hex": hex(after_second),
                             "size": dtb_size, "header_load_address": hex(dtb_addr), "sha256": sha256(dtb)}
    result["ramdisk_analysis"] = analyze_ramdisk(data[ramdisk_offset:ramdisk_offset + ramdisk_size], recovery_metadata=recovery_metadata)
    return result, data[kernel_offset:kernel_offset + kernel_size]


def be_cells(data: bytes) -> list[int]:
    if len(data) % 4:
        raise ValueError("property is not an integral number of 32-bit cells")
    return list(struct.unpack(">" + "I" * (len(data) // 4), data)) if data else []


def cell_number(cells: list[int]) -> int:
    value = 0
    for cell in cells:
        value = (value << 32) | cell
    return value


def string_list(data: bytes) -> list[str]:
    if not data or not data.endswith(b"\0"):
        return []
    chunks = data[:-1].split(b"\0")
    try:
        values = [part.decode("utf-8", "strict") for part in chunks]
    except UnicodeDecodeError:
        return []
    return values if all(all(c.isprintable() or c in "\t\r\n" for c in s) for s in values) else []


def decode_property(name: str, data: bytes):
    if not data:
        return True
    strings = string_list(data)
    if strings and all(strings):
        text = [redact(s[:2048]) for s in strings[:32]]
        if sum(len(s) for s in strings) > 2048 or len(strings) > 32:
            return {"strings_preview": text, "bytes": len(data), "sha256": sha256(data)}
        return text[0] if len(text) == 1 else text
    if len(data) % 4 == 0 and len(data) <= 128:
        values = be_cells(data)
        return {"cells": values, "cells_hex": [hex(n) for n in values]}
    return {"bytes": len(data), "hex_preview": data[:64].hex(), "sha256": sha256(data)}


class Fdt:
    def __init__(self, data: bytes):
        if len(data) < 36 or data[:4] != FDT_MAGIC:
            raise ValueError("FDT magic/header missing")
        words = struct.unpack_from(">9I", data, 0)
        _, total, struct_off, strings_off, reserve_off, version, last_comp, boot_cpu, strings_size = words
        if version not in (16, 17) or last_comp > version or last_comp > 17:
            raise ValueError(f"unsupported/inconsistent FDT version {version}/{last_comp}")
        header_size = 40 if version >= 17 else 36
        if total < header_size or total > len(data):
            raise ValueError("invalid FDT total size")
        self.data = data[:total]
        if version >= 17:
            struct_size = struct.unpack_from(">I", data, 36)[0]
        else:
            struct_size = strings_off - struct_off if strings_off > struct_off else total - struct_off
        if struct_off % 4 or reserve_off % 8:
            raise ValueError("misaligned FDT section")
        for label, offset, size in (("structure", struct_off, struct_size), ("strings", strings_off, strings_size)):
            if offset < header_size:
                raise ValueError(f"FDT {label} overlaps header")
            checked_span(self.data, offset, size, f"FDT {label}")
        if max(struct_off, strings_off) < min(struct_off + struct_size, strings_off + strings_size):
            raise ValueError("FDT structure and strings overlap")
        if reserve_off < header_size or reserve_off >= total:
            raise ValueError("FDT memory reservation table outside image")
        self.header = {"total_size": total, "version": version, "last_compatible_version": last_comp,
                       "boot_cpuid_phys": hex(boot_cpu), "structure_offset": struct_off,
                       "structure_size": struct_size, "strings_offset": strings_off,
                       "strings_size": strings_size, "memory_reservation_offset": reserve_off,
                       "sha256": sha256(self.data)}
        self.reservations = []
        reserve_end = min([offset for offset in (struct_off, strings_off, total) if offset > reserve_off])
        cursor = reserve_off
        while cursor + 16 <= reserve_end:
            address, size = struct.unpack_from(">QQ", self.data, cursor)
            cursor += 16
            if not address and not size:
                break
            self.reservations.append({"physical_address": hex(address), "size": hex(size), "size_bytes": size})
        else:
            raise ValueError("FDT reservation table terminator missing/overlapping sections")
        self.nodes: dict[str, dict[str, bytes]] = {}
        strings = self.data[strings_off:strings_off + strings_size]
        cursor, end, stack, closed_root, ended = struct_off, struct_off + struct_size, [], False, False
        while cursor + 4 <= end:
            token = struct.unpack_from(">I", self.data, cursor)[0]
            cursor += 4
            if token == 1:
                zero = self.data.find(b"\0", cursor, end)
                if zero < 0 or zero - cursor > 4096:
                    raise ValueError("invalid FDT node name")
                name = self.data[cursor:zero].decode("ascii", "strict")
                cursor = align(zero + 1, 4)
                if "/" in name or len(stack) >= 128 or len(self.nodes) >= 250000:
                    raise ValueError("invalid FDT node name/depth/count")
                if not stack:
                    if self.nodes or closed_root or name:
                        raise ValueError("FDT must contain one unnamed root")
                    path = "/"
                else:
                    path = stack[-1].rstrip("/") + "/" + name
                if path in self.nodes:
                    raise ValueError("duplicate FDT node")
                self.nodes[path] = {}
                stack.append(path)
            elif token == 2:
                if not stack:
                    raise ValueError("unmatched FDT END_NODE")
                stack.pop()
                if not stack:
                    closed_root = True
            elif token == 3:
                if not stack or cursor + 8 > end:
                    raise ValueError("FDT property outside a node/truncated")
                length, name_off = struct.unpack_from(">II", self.data, cursor)
                cursor += 8
                if name_off >= len(strings):
                    raise ValueError("FDT property name offset outside strings")
                zero = strings.find(b"\0", name_off)
                if zero < 0:
                    raise ValueError("unterminated FDT property name")
                name = strings[name_off:zero].decode("ascii", "strict")
                if not name or length > end - cursor:
                    raise ValueError("invalid FDT property name/size")
                if name in self.nodes[stack[-1]]:
                    raise ValueError("duplicate FDT property")
                self.nodes[stack[-1]][name] = self.data[cursor:cursor + length]
                cursor = align(cursor + length, 4)
            elif token == 4:
                continue
            elif token == 9:
                if stack or not closed_root:
                    raise ValueError("FDT END before root closes")
                ended = True
                break
            else:
                raise ValueError(f"unknown FDT token {token} at 0x{cursor - 4:x}")
            if cursor > end:
                raise ValueError("FDT structure token exceeds declared section")
        if not ended:
            raise ValueError("FDT END token missing")
        self.header["node_count"] = len(self.nodes)

    @staticmethod
    def parent(path: str) -> str:
        return path.rsplit("/", 1)[0] or "/"

    def count(self, path: str, name: str, default: int) -> int:
        value = self.nodes.get(path, {}).get(name)
        if value is None:
            return default
        if len(value) != 4:
            raise ValueError(f"invalid {name} at {path}")
        count = struct.unpack(">I", value)[0]
        if count > 4:
            raise ValueError(f"unsupported {name}={count} at {path}")
        return count

    def translate(self, bus: str, address: int, size: int) -> int | None:
        while bus != "/":
            props = self.nodes.get(bus, {})
            parent = self.parent(bus)
            if "ranges" not in props:
                return None
            ranges = props["ranges"]
            if ranges:
                child_n = self.count(bus, "#address-cells", 2)
                parent_n = self.count(parent, "#address-cells", 2)
                size_n = self.count(bus, "#size-cells", 1)
                cells = be_cells(ranges)
                stride = child_n + parent_n + size_n
                if not stride or len(cells) % stride:
                    raise ValueError(f"invalid ranges at {bus}")
                mapped = None
                for i in range(0, len(cells), stride):
                    low = cell_number(cells[i:i + child_n])
                    target = cell_number(cells[i + child_n:i + child_n + parent_n])
                    span = cell_number(cells[i + child_n + parent_n:i + stride])
                    if low <= address and address + max(size, 1) <= low + span:
                        mapped = target + address - low
                        break
                if mapped is None:
                    return None
                address = mapped
            bus = parent
        return address

    def registers(self, path: str) -> list[dict]:
        props = self.nodes[path]
        if "reg" not in props or path == "/":
            return []
        parent = self.parent(path)
        address_n = self.count(parent, "#address-cells", 2)
        size_n = self.count(parent, "#size-cells", 1)
        cells = be_cells(props["reg"])
        stride = address_n + size_n
        if not stride or len(cells) % stride:
            raise ValueError(f"invalid reg cell layout at {path}")
        result = []
        for i in range(0, len(cells), stride):
            address = cell_number(cells[i:i + address_n])
            size = cell_number(cells[i + address_n:i + stride]) if size_n else 0
            entry = {"bus_address": hex(address), "parent_bus": parent}
            if size_n:
                entry.update(size=hex(size), size_bytes=size)
                physical = self.translate(parent, address, size)
                if physical is not None:
                    entry["physical_address"] = hex(physical)
            else:
                entry["address_meaning"] = "identifier (parent #size-cells=0), not a memory address"
            result.append(entry)
        return result

    def node_summary(self, path: str) -> dict:
        props = self.nodes[path]
        result = {"path": redact(path), "properties": {}}
        for name, data in props.items():
            if not SENSITIVE_PROPERTY.search(name):
                result["properties"][name] = decode_property(name, data)
        try:
            regs = self.registers(path)
            if regs:
                result["register_ranges"] = regs
        except ValueError as exc:
            result["register_decode_warning"] = str(exc)
        return result

    def hardware(self) -> dict:
        result = {
            "header": self.header, "root": self.node_summary("/"),
            "memory_reservation_table": self.reservations,
            "memory": [], "reserved_memory": [], "cpus": [], "gic": [],
            "timers": [], "psci": [], "display": [], "touch": [],
            "cpu_feature_measurement": {"id_aa64mmfr0_el1": None,
                "granule_16k": "not measured by this offline analysis",
                "limit": "Linux page configuration and /proc/cpuinfo cannot establish unsupported CPU granules."},
            "address_limit": "reg cells and translated physical addresses describe this DT only; no XNU load address is derived.",
            "privacy": "Serial, IMEI/MEID, MAC address and random-seed properties omitted; command-line identifiers redacted.",
        }
        if "/chosen" in self.nodes:
            result["chosen"] = self.node_summary("/chosen")
        for path, props in self.nodes.items():
            lowered = path.lower()
            compatible = " ".join(string_list(props.get("compatible", b""))).lower()
            device_type = cstring(props.get("device_type", b""))
            groups = []
            if device_type == "memory" or re.search(r"^/memory(?:@|$)", path):
                groups.append("memory")
            if path == "/reserved-memory" or path.startswith("/reserved-memory/"):
                groups.append("reserved_memory")
            if path == "/cpus" or (path.startswith("/cpus/") and device_type == "cpu"):
                groups.append("cpus")
            if "gic" in compatible or ("interrupt-controller" in props and "gic" in lowered):
                groups.append("gic")
            if "armv8-timer" in compatible or "arm,armv7-timer" in compatible or "arch_timer" in lowered:
                groups.append("timers")
            if "psci" in compatible or lowered == "/psci":
                groups.append("psci")
            if re.search(r"mdss|(?:^|[/,_-])dsi(?:[/,_@-]|$)|panel|framebuffer|simple-framebuffer", lowered + " " + compatible):
                groups.append("display")
            if re.search(r"touch|clearpad|synaptics|rmi4|focaltech|goodix|novatek", lowered + " " + compatible):
                groups.append("touch")
            if groups:
                summary = self.node_summary(path)
                for group in groups:
                    result[group].append(summary)
        return result


def scan_dtbs(data: bytes, label: str, out: Path) -> tuple[list[dict], list[str]]:
    matches, warnings, cursor, attempts = [], [], 0, 0
    while attempts < 256:
        offset = data.find(FDT_MAGIC, cursor)
        if offset < 0:
            break
        attempts += 1
        cursor = offset + 4
        try:
            tree = Fdt(data[offset:])
        except (ValueError, UnicodeError, struct.error):
            continue
        filename = f"{label}-0x{offset:x}.dtb"
        target = out / "extracted-dtbs" / filename
        target.parent.mkdir(exist_ok=True)
        target.write_bytes(tree.data)
        root = tree.nodes["/"]
        item = {"source_region": label, "offset_in_region": offset, "offset_hex": hex(offset),
                "file": str(target.relative_to(out)), "header": tree.header,
                "model": redact(cstring(root.get("model", b""))),
                "compatible": string_list(root.get("compatible", b""))}
        for key in ("qcom,msm-id", "qcom,board-id", "qcom,pmic-id"):
            if key in root:
                item[key] = decode_property(key, root[key])
        hardware_file = target.with_suffix(".hardware.json")
        write_json(hardware_file, tree.hardware())
        item["hardware_json"] = str(hardware_file.relative_to(out))
        matches.append(item)
        cursor = offset + len(tree.data)
    if attempts >= 256:
        warnings.append(f"{label}: FDT candidate scan reached 256-header limit")
    return matches, warnings


def analyze_kernel(kernel: bytes, label: str, out: Path) -> dict:
    result = {"size": len(kernel), "sha256": sha256(kernel), "dtbs": [], "warnings": []}
    raw_matches, warnings = scan_dtbs(kernel, label + "-kernel-raw", out)
    result["dtbs"].extend(raw_matches)
    result["warnings"].extend(warnings)
    string_region = kernel
    if kernel.startswith(b"\x1f\x8b"):
        result["compression"] = "gzip"
        try:
            expanded, tail = gzip_member(kernel)
            result["expanded_size"] = len(expanded)
            result["gzip_trailing_size"] = len(tail)
            string_region = expanded
            matches, warnings = scan_dtbs(expanded, label + "-kernel-inflated", out)
            result["dtbs"].extend(matches)
            result["warnings"].extend(warnings)
        except (ValueError, zlib.error) as exc:
            result["warnings"].append(str(exc))
    else:
        result["compression"] = "not gzip"
    if len(string_region) >= 64 and string_region[56:60] == b"ARM\x64":
        text_offset, image_size, flags = struct.unpack_from("<QQQ", string_region, 8)
        granule = (flags >> 1) & 3
        result["arm64_image_header"] = {
            "magic": "ARM\\x64", "text_offset": hex(text_offset), "image_size": image_size,
            "image_size_hex": hex(image_size), "flags": hex(flags),
            "endianness_flag": "big" if flags & 1 else "little",
            "kernel_page_size_flag": {0: "unspecified", 1: "4KiB", 2: "16KiB", 3: "64KiB"}[granule],
            "placement_flag_bit3": bool(flags & 8),
            "limit": "Linux Image protocol metadata; text_offset alone does not determine a physical load address or CPU granule capability.",
        }
    versions = re.findall(rb"Linux version [\x20-\x7e]{1,512}", string_region)
    result["linux_version_strings"] = [redact(cstring(v)) for v in versions[:8]]
    result["dtb_selection_limit"] = "Appended DTBs are candidates; only the acquired running FDT identifies the currently selected tree."
    return result


def analyze_config(data: bytes) -> dict:
    if data.startswith(b"\x1f\x8b"):
        raw, tail = gzip_member(data)
        if tail:
            raise ValueError("unexpected trailing bytes after kernel config gzip")
    else:
        raw = data
    text = raw.decode("utf-8", "strict")
    if "CONFIG_" not in text:
        raise ValueError("input does not resemble a Linux kernel configuration")
    wanted = re.compile(r"^(?:CONFIG_(?:ARM64(?:_[A-Z0-9_]+)?|PAGE_SIZE(?:_[A-Z0-9_]+)?|"
                        r"IKCONFIG(?:_PROC)?|LOCALVERSION(?:_AUTO)?|MACH_SONY_[A-Z0-9_]+|"
                        r"OF(?:_[A-Z0-9_]+)?|KALLSYMS(?:_[A-Z0-9_]+)?|MODULES|MODULE_UNLOAD|"
                        r"MODVERSIONS|MODULE_SIG(?:_[A-Z0-9_]+)?|STRICT_DEVMEM|DEVMEM|"
                        r"TOUCHSCREEN_[A-Z0-9_]+|MSM_KGSL|FB_MSM_[A-Z0-9_]+)=|"
                        r"# CONFIG_(?:ARM64_[A-Z0-9_]+|MODULES|MODULE_SIG(?:_[A-Z0-9_]+)?) is not set)")
    selected = [redact(line) for line in text.splitlines() if wanted.search(line)]
    return {"sha256": sha256(data), "uncompressed_sha256": sha256(raw),
            "selected_lines": selected,
            "limit": "ARM64_4K_PAGES describes this Linux build; it does not measure CPU 16K-granule support."}


def write_json(path: Path, value) -> None:
    path.write_text(json.dumps(value, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")


def report_text(result: dict) -> str:
    lines = ["# 本机启动镜像与设备树离线分析", "", f"生成时间（Asia/Hong_Kong）：{result['generated_at']}", "",
             "仅解析本地采集副本，未调用 ADB、执行镜像代码或写入手机。序列号和 MAC 等标识已从分析摘要脱敏。", "",
             "## Android 启动镜像", ""]
    for name, item in result["boot_images"].items():
        lines += [f"### {name}", ""]
        if "error" in item:
            lines += [f"解析失败：{item['error']}", ""]
            continue
        if item.get("classification") == "all-zero partition image":
            lines += [f"完整 {item['image_size']} 字节均为 0；没有可解析的启动镜像头。",
                      f"SHA-256：`{item['image_sha256']}`。不能把该分区视为已安装的可用恢复环境。", ""]
            continue
        lines += [f"- SHA-256：`{item['image_sha256']}`", f"- Header v{item['header_version']}；镜像页大小 {item['page_size']} 字节；镜像 {item['image_size']} 字节。",
                  f"- Header OS：{item['os_version']['version']}；补丁月：{item['os_version']['patch_level']}。此元数据可能与运行系统不同。",
                  f"- Header tags 地址：`{item['tags_header_address']}`。", f"- 命令行：`{item['cmdline']}`", "",
                  "| 组件 | 文件偏移 | 大小（字节） | Header 加载地址 |", "|---|---:|---:|---|"]
        for component, details in item["components"].items():
            lines.append(f"| {component} | {details['offset_hex']} | {details['size']} | {details.get('header_load_address', '—')} |")
        rd = item["ramdisk_analysis"]
        lines += ["", f"Ramdisk：{rd.get('compression', rd.get('format', '未知'))}；解压大小 {rd.get('expanded_size', '未取得')} 字节。"]
        if "error" in rd:
            lines += [f"Ramdisk 解析问题：{rd['error']}"]
        if "inventory" in rd:
            inv = rd["inventory"]
            lines += [f"CPIO 文件条目：{inv['member_count']}；条目清单仅列关键文件名，白名单恢复元数据另存（如有），未解包执行文件。",
                      "", "```text", *inv["key_member_names"], "```", "",
                      f"文件名线索：Magisk={bool(inv['clues']['magisk'])}；TWRP={bool(inv['clues']['twrp'])}；Recovery={bool(inv['clues']['recovery'])}。文件名不能证明恢复可用。"]
            metadata = inv.get("selected_recovery_metadata")
            if metadata:
                lines += ["", "恢复元数据见 recovery-metadata.json；本轮仅读取恢复配置和白名单属性。"]
                for file_info in metadata["files"]:
                    for key, value in file_info.get("selected_properties", {}).items():
                        lines.append(f"- `{file_info['name']}`：`{key}={value}`")
                for clue in metadata["recovery_partition_mapping_clues"]:
                    lines.append(f"- `{clue['source_file']}` 的恢复映射：`{clue['line']}`")
                lines.append(f"- `ro.twrp.version`：{metadata['ro_twrp_version'] or '白名单属性文件中未取得，具体 TWRP 版本未确认'}。")
                lines.append("以上为静态配置证据，未验证恢复入口或实际恢复能力。")
        ka = item.get("kernel_analysis", {})
        lines += ["", f"有效 DTB 候选：{len(ka.get('dtbs', []))}；候选硬件资料见对应 JSON。"]
        for version in ka.get("linux_version_strings", []):
            lines.append(f"- `{version}`")
        arm64 = ka.get("arm64_image_header")
        if arm64:
            lines += [f"- ARM64 Image：text_offset=`{arm64['text_offset']}`；image_size=`{arm64['image_size_hex']}`；flags=`{arm64['flags']}`；内核页大小标志={arm64['kernel_page_size_flag']}。",
                      "- Image 头的 text_offset 不足以确定实机物理加载地址。"]
        for warning in ka.get("warnings", []):
            lines.append(f"- 解析提示：{warning}")
        lines.append("")
    lines += ["## 正在运行的 FDT", ""]
    hardware = result.get("running_hardware")
    if not hardware:
        lines += ["未取得有效的 running.dtb；不能从镜像候选中自行认定当前设备树。", ""]
    elif "error" in hardware:
        lines += [f"解析失败：{hardware['error']}", ""]
    else:
        props = hardware["root"]["properties"]
        lines += [f"- Model：`{props.get('model', '未知')}`", f"- Compatible：`{props.get('compatible', '未知')}`",
                  f"- DTB SHA-256：`{hardware['header']['sha256']}`；节点数 {hardware['header']['node_count']}。", "",
                  "### 内存与保留区", "", "地址来自 DT 的 reg/ranges 或 FDT reservation table；未推导 XNU 载荷地址。", "",
                  "| 节点 | 总线地址 | 可确认的物理地址 | 大小（字节） |", "|---|---|---|---:|"]
        for group in ("memory", "reserved_memory"):
            for node in hardware[group]:
                for reg in node.get("register_ranges", []):
                    lines.append(f"| {node['path']} | {reg['bus_address']} | {reg.get('physical_address', '未能转换')} | {reg.get('size_bytes', '—')} |")
        for reservation in hardware["memory_reservation_table"]:
            lines.append(f"| FDT reservation table | — | {reservation['physical_address']} | {reservation['size_bytes']} |")
        lines += ["", "### 关键硬件节点", ""]
        for group in ("cpus", "gic", "timers", "psci", "display", "touch"):
            listed = hardware[group]
            if group in ("display", "touch"):
                listed = [n for n in listed if n["properties"].get("compatible") and "/pinctrl@" not in n["path"]]
                lines.append(f"**{group}：{len(listed)} 个有 compatible 的设备节点（完整相关节点 {len(hardware[group])} 个）。**")
            else:
                lines.append(f"**{group}：{len(listed)} 个节点。**")
            for node in listed[:20]:
                compatible = node["properties"].get("compatible", "")
                addresses = ", ".join(reg.get("physical_address", reg["bus_address"] + " (bus)") for reg in node.get("register_ranges", []))
                lines.append(f"- `{node['path']}`；compatible=`{compatible}`" + (f"；reg={addresses}" if addresses else ""))
            if len(listed) > 20:
                lines.append("- 其余节点见 running-hardware.json。")
            lines.append("")
    lines += ["## 页大小与已验证边界", "", "- 本脚本没有原始 ID_AA64MMFR0_EL1 读数，因此 CPU 的 16KiB 页粒度能力仍为未测量。",
              "- Android boot image 的 page_size 是镜像打包对齐粒度。Linux CONFIG_ARM64_4K_PAGES 是当前 Linux 配置；二者均不能证明 CPU 不支持 16KiB。",
              "- boot header 地址、DT 地址和上游构建示例均不自动成为可用的 XNU 加载地址。",
              "- Ramdisk 中存在 recovery/TWRP 文件不能证明可进入恢复环境或可恢复 Android。", ""]
    if result.get("kernel_config"):
        lines += ["## 当前 Linux 配置摘录", "", "```text", *result["kernel_config"].get("selected_lines", []), "```", ""]
        if "error" in result["kernel_config"]:
            lines += [result["kernel_config"]["error"], ""]
    if result["errors"]:
        lines += ["## 采集文件解析问题", "", *[f"- {s}" for s in result["errors"]], ""]
    lines += ["## 参考格式与候选源码", "", "具体 URL 与版本见 sources.json。候选源码谱系尚未证明与本机二进制精确匹配。", ""]
    return "\n".join(lines)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("run_dir", type=Path, help="directory containing artifacts/")
    args = parser.parse_args()
    run = args.run_dir.resolve()
    if not run.is_dir():
        parser.error("run_dir must be an existing directory")
    artifacts, out = run / "artifacts", run / "analysis"
    out.mkdir(exist_ok=True)
    result = {"generated_at": datetime.now(timezone(timedelta(hours=8))).isoformat(), "mode": "offline-local-read-only-inputs",
              "analyzer_sha256": sha256(Path(__file__).read_bytes()),
              "boot_images": {}, "errors": [], "missing_inputs": []}
    for name in ("boot.img", "recovery.img", "FOTAKernel.img"):
        path = artifacts / name
        if not path.is_file():
            result["missing_inputs"].append(name)
            continue
        try:
            data = read_input(path)
            if data and not any(data):
                item = {"classification": "all-zero partition image", "image_size": len(data),
                        "image_sha256": sha256(data), "limit": "No bootable recovery or kernel established by this partition image."}
                result["boot_images"][name] = item
                write_json(out / (path.stem + "-boot.json"), item)
                continue
            item, kernel = parse_boot(data, recovery_metadata=name == "FOTAKernel.img")
            item["kernel_analysis"] = analyze_kernel(kernel, path.stem, out)
            if "dtb" in item["components"] and item["components"]["dtb"]["size"]:
                dtb_section = item["components"]["dtb"]
                dtbs, warnings = scan_dtbs(data[dtb_section["offset"]:dtb_section["offset"] + dtb_section["size"]], path.stem + "-header-dtb", out)
                item["kernel_analysis"]["dtbs"].extend(dtbs)
                item["kernel_analysis"]["warnings"].extend(warnings)
            result["boot_images"][name] = item
            write_json(out / (path.stem + "-boot.json"), item)
            metadata = item["ramdisk_analysis"].get("inventory", {}).get("selected_recovery_metadata")
            if metadata:
                write_json(out / "recovery-metadata.json", metadata)
        except (ValueError, OSError, UnicodeError, struct.error) as exc:
            result["boot_images"][name] = {"error": redact(str(exc))}
            result["errors"].append(name + ": " + redact(str(exc)))
    dtb_path = artifacts / "running.dtb"
    if dtb_path.is_file():
        try:
            data = read_input(dtb_path)
            hardware = Fdt(data).hardware()
            hardware["input_file_size"] = len(data)
            result["running_hardware"] = hardware
            write_json(out / "running-hardware.json", hardware)
        except (ValueError, OSError, UnicodeError, struct.error) as exc:
            result["running_hardware"] = {"error": redact(str(exc))}
            result["errors"].append("running.dtb: " + redact(str(exc)))
    else:
        result["missing_inputs"].append("running.dtb")
    config_path = artifacts / "kernel-config.gz"
    if config_path.is_file():
        try:
            result["kernel_config"] = analyze_config(read_input(config_path))
            write_json(out / "kernel-config-summary.json", result["kernel_config"])
        except (ValueError, OSError, UnicodeError, zlib.error) as exc:
            result["kernel_config"] = {"error": redact(str(exc))}
            result["errors"].append("kernel-config.gz: " + redact(str(exc)))
    else:
        result["missing_inputs"].append("kernel-config.gz")
    sources = {
        "formats": [
            {"name": "AOSP boot image headers", "url": "https://source.android.com/docs/core/architecture/bootloader/boot-image-header"},
            {"name": "AOSP bootimg.h", "url": "https://android.googlesource.com/platform/system/tools/mkbootimg/+/refs/heads/main/include/bootimg/bootimg.h"},
            {"name": "Devicetree FDT format", "url": "https://devicetree-specification.readthedocs.io/en/stable/flattened-format.html"},
            {"name": "Linux initramfs/newc format", "url": "https://docs.kernel.org/driver-api/early-userspace/buffer-format.html"},
        ],
        "candidate_source_lineages": [
            {"repository": "whatawurst/android_kernel_sony_msm8998", "branch": "lineage-20", "commit": "3c398ab488c7f80082e36c26725eb69814e57872", "url": "https://github.com/whatawurst/android_kernel_sony_msm8998/tree/3c398ab488c7f80082e36c26725eb69814e57872", "status": "candidate; not proven an exact binary match"},
            {"repository": "whatawurst/android_device_sony_maple", "branch": "lineage-20", "commit": "cf782e99180b2d9b5b7d6c6f173e620b047a6acd", "url": "https://github.com/whatawurst/android_device_sony_maple/tree/cf782e99180b2d9b5b7d6c6f173e620b047a6acd", "status": "candidate; G8141 maple device configuration"},
            {"repository": "whatawurst/android_device_sony_yoshino-common", "branch": "lineage-20", "commit": "10bfcf75da44b1729dceff23b088714433b84cad", "url": "https://github.com/whatawurst/android_device_sony_yoshino-common/tree/10bfcf75da44b1729dceff23b088714433b84cad", "status": "candidate; platform boot layout reference"},
            {"repository": "rote66/kernel_sony_maple_docomo", "branch": "47.2.B.3.39", "commit": "4e916a4e2c72623108257fd17fa1d753b2c38658", "url": "https://github.com/rote66/kernel_sony_maple_docomo/tree/4e916a4e2c72623108257fd17fa1d753b2c38658", "status": "stock SO-04J hardware reference; not the current community kernel"},
        ],
    }
    write_json(out / "sources.json", sources)
    write_json(out / "firmware-analysis.json", result)
    (out / "FIRMWARE-ANALYSIS.zh-CN.md").write_text(report_text(result), encoding="utf-8")
    compact = {"analysis_dir": str(out), "boot_images": list(result["boot_images"]),
               "running_fdt_valid": bool(result.get("running_hardware")) and "error" not in result["running_hardware"],
               "errors": result["errors"], "missing_inputs": result["missing_inputs"]}
    print(json.dumps(compact, ensure_ascii=True))
    return 1 if result["errors"] else 0


if __name__ == "__main__":
    sys.exit(main())
