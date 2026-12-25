/* Copyright 2026 The ChromiumOS Authors
 * Use of this source code is governed by a BSD-style license that can be
 * found in the LICENSE file.
 */

#include "battery.h"
#include "charge_state.h"
#include "customized_shared_memory.h"
#include "ec_commands.h"
#include "host_command.h"

#include <zephyr/fff.h>
#include <zephyr/kernel.h>
#include <zephyr/ztest.h>

/* The capacities are in mAh. */
#define FULL_CAPACITY 4640
#define TRIP_POINT 470

/* How long the remaining capacity stays past the trip point in the tests. */
#define HOLD_PASSES 60

void battery_trip_point(struct charge_state_data *curr_batt);

FAKE_VOID_FUNC(host_set_single_event, enum host_event_code);
FAKE_VALUE_FUNC(uint8_t *, host_get_memmap, int);

/* The rest of battery_13.c needs these to link. */
FAKE_VALUE_FUNC(int, battery_manufacture_date, int *, int *, int *);
FAKE_VALUE_FUNC(int, battery_device_chemistry, char *, int);
FAKE_VALUE_FUNC(int, battery_get_mode, int *);

static uint8_t memmap[1024];
static struct charge_state_data charge;
static int trip_point_events;

static uint8_t *host_get_memmap_fake_impl(int offset)
{
	return &memmap[offset];
}

static void host_set_single_event_fake_impl(enum host_event_code event)
{
	if (event == EC_HOST_EVENT_BATT_BTP)
		trip_point_events++;
}

static void set_system_running(bool running)
{
	memmap[EC_CUSTOMIZED_MEMMAP_SYSTEM_FLAGS] =
		running ? ACPI_DRIVER_READY : 0;
}

/* Sets the trip point like the ACPI method _BTP does. */
static void set_trip_point(int capacity)
{
	memmap[EC_CUSTOMIZED_MEMMAP_BATT_TRIP_POINT] = capacity & 0xff;
	memmap[EC_CUSTOMIZED_MEMMAP_BATT_TRIP_POINT + 1] = capacity >> 8;
}

/*
 * Runs one pass of the charger task a second after the previous one, with the
 * given remaining capacity, and returns the number of trip point events sent.
 */
static int pass(int remaining_capacity)
{
	int before = trip_point_events;

	k_sleep(K_SECONDS(1));
	charge.batt.remaining_capacity = remaining_capacity;
	charge.batt.state_of_charge = 100 * remaining_capacity / FULL_CAPACITY;
	battery_trip_point(&charge);

	return trip_point_events - before;
}

/* Returns the number of events sent while the remaining capacity stays. */
static int hold(int remaining_capacity)
{
	int events = 0;

	for (int i = 0; i < HOLD_PASSES; i++)
		events += pass(remaining_capacity);

	return events;
}

static void battery_trip_point_before(void *fixture)
{
	RESET_FAKE(host_set_single_event);
	RESET_FAKE(host_get_memmap);
	host_set_single_event_fake.custom_fake =
		host_set_single_event_fake_impl;
	host_get_memmap_fake.custom_fake = host_get_memmap_fake_impl;

	memset(memmap, 0, sizeof(memmap));
	memset(&charge, 0, sizeof(charge));

	/* With the system not running, the EC forgets the trip point. */
	pass(FULL_CAPACITY / 2);
	set_system_running(true);
	trip_point_events = 0;
}

ZTEST_SUITE(battery_trip_point, NULL, NULL, battery_trip_point_before, NULL,
	    NULL);

ZTEST(battery_trip_point, test_charge_past)
{
	set_trip_point(TRIP_POINT);
	zassert_equal(hold(TRIP_POINT - 1), 0);
	zassert_equal(pass(TRIP_POINT), 1);
	zassert_equal(hold(TRIP_POINT + 1), 0);
}

ZTEST(battery_trip_point, test_discharge_past)
{
	set_trip_point(TRIP_POINT);
	zassert_equal(hold(TRIP_POINT + 1), 0);
	zassert_equal(pass(TRIP_POINT), 1);
	zassert_equal(hold(TRIP_POINT - 1), 0);
}

ZTEST(battery_trip_point, test_cross_without_reaching)
{
	set_trip_point(TRIP_POINT);
	zassert_equal(pass(TRIP_POINT - 5), 0);
	zassert_equal(pass(TRIP_POINT + 5), 1);
	zassert_equal(hold(TRIP_POINT + 5), 0);
	zassert_equal(pass(TRIP_POINT - 5), 1);
	zassert_equal(hold(TRIP_POINT - 5), 0);
}

ZTEST(battery_trip_point, test_stay_at)
{
	set_trip_point(TRIP_POINT);
	zassert_equal(pass(TRIP_POINT - 1), 0);
	zassert_equal(pass(TRIP_POINT), 1);
	zassert_equal(hold(TRIP_POINT), 0);

	/* The trip point still works in both directions afterwards. */
	zassert_equal(pass(TRIP_POINT + 1), 0);
	zassert_equal(pass(TRIP_POINT), 1);
	zassert_equal(pass(TRIP_POINT - 1), 0);
	zassert_equal(pass(TRIP_POINT), 1);
}

ZTEST(battery_trip_point, test_new_trip_point_after_event)
{
	set_trip_point(600);
	zassert_equal(pass(601), 0);
	zassert_equal(pass(599), 1);

	set_trip_point(580);
	zassert_equal(hold(599), 0);
	zassert_equal(pass(579), 1);

	set_trip_point(590);
	zassert_equal(hold(579), 0);
	zassert_equal(pass(591), 1);
	zassert_equal(hold(591), 0);
}

ZTEST(battery_trip_point, test_new_trip_point_without_crossing)
{
	set_trip_point(400);
	zassert_equal(pass(500), 0);
	zassert_equal(pass(440), 0);

	/* The remaining capacity is below the new trip point already. */
	set_trip_point(460);
	zassert_equal(hold(440), 0);
	zassert_equal(pass(460), 1);
}

ZTEST(battery_trip_point, test_full_battery)
{
	set_trip_point(TRIP_POINT);
	zassert_equal(hold(FULL_CAPACITY), 0);

	/* The first drop below 100% sends an event of its own. */
	zassert_equal(pass(FULL_CAPACITY - 1), 1);
	zassert_equal(hold(FULL_CAPACITY - 1), 0);
	zassert_equal(pass(TRIP_POINT), 1);
}

ZTEST(battery_trip_point, test_full_battery_with_cleared_trip_point)
{
	set_trip_point(FULL_CAPACITY - 10);
	zassert_equal(pass(FULL_CAPACITY), 0);

	set_trip_point(0);
	zassert_equal(hold(FULL_CAPACITY), 0);
	zassert_equal(pass(FULL_CAPACITY - 1), 1);
	zassert_equal(hold(FULL_CAPACITY / 2), 0);
}

ZTEST(battery_trip_point, test_system_not_running)
{
	set_trip_point(TRIP_POINT);
	set_system_running(false);
	zassert_equal(pass(TRIP_POINT + 1), 0);
	zassert_equal(hold(TRIP_POINT - 1), 0);

	/* The system starts with the charge below the trip point. */
	set_system_running(true);
	zassert_equal(hold(TRIP_POINT - 1), 0);
	zassert_equal(pass(TRIP_POINT + 1), 1);
	zassert_equal(hold(TRIP_POINT + 1), 0);
}

ZTEST(battery_trip_point, test_bad_remaining_capacity)
{
	set_trip_point(TRIP_POINT);
	zassert_equal(pass(TRIP_POINT + 1), 0);

	charge.batt.flags = BATT_FLAG_BAD_REMAINING_CAPACITY;
	zassert_equal(hold(0), 0);

	charge.batt.flags = 0;
	zassert_equal(pass(TRIP_POINT + 1), 0);
	zassert_equal(pass(TRIP_POINT - 1), 1);
}
