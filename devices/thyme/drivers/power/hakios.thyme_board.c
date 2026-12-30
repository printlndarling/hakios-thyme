/*
 * The board's addresses (sys/hakios.board.h): board_<block>=0x... on the command line, else the address on
 * THYME. Read where a driver maps its block, so that one kernel serves every phone whose SoC has the same
 * blocks, wherever its device tree puts them.
 *
 * The names, and the drivers that ask for them (the defaults below are THYME's, SM8250):
 *   epss       cpufreq: the CPU frequency domains (qcom,cpufreq-epss "freq-domain0")      0x18591000
 *   cmd_db     cpufreq: RPMh's command database                                         0x80860000
 *   rsc        cpufreq: the apps RSC (RPMh votes)                                       0x18220000
 *   tsens0/1   thermal: the TM regions of the two TSENS blocks                         0x0c263000, 0x0c265000
 *   gcc        display: the global clock controller                                     0x00100000
 *   dispcc     display: the display clock controller                                    0x0af00000
 *   intf       display: the DSI panel's timing engine (mdp_intf_base)                   0x0ae36000
 *   ufshc      ufs: the UFS host controller ("ufs_mem")                                 0x01d84000
 *   spmi_core, spmi_cnfg, spmi_obsrvr   buttons: the PMIC arbiter                       0x0c440000 ...
 */
#include <kern/clock.h>
#include <kern/locks.h>
#include <libkern/libkern.h>
#include <mach/mach_time.h>
#include <os/atomic_private.h>
#include <pexpert/pexpert.h>
#include <sys/hakios.board.h>
#include <sys/sysctl.h>
#include <sys/systm.h>

extern void loader_return_sync_hfs(void);
extern vm_offset_t ml_io_map(vm_offset_t phys_addr, vm_size_t size);
extern boolean_t ml_set_interrupts_enabled(boolean_t enable);
SYSCTL_DECL(_kern_hakios);

static vm_offset_t rpmh_stats_va;

static LCK_GRP_DECLARE(hakios_scm_lock_group, "hakios-scm");
LCK_MTX_DECLARE(hakios_scm_lock, &hakios_scm_lock_group);

static int64_t
psci_smc(uint64_t fn, uint64_t a1, uint64_t a2, uint64_t a3)
{
	register uint64_t x0 __asm__("x0") = fn;
	register uint64_t x1 __asm__("x1") = a1;
	register uint64_t x2 __asm__("x2") = a2;
	register uint64_t x3 __asm__("x3") = a3;
	__asm__ volatile ("smc #0" : "+r" (x0), "+r" (x1), "+r" (x2), "+r" (x3) : :
	    "x4", "x5", "x6", "x7", "x8", "x9", "x10", "x11", "x12", "x13", "x14", "x15", "x16", "x17", "memory");
	return (int64_t)x0;
}

/* Boot-arg psci_wfi=1: use EL3 PSCI_CPU_SUSPEND retention (state 0x1) in cpu_idle() instead of raw WFI (default 0). */
static TUNABLE(uint32_t, gPSCIWfi, "psci_wfi", 0);
static uint64_t psci_wfi_calls, psci_wfi_errs;

/* Boot-arg psci_pc=1: use EL3 PSCI_CPU_SUSPEND rail-pc (0x40000004) on secondary cores during screen-off (2=always; default 0). */
static TUNABLE(uint32_t, gPSCIPc, "psci_pc", 0);
extern bool hakios_display_is_blanked(void) __attribute__((weak));
extern kern_return_t gic_v3_spi_attach(uint32_t intid, bool edge,
    void (*handler)(void *context, uint32_t intid), void *context) __attribute__((weak));
extern void gic_v3_spi_route_mpidr(uint32_t intid, uint64_t mpidr) __attribute__((weak));
extern int cpu_number(void);

#define QTIMER_FRAME0_PA  0x17c21000UL
#define QTIMER_SIZE       0x1000UL
#define QTIMER_SPI_INTID  40u
#define QT_CNTPCT_LO      0x00u
#define QT_CNTPCT_HI      0x04u
#define QT_CNTP_TVAL      0x28u
#define QT_CNTP_CTL       0x2cu
#define QT_CTL_ENABLE     1u
#define QT_CTL_IMASK      2u

static vm_offset_t qtimer_base;
static uint32_t qtimer_inited;
static int qtimer_last_cpu = -1;
static uint64_t qtimer_arms, qtimer_irqs;
static uint64_t psci_pc_attempts, psci_pc_wakes, psci_pc_ret_zero, psci_pc_errs;
static int64_t psci_pc_last_err;

static inline uint32_t
qt_rd(uint32_t off)
{
	return *(volatile uint32_t *)(qtimer_base + off);
}

static inline void
qt_wr(uint32_t off, uint32_t val)
{
	*(volatile uint32_t *)(qtimer_base + off) = val;
}

static void
qtimer_irq_handler(__unused void *ctx, __unused uint32_t intid)
{
	if (qtimer_base != 0) {
		qt_wr(QT_CNTP_CTL, QT_CTL_IMASK);
	}
	qtimer_last_cpu = cpu_number();
	os_atomic_inc(&qtimer_irqs, relaxed);
}

static bool
qtimer_ensure_init(void)
{
	if (qtimer_inited) {
		return qtimer_base != 0;
	}
	if (qtimer_base == 0) {
		qtimer_base = ml_io_map(QTIMER_FRAME0_PA, QTIMER_SIZE);
	}
	if (qtimer_base == 0) {
		return false;
	}
	qt_wr(QT_CNTP_CTL, QT_CTL_IMASK);
	if (&gic_v3_spi_attach != NULL) {
		if (gic_v3_spi_attach(QTIMER_SPI_INTID, false, qtimer_irq_handler, NULL) == KERN_SUCCESS) {
			if (&gic_v3_spi_route_mpidr != NULL) {
				gic_v3_spi_route_mpidr(QTIMER_SPI_INTID, 0ull);
			}
			qtimer_inited = 1;
		}
	}
	return qtimer_inited != 0;
}

static int
board_sysctl_psci_pc(__unused struct sysctl_oid *oidp, __unused void *arg1, __unused int arg2,
    struct sysctl_req *req)
{
	int val = (int)gPSCIPc, error;
	error = sysctl_handle_int(oidp, &val, 0, req);
	if (error || req->newptr == USER_ADDR_NULL) {
		return error;
	}
	if (val < 0 || val > 2) {
		return EINVAL;
	}
	gPSCIPc = (uint32_t)val;
	return 0;
}
SYSCTL_PROC(_kern_hakios, OID_AUTO, psci_pc,
    CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, 0, 0,
    board_sysctl_psci_pc, "I", "runtime PSCI rail-pc mode (0..2)");

static void
qtimer_arm_ticks(uint64_t delta_ticks)
{
	if (qtimer_base == 0) {
		return;
	}
	if (delta_ticks < 19200ULL) {
		delta_ticks = 19200ULL;
	} else if (delta_ticks > 96000000ULL) {
		delta_ticks = 96000000ULL;
	}
	qt_wr(QT_CNTP_TVAL, (uint32_t)delta_ticks);
	__asm__ volatile ("dsb sy" : : : "memory");
	qt_wr(QT_CNTP_CTL, QT_CTL_ENABLE);
	os_atomic_inc(&qtimer_arms, relaxed);
}

static void
qtimer_disarm(void)
{
	if (qtimer_base != 0) {
		qt_wr(QT_CNTP_CTL, QT_CTL_IMASK);
	}
}

static int
board_sysctl_qtimer_probe(__unused struct sysctl_oid *oidp, __unused void *arg1, __unused int arg2,
    struct sysctl_req *req)
{
	char buf[192];
	if (qtimer_base == 0) {
		qtimer_base = ml_io_map(QTIMER_FRAME0_PA, QTIMER_SIZE);
	}
	uint64_t cnt = 0;
	uint32_t ctl = 0;
	if (qtimer_base != 0) {
		uint32_t hi1 = qt_rd(QT_CNTPCT_HI);
		uint32_t lo = qt_rd(QT_CNTPCT_LO);
		uint32_t hi2 = qt_rd(QT_CNTPCT_HI);
		if (hi1 != hi2) {
			lo = qt_rd(QT_CNTPCT_LO);
		}
		cnt = ((uint64_t)hi2 << 32) | lo;
		ctl = qt_rd(QT_CNTP_CTL);
	}
	snprintf(buf, sizeof(buf),
	    "inited=%u cnt=%llu ctl=0x%x mach=%llu arms=%llu irqs=%llu last_cpu=%d",
	    qtimer_inited,
	    (unsigned long long)cnt, ctl,
	    (unsigned long long)mach_absolute_time(),
	    (unsigned long long)os_atomic_load(&qtimer_arms, relaxed),
	    (unsigned long long)os_atomic_load(&qtimer_irqs, relaxed),
	    qtimer_last_cpu);
	return sysctl_handle_string(oidp, buf, sizeof(buf), req);
}
SYSCTL_PROC(_kern_hakios, OID_AUTO, qtimer_probe,
    CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED, 0, 0,
    board_sysctl_qtimer_probe, "A", "read-only SM8250 QTimer Frame 0 probe");

static int
board_sysctl_qtimer_test(__unused struct sysctl_oid *oidp, __unused void *arg1, __unused int arg2,
    struct sysctl_req *req)
{
	int ms = 0, error;
	error = sysctl_handle_int(oidp, &ms, 0, req);
	if (error || req->newptr == USER_ADDR_NULL || ms <= 0) {
		return error;
	}
	if (ms > 1000) {
		ms = 1000;
	}
	if (!qtimer_ensure_init()) {
		return ENXIO;
	}
	qtimer_arm_ticks((uint64_t)ms * 19200ULL);
	return 0;
}
SYSCTL_PROC(_kern_hakios, OID_AUTO, qtimer_test,
    CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, 0, 0,
    board_sysctl_qtimer_test, "I", "one-shot QTimer Frame 0 SPI 40 test (ms)");

bool hakios_psci_powerdown_idle(int cpu, uint64_t entry_pa);
void hakios_psci_pc_woke(void);

bool
hakios_psci_powerdown_idle(int cpu, uint64_t entry_pa)
{
	if (gPSCIPc == 0 || cpu == 0 || entry_pa == 0) {
		return false;
	}
	if (gPSCIPc == 1u &&
	    (&hakios_display_is_blanked == NULL || !hakios_display_is_blanked())) {
		return false;
	}
	os_atomic_inc(&psci_pc_attempts, relaxed);
	int64_t ret = psci_smc(0xc4000001ULL, 0x40000004ULL, entry_pa, 0);
	if (ret == 0) {
		os_atomic_inc(&psci_pc_ret_zero, relaxed);
		return true;
	}
	psci_pc_last_err = ret;
	os_atomic_inc(&psci_pc_errs, relaxed);
	return false;
}

void
hakios_psci_pc_woke(void)
{
	os_atomic_inc(&psci_pc_wakes, relaxed);
}

static int
board_sysctl_psci_pc_stats(__unused struct sysctl_oid *oidp, __unused void *arg1, __unused int arg2,
    struct sysctl_req *req)
{
	char buf[192];
	snprintf(buf, sizeof(buf),
	    "enabled=%u attempts=%llu wakes=%llu ret_zero=%llu errs=%llu last_err=%lld",
	    gPSCIPc,
	    (unsigned long long)os_atomic_load(&psci_pc_attempts, relaxed),
	    (unsigned long long)os_atomic_load(&psci_pc_wakes, relaxed),
	    (unsigned long long)os_atomic_load(&psci_pc_ret_zero, relaxed),
	    (unsigned long long)os_atomic_load(&psci_pc_errs, relaxed),
	    (long long)psci_pc_last_err);
	return sysctl_handle_string(oidp, buf, sizeof(buf), req);
}
SYSCTL_PROC(_kern_hakios, OID_AUTO, psci_pc_stats,
    CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED, 0, 0,
    board_sysctl_psci_pc_stats, "A", "read-only EL3 PSCI_CPU_SUSPEND rail-pc powerdown stats");

bool
hakios_psci_retention_wfi(void)
{
	if (gPSCIWfi == 0) {
		return false;
	}
	int64_t ret = psci_smc(0xc4000001ULL, 1ULL, 0, 0);
	os_atomic_inc(&psci_wfi_calls, relaxed);
	if (ret != 0) {
		os_atomic_inc(&psci_wfi_errs, relaxed);
		return false;
	}
	return true;
}

static int
board_sysctl_psci_wfi_stats(__unused struct sysctl_oid *oidp, __unused void *arg1, __unused int arg2,
    struct sysctl_req *req)
{
	char buf[128];
	snprintf(buf, sizeof(buf), "enabled=%u calls=%llu errs=%llu",
	    gPSCIWfi ? 1u : 0u,
	    (unsigned long long)os_atomic_load(&psci_wfi_calls, relaxed),
	    (unsigned long long)os_atomic_load(&psci_wfi_errs, relaxed));
	return sysctl_handle_string(oidp, buf, sizeof(buf), req);
}
SYSCTL_PROC(_kern_hakios, OID_AUTO, psci_wfi_stats,
    CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED, 0, 0,
    board_sysctl_psci_wfi_stats, "A", "read-only EL3 PSCI_CPU_SUSPEND retention idle stats");

static int
board_sysctl_psci_info(__unused struct sysctl_oid *oidp, __unused void *arg1, __unused int arg2,
    struct sysctl_req *req)
{
	char buf[192];
	int64_t ver = psci_smc(0x84000000ULL, 0, 0, 0);
	int64_t f_susp = psci_smc(0x8400000aULL, 0xc4000001ULL, 0, 0);
	int64_t f_mode = psci_smc(0x8400000aULL, 0x8400000eULL, 0, 0);
	int64_t f_stat = psci_smc(0x8400000aULL, 0xc4000011ULL, 0, 0);
	unsigned maj = (unsigned)((ver >> 16) & 0xffffu);
	unsigned min = (unsigned)(ver & 0xffffu);
	snprintf(buf, sizeof(buf),
	    "ver=%u.%u cpu_suspend=%lld(0x%llx) set_mode=%lld stat_count=%lld",
	    maj, min,
	    (long long)f_susp, (unsigned long long)f_susp,
	    (long long)f_mode, (long long)f_stat);
	return sysctl_handle_string(oidp, buf, sizeof(buf), req);
}
SYSCTL_PROC(_kern_hakios, OID_AUTO, psci_info,
    CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED, 0, 0,
    board_sysctl_psci_info, "A", "read-only PSCI version and CPU_SUSPEND feature probe");

static char psci_test_result[96] = "not_run";
SYSCTL_STRING(_kern_hakios, OID_AUTO, psci_test_result,
    CTLFLAG_RD | CTLFLAG_LOCKED, psci_test_result, sizeof(psci_test_result),
    "last PSCI retention CPU_SUSPEND probe result");

static int
board_sysctl_psci_test(__unused struct sysctl_oid *oidp, __unused void *arg1, __unused int arg2,
    struct sysctl_req *req)
{
	int val = 0, error;
	error = sysctl_handle_int(oidp, &val, 0, req);
	if (error || req->newptr == USER_ADDR_NULL || val == 0) {
		return error;
	}
	uint32_t state = (uint32_t)val;
	if ((state & (1u << 30)) != 0) {
		snprintf(psci_test_result, sizeof(psci_test_result),
		    "refused:powerdown_state=0x%x", state);
		return EINVAL;
	}
	boolean_t prev = ml_set_interrupts_enabled(FALSE);
	uint64_t t0 = mach_absolute_time();
	int64_t ret = psci_smc(0xc4000001ULL, (uint64_t)state, 0, 0);
	uint64_t t1 = mach_absolute_time();
	ml_set_interrupts_enabled(prev);
	uint64_t ns = 0;
	absolutetime_to_nanoseconds(t1 - t0, &ns);
	snprintf(psci_test_result, sizeof(psci_test_result),
	    "state=0x%x ret=%lld us=%llu", state, (long long)ret, (unsigned long long)(ns / 1000ULL));
	return 0;
}
SYSCTL_PROC(_kern_hakios, OID_AUTO, psci_test,
    CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, 0, 0,
    board_sysctl_psci_test, "I", "one-shot retention-only PSCI_CPU_SUSPEND test (bit 30 must be 0)");

static void
format_tag(uint32_t tag, char out[12])
{
	unsigned char c[4] = {
		(unsigned char)(tag & 0xff),
		(unsigned char)((tag >> 8) & 0xff),
		(unsigned char)((tag >> 16) & 0xff),
		(unsigned char)((tag >> 24) & 0xff),
	};
	bool ok = (c[0] >= 0x20 && c[0] <= 0x7e);
	if (ok) {
		for (int k = 1; k < 4; k++) {
			if (c[k] == 0) {
				break;
			}
			if (c[k] < 0x20 || c[k] > 0x7e) {
				ok = false;
				break;
			}
		}
	}
	if (ok) {
		snprintf(out, 12, "%c%c%c%c",
		    c[0], c[1] ? c[1] : ' ', c[2] ? c[2] : ' ', c[3] ? c[3] : ' ');
		for (int k = 3; k >= 0 && out[k] == ' '; k--) {
			out[k] = '\0';
		}
	} else {
		snprintf(out, 12, "0x%08x", tag);
	}
}

static int
board_sysctl_soc_sleep(__unused struct sysctl_oid *oidp, __unused void *arg1, __unused int arg2,
    struct sysctl_req *req)
{
	char buf[320];
	if (rpmh_stats_va == 0) {
		rpmh_stats_va = ml_io_map(0x0c3f0000UL, 0x1000);
	}
	if (rpmh_stats_va == 0) {
		strlcpy(buf, "map_failed", sizeof(buf));
		return sysctl_handle_string(oidp, buf, sizeof(buf), req);
	}
	volatile uint32_t *h = (volatile uint32_t *)rpmh_stats_va;
	int off = snprintf(buf, sizeof(buf), "h=[%08x,%08x,%08x,%08x]",
	    h[0], h[1], h[2], h[3]);
	static const uint32_t offs[3] = { 0x48, 0x68, 0x88 };
	for (unsigned i = 0; i < 3 && off > 0 && (size_t)off < sizeof(buf); i++) {
		volatile uint32_t *r = (volatile uint32_t *)(rpmh_stats_va + offs[i]);
		uint32_t tag = r[0];
		uint32_t count = r[1];
		uint64_t acc = (uint64_t)r[6] | ((uint64_t)r[7] << 32);
		char t[12];
		format_tag(tag, t);
		off += snprintf(buf + off, sizeof(buf) - (size_t)off,
		    " @%x:%s(c=%u,ms=%llu)",
		    offs[i], t, count, (unsigned long long)(acc / 19200ULL));
	}
	return sysctl_handle_string(oidp, buf, sizeof(buf), req);
}
SYSCTL_PROC(_kern_hakios, OID_AUTO, soc_sleep,
    CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED, 0, 0,
    board_sysctl_soc_sleep, "A", "read-only SM8250 qcom,rpmh-stats AOP sleep counters");

static int
board_sysctl_cold_reboot(__unused struct sysctl_oid *oidp, __unused void *arg1, __unused int arg2,
    struct sysctl_req *req)
{
	int val = 0, error;

	error = sysctl_handle_int(oidp, &val, 0, req);
	if (error || req->newptr == USER_ADDR_NULL) {
		return error;
	}
	if (val == 1) {
		printf("thyme: cold_reboot requested; syncing storage and issuing PSCI_SYSTEM_RESET\n");
		loader_return_sync_hfs();
		register uint64_t x0 __asm__("x0") = 0x84000009ULL;
		__asm__ volatile ("smc #0" : "+r" (x0) : :
		    "x1", "x2", "x3", "x4", "x5", "x6", "x7", "x8", "x9", "x10", "x11", "x12", "x13", "x14", "x15", "x16", "x17");
	}
	return 0;
}
SYSCTL_PROC(_kern_hakios, OID_AUTO, cold_reboot,
    CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, 0, 0,
    board_sysctl_cold_reboot, "I", "Sync storage and issue PSCI_SYSTEM_RESET cold reboot");

vm_offset_t
hakios_board_addr(const char *name, vm_offset_t dflt)
{
	char arg[40] = "board_";
	uint64_t value = 0;

	strlcat(arg, name, sizeof(arg));
	if (PE_parse_boot_argn(arg, &value, sizeof(value)) && value != 0) {
		return (vm_offset_t)value;
	}
	return dflt;
}

uint32_t
hakios_board_number(const char *name, uint32_t dflt)
{
	char arg[40] = "board_";
	uint32_t value = 0;

	strlcat(arg, name, sizeof(arg));
	if (PE_parse_boot_argn(arg, &value, sizeof(value))) {
		return value;
	}
	return dflt;
}

void
hakios_board_report(void)
{
	static const char *const names[] = { "epss", "cmd_db", "rsc", "tsens0", "tsens1", "gcc", "dispcc", "intf", "ufshc",
		                             "spmi_core", "spmi_cnfg", "spmi_obsrvr" };
	int given = 0;

	for (unsigned i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
		vm_offset_t a = hakios_board_addr(names[i], 0);

		if (a != 0) {
			printf("board: %s at %#lx (from the command line)\n", names[i], (unsigned long)a);
			given++;
		}
	}
	if (given == 0) {
		printf("board: no board_ addresses given: the Xiaomi Mi 10S's (SM8250) for every block\n");
	}
}
