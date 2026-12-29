/*
 * libhakios.dylib: code of ours inside stock Darwin programs.
 *
 * launchd starts the jobs named in INJECT (see build.sh / mkjobs.py) with
 * DYLD_INSERT_LIBRARIES pointing here; dyld honours that because the kernel's AMFI stand-in
 * says so. What is done depends on the program:
 *
 *   backboardd   the window server (CoreAnimation in QuartzCore). There is no GPU, so the
 *                render server must use CoreAnimation's own software rasterizer, and we want to
 *                see why a frame is or is not drawn. The C++ objects are reached by replacing
 *                entries of their virtual tables.
 *                It is also where input enters the system: backboardd is the HID event server,
 *                and without Apple's multitouch driver it has no touch screen. We give it one:
 *                a "virtual" HID service that turns the samples of /dev/hakios-touch into the
 *                events that driver would have sent.
 *
 *                And it does not wait five seconds for an ambient light sensor.
 *
 *   containermanagerd (both of them)
 *                They ask the user manager for the "personas" of the user, of which this
 *                system has none, twenty times a second apart before they give up -- and
 *                everything that needs a container (the window server, for one) waits with
 *                them. Told that personas are not supported, they do not ask.
 *
 * Addresses of things inside the dyld shared cache are those of Darwin userland 16.5 (20F66) for iPhone10,3;
 * every one is checked against what is expected to be there before it is touched.
 */
#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/IOKitLib.h>
#include <dispatch/dispatch.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <mach/mach.h>
#include <mach/mach_time.h>
#include <mach-o/dyld.h>
#include <mach-o/loader.h>
#include <notify.h>
#include <objc/message.h>
#include <objc/runtime.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/sysctl.h>
#include <sys/stat.h>
#include <signal.h>
#include <sys/ucontext.h>
#include <unistd.h>

#include "hakios.gl.h"
#include "hakios.input.h"

extern const void *_dyld_get_shared_cache_range(size_t *length);

#define CACHE_BASE 0x180000000UL                /* where the cache was built to be, before the slide */
#define HAKIOS_GL "/redwood/lib/libhakios.gl.dylib"

static uintptr_t slide;

static void
say(const char *format, ...)
{
	char line[256];
	va_list ap;
	int n;

	va_start(ap, format);
	n = vsnprintf(line, sizeof(line), format, ap);
	va_end(ap);
	if (n > (int)sizeof(line) - 1) {
		n = sizeof(line) - 1;
	}
	write(2, line, (size_t)n);
}

/* Replace one entry of a virtual table (unslid address `slot`) that must now hold `expected`. */
static void *
replace_virtual(const char *what, uintptr_t slot, uintptr_t expected, void *replacement)
{
	uintptr_t *entry = (uintptr_t *)(slot + slide);
	vm_address_t page = (vm_address_t)entry & ~(vm_address_t)(vm_page_size - 1);
	kern_return_t kr;
	void *original;

	if (*entry != expected + slide) {
		say("hakios: %s: found %#lx, expected %#lx; left alone\n", what, *entry - slide, expected);
		return NULL;
	}
	/* the tables are in read-only memory shared by every process: get a private writable copy of the page */
	kr = vm_protect(mach_task_self(), page, vm_page_size, FALSE, VM_PROT_READ | VM_PROT_WRITE | VM_PROT_COPY);
	if (kr != KERN_SUCCESS) {
		say("hakios: %s: cannot make the table writable (%d)\n", what, kr);
		return NULL;
	}
	original = (void *)*entry;
	*entry = (uintptr_t)replacement;
	vm_protect(mach_task_self(), page, vm_page_size, FALSE, VM_PROT_READ);
	return original;
}

/* ---- backboardd: CA::WindowServer ------------------------------------------------------------ */

#define VT_APPLE_CLCD_DISPLAY   0x1d5b44520UL   /* vtable for CA::WindowServer::AppleCLCDDisplay */
#define VT_EAGL_SERVER          0x1d5b45c58UL   /* vtable for CA::WindowServer::EAGLServer */
#define VSLOT(vtable, offset)   ((vtable) + 0x10 + (offset))

#define DISPLAY_FLAGS(display)  (*(uint64_t *)((char *)(display) + 0x9f2))
#define DISPLAY_B233(display)   (*(uint8_t *)((char *)(display) + 0x233))

static int (*orig_is_ready)(void *display);
static int (*orig_ignore_update_p)(void *display, void *update);
static uintptr_t (*orig_begin_update)(void *display, void *update);
static uintptr_t (*orig_finish_update)(void *display, void *update, unsigned flags);
static void *(*orig_renderer)(void *server);
static uintptr_t (*orig_render_update)(void *server, void *update, unsigned *flags);

static unsigned calls_ready, calls_ignore, calls_begin, calls_finish, calls_render;
static int last_ready = -1, last_ignore = -1;

static int
my_is_ready(void *display)
{
	int ready = orig_is_ready(display);

	if (ready != last_ready || calls_ready < 3) {
		say("hakios: is_ready -> %d (call %u, flags %#llx, b233 %#x)\n", ready, calls_ready,
		    (unsigned long long)DISPLAY_FLAGS(display), DISPLAY_B233(display));
		last_ready = ready;
	}
	calls_ready++;
	return ready;
}

static int
my_ignore_update_p(void *display, void *update)
{
	int ignore = orig_ignore_update_p(display, update) & 1;

	if (ignore != last_ignore || calls_ignore < 3) {
		uint64_t *q = (uint64_t *)((char *)display + 0x220);

		say("hakios: ignore_update_p -> %d (call %u, flags %#llx, update flags %#x)\n", ignore, calls_ignore,
		    (unsigned long long)DISPLAY_FLAGS(display), *(uint32_t *)((char *)update + 0xf0));
		say("hakios:   display +0x220: %#llx %#llx %#llx %#llx %#llx %#llx\n", (unsigned long long)q[0],
		    (unsigned long long)q[1], (unsigned long long)q[2], (unsigned long long)q[3], (unsigned long long)q[4],
		    (unsigned long long)q[5]);
		last_ignore = ignore;
	}
	calls_ignore++;
	return ignore;
}

static uintptr_t
my_begin_update(void *display, void *update)
{
	uintptr_t r = orig_begin_update(display, update);

	if (calls_begin++ < 6) {
		say("hakios: begin_update -> %#lx (flags %#llx)\n", r, (unsigned long long)DISPLAY_FLAGS(display));
	}
	return r;
}

static uintptr_t
my_finish_update(void *display, void *update, unsigned flags)
{
	uintptr_t r = orig_finish_update(display, update, flags);

	if (calls_finish++ < 6) {
		say("hakios: finish_update(%#x) -> %#lx\n", flags, r);
	}
	return r;
}

/*
 * Every frame the server asks for its renderer, and while there is none it tries again to make a
 * Metal and then an OpenGL ES context, which costs a lot and cannot succeed here. One try is enough:
 * without a renderer the server draws with CA::WindowServer::Server::sw_renderer().
 */
static void *
my_renderer(void *server)
{
	static int failed, said;
	void *renderer;

	if (failed) {
		return NULL;
	}
	renderer = orig_renderer(server);
	if (renderer == NULL) {
		failed = 1;
		say("hakios: no accelerated renderer; the software one will draw\n");
	} else if (!said) {
		said = 1;
		say("hakios: the server has an accelerated renderer (%p)\n", renderer);
	}
	return renderer;
}

static uintptr_t
my_render_update(void *server, void *update, unsigned *flags)
{
	uintptr_t r = orig_render_update(server, update, flags);

	if (calls_render++ < 6) {
		say("hakios: render_update -> %#lx (flags %#x)\n", r, flags ? *flags : 0);
	}
	return r;
}

/*
 * CoreAnimation draws a layer's pixels with one of ninety "functions" (a fragment shader each: an
 * image as it is, an image through a colour matrix, a blur of so many samples, ...), and asks
 * its renderer which of them it has. Its OpenGL ES renderer has not half of them (the Metal one
 * has all). Which ones are asked for and missing is worth knowing: said once each.
 * (The last of the ninety, "cst", is not asked about: the OpenGL ES renderer draws it with no
 * program at all. The lock screen's wallpaper goes that way; see plain_draw_begin() in eagl.c.)
 */
#define VT_GLES_CONTEXT         0x1d5b3b540UL   /* vtable for CA::OGL::GLESContext */

static int gl_loaded;                           /* CoreAnimation draws with OpenGL ES (opengl_es() below) */
static void (*gl_function_refused)(unsigned function);  /* our OpenGL ES library keeps count (eagl.c, the census) */
static int (*orig_function_supported)(void *context);

/*
 * Boot-arg glyes=N[,N...]: the renderer is made to answer that it has those functions after all.
 * It has no shader for them, so CoreAnimation draws them with no program -- which is the way the
 * functions it never asks about are drawn, and which our OpenGL ES library stands in for
 * (eagl.c, plain_draw_begin()); without this, what needs such a function is not drawn at all.
 * For finding out what a missing function is for: with it the draw is made, its numbers arrive
 * (function_uniform below), and the picture says whether the thing was that function's.
 */
/*
 * Saying yes to a function the renderer has no shader for is not enough and not safe. Told yes for
 * "sb3" (40) -- the four samples of a shadow's blur, which our OpenGL ES library has a stand-in for
 * (eagl.c, blur4_fragment) -- CoreAnimation takes the way of one it has a shader for, finds none,
 * and the window server dies; it came back every half a minute, with SpringBoard after it, and the
 * stand-in was never reached: a function it asks about and is told yes to is not one it draws with
 * no program. What is needed is to hand it a program where it looks for one, which is another
 * entry of the same table. Until then it is told the truth, and what needs that function is not
 * drawn -- the shadow under a card of the switcher of running applications.
 */
/*
 * Naming where a fault is. A fault line that says "libOSMesa.8.dylib+0x2a1e4" names a place in a
 * library we build and keep the symbols of; one that says only a number, the shared cache's slide
 * taken off, names nothing at all unless it happens to be cache code. backboardd has died this way
 * in 47 runs, always in the same non-cache image and always in a worker thread whose start routine
 * is in the shared cache -- and every one of those lines had to be thrown away for want of a name.
 *
 * The images are noted once, after the program's own startup has loaded what it loads (the GL
 * library and OSMesa under it are there by then: opengl_es() runs before this), and the signal
 * handler reads only that list: dyld's own locks may be held by whatever thread was starting a
 * dlopen when the other one faulted, and asking dyld from a signal handler could hang the process
 * instead of letting it die.
 */
#define FAULT_IMAGES 48
static struct {
	const char *name;
	uintptr_t start, end;
} fault_images[FAULT_IMAGES];
static unsigned fault_image_count;

static void
note_images(void)
{
	uint32_t count = _dyld_image_count();
	size_t cache_length = 0;
	const void *cache = _dyld_get_shared_cache_range(&cache_length);

	for (uint32_t i = 0; i < count && fault_image_count < FAULT_IMAGES; i++) {
		const struct mach_header_64 *header = (const struct mach_header_64 *)_dyld_get_image_header(i);
		const char *path = _dyld_get_image_name(i);
		uintptr_t image_slide = (uintptr_t)_dyld_get_image_vmaddr_slide(i);
		uintptr_t low = UINTPTR_MAX, high = 0;
		const struct load_command *command;

		if (header == NULL || header->magic != MH_MAGIC_64 || path == NULL) {
			continue;
		}
		/*
		 * The shared cache's images come first in dyld's list and there are thousands of
		 * them (2,710 in the 20F66 cache): they would take every place in the table and
		 * leave out the image that matters -- ours.  Their addresses are already named by
		 * the number with the cache's slide taken off (tools/dyld-cache-image.py), so they
		 * are skipped here and a fault in one still prints that number.
		 */
		if (cache != NULL && (uintptr_t)header >= (uintptr_t)cache &&
		    (uintptr_t)header < (uintptr_t)cache + cache_length) {
			continue;
		}
		command = (const struct load_command *)(header + 1);
		for (uint32_t c = 0; c < header->ncmds; c++) {
			if (command->cmdsize < sizeof(struct load_command)) {
				break;
			}
			if (command->cmd == LC_SEGMENT_64) {
				const struct segment_command_64 *segment = (const struct segment_command_64 *)command;
				uintptr_t start = (uintptr_t)segment->vmaddr + image_slide;

				if (segment->vmsize != 0 && start < low) {
					low = start;
				}
				if (segment->vmsize != 0 && start + (uintptr_t)segment->vmsize > high) {
					high = start + (uintptr_t)segment->vmsize;
				}
			}
			command = (const struct load_command *)((const char *)command + command->cmdsize);
		}
		if (low < high) {
			const char *base = strrchr(path, '/');

			fault_images[fault_image_count].name = base != NULL ? base + 1 : path;
			fault_images[fault_image_count].start = low;
			fault_images[fault_image_count].end = high;
			fault_image_count++;
		}
	}
}

/* "libOSMesa.8.dylib+0x2a1e4" for an address in a loaded image, the unslid number otherwise. */
static void
describe_address(uintptr_t address, char *buffer, size_t size)
{
	for (unsigned i = 0; i < fault_image_count; i++) {
		if (address >= fault_images[i].start && address < fault_images[i].end) {
			snprintf(buffer, size, "%s+%#lx", fault_images[i].name, address - fault_images[i].start);
			return;
		}
	}
	snprintf(buffer, size, "%#lx (in no loaded image; unslid)", address - slide);
}

/*
 * Where the window server died. Its crash reports never arrive here -- the kernel says "Failed to
 * send exception EXC_CORPSE_NOTIFY" and that is the end of it -- so a SIGSEGV in CoreAnimation has
 * been a silent restart every half a minute with nothing to go on. This turns one into a line with
 * a name in it. Then the signal is let through to kill the process as before.
 */
static void
say_the_fault(int signal_number, siginfo_t *info, void *context_in)
{
	ucontext_t *context = context_in;
	uintptr_t pc = 0, lr = 0;
	char described[96];

	if (context != NULL && context->uc_mcontext != NULL) {
		pc = (uintptr_t)context->uc_mcontext->__ss.__pc;
		lr = (uintptr_t)context->uc_mcontext->__ss.__lr;
	}
	describe_address(pc, described, sizeof(described));
	say("hakios: signal %d at %p, pc %s", signal_number, info != NULL ? info->si_addr : NULL, described);
	describe_address(lr, described, sizeof(described));
	say(", lr %s\n", described);
	/*
	 * And who called, by walking the frame pointers: on arm64 each frame holds the previous one
	 * at [fp] and its return address at [fp + 8]. The crash itself is usually in a library
	 * function -- strdup of a null name, say -- and the frame that matters is two or three up.
	 */
	uintptr_t fp = context != NULL && context->uc_mcontext != NULL ? (uintptr_t)context->uc_mcontext->__ss.__fp : 0;

	for (unsigned i = 0; i < 8 && fp != 0 && (fp & 7) == 0; i++) {
		uintptr_t next = ((uintptr_t *)fp)[0], ret = ((uintptr_t *)fp)[1];

		if (ret == 0) {
			break;
		}
		describe_address(ret, described, sizeof(described));
		say("hakios:   from %s\n", described);
		fp = next > fp ? next : 0;      /* the chain only ever goes up the stack */
	}
	signal(signal_number, SIG_DFL);
	raise(signal_number);
}

static void
watch_for_faults(void)
{
	struct sigaction action;

	memset(&action, 0, sizeof(action));
	action.sa_sigaction = say_the_fault;
	action.sa_flags = SA_SIGINFO | SA_RESETHAND;
	sigaction(SIGSEGV, &action, NULL);
	sigaction(SIGBUS, &action, NULL);
	/* An Objective-C exception that nobody catches ends in abort(), not in a fault, and a program
	   that dies that way says nothing at all here -- a run that restarted a daemon 31 times was
	   silent until these three were watched as well. */
	sigaction(SIGABRT, &action, NULL);
	sigaction(SIGILL, &action, NULL);
	sigaction(SIGTRAP, &action, NULL);
}

/*
 * CoreAnimation's OpenGL ES renderer keeps the source of one fragment shader per function in a
 * table of its own -- unslid 0x1d5b54790, indexed by the function's number -- and the functions it
 * has no shader for are null entries there. That is the whole of "the renderer has no function
 * 40": GLContext::create_shader takes the source from that table, and function_supported answers
 * from the same place. Made to answer yes without the entry, create_shader hands the null to
 * strdup and the window server dies in strlen, which is what glyes=40 did for a whole afternoon.
 *
 * So the way to give the renderer a function is to give it a source. "sb3" (40) is the single
 * pass of a blur -- GaussianBlurFilter::render -> Context::blur_surface ->
 * BlurState::single_pass_blur -- the one that lays the shadow under a card of the switcher of
 * running applications. It is given the same four places as "ds4" (26) and has no weights of its
 * own, so this is ds4's own shader with the weights taken out, in the dialect the others are
 * written in (sampler2DRect, varying, gl_FragData -- the preamble is added by the renderer).
 *
 * Where this stands. With the entry filled the window server no longer dies: thirty-odd crashes a
 * run become none, with glyes=40 as well, and the function really is drawn -- the renderer rewrites
 * our source into its own dialect (sampler2DRect becomes sampler2D) and compiles it, and the
 * picture changes by a level or two across the whole screen where before it did not change at all.
 *
 * What it does not do is bring back a shadow, and the reason is that none was missing. This
 * function was taken up because a note here said the shadow under a card of the switcher was not
 * drawn; that note was reasoning from "the function is refused", not an observation. Against the
 * same frame drawn by CoreAnimation's software renderer -- which draws everything correctly, only
 * slowly -- the edge of a card is the same to the level: 18, 17, 17, then the card. There is no
 * soft falloff there in either, so there is nothing of that kind to restore.
 *
 * Its effect is nil for a second reason worth writing down: the four places reach the shader as
 * varyings that a vertex shader computes from "uniform highp vec2 offset[4]", and the two groups
 * of four numbers function_uniform delivers for it are of the order of 5e-19 -- zero, for a
 * blur. CoreAnimation asks for the single-pass blur exactly when the radius is too small to need
 * the multi-pass one, so the four samples coincide and the pass copies what it was given.
 */
#define CA_SHADER_TABLE         0x1d5b54790UL

static const char shadow_blur_source[] =
    "uniform lowp sampler2DRect texture0;\n"
    "varying highp vec2 texcoord0, texcoord1, texcoord2, texcoord3;\n"
    "void main () {\n"
    "  lowp vec4 q0, q1, q2, q3;\n"
    "  q0 = texture2DRect(texture0, texcoord0);\n"
    "  q1 = texture2DRect(texture0, texcoord1);\n"
    "  q2 = texture2DRect(texture0, texcoord2);\n"
    "  q3 = texture2DRect(texture0, texcoord3);\n"
    "  gl_FragData[0] = (q0 + q1 + q2 + q3) * 0.25;\n"
    "}\n";

static void
give_the_renderer_a_shader(unsigned function, const char *source)
{
	uintptr_t *entry = (uintptr_t *)(CA_SHADER_TABLE + slide + 8 * (uintptr_t)function);
	vm_address_t page = (vm_address_t)entry & ~(vm_address_t)(vm_page_size - 1);

	if (*entry != 0) {
		say("hakios: CoreAnimation's function %u has a shader of its own; left alone\n", function);
		return;
	}
	/* the table is read-only memory shared by every process: a private writable copy of the page */
	if (vm_protect(mach_task_self(), page, vm_page_size, FALSE,
	    VM_PROT_READ | VM_PROT_WRITE | VM_PROT_COPY) != KERN_SUCCESS) {
		say("hakios: CoreAnimation's function %u: cannot make the table of shaders writable\n", function);
		return;
	}
	*entry = (uintptr_t)source;
	vm_protect(mach_task_self(), page, vm_page_size, FALSE, VM_PROT_READ);
	say("hakios: CoreAnimation's function %u (\"sb3\") is given a shader of ours\n", function);
}

static uint8_t say_yes[90];
static int compile_shaders_said;                /* boot-arg glcompile=1: write down every shader source */

static void
functions_said_yes(const char *arguments)
{
	static const char names[] = HAKIOS_CA_FUNCTIONS;
	const char *argument = strstr(arguments, "glno=");

	/* glno=N[,N...]: and the other way about, for seeing what a function of ours stands in for */
	for (argument = argument != NULL ? argument + 5 : NULL; argument != NULL && *argument >= '0' && *argument <= '9';) {
		unsigned function = (unsigned)strtoul(argument, (char **)&argument, 10);

		if (function < 90) {
			say_yes[function] = 0;
			say("hakios: the renderer will not answer that it has CoreAnimation's function %u (\"%.3s\")\n",
			    function, names + 4 * function);
		}
		argument = *argument == ',' ? argument + 1 : NULL;
	}
	argument = strstr(arguments, "glyes=");
	for (argument = argument != NULL ? argument + 6 : NULL; argument != NULL && *argument >= '0' && *argument <= '9';) {
		unsigned function = (unsigned)strtoul(argument, (char **)&argument, 10);

		if (function < 90) {
			say_yes[function] = 1;
			say("hakios: the renderer will answer that it has CoreAnimation's function %u (\"%.3s\")\n",
			    function, names + 4 * function);
		}
		argument = *argument == ',' ? argument + 1 : NULL;
	}
}

/*
 * CA::OGL::Context::compile_shader(const char *) -- slot 0x060 of the same table. The OpenGL ES
 * renderer does not carry its shaders ready-made: it assembles the text of each from a preamble
 * (GLESContext::shader_preamble, slot 0x400) and pieces chosen by what the draw needs, and
 * compiles it here. That makes this the place where it looks for a program, and therefore the
 * place where one can be handed to it for a function it has no pieces for ("sb3", 40: the four
 * samples of a shadow's blur, missing under the cards of the switcher). This writes down what it
 * is asked to compile, so that a run with glyes=40 says whether a source is assembled at all
 * before the window server dies, and what it looks like if so.
 */
static uintptr_t (*orig_compile_shader)(void *context, const char *source);

static uintptr_t
my_compile_shader(void *context, const char *source)
{
	static unsigned told, seen;

	/* that it is called at all is worth one line, because a renderer that compiles nothing here
	   would mean the text is assembled and compiled somewhere this table does not reach */
	if (seen++ == 0) {
		say("hakios: CoreAnimation compiles its shaders through the table (the first of them, %zu characters)\n",
		    source != NULL ? strlen(source) : 0);
	}
	if (compile_shaders_said && told < 24) {
		told++;
		say("hakios: CoreAnimation compiles a shader, %zu characters:\n", source != NULL ? strlen(source) : 0);
		for (size_t at = 0, length = source != NULL ? strlen(source) : 0; at < length; at += 700) {
			say("hakios:  %.700s\n", source + at);
		}
	}
	return orig_compile_shader(context, source);
}

static int
my_function_supported(void *context)
{
	static const char names[] = HAKIOS_CA_FUNCTIONS;
	static uint8_t said[256];
	int supported = orig_function_supported(context);
	uint8_t function = *(*(uint8_t **)((char *)context + 0x10) + 0x10);

	if (!supported && function < 90 && say_yes[function] && gl_loaded) {
		if (!said[function]) {
			said[function] = 1;
			say("hakios: CoreAnimation's function %u (\"%.3s\"): the renderer is made to say it has it\n",
			    function, names + 4 * function);
		}
		return 1;
	}
	if (!supported && gl_function_refused != NULL) {
		gl_function_refused(function);
	}
	if (!supported && !said[function]) {
		said[function] = 1;
		say("hakios: CoreAnimation's OpenGL ES renderer has no function %u (\"%.3s\"): what needs it is not drawn\n",
		    function, function < 90 ? names + 4 * function : "?");
	}
	return supported;
}

/*
 * A function that takes numbers besides its textures (a colour matrix, say) is given them through
 * GLContext::function_uniform(), which hands them to the function's shader. The functions the
 * OpenGL ES renderer has no shader for are drawn all the same, with no program, and their numbers
 * go nowhere. Our OpenGL ES library draws some of those with programs of its own (eagl.c,
 * plain_draw_begin()): it is told the numbers here, and with them the context, in which it
 * finds which function a draw is.
 */
static void (*orig_function_uniform)(void *context, unsigned index, size_t components, size_t count, const float *values);
static void (*gl_function_values)(void *context, unsigned function, unsigned index, size_t components, size_t count,
    const float *values);

static void
my_function_uniform(void *context, unsigned index, size_t components, size_t count, const float *values)
{
	uint8_t function = *(*(uint8_t **)((char *)context + 0x10) + 0x10);

	/*
	 * Who is calling. Told yes for a function it has no shader for (glyes=40), CoreAnimation gets
	 * this far -- it hands the function its numbers -- and then dies in whatever comes next, which
	 * is where it takes the program for the function out of a table of its own. These addresses,
	 * unslid, name that caller for "ipsw dyld a2s", and it is the only thread to pull: nothing is
	 * ever compiled for the function (no shader arrives at our library), and the compiler is not
	 * reached through the renderer's table either.
	 */
	if (say_yes[function < 90 ? function : 0]) {
		static uint8_t told[90];

		if (function < 90 && !told[function]) {
			told[function] = 1;
			say("hakios: function %u takes its numbers from %#lx %#lx %#lx\n", function,
			    (uintptr_t)__builtin_return_address(0) - slide,
			    (uintptr_t)__builtin_return_address(1) - slide,
			    (uintptr_t)__builtin_return_address(2) - slide);
		}
	}
	if (gl_function_values != NULL) {
		gl_function_values(context, function, index, components, count, values);
	}
	orig_function_uniform(context, index, components, count, values);
}

static void
window_server_fixes(void)
{
	orig_is_ready = replace_virtual("is_ready", VSLOT(VT_APPLE_CLCD_DISPLAY, 0xb0), 0x1882f0908UL, my_is_ready);
	orig_ignore_update_p = replace_virtual("ignore_update_p", VSLOT(VT_APPLE_CLCD_DISPLAY, 0x138), 0x1882e0c90UL,
	    my_ignore_update_p);
	orig_begin_update = replace_virtual("begin_update", VSLOT(VT_APPLE_CLCD_DISPLAY, 0x170), 0x1882ddda4UL,
	    my_begin_update);
	orig_finish_update = replace_virtual("finish_update", VSLOT(VT_APPLE_CLCD_DISPLAY, 0x178), 0x1882c8568UL,
	    my_finish_update);
	orig_renderer = replace_virtual("renderer", VSLOT(VT_EAGL_SERVER, 0x1a0), 0x1882e2548UL, my_renderer);
	orig_render_update = replace_virtual("render_update", VSLOT(VT_EAGL_SERVER, 0x178), 0x18835770cUL,
	    my_render_update);
	if (gl_loaded) {
		orig_function_supported = replace_virtual("function_supported", VSLOT(VT_GLES_CONTEXT, 0x378), 0x1884a9308UL,
		    my_function_supported);
		if (gl_function_values != NULL) {
			orig_function_uniform = replace_virtual("function_uniform", VSLOT(VT_GLES_CONTEXT, 0x388), 0x1884a9350UL,
			    my_function_uniform);
		}
		/* always, because the boot-args are read in another place than this and the order of the
		   two is not ours to rely on; the hook writes nothing unless glcompile=1 */
		orig_compile_shader = (uintptr_t (*)(void *, const char *))replace_virtual("compile_shader",
		    VSLOT(VT_GLES_CONTEXT, 0x060), 0x1883fc808UL, my_compile_shader);
		say("hakios: the shader compiler of CoreAnimation is %s\n", orig_compile_shader ? "watched" : "NOT watched");
		watch_for_faults();
		{
			char arguments[1024] = "";
			size_t size = sizeof(arguments) - 1;

			if (sysctlbyname("kern.bootargs", arguments, &size, NULL, 0) == 0 &&
			    strstr(arguments, "glsb3=1") != NULL) {
				give_the_renderer_a_shader(40, shadow_blur_source);
			}
		}
	}
	say("hakios: window server hooks %s\n", orig_is_ready && orig_ignore_update_p && orig_begin_update &&
	    orig_finish_update && orig_renderer && orig_render_update ? "installed" : "INCOMPLETE");
}

/* ---- backboardd: no ambient light sensor ------------------------------------------------------------ */

/*
 * CoreBrightness (-[BLControl waitForALSArrival], called while the window server starts) waits
 * five seconds for the ambient light sensor to turn up among the HID services. There is none
 * and none will come: do not wait for that.
 *
 * Wait for something else instead, at this convenient point: our own touch screen service.
 * backboardd takes for its touch screen a service that is there when its touch processing
 * starts, a moment later; one that turns up afterwards it does not notice. (For as long as
 * the five seconds were waited here, ours was always in time by accident.)
 */
static dispatch_semaphore_t input_services_made;

static void
wait_for_als_arrival(__unused id self, __unused SEL selector)
{
	if (input_services_made != NULL &&
	    dispatch_semaphore_wait(input_services_made, dispatch_time(DISPATCH_TIME_NOW, 5 * NSEC_PER_SEC)) != 0) {
		say("hakios: input: no touch screen service after five seconds; going on without\n");
	}
}

__attribute__((unused)) static void
brightness_fixes(void)
{
	Class cls = objc_getClass("BLControl");
	Method method = cls ? class_getInstanceMethod(cls, sel_registerName("waitForALSArrival")) : NULL;
	IMP original = method ? method_getImplementation(method) : NULL;

	if (original == NULL || (uintptr_t)original != 0x1af043734UL + slide) {
		say("hakios: -[BLControl waitForALSArrival]: found %#lx, not what was expected; left alone\n",
		    original ? (uintptr_t)original - slide : 0);
		return;
	}
	method_setImplementation(method, (IMP)wait_for_als_arrival);
}

/* ---- backboardd: the CoreBrightness slider drives the THYME panel ------------------------------- */

static float thyme_brightness = 0.6f;
static float thyme_backlight_factor = 1.0f;
static bool thyme_brightness_user_set;
static id thyme_bk_controller;
static id thyme_tx_manager;
static unsigned thyme_brightness_logs;
static unsigned thyme_factor_logs;

static id (*orig_bk_init)(id, SEL, id, id, id);
static float (*orig_bk_get_brightness)(id, SEL);
static void (*orig_bk_set_brightness)(id, SEL, float, id, unsigned long long);
static id (*orig_tx_init)(id, SEL, id);
static float (*orig_tx_get_brightness)(id, SEL);
static id (*orig_bsi_copy_prop)(id, SEL, id, id);
static BOOL (*orig_bsi_set_prop)(id, SEL, id, id, id);

static void
thyme_apply_brightness(float level, const char *source)
{
	int permille;

	if (level < 0.0f) level = 0.0f;
	if (level > 1.0f) level = 1.0f;
	thyme_brightness = level;
	thyme_brightness_user_set = true;
	if (thyme_bk_controller != NULL) {
		*(float *)((char *)thyme_bk_controller + 0xc) = level;
	}
	if (thyme_tx_manager != NULL) {
		*(float *)((char *)thyme_tx_manager + 0x10) = level;
	}
	permille = (int)(level * 1000.0f + 0.5f);
	(void)sysctlbyname("kern.hakios.brightness", NULL, NULL, &permille, sizeof(permille));
	if (thyme_brightness_logs < 32) {
		thyme_brightness_logs++;
		say("hakios: brightness (%s): %.3f -> %d permille\n", source, (double)level, permille);
	}
}

static void
thyme_apply_backlight_factor(float factor, const char *source)
{
	int permille;
	bool edge;

	if (factor < 0.0f) factor = 0.0f;
	if (factor > 1.0f) factor = 1.0f;
	edge = (factor <= 0.001f) != (thyme_backlight_factor <= 0.001f);
	thyme_backlight_factor = factor;
	permille = (int)(factor * 1000.0f + 0.5f);
	(void)sysctlbyname("kern.hakios.backlight_factor", NULL, NULL, &permille, sizeof(permille));
	if (thyme_factor_logs < 32 || edge) {
		thyme_factor_logs++;
		say("hakios: backlight factor (%s): %.3f -> %d permille\n", source, (double)factor, permille);
	}
}

static BOOL
my_bk_is_brightness_available(__unused id self, __unused SEL cmd)
{
	return YES;
}

static id
my_bk_init(id self, SEL cmd, id system, id sentinel, id orient)
{
	id result = orig_bk_init(self, cmd, system, sentinel, orient);

	if (result != NULL) {
		thyme_bk_controller = result;
		*(float *)((char *)result + 0xc) = thyme_brightness;
	}
	return result;
}

static float
my_bk_get_brightness(id self, SEL cmd)
{
	float level = orig_bk_get_brightness(self, cmd);

	if (!thyme_brightness_user_set && level <= 0.001f) {
		*(float *)((char *)self + 0xc) = thyme_brightness;
		return thyme_brightness;
	}
	return thyme_brightness;
}

static void
my_bk_set_brightness(id self, SEL cmd, float level, id reason, unsigned long long options)
{
	thyme_bk_controller = self;
	if (!thyme_brightness_user_set && level <= 0.001f && reason != NULL &&
	    CFGetTypeID((CFTypeRef)reason) == CFStringGetTypeID() &&
	    CFStringCompare((CFStringRef)reason,
	        CFSTR("synchronizeALSPreferencesAndDisplayBrightness"), 0) == kCFCompareEqualTo) {
		level = thyme_brightness;
		*(float *)((char *)self + 0xc) = level;
		orig_bk_set_brightness(self, cmd, level, reason, options);
		return;
	}
	thyme_apply_brightness(level, "BKDisplayBrightnessController");
	orig_bk_set_brightness(self, cmd, thyme_brightness, reason, options);
}

static id
my_tx_init(id self, SEL cmd, id controller)
{
	id result = orig_tx_init(self, cmd, controller);

	if (result != NULL) {
		thyme_tx_manager = result;
		if (*(float *)((char *)result + 0x10) <= 0.001f) {
			*(float *)((char *)result + 0x10) = thyme_brightness;
		} else {
			thyme_brightness = *(float *)((char *)result + 0x10);
		}
	}
	return result;
}

static float
my_tx_get_brightness(id self, SEL cmd)
{
	float level = orig_tx_get_brightness(self, cmd);

	if (!thyme_brightness_user_set && level <= 0.001f) {
		*(float *)((char *)self + 0x10) = thyme_brightness;
		return thyme_brightness;
	}
	return thyme_brightness;
}

static id
my_bsi_copy_prop(id self, SEL cmd, id key, id client)
{
	id result = orig_bsi_copy_prop(self, cmd, key, client);

	if (key != NULL && CFGetTypeID((CFTypeRef)key) == CFStringGetTypeID()) {
		if (CFStringCompare((CFStringRef)key, CFSTR("CBBrightnessControlAvailable"), 0) ==
		    kCFCompareEqualTo) {
			if (result != NULL) {
				CFRelease((CFTypeRef)result);
			}
			return (id)CFRetain(kCFBooleanTrue);
		}
		if (CFStringCompare((CFStringRef)key, CFSTR("DisplayBrightness"), 0) ==
		    kCFCompareEqualTo && result == NULL) {
			CFStringRef key_name = CFSTR("Brightness");
			CFNumberRef number = CFNumberCreate(NULL, kCFNumberFloatType, &thyme_brightness);

			if (number != NULL) {
				CFDictionaryRef dictionary = CFDictionaryCreate(NULL, (const void **)&key_name,
				    (const void **)&number, 1, &kCFTypeDictionaryKeyCallBacks,
				    &kCFTypeDictionaryValueCallBacks);
				CFRelease(number);
				return (id)dictionary;
			}
		}
	}
	return result;
}

static BOOL
my_bsi_set_prop(id self, SEL cmd, id prop, id key, id client)
{
	BOOL ok = orig_bsi_set_prop(self, cmd, prop, key, client);

	if (key != NULL && prop != NULL && CFGetTypeID((CFTypeRef)key) == CFStringGetTypeID()) {
		CFStringRef k = (CFStringRef)key;
		CFTypeID type = CFGetTypeID((CFTypeRef)prop);

		if (CFStringCompare(k, CFSTR("DisplayBrightness"), 0) == kCFCompareEqualTo) {
			float value = -1.0f;
			if (type == CFDictionaryGetTypeID()) {
				const void *number = CFDictionaryGetValue((CFDictionaryRef)prop, CFSTR("Brightness"));
				if (number != NULL && CFGetTypeID((CFTypeRef)number) == CFNumberGetTypeID()) {
					CFNumberGetValue((CFNumberRef)number, kCFNumberFloatType, &value);
				}
			} else if (type == CFNumberGetTypeID()) {
				CFNumberGetValue((CFNumberRef)prop, kCFNumberFloatType, &value);
			}
			if (value >= 0.0f && value <= 1.0f) {
				thyme_apply_brightness(value, "BrightnessSystemInternal");
				return YES;
			}
		} else if (CFStringCompare(k, CFSTR("DisplayBrightnessFactorWithFade"), 0) == kCFCompareEqualTo ||
		    CFStringCompare(k, CFSTR("DisplayBrightnessFactor"), 0) == kCFCompareEqualTo) {
			float factor = -1.0f;
			if (type == CFNumberGetTypeID()) {
				CFNumberGetValue((CFNumberRef)prop, kCFNumberFloatType, &factor);
			} else if (type == CFDictionaryGetTypeID()) {
				const void *n = CFDictionaryGetValue((CFDictionaryRef)prop, CFSTR("BrightnessFactor"));
				if (n == NULL) n = CFDictionaryGetValue((CFDictionaryRef)prop, CFSTR("DisplayBrightnessFactor"));
				if (n == NULL) n = CFDictionaryGetValue((CFDictionaryRef)prop, CFSTR("Factor"));
				if (n != NULL && CFGetTypeID((CFTypeRef)n) == CFNumberGetTypeID()) {
					CFNumberGetValue((CFNumberRef)n, kCFNumberFloatType, &factor);
				}
			}
			if (factor >= 0.0f && factor <= 1.0f) {
				thyme_apply_backlight_factor(factor, "BrightnessSystemInternal");
				return YES;
			}
		}
	}
	return ok;
}

static IMP
hook_objc_method(Class cls, const char *name, IMP replacement)
{
	Method method = cls != NULL ? class_getInstanceMethod(cls, sel_registerName(name)) : NULL;

	return method != NULL ? method_setImplementation(method, replacement) : NULL;
}

static void
thyme_brightness_fixes(void)
{
	int permille = 600;
	size_t length = sizeof(permille);
	Class controller = objc_getClass("BKDisplayBrightnessController");
	Class internal = objc_getClass("BrightnessSystemInternal");

	if (sysctlbyname("kern.hakios.brightness", &permille, &length, NULL, 0) == 0 &&
	    permille >= 0 && permille <= 1000) {
		thyme_brightness = (float)permille / 1000.0f;
	}
	(void)hook_objc_method(controller, "isBrightnessLevelControlAvailable",
	    (IMP)my_bk_is_brightness_available);
	orig_bk_set_brightness = (void (*)(id, SEL, float, id, unsigned long long))hook_objc_method(
	    controller, "setBrightnessLevel:reason:options:", (IMP)my_bk_set_brightness);
	orig_bsi_copy_prop = (id (*)(id, SEL, id, id))hook_objc_method(internal,
	    "copyPropertyForKey:client:", (IMP)my_bsi_copy_prop);
	orig_bsi_set_prop = (BOOL (*)(id, SEL, id, id, id))hook_objc_method(internal,
	    "setProperty:forKey:client:", (IMP)my_bsi_set_prop);
	say("hakios: THYME brightness hooks %s (initial %.2f)\n",
	    orig_bk_set_brightness && orig_bsi_copy_prop && orig_bsi_set_prop ?
	    "installed" : "INCOMPLETE", (double)thyme_brightness);
}

/* ---- backboardd: the touch screen and the buttons ---------------------------------------------- */

/* IOKit's HID event system, the part that has no public header on Darwin (prototypes checked against 20F66) */
typedef struct __IOHIDEvent *IOHIDEventRef;
typedef struct __IOHIDEventSystemClient *IOHIDEventSystemClientRef;
typedef struct __IOHIDServiceClient *IOHIDServiceClientRef;

/* IOHIDVirtualServiceClientCallbacksV2 */
struct virtual_service_callbacks {
	uint64_t version;               /* 2 */
	void (*notification)(void *target, void *refcon, IOHIDServiceClientRef service, uint32_t type, CFDictionaryRef property);
	Boolean (*setProperty)(void *target, void *refcon, IOHIDServiceClientRef service, CFStringRef key, CFTypeRef value);
	CFTypeRef (*copyProperty)(void *target, void *refcon, IOHIDServiceClientRef service, CFStringRef key);
	IOHIDEventRef (*copyEvent)(void *target, void *refcon, IOHIDServiceClientRef service, uint32_t type, IOHIDEventRef matching, uint32_t options);
	int (*setOutputEvent)(void *target, void *refcon, IOHIDServiceClientRef service, IOHIDEventRef event);
	CFTypeRef (*copyMatchingEvent)(void *target, void *refcon, IOHIDServiceClientRef service, CFDictionaryRef matching);
};

extern IOHIDEventSystemClientRef IOHIDEventSystemClientCreateWithType(CFAllocatorRef allocator, int type, CFDictionaryRef attributes);
extern void IOHIDEventSystemClientScheduleWithDispatchQueue(IOHIDEventSystemClientRef client, dispatch_queue_t queue);
extern IOHIDServiceClientRef IOHIDVirtualServiceClientCreateWithCallbacks(IOHIDEventSystemClientRef client, CFDictionaryRef attributes,
    const struct virtual_service_callbacks *callbacks, void *target, void *refcon);
extern Boolean IOHIDVirtualServiceClientRemove(IOHIDServiceClientRef service);
extern Boolean IOHIDVirtualServiceClientDispatchEvent(IOHIDServiceClientRef service, IOHIDEventRef event);
extern IOHIDEventRef IOHIDEventCreateDigitizerEvent(CFAllocatorRef allocator, uint64_t time, uint32_t transducer, uint32_t index,
    uint32_t identity, uint32_t event_mask, uint32_t button_mask, double x, double y, double z, double tip_pressure,
    double barrel_pressure, double twist, Boolean range, Boolean touch, uint32_t options);
extern IOHIDEventRef IOHIDEventCreateDigitizerFingerEvent(CFAllocatorRef allocator, uint64_t time, uint32_t index, uint32_t identity,
    uint32_t event_mask, double x, double y, double z, double tip_pressure, double twist, Boolean range, Boolean touch,
    uint32_t options);
extern IOHIDEventRef IOHIDEventCreateKeyboardEvent(CFAllocatorRef allocator, uint64_t time, uint32_t usage_page, uint32_t usage,
    Boolean down, uint32_t options);
extern IOHIDEventRef IOHIDEventCreateAccelerometerEvent(CFAllocatorRef allocator, uint64_t time, double x, double y, double z,
    uint32_t options);
extern IOHIDEventRef IOHIDEventCreateGyroEvent(CFAllocatorRef allocator, uint64_t time, double x, double y, double z,
    uint32_t options);
extern IOHIDEventRef IOHIDEventCreateCompassEvent(CFAllocatorRef allocator, uint64_t time, double x, double y, double z,
    uint32_t options);
extern IOHIDEventRef IOHIDEventCreateAmbientLightSensorEvent(CFAllocatorRef allocator, uint64_t time, uint32_t level,
    uint32_t options);
extern IOHIDEventRef IOHIDEventCreate(CFAllocatorRef allocator, uint32_t type, uint64_t time, uint32_t options);
extern IOHIDEventRef IOHIDEventCreateProximtyEvent(CFAllocatorRef allocator, uint64_t time, uint32_t detection_mask,
    uint32_t options);
extern void IOHIDEventAppendEvent(IOHIDEventRef parent, IOHIDEventRef child, uint32_t options);
extern void IOHIDEventSetIntegerValue(IOHIDEventRef event, uint32_t field, CFIndex value);
extern void IOHIDEventSetFloatValue(IOHIDEventRef event, uint32_t field, double value);

#define HID_CLIENT_SIMPLE               4       /* a client that only sends */
#define HID_CLIENT_RATE_CONTROLLED      3       /* what IOHIDEventSystemClientCreate() makes */
#define HID_PAGE_DIGITIZER              0x0d
#define HID_USAGE_TOUCH_SCREEN          0x04
#define HID_PAGE_CONSUMER               0x0c
#define HID_USAGE_CONSUMER_CONTROL      0x01
#define HID_USAGE_POWER                 0x30    /* the lock button */
#define HID_USAGE_MENU                  0x40    /* the home button */
#define HID_USAGE_VOLUME_UP             0xe9
#define HID_USAGE_VOLUME_DOWN           0xea
#define DIGITIZER_HAND                  3       /* kIOHIDDigitizerTransducerTypeHand */
#define DIGITIZER_RANGE                 0x1     /* event mask: what has changed */
#define DIGITIZER_TOUCH                 0x2
#define DIGITIZER_POSITION              0x4
#define DIGITIZER_FROM_EDGE_TIP         0x800   /* not a change: this finger came in over an edge of the screen */
#define FIELD_IS_BUILT_IN               0x4
#define FIELD_DIGITIZER_DISPLAY_INTEGRATED 0xb0019

#define HID_PAGE_APPLE_VENDOR           0xff00
#define HID_USAGE_TEMP_SENSOR           0x0005
#define HID_EVENT_TYPE_TEMPERATURE      15
#define HID_FIELD_TEMP_LEVEL            ((15u << 16) | 0u)

#define MAX_FINGERS     10

/*
 * A finger that lands this close to an edge of the screen (a fraction of the width or the height)
 * is said to have come in over that edge. Apple's touch controller tells that from the shape of
 * the contact and marks the finger's events; UIKit's screen edge recognizers (the swipe up that
 * leaves an application, the swipe back in a navigation stack, the pull down from the top) take
 * no touch that is not so marked, whatever its path. All we have is where the finger landed.
 */
#define EDGE_SIDE       (16.0 / 375)
#define EDGE_TOP        (16.0 / 812)
#define EDGE_BOTTOM     (34.0 / 812)    /* the strip below the applications' content, where the home bar is */

static struct {
	bool touching, edge;
	double x, y;
	/* the unlock gesture: down near the bottom edge, up past the middle, quickly (see send_touch) */
	uint64_t down_ns;
	double start_y;
	bool asked;
} fingers[MAX_FINGERS];

static uint64_t
now_ns(void)
{
	static mach_timebase_info_data_t timebase;
	uint64_t t;

	if (timebase.denom == 0) {
		mach_timebase_info(&timebase);
	}
	t = mach_absolute_time();
	return t * timebase.numer / timebase.denom;
}

static CFNumberRef
number(int value)
{
	return CFNumberCreate(NULL, kCFNumberIntType, &value);
}

/* A service of ours (the callbacks' refcon): what it says of itself, and whether the event server has taken it. */
struct service {
	CFMutableDictionaryRef properties;
	volatile bool opened;
	int report_interval_us;
	int thermal_kind;               /* 0 = none, 1 = SoC hottest, 2 = battery */
};

/* Dynamic ReportInterval tracking for accel (0), gyro (1), mag (2). */
static struct service *sensor_meta[3];

/* The properties of a service of ours; the event server asks for them one at a time. */
static CFTypeRef
service_copy_property(__unused void *target, void *refcon, __unused IOHIDServiceClientRef service, CFStringRef key)
{
	static CFMutableSetRef asked;
	CFTypeRef value = CFDictionaryGetValue(((struct service *)refcon)->properties, key);

	if (asked == NULL) {
		asked = CFSetCreateMutable(NULL, 0, &kCFTypeSetCallBacks);
	}
	if (value == NULL && !CFSetContainsValue(asked, key) && CFSetGetCount(asked) < 40) {
		char name[96] = "?";

		CFSetAddValue(asked, key);
		CFStringGetCString(key, name, sizeof(name), kCFStringEncodingUTF8);
		say("hakios: input: the event server asks for property \"%s\", which we do not have\n", name);
	}
	return value ? CFRetain(value) : NULL;
}

/*
 * What the window server last asked of the touch screen ("TouchDetectionMode"), in the low
 * byte: 1 = report touches; TOUCH_MODE_WAKE while the display is off and a tap is to wake it
 * -- which Apple's multitouch controller then does on its own; TOUCH_MODE_OFF = nothing at
 * all. (Seen: 0xff and 0xfe during the boot, 0x1 with the display on, 0x1fe after the lock
 * button.)
 */
#define TOUCH_MODE_WAKE         0xfe
#define TOUCH_MODE_OFF          0xff
static volatile int touch_mode;

/* What the event server tells a service of ours: said once per name, to learn what there is. */
static Boolean
service_set_property(__unused void *target, void *refcon, __unused IOHIDServiceClientRef service, CFStringRef key,
    CFTypeRef value)
{
	static CFMutableSetRef told;
	char name[96] = "?", text[160] = "?";
	CFStringRef description;

	/* the last thing the event server does when it opens a service; see make_service() */
	if (key != NULL && value != NULL && CFEqual(key, CFSTR("DeviceOpenedByEventSystem")) &&
	    CFGetTypeID(value) == CFBooleanGetTypeID() && CFBooleanGetValue(value)) {
		((struct service *)refcon)->opened = true;
	}
	if (key != NULL && value != NULL && CFEqual(key, CFSTR("ReportInterval")) && CFGetTypeID(value) == CFNumberGetTypeID()) {
		int ri = 0;

		if (CFNumberGetValue(value, kCFNumberIntType, &ri)) {
			__atomic_store_n(&((struct service *)refcon)->report_interval_us, ri, __ATOMIC_RELEASE);
		}
	}
	if (key != NULL && value != NULL && CFEqual(key, CFSTR("TouchDetectionMode")) && CFGetTypeID(value) == CFNumberGetTypeID()) {
		int mode = 0;

		CFNumberGetValue(value, kCFNumberIntType, &mode);
		if (mode != touch_mode) {
			say("hakios: input: touch detection mode %#x\n", mode);
		}
		touch_mode = mode;
	}
	if (told == NULL) {
		told = CFSetCreateMutable(NULL, 0, &kCFTypeSetCallBacks);
	}
	if (key != NULL && !CFSetContainsValue(told, key) && CFSetGetCount(told) < 24) {
		CFSetAddValue(told, key);
		CFStringGetCString(key, name, sizeof(name), kCFStringEncodingUTF8);
		description = value ? CFCopyDescription(value) : NULL;
		if (description != NULL) {
			CFStringGetCString(description, text, sizeof(text), kCFStringEncodingUTF8);
			CFRelease(description);
		}
		say("hakios: input: the event server sets \"%s\" = %s\n", name, text);
	}
	return true;
}

static void
service_notification(__unused void *target, __unused void *refcon, __unused IOHIDServiceClientRef service,
    __unused uint32_t type, __unused CFDictionaryRef property)
{
}

static IOHIDEventRef
service_copy_event(__unused void *target, void *refcon, __unused IOHIDServiceClientRef service, uint32_t type,
    __unused IOHIDEventRef matching, __unused uint32_t options)
{
	struct service *svc = (struct service *)refcon;
	double temp_c = 0.0;
	bool valid = false;

	if (svc == NULL || svc->thermal_kind == 0 || type != HID_EVENT_TYPE_TEMPERATURE) {
		return NULL;
	}
	if (svc->thermal_kind == 1) {
		int dc = 0;
		size_t sz = sizeof(dc);

		if (sysctlbyname("kern.hakios.thermal_hottest", &dc, &sz, NULL, 0) == 0 &&
		    dc > -1000 && dc < 2000) {
			temp_c = (double)dc / 10.0;
			valid = true;
		}
	} else if (svc->thermal_kind == 2) {
		char buf[4096];
		size_t sz = sizeof(buf) - 1;

		if (sysctlbyname("kern.hakios.thermal", buf, &sz, NULL, 0) == 0 && sz > 0) {
			buf[sz < sizeof(buf) ? sz : sizeof(buf) - 1] = '\0';
			const char *p = strstr(buf, ", battery ");

			if (p != NULL) {
				char *end = NULL;
				double val = strtod(p + 10, &end);

				if (end != p + 10 && val > -50.0 && val < 120.0) {
					temp_c = val;
					valid = true;
				}
			}
		}
	}
	if (!valid) {
		return NULL;
	}
	IOHIDEventRef ev = IOHIDEventCreate(NULL, HID_EVENT_TYPE_TEMPERATURE, mach_absolute_time(), 0);
	if (ev != NULL) {
		IOHIDEventSetFloatValue(ev, HID_FIELD_TEMP_LEVEL, temp_c);
		IOHIDEventSetIntegerValue(ev, FIELD_IS_BUILT_IN, 1);
	}
	return ev;
}

static const struct virtual_service_callbacks service_callbacks = {
	.version = 2, .notification = service_notification, .setProperty = service_set_property,
	.copyProperty = service_copy_property, .copyEvent = service_copy_event,
};

/*
 * A HID service of ours inside the event server: built in, with one usage.
 *
 * The event server is this very program, and it is still starting. A client that reaches it at
 * the wrong moment of that (backboardd's "HID system open ... start": the connection is made
 * and then replaced, "IOHIDEventSystemServer died. Reestablishing connection.") is left with a
 * service the server cannot talk to and never opens -- and a touch screen that backboardd waits
 * for in vain ("still waiting for a main screen digitizer"). When that moment comes depends on
 * how fast the machine is and on how many processors it has, so no fixed delay avoids it:
 * the service is made again until the server has opened it.
 */
static IOHIDServiceClientRef
make_service_ext(IOHIDEventSystemClientRef client, const char *product, int page, int usage, bool display,
    int location_id, int thermal_kind)
{
	struct service *made = calloc(1, sizeof(*made));
	IOHIDServiceClientRef service = NULL;
	CFMutableDictionaryRef properties = CFDictionaryCreateMutable(NULL, 0, &kCFTypeDictionaryKeyCallBacks,
	    &kCFTypeDictionaryValueCallBacks);
	CFMutableDictionaryRef pair = CFDictionaryCreateMutable(NULL, 0, &kCFTypeDictionaryKeyCallBacks,
	    &kCFTypeDictionaryValueCallBacks);
	CFStringRef name = CFStringCreateWithCString(NULL, product, kCFStringEncodingUTF8);
	CFNumberRef page_number = number(page), usage_number = number(usage), zero = number(0);
	CFArrayRef pairs;

	CFDictionarySetValue(pair, CFSTR("DeviceUsagePage"), page_number);
	CFDictionarySetValue(pair, CFSTR("DeviceUsage"), usage_number);
	pairs = CFArrayCreate(NULL, (const void **)&pair, 1, &kCFTypeArrayCallBacks);
	CFDictionarySetValue(properties, CFSTR("PrimaryUsagePage"), page_number);
	CFDictionarySetValue(properties, CFSTR("PrimaryUsage"), usage_number);
	CFDictionarySetValue(properties, CFSTR("DeviceUsagePage"), page_number);
	CFDictionarySetValue(properties, CFSTR("DeviceUsage"), usage_number);
	CFDictionarySetValue(properties, CFSTR("DeviceUsagePairs"), pairs);
	CFDictionarySetValue(properties, CFSTR("Built-In"), kCFBooleanTrue);
	CFDictionarySetValue(properties, CFSTR("Transport"), CFSTR("SPI"));
	CFDictionarySetValue(properties, CFSTR("Manufacturer"), CFSTR("redwood"));
	CFDictionarySetValue(properties, CFSTR("Product"), name);
	CFDictionarySetValue(properties, CFSTR("VendorID"), zero);
	CFDictionarySetValue(properties, CFSTR("ProductID"), zero);
	if (location_id != 0) {
		CFNumberRef loc = number(location_id);

		if (loc != NULL) {
			CFDictionarySetValue(properties, CFSTR("LocationID"), loc);
			CFRelease(loc);
		}
	}
	if (display) {
		CFDictionarySetValue(properties, CFSTR("DisplayIntegrated"), kCFBooleanTrue);
	}
	if (page == 0xff00 && (usage == 0x0003 || usage == 0x0009 || usage == 0x000a)) {
		int interval_us = (usage == 0x000a) ? 20000 : 5000;
		CFNumberRef ri = number(interval_us);

		if (ri != NULL) {
			CFDictionarySetValue(properties, CFSTR("ReportInterval"), ri);
			CFRelease(ri);
		}
		if (usage == 0x0003) {
			sensor_meta[0] = made;
		} else if (usage == 0x0009) {
			sensor_meta[1] = made;
		} else if (usage == 0x000a) {
			sensor_meta[2] = made;
		}
	}
	/* the dictionary stays: it is what service_copy_property() answers from */
	made->properties = properties;
	made->report_interval_us = 0;
	made->thermal_kind = thermal_kind;
	for (int attempt = 1; attempt <= 20; attempt++) {
		made->opened = false;
		service = IOHIDVirtualServiceClientCreateWithCallbacks(client, properties, &service_callbacks, NULL, made);
		if (service == NULL) {
			break;
		}
		for (int tenths = 0; tenths < 20 && !made->opened; tenths++) {
			usleep(100000);
		}
		if (made->opened) {
			break;
		}
		say("hakios: input: the event server has not opened \"%s\" (attempt %d): making it again\n", product, attempt);
		IOHIDVirtualServiceClientRemove(service);
		CFRelease(service);
		service = NULL;
	}
	return service;
}

static IOHIDServiceClientRef
make_service(IOHIDEventSystemClientRef client, const char *product, int page, int usage, bool display)
{
	return make_service_ext(client, product, page, usage, display, 0, 0);
}

static IOHIDServiceClientRef
make_thermal_service(IOHIDEventSystemClientRef client, const char *product, int location_id, int thermal_kind)
{
	return make_service_ext(client, product, HID_PAGE_APPLE_VENDOR, HID_USAGE_TEMP_SENSOR, false,
	    location_id, thermal_kind);
}

/* One frame of the touch screen: the hand, and under it every finger that is down or has just lifted. */
static void
send_touch(IOHIDServiceClientRef screen, const struct hakios_touch *t)
{
	uint32_t change = t->type == HAKIOS_TOUCH_MOVE ? DIGITIZER_POSITION : DIGITIZER_RANGE | DIGITIZER_TOUCH;
	IOHIDEventRef hand, finger;
	bool any = false;
	unsigned f = t->finger;

	if (f >= MAX_FINGERS || (t->type != HAKIOS_TOUCH_DOWN && !fingers[f].touching)) {
		return;
	}
	fingers[f].touching = t->type != HAKIOS_TOUCH_UP;
	fingers[f].x = t->x / 65535.0;
	fingers[f].y = t->y / 65535.0;
	if (t->type == HAKIOS_TOUCH_DOWN) {
		fingers[f].edge = fingers[f].x < EDGE_SIDE || fingers[f].x > 1 - EDGE_SIDE || fingers[f].y < EDGE_TOP ||
		    fingers[f].y > 1 - EDGE_BOTTOM;
		fingers[f].down_ns = now_ns();
		fingers[f].start_y = fingers[f].y;
		fingers[f].asked = false;
	} else if ((t->type == HAKIOS_TOUCH_MOVE || t->type == HAKIOS_TOUCH_UP) && !fingers[f].asked &&
	    fingers[f].start_y > 0.96 && fingers[f].y < 0.6 && now_ns() - fingers[f].down_ns < 700 * 1000000ULL) {
		/*
		 * The lock screen's own swipe-up does not fire on this build (the cover
		 * sheet takes no touch gesture), so the gesture is recognized here and
		 * the injector in SpringBoard is asked to unlock (inject_sb.c's
		 * unlock(), through com.hakios.unlock). A bottom-edge down that comes
		 * up past the middle within 700 ms is that swipe, wherever it is used.
		 */
		fingers[f].asked = true;
		notify_post("com.hakios.unlock");
		say("hakios: input: a swipe up from the bottom edge: the unlock asked for\n");
	}
	for (unsigned i = 0; i < MAX_FINGERS; i++) {
		any |= fingers[i].touching;
	}

	hand = IOHIDEventCreateDigitizerEvent(NULL, t->time, DIGITIZER_HAND, 0, 0, change & ~DIGITIZER_RANGE, 0, fingers[f].x,
	    fingers[f].y, 0, 0, 0, 0, any, any, 0);
	IOHIDEventSetIntegerValue(hand, FIELD_DIGITIZER_DISPLAY_INTEGRATED, 1);
	IOHIDEventSetIntegerValue(hand, FIELD_IS_BUILT_IN, 1);
	for (unsigned i = 0; i < MAX_FINGERS; i++) {
		if (!fingers[i].touching && i != f) {
			continue;
		}
		finger = IOHIDEventCreateDigitizerFingerEvent(NULL, t->time, i + 1, i + 2,
		    (i == f ? change : 0) | (fingers[i].edge ? DIGITIZER_FROM_EDGE_TIP : 0), fingers[i].x, fingers[i].y, 0,
		    fingers[i].touching ? 1.0 : 0.0, 0, fingers[i].touching, fingers[i].touching, 0);
		IOHIDEventSetIntegerValue(finger, FIELD_DIGITIZER_DISPLAY_INTEGRATED, 1);
		IOHIDEventAppendEvent(hand, finger, 0);
		CFRelease(finger);
	}
	IOHIDVirtualServiceClientDispatchEvent(screen, hand);
	CFRelease(hand);
}

/*
 * Whether the side button is held right now, for our code in SpringBoard (inject_sb.c,
 * lock_long_press()): kept as the state of a Darwin notification, 2 = held, 1 = released
 * (0, what a name nobody has set says, = not known), and set before the event is sent.
 */
static void
publish_lock_button(bool down)
{
	static int token = NOTIFY_TOKEN_INVALID;

	if (token == NOTIFY_TOKEN_INVALID && notify_register_check("com.hakios.button.lock", &token) != NOTIFY_STATUS_OK) {
		token = NOTIFY_TOKEN_INVALID;
		return;
	}
	notify_set_state(token, down ? 2 : 1);
}

static void
send_button(IOHIDServiceClientRef buttons, const struct hakios_touch *t)
{
	uint32_t usage = t->finger == HAKIOS_BUTTON_LOCK ? HID_USAGE_POWER : t->finger == HAKIOS_BUTTON_HOME ? HID_USAGE_MENU :
	    t->finger == HAKIOS_BUTTON_VOLUME_UP ? HID_USAGE_VOLUME_UP : t->finger == HAKIOS_BUTTON_VOLUME_DOWN ?
	    HID_USAGE_VOLUME_DOWN : 0;
	IOHIDEventRef event;

	if (usage == 0) {
		return;
	}
	if (t->finger == HAKIOS_BUTTON_LOCK) {
		publish_lock_button(t->type == HAKIOS_BUTTON_DOWN);
	}
	event = IOHIDEventCreateKeyboardEvent(NULL, t->time, HID_PAGE_CONSUMER, usage, t->type == HAKIOS_BUTTON_DOWN, 0);
	IOHIDEventSetIntegerValue(event, FIELD_IS_BUILT_IN, 1);
	IOHIDVirtualServiceClientDispatchEvent(buttons, event);
	CFRelease(event);
}

/*
 * Boot-arg touch_lat=1: a line for every touch sample, "tl: i TYPE posted US read US sent US" -- when
 * the kernel stamped it, when this thread had it, when the event system had the event -- in
 * microseconds of mach_absolute_time, the kernel's own time (tools/latency.py).
 */
static bool touch_latency;
static mach_timebase_info_data_t timebase;

static uint64_t
micros(uint64_t absolute)
{
	return absolute * timebase.numer / timebase.denom / 1000;
}

struct hakios_sensor_state {
	uint32_t version;
	uint32_t flags;
	uint64_t accel_seq;
	int32_t  accel_mmps2[3];
	uint32_t accel_pad;
	uint64_t als_seq;
	int32_t  als_mlux;
	int32_t  als_raw;
	uint64_t prox_seq;
	uint32_t prox_near;
	uint32_t prox_raw;
	uint64_t gyro_seq;
	int32_t  gyro_mradps[3];
	uint32_t gyro_pad;
	uint64_t mag_seq;
	int32_t  mag_mut[3];
	uint32_t mag_pad;
	uint64_t pressure_seq;
	int32_t  pressure_mhpa;
	uint32_t pressure_pad;
	uint64_t rear_als_seq;
	int32_t  rear_als_mlux;
	int32_t  rear_als_raw;
	uint64_t step_seq;
	uint32_t step_count;
	uint32_t step_pad;
	uint64_t orient_seq;
	int32_t  orient_state;
	uint32_t orient_pad;
};

static uint64_t
monotonic_us(void)
{
	return clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / 1000ull;
}

static void *
sensor_thread(void *arg)
{
	IOHIDEventSystemClientRef client = (IOHIDEventSystemClientRef)arg;
	IOHIDServiceClientRef accel_svc = NULL, als_svc = NULL, prox_svc = NULL, gyro_svc = NULL, mag_svc = NULL;
	uint64_t last_accel = 0, last_als = 0, last_prox = 0, last_gyro = 0, last_mag = 0, last_press = 0;
	uint64_t last_rear_als = 0, last_step = 0, last_orient = 0;
	uint64_t last_accel_us = 0, last_gyro_us = 0, last_mag_us = 0;
	unsigned accel_logged = 0, als_logged = 0, prox_logged = 0, gyro_logged = 0, mag_logged = 0, press_logged = 0;
	unsigned rear_als_logged = 0, step_logged = 0, orient_logged = 0;
	bool sensor_dyn = false, thermal_hid = false;

	/* Boot-arg sensor_dyn=1: throttle idle SLPI HID sensor polling/dispatch using ReportInterval (default 0). */
	/* Boot-arg thermal_hid=1: expose virtual HID temperature sensors for SoC and battery (default 0). */
	{
		char arguments[1024] = "";
		size_t arg_size = sizeof(arguments) - 1;

		if (sysctlbyname("kern.bootargs", arguments, &arg_size, NULL, 0) == 0) {
			sensor_dyn = strstr(arguments, "sensor_dyn=1") != NULL;
			thermal_hid = strstr(arguments, "thermal_hid=1") != NULL;
		}
		if (sensor_dyn) {
			say("hakios: sensor: sensor_dyn=1 enabled (dynamic ReportInterval throttling)\n");
		}
		if (thermal_hid) {
			IOHIDServiceClientRef soc_svc = make_thermal_service(client, "HakiOS SoC Thermal", 0x54485301, 1);
			IOHIDServiceClientRef batt_svc = make_thermal_service(client, "HakiOS Battery Thermal", 0x54484202, 2);

			say("hakios: sensor: thermal HID services soc=%p batt=%p\n", (void *)soc_svc, (void *)batt_svc);
		}
	}

	pthread_setname_np("redwood sensors");
	for (;;) {
		struct hakios_sensor_state st;
		size_t sz = sizeof(st);
		int accel_iv = 4000, gyro_iv = 4000, mag_iv = 10000;
		uint32_t poll_us = 4000;
		uint64_t now_us = 0;

		if (sensor_dyn) {
			int ri_accel = sensor_meta[0] ? __atomic_load_n(&sensor_meta[0]->report_interval_us, __ATOMIC_ACQUIRE) : 0;
			int ri_gyro = sensor_meta[1] ? __atomic_load_n(&sensor_meta[1]->report_interval_us, __ATOMIC_ACQUIRE) : 0;
			int ri_mag = sensor_meta[2] ? __atomic_load_n(&sensor_meta[2]->report_interval_us, __ATOMIC_ACQUIRE) : 0;
			int tm = touch_mode & 0xff;
			bool screen_off = (tm == TOUCH_MODE_WAKE || tm == TOUCH_MODE_OFF);

			if (ri_accel > 0) {
				accel_iv = ri_accel < 4000 ? 4000 : (ri_accel > 200000 ? 200000 : ri_accel);
			} else {
				accel_iv = screen_off ? 0 : 200000;
			}
			if (ri_gyro > 0) {
				gyro_iv = ri_gyro < 4000 ? 4000 : (ri_gyro > 200000 ? 200000 : ri_gyro);
			} else {
				gyro_iv = 0;
			}
			if (ri_mag > 0) {
				mag_iv = ri_mag < 10000 ? 10000 : (ri_mag > 200000 ? 200000 : ri_mag);
			} else {
				mag_iv = 0;
			}
			poll_us = 100000;
			if (ri_accel > 0 && (uint32_t)accel_iv < poll_us) poll_us = (uint32_t)accel_iv;
			if (ri_gyro > 0 && (uint32_t)gyro_iv < poll_us) poll_us = (uint32_t)gyro_iv;
			if (ri_mag > 0 && (uint32_t)mag_iv < poll_us) poll_us = (uint32_t)mag_iv;
			if (poll_us < 4000) poll_us = 4000;
			if (poll_us > 100000) poll_us = 100000;
			now_us = monotonic_us();
		}

		if (sysctlbyname("kern.hakios.sensor_state", &st, &sz, NULL, 0) != 0 || sz != sizeof(st) ||
		    st.version != 3 || st.flags == 0) {
			usleep(250000);
			continue;
		}
		if ((st.flags & 1u) && accel_svc == NULL) {
			accel_svc = make_service(client, "HakiOS accelerometer", 0xff00, 0x0003, false);
			say("hakios: sensor: accelerometer HID service %p\n", (void *)accel_svc);
		}
		if ((st.flags & 2u) && als_svc == NULL) {
			als_svc = make_service(client, "HakiOS ambient light", 0xff00, 0x0004, false);
			say("hakios: sensor: ambient_light HID service %p\n", (void *)als_svc);
		}
		if ((st.flags & 4u) && prox_svc == NULL) {
			prox_svc = make_service(client, "HakiOS proximity", 0xff00, 0x000c, false);
			say("hakios: sensor: proximity HID service %p\n", (void *)prox_svc);
		}
		if ((st.flags & 8u) && gyro_svc == NULL) {
			gyro_svc = make_service(client, "HakiOS gyroscope", 0xff00, 0x0009, false);
			say("hakios: sensor: gyroscope HID service %p\n", (void *)gyro_svc);
		}
		if ((st.flags & 16u) && mag_svc == NULL) {
			mag_svc = make_service(client, "HakiOS magnetometer", 0xff00, 0x000a, false);
			say("hakios: sensor: magnetometer HID service %p\n", (void *)mag_svc);
		}
		if (accel_svc != NULL && st.accel_seq != last_accel &&
		    (!sensor_dyn || (accel_iv > 0 && now_us - last_accel_us >= (uint64_t)accel_iv))) {
			/* Convert m/s^2 (milli-units) to g in Apple HID frame (flat face-up = -1g on Z). */
			double gx = (double)st.accel_mmps2[0] / -9806.65;
			double gy = (double)st.accel_mmps2[1] / -9806.65;
			double gz = (double)st.accel_mmps2[2] / -9806.65;
			IOHIDEventRef ev = IOHIDEventCreateAccelerometerEvent(NULL, mach_absolute_time(), gx, gy, gz, 0);

			if (ev != NULL) {
				IOHIDEventSetIntegerValue(ev, FIELD_IS_BUILT_IN, 1);
				Boolean ok = IOHIDVirtualServiceClientDispatchEvent(accel_svc, ev);
				CFRelease(ev);
				if (accel_logged < 5) {
					accel_logged++;
					say("hakios: sensor: accel HID #%llu ok=%d g=(%.3f, %.3f, %.3f)\n",
					    (unsigned long long)st.accel_seq, ok ? 1 : 0, gx, gy, gz);
				}
			}
			last_accel = st.accel_seq;
			last_accel_us = now_us;
		}
		if (gyro_svc != NULL && st.gyro_seq != last_gyro &&
		    (!sensor_dyn || (gyro_iv > 0 && now_us - last_gyro_us >= (uint64_t)gyro_iv))) {
			/* Convert milli-rad/s to deg/s for Apple IOHIDEventCreateGyroEvent. */
			double dx = (double)st.gyro_mradps[0] * 0.0572957795;
			double dy = (double)st.gyro_mradps[1] * 0.0572957795;
			double dz = (double)st.gyro_mradps[2] * 0.0572957795;
			IOHIDEventRef ev = IOHIDEventCreateGyroEvent(NULL, mach_absolute_time(), dx, dy, dz, 0);

			if (ev != NULL) {
				IOHIDEventSetIntegerValue(ev, FIELD_IS_BUILT_IN, 1);
				Boolean ok = IOHIDVirtualServiceClientDispatchEvent(gyro_svc, ev);
				CFRelease(ev);
				if (gyro_logged < 5) {
					gyro_logged++;
					say("hakios: sensor: gyro HID #%llu ok=%d dps=(%.3f, %.3f, %.3f)\n",
					    (unsigned long long)st.gyro_seq, ok ? 1 : 0, dx, dy, dz);
				}
			}
			last_gyro = st.gyro_seq;
			last_gyro_us = now_us;
		}
		if (mag_svc != NULL && st.mag_seq != last_mag &&
		    (!sensor_dyn || (mag_iv > 0 && now_us - last_mag_us >= (uint64_t)mag_iv))) {
			double ux = (double)st.mag_mut[0] / 1000.0;
			double uy = (double)st.mag_mut[1] / 1000.0;
			double uz = (double)st.mag_mut[2] / 1000.0;
			IOHIDEventRef ev = IOHIDEventCreateCompassEvent(NULL, mach_absolute_time(), ux, uy, uz, 0);

			if (ev != NULL) {
				IOHIDEventSetIntegerValue(ev, FIELD_IS_BUILT_IN, 1);
				Boolean ok = IOHIDVirtualServiceClientDispatchEvent(mag_svc, ev);
				CFRelease(ev);
				if (mag_logged < 5) {
					mag_logged++;
					say("hakios: sensor: mag HID #%llu ok=%d uT=(%.2f, %.2f, %.2f)\n",
					    (unsigned long long)st.mag_seq, ok ? 1 : 0, ux, uy, uz);
				}
			}
			last_mag = st.mag_seq;
			last_mag_us = now_us;
		}
		if (als_svc != NULL && st.als_seq != last_als) {
			uint32_t lux = st.als_mlux > 0 ? (uint32_t)(st.als_mlux / 1000) : 0;
			IOHIDEventRef ev = IOHIDEventCreateAmbientLightSensorEvent(NULL, mach_absolute_time(), lux, 0);

			if (ev != NULL) {
				IOHIDEventSetIntegerValue(ev, FIELD_IS_BUILT_IN, 1);
				IOHIDEventSetIntegerValue(ev, (12u << 16) | 1u, st.als_raw);
				Boolean ok = IOHIDVirtualServiceClientDispatchEvent(als_svc, ev);
				CFRelease(ev);
				if (als_logged < 5) {
					als_logged++;
					say("hakios: sensor: als HID #%llu ok=%d lux=%u (mlux=%d raw=%d)\n",
					    (unsigned long long)st.als_seq, ok ? 1 : 0, lux, st.als_mlux, st.als_raw);
				}
			}
			last_als = st.als_seq;
		}
		if (prox_svc != NULL && st.prox_seq != last_prox) {
			uint32_t mask = st.prox_near ? 0x40u : 0u;
			IOHIDEventRef ev = IOHIDEventCreateProximtyEvent(NULL, mach_absolute_time(), mask, 0);

			if (ev != NULL) {
				IOHIDEventSetIntegerValue(ev, FIELD_IS_BUILT_IN, 1);
				Boolean ok = IOHIDVirtualServiceClientDispatchEvent(prox_svc, ev);
				CFRelease(ev);
				if (prox_logged < 5) {
					prox_logged++;
					say("hakios: sensor: prox HID #%llu ok=%d near=%u raw=%u\n",
					    (unsigned long long)st.prox_seq, ok ? 1 : 0, st.prox_near, st.prox_raw);
				}
			}
			last_prox = st.prox_seq;
		}
		if ((st.flags & 32u) && st.pressure_seq != last_press) {
			if (press_logged < 5) {
				press_logged++;
				say("hakios: sensor: barometer #%llu hPa=%.2f\n",
				    (unsigned long long)st.pressure_seq, (double)st.pressure_mhpa / 1000.0);
			}
			last_press = st.pressure_seq;
		}
		if ((st.flags & 64u) && st.rear_als_seq != last_rear_als) {
			if (rear_als_logged < 5) {
				rear_als_logged++;
				say("hakios: sensor: rear_als #%llu lux=%d (mlux=%d raw=%d)\n",
				    (unsigned long long)st.rear_als_seq, st.rear_als_mlux / 1000,
				    st.rear_als_mlux, st.rear_als_raw);
			}
			last_rear_als = st.rear_als_seq;
		}
		if ((st.flags & 128u) && st.step_seq != last_step) {
			if (step_logged < 5) {
				step_logged++;
				say("hakios: sensor: pedometer #%llu steps=%u\n",
				    (unsigned long long)st.step_seq, st.step_count);
			}
			last_step = st.step_seq;
		}
		if ((st.flags & 256u) && st.orient_seq != last_orient) {
			if (orient_logged < 5) {
				orient_logged++;
				say("hakios: sensor: device_orient #%llu state=%d\n",
				    (unsigned long long)st.orient_seq, st.orient_state);
			}
			last_orient = st.orient_seq;
		}
		usleep(sensor_dyn ? poll_us : 4000);
	}
	return NULL;
}

static void *
input_thread(__unused void *arg)
{
	static const int types[] = { HID_CLIENT_SIMPLE, HID_CLIENT_RATE_CONTROLLED };
	IOHIDEventSystemClientRef client = NULL;
	IOHIDServiceClientRef screen = NULL, buttons = NULL;
	struct hakios_touch t;
	unsigned count = 0, waking = 0;         /* waking: the fingers whose touch went into waking the display */
	int device;

	pthread_setname_np("redwood input");
	{
		char arguments[1024] = "";
		size_t size = sizeof(arguments) - 1;

		if (sysctlbyname("kern.bootargs", arguments, &size, NULL, 0) == 0) {
			touch_latency = strstr(arguments, "touch_lat=1") != NULL;
		}
		mach_timebase_info(&timebase);
	}
	device = open(HAKIOS_TOUCH_DEVICE, O_RDONLY);
	if (device < 0) {
		say("hakios: input: %s: %s\n", HAKIOS_TOUCH_DEVICE, strerror(errno));
		return NULL;
	}
	sleep(3);                       /* let backboardd get as far as starting its event server */
	for (unsigned i = 0; screen == NULL && i < sizeof(types) / sizeof(types[0]); i++) {
		/* this waits until the server (this very program) answers */
		client = IOHIDEventSystemClientCreateWithType(NULL, types[i], NULL);
		if (client == NULL) {
			say("hakios: input: no HID client of type %d\n", types[i]);
			continue;
		}
		IOHIDEventSystemClientScheduleWithDispatchQueue(client, dispatch_queue_create("redwood.input", NULL));
		screen = make_service(client, "HakiOS touch screen", HID_PAGE_DIGITIZER, HID_USAGE_TOUCH_SCREEN, true);
		if (screen == NULL) {
			say("hakios: input: a HID client of type %d may not create services\n", types[i]);
		}
	}
	if (screen != NULL) {
		buttons = make_service(client, "HakiOS buttons", HID_PAGE_CONSUMER, HID_USAGE_CONSUMER_CONTROL, false);
	}
	say("hakios: input: touch screen service %p, buttons %p\n", (void *)screen, (void *)buttons);
	dispatch_semaphore_signal(input_services_made); /* see wait_for_als_arrival() */
	if (client != NULL) {
		pthread_t sthread;

		if (pthread_create(&sthread, NULL, sensor_thread, client) == 0) {
			pthread_detach(sthread);
		}
	}
	if (screen == NULL) {
		return NULL;
	}

	while (read(device, &t, sizeof(t)) == (ssize_t)sizeof(t)) {
		uint64_t read_at = mach_absolute_time();

		if (count++ < 4) {
			say("hakios: input: sample type %u finger %u at %u %u\n", t.type, t.finger, t.x, t.y);
		}
		if (t.type > HAKIOS_TOUCH_UP) {
			if (buttons != NULL) {
				send_button(buttons, &t);
			}
		} else if (t.type == HAKIOS_TOUCH_DOWN && (touch_mode & 0xff) == TOUCH_MODE_WAKE && buttons != NULL) {
			/*
			 * The display is off and a tap is to wake it. The lock button is what wakes it here:
			 * press it for the finger, and keep the rest of this touch to ourselves.
			 */
			struct hakios_touch press = { .time = t.time, .type = HAKIOS_BUTTON_DOWN, .finger = HAKIOS_BUTTON_LOCK };

			send_button(buttons, &press);
			press.type = HAKIOS_BUTTON_UP;
			send_button(buttons, &press);
			waking |= 1u << (t.finger & 31);
		} else if (waking & (1u << (t.finger & 31))) {
			if (t.type == HAKIOS_TOUCH_UP) {
				waking &= ~(1u << (t.finger & 31));
			}
		} else {
			send_touch(screen, &t);
			if (touch_latency) {
				say("tl: i %u posted %llu read %llu sent %llu\n", t.type, micros(t.time), micros(read_at),
				    micros(mach_absolute_time()));
			}
		}
	}
	say("hakios: input: %s: %s\n", HAKIOS_TOUCH_DEVICE, strerror(errno));
	return NULL;
}

static void
input_start(void)
{
	pthread_t thread;

	input_services_made = dispatch_semaphore_create(0);
	if (pthread_create(&thread, NULL, input_thread, NULL) == 0) {
		pthread_detach(thread);
	}
}

/* ---- containermanagerd ---------------------------------------------------------------------------- */

static BOOL
personas_are_supported(__unused id self, __unused SEL selector)
{
	return NO;
}

static void
container_manager_fixes(void)
{
	Class cls = objc_getClass("MCMUserIdentityCache");
	Method method = cls ? class_getClassMethod(cls, sel_registerName("personasAreSupported")) : NULL;
	IMP original = method ? method_getImplementation(method) : NULL;
	char bootargs[1024];
	size_t bootargs_size = sizeof(bootargs);

	/* personas=1: rc.launchd has made the personas, so let the container
	 * manager use them instead of answering "not supported". */
	if (sysctlbyname("kern.bootargs", bootargs, &bootargs_size, NULL, 0) == 0 &&
	    strstr(bootargs, "personas=1") != NULL) {
		say("hakios: container manager: personas left on (personas=1)\n");
		return;
	}
	if (original == NULL || (uintptr_t)original != 0x1c3ea6298UL + slide) {
		say("hakios: +[MCMUserIdentityCache personasAreSupported]: found %#lx, not what was expected; left alone\n",
		    original ? (uintptr_t)original - slide : 0);
		return;
	}
	method_setImplementation(method, (IMP)personas_are_supported);
	say("hakios: container manager: no personas\n");
}

/* ---- fileproviderd -------------------------------------------------------------------------------- */

static BOOL (*orig_fpd_is_eligible_for_fpfs)(id, SEL, const struct statfs *);
static id (*orig_fpd_persona_from_record)(id, SEL, id);
static id (*orig_um_gen_restore_persona)(id, SEL, id);

static BOOL
my_fpd_is_eligible_for_fpfs(id self, SEL selector, const struct statfs *sf)
{
	if (orig_fpd_is_eligible_for_fpfs != NULL && orig_fpd_is_eligible_for_fpfs(self, selector, sf)) {
		return YES;
	}
	if (sf != NULL &&
	    (sf->f_flags & MNT_RDONLY) == 0 &&
	    (sf->f_flags & MNT_LOCAL) != 0 &&
	    strcmp(sf->f_fstypename, "hfs") == 0) {
		return YES;
	}
	return NO;
}

static id
my_fpd_persona_from_record(id self, SEL selector, id record)
{
	id res = orig_fpd_persona_from_record ? orig_fpd_persona_from_record(self, selector, record) : NULL;
	Class um_cls;
	id um, cur;

	if (res != NULL) {
		return res;
	}
	um_cls = objc_getClass("UMUserManager");
	if (um_cls == Nil) {
		return NULL;
	}
	um = ((id (*)(id, SEL))objc_msgSend)(um_cls, sel_registerName("sharedManager"));
	cur = um ? ((id (*)(id, SEL))objc_msgSend)(um, sel_registerName("currentPersona")) : NULL;
	return cur ? ((id (*)(id, SEL))objc_msgSend)(cur, sel_registerName("userPersonaUniqueString")) : NULL;
}

static id
my_um_gen_restore_persona(id self, SEL selector, id unique)
{
	if (unique != NULL) {
		id cur = ((id (*)(id, SEL))objc_msgSend)(self, sel_registerName("userPersonaUniqueString"));
		if (cur != NULL && ((BOOL (*)(id, SEL, id))objc_msgSend)(cur, sel_registerName("isEqualToString:"), unique)) {
			return NULL;
		}
	}
	return orig_um_gen_restore_persona ? orig_um_gen_restore_persona(self, selector, unique) : NULL;
}

static void
fileprovider_fixes(void)
{
	Class cls = objc_getClass("FPDVolume");
	Class desc_cls, um_persona_cls;
	Method method;

	if (cls == Nil) {
		dlopen("/System/Library/PrivateFrameworks/FileProviderDaemon.framework/FileProviderDaemon", RTLD_NOW);
		cls = objc_getClass("FPDVolume");
	}
	method = cls ? class_getInstanceMethod(cls, sel_registerName("isEligibleForFPFS:")) : NULL;
	if (method != NULL) {
		orig_fpd_is_eligible_for_fpfs = (BOOL (*)(id, SEL, const struct statfs *))
		    method_setImplementation(method, (IMP)my_fpd_is_eligible_for_fpfs);
		say("hakios: fileproviderd: allowing local rw hfs volume in -[FPDVolume isEligibleForFPFS:]\n");
	} else {
		say("hakios: fileproviderd: -[FPDVolume isEligibleForFPFS:] not found\n");
	}

	if (objc_getClass("UMUserManager") == Nil) {
		dlopen("/System/Library/PrivateFrameworks/UserManagement.framework/UserManagement", RTLD_NOW);
	}
	desc_cls = objc_getClass("FPDProviderDescriptor");
	method = desc_cls ? class_getClassMethod(desc_cls, sel_registerName("personaFromExtensionRecord:")) : NULL;
	if (method == NULL && desc_cls != Nil) {
		method = class_getInstanceMethod(desc_cls, sel_registerName("personaFromExtensionRecord:"));
	}
	if (method != NULL) {
		orig_fpd_persona_from_record = (id (*)(id, SEL, id))
		    method_setImplementation(method, (IMP)my_fpd_persona_from_record);
		say("hakios: fileproviderd: defaulting personaFromExtensionRecord: to currentPersona\n");
	} else {
		say("hakios: fileproviderd: FPDProviderDescriptor personaFromExtensionRecord: not found\n");
	}

	um_persona_cls = objc_getClass("UMUserPersona");
	method = um_persona_cls ? class_getInstanceMethod(um_persona_cls,
	    sel_registerName("generateAndRestorePersonaContextWithPersonaUniqueString:")) : NULL;
	if (method != NULL) {
		orig_um_gen_restore_persona = (id (*)(id, SEL, id))
		    method_setImplementation(method, (IMP)my_um_gen_restore_persona);
		say("hakios: fileproviderd: no-oping generateAndRestorePersonaContext for currentPersona\n");
	} else {
		say("hakios: fileproviderd: -[UMUserPersona generateAndRestorePersonaContextWithPersonaUniqueString:] not found\n");
	}
}

/* ---------------------------------------------------------------------------------------------- */

/*
 * An OpenGL ES implementation for CoreAnimation (src/eagl.c, Mesa behind it): loaded, it puts
 * itself behind EAGLContext, and the renderer the server then gets is the OpenGL ES one. That
 * is worth it where a GPU does the drawing, and only there: on the phone, when the kernel has
 * started the GPU and keeps it (boot-arg gpu=1), which the service HakiosGPU says (it is there
 * before the first program runs, or not at all). Everywhere else -- QEMU, a run without the
 * boot-arg, a phone without the GPU's firmware in the image, a GPU that did not start --
 * nothing is loaded, and CoreAnimation draws with its own software renderer as in an image
 * without the library.
 * Boot-arg gl=0: not even with a GPU; gl=1: also without one, by Mesa's software driver (slow;
 * for working on eagl.c in QEMU).
 */
static void
opengl_es(void)
{
	char arguments[1024] = "";
	size_t size = sizeof(arguments) - 1;
	const char *argument;
	io_service_t gpu;
	void *library;
	int wanted = -1, told = 0;

	if (access(HAKIOS_GL, R_OK) != 0) {
		return;                                 /* (an image built without it) */
	}
	if (sysctlbyname("kern.bootargs", arguments, &size, NULL, 0) == 0) {
		functions_said_yes(arguments);
		compile_shaders_said = strstr(arguments, "glcompile=1") != NULL;
		for (argument = arguments; (argument = strstr(argument, "gl=")) != NULL; argument += 3) {
			if (argument == arguments || argument[-1] == ' ') {
				wanted = argument[3] != '0';
				told = 1;
			}
		}
	}
	if (wanted < 0) {
		gpu = IOServiceGetMatchingService(0, IOServiceMatching("HakiosGPU"));
		wanted = gpu != 0;
		if (gpu != 0) {
			IOObjectRelease(gpu);
		}
	}
	if (!wanted) {
		say("hakios: %s: CoreAnimation keeps its software renderer\n", told ? "gl=0" : "no GPU to draw with");
		return;
	}
	if ((library = dlopen(HAKIOS_GL, RTLD_NOW)) == NULL) {
		say("hakios: %s: %s\n", HAKIOS_GL, dlerror());
		return;
	}
	gl_loaded = 1;
	gl_function_values = (void (*)(void *, unsigned, unsigned, size_t, size_t, const float *))dlsym(library,
	    "hakios_gl_function_values");
	gl_function_refused = (void (*)(unsigned))dlsym(library, "hakios_gl_function_refused");
}

/*
 * What CoreAnimation's Metal renderer looks for when it starts (CA::OGL::MetalContext asserts metallib_url != nil:
 * this image, made for the iPhone X, has no default.metallib in QuartzCore.framework, only default.pipelinelib).
 * Every NSBundle lookup of a "metallib" or "pipelinelib" resource in the window server is said, with what it found;
 * boot-arg ca_metallib=PATH answers a lookup of default.metallib that found nothing with PATH.
 */
static id (*orig_url_for)(id self, SEL selector, id name, id extension);
static id (*orig_url_for_in)(id self, SEL selector, id name, id extension, id subdirectory);
static const char *ca_metallib;
static unsigned lookups_said;

static const char *
utf8(id string)
{
	return string != NULL ? ((const char *(*)(id, SEL))objc_msgSend)(string, sel_registerName("UTF8String")) : "(nil)";
}

static id
metallib_answer(id self, id name, id extension, id found)
{
	const char *ext = extension != NULL ? utf8(extension) : "";

	if (strstr(ext, "metallib") == NULL && strstr(ext, "pipelinelib") == NULL) {
		return found;
	}
	if (lookups_said++ < 40) {
		id path = found != NULL ? ((id (*)(id, SEL))objc_msgSend)(found, sel_registerName("path")) : NULL;

		say("hakios: %s asks bundle %s for %s.%s: %s\n", getprogname(),
		    utf8(((id (*)(id, SEL))objc_msgSend)(self, sel_registerName("bundlePath"))), utf8(name), ext,
		    found != NULL ? utf8(path) : "nothing");
	}
	if (found == NULL && ca_metallib != NULL && name != NULL && strcmp(utf8(name), "default") == 0 &&
	    strcmp(ext, "metallib") == 0) {
		static char copy[256];
		static int tried;
		id text;

		/*
		 * Metal reads this file itself, and on some boots that read of the image's compressed copy fails:
		 * "Metal failed to load library: library not found" right after this answer, then backboardd aborts
		 * in a loop and the screen stays black (logs/081114-run.log, three boots of eight).  A plain copy
		 * into the writable /private/var/tmp, read back through the ordinary file path, is handed over
		 * instead; if even that cannot be made, the file is answered as it always was.
		 */
		if (!tried) {
			struct stat st;
			int in = -1, out = -1, rc = -1;

			tried = 1;
			/* init copies this file into /private/var before launchd starts (init.c: seed_carried_metallibs),
			 * and the name is the seed's own: the boot-arg path can be cut by the kernel's 607-character
			 * command line (that is what the black boots were: ca_metallib=/redwood/.../QuartzCore-defa,
			 * logs/085328-run.log), so it is not a name to take this file's from */
			const char *leaf = "QuartzCore-default.metallib";

			snprintf(copy, sizeof(copy), "/private/var/tmp/com.apple.backboardd/hakios-ca/%s", leaf);
			if (stat(copy, &st) != 0) {
				snprintf(copy, sizeof(copy), "/private/var/tmp/hakios-ca/%s", leaf);
			}
			if (stat(copy, &st) == 0) {
				say("hakios: %s: ca_metallib is the seeded copy %s (%lld bytes)\n", getprogname(), copy,
				    (long long) st.st_size);
			} else {
				in = open(ca_metallib, O_RDONLY);
				if (in >= 0) {
					out = open(copy, O_WRONLY | O_CREAT | O_TRUNC, 0644);
					if (out >= 0) {
						char buf[65536];
						ssize_t n;

						rc = 0;
						while ((n = read(in, buf, sizeof(buf))) > 0) {
							if (write(out, buf, (size_t) n) != n) {
								rc = -1;
								break;
							}
						}
						if (n < 0) {
							rc = -1;
						}
						close(out);
					}
					close(in);
				}
				if (rc == 0 && stat(copy, &st) == 0) {
					say("hakios: %s: ca_metallib copied to %s: %lld bytes\n", getprogname(), copy,
					    (long long) st.st_size);
				} else {
					say("hakios: %s: ca_metallib %s could not be copied (errno %d); answering it as it is\n",
					    getprogname(), ca_metallib, errno);
					snprintf(copy, sizeof(copy), "%s", ca_metallib);
				}
			}
		}
		text = ((id (*)(Class, SEL, const char *))objc_msgSend)(objc_getClass("NSString"),
		    sel_registerName("stringWithUTF8String:"), copy);
		return ((id (*)(Class, SEL, id))objc_msgSend)(objc_getClass("NSURL"), sel_registerName("fileURLWithPath:"), text);
	}
	return found;
}

static id
my_url_for(id self, SEL selector, id name, id extension)
{
	return metallib_answer(self, name, extension, orig_url_for(self, selector, name, extension));
}

static id
my_url_for_in(id self, SEL selector, id name, id extension, id subdirectory)
{
	return metallib_answer(self, name, extension, orig_url_for_in(self, selector, name, extension, subdirectory));
}

static void
watch_metallib_lookups(const char *arguments)
{
	static char path[256];
	const char *at = strstr(arguments, "ca_metallib=");
	Class bundle = objc_getClass("NSBundle");
	Method two, three;

	if (at != NULL) {
		size_t length = strcspn(at + 12, " ");

		if (length < sizeof(path)) {
			memcpy(path, at + 12, length);
			ca_metallib = path;
		}
	}
	if (bundle == NULL) {
		return;
	}
	if ((two = class_getInstanceMethod(bundle, sel_registerName("URLForResource:withExtension:"))) != NULL) {
		orig_url_for = (id (*)(id, SEL, id, id))method_setImplementation(two, (IMP)my_url_for);
	}
	if ((three = class_getInstanceMethod(bundle, sel_registerName("URLForResource:withExtension:subdirectory:"))) != NULL) {
		orig_url_for_in = (id (*)(id, SEL, id, id, id))method_setImplementation(three, (IMP)my_url_for_in);
	}
	say("hakios: metallib lookups in %s are said%s%s\n", getprogname(), ca_metallib ? "; default.metallib is " : "",
	    ca_metallib ? ca_metallib : "");
}

__attribute__((constructor))
static void
hakios_init(void)
{
	const char *name = getprogname();
	size_t length = 0;
	const void *cache = _dyld_get_shared_cache_range(&length);

	if (name == NULL || cache == NULL) {
		return;
	}
	slide = (uintptr_t)cache - CACHE_BASE;
	if (strcmp(name, "backboardd") == 0) {
		char arguments[1024] = "";
		size_t size = sizeof(arguments) - 1;

		/*
		 * Boot-arg ca_vbl=1: CoreAnimation's frame clock from the display driver's refresh
		 * notifications. QuartzCore takes them (IOMobileFramebufferEnableVSyncNotifications) only on
		 * the phones with an A7 to A10, or when CA_FORCE_TIMER is in the environment
		 * (CADeviceUseVBL()); on the iPhone X it runs a timer of its own instead (CADisplayTimer),
		 * whose phase it would set from the frame timings of a display driver this one is not.
		 */
		if (sysctlbyname("kern.bootargs", arguments, &size, NULL, 0) == 0 && strstr(arguments, "ca_vbl=1") != NULL) {
			setenv("CA_FORCE_TIMER", "1", 1);
			say("hakios: ca_vbl=1: CoreAnimation is to take the display driver's refresh notifications\n");
		}
		/*
		 * Boot-arg caenv=NAME=VALUE (as many as wanted): into the window server's environment, for
		 * CoreAnimation's own switches (CA_LOG_TRIPLE_BUFFERING=1, CA_FORCE_DOUBLE_BUFFERING=1 ...).
		 */
		for (const char *argument = arguments; (argument = strstr(argument, "caenv=")) != NULL; argument += 6) {
			char setting[128];
			size_t length = strcspn(argument + 6, " ");
			char *equals;

			if ((argument != arguments && argument[-1] != ' ') || length == 0 || length >= sizeof(setting)) {
				continue;
			}
			memcpy(setting, argument + 6, length);
			setting[length] = 0;
			if ((equals = strchr(setting, '=')) != NULL) {
				*equals = 0;
				/* a fraction is written 0p25: the boot-arguments lose what follows a "." of a number (0.008 came as 0) */
				for (char *point = equals + 1; *point != 0; point++) {
					if (*point == 'p' && point > equals + 1 && point[-1] >= '0' && point[-1] <= '9' && point[1] >= '0' && point[1] <= '9') {
						*point = '.';
						break;
					}
				}
				setenv(setting, equals + 1, 1);
				say("hakios: caenv: %s=%s for the window server\n", setting, equals + 1);
			}
		}
		if (strstr(arguments, "metal_watch=1") != NULL || strstr(arguments, "ca_metallib=") != NULL) {
			watch_metallib_lookups(arguments);
		}
		opengl_es();
		window_server_fixes();
		thyme_brightness_fixes();
		/*
		 * brightness_fixes() is not used for now: with it backboardd no longer took our touch
		 * screen service for its own ("still waiting for a main screen digitizer"), whether the
		 * service was made before or after the touch processing starts. (Most likely it only
		 * moved the start of the event server onto the moment make_service() now knows how to
		 * survive; not tried again since, and until it is, the five seconds stay.)
		 */
		input_start();
	} else if (strncmp(name, "containermanagerd", 17) == 0) {
		container_manager_fixes();
	} else if (strcmp(name, "fileproviderd") == 0) {
		fileprovider_fixes();
	}
	/* for say_the_fault: every image this process has loaded by now, by name (see above) */
	note_images();
}
