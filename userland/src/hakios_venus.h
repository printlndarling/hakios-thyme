/*
 * Shared userspace/kernel ioctl ABI for SM8250 Venus VPU (/dev/hakios-venus).
 */
#ifndef HAKIOS_VENUS_H
#define HAKIOS_VENUS_H

#include <stdint.h>
#include <sys/ioccom.h>

#define VENUS_ABI_VERSION       1u

#define VENUS_CODEC_H264        1u
#define VENUS_CODEC_HEVC        2u

#define VENUS_DEC_FLAG_DRAIN    0x01u
#define VENUS_DEC_FLAG_POLL     0x02u

#define VENUS_OUT_DECODED       0x01u
#define VENUS_OUT_NEED_MORE     0x02u
#define VENUS_OUT_EOS           0x04u
#define VENUS_OUT_SEQ_CHANGED   0x08u

struct venus_info {
	uint32_t abi_version;
	uint32_t hw_ver;
	uint32_t ready;
	uint32_t codecs;
	uint32_t sessions_opened;
	uint32_t frames_decoded;
	uint32_t smmu_fsr;
	uint32_t reserved;
};

struct venus_open_req {
	uint32_t codec;
	uint32_t width;
	uint32_t height;
	uint32_t out_stride;
	uint32_t out_scanlines;
	uint32_t out_size;
	uint32_t dpb_size;
	uint32_t status;
};

struct venus_decode_req {
	uint64_t in_ptr;
	uint32_t in_len;
	uint32_t flags;
	uint64_t pts_us;
	uint64_t out_ptr;
	uint32_t out_cap;
	uint32_t out_len;
	uint32_t out_width;
	uint32_t out_height;
	uint32_t out_flags;
	uint32_t reserved;
};

#define VENUS_IOC_INFO      _IOR('V', 1, struct venus_info)
#define VENUS_IOC_OPEN      _IOWR('V', 2, struct venus_open_req)
#define VENUS_IOC_DECODE    _IOWR('V', 3, struct venus_decode_req)
#define VENUS_IOC_CLOSE     _IO('V', 4)

#endif /* HAKIOS_VENUS_H */
