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

void ml_hakios_idle_trace_start(void);
bool ml_hakios_idle_counters(int cpu, struct hakios_cpu_idle_counters *counters);

#endif
