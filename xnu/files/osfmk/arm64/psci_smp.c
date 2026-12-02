/*
 * More than one processor on generic (non-Apple) ARMv8 boards.
 *
 * On Apple hardware the other cores are powered up by closed drivers. Here
 * the firmware does it, through the standard power interface of ARM systems
 * (PSCI): CPU_ON starts a core at an address of the caller's choice, CPU_OFF
 * stops the calling core for good. The address we give is the kernel's own
 * reset vector (LowResetVectorBase in start.s), so that a new core takes the
 * path Apple's cores take: it finds its cpu data by its MPIDR, turns the MMU
 * on and comes out in arm_init_cpu(). The calls are made with SMC or, under
 * a hypervisor that implements them itself, with HVC; the boot loader says
 * which (/chosen/psci-method).
 *
 * The platform expert (iokit/Kernel/GenericARMPE.cpp) registers the cores of
 * the device tree and starts them here, one after the other. Signals between
 * processors are interrupts of the GIC (gic_v3_irq.c).
 *
 * A new core begins with its MMU and caches off, and what it reads then it
 * reads from memory. On real hardware that is not the same as what the
 * running processors see: under Qualcomm's hypervisor (the phone this was
 * written for) a line that is dirty in another core's cache is simply not
 * there yet. QEMU has no cache and shows none of this. So before CPU_ON
 * everything that core will read before its MMU is on is written back to
 * memory (psci_smp_start_cpu()), and what it writes in that state is read
 * only after throwing away the reader's cached copy.
 *
 * The other half is the way out. The kernel ends by returning to the boot
 * loader (loader_return.c), and the loader gets back only what it started:
 * one core, the boot processor's. psci_smp_stop_others() makes every other
 * core switch itself off first, wherever it is.
 */
#include <mach/mach_types.h>
#include <kern/clock.h>
#include <kern/cpu_number.h>
#include <kern/debug.h>
#include <kern/kalloc.h>
#include <kern/misc_protos.h>
#include <kern/processor.h>
#include <kern/sched_prim.h>
#include <libkern/kernel_mach_header.h>
#include <machine/atomic.h>
#include <arm/caches_internal.h>
#include <arm/cpu_data_internal.h>
#include <arm/cpu_internal.h>
#include <arm/machine_routines.h>
#include <arm64/proc_reg.h>
#include <arm64/psci_smp.h>
#include <pexpert/pexpert.h>
#include <pexpert/device_tree.h>
#include <pexpert/arm64/board_config.h>
#include <vm/pmap.h>

#if defined(GENERIC_PSCI_SMP)

#define PSCI_VERSION            0x84000000u
#define PSCI_CPU_SUSPEND        0xC4000001u
#define PSCI_CPU_OFF            0x84000002u
#define PSCI_CPU_ON             0xC4000003u
#define PSCI_AFFINITY_INFO      0xC4000004u
#define PSCI_FEATURES           0x8400000Au
#define PSCI_STAT_RESIDENCY     0xC4000010u
#define PSCI_STAT_COUNT         0xC4000011u
#define PSCI_AFFINITY_OFF       1
#define PSCI_IDLE_WFI_MODE      0x00000001u     /* SM8250 qcom,psci-cpu-mode=1 (standby/retention) */
#define PSCI_IDLE_RAIL_PC_MODE  0x40000004u     /* SM8250 qcom,psci-cpu-mode=4 (rail-pc power collapse) */
#define PSCI_IDLE_CLUSTER_LLCC_MODE 0x4000c244u /* SM8250 qcom,psci-mode=0xc24 (llcc-off + cpu rail-pc) */

#define PSCI_SMP_START_SECONDS  5       /* how long a started core is waited for */
#define PSCI_SMP_STOP_SECONDS   3       /* ... and the cores that were told to stop */

extern void loader_return(void);
extern uintptr_t resume_idle_cpu;
extern boolean_t arm_timer_migrate_to_master(void);
extern vm_offset_t ml_io_map(vm_offset_t phys_addr, vm_size_t size);
extern kern_return_t gic_v3_spi_attach(uint32_t intid, bool edge, void (*handler)(void *context, uint32_t intid), void *context);
extern void gic_v3_spi_detach(uint32_t intid);
extern int setPop(uint64_t time);
extern void loader_log_putc(char c);

#define QTIMER_CNTV_TVAL  0x38u
#define QTIMER_CNTV_CTL   0x3cu
#define QTIMER_CTL_ENABLE 0x1u
#define QTIMER_CTL_IMASK  0x2u
extern unsigned long gVirtBase, gPhysBase;

/* The firmware is called with HVC, not SMC. (start.s reads this too, at its physical address.) */
uint32_t psci_smp_hvc;

/*
 * Left by a core that took an exception between its first instruction and the kernel's vectors
 * (Lsecondary_early_exception in start.s). That core writes it with its cache off; it has a
 * cache line to itself so that looking at memory does not disturb anything else.
 */
struct psci_smp_start_fault {
	uint64_t valid, mpidr, esr, elr, far, lr, sp, unused;
} psci_smp_start_fault __attribute__((aligned(64)));
_Static_assert(sizeof(struct psci_smp_start_fault) == 64, "one cache line");

static uint32_t psci_smp_cpu_stage[MAX_CPUS];   /* PSCI_SMP_CPU_*, by cpu number */
static uint32_t psci_smp_started;               /* a bit per core that CPU_ON was granted for */

static int      psci_smp_stop_owner = -1;       /* the processor that began the return to the boot loader */
static bool     psci_smp_boot_wanted;           /* it was not the boot processor: that one is to finish */
static bool     psci_smp_boot_busy;             /* ... and has begun to */
static bool     psci_smp_stopping;              /* every other core switches itself off */
static uint32_t psci_idle_mode;                 /* boot-arg psci_idle: 0=wfi, 1=standby, 2=rail-pc */
static int64_t  psci_version_val;
static int64_t  psci_suspend_features;
static bool     psci_features_probed;
static uint64_t psci_stat_wfi;
static uint64_t psci_stat_pc_enter;
static uint64_t psci_stat_pc_resume;
static uint64_t psci_stat_pc_migrated;
static uint64_t psci_stat_pc_skip_tmr;
static uint64_t psci_stat_pc_fail;
static uint64_t psci_rail_pc_min_ticks;
static vm_offset_t psci_qtimer_base;
static uint32_t    psci_qtimer_intid;
static bool        psci_qtimer_ready;
static uint64_t    psci_stat_cpu0_pc_enter;
static uint64_t    psci_stat_qtimer_irq;
static uint64_t    psci_stat_llcc_enter;
static uint64_t    psci_stat_cpu0_llcc_enter;
static uint64_t    psci_llcc_min_ticks;
static uint64_t    psci_enter_ts[MAX_CPUS];
static uint64_t    psci_stat_all_pc_ticks;
static uint64_t    psci_stat_cpu0_pc_ticks;

static inline void
psci_record_enter(int cpu)
{
	if ((unsigned)cpu < MAX_CPUS) {
		os_atomic_store(&psci_enter_ts[cpu], mach_absolute_time(), relaxed);
	}
}

static inline void
psci_record_exit(int cpu, bool count)
{
	if ((unsigned)cpu < MAX_CPUS) {
		uint64_t ts = os_atomic_xchg(&psci_enter_ts[cpu], 0, relaxed);
		if (count && ts != 0) {
			uint64_t now = mach_absolute_time();
			if (now > ts) {
				uint64_t dt = now - ts;
				os_atomic_add(&psci_stat_all_pc_ticks, dt, relaxed);
				if (cpu == master_cpu) {
					os_atomic_add(&psci_stat_cpu0_pc_ticks, dt, relaxed);
				}
			}
		}
	}
}

static inline void
psci_qtimer_disarm(void)
{
	if (psci_qtimer_base != 0) {
		*(volatile uint32_t *)(psci_qtimer_base + QTIMER_CNTV_CTL) = QTIMER_CTL_IMASK;
		__builtin_arm_dsb(DSB_SY);
	}
}

static void
psci_qtimer_irq(void *ctx __unused, uint32_t intid __unused)
{
	psci_qtimer_disarm();
	os_atomic_inc(&psci_stat_qtimer_irq, relaxed);
}

static int64_t
psci_call(uint64_t function, uint64_t arg1, uint64_t arg2, uint64_t arg3)
{
	register uint64_t x0 __asm__("x0") = function;
	register uint64_t x1 __asm__("x1") = arg1;
	register uint64_t x2 __asm__("x2") = arg2;
	register uint64_t x3 __asm__("x3") = arg3;

	if (psci_smp_hvc) {
		__asm__ volatile ("hvc #0" : "+r" (x0), "+r" (x1), "+r" (x2), "+r" (x3) : :
                    "x4", "x5", "x6", "x7", "x8", "x9", "x10", "x11", "x12", "x13", "x14", "x15", "x16", "x17");
	} else {
		__asm__ volatile ("smc #0" : "+r" (x0), "+r" (x1), "+r" (x2), "+r" (x3) : :
                    "x4", "x5", "x6", "x7", "x8", "x9", "x10", "x11", "x12", "x13", "x14", "x15", "x16", "x17");
	}
	return (int64_t)x0;
}

static const char *
psci_error(int64_t status)
{
	static const char *const names[] = {
		"success", "not supported", "invalid parameters", "denied", "already on", "on pending",
		"internal failure", "not present", "disabled", "invalid address",
	};

	return (status <= 0 && status > -(int64_t)(sizeof(names) / sizeof(names[0]))) ? names[-status] : "?";
}

void
psci_smp_init(void)
{
	DTEntry chosen;
	void const *prop;
	unsigned int size;

	if (SecureDTLookupEntry(NULL, "/chosen", &chosen) == kSuccess &&
	    SecureDTGetProperty(chosen, "psci-method", &prop, &size) == kSuccess &&
	    size >= 3 && strncmp((const char *)prop, "hvc", 3) == 0) {
		psci_smp_hvc = 1;
	}
	PE_parse_boot_argn("psci_idle", &psci_idle_mode, sizeof(psci_idle_mode));
	psci_version_val = psci_call(PSCI_VERSION, 0, 0, 0);
	psci_suspend_features = psci_call(PSCI_FEATURES, PSCI_CPU_SUSPEND, 0, 0);
	psci_features_probed = true;
}

void
psci_smp_log_features(void)
{
	if (!psci_features_probed) {
		return;
	}
	printf("psci: version=%#llx cpu_suspend_features=%#llx psci_idle=%u\n",
	    (unsigned long long)psci_version_val,
	    (unsigned long long)psci_suspend_features, psci_idle_mode);
}

bool
psci_smp_get_features(uint64_t *ver, uint64_t *susp_feat, uint32_t *idle_mode)
{
	if (!psci_features_probed) {
		return false;
	}
	if (ver != NULL) {
		*ver = (uint64_t)psci_version_val;
	}
	if (susp_feat != NULL) {
		*susp_feat = (uint64_t)psci_suspend_features;
	}
	if (idle_mode != NULL) {
		*idle_mode = psci_idle_mode;
	}
	return true;
}

bool
psci_smp_init_broadcast_timer(vm_offset_t phys_base, uint32_t intid)
{
	if (os_atomic_load(&psci_qtimer_ready, acquire)) {
		return true;
	}
	if (os_atomic_load(&psci_idle_mode, relaxed) < 3 ||
	    phys_base == 0 || intid < 32) {
		return false;
	}
	thread_bind(master_processor);
	thread_block(THREAD_CONTINUE_NULL);
	psci_qtimer_base = ml_io_map(phys_base, 0x1000);
	if (psci_qtimer_base == 0) {
		thread_bind(PROCESSOR_NULL);
		return false;
	}
	psci_qtimer_disarm();
	kern_return_t kr = gic_v3_spi_attach(intid, false, psci_qtimer_irq, NULL);
	thread_bind(PROCESSOR_NULL);
	if (kr == KERN_SUCCESS) {
		psci_qtimer_intid = intid;
		os_atomic_store(&psci_qtimer_ready, true, release);
		printf("psci: broadcast QTimer ready at %#lx intid=%u\n", (unsigned long)phys_base, intid);
		return true;
	}
	return false;
}

void
psci_smp_cpu_idle_resumed(void)
{
	psci_record_exit(cpu_number(), true);
	os_atomic_inc(&psci_stat_pc_resume, relaxed);
	if (cpu_number() == master_cpu && os_atomic_load(&psci_qtimer_ready, acquire)) {
		psci_qtimer_disarm();
		cpu_data_t *cdp = getCpuDatap();
		if (cdp != NULL && cdp->rtclock_timer.deadline != EndOfAllTime &&
		    !cdp->rtclock_timer.has_expired) {
			(void)setPop(cdp->rtclock_timer.deadline);
		}
	}
}

void
psci_smp_idle_stats(uint64_t *wfi, uint64_t *pc_enter, uint64_t *pc_resume, uint64_t *pc_migrated, uint64_t *pc_skip_tmr, uint64_t *pc_fail)
{
	if (wfi != NULL) *wfi = os_atomic_load(&psci_stat_wfi, relaxed);
	if (pc_enter != NULL) *pc_enter = os_atomic_load(&psci_stat_pc_enter, relaxed);
	if (pc_resume != NULL) *pc_resume = os_atomic_load(&psci_stat_pc_resume, relaxed);
	if (pc_migrated != NULL) *pc_migrated = os_atomic_load(&psci_stat_pc_migrated, relaxed);
	if (pc_skip_tmr != NULL) *pc_skip_tmr = os_atomic_load(&psci_stat_pc_skip_tmr, relaxed);
	if (pc_fail != NULL) *pc_fail = os_atomic_load(&psci_stat_pc_fail, relaxed);
}

void
psci_smp_cpu0_idle_stats(uint64_t *cpu0_pc, uint64_t *qtimer_irq)
{
	if (cpu0_pc != NULL) *cpu0_pc = os_atomic_load(&psci_stat_cpu0_pc_enter, relaxed);
	if (qtimer_irq != NULL) *qtimer_irq = os_atomic_load(&psci_stat_qtimer_irq, relaxed);
}

uint64_t
psci_smp_llcc_enter_count(void)
{
	return os_atomic_load(&psci_stat_llcc_enter, relaxed);
}

uint64_t
psci_smp_cpu0_llcc_count(void)
{
	return os_atomic_load(&psci_stat_cpu0_llcc_enter, relaxed);
}

void
psci_smp_hw_stats(uint64_t *pc_us, uint64_t *pc_cnt, uint64_t *llcc_us, uint64_t *llcc_cnt)
{
	int64_t r;
	if (pc_us != NULL) {
		r = psci_call(PSCI_STAT_RESIDENCY, PSCI_IDLE_RAIL_PC_MODE, 0, 0);
		*pc_us = r > 0 ? (uint64_t)r : 0;
	}
	if (pc_cnt != NULL) {
		r = psci_call(PSCI_STAT_COUNT, PSCI_IDLE_RAIL_PC_MODE, 0, 0);
		*pc_cnt = r > 0 ? (uint64_t)r : 0;
	}
	if (llcc_us != NULL) {
		r = psci_call(PSCI_STAT_RESIDENCY, PSCI_IDLE_CLUSTER_LLCC_MODE, 0, 0);
		*llcc_us = r > 0 ? (uint64_t)r : 0;
	}
	if (llcc_cnt != NULL) {
		r = psci_call(PSCI_STAT_COUNT, PSCI_IDLE_CLUSTER_LLCC_MODE, 0, 0);
		*llcc_cnt = r > 0 ? (uint64_t)r : 0;
	}
}

void
psci_smp_residency_us(uint64_t *all_pc_us, uint64_t *cpu0_pc_us)
{
	uint64_t ns;
	if (all_pc_us != NULL) {
		absolutetime_to_nanoseconds(os_atomic_load(&psci_stat_all_pc_ticks, relaxed), &ns);
		*all_pc_us = ns / 1000ULL;
	}
	if (cpu0_pc_us != NULL) {
		absolutetime_to_nanoseconds(os_atomic_load(&psci_stat_cpu0_pc_ticks, relaxed), &ns);
		*cpu0_pc_us = ns / 1000ULL;
	}
}

static inline uint64_t
psci_rail_pc_threshold_ticks(void)
{
	uint64_t min_ticks = os_atomic_load(&psci_rail_pc_min_ticks, relaxed);

	if (__improbable(min_ticks == 0)) {
		nanoseconds_to_absolutetime(1 * NSEC_PER_MSEC, &min_ticks);
		os_atomic_store(&psci_rail_pc_min_ticks, min_ticks, relaxed);
	}
	return min_ticks;
}

static inline uint64_t
psci_llcc_threshold_ticks(void)
{
	uint64_t min_ticks = os_atomic_load(&psci_llcc_min_ticks, relaxed);

	if (__improbable(min_ticks == 0)) {
		nanoseconds_to_absolutetime(4 * NSEC_PER_MSEC, &min_ticks);
		os_atomic_store(&psci_llcc_min_ticks, min_ticks, relaxed);
	}
	return min_ticks;
}

bool
psci_smp_cpu_standby(void)
{
	uint32_t mode = os_atomic_load(&psci_idle_mode, relaxed);
	int64_t status;

	if (mode == 0) {
		return false;
	}
	if (mode >= 2) {
		int cpu = cpu_number();
		cpu_data_t *cdp = getCpuDatap();
		bool idle_tmr_ok = cdp != NULL &&
		    (cdp->idle_timer_deadline == 0 || cdp->idle_timer_deadline == EndOfAllTime);

		if (cpu != master_cpu) {
			bool no_local_timer = idle_tmr_ok &&
			    (cdp->rtclock_timer.has_expired || cdp->rtclock_timer.deadline == EndOfAllTime);

			if (idle_tmr_ok && !no_local_timer) {
				uint64_t min_ticks = psci_rail_pc_threshold_ticks();
				uint64_t now = mach_absolute_time();
				if (cdp->rtclock_timer.deadline > now &&
				    (cdp->rtclock_timer.deadline - now) >= min_ticks &&
				    arm_timer_migrate_to_master()) {
					no_local_timer = true;
					os_atomic_inc(&psci_stat_pc_migrated, relaxed);
				}
			}

			if (no_local_timer) {
				uint64_t resume_pa = ml_static_vtop((vm_offset_t)&resume_idle_cpu);
				uint32_t suspend_state = (mode >= 4) ? PSCI_IDLE_CLUSTER_LLCC_MODE : PSCI_IDLE_RAIL_PC_MODE;
				if (cdp->cpu_reset_handler != resume_pa) {
					cdp->cpu_reset_handler = resume_pa;
					CleanPoC_DcacheRegion((vm_offset_t)cdp, sizeof(*cdp));
					__builtin_arm_dsb(DSB_SY);
				}
				os_atomic_inc(&psci_stat_pc_enter, relaxed);
				if (suspend_state == PSCI_IDLE_CLUSTER_LLCC_MODE) {
					os_atomic_inc(&psci_stat_llcc_enter, relaxed);
				}
				psci_record_enter(cpu);
				status = psci_call(PSCI_CPU_SUSPEND, suspend_state,
				    ml_static_vtop((vm_offset_t)&LowResetVectorBase), 0);
				psci_record_exit(cpu, status == 0);
				if (status == 0) {
					return true;
				}
				os_atomic_inc(&psci_stat_pc_fail, relaxed);
				if (suspend_state == PSCI_IDLE_CLUSTER_LLCC_MODE) {
					if (os_atomic_cmpxchg(&psci_idle_mode, 4u, 3u, acq_rel)) {
						printf("psci: CPU_SUSPEND llcc-off failed (%lld: %s); falling back to psci_idle=3\n",
						    status, psci_error(status));
					}
					psci_record_enter(cpu);
					status = psci_call(PSCI_CPU_SUSPEND, PSCI_IDLE_RAIL_PC_MODE,
					    ml_static_vtop((vm_offset_t)&LowResetVectorBase), 0);
					psci_record_exit(cpu, status == 0);
					if (status == 0) {
						return true;
					}
					os_atomic_inc(&psci_stat_pc_fail, relaxed);
				}
				if (os_atomic_cmpxchg(&psci_idle_mode, mode, 1u, acq_rel)) {
					printf("psci: CPU_SUSPEND rail-pc failed (%lld: %s); falling back to standby\n",
					    status, psci_error(status));
				}
			} else {
				os_atomic_inc(&psci_stat_pc_skip_tmr, relaxed);
			}
		} else if (mode >= 3 && os_atomic_load(&psci_qtimer_ready, acquire) &&
		    idle_tmr_ok && !cdp->rtclock_timer.has_expired) {
			uint64_t min_ticks = psci_rail_pc_threshold_ticks();
			uint64_t llcc_ticks = psci_llcc_threshold_ticks();
			uint64_t deadline = cdp->rtclock_timer.deadline;
			uint64_t now = mach_absolute_time();
			uint32_t tval = 0;
			uint32_t suspend_state = PSCI_IDLE_RAIL_PC_MODE;

			if (deadline == EndOfAllTime) {
				tval = 0x7fffffffu;
				if (mode >= 4) {
					suspend_state = PSCI_IDLE_CLUSTER_LLCC_MODE;
				}
			} else if (deadline > now && (deadline - now) >= min_ticks) {
				uint64_t delta = deadline - now;
				tval = delta > 0x7fffffffULL ? 0x7fffffffu : (uint32_t)delta;
				if (mode >= 4 && delta >= llcc_ticks) {
					suspend_state = PSCI_IDLE_CLUSTER_LLCC_MODE;
				}
			}
			if (tval != 0) {
				uint64_t resume_pa = ml_static_vtop((vm_offset_t)&resume_idle_cpu);
				if (cdp->cpu_reset_handler != resume_pa) {
					cdp->cpu_reset_handler = resume_pa;
					CleanPoC_DcacheRegion((vm_offset_t)cdp, sizeof(*cdp));
					__builtin_arm_dsb(DSB_SY);
				}
				*(volatile uint32_t *)(psci_qtimer_base + QTIMER_CNTV_TVAL) = tval;
				*(volatile uint32_t *)(psci_qtimer_base + QTIMER_CNTV_CTL) = QTIMER_CTL_ENABLE;
				__builtin_arm_dsb(DSB_SY);
				os_atomic_inc(&psci_stat_pc_enter, relaxed);
				os_atomic_inc(&psci_stat_cpu0_pc_enter, relaxed);
				if (suspend_state == PSCI_IDLE_CLUSTER_LLCC_MODE) {
					os_atomic_inc(&psci_stat_llcc_enter, relaxed);
					os_atomic_inc(&psci_stat_cpu0_llcc_enter, relaxed);
				}
				psci_record_enter(cpu);
				status = psci_call(PSCI_CPU_SUSPEND, suspend_state,
				    ml_static_vtop((vm_offset_t)&LowResetVectorBase), 0);
				psci_record_exit(cpu, status == 0);
				psci_qtimer_disarm();
				if (status == 0) {
					return true;
				}
				os_atomic_inc(&psci_stat_pc_fail, relaxed);
				if (suspend_state == PSCI_IDLE_CLUSTER_LLCC_MODE) {
					if (os_atomic_cmpxchg(&psci_idle_mode, 4u, 3u, acq_rel)) {
						printf("psci: CPU0 llcc-off failed (%lld: %s); falling back to psci_idle=3\n",
						    status, psci_error(status));
					}
				} else if (os_atomic_cmpxchg(&psci_idle_mode, 3u, 2u, acq_rel)) {
					printf("psci: CPU0 rail-pc failed (%lld: %s); falling back to psci_idle=2\n",
					    status, psci_error(status));
				}
			} else {
				os_atomic_inc(&psci_stat_pc_skip_tmr, relaxed);
			}
		} else {
			os_atomic_inc(&psci_stat_pc_skip_tmr, relaxed);
		}
	}
	os_atomic_inc(&psci_stat_wfi, relaxed);
	status = psci_call(PSCI_CPU_SUSPEND, PSCI_IDLE_WFI_MODE, 0, 0);
	if (status != 0) {
		if (os_atomic_cmpxchg(&psci_idle_mode, 1u, 0u, acq_rel)) {
			printf("psci: CPU_SUSPEND standby failed (%lld: %s); falling back to wfi\n",
			    status, psci_error(status));
		}
		return false;
	}
	return true;
}

/* A processor other than the boot processor says how far it has come. */
void
psci_smp_cpu_reached(uint32_t stage)
{
	os_atomic_store(&psci_smp_cpu_stage[cpu_number()], stage, release);
}

/* ... all the way: from GenericARMCPU::initCPU(), where the scheduler takes it. */
void
psci_smp_cpu_running(void)
{
	psci_smp_cpu_reached(PSCI_SMP_CPU_RUNNING);
}

static void
psci_smp_clean_segment(const char *name)
{
	unsigned long size = 0;
	vm_offset_t start = (vm_offset_t)getsegdatafromheader(&_mh_execute_header, name, &size);

	if (start != 0 && size != 0) {
		CleanPoC_DcacheRegion(start, size);
	}
}

/*
 * Start a registered processor: the platform's half of cpu_start(). Waits until the core has
 * joined the scheduler, and says what became of it if it has not: on a phone the log is all
 * there is to go by.
 */
kern_return_t
psci_smp_start_cpu(int cpu)
{
	cpu_data_t *cdp = cpu_datap(cpu);
	uint32_t phys_id = cdp->cpu_phys_id, stage;
	uint64_t entry = ml_static_vtop((vm_offset_t)&LowResetVectorBase);
	uint64_t now, deadline;
	int64_t status;

	/*
	 * What that core reads with its MMU off: the code and the page tables of start.s, and what
	 * the reset vector finds its way by (ResetHandlerData, CpuDataEntries, the boot arguments,
	 * cpu_ttep, psci_smp_hvc ...), all of it in the kernel's own segments; and the cpu data of
	 * every processor, which the reset vector goes through looking for its own.
	 * Clean, not flush: the processors that are running keep using all of it.
	 */
	psci_smp_start_fault.valid = 0;
	psci_smp_clean_segment("__TEXT");
	psci_smp_clean_segment("__DATA_CONST");
	psci_smp_clean_segment("__TEXT_EXEC");
	psci_smp_clean_segment("__DATA");
	psci_smp_clean_segment("__BOOTDATA");
	for (int other = 0; other <= ml_get_max_cpu_number(); other++) {
		if (cpu_datap(other) != NULL) {
			CleanPoC_DcacheRegion((vm_offset_t)cpu_datap(other), sizeof(cpu_data_t));
		}
	}
	__builtin_arm_dsb(DSB_SY);

	os_atomic_store(&psci_smp_cpu_stage[cpu], PSCI_SMP_CPU_ASKED, release);
	status = psci_call(PSCI_CPU_ON, phys_id, entry, 0);
	if (status != 0) {
		os_atomic_store(&psci_smp_cpu_stage[cpu], 0, release);
		printf("psci: cpu %d (MPIDR 0x%x) was not started: the firmware answers %lld (%s)\n",
		    cpu, phys_id, status, psci_error(status));
		return KERN_FAILURE;
	}
	os_atomic_or(&psci_smp_started, 1u << cpu, relaxed);

	clock_interval_to_deadline(PSCI_SMP_START_SECONDS, NSEC_PER_SEC, &deadline);
	do {
		stage = os_atomic_load(&psci_smp_cpu_stage[cpu], acquire);
		if (stage >= PSCI_SMP_CPU_RUNNING) {
			return KERN_SUCCESS;
		}
		/* memory, not this processor's copy of it */
		FlushPoC_DcacheRegion((vm_offset_t)&psci_smp_start_fault, sizeof(psci_smp_start_fault));
		if (psci_smp_start_fault.valid != 0) {
			break;
		}
		delay_for_interval(1, NSEC_PER_MSEC);
		now = mach_absolute_time();
	} while (now < deadline);

	if (psci_smp_start_fault.valid != 0) {
		struct psci_smp_start_fault *f = &psci_smp_start_fault;
		uint64_t to_virtual = gVirtBase - gPhysBase;

		printf("psci: cpu %d (MPIDR 0x%llx) took an exception on its way in and has switched itself off: "
		    "ESR 0x%llx ELR 0x%llx FAR 0x%llx LR 0x%llx SP 0x%llx (ELR and LR as kernel addresses: 0x%llx 0x%llx)\n",
		    cpu, f->mpidr, f->esr, f->elr, f->far, f->lr, f->sp, f->elr + to_virtual, f->lr + to_virtual);
		os_atomic_andnot(&psci_smp_started, 1u << cpu, relaxed);        /* nothing of it is left to stop */
	} else {
		printf("psci: cpu %d (MPIDR 0x%x) was started %d seconds ago and has not joined: %s\n",
		    cpu, phys_id, PSCI_SMP_START_SECONDS,
		    stage >= PSCI_SMP_CPU_IN_KERNEL ? "it got as far as arm_init_cpu()" : "no sign of it since the firmware took the request");
	}
	return KERN_FAILURE;
}

/*
 * The calling processor switches itself off. Its interrupted work, if any, is abandoned where
 * it was: only for the end of the system.
 */
void
psci_smp_cpu_off(void)
{
	__builtin_arm_wsr("DAIFSet", DAIFSC_ALL);
	/* leave nothing behind that would interrupt a core that is no longer there */
	__builtin_arm_wsr64("CNTV_CTL_EL0", CNTV_CTL_EL0_IMASKED);
	gic_v3_irq_cpu_shutdown();
	os_atomic_store(&psci_smp_cpu_stage[cpu_number()], PSCI_SMP_CPU_OFF, release);
	__builtin_arm_dsb(DSB_SY);

	(void) psci_call(PSCI_CPU_OFF, 0, 0, 0);
	for (;;) {
		__builtin_arm_wfi();    /* the firmware refused: stay out of the way all the same */
	}
}

static void
psci_smp_note(const char *what, int cpu)
{
	static const char prefix[] = "\npsci: cpu ";

	for (const char *c = prefix; *c; c++) {
		loader_log_putc(*c);
	}
	loader_log_putc((char)('0' + cpu));
	for (const char *c = what; *c; c++) {
		loader_log_putc(*c);
	}
}

/* Tell every core but this one to switch itself off (psci_smp_stop_here() is where they hear it). */
static void
psci_smp_stop_rest(void)
{
	int me = cpu_number(), max_cpu = ml_get_max_cpu_number();

	os_atomic_store(&psci_smp_stopping, true, release);
	__builtin_arm_dsb(DSB_SY);
	for (int cpu = 0; cpu <= max_cpu; cpu++) {
		cpu_data_t *cdp = cpu_datap(cpu);

		if (cpu != me && cdp != NULL && (cpu == master_cpu || (psci_smp_started & (1u << cpu)))) {
			gic_v3_irq_signal_stop(cdp->cpu_phys_id);
		}
	}
	/* for those that wait with their interrupts off (wait_while_mp_kdp_trap(), after a panic) */
	__builtin_arm_sev();
}

/*
 * The system is going back to the boot loader (loader_return()). Returns on the boot processor
 * only, once the other cores are off -- or have been given up on. On any other processor it
 * does not return: that one hands the job to the boot processor, which the loader's side of
 * the return belongs to, and switches itself off like the rest.
 */
void
psci_smp_stop_others(void)
{
	int me, max_cpu;
	uint64_t now, deadline;

	if (os_atomic_xchg(&psci_qtimer_ready, false, acq_rel)) {
		psci_qtimer_disarm();
		gic_v3_spi_detach(psci_qtimer_intid);
	}
	if (psci_smp_started == 0) {
		return;                 /* there is only this one */
	}
	__builtin_arm_wsr("DAIFSet", DAIFSC_ALL);
	me = cpu_number();
	max_cpu = ml_get_max_cpu_number();
	if (!os_atomic_cmpxchg(&psci_smp_stop_owner, -1, me, acq_rel) && psci_smp_stop_owner != me && me != master_cpu) {
		psci_smp_cpu_off();     /* another processor is at it already */
	}

	if (me != master_cpu) {
		/*
		 * Nobody is stopped before the boot processor has answered: a core that is switched
		 * off while it holds a lock the boot processor is waiting for would take the return
		 * with it.
		 */
		psci_smp_note(" ends the system: the return to the boot loader is the boot processor's to make\n", me);
		os_atomic_store(&psci_smp_boot_wanted, true, release);
		__builtin_arm_dsb(DSB_SY);
		gic_v3_irq_signal_stop(cpu_datap(master_cpu)->cpu_phys_id);
		__builtin_arm_sev();
		now = mach_absolute_time();
		nanoseconds_to_absolutetime(PSCI_SMP_STOP_SECONDS * NSEC_PER_SEC, &deadline);
		deadline += now;
		while (!os_atomic_load(&psci_smp_stopping, acquire) && now < deadline) {
			now = mach_absolute_time();
		}
		if (!os_atomic_load(&psci_smp_stopping, acquire)) {
			/*
			 * It does not hear (stuck with its interrupts off). There is no return without
			 * it; a loader that watches from its own core will find the kernel silent and
			 * take the log as it is, and so this goes into the log.
			 */
			psci_smp_note(" cannot return to the boot loader and the boot processor does not answer: all cores stop here\n", me);
			psci_smp_stop_rest();
		}
		psci_smp_cpu_off();
	}

	psci_smp_stop_rest();
	now = mach_absolute_time();
	nanoseconds_to_absolutetime(PSCI_SMP_STOP_SECONDS * NSEC_PER_SEC, &deadline);
	deadline += now;
	for (int cpu = 0; cpu <= max_cpu; cpu++) {
		cpu_data_t *cdp = cpu_datap(cpu);

		if (cpu == me || cdp == NULL || !(psci_smp_started & (1u << cpu))) {
			continue;
		}
		while (now < deadline) {
			if (os_atomic_load(&psci_smp_cpu_stage[cpu], acquire) == PSCI_SMP_CPU_OFF) {
				/* it has said it is going; the firmware knows when it has gone (if it can tell at all) */
				int64_t state = psci_call(PSCI_AFFINITY_INFO, cdp->cpu_phys_id, 0, 0);

				if (state == PSCI_AFFINITY_OFF || state < 0) {
					break;
				}
			}
			now = mach_absolute_time();
		}
		if (os_atomic_load(&psci_smp_cpu_stage[cpu], acquire) != PSCI_SMP_CPU_OFF &&
		    psci_call(PSCI_AFFINITY_INFO, cdp->cpu_phys_id, 0, 0) != PSCI_AFFINITY_OFF) {
			psci_smp_note(" did not stop: it is left running\n", cpu);
		}
	}
}

/*
 * Where a processor learns that the system is ending: the interrupt psci_smp_stop_rest() sends,
 * and the loop in which the processors wait while another one panics (they have their
 * interrupts off there). Comes back if there is nothing of the kind going on.
 */
void
psci_smp_stop_here(void)
{
	if (psci_smp_started == 0) {
		return;
	}
	if (cpu_number() != master_cpu) {
		if (os_atomic_load(&psci_smp_stopping, acquire)) {
			psci_smp_cpu_off();
		}
		return;
	}
	if (os_atomic_load(&psci_smp_boot_wanted, acquire) && !psci_smp_boot_busy) {
		psci_smp_boot_busy = true;
		loader_return();        /* stops the rest (psci_smp_stop_others()); back only if no loader listens */
		for (;;) {
			__builtin_arm_wfi();
		}
	}
}

#endif /* defined(GENERIC_PSCI_SMP) */
