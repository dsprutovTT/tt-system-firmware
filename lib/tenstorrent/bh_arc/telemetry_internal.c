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

LOG_MODULE_REGISTER(telemetry_internal, CONFIG_TT_APP_LOG_LEVEL);

static int64_t last_update_time;
static TelemetryInternalData internal_data;
static atomic_t rail_power_enabled;

static const struct device *const pvt = DEVICE_DT_GET(DT_NODELABEL(pvt));

SENSOR_DT_READ_IODEV(ts_avg_iodev, DT_NODELABEL(pvt), {SENSOR_CHAN_PVT_TT_BH_TS_AVG, 0});

RTIO_DEFINE(ts_avg_ctx, 1, 1);

static uint8_t ts_avg_buf[sizeof(struct pvt_tt_bh_rtio_data)];

uint8_t TelemetrySetRailPowerEnabled(bool enabled)
{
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
		 * each is refreshed every other update. The other rails take turns, with VCOREM
		 * taking two turns: its current, then its voltage. A read that fails, e.g. because
		 * the rail is not fitted on this board, keeps the last value. The second rotation
		 * runs only while the host enables it with TT_SUB_MSG_SET_RAIL_POWER_TELEM_ENABLED.
		 */
		static unsigned int next_io;
		static unsigned int next_other;
		static float vcorem_current;
		static float vcorem_voltage;
		const unsigned int other_slots = 2 + POWER_RAIL_COUNT - POWER_RAIL_SERDES_VDDL;
		enum power_rail rail;
		float value;

		internal_data.vcore_voltage = get_vcore();
		AVSReadCurrent(AVS_VCORE_RAIL, &internal_data.vcore_current);
		internal_data.vcore_power =
			internal_data.vcore_current * internal_data.vcore_voltage * 0.001f;

		rail = next_io ? POWER_RAIL_GDDR_IO_EAST : POWER_RAIL_GDDR_IO_WEST;
		if (GetRailPower(rail, &value) == 0) {
			internal_data.rail_power[rail] = value;
		}
		next_io ^= 1;

		if (atomic_get(&rail_power_enabled)) {
			if (next_other < 2) {
				if (next_other == 0) {
					(void)GetVcoremCurrent(&vcorem_current);
				} else {
					(void)GetVcoremVoltage(&vcorem_voltage);
				}
				internal_data.rail_power[POWER_RAIL_VCOREM] =
					vcorem_current * vcorem_voltage;
			} else {
				rail = POWER_RAIL_SERDES_VDDL + (next_other - 2);
				if (GetRailPower(rail, &value) == 0) {
					internal_data.rail_power[rail] = value;
				}
			}
			next_other = (next_other + 1) % other_slots;
		} else {
			/* Clear the rails so that the tags do not show stale values. Restart the
			 * rotation so that the next enable starts with a fresh VCOREM reading.
			 */
			for (rail = POWER_RAIL_VCOREM; rail < POWER_RAIL_COUNT; rail++) {
				internal_data.rail_power[rail] = 0.0f;
			}
			vcorem_current = 0.0f;
			vcorem_voltage = 0.0f;
			next_other = 0;
		}

		(void)get_gddr_temps(&internal_data.gddr_temps);
#endif
		/* reftime was updated to the current uptime by the k_uptime_delta() call */
		last_update_time = reftime;
	}

	*data = internal_data;
}
