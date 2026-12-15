#!/usr/bin/env python3
"""Compile the four UEFI static libraries used by SonyProbe (.inf [Binaries.AARCH64]) from C/C++/ASM sources."""
from __future__ import annotations

import argparse
import hashlib
import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

EXPECTED_FIRMWARE = {
    "gpu-zap.bin": "4fad820d29d4ea81c06a31c0e944237e493436854632a8c3af71fc1a89005ea0",
    "gpu-firmware.bin": "dc2fc3d00aef4f29d579d54dba72e0cec2be88db308c138c968f37b7a74b6b2a",
}


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        while True:
            b = f.read(65536)
            if not b:
                break
            h.update(b)
    return h.hexdigest()


def run(cmd: list[str], env: dict[str, str] | None = None) -> None:
    subprocess.run(cmd, check=True, env=env, timeout=60)


def check_no_init_array(obj: Path, readelf: str, env: dict[str, str]) -> None:
    out = subprocess.check_output([readelf, "-S", str(obj)], env=env, text=True)
    for line in out.splitlines():
        assert ".init_array" not in line, f"Forbidden .init_array section in {obj.name}: {line}"


def main() -> int:
    ap = argparse.ArgumentParser(description="Build SonyProbe UEFI static libraries from source")
    ap.add_argument("--edk2-dir", type=Path, default=Path(os.environ.get("EDK2_DIR", "")),
                    help="Path to edk2 root containing MdePkg/Include and ArmPkg/Include")
    ap.add_argument("--sagit-dir", type=Path, default=Path(os.environ.get("XZPIOS_PATCHED_SAGIT", "")),
                    help="Path to patched ios_sagit tree containing boot/bridge and drivers/")
    ap.add_argument("--gpu-firmware-dir", type=Path, default=Path(os.environ.get("GPU_FIRMWARE_DIR", "")),
                    help="Directory holding user-supplied gpu-zap.bin and gpu-firmware.bin from SO-04J")
    ap.add_argument("--output-dir", type=Path, default=Path(__file__).resolve().parent.parent,
                    help="Destination directory for Sony*.lib (default: uefi/SonyProbe)")
    ap.add_argument("--clang", default=os.environ.get("UEFI_CLANG", "clang-18"),
                    help="Clang binary supporting --target=aarch64-none-elf")
    ap.add_argument("--ar", default=os.environ.get("UEFI_AR", "ar"),
                    help="Archiver binary (llvm-ar / ar)")
    ap.add_argument("--readelf", default=os.environ.get("UEFI_READELF", "readelf"),
                    help="readelf binary for .init_array check")
    ap.add_argument("--allow-stub-firmware", action="store_true",
                    help="Compile-test only: generate zeroed stub gpu-zap.bin/gpu-firmware.bin instead of device blobs")
    args = ap.parse_args()

    libs_dir = Path(__file__).resolve().parent
    if not (args.edk2_dir / "MdePkg/Include").is_dir():
        sys.exit(f"ERROR: --edk2-dir invalid ({args.edk2_dir}); missing MdePkg/Include. Set --edk2-dir or EDK2_DIR.")
    if not (args.sagit_dir / "boot/bridge").is_dir() or not (args.sagit_dir / "drivers/include").is_dir():
        sys.exit(f"ERROR: --sagit-dir invalid ({args.sagit_dir}); missing boot/bridge or drivers/include.")

    with tempfile.TemporaryDirectory(prefix="sonyprobe-libs-") as tmp_s:
        tmp = Path(tmp_s)
        fw_dir = args.gpu_firmware_dir
        if args.allow_stub_firmware:
            print("WARNING: --allow-stub-firmware enabled (CI/compile check only; NOT bootable on hardware!)", file=sys.stderr)
            fw_dir = tmp / "stub-fw"
            fw_dir.mkdir(parents=True, exist_ok=True)
            (fw_dir / "gpu-zap.bin").write_bytes(b"\x00" * 18404)
            (fw_dir / "gpu-firmware.bin").write_bytes(b"\x00" * 48312)
        else:
            if not fw_dir or not fw_dir.is_dir():
                sys.exit(
                    "ERROR: --gpu-firmware-dir (or GPU_FIRMWARE_DIR) is required.\n"
                    "Extract a540_zap.mdt/b* (merged into gpu-zap.bin) and a540_pm4/pfp (merged into gpu-firmware.bin)\n"
                    "from your own SO-04J /vendor/firmware, or pass --allow-stub-firmware for compile-only CI."
                )
            for fname, want in EXPECTED_FIRMWARE.items():
                p = fw_dir / fname
                if not p.is_file():
                    sys.exit(f"ERROR: Missing {p}")
                got = sha256_file(p)
                if got != want:
                    sys.exit(f"ERROR: {fname} SHA-256 mismatch: got {got}, expected {want}")

        # Build isolated relative stage tree so `../../drivers/...` includes resolve against patched sagit
        stage = tmp / "stage-tree"
        (stage / "boot/bridge").mkdir(parents=True)
        shutil.copytree(args.sagit_dir / "drivers", stage / "drivers", symlinks=True)
        for f in (args.sagit_dir / "boot/bridge").glob("*.h"):
            shutil.copy2(f, stage / "boot/bridge" / f.name)
        if (libs_dir / "SonyNpaCapture/RPMBusHandoffReader.h").exists():
            shutil.copy2(libs_dir / "SonyNpaCapture/RPMBusHandoffReader.h", stage / "drivers/power/QcomRPM/RPMBusHandoffReader.h")
        shutil.copytree(libs_dir / "osm/QcomOSM", stage / "boot/osm/QcomOSM", dirs_exist_ok=True)
        for ov_h in (libs_dir / "SonyNpaCapture").glob("*.h"):
            if (stage / "boot/bridge" / ov_h.name).exists():
                shutil.copy2(ov_h, stage / "boot/bridge" / ov_h.name)

        obj_dir = tmp / "obj"
        obj_dir.mkdir()
        edk_inc = args.edk2_dir / "MdePkg/Include"
        arm_inc = args.edk2_dir / "ArmPkg/Include"
        common_flags = [
            args.clang,
            "--target=aarch64-none-elf",
            "-ffreestanding",
            "-fno-builtin",
            "-fno-stack-protector",
            "-fno-asynchronous-unwind-tables",
            "-mstrict-align",
            "-mgeneral-regs-only",
            "-ffixed-x18",
            "-fshort-wchar",
            "-O2",
            "-Wall",
            "-Wextra",
            "-Werror",
        ]
        edk_incs = [
            f"-I{edk_inc}",
            f"-I{edk_inc / 'AArch64'}",
            f"-I{arm_inc}",
            f"-I{stage / 'drivers/include'}",
        ]
        cpp_flags = ["-std=c++17", "-fno-exceptions", "-fno-rtti"]
        env = dict(os.environ)

        def compile_unit(src: Path, dest_obj: Path, extra_flags: list[str], extra_incs: list[str], copy_to_bridge: bool = False) -> Path:
            target_src = src
            if copy_to_bridge:
                target_src = stage / "boot/bridge" / src.name
                shutil.copy2(src, target_src)
            lang = cpp_flags if src.suffix == ".cpp" else ([] if src.suffix == ".S" else ["-std=c11"])
            run(common_flags + lang + extra_flags + extra_incs + edk_incs + ["-c", str(target_src), "-o", str(dest_obj)], env=env)
            if src.suffix != ".S":
                check_no_init_array(dest_obj, args.readelf, env)
            return dest_obj

        args.output_dir.mkdir(parents=True, exist_ok=True)

        # 1. SonyFreshDisplay.lib
        fd_dir = libs_dir / "SonyFreshDisplay"
        fd_incs = [f"-I{fd_dir}", f"-I{stage / 'boot/bridge'}"]
        fd_objs = [
            compile_unit(fd_dir / "display_smmu.cpp", obj_dir / "display_smmu.sony.o", [], fd_incs, copy_to_bridge=True),
            compile_unit(fd_dir / "SonyDisplayClockRuntime.cpp", obj_dir / "SonyDisplayClockRuntime.o", [], fd_incs),
        ]
        out_fd = args.output_dir / "SonyFreshDisplay.lib"
        out_fd.unlink(missing_ok=True)
        run([args.ar, "rcsD", str(out_fd), *map(str, fd_objs)], env=env)

        # 2. SonyNpaCapture.lib
        npa_dir = libs_dir / "SonyNpaCapture"
        npa_incs = [
            f"-I{npa_dir}",
            f"-I{stage / 'boot/bridge'}",
            f"-I{stage / 'drivers/power/QcomRPM'}",
        ]
        npa_defs = ["-D" + k + "=1" for k in (
            "BRIDGE_GPU_HANDOFF", "BRIDGE_GPU_ZAP", "BRIDGE_GPU_FIRMWARE",
            "BRIDGE_GPU_SMMU_INIT", "BRIDGE_GPU_COLD_START",
        )]
        npa_objs = [
            compile_unit(npa_dir / "gpu_handoff.ro146.cpp", obj_dir / "gpu_handoff.ro146.o", npa_defs, npa_incs, copy_to_bridge=True),
            compile_unit(npa_dir / "SonyGpuCpuServices.c", obj_dir / "SonyGpuCpuServices.final.o", npa_defs, npa_incs),
            compile_unit(npa_dir / "SonyGpuBridgeGlue.c", obj_dir / "SonyGpuBridgeGlue.final.o", npa_defs, npa_incs),
            compile_unit(npa_dir / "SonyNpaCapture.channel.cpp", obj_dir / "SonyNpaCapture.channel.final.o", npa_defs, npa_incs),
            compile_unit(npa_dir / "SonyGlinkCapture.find.cpp", obj_dir / "SonyGlinkCapture.find.final.o", npa_defs, npa_incs),
            compile_unit(npa_dir / "SonyResidentRPMFence.cpp", obj_dir / "SonyResidentRPMFence.final.o", npa_defs, npa_incs),
            compile_unit(npa_dir / "SonyGpuFirmware.S", obj_dir / "SonyGpuFirmware.final.o", [f"-Wa,-I,{fw_dir}"], npa_incs),
        ]
        out_npa = args.output_dir / "SonyNpaCapture.lib"
        out_npa.unlink(missing_ok=True)
        run([args.ar, "rcsD", str(out_npa), *map(str, npa_objs)], env=env)

        # 3. SonyOsmBridge.lib
        osm_dir = libs_dir / "SonyOsmBridge"
        for ov_h in osm_dir.glob("*.h"):
            if (stage / "boot/bridge" / ov_h.name).exists():
                shutil.copy2(ov_h, stage / "boot/bridge" / ov_h.name)
        osm_incs = [f"-I{osm_dir}", f"-I{stage / 'boot/bridge'}", f"-I{libs_dir}" ]
        osm_objs = [
            compile_unit(osm_dir / "SonyOsmBridge.cpp", obj_dir / "SonyOsmBridge.o", ["-fno-threadsafe-statics"], osm_incs, copy_to_bridge=True),
        ]
        out_osm = args.output_dir / "SonyOsmBridge.lib"
        out_osm.unlink(missing_ok=True)
        run([args.ar, "rcsD", str(out_osm), *map(str, osm_objs)], env=env)

        # 4. SonyProbeWatchdog.lib
        wd_dir = libs_dir / "SonyProbeWatchdog"
        wd_objs = [
            compile_unit(wd_dir / "SonyPasWatchdogModule.c", obj_dir / "SonyPasWatchdogModule.o", [], [f"-I{wd_dir}"]),
        ]
        out_wd = args.output_dir / "SonyProbeWatchdog.lib"
        out_wd.unlink(missing_ok=True)
        run([args.ar, "rcsD", str(out_wd), *map(str, wd_objs)], env=env)

        for lib in (out_fd, out_npa, out_osm, out_wd):
            print(f"BUILT {lib.name}: {lib.stat().st_size} B sha256={sha256_file(lib)[:16]}...")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
