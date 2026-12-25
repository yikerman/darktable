/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "develop/edit.h"
#include "develop/render/device.h"
#include "develop/render/mosaic.h"
#include "develop/render/prepare.h"

namespace dt
{
operation_support demosaic_support(const demosaic &params, bool detail);
float capture_sensitivity(const input_facts &facts);
void resolve_sensor(prepared_mosaic &sensor, const input_facts &facts, std::stop_token stop);

image_buffer reconstruct(device_chain &chain, const image_buffer &mosaic, const input_facts &facts,
                         const demosaic &params, const white_balance &balance, sample_format output);
}
