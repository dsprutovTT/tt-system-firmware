/*
 * Copyright (c) 2024 Tenstorrent AI ULC
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef TELEMETRY_INTERNAL_H
#define TELEMETRY_INTERNAL_H

#include <stdint.h>

#include "gddr.h"
#include "regulator.h"

typedef struct {
	float vcore_voltage;          /* mV */
	float vcore_power;            /* W */
	float vcore_current;          /* A */
	float vcorem_current;         /* A */
	float vcorem_power;           /* W */
	float asic_temperature;       /* degC */
	struct gddr_temps gddr_temps; /* per-instance GDDR die temps + max across all dies, degC */
	float est_board_power;        /* W - vcore + vcorem + GDDR IO */
	float rail_power[POWER_RAIL_COUNT]; /* W, indexed by enum power_rail */
} TelemetryInternalData;

uint8_t TelemetrySetRailPowerEnabled(uint32_t enabled);

void ReadTelemetryInternal(int64_t max_staleness, TelemetryInternalData *data);

#endif
