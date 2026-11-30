/* Exercise the native write guard without a controller. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>

#include "hakios.ufshc_data.h"

#define BS UFS_GPT_BLOCK_SIZE
#define WINDOW UFS_GPT_WINDOW_SIZE
#define DISK_BLOCKS 30000000u
#define DARWIN_FIRST 24500000u
#define DARWIN_LAST (DISK_BLOCKS - 6)
#define DARWIN_BLOCKS (DARWIN_LAST - DARWIN_FIRST + 1)
#define DATA_OFFSET 2042368u
#define ENTRY_SIZE 128u
#define ENTRY_COUNT 64u

static uint8_t head[WINDOW], tail[WINDOW];
static uint8_t *const primary = head + BS, *const backup = tail + 7 * BS;
static uint8_t *const entries = head + 2 * BS, *const backup_entries = tail + 5 * BS;

static uint32_t
test_crc32(uint32_t initial, const void *bytes, size_t length)
{
	const uint8_t *data = bytes;
	uint32_t crc = ~initial;

	while (length-- > 0) {
		crc ^= *data++;
		for (unsigned i = 0; i < 8; i++) {
			crc = (crc >> 1) ^ ((crc & 1) ? UINT32_C(0xedb88320) : 0);
		}
	}
	return ~crc;
}

static void
store_le(uint8_t *at, uint64_t value, unsigned bytes)
{
	for (unsigned i = 0; i < bytes; i++) {
		at[i] = (uint8_t)(value >> (i * 8));
	}
}

static void
seal(uint8_t *header, const uint8_t *table)
{
	store_le(header + 88, test_crc32(0, table, ENTRY_SIZE * ENTRY_COUNT), 4);
	store_le(header + 16, 0, 4);
	store_le(header + 16, test_crc32(0, header, 92), 4);
}

static void
seed_header(uint8_t *header, uint64_t here, uint64_t other, uint64_t table)
{
	memcpy(header, "EFI PART", 8);
	store_le(header + 8, 0x10000, 4);
	store_le(header + 12, 92, 4);
	store_le(header + 24, here, 8);
	store_le(header + 32, other, 8);
	store_le(header + 40, 4, 8);
	store_le(header + 48, DARWIN_LAST, 8);
	header[56] = 1;
	store_le(header + 72, table, 8);
	store_le(header + 80, ENTRY_COUNT, 4);
	store_le(header + 84, ENTRY_SIZE, 4);
}

static void
seal_both(void)
{
	memcpy(backup_entries, entries, ENTRY_SIZE * ENTRY_COUNT);
	seal(primary, entries);
	seal(backup, backup_entries);
}

static void
seed(void)
{
	static const uint8_t apfs[] = { 0xef, 0x57, 0x34, 0x7c, 0, 0, 0xaa, 0x11,
	    0xaa, 0x11, 0, 0x30, 0x65, 0x43, 0xec, 0xac };
	uint8_t *darwin = entries + ENTRY_SIZE;

	memset(head, 0, sizeof(head));
	memset(tail, 0, sizeof(tail));
	seed_header(primary, 1, DISK_BLOCKS - 1, 2);
	seed_header(backup, DISK_BLOCKS - 1, 1, DISK_BLOCKS - 3);

	entries[0] = 1;
	entries[16] = 1;
	store_le(entries + 32, 4, 8);
	store_le(entries + 40, DARWIN_FIRST - 1, 8);
	memcpy(darwin, apfs, sizeof(apfs));
	darwin[16] = 2;
	store_le(darwin + 32, DARWIN_FIRST, 8);
	store_le(darwin + 40, DARWIN_LAST, 8);
	for (unsigned i = 0; i < 6; i++) {
		darwin[56 + i * 2] = (uint8_t)"darwin"[i];
	}
	seal_both();
}

static void
check(uint64_t disk, uint64_t first, uint64_t count, const char *refusal)
{
	struct ufs_gpt_range range = { UINT32_MAX, UINT32_MAX };
	const char *reason = ufs_gpt_write_range(head, tail, disk, first, count, DATA_OFFSET, &range, test_crc32);

	if (refusal == NULL) {
		if (reason != NULL) {
			fprintf(stderr, "unexpected refusal: %s\n", reason);
			abort();
		}
		assert(range.first == first + DATA_OFFSET && range.blocks == count - DATA_OFFSET);
		printf("verified native LUN 0 data LBA %u, %u blocks\n", range.first, range.blocks);
	} else {
		if (reason == NULL || strstr(reason, refusal) == NULL) {
			fprintf(stderr, "expected refusal containing '%s', got '%s'\n", refusal, reason ? reason : "accepted");
			abort();
		}
		assert(range.first == 0 && range.blocks == 0);
	}
}

static void
read_window(const char *name, uint8_t *window)
{
	FILE *file = fopen(name, "rb");
	assert(file != NULL && fread(window, 1, WINDOW, file) == WINDOW && fgetc(file) == EOF);
	assert(fclose(file) == 0);
}

static void
check_native_commands(void)
{
	const struct ufs_gpt_range data = { 0x01a2b3c4, 0x0102 }, unverified = { 0 };
	const uint8_t write[] = {
		0x01, 0x20, 0, 6, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x10, 0x20, 0,
		0x2a, 0, 0x01, 0xa2, 0xb3, 0xc4, 0, 0x01, 0x02, 0, 0, 0, 0, 0, 0, 0,
	};
	const uint32_t bytes = data.blocks * BS;
	struct hc_cmd command;
	uint8_t response[32] = { 0 };

	ufshc_make_data_cmd(&command, 6, data.first, data.blocks);
	assert(memcmp(command.upiu, write, sizeof(write)) == 0);
	assert(command.dw0 == 0x12000000);
	assert(ufshc_data_cmd_ok(&data, command.upiu, command.dw0, 6, bytes));
	assert(!ufshc_data_cmd_ok(&unverified, command.upiu, command.dw0, 6, bytes));
	assert(!ufshc_data_cmd_ok(&data, command.upiu, command.dw0, 7, bytes));
	assert(!ufshc_data_cmd_ok(&data, command.upiu, 0x14000000, 6, bytes));
	assert(!ufshc_data_cmd_ok(&data, command.upiu, command.dw0, 6, bytes - 1));
	for (unsigned i = 0; i < sizeof(write); i++) {
		command.upiu[i] ^= 1;
		assert(!ufshc_data_cmd_ok(&data, command.upiu, command.dw0, 6, bytes));
		command.upiu[i] ^= 1;
	}

	ufshc_make_data_cmd(&command, 6, data.first - 1, 1);
	assert(!ufshc_data_cmd_ok(&data, command.upiu, command.dw0, 6, BS));
	ufshc_make_data_cmd(&command, 6, data.first + data.blocks - 1, 2);
	assert(!ufshc_data_cmd_ok(&data, command.upiu, command.dw0, 6, 2 * BS));
	ufshc_make_data_cmd(&command, 6, data.first + data.blocks - 1, 1);
	assert(ufshc_data_cmd_ok(&data, command.upiu, command.dw0, 6, BS));
	assert(!ufshc_data_contains(&data, UINT64_MAX, 1));
	assert(!ufshc_data_contains(&data, data.first, UINT64_MAX));
	assert(!ufshc_data_contains(&data, data.first, 0));

	ufshc_make_data_cmd(&command, 6, 0, 0);
	assert(command.upiu[0] == 0x01 && command.upiu[16] == 0x35 && command.dw0 == 0x10000000);
	assert(ufshc_data_cmd_ok(&data, command.upiu, command.dw0, 6, 0));
	assert(!ufshc_data_cmd_ok(&unverified, command.upiu, command.dw0, 6, 0));
	assert(!ufshc_data_cmd_ok(&data, command.upiu, command.dw0, 6, BS));
	command.upiu[17] = 0x02;         /* IMMED would acknowledge before the cache is synchronized */
	assert(!ufshc_data_cmd_ok(&data, command.upiu, command.dw0, 6, 0));
	ufshc_make_data_cmd(&command, 0, 0, 0);
	assert(!ufshc_data_cmd_ok(&data, command.upiu, command.dw0, 0, 0));

	assert(ufshc_no_residual(response));
	response[1] = 0x20;
	assert(!ufshc_no_residual(response));
	response[1] = 0x40;
	assert(!ufshc_no_residual(response));
	response[1] = 0;
	response[15] = 1;
	assert(!ufshc_no_residual(response));
	puts("native UFS write and cache synchronization command checks passed");
}

int
main(int argc, char **argv)
{
	if (argc == 6) {
		read_window(argv[1], head);
		read_window(argv[2], tail);
		check(strtoull(argv[3], NULL, 10), strtoull(argv[4], NULL, 10), strtoull(argv[5], NULL, 10), NULL);
		return 0;
	}
	assert(argc == 1);
	assert(test_crc32(0, "123456789", 9) == UINT32_C(0xcbf43926));

	seed();
	check(DISK_BLOCKS, DARWIN_FIRST, DARWIN_BLOCKS, NULL);
	check(DISK_BLOCKS, DARWIN_FIRST + 1, DARWIN_BLOCKS - 1, "does not uniquely match");
	check(DISK_BLOCKS, DARWIN_FIRST, DARWIN_BLOCKS - 1, "last usable LBA");
	check(UINT64_MAX, DARWIN_FIRST, DARWIN_BLOCKS, "outside the native LBA range");
	check(DISK_BLOCKS, UINT64_MAX, DARWIN_BLOCKS, "outside the native LBA range");
	check(DISK_BLOCKS, DARWIN_FIRST, UINT64_MAX, "outside the native LBA range");

	primary[16] ^= 1;
	check(DISK_BLOCKS, DARWIN_FIRST, DARWIN_BLOCKS, "header or table is invalid");
	seed();
	backup_entries[1] ^= 1;
	check(DISK_BLOCKS, DARWIN_FIRST, DARWIN_BLOCKS, "header or table is invalid");
	seal(backup, backup_entries);
	check(DISK_BLOCKS, DARWIN_FIRST, DARWIN_BLOCKS, "GPTs disagree");

	seed();
	store_le(backup + 72, DISK_BLOCKS - 9, 8);
	seal(backup, backup_entries);
	check(DISK_BLOCKS, DARWIN_FIRST, DARWIN_BLOCKS, "header or table is invalid");
	seed();
	store_le(entries + 40, DARWIN_FIRST, 8);
	seal_both();
	check(DISK_BLOCKS, DARWIN_FIRST, DARWIN_BLOCKS, "overlaps darwin");
	seed();
	entries[16] = 2;
	seal_both();
	check(DISK_BLOCKS, DARWIN_FIRST, DARWIN_BLOCKS, "uses the darwin GUID");
	seed();
	memcpy(entries + 56, entries + ENTRY_SIZE + 56, 14);
	seal_both();
	check(DISK_BLOCKS, DARWIN_FIRST, DARWIN_BLOCKS, "does not uniquely match");
	seed();
	entries[ENTRY_SIZE] ^= 1;
	seal_both();
	check(DISK_BLOCKS, DARWIN_FIRST, DARWIN_BLOCKS, "does not uniquely match");

	puts("native UFS GPT guard checks passed");
	check_native_commands();
	return 0;
}
