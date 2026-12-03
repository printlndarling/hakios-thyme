#!/usr/bin/env python3
"""Start a locally prepared Xiaomi Mi 10S HakiOS bundle from RAM."""
import argparse
import hashlib
import json
import os
import platform
import re
import shutil
import stat
import struct
import subprocess
import sys
import tempfile
import time
import urllib.parse
import urllib.request
import zipfile
import zlib
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
CACHE = ROOT / "out" / "thyme-ram-boot"
FILES = {
    "xnu-usb.img": "devices/thyme/prebuilt/xnu-usb.img",
    "hakios-kernel": "hakios-kernel",
    "root.apfs": "userland/root.apfs",
    "system.apfs": "userland/system.apfs",
}
PLATFORMS = {"Windows": "windows", "Linux": "linux", "Darwin": "darwin"}
BOOT_ARGS_LIMIT = 607
PAYLOAD_LIMIT = 66_060_288
THYME_FD_SIZE = 0x300000
RAM_LOG_POLICY = b"hakios-thyme-ram-only-logs-v1\0"


def download(url):
    if urllib.parse.urlsplit(url).scheme != "https":
        raise ValueError("Downloads require HTTPS")
    response = urllib.request.urlopen(url, timeout=60)
    if urllib.parse.urlsplit(response.geturl()).scheme != "https":
        response.close()
        raise ValueError("The download redirected away from HTTPS")
    return response


def sha256(path):
    with path.open("rb") as file:
        checksum = hashlib.sha256()
        for block in iter(lambda: file.read(1024 * 1024), b""):
            checksum.update(block)
    return checksum.hexdigest()


def bundle_from_url(url):
    with download(url) as response:
        manifest = json.loads(response.read(65_537))
    if not isinstance(manifest, dict) or manifest.get("device") != "thyme" or manifest.get("version") != 1:
        raise ValueError("Expected a version 1 thyme image manifest")
    entries = manifest.get("files")
    if not isinstance(entries, dict) or set(entries) != FILES.keys():
        raise ValueError("The manifest must name exactly the four thyme bundle files")

    result = {}
    for name, entry in entries.items():
        digest = entry.get("sha256") if isinstance(entry, dict) else None
        source = entry.get("url") if isinstance(entry, dict) else None
        if not isinstance(digest, str) or not re.fullmatch(r"[0-9a-fA-F]{64}", digest):
            raise ValueError(f"Invalid SHA-256 for {name}")
        if not isinstance(source, str) or not source:
            raise ValueError(f"Missing download URL for {name}")
        digest = digest.lower()
        target = CACHE / "images" / digest / name
        target.parent.mkdir(parents=True, exist_ok=True)
        if not target.is_file() or not target.stat().st_size or sha256(target) != digest:
            print(f"Downloading {name}", flush=True)
            with tempfile.TemporaryDirectory(dir=target.parent) as folder:
                part = Path(folder) / name
                with download(urllib.parse.urljoin(url, source)) as response, part.open("wb") as out:
                    shutil.copyfileobj(response, out)
                if not part.stat().st_size or sha256(part) != digest:
                    raise ValueError(f"SHA-256 mismatch for {name}")
                part.replace(target)
        result[name] = target
    return result


def local_bundle(directory):
    if directory is None and (ROOT / "thyme-bundle").is_dir():
        directory = ROOT / "thyme-bundle"
    files = {name: directory / name if directory else ROOT / rel for name, rel in FILES.items()}
    missing = [str(path) for path in files.values() if not path.is_file() or path.stat().st_size == 0]
    if missing:
        raise ValueError("Missing images:\n  " + "\n  ".join(missing) +
                         "\nSupply a prepared bundle with --bundle-dir or a trusted HTTPS --bundle-url. "
                         "See the README for how to build the private images.")
    return files


def check_loader(path, *, eight_cores=False, untimed_cpu0=False):
    """Require a thyme USB loader that keeps diagnostics in RAM."""
    failure = "Rebuild xnu-usb.img with the current devices/thyme/build-loader.sh for RAM-only logs"
    with path.open("rb") as source:
        header = source.read(44)
        if len(header) != 44 or header[:8] != b"ANDROID!":
            raise ValueError(failure)
        size = struct.unpack_from("<I", header, 8)[0]
        page, version = struct.unpack_from("<II", header, 36)
        if version != 1 or page not in (2048, 4096, 16384) or not 0 < size <= 8 << 20:
            raise ValueError(failure)
        source.seek(page)
        compressed = source.read(size)
    if len(compressed) != size:
        raise ValueError(failure)

    inflater = zlib.decompressobj(16 + zlib.MAX_WBITS)
    blob = inflater.decompress(compressed, 8 << 20)
    if not inflater.eof or blob[56:60] != b"ARM\x64":
        raise ValueError(failure)
    start = blob.find(b"XNUP", THYME_FD_SIZE, THYME_FD_SIZE + 4096)
    if start < 0 or len(blob) - start < 8:
        raise ValueError(failure)
    end = start + 8 + struct.unpack_from("<I", blob, start + 4)[0]
    if end > len(blob) or len(blob) - end >= 16 or any(blob[end:]):
        raise ValueError(failure)

    at = start + 8
    loader = None
    usb = False
    while at + 24 <= end:
        name, length, reserved = struct.unpack_from("<16sII", blob, at)
        at += 24
        if not any(name):
            if (at == end and not length and not reserved and usb and loader is not None
                    and loader.startswith(b"MZ") and RAM_LOG_POLICY in loader):
                if eight_cores and b"cpu0_guard_on_return=1\0" not in loader:
                    raise ValueError("Eight-core soak needs a thyme RAM loader with post-return recovery")
                if untimed_cpu0 and b"cpu0_ram=1\0" not in loader:
                    raise ValueError("Rebuild xnu-usb.img for untimed eight-core RAM boot")
                return
            break
        data_end = at + length
        next_entry = at + ((length + 15) & ~15)
        if next_entry > end or reserved:
            break
        if name.rstrip(b"\0") == b"loader.efi":
            if loader is not None:
                break
            loader = blob[at:data_end]
        if name.rstrip(b"\0") == b"usb":
            usb = blob[at:data_end] == b"1\0"
        at = next_entry
    raise ValueError(failure)


def platform_tools():
    adb, fastboot = shutil.which("adb"), shutil.which("fastboot")
    if adb and fastboot:
        return adb, fastboot
    system = platform.system()
    suffix = ".exe" if system == "Windows" else ""
    names = ("adb" + suffix, "fastboot" + suffix)
    required = set(names)
    if suffix:
        required.update(("AdbWinApi.dll", "AdbWinUsbApi.dll"))
    if system not in PLATFORMS:
        raise ValueError(f"Android Platform-Tools are needed on {system}")
    folder = CACHE / PLATFORMS[system]
    if not all((folder / name).is_file() for name in required):
        folder.mkdir(parents=True, exist_ok=True)
        print("Downloading Google Android Platform-Tools", flush=True)
        url = "https://dl.google.com/android/repository/platform-tools-latest-" + PLATFORMS[system] + ".zip"
        with tempfile.TemporaryDirectory(dir=folder.parent) as temporary:
            archive = Path(temporary) / "tools.zip"
            with download(url) as response, archive.open("wb") as out:
                shutil.copyfileobj(response, out)
            with zipfile.ZipFile(archive) as sdk:
                for name in required:
                    member = "platform-tools/" + name
                    if member not in sdk.namelist():
                        raise ValueError(f"The Platform-Tools archive did not contain {name}")
                    extracted = Path(temporary) / name
                    with sdk.open(member) as source, extracted.open("wb") as target:
                        shutil.copyfileobj(source, target)
                    if not suffix:
                        extracted.chmod(0o755)
                for name in required:
                    (Path(temporary) / name).replace(folder / name)
    return tuple(str(folder / name) for name in names)


def command(program, *args, timeout=30, check=True):
    result = subprocess.run([program, *map(str, args)], stdout=subprocess.PIPE,
                            stderr=subprocess.STDOUT, text=True, errors="replace", timeout=timeout)
    if check and result.returncode:
        raise ValueError(f"{Path(program).name} {args[0]} failed:\n{result.stdout.strip()}")
    return result.stdout


def devices(program, state):
    return [fields[0] for line in command(program, "devices").splitlines()
            if len(fields := line.split()) >= 2 and fields[1] == state]


def fastboot_args(serial):
    return ("-s", serial) if serial and not re.fullmatch(r"\?+", serial) else ()


def wait_for_device(fastboot, product, deadline):
    while time.monotonic() < deadline:
        attached = devices(fastboot, "fastboot")
        if len(attached) > 1:
            raise ValueError("Disconnect other fastboot devices")
        if attached:
            candidate = attached[0]
            try:
                output = command(fastboot, *fastboot_args(candidate), "getvar", "product", timeout=5, check=False)
            except subprocess.TimeoutExpired:
                time.sleep(1)
                continue
            if re.search(rf"^product:\s*{re.escape(product)}\s*$", output, re.MULTILINE):
                return candidate
        time.sleep(2)
    raise ValueError(f"Timed out waiting for {product} over fastboot")


def preflight(adb):
    attached = devices(adb, "device")
    if len(attached) != 1 or ":" in attached[0]:
        raise ValueError("Connect one authorized Xiaomi Mi 10S over USB, running Android")
    serial = attached[0]
    if command(adb, "-s", serial, "shell", "getprop", "ro.product.device").strip() != "thyme":
        raise ValueError("The Android device did not identify itself as thyme")
    battery = command(adb, "-s", serial, "shell", "dumpsys", "battery")
    level = re.search(r"^\s*level:\s*(\d+)\s*$", battery, re.MULTILINE)
    temp = re.search(r"^\s*temperature:\s*(\d+)\s*$", battery, re.MULTILINE)
    if not level or not temp or int(level[1]) < 40 or int(temp[1]) >= 400:
        raise ValueError("RAM boot requires at least 40% charge and battery temperature below 40 °C")
    return serial


def check_companion_root(root_image):
    result = subprocess.run(
        [sys.executable, str(ROOT / "tools/apfs/apfs.py"), "stat", str(root_image), "/", "-v", "redwood"],
        capture_output=True, text=True, timeout=30,
    )
    mode = re.search(r"^mode\s+([0-7]{6})\s", result.stdout, re.MULTILINE)
    if result.returncode or not mode or not stat.S_ISDIR(int(mode[1], 8)):
        raise ValueError("Cannot read the redwood APFS root directory")
    if not int(mode[1], 8) & stat.S_IXOTH:
        raise ValueError("The redwood APFS root directory must allow traversal by service accounts (use mode 0755)")


def check_app_metal(root_image):
    result = subprocess.run(
        [sys.executable, str(ROOT / "tools/apfs/apfs.py"), "cat", str(root_image),
         "/lib/HakiosMetal.bundle/HakiosMetal"],
        stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=30,
    )
    marker = b"the window server stays on its existing renderer (metal_apps=2)"
    if (result.returncode or not result.stdout.startswith(b"\xcf\xfa\xed\xfe")
            or marker not in result.stdout):
        raise ValueError("App Metal needs a thyme root image built with the current METAL_PLUGIN=ca")


def build_payload(files, payload, metal_apps=False, staged_thermal=False, manual_unlock=False):
    check_companion_root(files["root.apfs"])
    kernel = files["hakios-kernel"].read_bytes()
    if b"XNULIVE3" not in kernel:
        raise ValueError("Rebuild hakios-kernel for untimed eight-core RAM boot")
    base_args = (ROOT / "devices/thyme/ram.args").read_text().split()
    if staged_thermal:
        if b"thermal: staged chip limit:" not in kernel:
            raise ValueError("Rebuild hakios-kernel with staged thermal protection")
        required = {
            "cpufreq": "1", "thermal": "1", "thermal_stop": "60", "thermal_battery_stop": "40",
            "thermal_rise_stop": "1", "battery": "1", "wdt": "1",
        }
        for key, value in required.items():
            if [arg for arg in base_args if arg.startswith(f"{key}=")] != [f"{key}={value}"]:
                raise ValueError(f"Staged thermal protection requires {key}={value} in ram.args")
        base_args[base_args.index("thermal_rise_stop=1")] = "thermal_rise_stop=2"
    args = " ".join(arg for arg in base_args if not arg.startswith(("bootcpu=", "cpus=")))
    cmdline = (f"epoch={int(time.time())} sb_delay=8 debug=0x8 rd=md0 "
               f"{args} bootcpu=0 cpus=8 small_cores_after=0 cpu0_ram=1 apss_wdt_boot=1 "
               "pcie2_test=1 pcie2_bhi=2 ufs=2 ufs_native=1 pcie2_msi=1 pcie2_sid=5 pcie2_mhi=2 pcie2_nr=0")
    if metal_apps:
        check_app_metal(files["root.apfs"])
        cmdline += " metal=1 metal_apps=2"
    if manual_unlock:
        cmdline += " autounlock=0"
    mac_file = ROOT / "fw-wifi" / "mac"
    if mac_file.is_file():
        mac = mac_file.read_text().strip()
        if not re.fullmatch(r"(?:[0-9a-fA-F]{2}:){5}[0-9a-fA-F]{2}", mac):
            raise ValueError("fw-wifi/mac does not contain a Wi-Fi MAC address")
        cmdline += " wifi_mac=" + mac
    if len(cmdline.encode("ascii")) >= BOOT_ARGS_LIMIT:
        raise ValueError("The boot arguments exceed the loader limit")
    subprocess.run([sys.executable, str(ROOT / "xnuloader/mkpayload.py"), "-o", str(payload),
                    f"kernel={files['hakios-kernel']}", f"ramdisk={files['root.apfs']}",
                    "--cmdline", cmdline, "--no-version"], check=True)
    if payload.stat().st_size > PAYLOAD_LIMIT:
        raise ValueError(f"Kernel payload exceeds the thyme limit of {PAYLOAD_LIMIT:,} bytes")


def ram_boot(adb, fastboot, files, payload):
    android = preflight(adb)
    if devices(fastboot, "fastboot"):
        raise ValueError("Disconnect other fastboot devices before rebooting thyme")
    print("Entering the thyme bootloader", flush=True)
    command(adb, "-s", android, "reboot", "bootloader")
    serial = wait_for_device(fastboot, "thyme", time.monotonic() + 60)
    try:
        unlocked = command(fastboot, *fastboot_args(serial), "getvar", "unlocked", check=False)
        if not re.search(r"^unlocked:\s*yes\s*$", unlocked, re.IGNORECASE | re.MULTILINE):
            info = command(fastboot, *fastboot_args(serial), "oem", "device-info", check=False)
            if not re.search(r"Device unlocked:\s*true\b", info, re.IGNORECASE):
                raise ValueError("Fastboot did not confirm an unlocked bootloader")
        command(fastboot, *fastboot_args(serial), "boot", files["xnu-usb.img"], timeout=40)
        serial = wait_for_device(fastboot, "xnuloader", time.monotonic() + 60)
        print("Uploading system.apfs to RAM. Keep the USB cable connected.", flush=True)
        command(fastboot, *fastboot_args(serial), "oem", "ramdisk")
        command(fastboot, *fastboot_args(serial), "stage", files["system.apfs"], timeout=1800)
        command(fastboot, *fastboot_args(serial), "stage", payload, timeout=60)
        command(fastboot, *fastboot_args(serial), "oem", "run")
    except (ValueError, OSError, subprocess.SubprocessError, KeyboardInterrupt):
        try:
            if devices(fastboot, "fastboot") == [serial]:
                command(fastboot, *fastboot_args(serial), "reboot", check=False)
        except (ValueError, OSError, subprocess.SubprocessError):
            pass
        raise
    print("RAM boot requested. Wait for SpringBoard. Restart the phone to return to Android.")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    bundle = parser.add_mutually_exclusive_group()
    bundle.add_argument("--bundle-dir", type=Path, help="directory holding the four image files")
    bundle.add_argument("--bundle-url", help="trusted HTTPS manifest for first-run image download")
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--check", action="store_true", help="prepare and validate the payload without USB")
    mode.add_argument("--preflight", action="store_true", help="check Android and print the USB serial without booting")
    mode.add_argument("--check-loader", type=Path, help="verify a thyme USB loader keeps its logs in RAM")
    mode.add_argument("--check-eight-core-loader", type=Path, help="verify support for eight-core RAM recovery")
    mode.add_argument("--check-companion-root", type=Path, help="verify the APFS root is traversable by service accounts")
    mode.add_argument("--check-metal-apps", type=Path, help="validate a root image supports the app-only Metal profile")
    parser.add_argument("--metal-apps", action="store_true", help="enable application Metal while keeping the regular compositor")
    parser.add_argument("--staged-thermal", action="store_true", help="use staged startup cooling before a thermal return")
    parser.add_argument("--manual-unlock", action="store_true", help="keep the lock screen up for a manual swipe")
    args = parser.parse_args()
    url = args.bundle_url
    if url is None and args.bundle_dir is None:
        url = os.environ.get("HAKIOS_THYME_BUNDLE_URL")

    try:
        if args.preflight:
            adb = shutil.which("adb")
            if adb is None:
                raise ValueError("Put Android Platform-Tools adb on PATH")
            print(preflight(adb))
            return
        if args.check_loader or args.check_eight_core_loader:
            check_loader(args.check_loader or args.check_eight_core_loader,
                         eight_cores=args.check_eight_core_loader is not None)
            return
        if args.check_companion_root:
            check_companion_root(args.check_companion_root)
            return
        if args.check_metal_apps:
            check_app_metal(args.check_metal_apps)
            return
        files = bundle_from_url(url) if url else local_bundle(args.bundle_dir)
        check_loader(files["xnu-usb.img"], untimed_cpu0=True)
        with tempfile.TemporaryDirectory() as folder:
            payload = Path(folder) / "run-payload.bin"
            build_payload(files, payload, metal_apps=args.metal_apps, staged_thermal=args.staged_thermal,
                          manual_unlock=args.manual_unlock)
            if not args.check:
                ram_boot(*platform_tools(), files, payload)
    except (ValueError, OSError, subprocess.SubprocessError, zipfile.BadZipFile, zlib.error, KeyboardInterrupt) as error:
        parser.exit(1, f"RAM boot: {error or 'interrupted'}\n")


if __name__ == "__main__":
    main()
