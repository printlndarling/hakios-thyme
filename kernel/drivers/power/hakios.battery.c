/*
 * Battery monitor for Xiaomi redwood and thyme.
 *
 * Redwood selects PM7325B and qcom,battery-charger over PMIC GLINK/ADSP.  The resident UEFI contains the matching
 * Qualcomm charger drivers.  xnuloader owns that firmware context on core 0,
 * polls it, and publishes a read-only cache. Thyme can add native PM8150B
 * gauge samples to its guards. Charger limits and JEITA remain firmware-owned.
 */
#include <kern/clock.h>
#include <kern/thread.h>
#include <libkern/libkern.h>
#include <mach/mach_types.h>
#include <pexpert/pexpert.h>
#include <sys/hakios.input.h>
#include <sys/sysctl.h>
#include <sys/systm.h>

extern vm_offset_t ml_io_map(vm_offset_t phys_addr, vm_size_t size);
extern void HakiosBatteryReport(const void *state, unsigned size);     /* drivers/power/hakios.battery.cpp */

#define LOADER_BATTERY_MAGIC            0x2154544142574452ULL
#define LOADER_BATTERY_VERSION          1
#define LOADER_BATTERY_VALID            (1u << 0)
#define LOADER_BATTERY_PRESENT          (1u << 1)
#define LOADER_BATTERY_CHARGER_PRESENT  (1u << 2)
#define LOADER_BATTERY_VOLTAGE_VALID    (1u << 3)
#define LOADER_BATTERY_CHARGING         (1u << 4)
#define LOADER_BATTERY_SOC_ESTIMATED    (1u << 5)
#define LOADER_BATTERY_TEMP_TRACKED     (1u << 6)
#define LOADER_BATTERY_TEMP_UPDATED     (1u << 7)
#define LOADER_PAGE_SIZE                0x4000UL

struct loader_battery {
	uint64_t magic;
	uint32_t version, size;
	volatile uint32_t sequence;
	uint32_t flags;
	int32_t soc_percent, voltage_mv, current_ma, temperature_c;
	uint32_t charger_action, polls, failures, reserved;
};

static volatile struct loader_battery *shared_battery;
static int battery_soc_percent = -1, battery_voltage_mv = -1, battery_current_ma;
static int battery_temperature_c = -273, battery_present, battery_charger_present;
static int battery_charging, battery_soc_estimated, battery_charger_action = -1;
static unsigned long battery_page_ignored;      /* loader-page samples left unpublished: the DSP answers */
static int battery_source_dsp;                  /* 1 when the audio DSP's battery manager answers */
static uint64_t battery_updates, battery_failures;

/* for others in the kernel (the flashlight's thermal guard): -273 while it is not known */
int
hakios_battery_temperature(void)
{
	int native, firmware = battery_temperature_c;

	if (hakios_pmic_battery_temperature(&native, NULL) && native >= firmware) {
		return native;
	}
	return firmware;
}

const char *
hakios_battery_guard_state(int *soc, int *present, int *charger, int *charging)
{
	int native_soc;
	bool discharging = hakios_pmic_battery_discharging();

	*soc = battery_soc_percent;
	*present = battery_present;
	*charger = battery_charger_present;
	/* A real net discharge overrides the firmware's charging hint. */
	*charging = battery_charging && !discharging;
	/* A fresh gauge read may lower the charge used by the guard. With no
	 * existing battery status, require native discharge before acting. */
	bool known = *present && *soc >= 0 && *soc <= 100;
	if ((known || discharging) && hakios_pmic_battery_soc(&native_soc) &&
	    (!known || native_soc <= *soc)) {
		*soc = native_soc;
		*present = 1;
		return "pmic-fg";
	}
	if (!known) {
		return "unknown";
	}
	return battery_source_dsp ? "dsp" : "uefi";
}

SYSCTL_DECL(_kern_hakios);              /* the node is drivers/core/hakios.platform.c's: every driver hangs its sysctls there */
SYSCTL_INT(_kern_hakios, OID_AUTO, battery_soc, CTLFLAG_RD | CTLFLAG_LOCKED,
    &battery_soc_percent, 0, "battery state of charge, 0..100 percent, or -1 if unknown");
SYSCTL_INT(_kern_hakios, OID_AUTO, battery_voltage_mv, CTLFLAG_RD | CTLFLAG_LOCKED,
    &battery_voltage_mv, 0, "battery voltage in millivolts, or -1 if unknown");
SYSCTL_INT(_kern_hakios, OID_AUTO, battery_current_ma, CTLFLAG_RD | CTLFLAG_LOCKED,
    &battery_current_ma, 0, "battery current reported by Qualcomm firmware, in milliamps");
SYSCTL_INT(_kern_hakios, OID_AUTO, battery_temperature_c, CTLFLAG_RD | CTLFLAG_LOCKED,
    &battery_temperature_c, 0, "battery temperature reported by Qualcomm firmware, in Celsius");
SYSCTL_INT(_kern_hakios, OID_AUTO, battery_present, CTLFLAG_RD | CTLFLAG_LOCKED,
    &battery_present, 0, "1 if Qualcomm firmware reports a battery");
SYSCTL_INT(_kern_hakios, OID_AUTO, battery_charger_present, CTLFLAG_RD | CTLFLAG_LOCKED,
    &battery_charger_present, 0, "1 if Qualcomm firmware reports an attached charger");
SYSCTL_INT(_kern_hakios, OID_AUTO, battery_charging, CTLFLAG_RD | CTLFLAG_LOCKED,
    &battery_charging, 0, "1 while an attached charger is charging a non-full battery");
SYSCTL_INT(_kern_hakios, OID_AUTO, battery_soc_estimated, CTLFLAG_RD | CTLFLAG_LOCKED,
    &battery_soc_estimated, 0, "1 only when SOC had to be estimated from voltage");
SYSCTL_INT(_kern_hakios, OID_AUTO, battery_charger_action, CTLFLAG_RD | CTLFLAG_LOCKED,
    &battery_charger_action, 0, "last Qualcomm charger action, for diagnostics");

static bool
battery_snapshot(struct loader_battery *out)
{
	uint32_t before, after;

	for (unsigned retry = 0; retry < 4; retry++) {
		before = shared_battery->sequence;
		if (before & 1) continue;
		__asm__ volatile ("dmb ishld" ::: "memory");
		memcpy(out, (const void *)(uintptr_t)shared_battery, sizeof(*out));
		__asm__ volatile ("dmb ishld" ::: "memory");
		after = shared_battery->sequence;
		if (before == after && !(after & 1)) return true;
	}
	return false;
}

/* Report what the provider published on its latest attempt. An increment
 * in the UEFI poll counter with an updated temperature does not establish
 * that the charger firmware acquired a new physical measurement. */
const char *
hakios_battery_temperature_observation(uint32_t *poll, int *temperature)
{
	struct loader_battery sample;
	uint32_t native_poll;
	int native;

	if (hakios_pmic_battery_temperature(&native, &native_poll) && native >= battery_temperature_c) {
		*poll = native_poll;
		*temperature = native;
		return "pmic-rradc";
	}
	*poll = 0;
	*temperature = -273;
	if (battery_source_dsp) {
		*temperature = battery_temperature_c;
		return "dsp";
	}
	if (shared_battery == NULL || !battery_snapshot(&sample) ||
	    sample.magic != LOADER_BATTERY_MAGIC || sample.version != LOADER_BATTERY_VERSION ||
	    sample.size < sizeof(sample)) {
		return "unavailable";
	}
	*poll = sample.polls;
	*temperature = sample.temperature_c;
	if (!(sample.flags & LOADER_BATTERY_TEMP_TRACKED)) {
		return "uefi-untracked";
	}
	return (sample.flags & LOADER_BATTERY_TEMP_UPDATED) ? "uefi-updated" : "uefi-no-update";
}

static void
battery_poll(void)
{
	struct loader_battery sample;
	struct hakios_battery_state state;

	if (!battery_snapshot(&sample) || sample.magic != LOADER_BATTERY_MAGIC ||
	    sample.version != LOADER_BATTERY_VERSION || sample.size < sizeof(sample) ||
	    !(sample.flags & LOADER_BATTERY_VALID) || sample.soc_percent < 0 || sample.soc_percent > 100) {
		battery_failures++;
		return;
	}
	/*
	 * Once the audio DSP's battery manager has reported, its fuel gauge is the
	 * one Android shows and the only one published: the loader's battery page
	 * handed a 40-odd percent battery a 2% sample and back (seen on the phone,
	 * 2026-11-16), and letting it overwrite the DSP's value makes the status
	 * bar and the run's battery guard follow the bad number.
	 */
	if (battery_source_dsp) {
		battery_page_ignored++;
		return;
	}
	static int pending_soc = -1;
	int soc_delta = battery_soc_percent >= 0 ? sample.soc_percent - battery_soc_percent : 0;

	if (soc_delta < 0) {
		soc_delta = -soc_delta;
	}
	/* Debounce single-sample UEFI SOC spikes (>15% jump) across two consecutive polls. */
	if (battery_updates > 0 && battery_soc_percent >= 0 && soc_delta > 15) {
		int pending_delta = pending_soc >= 0 ? sample.soc_percent - pending_soc : 100;

		if (pending_delta < 0) {
			pending_delta = -pending_delta;
		}
		if (pending_soc >= 0 && pending_delta <= 15) {
			battery_soc_percent = sample.soc_percent;
			pending_soc = -1;
		} else {
			pending_soc = sample.soc_percent;
		}
	} else {
		battery_soc_percent = sample.soc_percent;
		pending_soc = -1;
	}
	battery_voltage_mv = (sample.flags & LOADER_BATTERY_VOLTAGE_VALID) ? sample.voltage_mv : -1;
	battery_current_ma = sample.current_ma;
	battery_temperature_c = sample.temperature_c;
	battery_present = (sample.flags & LOADER_BATTERY_PRESENT) != 0;
	battery_charger_present = (sample.flags & LOADER_BATTERY_CHARGER_PRESENT) != 0;
	battery_charging = (sample.flags & LOADER_BATTERY_CHARGING) != 0;
	battery_soc_estimated = (sample.flags & LOADER_BATTERY_SOC_ESTIMATED) != 0;
	battery_charger_action = (int)sample.charger_action;
	battery_updates++;

	/*
	 * Darwin reads the battery through an IOPMPowerSource (drivers/power/hakios.battery.cpp):
	 * powerd, BatteryCenter, and with them the status bar, the lock screen and Settings >
	 * Battery, take their numbers from it. The DSP's battery manager reports through that
	 * path already, but with battery=1 it is this loader page that answers, and without the
	 * power source the status bar keeps the percentage it had at launch (seen 2026-11-11:
	 * 53% at 7 and 18 minutes while this driver read 47 -> 42%). So each valid reading here
	 * is passed on too.
	 *
	 * The loader's signed current is positive while the battery discharges (the firmware's
	 * fuel gauge), while the power source's is positive while it takes charge: negated here.
	 */
	memset(&state, 0, sizeof(state));
	state.size = sizeof(state);
	state.percent_hundredths = battery_soc_percent * 100;
	if (battery_voltage_mv > 0) {
		state.voltage_uv = battery_voltage_mv * 1000;
	}
	state.current_ua = -battery_current_ma * 1000;
	if (battery_temperature_c > -100) {
		state.temperature_hundredths = battery_temperature_c * 100;
	}
	state.present = battery_present ? 1 : 0;
	state.external = battery_charger_present ? 1 : 0;
	state.status = state.external ? (battery_soc_percent >= 100 ? 4 : 1) : 2;
	HakiosBatteryReport(&state, sizeof(state));
}

/*
 * What the audio DSP's battery manager says (drivers/audio/hakios.adsp.c, with adsp=1 unless battmgr=0):
 * the values that Android shows, from where Android takes them. They are kept here for the sysctls
 * and passed on to the power source that Darwin reads (drivers/power/hakios.battery.cpp).
 */
static int battery_full_uah, battery_design_uah, battery_cycles;

SYSCTL_INT(_kern_hakios, OID_AUTO, battery_full_uah, CTLFLAG_RD | CTLFLAG_LOCKED,
    &battery_full_uah, 0, "the battery's full charge as the fuel gauge has learnt it, in uAh (0 if unknown)");
SYSCTL_INT(_kern_hakios, OID_AUTO, battery_design_uah, CTLFLAG_RD | CTLFLAG_LOCKED,
    &battery_design_uah, 0, "the battery's charge as designed, in uAh (0 if unknown)");
SYSCTL_INT(_kern_hakios, OID_AUTO, battery_cycles, CTLFLAG_RD | CTLFLAG_LOCKED,
    &battery_cycles, 0, "the battery's charge cycles (0 if unknown)");
SYSCTL_INT(_kern_hakios, OID_AUTO, battery_from_dsp, CTLFLAG_RD | CTLFLAG_LOCKED,
    &battery_source_dsp, 0, "1 when the values come from the audio DSP's battery manager");

extern void HakiosBatteryReport(const void *state, unsigned size);     /* drivers/power/hakios.battery.cpp */

void
hakios_battery_report(const struct hakios_battery_state *b)
{
	/* (rounded in 64 bits: the DSP's value near INT32_MAX plus 50 would overflow an int, and a full battery would read 0%) */
	int percent = (int)(((int64_t)b->percent_hundredths + 50) / 100);

	battery_soc_percent = percent < 0 ? 0 : percent > 100 ? 100 : percent;
	battery_voltage_mv = b->voltage_uv / 1000;
	battery_current_ma = b->current_ua / 1000;
	/* (in 64 bits for the same reason: an overflow here would make a hot battery read as cold) */
	battery_temperature_c = (int)(((int64_t)b->temperature_hundredths + 50) / 100);
	battery_present = b->present != 0;
	battery_charger_present = b->external != 0;
	battery_charging = b->status == 1;      /* POWER_SUPPLY_STATUS_CHARGING */
	battery_soc_estimated = 0;
	battery_charger_action = b->status;
	if (b->full_uah > 0) {
		battery_full_uah = b->full_uah;
	}
	if (b->design_uah > 0) {
		battery_design_uah = b->design_uah;
	}
	if (b->cycles > 0) {
		battery_cycles = b->cycles;
	}
	battery_source_dsp = 1;
	battery_updates++;
	HakiosBatteryReport(b, sizeof(*b));
}

static void
battery_thread(__unused void *parameter, __unused wait_result_t result)
{
	for (unsigned tick = 0;; tick++) {
		battery_poll();
		if (tick % 12 == 0) {
			printf("battery: SOC=%d%%%s, V=%d mV, I=%d mA, T=%d C, battery=%d charger=%d charging=%d "
			    "action=%d (%llu reads, %llu failed)\n", battery_soc_percent,
			    battery_soc_estimated ? " (voltage estimate)" : "", battery_voltage_mv,
			    battery_current_ma, battery_temperature_c, battery_present, battery_charger_present,
			    battery_charging, battery_charger_action, battery_updates, battery_failures);
		}
		delay_for_interval(5000, NSEC_PER_MSEC);
	}
}

void
hakios_battery_init(void)
{
	uint32_t enabled = 0;
	uint64_t shared_pa = 0;
	vm_offset_t page;
	thread_t thread;

	if (!PE_parse_boot_argn("battery", &enabled, sizeof(enabled)) || !enabled) return;
	if (!PE_parse_boot_argn("battery_shared_pa", &shared_pa, sizeof(shared_pa)) || shared_pa == 0) {
		printf("battery: xnuloader did not provide battery_shared_pa\n");
		return;
	}
	/* The cache must lie inside the one page that is mapped: an address near its end would be read past the mapping. */
	if ((shared_pa & (LOADER_PAGE_SIZE - 1)) + sizeof(struct loader_battery) > LOADER_PAGE_SIZE) {
		printf("battery: battery_shared_pa %#llx: the cache would cross the end of its page\n", shared_pa);
		return;
	}
	page = ml_io_map((vm_offset_t)(shared_pa & ~(LOADER_PAGE_SIZE - 1)), LOADER_PAGE_SIZE);
	shared_battery = (volatile struct loader_battery *)(page + (shared_pa & (LOADER_PAGE_SIZE - 1)));
	if (shared_battery->magic != LOADER_BATTERY_MAGIC || shared_battery->version != LOADER_BATTERY_VERSION ||
	    shared_battery->size < sizeof(struct loader_battery)) {
		printf("battery: bad xnuloader cache at %#llx (magic %#llx version %u size %u)\n", shared_pa,
		    shared_battery->magic, shared_battery->version, shared_battery->size);
		return;
	}
	printf("battery: Qualcomm UEFI cache at pa %#llx; polling every 5 seconds\n", shared_pa);
	if (kernel_thread_start(battery_thread, NULL, &thread) == KERN_SUCCESS) thread_deallocate(thread);
}
