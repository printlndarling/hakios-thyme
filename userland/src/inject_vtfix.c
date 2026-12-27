/*
 * libhakios.vtfix.dylib: return kVTCouldNotFindVideoDecoderErr (-12906) from
 * direct VTDecompressionSessionCreate calls in apps whose player ignores
 * VTIsHardwareDecodeSupported()==0 and hits mediaserverd's broken multi-frame
 * software VideoToolbox path, letting the app fall back cleanly to its own
 * built-in FFmpeg software decoder.
 */
#include <VideoToolbox/VideoToolbox.h>

#define DYLD_INTERPOSE(_replacement, _replacee) \
	__attribute__((used)) static const struct { const void *replacement; const void *replacee; } \
	_interpose_##_replacee __attribute__((section("__DATA,__interpose"))) = { \
		(const void *)(unsigned long)&_replacement, \
		(const void *)(unsigned long)&_replacee \
	};

static OSStatus hakios_VTDecompressionSessionCreate(
	CFAllocatorRef allocator,
	CMVideoFormatDescriptionRef videoFormatDescription,
	CFDictionaryRef videoDecoderSpecification,
	CFDictionaryRef destinationImageBufferAttributes,
	const VTDecompressionOutputCallbackRecord *outputCallback,
	VTDecompressionSessionRef *decompressionSessionOut)
{
	(void)allocator;
	(void)videoFormatDescription;
	(void)videoDecoderSpecification;
	(void)destinationImageBufferAttributes;
	(void)outputCallback;
	if (decompressionSessionOut != NULL) {
		*decompressionSessionOut = NULL;
	}
	return kVTCouldNotFindVideoDecoderErr;
}
DYLD_INTERPOSE(hakios_VTDecompressionSessionCreate, VTDecompressionSessionCreate)
