/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "session/automation/commands.h"

#include <cstdio>

namespace dt::automation
{
// Model Context Protocol over a pair of streams, one request at a time.
// returns at end of input or after a shutdown request.
void serve_mcp (command_service &service, std::FILE *in, std::FILE *out);
}
