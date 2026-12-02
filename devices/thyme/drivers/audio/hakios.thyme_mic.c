/*
 * THYME microphone probes through LPASS and the audio DSP.
 *
 * Addresses come from THYME's live DTB, pinctrl-kona, WCD938x/Bolero sources,
 * swr-mstr-ctrl.c, pinctrl-lpi.c and q6afe.c. Nothing runs unless boot-arg
 * mic=N is present together with adsp=1 (hakios.thyme_adsp.c).
 *
 * mic=1  read-only look at the clocks, votes, macros, LPASS pins and reset pin.
 * mic=2  power/reset GPIO32, bring up SoundWire, enumerate WCD938x and read IDs.
 * mic=3  run the capture path for mic_secs seconds and report one level per second.
 * mic=4  expose /dev/hakios-mic to Darwin while it records.
 *
 * Verified on the physical Mi 10S through mic_stage=6 / mic=2:
 * - GPIO32 is on Kona's SOUTH tile at 0x0f520000. It must use GPIO mux 0;
 *   the DTB string "func2" does not drive the codec reset line on this device.
 * - The THYME TX SoundWire pins are LPASS GPIO0/1/2 only. There is no fourth
 *   SWR data pin and no qcom,swrm-hctl-reg property, so the HCTL workaround is
 *   skipped exactly as the Android driver does.
 * - THYME reports Bolero core IDs 00/0f, the three-macro 1.2 profile.
 * - WCD938x TX enumerates as device 1, ID 0xd01170223, status 1. Its SoundWire
 *   chip ID and SCP device ID respond, and the full path shuts down cleanly.
 *
 * Capture status: the full static-overlay path is implemented and works.
 * Codec TX port 0/channel 1 (ADC1) goes to SoundWire master port 2; codec TX
 * port 1/channel 2 (ADC4) goes to master port 3. DEC1/ADC1 and DEC0/ADC4 feed
 * one two-channel ASM/ADM stream. Ordinary room audio produced RMS 4854-7930
 * (`-16.8` to `-12.3 dBFS`) with peak near 28000 and no read errors.
 * Darwin's AVAudioRecorder then recorded 4.9 s through /dev/hakios-mic with
 * zero frames skipped and zero short reads. `mic_path=0` remains the direct
 * DMIC diagnostic path.
 *
 * Diagnostic boot arguments:
 *   mic_stage=1..6      stop after reset, SWR pins, TX clocks, master or codec
 *   mic_reset_mux=N     GPIO32 mux override (default 0, the hardware-validated value)
 *   mic_dmic=N          DMIC channel 0..5 for the direct-DMIC path (default 1)
 *   mic_chmask=M        AFE active-channel mask override
 *   mic_path=0          use the base DMIC1/DEC2 path
 *   mic_channels=N      ASM/ADM/AFE channel count (default 2)
 *   mic_dmic_probe=1    count transitions on the selected DMIC data pin
 *
 * Every register write is read back unless the register is known write-only;
 * a mismatch stops the path and undo restores what was found.
 */
#include <kern/clock.h>
#include <kern/locks.h>
#include <kern/thread.h>
#include <libkern/libkern.h>
#include <libkern/OSAtomic.h>
#include <kern/kalloc.h>
#include <mach/mach_types.h>
#include <miscfs/devfs/devfs.h>
#include <pexpert/pexpert.h>
#include <sys/conf.h>
#include <sys/hakios.audio.h>
#include <sys/hakios.input.h>
#include <sys/systm.h>
#include <sys/uio.h>

extern vm_offset_t ml_io_map(vm_offset_t phys_addr, vm_size_t size);
extern int umi_rpmh_vreg_enable(const char *resource, unsigned mv);
extern kern_return_t thread_terminate(thread_t thread);
extern void loader_log_putc(char c);

static LCK_GRP_DECLARE(mic_lock_group, "hakios-mic");
static LCK_MTX_DECLARE(mic_lock, &mic_lock_group);      /* what is asked for, and given back */

static uint32_t level;
static bool running;
static uint32_t path_stage = 99;
static uint32_t reset_mux;      /* GPIO mode 0: verified with the WCD938x on THYME */
static uint32_t dmic_channel = 1;
static uint32_t mic_chmask;
static uint32_t mic_path = 1;   /* mixer_paths_overlay_static.xml's ADC path */
static uint32_t dmic_probe;
static uint32_t mic_channels = 2;   /* THYME's static handset overlay is stereo */

static int say(const char *format, ...) __printflike(1, 2);

/*
 * Every line is kept as well, and all of them said again at the run's end (hakios_mic_quiesce()):
 * the log of a run keeps its beginning and its end, and this happens in between.
 */
#define KEPT_LINES              400
static char kept[KEPT_LINES][168];
static unsigned kept_count;

static int
say(const char *format, ...)
{
	char line[400];
	va_list list;
	int length;

	va_start(list, format);
	length = vsnprintf(line, sizeof(line), format, list);
	va_end(list);
	for (const char *c = line; *c != 0; c++) {
		loader_log_putc(*c);
	}
	printf("%s", line);
	strlcpy(kept[kept_count++ % KEPT_LINES], line, sizeof(kept[0]));
	return length;
}

/* A line that says all went as it should: not said again in Darwin's later recordings (mic=4), where it is the same each time. */
static bool quiet;
#define note(...)       do { if (!quiet) { say(__VA_ARGS__); } } while (0)

void
hakios_mic_quiesce(void)
{
	if (kept_count == 0) {
		return;
	}
	for (const char *c = "mic: what happened in this run, again:\n"; *c != 0; c++) {
		loader_log_putc(*c);
	}
	for (unsigned i = kept_count > KEPT_LINES ? kept_count - KEPT_LINES : 0; i < kept_count; i++) {
		loader_log_putc('>');
		loader_log_putc(' ');
		for (const char *c = kept[i % KEPT_LINES]; *c != 0; c++) {
			loader_log_putc(*c);
		}
		if (kept[i % KEPT_LINES][strlen(kept[i % KEPT_LINES]) - 1] != '\n') {
			loader_log_putc('\n');
		}
	}
}

static void
sleep_ms(uint32_t ms)
{
	delay_for_interval(ms, NSEC_PER_MSEC);
}

static uint32_t __attribute__((noinline))
rd(vm_offset_t address)
{
	uint32_t value;

	__asm__ volatile ("ldr %w0, [%1]" : "=r" (value) : "r" (address) : "memory");
	return value;
}

static void __attribute__((noinline))
wr(vm_offset_t address, uint32_t value)
{
	__asm__ volatile ("str %w0, [%1]" : : "r" (value), "r" (address) : "memory");
}

static void
spin_us(uint32_t us)
{
	uint64_t until;

	nanoseconds_to_absolutetime((uint64_t)us * NSEC_PER_USEC, &until);
	until += mach_absolute_time();
	while (mach_absolute_time() < until) {
	}
}

static bool broken;                     /* a write that did not read back: nothing more is written, all is undone */
static char last_write[120] = "nothing written";

struct block {
	const char *name;
	uint32_t phys, size;
	vm_offset_t base;
};

static uint32_t
get(struct block *b, const char *name, uint32_t offset)
{
	uint32_t value;

	if (b->base == 0) {
		b->base = ml_io_map(b->phys, b->size);
	}
	value = rd(b->base + offset);
	note("mic: %s %s (%#x) = %#x\n", b->name, name, b->phys + offset, value);
	return value;
}

/*
 * A register written (and read back, unless `check' is 0: some bits clear themselves). A write that
 * does not read back as written (in the bits of `check') stops the bring-up.
 */
static bool
put(struct block *b, const char *name, uint32_t offset, uint32_t value, uint32_t check)
{
	uint32_t back;

	if (broken) {
		return false;
	}
	if (b->base == 0) {
		b->base = ml_io_map(b->phys, b->size);
	}
	snprintf(last_write, sizeof(last_write), "%#x to %s %s (%#x)", value, b->name, name, b->phys + offset);
	wr(b->base + offset, value);
	back = rd(b->base + offset);
	if ((back & check) != (value & check)) {
		say("mic: %s %s (%#x) <- %#x, but it reads %#x: STOPPING HERE\n", b->name, name, b->phys + offset, value, back);
		broken = true;
		return false;
	}
	note("mic: %s %s (%#x) <- %#x%s\n", b->name, name, b->phys + offset, value, check ? ", reads back" : "");
	return true;
}

/* only the bits of `mask' changed */
static bool
put_bits(struct block *b, const char *name, uint32_t offset, uint32_t mask, uint32_t value)
{
	uint32_t now;

	if (b->base == 0) {
		b->base = ml_io_map(b->phys, b->size);
	}
	now = rd(b->base + offset);
	return put(b, name, offset, (now & ~mask) | (value & mask), mask);
}

/* ---- the DSP: votes and clocks ------------------------------------------------------------------- */

#define APR_SVC_AFE                             4
#define APR_BASIC_RSP_RESULT                    0x000110e8u
#define APR_WAIT_MS                             1000
#define AFE_SVC_CMD_SET_PARAM                   0x000100f3u
#define AFE_MODULE_CLOCK_SET                    0x0001028fu
#define AFE_PARAM_ID_CLOCK_SET                  0x00010290u
#define AFE_CMD_REMOTE_LPASS_CORE_HW_VOTE_REQUEST       0x000100f4u
#define AFE_CMD_RSP_REMOTE_LPASS_CORE_HW_VOTE_REQUEST   0x000100f5u
#define AFE_CMD_REMOTE_LPASS_CORE_HW_DEVOTE_REQUEST     0x000100f6u
#define LPASS_HW_MACRO_BLOCK                    3
#define LPASS_HW_DCODEC_BLOCK                   4
#define CLOCK_TX_CORE                           0x30c
#define CLOCK_TX_NPL                            0x30d
#define CLOCK_VA_CORE                           0x30b
#define CLOCK_VA_NPL                            0x310
#define CLOCK_HZ                                19200000
#define CLOCK_COUPLE_NO                         1

static const char *
dsp_error(uint32_t status)
{
	static const char *const names[] = { "ok", "failed", "bad parameter", "unsupported", "version", "unexpected", "panic",
		                             "no resource", "bad handle", "already", "not ready", "pending", "busy", "aborted",
		                             "preempted", "continue", "immediate", "not implemented", "need more", "no memory",
		                             "not there" };

	return status < sizeof(names) / sizeof(names[0]) ? names[status] : "an error this does not know";
}

static bool
command(const char *what, uint8_t service, uint32_t opcode, const void *payload, uint32_t length, uint32_t wanted,
    struct hakios_apr_answer *answer)
{
	struct hakios_apr_answer local;

	if (answer == NULL) {
		answer = &local;
	}
	if (!hakios_adsp_apr(service, 0, 0, opcode, payload, length, APR_WAIT_MS, answer)) {
		say("mic: %s (opcode %#x): NO ANSWER\n", what, opcode);
		return false;
	}
	if (answer->opcode == APR_BASIC_RSP_RESULT && answer->words[0] == opcode) {
		if (answer->words[1] == 0) {
			note("mic: %s: done\n", what);
		} else {
			say("mic: %s: REFUSED: %s\n", what, dsp_error(answer->words[1]));
		}
		return answer->words[1] == 0 && wanted == 0;
	}
	if (wanted != 0 && answer->opcode == wanted) {
		return true;
	}
	say("mic: %s: an answer not expected: opcode %#x, %u bytes: %#x %#x\n", what, answer->opcode, answer->length,
	    answer->words[0], answer->words[1]);
	return false;
}

struct afe_param {
	uint32_t module, param;
	uint16_t size, reserved;
} __attribute__((packed));

struct afe_clock_set {
	uint32_t version, id, hz;
	uint16_t attribute, root;
	uint32_t enable;
} __attribute__((packed));

static bool
afe_service_param(const char *what, uint32_t module, uint32_t param, const void *data, uint16_t size)
{
	uint8_t packet[16 + sizeof(struct afe_param) + 64];
	uint32_t *head = (uint32_t *)packet;
	struct afe_param *p = (struct afe_param *)(packet + 16);

	bzero(packet, sizeof(packet));
	head[0] = (uint32_t)sizeof(*p) + size;          /* payload size; address 0 and handle 0: in band */
	p->module = module;
	p->param = param;
	p->size = size;
	memcpy(packet + 16 + sizeof(*p), data, size);
	return command(what, APR_SVC_AFE, AFE_SVC_CMD_SET_PARAM, packet, 16 + (uint32_t)sizeof(*p) + size, 0, NULL);
}

static bool
afe_clock(const char *what, uint32_t id, bool on)
{
	struct afe_clock_set clock = { 1, id, CLOCK_HZ, CLOCK_COUPLE_NO, 0, on };

	return afe_service_param(what, AFE_MODULE_CLOCK_SET, AFE_PARAM_ID_CLOCK_SET, &clock, sizeof(clock));
}

static uint32_t vote_handle[5];
static bool voted[5], core_clock, npl_clock, va_core_clock, va_npl_clock;

static bool
vote(uint32_t block, const char *client)
{
	struct {
		uint32_t block;
		char client[8];
	} __attribute__((packed)) request = { block, { 0 } };
	struct hakios_apr_answer answer;
	char what[80];

	strlcpy(request.client, client, sizeof(request.client));
	snprintf(what, sizeof(what), "the LPASS's vote for block %u (\"%s\")", block, client);
	if (!command(what, APR_SVC_AFE, AFE_CMD_REMOTE_LPASS_CORE_HW_VOTE_REQUEST, &request, sizeof(request),
	    AFE_CMD_RSP_REMOTE_LPASS_CORE_HW_VOTE_REQUEST, &answer)) {
		return false;
	}
	vote_handle[block] = answer.words[0];
	voted[block] = true;
	say("mic: %s: given, handle %u\n", what, vote_handle[block]);
	return true;
}

static void
devote(uint32_t block)
{
	uint32_t request[2] = { block, vote_handle[block] };
	char what[64];

	if (!voted[block]) {
		return;
	}
	snprintf(what, sizeof(what), "the LPASS's vote for block %u, given back", block);
	(void)command(what, APR_SVC_AFE, AFE_CMD_REMOTE_LPASS_CORE_HW_DEVOTE_REQUEST, request, sizeof(request), 0, NULL);
	voted[block] = false;
}

static bool
clocks_on(void)
{
	if (!vote(LPASS_HW_MACRO_BLOCK, "LPASS_HW_MACRO") || !vote(LPASS_HW_DCODEC_BLOCK, "LPASS_HW_DCODEC")) {
		return false;
	}
	core_clock = afe_clock("the TX macro's core clock (0x30c) at 19.2 MHz, on", CLOCK_TX_CORE, true);
	if (!core_clock) {
		return false;
	}
	npl_clock = afe_clock("the TX macro's NPL clock (0x30d) at 19.2 MHz, on", CLOCK_TX_NPL, true);
	if (!npl_clock) {
		return false;
	}
	va_core_clock = afe_clock("the VA macro's core clock (0x30b) at 19.2 MHz, on", CLOCK_VA_CORE, true);
	if (!va_core_clock) {
		return false;
	}
	va_npl_clock = afe_clock("the VA macro's NPL clock (0x310) at 19.2 MHz, on", CLOCK_VA_NPL, true);
	return va_npl_clock;
}

static void
clocks_off(void)
{
	if (va_npl_clock) {
		(void)afe_clock("the VA macro's NPL clock, off", CLOCK_VA_NPL, false);
		va_npl_clock = false;
	}
	if (va_core_clock) {
		(void)afe_clock("the VA macro's core clock, off", CLOCK_VA_CORE, false);
		va_core_clock = false;
	}
	if (npl_clock) {
		(void)afe_clock("the TX macro's NPL clock, off", CLOCK_TX_NPL, false);
		npl_clock = false;
	}
	if (core_clock) {
		(void)afe_clock("the TX macro's core clock, off", CLOCK_TX_CORE, false);
		core_clock = false;
	}
	devote(LPASS_HW_DCODEC_BLOCK);
	devote(LPASS_HW_MACRO_BLOCK);
}

/* ---- the blocks, read ------------------------------------------------------------------------------ */

static struct block tx_macro = { "the TX macro", 0x03220000, 0x1000 };
static struct block va_macro = { "the VA macro", 0x03370000, 0x1000 };
static struct block tx_swr = { "the TX SoundWire master", 0x03230000, 0x2000 };
static struct block lpi = { "the LPASS pins", 0x033c0000, 0x10000 };
/*
 * THYME's pinctrl-kona.c puts GPIO32 in the SOUTH tile:
 * f000000 + 0x500000 + 0x1000 * 32 = f520000.
 */
static struct block tlmm = { "the pin controller", 0x0f500000, 0x80000 };

static void
look(void)
{
	static const struct { const char *name; uint32_t offset; } tx[] = {
		{ "MCLK_CONTROL", 0x000 }, { "FS_CNT_CONTROL", 0x004 }, { "SWR_CONTROL", 0x008 }, { "TOP_CFG0", 0x080 },
		{ "SWR_CTRL", 0x088 }, { "FREQ_MCLK", 0x090 }, { "SWR_AMIC0_CTL", 0x0d0 }, { "SWR_AMIC1_CTL", 0x0d4 },
	}, va[] = {
		{ "MCLK_CONTROL", 0x000 }, { "FS_CNT_CONTROL", 0x004 }, { "TOP_CFG0", 0x080 },
	}, swr[] = {
		{ "COMP_HW_VERSION", 0x000 }, { "COMP_CFG", 0x004 }, { "COMP_STATUS", 0x014 }, { "COMP_PARAMS", 0x100 },
		{ "COMP_MASTER_ID", 0x104 }, { "INTERRUPT_STATUS", 0x200 }, { "ENUMERATOR_CFG", 0x500 },
		{ "ENUMERATOR_STATUS", 0x504 }, { "MCP_FRAME_CTRL_BANK0", 0x101c }, { "MCP_BUS_CTRL", 0x1044 },
		{ "MCP_CFG", 0x1048 }, { "MCP_STATUS", 0x104c }, { "MCP_SLV_STATUS", 0x1090 },
	};
	static const unsigned pins[] = { 0, 1, 2 };

	for (size_t i = 0; i < sizeof(tx) / sizeof(tx[0]); i++) {
		(void)get(&tx_macro, tx[i].name, tx[i].offset);
	}
	for (size_t i = 0; i < sizeof(va) / sizeof(va[0]); i++) {
		(void)get(&va_macro, va[i].name, va[i].offset);
	}
	for (size_t i = 0; i < sizeof(pins) / sizeof(pins[0]); i++) {
		char name[48];

		snprintf(name, sizeof(name), "gpio%u config (SoundWire TX)", pins[i]);
		(void)get(&lpi, name, 0x1000 * pins[i]);
		snprintf(name, sizeof(name), "gpio%u in/out", pins[i]);
		(void)get(&lpi, name, 0x1000 * pins[i] + 4);
	}
	(void)get(&tlmm, "gpio32 config (the codec's reset)", 0x1000 * 32);
	(void)get(&tlmm, "gpio32 in/out", 0x1000 * 32 + 4);
	/* (last: the master is a block of its own, and not yet known; with its version above 1.5.1 the votes are all it needs) */
	for (size_t i = 0; i < sizeof(swr) / sizeof(swr[0]); i++) {
		(void)get(&tx_swr, swr[i].name, swr[i].offset);
	}
}

/* ---- the codec's reset, the master's pins ------------------------------------------------------------ */

/* THYME's wcd938x_reset_active is GPIO32, function 2, 16 mA, output-high;
 * wcd938x_reset_sleep is the same with output-low. */
#define CODEC_RESET_GPIO        32
#define TLMM_CFG_32             (0x1000 * CODEC_RESET_GPIO)
#define TLMM_IO_32              (0x1000 * CODEC_RESET_GPIO + 4)
static uint32_t found_reset_cfg, found_reset_io;
static bool reset_taken;

static bool
reset_release(void)
{
	uint32_t cfg;

	if (tlmm.base == 0) {
		tlmm.base = ml_io_map(tlmm.phys, tlmm.size);
	}
	found_reset_cfg = rd(tlmm.base + TLMM_CFG_32);
	found_reset_io = rd(tlmm.base + TLMM_IO_32);
	reset_taken = true;
	/*
	 * THYME's DTB labels the reset state "func2", but that does not drive the
	 * pad on hardware. GPIO mux 0 does: the codec then enumerates on SoundWire.
	 * Keep mic_reset_mux only as a diagnostic override.
	 */
	cfg = found_reset_cfg & ~0x3ffu;
	cfg |= ((reset_mux & 7u) << 2) | (7u << 6) | (1u << 9);
	if (cfg & (1u << 11)) {
		cfg |= 1u << 12;
	}
	if (!put(&tlmm, "gpio32 out: low (the codec in reset)", TLMM_IO_32, 0, 2) ||
	    !put(&tlmm, "gpio32 config: GPIO mode, 16 mA, output low", TLMM_CFG_32, cfg, 0x3ff)) {
		return false;
	}
	sleep_ms(2);    /* the codec needs the low pulse after a cold rail */
	if (!put(&tlmm, "gpio32 out: high (the codec out of reset)", TLMM_IO_32, 2, 2)) {
		return false;
	}
	sleep_ms(2);    /* and time to start before its bus master is enabled */
	return true;
}

static void
reset_restore(void)
{
	if (!reset_taken) {
		return;
	}
	broken = false;         /* (putting back is done whatever went before) */
	(void)put(&tlmm, "gpio32 out: low (the codec in reset)", TLMM_IO_32, 0, 2);
	(void)put(&tlmm, "gpio32 config, as it was found", TLMM_CFG_32, found_reset_cfg, 0x3ff);
	(void)put(&tlmm, "gpio32 out, as it was found", TLMM_IO_32, found_reset_io & 2, 2);
	reset_taken = false;
}

static struct block lpi_slew = { "the LPASS pins' slew rates", 0x0355a000, 0x1000 };
/* THYME's tx_swr_clk_data_pinctrl uses LPASS GPIO0, GPIO1 and GPIO2 only. */
static const struct { unsigned pin, slew_bit; uint32_t pull; const char *name; } swr_pins[] = {
	{ 0, 0, 0, "gpio0 (SoundWire TX clock)" }, { 1, 2, 2, "gpio1 (data 0)" }, { 2, 4, 2, "gpio2 (data 1)" },
};
#define SWR_PINS                (sizeof(swr_pins) / sizeof(swr_pins[0]))
static uint32_t found_pin_cfg[SWR_PINS], found_pin_dir[SWR_PINS], found_slew;
static bool pins_taken;

static bool
pins_on(void)
{
	uint32_t slew;

	if (lpi.base == 0) {
		lpi.base = ml_io_map(lpi.phys, lpi.size);
	}
	if (lpi_slew.base == 0) {
		lpi_slew.base = ml_io_map(lpi_slew.phys, lpi_slew.size);
	}
	for (unsigned i = 0; i < SWR_PINS; i++) {
		found_pin_cfg[i] = rd(lpi.base + 0x1000 * swr_pins[i].pin);
		found_pin_dir[i] = rd(lpi.base + 0x1000 * swr_pins[i].pin + 4);
	}
	found_slew = rd(lpi_slew.base);
	pins_taken = true;
	slew = found_slew;
	for (unsigned i = 0; i < SWR_PINS; i++) {
		slew = (slew & ~(3u << swr_pins[i].slew_bit)) | (1u << swr_pins[i].slew_bit);
	}
	if (!put(&lpi_slew, "slew rates: 1 for the three", 0, slew, 0xff)) {
		return false;
	}
	for (unsigned i = 0; i < SWR_PINS; i++) {
		/* [1:0] pull, [5:2] function, [8:6] drive (mA / 2 - 1), [9] output: function 1, 2 mA, not an output */
		uint32_t cfg = (found_pin_cfg[i] & ~0x3ffu) | swr_pins[i].pull | 1u << 2;

		if (!put(&lpi, swr_pins[i].name, 0x1000 * swr_pins[i].pin, cfg, 0x3ff) ||
		    !put(&lpi, "its direction: in", 0x1000 * swr_pins[i].pin + 4, 0, 2)) {
			return false;
		}
	}
	return true;
}

#define VA_DMIC01_CTL           0x084
#define VA_DMIC_CFG             0x094
static uint32_t found_dmic_cfg[2], found_dmic_dir[2], found_dmic_clk, found_dmic_va_cfg;
static bool dmic_pins_taken;
static unsigned dmic_pair;

static bool
dmic_pins_on(void)
{
	static const unsigned clk_pins[3] = { 6, 8, 12 }, data_pins[3] = { 7, 9, 13 };
	char clk_name[64], data_name[64], clk_dir_name[64], data_dir_name[64];
	uint32_t clk_cfg, data_cfg, clk_off, data_off, clock;

	if (lpi.base == 0) {
		lpi.base = ml_io_map(lpi.phys, lpi.size);
	}
	dmic_channel = dmic_channel > 5 ? 5 : dmic_channel;
	dmic_pair = dmic_channel / 2;
	clk_off = 0x1000u * clk_pins[dmic_pair];
	data_off = 0x1000u * data_pins[dmic_pair];
	clock = VA_DMIC01_CTL + 4u * dmic_pair;
	snprintf(clk_name, sizeof(clk_name), "gpio%u config: DMIC clock", clk_pins[dmic_pair]);
	snprintf(clk_dir_name, sizeof(clk_dir_name), "gpio%u direction: output", clk_pins[dmic_pair]);
	snprintf(data_name, sizeof(data_name), "gpio%u config: DMIC data", data_pins[dmic_pair]);
	snprintf(data_dir_name, sizeof(data_dir_name), "gpio%u direction: input", data_pins[dmic_pair]);
	found_dmic_cfg[0] = rd(lpi.base + clk_off);
	found_dmic_dir[0] = rd(lpi.base + clk_off + 4);
	found_dmic_cfg[1] = rd(lpi.base + data_off);
	found_dmic_dir[1] = rd(lpi.base + data_off + 4);
	found_dmic_clk = rd(va_macro.base + clock);
	found_dmic_va_cfg = rd(va_macro.base + VA_DMIC_CFG);
	dmic_pins_taken = true;
	clk_cfg = (found_dmic_cfg[0] & ~0x3ffu) | (1u << 2) | (3u << 6) | (1u << 9);
	data_cfg = (found_dmic_cfg[1] & ~0x3ffu) | (1u << 2) | (3u << 6);
	if (!put(&lpi, clk_name, clk_off, clk_cfg, 0x3ff) ||
	    !put(&lpi, clk_dir_name, clk_off + 4, 2, 2) ||
	    !put(&lpi, data_name, data_off, data_cfg, 0x3ff) ||
	    !put(&lpi, data_dir_name, data_off + 4, 0, 2) ||
	    !put_bits(&va_macro, "DMIC_CFG: no rate change", VA_DMIC_CFG, 0x80, 0x00) ||
	    /* tx-dmic-sample-rate 2.4 MHz from a 9.6 MHz MCLK: divide by 4. */
	    !put(&va_macro, "DMIC clock: divide by 4, on", clock, 0x05, 0x0f)) {
		return false;
	}
	spin_us(100);
	if (dmic_probe) {
		uint32_t last = rd(lpi.base + data_off + 4) & 1, edges = 0;

		for (unsigned i = 0; i < 20000; i++) {
			uint32_t now = rd(lpi.base + data_off + 4) & 1;

			edges += now != last;
			last = now;
		}
		say("mic: DMIC%u data line gpio%u: %u edges in 20000 samples (last %u)\n",
		    dmic_channel, data_pins[dmic_pair], edges, last);
	}
	return true;
}

static void
dmic_pins_restore(void)
{
	static const unsigned clk_pins[3] = { 6, 8, 12 }, data_pins[3] = { 7, 9, 13 };
	uint32_t clk_off = 0x1000u * clk_pins[dmic_pair];
	uint32_t data_off = 0x1000u * data_pins[dmic_pair];
	uint32_t clock = VA_DMIC01_CTL + 4u * dmic_pair;

	if (!dmic_pins_taken) {
		return;
	}
	broken = false;
	(void)put(&lpi, "DMIC clock config, as found", clk_off, found_dmic_cfg[0], 0x3ff);
	(void)put(&lpi, "DMIC clock direction, as found", clk_off + 4, found_dmic_dir[0], 2);
	(void)put(&lpi, "DMIC data config, as found", data_off, found_dmic_cfg[1], 0x3ff);
	(void)put(&lpi, "DMIC data direction, as found", data_off + 4, found_dmic_dir[1], 2);
	(void)put(&va_macro, "DMIC clock, as found", clock, found_dmic_clk, 0x0f);
	(void)put(&va_macro, "DMIC_CFG, as found", VA_DMIC_CFG, found_dmic_va_cfg, 0x80);
	dmic_pins_taken = false;
}

static void
pins_restore(void)
{
	if (!pins_taken) {
		return;
	}
	broken = false;
	for (unsigned i = 0; i < SWR_PINS; i++) {
		(void)put(&lpi, "a pin, as it was found", 0x1000 * swr_pins[i].pin, found_pin_cfg[i], 0x3ff);
		(void)put(&lpi, "its direction, as it was found", 0x1000 * swr_pins[i].pin + 4, found_pin_dir[i], 2);
	}
	(void)put(&lpi_slew, "slew rates, as they were found", 0, found_slew, 0xff);
	pins_taken = false;
}

/* ---- the TX macro's clocks, the SoundWire master ----------------------------------------------------- */

#define TX_MCLK_CONTROL         0x000
#define TX_FS_CNT_CONTROL       0x004
#define TX_SWR_CONTROL          0x008
#define TX_SWR_CTRL             0x088
#define TX_FREQ_MCLK            0x090
#define TX_PATH_SEC7            0x42c
#define VA_MCLK_CONTROL         0x000
#define VA_FS_CNT_CONTROL       0x004
#define VA_TOP_CFG0             0x080

#define SWRM_COMP_CFG                   0x0004
#define SWRM_COMP_SW_RESET              0x0008
#define SWRM_COMP_STATUS                0x0014
#define SWRM_INTERRUPT_EN               0x0204
#define SWRM_INTERRUPT_CLEAR            0x0208
#define SWRM_CPU1_INTERRUPT_EN          0x0210
#define SWRM_CMD_FIFO_WR_CMD            0x0300
#define SWRM_CMD_FIFO_RD_CMD            0x0304
#define SWRM_CMD_FIFO_CMD               0x0308
#define SWRM_CMD_FIFO_STATUS            0x030c
#define SWRM_CMD_FIFO_CFG               0x0314
#define SWRM_CMD_FIFO_RD_FIFO           0x0318
#define SWRM_ENUMERATOR_CFG             0x0500
#define SWRM_ENUMERATOR_SLAVE_DEV_ID_1(m) (0x0530 + 0x8 * (m))
#define SWRM_ENUMERATOR_SLAVE_DEV_ID_2(m) (0x0534 + 0x8 * (m))
#define SWRM_MCP_FRAME_CTRL_BANK0       0x101c
#define SWRM_MCP_BUS_CTRL               0x1044
#define SWRM_MCP_CFG                    0x1048
#define SWRM_MCP_SLV_STATUS             0x1090
#define SWRM_INTERRUPT_STATUS_MASK      0x1fdfd
#define SWR_BUS_HZ                      9600000         /* MCLK_FREQ: FREQ_MCLK 1 is 9.6 MHz */
#define SWR_ROWS                        50
#define SWR_COLUMNS                     2
#define SWR_FRAME_SYNC_HZ               4000
#define CODEC_TX_ID                     0x000d01170223ull       /* the tree's wcd938x-tx-slave */
#define SWRS_SCP_INT_STATUS_MASK_1      0x41

static bool tx_clocks_taken, master_taken;
static uint8_t read_id = 0;

static bool
tx_clocks_on(void)
{
	tx_clocks_taken = true;
	/* tx_macro_init(): TX_PATH_SEC7. */
	return put_bits(&tx_macro, "TX_PATH_SEC7 (SWR init)", TX_PATH_SEC7, 0x3f, 0x0a) &&
	       /* bolero_clk_rsc_fs_gen_request(): the tree's qcom,fs-gen-sequence, register, mask, value */
	       put_bits(&va_macro, "MCLK_CONTROL (fs-gen)", VA_MCLK_CONTROL, 0x01, 0x01) &&
	       put_bits(&va_macro, "FS_CNT_CONTROL (fs-gen)", VA_FS_CNT_CONTROL, 0x03, 0x03) &&
	       put_bits(&va_macro, "FS_CNT_CONTROL (fs-gen)", VA_FS_CNT_CONTROL, 0x03, 0x01) &&
	       put_bits(&va_macro, "TOP_CFG0 (fs-gen)", VA_TOP_CFG0, 0x02, 0x02) &&
	       /*
	        * tx_macro_mclk_enable(): "9.6 MHz MCLK" -- written as Android writes it; on the phone it reads
	        * 0 back whether the macro's clock runs or not (Android never reads it)
	        */
	       put(&tx_macro, "FREQ_MCLK: 9.6 MHz (it reads 0 back whatever is written)", TX_FREQ_MCLK, 1, 0) &&
	       put_bits(&tx_macro, "MCLK_CONTROL: on", TX_MCLK_CONTROL, 0x01, 0x01) &&
	       put_bits(&tx_macro, "FS_CNT_CONTROL: on", TX_FS_CNT_CONTROL, 0x01, 0x01) &&
	       /* tx_macro_tx_va_mclk_enable(): the SoundWire clock, with the first reset */
	       put_bits(&tx_macro, "SWR_CONTROL: reset", TX_SWR_CONTROL, 0x02, 0x02) &&
	       put_bits(&tx_macro, "SWR_CONTROL: clock on", TX_SWR_CONTROL, 0x01, 0x01) &&
	       put_bits(&tx_macro, "SWR_CONTROL: reset over", TX_SWR_CONTROL, 0x02, 0x00) &&
	       /*
	        * tx_macro_init() also sets TX_TOP_CSR_SWR_CTRL to 0xa. The
	        * register reads 0 back on THYME, so do not treat that as failure.
	        */
	       put(&tx_macro, "SWR_CTRL (SWR mode, write-only)", TX_SWR_CTRL,
	           (rd(tx_macro.base + TX_SWR_CTRL) & ~0x0fu) | 0x0a, 0);
}

static void
tx_clocks_off(void)
{
	if (!tx_clocks_taken) {
		return;
	}
	broken = false;
	(void)put_bits(&tx_macro, "SWR_CONTROL: clock off", TX_SWR_CONTROL, 0x01, 0x00);
	(void)put_bits(&tx_macro, "FS_CNT_CONTROL: off", TX_FS_CNT_CONTROL, 0x01, 0x00);
	(void)put_bits(&tx_macro, "MCLK_CONTROL: off", TX_MCLK_CONTROL, 0x01, 0x00);
	(void)put(&tx_macro, "FREQ_MCLK: as at reset", TX_FREQ_MCLK, 0, 0);
	(void)put_bits(&tx_macro, "SWR_CTRL, as at reset", TX_SWR_CTRL, 0x0f, 0x00);
	(void)put_bits(&tx_macro, "TX_PATH_SEC7, as at reset", TX_PATH_SEC7, 0x3f, 0x00);
	(void)put_bits(&va_macro, "TOP_CFG0 (fs-gen off)", VA_TOP_CFG0, 0x02, 0x00);
	(void)put_bits(&va_macro, "FS_CNT_CONTROL (fs-gen off)", VA_FS_CNT_CONTROL, 0x03, 0x00);
	(void)put_bits(&va_macro, "MCLK_CONTROL (fs-gen off)", VA_MCLK_CONTROL, 0x01, 0x00);
	tx_clocks_taken = false;
}

static uint32_t
swr_rd(uint32_t offset)
{
	if (tx_swr.base == 0) {
		tx_swr.base = ml_io_map(tx_swr.phys, tx_swr.size);
	}
	return rd(tx_swr.base + offset);
}

static bool
master_on(void)
{
	uint32_t ssp = SWR_BUS_HZ * 2 / (SWR_ROWS * SWR_COLUMNS * SWR_FRAME_SYNC_HZ), cfg;
	bool linked = false;

	/* THYME has no qcom,swrm-hctl-reg, so Linux skips the >= 1.6 workaround. */
	master_taken = true;
	/* swrm_runtime_resume() */
	if (!put(&tx_swr, "COMP_SW_RESET", SWRM_COMP_SW_RESET, 1, 0) || !put(&tx_swr, "COMP_SW_RESET", SWRM_COMP_SW_RESET, 1, 0) ||
	    !put(&tx_swr, "MCP_BUS_CTRL", SWRM_MCP_BUS_CTRL, 1, 0)) {
		return false;
	}
	/* swrm_master_init() */
	cfg = (swr_rd(SWRM_MCP_CFG) & ~0x3e0000u) | 0x1fu << 17;
	if (!put(&tx_swr, "MCP_FRAME_CTRL_BANK0: 50 rows, 2 columns", SWRM_MCP_FRAME_CTRL_BANK0, 1u << 3 | 0u | (ssp - 1) << 16,
	    0xffffffff) ||
	    !put(&tx_swr, "ENUMERATOR_CFG: auto", SWRM_ENUMERATOR_CFG, 1, 1) ||
	    !put(&tx_swr, "MCP_CFG: 31 pings", SWRM_MCP_CFG, cfg, 0x3e0000) ||
	    !put(&tx_swr, "CMD_FIFO_CFG: 3 retries", SWRM_CMD_FIFO_CFG, 3, 0xff) ||
	    !put(&tx_swr, "MCP_BUS_CTRL", SWRM_MCP_BUS_CTRL, 2, 0) ||
	    !put(&tx_swr, "COMP_CFG: interrupts as pulses", SWRM_COMP_CFG, 2, 0) ||
	    !put(&tx_swr, "INTERRUPT_CLEAR", SWRM_INTERRUPT_CLEAR, 0xffffffff, 0) ||
	    !put(&tx_swr, "INTERRUPT_EN", SWRM_INTERRUPT_EN, SWRM_INTERRUPT_STATUS_MASK, 0) ||
	    !put(&tx_swr, "CPU1_INTERRUPT_EN", SWRM_CPU1_INTERRUPT_EN, SWRM_INTERRUPT_STATUS_MASK, 0) ||
	    !put(&tx_swr, "COMP_CFG: on", SWRM_COMP_CFG, 3, 0)) {
		return false;
	}
	for (int i = 0; i < 100 && !linked; i++) {
		linked = swr_rd(SWRM_COMP_STATUS) & 1;
		if (!linked) {
			spin_us(510);
		}
	}
	say("mic: the SoundWire link %s (COMP_STATUS %#x)\n", linked ? "IS UP" : "DID NOT COME UP", swr_rd(SWRM_COMP_STATUS));
	if (!linked) {
		return false;
	}
	return put(&tx_swr, "CMD_FIFO_CFG: | 0x80000000", SWRM_CMD_FIFO_CFG, swr_rd(SWRM_CMD_FIFO_CFG) | 0x80000000u, 0);
}

static void
master_off(void)
{
	if (!master_taken) {
		return;
	}
	broken = false;
	(void)put(&tx_swr, "COMP_CFG: off", SWRM_COMP_CFG, 0, 0);
	(void)put(&tx_swr, "INTERRUPT_EN: none", SWRM_INTERRUPT_EN, 0, 0);
	(void)put(&tx_swr, "CPU1_INTERRUPT_EN: none", SWRM_CPU1_INTERRUPT_EN, 0, 0);
	(void)put(&tx_swr, "COMP_SW_RESET", SWRM_COMP_SW_RESET, 1, 0);
	master_taken = false;
}

/* A command to a device on the bus (SWR_REG_VAL_PACK): a register written. */
static bool
swr_write(uint8_t device, uint16_t reg, uint8_t value, uint8_t id)
{
	uint32_t command = reg | (uint32_t)id << 16 | (uint32_t)device << 20 | (uint32_t)value << 24;

	for (int i = 0; i < 20 && ((swr_rd(SWRM_CMD_FIFO_STATUS) >> 8) & 0x1f) >= 16; i++) {
		spin_us(500);
	}
	snprintf(last_write, sizeof(last_write), "SoundWire: device %u register %#x <- %#x", device, reg, value);
	wr(tx_swr.base + SWRM_CMD_FIFO_WR_CMD, command);
	spin_us(155);
	return true;
}

/* ... and one read: false if the answer does not come (or is not this command's) */
static bool
swr_read(uint8_t device, uint16_t reg, uint8_t *value)
{
	uint32_t answer = 0;

	read_id = read_id < 14 ? read_id + 1 : 0;
	wr(tx_swr.base + SWRM_CMD_FIFO_RD_CMD, reg | (uint32_t)read_id << 16 | (uint32_t)device << 20 | 1u << 24);
	spin_us(255);
	for (int tries = 0; tries < 4; tries++) {
		for (int i = 0; i < 20 && ((swr_rd(SWRM_CMD_FIFO_STATUS) >> 16) & 0x1f) == 0; i++) {
			spin_us(500);
		}
		answer = swr_rd(SWRM_CMD_FIFO_RD_FIFO);
		if (((answer >> 8) & 0xf) == read_id) {
			*value = (uint8_t)answer;
			return true;
		}
		spin_us(505);
	}
	say("mic: SoundWire: device %u register %#x: no answer (fifo %#x, last %#x)\n", device, reg, swr_rd(SWRM_CMD_FIFO_STATUS),
	    answer);
	return false;
}

static uint8_t codec_device;

/* the codec's TX device, enumerated: its device number, 0 if it did not show up */
static uint8_t
codec_wait(void)
{
	for (int waited = 0; waited < 200; waited++) {
		for (uint8_t d = 1; d <= 11; d++) {
			uint64_t id = (uint64_t)swr_rd(SWRM_ENUMERATOR_SLAVE_DEV_ID_2(d)) << 32 | swr_rd(SWRM_ENUMERATOR_SLAVE_DEV_ID_1(d));
			uint32_t status = (swr_rd(SWRM_MCP_SLV_STATUS) >> (2 * d)) & 3;

			if ((id & 0xffffffffffffull) == CODEC_TX_ID && (status == 1 || status == 2)) {
				say("mic: the codec's TX device is device %u on the bus (ID %#llx, status %u) after %d ms\n", d,
				    id & 0xffffffffffffull, status, waited);
				return d;
			}
		}
		sleep_ms(1);
	}
	say("mic: the codec's TX device did not show up; the master has seen:\n");
	for (uint8_t d = 1; d <= 11; d++) {
		uint64_t id = (uint64_t)swr_rd(SWRM_ENUMERATOR_SLAVE_DEV_ID_2(d)) << 32 | swr_rd(SWRM_ENUMERATOR_SLAVE_DEV_ID_1(d));

		if (id != 0) {
			say("mic:   device %u: ID %#llx\n", d, id);
		}
	}
	say("mic:   slave status %#x\n", swr_rd(SWRM_MCP_SLV_STATUS));
	return 0;
}

static void
codec_look(void)
{
	static const struct { const char *name; uint16_t reg; } regs[] = {
		{ "DIGITAL_CHIP_ID0", 0x3401 }, { "DIGITAL_CHIP_ID1", 0x3402 }, { "DIGITAL_CHIP_ID2", 0x3403 },
		{ "DIGITAL_CHIP_ID3", 0x3404 }, { "SCP DEVICE_ID_0", 0x0050 }, { "SCP DEVICE_ID_1", 0x0051 },
	};

	for (size_t i = 0; i < sizeof(regs) / sizeof(regs[0]); i++) {
		uint8_t value;

		if (swr_read(codec_device, regs[i].reg, &value)) {
			say("mic: the codec's %s (%#x) = %#x\n", regs[i].name, regs[i].reg, value);
		}
	}
}

/* ---- mic=3: the codec set up as Android sets it up for the main microphone ----------------------------- */

#define WCD_ANA_BIAS                    0x3001
#define WCD_ANA_TX_CH1                  0x300e
#define WCD_ANA_TX_CH2                  0x300f
#define WCD_ANA_TX_CH4                  0x3011
#define WCD_ANA_MICB1                   0x3022
#define WCD_ANA_MICB2                   0x3023
#define WCD_ANA_MICB3                   0x3025
#define WCD_ANA_MICB4                   0x3026
#define WCD_BIAS_VBG_FINE_ADJ           0x3029
#define WCD_MICB1_TEST_CTL_1            0x306b
#define WCD_MICB1_TEST_CTL_2            0x306c
#define WCD_MICB2_TEST_CTL_1            0x306e
#define WCD_MICB2_TEST_CTL_2            0x306f
#define WCD_MICB3_TEST_CTL_1            0x3071
#define WCD_MICB3_TEST_CTL_2            0x3072
#define WCD_MICB4_TEST_CTL_1            0x3074
#define WCD_MICB4_TEST_CTL_2            0x3075
#define WCD_TX_3_4_TEST_BLK_EN2         0x308f
#define WCD_HPH_REFBUFF_UHQA_CTL        0x30dd
#define WCD_HPH_SURGE_HPHLR_SURGE_EN    0x30e2
#define WCD_SLEEP_CTL                   0x3103
#define WCD_TX_NEW_AMIC_MUX_CFG         0x3127
#define WCD_LDORXTX_CONFIG              0x312a
#define WCD_HPH_NEW_INT_RDAC_GAIN_CTL   0x3132
#define WCD_HPH_NEW_INT_RDAC_HD2_CTL_L  0x3140
#define WCD_HPH_NEW_INT_RDAC_HD2_CTL_R  0x3141
#define WCD_TXFE_ICTRL_STG2MAIN_ULP     0x31df
#define WCD_TXFE_ICTRL_STG2CASC_ULP     0x31e1
#define WCD_SWR_TX_CLK_RATE             0x3405
#define WCD_CDC_ANA_CLK_CTL             0x3408
#define WCD_CDC_DIG_CLK_CTL             0x3409
#define WCD_CDC_TX_ANA_MODE_0_1         0x3410
#define WCD_CDC_TX_ANA_MODE_2_3         0x3411
#define WCD_CDC_ANA_TX_CLK_CTL          0x3417
#define WCD_CDC_REQ_CTL                 0x3457
#define WCD_CDC_DMIC_CTL                0x345b
#define WCD_INTR_LEVEL_0                0x3474
#define WCD_EFUSE_REG_30                0x34ce
#define WCD_TX_REQ_FB_CTL_0             0x34d0
#define SWRS_SCP_CONTROL                0x0044
#define SWRS_SCP_FRAME_CTRL_BANK(m)     (0x0060 + 0x10 * (m))
#define SWRS_SCP_HOST_CLK_DIV2_CTL_BANK(m) (0x00e0 + 0x10 * (m))
#define SWRS_DP_CHANNEL_ENABLE_BANK(n, m) (0x120 + 0x100 * (n) + 0x10 * (m))
#define SWRS_DP_SAMPLE_CONTROL_1_BANK(n, m) (0x122 + 0x100 * (n) + 0x10 * (m))
#define SWRS_DP_SAMPLE_CONTROL_2_BANK(n, m) (0x123 + 0x100 * (n) + 0x10 * (m))
#define SWRS_DP_OFFSET_CONTROL_1_BANK(n, m) (0x124 + 0x100 * (n) + 0x10 * (m))
#define SWRS_DP_OFFSET_CONTROL_2_BANK(n, m) (0x125 + 0x100 * (n) + 0x10 * (m))
#define SWRS_DP_LANE_CONTROL_BANK(n, m) (0x128 + 0x100 * (n) + 0x10 * (m))
#define SWRM_MCP_STATUS                 0x104c
#define SWRM_MCP_FRAME_CTRL_BANK(m)     (0x101c + 0x40 * (m))
#define SWRM_DP_PORT_CTRL_BANK(n, m)    (0x1024 + 0x100 * (n) + 0x40 * (m))
#define SWRM_DP_PORT_CTRL_2_BANK(n, m)  (0x1028 + 0x100 * (n) + 0x40 * (m))
#define SWRM_DP_PORT_HCTRL_BANK(n, m)   (0x1034 + 0x100 * (n) + 0x40 * (m))
#define SWRM_DP_SAMPLECTRL2_BANK(n, m)  (0x103c + 0x100 * (n) + 0x40 * (m))

static uint8_t write_id;

/* a register of the codec's (device codec_device on the bus) written and, unless `check' is 0, read back */
static bool
codec_put(uint16_t reg, uint8_t value, uint8_t check)
{
	uint8_t back = 0;

	if (broken) {
		return false;
	}
	write_id = write_id < 14 ? write_id + 1 : 0;
	swr_write(codec_device, reg, value, write_id);
	if (check == 0) {
		note("mic: the codec's %#06x <- %#04x\n", reg, value);
		return true;
	}
	if (!swr_read(codec_device, reg, &back) || (back & check) != (value & check)) {
		say("mic: the codec's %#06x <- %#04x, but it reads %#04x: STOPPING HERE\n", reg, value, back);
		broken = true;
		return false;
	}
	note("mic: the codec's %#06x <- %#04x, reads back\n", reg, value);
	return true;
}

static bool
codec_bits(uint16_t reg, uint8_t mask, uint8_t value)
{
	uint8_t now = 0;

	if (broken || !swr_read(codec_device, reg, &now)) {
		broken = true;
		return false;
	}
	return (now & mask) == (value & mask) || codec_put(reg, (uint8_t)((now & ~mask) | (value & mask)), mask);
}

/* a command to all devices on the bus (device 15, command id 15: Android's broadcasts) */
static void
broadcast(uint16_t reg, uint8_t value)
{
	swr_write(0xf, reg, value, 0xf);
	note("mic: SoundWire, to all: %#06x <- %#04x\n", reg, value);
	sleep_ms(10);           /* ("10 ms for the broadcast to complete", swrm_cmd_fifo_wr_cmd()) */
}

/* to all devices, with an ordinary command id (swrm_cmd_fifo_wr_cmd(..., 0xF, 0x00, ...)) */
static void
to_all(uint16_t reg, uint8_t value)
{
	write_id = write_id < 14 ? write_id + 1 : 0;
	swr_write(0xf, reg, value, write_id);
	note("mic: SoundWire, to all: %#06x <- %#04x\n", reg, value);
}

/* wcd938x_bind(), wcd938x_set_micbias_data(), wcd938x_init_reg() */
static bool
codec_init(void)
{
	uint8_t efuse = 0;
	/* the tree's qcom,cdc-micbias1..4-mv: 2750 mV, (2750 - 1000) / 50 */
	const uint8_t vout = (2750 - 1000) / 50;

	if (!codec_put(WCD_INTR_LEVEL_0, 0, 0xff) || !codec_put(WCD_INTR_LEVEL_0 + 1, 0, 0xff) ||
	    !codec_put(WCD_INTR_LEVEL_0 + 2, 0, 0xff) ||
	    !codec_bits(WCD_ANA_MICB1, 0x3f, vout) || !codec_bits(WCD_ANA_MICB2, 0x3f, vout) ||
	    !codec_bits(WCD_ANA_MICB3, 0x3f, vout) || !codec_bits(WCD_ANA_MICB4, 0x3f, vout) ||
	    !codec_bits(WCD_SLEEP_CTL, 0x0e, 0x0e) || !codec_bits(WCD_SLEEP_CTL, 0x80, 0x80)) {
		return false;
	}
	sleep_ms(1);
	if (!codec_bits(WCD_SLEEP_CTL, 0x40, 0x40)) {
		return false;
	}
	sleep_ms(1);
	if (!codec_bits(WCD_LDORXTX_CONFIG, 0x10, 0x00) || !codec_bits(WCD_BIAS_VBG_FINE_ADJ, 0xf0, 0x80) ||
	    !codec_bits(WCD_ANA_BIAS, 0x80, 0x80) || !codec_bits(WCD_ANA_BIAS, 0x40, 0x40)) {
		return false;
	}
	sleep_ms(10);
	if (!codec_bits(WCD_ANA_BIAS, 0x40, 0x00) || !codec_bits(WCD_HPH_NEW_INT_RDAC_GAIN_CTL, 0xf0, 0x00) ||
	    !codec_bits(WCD_HPH_NEW_INT_RDAC_HD2_CTL_L, 0x1f, 0x15) || !codec_bits(WCD_HPH_NEW_INT_RDAC_HD2_CTL_R, 0x1f, 0x15) ||
	    !codec_bits(WCD_HPH_REFBUFF_UHQA_CTL, 0xc0, 0x80) || !codec_bits(WCD_CDC_DMIC_CTL, 0x02, 0x02) ||
	    !codec_bits(WCD_TXFE_ICTRL_STG2CASC_ULP, 0xff, 0x14) || !codec_bits(WCD_TXFE_ICTRL_STG2MAIN_ULP, 0x1f, 0x08) ||
	    !codec_bits(WCD_TX_REQ_FB_CTL_0, 0xff, 0x55) || !codec_bits(WCD_TX_REQ_FB_CTL_0 + 1, 0xff, 0x44) ||
	    !codec_bits(WCD_TX_REQ_FB_CTL_0 + 2, 0xff, 0x11) || !codec_bits(WCD_TX_REQ_FB_CTL_0 + 3, 0xff, 0x00) ||
	    !codec_bits(WCD_TX_REQ_FB_CTL_0 + 4, 0xff, 0x00) ||
	    !codec_bits(WCD_MICB1_TEST_CTL_1, 0xe0, 0xe0) || !codec_bits(WCD_MICB2_TEST_CTL_1, 0xe0, 0xe0) ||
	    !codec_bits(WCD_MICB3_TEST_CTL_1, 0xe0, 0xe0) || !codec_bits(WCD_MICB4_TEST_CTL_1, 0xe0, 0xe0) ||
	    !codec_bits(WCD_TX_3_4_TEST_BLK_EN2, 0x01, 0x00) || !swr_read(codec_device, WCD_EFUSE_REG_30, &efuse) ||
	    !codec_bits(WCD_SLEEP_CTL, 0x0e, (uint8_t)((efuse & 0x07) << 1)) ||
	    !codec_bits(WCD_HPH_SURGE_HPHLR_SURGE_EN, 0xc0, 0x00)) {
		return false;
	}
	say("mic: the codec is set up as wcd938x_init_reg() sets it up (efuse 30: %#x)\n", efuse);
	return true;
}

/*
 * The bus and ADC1's data port as Android has them while the phone records from its handset
 * microphones (the HAL's "handset-mic" = "handset-dmic-endfire": ADC1, the main microphone, and
 * ADC4, the top one, both in "low power" mode). With two ADCs on, wcd938x_codec_enable_adc() asks
 * for twice an ADC's 4.8 MHz, 9.6 MHz, and swr-mstr-ctrl adds its ports' rates up to the same: the
 * bus at 9.6 MHz (MCLK / 1), the frame 50 rows x 16 columns, the codec's TX clock rate "9.6 MHz".
 * The ports then come from the 9.6 MHz tables: the codec's (the tree's qcom,swr-phy-dev-addr makes
 * swrm_get_device_frame_shape() use swrdev_frame_params_9p6MHz: tx_wcd_9p6MHz TX1 { si 3, offsets
 * 0 0, lane 1 }) and the master's (sm_port_map_shima, usecase 0: tx_frame_params_shima TX1 { si 7,
 * offsets 0 0, lane 1 }). ADC1 alone is all that is on here; its port is the codec's port 0 (its
 * DP1), channel 1, to the master's port 1, channel 1. Written into the bank not in use, then the
 * banks switched, then the other bank.
 *
 * Android's tables for ADC1 alone (the "main-mic" path: a 4.8 MHz bus, si 7 on both sides) carry
 * half of what ADC1 makes in "low power" mode: what comes out of the decimator is then a loud,
 * clipped tone at about the bus clock / 560, whatever the microphone hears (mic_main=1 shows it).
 */
static uint8_t bank_now;
static uint32_t adc_on = 1;             /* boot-arg mic_adc=0 (a test): ADC1 and its mic bias left off, the port alone */
static uint32_t main_timing;            /* boot-arg mic_main=1 (a test): the bus and ports of Android's one-microphone tables */
static uint32_t tap;                    /* boot-arg mic_tap=1 (a test): run the vibration motor (haptic=5) while listening */
/* mic_tap_count=N: number of haptic test pulses (default 1) */
static uint32_t tap_count = 1;
/* mic_tap_start_ms=N: delay before the first haptic test pulse (default 2000) */
static uint32_t tap_start_ms = 2000;
/* mic_tap_period_ms=N: time between haptic pulse starts (default 1000) */
static uint32_t tap_period_ms = 1000;
/* mic_tap_on_ms=N: how long each haptic test pulse asks for drive (default 1000) */
static uint32_t tap_on_ms = 1000;
static uint32_t test_bits;              /* boot-arg mic_test=N (tests): 1 no mic bias, 2 the ADC's input held (HPF init) */

static bool
port_config(uint8_t bank, bool first)
{
	uint8_t codec_interval = main_timing ? 7 : 3, master_interval = 7;

	/* the codec's side (swrm_apply_port_config() first: the devices' clock halved in that bank) */
	if (first) {
		to_all(SWRS_SCP_HOST_CLK_DIV2_CTL_BANK(bank), 0x01);
	}
	write_id = write_id < 14 ? write_id + 1 : 0;
	swr_write(codec_device, SWRS_DP_CHANNEL_ENABLE_BANK(0, bank), 0x01, write_id);
	write_id = write_id < 14 ? write_id + 1 : 0;
	swr_write(codec_device, SWRS_DP_SAMPLE_CONTROL_1_BANK(0, bank), codec_interval, write_id);
	write_id = write_id < 14 ? write_id + 1 : 0;
	swr_write(codec_device, SWRS_DP_SAMPLE_CONTROL_2_BANK(0, bank), 0, write_id);
	write_id = write_id < 14 ? write_id + 1 : 0;
	swr_write(codec_device, SWRS_DP_OFFSET_CONTROL_1_BANK(0, bank), 0, write_id);
	write_id = write_id < 14 ? write_id + 1 : 0;
	swr_write(codec_device, SWRS_DP_OFFSET_CONTROL_2_BANK(0, bank), 0, write_id);
	write_id = write_id < 14 ? write_id + 1 : 0;
	swr_write(codec_device, SWRS_DP_LANE_CONTROL_BANK(0, bank), 1, write_id);
	note("mic: the codec's data port 1, bank %u: channel 1 on, sample interval %u, offsets 0 0, lane 1\n", bank, codec_interval);
	/*
	 * THYME's qcom,swr-port-mapping puts the codec's first TX data port
	 * (ADC1, slave port type 0x12) on SoundWire master port 2, channel 1.
	 */
	return put(&tx_swr, "DP_PORT_CTRL (port 2): channel 1, offsets 0 0, interval 7", SWRM_DP_PORT_CTRL_BANK(2, bank),
	           0x01u << 24 | 0u << 16 | 0u << 8 | master_interval, 0xffffffff) &&
	       put(&tx_swr, "DP_SAMPLECTRL2 (port 2)", SWRM_DP_SAMPLECTRL2_BANK(2, bank), 0, 0xff) &&
	       put(&tx_swr, "DP_PORT_CTRL_2 (port 2): lane 1", SWRM_DP_PORT_CTRL_2_BANK(2, bank), 1, 0xff) &&
	       /* (it reads 0 back on the phone whatever is written; Android writes it and never reads it) */
	       put(&tx_swr, "DP_PORT_HCTRL (port 2): hstop 15, hstart 0", SWRM_DP_PORT_HCTRL_BANK(2, bank), 0xf0, 0);
}

static bool
port_config_second(uint8_t bank)
{
	/* ADC4: codec port 1, channel 2, interval 3; master port 3. */
	write_id = write_id < 14 ? write_id + 1 : 0;
	swr_write(codec_device, SWRS_DP_CHANNEL_ENABLE_BANK(1, bank), 0x02, write_id);
	write_id = write_id < 14 ? write_id + 1 : 0;
	swr_write(codec_device, SWRS_DP_SAMPLE_CONTROL_1_BANK(1, bank), 3, write_id);
	write_id = write_id < 14 ? write_id + 1 : 0;
	swr_write(codec_device, SWRS_DP_SAMPLE_CONTROL_2_BANK(1, bank), 0, write_id);
	write_id = write_id < 14 ? write_id + 1 : 0;
	swr_write(codec_device, SWRS_DP_OFFSET_CONTROL_1_BANK(1, bank), 1, write_id);
	write_id = write_id < 14 ? write_id + 1 : 0;
	swr_write(codec_device, SWRS_DP_OFFSET_CONTROL_2_BANK(1, bank), 0, write_id);
	write_id = write_id < 14 ? write_id + 1 : 0;
	swr_write(codec_device, SWRS_DP_LANE_CONTROL_BANK(1, bank), 1, write_id);
	note("mic: the codec's data port 2, bank %u: channel 2 on, interval 3, offset 1, lane 1\n", bank);
	return put(&tx_swr, "DP_PORT_CTRL (port 3): channel 2, offset 1, interval 7", SWRM_DP_PORT_CTRL_BANK(3, bank),
	           0x02u << 24 | 1u << 8 | 7u, 0xffffffff) &&
	       put(&tx_swr, "DP_SAMPLECTRL2 (port 3)", SWRM_DP_SAMPLECTRL2_BANK(3, bank), 0, 0xff) &&
	       put(&tx_swr, "DP_PORT_CTRL_2 (port 3): lane 1", SWRM_DP_PORT_CTRL_2_BANK(3, bank), 1, 0xff) &&
	       put(&tx_swr, "DP_PORT_HCTRL (port 3): hstop 15, hstart 0", SWRM_DP_PORT_HCTRL_BANK(3, bank), 0xf0, 0);
}

static bool
datapath_on(void)
{
	/* the codec's TX clock rate: "9.6 MHz" (0) in both banks; "4.8 MHz" (1) for mic_main=1 */
	uint8_t current = 0, bank, rate = main_timing ? 1 : 0;
	uint32_t frame;

	/* wcd938x_codec_enable_adc(): the codec's TX clock rate in the bank about to be used */
	if (!swr_read(codec_device, SWRS_SCP_CONTROL, &current)) {
		return false;
	}
	bank = (current & 0x40) ? 0 : 1;
	if (!codec_bits(WCD_SWR_TX_CLK_RATE, bank ? 0xf0 : 0x0f, (uint8_t)(bank ? rate << 4 : rate))) {
		return false;
	}
	/* swrm_slvdev_datapath_control() */
	bank = (swr_rd(SWRM_MCP_STATUS) & 1) ? 0 : 1;
	if (!put(&tx_swr, "CPU1_INTERRUPT_EN", SWRM_CPU1_INTERRUPT_EN, SWRM_INTERRUPT_STATUS_MASK, 0) ||
	    !port_config(bank, true) || (mic_channels > 1 && !port_config_second(bank))) {
		return false;
	}
	/*
	 * 50 rows, 16 columns; the bus at 9.6 MHz: MCLK / 1, "ssp period" 9.6 MHz x 2 / (50 x 16 x 4000) = 6
	 * (mic_main=1: 4.8 MHz, MCLK / 2, 3)
	 */
	frame = (swr_rd(SWRM_MCP_FRAME_CTRL_BANK(bank)) & ~0xff07ffu) | 1u << 3 | 7u | (main_timing ? 1u : 0u) << 8 |
	    (main_timing ? 3u - 1 : 6u - 1) << 16;
	if (!put(&tx_swr, main_timing ? "MCP_FRAME_CTRL (the bank to come): 50 x 16, MCLK / 2" :
	    "MCP_FRAME_CTRL (the bank to come): 50 x 16, MCLK / 1", SWRM_MCP_FRAME_CTRL_BANK(bank), frame, 0xff07ff)) {
		return false;
	}
	broadcast(SWRS_SCP_FRAME_CTRL_BANK(bank), 1u << 3 | 7u);       /* (enable_bank_switch(): the switch itself) */
	bank_now = (swr_rd(SWRM_MCP_STATUS) & 1);
	say("mic: the banks switched: the master is in bank %u now (asked for %u)\n", bank_now, bank);
	if (bank_now != bank || !port_config(bank ? 0 : 1, false) ||
	    (mic_channels > 1 && !port_config_second(bank ? 0 : 1))) {
		return false;
	}
	/* and the codec's rate in the other bank */
	if (!codec_bits(WCD_SWR_TX_CLK_RATE, bank ? 0x0f : 0xf0, (uint8_t)(bank ? rate : rate << 4))) {
		return false;
	}
	/* (what the codec's port says it is set to, both banks; its interrupts) */
	for (uint8_t b = 0; b < 2; b++) {
		uint8_t v[6] = { 0 };

		(void)swr_read(codec_device, SWRS_DP_CHANNEL_ENABLE_BANK(0, b), &v[0]);
		(void)swr_read(codec_device, SWRS_DP_SAMPLE_CONTROL_1_BANK(0, b), &v[1]);
		(void)swr_read(codec_device, SWRS_DP_OFFSET_CONTROL_1_BANK(0, b), &v[2]);
		(void)swr_read(codec_device, SWRS_DP_LANE_CONTROL_BANK(0, b), &v[3]);
		(void)swr_read(codec_device, SWRS_SCP_FRAME_CTRL_BANK(b), &v[4]);
		(void)swr_read(codec_device, SWRS_SCP_HOST_CLK_DIV2_CTL_BANK(b), &v[5]);
		note("mic: the codec's DP1, bank %u: channels %#x, interval %u, offset %u, lane %u; frame %#x, div2 %#x\n", b, v[0], v[1],
		    v[2], v[3], v[4], v[5]);
	}
	{
		uint8_t status = 0, control = 0, dp_int = 0, dp_ctl = 0;

		(void)swr_read(codec_device, 0x0040, &status);
		(void)swr_read(codec_device, SWRS_SCP_CONTROL, &control);
		(void)swr_read(codec_device, 0x0100, &dp_int);
		(void)swr_read(codec_device, 0x0102, &dp_ctl);
		note("mic: the codec's SCP int status %#x, control/status %#x; DP1 int status %#x, port control %#x; the master's DP1 "
		    "interrupt status %#x\n", status, control, dp_int, dp_ctl, swr_rd(0x1100));
	}
	return true;
}

/* "MIC BIAS1" (wcd938x_micbias_control(MICB_ENABLE)), then ADC1's request (wcd938x_enable_req()) in "low power" mode */
static bool
adc1_on(void)
{
	return codec_bits(WCD_CDC_DIG_CLK_CTL, 0xf0, 0xf0) && codec_bits(WCD_CDC_ANA_CLK_CTL, 0x10, 0x10) &&
	       codec_bits(WCD_CDC_ANA_TX_CLK_CTL, 0x01, 0x01) && codec_bits(WCD_MICB1_TEST_CTL_2, 0x01, 0x01) &&
	       codec_bits(WCD_MICB2_TEST_CTL_2, 0x01, 0x01) && codec_bits(WCD_MICB3_TEST_CTL_2, 0x01, 0x01) &&
	       codec_bits(WCD_MICB4_TEST_CTL_2, 0x01, 0x01) && codec_bits(WCD_ANA_MICB1, 0xc0, (test_bits & 1) ? 0x00 : 0x40) &&
	       /* "ADC1 Volume" 6 (Xiaomi's mixer paths) */
	       codec_bits(WCD_ANA_TX_CH1, 0x1f, 6) &&
	       codec_bits(WCD_CDC_ANA_CLK_CTL, 0x08, 0x08) && codec_bits(WCD_CDC_ANA_CLK_CTL, 0x10, 0x10) &&
	       codec_bits(WCD_CDC_REQ_CTL, 0x02, 0x02) && codec_bits(WCD_CDC_REQ_CTL, 0x01, 0x00) &&
	       codec_bits(WCD_ANA_TX_CH2, 0x40, 0x40) && codec_bits(WCD_CDC_TX_ANA_MODE_0_1, 0x0f, 0x05) &&
	       codec_bits(WCD_CDC_DIG_CLK_CTL, 0x10, 0x10) && codec_bits(WCD_ANA_TX_CH2, 0x40, (test_bits & 2) ? 0x40 : 0x00);
}

/* ADC4 is the second half of THYME's static handset-mic overlay. */
static bool
adc4_on(void)
{
	return codec_bits(WCD_CDC_DIG_CLK_CTL, 0xf0, 0xf0) &&
	       codec_bits(WCD_CDC_ANA_CLK_CTL, 0x10, 0x10) &&
	       codec_bits(WCD_CDC_ANA_TX_CLK_CTL, 0x01, 0x01) &&
	       codec_bits(WCD_MICB4_TEST_CTL_2, 0x01, 0x01) &&
	       codec_bits(WCD_TX_NEW_AMIC_MUX_CFG, 0x20, 0x00) &&
	       codec_bits(WCD_ANA_MICB4, 0xc0, (test_bits & 1) ? 0x00 : 0x40) &&
	       codec_bits(WCD_ANA_TX_CH4, 0x1f, 6) &&
	       codec_bits(WCD_CDC_ANA_CLK_CTL, 0x08, 0x08) &&
	       codec_bits(WCD_CDC_ANA_CLK_CTL, 0x10, 0x10) &&
	       codec_bits(WCD_CDC_REQ_CTL, 0x02, 0x02) &&
	       codec_bits(WCD_CDC_REQ_CTL, 0x01, 0x00) &&
	       codec_bits(WCD_ANA_TX_CH4, 0x20, 0x20) &&
	       codec_bits(WCD_CDC_TX_ANA_MODE_2_3, 0xf0, 0x50) &&
	       codec_bits(WCD_CDC_DIG_CLK_CTL, 0x80, 0x80) &&
	       codec_bits(WCD_ANA_TX_CH4, 0x20, (test_bits & 2) ? 0x20 : 0x00);
}

/* ---- the TX macro's decimator 1 ------------------------------------------------------------------------- */

#define TX_TOP_CSR_SWR_CTRL             0x088
#define TX_SWR_MIC0_CTL                 0x0d0
#define TX_SWR_MIC1_CTL                 0x0d4
#define TX_SWR_MIC2_CTL                 0x0c0
#define TX_ADC_MUX1_CFG0                0x108
#define TX_ADC_MUX1_CFG1                0x10c
#define TX_ADC_MUX0_CFG0                0x100
#define TX_ADC_MUX0_CFG1                0x104
#define TX_ADC_MUX2_CFG0                0x110
#define TX_ADC_MUX2_CFG1                0x114
#define TX0_PATH_CTL                    0x400
#define TX0_PATH_CFG0                   0x404
#define TX0_VOL_CTL                     0x40c
#define TX0_PATH_SEC2                   0x418
#define TX1_PATH_CTL                    0x480
#define TX1_PATH_CFG0                   0x484
#define TX1_VOL_CTL                     0x48c
#define TX1_PATH_SEC2                   0x498
#define TX2_PATH_CTL                    0x500
#define TX2_PATH_CFG0                   0x504
#define TX2_VOL_CTL                     0x50c
#define TX2_PATH_SEC2                   0x518

#define VA_CORE_ID_0                    0x0c0
#define VA_CORE_ID_1                    0x0c4
#define VA_SWR_MIC_CTL0                 0x0d0
#define VA_SWR_MIC_CTL1                 0x0d4
#define VA_SWR_MIC_CTL2                 0x0d8

static uint32_t found_dec[10], found_va_mic[3];
static uint32_t smic_input = 1;         /* boot-arg mic_input=N: TX SMIC MUX1's input (1 SWR_MIC0, Android's; 0 ZERO, a test) */
static bool dec_taken, dec0_taken, va_mic_taken, dmic_capture;
static unsigned bolero_version;         /* 12, 20 or 21: the digital codec's own core ID (bolero_soc_codec_probe()) */
static uint8_t hpf_cut_off;             /* the decimator's high-pass filter as it was found */
static uint8_t hpf_cut_off0;

static const uint32_t dec_regs[] = {
	TX_TOP_CSR_SWR_CTRL, TX_SWR_MIC0_CTL, TX_SWR_MIC1_CTL, TX_SWR_MIC2_CTL, TX_SWR_MIC2_CTL + 4, TX_SWR_MIC2_CTL + 8,
	TX_SWR_MIC2_CTL + 12, TX_ADC_MUX1_CFG0, TX_ADC_MUX1_CFG1, TX1_PATH_CTL,
};

/*
 * Which bolero this is: its core ID, as bolero_soc_codec_probe() reads it (01 0F: 2.0, 02 0E: 2.1),
 * whatever the tree says ("qcom,bolero-version" 4). 2.1 has the SoundWire mics' clock dividers in
 * the VA macro, which va_macro_init() sets (SWR_MIC_CTL0..2: 0xEE, 0xCC); 2.0 in the TX macro,
 * which tx_macro_enable_dec() sets.
 */
static bool
bolero_look(void)
{
	uint32_t id0 = get(&va_macro, "CORE_ID_0", VA_CORE_ID_0) & 0xff, id1 = get(&va_macro, "CORE_ID_1", VA_CORE_ID_1) & 0xff;

	/*
	 * THYME reports 00/0f. With three macros and no qcom,bolero-version,
	 * bolero_soc_codec_probe() treats that as the Bolero 1.2 profile.
	 */
	bolero_version = id0 == 0x00 && id1 == 0x0f ? 12 :
	                 id0 == 0x01 && id1 == 0x0f ? 20 :
	                 id0 == 0x02 && id1 == 0x0e ? 21 : 0;
	say("mic: the digital codec is bolero %s\n", bolero_version == 12 ? "1.2" :
	    bolero_version == 20 ? "2.0" : bolero_version == 21 ? "2.1" : "OF AN UNKNOWN VERSION");
	if (bolero_version == 0) {
		return false;
	}
	if (bolero_version != 21) {
		return true;
	}
	for (unsigned i = 0; i < 3; i++) {
		found_va_mic[i] = get(&va_macro, "SWR_MIC_CTL (as found)", VA_SWR_MIC_CTL0 + 4 * i);
	}
	va_mic_taken = true;
	return put_bits(&va_macro, "SWR_MIC_CTL0 (va_macro_init())", VA_SWR_MIC_CTL0, 0xee, 0xcc) &&
	       put_bits(&va_macro, "SWR_MIC_CTL1", VA_SWR_MIC_CTL1, 0xee, 0xcc) &&
	       put_bits(&va_macro, "SWR_MIC_CTL2", VA_SWR_MIC_CTL2, 0xee, 0xcc);
}

/* the mixer controls' writes ("TX SMIC MUX1" SWR_MIC0, "TX DEC1 MUX" SWR_MIC), hw_params' rate, and the decimator's PMU */
static bool
dec1_on(void)
{
	uint32_t cfg0;

	for (size_t i = 0; i < sizeof(dec_regs) / sizeof(dec_regs[0]); i++) {
		found_dec[i] = get(&tx_macro, "(as found)", dec_regs[i]);
	}
	dec_taken = true;
	if (!put_bits(&tx_macro, "TX1_TX_PATH_CFG0: an analog mic", TX1_PATH_CFG0, 0x80, 0x00) ||
	    !put_bits(&tx_macro, smic_input == 1 ? "ADC_MUX1_CFG0: SWR_MIC0" : "ADC_MUX1_CFG0: ANOTHER INPUT (mic_input)", TX_ADC_MUX1_CFG0,
	    0x0f, smic_input & 0x0f) ||
	    !put_bits(&tx_macro, "ADC_MUX1_CFG1: SWR_MIC", TX_ADC_MUX1_CFG1, 0x03, 0x01) ||
	    !put_bits(&tx_macro, "TX1_TX_PATH_CTL: 48 kHz", TX1_PATH_CTL, 0x0f, 0x04) ||
	    /* PRE_PMU: the decimator's mode (0), its PGA muted */
	    !put_bits(&tx_macro, "TX1_TX_PATH_CFG0: mode 0", TX1_PATH_CFG0, 0x06, 0x00) ||
	    !put_bits(&tx_macro, "TX1_TX_PATH_CTL: muted", TX1_PATH_CTL, 0x10, 0x10) ||
	    /* POST_PMU: on; the high-pass filter at 150 Hz while it settles */
	    !put_bits(&tx_macro, "TX1_TX_PATH_CTL: on", TX1_PATH_CTL, 0x20, 0x20)) {
		return false;
	}
	cfg0 = get(&tx_macro, "TX1_TX_PATH_CFG0", TX1_PATH_CFG0);
	hpf_cut_off = (cfg0 & 0x60) >> 5;
	if (hpf_cut_off != 2 && !put_bits(&tx_macro, "TX1_TX_PATH_CFG0: high-pass 150 Hz", TX1_PATH_CFG0, 0x60, 2u << 5)) {
		return false;
	}
	if (hpf_cut_off != 2) {
		if (!put_bits(&tx_macro, "TX1_TX_PATH_SEC2: filter gate", TX1_PATH_SEC2, 0x03, 0x02)) {
			return false;
		}
		sleep_ms(6);
		if (!put_bits(&tx_macro, "TX1_TX_PATH_SEC2", TX1_PATH_SEC2, 0x02, 0x00)) {
			return false;
		}
	}
	/* the gain, written again after the decimator is on ("TX_DEC1 Volume" 84: 0 dB) */
	if (!put(&tx_macro, "TX1_TX_VOL_CTL: 0 dB", TX1_VOL_CTL, get(&tx_macro, "TX1_TX_VOL_CTL", TX1_VOL_CTL), 0xff)) {
		return false;
	}
	if (bolero_version == 12) {
		return put(&tx_macro, "SWR_AMIC0_CTL (bolero 1.2)", TX_SWR_MIC0_CTL, 0x00, 0xff) &&
		       put(&tx_macro, "SWR_AMIC1_CTL (bolero 1.2)", TX_SWR_MIC1_CTL, 0x00, 0xff);
	}
	if (bolero_version != 20) {
		return true;
	}
	/* bolero 2.0 only: the SoundWire mics' clocks */
	return put_bits(&tx_macro, "TOP_CSR_SWR_CTRL", TX_TOP_CSR_SWR_CTRL, 0x01, 0x01) &&
	       put_bits(&tx_macro, "SWR_MIC0_CTL", TX_SWR_MIC0_CTL, 0x0e, 0x0c) &&
	       put_bits(&tx_macro, "SWR_MIC1_CTL", TX_SWR_MIC1_CTL, 0x0e, 0x0c) &&
	       put_bits(&tx_macro, "SWR_MIC2_CTL", TX_SWR_MIC2_CTL, 0x0e, 0x00) &&
	       put_bits(&tx_macro, "SWR_MIC3_CTL", TX_SWR_MIC2_CTL + 4, 0x0e, 0x00) &&
	       put_bits(&tx_macro, "SWR_MIC4_CTL", TX_SWR_MIC2_CTL + 8, 0x0e, 0x00) &&
	       put_bits(&tx_macro, "SWR_MIC5_CTL", TX_SWR_MIC2_CTL + 12, 0x0e, 0x00);
}

/* after TX_MACRO_AMIC_UNMUTE_DELAY_MS: the PGA unmuted */
static bool
dec1_unmute(void)
{
	return put_bits(&tx_macro, "TX1_TX_PATH_CTL: unmuted", TX1_PATH_CTL, 0x10, 0x00);
}

/* after TX_MACRO_AMIC_HPF_DELAY_MS: the codec's hold on ADC1 let go, the filter back to where it was */
static bool
dec1_settled(void)
{
	return codec_bits(WCD_ANA_TX_CH2, 0x40, (test_bits & 2) ? 0x40 : 0x00) &&
	       put_bits(&tx_macro, "TX1_TX_PATH_CFG0: high-pass as it was", TX1_PATH_CFG0, 0x60, (uint32_t)hpf_cut_off << 5) &&
	       put_bits(&tx_macro, "TX1_TX_PATH_SEC2: filter gate", TX1_PATH_SEC2, 0x03, 0x02) &&
	       (spin_us(21), put_bits(&tx_macro, "TX1_TX_PATH_SEC2", TX1_PATH_SEC2, 0x03, 0x01));
}

static void
dec1_off(void)
{
	if (!dec_taken) {
		return;
	}
	broken = false;
	(void)put_bits(&tx_macro, "TX1_TX_PATH_CTL: muted", TX1_PATH_CTL, 0x10, 0x10);
	(void)put_bits(&tx_macro, "TX1_TX_PATH_CTL: off", TX1_PATH_CTL, 0x20, 0x00);
	for (size_t i = 0; i < sizeof(dec_regs) / sizeof(dec_regs[0]); i++) {
		(void)put(&tx_macro, "(put back as found)", dec_regs[i], found_dec[i], 0);
	}
	dec_taken = false;
}

static uint32_t found_dmic_dec[6];
static bool dmic_dec_taken;

static bool
dmic2_on(void)
{
	static const uint32_t regs[6] = {
		TX_ADC_MUX2_CFG0, TX_ADC_MUX2_CFG1, TX2_PATH_CTL, TX2_PATH_CFG0, TX2_VOL_CTL, TX2_PATH_SEC2,
	};
	uint32_t cfg0;

	for (size_t i = 0; i < 6; i++) {
		found_dmic_dec[i] = get(&tx_macro, "(DMIC2 as found)", regs[i]);
	}
	dmic_dec_taken = true;
	dmic_capture = true;
	/*
	 * THYME handset-mic: TX DMIC MUX2=DMIC1 (index 2), TX DEC2 MUX=MSM_DMIC.
	 * Decimator 2 is the DMA path selected by the mixer paths.
	 */
	if (!put_bits(&tx_macro, "ADC_MUX2_CFG0: selected DMIC", TX_ADC_MUX2_CFG0, 0xf0,
	    ((dmic_channel + 1u) & 0x0f) << 4) ||
	    !put_bits(&tx_macro, "ADC_MUX2_CFG1: MSM_DMIC", TX_ADC_MUX2_CFG1, 0x03, 0x00) ||
	    !put_bits(&tx_macro, "TX2_TX_PATH_CTL: 48 kHz", TX2_PATH_CTL, 0x0f, 0x04) ||
	    !put_bits(&tx_macro, "TX2_TX_PATH_CFG0: a DMIC", TX2_PATH_CFG0, 0x80, 0x80) ||
	    !put_bits(&tx_macro, "TX2_TX_PATH_CFG0: mode 0", TX2_PATH_CFG0, 0x06, 0x00) ||
	    !put_bits(&tx_macro, "TX2_TX_PATH_CTL: muted", TX2_PATH_CTL, 0x10, 0x10) ||
	    !put_bits(&tx_macro, "TX2_TX_PATH_CTL: on", TX2_PATH_CTL, 0x20, 0x20)) {
		return false;
	}
	cfg0 = get(&tx_macro, "TX2_TX_PATH_CFG0", TX2_PATH_CFG0);
	hpf_cut_off = (cfg0 & 0x60) >> 5;
	if (hpf_cut_off != 2 && !put_bits(&tx_macro, "TX2_TX_PATH_CFG0: high-pass 150 Hz", TX2_PATH_CFG0, 0x60, 2u << 5)) {
		return false;
	}
	if (hpf_cut_off != 2) {
		if (!put_bits(&tx_macro, "TX2_TX_PATH_SEC2: filter gate", TX2_PATH_SEC2, 0x03, 0x02)) {
			return false;
		}
		sleep_ms(6);
		if (!put_bits(&tx_macro, "TX2_TX_PATH_SEC2", TX2_PATH_SEC2, 0x02, 0x00)) {
			return false;
		}
	}
	(void)put(&tx_macro, "TX2_TX_VOL_CTL: 0 dB", TX2_VOL_CTL, get(&tx_macro, "TX2_TX_VOL_CTL", TX2_VOL_CTL), 0xff);
	return true;
}

static bool
dmic2_unmute(void)
{
	return put_bits(&tx_macro, "TX2_TX_PATH_CTL: unmuted", TX2_PATH_CTL, 0x10, 0x00);
}

static bool
dmic2_settled(void)
{
	return put_bits(&tx_macro, "TX2_TX_PATH_CFG0: high-pass as it was", TX2_PATH_CFG0, 0x60,
	    (uint32_t)hpf_cut_off << 5) &&
	       put_bits(&tx_macro, "TX2_TX_PATH_SEC2: filter gate", TX2_PATH_SEC2, 0x03, 0x02) &&
	       (spin_us(21), put_bits(&tx_macro, "TX2_TX_PATH_SEC2", TX2_PATH_SEC2, 0x03, 0x01));
}

static void
dmic2_off(void)
{
	static const uint32_t regs[6] = {
		TX_ADC_MUX2_CFG0, TX_ADC_MUX2_CFG1, TX2_PATH_CTL, TX2_PATH_CFG0, TX2_VOL_CTL, TX2_PATH_SEC2,
	};

	if (!dmic_dec_taken) {
		return;
	}
	broken = false;
	(void)put_bits(&tx_macro, "TX2_TX_PATH_CTL: muted", TX2_PATH_CTL, 0x10, 0x10);
	(void)put_bits(&tx_macro, "TX2_TX_PATH_CTL: off", TX2_PATH_CTL, 0x20, 0x00);
	for (size_t i = 0; i < 6; i++) {
		(void)put(&tx_macro, "(DMIC2 put back as found)", regs[i], found_dmic_dec[i], 0);
	}
	dmic_dec_taken = false;
	dmic_capture = false;
}

static uint32_t found_dec0[6];

static bool
dec0_on(void)
{
	static const uint32_t regs[6] = {
		TX_ADC_MUX0_CFG0, TX_ADC_MUX0_CFG1, TX0_PATH_CTL, TX0_PATH_CFG0, TX0_VOL_CTL, TX0_PATH_SEC2,
	};
	uint32_t cfg0;

	for (size_t i = 0; i < 6; i++) {
		found_dec0[i] = get(&tx_macro, "(DEC0 as found)", regs[i]);
	}
	dec0_taken = true;
	if (!put_bits(&tx_macro, "TX0_TX_PATH_CFG0: an analog mic", TX0_PATH_CFG0, 0x80, 0x00) ||
	    !put_bits(&tx_macro, "ADC_MUX0_CFG0: ADC3 (hardware ADC4)", TX_ADC_MUX0_CFG0, 0x0f, 4) ||
	    !put_bits(&tx_macro, "ADC_MUX0_CFG1: SWR_MIC", TX_ADC_MUX0_CFG1, 0x03, 0x01) ||
	    !put_bits(&tx_macro, "TX0_TX_PATH_CTL: 48 kHz", TX0_PATH_CTL, 0x0f, 0x04) ||
	    !put_bits(&tx_macro, "TX0_TX_PATH_CFG0: mode 0", TX0_PATH_CFG0, 0x06, 0x00) ||
	    !put_bits(&tx_macro, "TX0_TX_PATH_CTL: muted", TX0_PATH_CTL, 0x10, 0x10) ||
	    !put_bits(&tx_macro, "TX0_TX_PATH_CTL: on", TX0_PATH_CTL, 0x20, 0x20)) {
		return false;
	}
	cfg0 = get(&tx_macro, "TX0_TX_PATH_CFG0", TX0_PATH_CFG0);
	hpf_cut_off0 = (cfg0 & 0x60) >> 5;
	if (hpf_cut_off0 != 2 && !put_bits(&tx_macro, "TX0_TX_PATH_CFG0: high-pass 150 Hz", TX0_PATH_CFG0, 0x60, 2u << 5)) {
		return false;
	}
	if (hpf_cut_off0 != 2) {
		if (!put_bits(&tx_macro, "TX0_TX_PATH_SEC2: filter gate", TX0_PATH_SEC2, 0x03, 0x02)) {
			return false;
		}
		sleep_ms(6);
		if (!put_bits(&tx_macro, "TX0_TX_PATH_SEC2", TX0_PATH_SEC2, 0x02, 0x00)) {
			return false;
		}
	}
	(void)put(&tx_macro, "TX0_TX_VOL_CTL: 0 dB", TX0_VOL_CTL, get(&tx_macro, "TX0_TX_VOL_CTL", TX0_VOL_CTL), 0xff);
	return true;
}

static bool
dec0_unmute(void)
{
	return put_bits(&tx_macro, "TX0_TX_PATH_CTL: unmuted", TX0_PATH_CTL, 0x10, 0x00);
}

static bool
dec0_settled(void)
{
	return put_bits(&tx_macro, "TX0_TX_PATH_CFG0: high-pass as it was", TX0_PATH_CFG0, 0x60,
	    (uint32_t)hpf_cut_off0 << 5) &&
	       put_bits(&tx_macro, "TX0_TX_PATH_SEC2: filter gate", TX0_PATH_SEC2, 0x03, 0x02) &&
	       (spin_us(21), put_bits(&tx_macro, "TX0_TX_PATH_SEC2", TX0_PATH_SEC2, 0x03, 0x01));
}

static void
dec0_off(void)
{
	static const uint32_t regs[6] = {
		TX_ADC_MUX0_CFG0, TX_ADC_MUX0_CFG1, TX0_PATH_CTL, TX0_PATH_CFG0, TX0_VOL_CTL, TX0_PATH_SEC2,
	};

	if (!dec0_taken) {
		return;
	}
	broken = false;
	(void)put_bits(&tx_macro, "TX0_TX_PATH_CTL: muted", TX0_PATH_CTL, 0x10, 0x10);
	(void)put_bits(&tx_macro, "TX0_TX_PATH_CTL: off", TX0_PATH_CTL, 0x20, 0x00);
	for (size_t i = 0; i < 6; i++) {
		(void)put(&tx_macro, "(DEC0 put back as found)", regs[i], found_dec0[i], 0);
	}
	dec0_taken = false;
}

static void
va_mic_off(void)
{
	if (!va_mic_taken) {
		return;
	}
	broken = false;
	for (unsigned i = 0; i < 3; i++) {
		(void)put(&va_macro, "SWR_MIC_CTL (put back as found)", VA_SWR_MIC_CTL0 + 4 * i, found_va_mic[i], 0);
	}
	va_mic_taken = false;
}

/* ---- the DSP: the codec DMA port, a device path for recording, a stream that is read ------------------ */

#define APR_SVC_ASM                             7
#define APR_SVC_ADM                             8
#define AFE_PORT_CMD_DEVICE_START               0x000100e5u
#define AFE_PORT_CMD_DEVICE_STOP                0x000100e6u
#define AFE_PORT_CMD_SET_PARAM_V2               0x000100efu
#define AFE_MODULE_AUDIO_DEV_INTERFACE          0x0001020cu
#define AFE_PARAM_ID_CODEC_DMA_CONFIG           0x000102b8u
#define MIC_PORT                                0xb037          /* TX_CDC_DMA_TX_3 */
#define ADM_CMD_DEVICE_OPEN_V5                  0x00010326u
#define ADM_CMDRSP_DEVICE_OPEN_V5               0x00010329u
#define ADM_CMD_DEVICE_CLOSE_V5                 0x00010327u
#define ADM_CMD_MATRIX_MAP_ROUTINGS_V5          0x00010325u
#define ADM_PATH_LIVE_RECORDING                 2
#define ADM_MATRIX_AUDIO_TX                     1
#define ADM_TOPOLOGY_NONE                       0x00010312u
#define ASM_CMD_SHARED_MEM_MAP_REGIONS          0x00010d92u
#define ASM_CMDRSP_SHARED_MEM_MAP_REGIONS       0x00010d93u
#define ASM_CMD_SHARED_MEM_UNMAP_REGIONS        0x00010d94u
#define ASM_STREAM_CMD_OPEN_READ_V3             0x00010db4u
#define ASM_STREAM_CMD_SET_ENCDEC_PARAM         0x00010c10u
#define ASM_PARAM_ID_ENCDEC_ENC_CFG_BLK_V2      0x00010da3u
#define ASM_SESSION_CMD_RUN_V2                  0x00010daau
#define ASM_DATA_CMD_READ_V2                    0x00010dacu
#define ASM_DATA_EVENT_READ_DONE_V2             0x00010d9au
#define ASM_STREAM_CMD_CLOSE                    0x00010bcdu
#define ASM_TOPOLOGY_NONE                       0x00010c68u
#define ASM_MEDIA_FMT_MULTI_CHANNEL_PCM_V2      0x00010da5u
#define ASM_SHMEM_4K_POOL                       3
#define MIC_SESSION                             2               /* (the speakers' is 1) */
#define MIC_STREAM_PORT                         (MIC_SESSION << 8 | 1)
#define READ_TOKEN                              0x40000000u     /* | the period */
#define PCM_CHANNEL_FC                          3
#define MIC_RATE                                48000
#define MIC_PERIODS                             8
#define MIC_PERIOD_FRAMES                       960             /* 20 ms, one channel of 16 bits */
#define MIC_PERIOD_BYTES                        (MIC_PERIOD_FRAMES * 2)

static uintptr_t mic_memory;
static uint64_t mic_address;
static bool memory_taken, mic_mapped, mic_copp_open, mic_stream_open, mic_port_on;
static uint32_t mic_map_handle, mic_copp;
static volatile uint32_t read_ready, read_errors, reads_done;
static volatile uint32_t read_sizes[MIC_PERIODS];

static bool
mic_events(uint8_t service, __unused uint16_t port, uint32_t opcode, uint32_t token, const uint32_t *payload, uint32_t length)
{
	if (service != APR_SVC_ASM || !(token & READ_TOKEN) || (token & 0x3fffffff) >= MIC_PERIODS) {
		return false;
	}
	if (opcode == ASM_DATA_EVENT_READ_DONE_V2) {
		if (length < 24 || payload[0] != 0) {
			OSIncrementAtomic((volatile SInt32 *)&read_errors);
		}
		read_sizes[token & 0x3fffffff] = length >= 24 ? payload[4] : 0;
		OSIncrementAtomic((volatile SInt32 *)&reads_done);
		OSBitOrAtomic(1u << (token & 31), &read_ready);
		return true;
	}
	if (opcode == APR_BASIC_RSP_RESULT) {
		OSIncrementAtomic((volatile SInt32 *)&read_errors);
		OSBitOrAtomic(1u << (token & 31), &read_ready);
		read_sizes[token & 0x3fffffff] = 0;
		return true;
	}
	return false;
}

static bool
mic_read(unsigned period)
{
	uint32_t read[5] = { (uint32_t)(mic_address + 4096 * period), (uint32_t)((mic_address + 4096 * period) >> 32),
		             mic_map_handle, MIC_PERIOD_BYTES, period };

	return hakios_adsp_apr(APR_SVC_ASM, MIC_STREAM_PORT, READ_TOKEN | period, ASM_DATA_CMD_READ_V2, read, sizeof(read), 0, NULL);
}

static bool
afe_port_param(uint32_t module, uint32_t param, const void *data, uint16_t size, const char *what)
{
	uint8_t packet[16 + sizeof(struct afe_param) + 64];
	struct afe_param *p = (struct afe_param *)(packet + 16);

	bzero(packet, sizeof(packet));
	*(uint16_t *)packet = MIC_PORT;
	*(uint16_t *)(packet + 2) = (uint16_t)(sizeof(*p) + size);
	p->module = module;
	p->param = param;
	p->size = size;
	memcpy(packet + 16 + sizeof(*p), data, size);
	return command(what, APR_SVC_AFE, AFE_PORT_CMD_SET_PARAM_V2, packet, 16 + (uint32_t)sizeof(*p) + size, 0, NULL);
}

/* the stream and the path, opened, mapped and routed (msm-pcm-q6 and q6adm/q6asm at a recording's open and prepare) */
static bool
dsp_path_on(void)
{
	struct {
		uint16_t pool, regions;
		uint32_t property, low, high, size;
	} __attribute__((packed)) map = { ASM_SHMEM_4K_POOL, 1, 0, 0, 0, 0 };
	struct {
		uint16_t flags, mode, endpoint1, endpoint2;
		uint32_t topology;
		uint16_t channels, bits;
		uint32_t rate;
		uint8_t map[8];
	} __attribute__((packed)) open = { 0, ADM_PATH_LIVE_RECORDING, MIC_PORT, 0xffff, ADM_TOPOLOGY_NONE, 1, 16, MIC_RATE,
		                           { PCM_CHANNEL_FC } };
	struct {
		uint32_t mode, endpoint, topology, format;
		uint16_t bits, reserved;
	} __attribute__((packed)) reading = { 0, 0, ASM_TOPOLOGY_NONE, ASM_MEDIA_FMT_MULTI_CHANNEL_PCM_V2, 16, 0 };
	struct {
		uint32_t param, size, frames_per_buffer, block_size;
		uint16_t channels, bits;
		uint32_t rate;
		uint16_t is_signed, reserved;
		uint8_t map[8];
	} __attribute__((packed)) encoder = { ASM_PARAM_ID_ENCDEC_ENC_CFG_BLK_V2, 28, 0, 20, 1, 16, MIC_RATE, 1, 0, { PCM_CHANNEL_FC } };
	struct {
		uint32_t matrix, sessions;
		uint16_t session, copps;
		uint16_t copp[2];
	} __attribute__((packed)) route = { ADM_MATRIX_AUDIO_TX, 1, MIC_SESSION, 1, { 0, 0 } };
	struct hakios_apr_answer answer;
	uint32_t bytes = 0;

	if (mic_channels > 8) {
		mic_channels = 8;
	}
	open.channels = (uint16_t)mic_channels;
	encoder.channels = (uint16_t)mic_channels;
	if (mic_channels > 1) {
		open.map[1] = 1;        /* PCM_CHANNEL_L */
		encoder.map[1] = 1;
	}
	if (!hakios_audio_dsp_memory(&mic_memory, &mic_address, &bytes) || bytes < MIC_PERIODS * 4096) {
		say("mic: no memory the DSP can see\n");
		return false;
	}
	memory_taken = true;
	map.low = (uint32_t)mic_address;
	map.high = (uint32_t)(mic_address >> 32);
	map.size = MIC_PERIODS * 4096;
	hakios_adsp_apr_events_second(mic_events);
	if (!command("our periods for the microphone, mapped for the DSP", APR_SVC_ASM, ASM_CMD_SHARED_MEM_MAP_REGIONS, &map,
	    sizeof(map), ASM_CMDRSP_SHARED_MEM_MAP_REGIONS, &answer)) {
		return false;
	}
	mic_mapped = true;
	mic_map_handle = answer.words[0];
	say("mic: our %u KB at %#llx are the DSP's handle %#x\n", MIC_PERIODS * 4, mic_address, mic_map_handle);
	if (!hakios_adsp_apr(APR_SVC_ASM, MIC_STREAM_PORT, 0, ASM_STREAM_CMD_OPEN_READ_V3, &reading, sizeof(reading), APR_WAIT_MS,
	    &answer) || answer.opcode != APR_BASIC_RSP_RESULT || answer.words[1] != 0) {
		say("mic: the stream, opened for reading: %s (%#x %#x)\n", "REFUSED OR NO ANSWER", answer.opcode, answer.words[1]);
		return false;
	}
	mic_stream_open = true;
	say("mic: the stream (session 2), opened for reading 16-bit linear PCM, no processing: done\n");
	if (!hakios_adsp_apr(APR_SVC_ASM, MIC_STREAM_PORT, 0, ASM_STREAM_CMD_SET_ENCDEC_PARAM, &encoder, sizeof(encoder), APR_WAIT_MS,
	    &answer) || answer.opcode != APR_BASIC_RSP_RESULT || answer.words[1] != 0) {
		say("mic: the stream's format: REFUSED OR NO ANSWER (%#x %#x)\n", answer.opcode, answer.words[1]);
		return false;
	}
	say("mic: the stream's format: 1 channel of 16 bits at 48 kHz: done\n");
	if (!hakios_adsp_apr(APR_SVC_ADM, MIC_PORT, 0, ADM_CMD_DEVICE_OPEN_V5, &open, sizeof(open), APR_WAIT_MS, &answer) ||
	    answer.opcode != ADM_CMDRSP_DEVICE_OPEN_V5 || answer.words[0] != 0) {
		say("mic: a device path from the port: REFUSED OR NO ANSWER (%#x %#x)\n", answer.opcode, answer.words[0]);
		return false;
	}
	mic_copp_open = true;
	mic_copp = answer.words[1] & 0xffff;
	route.copp[0] = (uint16_t)mic_copp;
	say("mic: the device path from port %#x is open: COPP %u (live recording, no processing, 1 channel, 16 bits, 48 kHz)\n",
	    MIC_PORT, mic_copp);
	return command("the device path routed to session 2", APR_SVC_ADM, ADM_CMD_MATRIX_MAP_ROUTINGS_V5, &route, sizeof(route), 0,
	           NULL);
}

/* the codec DMA port: TX_CDC_DMA_TX_3, one channel of 16 bits at 48 kHz from decimator 1 */
static bool
dsp_port_on(void)
{
	uint32_t active_mask = mic_chmask;
	struct {
		uint32_t version, rate;
		uint16_t bits, format, channels, mask;
	} __attribute__((packed)) config = { 1, MIC_RATE, 16, 0, 1, 0 };

	if (!active_mask) {
		active_mask = dmic_capture ? 1u << 2 : mic_path && mic_channels > 1 ? 0x3 : 1u << 1;
	}
	config.mask = (uint16_t)active_mask;
	uint16_t start[2] = { MIC_PORT, 0 };

	config.channels = (uint16_t)(mic_channels > 8 ? 8 : mic_channels);
	if (!afe_port_param(AFE_MODULE_AUDIO_DEV_INTERFACE, AFE_PARAM_ID_CODEC_DMA_CONFIG, &config, sizeof(config),
	    "the port TX_CDC_DMA_TX_3 (0xb037): 1 channel of 16 bits at 48 kHz, decimator 1")) {
		return false;
	}
	mic_port_on = command("the port 0xb037, started", APR_SVC_AFE, AFE_PORT_CMD_DEVICE_START, start, sizeof(start), 0, NULL);
	return mic_port_on;
}

static void
dsp_off(void)
{
	uint16_t stop[2] = { MIC_PORT, 0 };

	if (mic_stream_open) {
		(void)hakios_adsp_apr(APR_SVC_ASM, MIC_STREAM_PORT, 0, ASM_STREAM_CMD_CLOSE, NULL, 0, APR_WAIT_MS, NULL);
		say("mic: the stream, closed\n");
		mic_stream_open = false;
	}
	if (mic_copp_open) {
		(void)hakios_adsp_apr(APR_SVC_ADM, (uint16_t)mic_copp, 0, ADM_CMD_DEVICE_CLOSE_V5, NULL, 0, APR_WAIT_MS, NULL);
		say("mic: the device path, closed\n");
		mic_copp_open = false;
	}
	if (mic_port_on) {
		(void)command("the port 0xb037, stopped", APR_SVC_AFE, AFE_PORT_CMD_DEVICE_STOP, stop, sizeof(stop), 0, NULL);
		mic_port_on = false;
	}
	if (mic_mapped) {
		(void)command("our periods, unmapped", APR_SVC_ASM, ASM_CMD_SHARED_MEM_UNMAP_REGIONS, &mic_map_handle,
		    sizeof(mic_map_handle), 0, NULL);
		mic_mapped = false;
	}
	hakios_adsp_apr_events_second(NULL);
	if (memory_taken) {
		hakios_audio_dsp_memory_put();
		memory_taken = false;
	}
}

/* ---- mic=4: the microphone for Darwin ------------------------------------------------------------------- */

/*
 * What the microphone hears goes into a ring, and /dev/hakios-mic gives it to Darwin's audio server
 * (HakiosAudio.driver's device "Codec", userland/src/audio_plugin.c): 16-bit samples, one channel,
 * 48 kHz. The path is up only while the device is open (the audio server opens it when its input
 * starts and closes it when it stops), and a read never waits: it gives what has come, keeping the
 * reader about 40 ms behind the DSP (it comes in 20 ms periods), and nothing until that much is
 * there; the audio server makes up the rest with silence.
 */
#define RING_FRAMES             16384           /* 341 ms; a power of two */
#define RING_KEEP               1920            /* 40 ms: how far behind the DSP a reader is kept */
#define RING_MOST               4800            /* 100 ms: more than this waiting, and the oldest is skipped */

static int16_t *ring;
static volatile uint64_t ring_written;          /* frames put into the ring since the device was made */
static uint64_t ring_read;                      /* frames taken from it (one reader: the audio server) */
static bool ring_primed;                        /* the reader is RING_KEEP behind; false after it ran dry */
static uint64_t ring_skipped, ring_dry;         /* frames skipped, reads that found too little: said when Darwin stops */
static volatile uint32_t darwin_wants;             /* the device is open */
static volatile bool stopping;                  /* the run ends (hakios_mic_dsp_down()) */

static void
ring_put(const int16_t *samples, uint32_t count)
{
	uint64_t at = ring_written;

	for (uint32_t i = 0; i < count; i++) {
		ring[(at + i) % RING_FRAMES] = samples[i];
	}
	__atomic_store_n(&ring_written, at + count, __ATOMIC_RELEASE);
}

static int
mic_dev_read(__unused dev_t dev, struct uio *uio, __unused int ioflag)
{
	uint64_t written = __atomic_load_n(&ring_written, __ATOMIC_ACQUIRE), avail, want;
	int error = 0;

	if (ring == NULL || uio_resid(uio) < 2) {
		return 0;
	}
	want = (uint64_t)uio_resid(uio) / 2;
	avail = written - ring_read;
	if (avail > RING_MOST) {
		ring_skipped += avail - RING_KEEP;
		ring_read = written - RING_KEEP;
		avail = RING_KEEP;
	}
	if (!ring_primed) {
		if (avail < RING_KEEP) {
			return 0;
		}
		ring_primed = true;
	}
	if (avail == 0) {
		ring_dry++;
		ring_primed = false;
	} else if (avail < want) {
		ring_dry++;
	}
	while (want > 0 && avail > 0 && error == 0) {
		uint64_t at = ring_read % RING_FRAMES, n = want < avail ? want : avail;

		n = n < RING_FRAMES - at ? n : RING_FRAMES - at;
		error = uiomove((caddr_t)&ring[at], (int)(n * 2), uio);
		ring_read += n;
		want -= n;
		avail -= n;
	}
	return error;
}

static int
mic_dev_open(__unused dev_t dev, __unused int flags, __unused int type, __unused struct proc *p)
{
	darwin_wants = 1;
	return 0;
}

/* (on the last close) */
static int
mic_dev_close(__unused dev_t dev, __unused int flags, __unused int type, __unused struct proc *p)
{
	darwin_wants = 0;
	return 0;
}

static const struct cdevsw mic_cdevsw = {
	.d_open = mic_dev_open, .d_close = mic_dev_close, .d_read = mic_dev_read, .d_write = eno_rdwrt,
	.d_ioctl = eno_ioctl, .d_stop = eno_stop, .d_reset = eno_reset, .d_select = eno_select,
	.d_mmap = eno_mmap, .d_strategy = eno_strat, .d_type = 0
};

/* ---- listening ---------------------------------------------------------------------------------------------- */

static uint32_t mic_secs = 10;

/*
 * An asynchronous read shares the APR transmit path with playback. glink_send()
 * can be briefly busy, especially while a speaker stream is running; a dropped
 * read is never retried by the DSP, so retry the command itself for a bounded
 * amount of time rather than silently losing this period.
 */
static bool
mic_read_retry(unsigned period)
{
	for (unsigned tries = 0; tries < 100; tries++) {
		if (mic_read(period)) {
			return true;
		}
		if (stopping || broken) {
			return false;
		}
		sleep_ms(1);
	}
	say("mic: period %u could not be queued for 100 ms (the APR transmit path stayed busy)\n", period);
	return false;
}

/*
 * The stream run, read for mic_secs (for_darwin: while Darwin has the device open): how loud it is, every
 * second (for Darwin: the first three, then every 30th); into the recording with rec_sound_mic=1; for
 * Darwin into the ring. False if it could not get going (the run refused, a read not sent, no read ever came
 * back): not a failure that sets `broken', so for_darwin() counts it from this.
 */
static uint32_t
mic_rms(uint64_t sum_sq, uint32_t count)
{
	uint64_t ms = count ? sum_sq / count : 0;
	uint32_t r = 0;

	while ((uint64_t)(r + 1) * (r + 1) <= ms) {
		r++;
	}
	return r;
}

static bool
listen(bool for_darwin)
{
	uint32_t run[3] = { 0, 0, 0 }, frames = 0, seconds = 0, peak = 0, peak0 = 0, peak1 = 0, zc = 0, periods = 0, empty = 0;
	int64_t sum = 0, sum0 = 0, sum1 = 0;
	uint64_t squares = 0, sq0 = 0, sq1 = 0;
	int32_t prev_v = 0;
	unsigned next = 0;
	bool unmuted = false, settled = false, unmuted0 = false, settled0 = false;
	bool tap_quiet = true;
	uint64_t began = mach_absolute_time(), now, elapsed_ms;

	struct hakios_apr_answer answer;

	read_ready = 0;
	reads_done = read_errors = 0;
	if (!hakios_adsp_apr(APR_SVC_ASM, MIC_STREAM_PORT, 0, ASM_SESSION_CMD_RUN_V2, run, sizeof(run), APR_WAIT_MS, &answer) ||
	    answer.opcode != APR_BASIC_RSP_RESULT || answer.words[1] != 0) {
		say("mic: the session, run: REFUSED OR NO ANSWER (%#x %#x)\n", answer.opcode, answer.words[1]);
		return false;
	}
	say("mic: the session 2, run: done\n");
	for (unsigned p = 0; p < MIC_PERIODS; p++) {
		if (!mic_read_retry(p)) {
			say("mic: a read could not be sent\n");
			return false;
		}
	}
	if (for_darwin) {
		say("mic: LISTENING for Darwin: %u reads of 20 ms given to the DSP\n", MIC_PERIODS);
	} else {
		say("mic: LISTENING: %u reads of 20 ms given to the DSP; for %u s\n", MIC_PERIODS, mic_secs);
	}
	for (;;) {
		absolutetime_to_nanoseconds(mach_absolute_time() - began, &now);
		elapsed_ms = now / NSEC_PER_MSEC;
		if (!unmuted && elapsed_ms >= (dmic_capture ? 40 : 200)) {
			unmuted = dmic_capture ? dmic2_unmute() : dec1_unmute();
		}
		if (mic_path && mic_channels > 1 && !unmuted0 && elapsed_ms >= 200) {
			unmuted0 = dec0_unmute();
		}
		if (!settled && elapsed_ms >= (dmic_capture ? 100 : 300)) {
			settled = dmic_capture ? dmic2_settled() : dec1_settled();
		}
		if (mic_path && mic_channels > 1 && !settled0 && elapsed_ms >= 300) {
			settled0 = dec0_settled();
		}
		if (tap) {
			uint64_t after_start = elapsed_ms >= tap_start_ms ? elapsed_ms - tap_start_ms : 0;
			bool tap_on = elapsed_ms >= tap_start_ms && after_start / tap_period_ms < tap_count &&
			    after_start % tap_period_ms < tap_on_ms;

			if (tap_on) {
				hakios_haptic_pretend(20000);
				tap_quiet = false;
			} else if (!tap_quiet) {
				hakios_haptic_pretend(0);
				tap_quiet = true;
			}
		}
		/* (`stopping' ends every kind of run: hakios_mic_dsp_down() waits for mic_lock, which is held until this returns) */
		if ((for_darwin ? !darwin_wants : elapsed_ms >= mic_secs * 1000ull) || stopping || broken) {
			break;
		}
		if (!(read_ready & (1u << next))) {
			if (elapsed_ms > 1500 && reads_done == 0) {
				say("mic: NO READ HAS COME BACK in 1.5 s\n");
				return false;
			}
			sleep_ms(2);
			continue;
		}
		OSBitAndAtomic(~(1u << next), &read_ready);
		{
			int16_t *samples = (int16_t *)(mic_memory + 4096 * next);
			int16_t mono[MIC_PERIOD_FRAMES];
			int16_t stereo[2 * 240];
			uint32_t channels = mic_channels > 0 ? mic_channels : 1;
			uint32_t samples_got = read_sizes[next] / 2;
			uint32_t got = samples_got / channels;

			for (vm_offset_t line = (vm_offset_t)samples; line < (vm_offset_t)samples + MIC_PERIOD_BYTES; line += 64) {
				__asm__ volatile ("dc ivac, %0" : : "r" (line));
			}
			__asm__ volatile ("dsb sy");
			got = got > MIC_PERIOD_FRAMES ? MIC_PERIOD_FRAMES : got;
			empty += got == 0;
			for (uint32_t i = 0; i < got; i++) {
				int32_t mixed = 0;

				for (uint32_t c = 0; c < channels; c++) {
					mixed += samples[i * channels + c];
				}
				mono[i] = (int16_t)(mixed / (int32_t)channels);
			}
			for (uint32_t i = 0; i < got; i++) {
				int32_t v = mono[i];
				uint32_t a = (uint32_t)(v < 0 ? -v : v);
				int32_t c0 = samples[i * channels];
				uint32_t a0 = (uint32_t)(c0 < 0 ? -c0 : c0);
				int32_t c1 = channels > 1 ? samples[i * channels + 1] : 0;
				uint32_t a1 = (uint32_t)(c1 < 0 ? -c1 : c1);

				if ((prev_v < 0 && v >= 0) || (prev_v >= 0 && v < 0)) {
					zc++;
				}
				prev_v = v;
				sum += v;
				squares += (uint64_t)((int64_t)v * v);
				peak = a > peak ? a : peak;
				sum0 += c0;
				sq0 += (uint64_t)((int64_t)c0 * c0);
				peak0 = a0 > peak0 ? a0 : peak0;
				if (channels > 1) {
					sum1 += c1;
					sq1 += (uint64_t)((int64_t)c1 * c1);
					peak1 = a1 > peak1 ? a1 : peak1;
				}
			}
			frames += got;
			if (for_darwin) {
				ring_put(mono, got);
			}
			if (hakios_audio_recording_mic()) {
				for (uint32_t i = 0; i < got; i += 240) {
					uint32_t n = got - i < 240 ? got - i : 240;

					for (uint32_t j = 0; j < n; j++) {
						if (channels >= 2) {
							stereo[2 * j] = samples[(i + j) * channels];
							stereo[2 * j + 1] = samples[(i + j) * channels + 1];
						} else {
							stereo[2 * j] = stereo[2 * j + 1] = mono[i + j];
						}
					}
					hakios_audio_record_fed(stereo, n);
				}
			}
		}
		periods++;
		if (!mic_read_retry(next)) {
			say("mic: the next read could not be queued\n");
			return false;
		}
		next = (next + 1) % MIC_PERIODS;
		if (frames >= MIC_RATE) {
			uint32_t rms = mic_rms(squares, frames);
			uint32_t rms0 = mic_rms(sq0, frames);
			uint32_t rms1 = mic_channels > 1 ? mic_rms(sq1, frames) : 0;
			int db10 = -999;

			if (rms > 0) {
				/* 20 log10(rms / 32768), in tenths, by a table of halvings: good enough to tell loud from quiet */
				uint32_t r = rms;
				int tenths = 0;

				while (r < 16384) {
					r *= 2;
					tenths -= 60;   /* 6.02 dB a halving, near enough */
				}
				db10 = tenths - (int)((32768 - r) * 60 / 16384);
			}
			seconds++;
			if (!for_darwin || seconds <= 3 || seconds % 30 == 0) {
				say("mic: second %u: %u frames (%u periods, %u empty), level %d.%d dBFS (rms %u), peak %u, mean %lld, "
				    "ch0 rms %u peak %u mean %lld, ch1 rms %u peak %u mean %lld, zcr %u Hz; reads %u, errors %u%s%s\n",
				    seconds, frames, periods, empty, db10 / 10, db10 < 0 ? -db10 % 10 : db10 % 10, rms, peak,
				    sum / (int64_t)frames, rms0, peak0, sum0 / (int64_t)frames, rms1, peak1,
				    sum1 / (int64_t)frames, zc / 2, reads_done, read_errors, unmuted ? "" : " (muted)",
				    settled ? "" : " (settling)");
			}
			frames = periods = empty = peak = peak0 = peak1 = zc = 0;
			sum = sum0 = sum1 = 0;
			squares = sq0 = sq1 = 0;
		}
	}
	if (!for_darwin) {
		say("mic: readback summary: %u done, %u errors, ready %#x, sizes %u %u %u %u %u %u %u %u\n", reads_done,
		    read_errors, read_ready, read_sizes[0], read_sizes[1], read_sizes[2], read_sizes[3], read_sizes[4],
		    read_sizes[5], read_sizes[6], read_sizes[7]);
	}
	return true;
}

static void
undo(void)
{
	dsp_off();
	dec1_off();
	dec0_off();
	dmic2_off();
	dmic_pins_restore();
	va_mic_off();
	master_off();
	tx_clocks_off();
	pins_restore();
	reset_restore();
	clocks_off();
}

/* Everything up to the stream's run, in a recording's order; false (and `broken') if any of it fails. */
static bool
path_up(void)
{
	if (!clocks_on()) {
		say("mic: the clocks were not all given: the blocks are not touched\n");
		return false;
	}
	if (path_stage <= 1) {
		return true;
	}
	/* The boot chain may leave the codec rails unvoted. An inherited RPMh
	 * request returns EBUSY and is already sufficient. */
	int codec_s4 = umi_rpmh_vreg_enable("smpa4", 1800);
	int codec_bob = umi_rpmh_vreg_enable("bobc1", 3296);
	say("mic: codec power: S4=%d BOB=%d (0 enabled, EBUSY already voted)\n", codec_s4, codec_bob);
	sleep_ms(5);    /* let the PMIC rails finish ramping before reset */
	if (!reset_release()) {
		return false;
	}
	if (path_stage <= 2) {
		return true;
	}
	if (!pins_on()) {
		return false;
	}
	if (path_stage <= 3) {
		return true;
	}
	if (!tx_clocks_on()) {
		return false;
	}
	if (path_stage <= 4) {
		return true;
	}
	if (!master_on()) {
		return false;
	}
	if (path_stage <= 5) {
		return true;
	}
	sleep_ms(5);    /* ("5 ms for SoundWire's auto-enumeration", wcd938x_bind()) */
	if ((codec_device = codec_wait()) == 0) {
		return false;
	}
	if (path_stage <= 6) {
		return true;
	}
	swr_write(0xf, SWRS_SCP_INT_STATUS_MASK_1, 0x04, 0xf);  /* (swrm_runtime_resume(): broadcast) */
	sleep_ms(10);
	if (!quiet) {
		codec_look();
	}
	if (level < 3) {
		return true;
	}
	if (mic_path) {
		bool ok = bolero_look() && codec_init() && dsp_path_on() && dsp_port_on() && dec1_on();

		if (ok && mic_channels > 1) {
			ok = dec0_on();
		}
		if (ok && adc_on) {
			ok = adc1_on();
		}
		if (ok && mic_channels > 1) {
			ok = adc4_on();
		}
		return ok && datapath_on();
	}
	/* Base mixer path: direct LPASS DMIC1 on decimator 2. */
	return bolero_look() && dmic_pins_on() && dmic2_on() && dsp_path_on() && dsp_port_on();
}

/*
 * mic=4: the path up whenever Darwin opens /dev/hakios-mic, down when it closes it; after three
 * recordings that broke off, no more until the run ends.
 */
static void
for_darwin(void)
{
	int major = cdevsw_add(-1, &mic_cdevsw);
	unsigned recordings = 0, failures = 0;

	ring = kalloc_data(RING_FRAMES * sizeof(int16_t), Z_WAITOK | Z_ZERO);
	if (ring == NULL || major < 0 ||
	    devfs_make_node(makedev(major, 0), DEVFS_CHAR, UID_ROOT, GID_WHEEL, 0666, "hakios-mic") == NULL) {
		say("mic: /dev/hakios-mic cannot be made\n");
		return;
	}
	say("mic: THE MICROPHONE IS DARWIN'S (/dev/hakios-mic) from here on, until the run ends: it listens only while Darwin records\n");
	while (!stopping) {
		uint64_t began, ns;
		bool failed, up;

		if (!darwin_wants) {
			sleep_ms(200);
			continue;
		}
		lck_mtx_lock(&mic_lock);
		if (stopping) {
			lck_mtx_unlock(&mic_lock);
			break;
		}
		recordings++;
		quiet = recordings > 1;
		ring_primed = false;
		ring_skipped = ring_dry = 0;
		ring_read = __atomic_load_n(&ring_written, __ATOMIC_ACQUIRE);
		began = mach_absolute_time();
		say("mic: Darwin records (%u): the path up%s\n", recordings, quiet ? " (the lines that say all went well are not said again)" :
		    "");
		/*
		 * (a bring-up or a start that fails without setting `broken' counts as a failure too: otherwise the three-recordings
		 * limit below never applies and, while Darwin keeps the device open, the path is brought up and undone for ever)
		 */
		up = path_up() && listen(true);
		failed = broken || !up;
		absolutetime_to_nanoseconds(mach_absolute_time() - began, &ns);
		say("mic: Darwin's recording %u %s after %llu.%llu s; last: %s; %llu frames skipped as too late, %llu reads found too little\n",
		    recordings, failed ? "BROKE OFF" : "ended", ns / NSEC_PER_SEC, ns % NSEC_PER_SEC / (NSEC_PER_SEC / 10), last_write,
		    ring_skipped, ring_dry);
		undo();
		lck_mtx_unlock(&mic_lock);
		if (failed) {
			broken = false;
			if (++failures >= 3) {
				say("mic: three recordings broke off: the microphone stays off until the run ends\n");
				break;
			}
			/* (not again until Darwin has closed the device and opened it again) */
			while (darwin_wants && !stopping) {
				sleep_ms(200);
			}
		}
	}
}

static void
mic_thread(__unused void *parameter, __unused wait_result_t result)
{
	say("mic: level %u: %s\n", level, level == 1 ? "a look, after the LPASS's votes and clocks; nothing written to the codec" :
	    level == 2 ? "the codec brought up to answer on SoundWire, nothing of it set; then all undone" :
	    level == 3 ? "the main microphone, as Android records from it, listened to; then all undone" :
	    "the main microphone for Darwin (/dev/hakios-mic), up while Darwin records");
	if (level == 4) {
		for_darwin();
	} else {
		lck_mtx_lock(&mic_lock);
		if (level == 1) {
			if (clocks_on()) {
				sleep_ms(10);
				look();
			} else {
				say("mic: the clocks were not all given: the blocks are not touched\n");
			}
		} else {
			if (path_up() && level >= 3) {
				listen(false);
			}
			say("mic: %s; last: %s\n", broken ? "STOPPED" : level >= 3 ? "listened" : "done", last_write);
		}
		undo();
		lck_mtx_unlock(&mic_lock);
	}
	running = false;
	say("mic: done\n");
	thread_terminate(current_thread());
}

void
hakios_mic_dsp_up(void)
{
	thread_t thread;

	if (!PE_parse_boot_argn("mic", &level, sizeof(level)) || level == 0) {
		return;
	}
	level = level > 4 ? 4 : level;
	PE_parse_boot_argn("mic_secs", &mic_secs, sizeof(mic_secs));
	PE_parse_boot_argn("mic_input", &smic_input, sizeof(smic_input));
	PE_parse_boot_argn("mic_adc", &adc_on, sizeof(adc_on));
	PE_parse_boot_argn("mic_main", &main_timing, sizeof(main_timing));
	PE_parse_boot_argn("mic_test", &test_bits, sizeof(test_bits));
	PE_parse_boot_argn("mic_tap", &tap, sizeof(tap));
	PE_parse_boot_argn("mic_tap_count", &tap_count, sizeof(tap_count));
	PE_parse_boot_argn("mic_tap_start_ms", &tap_start_ms, sizeof(tap_start_ms));
	PE_parse_boot_argn("mic_tap_period_ms", &tap_period_ms, sizeof(tap_period_ms));
	PE_parse_boot_argn("mic_tap_on_ms", &tap_on_ms, sizeof(tap_on_ms));
	PE_parse_boot_argn("mic_stage", &path_stage, sizeof(path_stage));
	PE_parse_boot_argn("mic_reset_mux", &reset_mux, sizeof(reset_mux));
	PE_parse_boot_argn("mic_dmic", &dmic_channel, sizeof(dmic_channel));
	PE_parse_boot_argn("mic_chmask", &mic_chmask, sizeof(mic_chmask));
	PE_parse_boot_argn("mic_path", &mic_path, sizeof(mic_path));
	PE_parse_boot_argn("mic_dmic_probe", &dmic_probe, sizeof(dmic_probe));
	PE_parse_boot_argn("mic_channels", &mic_channels, sizeof(mic_channels));
	mic_secs = mic_secs < 1 ? 1 : mic_secs > 600 ? 600 : mic_secs;
	if (tap) {
		tap_count = tap_count < 1 ? 1 : tap_count > 100 ? 100 : tap_count;
		tap_period_ms = tap_period_ms < 1 ? 1 : tap_period_ms;
		tap_on_ms = tap_on_ms < 1 ? 1 : tap_on_ms > tap_period_ms ? tap_period_ms : tap_on_ms;
		say("mic: haptic test: %u pulses, %u ms on every %u ms, from %u ms\n", tap_count, tap_on_ms, tap_period_ms,
		    tap_start_ms);
	}
	running = true;
	if (kernel_thread_start(mic_thread, NULL, &thread) != KERN_SUCCESS) {
		running = false;
		return;
	}
	thread_deallocate(thread);
}

void
hakios_mic_dsp_down(void)
{
	stopping = true;
	if (running) {
		lck_mtx_lock(&mic_lock);
		undo();
		lck_mtx_unlock(&mic_lock);
	}
}
