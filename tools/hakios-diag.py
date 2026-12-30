#!/usr/bin/env python3
"""Collect sanitized HakiOS (thyme) diagnostics from Android ADB and/or HakiOS SSH."""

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

FW_DIRS = (
    "fw-gpu",
    "fw-wifi",
    "fw-bluetooth",
    "fw-audio",
    "fw-slpi",
    "fw-sensors",
    "fw-haptic",
    "fw-camera",
    "fw-modem-sdx55m",
)

MAC_RE = re.compile(r"\b(?:[0-9a-fA-F]{2}:){5}[0-9a-fA-F]{2}\b")
EMAIL_RE = re.compile(r"\b[A-Za-z0-9._%+-]+@[A-Za-z0-9.-]+\.[A-Za-z]{2,}\b")
IMEI_RE = re.compile(r"\b\d{15}\b")
SECRET_KV_RE = re.compile(
    r"(?i)\b(wifi_psk|wifi_pass|password|passwd|psk|secret|token|cookie|appleid|apple_id)=([^\s,;\"']+)"
)
SERIAL_KV_RE = re.compile(
    r"(?i)\b(androidboot\.serialno|ro\.serialno|ro\.boot\.serialno|serialno|serial)=([^\s,;\"']+)"
)
PANEL_TOKEN_RE = re.compile(
    r"(?:msm_drm\.dsi_display0|mdss_mdp\.panel)=([^\s]+)"
)
BOOTARG_KV_RE = re.compile(r"([a-zA-Z0-9_]+)=([^\s]+)")

HAKIOS_SYSCTLS = (
    "kern.bootargs",
    "kern.hakios.drivers",
    "kern.hakios.dpu_probe",
    "kern.hakios.fb_probe",
    "kern.hakios.display_blank",
    "kern.hakios.gmu_pm",
    "kern.hakios.touch_stats",
    "kern.hakios.thermal_hottest",
    "kern.hakios.pmic_fg_live",
    "kern.hakios.psci_pc_stats",
    "kern.hakios.psci_wfi_stats",
    "kern.hakios.soc_sleep",
    "kern.hakios.wdt_armed",
    "kern.hakios.wdt_pets",
    "kern.hakios.venus_state",
    "kern.hakios.adsp_state",
)


def sanitize_text(text: str, extra_secrets: tuple[str, ...] = ()) -> str:
    """Redact MAC addresses, emails, IMEIs, secrets, and serials."""
    out = SECRET_KV_RE.sub(lambda m: f"{m.group(1)}=<redacted>", text)
    out = SERIAL_KV_RE.sub(lambda m: f"{m.group(1)}=<redacted>", out)
    out = MAC_RE.sub("<mac>", out)
    out = EMAIL_RE.sub("<email>", out)
    out = IMEI_RE.sub("<imei>", out)
    for secret in extra_secrets:
        if secret and len(secret) >= 4:
            out = out.replace(secret, "<serial>")
    return out


def parse_panel_variant(cmdline: str, panel_info: str = "") -> tuple[str, str, str]:
    """Return (variant, recommended_args, raw_token) from /proc/cmdline or Android 12/13 panel_info."""
    match = PANEL_TOKEN_RE.search(cmdline or "")
    raw = match.group(1) if match else ""
    if not raw and panel_info:
        raw = panel_info.strip()
    low = raw.lower()
    if "42_02_0a" in low:
        return ("0A", "fb_hz=90 panel_seq=0", raw)
    if "42_02_0b" in low:
        return ("0B", "fb_hz=90 panel_seq=1", raw)
    return ("unknown", "fb_hz=60", raw)


def _parse_bootargs(bootargs: str) -> dict[str, str]:
    return {m.group(1): m.group(2) for m in BOOTARG_KV_RE.finditer(bootargs or "")}


def analyze_diagnostics(report: dict[str, Any]) -> list[str]:
    """Emit actionable diagnostic warnings from collected Android/HakiOS data."""
    warnings: list[str] = []
    repo = report.get("repo") or {}
    android = report.get("android") or {}
    hakios = report.get("hakios") or {}
    sysctls = hakios.get("sysctls") or {}
    args = _parse_bootargs(sysctls.get("kern.bootargs", ""))

    fw_counts = repo.get("fw_counts") or {}
    missing_fw = [k for k, v in fw_counts.items() if v == 0]
    if missing_fw:
        warnings.append(
            f"Missing local fw-* directories ({', '.join(missing_fw)}); run: python3 tools/extract-thyme-fw.py --pull"
        )

    device = (android.get("device") or "").strip()
    if device and device != "thyme":
        warnings.append(f"Non-thyme Android device detected: {device}")

    panel_variant = android.get("panel_variant")
    if panel_variant == "unknown":
        raw_desc = android.get("panel_raw") or "not reported by /proc/cmdline or panel_info"
        warnings.append(
            f"Unknown/unreported display panel ({raw_desc}); keep fb_hz=60 if flicker/color shift occurs"
        )
        if args.get("fb_hz") == "90":
            warnings.append("Unknown panel is running fb_hz=90 — switch to fb_hz=60 if flicker occurs")

    if sysctls:
        if args.get("cpufreq_startup") == "120":
            warnings.append("cpufreq_startup=120 locks CPU low for 2 min after boot (use cpufreq_startup=30)")
        if "sensor_dyn" not in args:
            warnings.append("Missing sensor_dyn=1 (causes high idle backboardd CPU usage)")
        if "fb_frameinfo" not in args:
            warnings.append("Missing fb_frameinfo=1 (iOS 16.5 Type 3 TE pacing disabled)")
        if args.get("wdt_armed") == "0" or sysctls.get("kern.hakios.wdt_armed") == "0":
            warnings.append("APSS watchdog is disarmed (kern.hakios.wdt_armed=0; enable buttons=1 wdt=1)")

        dpu = sysctls.get("kern.hakios.dpu_probe", "")
        if "fl=0x1" in dpu:
            warnings.append("DPU CTL_FLUSH is latched at fl=0x1 (possible display stall/tearing)")
        fsr_match = re.search(r"cb4\([^)]*fsr=(0x[0-9a-fA-F]+|[0-9]+)", dpu)
        if fsr_match and fsr_match.group(1) not in ("0x400", "0x0", "0"):
            warnings.append(f"DPU SMMU CB4 fault status unexpected: fsr={fsr_match.group(1)}")

        fb = sysctls.get("kern.hakios.fb_probe", "")
        zc_match = re.search(r"\bzc=(\d+)/(\d+)/(\d+)/", fb)
        if zc_match and int(zc_match.group(2)) > 0:
            warnings.append(f"fb_direct=2 zero-copy fallbacks > 0: {zc_match.group(2)} fallback(s)")
        dir_match = re.search(r"\bdirect=(\d+)/(\d+)/(\d+)/", fb)
        if dir_match and dir_match.group(1) != "0" and dir_match.group(2) == "0":
            warnings.append(f"fb_direct={dir_match.group(1)} refused/inactive (err={dir_match.group(3)})")

    return warnings


def _run(cmd: list[str], timeout: int = 12, unset_android_serial: bool = False) -> tuple[int, str]:
    env = os.environ.copy()
    if unset_android_serial:
        env.pop("ANDROID_SERIAL", None)
    try:
        res = subprocess.run(
            cmd,
            env=env,
            capture_output=True,
            text=True,
            timeout=timeout,
            check=False,
        )
        return (res.returncode, (res.stdout or "").strip())
    except (OSError, subprocess.SubprocessError) as exc:
        return (1, str(exc))


def collect_repo_snapshot() -> dict[str, Any]:
    _, head = _run(["git", "-C", str(REPO_ROOT), "rev-parse", "--short", "HEAD"])
    _, branch = _run(["git", "-C", str(REPO_ROOT), "rev-parse", "--abbrev-ref", "HEAD"])
    fw: dict[str, int] = {}
    for name in FW_DIRS:
        path = REPO_ROOT / name
        if path.is_dir():
            count = sum(1 for p in path.rglob("*") if p.is_file() and p.name != "network")
            fw[name] = count
        else:
            fw[name] = 0
    return {"head": head or "unknown", "branch": branch or "unknown", "fw_counts": fw}


def collect_android(serial: str | None) -> dict[str, Any] | None:
    base = ["adb"]
    if serial:
        base += ["-s", serial]
    rc, state = _run(base + ["get-state"], timeout=6, unset_android_serial=bool(serial))
    if rc != 0 or state not in ("device", "recovery"):
        return None
    props: dict[str, str] = {}
    prop_keys = (
        ("device", "ro.product.device"),
        ("fingerprint", "ro.build.fingerprint"),
        ("android_release", "ro.build.version.release"),
        ("incremental", "ro.build.version.incremental"),
        ("baseband", "gsm.version.baseband"),
        ("slot_suffix", "ro.boot.slot_suffix"),
        ("hw_revision", "ro.boot.hardware.revision"),
    )
    for key, prop in prop_keys:
        _, val = _run(base + ["shell", "getprop", prop], timeout=6, unset_android_serial=bool(serial))
        props[key] = sanitize_text(val, (serial,) if serial else ())
    _, cmdline = _run(base + ["shell", "cat /proc/cmdline"], timeout=6, unset_android_serial=bool(serial))
    panel_info = ""
    if not PANEL_TOKEN_RE.search(cmdline or ""):
        for sysfs_path in (
            "/sys/class/mi_display/disp-DSI-0/panel_info",
            "/sys/devices/virtual/mi_display/disp_feature/disp-DSI-0/panel_info",
        ):
            _, candidate = _run(
                base + ["shell", f"cat {sysfs_path} 2>/dev/null || su -c 'cat {sysfs_path}' 2>/dev/null"],
                timeout=6,
                unset_android_serial=bool(serial),
            )
            if candidate and "No such file" not in candidate and "Permission denied" not in candidate:
                panel_info = candidate
                break
    variant, rec_args, raw_panel = parse_panel_variant(cmdline, panel_info)
    props["panel_variant"] = variant
    props["panel_recommended_args"] = rec_args
    props["panel_raw"] = sanitize_text(raw_panel, (serial,) if serial else ())
    return props


def collect_hakios(host: str, port: int, ssh_key: str) -> dict[str, Any] | None:
    key_path = Path(ssh_key)
    if not key_path.is_absolute():
        key_path = REPO_ROOT / ssh_key
    known_hosts = REPO_ROOT / "ssh" / "hdb" / "known_hosts"
    ssh_cmd = [
        "ssh",
        "-p",
        str(port),
        "-o",
        "BatchMode=yes",
        "-o",
        "ConnectTimeout=5",
        "-o",
        "HostKeyAlias=hakios-thyme-hdb",
    ]
    if key_path.exists():
        ssh_cmd += ["-i", str(key_path)]
    if known_hosts.exists():
        ssh_cmd += ["-o", f"UserKnownHostsFile={known_hosts}"]
    ssh_cmd.append(f"root@{host}")

    sysctl_list = " ".join(HAKIOS_SYSCTLS)
    remote = (
        "echo __UNAME__; uname -a 2>/dev/null || true; "
        f"echo __SYSCTL__; /var/jb/usr/sbin/sysctl {sysctl_list} 2>/dev/null || true; "
        "echo __PS__; ps -eo pid,pcpu,comm 2>/dev/null | sort -k2 -rn | head -n 6 || true"
    )
    rc, out = _run(ssh_cmd + [remote], timeout=15)
    if rc != 0 or "__UNAME__" not in out:
        return None
    clean = sanitize_text(out)
    section = ""
    uname_lines: list[str] = []
    sysctls: dict[str, str] = {}
    ps_lines: list[str] = []
    for line in clean.splitlines():
        if line in ("__UNAME__", "__SYSCTL__", "__PS__"):
            section = line
            continue
        if section == "__UNAME__" and line.strip():
            uname_lines.append(line.strip())
        elif section == "__SYSCTL__" and ": " in line:
            k, v = line.split(": ", 1)
            sysctls[k.strip()] = v.strip()
        elif section == "__PS__" and line.strip():
            ps_lines.append(line.strip())
    return {
        "host": host,
        "port": port,
        "uname": " ".join(uname_lines),
        "sysctls": sysctls,
        "top_procs": ps_lines,
    }


def format_markdown(report: dict[str, Any]) -> str:
    lines: list[str] = ["## HakiOS (`thyme`) Sanitized Diagnostic Report", ""]
    repo = report.get("repo") or {}
    lines.append(f"- **Repo**: `{repo.get('branch', 'unknown')}` @ `{repo.get('head', 'unknown')}`")
    fw_counts = repo.get("fw_counts") or {}
    present = [f"{k}={v}" for k, v in fw_counts.items() if v > 0]
    missing = [k for k, v in fw_counts.items() if v == 0]
    if present:
        lines.append(f"- **Local `fw-*` present**: {', '.join(present)}")
    if missing:
        lines.append(f"- **Local `fw-*` missing**: {', '.join(missing)}")
    lines.append("")

    warnings = report.get("warnings") or []
    lines.append("### Automated Findings")
    if warnings:
        for w in warnings:
            lines.append(f"- **WARN**: {w}")
    else:
        lines.append("- No automated warnings detected.")
    lines.append("")

    android = report.get("android")
    if android:
        lines.append("### Android / Bootloader Context")
        for key in (
            "device",
            "android_release",
            "incremental",
            "fingerprint",
            "baseband",
            "slot_suffix",
            "hw_revision",
            "panel_variant",
            "panel_recommended_args",
            "panel_raw",
        ):
            if android.get(key):
                lines.append(f"- `{key}`: `{android[key]}`")
        lines.append("")

    hakios = report.get("hakios")
    if hakios:
        lines.append("### HakiOS Live State")
        if hakios.get("uname"):
            lines.append(f"- `uname`: `{hakios['uname']}`")
        lines.append("")
        lines.append("```text")
        for k, v in (hakios.get("sysctls") or {}).items():
            lines.append(f"{k}: {v}")
        lines.append("```")
        if hakios.get("top_procs"):
            lines.append("")
            lines.append("Top CPU processes:")
            lines.append("```text")
            lines.extend(hakios["top_procs"])
            lines.append("```")
    elif report.get("hakios_requested"):
        lines.append("### HakiOS Live State")
        lines.append("- Unreachable over SSH.")
    return sanitize_text("\n".join(lines)) + "\n"


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="Collect sanitized HakiOS (thyme) diagnostics.")
    parser.add_argument("--auto", action="store_true", help="Probe Android ADB and HakiOS SSH automatically (default)")
    parser.add_argument("--android", action="store_true", help="Collect Android ADB properties and panel ID")
    parser.add_argument("--hakios", action="store_true", help="Collect HakiOS SSH sysctls and top processes")
    parser.add_argument("--serial", default=None, help="Android ADB serial (unsets ANDROID_SERIAL)")
    parser.add_argument("--host", default="192.168.0.108", help="HakiOS SSH host (default: 192.168.0.108)")
    parser.add_argument("--port", type=int, default=2222, help="HakiOS SSH port (default: 2222)")
    parser.add_argument("--ssh-key", default="ssh/hdb/client_key", help="Path to SSH private key")
    parser.add_argument("--json", action="store_true", help="Output JSON instead of Markdown")
    parser.add_argument("--out", default=None, help="Optional output file path")
    args = parser.parse_args(argv)

    want_android = args.android or args.auto or not (args.android or args.hakios)
    want_hakios = args.hakios or args.auto or not (args.android or args.hakios)

    report: dict[str, Any] = {
        "repo": collect_repo_snapshot(),
        "android": collect_android(args.serial) if want_android else None,
        "hakios": collect_hakios(args.host, args.port, args.ssh_key) if want_hakios else None,
        "hakios_requested": want_hakios,
    }
    report["warnings"] = analyze_diagnostics(report)

    output = json.dumps(report, indent=2, ensure_ascii=False) + "\n" if args.json else format_markdown(report)
    output = sanitize_text(output, (args.serial,) if args.serial else ())
    if args.out:
        out_path = Path(args.out)
        out_path.parent.mkdir(parents=True, exist_ok=True)
        out_path.write_text(output, encoding="utf-8")
    sys.stdout.write(output)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
