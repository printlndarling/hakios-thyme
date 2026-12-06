#!/usr/bin/env python3
"""Check the approved GPT guard using synthetic snapshots and a mock Android shell."""
import contextlib
import hashlib
import importlib.util
import io
import os
from pathlib import Path
import shutil
import struct
import subprocess
import sys
from tempfile import TemporaryDirectory
import unittest
from unittest.mock import patch
import uuid

from apfs.apfs import NX_MAGIC, fletcher64
from gpt import APFS_CONTAINER, BS, crc, seal
from mkdatavol import DATA_FIRST, DONT_CARE, FILL, HFS_JOURNALED, MAGIC, MIN_DARWIN_BLOCKS, RAW, chunk

spec = importlib.util.spec_from_file_location('darwin_write', Path(__file__).with_name('darwin-write.py'))
writer = importlib.util.module_from_spec(spec)
sys.modules[spec.name] = writer
spec.loader.exec_module(writer)

DISK = 8_000_000
PARTITION = 36
BLOCKS = MIN_DARWIN_BLOCKS + 512
LAST = DISK - 6
FIRST = LAST - BLOCKS + 1


def write_gpt_pair(head_path, tail_path):
    table = bytearray(64 * 128)
    start = (PARTITION - 1) * 128
    struct.pack_into('<16s16sQQ', table, start, APFS_CONTAINER.bytes_le, uuid.UUID(int=12).bytes_le, FIRST, LAST)
    table[start + 56:start + 68] = 'darwin'.encode('utf-16le')

    def header(my, other, entries):
        raw = bytearray(BS)
        struct.pack_into('<8sIIIIQQQQ16sQIII', raw, 0, b'EFI PART', 0x10000, 92, 0, 0,
                         my, other, 4, LAST, uuid.UUID(int=7).bytes_le, entries, 64, 128, crc(table))
        return seal(raw, table)

    head = bytearray(8 * BS)
    tail = bytearray(8 * BS)
    head[BS:2 * BS] = header(1, DISK - 1, 2)
    head[2 * BS:4 * BS] = table
    tail[5 * BS:7 * BS] = table
    tail[7 * BS:] = header(DISK - 1, 1, DISK - 3)
    head_path.write_bytes(head)
    tail_path.write_bytes(tail)


class DarwinWriter(unittest.TestCase):
    def setUp(self):
        temp = TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        directory = Path(temp.name)
        self.head, self.tail = directory / 'head', directory / 'tail'
        self.image = directory / 'image'
        self.image.write_bytes(bytes(BS))
        write_gpt_pair(self.head, self.tail)
        with contextlib.redirect_stdout(io.StringIO()):
            self.target = writer.planned_darwin(self.head, self.tail)

    def run_guard(self, **overrides):
        prelude = f'''
readlink() {{
    case "$2" in
        {writer.DEV}) printf '%s\\n' "$FAKE_NODE" ;;
        /sys/class/block/sda/device) printf '%s\\n' "$FAKE_LUN" ;;
        *) return 9 ;;
    esac
}}
blockdev() {{
    case "$*" in
        '--getss /dev/block/sda') echo {BS} ;;
        '--getsize64 /dev/block/sda') echo {DISK * BS} ;;
        '--getsize64 {writer.DEV}') echo {BLOCKS * BS} ;;
        *) return 9 ;;
    esac
}}
cat() {{
    case "$1" in
        /sys/class/block/sda{PARTITION}/partition) echo {PARTITION} ;;
        /sys/class/block/sda{PARTITION}/start) echo "$FAKE_START" ;;
        /sys/class/block/sda{PARTITION}/size) echo {BLOCKS * BS // 512} ;;
        *) return 9 ;;
    esac
}}
sed() {{ echo darwin; }}
test() {{ builtin test "$1" = '-b' && builtin test "$2" = '{writer.DEV}'; }}
dd() {{
    case "$*" in
        'if=/dev/block/sda bs={BS} count=8') command cat "$FAKE_HEAD" ;;
        'if=/dev/block/sda bs={BS} skip={DISK - 8} count=8') command cat "$FAKE_TAIL" ;;
        *) return 9 ;;
    esac
}}
'''
        env = dict(os.environ, FAKE_NODE=self.target.node, FAKE_START=str(FIRST * BS // 512),
                   FAKE_LUN='/sys/devices/soc/1d84000.ufshc/host0/target0:0:0/0:0:0:0',
                   FAKE_HEAD=str(self.head), FAKE_TAIL=str(self.tail))
        env.update(overrides)
        return subprocess.run(['bash'], input=prelude + writer.guarded('echo allowed', self.target),
                              capture_output=True, text=True, env=env, check=False)

    def test_approved_sda36_matches_live_facts(self):
        self.assertEqual((self.target.number, self.target.blocks), (PARTITION, BLOCKS))
        result = self.run_guard()
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(result.stdout.strip(), 'allowed')

    def test_live_changes_cannot_reach_the_command(self):
        changed = self.tail.with_name('changed')
        data = bytearray(self.tail.read_bytes())
        data[0] ^= 1
        changed.write_bytes(data)
        for changes, message in (
            ({'FAKE_NODE': '/dev/block/sda35'}, 'node'),
            ({'FAKE_LUN': '/sys/devices/soc/ufshc/0:0:0:1'}, 'logical unit 0'),
            ({'FAKE_START': str(FIRST * BS // 512 + 8)}, 'partition-start'),
            ({'FAKE_HEAD': str(changed)}, 'GPT-head'),
            ({'FAKE_TAIL': str(changed)}, 'GPT-tail'),
        ):
            with self.subTest(changes=changes):
                result = self.run_guard(**changes)
                self.assertEqual(result.returncode, 3, result.stderr)
                self.assertIn(message, result.stderr)
                self.assertNotIn('allowed', result.stdout)

    def test_damaged_approved_copy_is_refused(self):
        tail = bytearray(self.tail.read_bytes())
        tail[7 * BS + 16] ^= 1
        self.tail.write_bytes(tail)
        with contextlib.redirect_stdout(io.StringIO()), self.assertRaisesRegex(ValueError, 'validate and agree'):
            writer.planned_darwin(self.head, self.tail)

    def test_planned_writes_protect_system_and_stop_at_partition_end(self):
        writer.blocks_ok(DATA_FIRST, BLOCKS - DATA_FIRST, self.target)
        writer.blocks_ok_read(0, DATA_FIRST, self.target)
        with self.assertRaisesRegex(writer.Refused, 'data write starts'):
            writer.blocks_ok(DATA_FIRST - 1, 2, self.target)
        with self.assertRaisesRegex(writer.Refused, 'not inside darwin'):
            writer.blocks_ok(BLOCKS - 1, 2, self.target)
        writer.blocks_ok(writer.PROTECTED, 1)
        with self.assertRaises(writer.Refused):
            writer.blocks_ok(writer.PROTECTED - 1, 1)

    def test_no_upload_for_plan_or_write_without_explicit_gate(self):
        with (patch.object(writer, 'identity', return_value='mock identity'),
              patch.object(writer, 'log'), patch.object(writer.subprocess, 'run') as command,
              patch.dict(os.environ, {'DARWIN_WRITE': ''})):
            writer.cmd_plan(str(self.image), DATA_FIRST, self.target)
            with self.assertRaisesRegex(writer.Refused, 'DARWIN_WRITE=yes is not set'):
                writer.cmd_plan(str(self.image), DATA_FIRST, self.target, write=True)
            command.assert_not_called()


    def test_write_readback_mismatch_is_refused_and_staging_is_cleaned_up(self):
        digest = hashlib.sha256(self.image.read_bytes()).hexdigest()
        with (patch.object(writer, 'identity', return_value='mock identity') as identity,
              patch.object(writer, 'log'), patch.object(writer.subprocess, 'run') as adb,
              patch.object(writer, 'phone', side_effect=[digest + '  staged', 'copied', '']) as shell,
              patch.object(writer, 'phone_sum', return_value='0' * 64) as readback,
              patch.dict(os.environ, {'DARWIN_WRITE': 'yes'})):
            adb.return_value = subprocess.CompletedProcess([], 0, '', '')
            with self.assertRaisesRegex(writer.Refused, 'read back'):
                writer.cmd_plan(str(self.image), DATA_FIRST, self.target, write=True)
            identity.assert_called_with(self.target)
            self.assertEqual(identity.call_count, 2)
            readback.assert_called_once_with(DATA_FIRST, 1, self.target)
            upload = adb.call_args.args[0]
            self.assertEqual(upload[:3], ['adb', 'push', str(self.image)])
            temporary = upload[3]
            self.assertEqual(shell.call_args_list[0].args[0].strip(), 'sha256sum ' + temporary)
            guarded = shell.call_args_list[1].args[0]
            self.assertTrue(guarded.startswith(writer.planned_guard(self.target)))
            self.assertIn(f'if={temporary} of={writer.DEV} bs={BS} seek={DATA_FIRST} count=1', guarded)
            self.assertEqual(shell.call_args_list[2].args[0].strip(), 'rm -f ' + temporary)


    def system_prefix(self):
        def container(blocks):
            header = bytearray(BS)
            struct.pack_into('<4sIQ', header, 32, NX_MAGIC, BS, blocks)
            struct.pack_into('<Q', header, 0, fletcher64(header[8:]))
            return bytes(header) + bytes((blocks - 1) * BS)

        prefix = container(2) + container(1) + container(3)
        self.image.write_bytes(prefix)
        return prefix

    def test_system_plan_requires_approved_gpt_and_explicit_write_gate(self):
        self.system_prefix()
        with (patch.object(writer, 'identity', return_value='mock identity') as identity,
              patch.object(writer, 'log') as log, patch.object(writer.subprocess, 'run') as adb,
              patch.dict(os.environ, {'DARWIN_WRITE': ''})):
            with self.assertRaisesRegex(writer.Refused, 'requires --gpt'):
                writer.cmd_system(str(self.image), None)
            identity.assert_not_called()
            writer.cmd_system(str(self.image), self.target)
            self.assertIn('seek=0 count=6', log.call_args.args[0])
            with self.assertRaisesRegex(writer.Refused, 'DARWIN_WRITE=yes is not set'):
                writer.cmd_system(str(self.image), self.target, write=True)
            adb.assert_not_called()

    def test_system_prefix_must_fit_and_contain_exactly_three_valid_containers(self):
        prefix = self.system_prefix()
        damaged = bytearray(prefix)
        damaged[2 * BS + 100] = 1
        wrong = (
            (prefix[:3 * BS], 'App cryptex'),
            (prefix[:-BS], 'extends past the end'),
            (prefix + bytes(BS), 'unexpected bytes'),
            (damaged, 'superblock checksum'),
        )
        with patch.object(writer, 'identity') as identity:
            for image, reason in wrong:
                with self.subTest(reason=reason):
                    self.image.write_bytes(image)
                    with self.assertRaisesRegex(ValueError, reason):
                        writer.cmd_system(str(self.image), self.target)
            with self.image.open('wb') as oversized:
                oversized.truncate((DATA_FIRST + 1) * BS)
            with self.assertRaisesRegex(ValueError, 'whole .* blocks'):
                writer.cmd_system(str(self.image), self.target)
            identity.assert_not_called()

    def test_system_write_checks_guard_and_reads_back_the_exact_prefix(self):
        digest = hashlib.sha256(self.system_prefix()).hexdigest()
        with (patch.object(writer, 'identity', return_value='mock identity') as identity,
              patch.object(writer, 'log'), patch.object(writer.subprocess, 'run') as adb,
              patch.object(writer, 'phone', side_effect=[digest + '  staged', 'copied', '']) as shell,
              patch.object(writer, 'phone_sum', return_value=digest) as readback,
              patch.dict(os.environ, {'DARWIN_WRITE': 'yes'})):
            adb.return_value = subprocess.CompletedProcess([], 0, '', '')
            writer.cmd_system(str(self.image), self.target, write=True)
            self.assertEqual(identity.call_count, 2)
            guarded = shell.call_args_list[1].args[0]
            self.assertTrue(guarded.startswith(writer.planned_guard(self.target)))
            self.assertIn(f'of={writer.DEV} bs={BS} seek=0 count=6 conv=notrunc,fsync', guarded)
            readback.assert_called_once_with(0, 6, self.target)


    def backup_fixture(self, incoming=None):
        prefix = self.system_prefix()
        digest = hashlib.sha256(prefix).hexdigest()
        headers = [prefix[block * BS:(block + 1) * BS] for block in (0, 2, 3)]

        def stream(args, *, stdout, **_):
            self.assertEqual(args[:4], ['adb', 'exec-out', 'su', '-c'])
            self.assertTrue(args[4].startswith(writer.planned_guard(self.target)))
            self.assertIn(f'dd if={writer.DEV} bs={BS} skip=0 count=6', args[4])
            self.assertNotIn(' of=', args[4])
            stdout.write(prefix if incoming is None else incoming)
            return subprocess.CompletedProcess(args, 0, b'', b'')

        return prefix, digest, headers, stream

    def test_system_backup_is_read_only_and_verified(self):
        prefix, digest, headers, stream = self.backup_fixture()
        output = self.image.with_name('rollback.img')
        with (patch.object(writer, 'phone', side_effect=headers) as shell,
              patch.object(writer, 'phone_sum', return_value=digest) as hashes,
              patch.object(writer.subprocess, 'run', side_effect=stream) as transfer,
              patch.object(writer, 'log')):
            writer.cmd_backup_system(output, self.target)
            self.assertEqual(output.read_bytes(), prefix)
            self.assertEqual(transfer.call_count, 1)
            self.assertEqual(hashes.call_count, 2)
            for call, block in zip(shell.call_args_list, (0, 2, 3), strict=True):
                self.assertTrue(call.kwargs['binary'])
                self.assertIn(f'skip={block} count=1', call.args[0])
            with self.assertRaises(FileExistsError):
                writer.cmd_backup_system(output, self.target)
            self.assertEqual(output.read_bytes(), prefix)
            self.assertEqual(transfer.call_count, 1)

    def test_system_backup_does_not_probe_a_header_in_hfsx(self):
        header = bytearray(self.system_prefix()[:BS])
        struct.pack_into('<Q', header, 40, DATA_FIRST)
        struct.pack_into('<Q', header, 0, fletcher64(header[8:]))
        output = self.image.with_name('rollback.img')
        with patch.object(writer, 'phone', return_value=bytes(header)) as shell:
            with self.assertRaisesRegex(writer.Refused, 'before the HFSX data boundary'):
                writer.cmd_backup_system(output, self.target)
            shell.assert_called_once()
            self.assertFalse(output.exists())

    def test_incomplete_or_changed_system_backup_is_not_published(self):
        for shortened in (False, True):
            with self.subTest(shortened=shortened):
                prefix = self.system_prefix()
                _, digest, headers, stream = self.backup_fixture(prefix[:-BS] if shortened else None)
                output = self.image.with_name('rollback.img')
                with (patch.object(writer, 'phone', side_effect=headers),
                      patch.object(writer, 'phone_sum', side_effect=[digest, '1' * 64]),
                      patch.object(writer.subprocess, 'run', side_effect=stream)):
                    with self.assertRaisesRegex(writer.Refused, 'incomplete backup|changed during backup'):
                        writer.cmd_backup_system(output, self.target)
                self.assertFalse(output.exists())
                self.assertFalse(list(output.parent.glob('.rollback.img.*')))

    def test_system_update_requires_a_backup_of_the_live_prefix(self):
        prefix = self.system_prefix()
        backup = self.image.with_name('backup')
        backup.write_bytes(prefix)
        with (patch.object(writer, 'identity', return_value='mock identity'),
              patch.object(writer, 'phone_sum', return_value='1' * 64),
              patch.object(writer, 'log'), patch.object(writer.subprocess, 'run') as adb,
              patch.dict(os.environ, {'DARWIN_WRITE': 'yes'})):
            with self.assertRaisesRegex(writer.Refused, 'backup does not match the installed system'):
                writer.cmd_system(str(self.image), self.target, write=True, backup=backup)
            adb.assert_not_called()

    def test_system_update_rechecks_the_old_hash_inside_the_write_guard(self):
        prefix = self.system_prefix()
        backup = self.image.with_name('backup')
        backup.write_bytes(prefix)
        digest = hashlib.sha256(prefix).hexdigest()
        with (patch.object(writer, 'identity', return_value='mock identity'),
              patch.object(writer, 'phone_sum', return_value=digest),
              patch.object(writer, 'log'),
              patch.object(writer, 'phone', side_effect=[digest + '  staged', 'copied', '']) as shell,
              patch.object(writer.subprocess, 'run', return_value=subprocess.CompletedProcess([], 0, '', '')),
              patch.dict(os.environ, {'DARWIN_WRITE': 'yes'})):
            writer.cmd_system(str(self.image), self.target, write=True, backup=backup)
            script = shell.call_args_list[1].args[0]
            self.assertLess(script.index('expect installed-system'), script.index(f'of={writer.DEV}'))
            self.assertIn(digest, script)
            self.assertIn(f'seek=0 count=6 conv=notrunc,fsync', script)

    def test_restore_rejects_a_wrong_digest_before_android_contact(self):
        self.system_prefix()
        with patch.object(writer, 'identity') as identity:
            with self.assertRaisesRegex(writer.Refused, 'differs from its recorded SHA-256'):
                writer.cmd_system(str(self.image), self.target, write=True, expected_digest='1' * 64)
            identity.assert_not_called()

    def test_a_lost_connection_during_cleanup_keeps_the_original_write_error(self):
        digest = hashlib.sha256(self.system_prefix()).hexdigest()
        with (patch.object(writer, 'identity', return_value='mock identity'),
              patch.object(writer, 'log') as log,
              patch.object(writer, 'phone', side_effect=[digest + '  staged',
                           writer.Refused('write interrupted'), writer.Refused('connection lost')]),
              patch.object(writer.subprocess, 'run', return_value=subprocess.CompletedProcess([], 0, '', '')),
              patch.dict(os.environ, {'DARWIN_WRITE': 'yes'})):
            with self.assertRaisesRegex(writer.Refused, 'write interrupted'):
                writer.cmd_system(str(self.image), self.target, write=True, expected_digest=digest)
            self.assertIn('could not remove staging file', log.call_args.args[0])

    def data_image(self, front=None, fill=bytes(4), volume_blocks=None):
        expected_blocks = self.target.blocks - DATA_FIRST
        volume_blocks = expected_blocks if volume_blocks is None else volume_blocks
        primary, alternate = bytearray(BS), bytearray(BS)
        for header, at in ((primary, 1024), (alternate, BS - 1024)):
            header[at:at + 2] = b'HX'
            struct.pack_into('>I', header, at + 4, HFS_JOURNALED)
            struct.pack_into('>II', header, at + 40, BS, volume_blocks)
        chunks = [chunk(DONT_CARE, DATA_FIRST, 0) if front is None else front,
                  chunk(RAW, 1, BS) + primary,
                  chunk(FILL, 1, 4) + fill,
                  chunk(DONT_CARE, expected_blocks - 3, 0),
                  chunk(RAW, 1, BS) + alternate]
        self.image.write_bytes(struct.pack('<IHHHHIIII', MAGIC, 1, 0, 28, 12, BS, self.target.blocks,
                                         len(chunks), 0) + b''.join(chunks))
        return primary, alternate

    def test_malformed_data_images_are_refused_before_android_contact(self):
        with patch.object(writer, 'identity') as identity:
            for options, reason in (
                ({'front': chunk(DONT_CARE, DATA_FIRST - 1, 0)}, 'before the HFSX boundary'),
                ({'front': chunk(RAW, 1, BS) + bytes(BS)}, 'before the HFSX boundary'),
                ({'fill': b'1234'}, 'unsupported sparse data chunk'),
                ({'volume_blocks': 1}, 'wrong geometry'),
            ):
                with self.subTest(reason=reason):
                    self.data_image(**options)
                    with self.assertRaisesRegex(ValueError, reason):
                        writer.cmd_data(str(self.image), self.target)
            self.data_image()
            self.image.write_bytes(self.image.read_bytes()[:-BS])
            with self.assertRaisesRegex(ValueError, 'truncated RAW chunk'):
                writer.cmd_data(str(self.image), self.target)
            identity.assert_not_called()

    def test_data_install_writes_only_raw_and_fill_extents(self):
        primary, alternate = self.data_image()
        darwin, staged = self.image.with_name('mock-darwin'), self.image.with_name('staging')
        sentinel = b'keep'
        untouched = (0, DATA_FIRST - 1, DATA_FIRST + 2, self.target.blocks - 2)
        with darwin.open('wb') as disk:
            disk.truncate(self.target.blocks * BS)
            for block in untouched + (DATA_FIRST + 1,):
                disk.seek(block * BS)
                disk.write(sentinel)
        run_real = subprocess.run

        def upload(args, **kwargs):
            self.assertEqual(args[:2], ['adb', 'push'])
            self.assertEqual(args[3], str(staged))
            shutil.copyfile(args[2], args[3])
            self.assertEqual(staged.read_bytes(), primary + alternate)
            return subprocess.CompletedProcess(args, 0, '', '')

        fail_alternate = False

        def android(script):
            if fail_alternate:
                script = f"""
dd() {{
    case " $* " in
        *" seek={self.target.blocks - 1} "*) return 1 ;;
    esac
    command dd "$@"
}}
""" + script
            return run_real(['bash'], input=script, capture_output=True, text=True, check=True).stdout

        with (patch.object(writer, 'identity', return_value='mock identity'),
              patch.object(writer, 'planned_guard', return_value='set -e\nset -o pipefail\n'),
              patch.object(writer, 'DEV', str(darwin)), patch.object(writer, 'staged_path', return_value=str(staged)),
              patch.object(writer, 'phone', side_effect=android), patch.object(writer, 'log'),
              patch.object(writer.subprocess, 'run', side_effect=upload) as push):
            writer.cmd_data(str(self.image), self.target)
            with patch.dict(os.environ, {'DARWIN_WRITE': ''}):
                with self.assertRaisesRegex(writer.Refused, 'DARWIN_WRITE=yes is not set'):
                    writer.cmd_data(str(self.image), self.target, write=True)
            push.assert_not_called()
            with patch.dict(os.environ, {'DARWIN_WRITE': 'yes'}):
                fail_alternate = True
                with self.assertRaises(subprocess.CalledProcessError):
                    writer.cmd_data(str(self.image), self.target, write=True)
                self.assertFalse(staged.exists())
                with darwin.open('rb') as disk:
                    disk.seek(DATA_FIRST * BS)
                    self.assertEqual(disk.read(BS), bytes(BS))
                fail_alternate = False
                writer.cmd_data(str(self.image), self.target, write=True)
            self.assertEqual(push.call_count, 2)
        self.assertFalse(staged.exists())
        with darwin.open('rb') as disk:
            for block, value in ((DATA_FIRST, primary), (DATA_FIRST + 1, bytes(BS)),
                                 (self.target.blocks - 1, alternate)):
                disk.seek(block * BS)
                self.assertEqual(disk.read(BS), value)
            for block in untouched:
                disk.seek(block * BS)
                self.assertEqual(disk.read(len(sentinel)), sentinel)

if __name__ == '__main__':
    unittest.main()
