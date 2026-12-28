/*
 * libhakios.vtfix.dylib: return kVTCouldNotFindVideoDecoderErr (-12906) from
 * direct VTDecompressionSessionCreate calls that request hardware acceleration
 * or multi-frame YUV / GPU-backed video output (where mediaserverd's software
 * VideoToolbox path produces zero-filled '420v' green frames), so apps fall back
 * cleanly to their own built-in software decoder while HEIC/BGRA still-image
 * decoding keeps using the real VideoToolbox implementation.
 */
#include <CoreFoundation/CoreFoundation.h>
#include <CoreMedia/CoreMedia.h>
#include <CoreVideo/CoreVideo.h>
#include <VideoToolbox/VTDecompressionProperties.h>
#include <VideoToolbox/VideoToolbox.h>

#define DYLD_INTERPOSE(_replacement, _replacee) \
	__attribute__((used)) static const struct { const void *replacement; const void *replacee; } \
	_interpose_##_replacee __attribute__((section("__DATA,__interpose"))) = { \
		(const void *)(unsigned long)&_replacement, \
		(const void *)(unsigned long)&_replacee \
	};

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

static OSStatus hakios_VTDecompressionSessionCreate(
	CFAllocatorRef allocator,
	CMVideoFormatDescriptionRef videoFormatDescription,
	CFDictionaryRef videoDecoderSpecification,
	CFDictionaryRef destinationImageBufferAttributes,
	const VTDecompressionOutputCallbackRecord *outputCallback,
	VTDecompressionSessionRef *decompressionSessionOut)
{
	if (should_reject_vt_session(videoFormatDescription, videoDecoderSpecification,
	    destinationImageBufferAttributes)) {
		if (decompressionSessionOut != NULL) {
			*decompressionSessionOut = NULL;
		}
		return kVTCouldNotFindVideoDecoderErr;
	}
	return VTDecompressionSessionCreate(allocator, videoFormatDescription,
	    videoDecoderSpecification, destinationImageBufferAttributes,
	    outputCallback, decompressionSessionOut);
}
DYLD_INTERPOSE(hakios_VTDecompressionSessionCreate, VTDecompressionSessionCreate)
