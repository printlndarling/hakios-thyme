#!/usr/bin/env python3
"""Unit tests for tools/extract-thyme-fw.py and devices/thyme/pull-firmware.sh."""

from __future__ import annotations

import importlib.util
import tempfile
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parent.parent
TOOL_PATH = REPO_ROOT / "tools" / "extract-thyme-fw.py"
WRAPPER_PATH = REPO_ROOT / "devices" / "thyme" / "pull-firmware.sh"

spec = importlib.util.spec_from_file_location("extract_thyme_fw", TOOL_PATH)
assert spec is not None and spec.loader is not None
mod = importlib.util.module_from_spec(spec)
spec.loader.exec_module(mod)


def _touch(path: Path, data: bytes = b"x") -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(data)


def test_panel_recommendation() -> None:
    p0a = mod.parse_panel_recommendation("msm_drm.dsi_display0=qcom,mdss_dsi_j2s_mp_42_02_0a_dsc_cmd:")
    assert p0a["variant"] == "0A" and p0a["recommended_fb_args"] == "fb_hz=90 panel_seq=0" and not p0a["warning"]
    p0b = mod.parse_panel_recommendation("mdss_mdp.panel=1:dsi:0:qcom,mdss_dsi_j2s_mp_42_02_0b_dsc_cmd:1")
    assert p0b["variant"] == "0B" and p0b["recommended_fb_args"] == "fb_hz=90 panel_seq=1" and not p0b["warning"]
    psys = mod.parse_panel_recommendation("console=tty0", "panel_name=dsi_j2s_mp_42_02_0b_dsc_cmd")
    assert psys["variant"] == "0B" and psys["recommended_fb_args"] == "fb_hz=90 panel_seq=1" and not psys["warning"]
    pu = mod.parse_panel_recommendation("msm_drm.dsi_display0=qcom,mdss_dsi_other_cmd:")
    assert pu["variant"] == "unknown" and pu["recommended_fb_args"] == "fb_hz=60" and "fb_hz=60" in pu["warning"]


def test_check_firmware_tree() -> None:
    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp)
        ok, lines = mod.check_firmware_tree(root)
        assert not ok and all(line.startswith("MISSING") for line in lines)

        for fw_dir, fw_spec in mod.FW_MANIFEST.items():
            sizes = fw_spec.get("sizes", {})
            for rel in fw_spec["required"]:
                _touch(root / fw_dir / rel, b"x" * sizes.get(rel, 1))
            for rel in fw_spec.get("private", ()):
                _touch(root / fw_dir / rel, b"ssid\npass\n")
            for pat in fw_spec["globs"]:
                _touch(root / fw_dir / pat.replace("[0-9][0-9]", "00").replace("*", "test"))
        ok, lines = mod.check_firmware_tree(root)
        assert ok, f"expected pass, got:\n" + "\n".join(lines)
        assert all(line.startswith("PASS") for line in lines)

        # Remove one required file and confirm failure is reported.
        (root / "fw-gpu" / "a650_gmu.bin").unlink()
        ok, lines = mod.check_firmware_tree(root)
        assert not ok
        assert any("MISSING  fw-gpu" in line and "a650_gmu.bin" in line for line in lines)


def test_wrapper_exists() -> None:
    assert WRAPPER_PATH.is_file(), "missing devices/thyme/pull-firmware.sh"
    body = WRAPPER_PATH.read_text(encoding="utf-8")
    assert "extract-thyme-fw.py" in body and "--pull" in body


def main() -> int:
    test_panel_recommendation()
    test_check_firmware_tree()
    test_wrapper_exists()
    print("extract-thyme-fw-test: all passed")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
