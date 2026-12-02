/*
 * The thermal service of the Xiaomi Mi 10S (thyme): every quarter of a second the SoC's 27 temperature
 * sensors are read, the governor of sys/hakios.thermal.h decides how fast each group of processor
 * cores may run and how hot iOS should be told the phone is, and that is carried out.
 *
 * Why there has to be one: with cpufreq=1 this kernel puts every group of cores it uses at the top of
 * its frequency table (bsd/dev/hakios.cpufreq.c) and nothing ever lowers it again -- Android's thermal
 * engine, which would, is not here. A long build in a terminal or a game would then run the cores
 * into the hardware's last-resort protection. This service is the missing governor:
 *
 *   - the cores are slowed a row of the frequency table at a time (three when far too hot) as soon as
 *     a sensor near them passes its limit (95 C for the cores, 100 C for the rest), and sped up again
 *     a row a second once everything is 5 C under it -- no see-saw;
 *   - heat from the GPU, the DSPs, the memory or the modem area slows every group, it is one package;
 *   - a hot battery (from bsd/dev/hakios.battery.c) holds the cores at half speed from 50 C, at the
 *     lowest from 58 C;
 *   - past thermal_stop for two seconds, the run ends in order: state is saved,
 *     the GPU, Wi-Fi and audio DSP are stopped and control returns to the loader; past 115 C, or when
 *     that hand-back cannot run, the panic path remains the last line of defence;
 *   - if the sensors stop answering for five seconds the cores are held at half speed: a sensor that
 *     cannot be read is no reason to run hot.
 *
 * What it tells:
 *   kern.hakios.thermal              a table: every sensor's reading and limit, each group's speed
 *   kern.hakios.thermal_pressure     iOS's pressure level 0..4 (nominal .. sleeping), for thermald in
 *                                     the userland, which posts it as com.apple.system.thermalpressurelevel
 *   kern.hakios.thermal_hottest      the hottest reading, in tenths of a degree
 *   kern.hakios.thermal_throttles    how many times a group was slowed over the run
 *
 * On by default whenever cpufreq=1 has raised a group (that is when it is needed); thermal=0 turns it
 * off, thermal=2 turns it on to watch and report without cpufreq (no caps to set then). Only reads the
 * sensors -- TSENS is never written, its own thresholds stay as the firmware set them.
 *
 * The sensors' register layout: Linux drivers/thermal/qcom/tsens-v2.c (as bsd/dev/hakios.adreno.c
 * already reads the GPU's two): a status word per sensor at 0xa0 + 4 n, the last reading in its low 12
 * bits, signed, in tenths of a degree, bit 21 set when the reading is valid.
 */
#include <arm/hakios_idle_trace.h>
#include <kern/clock.h>
#include <kern/locks.h>
#include <kern/thread.h>
#include <libkern/libkern.h>
#include <mach/mach_types.h>
#include <machine/machine_routines.h>
#include <pexpert/pexpert.h>
#include <pexpert/device_tree.h>
#include <sys/hakios.input.h>
#include <sys/hakios.thermal.h>
#include <sys/sysctl.h>
#include <sys/hakios.board.h>
#include <sys/systm.h>

extern vm_offset_t ml_io_map(vm_offset_t phys_addr, vm_size_t size);
extern void loader_log_putc(char c);
extern void loader_return(void);
extern void loader_return_sync_hfs(void);
extern bool loader_return_claim_orderly(void);
extern kern_return_t thread_terminate(thread_t thread);
extern void hakios_var_save_on_return(void);

#define TSENS0_TM               hakios_board_addr("tsens0", 0x0c263000UL)    /* dt: tsens@c222000, "tsens_tm_physical" */
#define TSENS1_TM               hakios_board_addr("tsens1", 0x0c265000UL)    /* dt: tsens@c223000 */
#define TSENS_TM_SIZE           0x1000UL
#define TSENS_STATUS(sensor)    (0xa0 + 4 * (sensor))
#define TSENS_VALID             (1u << 21)
#define TSENS_TRIES             4               /* a sensor caught between two conversions is asked again */

static vm_offset_t tsens[2];
static struct thermal_gov gov;
static int16_t readings[THERMAL_ZONES];
static bool thermal_caps_on;                    /* cpufreq raised a group: there are caps to set */

/* what the sysctls show, kept by the service's thread and read by anyone */
static LCK_GRP_DECLARE(thermal_lck_grp, "hakios-thermal");
static LCK_MTX_DECLARE(thermal_mtx, &thermal_lck_grp);
static char thermal_text[3072];
static int thermal_pressure, thermal_hottest = THERMAL_INVALID, thermal_throttles, thermal_running;
static uint32_t thermal_stop_celsius = 105;
static uint32_t thermal_battery_stop_celsius;
static uint32_t thermal_rise_stop;
static struct thermal_rise_guard rise_guard;
static struct thermal_rise_response rise_response;
static unsigned thermal_stop_strikes;
static bool thermal_stopping;
static uint64_t thermal_exit_started_ns;
static uint32_t power_trace;

#define THERMAL_STOP_TICKS 8               /* two seconds at or above thermal_stop */

SYSCTL_DECL(_kern_hakios);
SYSCTL_INT(_kern_hakios, OID_AUTO, thermal_pressure, CTLFLAG_RD | CTLFLAG_LOCKED, &thermal_pressure, 0,
    "iOS thermal pressure level: 0 nominal, 1 moderate, 2 heavy, 3 trapping, 4 sleeping");
SYSCTL_INT(_kern_hakios, OID_AUTO, thermal_hottest, CTLFLAG_RD | CTLFLAG_LOCKED, &thermal_hottest, 0,
    "the hottest sensor's reading, tenths of a degree Celsius");
SYSCTL_INT(_kern_hakios, OID_AUTO, thermal_throttles, CTLFLAG_RD | CTLFLAG_LOCKED, &thermal_throttles, 0,
    "how many times a group of cores was slowed down");
SYSCTL_INT(_kern_hakios, OID_AUTO, thermal_running, CTLFLAG_RD | CTLFLAG_LOCKED, &thermal_running, 0,
    "1 while the thermal service runs");

static int
thermal_sysctl_text(__unused struct sysctl_oid *oidp, __unused void *arg1, __unused int arg2, struct sysctl_req *req)
{
	static char copy[sizeof(thermal_text)];

	lck_mtx_lock(&thermal_mtx);
	strlcpy(copy, thermal_running ? thermal_text : "thermal: not running (thermal=0, or no cpufreq=1)\n", sizeof(copy));
	lck_mtx_unlock(&thermal_mtx);
	return SYSCTL_OUT(req, copy, strlen(copy) + 1);
}
SYSCTL_PROC(_kern_hakios, OID_AUTO, thermal, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED, 0, 0,
    thermal_sysctl_text, "A", "every temperature sensor and every group of cores, as a table");

/* the kernel's log and the loader's, like the other drivers of the phone's bring-up */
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

/* "95.3" from 953; "-" for no reading */
static const char *
tenths_text(int t, char *buf, size_t size)
{
	if (t == THERMAL_INVALID) {
		strlcpy(buf, "-", size);
	} else {
		snprintf(buf, size, "%s%d.%d", t < 0 ? "-" : "", (t < 0 ? -t : t) / 10, (t < 0 ? -t : t) % 10);
	}
	return buf;
}

/* one sensor's reading, THERMAL_INVALID if it has none after a few tries */
static int16_t
read_sensor(unsigned block, unsigned sensor)
{
	for (int i = 0; i < TSENS_TRIES; i++) {
		uint32_t status = *(volatile uint32_t *)(tsens[block] + TSENS_STATUS(sensor));

		if (status & TSENS_VALID) {
			return (int16_t)((int32_t)(status << 20) >> 20);
		}
	}
	return THERMAL_INVALID;
}

static bool
umi_board(void)
{
	DTEntry chosen;
	const void *board;
	unsigned size;

	return SecureDTLookupEntry(NULL, "/chosen", &chosen) == kSuccess &&
	    SecureDTGetProperty(chosen, "hakios-board", &board, &size) == kSuccess &&
    size == 6 && memcmp(board, "thyme", 5) == 0;
}

/* the table of kern.hakios.thermal, from this tick's readings and decisions */
static void
write_text(int battery)
{
	static char text[sizeof(thermal_text)];
	size_t n = 0;
	char a[16], b[16], c[16];

	n += snprintf(text + n, sizeof(text) - n, "pressure %s (%d), hottest %s %s C, battery %s C, slowed %d times\n",
	    thermal_level_name(gov.level), gov.level, gov.hottest >= 0 ? hakios_thermal_zones[gov.hottest].name : "-",
	    tenths_text(gov.hottest_temp, a, sizeof(a)), tenths_text(battery < -2000 ? THERMAL_INVALID : battery, b, sizeof(b)),
	    (int)gov.throttles);
	for (int d = 0; d < THERMAL_DOMAINS && n < sizeof(text); d++) {
		static const char *const names[THERMAL_DOMAINS] = { "small cores", "big cores", "prime core" };

		if (gov.top[d] < 0) {
			n += snprintf(text + n, sizeof(text) - n, "%-12s not ours\n", names[d]);
		} else {
			n += snprintf(text + n, sizeof(text) - n, "%-12s row %d of %d, %u MHz of %u\n", names[d], gov.cap[d],
			    gov.top[d], hakios_cpufreq_khz(d, gov.cap[d]) / 1000, hakios_cpufreq_khz(d, gov.top[d]) / 1000);
		}
	}
	for (int z = 0; z < THERMAL_ZONES && n < sizeof(text); z++) {
		const struct thermal_zone *zone = &hakios_thermal_zones[z];

		n += snprintf(text + n, sizeof(text) - n, "%-9s tsens%u/%-2u %6s C   limit %s, stop %s\n", zone->name, zone->block,
		    zone->sensor, tenths_text(readings[z], a, sizeof(a)), tenths_text(zone->passive, b, sizeof(b)),
		    tenths_text(zone->critical, c, sizeof(c)));
	}
	lck_mtx_lock(&thermal_mtx);
	memcpy(thermal_text, text, sizeof(thermal_text));
	thermal_text[sizeof(thermal_text) - 1] = 0;
	thermal_pressure = gov.level;
	thermal_hottest = gov.hottest_temp;
	thermal_throttles = (int)gov.throttles;
	lck_mtx_unlock(&thermal_mtx);
}

static void
trace_idle_counters(uint64_t governor_ms)
{
	static struct hakios_cpu_idle_counters before[8];
	static bool valid_before[8];
	int64_t wfi[8], irq[8], ipi[8], timer[8];

	for (unsigned cpu = 0; cpu < sizeof(before) / sizeof(before[0]); cpu++) {
		struct hakios_cpu_idle_counters now = { 0 };
		bool valid = ml_hakios_idle_counters((int)cpu, &now);

		wfi[cpu] = irq[cpu] = ipi[cpu] = timer[cpu] = -1;
		if (valid && valid_before[cpu]) {
			/* Unsigned subtraction keeps the one-interval delta across wrap. */
			wfi[cpu] = now.wfi - before[cpu].wfi;
			irq[cpu] = now.irq - before[cpu].irq;
			ipi[cpu] = now.ipi - before[cpu].ipi;
			timer[cpu] = now.timer - before[cpu].timer;
		}
		before[cpu] = now;
		valid_before[cpu] = valid;
	}
	tell("poweridle: governor_ms=%llu wfi=%lld,%lld,%lld,%lld,%lld,%lld,%lld,%lld\n",
	    governor_ms, wfi[0], wfi[1], wfi[2], wfi[3], wfi[4], wfi[5], wfi[6], wfi[7]);
	tell("poweridle: governor_ms=%llu irq=%lld,%lld,%lld,%lld,%lld,%lld,%lld,%lld\n",
	    governor_ms, irq[0], irq[1], irq[2], irq[3], irq[4], irq[5], irq[6], irq[7]);
	tell("poweridle: governor_ms=%llu ipi=%lld,%lld,%lld,%lld,%lld,%lld,%lld,%lld\n",
	    governor_ms, ipi[0], ipi[1], ipi[2], ipi[3], ipi[4], ipi[5], ipi[6], ipi[7]);
	tell("poweridle: governor_ms=%llu timer=%lld,%lld,%lld,%lld,%lld,%lld,%lld,%lld\n",
	    governor_ms, timer[0], timer[1], timer[2], timer[3], timer[4], timer[5], timer[6], timer[7]);
}

static void
trace_ipi_sends(uint64_t governor_ms)
{
	static struct hakios_ipi_counters before;
	struct hakios_ipi_counters counts, delta;

	ml_hakios_ipi_trace_totals(&counts);
	for (unsigned int kind = 0; kind < HAKIOS_IPI_KINDS; kind++) {
		delta.sent[kind] = counts.sent[kind] - before.sent[kind];
	}
	for (unsigned int source = 0; source < HAKIOS_AST_SOURCES; source++) {
		delta.ast[source] = counts.ast[source] - before.ast[source];
	}
	delta.ast_pending = counts.ast_pending - before.ast_pending;
	before = counts;
	if (governor_ms != 0) {
		tell("poweripi: governor_ms=%llu wake=%u deferred_wake=%u ast=%u xcall=%u timer=%u other=%u\n",
		    governor_ms, delta.sent[HAKIOS_IPI_WAKE], delta.sent[HAKIOS_IPI_DEFERRED_WAKE],
		    delta.sent[HAKIOS_IPI_AST], delta.sent[HAKIOS_IPI_XCALL], delta.sent[HAKIOS_IPI_TIMER],
		    delta.sent[HAKIOS_IPI_OTHER]);
		tell("powerast: governor_ms=%llu dispatch=%u stop_wait=%u priority=%u eager=%u sfi=%u thread_act=%u other=%u pending=%u\n",
		    governor_ms, delta.ast[HAKIOS_AST_DISPATCH], delta.ast[HAKIOS_AST_STOP_WAIT],
		    delta.ast[HAKIOS_AST_PRIORITY], delta.ast[HAKIOS_AST_EAGER], delta.ast[HAKIOS_AST_SFI],
		    delta.ast[HAKIOS_AST_THREAD_ACT], delta.ast[HAKIOS_AST_OTHER], delta.ast_pending);
	}
}

static void
trace_sched_ipi(uint64_t governor_ms)
{
	static struct hakios_sched_ipi_counters before;
	struct hakios_sched_ipi_counters now;

	ml_hakios_sched_ipi_trace_totals(&now);
	if (governor_ms != 0) {
		tell("powersched: governor_ms=%llu bound=%u preempt=%u smt=%u spill=%u rebalance=%u rt=%u equal_timeshare=%u already_urgent=%u equal_quantum_skips=%u\n",
		    governor_ms, now.bound - before.bound, now.preempt - before.preempt,
		    now.smt_rebalance - before.smt_rebalance, now.spill - before.spill,
		    now.rebalance - before.rebalance, now.realtime - before.realtime,
		    now.equal_timeshare - before.equal_timeshare, now.already_urgent - before.already_urgent,
		    now.equal_quantum_skips - before.equal_quantum_skips);
	}
	before = now;
}

static void
trace_sched_task_role(uint64_t governor_ms, const char *role, uint32_t *now, uint32_t *before)
{
	uint32_t tracked = 0;
	for (unsigned int pid = 0; pid <= HAKIOS_SCHED_PID_LIMIT; pid++) {
		uint32_t total = now[pid];
		now[pid] -= before[pid];
		before[pid] = total;
		if (pid < HAKIOS_SCHED_PID_LIMIT) {
			tracked += now[pid];
		}
	}
	uint32_t overflow = now[HAKIOS_SCHED_PID_LIMIT];
	if (governor_ms == 0 || (tracked == 0 && overflow == 0)) {
		return;
	}

	int pid[4] = { -1, -1, -1, -1 };
	uint32_t hits[4] = { 0 };
	for (unsigned int rank = 0; rank < sizeof(pid) / sizeof(pid[0]); rank++) {
		for (unsigned int candidate = 0; candidate < HAKIOS_SCHED_PID_LIMIT; candidate++) {
			if (now[candidate] > hits[rank]) {
				hits[rank] = now[candidate];
				pid[rank] = (int)candidate;
			}
		}
		if (pid[rank] >= 0) {
			now[pid[rank]] = 0;
		}
	}
	tell("powerproc: governor_ms=%llu role=%s tracked=%u overflow=%u top=%d:%u,%d:%u,%d:%u,%d:%u\n",
	    governor_ms, role, tracked, overflow, pid[0], hits[0], pid[1], hits[1],
	    pid[2], hits[2], pid[3], hits[3]);
}

static void
trace_sched_tasks(uint64_t governor_ms)
{
	static struct hakios_sched_task_counters now, before;

	ml_hakios_sched_task_trace_totals(&now);
	trace_sched_task_role(governor_ms, "sender", now.sender, before.sender);
	trace_sched_task_role(governor_ms, "candidate", now.candidate, before.candidate);
}

static void
trace_sched_kernel_threads(uint64_t governor_ms)
{
	static uint32_t now[HAKIOS_SCHED_TID_LIMIT + 1], before[HAKIOS_SCHED_TID_LIMIT + 1];
	uint32_t tracked = 0;

	ml_hakios_sched_kernel_trace_totals(now);
	for (unsigned int tid = 0; tid <= HAKIOS_SCHED_TID_LIMIT; tid++) {
		uint32_t total = now[tid];
		now[tid] -= before[tid];
		before[tid] = total;
		if (tid < HAKIOS_SCHED_TID_LIMIT) {
			tracked += now[tid];
		}
	}
	uint32_t overflow = now[HAKIOS_SCHED_TID_LIMIT];
	if (governor_ms == 0 || (tracked == 0 && overflow == 0)) {
		return;
	}

	tell("powerkthread: governor_ms=%llu tracked=%u overflow=%u\n", governor_ms, tracked, overflow);
	for (unsigned int rank = 0; rank < 4; rank++) {
		unsigned int best = 0;
		for (unsigned int tid = 1; tid < HAKIOS_SCHED_TID_LIMIT; tid++) {
			if (now[tid] > now[best]) {
				best = tid;
			}
		}
		if (now[best] == 0) {
			break;
		}
		tell("powerkthread: governor_ms=%llu tid=%u preempt=%u entry_offset=%#x\n",
		    governor_ms, best, now[best], ml_hakios_sched_kernel_entry_offset(best));
		now[best] = 0;
	}
}

static void
trace_mpsc_work(uint64_t governor_ms)
{
	static struct hakios_mpsc_counters before[HAKIOS_MPSC_TRACE_QUEUES];
	struct hakios_mpsc_counters now[HAKIOS_MPSC_TRACE_QUEUES];
	uint64_t tid = ml_hakios_mpsc_trace_totals(now);

	for (unsigned int i = 0; i < HAKIOS_MPSC_TRACE_QUEUES; i++) {
		uint64_t items = now[i].items - before[i].items;
		uint64_t wakeups = now[i].wakeups - before[i].wakeups;
		uint64_t cpu_ns;
		absolutetime_to_nanoseconds(now[i].cpu_ticks - before[i].cpu_ticks, &cpu_ns);
		if (governor_ms != 0 && (items != 0 || cpu_ns != 0 || wakeups != 0)) {
			tell("powermpsc: governor_ms=%llu tid=%llu invoke_offset=%#x items=%llu cpu_us=%llu wakeups=%llu\n",
			    governor_ms, tid, now[i].invoke_offset, items, cpu_ns / NSEC_PER_USEC, wakeups);
		}
		before[i] = now[i];
	}
}

static void
trace_timer_calls(uint64_t governor_ms)
{
	uint32_t offsets[HAKIOS_TIMER_TRACE_SLOTS], counts[HAKIOS_TIMER_TRACE_SLOTS];
	uint32_t overflow = 0;
	uint32_t total = ml_hakios_timer_trace_drain(offsets, counts, &overflow);

	if (governor_ms == 0 || (total == 0 && overflow == 0)) {
		return;
	}
	uint32_t top_off[4] = { 0 }, top_cnt[4] = { 0 };
	for (unsigned r = 0; r < 4; r++) {
		int best = -1;
		for (unsigned i = 0; i < HAKIOS_TIMER_TRACE_SLOTS; i++) {
			if (counts[i] > top_cnt[r]) {
				top_cnt[r] = counts[i];
				best = (int)i;
			}
		}
		if (best < 0) {
			break;
		}
		top_off[r] = offsets[best];
		counts[best] = 0;
	}
	tell("powertimer: governor_ms=%llu total=%u overflow=%u top=%#x:%u,%#x:%u,%#x:%u,%#x:%u\n",
	    governor_ms, total, overflow, top_off[0], top_cnt[0], top_off[1], top_cnt[1],
	    top_off[2], top_cnt[2], top_off[3], top_cnt[3]);
}

static void
trace_wait_timers(uint64_t governor_ms)
{
	static uint32_t kbefore[HAKIOS_SCHED_TID_LIMIT + 1];
	static uint32_t pbefore[HAKIOS_SCHED_PID_LIMIT + 1];
	uint32_t know[HAKIOS_SCHED_TID_LIMIT + 1];
	uint32_t pnow[HAKIOS_SCHED_PID_LIMIT + 1];
	uint32_t ktotal = 0, utotal = 0;

	ml_hakios_wait_timer_trace_totals(know, pnow);
	for (unsigned int tid = 0; tid <= HAKIOS_SCHED_TID_LIMIT; tid++) {
		uint32_t val = know[tid];
		know[tid] -= kbefore[tid];
		kbefore[tid] = val;
		ktotal += know[tid];
	}
	for (unsigned int pid = 0; pid <= HAKIOS_SCHED_PID_LIMIT; pid++) {
		uint32_t val = pnow[pid];
		pnow[pid] -= pbefore[pid];
		pbefore[pid] = val;
		if (pid != 0) {
			utotal += pnow[pid];
		}
	}
	if (governor_ms == 0 || (ktotal == 0 && utotal == 0)) {
		return;
	}
	unsigned int ktid[6] = { 0 };
	uint32_t kcnt[6] = { 0 }, koff[6] = { 0 };
	for (unsigned int r = 0; r < 6; r++) {
		unsigned int best = 0;
		for (unsigned int tid = 1; tid < HAKIOS_SCHED_TID_LIMIT; tid++) {
			if (know[tid] > know[best]) {
				best = tid;
			}
		}
		if (know[best] == 0) {
			break;
		}
		ktid[r] = best;
		kcnt[r] = know[best];
		koff[r] = ml_hakios_sched_kernel_entry_offset(best);
		know[best] = 0;
	}
	int upid[4] = { -1, -1, -1, -1 };
	uint32_t ucnt[4] = { 0 };
	for (unsigned int r = 0; r < 4; r++) {
		unsigned int best = 1;
		for (unsigned int pid = 2; pid < HAKIOS_SCHED_PID_LIMIT; pid++) {
			if (pnow[pid] > pnow[best]) {
				best = pid;
			}
		}
		if (pnow[best] == 0) {
			break;
		}
		upid[r] = (int)best;
		ucnt[r] = pnow[best];
		pnow[best] = 0;
	}
	tell("powerwaittimer: governor_ms=%llu ktotal=%u utotal=%u kover=%u uover=%u "
	    "ktop=%u(%#x):%u,%u(%#x):%u,%u(%#x):%u,%u(%#x):%u,%u(%#x):%u,%u(%#x):%u "
	    "utop=%d:%u,%d:%u,%d:%u,%d:%u\n",
	    governor_ms, ktotal, utotal, know[HAKIOS_SCHED_TID_LIMIT], pnow[HAKIOS_SCHED_PID_LIMIT],
	    ktid[0], koff[0], kcnt[0], ktid[1], koff[1], kcnt[1],
	    ktid[2], koff[2], kcnt[2], ktid[3], koff[3], kcnt[3],
	    ktid[4], koff[4], kcnt[4], ktid[5], koff[5], kcnt[5],
	    upid[0], ucnt[0], upid[1], ucnt[1], upid[2], ucnt[2], upid[3], ucnt[3]);
}

static void
trace_cputop(uint64_t governor_ms)
{
	static uint64_t kbefore[HAKIOS_SCHED_TID_LIMIT + 1];
	static uint64_t pbefore[HAKIOS_SCHED_PID_LIMIT + 1];
	static uint64_t know[HAKIOS_SCHED_TID_LIMIT + 1];
	static uint64_t pnow[HAKIOS_SCHED_PID_LIMIT + 1];
	uint64_t ktotal_ns = 0, utotal_ns = 0;

	ml_hakios_cputime_trace_totals(know, pnow);
	for (unsigned int tid = 0; tid <= HAKIOS_SCHED_TID_LIMIT; tid++) {
		uint64_t val = know[tid];
		uint64_t dt = val - kbefore[tid];
		kbefore[tid] = val;
		absolutetime_to_nanoseconds(dt, &know[tid]);
		ktotal_ns += know[tid];
	}
	for (unsigned int pid = 0; pid <= HAKIOS_SCHED_PID_LIMIT; pid++) {
		uint64_t val = pnow[pid];
		uint64_t dt = val - pbefore[pid];
		pbefore[pid] = val;
		absolutetime_to_nanoseconds(dt, &pnow[pid]);
		if (pid != 0) {
			utotal_ns += pnow[pid];
		}
	}
	if (governor_ms == 0 || (ktotal_ns == 0 && utotal_ns == 0)) {
		return;
	}
	unsigned int ktid[6] = { 0 };
	uint64_t kus[6] = { 0 };
	uint32_t koff[6] = { 0 };
	for (unsigned int r = 0; r < 6; r++) {
		unsigned int best = 0;
		for (unsigned int tid = 1; tid < HAKIOS_SCHED_TID_LIMIT; tid++) {
			if (know[tid] > know[best]) {
				best = tid;
			}
		}
		if (know[best] == 0) {
			break;
		}
		ktid[r] = best;
		kus[r] = know[best] / 1000;
		koff[r] = ml_hakios_sched_kernel_entry_offset(best);
		know[best] = 0;
	}
	int upid[6] = { -1, -1, -1, -1, -1, -1 };
	uint64_t uus[6] = { 0 };
	for (unsigned int r = 0; r < 6; r++) {
		unsigned int best = 1;
		for (unsigned int pid = 2; pid < HAKIOS_SCHED_PID_LIMIT; pid++) {
			if (pnow[pid] > pnow[best]) {
				best = pid;
			}
		}
		if (pnow[best] == 0) {
			break;
		}
		upid[r] = (int)best;
		uus[r] = pnow[best] / 1000;
		pnow[best] = 0;
	}
	tell("powercputop: governor_ms=%llu ktotal_us=%llu utotal_us=%llu "
	    "ktop=%u(%#x):%llu,%u(%#x):%llu,%u(%#x):%llu,%u(%#x):%llu,%u(%#x):%llu,%u(%#x):%llu "
	    "utop=%d:%llu,%d:%llu,%d:%llu,%d:%llu,%d:%llu,%d:%llu\n",
	    governor_ms, ktotal_ns / 1000, utotal_ns / 1000,
	    ktid[0], koff[0], kus[0], ktid[1], koff[1], kus[1],
	    ktid[2], koff[2], kus[2], ktid[3], koff[3], kus[3],
	    ktid[4], koff[4], kus[4], ktid[5], koff[5], kus[5],
	    upid[0], uus[0], upid[1], uus[1], upid[2], uus[2],
	    upid[3], uus[3], upid[4], uus[4], upid[5], uus[5]);
}

static void
trace_spi(uint64_t governor_ms)
{
	static uint32_t prev_ids[HAKIOS_SPI_TRACE_SLOTS];
	static uint64_t prev_cnts[HAKIOS_SPI_TRACE_SLOTS];
	static uint64_t prev_unhandled;
	uint32_t ids[HAKIOS_SPI_TRACE_SLOTS];
	uint64_t cnts[HAKIOS_SPI_TRACE_SLOTS];
	uint64_t deltas[HAKIOS_SPI_TRACE_SLOTS] = { 0 };
	uint64_t unhandled = 0, total = 0, un_delta = 0;
	uint32_t last_un = 0;
	uint32_t n = gic_v3_spi_trace_snapshot(ids, cnts, &unhandled, &last_un);

	for (uint32_t i = 0; i < n; i++) {
		uint64_t old = 0;
		for (uint32_t j = 0; j < HAKIOS_SPI_TRACE_SLOTS; j++) {
			if (prev_ids[j] == ids[i]) {
				old = prev_cnts[j];
				break;
			}
		}
		deltas[i] = cnts[i] - old;
		total += deltas[i];
	}
	for (uint32_t i = 0; i < HAKIOS_SPI_TRACE_SLOTS; i++) {
		prev_ids[i] = ids[i];
		prev_cnts[i] = cnts[i];
	}
	un_delta = unhandled - prev_unhandled;
	prev_unhandled = unhandled;
	if (governor_ms == 0 || (total == 0 && un_delta == 0)) {
		return;
	}
	uint32_t top_id[4] = { 0 };
	uint64_t top_cnt[4] = { 0 };
	for (unsigned int r = 0; r < 4; r++) {
		int best = -1;
		for (uint32_t i = 0; i < n; i++) {
			if (deltas[i] > 0 && (best < 0 || deltas[i] > deltas[best])) {
				best = (int)i;
			}
		}
		if (best < 0) {
			break;
		}
		top_id[r] = ids[best];
		top_cnt[r] = deltas[best];
		deltas[best] = 0;
	}
	tell("powerspi: governor_ms=%llu total=%llu unhandled=%llu last_un=%u top=%u:%llu,%u:%llu,%u:%llu,%u:%llu\n",
	    governor_ms, total, un_delta, last_un,
	    top_id[0], top_cnt[0], top_id[1], top_cnt[1], top_id[2], top_cnt[2], top_id[3], top_cnt[3]);
}

static void
trace_psci(uint64_t governor_ms)
{
	extern void psci_smp_idle_stats(uint64_t *wfi, uint64_t *pc_enter, uint64_t *pc_resume,
	    uint64_t *pc_migrated, uint64_t *pc_skip_tmr, uint64_t *pc_fail);
	extern void psci_smp_cpu0_idle_stats(uint64_t *cpu0_pc, uint64_t *qtimer_irq);
	extern uint64_t psci_smp_llcc_enter_count(void);
	extern uint64_t psci_smp_cpu0_llcc_count(void);
	static uint64_t pw, pe, pr, pm, ps, pf, pc0, pq, pl, pc0l;
	uint64_t nw = 0, ne = 0, nr = 0, nm = 0, ns = 0, nf = 0, nc0 = 0, nq = 0, nl = 0, nc0l = 0;

	psci_smp_idle_stats(&nw, &ne, &nr, &nm, &ns, &nf);
	psci_smp_cpu0_idle_stats(&nc0, &nq);
	nl = psci_smp_llcc_enter_count();
	nc0l = psci_smp_cpu0_llcc_count();
	uint64_t dw = nw - pw, de = ne - pe, dr = nr - pr, dm = nm - pm, ds = ns - ps, df = nf - pf;
	uint64_t dc0 = nc0 - pc0, dq = nq - pq, dl = nl - pl, dc0l = nc0l - pc0l;
	pw = nw; pe = ne; pr = nr; pm = nm; ps = ns; pf = nf; pc0 = nc0; pq = nq; pl = nl; pc0l = nc0l;
	if (governor_ms == 0 || (dw == 0 && de == 0 && dr == 0 && dm == 0 && ds == 0 && df == 0 && dc0 == 0 && dq == 0 && dl == 0 && dc0l == 0)) {
		return;
	}
	tell("powerpsci: governor_ms=%llu wfi=%llu pc_enter=%llu pc_resume=%llu pc_migrated=%llu pc_skip_tmr=%llu pc_fail=%llu cpu0_pc=%llu qtmr=%llu llcc=%llu c0_llcc=%llu\n",
	    governor_ms, dw, de, dr, dm, ds, df, dc0, dq, dl, dc0l);
	if ((governor_ms % 10000ULL) == 0) {
		extern void psci_smp_residency_us(uint64_t *all_pc_us, uint64_t *cpu0_pc_us);
		static uint64_t p_all_us, p_c0_us;
		uint64_t n_all_us = 0, n_c0_us = 0;
		psci_smp_residency_us(&n_all_us, &n_c0_us);
		uint64_t d_all = n_all_us - p_all_us, d_c0 = n_c0_us - p_c0_us;
		p_all_us = n_all_us; p_c0_us = n_c0_us;
		tell("powerpsci_res: governor_ms=%llu all_pc_ms=%llu c0_pc_ms=%llu\n",
		    governor_ms, d_all / 1000ULL, d_c0 / 1000ULL);
	}
	if (governor_ms == 160000ULL) {
		for (int base = 0; base < THERMAL_ZONES; base += 9) {
			char buf[256];
			int off = snprintf(buf, sizeof(buf), "thermalmap:");
			for (int z = base; z < THERMAL_ZONES && z < base + 9 && off < (int)sizeof(buf) - 24; z++) {
				off += snprintf(buf + off, sizeof(buf) - off, " %s=%d",
				    hakios_thermal_zones[z].name, readings[z]);
			}
			tell("%s\n", buf);
		}
	}
	{
		extern void hakios_cpufreq_state(uint32_t khz_out[3], uint32_t *ddr_vote_out, int *gpu_lvl_out);
		uint32_t khz[3] = { 0, 0, 0 }, ddr_v = 0;
		int gpu_l = -1;
		hakios_cpufreq_state(khz, &ddr_v, &gpu_l);
		tell("powerdvfs: governor_ms=%llu cpu_mhz=%u,%u,%u ddr=%u gpu=%d\n",
		    governor_ms, khz[0] / 1000, khz[1] / 1000, khz[2] / 1000, ddr_v, gpu_l);
	}
}

/* Debug sampling starts before userland and uses the existing governor tick. */
static void
trace_power(uint64_t ticks, int battery)
{
	extern bool ml_cpu_idle_time(int cpu_id, uint64_t *idle);
	static uint64_t previous, idle_before[8];
	static bool valid_before[8];
	uint64_t now = mach_absolute_time();
	uint64_t elapsed = now - previous;
	int busy[8];
	for (unsigned cpu = 0; cpu < sizeof(busy) / sizeof(busy[0]); cpu++) {
		uint64_t idle = 0;
		bool valid = ml_cpu_idle_time((int)cpu, &idle);
		busy[cpu] = -1;
		if (previous && elapsed && valid && valid_before[cpu] && idle >= idle_before[cpu]) {
			uint64_t slept = MIN(elapsed, idle - idle_before[cpu]);
			busy[cpu] = (int)((elapsed - slept) * 1000 / elapsed);
		}
		idle_before[cpu] = idle;
		valid_before[cpu] = valid;
	}
	previous = now;
	tell("powertrace: governor_ms=%llu hottest_deci_C=%d zone=%s battery_deci_C=%d "
	    "cpu_busy_permille=%d,%d,%d,%d,%d,%d,%d,%d\n",
	    ticks * THERMAL_TICK_MS, gov.hottest_temp,
	    gov.hottest >= 0 ? hakios_thermal_zones[gov.hottest].name : "-", battery,
	    busy[0], busy[1], busy[2], busy[3], busy[4], busy[5], busy[6], busy[7]);

	uint32_t poll;
	int temperature;
	const char *source = hakios_battery_temperature_observation(&poll, &temperature);
	tell("powerbattery: governor_ms=%llu source=%s poll=%u provider_C=%d\n",
	    ticks * THERMAL_TICK_MS, source, poll, temperature);
}

static uint64_t
thermal_now_ns(void)
{
	uint64_t now;
	absolutetime_to_nanoseconds(mach_absolute_time(), &now);
	return now;
}

static uint64_t
thermal_exit_ms(void)
{
	return (thermal_now_ns() - thermal_exit_started_ns) / NSEC_PER_MSEC;
}

static void
thermal_exit_stage(const char *stage)
{
	tell("thermal-exit: since_ms=%llu stage=%s\n", thermal_exit_ms(), stage);
}

/* Some drivers sleep waiting for a firmware acknowledgement. Keep the
 * governor sampling and the critical protection active during those waits. */
static void
thermal_exit_shutdown(__unused void *arg, __unused wait_result_t wr)
{
	thermal_exit_stage("save");
	hakios_var_save_on_return();
	thermal_exit_stage("adreno");
	hakios_adreno_stop();
	thermal_exit_stage("wifi");
	hakios_wifi_stop();
	thermal_exit_stage("adsp");
	hakios_adsp_stop();
	thermal_exit_stage("slpi");
	hakios_slpi_stop();
	loader_return_sync_hfs();
	thermal_exit_stage("handoff");
	loader_return();
	thread_terminate(current_thread());
}

static void
thermal_exit_sample(uint64_t since_ms, int peak, int battery)
{
	tell("thermal-exit: since_ms=%llu hottest_deci_C=%d zone=%s peak_deci_C=%d battery_deci_C=%d\n",
	    since_ms, gov.hottest_temp,
	    gov.hottest >= 0 ? hakios_thermal_zones[gov.hottest].name : "-",
	    peak, battery);
	if (thermal_caps_on && power_trace == 1) {
		tell("thermal-exit: since_ms=%llu epss_requested_rows=%d,%d,%d\n", since_ms,
		    hakios_cpufreq_requested_row(0), hakios_cpufreq_requested_row(1),
		    hakios_cpufreq_requested_row(2));
	}
}

static void
thermal_thread(__unused void *arg, __unused wait_result_t wr)
{
	uint64_t ticks = 0, last_exit_sample_ms = 0;
	int exit_peak = THERMAL_INVALID;
	bool was_blind = false;

	for (;;) {
		int battery = hakios_battery_temperature();
		unsigned flags;
		char a[16];

		battery = battery <= -273 ? -2730 : battery * 10;
		const bool staged = thermal_rise_stop == 2 && battery != -2730;
		int hottest_zone = -1, hottest_temp = THERMAL_INVALID;
		for (int z = 0; z < THERMAL_ZONES; z++) {
			readings[z] = read_sensor(hakios_thermal_zones[z].block, hakios_thermal_zones[z].sensor);
			if (staged && readings[z] > hottest_temp) {
				hottest_zone = z;
				hottest_temp = readings[z];
			}
		}
		int rising_zone = -1;
		enum thermal_managed_exit reason = THERMAL_MANAGED_CONTINUE;
		if (thermal_rise_stop != 0 && !thermal_stopping) {
			uint64_t now_ms = thermal_now_ns() / NSEC_PER_MSEC;

			rising_zone = thermal_rise_step(&rise_guard, readings, now_ms);
			if (staged) {
				reason = thermal_rise_response_step(&rise_response, now_ms, rising_zone, hottest_zone, hottest_temp);
				if (gov.rise_stage != rise_response.stage) {
					tell("thermal-rise: cooling stage=%d zone=%s hottest_deci_C=%d\n",
					    rise_response.stage, rise_response.zone >= 0 ?
					    hakios_thermal_zones[rise_response.zone].name : "-", hottest_temp);
				}
				gov.rise_stage = rise_response.stage;
				gov.rise_zone = rise_response.zone;
			} else if (gov.rise_stage != 0) {
				rise_response = (struct thermal_rise_response){ 0 };
				gov.rise_stage = 0;
			}
		}
		flags = thermal_gov_step(&gov, readings, battery);
		if (flags & THERMAL_EMERGENCY) {
			panic("thermal: %s at %s C for %d ms with every core at its lowest speed: the run ends here to protect the phone",
			    hakios_thermal_zones[gov.hottest].name, tenths_text(gov.hottest_temp, a, sizeof(a)),
			    THERMAL_EMERGENCY_TICKS * THERMAL_TICK_MS);
		}
		if (thermal_stopping) {
			uint64_t since_ms = thermal_exit_ms();
			if (gov.hottest_temp != THERMAL_INVALID) {
				exit_peak = MAX(exit_peak, gov.hottest_temp);
			}
			if (since_ms - last_exit_sample_ms >= 1000) {
				thermal_exit_sample(since_ms, exit_peak, battery);
				last_exit_sample_ms = since_ms;
			}
			delay_for_interval(THERMAL_TICK_MS, NSEC_PER_MSEC);
			continue;
		}
		if (power_trace == 1 && ticks % (1000 / THERMAL_TICK_MS) == 0) {
			trace_power(ticks, battery);
			trace_idle_counters(ticks * THERMAL_TICK_MS);
			trace_ipi_sends(ticks * THERMAL_TICK_MS);
			trace_sched_ipi(ticks * THERMAL_TICK_MS);
			trace_sched_tasks(ticks * THERMAL_TICK_MS);
			trace_sched_kernel_threads(ticks * THERMAL_TICK_MS);
			trace_mpsc_work(ticks * THERMAL_TICK_MS);
			trace_timer_calls(ticks * THERMAL_TICK_MS);
			trace_wait_timers(ticks * THERMAL_TICK_MS);
			trace_cputop(ticks * THERMAL_TICK_MS);
			trace_spi(ticks * THERMAL_TICK_MS);
			trace_psci(ticks * THERMAL_TICK_MS);
		}

		if ((flags & THERMAL_CAPS_CHANGED) && thermal_caps_on) {
			for (int d = 0; d < THERMAL_DOMAINS; d++) {
				hakios_cpufreq_cap(d, gov.cap[d]);
			}
		}
		if (flags & (THERMAL_CAPS_CHANGED | THERMAL_LEVEL_CHANGED)) {
			tell("thermal: %s, hottest %s at %s C; cores at rows %d/%d %d/%d %d/%d\n", thermal_level_name(gov.level),
			    gov.hottest >= 0 ? hakios_thermal_zones[gov.hottest].name : "-", tenths_text(gov.hottest_temp, a, sizeof(a)),
			    gov.cap[0], gov.top[0], gov.cap[1], gov.top[1], gov.cap[2], gov.top[2]);
		}
		if ((flags & THERMAL_BLIND) && !was_blind) {
			tell("thermal: no CPU sensor has answered for %d ms: the cores are held at half speed\n",
			    THERMAL_BLIND_TICKS * THERMAL_TICK_MS);
		}
		was_blind = (flags & THERMAL_BLIND) != 0;
		write_text(battery);
		const bool battery_hot = thermal_battery_stop_celsius != 0 &&
		    battery >= (int)thermal_battery_stop_celsius * 10;
		if (thermal_stop_celsius != 0 && gov.hottest_temp != THERMAL_INVALID &&
		    gov.hottest_temp >= (int)thermal_stop_celsius * 10) {
			thermal_stop_strikes++;
		} else {
			thermal_stop_strikes = 0;
		}
		const bool rise_exit = staged ? reason == THERMAL_MANAGED_RISE_EXIT : rising_zone >= 0;
		const bool chip_exit = staged ? reason != THERMAL_MANAGED_CONTINUE :
		    thermal_stop_strikes >= THERMAL_STOP_TICKS;
		if (battery_hot || rise_exit || chip_exit) {
			thermal_stopping = true;
			thermal_exit_started_ns = thermal_now_ns();
			if (thermal_caps_on) {
				for (int d = 0; d < THERMAL_DOMAINS; d++) {
					hakios_cpufreq_cap(d, 0);
				}
			}
			if (battery_hot) {
				tell("\n--- thermal: battery reads %s C, at or above thermal_battery_stop=%u: back to the loader ---\n",
				    tenths_text(battery, a, sizeof(a)), thermal_battery_stop_celsius);
			} else if (rise_exit) {
				tell("\n--- thermal: %s reads %s C during sustained rise: back to the loader ---\n",
				    hakios_thermal_zones[rising_zone].name, tenths_text(readings[rising_zone], a, sizeof(a)));
				const struct thermal_rise_observation *trip = &rise_guard.trip;
				tell("thermal-rise: zone=%s samples_deci_C=%d,%d,%d windows_ms=%u,%u\n",
				    hakios_thermal_zones[rising_zone].name, trip->earlier, trip->previous,
				    readings[rising_zone], trip->earlier_window_ms, trip->latest_window_ms);
			} else if (staged) {
				tell("\n--- thermal: %s reads %s C, %s: back to the loader ---\n",
				    hakios_thermal_zones[gov.hottest].name, tenths_text(gov.hottest_temp, a, sizeof(a)),
				    reason == THERMAL_MANAGED_HARD_EXIT ? "staged hard ceiling" : "stayed hot under staged cooling");
			} else {
				tell("\n--- thermal: %s reads %s C, at or above thermal_stop=%u for %d ms: back to the loader ---\n",
				    hakios_thermal_zones[gov.hottest].name, tenths_text(gov.hottest_temp, a, sizeof(a)),
				    thermal_stop_celsius, THERMAL_STOP_TICKS * THERMAL_TICK_MS);
			}
			exit_peak = gov.hottest_temp;
			thermal_exit_sample(0, exit_peak, battery);
			thread_t shutdown_thread;
			if (!loader_return_claim_orderly()) {
				thermal_exit_stage("existing-orderly-return");
			} else if (kernel_thread_start(thermal_exit_shutdown, NULL, &shutdown_thread) == KERN_SUCCESS) {
				thread_deallocate(shutdown_thread);
			} else {
				tell("thermal-exit: no shutdown thread; returning synchronously\n");
				thermal_exit_shutdown(NULL, 0);
			}
		}
		if (++ticks % (60000 / THERMAL_TICK_MS) == 0) {
			tell("thermal: a minute: %s, hottest %s at %s C, slowed %u times so far\n", thermal_level_name(gov.level),
			    gov.hottest >= 0 ? hakios_thermal_zones[gov.hottest].name : "-", tenths_text(gov.hottest_temp, a, sizeof(a)),
			    gov.throttles);
		}
		delay_for_interval(THERMAL_TICK_MS, NSEC_PER_MSEC);
	}
}

void
hakios_thermal_init(void)
{
	uint32_t mode = 1;
	int top[THERMAL_DOMAINS], raised = 0;
	bool umi = umi_board();
	thread_t thread;
	char a[16];

	if (umi) {
		/* UMI's stock DTS sets cpu-1-0..7 cpufreq trips at 75,000 mC (sensors 7..14). */
		for (int z = 0; z < THERMAL_ZONES; z++) {
			if (hakios_thermal_zones[z].block == 0 && hakios_thermal_zones[z].sensor >= 7 &&
			    hakios_thermal_zones[z].sensor <= 14) {
				hakios_thermal_zones[z].passive = 750;
			}
		}
	}
	PE_parse_boot_argn("thermal", &mode, sizeof(mode));
	PE_parse_boot_argn("power_trace", &power_trace, sizeof(power_trace));
	PE_parse_boot_argn("thermal_rise_stop", &thermal_rise_stop, sizeof(thermal_rise_stop));
	if (thermal_rise_stop > 2) {
		thermal_rise_stop = 1;
	}
	uint32_t battery_stop = 0;
	if (PE_parse_boot_argn("thermal_battery_stop", &battery_stop, sizeof(battery_stop)) && battery_stop <= 45) {
		thermal_battery_stop_celsius = battery_stop;
	}
	uint32_t stop = thermal_stop_celsius;
	if (PE_parse_boot_argn("thermal_stop", &stop, sizeof(stop)) && stop <= 160) {
		thermal_stop_celsius = stop;
	}
	for (int d = 0; d < THERMAL_DOMAINS; d++) {
		top[d] = hakios_cpufreq_top(d);
		raised |= top[d] >= 0;
	}
	/* on the phone only: QEMU has no TSENS, and without cpufreq=1 the firmware's speeds are modest */
	if (mode == 0 || (mode == 1 && !raised)) {
		return;
	}
	thermal_caps_on = raised && mode != 2;
	if (thermal_rise_stop == 2 && (!thermal_caps_on || thermal_stop_celsius != THERMAL_MANAGED_STOP_C ||
	    thermal_battery_stop_celsius == 0 || thermal_battery_stop_celsius > 40)) {
		tell("thermal: staged policy needs active cooling and the standard chip and battery limits; using strict rise protection\n");
		thermal_rise_stop = 1;
	}
	tsens[0] = ml_io_map(TSENS0_TM, TSENS_TM_SIZE);
	tsens[1] = ml_io_map(TSENS1_TM, TSENS_TM_SIZE);
	thermal_gov_init(&gov, top);
	for (int z = 0; z < THERMAL_ZONES; z++) {
		readings[z] = read_sensor(hakios_thermal_zones[z].block, hakios_thermal_zones[z].sensor);
	}
	/* one reading of the prime core's sensor to the log: whether TSENS answers at all is the first thing to know */
	tell("thermal: %d sensors; the prime core reads %s C; caps %s; stop at %u C; every %d ms\n", THERMAL_ZONES,
	    tenths_text(readings[13], a, sizeof(a)), thermal_caps_on ? "on" : "off (thermal=2: watching only)",
	    thermal_stop_celsius, THERMAL_TICK_MS);
	if (thermal_battery_stop_celsius != 0 || thermal_rise_stop != 0) {
		tell("thermal: supplemental guards: battery stop=%u C, sustained rise=%s\n",
		    thermal_battery_stop_celsius, thermal_rise_stop == 2 ? "staged" : thermal_rise_stop != 0 ? "on" : "off");
	}
	if (thermal_rise_stop == 2) {
		tell("thermal: staged chip limit: %u C after %u ms, hard limit %u C\n",
		    THERMAL_MANAGED_STOP_C, THERMAL_MANAGED_HOT_MS, THERMAL_MANAGED_HARD / 10);
	}
	{
		extern bool psci_smp_get_features(uint64_t *ver, uint64_t *susp_feat, uint32_t *idle_mode);
		extern bool psci_smp_init_broadcast_timer(vm_offset_t phys_base, uint32_t intid);
		uint64_t psci_v = 0, psci_f = 0;
		uint32_t psci_m = 0;
		bool have_psci = psci_smp_get_features(&psci_v, &psci_f, &psci_m);
		if (have_psci && psci_m >= 3) {
			bool qtmr_ok = psci_smp_init_broadcast_timer(0x17c21000UL, 38u);
			tell("psci: broadcast QTimer %s (0x17c21000 intid=38)\n", qtmr_ok ? "ready" : "FAILED");
		}
		if (power_trace == 1) {
			if (have_psci) {
				tell("psci: version=%#llx cpu_suspend_features=%#llx psci_idle=%u\n",
				    psci_v, psci_f, psci_m);
			}
			ml_hakios_idle_trace_start();
			ml_hakios_timer_trace_start();
		}
	}
	if (kernel_thread_start(thermal_thread, NULL, &thread) != KERN_SUCCESS) {
		tell("thermal: no thread: the cores are NOT watched\n");
		return;
	}
	thread_deallocate(thread);
	thermal_running = 1;
}
