/*
 * Standalone VideoToolbox test harness verifying libhakios.vtfix.dylib -> /dev/hakios-venus.
 * Usage: vt_venus_test <stream.h264>
 */
#include <CoreFoundation/CoreFoundation.h>
#include <CoreMedia/CoreMedia.h>
#include <CoreVideo/CoreVideo.h>
#include <VideoToolbox/VideoToolbox.h>

#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int g_frames = 0;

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

static size_t
sc_len(const uint8_t *buf, size_t len, size_t sc)
{
	return (sc + 3 < len && buf[sc + 2] == 1) ? 3u : 4u;
}

static void
on_frame(void *refcon, void *src_refcon, OSStatus status, VTDecodeInfoFlags flags,
    CVImageBufferRef imageBuffer, CMTime pts, CMTime dur)
{
	(void)refcon; (void)flags; (void)dur;
	if (status != noErr || imageBuffer == NULL) {
		fprintf(stderr, "callback err=%d buf=%p\n", (int)status, (void *)imageBuffer);
		return;
	}
	g_frames++;
	size_t w = CVPixelBufferGetWidth(imageBuffer);
	size_t h = CVPixelBufferGetHeight(imageBuffer);
	OSType fmt = CVPixelBufferGetPixelFormatType(imageBuffer);
	double pts_s = CMTIME_IS_VALID(pts) ? CMTimeGetSeconds(pts) : -1.0;
	double y_avg = 0.0, uv_avg = 0.0;
	if (CVPixelBufferLockBaseAddress(imageBuffer, kCVPixelBufferLock_ReadOnly) == kCVReturnSuccess) {
		const uint8_t *y = CVPixelBufferGetBaseAddressOfPlane(imageBuffer, 0);
		size_t y_str = CVPixelBufferGetBytesPerRowOfPlane(imageBuffer, 0);
		const uint8_t *uv = CVPixelBufferGetBaseAddressOfPlane(imageBuffer, 1);
		size_t uv_str = CVPixelBufferGetBytesPerRowOfPlane(imageBuffer, 1);
		uint64_t ys = 0, uvs = 0;
		for (size_t r = 0; r < h; r++) {
			for (size_t c = 0; c < w; c++) ys += y[r * y_str + c];
		}
		for (size_t r = 0; r < h / 2; r++) {
			for (size_t c = 0; c < w; c++) uvs += uv[r * uv_str + c];
		}
		y_avg = (double)ys / (double)(w * h);
		uv_avg = (double)uvs / (double)(w * (h / 2));
		CVPixelBufferUnlockBaseAddress(imageBuffer, kCVPixelBufferLock_ReadOnly);
	}
	printf("vt frame #%d: %zux%zu fmt=%.4s pts=%.3f ref=%p y_avg=%.1f uv_avg=%.1f\n",
	    g_frames, w, h, (const char *)&fmt, pts_s, src_refcon, y_avg, uv_avg);
}

int
main(int argc, char **argv)
{
	if (argc < 2) {
		fprintf(stderr, "Usage: %s <stream.h264>\n", argv[0]);
		return 2;
	}
	int fd = open(argv[1], O_RDONLY);
	if (fd < 0) {
		perror("open");
		return 1;
	}
	off_t fsz = lseek(fd, 0, SEEK_END);
	lseek(fd, 0, SEEK_SET);
	uint8_t *buf = malloc((size_t)fsz);
	if (!buf || read(fd, buf, (size_t)fsz) != fsz) {
		perror("read");
		free(buf);
		close(fd);
		return 1;
	}
	close(fd);
	size_t len = (size_t)fsz;

	const uint8_t *sps = NULL, *pps = NULL;
	size_t sps_len = 0, pps_len = 0;
	for (size_t pos = find_start_code(buf, len, 0); pos < len; ) {
		size_t sl = sc_len(buf, len, pos);
		size_t next = find_start_code(buf, len, pos + sl);
		uint8_t nt = buf[pos + sl] & 0x1fu;
		if (nt == 7u && !sps) { sps = buf + pos + sl; sps_len = next - (pos + sl); }
		if (nt == 8u && !pps) { pps = buf + pos + sl; pps_len = next - (pos + sl); }
		pos = next;
	}
	if (!sps || !pps) {
		fprintf(stderr, "missing SPS/PPS\n");
		free(buf);
		return 1;
	}

	const uint8_t *ps_ptrs[2] = { sps, pps };
	size_t ps_sizes[2] = { sps_len, pps_len };
	CMVideoFormatDescriptionRef fmt_desc = NULL;
	OSStatus st = CMVideoFormatDescriptionCreateFromH264ParameterSets(
	    kCFAllocatorDefault, 2, ps_ptrs, ps_sizes, 4, &fmt_desc);
	if (st != noErr || !fmt_desc) {
		fprintf(stderr, "CMVideoFormatDescriptionCreate failed: %d\n", (int)st);
		free(buf);
		return 1;
	}

	printf("VTIsHardwareDecodeSupported(H264)=%d\n",
	    (int)VTIsHardwareDecodeSupported(kCMVideoCodecType_H264));

	uint32_t pf = kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange;
	CFNumberRef pf_num = CFNumberCreate(kCFAllocatorDefault, kCFNumberSInt32Type, &pf);
	const void *dkeys[1] = { kCVPixelBufferPixelFormatTypeKey };
	const void *dvals[1] = { pf_num };
	CFDictionaryRef dest_attrs = CFDictionaryCreate(kCFAllocatorDefault, dkeys, dvals, 1,
	    &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
	VTDecompressionOutputCallbackRecord cb = { on_frame, NULL };
	VTDecompressionSessionRef sess = NULL;
	st = VTDecompressionSessionCreate(kCFAllocatorDefault, fmt_desc, NULL, dest_attrs, &cb, &sess);
	CFRelease(dest_attrs);
	CFRelease(pf_num);
	if (st != noErr || !sess) {
		fprintf(stderr, "VTDecompressionSessionCreate failed: %d\n", (int)st);
		CFRelease(fmt_desc);
		free(buf);
		return 1;
	}

	int pts_idx = 0;
	for (size_t pos = find_start_code(buf, len, 0); pos < len; ) {
		size_t sl = sc_len(buf, len, pos);
		size_t next = find_start_code(buf, len, pos + sl);
		uint8_t nt = buf[pos + sl] & 0x1fu;
		if (nt >= 1u && nt <= 5u) {
			size_t nsz = next - (pos + sl);
			size_t avcc_sz = 4u + nsz;
			uint8_t *avcc = malloc(avcc_sz);
			avcc[0] = (uint8_t)((nsz >> 24) & 0xffu);
			avcc[1] = (uint8_t)((nsz >> 16) & 0xffu);
			avcc[2] = (uint8_t)((nsz >> 8) & 0xffu);
			avcc[3] = (uint8_t)(nsz & 0xffu);
			memcpy(avcc + 4u, buf + pos + sl, nsz);

			CMBlockBufferRef bb = NULL;
			CMBlockBufferCreateWithMemoryBlock(kCFAllocatorDefault, avcc, avcc_sz,
			    kCFAllocatorMalloc, NULL, 0, avcc_sz, 0, &bb);
			CMSampleTimingInfo ti = {
				.duration = CMTimeMake(1, 25),
				.presentationTimeStamp = CMTimeMake(pts_idx++, 25),
				.decodeTimeStamp = kCMTimeInvalid
			};
			CMSampleBufferRef sb = NULL;
			CMSampleBufferCreateReady(kCFAllocatorDefault, bb, fmt_desc, 1, 1, &ti, 1, &avcc_sz, &sb);
			VTDecodeInfoFlags iflags = 0;
			void *src_ref = (void *)(uintptr_t)(0x1000 + pts_idx);
			st = VTDecompressionSessionDecodeFrame(sess, sb, 0, src_ref, &iflags);
			if (st != noErr) {
				fprintf(stderr, "DecodeFrame err=%d\n", (int)st);
			}
			CFRelease(sb);
			CFRelease(bb);
		}
		pos = next;
	}
	VTDecompressionSessionFinishDelayedFrames(sess);
	VTDecompressionSessionWaitForAsynchronousFrames(sess);
	VTDecompressionSessionInvalidate(sess);
	CFRelease(sess);
	CFRelease(fmt_desc);
	free(buf);
	printf("total vt frames=%d\n", g_frames);
	return g_frames > 0 ? 0 : 1;
}
