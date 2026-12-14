#!/usr/bin/env python3
"""Replay the local usbmuxd framing and check what reaches the WinUSB transport."""

import base64
from contextlib import contextmanager
import errno
from pathlib import Path
import plistlib
import runpy
import socket
import tempfile
import threading
import unittest
from unittest.mock import patch
import uuid

bridge = runpy.run_path(str(Path(__file__).with_name("usbmux-winusb.py")))
HEADER = bridge["HEADER"]
LOCATION = "15abcdef" * 8
LOCKDOWN_HEADER = bridge["LOCKDOWN_HEADER"]


class Transport:
    def __init__(self):
        self.present = True
        self.ports = {62078}
        self.calls = []

    def probe(self):
        self.calls.append(("list",))
        return LOCATION if self.present else None

    @contextmanager
    def connect(self, port, location):
        self.calls.append((port, location))
        yield (b"connected" if port in self.ports else b"refused") if self.present else b"missing", self

    def exchange(self, request):
        self.calls.append(request)
        return LOCKDOWN_HEADER.pack(5) + b"reply"

    def exchange_chunks(self, request):
        reply = self.exchange(request)
        if reply:
            yield reply

    def poll_log(self):
        return ()


class ReplyStreamTest(unittest.TestCase):
    def test_drains_chunks_lazily_and_preserves_base64_plus(self):
        maximum = bridge["LOCKDOWN_MESSAGE_MAX"]
        head = b"x" * maximum
        end = bytes([250, 171])
        lines = iter([bridge["MORE_PREFIX"] + base64.b64encode(head), base64.b64encode(end)])
        calls = []

        class Carrier:
            def transact(self, bus, command):
                calls.append(command)
                return next(lines)

        session = bridge["WinUSBSession"](Carrier(), object(), 49152, bridge["AFC_PORT"])
        chunks = session.exchange_chunks(b"request")
        self.assertEqual(next(chunks), head)
        self.assertEqual(calls, [b"D 49152 " + base64.b64encode(b"request")])
        self.assertTrue(base64.b64encode(end).startswith(b"+"))
        self.assertEqual(list(chunks), [end])
        self.assertEqual(calls[-1], b"R 49152")

    def test_does_not_accept_a_reset_as_the_end_of_the_reply(self):
        lines = iter([bridge["MORE_PREFIX"] + base64.b64encode(b"incomplete"), b"reset"])

        class Carrier:
            def transact(self, bus, command):
                return next(lines)

        session = bridge["WinUSBSession"](Carrier(), object(), 49152, bridge["AFC_PORT"])
        reply = session.exchange_chunks(b"request")
        self.assertEqual(next(reply), b"incomplete")
        with self.assertRaises(ConnectionResetError):
            next(reply)


class BridgeTest(unittest.TestCase):
    def setUp(self):
        self.directory = tempfile.TemporaryDirectory()
        self.path = str(Path(self.directory.name) / "mux.sock")
        self.server = bridge["MuxServer"](self.path, Transport())
        self.worker = threading.Thread(target=self.server.serve_forever, kwargs={"poll_interval": 0.01})
        self.worker.start()
        self.addCleanup(self.directory.cleanup)
        self.addCleanup(self.server.server_close)
        self.addCleanup(self.worker.join)
        self.addCleanup(self.server.shutdown)

    @contextmanager
    def exchange(self, payload, version=1):
        with socket.socket(socket.AF_UNIX) as client:
            client.settimeout(2)
            client.connect(self.path)
            client.sendall(HEADER.pack(len(payload) + HEADER.size, version, 8, 4123) + payload)
            with client.makefile("rb") as stream:
                length, version, message, tag = HEADER.unpack(stream.read(HEADER.size))
                self.assertEqual((version, message, tag), (1, 8, 4123))
                yield plistlib.loads(stream.read(length - HEADER.size)), client, stream

    def request(self, **fields):
        return self.request_payload(plistlib.dumps(fields))

    def request_payload(self, payload, version=1):
        with self.exchange(payload, version) as (reply, _, _):
            return reply

    def test_listen_reports_initial_attach_then_detach_and_reattach(self):
        def event(stream):
            length, version, message, tag = HEADER.unpack(stream.read(HEADER.size))
            self.assertEqual((version, message, tag), (1, 8, 0))
            return plistlib.loads(stream.read(length - HEADER.size))

        command = plistlib.dumps({"MessageType": "Listen"})
        with self.exchange(command) as (reply, _, stream):
            self.assertEqual(reply["Number"], 0)
            device = event(stream)
            self.assertEqual(device["MessageType"], "Attached")
            self.server.transport.present = False
            detached = event(stream)
            self.assertEqual(detached, {"MessageType": "Detached", "DeviceID": device["DeviceID"]})
            self.server.transport.present = True
            self.assertEqual(event(stream), device)

    def test_discovery_and_refused_port(self):
        entries = self.request(MessageType="ListDevices")["DeviceList"]
        self.assertEqual(len(entries), 1)
        properties = entries[0]["Properties"]
        self.assertEqual(properties["ProductID"], 1)
        self.assertTrue(properties["SerialNumber"].startswith("thyme-usb-"))
        identifier = entries[0]["DeviceID"]
        reply = self.request(MessageType="Connect", DeviceID=identifier, PortNumber=socket.htons(62079))
        self.assertEqual(reply["Number"], 3)
        self.assertEqual(self.server.transport.calls, [("list",), (62079, LOCATION)])
        self.server.transport.present = False
        reply = self.request(MessageType="Connect", DeviceID=identifier, PortNumber=socket.htons(62079))
        self.assertEqual(reply["Number"], 2)
        self.assertEqual(self.request(MessageType="ListDevices"), {"DeviceList": []})

    def test_connected_stream_forwards_binary_frame(self):
        identifier = self.request(MessageType="ListDevices")["DeviceList"][0]["DeviceID"]
        connect = plistlib.dumps(dict(MessageType="Connect", DeviceID=identifier, PortNumber=socket.htons(62078)))
        message = LOCKDOWN_HEADER.pack(3) + b"one"
        with self.exchange(connect) as (reply, client, stream):
            self.assertEqual(reply["Number"], 0)
            client.sendall(message[:2])
            client.sendall(message[2:])
            self.assertEqual(stream.read(9), LOCKDOWN_HEADER.pack(5) + b"reply")
            client.sendall(LOCKDOWN_HEADER.pack(bridge["LOCKDOWN_MESSAGE_MAX"]))
            self.assertEqual(stream.read(), b"")
        self.assertEqual(self.server.transport.calls, [("list",), (62078, LOCATION), message])

    def test_second_socket_opens_and_closes_while_first_remains_active(self):
        device = self.request(MessageType="ListDevices")["DeviceList"][0]
        connect = plistlib.dumps(dict(MessageType="Connect", DeviceID=device["DeviceID"], PortNumber=socket.htons(62078)))
        first = LOCKDOWN_HEADER.pack(1) + b"a"
        second = LOCKDOWN_HEADER.pack(1) + b"b"
        framed_reply = LOCKDOWN_HEADER.pack(5) + b"reply"
        with self.exchange(connect) as (reply, client, stream):
            self.assertEqual(reply["Number"], 0)
            with self.exchange(connect) as (other_reply, other_client, other_stream):
                self.assertEqual(other_reply["Number"], 0)
                other_client.sendall(second)
                self.assertEqual(other_stream.read(len(framed_reply)), framed_reply)
            client.sendall(first)
            self.assertEqual(stream.read(len(framed_reply)), framed_reply)
        self.assertEqual(self.server.transport.calls, [("list",), (62078, LOCATION),
                                                       (62078, LOCATION), second, first])

    def test_tls_upgrade_relays_records_and_skips_empty_output(self):
        identifier = self.request(MessageType="ListDevices")["DeviceList"][0]["DeviceID"]
        connect = plistlib.dumps(dict(MessageType="Connect", DeviceID=identifier, PortNumber=socket.htons(62078)))
        request = plistlib.dumps({"Request": "StartSession"})
        response = plistlib.dumps({"Request": "StartSession", "EnableSessionSSL": True}, fmt=plistlib.FMT_BINARY)
        first, second = b"\x16\x03\x01\x00\x01x", b"\x14\x03\x03\x00\x01y"
        answer = b"\x16\x03\x03\x00\x01z"
        answers = iter([LOCKDOWN_HEADER.pack(len(response)) + response, b"", answer])
        seen = []

        def exchange(frame):
            seen.append(frame)
            return next(answers)

        self.server.transport.exchange = exchange
        self.server.transport.start_tls = lambda: seen.append("tls")
        with self.exchange(connect) as (reply, client, stream):
            self.assertEqual(reply["Number"], 0)
            client.sendall(LOCKDOWN_HEADER.pack(len(request)) + request)
            self.assertEqual(stream.read(len(response) + LOCKDOWN_HEADER.size),
                             LOCKDOWN_HEADER.pack(len(response)) + response)
            client.sendall(first[:3])
            client.sendall(first[3:] + second)
            self.assertEqual(stream.read(len(answer)), answer)
            client.sendall(b"\x17\x03\x03\x48\x01")
            self.assertEqual(stream.read(), b"")
        self.assertEqual(seen, [LOCKDOWN_HEADER.pack(len(request)) + request, "tls", first, second])

    def test_service_port_relays_tls_from_the_first_record(self):
        device = self.request(MessageType="ListDevices")["DeviceList"][0]
        for port in bridge["SERVICE_PORTS"]:
            with self.subTest(port=port):
                self.check_service_port(device, port)

    def check_service_port(self, device, port):
        self.server.transport.calls.clear()
        self.server.transport.ports.add(port)
        connect = plistlib.dumps(dict(MessageType="Connect", DeviceID=device["DeviceID"], PortNumber=socket.htons(port)))
        client_record = bytes.fromhex("160301000102")
        server_record = bytes.fromhex("160303000101")

        def exchange(frame):
            self.server.transport.calls.append(frame)
            return server_record

        self.server.transport.exchange = exchange
        with self.exchange(connect) as (reply, client, stream):
            self.assertEqual(reply["Number"], 0)
            client.sendall(client_record)
            self.assertEqual(stream.read(len(server_record)), server_record)
        self.assertEqual(self.server.transport.calls, [(port, LOCATION), client_record])

    def test_pairing_metadata_is_available_during_a_lockdown_connection(self):
        entry = self.request(MessageType="ListDevices")["DeviceList"][0]
        identifier = entry["DeviceID"]
        locator = entry["Properties"]["SerialNumber"]
        connect = plistlib.dumps(dict(MessageType="Connect", DeviceID=identifier, PortNumber=socket.htons(62078)))
        body = b"certificate" * 1000
        message = LOCKDOWN_HEADER.pack(len(body)) + body
        with self.exchange(connect) as (reply, client, stream):
            self.assertEqual(reply["Number"], 0)
            buid = self.request(MessageType="ReadBUID")["BUID"]
            self.assertEqual(uuid.UUID(buid).version, 4)
            self.assertEqual(self.request(MessageType="ReadBUID")["BUID"], buid)
            self.assertEqual(self.request(MessageType="ReadPairRecord", PairRecordID=locator)["Number"], errno.ENOENT)
            self.assertEqual(self.request(MessageType="ReadPairRecord", PairRecordID="elsewhere")["Number"], 2)
            self.assertEqual(self.request(MessageType="ListDevices"), {"DeviceList": [entry]})
            client.sendall(message)
            self.assertEqual(stream.read(9), LOCKDOWN_HEADER.pack(5) + b"reply")
        self.assertEqual(self.server.transport.calls, [("list",), (62078, LOCATION), ("list",), message])

    def test_explicit_record_only_for_the_attached_device(self):
        entry = self.request(MessageType="ListDevices")["DeviceList"][0]
        locator = entry["Properties"]["SerialNumber"]
        path = Path(self.directory.name) / "pair.plist"
        self.server.pair_record = path
        fixture = {
            "PairRecordID": locator, "HostID": str(uuid.uuid4()), "SystemBUID": str(uuid.uuid4()),
            "RootCertificate": b"test root", "RootPrivateKey": b"test key",
            "HostCertificate": b"test host", "DeviceCertificate": b"test device",
        }
        stale = dict(fixture, PairRecordID=locator + "-different")
        def read_record():
            return self.request(MessageType="ReadPairRecord", PairRecordID=locator)

        self.assertEqual(read_record()["Number"], errno.ENOENT)
        path.write_bytes(plistlib.dumps(stale))
        path.chmod(0o600)
        self.assertEqual(read_record()["Number"], errno.ENOENT)
        path.write_bytes(plistlib.dumps(fixture))
        self.assertEqual(plistlib.loads(read_record()["PairRecordData"]), fixture)
        self.assertEqual(self.request(MessageType="ReadBUID")["BUID"], fixture["SystemBUID"])
        self.assertEqual(self.request(MessageType="ReadPairRecord", PairRecordID="elsewhere")["Number"], 2)

        path.chmod(0o644)
        self.assertEqual(read_record()["Number"], errno.ENOENT)
        path.chmod(0o600)
        link = path.with_name("link.plist")
        link.symlink_to(path)
        self.server.pair_record = link
        self.assertEqual(read_record()["Number"], errno.ENOENT)
        self.assertNotEqual(self.request(MessageType="ReadBUID")["BUID"], fixture["SystemBUID"])

    def test_invalid_client_requests_stay_off_usb(self):
        self.assertEqual(self.request_payload(b"<plist>")["Number"], 1)
        self.assertEqual(self.request_payload(b"bad", version=0)["Number"], 6)
        self.assertEqual(self.request(MessageType="SavePairRecord")["Number"], 1)
        self.assertEqual(self.request(MessageType="Connect", DeviceID=1, PortNumber=65536)["Number"], 1)
        self.assertEqual(self.request(MessageType="Connect", DeviceID=1, PortNumber=62078)["Number"], 2)
        self.assertEqual(self.server.transport.calls, [])


class CarrierDiscoveryTest(unittest.TestCase):
    def test_probe_reuses_the_active_winusb_handle(self):
        transport = bridge["WinUSB"].__new__(bridge["WinUSB"])
        transport.wire = threading.Lock()
        transport.bus, transport.location = object(), LOCATION
        with patch.object(transport, "transact_locked", return_value=b"ready") as query:
            self.assertEqual(transport.probe(), LOCATION)
        query.assert_called_once_with(transport.bus, b"P 1")


class DirectAddressTest(unittest.TestCase):
    def test_reads_the_debug_address_over_the_same_lockdown_port(self):
        transport = Transport()

        def exchange(frame):
            self.assertEqual(plistlib.loads(frame[LOCKDOWN_HEADER.size:]),
                             {"Request": "GetValue", "Domain": "com.hakios.debug", "Key": "SSHAddress"})
            reply = plistlib.dumps({"Value": "192.168.10.6"})
            return LOCKDOWN_HEADER.pack(len(reply)) + reply

        transport.exchange = exchange
        self.assertEqual(bridge["ssh_address"](transport), "192.168.10.6")
        self.assertEqual(transport.calls, [("list",), (62078, LOCATION)])

    def test_device_absence_refuses_a_connection(self):
        transport = Transport()
        transport.present = False
        with self.assertRaisesRegex(ValueError, "no thyme development WinUSB device"):
            bridge["ssh_address"](transport)
        self.assertEqual(transport.calls, [("list",)])


class LinuxBulkMuxTest(unittest.TestCase):
    def test_negotiate_open_lockdown_exchange_and_close(self):
        hdr = bridge["MUX_TCP_HEADER"]
        body = plistlib.dumps({"Value": "192.168.10.6"})
        reply_frame = LOCKDOWN_HEADER.pack(len(body)) + body

        class FakePipe:
            def __init__(self):
                self.tx = []
                self.rx = []

            def alive(self):
                return True

            def close(self):
                pass

            def write_bulk(self, data):
                self.tx.append(data)
                if data == bridge["MUX_VERSION_REQUEST"]:
                    self.rx.append(bridge["MUX_VERSION_REPLY"])
                    return
                proto, _, sport, dport, seq, _, _, flags, _, _, _, _ = hdr.unpack_from(data)
                assert proto == 6
                if flags == 2:  # SYN -> SYN/ACK
                    self.rx.append(hdr.pack(6, 28, dport, sport, 100, seq + 1, 0x50, 0x12, 2, 0, 0, 0))
                elif flags == 0x18:  # PSH|ACK -> reply PSH|ACK
                    ack = seq + (len(data) - 28)
                    self.rx.append(hdr.pack(6, 28 + len(reply_frame), dport, sport, 101, ack, 0x50, 0x18, 2, 0, 0, 0) + reply_frame)

            def read_bulk(self, size):
                return self.rx.pop(0)[:size]

        pipe = FakePipe()
        bus = bridge["BulkMuxBus"](pipe, max_packet=512)
        bus.negotiate()
        self.assertEqual(bus.command(b"P 1"), b"ready")
        opened = bus.command(b"O 62078")
        self.assertTrue(opened.startswith(b"connected "))
        source = opened.split()[1]
        req = plistlib.dumps({"Request": "GetValue", "Domain": "com.hakios.debug", "Key": "SSHAddress"})
        frame = LOCKDOWN_HEADER.pack(len(req)) + req
        ans_b64 = bus.command(b"D " + source + b" " + base64.b64encode(frame))
        self.assertEqual(base64.b64decode(ans_b64), reply_frame)
        self.assertEqual(bus.command(b"C " + source), b"closed")

    def test_select_transport_picks_libusb_on_native_linux(self):
        with patch.dict("os.environ", {}, clear=True), \
                patch.object(bridge["sys"], "platform", "linux"), \
                patch.object(bridge["Path"], "read_text", return_value="Linux version 6.8.0-generic"), \
                patch.dict(bridge["select_transport"].__globals__, {"LibUSB": lambda: "libusb"}):
            self.assertEqual(bridge["select_transport"](), "libusb")

    def test_save_read_delete_pair_record_and_apple_compat(self):
        with tempfile.TemporaryDirectory() as td:
            sock = Path(td) / "mux.sock"
            pairs = Path(td) / "pairs"
            server = bridge["MuxServer"](str(sock), Transport(), pair_dir=pairs, apple_compat=True)
            worker = threading.Thread(target=server.serve_forever)
            worker.start()
            try:
                def call(req):
                    with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as s:
                        s.connect(str(sock))
                        body = plistlib.dumps(req)
                        s.sendall(HEADER.pack(HEADER.size + len(body), 1, 8, 1) + body)
                        hdr = s.recv(HEADER.size)
                        length, _, _, _ = HEADER.unpack(hdr)
                        return plistlib.loads(s.recv(length - HEADER.size))

                devs = call({"MessageType": "ListDevices"})["DeviceList"]
                self.assertEqual(len(devs), 1)
                self.assertEqual(devs[0]["Properties"]["ProductID"], 0x12a8)
                udid = devs[0]["Properties"]["SerialNumber"]
                self.assertEqual(udid, "0000801500112233445566778899aabbccddeeff")
                self.assertEqual(call({"MessageType": "ReadPairRecord", "PairRecordID": udid})["Number"], errno.ENOENT)
                payload = plistlib.dumps({"HostID": "11111111-1111-4111-8111-111111111111"})
                self.assertEqual(call({"MessageType": "SavePairRecord", "PairRecordID": udid, "PairRecordData": payload})["Number"], 0)
                self.assertEqual(call({"MessageType": "ReadPairRecord", "PairRecordID": udid})["PairRecordData"], payload)
                self.assertEqual(call({"MessageType": "DeletePairRecord", "PairRecordID": udid})["Number"], 0)
                self.assertEqual(call({"MessageType": "ReadPairRecord", "PairRecordID": udid})["Number"], errno.ENOENT)
            finally:
                server.shutdown()
                worker.join()
                server.server_close()


if __name__ == "__main__":
    unittest.main()
