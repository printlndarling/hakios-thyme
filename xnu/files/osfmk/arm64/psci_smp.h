/*
 * More than one processor on generic (non-Apple) ARMv8 boards: see psci_smp.c.
 */
#ifndef _ARM64_PSCI_SMP_H_
#define _ARM64_PSCI_SMP_H_

#include <mach/mach_types.h>
#include <sys/cdefs.h>

__BEGIN_DECLS

/* How far a processor other than the boot processor has come (psci_smp_cpu_reached()). */
#define PSCI_SMP_CPU_ASKED      1       /* the firmware has agreed to start it */
#define PSCI_SMP_CPU_IN_KERNEL  2       /* it runs C code on the kernel's page tables (arm_init_cpu()) */
#define PSCI_SMP_CPU_RUNNING    3       /* it has joined the scheduler (psci_smp_cpu_running()) */
#define PSCI_SMP_CPU_OFF        4       /* it has switched itself off, or is about to */

extern void             psci_smp_init(void);
extern kern_return_t    psci_smp_start_cpu(int cpu);
extern void             psci_smp_cpu_reached(uint32_t stage);
extern void             psci_smp_cpu_running(void);
extern void             psci_smp_cpu_off(void) __dead2;

extern void             psci_smp_stop_others(void);
extern void             psci_smp_stop_here(void);
extern bool             psci_smp_cpu_standby(void);
extern void             psci_smp_log_features(void);
extern bool             psci_smp_get_features(uint64_t *ver, uint64_t *susp_feat, uint32_t *idle_mode);
extern void             psci_smp_cpu_idle_resumed(void);
extern void             psci_smp_idle_stats(uint64_t *wfi, uint64_t *pc_enter, uint64_t *pc_resume, uint64_t *pc_migrated, uint64_t *pc_skip_tmr, uint64_t *pc_fail);
extern bool             psci_smp_init_broadcast_timer(vm_offset_t phys_base, uint32_t intid);
extern void             psci_smp_cpu0_idle_stats(uint64_t *cpu0_pc, uint64_t *qtimer_irq);
extern uint64_t         psci_smp_llcc_enter_count(void);
extern uint64_t         psci_smp_cpu0_llcc_count(void);
extern void             psci_smp_hw_stats(uint64_t *pc_us, uint64_t *pc_cnt, uint64_t *llcc_us, uint64_t *llcc_cnt);
extern void             psci_smp_residency_us(uint64_t *all_pc_us, uint64_t *cpu0_pc_us);

/* osfmk/arm64/gic_v3_irq.c */
extern void             gic_v3_irq_signal(uint32_t phys_id);
extern void             gic_v3_irq_signal_stop(uint32_t phys_id);
extern void             gic_v3_irq_quiesce(void);
extern void             gic_v3_irq_cpu_shutdown(void);
extern void             gic_v3_irq_cpu_resume(void);

__END_DECLS

#endif /* _ARM64_PSCI_SMP_H_ */
