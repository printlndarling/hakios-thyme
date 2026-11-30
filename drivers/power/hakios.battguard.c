/*
 * A run nobody watches must not empty the battery: with boot-arg battery_stop=<percent>, hand control back to the boot loader
 * when the charge is at or below that for three looks in a row, the way drivers/power/hakios.thermal.c does for heat.
 *
 * Why. The phone is not charged while HakiOS runs (the kernel has no charging path yet: docs/install-safe.md), and a session
 * left going overnight ends with a flat battery, which is a phone that has gone off USB until somebody plugs it in. This is the
 * protection that costs nothing: at 15 percent the run ends, the loader has the log, and (xl with XL_REBOOT_AFTER=1) the phone
 * goes back to Android, which charges it.
 *
 * What it believes. It asks the battery driver's own numbers (the loader's charger page or, with adsp=1, the audio DSP's battery
 * service), optionally checked against a fresh native SOC sample. It acts only on a reading from 0 to 100 when the battery
 * is present and is not charging. If an attached charger cannot prevent net discharge, the guard treats the run as battery-only.
 * An unknown charge (-1), no battery, or a battery that is actually taking current is never a reason to stop. It does not read
 * hardware itself.
 *
 * Status: built and exercised on THYME. It reads the loader's battery state directly and has reported effective charging from
 * positive current; a controlled low-battery stop still needs a dedicated hardware run. Not run in QEMU.
 *
 * Boot-args:
 *   battery_stop=<percent>   stop at this charge or below (0: never, the default; 1 to 99)
 *   battery_stop_poll=<s>    how often to look (5 to 600; 20)
 */
#include <kern/clock.h>
#include <kern/startup.h>
#include <kern/thread_call.h>
#include <libkern/libkern.h>
#include <mach/mach_types.h>
#include <pexpert/pexpert.h>
#include <sys/sysctl.h>
#include <sys/systm.h>

extern void loader_log_putc(char c);
extern void loader_return(void);
extern void loader_return_sync_hfs(void);
extern bool loader_return_claim_orderly(void);
extern void hakios_var_save_on_return(void);
extern void hakios_adreno_stop(void);
extern void hakios_wifi_stop(void);
extern void hakios_adsp_stop(void);
extern const char *hakios_battery_guard_state(int *soc, int *present, int *charger, int *charging);

static int say(const char *format, ...) __printflike(1, 2);

static int
say(const char *format, ...)
{
	char line[300];
	va_list list;

	va_start(list, format);
	vsnprintf(line, sizeof(line), format, list);
	va_end(list);
	for (const char *c = line; *c != 0; c++) {
		loader_log_putc(*c);
	}
	return printf("%s", line);
}

static thread_call_t call;
static uint32_t stop_percent, poll_seconds = 20, looks, strikes, last_said_minute = ~0u;
static bool stopping;

static void
tick(__unused thread_call_param_t p0, __unused thread_call_param_t p1)
{
	int soc = -1, present = 0, charger = 0, charging = 0;
	uint64_t deadline;
	const char *source = hakios_battery_guard_state(&soc, &present, &charger, &charging);
	bool effective_charger = charger && charging;
	bool known = soc >= 0 && soc <= 100 && present && !effective_charger;
	uint32_t minute = (uint32_t)(++looks * poll_seconds / 300);       /* a line every five minutes, and the first */

	if (minute != last_said_minute || looks == 1) {
		last_said_minute = minute;
		say("battguard: charge %d%% (%s, battery %s, charger %s, charging %s); stop at or below %u%%%s\n", soc, source,
		    present ? "present" : "not reported", charger ? "attached" : "not attached",
		    charging ? "yes" : "no", stop_percent, known ? "" : " -- not a reading it acts on");
	}
	strikes = (known && (uint32_t)soc <= stop_percent) ? strikes + 1 : 0;
	if (strikes >= 3 && !stopping) {
		stopping = true;
		if (!loader_return_claim_orderly()) {
			return;
		}
		say("\n--- battguard: the charge is %d%% (%s), at or below battery_stop=%u three looks in a row: back to the loader ---\n",
		    soc, source, stop_percent);
		hakios_var_save_on_return();
		hakios_adreno_stop();
		hakios_wifi_stop();
		hakios_adsp_stop();
		loader_return_sync_hfs();
		loader_return();
	}
	clock_interval_to_deadline(poll_seconds, NSEC_PER_SEC, &deadline);
	thread_call_enter_delayed(call, deadline);
}

__startup_func
static void
battguard_init(void)
{
	uint32_t value;

	if (!PE_parse_boot_argn("battery_stop", &stop_percent, sizeof(stop_percent)) || stop_percent == 0 || stop_percent > 99) {
		return;
	}
	if (PE_parse_boot_argn("battery_stop_poll", &value, sizeof(value)) && value >= 5 && value <= 600) {
		poll_seconds = value;
	}
	say("battguard: on, looking every %u s; the run ends at %u%% or less (and only with a battery, a known charge and no effective charging)\n",
	    poll_seconds, stop_percent);
	uint64_t deadline;

	call = thread_call_allocate(tick, NULL);

	clock_interval_to_deadline(poll_seconds, NSEC_PER_SEC, &deadline);
	thread_call_enter_delayed(call, deadline);
}
STARTUP(EARLY_BOOT, STARTUP_RANK_LAST, battguard_init);
