#include <assert.h>
#include <sys/hakios.thermal.h>

/* Run on a host with cc -I xnu/files/bsd devices/thyme/tools/test-thermal-rise.c. */
static void
init_temperatures(int16_t temperatures[THERMAL_ZONES])
{
    for (int zone = 0; zone < THERMAL_ZONES; zone++) {
        temperatures[zone] = THERMAL_INVALID;
    }
}

static void
test_sustained_rise(void)
{
    struct thermal_rise_guard guard = { 0 };
    int16_t temperatures[THERMAL_ZONES];
    init_temperatures(temperatures);

    temperatures[3] = 505;
    assert(thermal_rise_step(&guard, temperatures, 0) == -1);
    temperatures[3] = 520;
    assert(thermal_rise_step(&guard, temperatures, 500) == -1);
    temperatures[3] = 535;
    assert(thermal_rise_step(&guard, temperatures, 1000) == -1);
    temperatures[3] = 550;
    assert(thermal_rise_step(&guard, temperatures, 1500) == 3);
    assert(guard.trip.earlier == 520 && guard.trip.previous == 535);
    assert(guard.trip.earlier_window_ms == 500 && guard.trip.latest_window_ms == 500);
}

static void
test_short_peak_and_cool_trend(void)
{
    struct thermal_rise_guard guard = { 0 };
    int16_t temperatures[THERMAL_ZONES];
    init_temperatures(temperatures);

    temperatures[0] = 720;
    assert(thermal_rise_step(&guard, temperatures, 200) == -1);
    temperatures[0] = 758;
    assert(thermal_rise_step(&guard, temperatures, 700) == -1);
    temperatures[0] = 752;
    assert(thermal_rise_step(&guard, temperatures, 1200) == -1);
    temperatures[0] = 764;
    assert(thermal_rise_step(&guard, temperatures, 1800) == -1);
    temperatures[0] = 776;
    assert(thermal_rise_step(&guard, temperatures, 2400) == -1);
}

static void
test_sensor_and_time_gaps(void)
{
    struct thermal_rise_guard guard = { 0 };
    int16_t temperatures[THERMAL_ZONES];
    init_temperatures(temperatures);

    temperatures[0] = 740;
    temperatures[1] = 710;
    assert(thermal_rise_step(&guard, temperatures, 0) == -1);
    temperatures[0] = 760;
    assert(thermal_rise_step(&guard, temperatures, 500) == -1);
    temperatures[0] = THERMAL_INVALID;
    assert(thermal_rise_step(&guard, temperatures, 750) == -1);
    temperatures[0] = 780;
    temperatures[1] = 767;
    assert(thermal_rise_step(&guard, temperatures, 1000) == -1);
    temperatures[1] = 790;
    assert(thermal_rise_step(&guard, temperatures, 2500) == -1);
    temperatures[1] = 810;
    assert(thermal_rise_step(&guard, temperatures, 3000) == -1);
    temperatures[1] = 830;
    assert(thermal_rise_step(&guard, temperatures, 3600) == 1);
    assert(guard.trip.earlier == 790 && guard.trip.previous == 810);
    assert(guard.trip.earlier_window_ms == 500 && guard.trip.latest_window_ms == 600);
}

static void
test_absolute_temperature_uses_raw_maximum(void)
{
    const int top[THERMAL_DOMAINS] = { 1, 1, 1 };
    struct thermal_gov governor;
    int16_t temperatures[THERMAL_ZONES];
    init_temperatures(temperatures);
    thermal_gov_init(&governor, top);

    assert(thermal_gov_step(&governor, temperatures, 300) == 0);
    assert(governor.hottest == -1 && governor.hottest_temp == THERMAL_INVALID);
    /* AOSS has a higher passive trip. CPU0 is relatively closer to its trip. */
    temperatures[0] = 610;
    temperatures[1] = 580;
    (void)thermal_gov_step(&governor, temperatures, 300);
    assert(governor.hottest == 0 && governor.hottest_temp == 610);
}

static void
test_managed_transient_and_recovery(void)
{
    struct thermal_rise_response response = { 0 };
    struct thermal_gov governor;
    int16_t temperatures[THERMAL_ZONES];
    const int top[THERMAL_DOMAINS] = { 18, 18, 18 };
    init_temperatures(temperatures);
    thermal_gov_init(&governor, top);

    assert(thermal_rise_response_step(&response, 1000, 12, 12, 580) == THERMAL_MANAGED_CONTINUE);
    assert(response.stage == 1 && response.zone == 12);
    governor.rise_stage = response.stage;
    governor.rise_zone = response.zone;
    temperatures[12] = 580;
    assert(thermal_gov_step(&governor, temperatures, 280) & THERMAL_CAPS_CHANGED);
    assert(governor.cap[0] == 18 && governor.cap[1] == 12 && governor.cap[2] == 18);

    assert(thermal_rise_response_step(&response, 1500, -1, 12, 618) == THERMAL_MANAGED_CONTINUE);
    assert(response.stage == 2);
    governor.rise_stage = response.stage;
    temperatures[12] = 618;
    assert(thermal_gov_step(&governor, temperatures, 280) & THERMAL_CAPS_CHANGED);
    assert(governor.cap[1] == 9);
    assert(thermal_rise_response_step(&response, 2500, -1, 12, 596) == THERMAL_MANAGED_CONTINUE);
    assert(thermal_rise_response_step(&response, 3000, -1, 12, 575) == THERMAL_MANAGED_CONTINUE);
    assert(response.stage == 0);

    governor.rise_stage = response.stage;
    temperatures[12] = 575;
    for (int n = 0; n < THERMAL_COOL_TICKS * 9; n++) {
        (void)thermal_gov_step(&governor, temperatures, 280);
    }
    assert(governor.cap[1] == governor.top[1]);
}

static void
test_managed_unsafe_trajectories(void)
{
    struct thermal_rise_response response = { 0 };

    assert(thermal_rise_response_step(&response, 1000, -1, 12, 605) == THERMAL_MANAGED_CONTINUE);
    assert(thermal_rise_response_step(&response, 4999, -1, 12, 600) == THERMAL_MANAGED_CONTINUE);
    assert(thermal_rise_response_step(&response, 5000, -1, 12, 600) == THERMAL_MANAGED_HOT_EXIT);
    assert(thermal_rise_response_step(&response, 5001, -1, 12, 700) == THERMAL_MANAGED_HARD_EXIT);

    response = (struct thermal_rise_response){ 0 };
    assert(thermal_rise_response_step(&response, 1000, 12, 12, 550) == THERMAL_MANAGED_CONTINUE);
    assert(thermal_rise_response_step(&response, 2000, 12, 12, 580) == THERMAL_MANAGED_CONTINUE);
    assert(thermal_rise_response_step(&response, 3000, 12, 12, 610) == THERMAL_MANAGED_RISE_EXIT);

    response = (struct thermal_rise_response){ 0 };
    assert(thermal_rise_response_step(&response, 1000, 12, 12, 550) == THERMAL_MANAGED_CONTINUE);
    assert(thermal_rise_response_step(&response, 2200, 12, 12, 580) == THERMAL_MANAGED_CONTINUE);
    assert(thermal_rise_response_step(&response, 3000, 12, 12, 604) == THERMAL_MANAGED_CONTINUE);
}

int
main(void)
{
    test_sustained_rise();
    test_short_peak_and_cool_trend();
    test_sensor_and_time_gaps();
    test_absolute_temperature_uses_raw_maximum();
    test_managed_transient_and_recovery();
    test_managed_unsafe_trajectories();
    return 0;
}
