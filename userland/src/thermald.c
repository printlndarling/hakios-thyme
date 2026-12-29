/*
 * Bridge kern.hakios.thermal_pressure (0..4) to Darwin's
 * com.apple.system.thermalpressurelevel notify state (0, 10, 20, 30, 40).
 */
#include <notify.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/sysctl.h>
#include <unistd.h>

#define THERMAL_NOTIFY_NAME "com.apple.system.thermalpressurelevel"

static uint64_t
map_pressure(int level)
{
	switch (level) {
	case 0:  return 0;
	case 1:  return 10;
	case 2:  return 20;
	case 3:  return 30;
	default: return level > 0 ? 40 : 0;
	}
}

static int
read_kernel_pressure(int *out)
{
	int val = 0;
	size_t sz = sizeof(val);

	if (sysctlbyname("kern.hakios.thermal_pressure", &val, &sz, NULL, 0) != 0) {
		return -1;
	}
	*out = val;
	return 0;
}

int
main(int argc, char **argv)
{
	int token = 0;

	if (argc > 1 && strcmp(argv[1], "--check") == 0) {
		int klevel = -1;
		uint64_t dlevel = 0;

		(void)read_kernel_pressure(&klevel);
		if (notify_register_check(THERMAL_NOTIFY_NAME, &token) == NOTIFY_STATUS_OK) {
			(void)notify_get_state(token, &dlevel);
			notify_cancel(token);
		}
		printf("kernel=%d darwin=%llu\n", klevel, (unsigned long long)dlevel);
		return 0;
	}

	if (notify_register_check(THERMAL_NOTIFY_NAME, &token) != NOTIFY_STATUS_OK) {
		fputs("thermald: notify_register_check failed\n", stderr);
		return 1;
	}

	uint64_t last_level = UINT64_MAX;
	for (;;) {
		int klevel = 0;
		if (read_kernel_pressure(&klevel) == 0) {
			uint64_t dlevel = map_pressure(klevel);
			if (dlevel != last_level) {
				if (notify_set_state(token, dlevel) == NOTIFY_STATUS_OK) {
					(void)notify_post(THERMAL_NOTIFY_NAME);
					last_level = dlevel;
				}
			}
		}
		sleep(2);
	}
}
