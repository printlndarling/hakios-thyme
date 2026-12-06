#!/usr/bin/env python3
"""Verify the USB installation proxy against the live application registry."""

import argparse
from contextlib import contextmanager
import ctypes as c
import os
from pathlib import Path
import plistlib
import re
import runpy
import socket
import subprocess
import sys
import tempfile
import time
import uuid

fixture = runpy.run_path(str(Path(__file__).with_name("test-lockdown-pairing.py")))
check, query = fixture["check"], fixture["query"]
APPROVAL, HDB = fixture["APPROVAL"], fixture["HDB"]
VOID = c.c_void_p
PTR = c.POINTER(VOID)
CLIENT_NAME = b"thyme-app-inventory-test"
INSTALLATION = "com.apple.mobile.installation_proxy"


class Inventory:
    def __init__(self, locator):
        self.lockdown = fixture["Lockdown"](locator)
        self.lib = self.lockdown.lib
        self.lib.instproxy_client_start_service.argtypes = [VOID, PTR, c.c_char_p]
        self.lib.instproxy_client_free.argtypes = [VOID]
        self.lib.instproxy_browse.argtypes = [VOID, VOID, PTR]
        self.lib.instproxy_lookup.argtypes = [VOID, c.POINTER(c.c_char_p), VOID, PTR]
        self.plist = c.CDLL("libplist-2.0.so.4")
        self.plist.plist_from_xml.argtypes = [c.c_char_p, c.c_uint32, PTR]
        self.plist.plist_to_xml.argtypes = [VOID, PTR, c.POINTER(c.c_uint32)]
        self.plist.plist_free.argtypes = [VOID]
        self.libc = c.CDLL(None)
        self.libc.free.argtypes = [VOID]

    @contextmanager
    def connection(self):
        device, client = VOID(), VOID()
        check("idevice_new", self.lib.idevice_new(c.byref(device), self.lockdown.locator), 0)
        try:
            check("instproxy_client_start_service", self.lib.instproxy_client_start_service(device, c.byref(client), CLIENT_NAME), 0)
            try:
                yield client
            finally:
                self.lib.instproxy_client_free(client)
        finally:
            self.lib.idevice_free(device)

    def perform(self, method, client, options, *args):
        source = plistlib.dumps(options)
        opts, result, xml = VOID(), VOID(), VOID()
        self.plist.plist_from_xml(source, len(source), c.byref(opts))
        if not opts.value:
            raise ValueError("invalid libplist test options")
        try:
            call = getattr(self.lib, "instproxy_" + method)
            check("stock installation proxy " + method, call(client, *args, opts, c.byref(result)), 0)
            if not result.value:
                raise RuntimeError("stock client returned no result plist")
            size = c.c_uint32()
            self.plist.plist_to_xml(result, c.byref(xml), c.byref(size))
            return plistlib.loads(c.string_at(xml, size.value))
        finally:
            self.plist.plist_free(opts)
            if result.value:
                self.plist.plist_free(result)
            self.libc.free(xml)


def app_paths(entries):
    return {item["CFBundleIdentifier"]: item["Path"].rstrip("/") for item in entries}


def compare_paths(label, actual, local):
    if actual != local:
        common = actual.keys() & local.keys()
        changed = sorted(key for key in common if actual[key] != local[key])
        raise RuntimeError(
            f"{label}: {len(local)} local, {len(actual)} USB, "
            f"missing {sorted(local.keys() - actual.keys())}, "
            f"extra {sorted(actual.keys() - local.keys())}, changed paths {changed}"
        )
    print(f"{label} {len(local)} exact matches", flush=True)


def read_inventory(inventory, client, local):
    attrs = ["CFBundleIdentifier", "Path", "ApplicationType", "CFBundleExecutable"]
    options = {"ApplicationType": "Any", "ReturnAttributes": attrs}
    apps = inventory.perform("browse", client, options)
    paths = app_paths(apps)
    check("nonempty registered application count", len(paths) > 0, True)
    print(f"LaunchServices returned {len(paths)} applications", flush=True)
    compare_paths("USB inventory matches on-device uicache paths", paths, local)
    check("Browse limits returned fields", all(set(app).issubset(attrs) for app in apps), True)

    for kind in ("System", "User"):
        using_filter = inventory.perform("browse", client, dict(options, ApplicationType=kind))
        expected = {app["CFBundleIdentifier"] for app in apps if app.get("ApplicationType") == kind}
        check(f"Browse {kind} application filter",
              {app["CFBundleIdentifier"] for app in using_filter} == expected, True)

    bundle = "com.apple.Preferences"
    check("Settings exists in local registry", bundle in paths, True)
    identifiers = (c.c_char_p * 3)(bundle.encode(), b"com.hakios.inventory.missing", None)
    lookup_attrs = ["CFBundleIdentifier", "Path", "CFBundleExecutable"]
    lookup = inventory.perform("lookup", client, {"ReturnAttributes": lookup_attrs}, identifiers)
    check("Lookup selected existing ID only", sorted(lookup), [bundle])
    check("Lookup path agrees with Browse", lookup[bundle]["Path"].rstrip("/"), paths[bundle])
    check("Lookup returns requested attributes", set(lookup[bundle]) == set(lookup_attrs), True)
    check("system application metadata is available", any(app.get("ApplicationType") == "System" for app in apps), True)


def check_cli(locator, local):
    command = ["ideviceinstaller", "-u", locator, "-l", "-o", "list_all,xml"]
    result = subprocess.run(command, capture_output=True, timeout=25)
    start = result.stdout.find(b"<?xml")
    end = result.stdout.find(b"</plist>", start)
    if result.returncode != 0 or start < 0 or end < 0:
        error = (result.stderr + result.stdout).decode(errors="replace").replace(locator, "thyme-usb-[local]")[:360]
        raise RuntimeError(f"stock ideviceinstaller list failed ({result.returncode}): {error}")
    entries = plistlib.loads(result.stdout[start:end + len(b"</plist>")])
    compare_paths("stock ideviceinstaller lists the live registry", app_paths(entries), local)


def raw_session(locator, pins, record, credentials, inventory, local):
    address = os.environ["USBMUXD_SOCKET_ADDRESS"].removeprefix("UNIX:")
    mux, request = fixture["mux_request"], fixture["plist_request"]
    entry = next(item for item in mux(address, {"MessageType": "ListDevices"})["DeviceList"]
                 if item["Properties"]["SerialNumber"] == locator)

    def connect(port, switch=False):
        return mux(address, {"MessageType": "Connect", "DeviceID": entry["DeviceID"],
                             "PortNumber": socket.htons(port)}, switch=switch)

    offer = {"Request": "StartService", "Service": INSTALLATION}
    check("installation service closed without authorization", connect(62082)["Number"], 3)
    with connect(62078, switch=True) as (reply, stream):
        check("Lockdown connected for installation inventory", reply["Number"], 0)
        check("plaintext StartService refused", request(stream, offer).get("Error"), "SessionInactive")
        started = request(stream, {"Request": "StartSession", "HostID": pins["HostID"], "SystemBUID": pins["SystemBUID"]})
        check("Lockdown session requests TLS", started.get("EnableSessionSSL"), True)
        context = fixture["tls_context"](record, credentials)
        with context.wrap_socket(stream, server_hostname="thyme.hakios.test") as control:
            with inventory.connection() as client:
                read_inventory(inventory, client, local)
                check("Lockdown survives stock Browse and Lookup",
                      request(control, {"Request": "GetValue", "Key": "HardwareModel"}).get("Value"), "thyme")
            status = request(control, offer)
            check("StartService reports installation port", status.get("Port"), 62082)
            check("installation port requires its own TLS", status.get("EnableServiceSSL"), True)
            with connect(62082, switch=True) as (reply, wire):
                check("installation service opened", reply["Number"], 0)
                with context.wrap_socket(wire, server_hostname="thyme.hakios.test") as service:
                    refused = request(service, {"Command": "Install", "PackagePath": "PublicStaging/unregistered-test.ipa"})
                    check("install mutation refused by inventory service", refused.get("Error"), "PermissionDenied")
                    malformed = request(service, {"Command": "Browse", "ClientOptions": {"ReturnAttributes": "Path"}})
                    check("malformed installation options refused", malformed.get("Error"), "InvalidArgument")
            check("installation grant cannot be reused", connect(62082)["Number"], 3)


def parse_uicache(output):
    local = {}
    for line in output.splitlines():
        bundle, separator, path = line.partition(" : ")
        if separator and path.rstrip("/").endswith(".app"):
            local[bundle] = path.rstrip("/")
    if "com.apple.Preferences" not in local:
        raise RuntimeError("uicache did not return the Settings bundle path")
    return local


def prepare_ram_fixture(directory):
    if Path("/dev/shm") not in directory.resolve().parents:
        raise ValueError("put the temporary test host credentials under /dev/shm")
    directory.mkdir(mode=0o700)
    root_key = fixture["make_key"]()
    root = fixture["issue"]("thyme inventory root", root_key.public_key(), None,
                            root_key, ca=True, tls_client=True)
    host_key = fixture["make_key"]()
    host = fixture["issue"]("thyme inventory host", host_key.public_key(), root, root_key)
    serialization = fixture["serialization"]
    pem = serialization.Encoding.PEM
    fingerprint = fixture["hashes"].SHA256()
    pins = {
        "HostID": str(uuid.uuid4()).upper(),
        "SystemBUID": str(uuid.uuid4()).upper(),
        "RootCertificateSHA256": root.fingerprint(fingerprint),
        "HostCertificateSHA256": host.fingerprint(fingerprint),
        "TLSClientCertificate": "RootCertificate",
    }
    (directory / "approval.plist").write_bytes(plistlib.dumps(pins))
    (directory / "root.pem").write_bytes(root.public_bytes(pem))
    (directory / "host.pem").write_bytes(host.public_bytes(pem))
    with open(directory / "root-key.pem", "xb", opener=lambda path, flags: os.open(path, flags, 0o600)) as file:
        file.write(root_key.private_bytes(pem, serialization.PrivateFormat.PKCS8, serialization.NoEncryption()))


def record_from_ram_fixture(directory, public):
    serialization = fixture["serialization"]
    pem = serialization.Encoding.PEM
    root_pem = (directory / "root.pem").read_bytes()
    root = fixture["x509"].load_pem_x509_certificate(root_pem)
    root_key = serialization.load_pem_private_key((directory / "root-key.pem").read_bytes(), password=None)
    device = fixture["issue"]("thyme.hakios.test", public, root, root_key)
    pins = plistlib.loads((directory / "approval.plist").read_bytes())
    record = fixture["PairRecord"](device.public_bytes(pem), (directory / "host.pem").read_bytes(),
                                   root_pem, pins["HostID"].encode(), pins["SystemBUID"].encode())
    return pins, record, (root_pem, root_key)


def read_afc_capture(locator):
    afc = runpy.run_path(str(Path(__file__).with_name("test-afc-ram.py")))["Afc"](locator)
    output = bytearray()
    with afc.connection() as client:
        with afc.file(client, b"/uicache-inventory.txt", 1) as handle:
            while chunk := afc.read(client, handle, 8192):
                output.extend(chunk)
                if len(output) > 32768:
                    raise RuntimeError("uicache capture exceeds 32 KiB")
    return parse_uicache(output.decode())


def run(state, pair_file, cli=False, reattach=False, ram_fixture=None):
    ids = subprocess.check_output(["idevice_id", "-l"], text=True, timeout=15).split()
    if len(ids) != 1 or not re.fullmatch(r"thyme-usb-[a-f0-9]{20}", ids[0]):
        raise ValueError("expected one thyme development device")
    locator = ids[0]
    public = fixture["serialization"].load_pem_public_key(plistlib.loads(query(locator, "DevicePublicKey", "-x")))
    inventory = Inventory(locator)
    if ram_fixture:
        pins, record, root_credential = record_from_ram_fixture(ram_fixture, public)
        with inventory.lockdown.connection() as client:
            check("installation inventory Pair", inventory.lib.lockdownd_pair(client, record), 0)
        with fixture["stock_pair_record"](pair_file, locator, record, root_credential[1]):
            local = read_afc_capture(locator)
            raw_session(locator, pins, record, root_credential, inventory, local)
            if cli:
                check_cli(locator, local)
        return

    address = subprocess.check_output(
        ["ideviceinfo", "-u", locator, "-s", "-q", "com.hakios.debug", "-k", "SSHAddress"], text=True, timeout=15,
    ).strip()

    def hdb(*args, **options):
        return subprocess.run([sys.executable, str(HDB), "--state", str(state), "--host", address, *args],
                              check=True, timeout=15, **options)

    output = hdb("shell", "/var/jb/usr/bin/uicache", "-l", capture_output=True, text=True).stdout
    local = parse_uicache(output)
    pins, record, _, credentials = fixture["certificate_fixture"](public)
    pins["TLSClientCertificate"] = "RootCertificate"
    staged = APPROVAL + "." + uuid.uuid4().hex
    installed = False
    try:
        with tempfile.TemporaryDirectory(prefix="thyme-inventory-approval-") as directory:
            path = Path(directory) / "approval.plist"
            path.write_bytes(plistlib.dumps(pins))
            hdb("push", str(path), staged)
        hdb("shell", "/var/jb/usr/bin/chmod", "600", staged)
        hdb("shell", "/var/jb/bin/ln", staged, APPROVAL)
        installed = True
        hdb("shell", "/var/jb/bin/rm", staged)
        with inventory.lockdown.connection() as client:
            check("installation inventory Pair", inventory.lib.lockdownd_pair(client, record), 0)
        with fixture["stock_pair_record"](pair_file, locator, record, credentials[2][1]):
            if cli:
                check_cli(locator, local)
            if reattach:
                hdb("shell", "/var/jb/usr/sbin/sysctl", "kern.hakios.thyme_usb.reconnect=1")
                time.sleep(3)
                for _ in range(8):
                    try:
                        if query(locator, "HardwareModel").strip() == b"thyme":
                            break
                    except subprocess.CalledProcessError:
                        pass
                    time.sleep(2)
                else:
                    raise RuntimeError("Lockdown did not recover after USB reattachment")
            raw_session(locator, pins, record, credentials[2], inventory, local)
    finally:
        if installed:
            hdb("shell", "/var/jb/bin/rm", "-f", APPROVAL)
        hdb("shell", "/var/jb/bin/rm", "-f", staged)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    source = parser.add_mutually_exclusive_group(required=True)
    source.add_argument("--hdb-state", type=Path)
    source.add_argument("--prepare-ram-fixture", type=Path, help="create ephemeral USB test host credentials")
    source.add_argument("--ram-fixture", type=Path, help="use the USB-only companion capture and test host")
    parser.add_argument("--stock-record", type=Path)
    parser.add_argument("--cli", action="store_true", help="also test the stock ideviceinstaller CLI on PATH")
    parser.add_argument("--reattach", action="store_true", help="reattach USB before querying the inventory")
    args = parser.parse_args()
    if args.prepare_ram_fixture:
        prepare_ram_fixture(args.prepare_ram_fixture)
    else:
        if args.stock_record is None or (args.reattach and args.ram_fixture):
            parser.error("testing needs --stock-record; --reattach also needs --hdb-state")
        run(args.hdb_state, args.stock_record, args.cli, args.reattach, args.ram_fixture)
