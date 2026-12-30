#!/usr/bin/env python3
"""Unit tests for tools/hakios-diag.py."""

from __future__ import annotations

import importlib.util
import json
import sys
from pathlib import Path

DIAG_PATH = Path(__file__).resolve().parent / "hakios-diag.py"
spec = importlib.util.spec_from_file_location("hakios_diag", DIAG_PATH)
assert spec is not None and spec.loader is not None
diag = importlib.util.module_from_spec(spec)
spec.loader.exec_module(diag)


def test_sanitize_text() -> None:
    raw = (
        "mac=aa:bb:cc:dd:ee:ff email=user@example.com imei=861234567890123 "
        "wifi_psk=supersecret androidboot.serialno=5290780a extra=MYSECRET123"
    )
    clean = diag.sanitize_text(raw, ("MYSECRET123",))
    for bad in ("aa:bb:cc:dd:ee:ff", "user@example.com", "861234567890123", "supersecret", "5290780a", "MYSECRET123"):
        assert bad not in clean, f"secret leaked: {bad!r} in {clean!r}"
    assert "<mac>" in clean
    assert "<email>" in clean
    assert "<imei>" in clean
    assert "wifi_psk=<redacted>" in clean
    assert "androidboot.serialno=<redacted>" in clean
    assert "<serial>" in clean


def test_parse_panel_variant() -> None:
    v, args, raw = diag.parse_panel_variant("foo msm_drm.dsi_display0=qcom,mdss_dsi_j2s_mp_42_02_0a_dsc_cmd: bar")
    assert (v, args) == ("0A", "fb_hz=90 panel_seq=0") and "42_02_0a" in raw
    v, args, _ = diag.parse_panel_variant("mdss_mdp.panel=1:dsi:0:qcom,mdss_dsi_j2s_mp_42_02_0b_dsc_cmd:1")
    assert (v, args) == ("0B", "fb_hz=90 panel_seq=1")
    v, args, raw = diag.parse_panel_variant("console=tty0", "panel_name=dsi_j2s_mp_42_02_0a_dsc_cmd")
    assert (v, args) == ("0A", "fb_hz=90 panel_seq=0") and "42_02_0a" in raw
    v, args, raw = diag.parse_panel_variant("msm_drm.dsi_display0=qcom,mdss_dsi_aftermarket_xyz:")
    assert (v, args) == ("unknown", "fb_hz=60") and "aftermarket" in raw
    v, args, raw = diag.parse_panel_variant("")
    assert (v, args, raw) == ("unknown", "fb_hz=60", "")


def test_analyze_diagnostics_warnings() -> None:
    bad = {
        "repo": {"fw_counts": {"fw-gpu": 7, "fw-wifi": 0, "fw-audio": 0}},
        "android": {"device": "thyme", "panel_variant": "unknown", "panel_raw": ""},
        "hakios": {
            "sysctls": {
                "kern.bootargs": "cpufreq_startup=120 fb_hz=90",
                "kern.hakios.dpu_probe": "ctl0(intf=0x2,fl=0x1) cb4(fsr=0x2)",
                "kern.hakios.fb_probe": "direct=2/1/0 zc=10/3/0/",
                "kern.hakios.wdt_armed": "0",
            }
        },
    }
    w = diag.analyze_diagnostics(bad)
    joined = "\n".join(w)
    for expected in (
        "Missing local fw-*",
        "fw-wifi",
        "Unknown/unreported",
        "fb_hz=60",
        "cpufreq_startup=120",
        "sensor_dyn=1",
        "fb_frameinfo=1",
        "wdt_armed=0",
        "fl=0x1",
        "fsr=0x2",
        "fallback(s)",
    ):
        assert expected in joined, f"missing warning {expected!r} in:\n{joined}"


def test_analyze_diagnostics_clean() -> None:
    good = {
        "repo": {"branch": "main", "head": "abc1234", "fw_counts": {"fw-gpu": 7}},
        "android": {"device": "thyme", "panel_variant": "0A", "panel_raw": "42_02_0a"},
        "hakios": {
            "uname": "Darwin",
            "sysctls": {
                "kern.bootargs": "cpufreq_startup=30 sensor_dyn=1 fb_frameinfo=1 fb_hz=90",
                "kern.hakios.dpu_probe": "ctl0(intf=0x2,fl=0) cb4(fsr=0x400)",
                "kern.hakios.fb_probe": "direct=2/1/0 zc=1251/0/0/0x42475241/1125x2436/4608/0x8000",
                "kern.hakios.wdt_armed": "1",
            },
        },
    }
    good["warnings"] = diag.analyze_diagnostics(good)
    assert good["warnings"] == [], f"unexpected warnings: {good['warnings']}"
    md = diag.format_markdown(good)
    assert "No automated warnings detected." in md
    assert json.loads(json.dumps(good))["repo"]["head"] == "abc1234"


def main() -> int:
    test_sanitize_text()
    test_parse_panel_variant()
    test_analyze_diagnostics_warnings()
    test_analyze_diagnostics_clean()
    print("hakios-diag-test: all passed")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
