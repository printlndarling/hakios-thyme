/* Native commands that can change the data volume. */
#ifndef _HAKIOS_UFSHC_DATA_H_
#define _HAKIOS_UFSHC_DATA_H_

#include "hakios.ufs_gpt.h"

#define UFSHC_UTRD_STORAGE    (1u << 28)
#define UFSHC_UTRD_WRITE      (1u << 25)
#define UFSHC_WRITE_10       0x2au
#define UFSHC_SYNC_CACHE_10  0x35u

struct hc_cmd {
	uint8_t upiu[32];
	uint32_t dw0;
};

static inline uint32_t
ufshc_be32(const volatile uint8_t *p)
{
	return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

static inline void
ufshc_store_be32(uint8_t *p, uint32_t value)
{
	p[0] = (uint8_t)(value >> 24);
	p[1] = (uint8_t)(value >> 16);
	p[2] = (uint8_t)(value >> 8);
	p[3] = (uint8_t)value;
}

static inline bool
ufshc_data_contains(const struct ufs_gpt_range *range, uint64_t first, uint64_t blocks)
{
	const uint64_t end = (uint64_t)range->first + range->blocks;

	return range->first != 0 && end <= UINT32_MAX && first >= range->first && first < end &&
	       blocks != 0 && blocks <= end - first;
}

/* A count of zero builds the non-immediate, no-data cache barrier for LUN 0. */
static inline void
ufshc_make_data_cmd(struct hc_cmd *cmd, uint8_t tag, uint32_t lba, uint16_t blocks)
{
	*cmd = (struct hc_cmd){ 0 };
	cmd->upiu[0] = 0x01;
	cmd->upiu[3] = tag;
	cmd->dw0 = UFSHC_UTRD_STORAGE;
	if (blocks == 0) {
		cmd->upiu[16] = UFSHC_SYNC_CACHE_10;
		return;
	}
	cmd->upiu[1] = 0x20;
	cmd->upiu[16] = UFSHC_WRITE_10;
	ufshc_store_be32(cmd->upiu + 12, (uint32_t)blocks * UFS_GPT_BLOCK_SIZE);
	ufshc_store_be32(cmd->upiu + 18, lba);
	cmd->upiu[23] = (uint8_t)(blocks >> 8);
	cmd->upiu[24] = (uint8_t)blocks;
	cmd->dw0 |= UFSHC_UTRD_WRITE;
}

/* Require an exact command encoding before and after it is placed in the slot. */
static inline bool
ufshc_data_cmd_ok(const struct ufs_gpt_range *range, const uint8_t *upiu, uint32_t dw0, uint8_t tag, uint32_t bytes)
{
	struct hc_cmd want;
	uint16_t blocks = 0;
	uint32_t first = ufshc_be32(upiu + 18);

	if (tag == 0 || !ufshc_data_contains(range, range->first, range->blocks)) {
		return false;
	}
	if (upiu[16] == UFSHC_WRITE_10) {
		blocks = (uint16_t)((upiu[23] << 8) | upiu[24]);
		if (!ufshc_data_contains(range, first, blocks)) {
			return false;
		}
	}
	ufshc_make_data_cmd(&want, tag, first, blocks);
	return dw0 == want.dw0 && bytes == (uint32_t)blocks * UFS_GPT_BLOCK_SIZE &&
	       memcmp(upiu, want.upiu, sizeof(want.upiu)) == 0;
}

static inline bool
ufshc_no_residual(const volatile uint8_t *response)
{
	/* RESPONSE UPIU flags U/O and residual transfer count. */
	return (response[1] & 0x60) == 0 && ufshc_be32(response + 12) == 0;
}

#endif
