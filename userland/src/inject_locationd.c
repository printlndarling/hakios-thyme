/*
 * libhakios.locationd.dylib: AP software-fusion compass shim for locationd.
 *
 * Hook CLPlatformInfo::motionCaps()'s dispatch_once block invoke pointer so that
 * when locationd initializes its capability bitmask, SPU/AOP sensor-fusion bits
 * (3, 4, 5, 7) are cleared. This switches iPhone10,3 (D22AP) locationd from
 * CLCompass7 ("Compass for AOP", expecting absent AppleSPU HID usage pairs
 * {65292,1}, {65292,8}, {65280,10}) to CLCompass6 ("Legacy compass", AP fusion
 * over CLMagnetometer {0xff00, 0x0006} + accel/gyro).
 */
#include <fcntl.h>
#include <mach-o/dyld.h>
#include <mach-o/loader.h>
#include <objc/message.h>
#include <objc/runtime.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#define LOC_CAPS_BLOCK_INVOKE_OFF    0x01b5e7e0UL
#define LOC_CAPS_BLOCK_ORIG_OFF      0x003b69c4UL
#define LOC_MOTION_CAPS_VAL_OFF      0x01cdf360UL
#define LOC_MOTION_CAPS_ORIG_VAL     0x1216014dfa30cfeULL
#define LOC_SPU_FUSION_MASK          0x00000000000200b8ULL

#define LOC_HASSPU_BLOCK_INVOKE_OFF  0x01b5e760UL
#define LOC_HASSPU_BLOCK_ORIG_OFF    0x003b57b4UL
#define LOC_HASSPU_VAL_OFF           0x01cdf318UL

static uintptr_t loc_base;
static void (*orig_caps_init)(void *block);
static void (*orig_hasspu_init)(void *block);
static id (*orig_cm_init)(id, SEL);
static int cm_swizzled;
static void (*orig_label_set_font)(id, SEL, id);
static int font_swizzled;
static int is_compass_app;
static pthread_once_t cm_patch_once = PTHREAD_ONCE_INIT;

static void
log_line(const char *msg)
{
	size_t len = strlen(msg);

	(void)write(STDERR_FILENO, msg, len);
	int fd = open("/tmp/hakios_locationd.log", O_WRONLY | O_CREAT | O_APPEND, 0644);
	if (fd >= 0) {
		(void)write(fd, msg, len);
		(void)close(fd);
	}
}

static bool
ends_with(const char *str, const char *suffix)
{
	if (str == NULL || suffix == NULL) {
		return false;
	}
	size_t slen = strlen(str);
	size_t tlen = strlen(suffix);
	return slen >= tlen && strcmp(str + slen - tlen, suffix) == 0;
}

static void
my_caps_init(void *block)
{
	char buf[160];

	orig_caps_init(block);
	volatile uint64_t *caps = (volatile uint64_t *)(loc_base + LOC_MOTION_CAPS_VAL_OFF);
	uint64_t before = *caps;
	uint64_t after = before & ~LOC_SPU_FUSION_MASK;
	*caps = after;

	snprintf(buf, sizeof(buf),
	    "hakios.locationd: motionCaps 0x%llx -> 0x%llx (CLCompass6 AP mode)\n",
	    (unsigned long long)before, (unsigned long long)after);
	log_line(buf);
}

static void
my_hasspu_init(void *block)
{
	char buf[160];

	orig_hasspu_init(block);
	volatile uint8_t *has_spu = (volatile uint8_t *)(loc_base + LOC_HASSPU_VAL_OFF);
	uint8_t before = *has_spu;
	*has_spu = 0;

	snprintf(buf, sizeof(buf),
	    "hakios.locationd: hasSPU %u -> 0 (AP gyro/accel fusion)\n",
	    (unsigned)before);
	log_line(buf);
}

static void
hook_block(uintptr_t slot_off, uintptr_t orig_off, const char *name,
    void *replacement, void (**orig_out)(void *))
{
	void **slot = (void **)(loc_base + slot_off);
	void *expected = (void *)(loc_base + orig_off);
	char buf[160];

	if (*slot != expected) {
		snprintf(buf, sizeof(buf),
		    "hakios.locationd: %s invoke mismatch (got=%p exp=%p)\n",
		    name, *slot, expected);
		log_line(buf);
		return;
	}
	*orig_out = (void (*)(void *))*slot;
	*slot = replacement;
	snprintf(buf, sizeof(buf),
	    "hakios.locationd: hooked %s init block (base=%p)\n",
	    name, (void *)loc_base);
	log_line(buf);
}

static void
patch_coremotion_caps(void)
{
	Class cls = objc_getClass("CMMotionManager");
	if (cls != NULL) {
		(void)((unsigned long (*)(id, SEL))objc_msgSend)((id)cls,
		    sel_registerName("availableAttitudeReferenceFrames"));
	}

	uint32_t cnt = _dyld_image_count();
	for (uint32_t i = 0; i < cnt; i++) {
		if (!ends_with(_dyld_get_image_name(i), "/CoreMotion")) {
			continue;
		}
		const struct mach_header_64 *mh = (const struct mach_header_64 *)_dyld_get_image_header(i);
		if (mh == NULL || mh->magic != MH_MAGIC_64) {
			break;
		}
		intptr_t slide = _dyld_get_image_vmaddr_slide(i);
		const uint8_t *p = (const uint8_t *)(mh + 1);
		for (uint32_t c = 0; c < mh->ncmds; c++) {
			const struct load_command *lc = (const struct load_command *)p;
			if (lc->cmd == LC_SEGMENT_64) {
				const struct segment_command_64 *seg = (const struct segment_command_64 *)p;
				if ((seg->initprot & 2) != 0 &&
				    (strcmp(seg->segname, "__DATA") == 0 ||
				     strcmp(seg->segname, "__DATA_DIRTY") == 0)) {
					uintptr_t start = (uintptr_t)(seg->vmaddr + slide);
					uintptr_t end = start + (uintptr_t)seg->vmsize;
					for (uintptr_t a = (start + 7UL) & ~7UL; a + 8UL <= end; a += 8UL) {
						volatile uint64_t *vp = (volatile uint64_t *)a;
						if (*vp == LOC_MOTION_CAPS_ORIG_VAL) {
							*vp = (*vp) & ~LOC_SPU_FUSION_MASK;
						}
					}
				}
			}
			p += lc->cmdsize;
		}
		break;
	}
}

static id
my_cm_init(id self, SEL _cmd)
{
	(void)pthread_once(&cm_patch_once, patch_coremotion_caps);
	return orig_cm_init(self, _cmd);
}

static void
my_label_set_font(id self, SEL _cmd, id font)
{
	if (font != NULL) {
		double pt = ((double (*)(id, SEL))objc_msgSend)(font,
		    sel_registerName("pointSize"));
		id nsname = ((id (*)(id, SEL))objc_msgSend)(font,
		    sel_registerName("fontName"));
		const char *name = nsname != NULL
		    ? ((const char *(*)(id, SEL))objc_msgSend)(nsname,
		          sel_registerName("UTF8String"))
		    : NULL;
		bool is_medium = (name != NULL && strstr(name, "Medium") != NULL);
		bool replace = (pt >= 36.0) || is_medium ||
		    (name != NULL && (strstr(name, "Ultralight") != NULL ||
		        strstr(name, "UltraLight") != NULL ||
		        strstr(name, "Thin") != NULL ||
		        strstr(name, "Light") != NULL));
		if (replace) {
			Class fcls = objc_getClass("UIFont");
			if (fcls != NULL) {
				double w = is_medium ? 0.3 : 0.0;
				id rep = ((id (*)(id, SEL, double, double))objc_msgSend)(
				    (id)fcls,
				    sel_registerName("systemFontOfSize:weight:"),
				    pt, w);
				if (rep != NULL) {
					font = rep;
				}
			}
		}
	}
	orig_label_set_font(self, _cmd, font);
}

static void
on_image_added(const struct mach_header *mh, intptr_t slide)
{
	(void)slide;
	if (mh == NULL || mh->magic != MH_MAGIC_64) {
		return;
	}
	if (__atomic_load_n(&cm_swizzled, __ATOMIC_ACQUIRE) == 0) {
		Class cls = objc_getClass("CMMotionManager");
		if (cls != NULL &&
		    __atomic_exchange_n(&cm_swizzled, 1, __ATOMIC_ACQ_REL) == 0) {
			Method m = class_getInstanceMethod(cls, sel_registerName("init"));
			if (m != NULL) {
				orig_cm_init = (id (*)(id, SEL))method_setImplementation(m,
				    (IMP)my_cm_init);
			}
		}
	}
	if (is_compass_app && __atomic_load_n(&font_swizzled, __ATOMIC_ACQUIRE) == 0) {
		Class lcls = objc_getClass("UILabel");
		if (lcls != NULL &&
		    __atomic_exchange_n(&font_swizzled, 1, __ATOMIC_ACQ_REL) == 0) {
			Method lm = class_getInstanceMethod(lcls,
			    sel_registerName("setFont:"));
			if (lm != NULL) {
				orig_label_set_font =
				    (void (*)(id, SEL, id))method_setImplementation(lm,
				        (IMP)my_label_set_font);
			}
		}
	}
}

__attribute__((constructor)) static void
init_compass_ap_mode(void)
{
	const struct mach_header *hdr = NULL;
	uint32_t img_idx = 0;

	for (uint32_t i = 0; i < _dyld_image_count(); i++) {
		const struct mach_header *cand = _dyld_get_image_header(i);
		if (cand != NULL && cand->filetype == MH_EXECUTE && cand->magic == MH_MAGIC_64) {
			hdr = cand;
			img_idx = i;
			break;
		}
	}
	if (hdr == NULL) {
		return;
	}
	const char *exec_name = _dyld_get_image_name(img_idx);
	if (!ends_with(exec_name, "/locationd")) {
		is_compass_app = ends_with(exec_name, "/Compass") ? 1 : 0;
		_dyld_register_func_for_add_image(on_image_added);
		return;
	}

	loc_base = (uintptr_t)hdr;
	hook_block(LOC_CAPS_BLOCK_INVOKE_OFF, LOC_CAPS_BLOCK_ORIG_OFF,
	    "motionCaps", (void *)&my_caps_init, &orig_caps_init);
	hook_block(LOC_HASSPU_BLOCK_INVOKE_OFF, LOC_HASSPU_BLOCK_ORIG_OFF,
	    "hasSPU", (void *)&my_hasspu_init, &orig_hasspu_init);
}
