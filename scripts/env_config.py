#!/usr/bin/env python3
"""Centralized environment & path configuration for XZPIOS build/test scripts."""
from __future__ import annotations

from dataclasses import dataclass
import os
from pathlib import Path
import shutil
import sys


REPO_ROOT = Path(__file__).resolve().parents[1]


def _env_path(key: str, default: Path) -> Path:
    val = os.environ.get(key, '').strip()
    return Path(val).expanduser().resolve() if val else default.resolve()


def _optional_path(key: str) -> Path | None:
    val = os.environ.get(key, '').strip()
    return Path(val).expanduser().resolve() if val else None


def _which_or_env(key: str, *candidates: str) -> str:
    val = os.environ.get(key, '').strip()
    if val:
        return val
    for c in candidates:
        found = shutil.which(c)
        if found:
            return found
    return candidates[0] if candidates else ''


@dataclass(frozen=True)
class Config:
    repo_root: Path
    work: Path
    upstreams: Path
    patched: Path
    artifacts: Path
    captures: Path
    tools: Path
    ios_sdk: Path | None
    ipsw_dmg: Path | None
    app_dmg: Path | None
    stock_boot: Path | None
    gpu_fw_dir: Path | None
    systemos_apfs: Path | None
    pid1_macho: Path | None
    native_kc: Path | None
    trustcache_dir: Path | None
    shell_overlay_dir: Path | None
    base_os_dmg: Path | None
    edk2_dir: Path
    edk2_msm8998_dir: Path
    edk_tools_path: Path
    mesa_dir: Path
    patched_sagit: Path
    patched_xnu: Path
    aarch64_gcc_prefix: str
    llvm_bin: str
    go_bin: str
    python: str
    adb: str
    fastboot: str
    adb_serial: str
    jobs: int
    compat_lib_dirs: tuple[str, ...]
    llvm23_host_bin: str
    llvm23_host_lib: str
    llvm23_host_inc: str

    @classmethod
    def from_env(cls) -> 'Config':
        repo_root = _env_path('XZPIOS_REPO', REPO_ROOT)
        work = _env_path('XZPIOS_WORK', repo_root / 'build-work')
        upstreams = _env_path('XZPIOS_UPSTREAMS', work / 'upstreams')
        patched = _env_path('XZPIOS_PATCHED', work / 'patched')
        artifacts = _env_path('XZPIOS_ARTIFACTS', work / 'artifacts')
        captures = _env_path('XZPIOS_CAPTURES', work / 'captures')
        tools = _env_path('XZPIOS_TOOLS', work / 'tools')
        default_edk2 = (upstreams / 'git/edk2') if (upstreams / 'git/edk2').is_dir() else (upstreams / 'edk2')
        edk2_dir = _env_path('XZPIOS_EDK2_DIR', default_edk2)
        edk2_msm = _env_path('XZPIOS_EDK2_MSM8998_DIR', patched / 'edk2-msm8998')
        edk_tools = _env_path('XZPIOS_EDK_TOOLS_PATH', edk2_dir / 'BaseTools')
        compat_raw = os.environ.get('XZPIOS_COMPAT_LIB_DIRS', '').strip()
        compat = tuple(p for p in compat_raw.split(os.pathsep) if p)
        return cls(
            repo_root=repo_root,
            work=work,
            upstreams=upstreams,
            patched=patched,
            artifacts=artifacts,
            captures=captures,
            tools=tools,
            ios_sdk=_optional_path('XZPIOS_IOS_SDK'),
            ipsw_dmg=_optional_path('XZPIOS_IPSW_DMG'),
            app_dmg=_optional_path('XZPIOS_APP_DMG'),
            stock_boot=_optional_path('XZPIOS_STOCK_BOOT'),
            gpu_fw_dir=_optional_path('XZPIOS_GPU_FW_DIR'),
            systemos_apfs=_optional_path('XZPIOS_SYSTEMOS_APFS'),
            pid1_macho=_optional_path('XZPIOS_PID1_MACHO'),
            native_kc=_optional_path('XZPIOS_NATIVE_KC'),
            trustcache_dir=_optional_path('XZPIOS_TRUSTCACHE_DIR'),
            shell_overlay_dir=_optional_path('XZPIOS_SHELL_OVERLAY_DIR'),
            base_os_dmg=_optional_path('XZPIOS_BASE_OS_DMG'),
            edk2_dir=edk2_dir,
            edk2_msm8998_dir=edk2_msm,
            edk_tools_path=edk_tools,
            mesa_dir=_env_path('XZPIOS_MESA_DIR', patched / 'mesa'),
            patched_sagit=_env_path('XZPIOS_PATCHED_SAGIT', patched / 'ios_sagit'),
            patched_xnu=_env_path('XZPIOS_PATCHED_XNU', patched / 'xnu'),
            aarch64_gcc_prefix=os.environ.get('XZPIOS_AARCH64_GCC_PREFIX', 'aarch64-linux-gnu-'),
            llvm_bin=os.environ.get('XZPIOS_LLVM_BIN', ''),
            go_bin=_which_or_env('XZPIOS_GO_BIN', 'go'),
            python=os.environ.get('XZPIOS_PYTHON', sys.executable),
            adb=_which_or_env('XZPIOS_ADB', 'adb'),
            fastboot=_which_or_env('XZPIOS_FASTBOOT', 'fastboot'),
            adb_serial=os.environ.get('XZPIOS_ADB_SERIAL', '<DEVICE_SERIAL>'),
            jobs=max(1, int(os.environ.get('XZPIOS_JOBS', os.cpu_count() or 4))),
            compat_lib_dirs=compat,
            llvm23_host_bin=os.environ.get('LLVM23_HOST_BIN', ''),
            llvm23_host_lib=os.environ.get('LLVM23_HOST_LIB', '/usr/lib/x86_64-linux-gnu'),
            llvm23_host_inc=os.environ.get('LLVM23_HOST_INC', '/usr/lib/llvm-23/include'),
        )

    def require_path(self, field_name: str, env_key: str) -> Path:
        val = getattr(self, field_name)
        if val is None or not Path(val).exists():
            raise FileNotFoundError(
                f'Required input missing for {env_key} (got {val!r}). '
                'Run `python3 scripts/check_inputs.py` and see DEPS.md.'
            )
        return Path(val)


CFG = Config.from_env()
