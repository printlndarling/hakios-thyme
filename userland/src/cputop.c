/*
 * Which processes take the processors: every few seconds, the processor time each process was given since the
 * last look (user and system together), the most first, as one line for the run's log:
 *
 *   cputop: 25 s: 412% in all: backboardd[13] 96% SpringBoard[41] 88% WeatherWidget[131] 40% ...
 *
 * (100% is one core's whole time.) tools/frames.py says when the cores were all busy ("cores busy") while the
 * window server's frames came late; this says with whom it shared them. A process born since the last look counts
 * with all the time it has had.
 *
 *   usage: cputop [SECONDS [LOOKS]]     every SECONDS (default 5), LOOKS times (default: until the run ends)
 *          cputop --snapshot           one system accounting and power snapshot from HDB
 *          cputop --profile SECONDS LOOKS [STARTUP_PROCESS]
 *                                    include monotonic acquisition and task CPU accounting
 *                                    optionally record selected startup counters every 10 samples
 */
#include <errno.h>
#include <limits.h>
#include <mach/mach.h>
#include <mach/mach_time.h>
#include <mach/processor_info.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/sysctl.h>
#include <unistd.h>

/* libproc's, which the iPhoneOS SDK does not declare (XNU's bsd/sys/proc_info.h, libsyscall/wrappers/libproc) */
#define PROC_ALL_PIDS           1
#define PROC_PIDTASKINFO        4
struct proc_taskinfo {
	uint64_t pti_virtual_size;
	uint64_t pti_resident_size;
	uint64_t pti_total_user;        /* in mach_absolute_time's units */
	uint64_t pti_total_system;
	uint64_t pti_threads_user;
	uint64_t pti_threads_system;
	int32_t pti_policy;
	int32_t pti_faults;
	int32_t pti_pageins;
	int32_t pti_cow_faults;
	int32_t pti_messages_sent;
	int32_t pti_messages_received;
	int32_t pti_syscalls_mach;
	int32_t pti_syscalls_unix;
	int32_t pti_csw;
	int32_t pti_threadnum;
	int32_t pti_numrunning;
	int32_t pti_priority;
};
int proc_listpids(uint32_t type, uint32_t typeinfo, void *buffer, int buffersize);
int proc_pidinfo(int pid, int flavor, uint64_t arg, void *buffer, int buffersize);
int proc_name(int pid, void *buffer, uint32_t buffersize);

#define MAX_PROCS       2048
#define SHOWN           10

struct sample {
	int pid;
	uint64_t time;                  /* user + system, mach_absolute_time's units */
	uint64_t user;
};

static struct sample last[MAX_PROCS], now[MAX_PROCS];
static int last_count;

struct share {
	int pid;
	uint64_t time;
	uint64_t user;
	int split_valid;
};

static int
by_time(const void *a, const void *b)
{
	const struct share *x = a, *y = b;

	return x->time < y->time ? 1 : x->time > y->time ? -1 : 0;
}

static const struct sample *
sample_before(int pid)
{
	for (int i = 0; i < last_count; i++) {
		if (last[i].pid == pid) {
			return &last[i];
		}
	}
	return NULL;
}

static unsigned long long
ticks_to_ns(uint64_t ticks, mach_timebase_info_data_t timebase)
{
	return (unsigned long long)((__uint128_t)ticks * timebase.numer / timebase.denom);
}

static int
power_snapshot(void)
{
	static const char *const metrics[] = {
		"kern.hakios.thermal_running",
		"kern.hakios.thermal_hottest",
		"kern.hakios.battery_temperature_c",
		"kern.hakios.battery_from_dsp",
		"kern.hakios.battery_soc",
		"kern.hakios.battery_voltage_mv",
		"kern.hakios.battery_current_ma",
		"kern.hakios.battery_charger_present",
		"kern.hakios.battery_charging",
		"kern.hakios.gpu_freq_mhz",
		"kern.hakios.gpu_dvfs_switches",
	};
	struct {
		int value;
		int available;
	} readings[sizeof(metrics) / sizeof(metrics[0])];
	mach_timebase_info_data_t timebase;
	if (mach_timebase_info(&timebase) != KERN_SUCCESS || timebase.denom == 0) {
		fprintf(stderr, "cputop: Mach clock timebase unavailable\n");
		return 1;
	}

	mach_port_t host = mach_host_self();
	processor_info_array_t info = NULL, basic = NULL;
	mach_msg_type_number_t count = 0, basic_count = 0;
	natural_t cpus = 0, basic_cpus = 0;
	const unsigned long long started_ns = ticks_to_ns(mach_absolute_time(), timebase);
	const kern_return_t result = host_processor_info(host, PROCESSOR_CPU_LOAD_INFO, &cpus, &info, &count);
	const kern_return_t basic_result = host_processor_info(host, PROCESSOR_BASIC_INFO, &basic_cpus, &basic, &basic_count);
	(void)mach_port_deallocate(mach_task_self(), host);
	const int cpu_available = result == KERN_SUCCESS && cpus > 0 && info &&
	    count / CPU_STATE_MAX == cpus && count % CPU_STATE_MAX == 0;
	const int basic_available = cpu_available && basic_result == KERN_SUCCESS && basic && basic_cpus == cpus &&
	    basic_count / PROCESSOR_BASIC_INFO_COUNT == cpus && basic_count % PROCESSOR_BASIC_INFO_COUNT == 0;

	for (size_t i = 0; i < sizeof(metrics) / sizeof(metrics[0]); i++) {
		size_t size = sizeof(readings[i].value);
		readings[i].available = sysctlbyname(metrics[i], &readings[i].value, &size, NULL, 0) == 0 &&
		    size == sizeof(readings[i].value);
	}
	const unsigned long long completed_ns = ticks_to_ns(mach_absolute_time(), timebase);

	printf("power_snapshot 1 %llu %llu\n", started_ns, completed_ns);
	if (cpu_available) {
		for (natural_t i = 0; i < cpus; i++) {
			const integer_t *cpu = info + i * CPU_STATE_MAX;
			printf("cpu_ticks %u %u %u %u %u\n", i,
			    (uint32_t)cpu[CPU_STATE_USER], (uint32_t)cpu[CPU_STATE_SYSTEM],
			    (uint32_t)cpu[CPU_STATE_IDLE], (uint32_t)cpu[CPU_STATE_NICE]);
		}
	} else {
		printf("cpu_ticks unavailable\n");
	}
	if (basic_available) {
		/* Both Mach flavors walk the same processor array in slot order. */
		for (natural_t i = 0; i < cpus; i++) {
			const processor_basic_info_data_t *cpu =
			    (const processor_basic_info_data_t *)(basic + i * PROCESSOR_BASIC_INFO_COUNT);
			printf("cpu_running %u %d %d\n", i, cpu->slot_num, cpu->running != 0);
		}
	} else {
		printf("cpu_running unavailable\n");
	}
	if (result == KERN_SUCCESS && info && count > 0) {
		(void)vm_deallocate(mach_task_self(), (vm_address_t)info, (vm_size_t)count * sizeof(*info));
	}
	if (basic_result == KERN_SUCCESS && basic && basic_count > 0) {
		(void)vm_deallocate(mach_task_self(), (vm_address_t)basic, (vm_size_t)basic_count * sizeof(*basic));
	}
	for (size_t i = 0; i < sizeof(metrics) / sizeof(metrics[0]); i++) {
		if (readings[i].available) {
			printf("sysctl %s %d\n", metrics[i], readings[i].value);
		} else {
			printf("sysctl %s unavailable\n", metrics[i]);
		}
	}
	return 0;
}

static int
profile_startup_calls(const char *process, unsigned look, mach_timebase_info_data_t timebase)
{
	static const char *const tables[] = { "startup_syscalls", "startup_paths", "startup_vm" };
	static char data[256 * 1024];
	size_t name_length = strlen(process);
	int failed = 0;

	for (size_t i = 0; i < sizeof(tables) / sizeof(tables[0]); i++) {
		char mib[64];
		size_t size = sizeof(data);
		unsigned long long start = ticks_to_ns(mach_absolute_time(), timebase);

		snprintf(mib, sizeof(mib), "kern.hakios.%s", tables[i]);
		int error = sysctlbyname(mib, data, &size, NULL, 0) == 0 ? 0 : errno;
		unsigned long long end = ticks_to_ns(mach_absolute_time(), timebase);
		if (error == 0 && (size == 0 || size > sizeof(data) || data[size - 1] != '\0')) {
			error = EIO;
		}
		printf("cpu_profile_calls 1 %u %s %llu %llu %d\n", look, tables[i], start, end, error);
		if (error != 0) {
			/* Mode 1 exposes only BSD counts, and older kernels lack startup_vm. */
			if (i == 0 || (error != ENOTSUP && !(error == ENOENT && strcmp(tables[i], "startup_vm") == 0))) {
				failed = 1;
			}
			continue;
		}

		char *save = NULL;
		for (char *line = strtok_r(data, "\n", &save); line != NULL; line = strtok_r(NULL, "\n", &save)) {
			if (strncmp(line, process, name_length) == 0 && line[name_length] == ' ') {
				printf("cpu_profile_call_row %u %s %s\n", look, tables[i], line);
			}
		}
	}
	return failed;
}

static int
positive_arg(const char *text, unsigned *value)
{
	char *end;
	unsigned long parsed = strtoul(text, &end, 10);
	if (*text < '0' || *text > '9' || *end != '\0' || parsed == 0 || parsed > UINT_MAX) {
		return 0;
	}
	*value = (unsigned)parsed;
	return 1;
}

int
main(int argc, char **argv)
{
	if (argc == 2 && strcmp(argv[1], "--snapshot") == 0) {
		return power_snapshot();
	}

	const int profile = argc > 1 && strcmp(argv[1], "--profile") == 0;
	const char *startup_process = NULL;
	unsigned seconds = 5, looks = 0;
	if (profile) {
		if ((argc != 4 && argc != 5) || !positive_arg(argv[2], &seconds) || !positive_arg(argv[3], &looks) ||
		    (argc == 5 && (argv[4][0] == '\0' || strpbrk(argv[4], " \t\r\n") != NULL))) {
			fprintf(stderr, "usage: cputop --profile SECONDS LOOKS [STARTUP_PROCESS]\n");
			return 1;
		}
		if (argc == 5) {
			startup_process = argv[4];
		}
	} else {
		seconds = argc > 1 ? (unsigned)atoi(argv[1]) : 5;
		looks = argc > 2 ? (unsigned)atoi(argv[2]) : 0;
	}
	static int pids[MAX_PROCS];
	static struct share shares[MAX_PROCS];
	mach_timebase_info_data_t timebase;
	uint64_t start = mach_absolute_time(), before = start;

	if (seconds == 0) {
		seconds = 5;
	}
	if (mach_timebase_info(&timebase) != KERN_SUCCESS || timebase.denom == 0) {
		fprintf(stderr, "cputop: Mach clock timebase unavailable\n");
		return 1;
	}
	const int self = getpid();
	setvbuf(stdout, NULL, _IOLBF, 0);
	int startup_errors = 0;
	for (unsigned look = 0; looks == 0 || look <= looks; look++) {
		const uint64_t scan_start = profile ? mach_absolute_time() : 0;
		int bytes = proc_listpids(PROC_ALL_PIDS, 0, pids, sizeof(pids)), count = 0, shown = 0;
		int listed = 0, have_self = 0;
		uint64_t at = mach_absolute_time(), all = 0, self_time = 0;

		for (int i = 0; i < bytes / (int)sizeof(int) && count < MAX_PROCS; i++) {
			struct proc_taskinfo info;

			if (pids[i] <= 0) {
				continue;
			}
			listed++;
			if (proc_pidinfo(pids[i], PROC_PIDTASKINFO, 0, &info, sizeof(info)) != sizeof(info)) {
				continue;
			}
			now[count].pid = pids[i];
			now[count].time = info.pti_total_user + info.pti_total_system;
			now[count].user = info.pti_total_user;
			if (profile && pids[i] == self) {
				self_time = now[count].time;
				have_self = 1;
			}
			count++;
		}
		if (profile) {
			const uint64_t scan_end = mach_absolute_time();
			printf("cpu_profile 1 %u %llu %llu %d %d ", look,
			    ticks_to_ns(scan_start, timebase), ticks_to_ns(scan_end, timebase), listed, count);
			if (have_self) {
				printf("%llu\n", ticks_to_ns(self_time, timebase));
			} else {
				printf("unavailable\n");
			}
		}
		if (look > 0) {
			int n = 0;

			for (int i = 0; i < count; i++) {
				const struct sample *previous = sample_before(now[i].pid);
				uint64_t then = previous != NULL ? previous->time : 0;
				uint64_t then_user = previous != NULL ? previous->user : 0;

				if (now[i].time > then) {
					shares[n].pid = now[i].pid;
					shares[n].time = now[i].time - then;
					shares[n].user = now[i].user - then_user;
					shares[n].split_valid = now[i].user >= then_user && shares[n].user <= shares[n].time;
					all += shares[n].time;
					n++;
				}
			}
			qsort(shares, (size_t)n, sizeof(shares[0]), by_time);
			/* the shares as percent of one core over the time between the looks (both in mach_absolute_time's units) */
			double span = (double)(at - before);
			printf("cputop: %llu s: %.0f%% in all:", (unsigned long long)((at - start) * timebase.numer / timebase.denom / 1000000000ull),
			    span > 0 ? 100.0 * (double)all / span : 0);
			const struct share *target = NULL;
			for (int i = 0; i < n && shown < SHOWN; i++) {
				char name[64] = "?";
				double percent = span > 0 ? 100.0 * (double)shares[i].time / span : 0;

				if (percent < 1) {
					break;
				}
				proc_name(shares[i].pid, name, sizeof(name));
				if (target == NULL && startup_process != NULL && strcmp(name, startup_process) == 0) {
					target = &shares[i];
				}
				printf(" %s[%d] %.0f%%", name, shares[i].pid, percent);
				shown++;
			}
			printf("\n");
			if (target != NULL && target->split_valid) {
				printf("cpu_profile_task 1 %u %s %d %llu %llu\n", look, startup_process,
				    target->pid, ticks_to_ns(target->user, timebase),
				    ticks_to_ns(target->time - target->user, timebase));
			}
			if (profile) {
				printf("cpu_profile_total %u %llu %llu\n", look,
				    ticks_to_ns(at - before, timebase), ticks_to_ns(all, timebase));
			}
		}
		memcpy(last, now, sizeof(now[0]) * (size_t)count);
		last_count = count;
		before = at;
		if (startup_process != NULL && (look % 10 == 0 || look == looks)) {
			startup_errors |= profile_startup_calls(startup_process, look, timebase);
		}
		if (looks != 0 && look == looks) {
			break;
		}
		sleep(seconds);
	}
	return startup_errors;
}
