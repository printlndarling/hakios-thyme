/*
 * Minimal userspace test harness for /dev/hakios-venus (SM8250 IRIS2 H.264/HEVC decoder).
 * Usage: venus_dec_test <stream> [width] [height] [h264|hevc]
 */
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include "hakios_venus.h"

static size_t
find_start_code(const uint8_t *buf, size_t len, size_t from)
{
	for (size_t i = from; i + 3 < len; i++) {
		if (buf[i] == 0 && buf[i + 1] == 0 &&
		    (buf[i + 2] == 1 || (i + 4 <= len && buf[i + 2] == 0 && buf[i + 3] == 1))) {
			return i;
		}
	}
	return len;
}

static uint32_t
nal_type_at(const uint8_t *buf, size_t len, size_t sc, int is_hevc)
{
	size_t off = (sc + 3 < len && buf[sc + 2] == 1) ? (sc + 3) : (sc + 4);
	if (off >= len) {
		return 0;
	}
	if (is_hevc) {
		return (buf[off] >> 1) & 0x3fu;
	}
	return buf[off] & 0x1fu;
}

int
main(int argc, char **argv)
{
	if (argc < 2) {
		fprintf(stderr, "Usage: %s <stream> [width] [height] [h264|hevc]\n", argv[0]);
		return 2;
	}
	uint32_t width = (argc >= 3) ? (uint32_t)atoi(argv[2]) : 320u;
	uint32_t height = (argc >= 4) ? (uint32_t)atoi(argv[3]) : 240u;
	int is_hevc = (argc >= 5 && strcmp(argv[4], "hevc") == 0);

	int sfd = open(argv[1], O_RDONLY);
	if (sfd < 0) {
		perror("open stream");
		return 1;
	}
	off_t fsz = lseek(sfd, 0, SEEK_END);
	lseek(sfd, 0, SEEK_SET);
	if (fsz <= 0 || fsz > 16 * 1024 * 1024) {
		fprintf(stderr, "invalid stream size: %lld\n", (long long)fsz);
		close(sfd);
		return 1;
	}
	uint8_t *stream = malloc((size_t)fsz);
	if (!stream || read(sfd, stream, (size_t)fsz) != fsz) {
		perror("read stream");
		free(stream);
		close(sfd);
		return 1;
	}
	close(sfd);
	size_t slen = (size_t)fsz;

	int fd = open("/dev/hakios-venus", O_RDWR);
	if (fd < 0) {
		perror("open /dev/hakios-venus");
		free(stream);
		return 1;
	}

	struct venus_info info;
	memset(&info, 0, sizeof(info));
	if (ioctl(fd, VENUS_IOC_INFO, &info) != 0) {
		perror("VENUS_IOC_INFO");
		close(fd);
		free(stream);
		return 1;
	}
	printf("info: abi=%u hw=%#x ready=%u codecs=%#x sessions=%u decoded=%u fsr=%#x\n",
	    info.abi_version, info.hw_ver, info.ready, info.codecs,
	    info.sessions_opened, info.frames_decoded, info.smmu_fsr);

	struct venus_open_req oreq;
	memset(&oreq, 0, sizeof(oreq));
	oreq.codec = is_hevc ? VENUS_CODEC_HEVC : VENUS_CODEC_H264;
	oreq.width = width;
	oreq.height = height;
	if (ioctl(fd, VENUS_IOC_OPEN, &oreq) != 0) {
		perror("VENUS_IOC_OPEN");
		close(fd);
		free(stream);
		return 1;
	}
	printf("open OK: %ux%u stride=%u scan=%u out_size=%u dpb_size=%u\n",
	    oreq.width, oreq.height, oreq.out_stride, oreq.out_scanlines,
	    oreq.out_size, oreq.dpb_size);

	uint32_t out_cap = oreq.out_size ? oreq.out_size : (width * height * 2u);
	uint8_t *out_buf = malloc(out_cap);
	if (!out_buf) {
		perror("malloc out_buf");
		ioctl(fd, VENUS_IOC_CLOSE);
		close(fd);
		free(stream);
		return 1;
	}

	/* Group SPS/PPS/SEI with the following VCL NAL unit into access units. */
	size_t pos = find_start_code(stream, slen, 0);
	size_t au_start = pos;
	int au_has_vcl = 0;
	int decoded = 0;
	uint64_t pts = 0;

	while (pos < slen) {
		size_t next = find_start_code(stream, slen, pos + 4);
		uint32_t nt = nal_type_at(stream, slen, pos, is_hevc);
		int is_vcl = is_hevc ? (nt <= 31u) : (nt >= 1u && nt <= 5u);
		if (is_vcl) {
			au_has_vcl = 1;
		}
		int end_au = 0;
		if (au_has_vcl) {
			if (next >= slen) {
				end_au = 1;
			} else {
				uint32_t nnt = nal_type_at(stream, slen, next, is_hevc);
				int is_boundary = is_hevc
				    ? (nnt == 32u || nnt == 33u || nnt == 34u || nnt == 35u || nnt <= 31u)
				    : (nnt == 7u || nnt == 8u || nnt == 9u || (nnt >= 1u && nnt <= 5u));
				if (is_boundary) {
					end_au = 1;
				}
			}
		}
		if (end_au) {
			struct venus_decode_req dreq;
			memset(&dreq, 0, sizeof(dreq));
			dreq.in_ptr = (uint64_t)(uintptr_t)(stream + au_start);
			dreq.in_len = (uint32_t)(next - au_start);
			uint64_t pts_in = pts;
			dreq.pts_us = pts_in;
			pts += 40000ULL;
			dreq.out_ptr = (uint64_t)(uintptr_t)out_buf;
			dreq.out_cap = out_cap;
			int rc = ioctl(fd, VENUS_IOC_DECODE, &dreq);
			if (rc != 0) {
				fprintf(stderr, "DECODE rc=%d errno=%d\n", rc, errno);
				break;
			}
			if (dreq.out_flags & VENUS_OUT_DECODED) {
				decoded++;
				uint64_t y_sum = 0, uv_sum = 0, csum = 0;
				uint32_t y_bytes = dreq.out_width * dreq.out_height;
				if (y_bytes > dreq.out_len) y_bytes = dreq.out_len;
				for (uint32_t i = 0; i < y_bytes; i++) {
					y_sum += out_buf[i];
					csum = (csum * 131u) + out_buf[i];
				}
				for (uint32_t i = y_bytes; i < dreq.out_len; i++) {
					uv_sum += out_buf[i];
				}
				printf("decoded #%d: in=%llu out=%llu %ux%u len=%u y_avg=%.1f uv_avg=%.1f flags=%#x\n",
				    decoded, (unsigned long long)pts_in, (unsigned long long)dreq.pts_us,
				    dreq.out_width, dreq.out_height, dreq.out_len,
				    y_bytes ? (double)y_sum / y_bytes : 0.0,
				    (dreq.out_len > y_bytes) ? (double)uv_sum / (dreq.out_len - y_bytes) : 0.0,
				    dreq.out_flags);
				for (int p = 0; p < 4; p++) {
					struct venus_decode_req preq;
					memset(&preq, 0, sizeof(preq));
					preq.flags = VENUS_DEC_FLAG_POLL;
					preq.out_ptr = (uint64_t)(uintptr_t)out_buf;
					preq.out_cap = out_cap;
					if (ioctl(fd, VENUS_IOC_DECODE, &preq) != 0 || !(preq.out_flags & VENUS_OUT_DECODED)) {
						break;
					}
					decoded++;
					printf("polled  #%d: in=%llu out=%llu %ux%u len=%u flags=%#x\n",
					    decoded, (unsigned long long)pts_in, (unsigned long long)preq.pts_us,
					    preq.out_width, preq.out_height, preq.out_len, preq.out_flags);
				}
			} else {
				printf("fed AU in=%llu len=%u flags=%#x\n", (unsigned long long)pts_in, dreq.in_len, dreq.out_flags);
			}
			au_start = next;
			au_has_vcl = 0;
		}
		pos = next;
	}

	/* Drain remaining frames. */
	for (int d = 0; d < 10; d++) {
		struct venus_decode_req dreq;
		memset(&dreq, 0, sizeof(dreq));
		dreq.flags = VENUS_DEC_FLAG_DRAIN;
		dreq.out_ptr = (uint64_t)(uintptr_t)out_buf;
		dreq.out_cap = out_cap;
		if (ioctl(fd, VENUS_IOC_DECODE, &dreq) != 0) {
			break;
		}
		if (dreq.out_flags & VENUS_OUT_DECODED) {
			decoded++;
			uint64_t y_sum = 0, uv_sum = 0, csum = 0;
			uint32_t y_bytes = dreq.out_width * dreq.out_height;
			if (y_bytes > dreq.out_len) y_bytes = dreq.out_len;
			for (uint32_t i = 0; i < y_bytes; i++) {
				y_sum += out_buf[i];
				csum = (csum * 131u) + out_buf[i];
			}
			for (uint32_t i = y_bytes; i < dreq.out_len; i++) {
				uv_sum += out_buf[i];
			}
			printf("drained #%d: out=%llu %ux%u len=%u flags=%#x\n",
			    decoded, (unsigned long long)dreq.pts_us,
			    dreq.out_width, dreq.out_height, dreq.out_len, dreq.out_flags);
			(void)y_sum; (void)uv_sum; (void)csum;
		}
		if (dreq.out_flags & VENUS_OUT_EOS) {
			printf("EOS reached\n");
			break;
		}
		if (!(dreq.out_flags & VENUS_OUT_DECODED)) {
			break;
		}
	}

	ioctl(fd, VENUS_IOC_CLOSE);
	memset(&info, 0, sizeof(info));
	if (ioctl(fd, VENUS_IOC_INFO, &info) == 0) {
		printf("post-close: sessions=%u decoded=%u fsr=%#x\n",
		    info.sessions_opened, info.frames_decoded, info.smmu_fsr);
	}
	close(fd);
	free(out_buf);
	free(stream);
	return decoded > 0 ? 0 : 1;
}
