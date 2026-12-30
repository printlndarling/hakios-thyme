#!/usr/bin/env python3
"""On-device firmware extractor, integrity checker, and panel preflight for Xiaomi Mi 10S (thyme)."""

from __future__ import annotations

import argparse
import json
import os
import re
import subprocess
import sys
from pathlib import Path
from typing import Any

REPO_ROOT = Path(__file__).resolve().parent.parent

PANEL_TOKEN_RE = re.compile(r"(?:msm_drm\.dsi_display0|mdss_mdp\.panel)=([^\s]+)")

# Exact required firmware files and patterns consumed by userland/build.sh.
FW_MANIFEST: dict[str, dict[str, Any]] = {
    "fw-gpu": {
        "required": ("a650_gmu.bin", "a650_sqe.fw", "a650_zap.mdt"),
        "globs": ("a650_zap.b*",),
        "sources": ("/vendor/firmware",),
    },
    "fw-wifi": {
        "required": ("qca6390/amss20.bin", "qca6390/bd_j2s.elf"),
        "globs": (),
        "sources": ("/vendor/firmware_mnt/image", "/vendor/firmware/wlan/qca_cld"),
    },
    "fw-bluetooth": {
        "required": ("htbtfw20.tlv", "htnv20.bin"),
        "globs": (),
        "sources": ("/vendor/bt_firmware/image", "/vendor/firmware"),
    },
    "fw-audio": {
        "required": ("adsp.mdt",),
        "globs": ("adsp.b[0-9][0-9]", "acdbdata/*"),
        "sources": ("/vendor/firmware_mnt/image", "/vendor/etc/acdbdata"),
    },
    "fw-slpi": {
        "required": ("slpi.mdt",),
        "globs": ("slpi.b[0-9][0-9]",),
        "sources": ("/vendor/firmware_mnt/image",),
    },
    "fw-sensors": {
        "required": ("adsp/fastrpc_shell_2",),
        "globs": ("config/*.json",),
        "sources": ("/vendor/dsp", "/vendor/etc/sensors/config", "/mnt/vendor/persist/sensors"),
    },
    "fw-haptic": {
        "required": ("aw8697_haptic.bin",),
        "globs": (),
        "sources": ("/vendor/firmware",),
    },
    "fw-camera": {
        "required": (
            "com.qti.sensormodule.umi_semco_s5khmx.bin",
            "com.qti.sensormodule.umi_sunny_s5k3t2.bin",
        ),
        "globs": (),
        "sources": ("/vendor/lib64/camera",),
    },
    "fw-modem-sdx55m": {
        "required": ("sbl1.mbn", "apps.mbn", "qdsp6sw.mbn"),
        "globs": (),
        "sources": ("/vendor/firmware_mnt/image",),
    },
}


def parse_panel_recommendation(cmdline: str, panel_info: str = "") -> dict[str, Any]:
    """Identify thyme OLED panel batch from /proc/cmdline or Android 12/13 panel_info sysfs."""
    match = PANEL_TOKEN_RE.search(cmdline or "")
    raw = match.group(1) if match else ""
    if not raw and panel_info:
        raw = panel_info.strip()
    low = raw.lower()
    if "42_02_0a" in low:
        return {
            "variant": "0A",
            "raw": raw,
            "recommended_fb_args": "fb_hz=90 panel_seq=0",
            "warning": "",
        }
    if "42_02_0b" in low:
        return {
            "variant": "0B",
            "raw": raw,
            "recommended_fb_args": "fb_hz=90 panel_seq=1",
            "warning": "",
        }
    return {
        "variant": "unknown",
        "raw": raw,
        "recommended_fb_args": "fb_hz=60",
        "warning": (
            "Unknown or unreported display panel (Android 12/13 may omit cmdline panel token). "
            "Keep fb_hz=60 if flicker or color shift occurs; test RAM Edition before flashing boot_b."
        ),
    }


def check_firmware_tree(root: Path) -> tuple[bool, list[str]]:
    """Validate all fw-* directories against FW_MANIFEST without reading private credentials."""
    lines: list[str] = []
    all_ok = True
    for fw_dir, spec in FW_MANIFEST.items():
        base = root / fw_dir
        missing: list[str] = []
        if not base.is_dir():
            missing.append(f"{fw_dir}/ (directory missing)")
        else:
            for rel in spec["required"]:
                p = base / rel
                if not p.is_file() or p.stat().st_size == 0:
                    missing.append(f"{fw_dir}/{rel}")
            for pat in spec["globs"]:
                matches = [p for p in base.glob(pat) if p.is_file() and p.stat().st_size > 0]
                if not matches:
                    missing.append(f"{fw_dir}/{pat}")
        if missing:
            all_ok = False
            lines.append(f"MISSING  {fw_dir}: {', '.join(missing)}")
        else:
            count = sum(1 for p in base.rglob("*") if p.is_file() and p.name != "network")
            lines.append(f"PASS     {fw_dir} ({count} files)")
    return (all_ok, lines)


def _adb_run(args: list[str], serial: str | None, timeout: int = 30) -> tuple[int, str]:
    cmd = ["adb"]
    if serial:
        cmd += ["-s", serial]
    cmd += args
    env = os.environ.copy()
    if serial:
        env.pop("ANDROID_SERIAL", None)
    try:
        res = subprocess.run(cmd, env=env, capture_output=True, text=True, timeout=timeout, check=False)
        return (res.returncode, (res.stdout or "").strip())
    except (OSError, subprocess.SubprocessError) as exc:
        return (1, str(exc))


def _pull_file(serial: str | None, remote: str, local: Path) -> bool:
    """Pull a file via direct adb pull, falling back to su -c cat for root-only paths."""
    local.parent.mkdir(parents=True, exist_ok=True)
    rc, _ = _adb_run(["pull", remote, str(local)], serial=serial, timeout=60)
    if rc == 0 and local.is_file() and local.stat().st_size > 0:
        return True
    env = os.environ.copy()
    if serial:
        env.pop("ANDROID_SERIAL", None)
    cmd = ["adb"] + (["-s", serial] if serial else []) + ["exec-out", f"su -c 'cat {remote}'"]
    try:
        with local.open("wb") as fh:
            res = subprocess.run(cmd, env=env, stdout=fh, stderr=subprocess.DEVNULL, timeout=60, check=False)
        if res.returncode == 0 and local.is_file() and local.stat().st_size > 0:
            return True
    except (OSError, subprocess.SubprocessError):
        pass
    if local.exists() and local.stat().st_size == 0:
        local.unlink()
    return False


def _pull_glob(serial: str | None, remote_dir: str, pattern: str, local_dir: Path) -> int:
    rc, out = _adb_run(
        ["shell", f"su -c 'ls -1 {remote_dir}/{pattern} 2>/dev/null' || ls -1 {remote_dir}/{pattern} 2>/dev/null"],
        serial=serial,
        timeout=20,
    )
    if rc != 0 or not out:
        return 0
    pulled = 0
    for line in out.splitlines():
        remote = line.strip()
        if not remote or remote.startswith("ls:") or "/" not in remote:
            continue
        if _pull_file(serial, remote, local_dir / Path(remote).name):
            pulled += 1
    return pulled


def run_preflight(serial: str | None) -> tuple[bool, dict[str, Any]]:
    rc, state = _adb_run(["get-state"], serial=serial, timeout=8)
    if rc != 0 or state != "device":
        print(f"extract-thyme-fw: Android ADB device not ready (state={state!r})", file=sys.stderr)
        return (False, {})
    props = {}
    for key, prop in (
        ("device", "ro.product.device"),
        ("fingerprint", "ro.build.fingerprint"),
        ("incremental", "ro.build.version.incremental"),
        ("baseband", "gsm.version.baseband"),
        ("slot_suffix", "ro.boot.slot_suffix"),
    ):
        _, val = _adb_run(["shell", "getprop", prop], serial=serial, timeout=8)
        props[key] = val
    _, cmdline = _adb_run(["shell", "cat /proc/cmdline"], serial=serial, timeout=8)
    panel_info = ""
    if not PANEL_TOKEN_RE.search(cmdline or ""):
        for sysfs_path in (
            "/sys/class/mi_display/disp-DSI-0/panel_info",
            "/sys/devices/virtual/mi_display/disp_feature/disp-DSI-0/panel_info",
        ):
            _, candidate = _adb_run(
                ["shell", f"cat {sysfs_path} 2>/dev/null || su -c 'cat {sysfs_path}' 2>/dev/null"],
                serial=serial,
                timeout=8,
            )
            if candidate and "No such file" not in candidate and "Permission denied" not in candidate:
                panel_info = candidate
                break
    panel = parse_panel_recommendation(cmdline, panel_info)
    profile = {**props, "panel": panel}

    print(f"Device      : {props['device']}")
    print(f"Android ROM : {props['incremental']} ({props['fingerprint']})")
    print(f"Baseband    : {props['baseband']}")
    print(f"Active slot : {props['slot_suffix']}")
    print(f"Panel batch : {panel['variant']} ({panel['raw'] or 'not reported'})")
    print(f"Display args: {panel['recommended_fb_args']}")
    if panel["warning"]:
        print(f"WARNING     : {panel['warning']}")
    print("Next step   : Verify zero-write RAM Edition first before flashing boot_b.")
    ok = props["device"] == "thyme"
    if not ok:
        print(f"extract-thyme-fw: expected device 'thyme', got {props['device']!r}", file=sys.stderr)
    return (ok, profile)


def run_pull(root: Path, serial: str | None) -> int:
    ok, profile = run_preflight(serial)
    if not ok:
        return 1
    print("\nPulling vendor firmware from the connected phone (skipping fw-wifi/network)...")
    # Required single files (remote candidates -> local relative path under repo root).
    single_map = (
        (("/vendor/firmware/a650_gmu.bin",), "fw-gpu/a650_gmu.bin"),
        (("/vendor/firmware/a650_sqe.fw",), "fw-gpu/a650_sqe.fw"),
        (("/vendor/firmware_mnt/image/a650_zap.mdt", "/vendor/firmware/a650_zap.mdt"), "fw-gpu/a650_zap.mdt"),
        (("/vendor/firmware_mnt/image/amss20.bin", "/vendor/firmware/wlan/qca_cld/amss20.bin"), "fw-wifi/qca6390/amss20.bin"),
        (("/vendor/firmware_mnt/image/bd_j2s.elf", "/vendor/firmware/wlan/qca_cld/bd_j2s.elf"), "fw-wifi/qca6390/bd_j2s.elf"),
        (("/vendor/bt_firmware/image/htbtfw20.tlv", "/vendor/firmware/htbtfw20.tlv"), "fw-bluetooth/htbtfw20.tlv"),
        (("/vendor/bt_firmware/image/htnv20.bin", "/vendor/firmware/htnv20.bin"), "fw-bluetooth/htnv20.bin"),
        (("/vendor/firmware_mnt/image/adsp.mdt",), "fw-audio/adsp.mdt"),
        (("/vendor/firmware_mnt/image/slpi.mdt",), "fw-slpi/slpi.mdt"),
        (("/vendor/dsp/adsp/fastrpc_shell_2",), "fw-sensors/adsp/fastrpc_shell_2"),
        (("/vendor/firmware/aw8697_haptic.bin",), "fw-haptic/aw8697_haptic.bin"),
        (("/vendor/lib64/camera/com.qti.sensormodule.umi_semco_s5khmx.bin",), "fw-camera/com.qti.sensormodule.umi_semco_s5khmx.bin"),
        (("/vendor/lib64/camera/com.qti.sensormodule.umi_sunny_s5k3t2.bin",), "fw-camera/com.qti.sensormodule.umi_sunny_s5k3t2.bin"),
        (("/vendor/firmware_mnt/image/sbl1.mbn",), "fw-modem-sdx55m/sbl1.mbn"),
        (("/vendor/firmware_mnt/image/apps.mbn",), "fw-modem-sdx55m/apps.mbn"),
        (("/vendor/firmware_mnt/image/qdsp6sw.mbn",), "fw-modem-sdx55m/qdsp6sw.mbn"),
    )
    for remotes, rel in single_map:
        for remote in remotes:
            if _pull_file(serial, remote, root / rel):
                print(f"  OK  {rel} <- {remote}")
                break
    # Multi-file glob sets.
    _pull_glob(serial, "/vendor/firmware_mnt/image", "a650_zap.b*", root / "fw-gpu")
    _pull_glob(serial, "/vendor/firmware_mnt/image", "adsp.b*", root / "fw-audio")
    _pull_glob(serial, "/vendor/etc/acdbdata", "*", root / "fw-audio/acdbdata")
    _pull_glob(serial, "/vendor/firmware_mnt/image", "slpi.b*", root / "fw-slpi")
    _pull_glob(serial, "/vendor/etc/sensors/config", "*.json", root / "fw-sensors/config")

    out_profile = root / "out" / "thyme-device-profile.json"
    out_profile.parent.mkdir(parents=True, exist_ok=True)
    out_profile.write_text(json.dumps(profile, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")
    print(f"\nSaved non-sensitive profile: {out_profile}\n")

    valid, lines = check_firmware_tree(root)
    for line in lines:
        print(line)
    return 0 if valid else 1


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="Extract and verify local Xiaomi Mi 10S (thyme) firmware.")
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--check", action="store_true", help="Offline check of local fw-* directories (default)")
    mode.add_argument("--preflight", action="store_true", help="Read-only ADB check of device/panel/baseband")
    mode.add_argument("--pull", action="store_true", help="Run preflight, pull firmware via ADB, then check")
    parser.add_argument("--serial", default=None, help="Android ADB serial (unsets ANDROID_SERIAL)")
    parser.add_argument("--root", default=str(REPO_ROOT), help="Workspace root containing fw-* directories")
    args = parser.parse_args(argv)

    root = Path(args.root).resolve()
    if args.preflight:
        ok, _ = run_preflight(args.serial)
        return 0 if ok else 1
    if args.pull:
        return run_pull(root, args.serial)
    valid, lines = check_firmware_tree(root)
    for line in lines:
        print(line)
    return 0 if valid else 1


if __name__ == "__main__":
    raise SystemExit(main())
