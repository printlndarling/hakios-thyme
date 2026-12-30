/*
 * THYME DSI backlight control.
 *
 * The panel selected by the boot firmware is Xiaomi's "42 02 0a" command-mode
 * AMOLED panel. Its device tree says bl_ctrl_dcs and a 12-bit brightness range
 * (0 through 0xfff), so this driver sends DCS 0x51 through the DSI command DMA
 * path the firmware left enabled.
 *
 * The bootloader already powers the panel and its clocks. This driver only
 * verifies that the display block and its register bus are alive, maps DSI0,
 * and keeps the programmed brightness in kern.hakios.brightness. The userspace
 * CoreBrightness hooks translate iOS slider changes into writes to that sysctl.
 */
#include <kern/clock.h>
#include <kern/locks.h>
#include <libkern/libkern.h>
#include <mach/mach_time.h>
#include <mach/mach_types.h>
#include <os/atomic_private.h>
#include <pexpert/device_tree.h>
#include <pexpert/pexpert.h>
#include <sys/hakios.board.h>
#include <sys/sysctl.h>
#include <sys/systm.h>
#include <vm/vm_kern.h>

extern vm_offset_t ml_io_map(vm_offset_t phys_addr, vm_size_t size);
extern void loader_log_putc(char c);
extern uint64_t kvtophys(vm_offset_t va);
extern lck_mtx_t hakios_smmu_lock __attribute__((weak));

#define GCC_PHYS                   hakios_board_addr("gcc", 0x00100000UL)
#define DISPCC_PHYS                hakios_board_addr("dispcc", 0x0af00000UL)
#define DSI0_PHYS                  hakios_board_addr("dsi0", 0x0ae94000UL)
#define INTF1_PHYS                 hakios_board_addr("intf", 0x0ae6b800UL)
#define MDP_PHYS                   hakios_board_addr("mdp", 0x0ae01000UL)
#define MDP_SIZE                   0x30000UL
#define MDP_HW_VERSION             0x0000u
#define MDP_CTL_BASE(i)            (0x1000u + (i) * 0x200u)
#define MDP_CTL_TOP                0x014u
#define MDP_CTL_ACTIVE_CFG         0x0e0u
#define MDP_CTL_INTF_ACTIVE        0x0f4u
#define MDP_CTL_FETCH_PIPE_ACTIVE  0x0fcu
#define MDP_VIG_BASE(i)            (0x4000u + (i) * 0x2000u)
#define MDP_DMA_BASE(i)            (0x24000u + (i) * 0x2000u)
#define SSPP_SRC_SIZE              0x000u
#define SSPP_OUT_SIZE              0x00cu
#define SSPP_SRC0_ADDR             0x014u
#define SSPP_SRC_YSTRIDE0          0x024u
#define SSPP_SRC_FORMAT            0x030u
#define SSPP_SRC_UNPACK_PATTERN    0x034u
#define APPS_SMMU_PHYS             0x15000000UL
#define APPS_SMMU_SIZE             0x2000UL
#define SMMU_SCR0                  0x000u
#define SMMU_IDR0                  0x020u
#define SMMU_SMR(n)                (0x800u + 4u * (n))
#define SMMU_S2CR(n)               (0xc00u + 4u * (n))
#define SMMU_IDR1                  0x024u
#define SMMU_CBAR(n)               (4u * (n))
#define SMMU_CBA2R(n)              (0x800u + 4u * (n))
#define SMMU_CB_SCTLR              0x00u
#define SMMU_CB_TCR2               0x10u
#define SMMU_CB_TTBR0              0x20u
#define SMMU_CB_TCR                0x30u
#define SMMU_CB_FSR                0x58u
#define MDP_CTL_LAYER0             0x000u
#define MDP_CTL_FLUSH              0x018u
#define MDP_CTL_LAYER0_EXT         0x040u
#define SSPP_SRC_IMG_SIZE          0x004u
#define SSPP_SRC_OP_MODE           0x038u

#define INTF_TIMING_ENGINE_EN      0x000
#define INTF_TEAR_MDP_VSYNC_SEL    0x280
#define INTF_TEAR_TEAR_CHECK_EN    0x284
#define INTF_TEAR_SYNC_CONFIG_VSYNC 0x288
#define INTF_TEAR_SYNC_CONFIG_HEIGHT 0x28c
#define INTF_TEAR_SYNC_WRCOUNT     0x290
#define INTF_TEAR_VSYNC_INIT_VAL   0x294
#define INTF_TEAR_INT_COUNT_VAL    0x298
#define INTF_TEAR_SYNC_THRESH      0x29c
#define INTF_TEAR_START_POS        0x2a0
#define INTF_TEAR_OUT_LINE_COUNT   0x2ac
#define INTF_TEAR_LINE_COUNT       0x2b0
#define INTF_TEAR_AUTOREFRESH_CFG  0x2b4

#define GCC_DISP_AHB_CBCR          0x0b00c
#define DISPCC_MDSS_CORE_GDSCR     0x3000
#define DISPCC_MDSS_AHB_CBCR       0x2080

#define DSI_CTRL                   0x0004
#define DSI_STATUS                 0x0008
#define DSI_CMD_DMA_CTRL           0x0038
#define DSI_CMD_DMA_CTRL_LOW_POWER (1u << 26)   /* the device tree's dsi_lp_mode for the timing switch */
#define DSI_COMMAND_MODE_DMA_CTRL  0x003c
#define DSI_DMA_CMD_LENGTH         0x004c
#define DSI_TRIG_CTRL              0x0084
#define DSI_CMD_MODE_DMA_SW_TRIGGER 0x0090
#define DSI_INT_CTRL               0x0110
#define DSI_TEST_PATTERN_GEN_CTRL  0x015c
#define DSI_TEST_PATTERN_GEN_CMD_DMA_INIT_VAL 0x017c
#define DSI_TPG_DMA_FIFO_RESET     0x01ec

#define DSI_CTRL_ENABLE            (1u << 0)
#define DSI_CTRL_CMD_MODE_EN       (1u << 2)
#define DSI_STATUS_CMD_BUSY        ((1u << 1) | (1u << 2))
#define DSI_INT_CMD_DMA_DONE       (1u << 0)
#define DSI_INT_CMD_DMA_DONE_MASK  (1u << 24)

#define CBCR_ENABLE                (1u << 0)
#define CBCR_OFF                   (1u << 31)
#define GDSC_POWER_ON              (1u << 31)

#define THYME_BL_MIN_LEVEL         80u
#define THYME_BL_MAX_LEVEL         4095u
#define THYME_BL_DEFAULT_PERMILLE  600
#define THYME_BL_ANDROID_MAX       2047u

struct hakios_display_scan {
	int ok;
	uint32_t lines;
	uint32_t shown;
	uint32_t millihz;
	uint64_t line_ns, frame_ns;
};

static vm_offset_t gcc_map, dispcc_map, dsi0, intf1;
static struct hakios_display_scan te_scan;
static bool te_command_mode;
static uint32_t te_initial, te_idle_start;
static bool brightness_ready;
static int brightness_permille = THYME_BL_DEFAULT_PERMILLE;
static int backlight_factor = 1000;
static uint32_t brightness_last_level = ~0u;
static unsigned brightness_logs;
static uint32_t disp_blank_enabled;
static bool display_blanked;
static uint32_t display_blank_off_count, display_blank_on_count, display_blank_errs;

/*
 * The rate the framebuffer may use. It stays 60 until the full panel timing
 * sequence has actually been accepted: pacing at 90 into a panel that did not
 * switch produces the late-swap ghosting seen in the seq=1 runs.
 */
int hakios_panel_refresh_hz = 60;

/*
 * The framebuffer starts before this driver and announces the 60 Hz it sees
 * then. It offers this so that the new rate is announced after the panel has
 * actually switched. A framebuffer without it (another phone) leaves the weak
 * symbol undefined.
 */
extern void hakios_fb_publish_refresh(void) __attribute__((weak));

static LCK_GRP_DECLARE(brightness_lck_grp, "hakios-brightness");
static LCK_MTX_DECLARE(brightness_mtx, &brightness_lck_grp);

static void
tell(const char *format, ...) __printflike(1, 2);

static void
tell(const char *format, ...)
{
	char line[256];
	va_list list;

	va_start(list, format);
	vsnprintf(line, sizeof(line), format, list);
	va_end(list);
	for (const char *c = line; *c != 0; c++) {
		loader_log_putc(*c);
	}
	printf("%s", line);
}

static inline uint32_t
rd(vm_offset_t base, uint32_t offset)
{
	return *(volatile uint32_t *)(base + offset);
}

static inline void
wr(vm_offset_t base, uint32_t offset, uint32_t value)
{
	__asm__ volatile("dmb oshst" ::: "memory");
	*(volatile uint32_t *)(base + offset) = value;
	__asm__ volatile("dsb osh" ::: "memory");
}

/*
 * A read of a clocked block while its clock is off can hang the interconnect.
 * Check GCC first, then DISPCC's power and AHB clock, before touching DSI.
 */
static bool
display_regs_alive(void)
{
	uint32_t value;

	if (gcc_map == 0 || dispcc_map == 0) {
		return false;
	}
	value = rd(gcc_map, GCC_DISP_AHB_CBCR & 0xfffu);
	if (value == ~0u || !(value & CBCR_ENABLE) || (value & CBCR_OFF)) {
		return false;
	}
	value = rd(dispcc_map, DISPCC_MDSS_CORE_GDSCR);
	if (value == ~0u || !(value & GDSC_POWER_ON)) {
		return false;
	}
	value = rd(dispcc_map, DISPCC_MDSS_AHB_CBCR);
	return value != ~0u && (value & CBCR_ENABLE) && !(value & CBCR_OFF);
}

static bool
clock_on(vm_offset_t base, uint32_t cbcr, const char *name)
{
	uint32_t value = rd(base, cbcr);

	if (value == ~0u) {
		return false;
	}
	if (!(value & CBCR_ENABLE) || (value & CBCR_OFF)) {
		wr(base, cbcr, value | CBCR_ENABLE);
		delay_for_interval(10, NSEC_PER_MSEC);
		value = rd(base, cbcr);
	}
	if (!(value & CBCR_ENABLE) || (value & CBCR_OFF)) {
		tell("display: the %s clock does not take (%#x): brightness unavailable\n", name, value);
		return false;
	}
	return true;
}

static uint32_t
permille_to_level(int permille)
{
	if (permille <= 0) {
		return THYME_BL_MIN_LEVEL;
	}
	if (permille >= 1000) {
		return THYME_BL_MAX_LEVEL;
	}
	return THYME_BL_MIN_LEVEL +
	    ((THYME_BL_MAX_LEVEL - THYME_BL_MIN_LEVEL) * (uint32_t)permille + 500u) / 1000u;
}

/*
 * Send a run of 32-bit words through the DSI command DMA path the firmware
 * left enabled. The first word is the packet header (0xc0, the 0x39
 * long-write data type and the payload length); the words after it are the
 * payload four bytes each, least significant byte first. The controller's DMA
 * and trigger state is restored whether the transfer finishes or not.
 */
static bool dsi_lp_command;      /* the panel's timing switch is a dsi_lp_mode command set */

static bool
dsi_send_words(const uint32_t *words, unsigned count)
{
	uint32_t old_dma_ctrl, old_trig, old_cmd_dma = 0;
	bool done = false;

	if (count == 0 || count > 9) {
		return false;
	}
	if (!brightness_ready || dsi0 == 0 || !display_regs_alive()) {
		return false;
	}
	if ((rd(dsi0, DSI_CTRL) & (DSI_CTRL_ENABLE | DSI_CTRL_CMD_MODE_EN)) !=
	    (DSI_CTRL_ENABLE | DSI_CTRL_CMD_MODE_EN)) {
		return false;
	}
	for (unsigned i = 0; i < 40; i++) {
		if (!display_regs_alive()) {
			return false;
		}
		if ((rd(dsi0, DSI_STATUS) & DSI_STATUS_CMD_BUSY) == 0) {
			break;
		}
		if (i == 39) {
			return false;
		}
		delay_for_interval(50, NSEC_PER_USEC);
	}

	old_dma_ctrl = rd(dsi0, DSI_COMMAND_MODE_DMA_CTRL);
	old_trig = rd(dsi0, DSI_TRIG_CTRL);
	if (dsi_lp_command) {
		old_cmd_dma = rd(dsi0, DSI_CMD_DMA_CTRL);
		wr(dsi0, DSI_CMD_DMA_CTRL, old_cmd_dma | DSI_CMD_DMA_CTRL_LOW_POWER);
	}
	wr(dsi0, DSI_INT_CTRL,
	    (rd(dsi0, DSI_INT_CTRL) & ~DSI_INT_CMD_DMA_DONE_MASK) | DSI_INT_CMD_DMA_DONE);
	if ((old_trig & 0xfu) != 0x4u) {
		wr(dsi0, DSI_TRIG_CTRL, (old_trig & ~0xfu) | 0x4u);
	}
	wr(dsi0, DSI_TEST_PATTERN_GEN_CTRL, 0x00030006u);
	for (unsigned i = 0; i < count; i++) {
		wr(dsi0, DSI_TEST_PATTERN_GEN_CMD_DMA_INIT_VAL, words[i]);
	}
	wr(dsi0, DSI_COMMAND_MODE_DMA_CTRL, (old_dma_ctrl & ~0xc0000000u) | 0x14000000u);
	wr(dsi0, DSI_DMA_CMD_LENGTH, count * 4u);
	wr(dsi0, DSI_CMD_MODE_DMA_SW_TRIGGER, 1u);
	for (unsigned i = 0; i < 100; i++) {
		if (rd(dsi0, DSI_INT_CTRL) & DSI_INT_CMD_DMA_DONE) {
			wr(dsi0, DSI_INT_CTRL,
			    (rd(dsi0, DSI_INT_CTRL) & ~DSI_INT_CMD_DMA_DONE_MASK) | DSI_INT_CMD_DMA_DONE);
			done = true;
			break;
		}
		delay_for_interval(50, NSEC_PER_USEC);
	}
	wr(dsi0, DSI_TEST_PATTERN_GEN_CTRL, 0u);
	wr(dsi0, DSI_TPG_DMA_FIFO_RESET, 1u);
	delay_for_interval(2, NSEC_PER_USEC);
	wr(dsi0, DSI_TPG_DMA_FIFO_RESET, 0u);
	wr(dsi0, DSI_COMMAND_MODE_DMA_CTRL, old_dma_ctrl);
	if ((old_trig & 0xfu) != 0x4u) {
		wr(dsi0, DSI_TRIG_CTRL, old_trig);
	}
	if (dsi_lp_command) {
		wr(dsi0, DSI_CMD_DMA_CTRL, old_cmd_dma);
	}
	return done;
}

/* One DCS long write: the command byte and its parameters, up to 32 bytes. */
static bool
dsi_send_long(const uint8_t *payload, unsigned length)
{
	uint32_t words[1 + 8];
	unsigned count = 1 + (length + 3) / 4;

	if (length == 0 || length > 32) {
		return false;
	}
	words[0] = 0xc0390000u | length;
	for (unsigned i = 1; i < count; i++) {
		words[i] = 0;
	}
	for (unsigned i = 0; i < length; i++) {
		words[1 + i / 4] |= (uint32_t)payload[i] << (8 * (i % 4));
	}
	return dsi_send_words(words, count);
}

/*
 * One DCS short write: data type 0x15 and one or two parameters. The panel's
 * timing-switch commands (0x2f and 0x26) use this form in the device tree;
 * sending them as long writes wedges the command DMA and every later
 * brightness command is skipped (logs/190626-run.log).
 */
static bool
dsi_send_short(const uint8_t *payload, unsigned length)
{
	uint32_t dt, word;

	if (length == 0 || length > 2) {
		return false;
	}
	/* MSM DSI command DMA short packet: 1 word = [cmd, param, dt, 0x80 (LAST, !LONG)] */
	dt = length == 2 ? 0x15u : 0x05u;
	word = 0x80000000u | (dt << 16) |
	    ((length == 2 ? (uint32_t)payload[1] : 0u) << 8) |
	    (uint32_t)payload[0];
	return dsi_send_words(&word, 1);
}

static void wait_dma_idle_brief(void);

static bool
send_backlight(uint32_t level)
{
	uint8_t payload[3];

	if (level > THYME_BL_MAX_LEVEL) {
		level = THYME_BL_MAX_LEVEL;
	}
	payload[0] = 0x51;
	payload[1] = (level >> 8) & 0xff;
	payload[2] = level & 0xff;
	wait_dma_idle_brief();
	return dsi_send_long(payload, sizeof(payload));
}

static bool
send_dcs_short1(uint8_t cmd)
{
	bool ok = false;

	for (unsigned attempt = 0; attempt < 3 && !ok; attempt++) {
		if (attempt != 0) {
			delay_for_interval(5, NSEC_PER_MSEC);
		}
		wait_dma_idle_brief();
		ok = dsi_send_short(&cmd, 1);
	}
	return ok;
}

static bool
send_display_power(bool on)
{
	bool ok = true;

	if (on) {
		if (disp_blank_enabled >= 2u) {
			ok = send_dcs_short1(0x11u);
			delay_for_interval(120, NSEC_PER_MSEC);
		}
		if (!send_dcs_short1(0x29u)) {
			ok = false;
		}
	} else {
		if (!send_dcs_short1(0x28u)) {
			ok = false;
		}
		if (disp_blank_enabled >= 2u) {
			delay_for_interval(20, NSEC_PER_MSEC);
			if (!send_dcs_short1(0x10u)) {
				ok = false;
			}
		}
	}
	return ok;
}

/*
 * The panel's own timing switch, from the live device tree's J2 panel node
 * (timing@0 60 Hz, timing@1 90 Hz): the vendor page F0, the B4 timing table
 * for the mode, then DCS 0x2f (the rate) and 0x26. The framebuffer must make
 * frames at the same rate (fb_hz=90); switching only the panel would leave a
 * 90 Hz scan behind 60 Hz content.
 */
static const uint8_t panel_page_f0[] = {
	0xf0, 0x55, 0xaa, 0x52, 0x08, 0x00,
};
static const uint8_t panel_b4_60[] = {
	0xb4, 0xcb, 0xbb, 0xbb, 0xaa, 0x99, 0x77, 0x66, 0x00, 0x00,
	0x00, 0xb4, 0xd0, 0xd0, 0xd0, 0xd0, 0xd0, 0x86, 0x86, 0x3c,
	0x3c, 0xf2, 0xf2, 0xa8, 0xa8, 0x36, 0x36, 0x36, 0x36, 0x0a,
};
static const uint8_t panel_b4_90[] = {
	0xb4, 0x98, 0x88, 0x88, 0x77, 0x66, 0x55, 0x44, 0x00, 0x00,
	0x00, 0x60, 0xb8, 0xb8, 0xb8, 0xb8, 0xb8, 0xc8, 0xc8, 0xd8,
	0xd8, 0xe8, 0xe8, 0xf8, 0xf8, 0x48, 0x48, 0x48, 0x48, 0x0a,
};

/*
 * Panel 0A (qcom,mdss_dsi_j2s_mp_42_02_0a_dsc_cmd, primary on thyme):
 *   F0 page 0, B4 table, DCS 0x2f (0x01/0x04), DCS 0x26 (0x01/0x02).
 * Panel 0B (qcom,mdss_dsi_j2s_mp_42_02_0b_dsc_cmd):
 *   60 Hz -> DCS 0x2f 0x01; 90 Hz -> DCS 0x2f 0x02.
 *
 * NOTE: On SM8250 DSI TPG command-DMA FIFO, 1-word short packets (dsi_send_short)
 * are silently ignored by the panel, whereas 2-word DCS long writes (0x39,
 * dsi_send_long) reliably reach the panel (verified live via INTF_1 TE readout).
 * Wait for the DMA-idle window before each packet so command DMA never collides
 * with MDP autorefresh.
 *
 * sequence=0: Panel 0A full sequence via dsi_send_long (F0, B4, 2f 04/01, 26 02/01)
 * sequence=1: Panel 0B fallback via dsi_send_long (2f 02/01)
 */
static void
wait_dma_idle_brief(void)
{
	if (intf1 == 0 || !display_regs_alive()) {
		return;
	}
	for (unsigned w = 0; w < 200; w++) {
		if ((rd(intf1, INTF_TEAR_LINE_COUNT) & 0xffffu) >= 2340u) {
			return;
		}
		delay_for_interval(100, NSEC_PER_USEC);
	}
}

static bool
send_panel_timing_cmd(uint32_t hz, uint32_t sequence)
{
	if (sequence == 1) {
		uint8_t rate_0b[2] = { 0x2f, hz >= 90 ? 0x02 : 0x01 };
		tell("display: THYME panel timing (0B long): 2f %#x\n", rate_0b[1]);
		wait_dma_idle_brief();
		return dsi_send_long(rate_0b, sizeof(rate_0b));
	}
	const uint8_t *b4 = hz >= 90 ? panel_b4_90 : panel_b4_60;
	uint8_t rate[2] = { 0x2f, hz >= 90 ? 0x04 : 0x01 };
	uint8_t mode[2] = { 0x26, hz >= 90 ? 0x02 : 0x01 };
	tell("display: THYME panel timing (0A long): F0 + B4 + 2f %#x + 26 %#x\n", rate[1], mode[1]);
	wait_dma_idle_brief();
	if (!dsi_send_long(panel_page_f0, sizeof(panel_page_f0))) return false;
	if (!dsi_send_long(b4, 30)) return false;
	if (!dsi_send_long(rate, sizeof(rate))) return false;
	return dsi_send_long(mode, sizeof(mode));
}

static bool
send_panel_timing(uint32_t hz, uint32_t sequence)
{
	bool ok;

	/* the device tree marks the timing-switch command as "dsi_lp_mode" */
	dsi_lp_command = true;
	ok = send_panel_timing_cmd(hz, sequence);
	dsi_lp_command = false;
	return ok;
}

SYSCTL_DECL(_kern_hakios);

/*
 * panel_dsi_probe=1: sample the DSI controller's status and TE registers after
 * the panel timing sequence. The INTF block is not readable on THYME
 * (display_probe hangs before user space), so the DSI controller is the only
 * live display block that can tell us where the panel's TE is.
 */
/*
 * panel_te_rate=1: count the edges of the panel's TE line (the device tree's platform-te-gpio,
 * pin 66) for about a second. A TE pulse starts every scan, so the count is the panel's real
 * refresh rate: neither the DSI status bits nor the INTF frame counter (not readable on THYME)
 * show it. A pin that never moves reads 0 edges.
 */
/*
 * panel_te_probe=1: count the edges of the panel's TE line itself. TE is the
 * panel's own "I am about to scan" pulse, so its rate is the panel's real
 * refresh rate — the only direct readout on THYME (the INTF block is unsafe
 * and the DSI status bits say nothing about the scan). The device tree's
 * platform-te-gpio is pin 66; the pad's IO register bit 0 is the level
 * whatever function the pin is muxed to. DCS 0x35 (set tear on) is sent
 * first because the panel may only drive TE once asked.
 */
static void
panel_te_count(const char *label)
{
	vm_offset_t tlmm = ml_io_map(0x0f100000, 0x100000);
	uint64_t began = 0, now = 0;
	unsigned edges = 0;
	uint32_t previous;

	if (tlmm == 0) {
		tell("display: TE %s: TLMM is not mapped\n", label);
		return;
	}
	previous = rd(tlmm, 0x1000 * 66 + 4) & 1u;
	absolutetime_to_nanoseconds(mach_absolute_time(), &began);
	do {
		for (unsigned n = 0; n < 20000; n++) {
			uint32_t level = rd(tlmm, 0x1000 * 66 + 4) & 1u;

			if (level != previous) {
				edges++;
				previous = level;
			}
		}
		absolutetime_to_nanoseconds(mach_absolute_time(), &now);
	} while (now - began < NSEC_PER_SEC);
	tell("display: TE %s: pin 66 config %#x, %u edges in %llu ms\n",
	    label, rd(tlmm, 0x1000 * 66), edges, (now - began) / NSEC_PER_MSEC);
}

static void
panel_te_probe(void)
{
	uint8_t te_on[2] = { 0x35, 0x00 };
	uint8_t te_on_both[2] = { 0x35, 0x02 };
	uint32_t dcs = 0, rate_gpio = 0;
	vm_offset_t tlmm;

	/* the read-only count: what the TE line does as the loader left it */
	panel_te_count("default");
	tlmm = ml_io_map(0x0f100000, 0x100000);
	if (tlmm != 0) {
		tell("display: TE probe: pin 50 (disp-rate) config %#x, level %u\n",
		    rd(tlmm, 0x1000 * 50), rd(tlmm, 0x1000 * 50 + 4) & 1u);
	}
	/*
	 * Both steps below change panel or pad state and are opt-in: a run that
	 * also re-muxed pin 66 hung the kernel (2026-11-09), so each is isolated
	 * and tested on its own.
	 */
	if (PE_parse_boot_argn("panel_te_dcs", &dcs, sizeof(dcs)) && dcs) {
		if (dsi_send_short(te_on, sizeof(te_on))) {
			delay_for_interval(20, NSEC_PER_MSEC);
			panel_te_count("after 0x35 00");
		}
		if (dsi_send_short(te_on_both, sizeof(te_on_both))) {
			delay_for_interval(20, NSEC_PER_MSEC);
			panel_te_count("after 0x35 02");
		}
	}
	/*
	 * The vendor display driver holds GPIO 50 (mi,mdss-dsi-panel-disp-rate-gpio)
	 * high as an output for the whole session; the loader leaves it
	 * unconfigured and low. Raise it and see whether the panel starts
	 * scanning the way the DSI switch asked.
	 */
	if (PE_parse_boot_argn("panel_rate_gpio", &rate_gpio, sizeof(rate_gpio)) && rate_gpio && tlmm != 0) {
		uint32_t config = rd(tlmm, 0x1000 * 50);

		wr(tlmm, 0x1000 * 50, (config & ~0x3cu) | (1u << 9) | (7u << 6));
		wr(tlmm, 0x1000 * 50 + 4, 2u);
		delay_for_interval(20, NSEC_PER_MSEC);
		tell("display: TE probe: pin 50 now config %#x, level %u\n",
		    rd(tlmm, 0x1000 * 50), rd(tlmm, 0x1000 * 50 + 4) & 1u);
		panel_te_count("after disp-rate gpio high");
	}
}

static void
panel_te_rate(void)
{
	vm_offset_t tlmm = ml_io_map(0x0f100000, 0x100000);
	const uint32_t pin = 66;
	uint32_t previous, bit0 = 0, bit2 = 0;
	uint64_t began = 0, now = 0, ns;

	if (tlmm != 0) {
		tell("display: TE pin %u: config %#x, level %u\n", pin, rd(tlmm, 0x1000 * pin),
		    rd(tlmm, 0x1000 * pin + 4) & 1);
	}
	if (!brightness_ready || dsi0 == 0 || !display_regs_alive()) {
		tell("display: TE rate: the DSI controller is not ready\n");
		return;
	}
	/*
	 * The DSI status bits 0 and 2 move with the command DMA. Their rate over a second, measured
	 * with the kernel's clock and no sleeps in the loop, says how often the panel's memory is
	 * pushed: the rate the panel really scans at.
	 */
	previous = rd(dsi0, DSI_STATUS);
	absolutetime_to_nanoseconds(mach_absolute_time(), &began);
	do {
		for (unsigned n = 0; n < 1000; n++) {
			uint32_t status = rd(dsi0, DSI_STATUS);
			uint32_t changed = status ^ previous;

			if (changed & 1u) {
				bit0++;
			}
			if (changed & 4u) {
				bit2++;
			}
			previous = status;
		}
		absolutetime_to_nanoseconds(mach_absolute_time(), &now);
	} while (now - began < NSEC_PER_SEC);
	ns = now - began;
	tell("display: DSI status over %llu ms: bit 0 changed %u times, bit 2 %u\n", ns / NSEC_PER_MSEC, bit0, bit2);
}

static void
dsi_probe(void)
{
	uint32_t transitions[32] = { 0 };
	uint32_t previous, te_ctl, te_start, te_end, te_cnt, trig, dma, int0, int1;

	if (!brightness_ready || dsi0 == 0 || !display_regs_alive()) {
		return;
	}
	delay_for_interval(200, NSEC_PER_MSEC);
	te_ctl = rd(dsi0, 0x00ac);
	te_start = rd(dsi0, 0x00b0);
	te_end = rd(dsi0, 0x00b4);
	te_cnt = rd(dsi0, 0x00b8);
	trig = rd(dsi0, DSI_TRIG_CTRL);
	dma = rd(dsi0, DSI_COMMAND_MODE_DMA_CTRL);
	int0 = rd(dsi0, DSI_INT_CTRL);
	previous = rd(dsi0, DSI_STATUS);
	for (unsigned n = 0; n < 1000; n++) {
		uint32_t status, changed;

		delay_for_interval(100, NSEC_PER_USEC);
		status = rd(dsi0, DSI_STATUS);
		changed = status ^ previous;
		for (unsigned bit = 0; bit < 32; bit++) {
			if (changed & (1u << bit)) {
				transitions[bit]++;
			}
		}
		previous = status;
	}
	int1 = rd(dsi0, DSI_INT_CTRL);
	tell("display: DSI probe: te_ctl=%#x start=%#x end=%#x cnt=%#x trig=%#x dma=%#x int0=%#x int1=%#x status=%#x\n",
	    te_ctl, te_start, te_end, te_cnt, trig, dma, int0, int1, previous);
	for (unsigned bit = 0; bit < 32; bit++) {
		if (transitions[bit] >= 3) {
			tell("display: DSI probe: status bit %u changed %u times in 100 ms\n", bit, transitions[bit]);
		}
	}
}

static void
apply_backlight_locked(const char *tag)
{
	uint32_t level;

	if (backlight_factor <= 0) {
		level = 0;
	} else {
		int eff = (brightness_permille * backlight_factor + 500) / 1000;
		level = permille_to_level(eff);
	}
	if (disp_blank_enabled && display_blanked && level > 0) {
		bool pon = send_display_power(true);
		if (pon) {
			display_blanked = false;
			display_blank_on_count++;
		} else {
			display_blank_errs++;
		}
		tell("display: THYME mode=%u wake (%s, on=%u errs=%u)\n",
		    disp_blank_enabled, pon ? "ok" : "failed", display_blank_on_count, display_blank_errs);
	}
	uint32_t last_level = os_atomic_load(&brightness_last_level, relaxed);
	if (level != last_level) {
		bool ok = false;
		for (unsigned attempt = 0; attempt < 3 && !ok; attempt++) {
			if (attempt != 0) {
				delay_for_interval(5, NSEC_PER_MSEC);
			}
			ok = send_backlight(level);
		}
		bool was_zero = (last_level == 0);
		if (ok) {
			os_atomic_store(&brightness_last_level, level, relaxed);
		}
		if (brightness_logs < 48 || !ok || level == 0 || was_zero) {
			brightness_logs++;
			tell("display: THYME backlight %s bright=%d factor=%d -> DCS 0x51 level %u (%s)\n",
			    tag, brightness_permille, backlight_factor, level, ok ? "ok" : "skipped");
		}
	}
	if (disp_blank_enabled && !display_blanked && level == 0) {
		bool poff = send_display_power(false);
		if (poff) {
			display_blanked = true;
			display_blank_off_count++;
		} else {
			display_blank_errs++;
		}
		tell("display: THYME mode=%u blank (%s, off=%u errs=%u)\n",
		    disp_blank_enabled, poff ? "ok" : "failed", display_blank_off_count, display_blank_errs);
	}
}

static int
sysctl_brightness(__unused struct sysctl_oid *oidp, __unused void *arg1, __unused int arg2,
    struct sysctl_req *req)
{
	int value = brightness_permille, error;

	error = sysctl_io_number(req, value, sizeof(value), &value, NULL);
	if (error != 0 || req->newptr == 0) {
		return error;
	}
	if (value < 0) {
		value = 0;
	}
	if (value > 1000) {
		value = 1000;
	}
	lck_mtx_lock(&brightness_mtx);
	brightness_permille = value;
	apply_backlight_locked("slider");
	lck_mtx_unlock(&brightness_mtx);
	return 0;
}

SYSCTL_PROC(_kern_hakios, OID_AUTO, brightness,
    CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_ANYBODY | CTLFLAG_LOCKED, NULL, 0,
    sysctl_brightness, "I", "display brightness in permille (0..1000)");

static int
sysctl_backlight_factor(__unused struct sysctl_oid *oidp, __unused void *arg1, __unused int arg2,
    struct sysctl_req *req)
{
	int value = backlight_factor, error;

	error = sysctl_io_number(req, value, sizeof(value), &value, NULL);
	if (error != 0 || req->newptr == 0) {
		return error;
	}
	if (value < 0) {
		value = 0;
	}
	if (value > 1000) {
		value = 1000;
	}
	lck_mtx_lock(&brightness_mtx);
	backlight_factor = value;
	apply_backlight_locked("factor");
	lck_mtx_unlock(&brightness_mtx);
	return 0;
}

/* SLPI's under-OLED ALS reads Android's backlight scale. Use the last level
 * accepted by DSI so the panel floor and blanking are reflected in that value. */
int hakios_display_backlight_level_2047(void);
int
hakios_display_backlight_level_2047(void)
{
	uint32_t level = os_atomic_load(&brightness_last_level, relaxed);

	if (level == ~0u) {
		level = permille_to_level(THYME_BL_DEFAULT_PERMILLE);
	}
	return (level * THYME_BL_ANDROID_MAX + THYME_BL_MAX_LEVEL / 2) / THYME_BL_MAX_LEVEL;
}

bool hakios_display_is_blanked(void);
bool
hakios_display_is_blanked(void)
{
	return display_blanked;
}


/*
 * SM8250 DPU 6.0 command-mode TE synchronization (INTF_1 at 0x0ae6b800).
 * Reads only — never modifies bootloader DPU pipe/autorefresh registers.
 * Allows MiniIOMobileFramebuffer to lock VSync to the real panel TE and copy
 * the staging buffer strictly inside the DMA-idle window (zero tearing/ghosting).
 */
int
hakios_display_command_mode(void)
{
	return __atomic_load_n(&te_scan.ok, __ATOMIC_ACQUIRE) && te_command_mode;
}

const struct hakios_display_scan *
hakios_display_scan(void)
{
	return __atomic_load_n(&te_scan.ok, __ATOMIC_ACQUIRE) ? &te_scan : NULL;
}

uint32_t
hakios_display_line(uint32_t *frame)
{
	uint32_t raw, line;

	if (intf1 == 0 || !__atomic_load_n(&te_scan.ok, __ATOMIC_ACQUIRE)) {
		return 0;
	}
	if (!display_regs_alive()) {
		tell("display: TE clock/power dropped; disabling TE sync\n");
		__atomic_store_n(&te_scan.ok, 0, __ATOMIC_RELEASE);
		intf1 = 0;
		return 0;
	}
	raw = rd(intf1, INTF_TEAR_INT_COUNT_VAL) & 0xffffu;
	if (frame != NULL) {
		*frame = 0;
	}
	line = raw >= te_initial ? raw - te_initial : 0;
	return line < te_scan.lines ? line : te_scan.lines - 1;
}

uint64_t
hakios_display_next_frame_ns(void)
{
	uint32_t line;

	if (!__atomic_load_n(&te_scan.ok, __ATOMIC_ACQUIRE)) {
		return 0;
	}
	line = hakios_display_line(NULL);
	if (!__atomic_load_n(&te_scan.ok, __ATOMIC_ACQUIRE)) {
		return 0;
	}
	return (uint64_t)(te_scan.lines - line) * te_scan.line_ns;
}

int
hakios_display_wait_copy(uint64_t copy_ns, uint64_t limit_ns)
{
	uint64_t start = mach_absolute_time(), elapsed;
	uint64_t budget;

	if (!hakios_display_command_mode()) {
		return 0;
	}
	if (copy_ns < 500000ULL) {
		copy_ns = 1400000ULL;
	}
	uint64_t idle_ns = (uint64_t)(te_scan.lines > te_idle_start ? te_scan.lines - te_idle_start : 0) * te_scan.line_ns;
	if (te_scan.frame_ns < 13000000ULL) {
		budget = copy_ns + 450000ULL;
		if (idle_ns > 1000000ULL && budget > idle_ns - 600000ULL) {
			budget = idle_ns - 600000ULL;
		}
	} else {
		budget = copy_ns + copy_ns / 4 + 400000ULL;
	}
	uint32_t early_check = te_idle_start > 16u ? te_idle_start - 16u : te_idle_start;
	for (;;) {
		uint32_t before = hakios_display_line(NULL);
		if (!__atomic_load_n(&te_scan.ok, __ATOMIC_ACQUIRE)) {
			return 0;
		}
		uint32_t written = rd(intf1, INTF_TEAR_LINE_COUNT) & 0xffffu;
		uint32_t phase = hakios_display_line(NULL);
		if (!__atomic_load_n(&te_scan.ok, __ATOMIC_ACQUIRE)) {
			return 0;
		}
		uint64_t used = (uint64_t)phase * te_scan.line_ns;
		if (phase >= before && phase >= early_check && written >= te_scan.shown &&
		    used < te_scan.frame_ns && budget < te_scan.frame_ns - used) {
			return 1;
		}
		absolutetime_to_nanoseconds(mach_absolute_time() - start, &elapsed);
		if (elapsed >= limit_ns) {
			return 0;
		}
		uint64_t ahead = 0, nap = 50000ULL;
		if (phase < te_idle_start) {
			ahead = (uint64_t)(te_idle_start - phase) * te_scan.line_ns;
		} else if (used >= te_scan.frame_ns || budget >= te_scan.frame_ns - used) {
			ahead = (used < te_scan.frame_ns ? te_scan.frame_ns - used : 0) +
			    (uint64_t)te_idle_start * te_scan.line_ns;
		}
		if (ahead > 600000ULL) {
			nap = ahead - 400000ULL;
			if (nap > limit_ns - elapsed) {
				nap = limit_ns - elapsed;
			}
			delay_for_interval((uint32_t)((nap + 999ULL) / 1000ULL), NSEC_PER_USEC);
		} else {
			uint64_t rem_us = (limit_ns - elapsed) / 1000ULL;
			delay((unsigned)(rem_us < 15ULL ? (rem_us ? rem_us : 1ULL) : 15ULL));
		}
	}
}

static int
sysctl_display_te(__unused struct sysctl_oid *oidp, __unused void *arg1, __unused int arg2,
    struct sysctl_req *req)
{
	char buf[160];
	uint32_t ok = __atomic_load_n(&te_scan.ok, __ATOMIC_ACQUIRE);
	uint64_t idle_ns = ok && te_scan.lines > te_idle_start
	    ? (uint64_t)(te_scan.lines - te_idle_start) * te_scan.line_ns : 0;

	snprintf(buf, sizeof(buf),
	    "ok=%u millihz=%u frame_ns=%llu line_ns=%llu lines=%u te_idle_start=%u idle_us=%llu",
	    ok, te_scan.millihz, (unsigned long long)te_scan.frame_ns,
	    (unsigned long long)te_scan.line_ns, te_scan.lines, te_idle_start,
	    (unsigned long long)(idle_ns / 1000ULL));
	return SYSCTL_OUT(req, buf, strlen(buf) + 1);
}

SYSCTL_PROC(_kern_hakios, OID_AUTO, display_te,
    CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_ANYBODY, 0, 0,
    sysctl_display_te, "A", "Command-mode TE calibration parameters");

static bool
thyme_command_te_calibrate(const char *tag, bool publish)
{
	if (intf1 == 0 || !display_regs_alive()) {
		return false;
	}
	uint32_t eng = rd(intf1, INTF_TIMING_ENGINE_EN);
	uint32_t vsel = rd(intf1, INTF_TEAR_MDP_VSYNC_SEL);
	uint32_t ten = rd(intf1, INTF_TEAR_TEAR_CHECK_EN);
	uint32_t cfg = rd(intf1, INTF_TEAR_SYNC_CONFIG_VSYNC);
	uint32_t hgt = rd(intf1, INTF_TEAR_SYNC_CONFIG_HEIGHT);
	uint32_t wrc = rd(intf1, INTF_TEAR_SYNC_WRCOUNT);
	uint32_t ini = rd(intf1, INTF_TEAR_VSYNC_INIT_VAL);
	uint32_t thr = rd(intf1, INTF_TEAR_SYNC_THRESH);
	uint32_t pos = rd(intf1, INTF_TEAR_START_POS);
	uint32_t aut = rd(intf1, INTF_TEAR_AUTOREFRESH_CFG);

	tell("display: INTF1[%s] eng=%#x vsel=%#x ten=%#x cfg=%#x hgt=%#x wrc=%#x ini=%#x thr=%#x pos=%#x auto=%#x\n",
	    tag, eng, vsel, ten, cfg, hgt, wrc, ini, thr, pos, aut);

	if ((eng & 1u) || !(ten & 1u) || !(aut & 0x80000000u)) {
		tell("display: INTF1[%s]: not in command autorefresh mode\n", tag);
		return false;
	}
	uint32_t base_init = ini & 0xffffu;
	if (base_init < 500u || base_init > 4096u) {
		tell("display: INTF1[%s]: unexpected init_val=%u\n", tag, base_init);
		return false;
	}

	uint64_t start = mach_absolute_time(), prev_t = start, first_wrap = 0, last_wrap = 0;
	uint64_t line_time = 0, line_count = 0, elapsed = 0;
	uint32_t prev_raw = rd(intf1, INTF_TEAR_INT_COUNT_VAL) & 0xffffu;
	uint32_t raw_min = prev_raw, raw_max = prev_raw, busy_last = 0;
	unsigned wraps = 0, busy_samples = 0, idle_samples = 0;

	while (wraps < 6) {
		delay_for_interval(50, NSEC_PER_USEC);
		uint32_t raw = rd(intf1, INTF_TEAR_INT_COUNT_VAL) & 0xffffu;
		uint32_t written = rd(intf1, INTF_TEAR_LINE_COUNT) & 0xffffu;
		uint64_t now = mach_absolute_time(), interval;
		absolutetime_to_nanoseconds(now - start, &elapsed);
		if (elapsed > 220000000ULL) {
			break;
		}
		if ((rd(intf1, INTF_TEAR_INT_COUNT_VAL) & 0xffffu) < raw) {
			continue;
		}
		if (raw < raw_min) raw_min = raw;
		if (raw > raw_max) raw_max = raw;
		if (raw < prev_raw) {
			if (wraps++ == 0) {
				first_wrap = now;
			}
			last_wrap = now;
		} else if (raw > prev_raw) {
			absolutetime_to_nanoseconds(now - prev_t, &interval);
			line_time += interval;
			line_count += (raw - prev_raw);
		}
		uint32_t phase = raw >= base_init ? raw - base_init : 0;
		if (written > 0 && written < base_init) {
			if (phase > busy_last) busy_last = phase;
			busy_samples++;
		} else if (written >= base_init) {
			idle_samples++;
		}
		prev_raw = raw;
		prev_t = now;
	}

	if (wraps < 2 || line_count == 0 || busy_samples == 0 || idle_samples == 0) {
		tell("display: INTF1[%s]: calibration incomplete (wraps=%u raw=%u..%u busy=%u idle=%u)\n",
		    tag, wraps, raw_min, raw_max, busy_samples, idle_samples);
		return false;
	}
	absolutetime_to_nanoseconds(last_wrap - first_wrap, &elapsed);
	uint64_t frame_ns = elapsed / (wraps - 1);
	uint64_t line_ns = line_time / line_count;
	if (line_ns == 0 || frame_ns < NSEC_PER_SEC / 140 || frame_ns > NSEC_PER_SEC / 30) {
		tell("display: INTF1[%s]: implausible frame_ns=%llu line_ns=%llu\n", tag, frame_ns, line_ns);
		return false;
	}
	uint32_t lines = (uint32_t)(frame_ns / line_ns);
	uint32_t idle_start = busy_last + (frame_ns < 13000000ULL ? 8u : 24u);
	uint32_t millihz = (uint32_t)(1000000000000ULL / frame_ns);
	tell("display: THYME command TE[%s]: %u.%03u Hz, %llu ns/line, %u phase lines (raw %u..%u); DMA idle after %u (busy=%u idle=%u)\n",
	    tag, millihz / 1000u, millihz % 1000u, line_ns, lines, raw_min, raw_max, idle_start, busy_samples, idle_samples);

	if (publish && lines >= 800u && lines <= 8192u && idle_start < lines) {
		te_initial = base_init;
		te_idle_start = idle_start;
		te_scan.lines = lines;
		te_scan.shown = base_init;
		te_scan.millihz = millihz;
		te_scan.line_ns = line_ns;
		te_scan.frame_ns = frame_ns;
		te_command_mode = true;
		__atomic_store_n(&te_scan.ok, 1, __ATOMIC_RELEASE);
		return true;
	}
	return false;
}

static int
sysctl_display_blank(__unused struct sysctl_oid *oidp, __unused void *arg1, __unused int arg2,
    struct sysctl_req *req)
{
	char buf[96];

	lck_mtx_lock(&brightness_mtx);
	snprintf(buf, sizeof(buf), "mode=%u blanked=%u off=%u on=%u errs=%u",
	    disp_blank_enabled, display_blanked ? 1u : 0u,
	    display_blank_off_count, display_blank_on_count, display_blank_errs);
	lck_mtx_unlock(&brightness_mtx);
	return SYSCTL_OUT(req, buf, strlen(buf) + 1);
}

static vm_offset_t mdp_base;
static vm_offset_t dpu_smmu_base;
static vm_offset_t dpu_smmu_s1;
static vm_offset_t dpu_smmu_cb4;
static uint32_t dpu_flip_count, dpu_flip_errs, dpu_flip_last_pa, dpu_flip_pending;
static uint32_t dpu_smmu_ready, dpu_smmu_err;
static vm_offset_t dpu_pt_va;

#define DPU_SMMU_CB_SCTLR          0x00u
#define DPU_SMMU_CB_TCR2           0x10u
#define DPU_SMMU_CB_TTBR0          0x20u
#define DPU_SMMU_CB_TTBR1          0x28u
#define DPU_SMMU_CB_TCR            0x30u
#define DPU_SMMU_CB_MAIR0          0x38u
#define DPU_SMMU_CB_MAIR1          0x3cu
#define DPU_SMMU_CB_FSR            0x58u
#define DPU_SMMU_CB_TLBIASID       0x610u
#define DPU_SMMU_CB_TLBSYNC        0x7f0u
#define DPU_SMMU_CB_TLBSTATUS      0x7f4u
#define DPU_SMMU_SCTLR_ON          (1u << 0 | 1u << 1 | 1u << 2 | 1u << 5 | 1u << 8 | 1u << 12)
#define DPU_SMMU_TCR_39_BITS       (25u | 1u << 8 | 1u << 10 | 3u << 12 | 1u << 23)
#define DPU_SMMU_TCR2              (3u | 1u << 4 | 7u << 15)
#define DPU_SMMU_MAIR0             0xf404ff44u
#define DPU_SMMU_FSR_ALL           0xc00001feu
#define DPU_PTE_PAGE               (3ull | (1ull << 6) | (2ull << 8) | (1ull << 10) | (1ull << 11))
#define DPU_PTE_BLOCK              (1ull | (1ull << 6) | (2ull << 8) | (1ull << 10) | (1ull << 11))
#define DPU_PTE_ADDR_MASK          0x0000fffffffff000ull
#define DPU_IOVA_BOOT              0x9c000000u
#define DPU_IOVA_BUF0              0x9e000000u
#define DPU_IOVA_BUF1              0x9f000000u
#define DPU_MAX_BYTES              (12u * 1024u * 1024u)
#define DPU_SURF_SLOTS             4u
#define DPU_IOVA_SURF_BASE         0xa0000000u
#define DPU_IOVA_SURF_STRIDE       0x01000000u

struct dpu_surf_slot {
	uint32_t sid;
	vm_offset_t va;
	vm_size_t bytes;
	uint32_t iova;
	uint64_t lru;
};

static vm_offset_t dpu_surf_pt_va;
static struct dpu_surf_slot dpu_surf_slots[DPU_SURF_SLOTS];
static uint32_t dpu_surf_hits, dpu_surf_misses, dpu_surf_errs;
static uint64_t dpu_surf_seq;

bool hakios_display_direct_setup(vm_offset_t va0, vm_offset_t va1, vm_size_t bytes,
    uint32_t *iova0_out, uint32_t *iova1_out);
bool
hakios_display_direct_setup(vm_offset_t va0, vm_offset_t va1, vm_size_t bytes,
    uint32_t *iova0_out, uint32_t *iova1_out)
{
	if (va0 == 0 || va1 == 0 || bytes == 0 || bytes > DPU_MAX_BYTES ||
	    iova0_out == NULL || iova1_out == NULL) {
		dpu_smmu_err = 1;
		return false;
	}
	if (dpu_smmu_base == 0) {
		dpu_smmu_base = ml_io_map(APPS_SMMU_PHYS, APPS_SMMU_SIZE);
	}
	if (dpu_smmu_base == 0) {
		dpu_smmu_err = 2;
		return false;
	}
	uint32_t idr1 = rd(dpu_smmu_base, SMMU_IDR1);
	uint32_t pg = (idr1 & (1u << 31)) ? 0x10000u : 0x1000u;
	uint32_t numpagendxb = (idr1 >> 28) & 7u;
	uint32_t pages = 1u << (numpagendxb + 1u);
	if (dpu_smmu_cb4 == 0) {
		dpu_smmu_cb4 = ml_io_map(APPS_SMMU_PHYS + (pages + 4u) * pg, pg);
	}
	if (dpu_smmu_cb4 == 0) {
		dpu_smmu_err = 3;
		return false;
	}
	uint32_t smr4 = rd(dpu_smmu_base, SMMU_SMR(4));
	uint32_t s2cr4 = rd(dpu_smmu_base, SMMU_S2CR(4));
	if ((smr4 & 0x80000000u) == 0 || (s2cr4 & 0x300ffu) != 4u) {
		dpu_smmu_err = 4;
		return false;
	}
	/* Hardware fingerprint self-check: refuse fb_direct on mismatched ABL/DPU state. */
	if (mdp_base == 0) {
		mdp_base = ml_io_map(MDP_PHYS, MDP_SIZE);
	}
	if (mdp_base == 0) {
		dpu_smmu_err = 7;
		tell("display: fb_direct guard refused (err=7 mdp unmapped); falling back to safe path\n");
		return false;
	}
	uint32_t g_hw = rd(mdp_base, MDP_HW_VERSION);
	uint32_t g_intf = rd(mdp_base, MDP_CTL_BASE(0) + MDP_CTL_INTF_ACTIVE);
	uint32_t g_fmt = rd(mdp_base, MDP_VIG_BASE(0) + SSPP_SRC_FORMAT);
	uint32_t g_unp = rd(mdp_base, MDP_VIG_BASE(0) + SSPP_SRC_UNPACK_PATTERN);
	uint32_t g_out = rd(mdp_base, MDP_VIG_BASE(0) + SSPP_OUT_SIZE);
	uint32_t g_fsr = rd(dpu_smmu_cb4, DPU_SMMU_CB_FSR);
	if (g_hw != 0x60000000u) {
		dpu_smmu_err = 7;
	} else if (g_intf != 0x2u) {
		dpu_smmu_err = 8;
	} else if (g_fmt != 0x237ffu || g_unp != 0x3020001u) {
		dpu_smmu_err = 9;
	} else if (g_out != ((2340u << 16) | 1080u)) {
		dpu_smmu_err = 10;
	} else if ((g_fsr & 0x7eu) != 0) {
		dpu_smmu_err = 11;
	}
	if (dpu_smmu_err != 0) {
		tell("display: fb_direct guard refused (err=%u hw=%#x intf=%#x fmt=%#x unp=%#x out=%#x fsr=%#x); falling back to safe path\n",
		    dpu_smmu_err, g_hw, g_intf, g_fmt, g_unp, g_out, g_fsr);
		return false;
	}
	if (dpu_pt_va == 0) {
		if (kmem_alloc(kernel_map, &dpu_pt_va, 16u * 4096u,
		    KMA_KOBJECT | KMA_ZERO | KMA_DATA, VM_KERN_MEMORY_IOKIT) != KERN_SUCCESS ||
		    dpu_pt_va == 0) {
			dpu_pt_va = 0;
			dpu_smmu_err = 5;
			return false;
		}
	} else {
		bzero((void *)dpu_pt_va, 14u * 4096u);
	}
	uint64_t *l1 = (uint64_t *)(dpu_pt_va + 0u * 4096u);
	uint64_t *l2 = (uint64_t *)(dpu_pt_va + 1u * 4096u);
	l1[2] = (kvtophys(dpu_pt_va + 1u * 4096u) & DPU_PTE_ADDR_MASK) | 3ull;
	uint32_t boot_l2 = (DPU_IOVA_BOOT >> 21) & 0x1ffu;
	for (uint32_t k = 0; k < 8u; k++) {
		l2[boot_l2 + k] = ((uint64_t)DPU_IOVA_BOOT + (uint64_t)k * 0x200000ull) | DPU_PTE_BLOCK;
	}
	vm_size_t npages = (bytes + 4095u) / 4096u;
	vm_offset_t vas[2] = { va0, va1 };
	uint32_t l2_bases[2] = { (DPU_IOVA_BUF0 >> 21) & 0x1ffu, (DPU_IOVA_BUF1 >> 21) & 0x1ffu };
	uint32_t l3_first[2] = { 2u, 8u };
	for (unsigned b = 0; b < 2u; b++) {
		for (unsigned t = 0; t < 6u; t++) {
			vm_offset_t l3_va = dpu_pt_va + (vm_size_t)(l3_first[b] + t) * 4096u;
			l2[l2_bases[b] + t] = (kvtophys(l3_va) & DPU_PTE_ADDR_MASK) | 3ull;
		}
		for (vm_size_t p = 0; p < npages; p++) {
			unsigned t = (unsigned)(p >> 9);
			unsigned idx = (unsigned)(p & 0x1ffu);
			uint64_t *l3 = (uint64_t *)(dpu_pt_va + (vm_size_t)(l3_first[b] + t) * 4096u);
			l3[idx] = (kvtophys(vas[b] + p * 4096u) & DPU_PTE_ADDR_MASK) | DPU_PTE_PAGE;
		}
	}
	for (vm_offset_t line = dpu_pt_va; line < dpu_pt_va + 14u * 4096u; line += 64u) {
		__asm__ volatile ("dc civac, %0" : : "r" (line));
	}
	/* Pre-allocate 4-slot IOSurface L3 page tables and link into L2 before SCTLR turns on. */
	if (dpu_surf_pt_va == 0) {
		if (kmem_alloc(kernel_map, &dpu_surf_pt_va, DPU_SURF_SLOTS * 6u * 4096u,
		    KMA_KOBJECT | KMA_ZERO | KMA_DATA, VM_KERN_MEMORY_IOKIT) != KERN_SUCCESS) {
			dpu_surf_pt_va = 0;
		}
	} else {
		bzero((void *)dpu_surf_pt_va, DPU_SURF_SLOTS * 6u * 4096u);
	}
	if (dpu_surf_pt_va != 0) {
		for (unsigned s = 0; s < DPU_SURF_SLOTS; s++) {
			uint32_t iova = DPU_IOVA_SURF_BASE + s * DPU_IOVA_SURF_STRIDE;
			uint32_t l2_base = (iova >> 21) & 0x1ffu;
			dpu_surf_slots[s].sid = 0;
			dpu_surf_slots[s].va = 0;
			dpu_surf_slots[s].bytes = 0;
			dpu_surf_slots[s].iova = iova;
			dpu_surf_slots[s].lru = 0;
			for (unsigned t = 0; t < 6u; t++) {
				vm_offset_t l3_va = dpu_surf_pt_va + (vm_size_t)(s * 6u + t) * 4096u;
				l2[l2_base + t] = (kvtophys(l3_va) & DPU_PTE_ADDR_MASK) | 3ull;
			}
		}
		for (vm_offset_t line = dpu_pt_va + 4096u; line < dpu_pt_va + 2u * 4096u; line += 64u) {
			__asm__ volatile ("dc civac, %0" : : "r" (line));
		}
		for (vm_offset_t line = dpu_surf_pt_va; line < dpu_surf_pt_va + DPU_SURF_SLOTS * 6u * 4096u; line += 64u) {
			__asm__ volatile ("dc civac, %0" : : "r" (line));
		}
	}
	__asm__ volatile ("dsb sy" : : : "memory");

	bool locked = (&hakios_smmu_lock != NULL);
	if (locked) {
		lck_mtx_lock(&hakios_smmu_lock);
	}
	uint64_t table_root = (kvtophys(dpu_pt_va) & DPU_PTE_ADDR_MASK) | (4ull << 48);
	wr(dpu_smmu_cb4, DPU_SMMU_CB_TTBR0, (uint32_t)table_root);
	wr(dpu_smmu_cb4, DPU_SMMU_CB_TTBR0 + 4u, (uint32_t)(table_root >> 32));
	wr(dpu_smmu_cb4, DPU_SMMU_CB_TTBR1, 0u);
	wr(dpu_smmu_cb4, DPU_SMMU_CB_TTBR1 + 4u, 0u);
	wr(dpu_smmu_cb4, DPU_SMMU_CB_TCR2, DPU_SMMU_TCR2);
	wr(dpu_smmu_cb4, DPU_SMMU_CB_TCR, DPU_SMMU_TCR_39_BITS);
	wr(dpu_smmu_cb4, DPU_SMMU_CB_MAIR0, DPU_SMMU_MAIR0);
	wr(dpu_smmu_cb4, DPU_SMMU_CB_MAIR1, 0u);
	wr(dpu_smmu_cb4, DPU_SMMU_CB_FSR, DPU_SMMU_FSR_ALL);
	wr(dpu_smmu_cb4, DPU_SMMU_CB_TLBIASID, 4u);
	wr(dpu_smmu_cb4, DPU_SMMU_CB_TLBSYNC, 1u);
	bool synced = false;
	for (unsigned ms = 0; ms < 100u; ms++) {
		if ((rd(dpu_smmu_cb4, DPU_SMMU_CB_TLBSTATUS) & 1u) == 0) {
			synced = true;
			break;
		}
		delay_for_interval(1, NSEC_PER_MSEC);
	}
	__asm__ volatile ("dsb sy" : : : "memory");
	if (synced) {
		wr(dpu_smmu_cb4, DPU_SMMU_CB_SCTLR, DPU_SMMU_SCTLR_ON);
	}
	bool ok = synced &&
	    (rd(dpu_smmu_cb4, DPU_SMMU_CB_SCTLR) & 1u) != 0 &&
	    rd(dpu_smmu_cb4, DPU_SMMU_CB_TTBR0) == (uint32_t)table_root;
	if (locked) {
		lck_mtx_unlock(&hakios_smmu_lock);
	}
	if (!ok) {
		dpu_smmu_err = 6;
		return false;
	}
	*iova0_out = DPU_IOVA_BUF0;
	*iova1_out = DPU_IOVA_BUF1;
	dpu_smmu_ready = 1;
	dpu_smmu_err = 0;
	return true;
}

/* SSPP_SW_PIX_EXT_* offsets relative to SSPP_VIG_BASE (from upstream Linux dpu_hw_sspp.c, GPL-2.0). */
#define SSPP_SW_PIX_EXT_C0_LR      0x100u
#define SSPP_SW_PIX_EXT_C0_TB      0x104u
#define SSPP_SW_PIX_EXT_C0_REQ_PIXELS 0x108u
#define SSPP_SW_PIX_EXT_C1C2_LR    0x110u
#define SSPP_SW_PIX_EXT_C1C2_TB    0x114u
#define SSPP_SW_PIX_EXT_C1C2_REQ_PIXELS 0x118u
#define SSPP_SW_PIX_EXT_C3_LR      0x120u
#define SSPP_SW_PIX_EXT_C3_TB      0x124u
#define SSPP_SW_PIX_EXT_C3_REQ_PIXELS 0x128u

/* QSEED3 register offsets relative to SSPP_VIG_BASE + 0xa00 (from upstream Linux dpu_hw_util.c / dpu_plane.c, GPL-2.0). */
#define SSPP_VIG_SCALER_OFF        0xa00u
#define QSEED3_HW_VERSION          0x00u
#define QSEED3_OP_MODE             0x04u
#define QSEED3_PHASE_STEP_Y_H      0x10u
#define QSEED3_PHASE_STEP_Y_V      0x14u
#define QSEED3_PHASE_STEP_UV_H     0x18u
#define QSEED3_PHASE_STEP_UV_V     0x1cu
#define QSEED3_PRELOAD             0x20u
#define QSEED3_SRC_SIZE_Y_RGB_A    0x40u
#define QSEED3_SRC_SIZE_UV         0x44u
#define QSEED3_DST_SIZE            0x48u
#define QSEED3_PHASE_INIT_Y_H      0x90u
#define QSEED3_PHASE_INIT_Y_V      0x94u
#define QSEED3_PHASE_INIT_UV_H     0x98u
#define QSEED3_PHASE_INIT_UV_V     0x9cu
#define DPU_SCALE_BIL              3u
#define DPU_QSEED3_PRELOAD_H       0x4u
#define DPU_QSEED3_PRELOAD_V       0x3u
#define DPU_QSEED4_PRELOAD_V       0x2u

static uint32_t dpu_last_sw, dpu_last_sh, dpu_last_dw, dpu_last_dh;

static void
dpu_vig0_set_scale(uint32_t src_w, uint32_t src_h, uint32_t dst_w, uint32_t dst_h)
{
	if (mdp_base == 0) {
		mdp_base = ml_io_map(MDP_PHYS, MDP_SIZE);
	}
	if (mdp_base == 0) {
		return;
	}
	if (dpu_last_sw == src_w && dpu_last_sh == src_h &&
	    dpu_last_dw == dst_w && dpu_last_dh == dst_h) {
		return;
	}
	uint32_t vb = MDP_VIG_BASE(0);
	uint32_t sb = vb + SSPP_VIG_SCALER_OFF;
	uint32_t ssz = (src_h << 16) | src_w;
	uint32_t dsz = (dst_h << 16) | dst_w;
	wr(mdp_base, vb + SSPP_SRC_SIZE, ssz);
	wr(mdp_base, vb + SSPP_SRC_IMG_SIZE, ssz);
	wr(mdp_base, vb + SSPP_OUT_SIZE, dsz);
	wr(mdp_base, vb + SSPP_SW_PIX_EXT_C0_LR, 0u);
	wr(mdp_base, vb + SSPP_SW_PIX_EXT_C0_TB, 0u);
	wr(mdp_base, vb + SSPP_SW_PIX_EXT_C0_REQ_PIXELS, ssz);
	wr(mdp_base, vb + SSPP_SW_PIX_EXT_C1C2_LR, 0u);
	wr(mdp_base, vb + SSPP_SW_PIX_EXT_C1C2_TB, 0u);
	wr(mdp_base, vb + SSPP_SW_PIX_EXT_C1C2_REQ_PIXELS, ssz);
	wr(mdp_base, vb + SSPP_SW_PIX_EXT_C3_LR, 0u);
	wr(mdp_base, vb + SSPP_SW_PIX_EXT_C3_TB, 0u);
	wr(mdp_base, vb + SSPP_SW_PIX_EXT_C3_REQ_PIXELS, ssz);
	if (src_w == dst_w && src_h == dst_h) {
		wr(mdp_base, sb + QSEED3_OP_MODE, 0u);
	} else {
		uint32_t qver = rd(mdp_base, sb + QSEED3_HW_VERSION);
		uint32_t preload_h = DPU_QSEED3_PRELOAD_H;
		uint32_t preload_v = (qver >= 0x3000u) ? DPU_QSEED4_PRELOAD_V : DPU_QSEED3_PRELOAD_V;
		uint32_t step_x = (uint32_t)((((uint64_t)src_w << 21) / dst_w) & 0xffffffu);
		uint32_t step_y = (uint32_t)((((uint64_t)src_h << 21) / dst_h) & 0xffffffu);
		wr(mdp_base, sb + QSEED3_PHASE_INIT_Y_H, 0u);
		wr(mdp_base, sb + QSEED3_PHASE_INIT_Y_V, 0u);
		wr(mdp_base, sb + QSEED3_PHASE_INIT_UV_H, 0u);
		wr(mdp_base, sb + QSEED3_PHASE_INIT_UV_V, 0u);
		wr(mdp_base, sb + QSEED3_PHASE_STEP_Y_H, step_x);
		wr(mdp_base, sb + QSEED3_PHASE_STEP_Y_V, step_y);
		wr(mdp_base, sb + QSEED3_PHASE_STEP_UV_H, step_x);
		wr(mdp_base, sb + QSEED3_PHASE_STEP_UV_V, step_y);
		wr(mdp_base, sb + QSEED3_PRELOAD,
		    preload_h | (preload_v << 8) | (preload_h << 16) | (preload_v << 24));
		wr(mdp_base, sb + QSEED3_SRC_SIZE_Y_RGB_A, ssz);
		wr(mdp_base, sb + QSEED3_SRC_SIZE_UV, ssz);
		wr(mdp_base, sb + QSEED3_DST_SIZE, dsz);
		wr(mdp_base, sb + QSEED3_OP_MODE, (1u << 0) | (1u << 14) | (DPU_SCALE_BIL << 16));
	}
	dpu_last_sw = src_w;
	dpu_last_sh = src_h;
	dpu_last_dw = dst_w;
	dpu_last_dh = dst_h;
}

static bool
dpu_vig0_flip_raw(uint64_t phys, uint32_t stride_bytes)
{
	if (phys == 0 || (phys >> 32) != 0 || stride_bytes == 0 || (stride_bytes & 0x3u) != 0) {
		dpu_flip_errs++;
		return false;
	}
	if (display_blanked) {
		return true;
	}
	if (mdp_base == 0) {
		mdp_base = ml_io_map(MDP_PHYS, MDP_SIZE);
	}
	if (mdp_base == 0) {
		dpu_flip_errs++;
		return false;
	}
	if ((rd(mdp_base, MDP_CTL_BASE(0) + MDP_CTL_FLUSH) & 1u) != 0) {
		dpu_flip_pending++;
	}
	wr(mdp_base, MDP_VIG_BASE(0) + SSPP_SRC0_ADDR, (uint32_t)phys);
	wr(mdp_base, MDP_VIG_BASE(0) + SSPP_SRC_YSTRIDE0, stride_bytes);
	__asm__ volatile ("dsb sy" : : : "memory");
	wr(mdp_base, MDP_CTL_BASE(0) + MDP_CTL_FLUSH, 1u << 0);
	dpu_flip_count++;
	dpu_flip_last_pa = (uint32_t)phys;
	return true;
}

bool hakios_display_flip(uint64_t phys, uint32_t stride_bytes);
bool hakios_display_flip_surface(uint32_t sid, vm_offset_t va, vm_size_t bytes, uint32_t stride_bytes,
    uint32_t src_w, uint32_t src_h, uint32_t dst_w, uint32_t dst_h);
bool
hakios_display_flip_surface(uint32_t sid, vm_offset_t va, vm_size_t bytes, uint32_t stride_bytes,
    uint32_t src_w, uint32_t src_h, uint32_t dst_w, uint32_t dst_h)
{
	if (!dpu_smmu_ready || dpu_surf_pt_va == 0 || sid == 0 || va == 0 ||
	    (va & 4095u) != 0 || bytes == 0 || bytes > DPU_MAX_BYTES ||
	    stride_bytes == 0 || (stride_bytes & 3u) != 0 ||
	    src_w == 0 || src_h == 0 || dst_w == 0 || dst_h == 0) {
		dpu_surf_errs++;
		return false;
	}
	if (display_blanked) {
		return true;
	}
	for (unsigned s = 0; s < DPU_SURF_SLOTS; s++) {
		if (dpu_surf_slots[s].sid == sid && dpu_surf_slots[s].va == va && dpu_surf_slots[s].bytes == bytes) {
			dpu_surf_slots[s].lru = ++dpu_surf_seq;
			dpu_surf_hits++;
			dpu_vig0_set_scale(src_w, src_h, dst_w, dst_h);
			return dpu_vig0_flip_raw(dpu_surf_slots[s].iova, stride_bytes);
		}
	}
	unsigned victim = 0;
	for (unsigned s = 1; s < DPU_SURF_SLOTS; s++) {
		if (dpu_surf_slots[s].lru < dpu_surf_slots[victim].lru) {
			victim = s;
		}
	}
	vm_offset_t base_l3 = dpu_surf_pt_va + (vm_size_t)victim * 6u * 4096u;
	vm_size_t npages = (bytes + 4095u) / 4096u;
	for (vm_size_t p = 0; p < npages; p++) {
		uint64_t pa = kvtophys(va + p * 4096u);
		if (pa == 0) {
			dpu_surf_errs++;
			return false;
		}
		unsigned t = (unsigned)(p >> 9);
		unsigned idx = (unsigned)(p & 0x1ffu);
		uint64_t *l3 = (uint64_t *)(base_l3 + (vm_size_t)t * 4096u);
		l3[idx] = (pa & DPU_PTE_ADDR_MASK) | DPU_PTE_PAGE;
	}
	for (vm_offset_t line = base_l3; line < base_l3 + 6u * 4096u; line += 64u) {
		__asm__ volatile ("dc civac, %0" : : "r" (line));
	}
	__asm__ volatile ("dsb sy" : : : "memory");
	bool locked = (&hakios_smmu_lock != NULL);
	if (locked) {
		lck_mtx_lock(&hakios_smmu_lock);
	}
	wr(dpu_smmu_cb4, DPU_SMMU_CB_TLBIASID, 4u);
	wr(dpu_smmu_cb4, DPU_SMMU_CB_TLBSYNC, 1u);
	for (unsigned ms = 0; ms < 10u; ms++) {
		if ((rd(dpu_smmu_cb4, DPU_SMMU_CB_TLBSTATUS) & 1u) == 0) {
			break;
		}
		delay_for_interval(1, NSEC_PER_MSEC);
	}
	if (locked) {
		lck_mtx_unlock(&hakios_smmu_lock);
	}
	dpu_surf_slots[victim].sid = sid;
	dpu_surf_slots[victim].va = va;
	dpu_surf_slots[victim].bytes = bytes;
	dpu_surf_slots[victim].lru = ++dpu_surf_seq;
	dpu_surf_misses++;
	dpu_vig0_set_scale(src_w, src_h, dst_w, dst_h);
	return dpu_vig0_flip_raw(dpu_surf_slots[victim].iova, stride_bytes);
}

bool
hakios_display_flip(uint64_t phys, uint32_t stride_bytes)
{
	if (display_blanked) {
		return true;
	}
	if (dpu_last_sw != 0 && (dpu_last_sw != 1080u || dpu_last_sh != 2340u)) {
		dpu_vig0_set_scale(1080u, 2340u, 1080u, 2340u);
	}
	return dpu_vig0_flip_raw(phys, stride_bytes);
}

static int
sysctl_dpu_probe(__unused struct sysctl_oid *oidp, __unused void *arg1, __unused int arg2,
    struct sysctl_req *req)
{
	char buf[1024];
	int off;

	if (mdp_base == 0) {
		mdp_base = ml_io_map(MDP_PHYS, MDP_SIZE);
	}
	if (dpu_smmu_base == 0) {
		dpu_smmu_base = ml_io_map(APPS_SMMU_PHYS, APPS_SMMU_SIZE);
	}
	if (mdp_base == 0) {
		return SYSCTL_OUT(req, "unmapped", 9);
	}
	uint32_t hw = rd(mdp_base, MDP_HW_VERSION);
	off = snprintf(buf, sizeof(buf), "hw=%#x", hw);
	for (uint32_t i = 0; i < 6 && off > 0 && (size_t)off < sizeof(buf); i++) {
		uint32_t cb = MDP_CTL_BASE(i);
		uint32_t intf_act = rd(mdp_base, cb + MDP_CTL_INTF_ACTIVE);
		uint32_t fetch = rd(mdp_base, cb + MDP_CTL_FETCH_PIPE_ACTIVE);
		uint32_t top = rd(mdp_base, cb + MDP_CTL_TOP);
		uint32_t act = rd(mdp_base, cb + MDP_CTL_ACTIVE_CFG);
		if (intf_act != 0 || fetch != 0) {
			off += snprintf(buf + off, sizeof(buf) - (size_t)off,
			    " ctl%u(intf=%#x,fetch=%#x,top=%#x,act=%#x,fl=%#x,l0=%#x,l0e=%#x)",
			    i, intf_act, fetch, top, act,
			    rd(mdp_base, cb + MDP_CTL_FLUSH),
			    rd(mdp_base, cb + MDP_CTL_LAYER0),
			    rd(mdp_base, cb + MDP_CTL_LAYER0_EXT));
		}
	}
	for (uint32_t i = 0; i < 4 && off > 0 && (size_t)off < sizeof(buf); i++) {
		uint32_t vb = MDP_VIG_BASE(i);
		uint32_t addr = rd(mdp_base, vb + SSPP_SRC0_ADDR);
		if (addr != 0) {
			off += snprintf(buf + off, sizeof(buf) - (size_t)off,
			    " vig%u(addr=%#x,src=%#x,img=%#x,out=%#x,str=%#x,fmt=%#x,unp=%#x,op=%#x)",
			    i, addr, rd(mdp_base, vb + SSPP_SRC_SIZE), rd(mdp_base, vb + SSPP_SRC_IMG_SIZE),
			    rd(mdp_base, vb + SSPP_OUT_SIZE), rd(mdp_base, vb + SSPP_SRC_YSTRIDE0),
			    rd(mdp_base, vb + SSPP_SRC_FORMAT), rd(mdp_base, vb + SSPP_SRC_UNPACK_PATTERN),
			    rd(mdp_base, vb + SSPP_SRC_OP_MODE));
		}
	}
	for (uint32_t i = 0; i < 4 && off > 0 && (size_t)off < sizeof(buf); i++) {
		uint32_t db = MDP_DMA_BASE(i);
		uint32_t addr = rd(mdp_base, db + SSPP_SRC0_ADDR);
		if (addr != 0) {
			off += snprintf(buf + off, sizeof(buf) - (size_t)off,
			    " dma%u(addr=%#x,src=%#x,out=%#x,str=%#x,fmt=%#x,unp=%#x)",
			    i, addr, rd(mdp_base, db + SSPP_SRC_SIZE), rd(mdp_base, db + SSPP_OUT_SIZE),
			    rd(mdp_base, db + SSPP_SRC_YSTRIDE0), rd(mdp_base, db + SSPP_SRC_FORMAT),
			    rd(mdp_base, db + SSPP_SRC_UNPACK_PATTERN));
		}
	}
	if (dpu_smmu_base != 0 && off > 0 && (size_t)off < sizeof(buf)) {
		uint32_t scr0 = rd(dpu_smmu_base, SMMU_SCR0);
		uint32_t idr0 = rd(dpu_smmu_base, SMMU_IDR0);
		uint32_t num_smr = idr0 & 0xffu;
		if (num_smr > 128u) {
			num_smr = 128u;
		}
		off += snprintf(buf + off, sizeof(buf) - (size_t)off, " smmu(scr0=%#x,n=%u", scr0, num_smr);
		for (uint32_t n = 0; n < num_smr && off > 0 && (size_t)off < sizeof(buf); n++) {
			uint32_t smr = rd(dpu_smmu_base, SMMU_SMR(n));
			if ((smr & 0x80000000u) != 0 && (smr & 0x7f00u) == 0x800u) {
				uint32_t s2cr = rd(dpu_smmu_base, SMMU_S2CR(n));
				off += snprintf(buf + off, sizeof(buf) - (size_t)off,
				    " [%u]=%#x/%#x", n, smr, s2cr);
			}
		}
		if (off > 0 && (size_t)off < sizeof(buf)) {
			off += snprintf(buf + off, sizeof(buf) - (size_t)off, ")");
		}
		uint32_t idr1 = rd(dpu_smmu_base, SMMU_IDR1);
		uint32_t smmu_page = (idr1 >> 31) ? 0x10000u : 0x1000u;
		uint32_t smmu_pages = 2u << ((idr1 >> 28) & 7u);
		if (2u * smmu_pages * smmu_page == 0x100000u) {
			if (dpu_smmu_s1 == 0) {
				dpu_smmu_s1 = ml_io_map(APPS_SMMU_PHYS + smmu_page, 0x1000);
			}
			if (dpu_smmu_cb4 == 0) {
				dpu_smmu_cb4 = ml_io_map(APPS_SMMU_PHYS + (smmu_pages + 4u) * smmu_page, 0x1000);
			}
			if (dpu_smmu_s1 != 0 && dpu_smmu_cb4 != 0 && off > 0 && (size_t)off < sizeof(buf)) {
				uint64_t ttbr0 = (uint64_t)rd(dpu_smmu_cb4, SMMU_CB_TTBR0) |
				    ((uint64_t)rd(dpu_smmu_cb4, SMMU_CB_TTBR0 + 4u) << 32);
				off += snprintf(buf + off, sizeof(buf) - (size_t)off,
				    " cb4(pg=%#x/%u,cbar=%#x,cba2r=%#x,sctlr=%#x,tcr2=%#x,tcr=%#x,ttbr0=%#llx,fsr=%#x)",
				    smmu_page, smmu_pages,
				    rd(dpu_smmu_s1, SMMU_CBAR(4)),
				    rd(dpu_smmu_s1, SMMU_CBA2R(4)),
				    rd(dpu_smmu_cb4, SMMU_CB_SCTLR),
				    rd(dpu_smmu_cb4, SMMU_CB_TCR2),
				    rd(dpu_smmu_cb4, SMMU_CB_TCR),
				    ttbr0,
				    rd(dpu_smmu_cb4, SMMU_CB_FSR));
			}
		}
	}
	if (off > 0 && (size_t)off < sizeof(buf)) {
		uint32_t sb = MDP_VIG_BASE(0) + SSPP_VIG_SCALER_OFF;
		off += snprintf(buf + off, sizeof(buf) - (size_t)off,
		    " flip=%u/%#x/%u/%u smmu_fb=%u/%u zc=%u/%u/%u qs=%#x/%#x",
		    dpu_flip_count, dpu_flip_last_pa, dpu_flip_errs, dpu_flip_pending,
		    dpu_smmu_ready, dpu_smmu_err, dpu_surf_hits, dpu_surf_misses, dpu_surf_errs,
		    rd(mdp_base, sb + QSEED3_HW_VERSION), rd(mdp_base, sb + QSEED3_OP_MODE));
	}
	return SYSCTL_OUT(req, buf, strlen(buf) + 1);
}

SYSCTL_PROC(_kern_hakios, OID_AUTO, dpu_probe,
    CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_ANYBODY, NULL, 0,
    sysctl_dpu_probe, "A", "read-only SM8250 DPU 6.0 CTL and SSPP state");

SYSCTL_PROC(_kern_hakios, OID_AUTO, display_blank,
    CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED, NULL, 0,
    sysctl_display_blank, "A", "OLED DCS DISPLAY_OFF/ON blanking state and counters");

SYSCTL_PROC(_kern_hakios, OID_AUTO, backlight_factor,
    CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_ANYBODY | CTLFLAG_LOCKED, NULL, 0,
    sysctl_backlight_factor, "I", "display backlight factor in permille (0=off..1000=full)");

void
hakios_brightness_init(void)
{
	DTEntry chosen;
	const void *board;
	unsigned size;
	uint32_t control;

	if (brightness_ready) {
		return;
	}
	if (SecureDTLookupEntry(NULL, "/chosen", &chosen) != kSuccess ||
	    SecureDTGetProperty(chosen, "hakios-board", &board, &size) != kSuccess ||
	    size != 6 || memcmp(board, "thyme", 5) != 0) {
		tell("display: brightness board mismatch\n");
		return;
	}

	gcc_map = ml_io_map(GCC_PHYS + (GCC_DISP_AHB_CBCR & 0xfffu), 0x1000);
	if (gcc_map == 0 ||
	    !clock_on(gcc_map, GCC_DISP_AHB_CBCR & 0xfffu, "display controller bus")) {
		return;
	}
	dispcc_map = ml_io_map(DISPCC_PHYS, 0x4000);
	if (dispcc_map == 0 ||
	    !(rd(dispcc_map, DISPCC_MDSS_CORE_GDSCR) & GDSC_POWER_ON) ||
	    !clock_on(dispcc_map, DISPCC_MDSS_AHB_CBCR, "display registers bus")) {
		tell("display: brightness unavailable: display block is not powered\n");
		return;
	}
	dsi0 = ml_io_map(DSI0_PHYS, 0x1000);
	if (dsi0 == 0 || !display_regs_alive()) {
		tell("display: brightness unavailable: DSI0 is not mapped or alive\n");
		return;
	}
	control = rd(dsi0, DSI_CTRL);
	if ((control & (DSI_CTRL_ENABLE | DSI_CTRL_CMD_MODE_EN)) !=
	    (DSI_CTRL_ENABLE | DSI_CTRL_CMD_MODE_EN)) {
		tell("display: brightness unavailable: DSI_CTRL=%#x is not command mode\n", control);
		return;
	}

	brightness_ready = true;
	{
		/* Map SM8250 DPU INTF_1 (0x0ae6b800) using 16 KB page alignment */
		vm_offset_t intf_page = ml_io_map((vm_offset_t)(INTF1_PHYS & ~0x3fffUL), 0x4000);
		if (intf_page != 0) {
			intf1 = intf_page + (vm_offset_t)(INTF1_PHYS & 0x3fffUL);
		}
	}
	uint32_t te_sync = 1;
	(void)PE_parse_boot_argn("fb_te_sync", &te_sync, sizeof(te_sync));
	(void)PE_parse_boot_argn("disp_blank", &disp_blank_enabled, sizeof(disp_blank_enabled));
	if (intf1 != 0) {
		(void)thyme_command_te_calibrate("before", false);
	}
	uint32_t fb_hz = 0;
	/* the thyme panel's hardware is 90 Hz at most (the device tree's 0x78 entry is not this panel's) */
	if (PE_parse_boot_argn("fb_hz", &fb_hz, sizeof(fb_hz)) && (fb_hz == 60 || fb_hz == 90)) {
		uint32_t forced_seq = 99;
		(void)PE_parse_boot_argn("panel_seq", &forced_seq, sizeof(forced_seq));
		bool switched = false;
		bool te_ok = false;
		uint32_t used_seq = 0;

		/* Auto-try Panel 0A long (seq 0) and Panel 0B long fallback (seq 1) until TE confirms 90 Hz */
		uint32_t first_seq = forced_seq <= 1 ? forced_seq : 0;
		uint32_t last_seq = forced_seq <= 1 ? forced_seq : (fb_hz >= 90 ? 1 : 0);
		for (uint32_t seq = first_seq; seq <= last_seq; seq++) {
			bool sent = false;
			for (unsigned attempt = 0; attempt < 5 && !sent; attempt++) {
				if (attempt != 0) delay_for_interval(20, NSEC_PER_MSEC);
				sent = send_panel_timing(fb_hz, seq);
			}
			used_seq = seq;
			if (sent) switched = true;
			delay_for_interval(80, NSEC_PER_MSEC);
			if (intf1 != 0 && te_sync != 0) {
				char tag[24];
				snprintf(tag, sizeof(tag), "after-s%u", seq);
				te_ok = thyme_command_te_calibrate(tag, true);
				if (te_ok && (fb_hz < 90 || te_scan.millihz >= 80000u)) {
					break;
				}
				/* If Panel 0B fallback lowered a 0A panel below 58 Hz (e.g. 55 Hz), restore 60 Hz */
				if (seq == 1 && te_ok && te_scan.millihz < 58000u) {
					(void)send_panel_timing(60, 0);
					delay_for_interval(80, NSEC_PER_MSEC);
					te_ok = thyme_command_te_calibrate("restore-60", true);
				}
			} else if (sent) {
				break;
			}
		}
		if (te_ok) {
			/* Lock framebuffer refresh rate to the REAL measured hardware TE rate */
			uint32_t measured_hz = (te_scan.millihz + 500u) / 1000u;
			/* Round 59.4..60.4 -> 60, 89.0..90.5 -> 90 for clean CoreAnimation cadence */
			if (measured_hz >= 87u && measured_hz <= 92u) measured_hz = 90u;
			else if (measured_hz >= 58u && measured_hz <= 62u) measured_hz = 60u;
			hakios_panel_refresh_hz = (int)measured_hz;
			if (&hakios_fb_publish_refresh != NULL) {
				hakios_fb_publish_refresh();
			}
		} else if (switched && fb_hz >= 90) {
			hakios_panel_refresh_hz = (int)fb_hz;
			if (&hakios_fb_publish_refresh != NULL) {
				hakios_fb_publish_refresh();
			}
		}
		tell("display: THYME panel timing %u Hz seq=%u (%s), TE=%s (%u.%03u Hz), framebuffer rate %d Hz\n",
		    fb_hz, used_seq, switched ? "ok" : "skipped", te_ok ? "synced" : "off",
		    te_scan.millihz / 1000u, te_scan.millihz % 1000u, hakios_panel_refresh_hz);
	} else if (intf1 != 0 && te_sync != 0) {
		if (thyme_command_te_calibrate("default", true)) {
			hakios_panel_refresh_hz = (int)((te_scan.millihz + 500u) / 1000u);
			if (&hakios_fb_publish_refresh != NULL) {
				hakios_fb_publish_refresh();
			}
		}
	}
	uint32_t level = permille_to_level(brightness_permille);
	bool ok = false;
	for (unsigned attempt = 0; attempt < 5 && !ok; attempt++) {
		if (attempt != 0) {
			delay_for_interval(10, NSEC_PER_MSEC);
		}
		ok = send_backlight(level);
	}
	if (ok) {
		os_atomic_store(&brightness_last_level, level, relaxed);
	}
	tell("display: THYME brightness ready: DSI_CTRL=%#x, %d permille -> level %u (%s)\n",
	    control, brightness_permille, level, ok ? "ok" : "skipped");
	uint32_t dsi_probe_enabled = 0;
	if (PE_parse_boot_argn("panel_dsi_probe", &dsi_probe_enabled, sizeof(dsi_probe_enabled)) &&
	    dsi_probe_enabled) {
		dsi_probe();
	}
	uint32_t te_probe_enabled = 0;
	if (PE_parse_boot_argn("panel_te_probe", &te_probe_enabled, sizeof(te_probe_enabled)) && te_probe_enabled) {
		panel_te_probe();
	}
	uint32_t te_rate_enabled = 0;
	if (PE_parse_boot_argn("panel_te_rate", &te_rate_enabled, sizeof(te_rate_enabled)) && te_rate_enabled) {
		panel_te_rate();
	}
}
