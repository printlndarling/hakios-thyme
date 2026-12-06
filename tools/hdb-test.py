#!/usr/bin/env python3
"""Check HDB key enrollment, USB discovery and screenshot download."""
import base64
from contextlib import redirect_stdout
import io
from pathlib import Path
import struct
import subprocess
from tempfile import TemporaryDirectory
import unittest
from unittest.mock import patch
import zlib

import hdb


def public_key(byte):
    name = b'ssh-ed25519'
    blob = struct.pack('>I11sI', len(name), name, 32) + bytes([byte]) * 32
    return name + b' ' + base64.b64encode(blob)


class Enrollment(unittest.TestCase):
    def setUp(self):
        directory = TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.state = Path(directory.name) / 'state'
        self.public = self.state.parent / 'windows.pub'

    def test_adds_native_key_without_options_or_duplicates(self):
        local_key, windows_key, device_key = (public_key(n) for n in range(3))
        self.public.write_bytes(windows_key + ' 開發用戶\r\n'.encode())
        with patch.object(hdb, 'key', side_effect=[local_key.decode(), device_key.decode()]):
            with redirect_stdout(io.StringIO()):
                hdb.prepare(self.state, '192.168.1.2', [self.public, self.public])
        self.assertEqual(
            (self.state / 'authorized_keys').read_bytes(),
            b'from="192.168.1.2" ' + local_key + b'\nfrom="192.168.1.2" ' + windows_key + b'\n',
        )
        self.assertEqual((self.state / 'known_hosts').read_bytes(), hdb.ALIAS.encode() + b' ' + device_key + b'\n')

    def test_malformed_key_does_not_modify_existing_credentials(self):
        self.state.mkdir()
        authorized = self.state / 'authorized_keys'
        authorized.write_bytes(b'current fixture')
        key = public_key(2)
        for data in (b'', b'command="id" ' + key, key + b'\n' + key,
                     b'ssh-ed25519 !!!', b'ssh-ed25519 ' + base64.b64encode(b'invalid wire data')):
            with self.subTest(data=data), patch.object(hdb, 'key') as make_key:
                self.public.write_bytes(data)
                with self.assertRaisesRegex(ValueError, 'OpenSSH Ed25519 public key'):
                    hdb.prepare(self.state, '192.168.1.2', [self.public])
                make_key.assert_not_called()
                self.assertEqual(authorized.read_bytes(), b'current fixture')


class USBDiscovery(unittest.TestCase):
    def test_reads_current_private_address_from_ideviceinfo(self):
        info = subprocess.CompletedProcess([], 0, stdout='192.168.10.6\r\n', stderr='')
        with patch.object(hdb.sys, 'platform', 'linux'), \
                patch.object(hdb.subprocess, 'run', return_value=info) as run:
            self.assertEqual(hdb.usb_host(), '192.168.10.6')
        run.assert_called_once_with(hdb.USB_ADDRESS, capture_output=True, text=True, check=True, timeout=20)

    def test_windows_queries_the_bundled_winusb_probe(self):
        info = subprocess.CompletedProcess([], 0, stdout='192.168.10.6', stderr='')
        with patch.object(hdb.sys, 'platform', 'win32'), \
                patch.object(hdb.subprocess, 'run', return_value=info) as run:
            self.assertEqual(hdb.usb_host(), '192.168.10.6')
        probe = hdb.ROOT / 'devices/thyme/tools/usbmux-winusb.py'
        run.assert_called_once_with([hdb.sys.executable, str(probe), '--ssh-address'], capture_output=True,
                                    text=True, check=True, timeout=35)

    def test_linux_falls_back_to_bundled_usb_probe_when_ideviceinfo_missing(self):
        info = subprocess.CompletedProcess([], 0, stdout='192.168.10.6\n', stderr='')
        with patch.object(hdb.sys, 'platform', 'linux'), \
                patch.object(hdb.subprocess, 'run', side_effect=[FileNotFoundError('ideviceinfo'), info]) as run:
            self.assertEqual(hdb.usb_host(), '192.168.10.6')
        probe = hdb.ROOT / 'devices/thyme/tools/usbmux-winusb.py'
        self.assertEqual(run.call_count, 2)
        self.assertEqual(run.call_args_list[0].args[0], hdb.USB_ADDRESS)
        self.assertEqual(run.call_args_list[1].args[0], [hdb.sys.executable, str(probe), '--ssh-address'])

    def test_rejects_absent_public_and_ambiguous_addresses(self):
        for stdout in ('', '203.0.113.5', '169.254.0.2', '192.168.10.6\n192.168.10.7', '-oProxyCommand=x'):
            with self.subTest(stdout=stdout):
                info = subprocess.CompletedProcess([], 0, stdout=stdout, stderr='')
                with patch.object(hdb.subprocess, 'run', return_value=info):
                    with self.assertRaisesRegex(ValueError, 'private Wi-Fi address'):
                        hdb.usb_host()

    def test_usb_selection_keeps_pinned_ssh_options(self):
        with TemporaryDirectory() as directory:
            state = Path(directory)
            (state / 'client_key').touch()
            (state / 'known_hosts').touch()
            argv = ['hdb.py', '--state', directory, '--usb', 'shell', '/usr/bin/id', '-u']
            with patch('sys.argv', argv), patch.object(hdb, 'usb_host', return_value='192.168.10.6'), \
                    patch.object(hdb.subprocess, 'call', return_value=0) as call:
                self.assertEqual(hdb.main(), 0)
            command = call.call_args.args[0]
            self.assertEqual(command[0], 'ssh')
            self.assertIn('StrictHostKeyChecking=yes', command)
            self.assertIn(f'HostKeyAlias={hdb.ALIAS}', command)
            self.assertEqual(command[-2:], ['root@192.168.10.6', '/usr/bin/id -u'])


    def test_bind_address_passes_through_to_ssh_and_sftp_with_host_pin(self):
        with TemporaryDirectory() as directory:
            state = Path(directory)
            (state / 'client_key').touch()
            (state / 'known_hosts').touch()
            options = ['hdb.py', '--state', directory, '--host', '192.168.10.6',
                       '--bind-address', '192.168.10.7']
            for action, client in ((['shell', 'id'], 'ssh'),
                                   (['push', __file__, '/private/var/tmp/probe'], 'scp')):
                with self.subTest(action=action), patch('sys.argv', options + action), \
                        patch.object(hdb.subprocess, 'call', return_value=0) as call:
                    self.assertEqual(hdb.main(), 0)
                command = call.call_args.args[0]
                self.assertEqual(command[0], client)
                self.assertIn('BindAddress=192.168.10.7', command)
                self.assertIn('StrictHostKeyChecking=yes', command)
                self.assertIn(f'HostKeyAlias={hdb.ALIAS}', command)


class Screenshot(unittest.TestCase):
    def test_download_converts_bgrx_to_rgb_with_padded_rows(self):
        frame = struct.pack('<4sIII', b'HKFB', 1, 2, 8) + bytes(
            [1, 2, 3, 0, 99, 99, 99, 99, 4, 5, 6, 0, 99, 99, 99, 99]
        )

        def transport(args, *, stdout, timeout):
            self.assertEqual(args[-2:], ['root@192.168.10.6', '/var/jb/usr/sbin/sysctl -b kern.hakios.hdb_framebuffer'])
            stdout.write(frame)
            return subprocess.CompletedProcess(args, 0)

        with TemporaryDirectory() as directory:
            path = Path(directory) / 'screen.png'
            with patch.object(hdb.subprocess, 'run', side_effect=transport), redirect_stdout(io.StringIO()):
                self.assertEqual(hdb.screenshot([], 'root@192.168.10.6', path), 0)
            png = path.read_bytes()
            self.assertTrue(png.startswith(b'\x89PNG\r\n\x1a\n'))
            self.assertEqual(struct.unpack_from('>II', png, 16), (1, 2))
            body_length, kind = struct.unpack_from('>I4s', png, 33)
            self.assertEqual(kind, b'IDAT')
            self.assertEqual(zlib.decompress(png[41:41 + body_length]), bytes([0, 3, 2, 1, 0, 6, 5, 4]))

    def test_failed_and_partial_captures_leave_existing_file(self):
        with TemporaryDirectory() as directory:
            path = Path(directory) / 'screen.png'
            path.write_bytes(b'existing')
            with patch.object(hdb.subprocess, 'run', return_value=subprocess.CompletedProcess([], 1)):
                self.assertEqual(hdb.screenshot([], 'root@192.168.10.6', path), 1)
            self.assertEqual(path.read_bytes(), b'existing')

            with patch.object(hdb.subprocess, 'run', return_value=subprocess.CompletedProcess([], 0)):
                with self.assertRaisesRegex(ValueError, 'no framebuffer received'):
                    hdb.screenshot([], 'root@192.168.10.6', path)
            self.assertEqual(path.read_bytes(), b'existing')

            def partial(args, *, stdout, timeout):
                stdout.write(struct.pack('<4sIII', b'HKFB', 1080, 2340, 4320) + b'short')
                return subprocess.CompletedProcess(args, 0)

            with patch.object(hdb.subprocess, 'run', side_effect=partial):
                with self.assertRaisesRegex(ValueError, 'incomplete framebuffer'):
                    hdb.screenshot([], 'root@192.168.10.6', path)
            self.assertEqual(path.read_bytes(), b'existing')


if __name__ == '__main__':
    unittest.main()
