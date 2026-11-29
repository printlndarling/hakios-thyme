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

extern bool hakios_idle_trace_enabled;
void ml_hakios_idle_trace_start(void);
bool ml_hakios_idle_counters(int cpu, struct hakios_cpu_idle_counters *counters);
void ml_hakios_ipi_trace_send(int cpu, unsigned int signal, bool deferred);
void ml_hakios_ipi_trace_totals(uint32_t counts[HAKIOS_IPI_KINDS]);

#endif
