/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include <stdlib.h>

// a loader that checks the ABI after dlopen has already run this
__attribute__ ((constructor)) static void
_loaded (void)
{
  _Exit (42);
}

int
dt_module_dt_version (void)
{
  return -1;
}
