#ifndef _ARM_HAKIOS_IDLE_TRACE_H_
#define _ARM_HAKIOS_IDLE_TRACE_H_

#include <stdbool.h>
#include <stdint.h>

struct hakios_cpu_idle_counters {
	uint32_t wfi;
	uint32_t irq;
	uint32_t ipi;
	uint32_t timer;
};

enum hakios_ipi_kind {
	HAKIOS_IPI_WAKE,
	HAKIOS_IPI_DEFERRED_WAKE,
	HAKIOS_IPI_AST,
	HAKIOS_IPI_XCALL,
	HAKIOS_IPI_TIMER,
	HAKIOS_IPI_OTHER,
	HAKIOS_IPI_KINDS
};

enum hakios_ast_source {
	HAKIOS_AST_OTHER,
	HAKIOS_AST_DISPATCH,
	HAKIOS_AST_STOP_WAIT,
	HAKIOS_AST_PRIORITY,
	HAKIOS_AST_EAGER,
	HAKIOS_AST_SFI,
	HAKIOS_AST_THREAD_ACT,
	HAKIOS_AST_SOURCES
};

struct hakios_ipi_counters {
	uint32_t sent[HAKIOS_IPI_KINDS];
	uint32_t ast[HAKIOS_AST_SOURCES];
	uint32_t ast_pending;
};

struct hakios_sched_ipi_counters {
	uint32_t bound;
	uint32_t preempt;
	uint32_t smt_rebalance;
	uint32_t spill;
	uint32_t rebalance;
	uint32_t realtime;
	uint32_t equal_timeshare;
	uint32_t already_urgent;
	uint32_t equal_quantum_skips;
};

#define HAKIOS_SCHED_PID_LIMIT 256
#define HAKIOS_SCHED_TID_LIMIT 1024

/* The final bucket collects PIDs outside the early-boot range. */
struct hakios_sched_task_counters {
	uint32_t sender[HAKIOS_SCHED_PID_LIMIT + 1];
	uint32_t candidate[HAKIOS_SCHED_PID_LIMIT + 1];
};

#define HAKIOS_MPSC_TRACE_QUEUES 12

struct hakios_mpsc_counters {
	uint32_t invoke_offset;
	uint64_t items;
	uint64_t cpu_ticks;
	uint64_t wakeups;
};

struct mpsc_daemon_queue;
void ml_hakios_turnstile_batch_init(struct mpsc_daemon_queue *queue);
extern bool hakios_idle_trace_enabled;
uint64_t ml_hakios_mpsc_trace_totals(struct hakios_mpsc_counters queues[HAKIOS_MPSC_TRACE_QUEUES]);
void ml_hakios_sched_kernel_thread_entry(uint64_t tid, uintptr_t entry);
uint32_t ml_hakios_sched_kernel_entry_offset(unsigned int tid);
void ml_hakios_sched_kernel_trace_totals(uint32_t counts[HAKIOS_SCHED_TID_LIMIT + 1]);
void ml_hakios_sched_task_trace_totals(struct hakios_sched_task_counters *counts);
void ml_hakios_sched_ipi_trace_totals(struct hakios_sched_ipi_counters *counts);
void ml_hakios_idle_trace_start(void);
bool ml_hakios_idle_counters(int cpu, struct hakios_cpu_idle_counters *counters);
void ml_hakios_ipi_trace_send(int cpu, unsigned int signal, bool deferred,
    enum hakios_ast_source source, bool ast_pending);
void ml_hakios_ipi_trace_totals(struct hakios_ipi_counters *counts);

#define HAKIOS_TIMER_TRACE_SLOTS 32
void ml_hakios_timer_trace_start(void);
uint32_t ml_hakios_timer_trace_drain(uint32_t offsets[HAKIOS_TIMER_TRACE_SLOTS],
    uint32_t counts[HAKIOS_TIMER_TRACE_SLOTS], uint32_t *overflow);
void ml_hakios_wait_timer_trace_totals(uint32_t ktid_counts[HAKIOS_SCHED_TID_LIMIT + 1],
    uint32_t pid_counts[HAKIOS_SCHED_PID_LIMIT + 1]);
void ml_hakios_cputime_trace_totals(uint64_t ktid_ticks[HAKIOS_SCHED_TID_LIMIT + 1],
    uint64_t pid_ticks[HAKIOS_SCHED_PID_LIMIT + 1]);
void hakios_cputime_trace_record_thread(void *thread_ptr, uint64_t ticks);
#define HAKIOS_SPI_TRACE_SLOTS 8
uint32_t gic_v3_spi_trace_snapshot(uint32_t intids[HAKIOS_SPI_TRACE_SLOTS],
    uint64_t counts[HAKIOS_SPI_TRACE_SLOTS], uint64_t *unhandled, uint32_t *last_unhandled);

#endif
