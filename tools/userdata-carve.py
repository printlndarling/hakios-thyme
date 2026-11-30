#!/usr/bin/env python3
"""Cut a partition of this port's own off the end of Android's userdata: the new GPT, made and checked here.

usage: userdata-carve.py DIR GIB [NAME]
       userdata-carve.py --wipe DIR GIB [NAME]
       userdata-carve.py --restore LIVE --plan PLAN [NAME]

--wipe: Android's data is to be erased and userdata made again (fastboot -w), so no f2fs is shrunk and none is read:
userdata ends where NAME begins, NAME being the last GIB of the unit (from a 2 MB boundary). Only gpt-head.bin and
gpt-tail.bin are needed in DIR (tools/backup-partitions.py's gpt-sda-head.bin and gpt-sda-tail.bin). Everything else --
the checks of the old and the new table, two entries changed and nothing more -- is as without it.
  DIR   what was saved from the phone under Android (adb's root shell), all read only:
          gpt-head.bin             the first 8 blocks of LUN 0 (dd if=/dev/block/sda bs=4096 count=8)
          gpt-tail.bin             its last 8 blocks (... skip=BLOCKS-8 count=8)
          userdata-meta-before.bin the first two blocks of userdata (both F2FS superblocks)
          segment_info-before.txt  /proc/fs/f2fs/sda33/segment_info
          sb-after.bin             the first two blocks of userdata after a successful shrink
  GIB   how much to take off the end of userdata, in GiB (rounded down to whole F2FS sections)
  NAME  the new partition's name (default darwin)

Android's userdata on this phone is a plain f2fs (no metadata encryption: its superblock lies on the
flash as it is) that fills its partition, the last of LUN 0. Taking GIB off its end takes two steps
on the phone: first the filesystem is shrunk in place, by Android's own kernel
(tools/android/f2fs-resize, F2FS_IOC_RESIZE_FS), and only then the partition, by writing the
GPT this makes: userdata ends exactly where the shrunk f2fs ends, and a new partition NAME (of the
APFS container type) has the rest from the next 2 MB on. The kernel takes whole sections off the
main area and leaves the filesystem's own slack at its end (the blocks past the last whole segment)
as it was, so the shrunk f2fs keeps its old remainder after removing the requested whole sections.

Both steps belong to one session of Android, with no reboot between them: at every boot fs_mgr
runs resize.f2fs on userdata, which grows the filesystem to whatever its partition is -- a shrunk
f2fs in the old partition is grown straight back (seen on this phone). With userdata exactly the
filesystem's size there is nothing for it to do. Nothing else in the table changes -- no other entry, no GUID, no
name, no attribute -- and both copies of the table (the primary one at the start of LUN 0, the
backup at its end) are made, each with its CRC-32s, then read back here and checked the same way a
firmware would.

Without sb-after.bin, the non-wipe plan prints the requested f2fs size only. With matching UUID and geometry in both copies of
sb-after.bin (or in the explicit --wipe mode), it writes gpt-head.new and gpt-tail.new into DIR
and prints the commands for those files. It refuses unless the old GPT checks out, userdata
is last, and the proposed shrink removes no f2fs segment that holds valid blocks.

--restore uses fresh GPT snapshots in LIVE and the original .bin and .new pairs in PLAN.
It emits the pre-install snapshots only when the installed plan reverses exactly and at
least one live copy is complete. It does not write the disk.
"""
import argparse
import re
import struct
import sys
import uuid
import zlib
from typing import NamedTuple

from gpt import APFS_CONTAINER, BS, check, entries_of, read_pair, read_snapshots, seal


def main():
    args = sys.argv[1:]
    if '--restore' in args:
        args.remove('--restore')
        parser = argparse.ArgumentParser(
            usage='%(prog)s --restore LIVE --plan PLAN [NAME]',
            description='Make local rollback GPTs from the original carve plan and fresh LUN 0 snapshots.')
        parser.add_argument('live', help='directory with current gpt-head.bin and gpt-tail.bin')
        parser.add_argument('--plan', required=True, help='original plan directory with gpt-*.bin and gpt-*.new')
        parser.add_argument('name', nargs='?', default='darwin', metavar='NAME')
        restore = parser.parse_intermixed_args(args)
        return restore_table(restore.live, restore.plan, restore.name)
    wipe = '--wipe' in args
    if wipe:
        args.remove('--wipe')
    if len(args) not in (2, 3):
        sys.exit(__doc__)
    d, size = args[:2]
    try:
        gib = int(size)
    except ValueError:
        sys.exit('userdata-carve.py: GIB must be a positive integer')
    if gib <= 0:
        sys.exit('userdata-carve.py: GIB must be a positive integer')
    name = args[2] if len(args) > 2 else 'darwin'
    if not name or '\0' in name or len(name.encode('utf-16le')) > 72:
        sys.exit('userdata-carve.py: invalid GPT partition name')
    head, tail, disk = read_pair(f'{d}/gpt-head.bin', f'{d}/gpt-tail.bin')
    ok, ph, bh, entries = check('the table now', head, tail, disk)
    if not ok:
        sys.exit('userdata-carve.py: the table on the phone does not check out; nothing made')

    used = [i for i, e in enumerate(entries) if e['type'].int != 0]
    ud = [i for i in used if entries[i]['name'] == 'userdata']
    if len(ud) != 1:
        sys.exit('userdata-carve.py: not exactly one partition named userdata')
    u = ud[0]
    if any(entries[i]['last'] > entries[u]['last'] for i in used) or entries[u]['last'] != ph['last_usable']:
        sys.exit('userdata-carve.py: userdata is not the last partition, reaching to the end of the unit')
    if any(e['name'] == name for e in entries):
        sys.exit(f'userdata-carve.py: there is a partition named {name} already')
    free = [i for i, e in enumerate(entries) if e['type'].int == 0]
    if not free or free[0] < max(used):
        sys.exit('userdata-carve.py: no free entry after the used ones')
    slot = free[0]

    if wipe:
        new_first = (ph['last_usable'] + 1 - gib * 2**30 // BS) // 512 * 512
        if new_first <= entries[u]['first'] + 256 * 2**20 // BS:
            sys.exit(f'userdata-carve.py: {gib} GiB leaves userdata less than 256 MB')
        part_end = new_first
        print(f'userdata: lba {entries[u]["first"]}..{entries[u]["last"]} -> {entries[u]["first"]}..{part_end - 1} '
              f'({(part_end - entries[u]["first"]) * BS / 2**30:.2f} GiB), to be made again (fastboot -w): its data goes')
    else:
        part_end, new_first, shrink_blocks, verified = carve_f2fs(d, gib, entries, u, name)
    new_last = ph['last_usable']
    if new_first > new_last:
        sys.exit(f'userdata-carve.py: {gib} GiB does not leave room for an aligned partition')
    print(f'{name}: lba {new_first}..{new_last} ({(new_last - new_first + 1) * BS / 2**30:.3f} GiB), '
          f'entry {slot} (sda{slot + 1} under Android), type APFS container')
    if not wipe and not verified:
        print(f'F2FS resize target: {shrink_blocks} blocks of {BS} bytes')
        print('To generate the GPT files, save both resized F2FS superblocks as sb-after.bin (the first two blocks)')
        print('and rerun this plan before reboot. No GPT files were generated.')
        return
    make_table(d, head, tail, disk, ph, bh, entries, u, slot, name, new_first, new_last, part_end, wipe)


F2FS_MAGIC = 0xf2f52010
F2FS_SB_OFFSET = 1024
F2FS_SB_CHECKSUM = 0x0800


class F2FSGeometry(NamedTuple):
    log_bps: int
    segments_per_section: int
    blocks: int
    sections: int
    segments: int
    main_segments: int
    main_start: int
    volume_id: bytes
    features: int


def f2fs_superblock(block, path):
    # Offsets in the packed f2fs_super_block from include/linux/f2fs_fs.h.
    sb = block[F2FS_SB_OFFSET:]
    magic, = struct.unpack_from('<I', sb, 0)
    log_bs, log_bps, per_section = struct.unpack_from('<III', sb, 16)
    blocks, sections, segments = struct.unpack_from('<QII', sb, 36)
    main_segments, = struct.unpack_from('<I', sb, 68)
    main_start, = struct.unpack_from('<I', sb, 92)
    volume_id = sb[108:124]
    features, = struct.unpack_from('<I', sb, 2180)
    multi_device = sb[2201] != 0  # devs[0].path starts here
    if magic != F2FS_MAGIC or log_bs != 12 or not 1 <= log_bps < 32 or multi_device:
        sys.exit(f'userdata-carve.py: {path} does not contain single-device F2FS with 4 KiB blocks')
    if (not any(volume_id) or not 0 < main_segments <= segments or not per_section or
            sections * per_section != main_segments):
        sys.exit(f'userdata-carve.py: invalid F2FS volume identity or section geometry in {path}')
    if features & F2FS_SB_CHECKSUM:
        offset, = struct.unpack_from('<I', sb, 32)
        if offset != len(sb) - 4:
            sys.exit(f'userdata-carve.py: invalid F2FS superblock checksum offset in {path}')
        stored, = struct.unpack_from('<I', sb, offset)
        actual = zlib.crc32(sb[:offset], F2FS_MAGIC ^ 0xffffffff) ^ 0xffffffff
        if stored != actual:
            sys.exit(f'userdata-carve.py: bad F2FS superblock checksum in {path}')
    return F2FSGeometry(log_bps, per_section, blocks, sections, segments, main_segments, main_start, volume_id, features)


def f2fs_geometry(path):
    with open(path, 'rb') as source:
        snapshot = source.read(2 * BS)
    if len(snapshot) not in (BS, 2 * BS):
        sys.exit(f'userdata-carve.py: truncated F2FS superblock snapshot in {path}')
    primary = f2fs_superblock(snapshot[:BS], path)
    both = len(snapshot) == 2 * BS
    if both and primary != f2fs_superblock(snapshot[BS:], path):
        sys.exit(f'userdata-carve.py: F2FS superblocks disagree in {path}')
    return primary, both

def carve_f2fs(d, gib, entries, u, name):
    """Plan the shrink and compare a post-shrink superblock when available."""
    before, before_both = f2fs_geometry(f'{d}/userdata-meta-before.bin')
    block_count, segs_main, main_blkaddr = before.blocks, before.main_segments, before.main_start
    per_seg = 1 << before.log_bps
    per_section = before.segments_per_section * per_seg
    part_blocks = entries[u]['last'] - entries[u]['first'] + 1
    if not (0 < main_blkaddr < block_count <= part_blocks and main_blkaddr + segs_main * per_seg <= block_count):
        sys.exit('userdata-carve.py: the original F2FS geometry does not fit userdata')
    cut_sections = gib * 2**30 // BS // per_section
    if not 0 < cut_sections < before.sections:
        sys.exit('userdata-carve.py: requested shrink must leave at least one F2FS section')
    cut_segs = cut_sections * before.segments_per_section
    new_segs = segs_main - cut_segs
    fs_blocks = block_count - cut_sections * per_section
    # The ioctl input must be section-aligned. The kernel truncates the
    # quotient of the requested reduction and preserves the old remainder.
    new_blocks = fs_blocks // per_section * per_section
    try:
        after, after_both = f2fs_geometry(f'{d}/sb-after.bin')
    except FileNotFoundError:
        after = None
    if after is not None:
        if not before_both or not after_both:
            sys.exit('userdata-carve.py: capture both F2FS superblocks before and after the shrink')
        if before.volume_id != after.volume_id:
            sys.exit('userdata-carve.py: resize readback belongs to a different F2FS volume')
        expected = before._replace(blocks=fs_blocks, sections=before.sections - cut_sections,
                                   segments=before.segments - cut_segs, main_segments=new_segs)
        if after != expected:
            sys.exit(f'userdata-carve.py: expected {fs_blocks} blocks and {new_segs} main segments '
                     'with the planned F2FS section geometry after the shrink')
        print(f'F2FS readback: both copies match {fs_blocks} blocks and {new_segs} main segments')
    part_end = entries[u]['first'] + fs_blocks                                        # userdata: exactly the f2fs
    new_start = (part_end + per_seg - 1) // per_seg * per_seg                          # 2 MB from the unit's start
    valid = {}
    with open(f'{d}/segment_info-before.txt') as source:
        for line in source:
            m = re.match(r'^(\d+)\s+(.*)$', line)
            if m:
                for k, e in enumerate(m[2].split()):
                    index = int(m[1]) + k
                    used = int(e.split('|', 1)[-1])
                    if '|' not in e or index in valid or not 0 <= used <= per_seg:
                        sys.exit(f'userdata-carve.py: invalid segment_info record for segment {index}')
                    valid[index] = used
    if len(valid) != segs_main or any(not 0 <= n < segs_main for n in valid):
        sys.exit(f'userdata-carve.py: segment_info has {len(valid)} segments, the superblock {segs_main}')
    in_tail = [s for s in range(new_segs, segs_main) if valid[s]]
    last_used = max((s for s in valid if valid[s]), default=-1)
    print(f'f2fs: {block_count} blocks, main area from block {main_blkaddr}, {segs_main} segments of {per_seg} blocks; '
          f'the last segment holding data is {last_used}')
    if in_tail:
        sys.exit(f'userdata-carve.py: {len(in_tail)} segments past the new end hold data; shrink with less, '
                 f'or let the kernel move it first')

    print(f'userdata: lba {entries[u]["first"]}..{entries[u]["last"]} ({part_blocks * BS / 2**30:.2f} GiB) '
          f'-> {entries[u]["first"]}..{part_end - 1} ({fs_blocks * BS / 2**30:.2f} GiB, the f2fs exactly); '
          f'{new_start - part_end} blocks between it and {name} belong to neither')
    return part_end, new_start, new_blocks, after is not None


def make_table(d, head, tail, disk, ph, bh, entries, u, slot, name, new_first, new_last, part_end, wipe):
    # the new table: userdata's end, and one new entry; every other byte as it was
    praw, _, pat = entries_of(head, ph, 0)
    table = bytearray(praw)
    es = ph['entry_size']
    struct.pack_into('<Q', table, u * es + 40, part_end - 1)
    e = bytearray(es)
    e[:16] = APFS_CONTAINER.bytes_le
    e[16:32] = uuid.uuid4().bytes_le
    struct.pack_into('<QQQ', e, 32, new_first, new_last, 0)
    encoded_name = name.encode('utf-16le')
    e[56:56 + len(encoded_name)] = encoded_name
    table[slot * es:(slot + 1) * es] = e
    table = bytes(table)

    new_head = bytearray(head)
    new_head[pat:pat + len(table)] = table
    new_head[BS:2 * BS] = seal(head[BS:2 * BS], table)
    _, _, bat = entries_of(tail, bh, disk - 8)
    new_tail = bytearray(tail)
    new_tail[bat:bat + len(table)] = table
    new_tail[7 * BS:8 * BS] = seal(tail[7 * BS:8 * BS], table)
    new_head, new_tail = bytes(new_head), bytes(new_tail)

    ok, _, _, new_entries = check('the new table', new_head, new_tail, disk)
    changed_blocks = [i for i in range(8) if head[i * BS:(i + 1) * BS] != new_head[i * BS:(i + 1) * BS]]
    changed_tail = [i for i in range(8) if tail[i * BS:(i + 1) * BS] != new_tail[i * BS:(i + 1) * BS]]
    changed = [i for i in range(len(entries)) if entries[i] != new_entries[i]]
    print(f'blocks that differ: head {changed_blocks} (lba {changed_blocks}), tail {changed_tail} '
          f'(lba {[disk - 8 + i for i in changed_tail]}); entries that differ: {changed}')
    if not ok or changed != sorted({u, slot}):
        sys.exit('userdata-carve.py: the new table is not what it should be; nothing made')
    open(f'{d}/gpt-head.new', 'wb').write(new_head)
    open(f'{d}/gpt-tail.new', 'wb').write(new_tail)
    print(f'\nmade {d}/gpt-head.new and {d}/gpt-tail.new\n')
    print('GPT write order for this plan (adb root shell):')
    # each copy: its table before its header, so that a write cut short leaves a header whose table
    # CRC is wrong (and the other copy is used) rather than a right header over a half-written table
    tl, tn = ph['entries_lba'], (ph['count'] * ph['entry_size'] + BS - 1) // BS
    print(f'  1. the table: the primary copy, its table (lba {tl}..{tl + tn - 1}) and then its header (lba 1); '
          f'then the backup')
    print(f'     dd if=gpt-head.new of=/dev/block/sda bs={BS} skip={tl} seek={tl} count={tn} conv=notrunc,fsync')
    print(f'     dd if=gpt-head.new of=/dev/block/sda bs={BS} skip=1 seek=1 count=1 conv=notrunc,fsync')
    print(f'     dd if=gpt-tail.new of=/dev/block/sda bs={BS} skip={changed_tail[0]} seek={disk - 8 + changed_tail[0]} '
          f'count={changed_tail[-1] - changed_tail[0] + 1} conv=notrunc,fsync')
    if wipe:
        print('  2. adb reboot bootloader; fastboot -w   (userdata and metadata made again: Android starts as new)')
    return 0


def restore_table(d, plan, name):
    if not name or '\0' in name or len(name.encode('utf-16le')) > 72:
        sys.exit('userdata-carve.py: invalid GPT partition name')
    original_head, original_tail, original_disk = read_pair(f'{plan}/gpt-head.bin', f'{plan}/gpt-tail.bin')
    head, tail, disk = read_pair(f'{plan}/gpt-head.new', f'{plan}/gpt-tail.new')
    ok, ph, bh, entries = check('the installed plan', head, tail, disk)
    if not ok or disk != original_disk:
        sys.exit('userdata-carve.py: the installed plan does not match the pre-install GPT disk size or checksums')

    used = [i for i, e in enumerate(entries) if e['type'].int != 0]
    ud = [i for i in used if entries[i]['name'] == 'userdata']
    dw = [i for i in used if entries[i]['name'] == name]
    if len(ud) != 1 or len(dw) != 1:
        sys.exit(f'userdata-carve.py: expected one userdata and one {name} partition')
    u, slot = ud[0], dw[0]
    if slot <= u or slot != max(used):
        sys.exit(f'userdata-carve.py: {name} is not the final partition entry after userdata')
    if entries[slot]['type'] != APFS_CONTAINER or entries[slot]['last'] != ph['last_usable']:
        sys.exit(f'userdata-carve.py: {name} is not the trailing APFS container reaching last_usable')
    if entries[u]['last'] >= entries[slot]['first'] or entries[slot]['first'] - entries[u]['last'] > 512:
        sys.exit(f'userdata-carve.py: userdata and {name} boundaries do not match a carved layout')

    praw, _, pat = entries_of(head, ph, 0)
    table = bytearray(praw)
    es = ph['entry_size']
    struct.pack_into('<Q', table, u * es + 40, ph['last_usable'])
    table[slot * es:(slot + 1) * es] = bytes(es)
    table = bytes(table)

    new_head = bytearray(head)
    new_head[pat:pat + len(table)] = table
    new_head[BS:2 * BS] = seal(head[BS:2 * BS], table)
    _, _, bat = entries_of(tail, bh, disk - 8)
    new_tail = bytearray(tail)
    new_tail[bat:bat + len(table)] = table
    new_tail[7 * BS:8 * BS] = seal(tail[7 * BS:8 * BS], table)
    new_head, new_tail = bytes(new_head), bytes(new_tail)

    ok, _, _, new_entries = check('the restored table', new_head, new_tail, disk)
    changed = [i for i in range(len(entries)) if entries[i] != new_entries[i]]
    if not ok or changed != [u, slot] or new_entries[slot]['type'].int != 0 or new_entries[u]['last'] != ph['last_usable']:
        sys.exit('userdata-carve.py: the restored table is not what it should be; nothing made')
    if (new_head, new_tail) != (original_head, original_tail):
        sys.exit('userdata-carve.py: reversing the installed plan does not reproduce the pre-install GPT')

    live_head, live_tail = read_snapshots(f'{d}/gpt-head.bin', f'{d}/gpt-tail.bin')
    copies = (
        ('primary', live_head, original_head, head, 0),
        ('backup', live_tail, original_tail, tail, disk - 8),
    )
    complete = {}
    for label, live, before, installed, base in copies:
        for at in range(0, len(live), BS):
            end = at + BS
            if live[at:end] not in (before[at:end], installed[at:end]):
                sys.exit(f'userdata-carve.py: unrecognized live GPT block at LBA {base + at // BS}')
        complete[label] = live in (before, installed)
    if not any(complete.values()):
        sys.exit('userdata-carve.py: no complete GPT copy matches the pre-install or installed plan')

    with open(f'{d}/gpt-head.restore', 'wb') as output:
        output.write(original_head)
    with open(f'{d}/gpt-tail.restore', 'wb') as output:
        output.write(original_tail)
    print(f'rollback plan: userdata LBA {entries[u]["first"]}..{ph["last_usable"]}, remove {name} (entry {slot})')
    order = [label for label, live, before, _, _ in copies if live != before]
    order.sort(key=complete.__getitem__)  # restore an incomplete copy while the other one remains usable
    if order:
        print(f'GPT restore order: {" then ".join(order)} (entries before header in each copy)')
    else:
        print('Live GPT already matches the pre-install backup.')
    print(f'made {d}/gpt-head.restore and {d}/gpt-tail.restore')
    return 0


if __name__ == '__main__':
    try:
        sys.exit(main())
    except (OSError, ValueError) as error:
        sys.exit(f'userdata-carve.py: {error}')
