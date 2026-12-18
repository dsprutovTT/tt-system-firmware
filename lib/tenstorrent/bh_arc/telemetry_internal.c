/*
 * Copyright (c) 2024 Tenstorrent AI ULC
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "avs.h"
#include "gddr.h"
#include "telemetry_internal.h"
#include "regulator.h"

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/atomic.h>
#include <zephyr/drivers/sensor.h>
#include <zephyr/drivers/sensor/tenstorrent/pvt_tt_bh.h>

LOG_MODULE_REGISTER(telemetry_internal);

static int64_t last_update_time;
static TelemetryInternalData internal_data;
static atomic_t rail_power_enabled;

static const struct device *const pvt = DEVICE_DT_GET(DT_NODELABEL(pvt));

SENSOR_DT_READ_IODEV(ts_avg_iodev, DT_NODELABEL(pvt), {SENSOR_CHAN_PVT_TT_BH_TS_AVG, 0});

RTIO_DEFINE(ts_avg_ctx, 1, 1);

static uint8_t ts_avg_buf[sizeof(struct pvt_tt_bh_rtio_data)];

uint8_t TelemetrySetRailPowerEnabled(uint32_t enabled)
{
	if (enabled > 1) {
		return 1;
	}

	LOG_INF("rail power telemetry %s", enabled ? "enabled" : "disabled");
	atomic_set(&rail_power_enabled, enabled);
	return 0;
}

/**
 * @brief Read telemetry values that are shared by multiple components
 *
 * This function will update the cached TelemetryInternalData values if necessary.
 * Then return a copy of the values through the *data pointer.
 *
 * @param max_staleness Maximum time interval in milliseconds since the last update
 * @param data Pointer to the TelemetryInternalData struct to fill with the values
 */
void ReadTelemetryInternal(int64_t max_staleness, TelemetryInternalData *data)
{
	int64_t reftime = last_update_time;

	if (k_uptime_delta(&reftime) >= max_staleness) {
		float avg_tmp;
		const struct sensor_decoder_api *decoder;

		sensor_get_decoder(pvt, &decoder);
		sensor_read(&ts_avg_iodev, &ts_avg_ctx, ts_avg_buf, sizeof(ts_avg_buf));

		decoder->decode(ts_avg_buf,
				(struct sensor_chan_spec){SENSOR_CHAN_PVT_TT_BH_TS_AVG, 0}, NULL, 1,
				&avg_tmp);

		internal_data.asic_temperature = avg_tmp;

		/* Get all dynamically updated values */
#ifndef CONFIG_TT_BH_ARC_EMUL
		/* Two rotations, one rail read from each per update. The GDDR IO rails alternate so
		 * each is refreshed every other update. The rails after VCOREM take turns, only while
		 * the host enables them with TT_SUB_MSG_SET_RAIL_POWER_TELEM_ENABLED. A read that
		 * fails, e.g. because the rail is not fitted on this board, keeps the last value.
		 */
		static unsigned int next_io;
		static unsigned int next_other;
		const unsigned int other_slots = POWER_RAIL_COUNT - POWER_RAIL_SERDES_VDDL;
		enum power_rail rail;
		float value;

		internal_data.vcore_voltage = get_vcore();
		AVSReadCurrent(AVS_VCORE_RAIL, &internal_data.vcore_current);
		internal_data.vcore_power =
			internal_data.vcore_current * internal_data.vcore_voltage * 0.001f;
		AVSReadCurrent(AVS_VCOREM_RAIL, &internal_data.vcorem_current);
		internal_data.vcorem_power =
			internal_data.vcorem_current * VCOREM_RAIL_VOLTAGE_MV * 0.001f;
		internal_data.rail_power[POWER_RAIL_VCOREM] = internal_data.vcorem_power;

		rail = next_io ? POWER_RAIL_GDDR_IO_EAST : POWER_RAIL_GDDR_IO_WEST;
		if (GetRailPower(rail, &value) == 0) {
			internal_data.rail_power[rail] = value;
		}
		next_io ^= 1;

		if (atomic_get(&rail_power_enabled)) {
			rail = POWER_RAIL_SERDES_VDDL + next_other;
			if (GetRailPower(rail, &value) == 0) {
				internal_data.rail_power[rail] = value;
			}
			next_other = (next_other + 1) % other_slots;
		} else {
			/* Clear the rails so that their tags do not show stale values */
			for (rail = POWER_RAIL_SERDES_VDDL; rail < POWER_RAIL_COUNT; rail++) {
				internal_data.rail_power[rail] = 0.0f;
			}
			next_other = 0;
		}

		internal_data.est_board_power =
			internal_data.vcore_power + internal_data.vcorem_power +
			internal_data.rail_power[POWER_RAIL_GDDR_IO_WEST] +
			internal_data.rail_power[POWER_RAIL_GDDR_IO_EAST];

		(void)get_gddr_temps(&internal_data.gddr_temps);
#endif
		/* reftime was updated to the current uptime by the k_uptime_delta() call */
		last_update_time = reftime;
	}

	*data = internal_data;
}
