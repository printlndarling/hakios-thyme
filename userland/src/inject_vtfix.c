/*
 * libhakios.vtfix.dylib: bridge VideoToolbox H.264 / HEVC video decoding to
 * SM8250 Venus VPU (/dev/hakios-venus) producing linear NV12 ('420v' / '420f')
 * CVPixelBuffers. Falls back cleanly to kVTCouldNotFindVideoDecoderErr (-12906)
 * when /dev/hakios-venus is unavailable, busy, or receives an unsupported codec
 * or resolution, while leaving HEIC/BGRA still-image decoding on stock VT.
 */
#include <CoreFoundation/CoreFoundation.h>
#include <CoreMedia/CoreMedia.h>
#include <CoreVideo/CoreVideo.h>
#include <VideoToolbox/VTDecompressionProperties.h>
#include <VideoToolbox/VideoToolbox.h>

#include <fcntl.h>
#include <pthread.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include "hakios_venus.h"

#define DYLD_INTERPOSE(_replacement, _replacee) \
	__attribute__((used)) static const struct { const void *replacement; const void *replacee; } \
	_interpose_##_replacee __attribute__((section("__DATA,__interpose"))) = { \
		(const void *)(unsigned long)&_replacement, \
		(const void *)(unsigned long)&_replacee \
	};

#define VT_VENUS_MAX_SESSIONS 8
#define VT_VENUS_MAX_W        1920u
#define VT_VENUS_MAX_H        1088u
#define VT_VENUS_DEV_PATH     "/dev/hakios-venus"

struct vt_frame_meta {
	uint64_t tag;
	void *src_refcon;
	CMTime pts;
	CMTime dur;
	int used;
};

struct hakios_vt_session {
	VTDecompressionSessionRef handle; /* CFMutableDataRef for safe CFRetain/CFRelease */
	int fd;
	int invalidated;
	uint32_t codec;
	uint32_t width;
	uint32_t height;
	uint32_t out_stride;
	uint32_t out_scanlines;
	uint32_t out_size;
	uint32_t pix_fmt;
	int nal_len_size;
	uint8_t *param_buf;
	size_t param_len;
	int sent_header;
	uint8_t *in_buf;
	size_t in_cap;
	uint8_t *out_buf;
	VTDecompressionOutputCallbackRecord cb;
	pthread_mutex_t dec_lock;
	uint32_t frames_decoded;
	uint64_t next_tag;
	struct vt_frame_meta meta[64];
	CVPixelBufferPoolRef pb_pool;
	uint32_t pb_pool_w;
	uint32_t pb_pool_h;
};

static pthread_mutex_t g_vt_lock = PTHREAD_MUTEX_INITIALIZER;
static struct hakios_vt_session *g_vt_sessions[VT_VENUS_MAX_SESSIONS];

static struct hakios_vt_session *
vt_lookup(VTDecompressionSessionRef session)
{
	if (session == NULL) {
		return NULL;
	}
	pthread_mutex_lock(&g_vt_lock);
	struct hakios_vt_session *found = NULL;
	for (int i = 0; i < VT_VENUS_MAX_SESSIONS; i++) {
		if (g_vt_sessions[i] != NULL && g_vt_sessions[i]->handle == session) {
			found = g_vt_sessions[i];
			break;
		}
	}
	pthread_mutex_unlock(&g_vt_lock);
	return found;
}

static int
vt_register(struct hakios_vt_session *s)
{
	pthread_mutex_lock(&g_vt_lock);
	int slot = -1;
	for (int i = 0; i < VT_VENUS_MAX_SESSIONS; i++) {
		if (g_vt_sessions[i] == NULL) {
			g_vt_sessions[i] = s;
			slot = i;
			break;
		}
	}
	pthread_mutex_unlock(&g_vt_lock);
	return slot >= 0;
}

static struct hakios_vt_session *
vt_unregister(VTDecompressionSessionRef session)
{
	if (session == NULL) {
		return NULL;
	}
	pthread_mutex_lock(&g_vt_lock);
	struct hakios_vt_session *found = NULL;
	for (int i = 0; i < VT_VENUS_MAX_SESSIONS; i++) {
		if (g_vt_sessions[i] != NULL && g_vt_sessions[i]->handle == session) {
			found = g_vt_sessions[i];
			g_vt_sessions[i] = NULL;
			break;
		}
	}
	pthread_mutex_unlock(&g_vt_lock);
	return found;
}

static int
is_broken_yuv_format(uint32_t fmt)
{
	return fmt == kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange || /* '420v' */
	    fmt == kCVPixelFormatType_420YpCbCr8BiPlanarFullRange ||     /* '420f' */
	    fmt == kCVPixelFormatType_420YpCbCr8Planar ||                /* 'y420' */
	    fmt == kCVPixelFormatType_420YpCbCr8PlanarFullRange ||       /* 'f420' */
	    fmt == kCVPixelFormatType_420YpCbCr10BiPlanarVideoRange ||   /* 'x420' */
	    fmt == kCVPixelFormatType_420YpCbCr10BiPlanarFullRange ||    /* 'xf20' */
	    fmt == 'p420';
}

static int
dict_bool_true(CFDictionaryRef dict, CFStringRef key)
{
	if (dict == NULL || key == NULL) {
		return 0;
	}
	CFTypeRef val = CFDictionaryGetValue(dict, key);
	return val != NULL && CFGetTypeID(val) == CFBooleanGetTypeID() &&
	    CFBooleanGetValue((CFBooleanRef)val);
}

static int
pixel_format_matches_yuv(CFTypeRef fmt_val)
{
	if (fmt_val == NULL) {
		return 0;
	}
	CFTypeID tid = CFGetTypeID(fmt_val);
	if (tid == CFNumberGetTypeID()) {
		uint32_t fmt = 0;
		if (CFNumberGetValue((CFNumberRef)fmt_val, kCFNumberSInt32Type, &fmt)) {
			return is_broken_yuv_format(fmt);
		}
		return 0;
	}
	if (tid == CFArrayGetTypeID()) {
		CFArrayRef arr = (CFArrayRef)fmt_val;
		CFIndex n = CFArrayGetCount(arr);
		for (CFIndex i = 0; i < n; i++) {
			CFTypeRef elem = CFArrayGetValueAtIndex(arr, i);
			if (elem != NULL && CFGetTypeID(elem) == CFNumberGetTypeID()) {
				uint32_t fmt = 0;
				if (CFNumberGetValue((CFNumberRef)elem, kCFNumberSInt32Type, &fmt) &&
				    is_broken_yuv_format(fmt)) {
					return 1;
				}
			}
		}
	}
	return 0;
}

static uint32_t
pick_output_pixfmt(CFDictionaryRef dest_attrs)
{
	if (dest_attrs == NULL) {
		return kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange;
	}
	CFTypeRef fmt_val = CFDictionaryGetValue(dest_attrs, kCVPixelBufferPixelFormatTypeKey);
	if (fmt_val == NULL) {
		return kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange;
	}
	if (CFGetTypeID(fmt_val) == CFNumberGetTypeID()) {
		uint32_t fmt = 0;
		if (CFNumberGetValue((CFNumberRef)fmt_val, kCFNumberSInt32Type, &fmt) &&
		    fmt == kCVPixelFormatType_420YpCbCr8BiPlanarFullRange) {
			return kCVPixelFormatType_420YpCbCr8BiPlanarFullRange;
		}
	}
	return kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange;
}

static int
should_reject_vt_session(
	CMVideoFormatDescriptionRef videoFormatDescription,
	CFDictionaryRef videoDecoderSpecification,
	CFDictionaryRef destinationImageBufferAttributes)
{
	if (dict_bool_true(videoDecoderSpecification,
	    CFSTR("RequireHardwareAcceleratedVideoDecoder"))) {
		return 1;
	}

	int yuv_or_gpu = 0;
	if (destinationImageBufferAttributes != NULL) {
		CFTypeRef fmt_val = CFDictionaryGetValue(destinationImageBufferAttributes,
		    kCVPixelBufferPixelFormatTypeKey);
		if (pixel_format_matches_yuv(fmt_val)) {
			yuv_or_gpu = 1;
		}
		if (dict_bool_true(destinationImageBufferAttributes,
		    kCVPixelBufferOpenGLESCompatibilityKey) ||
		    dict_bool_true(destinationImageBufferAttributes,
		    kCVPixelBufferMetalCompatibilityKey)) {
			yuv_or_gpu = 1;
		}
	}

	if (yuv_or_gpu) {
		return 1;
	}

	if (videoFormatDescription != NULL) {
		FourCharCode subtype = CMFormatDescriptionGetMediaSubType(videoFormatDescription);
		if ((subtype == kCMVideoCodecType_H264 || subtype == kCMVideoCodecType_HEVC) &&
		    destinationImageBufferAttributes == NULL) {
			return 1;
		}
	}

	return 0;
}

static int
extract_param_sets(CMVideoFormatDescriptionRef fmt, uint32_t codec,
    uint8_t **out_buf, size_t *out_len, int *out_nal_len_size)
{
	size_t count = 0;
	int nal_hdr_len = 4;
	OSStatus st = noErr;

	if (codec == VENUS_CODEC_H264) {
		st = CMVideoFormatDescriptionGetH264ParameterSetAtIndex(
		    fmt, 0, NULL, NULL, &count, &nal_hdr_len);
	} else {
		st = CMVideoFormatDescriptionGetHEVCParameterSetAtIndex(
		    fmt, 0, NULL, NULL, &count, &nal_hdr_len);
	}
	if (st != noErr || count == 0 || nal_hdr_len < 1 || nal_hdr_len > 4) {
		*out_nal_len_size = 4;
		return 0;
	}

	size_t total = 0;
	for (size_t i = 0; i < count; i++) {
		const uint8_t *ps = NULL;
		size_t ps_len = 0;
		if (codec == VENUS_CODEC_H264) {
			st = CMVideoFormatDescriptionGetH264ParameterSetAtIndex(
			    fmt, i, &ps, &ps_len, NULL, NULL);
		} else {
			st = CMVideoFormatDescriptionGetHEVCParameterSetAtIndex(
			    fmt, i, &ps, &ps_len, NULL, NULL);
		}
		if (st != noErr || ps == NULL || ps_len == 0) {
			return -1;
		}
		total += 4u + ps_len;
	}

	uint8_t *buf = malloc(total);
	if (buf == NULL) {
		return -1;
	}
	size_t pos = 0;
	for (size_t i = 0; i < count; i++) {
		const uint8_t *ps = NULL;
		size_t ps_len = 0;
		if (codec == VENUS_CODEC_H264) {
			(void)CMVideoFormatDescriptionGetH264ParameterSetAtIndex(
			    fmt, i, &ps, &ps_len, NULL, NULL);
		} else {
			(void)CMVideoFormatDescriptionGetHEVCParameterSetAtIndex(
			    fmt, i, &ps, &ps_len, NULL, NULL);
		}
		buf[pos++] = 0x00u;
		buf[pos++] = 0x00u;
		buf[pos++] = 0x00u;
		buf[pos++] = 0x01u;
		memcpy(buf + pos, ps, ps_len);
		pos += ps_len;
	}
	*out_buf = buf;
	*out_len = total;
	*out_nal_len_size = nal_hdr_len;
	return 0;
}

static int
ensure_in_cap(struct hakios_vt_session *s, size_t need)
{
	if (need <= s->in_cap) {
		return 0;
	}
	size_t ncap = s->in_cap ? s->in_cap : 65536u;
	while (ncap < need) {
		ncap *= 2u;
	}
	if (ncap > 1024u * 1024u) {
		if (need > 1024u * 1024u) {
			return -1;
		}
		ncap = 1024u * 1024u;
	}
	uint8_t *nb = realloc(s->in_buf, ncap);
	if (nb == NULL) {
		return -1;
	}
	s->in_buf = nb;
	s->in_cap = ncap;
	return 0;
}

static size_t
convert_avcc_to_annexb(struct hakios_vt_session *s, const uint8_t *src, size_t src_len)
{
	int is_key = 0;
	int nlen = s->nal_len_size;
	size_t off = 0;
	while (off + (size_t)nlen <= src_len) {
		uint32_t sz = 0;
		for (int i = 0; i < nlen; i++) {
			sz = (sz << 8) | src[off + (size_t)i];
		}
		off += (size_t)nlen;
		if (sz == 0 || off + sz > src_len) {
			break;
		}
		uint8_t hdr = src[off];
		if (s->codec == VENUS_CODEC_H264) {
			if ((hdr & 0x1fu) == 5u) {
				is_key = 1;
			}
		} else {
			uint8_t nt = (hdr >> 1) & 0x3fu;
			if (nt >= 16u && nt <= 21u) {
				is_key = 1;
			}
		}
		off += sz;
	}

	int prepend = (!s->sent_header || is_key) && s->param_buf != NULL && s->param_len > 0;
	size_t max_need = (prepend ? s->param_len : 0u) + src_len + 256u;
	if (ensure_in_cap(s, max_need) != 0) {
		return 0;
	}

	size_t dst_len = 0;
	if (prepend) {
		memcpy(s->in_buf, s->param_buf, s->param_len);
		dst_len = s->param_len;
		s->sent_header = 1;
	}

	off = 0;
	while (off + (size_t)nlen <= src_len) {
		uint32_t sz = 0;
		for (int i = 0; i < nlen; i++) {
			sz = (sz << 8) | src[off + (size_t)i];
		}
		off += (size_t)nlen;
		if (sz == 0 || off + sz > src_len) {
			break;
		}
		if (ensure_in_cap(s, dst_len + 4u + sz) != 0) {
			break;
		}
		s->in_buf[dst_len++] = 0x00u;
		s->in_buf[dst_len++] = 0x00u;
		s->in_buf[dst_len++] = 0x00u;
		s->in_buf[dst_len++] = 0x01u;
		memcpy(s->in_buf + dst_len, src + off, sz);
		dst_len += sz;
		off += sz;
	}
	return dst_len;
}

static CVPixelBufferRef
nv12_to_pixel_buffer(struct hakios_vt_session *s, const uint8_t *nv12, uint32_t fw, uint32_t fh)
{
	uint32_t w = (fw > 0 && fw <= s->width) ? fw : s->width;
	uint32_t h = (fh > 0 && fh <= s->height) ? fh : s->height;
	CVPixelBufferRef pb = NULL;
	CVReturn cvr = kCVReturnError;
	if (s->pb_pool == NULL || s->pb_pool_w != w || s->pb_pool_h != h) {
		if (s->pb_pool != NULL) {
			CVPixelBufferPoolRelease(s->pb_pool);
			s->pb_pool = NULL;
		}
		CFDictionaryRef empty = CFDictionaryCreate(kCFAllocatorDefault, NULL, NULL, 0,
		    &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
		CFNumberRef w_num = CFNumberCreate(kCFAllocatorDefault, kCFNumberSInt32Type, &w);
		CFNumberRef h_num = CFNumberCreate(kCFAllocatorDefault, kCFNumberSInt32Type, &h);
		CFNumberRef pf_num = CFNumberCreate(kCFAllocatorDefault, kCFNumberSInt32Type, &s->pix_fmt);
		const void *keys[4] = {
			kCVPixelBufferWidthKey,
			kCVPixelBufferHeightKey,
			kCVPixelBufferPixelFormatTypeKey,
			kCVPixelBufferIOSurfacePropertiesKey
		};
		const void *vals[4] = { w_num, h_num, pf_num, empty };
		CFDictionaryRef attrs = CFDictionaryCreate(kCFAllocatorDefault, keys, vals, 4,
		    &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
		CVReturn pr = CVPixelBufferPoolCreate(kCFAllocatorDefault, NULL, attrs, &s->pb_pool);
		if (attrs != NULL) CFRelease(attrs);
		if (pf_num != NULL) CFRelease(pf_num);
		if (h_num != NULL) CFRelease(h_num);
		if (w_num != NULL) CFRelease(w_num);
		if (empty != NULL) CFRelease(empty);
		if (pr == kCVReturnSuccess && s->pb_pool != NULL) {
			s->pb_pool_w = w;
			s->pb_pool_h = h;
		} else {
			s->pb_pool = NULL;
		}
	}
	if (s->pb_pool != NULL) {
		cvr = CVPixelBufferPoolCreatePixelBuffer(kCFAllocatorDefault, s->pb_pool, &pb);
	}
	if (cvr != kCVReturnSuccess || pb == NULL) {
		CFDictionaryRef empty = CFDictionaryCreate(kCFAllocatorDefault, NULL, NULL, 0,
		    &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
		const void *keys[1] = { kCVPixelBufferIOSurfacePropertiesKey };
		const void *vals[1] = { empty };
		CFDictionaryRef attrs = CFDictionaryCreate(kCFAllocatorDefault, keys, vals, 1,
		    &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
		cvr = CVPixelBufferCreate(kCFAllocatorDefault, w, h, s->pix_fmt, attrs, &pb);
		if (attrs != NULL) CFRelease(attrs);
		if (empty != NULL) CFRelease(empty);
	}
	if (cvr != kCVReturnSuccess || pb == NULL) {
		return NULL;
	}

	if (CVPixelBufferLockBaseAddress(pb, 0) != kCVReturnSuccess) {
		CVPixelBufferRelease(pb);
		return NULL;
	}

	uint8_t *dst_y = CVPixelBufferGetBaseAddressOfPlane(pb, 0);
	size_t dst_y_stride = CVPixelBufferGetBytesPerRowOfPlane(pb, 0);
	uint8_t *dst_uv = CVPixelBufferGetBaseAddressOfPlane(pb, 1);
	size_t dst_uv_stride = CVPixelBufferGetBytesPerRowOfPlane(pb, 1);
	size_t src_stride = s->out_stride ? s->out_stride : w;
	size_t src_uv_off = src_stride * (s->out_scanlines ? s->out_scanlines : h);

	if (dst_y != NULL) {
		for (uint32_t y = 0; y < h; y++) {
			memcpy(dst_y + (size_t)y * dst_y_stride, nv12 + (size_t)y * src_stride, w);
		}
	}
	if (dst_uv != NULL) {
		uint32_t ch = h / 2u;
		for (uint32_t y = 0; y < ch; y++) {
			memcpy(dst_uv + (size_t)y * dst_uv_stride,
			    nv12 + src_uv_off + (size_t)y * src_stride, w);
		}
	}

	CVPixelBufferUnlockBaseAddress(pb, 0);
	return pb;
}

static Boolean hakios_VTIsHardwareDecodeSupported(CMVideoCodecType codecType)
{
	if ((codecType == kCMVideoCodecType_H264 || codecType == kCMVideoCodecType_HEVC) &&
	    access(VT_VENUS_DEV_PATH, R_OK | W_OK) == 0) {
		return true;
	}
	return VTIsHardwareDecodeSupported(codecType);
}
DYLD_INTERPOSE(hakios_VTIsHardwareDecodeSupported, VTIsHardwareDecodeSupported)

static OSStatus hakios_VTDecompressionSessionCreate(
	CFAllocatorRef allocator,
	CMVideoFormatDescriptionRef videoFormatDescription,
	CFDictionaryRef videoDecoderSpecification,
	CFDictionaryRef destinationImageBufferAttributes,
	const VTDecompressionOutputCallbackRecord *outputCallback,
	VTDecompressionSessionRef *decompressionSessionOut)
{
	if (!should_reject_vt_session(videoFormatDescription, videoDecoderSpecification,
	    destinationImageBufferAttributes)) {
		return VTDecompressionSessionCreate(allocator, videoFormatDescription,
		    videoDecoderSpecification, destinationImageBufferAttributes,
		    outputCallback, decompressionSessionOut);
	}

	if (decompressionSessionOut != NULL) {
		*decompressionSessionOut = NULL;
	}
	if (videoFormatDescription == NULL || decompressionSessionOut == NULL) {
		return kVTCouldNotFindVideoDecoderErr;
	}

	FourCharCode subtype = CMFormatDescriptionGetMediaSubType(videoFormatDescription);
	uint32_t codec = 0;
	if (subtype == kCMVideoCodecType_H264) {
		codec = VENUS_CODEC_H264;
	} else if (subtype == kCMVideoCodecType_HEVC || subtype == 'hev1') {
		codec = VENUS_CODEC_HEVC;
	} else {
		return kVTCouldNotFindVideoDecoderErr;
	}

	CMVideoDimensions dims = CMVideoFormatDescriptionGetDimensions(videoFormatDescription);
	if (dims.width < 64 || dims.height < 64 ||
	    (uint32_t)dims.width > VT_VENUS_MAX_W ||
	    (uint32_t)dims.height > VT_VENUS_MAX_H) {
		return kVTCouldNotFindVideoDecoderErr;
	}

	int fd = open(VT_VENUS_DEV_PATH, O_RDWR | O_CLOEXEC);
	if (fd < 0) {
		return kVTCouldNotFindVideoDecoderErr;
	}

	struct venus_open_req oreq;
	memset(&oreq, 0, sizeof(oreq));
	oreq.codec = codec;
	oreq.width = (uint32_t)dims.width;
	oreq.height = (uint32_t)dims.height;
	if (ioctl(fd, VENUS_IOC_OPEN, &oreq) != 0) {
		close(fd);
		return kVTCouldNotFindVideoDecoderErr;
	}

	struct hakios_vt_session *s = calloc(1, sizeof(*s));
	if (s == NULL) {
		ioctl(fd, VENUS_IOC_CLOSE);
		close(fd);
		return kVTCouldNotFindVideoDecoderErr;
	}
	s->fd = fd;
	s->codec = codec;
	s->width = (uint32_t)dims.width;
	s->height = (uint32_t)dims.height;
	s->out_stride = oreq.out_stride;
	s->out_scanlines = oreq.out_scanlines;
	s->out_size = oreq.out_size ? oreq.out_size : (s->out_stride * s->out_scanlines * 3u / 2u);
	s->pix_fmt = pick_output_pixfmt(destinationImageBufferAttributes);
	s->nal_len_size = 4;
	if (outputCallback != NULL) {
		s->cb = *outputCallback;
	}
	pthread_mutex_init(&s->dec_lock, NULL);

	s->out_buf = malloc(s->out_size);
	if (s->out_buf == NULL) {
		ioctl(fd, VENUS_IOC_CLOSE);
		close(fd);
		pthread_mutex_destroy(&s->dec_lock);
		free(s);
		return kVTCouldNotFindVideoDecoderErr;
	}

	(void)extract_param_sets(videoFormatDescription, codec,
	    &s->param_buf, &s->param_len, &s->nal_len_size);

	CFMutableDataRef handle = CFDataCreateMutable(allocator, 8);
	if (handle == NULL) {
		free(s->param_buf);
		free(s->out_buf);
		ioctl(fd, VENUS_IOC_CLOSE);
		close(fd);
		pthread_mutex_destroy(&s->dec_lock);
		free(s);
		return kVTCouldNotFindVideoDecoderErr;
	}
	uint64_t tag = (uint64_t)(uintptr_t)s;
	CFDataAppendBytes(handle, (const UInt8 *)&tag, sizeof(tag));
	s->handle = (VTDecompressionSessionRef)handle;

	if (!vt_register(s)) {
		CFRelease(handle);
		free(s->param_buf);
		free(s->out_buf);
		ioctl(fd, VENUS_IOC_CLOSE);
		close(fd);
		pthread_mutex_destroy(&s->dec_lock);
		free(s);
		return kVTCouldNotFindVideoDecoderErr;
	}

	*decompressionSessionOut = s->handle;
	return noErr;
}
DYLD_INTERPOSE(hakios_VTDecompressionSessionCreate, VTDecompressionSessionCreate)

static void
vt_meta_take_locked(struct hakios_vt_session *s, uint64_t raw_pts_us,
    void **out_refcon, CMTime *out_pts, CMTime *out_dur)
{
	*out_refcon = NULL;
	*out_pts = kCMTimeInvalid;
	*out_dur = kCMTimeInvalid;
	uint64_t tag = (raw_pts_us >= 40000ULL && (raw_pts_us % 40000ULL) == 0ULL)
	    ? (raw_pts_us / 40000ULL) : raw_pts_us;
	struct vt_frame_meta *m = &s->meta[tag & 63u];
	if (m->used && m->tag == tag) {
		*out_refcon = m->src_refcon;
		*out_pts = m->pts;
		*out_dur = m->dur;
		m->used = 0;
	}
}

static OSStatus
vt_decode_common(
	struct hakios_vt_session *s,
	CMSampleBufferRef sampleBuffer,
	VTDecodeFrameFlags decodeFlags,
	void *sourceFrameRefCon,
	VTDecodeInfoFlags *infoFlagsOut,
	VTDecompressionOutputHandler outputHandler)
{
	if (infoFlagsOut != NULL) {
		*infoFlagsOut = 0;
	}
	CMBlockBufferRef bb = CMSampleBufferGetDataBuffer(sampleBuffer);
	if (bb == NULL) {
		return kVTInvalidSessionErr;
	}
	size_t total_len = 0;
	char *data_ptr = NULL;
	uint8_t *contig = NULL;
	OSStatus bst = CMBlockBufferGetDataPointer(bb, 0, NULL, &total_len, &data_ptr);
	if (bst != noErr || data_ptr == NULL) {
		total_len = CMBlockBufferGetDataLength(bb);
		if (total_len == 0) {
			return noErr;
		}
		contig = malloc(total_len);
		if (contig == NULL) {
			return kVTInvalidSessionErr;
		}
		if (CMBlockBufferCopyDataBytes(bb, 0, total_len, contig) != noErr) {
			free(contig);
			return kVTInvalidSessionErr;
		}
		data_ptr = (char *)contig;
	} else {
		total_len = CMBlockBufferGetDataLength(bb);
	}

	CMTime pts = CMSampleBufferGetPresentationTimeStamp(sampleBuffer);
	CMTime dur = CMSampleBufferGetDuration(sampleBuffer);

	pthread_mutex_lock(&s->dec_lock);
	if (s->invalidated || s->fd < 0) {
		pthread_mutex_unlock(&s->dec_lock);
		free(contig);
		return kVTInvalidSessionErr;
	}
	size_t annexb_len = convert_avcc_to_annexb(s, (const uint8_t *)data_ptr, total_len);
	free(contig);
	if (annexb_len == 0) {
		pthread_mutex_unlock(&s->dec_lock);
		return noErr;
	}

	uint64_t tag = ++s->next_tag;
	struct vt_frame_meta *slot = &s->meta[tag & 63u];
	slot->tag = tag;
	slot->src_refcon = sourceFrameRefCon;
	slot->pts = pts;
	slot->dur = dur;
	slot->used = 1;

	for (int pass = 0; pass < 5 && !s->invalidated && s->fd >= 0; pass++) {
		struct venus_decode_req dreq;
		memset(&dreq, 0, sizeof(dreq));
		if (pass == 0) {
			dreq.in_ptr = (uint64_t)(uintptr_t)s->in_buf;
			dreq.in_len = (uint32_t)annexb_len;
			dreq.pts_us = tag * 40000ULL;
		} else {
			dreq.flags = VENUS_DEC_FLAG_POLL;
		}
		dreq.out_ptr = (uint64_t)(uintptr_t)s->out_buf;
		dreq.out_cap = s->out_size;
		int rc = ioctl(s->fd, VENUS_IOC_DECODE, &dreq);
		if (rc != 0 || !(dreq.out_flags & VENUS_OUT_DECODED) || dreq.out_len == 0) {
			break;
		}
		s->frames_decoded++;
		void *out_refcon = NULL;
		CMTime out_pts = kCMTimeInvalid, out_dur = kCMTimeInvalid;
		vt_meta_take_locked(s, dreq.pts_us, &out_refcon, &out_pts, &out_dur);
		CVPixelBufferRef pb = nv12_to_pixel_buffer(s, s->out_buf, dreq.out_width, dreq.out_height);
		pthread_mutex_unlock(&s->dec_lock);
		if (pb != NULL) {
			if (outputHandler != NULL) {
				outputHandler(noErr, 0, pb, out_pts, out_dur);
			} else if (s->cb.decompressionOutputCallback != NULL) {
				s->cb.decompressionOutputCallback(
				    s->cb.decompressionOutputRefCon,
				    out_refcon, noErr, 0, pb, out_pts, out_dur);
			}
			CVPixelBufferRelease(pb);
		}
		pthread_mutex_lock(&s->dec_lock);
		if (decodeFlags == 0) {
			break;
		}
	}
	pthread_mutex_unlock(&s->dec_lock);
	return noErr;
}

static OSStatus hakios_VTDecompressionSessionDecodeFrame(
	VTDecompressionSessionRef session,
	CMSampleBufferRef sampleBuffer,
	VTDecodeFrameFlags decodeFlags,
	void *sourceFrameRefCon,
	VTDecodeInfoFlags *infoFlagsOut)
{
	struct hakios_vt_session *s = vt_lookup(session);
	if (s == NULL) {
		return VTDecompressionSessionDecodeFrame(session, sampleBuffer,
		    decodeFlags, sourceFrameRefCon, infoFlagsOut);
	}
	return vt_decode_common(s, sampleBuffer, decodeFlags, sourceFrameRefCon, infoFlagsOut, NULL);
}
DYLD_INTERPOSE(hakios_VTDecompressionSessionDecodeFrame, VTDecompressionSessionDecodeFrame)

static OSStatus hakios_VTDecompressionSessionDecodeFrameWithOutputHandler(
	VTDecompressionSessionRef session,
	CMSampleBufferRef sampleBuffer,
	VTDecodeFrameFlags decodeFlags,
	VTDecodeInfoFlags *infoFlagsOut,
	VTDecompressionOutputHandler outputHandler)
{
	struct hakios_vt_session *s = vt_lookup(session);
	if (s == NULL) {
		return VTDecompressionSessionDecodeFrameWithOutputHandler(session, sampleBuffer,
		    decodeFlags, infoFlagsOut, outputHandler);
	}
	return vt_decode_common(s, sampleBuffer, decodeFlags, NULL, infoFlagsOut, outputHandler);
}
DYLD_INTERPOSE(hakios_VTDecompressionSessionDecodeFrameWithOutputHandler,
    VTDecompressionSessionDecodeFrameWithOutputHandler)

static OSStatus hakios_VTDecompressionSessionWaitForAsynchronousFrames(
	VTDecompressionSessionRef session)
{
	if (vt_lookup(session) != NULL) {
		return noErr;
	}
	return VTDecompressionSessionWaitForAsynchronousFrames(session);
}
DYLD_INTERPOSE(hakios_VTDecompressionSessionWaitForAsynchronousFrames,
    VTDecompressionSessionWaitForAsynchronousFrames)

static OSStatus hakios_VTDecompressionSessionFinishDelayedFrames(
	VTDecompressionSessionRef session)
{
	struct hakios_vt_session *s = vt_lookup(session);
	if (s == NULL) {
		return VTDecompressionSessionFinishDelayedFrames(session);
	}
	pthread_mutex_lock(&s->dec_lock);
	for (int d = 0; d < 8 && !s->invalidated && s->fd >= 0; d++) {
		struct venus_decode_req dreq;
		memset(&dreq, 0, sizeof(dreq));
		dreq.flags = VENUS_DEC_FLAG_DRAIN;
		dreq.out_ptr = (uint64_t)(uintptr_t)s->out_buf;
		dreq.out_cap = s->out_size;
		if (ioctl(s->fd, VENUS_IOC_DECODE, &dreq) != 0) {
			break;
		}
		if ((dreq.out_flags & VENUS_OUT_DECODED) && dreq.out_len > 0) {
			s->frames_decoded++;
			void *out_refcon = NULL;
			CMTime out_pts = kCMTimeInvalid, out_dur = kCMTimeInvalid;
			vt_meta_take_locked(s, dreq.pts_us, &out_refcon, &out_pts, &out_dur);
			CVPixelBufferRef pb = nv12_to_pixel_buffer(s, s->out_buf, dreq.out_width, dreq.out_height);
			if (pb != NULL && s->cb.decompressionOutputCallback != NULL) {
				pthread_mutex_unlock(&s->dec_lock);
				s->cb.decompressionOutputCallback(
				    s->cb.decompressionOutputRefCon,
				    out_refcon, noErr, 0, pb, out_pts, out_dur);
				CVPixelBufferRelease(pb);
				pthread_mutex_lock(&s->dec_lock);
			} else if (pb != NULL) {
				CVPixelBufferRelease(pb);
			}
		}
		if ((dreq.out_flags & VENUS_OUT_EOS) || !(dreq.out_flags & VENUS_OUT_DECODED)) {
			break;
		}
	}
	pthread_mutex_unlock(&s->dec_lock);
	return noErr;
}
DYLD_INTERPOSE(hakios_VTDecompressionSessionFinishDelayedFrames,
    VTDecompressionSessionFinishDelayedFrames)

static void hakios_VTDecompressionSessionInvalidate(VTDecompressionSessionRef session)
{
	struct hakios_vt_session *s = vt_unregister(session);
	if (s == NULL) {
		VTDecompressionSessionInvalidate(session);
		return;
	}
	pthread_mutex_lock(&s->dec_lock);
	s->invalidated = 1;
	if (s->fd >= 0) {
		ioctl(s->fd, VENUS_IOC_CLOSE);
		close(s->fd);
		s->fd = -1;
	}
	free(s->param_buf);
	free(s->in_buf);
	free(s->out_buf);
	if (s->pb_pool != NULL) {
		CVPixelBufferPoolRelease(s->pb_pool);
		s->pb_pool = NULL;
	}
	pthread_mutex_unlock(&s->dec_lock);
	pthread_mutex_destroy(&s->dec_lock);
	free(s);
}
DYLD_INTERPOSE(hakios_VTDecompressionSessionInvalidate, VTDecompressionSessionInvalidate)

static Boolean hakios_VTDecompressionSessionCanAcceptFormatDescription(
	VTDecompressionSessionRef session,
	CMFormatDescriptionRef newFormatDesc)
{
	struct hakios_vt_session *s = vt_lookup(session);
	if (s == NULL) {
		return VTDecompressionSessionCanAcceptFormatDescription(session, newFormatDesc);
	}
	if (newFormatDesc == NULL) {
		return false;
	}
	FourCharCode subtype = CMFormatDescriptionGetMediaSubType(newFormatDesc);
	uint32_t codec = (subtype == kCMVideoCodecType_H264) ? VENUS_CODEC_H264 :
	    ((subtype == kCMVideoCodecType_HEVC || subtype == 'hev1') ? VENUS_CODEC_HEVC : 0u);
	CMVideoDimensions dims = CMVideoFormatDescriptionGetDimensions((CMVideoFormatDescriptionRef)newFormatDesc);
	return codec == s->codec && (uint32_t)dims.width == s->width && (uint32_t)dims.height == s->height;
}
DYLD_INTERPOSE(hakios_VTDecompressionSessionCanAcceptFormatDescription,
    VTDecompressionSessionCanAcceptFormatDescription)

static OSStatus hakios_VTSessionSetProperty(
	VTSessionRef session,
	CFStringRef propertyKey,
	CFTypeRef propertyValue)
{
	if (vt_lookup((VTDecompressionSessionRef)session) != NULL) {
		return noErr;
	}
	return VTSessionSetProperty(session, propertyKey, propertyValue);
}
DYLD_INTERPOSE(hakios_VTSessionSetProperty, VTSessionSetProperty)

static OSStatus hakios_VTSessionCopyProperty(
	VTSessionRef session,
	CFStringRef propertyKey,
	CFAllocatorRef allocator,
	void *propertyValueOut)
{
	if (vt_lookup((VTDecompressionSessionRef)session) != NULL) {
		return kVTPropertyNotSupportedErr;
	}
	return VTSessionCopyProperty(session, propertyKey, allocator, propertyValueOut);
}
DYLD_INTERPOSE(hakios_VTSessionCopyProperty, VTSessionCopyProperty)
