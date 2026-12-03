#!/usr/bin/env python3
"""Exercise soak evidence and device selection without a phone."""
import gzip
import os
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[3]
TIMER = "--- loader_return_after expired ---"
LOG_POLICY = b"hakios-thyme-ram-only-logs-v1\0"
GUARD = "--- battguard: the charge is 25%, at or below battery_stop=25 three looks in a row: back to the loader ---"


def boot_image(loader, prefix=b""):
    def entry(name, data):
        return struct.pack("<16sII", name, len(data), 0) + data + bytes((-len(data)) % 16)

    body = entry(b"loader.efi", loader) + entry(b"usb", b"1\0") + bytes(24)
    shim_and_fd = bytearray(0x300000 + 208)
    shim_and_fd[56:60] = b"ARM\x64"
    shim_and_fd[64:64 + len(prefix)] = prefix
    payload = b"XNUP" + struct.pack("<I", len(body)) + body
    kernel = gzip.compress(shim_and_fd + payload + bytes((-len(payload)) % 16)) + b"device-tree"
    header = bytearray(4096)
    header[:8] = b"ANDROID!"
    struct.pack_into("<I", header, 8, len(kernel))
    struct.pack_into("<II", header, 36, 4096, 1)
    return header + kernel


class SoakTest(unittest.TestCase):
    def setUp(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.root = Path(directory.name)
        thyme = self.root / "devices" / "thyme"
        thyme.mkdir(parents=True)
        for name in ("soak.sh", "ram-boot.py", "ram.args"):
            shutil.copy2(ROOT / "devices" / "thyme" / name, thyme)
        verifier = thyme / "tools" / "check-lockscreen.py"
        verifier.parent.mkdir()
        shutil.copy2(ROOT / "devices/thyme/tools/check-lockscreen.py", verifier)
        (self.root / "image").write_bytes(b"mock-image")
        (self.root / "boot.img").write_bytes(boot_image(b"MZ" + LOG_POLICY))
        self.env = dict(
            os.environ, PATH=f"{self.root}:{os.environ['PATH']}", XL_ADB_SERIAL="",
            SYSTEM_IMAGE="image", SCENE="image", XL_BOOT_IMAGE="boot.img", XL_LOADER="image",
            SOAK_CPU_PROFILE="default", SOAK_GPU_WORK_DVFS="0",
            SOAK_SECS="5", SOAK_STEP="1", SOAK_METAL_APPS="0", SOAK_UIM_READONLY="0", TEST_UIM_READONLY="0", TEST_METAL="0",
            SOAK_USB_HANDOFF="0", TEST_USB_HANDOFF="0", SOAK_USB_GADGET="0", TEST_USB_GADGET="0", SOAK_DSDS_PROBE="0", TEST_DSDS_PROBE="0", TEST_METAL_BUNDLE="1", TEST_LEVEL="75", TEST_TEMP="310", TEST_LOG=TIMER,
            TEST_ROOT_MODE="040755", TEST_PRODUCT="thyme", TEST_FASTBOOT="", TEST_RUN_EXIT="0", TEST_PAYLOAD_EXIT="0",
            SOAK_POWER_PROFILE="daily", TEST_POWER_PROFILE="daily", SOAK_POWER_TRACE="0",
            SOAK_RADIO_PROFILE="daily", TEST_WLAN="1", TEST_BLUETOOTH="1",
            SOAK_TOUCH_TRACE="1", TEST_TOUCH_TRACE="1", SOAK_FB_HZ="", TEST_FB_HZ="90",
            SOAK_THERMAL_RISE="strict", TEST_THERMAL_RISE="1",
            SOAK_TURNSTILE_BATCH="0", TEST_TURNSTILE_BATCH="0",
            SOAK_ADSP_DELAY_S="0", TEST_ADSP_DELAY_S="0",
            SOAK_DISABLE_AUTO_UNLOCK="0", TEST_DISABLE_AUTO_UNLOCK="0", SOAK_LOCKSCREEN_REPLAY="0",
        )
        self.env.pop("XL_FOLLOW", None)
        self.env.pop("XL_FOLLOW_KEEP", None)
        apfs = self.root / "tools" / "apfs"
        apfs.mkdir(parents=True)
        (apfs / "apfs.py").write_text(
            "import os, sys\n"
            "if sys.argv[1] == 'stat':\n"
            "    print('mode        %s (directory)  uid 0  gid 0' % os.environ.get('TEST_ROOT_MODE', '040755'))\n"
            "elif os.environ['TEST_METAL_BUNDLE'] == '1':\n"
            "    sys.stdout.buffer.write(bytes.fromhex('cffaedfe') + "
            "b'the window server stays on its existing renderer (metal_apps=2)')\n"
        )
        self.program("adb", """
case "$*" in
    devices) printf 'List of devices attached\nTEST\tdevice\n' ;;
    '-s TEST shell getprop ro.product.device') printf '%s\r\n' "$TEST_PRODUCT" ;;
    '-s TEST shell dumpsys battery') printf '  level: %s\r\n  temperature: %s\r\n' "$TEST_LEVEL" "$TEST_TEMP" ;;
    '-s TEST shell getprop sys.boot_completed') printf '1\r\n' ;;
    *) exit 1 ;;
esac
""")
        self.program("fastboot", """
[ "$1" = devices ] || exit 1
printf '%s' "$TEST_FASTBOOT"
""")
        self.program("xl", """
case "$1" in
    check-payload) exit "$TEST_PAYLOAD_EXIT" ;;
    ramdisk) touch uploaded ;;
    run)
        [ "$XL_REBOOT_AFTER:$XL_DETACH:$XL_ADB_SERIAL" = '1:0:TEST' ] || exit 1
        for arg in thermal=1 "thermal_stop=${SOAK_THERMAL_STOP_C:-60}" thermal_battery_stop=40 "thermal_rise_stop=$TEST_THERMAL_RISE" battery_stop=25 wdt=1; do
            case " $XL_CMDLINE " in *" $arg "*) ;; *) exit 1 ;; esac
        done
        set -- $(printf '%s\n' "$XL_CMDLINE" | tr ' ' '\n' | grep '^fb_hz=')
        [ "$#" = 1 ] && [ "$1" = "fb_hz=$TEST_FB_HZ" ] || exit 1
        if [ "$SOAK_CPU_PROFILE" = eight-core ]; then
            [ -z "${XL_FOLLOW-unset}" ] || exit 1
            for arg in bootcpu=0 cpus=8 ufs_native=1 apss_wdt_boot=1 cpu0_guard_on_return=1 \
                       cpu0_reset_after_return=1 "cpu0_reset_after=$((XL_SECS + 55))"; do
                case " $XL_CMDLINE " in *" $arg "*) ;; *) exit 1 ;; esac
            done
            case " $XL_CMDLINE " in *" bootcpu=7 "*|*" cpus=7 "*) exit 1 ;; esac
        else
            for arg in bootcpu=7 cpus=7; do
                case " $XL_CMDLINE " in *" $arg "*) ;; *) exit 1 ;; esac
            done
        fi
        case " $XL_CMDLINE :$SOAK_GPU_WORK_DVFS" in
            *" gpu_dvfs_work=1 "*:1) ;;
            *" gpu_dvfs_work="*|*:1) exit 41 ;;
        esac
        for radio in "wifi=$TEST_WLAN" "bt=$TEST_BLUETOOTH"; do
            case " $XL_CMDLINE " in
                *" $radio "*) ;;
                *) exit 31 ;;
            esac
        done
        case " $XL_CMDLINE " in
            *" wifi=0 "*" wifi=1 "*|*" wifi=1 "*" wifi=0 "*|*" bt=0 "*" bt=1 "*|*" bt=1 "*" bt=0 "*) exit 32 ;;
        esac
        case " $XL_CMDLINE " in
            *" touch_lat=0 "*" touch_lat=1 "*|*" touch_lat=1 "*" touch_lat=0 "*) exit 34 ;;
            *" touch_lat=$TEST_TOUCH_TRACE "*) ;;
            *) exit 33 ;;
        esac
        case " $XL_CMDLINE :${TEST_PMIC_FG:-0}" in
            *" pmic_charge="*) exit 35 ;;
            *" pmic_fg=1 "*:1|*" pmic_fg=2 "*:2) ;;
            *" pmic_fg="*) exit 36 ;;
            *:0) ;;
            *) exit 36 ;;
        esac
        case " $XL_CMDLINE :$TEST_TURNSTILE_BATCH" in
            *" turnstile_batch=1 "*:1) ;;
            *" turnstile_batch="*) exit 29 ;;
            *:0) ;;
            *) exit 30 ;;
        esac
        case " $XL_CMDLINE :$TEST_ADSP_DELAY_S" in
            *" adsp_start_delay=$TEST_ADSP_DELAY_S "*:*) [ "$TEST_ADSP_DELAY_S" != 0 ] || exit 27 ;;
            *" adsp_start_delay="*) exit 27 ;;
            *:0) ;;
            *) exit 28 ;;
        esac
        case "$XL_CMDLINE:$TEST_METAL" in
            *" metal=1 metal_apps=2:1") ;;
            *" metal_apps=2:"*) exit 1 ;;
            *:0) ;;
            *) exit 1 ;;
        esac
        case "$XL_CMDLINE:$TEST_UIM_READONLY" in
            *" pcie2_uiswitch=0 pcie2_no_sms=1:1") ;;
            *" pcie2_uiswitch=0 "*) exit 1 ;;
            *:0) ;;
            *) exit 1 ;;
        esac
        case " $XL_CMDLINE :$TEST_DSDS_PROBE" in
            *" pcie2_dsds_probe=1 "*:1)
                [ "$XL_FOLLOW:$XL_FOLLOW_KEEP" = '5:1' ] || exit 1 ;;
            *" pcie2_dsds_probe=1 "*) exit 1 ;;
            *:0) ;;
            *) exit 1 ;;
        esac
        case " $XL_CMDLINE :${TEST_HDB_SCREEN:-0}" in
            *" hdb_screen=1 "*":1") ;;
            *" hdb_screen="*) exit 25 ;;
            *":1") exit 26 ;;
        esac
        case " $XL_CMDLINE :${TEST_PCIE2_NR:-0}" in
            *" pcie2_nr=1 "*:1) ;;
            *" pcie2_nr=0 "*:0) ;;
            *) exit 1 ;;
        esac
        case " $XL_CMDLINE :$TEST_USB_GADGET" in
            *" usb_gadget=1 "*:1) ;;
            *" usb_gadget=2 "*:2) ;;
            *" usb_gadget=3 "*:3) ;;
            *" usb_gadget="*) exit 1 ;;
            *:0) ;;
            *) exit 1 ;;
        esac
        case "$TEST_POWER_PROFILE" in
            daily|startup-ramp)
                profile_args="pcie2_test=1 pcie2_bhi=2 pcie2_mhi=2"
                ramp_arg=${TEST_STARTUP_RAMP_S:-1}
                case " $XL_CMDLINE :$TEST_POWER_PROFILE" in
                    *" cpufreq_startup=$ramp_arg "*":startup-ramp") ;;
                    *" cpufreq_startup="*|*":startup-ramp") exit 1 ;;
                esac
                case " $XL_CMDLINE " in
                    *" ddr=0 "*|*" small_cores=0 "*|*" sched_equal_quantum="*) exit 1 ;;
                esac
                ;;
            isolated|equal-quantum)
                equal_quantum=0
                [ "$TEST_POWER_PROFILE" != equal-quantum ] || equal_quantum=1
                [ "$XL_FOLLOW_KEEP" = 1 ] || exit 1
                profile_args="small_cores=0 ddr=0 sched_equal_quantum=$equal_quantum power_trace=1 pcie2_test=0 pcie2_bhi=0 pcie2_mhi=0"
                case " $XL_CMDLINE " in
                    *" pcie2_test=1 "*|*" pcie2_bhi=2 "*|*" pcie2_mhi=2 "*) exit 1 ;;
                esac
                ;;
        esac
        for arg in $profile_args; do
            case " $XL_CMDLINE " in *" $arg "*) ;; *) exit 1 ;; esac
        done
        case " $XL_CMDLINE :${TEST_STARTUP_SYSCALLS:-0}" in
            *" startup_syscalls=1 "*":1") ;;
            *" startup_syscalls=2 "*":2") ;;
            *" startup_syscalls="*|*":1"|*":2") exit 1 ;;
        esac
        case " $XL_CMDLINE :$TEST_DISABLE_AUTO_UNLOCK" in
            *" autounlock=0 "*":1") ;;
            *" autounlock="*|*":1") exit 1 ;;
        esac
        case " $XL_CMDLINE :${TEST_VAR_STORE:-0}" in
            *" var_store=1 "*":1") ;;
            *" var_store="*|*":1") exit 35 ;;
        esac
        [ "$XL_USB_HANDOFF" = "$TEST_USB_HANDOFF" ] || exit 1
        if [ "$XL_USB_HANDOFF" = 1 ]; then
            exit "$TEST_RUN_EXIT"
        fi
        log_name="${TEST_LOG_STAMP:-20261130-123456}-run.log"
        printf '%s\n' "$TEST_LOG" > "logs/$log_name"
        ln -s "$log_name" logs/last.log
        printf 'result: returned 123 0\r  [logs/%s]\n' "$log_name"
        exit "$TEST_RUN_EXIT"
        ;;
    state) printf 'android\n' ;;
    *) exit 1 ;;
esac
""")

    def program(self, name, text):
        path = self.root / name
        path.write_text("#!/bin/sh\n" + text)
        path.chmod(0o755)

    def soak(self, **overrides):
        return subprocess.run(
            ["bash", "devices/thyme/soak.sh"], cwd=self.root, env=dict(self.env, **overrides),
            capture_output=True, text=True, timeout=10,
        )

    def test_xl_state_requires_a_fastboot_reply(self):
        shutil.copy2(ROOT / "xl", self.root / "xl")
        self.program("adb", """
[ "$*" = get-state ] && [ "$TEST_ANDROID" = 1 ] && echo device
""")
        self.program("fastboot", """
case "$*" in
    devices) printf '????????????\\tfastboot\\n' ;;
    'getvar product')
        if [ -z "$TEST_PRODUCT_REPLY" ]; then
            echo 'getvar:product FAILED (USB endpoint timeout)' >&2
            exit 1
        fi
        printf 'product: %s\\r\\n' "$TEST_PRODUCT_REPLY" ;;
    *) exit 1 ;;
esac
""")
        for product, android, expected in (
            ("", "0", "absent"), ("", "1", "android"),
            ("thyme", "0", "fastboot"), ("xnuloader", "0", "loader"),
        ):
            with self.subTest(product=product, android=android):
                env = dict(self.env, XDG_RUNTIME_DIR=str(self.root),
                           TEST_PRODUCT_REPLY=product, TEST_ANDROID=android)
                result = subprocess.run(["bash", "./xl", "state"], cwd=self.root, env=env,
                                        capture_output=True, text=True, timeout=10, check=True)
                self.assertEqual(result.stdout.strip(), expected)

    def run_xl(self, case, command="selftest"):
        shutil.copy2(ROOT / "xl", self.root / "xl")
        if command == "run":
            (self.root / "xnuloader").mkdir()
            self.program("xnuloader/mkpayload.py", 'test "$1" = -o && touch "$2"')
        self.program("adb", """
[ "$*" = get-state ] || exit 1
if [ -f rebooted ] || { [ "$TEST_CASE" = unacknowledged ] && [ -f dispatched ]; }; then
    echo device
fi
""")
        self.program("fastboot", r"""
printf '%s\n' "$*" >> usb-commands
case "$*" in
    devices)
        if [ ! -f rebooted ] && { [ "$TEST_CASE" != unacknowledged ] || [ ! -f dispatched ]; }; then
            printf 'XNULOADER\tfastboot\n'
        fi
        ;;
    'getvar product')
        if [ "$TEST_CASE" = stale ] && [ -f dispatched ]; then
            echo 'USB endpoint timeout' >&2
            exit 1
        fi
        echo 'product: xnuloader'
        ;;
    'getvar version') echo 'version: 0.6' ;;
    'stage run-payload.bin'|'oem log') echo OKAY ;;
    'oem logtail') touch tail_requested; echo OKAY ;;
    'oem selftest'|'oem run')
        touch dispatched
        if [ "$TEST_CASE" = unacknowledged ]; then
            echo 'FAILED (USB endpoint timeout)' >&2
            exit 1
        fi
        printf 'OKAY [  0.001s]\r\n'
        ;;
    'getvar result')
        [ "$TEST_CASE" != stale ] || exit 1
        if [ "$TEST_CASE" = live-log ]; then
            if [ ! -f failed_snapshot ]; then
                echo 'result: running'
            else
                echo 'result: returned 123 0'
            fi
        else
            echo 'result: selftest-ok 0 0'
        fi
        ;;
    get_staged*)
        case "$TEST_CASE" in
            missing-log) exit 1 ;;
            tail-log)
                [ -f tail_requested ] || exit 1
                printf '== LOG TAIL ==\nresult details\n' > "$2"
                ;;
            live-log)
                if [ -f snapshot ]; then
                    touch failed_snapshot
                    exit 1
                fi
                printf 'first live snapshot\n' > "$2"
                touch snapshot
                ;;
            *) printf 'return-path self test passed\n' > "$2" ;;
        esac
        ;;
    reboot)
        if [ "$TEST_CASE" = reboot-lost-reply ]; then
            touch rebooted
            exit 1
        fi
        echo OKAY
        ;;
    *) exit 1 ;;
esac
""")
        logs = self.root / "logs"
        logs.mkdir()
        (logs / "older.log").write_text("previous known-good run\n")
        (logs / "last.log").symlink_to("older.log")
        env = dict(self.env, XDG_RUNTIME_DIR=str(self.root), TEST_CASE=case,
                   XL_HOME="fastboot" if case == "reboot-lost-reply" else "android",
                   XL_DETACH="1" if case == "defer-result-detached" else "0",
                   XL_REBOOT_AFTER="1",
                   XL_KERNEL="image", XL_RAMDISK="none", XL_FOLLOW="0",
                   XL_LOG_TAIL="1" if case == "tail-log" else "0",
                   XL_CMDLINE="cpu0_reset_after_return=1" if case.startswith("defer-result") else "",
                   XL_SECS="30")
        # Advance the parent's clock by the time a USB poll and sleep could have consumed.
        clock = 'sleep() { echo "sleep $1" >> usb-commands; SECONDS=$((SECONDS + 50)); }'
        result = subprocess.run(
            ["bash", "-c", clock + '; source ./xl "$1"', "./xl", command],
            cwd=self.root, env=env, capture_output=True, text=True, timeout=10,
        )
        commands = (self.root / "usb-commands").read_text().splitlines()
        return result, commands

    def test_xl_unacknowledged_run_does_not_read_stale_result(self):
        result, commands = self.run_xl("unacknowledged")
        self.assertEqual(result.returncode, 2, result.stdout)
        self.assertIn("launch was not acknowledged", result.stderr)
        self.assertIn("USB endpoint timeout", result.stderr)
        self.assertIn("phone is back in Android", result.stdout)
        self.assertNotIn("getvar result", commands)
        self.assertNotIn("reboot", commands)

    def test_xl_recovery_is_bounded_with_stale_usb(self):
        result, commands = self.run_xl("stale")
        self.assertEqual(result.returncode, 2, result.stdout)
        self.assertIn("launch acknowledged", result.stdout)
        self.assertIn("state: stale-fastboot", result.stdout)
        self.assertEqual(commands.count("getvar product"), 5)
        self.assertNotIn("reboot", commands)
        self.assertNotIn("getvar current-slot", commands)

    def test_xl_missing_terminal_log_keeps_previous_log(self):
        result, commands = self.run_xl("missing-log")
        self.assertEqual(result.returncode, 2, result.stdout)
        self.assertIn("result: selftest-ok 0 0", result.stdout)
        self.assertIn("could not fetch the terminal log", result.stderr)
        self.assertEqual((self.root / "logs" / "last.log").readlink(), Path("older.log"))
        self.assertEqual(commands.count("reboot"), 1)

    def test_xl_acknowledged_run_updates_log(self):
        result, commands = self.run_xl("returned")
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("launch acknowledged", result.stdout)
        self.assertIn("result: selftest-ok 0 0", result.stdout)
        self.assertEqual((self.root / "logs" / "last.log").read_text(), "return-path self test passed\n")
        self.assertEqual(commands.count("reboot"), 1)

    def test_xl_missing_live_and_terminal_logs_keep_last_snapshot(self):
        result, commands = self.run_xl("live-log", "run")
        self.assertEqual(result.returncode, 2, result.stderr)
        self.assertIn("result: returned 123 0", result.stdout)
        self.assertIn("last live log:", result.stdout)
        [log] = (self.root / "logs").glob("*-run.log.live")
        self.assertEqual(log.read_text(), "first live snapshot\n")
        self.assertEqual(commands.count("oem log"), 2)
        self.assertFalse(list((self.root / "logs").glob("*.partial*")))

    def test_xl_short_terminal_log_stages_tail_before_upload(self):
        result, commands = self.run_xl("tail-log")
        self.assertEqual(result.returncode, 0, result.stderr)
        staged = next(i for i, command in enumerate(commands) if command.startswith("get_staged "))
        self.assertEqual(commands[staged - 1], "oem logtail")
        self.assertEqual((self.root / "logs" / "last.log").read_text(), "== LOG TAIL ==\nresult details\n")

    def test_xl_defers_queries_for_guarded_cpu0_run(self):
        result, commands = self.run_xl("defer-result", "run")
        self.assertEqual(result.returncode, 0, result.stderr)
        launch = commands.index("oem run")
        self.assertEqual(commands[launch + 1:launch + 3], ["sleep 34", "getvar result"])

    def test_xl_detached_guarded_cpu0_run_sends_no_queries_after_launch(self):
        result, commands = self.run_xl("defer-result-detached", "run")
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("result: launched (detached)", result.stdout)
        self.assertEqual(commands[-1], "oem run")

    def test_xl_reboot_lost_reply_checks_for_android(self):
        result, commands = self.run_xl("reboot-lost-reply")
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("reboot was not acknowledged", result.stderr)
        self.assertIn("phone is back in Android", result.stdout)
        self.assertEqual(commands.count("reboot"), 1)

    def test_private_companion_root_is_refused_before_upload(self):
        result = self.soak(TEST_ROOT_MODE="040700")
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("root directory must allow traversal", result.stdout + result.stderr)
        self.assertFalse((self.root / "uploaded").exists())

    def test_clean_timer(self):
        result = self.soak()
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("Android boot completed", result.stdout)
        self.assertIn("timed return verified", result.stdout)
        [log] = (self.root / "logs").glob("soak.*/kernel.log")
        self.assertEqual(log.read_text(), TIMER + "\n")

    def test_eight_core_soak_uses_guarded_cpu0_and_native_storage(self):
        loader = b"MZ" + LOG_POLICY + b"cpu0_guard_on_return=1\0"
        (self.root / "boot.img").write_bytes(boot_image(loader))
        result = self.soak(SOAK_CPU_PROFILE="eight-core", XL_FOLLOW="5")
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("eight-core scene", result.stdout)
        self.assertIn("timed return verified", result.stdout)

    def test_gpu_work_dvfs_is_opt_in(self):
        result = self.soak(SOAK_GPU_WORK_DVFS="1")
        self.assertEqual(result.returncode, 0, result.stderr)
        invalid = self.soak(SOAK_GPU_WORK_DVFS="2")
        self.assertNotEqual(invalid.returncode, 0)
        self.assertIn("SOAK_GPU_WORK_DVFS", invalid.stderr)

    def test_eight_core_soak_refuses_an_old_loader_before_upload(self):
        result = self.soak(SOAK_CPU_PROFILE="eight-core")
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("needs a thyme RAM loader with post-return recovery", result.stderr)
        self.assertFalse((self.root / "uploaded").exists())

    def test_eight_core_soak_rejects_usb_handoff_before_upload(self):
        result = self.soak(SOAK_CPU_PROFILE="eight-core", SOAK_USB_HANDOFF="1")
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("eight-core requires EFI USB", result.stderr)
        self.assertFalse((self.root / "uploaded").exists())

    def test_preflight_accepts_battery_below_thermal_cutoff(self):
        result = self.soak(TEST_TEMP="399")
        self.assertEqual(result.returncode, 0, result.stderr)

    def test_explicit_metal_app_scene(self):
        result = self.soak(SOAK_METAL_APPS="1", TEST_METAL="1")
        self.assertEqual(result.returncode, 0, result.stderr)

    def test_explicit_read_only_uim_scene(self):
        result = self.soak(SOAK_UIM_READONLY="1", TEST_UIM_READONLY="1")
        self.assertEqual(result.returncode, 0, result.stderr)

    def test_explicit_dual_sim_registration_probe(self):
        result = self.soak(SOAK_DSDS_PROBE="1", TEST_DSDS_PROBE="1",
                           SOAK_UIM_READONLY="1", TEST_UIM_READONLY="1")
        self.assertEqual(result.returncode, 0, result.stderr)

    def test_startup_ramp_keeps_daily_hardware_and_guards(self):
        result = self.soak(SOAK_POWER_PROFILE="startup-ramp", TEST_POWER_PROFILE="startup-ramp")
        self.assertEqual(result.returncode, 0, result.stderr)
        custom = self.soak(SOAK_POWER_PROFILE="startup-ramp", TEST_POWER_PROFILE="startup-ramp",
                           SOAK_STARTUP_RAMP_S="120", TEST_STARTUP_RAMP_S="120")
        self.assertEqual(custom.returncode, 0, custom.stderr)
        invalid = self.soak(SOAK_POWER_PROFILE="startup-ramp", SOAK_STARTUP_RAMP_S="601")
        self.assertNotEqual(invalid.returncode, 0)
        self.assertIn("SOAK_STARTUP_RAMP_S", invalid.stderr)

    def test_quiet_touch_trace_keeps_startup_ramp_and_guards(self):
        result = self.soak(SOAK_TOUCH_TRACE="0", TEST_TOUCH_TRACE="0",
                           SOAK_POWER_PROFILE="startup-ramp", TEST_POWER_PROFILE="startup-ramp")
        self.assertEqual(result.returncode, 0, result.stderr)

    def test_invalid_touch_trace_fails_before_upload(self):
        result = self.soak(SOAK_TOUCH_TRACE="2")
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("SOAK_TOUCH_TRACE", result.stderr)
        self.assertFalse((self.root / "uploaded").exists())

    def test_pmic_fg_is_opt_in_and_read_only(self):
        for mode in ("1", "2"):
            with self.subTest(mode=mode):
                (self.root / "logs/last.log").unlink(missing_ok=True)
                result = self.soak(SOAK_PMIC_FG=mode, TEST_PMIC_FG=mode)
                self.assertEqual(result.returncode, 0, result.stderr)
                (self.root / "uploaded").unlink()
        result = self.soak(SOAK_PMIC_FG="3")
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("SOAK_PMIC_FG", result.stderr)
        self.assertFalse((self.root / "uploaded").exists())

    def test_startup_syscalls_are_opt_in(self):
        result = self.soak(SOAK_STARTUP_SYSCALLS="1", TEST_STARTUP_SYSCALLS="1")
        self.assertEqual(result.returncode, 0, result.stderr)

    def test_startup_path_sampling_selects_mode_two(self):
        result = self.soak(SOAK_STARTUP_SYSCALLS="2", TEST_STARTUP_SYSCALLS="2")
        self.assertEqual(result.returncode, 0, result.stderr)

    def test_invalid_startup_syscalls_fail_before_upload(self):
        result = self.soak(SOAK_STARTUP_SYSCALLS="3")
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("SOAK_STARTUP_SYSCALLS", result.stderr)
        self.assertFalse((self.root / "uploaded").exists())

    def test_isolated_power_profiles_keep_guards(self):
        for profile in ("isolated", "equal-quantum"):
            with self.subTest(profile=profile):
                (self.root / "logs/last.log").unlink(missing_ok=True)
                result = self.soak(SOAK_POWER_PROFILE=profile, TEST_POWER_PROFILE=profile,
                                   SOAK_THERMAL_STOP_C="55", SOAK_POWER_TRACE="1")
                self.assertEqual(result.returncode, 0, result.stderr)

    def test_staged_thermal_profile_is_opt_in(self):
        for args in ({"SOAK_THERMAL_RISE": "off"}, {"SOAK_THERMAL_RISE": "staged", "SOAK_THERMAL_STOP_C": "55"}):
            result = self.soak(**args)
            self.assertNotEqual(result.returncode, 0)
            self.assertFalse((self.root / "uploaded").exists())
        kernel = self.root / "hakios-kernel"
        kernel.write_bytes(b"legacy kernel")
        result = self.soak(SOAK_THERMAL_RISE="staged", TEST_THERMAL_RISE="2")
        self.assertIn("rebuild the kernel", result.stderr)
        self.assertFalse((self.root / "uploaded").exists())
        kernel.write_bytes(b"thermal: staged chip limit:")
        result = self.soak(SOAK_THERMAL_RISE="staged", TEST_THERMAL_RISE="2")
        self.assertEqual(result.returncode, 0, result.stderr)

    def test_refresh_rate_is_explicit_and_validated(self):
        invalid = self.soak(SOAK_FB_HZ="120")
        self.assertNotEqual(invalid.returncode, 0)
        self.assertIn("SOAK_FB_HZ", invalid.stderr)
        self.assertFalse((self.root / "uploaded").exists())
        for hz in ("60", "90"):
            with self.subTest(hz=hz):
                (self.root / "logs/last.log").unlink(missing_ok=True)
                result = self.soak(SOAK_FB_HZ=hz, TEST_FB_HZ=hz)
                self.assertEqual(result.returncode, 0, result.stderr)

    def test_radio_profiles_disable_only_the_selected_radio(self):
        for profile, wlan, bluetooth in (("bluetooth-off", "1", "0"), ("wlan-off", "0", "1")):
            with self.subTest(profile=profile):
                (self.root / "logs/last.log").unlink(missing_ok=True)
                result = self.soak(SOAK_RADIO_PROFILE=profile, TEST_WLAN=wlan,
                                   TEST_BLUETOOTH=bluetooth)
                self.assertEqual(result.returncode, 0, result.stderr)

    def test_unknown_radio_profile_fails_before_upload(self):
        result = self.soak(SOAK_RADIO_PROFILE="off")
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("SOAK_RADIO_PROFILE", result.stderr)
        self.assertFalse((self.root / "uploaded").exists())

    def test_turnstile_batch_requires_opt_in_power_trace(self):
        for options in ({"SOAK_TURNSTILE_BATCH": "1"}, {"SOAK_TURNSTILE_BATCH": "2"}):
            result = self.soak(**options)
            self.assertNotEqual(result.returncode, 0)
            self.assertIn("SOAK_TURNSTILE_BATCH", result.stderr)
            self.assertFalse((self.root / "uploaded").exists())
        enabled = self.soak(SOAK_TURNSTILE_BATCH="1", SOAK_POWER_TRACE="1", TEST_TURNSTILE_BATCH="1")
        self.assertEqual(enabled.returncode, 0, enabled.stderr)

    def test_adsp_delay_is_opt_in_and_bounded(self):
        valid = self.soak(SOAK_ADSP_DELAY_S="12", TEST_ADSP_DELAY_S="12")
        self.assertEqual(valid.returncode, 0, valid.stderr)
        (self.root / "uploaded").unlink()
        for delay in ("31", "-1", "01", "yes"):
            with self.subTest(delay=delay):
                invalid = self.soak(SOAK_ADSP_DELAY_S=delay)
                self.assertNotEqual(invalid.returncode, 0)
                self.assertIn("SOAK_ADSP_DELAY_S", invalid.stderr)
                self.assertFalse((self.root / "uploaded").exists())

    def test_disable_springboard_auto_unlock(self):
        result = self.soak(SOAK_DISABLE_AUTO_UNLOCK="1", TEST_DISABLE_AUTO_UNLOCK="1")
        self.assertEqual(result.returncode, 0, result.stderr)

    def test_lock_screen_replay_requires_ordered_evidence_before_return(self):
        replay = "\n".join((
            "rwtouch: backlight active (factor 1000)",
            "console prefix rwtouch: frame lock-before 1080x2340 hash=f2ee13ff",
            "rwtouch: frame lock-control 1080x2340 hash=f2ee13ff",
            "hakios: input: a swipe up from the bottom edge: the unlock asked for",
            "hakios: unlock: the cover sheet was dismissed directly",
            "rwtouch: frame after-unlock 1080x2340 hash=7354a00c",
            "rwtouch: frame after-page 1080x2340 hash=248764d3",
        ))
        crashed = "launchd: (com.apple.backboardd [24]) exited due to SIGSEGV"
        for log, error in (
            (replay + "\n" + TIMER + "\n" + crashed, None),
            (TIMER + "\n" + replay, "missing replay evidence for backlight"),
            (replay.replace("was dismissed", "was unavailable") + "\n" + TIMER, "cover sheet dismissal"),
            (replay.replace("248764d3", "7354a00c") + "\n" + TIMER, "sampled scanout unchanged"),
            (crashed + "\n" + replay + "\n" + TIMER, "backboardd crashed during the replay"),
        ):
            with self.subTest(error=error):
                result = self.soak(SOAK_LOCKSCREEN_REPLAY="1", TEST_TOUCH_TRACE="0",
                                   TEST_HDB_SCREEN="1", TEST_DISABLE_AUTO_UNLOCK="1", TEST_LOG=log)
                if error:
                    self.assertNotEqual(result.returncode, 0)
                    self.assertIn(error, result.stderr)
                else:
                    self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
                    self.assertIn("cover-sheet dismissal and changed scanout verified", result.stdout)

    def test_var_store_is_opt_in(self):
        result = self.soak(SOAK_VAR_STORE="1", TEST_VAR_STORE="1")
        self.assertEqual(result.returncode, 0, result.stderr)
        invalid = self.soak(SOAK_VAR_STORE="2")
        self.assertNotEqual(invalid.returncode, 0)
        self.assertIn("SOAK_VAR_STORE must be 0 or 1", invalid.stderr)

    def test_invalid_power_profile_refused_before_uploading(self):
        result = self.soak(SOAK_POWER_PROFILE="unknown")
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("SOAK_POWER_PROFILE", result.stderr)
        self.assertFalse((self.root / "uploaded").exists())

    def test_live_screenshot_requires_explicit_option(self):
        enabled = self.soak(SOAK_HDB_SCREEN="1", TEST_HDB_SCREEN="1")
        self.assertEqual(enabled.returncode, 0, enabled.stderr)
        invalid = self.soak(SOAK_HDB_SCREEN="yes")
        self.assertNotEqual(invalid.returncode, 0)
        self.assertIn("SOAK_HDB_SCREEN must be 0 or 1", invalid.stderr)

    def test_usb_handoff_reset_and_failure(self):
        result = self.soak(SOAK_USB_HANDOFF="1", TEST_USB_HANDOFF="1")
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("USB handoff reset observed", result.stdout)
        self.assertNotIn("timed return verified", result.stdout)
        self.assertFalse(list((self.root / "logs").glob("soak.*/kernel.log")))
        failed = self.soak(SOAK_USB_HANDOFF="1", TEST_USB_HANDOFF="1", TEST_RUN_EXIT="2")
        self.assertNotEqual(failed.returncode, 0)
        self.assertIn("USB handoff run failed", failed.stderr)

    def test_usb_gadget_requires_handoff(self):
        refused = self.soak(SOAK_USB_GADGET="1")
        self.assertNotEqual(refused.returncode, 0)
        self.assertIn("requires SOAK_USB_HANDOFF=1", refused.stderr)
        self.assertFalse((self.root / "uploaded").exists())
        result = self.soak(SOAK_USB_HANDOFF="1", TEST_USB_HANDOFF="1",
                           SOAK_USB_GADGET="1", TEST_USB_GADGET="1")
        self.assertEqual(result.returncode, 0, result.stderr)

    def test_usbmux_profile_requires_handoff(self):
        refused = self.soak(SOAK_USB_GADGET="2")
        self.assertNotEqual(refused.returncode, 0)
        self.assertIn("requires SOAK_USB_HANDOFF=1", refused.stderr)
        self.assertFalse((self.root / "uploaded").exists())
        result = self.soak(SOAK_USB_HANDOFF="1", TEST_USB_HANDOFF="1",
                           SOAK_USB_GADGET="2", TEST_USB_GADGET="2")
        self.assertEqual(result.returncode, 0, result.stderr)
        result3 = self.soak(SOAK_USB_HANDOFF="1", TEST_USB_HANDOFF="1",
                            SOAK_USB_GADGET="3", TEST_USB_GADGET="3")
        self.assertEqual(result3.returncode, 0, result3.stderr)

    def test_pcie2_nr_boot_arg(self):
        result = self.soak(SOAK_PCIE2_NR="1", TEST_PCIE2_NR="1")
        self.assertEqual(result.returncode, 0, result.stderr)

    def test_legacy_timestamp_in_returned_log_path(self):
        result = self.soak(TEST_LOG_STAMP="123456")
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("timed return verified", result.stdout)

    def test_guard_exit_reported_without_power_trace(self):
        thermal = "--- thermal: cpu-1-3 reads 57.6 C during sustained rise: back to the loader ---"
        for guard in (GUARD, thermal):
            with self.subTest(guard=guard):
                (self.root / "logs/last.log").unlink(missing_ok=True)
                result = self.soak(TEST_LOG=guard, SOAK_POWER_TRACE="0")
                self.assertNotEqual(result.returncode, 0)
                self.assertIn("power guard exit recorded", result.stderr)
                self.assertNotIn("timed return verified", result.stdout)

    def test_early_or_unclean_exit(self):
        for log in ("", TIMER + "\npanic(cpu 7 caller 0x123): test"):
            with self.subTest(log=log):
                (self.root / "logs/last.log").unlink(missing_ok=True)
                result = self.soak(TEST_LOG=log)
                self.assertNotEqual(result.returncode, 0)
                self.assertIn("does not show a clean timed return", result.stderr)

    def test_daily_ram_boot_requires_untimed_eight_core_images(self):
        loader = self.root / "xnu-usb.img"
        loader.write_bytes(boot_image(b"MZ" + LOG_POLICY + b"cpu0_guard_on_return=1\0"))
        for name in ("root.apfs", "system.apfs", "hakios-kernel"):
            (self.root / name).write_bytes(b"image")
        build = self.root / "xnuloader"
        build.mkdir()
        (build / "mkpayload.py").write_text(
            "from pathlib import Path\nimport sys\n"
            "Path(sys.argv[sys.argv.index('-o') + 1]).write_bytes(b'payload')\n"
            "Path('boot-cmdline').write_text(sys.argv[sys.argv.index('--cmdline') + 1])\n"
        )
        args = [sys.executable, str(self.root / "devices/thyme/ram-boot.py"),
                "--check", "--bundle-dir", str(self.root)]
        result = subprocess.run(args, cwd=self.root, text=True, capture_output=True)
        self.assertIn("Rebuild xnu-usb.img", result.stderr)
        loader.write_bytes(boot_image(b"MZ" + LOG_POLICY + b"cpu0_ram=1\0"))
        result = subprocess.run(args, cwd=self.root, text=True, capture_output=True)
        self.assertIn("Rebuild hakios-kernel", result.stderr)
        (self.root / "hakios-kernel").write_bytes(b"XNULIVE3")
        result = subprocess.run(args, cwd=self.root, text=True, capture_output=True)
        self.assertEqual(result.returncode, 0, result.stderr)
        tokens = (self.root / "boot-cmdline").read_text().split()
        self.assertEqual([arg for arg in tokens if arg.startswith("cpus=")], ["cpus=8"])
        self.assertEqual([arg for arg in tokens if arg.startswith("bootcpu=")], ["bootcpu=0"])
        self.assertNotIn("autounlock=0", tokens)
        self.assertTrue({"cpu0_ram=1", "apss_wdt_boot=1", "ufs_native=1",
                         "thermal_stop=60", "thermal_battery_stop=40",
                         "thermal_rise_stop=1", "wdt=1"} <= set(tokens))
        self.assertFalse(any(arg.startswith(("loader_return_after=", "cpu0_reset_after=")) for arg in tokens))

    def test_daily_staged_thermal_keeps_untimed_guards(self):
        (self.root / "xnu-usb.img").write_bytes(boot_image(b"MZ" + LOG_POLICY + b"cpu0_ram=1\0"))
        for name in ("root.apfs", "system.apfs", "hakios-kernel"):
            (self.root / name).write_bytes(b"XNULIVE3")
        build = self.root / "xnuloader"
        build.mkdir()
        (build / "mkpayload.py").write_text(
            "from pathlib import Path\nimport sys\n"
            "Path(sys.argv[sys.argv.index('-o') + 1]).write_bytes(b'payload')\n"
            "Path('boot-cmdline').write_text(sys.argv[sys.argv.index('--cmdline') + 1])\n"
        )
        args = [sys.executable, str(self.root / "devices/thyme/ram-boot.py"),
                "--check", "--bundle-dir", str(self.root), "--staged-thermal", "--manual-unlock"]
        result = subprocess.run(args, cwd=self.root, text=True, capture_output=True)
        self.assertIn("Rebuild hakios-kernel with staged thermal protection", result.stderr)
        self.assertFalse((self.root / "boot-cmdline").exists())

        (self.root / "hakios-kernel").write_bytes(b"XNULIVE3\0thermal: staged chip limit:")
        result = subprocess.run(args, cwd=self.root, text=True, capture_output=True)
        self.assertEqual(result.returncode, 0, result.stderr)
        tokens = (self.root / "boot-cmdline").read_text().split()
        self.assertEqual([arg for arg in tokens if arg.startswith("thermal_rise_stop=")], ["thermal_rise_stop=2"])
        self.assertEqual([arg for arg in tokens if arg.startswith("autounlock=")], ["autounlock=0"])
        self.assertTrue({"cpus=8", "cpu0_ram=1", "apss_wdt_boot=1", "thermal_stop=60",
                         "thermal_battery_stop=40", "wdt=1"} <= set(tokens))
        self.assertFalse(any(arg.startswith(("loader_return_after=", "cpu0_reset_after=")) for arg in tokens))

        config = self.root / "devices/thyme/ram.args"
        config.write_text(config.read_text().strip() + " thermal_battery_stop=0\n")
        result = subprocess.run(args, cwd=self.root, text=True, capture_output=True)
        self.assertIn("Staged thermal protection requires thermal_battery_stop=40", result.stderr)

    def test_loader_policy_checked_before_usb(self):
        for contents in (boot_image(b"MZlegacy"), boot_image(b"MZlegacy", LOG_POLICY), b"ANDROID!"):
            with self.subTest(bytes=len(contents)):
                (self.root / "boot.img").write_bytes(contents)
                result = self.soak()
                self.assertNotEqual(result.returncode, 0)
                self.assertIn("Rebuild xnu-usb.img", result.stderr)
                self.assertFalse((self.root / "uploaded").exists())

    def test_loader_failure(self):
        result = self.soak(TEST_RUN_EXIT="2")
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("no clean loader return", result.stderr)

    def test_preflight_refuses_before_uploading(self):
        for overrides in (
            {"TEST_LEVEL": "39"}, {"TEST_PRODUCT": "umi"}, {"XL_ADB_SERIAL": "OTHER"},
            {"TEST_TEMP": "400"}, {"SOAK_THERMAL_STOP_C": "61"},
            {"SOAK_UIM_READONLY": "all"}, {"SOAK_DSDS_PROBE": "all"},
            {"SOAK_DISABLE_AUTO_UNLOCK": "no"},
            {"TEST_FASTBOOT": "OTHER fastboot"}, {"SOAK_STEP": "00"}, {"SOAK_USB_HANDOFF": "all"}, {"TEST_PAYLOAD_EXIT": "1"}, {"SOAK_METAL_APPS": "all"},
            {"SOAK_METAL_APPS": "1", "TEST_METAL_BUNDLE": "0"},
            {"SOAK_UFS_NATIVE": "4"},
            {"SOAK_PCIE2_NR": "2"},
        ):
            with self.subTest(overrides=overrides):
                result = self.soak(**overrides)
                self.assertNotEqual(result.returncode, 0)
                self.assertFalse((self.root / "uploaded").exists())


if __name__ == "__main__":
    unittest.main()
