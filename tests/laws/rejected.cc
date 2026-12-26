/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

// errors that a static_assert cannot ask for. each case is compiled on its own
// and has to fail with the message that CMakeLists.txt names, and case 0 must
// compile

#include "ir/edit_binding.h"
#include "runtime/device.h"

namespace dt
{
// a switch that forgets a choice
inline int
name (picture p)
{
  switch (p)
    {
    case picture::codes:
      return 0;
    case picture::mosaic:
      return 1;
#if CASE != 1
    case picture::rgb:
      return 2;
#endif
    }
  return 3;
}

inline void
run (device_chain &chain,
     const kernel_set<int (*) (halide_buffer_t *)> &kernel,
     const image_buffer &image)
{
#if CASE == 2
  // a kernel without an output
  chain.submit<0> (kernel, image);
#else
  chain.submit (kernel, image);
#endif
}

#if CASE == 3
// samples of a type that no kernel has
inline void
allocate (device_chain &chain)
{
  chain.allocate<double> ({ 0, 0, 1, 1 }, {});
}
#endif
}
