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
        # QCA6390 firmware used by drivers/wifi/hakios.thyme_wifi.c and hakios.thyme_wlfw.c.
        # m3.bin is size-checked by the driver (0x411bc); Data.msc and WCNSS_qcom_cfg.ini are
        # required by devices/thyme/check-root.py.
        "required": (
            "qca6390/amss20.bin",
            "qca6390/m3.bin",
            "qca6390/bd_j2s.elf",
            "qca6390/regdb.bin",
            "qca6390/Data.msc",
            "qca6390/WCNSS_qcom_cfg.ini",
        ),
        "sizes": {"qca6390/m3.bin": 0x411BC},
        "globs": (),
        # Private and Git-ignored: checked for existence only, never read or printed.
        "private": ("network",),
        "private_note": "create with two lines: Wi-Fi SSID, then passphrase; chmod 600; never commit",
        "sources": ("/vendor/firmware_mnt/image", "/vendor/firmware/wlan/qca_cld", "/vendor/etc/wifi/qca6390"),
    },
    "fw-bluetooth": {
        "required": ("htbtfw20.tlv", "htnv20.bin"),
        "globs": (),
        "sources": ("/vendor/bt_firmware/image", "/vendor/firmware"),
    },
    "fw-audio": {
        "required": (
            "adsp.mdt",
            "acdbdata/Tutu/Tutu_Bluetooth_cal.acdb",
            "cs35l41/cs35l41-dsp1-spk-prot.bin",
        ),
        "globs": ("adsp.b[0-9][0-9]", "cs35l41/cs35l41-dsp1-spk-prot*", "cs35l41/cs35l41_cal*.bin"),
        "sources": ("/vendor/firmware_mnt/image", "/vendor/etc/acdbdata", "/vendor/firmware/cs35l41", "/vendor/firmware", "/mnt/vendor/persist/audio"),
    },
    "fw-slpi": {
        "required": ("slpi.mdt",),
        "globs": ("slpi.b[0-9][0-9]",),
        "sources": ("/vendor/firmware_mnt/image",),
    },
    "fw-sensors": {
        "required": (
            "adsp/fastrpc_shell_2",
            "sns_reg_config",
            "soc0/hw_platform",
            "soc0/platform_subtype",
            "soc0/platform_subtype_id",
            "soc0/platform_version",
            "soc0/soc_id",
            "soc0/revision",
        ),
        "globs": ("config/*.json", "persist/registry/registry/*"),
        "sources": (
            "/vendor/dsp/sdsp",
            "/vendor/dsp",
            "/vendor/etc/sensors",
            "/vendor/etc/sensors/config",
            "/sys/devices/soc0",
            "/mnt/vendor/persist/sensors/registry/registry",
        ),
    },
    "fw-haptic": {
        "required": ("aw8697_haptic.bin", "aw8697_rtp_1.bin"),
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
        # The images the SDX55M SBL's Sahara stream asks for (drivers/modem/hakios.thyme_pcie2.c,
        # mhi_images), staged into system.apfs /fw/modem by SDX55=1.
        "required": (
            "sbl1.mbn", "apps.mbn", "qdsp6sw.mbn", "aop.mbn", "tz.mbn", "acdb.mbn",
            "hyp.mbn", "mdmddr.mbn", "multi_image.mbn", "multi_image_qti.mbn",
            "apdp.mbn", "devcfg.mbn", "efs1.bin", "efs2.bin", "efs3.bin", "sec.elf",
        ),
        "globs": (),
        "sources": ("/vendor/firmware_mnt/image/sdx55m", "/vendor/firmware_mnt/image"),
    },
    "fw-modem": {
        # Carrier configuration and modem registry read over TFTP from system.apfs /fw/image.
        "required": ("image/modem_pr/so/517_0_0.mbn",),
        "globs": ("image/modem_pr/mcfg/configs/mcfg_sw/*.txt",),
        "note": "pull from Android /vendor/firmware_mnt/image/modem_pr or extract from your own phone's firmware package",
        "sources": ("/vendor/firmware_mnt/image/modem_pr",),
    },
    "fw-baseband/Mav17": {
        # Apple's Mav17 baseband firmware for the CommCenter/AppleBaseband bridge (pcie2_mhi=2).
        "required": (
            "Info.plist", "acdb.mbn", "apps.mbn", "bbcfg.mbn", "mba.mbn",
            "qdsp6sw.mbn", "restoresbl1.mbn", "rpm.mbn", "sbl1.mbn", "tz.mbn",
        ),
        "globs": (),
        "note": (
            "extract Firmware/Mav17-*.Release.bbfw from your own iPhone10,3 16.5 IPSW: "
            "unzip -p YOUR.ipsw 'Firmware/Mav17-*.Release.bbfw' > /tmp/Mav17.zip && "
            "unzip -o /tmp/Mav17.zip -d fw-baseband/Mav17"
        ),
        "sources": ("IPSW:Firmware/Mav17-*.Release.bbfw",),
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
            for rel, want in spec.get("sizes", {}).items():
                p = base / rel
                if p.is_file() and p.stat().st_size not in (0, want):
                    missing.append(f"{fw_dir}/{rel} (size {p.stat().st_size}, expected {want:#x})")
            # Private files are checked for presence/size only; their contents are never read.
            for rel in spec.get("private", ()):
                p = base / rel
                if not p.is_file() or p.stat().st_size == 0:
                    missing.append(f"{fw_dir}/{rel} ({spec.get('private_note', 'private input')})")
            for pat in spec["globs"]:
                matches = [p for p in base.glob(pat) if p.is_file() and p.stat().st_size > 0]
                if not matches:
                    missing.append(f"{fw_dir}/{pat}")
        if missing:
            all_ok = False
            note = f" -- {spec['note']}" if spec.get("note") else ""
            lines.append(f"MISSING  {fw_dir}: {', '.join(missing)}{note}")
        else:
            count = sum(1 for p in base.rglob("*") if p.is_file() and p.name not in spec.get("private", ()))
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
    # Query exact remote file size first so shell error text can never masquerade as firmware.
    sz_rc, sz_out = _adb_run(
        ["shell", f"su -c 'test -f \"{remote}\" && stat -c %s \"{remote}\" 2>/dev/null'"],
        serial=serial,
        timeout=15,
    )
    if sz_rc != 0 or not sz_out.isdigit():
        if local.exists():
            local.unlink()
        return False
    expected_size = int(sz_out)
    if expected_size <= 0:
        if local.exists():
            local.unlink()
        return False
    env = os.environ.copy()
    if serial:
        env.pop("ANDROID_SERIAL", None)
    cmd = ["adb"] + (["-s", serial] if serial else []) + ["exec-out", f"su -c 'cat \"{remote}\" 2>/dev/null'"]
    try:
        with local.open("wb") as fh:
            res = subprocess.run(cmd, env=env, stdout=fh, stderr=subprocess.DEVNULL, timeout=60, check=False)
        if res.returncode == 0 and local.is_file() and local.stat().st_size == expected_size:
            return True
    except (OSError, subprocess.SubprocessError):
        pass
    if local.exists():
        local.unlink()
    return False


def _pull_text_file(serial: str | None, remote: str, local: Path) -> bool:
    """Pull a small text config/sysfs file, stripping CR line endings."""
    rc, out = _adb_run(
        ["shell", f"cat '{remote}' 2>/dev/null || su -c 'cat \"{remote}\"' 2>/dev/null"],
        serial=serial,
        timeout=15,
    )
    if rc != 0 or not out or "No such file" in out or "Permission denied" in out:
        return False
    local.parent.mkdir(parents=True, exist_ok=True)
    local.write_text(out.replace("\r", "") + "\n", encoding="utf-8")
    return True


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


def _pull_tree(serial: str | None, remote_dir: str, subdir: str, local_dir: Path) -> int:
    """Pull a remote directory subtree (e.g. modem_pr), keeping relative paths under local_dir."""
    rel_base = "" if subdir in ("", ".") else subdir
    cmd = (
        f"su -c 'cd {remote_dir} && find {rel_base or '.'} -type f' 2>/dev/null || "
        f"(cd {remote_dir} && find {rel_base or '.'} -type f 2>/dev/null)"
    )
    rc, out = _adb_run(["shell", cmd], serial=serial, timeout=30)
    if rc != 0 or not out:
        return 0
    pulled = 0
    for line in out.splitlines():
        rel = line.strip()
        if not rel or rel.startswith(("find:", "su:", "ls:")) or rel.startswith("/"):
            continue
        rel = rel[2:] if rel.startswith("./") else rel
        target = local_dir / rel
        if _pull_file(serial, f"{remote_dir}/{rel}", target):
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
    if not PANEL_TOKEN_RE.search(cmdline or ""):
        _, root_cmdline = _adb_run(["shell", "su -c 'cat /proc/cmdline' 2>/dev/null"], serial=serial, timeout=8)
        if root_cmdline and PANEL_TOKEN_RE.search(root_cmdline):
            cmdline = root_cmdline
    panel_info = ""
    if not PANEL_TOKEN_RE.search(cmdline or ""):
        for sysfs_path in (
            "/sys/class/mi_display/disp-DSI-0/panel_info",
            "/sys/devices/virtual/mi_display/disp_feature/disp-DSI-0/panel_info",
            "/sys/class/drm/card0-DSI-1/panel_info",
            "/sys/devices/platform/soc/ae00000.qcom,mdss_mdp/drm/card0/card0-DSI-1/panel_info",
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
    print("\nPulling vendor firmware from the connected phone (skipping fw-wifi/network; fill it in manually)...")
    print("Note: fw-baseband/Mav17 comes from your own iPhone10,3 16.5 IPSW, not from this phone.")
    # Required single files (remote candidates -> local relative path under repo root).
    wifi_remotes = (
        ("/vendor/firmware_mnt/image/qca6390/{name}", "/vendor/firmware_mnt/image/{name}",
         "/vendor/firmware/wlan/qca_cld/qca6390/{name}", "/vendor/firmware/wlan/qca_cld/{name}"),
    )
    def wifi_candidates(name: str) -> tuple[str, ...]:
        return tuple(p.format(name=name) for p in wifi_remotes[0])
    single_map: list[tuple[tuple[str, ...], str]] = [
        (("/vendor/firmware/a650_gmu.bin",), "fw-gpu/a650_gmu.bin"),
        (("/vendor/firmware/a650_sqe.fw",), "fw-gpu/a650_sqe.fw"),
        (("/vendor/firmware/a650_zap.mdt", "/vendor/firmware_mnt/image/a650_zap.mdt"), "fw-gpu/a650_zap.mdt"),
        (wifi_candidates("amss20.bin"), "fw-wifi/qca6390/amss20.bin"),
        (wifi_candidates("m3.bin"), "fw-wifi/qca6390/m3.bin"),
        (wifi_candidates("bd_j2s.elf"), "fw-wifi/qca6390/bd_j2s.elf"),
        (wifi_candidates("regdb.bin"), "fw-wifi/qca6390/regdb.bin"),
        (wifi_candidates("Data.msc"), "fw-wifi/qca6390/Data.msc"),
        ((
            "/vendor/etc/wifi/qca6390/WCNSS_qcom_cfg.ini",
            "/vendor/firmware/wlan/qca_cld/qca6390/WCNSS_qcom_cfg.ini",
            "/vendor/firmware_mnt/image/qca6390/WCNSS_qcom_cfg.ini",
        ), "fw-wifi/qca6390/WCNSS_qcom_cfg.ini"),
        (("/vendor/bt_firmware/image/htbtfw20.tlv", "/vendor/firmware/htbtfw20.tlv"), "fw-bluetooth/htbtfw20.tlv"),
        (("/vendor/bt_firmware/image/htnv20.bin", "/vendor/firmware/htnv20.bin"), "fw-bluetooth/htnv20.bin"),
        (("/vendor/firmware_mnt/image/adsp.mdt",), "fw-audio/adsp.mdt"),
        (("/vendor/firmware_mnt/image/slpi.mdt",), "fw-slpi/slpi.mdt"),
        (("/vendor/dsp/sdsp/fastrpc_shell_2", "/vendor/dsp/adsp/fastrpc_shell_2"), "fw-sensors/adsp/fastrpc_shell_2"),
        (("/vendor/firmware/aw8697_haptic.bin",), "fw-haptic/aw8697_haptic.bin"),
        (("/vendor/firmware/aw8697_rtp_1.bin",), "fw-haptic/aw8697_rtp_1.bin"),
        (("/vendor/lib64/camera/com.qti.sensormodule.umi_semco_s5khmx.bin",), "fw-camera/com.qti.sensormodule.umi_semco_s5khmx.bin"),
        (("/vendor/lib64/camera/com.qti.sensormodule.umi_sunny_s5k3t2.bin",), "fw-camera/com.qti.sensormodule.umi_sunny_s5k3t2.bin"),
    ]
    for name in (
        "sbl1.mbn", "apps.mbn", "qdsp6sw.mbn", "aop.mbn", "tz.mbn", "acdb.mbn",
        "hyp.mbn", "mdmddr.mbn", "multi_image.mbn", "multi_image_qti.mbn",
        "apdp.mbn", "devcfg.mbn", "efs1.bin", "efs2.bin", "efs3.bin", "sec.elf",
    ):
        single_map.append((
            ("/vendor/firmware_mnt/image/sdx55m/" + name, "/vendor/firmware_mnt/image/" + name),
            "fw-modem-sdx55m/" + name,
        ))
    for remotes, rel in single_map:
        for remote in remotes:
            if _pull_file(serial, remote, root / rel):
                print(f"  OK  {rel} <- {remote}")
                break
    # Multi-file glob/tree sets.
    if _pull_glob(serial, "/vendor/firmware", "a650_zap.b*", root / "fw-gpu") == 0:
        _pull_glob(serial, "/vendor/firmware_mnt/image", "a650_zap.b*", root / "fw-gpu")
    for zap_elf in ("/vendor/firmware/a650_zap.elf", "/vendor/firmware_mnt/image/a650_zap.elf"):
        if _pull_file(serial, zap_elf, root / "fw-gpu" / "a650_zap.elf"):
            break
    _pull_glob(serial, "/vendor/firmware_mnt/image", "adsp.b*", root / "fw-audio")
    _pull_tree(serial, "/vendor/etc/acdbdata", ".", root / "fw-audio" / "acdbdata")
    cs_pulled = 0
    for cs_dir, cs_pat in (
        ("/vendor/firmware/cs35l41", "*"),
        ("/vendor/etc/cs35l41", "*"),
        ("/vendor/firmware_mnt/image/cs35l41", "*"),
        ("/vendor/firmware", "cs35l41-*"),
    ):
        cs_pulled = _pull_glob(serial, cs_dir, cs_pat, root / "fw-audio" / "cs35l41")
        if cs_pulled:
            break
    _pull_glob(serial, "/mnt/vendor/persist/audio", "cs35l41_cal*.bin", root / "fw-audio" / "cs35l41")
    _pull_glob(serial, "/vendor/firmware_mnt/image", "slpi.b*", root / "fw-slpi")
    if _pull_text_file(serial, "/vendor/etc/sensors/sns_reg_config", root / "fw-sensors" / "sns_reg_config"):
        print("  OK  fw-sensors/sns_reg_config <- /vendor/etc/sensors/sns_reg_config")
    for soc_name in (
        "hw_platform", "platform_subtype", "platform_subtype_id",
        "platform_version", "soc_id", "revision",
    ):
        remote = f"/sys/devices/soc0/{soc_name}"
        if _pull_text_file(serial, remote, root / "fw-sensors" / "soc0" / soc_name):
            print(f"  OK  fw-sensors/soc0/{soc_name} <- {remote}")
    _pull_glob(serial, "/vendor/etc/sensors/config", "*.json", root / "fw-sensors/config")
    for reg_dir in (
        "/mnt/vendor/persist/sensors/registry/registry",
        "/persist/sensors/registry/registry",
    ):
        if _pull_tree(serial, reg_dir, ".", root / "fw-sensors" / "persist" / "registry" / "registry"):
            break
    # The modem's TFTP tree (mcfg/so) used by SDX55=1 / SYSTEM=1, and the haptic RTP set.
    _pull_tree(serial, "/vendor/firmware_mnt/image", "modem_pr", root / "fw-modem" / "image")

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
