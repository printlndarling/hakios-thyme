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

    temperatures[3] = 520;
    assert(thermal_rise_step(&guard, temperatures, 0) == -1);
    temperatures[3] = 536;
    assert(thermal_rise_step(&guard, temperatures, 500) == -1);
    temperatures[3] = 553;
    assert(thermal_rise_step(&guard, temperatures, 1000) == 3);
}

static void
test_short_peak_and_cool_trend(void)
{
    struct thermal_rise_guard guard = { 0 };
    int16_t temperatures[THERMAL_ZONES];
    init_temperatures(temperatures);

    temperatures[0] = 520;
    assert(thermal_rise_step(&guard, temperatures, 200) == -1);
    temperatures[0] = 558;
    assert(thermal_rise_step(&guard, temperatures, 700) == -1);
    temperatures[0] = 552;
    assert(thermal_rise_step(&guard, temperatures, 1200) == -1);
    temperatures[0] = 564;
    assert(thermal_rise_step(&guard, temperatures, 1800) == -1);
    temperatures[0] = 576;
    assert(thermal_rise_step(&guard, temperatures, 2400) == -1);
}

static void
test_sensor_and_time_gaps(void)
{
    struct thermal_rise_guard guard = { 0 };
    int16_t temperatures[THERMAL_ZONES];
    init_temperatures(temperatures);

    temperatures[0] = 540;
    temperatures[1] = 510;
    assert(thermal_rise_step(&guard, temperatures, 0) == -1);
    temperatures[0] = 560;
    assert(thermal_rise_step(&guard, temperatures, 500) == -1);
    temperatures[0] = THERMAL_INVALID;
    assert(thermal_rise_step(&guard, temperatures, 750) == -1);
    temperatures[0] = 580;
    temperatures[1] = 567;
    assert(thermal_rise_step(&guard, temperatures, 1000) == -1);
    temperatures[1] = 590;
    assert(thermal_rise_step(&guard, temperatures, 2500) == -1);
    temperatures[1] = 610;
    assert(thermal_rise_step(&guard, temperatures, 3000) == -1);
    temperatures[1] = 630;
    assert(thermal_rise_step(&guard, temperatures, 3500) == 1);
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

int
main(void)
{
    test_sustained_rise();
    test_short_peak_and_cool_trend();
    test_sensor_and_time_gaps();
    test_absolute_temperature_uses_raw_maximum();
    return 0;
}
