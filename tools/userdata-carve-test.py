#!/usr/bin/env python3
"""Exercise the host-only GPT planner with synthetic userdata snapshots."""
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest
import uuid
import zlib

from gpt import seal
from mkdatavol import MIN_DARWIN_BLOCKS, darwin_blocks_from_gpt

BS = 4096
DISK = 2_000_000
FIRST = 32768
LAST = DISK - 6
SEGMENT_BLOCKS = 512
MAIN_BLOCK = 4096
FS_BLOCKS = LAST - FIRST + 1
SEGMENTS = (FS_BLOCKS - MAIN_BLOCK) // SEGMENT_BLOCKS
CUT = 2**30 // BS
PLANNER = Path(__file__).with_name("userdata-carve.py")


def crc(data):
    return zlib.crc32(data) & 0xffffffff


def table_images(directory, overlapping=False, disk=DISK):
    last = disk - 6
    table = bytearray(4 * 128)
    table[:16] = uuid.UUID("0fc63daf-8483-4772-8e79-3d69d8477de4").bytes_le
    table[16:32] = uuid.UUID(int=7).bytes_le
    struct.pack_into("<QQ", table, 32, FIRST, last)
    table[56:72] = "userdata".encode("utf-16le")
    if overlapping:
        table[128:144] = uuid.UUID(int=9).bytes_le
        table[144:160] = uuid.UUID(int=10).bytes_le
        struct.pack_into("<QQ", table, 160, FIRST - 10, FIRST + 10)
    disk_guid = uuid.UUID(int=8).bytes_le

    def header(my, alternate, table_lba):
        block = bytearray(BS)
        struct.pack_into("<8sIIIIQQQQ16sQIII", block, 0, b"EFI PART", 0x10000, 92, 0, 0,
                         my, alternate, 4, last, disk_guid, table_lba, 4, 128, crc(table))
        struct.pack_into("<I", block, 16, crc(block[:92]))
        return block

    head = bytearray(8 * BS)
    tail = bytearray(8 * BS)
    head[BS:2 * BS] = header(1, disk - 1, 2)
    head[2 * BS:2 * BS + len(table)] = table
    tail[6 * BS:6 * BS + len(table)] = table
    tail[7 * BS:] = header(disk - 1, 1, disk - 2)
    (directory / "gpt-head.bin").write_bytes(head)
    (directory / "gpt-tail.bin").write_bytes(tail)


def superblock(path, blocks, segments, magic=0xf2f52010, volume=20, copies=2, segs_per_sec=1):
    sb = bytearray(BS)
    struct.pack_into("<I", sb, 1024, magic)
    struct.pack_into("<III", sb, 1024 + 16, 12, 9, segs_per_sec)
    struct.pack_into("<QII", sb, 1024 + 36, blocks, segments // segs_per_sec, segments + 8)
    struct.pack_into("<I", sb, 1024 + 68, segments)
    struct.pack_into("<I", sb, 1024 + 92, MAIN_BLOCK)
    sb[1024 + 108:1024 + 124] = uuid.UUID(int=volume).bytes
    path.write_bytes(sb * copies)


class Carve(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.mkdtemp()
        self.addCleanup(shutil.rmtree, tmp)
        self.directory = Path(tmp)
        table_images(self.directory)
        superblock(self.directory / "userdata-meta-before.bin", FS_BLOCKS, SEGMENTS)
        self.segment_info(SEGMENTS)

    def segment_info(self, segments):
        entries = ["0|1"] + ["0|0"] * (segments - 1)
        text = "".join(f"{i} {' '.join(entries[i:i + 10])}\n" for i in range(0, segments, 10))
        (self.directory / "segment_info-before.txt").write_text(text, encoding="utf-8")

    def run_plan(self, size="1", *names):
        return subprocess.run([sys.executable, str(PLANNER), str(self.directory), size, *names],
                              capture_output=True, text=True, check=False)

    def assert_no_gpt(self):
        self.assertFalse(list(self.directory.glob("gpt-*.new")))

    def test_shrink_plan_does_not_emit_gpt_before_readback(self):
        result = self.run_plan()
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("sb-after.bin", result.stdout)
        self.assertNotIn("of=/dev/block/sda", result.stdout)
        self.assert_no_gpt()

    def test_verified_shrink_emits_both_gpts(self):
        after = self.directory / "sb-after.bin"
        superblock(after, FS_BLOCKS - CUT, SEGMENTS - CUT // SEGMENT_BLOCKS)
        result = self.run_plan()
        self.assertEqual(result.returncode, 0, result.stderr)
        head = (self.directory / "gpt-head.new").read_bytes()
        tail = (self.directory / "gpt-tail.new").read_bytes()
        self.assertEqual(head[2*BS:2*BS+512], tail[6*BS:6*BS+512])
        self.assertEqual(struct.unpack_from("<Q", head, 2*BS + 40)[0], LAST - CUT)
        first, last = struct.unpack_from("<QQ", head, 2*BS + 128 + 32)
        self.assertEqual(first % SEGMENT_BLOCKS, 0)
        self.assertGreater(first, LAST - CUT)
        self.assertEqual(last, LAST)

    def test_corrupt_readback_refuses(self):
        superblock(self.directory / "sb-after.bin", FS_BLOCKS - CUT, SEGMENTS - CUT // SEGMENT_BLOCKS, magic=0)
        result = self.run_plan()
        self.assertNotEqual(result.returncode, 0)
        self.assert_no_gpt()

    def test_readback_with_the_right_size_from_a_different_volume_refuses(self):
        superblock(self.directory / "sb-after.bin", FS_BLOCKS - CUT, SEGMENTS - CUT // SEGMENT_BLOCKS, volume=21)
        result = self.run_plan()
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("resize readback belongs to a different F2FS volume", result.stderr)
        self.assert_no_gpt()

    def test_torn_resize_readback_refuses(self):
        after = self.directory / "sb-after.bin"
        superblock(after, FS_BLOCKS - CUT, SEGMENTS - CUT // SEGMENT_BLOCKS, copies=1)
        with after.open("ab") as dst:
            dst.write((self.directory / "userdata-meta-before.bin").read_bytes()[BS:])
        result = self.run_plan()
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("F2FS superblocks disagree", result.stderr)
        self.assert_no_gpt()

    def test_one_old_superblock_can_preview_but_cannot_emit_gpt(self):
        superblock(self.directory / "userdata-meta-before.bin", FS_BLOCKS, SEGMENTS, copies=1)
        self.assertEqual(self.run_plan().returncode, 0)
        self.assert_no_gpt()
        superblock(self.directory / "sb-after.bin", FS_BLOCKS - CUT, SEGMENTS - CUT // SEGMENT_BLOCKS)
        result = self.run_plan()
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("both F2FS superblocks", result.stderr)
        self.assert_no_gpt()

    def test_target_and_readback_use_whole_sections(self):
        per_section = 3 * SEGMENT_BLOCKS
        segments = SEGMENTS // 3 * 3
        block_count = MAIN_BLOCK + segments * SEGMENT_BLOCKS + 90
        cut = CUT // per_section * per_section
        superblock(self.directory / "userdata-meta-before.bin", block_count, segments, segs_per_sec=3)
        self.segment_info(segments)
        target = (block_count - cut) // per_section * per_section
        result = self.run_plan()
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn(f"F2FS resize target: {target} blocks", result.stdout)
        superblock(self.directory / "sb-after.bin", block_count - cut, segments - cut // SEGMENT_BLOCKS,
                   segs_per_sec=3)
        result = self.run_plan()
        self.assertEqual(result.returncode, 0, result.stderr)
        head = (self.directory / "gpt-head.new").read_bytes()
        self.assertEqual(struct.unpack_from("<Q", head, 2*BS + 40)[0], FIRST + block_count - cut - 1)

    def test_checksummed_superblocks_with_bad_checksums_refuse(self):
        after = self.directory / "sb-after.bin"
        superblock(after, FS_BLOCKS - CUT, SEGMENTS - CUT // SEGMENT_BLOCKS)
        data = bytearray(after.read_bytes())
        for base in (1024, BS + 1024):
            struct.pack_into("<I", data, base + 32, BS - 1024 - 4)
            struct.pack_into("<I", data, base + 2180, 0x0800)
        after.write_bytes(data)
        result = self.run_plan()
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("bad F2FS superblock checksum", result.stderr)
        self.assert_no_gpt()

    def test_duplicate_segment_info_cannot_hide_a_used_tail_segment(self):
        superblock(self.directory / "sb-after.bin", FS_BLOCKS - CUT, SEGMENTS - CUT // SEGMENT_BLOCKS)
        snapshot = self.directory / "segment_info-before.txt"
        used_tail = snapshot.read_text().rstrip()
        self.assertTrue(used_tail.endswith("0|0"))
        snapshot.write_text(used_tail[:-3] + f"0|1\n{SEGMENTS - 1} 0|0\n")
        result = self.run_plan()
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("invalid segment_info record", result.stderr)
        self.assert_no_gpt()

    def test_overlapping_gpt_refuses_even_when_crcs_match(self):
        table_images(self.directory, overlapping=True)
        result = self.run_plan()
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("does not check out", result.stderr)
        self.assert_no_gpt()

    def test_explicit_wipe_creates_only_local_outputs(self):
        result = subprocess.run([sys.executable, str(PLANNER), "--wipe", str(self.directory), "1"],
                                capture_output=True, text=True, check=False)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(len(list(self.directory.glob("gpt-*.new"))), 2)

    def test_invalid_size_and_name_refuse(self):
        for size, name in [("0", "darwin"), ("-1", "darwin"), ("100", "darwin"), ("1", "x"*37)]:
            with self.subTest(size=size, name=name):
                self.assertNotEqual(self.run_plan(size, name).returncode, 0)
                self.assert_no_gpt()

    def prepare_restore(self):
        superblock(self.directory / "sb-after.bin", FS_BLOCKS - CUT, SEGMENTS - CUT // SEGMENT_BLOCKS)
        result = self.run_plan()
        self.assertEqual(result.returncode, 0, result.stderr)
        live = self.directory / "live"
        live.mkdir()
        for part in ("head", "tail"):
            shutil.copyfile(self.directory / f"gpt-{part}.new", live / f"gpt-{part}.bin")
        return live

    def run_restore(self, live, with_plan=True):
        args = ["--plan", str(self.directory)] if with_plan else []
        return subprocess.run([sys.executable, str(PLANNER), "--restore", str(live), *args],
                              capture_output=True, text=True, check=False)

    def assert_restored_backup(self, live):
        for part in ("head", "tail"):
            expected = (self.directory / f"gpt-{part}.bin").read_bytes()
            self.assertEqual((live / f"gpt-{part}.restore").read_bytes(), expected)

    def test_restore_rejects_the_live_layout_without_the_original_plan(self):
        live = self.prepare_restore()
        result = self.run_restore(live, with_plan=False)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("--plan", result.stderr)
        self.assertFalse(list(live.glob("*.restore")))

    def test_restore_reverts_carved_gpt_to_original_table(self):
        live = self.prepare_restore()
        result = self.run_restore(live)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("GPT restore order: primary then backup", result.stdout)
        self.assert_restored_backup(live)

    def test_restore_accepts_one_interrupted_copy_with_a_whole_backup(self):
        live = self.prepare_restore()
        head = live / "gpt-head.bin"
        old_head = (self.directory / "gpt-head.bin").read_bytes()
        head.write_bytes(old_head[:2*BS] + head.read_bytes()[2*BS:])
        shutil.copyfile(self.directory / "gpt-tail.bin", live / "gpt-tail.bin")
        result = self.run_restore(live)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("GPT restore order: primary (", result.stdout)
        self.assert_restored_backup(live)

    def test_restore_refuses_unrecognized_live_blocks(self):
        live = self.prepare_restore()
        head = live / "gpt-head.bin"
        altered_head = bytearray(head.read_bytes())
        altered_head[0] ^= 1
        head.write_bytes(altered_head)
        result = self.run_restore(live)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("live GPT block", result.stderr)
        self.assertFalse(list(live.glob("*.restore")))

    def test_restore_refuses_two_torn_copies(self):
        live = self.prepare_restore()
        head, tail = live / "gpt-head.bin", live / "gpt-tail.bin"
        old_head = (self.directory / "gpt-head.bin").read_bytes()
        old_tail = (self.directory / "gpt-tail.bin").read_bytes()
        head.write_bytes(old_head[:2*BS] + head.read_bytes()[2*BS:])
        tail.write_bytes(tail.read_bytes()[:7*BS] + old_tail[7*BS:])
        result = self.run_restore(live)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("complete GPT copy", result.stderr)
        self.assertFalse(list(live.glob("*.restore")))

    def test_restore_refuses_a_carved_plan_that_changed_userdata_attributes(self):
        live = self.prepare_restore()
        head_path, tail_path = self.directory / "gpt-head.new", self.directory / "gpt-tail.new"
        head, tail = bytearray(head_path.read_bytes()), bytearray(tail_path.read_bytes())
        table = head[2*BS:2*BS + 512]
        struct.pack_into("<Q", table, 48, 1)
        head[2*BS:2*BS + 512] = tail[6*BS:6*BS + 512] = table
        head[BS:2*BS] = seal(head[BS:2*BS], table)
        tail[7*BS:8*BS] = seal(tail[7*BS:8*BS], table)
        head_path.write_bytes(head)
        tail_path.write_bytes(tail)
        shutil.copyfile(head_path, live / "gpt-head.bin")
        shutil.copyfile(tail_path, live / "gpt-tail.bin")
        result = self.run_restore(live)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("pre-install GPT", result.stderr)
        self.assertFalse(list(live.glob("*.restore")))


class DataVolumeGeometry(unittest.TestCase):
    def test_planned_geometry_and_mismatched_gpt_copies(self):
        with tempfile.TemporaryDirectory() as tmp:
            directory = Path(tmp)
            table_images(directory, disk=13_672 * SEGMENT_BLOCKS)
            before_head = directory / "gpt-head.bin"
            before_tail = directory / "gpt-tail.bin"
            with self.assertRaisesRegex(ValueError, "exactly one.*named darwin"):
                darwin_blocks_from_gpt(before_head, before_tail)
            subprocess.run([sys.executable, str(PLANNER), "--wipe", str(directory), "20"],
                           capture_output=True, text=True, check=True)
            head = directory / "gpt-head.new"
            tail = directory / "gpt-tail.new"
            self.assertEqual(darwin_blocks_from_gpt(head, tail), MIN_DARWIN_BLOCKS + 512)
            with self.assertRaisesRegex(ValueError, "GPT copies must validate and agree"):
                darwin_blocks_from_gpt(head, before_tail)


if __name__ == "__main__":
    unittest.main()
