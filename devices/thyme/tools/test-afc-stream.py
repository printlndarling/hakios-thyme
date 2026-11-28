#!/usr/bin/env python3
"""Test a single multi-megabyte encrypted AFC reply over the thyme USB carrier."""

import argparse
from concurrent.futures import ThreadPoolExecutor
import hashlib
from pathlib import Path
import plistlib
import random
import re
import runpy
import subprocess
import time
import uuid

tools = Path(__file__).resolve().parent
afc_protocol = runpy.run_path(str(tools / "test-afc-ram.py"))
inventory = runpy.run_path(str(tools / "test-installation-inventory.py"))
fixture = inventory["fixture"]
check = fixture["check"]
FILE_SIZE = 4 * 1024 * 1024
EXTRA = 123
WRITE_SIZE = 768 * 1024


def upload(afc, client, path, contents):
    with afc.file(client, path, 3) as handle:
        for offset in range(0, len(contents), WRITE_SIZE):
            chunk = contents[offset:offset + WRITE_SIZE]
            written = afc_protocol["U32"]()
            result = afc.lib.afc_file_write(client, handle, chunk, len(chunk),
                                            afc_protocol["c"].byref(written))
            if result != 0 or written.value != len(chunk):
                raise RuntimeError(f"AFC upload stopped at {offset} bytes ({result}, {written.value})")
    print(f"AFC uploaded {len(contents)} bytes in the development RAM volume", flush=True)


def verify_stream(afc, client, path, expected, channel, diagnostics):
    with afc.file(client, path, 1) as handle, ThreadPoolExecutor(max_workers=1) as executor:
        started = time.monotonic()
        pending = executor.submit(afc.read, client, handle, FILE_SIZE + EXTRA)
        afc_protocol["hardware_model"](channel)
        afc_protocol["diagnostics_stage"](diagnostics)
        actual = pending.result()
        print(f"Single AFC read completed in {time.monotonic() - started:.2f}s", flush=True)
        check("single AFC response length", len(actual), FILE_SIZE)
        check("single AFC response SHA-256", hashlib.sha256(actual).hexdigest(),
              hashlib.sha256(expected[:FILE_SIZE]).hexdigest())
        check("read beyond the per-request limit", afc.read(client, handle, 8192) == expected[FILE_SIZE:], True)
        check("AFC EOF after streaming", afc.read(client, handle), b"")


def run(material, pair_file, check_inventory):
    ids = subprocess.check_output(["idevice_id", "-l"], text=True, timeout=15).split()
    if len(ids) != 1 or not re.fullmatch(r"thyme-usb-[a-f0-9]{20}", ids[0]):
        raise ValueError("expected one thyme development device")
    locator = ids[0]
    public = fixture["serialization"].load_pem_public_key(
        plistlib.loads(fixture["query"](locator, "DevicePublicKey", "-x")))
    pins, record, root = inventory["record_from_ram_fixture"](material, public)
    afc = afc_protocol["Afc"](locator)
    pairing = fixture["Lockdown"](locator)
    with pairing.connection() as client:
        check("AFC stream Pair", pairing.lib.lockdownd_pair(client, record), 0)

    path = f"/afc-stream-{uuid.uuid4().hex}.bin".encode()
    expected = random.Random(870).randbytes(FILE_SIZE + EXTRA)
    with fixture["stock_pair_record"](pair_file, locator, record, root[1]):
        with afc_protocol["parallel_channels"](locator, pins, record, root) as (control, diag):
            with afc.connection() as client:
                try:
                    upload(afc, client, path, expected)
                    verify_stream(afc, client, path, expected, control, diag)
                finally:
                    check("remove streamed RAM fixture", afc.lib.afc_remove_path(client, path), 0)
        if check_inventory:
            stock = inventory["Inventory"](locator)
            local = inventory["read_afc_capture"](locator)
            inventory["raw_session"](locator, pins, record, root, stock, local)
            inventory["check_cli"](locator, local)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--ram-fixture", type=Path, required=True)
    parser.add_argument("--stock-record", type=Path, required=True)
    parser.add_argument("--inventory", action="store_true", help="also check the USB installation proxy")
    args = parser.parse_args()
    run(args.ram_fixture, args.stock_record, args.inventory)
