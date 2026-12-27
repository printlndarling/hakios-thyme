/* Prove the native LUN 0 write target against both on-media GPT copies. */
#ifndef _HAKIOS_UFS_GPT_H_
#define _HAKIOS_UFS_GPT_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#ifdef KERNEL
#include <libkern/libkern.h>
#else
#include <string.h>
#endif

#define UFS_GPT_BLOCK_SIZE    4096u
#define UFS_GPT_WINDOW_BLOCKS 8u
#define UFS_GPT_WINDOW_SIZE   (UFS_GPT_WINDOW_BLOCKS * UFS_GPT_BLOCK_SIZE)

struct ufs_gpt_range {
	uint32_t first, blocks;
};

struct ufs_gpt_copy {
	const uint8_t *header, *entries;
	uint64_t first_usable, last_usable;
	uint32_t count, entry_size, table_bytes;
};

static inline uint32_t
ufs_gpt_le32(const uint8_t *p)
{
	return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static inline uint64_t
ufs_gpt_le64(const uint8_t *p)
{
	return (uint64_t)ufs_gpt_le32(p) | (uint64_t)ufs_gpt_le32(p + 4) << 32;
}

static inline bool
ufs_gpt_copy_ok(const uint8_t *window, uint64_t disk_blocks, bool primary, struct ufs_gpt_copy *copy,
    uint32_t (*crc)(uint32_t, const void *, size_t))
{
	const uint8_t *h = window + (primary ? UFS_GPT_BLOCK_SIZE : UFS_GPT_WINDOW_SIZE - UFS_GPT_BLOCK_SIZE);
	const uint8_t zero[4] = { 0 };
	uint64_t here = primary ? 1 : disk_blocks - 1, other = primary ? disk_blocks - 1 : 1;
	uint64_t base = primary ? 0 : disk_blocks - UFS_GPT_WINDOW_BLOCKS;
	uint32_t header_size = ufs_gpt_le32(h + 12), sum;

	if (memcmp(h, "EFI PART", 8) != 0 || ufs_gpt_le32(h + 8) != 0x10000 || header_size < 92 ||
	    header_size > UFS_GPT_BLOCK_SIZE || ufs_gpt_le32(h + 20) != 0 ||
	    ufs_gpt_le64(h + 24) != here || ufs_gpt_le64(h + 32) != other) {
		return false;
	}
	sum = crc(crc(crc(0, h, 16), zero, sizeof(zero)), h + 20, header_size - 20);
	if (sum != ufs_gpt_le32(h + 16)) {
		return false;
	}

	copy->header = h;
	copy->first_usable = ufs_gpt_le64(h + 40);
	copy->last_usable = ufs_gpt_le64(h + 48);
	uint64_t table_lba = ufs_gpt_le64(h + 72);
	copy->count = ufs_gpt_le32(h + 80);
	copy->entry_size = ufs_gpt_le32(h + 84);
	if (copy->first_usable > copy->last_usable || copy->last_usable >= disk_blocks - 1 || copy->count == 0 ||
	    copy->entry_size < 128 || copy->entry_size % 128 != 0 ||
	    copy->count > UFS_GPT_WINDOW_SIZE / copy->entry_size || table_lba < base ||
	    table_lba - base >= UFS_GPT_WINDOW_BLOCKS) {
		return false;
	}
	copy->table_bytes = copy->count * copy->entry_size;
	uint64_t offset = (table_lba - base) * UFS_GPT_BLOCK_SIZE;
	uint64_t table_end = table_lba + (copy->table_bytes + UFS_GPT_BLOCK_SIZE - 1) / UFS_GPT_BLOCK_SIZE;

	if (copy->table_bytes > UFS_GPT_WINDOW_SIZE - offset ||
	    (primary && (table_lba < 2 || table_end > copy->first_usable)) ||
	    (!primary && (table_lba <= copy->last_usable || table_end > here))) {
		return false;
	}
	copy->entries = window + offset;
	return crc(0, copy->entries, copy->table_bytes) == ufs_gpt_le32(h + 88);
}

static inline const char *
ufs_gpt_write_range(const uint8_t *head, const uint8_t *tail, uint64_t disk_blocks, uint64_t darwin_first,
    uint64_t darwin_blocks, uint64_t data_offset, struct ufs_gpt_range *range,
    uint32_t (*crc)(uint32_t, const void *, size_t))
{
	/* GPT stores GUIDs with their first three fields little-endian. */
	static const uint8_t apfs[16] = { 0xef, 0x57, 0x34, 0x7c, 0, 0, 0xaa, 0x11,
	    0xaa, 0x11, 0, 0x30, 0x65, 0x43, 0xec, 0xac };
	static const uint8_t name[] = { 'd', 0, 'a', 0, 'r', 0, 'w', 0, 'i', 0, 'n', 0, 0, 0 };
	static const uint8_t zero_guid[16] = { 0 };
	struct ufs_gpt_copy p, b;
	const uint8_t *target = NULL;

	*range = (struct ufs_gpt_range){ 0 };
	if (disk_blocks <= 2 * UFS_GPT_WINDOW_BLOCKS || disk_blocks > UINT32_MAX || darwin_first >= disk_blocks ||
	    darwin_blocks > disk_blocks - darwin_first || data_offset == 0 || data_offset >= darwin_blocks) {
		return "the offered partition is outside the native LBA range";
	}
	if (!ufs_gpt_copy_ok(head, disk_blocks, true, &p, crc) || !ufs_gpt_copy_ok(tail, disk_blocks, false, &b, crc)) {
		return "a GPT header or table is invalid";
	}
	if (p.first_usable != b.first_usable || p.last_usable != b.last_usable || p.count != b.count ||
	    p.entry_size != b.entry_size || memcmp(p.header + 56, zero_guid, 16) == 0 ||
	    memcmp(p.header + 56, b.header + 56, 16) != 0 || memcmp(p.entries, b.entries, p.table_bytes) != 0) {
		return "the primary and backup GPTs disagree";
	}
	uint64_t darwin_last = darwin_first + darwin_blocks - 1;
	if (darwin_first < p.first_usable || darwin_last != p.last_usable) {
		return "the offered partition does not end at the last usable LBA";
	}

	for (uint32_t i = 0; i < p.count; i++) {
		const uint8_t *entry = p.entries + i * p.entry_size;

		if (memcmp(entry, zero_guid, 16) == 0) {
			continue;
		}
		uint64_t first = ufs_gpt_le64(entry + 32), last = ufs_gpt_le64(entry + 40);
		if (first < p.first_usable || last < first || last > p.last_usable) {
			return "an occupied GPT entry is outside the usable LBAs";
		}
		if (memcmp(entry + 56, name, sizeof(name)) == 0) {
			if (target != NULL || memcmp(entry, apfs, 16) != 0 || memcmp(entry + 16, zero_guid, 16) == 0 ||
			    first != darwin_first || last != darwin_last) {
				return "the GPT darwin entry does not uniquely match the loader offer";
			}
			target = entry;
		} else if (last >= darwin_first) {
			return "another GPT entry overlaps darwin";
		}
	}
	if (target == NULL) {
		return "the loader's darwin is absent from the GPT";
	}
	for (uint32_t i = 0; i < p.count; i++) {
		const uint8_t *entry = p.entries + i * p.entry_size;

		if (entry != target && memcmp(entry, zero_guid, 16) != 0 && memcmp(entry + 16, target + 16, 16) == 0) {
			return "another GPT entry uses the darwin GUID";
		}
	}

	range->first = (uint32_t)(darwin_first + data_offset);
	range->blocks = (uint32_t)(darwin_blocks - data_offset);
	return NULL;
}

#endif
