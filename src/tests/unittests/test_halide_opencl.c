/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include <setjmp.h>
#include <stdarg.h>
#include <stddef.h>

#include <cmocka.h>

// the static state is reset between fake systems
#include "halide/opencl.c"

typedef struct platform_t
{
  const char *name, *vendor;
} platform_t;

typedef struct device_t
{
  const platform_t *platform;
  const char *name;
  uint64_t type, gigabytes;
  uint32_t unified, absent;
} device_t;

enum { CPU = 1 << 1, GPU = 1 << 2 };

static const platform_t _nvidia = { "NVIDIA CUDA", "NVIDIA Corporation" };
static const platform_t _intel = { "Intel(R) OpenCL Graphics", "Intel(R) Corporation" };
static const platform_t _amd = { "AMD Accelerated Parallel Processing", "Advanced Micro Devices, Inc." };
static const platform_t _rusticl = { "rusticl", "Mesa/X.org" };
static const platform_t _on12 = { "OpenCLOn12", "Microsoft" };
static const platform_t _pocl = { "Portable Computing Language", "The pocl project" };

static const device_t _geforce = { &_nvidia, "GeForce", GPU, 8 };
static const device_t _iris = { &_intel, "Iris", GPU, 48, TRUE };
static const device_t _radeon = { &_amd, "Radeon", GPU, 16 };
static const device_t _radeon_mesa = { &_rusticl, "Radeon", GPU, 17 };
static const device_t _vega_mesa = { &_rusticl, "Vega", GPU, 32, TRUE };
static const device_t _geforce_on12 = { &_on12, "GeForce", GPU, 8 };
static const device_t _processor = { &_pocl, "cpu", CPU, 64, TRUE };

static const device_t **_system;
static halide_acquire_cl_context_t _handler;
static int _contexts, _queues;

static int32_t DT_HALIDE_API _platform_ids(uint32_t size, void **ids, uint32_t *count)
{
  uint32_t n = 0;
  for(const device_t **d = _system; *d; d++)
  {
    gboolean seen = FALSE;
    for(const device_t **p = _system; p < d; p++) seen |= (*p)->platform == (*d)->platform;
    if(seen) continue;
    if(n < size) ids[n] = (void *)(*d)->platform;
    n++;
  }
  if(count) *count = n;
  return n ? 0 : -1001;
}

static int32_t DT_HALIDE_API _device_ids(void *platform, uint64_t type, uint32_t size, void **ids, uint32_t *count)
{
  uint32_t n = 0;
  for(const device_t **d = _system; *d; d++)
  {
    if((*d)->platform != platform || !((*d)->type & type)) continue;
    // the address in the system keeps two equal cards apart
    if(n < size) ids[n] = d;
    n++;
  }
  if(count) *count = n;
  return n ? 0 : -1;
}

static int32_t DT_HALIDE_API _platform_info(void *platform, uint32_t param, size_t size, void *value, size_t *used)
{
  const platform_t *const p = platform;
  g_strlcpy(value, param == CL_PLATFORM_NAME ? p->name : p->vendor, size);
  return 0;
}

static int32_t DT_HALIDE_API _device_info(void *id, uint32_t param, size_t size, void *value, size_t *used)
{
  const device_t *const d = *(const device_t **)id;
  switch(param)
  {
    case CL_DEVICE_NAME: g_strlcpy(value, d->name, size); return 0;
    case CL_DEVICE_TYPE: *(uint64_t *)value = d->type; return 0;
    case CL_DEVICE_GLOBAL_MEM_SIZE: *(uint64_t *)value = d->gigabytes << 30; return 0;
    case CL_DEVICE_HOST_UNIFIED_MEMORY: *(uint32_t *)value = d->unified; return 0;
    case CL_DEVICE_AVAILABLE:
    case CL_DEVICE_COMPILER_AVAILABLE: *(uint32_t *)value = !d->absent; return 0;
  }
  return -30;
}

static void *DT_HALIDE_API _new_context(const intptr_t *properties, uint32_t count, void *const *devices, void *notify,
                                  void *data, int32_t *err)
{
  assert_int_equal(count, 1);
  assert_int_equal(properties[0], CL_CONTEXT_PLATFORM);
  assert_ptr_equal((void *)properties[1], (*(const device_t **)devices[0])->platform);
  _contexts++;
  return devices[0];
}

static gboolean _refuse_queue;
static void *DT_HALIDE_API _new_queue(void *context, void *device, uint64_t properties, int32_t *err)
{
  assert_ptr_equal(context, device);
  *err = _refuse_queue ? -6 : 0;
  if(_refuse_queue) return NULL;
  _queues++;
  return &_queues;
}

static int32_t DT_HALIDE_API _end_context(void *context)
{
  _contexts--;
  return 0;
}

static int32_t DT_HALIDE_API _end_queue(void *queue)
{
  _queues--;
  return 0;
}

// replace the hooks of the Halide runtime
void *halide_opencl_get_symbol(void *user_context, const char *name)
{
  static const struct { const char *name; void *symbol; } symbols[] = {
    { "clGetPlatformIDs", _platform_ids }, { "clGetDeviceIDs", _device_ids },
    { "clGetPlatformInfo", _platform_info }, { "clGetDeviceInfo", _device_info },
    { "clCreateContext", _new_context }, { "clCreateCommandQueue", _new_queue },
    { "clReleaseContext", _end_context }, { "clReleaseCommandQueue", _end_queue } };
  if(!_system) return NULL;
  for(size_t i = 0; i < G_N_ELEMENTS(symbols); i++)
    if(!strcmp(symbols[i].name, name)) return symbols[i].symbol;
  return NULL;
}

static int _default_handler(void *user_context, void **context, void **queue, bool create)
{
  assert_false(create);
  *context = *queue = NULL;
  return 0;
}

halide_acquire_cl_context_t halide_set_acquire_cl_context(halide_acquire_cl_context_t handler)
{
  _handler = handler;
  return _default_handler;
}

static const device_t **_choose(const device_t **system, const char *name)
{
  _platform = _device = NULL;
  _handler = NULL;
  _system = system;
  GPtrArray *const devices = dt_halide_opencl_devices();
  const dt_halide_device_t *const device = dt_halide_devices_select(devices, name);
  if(device) dt_halide_opencl_use(device);
  g_ptr_array_free(devices, TRUE);
  assert_int_equal(_device != NULL, _handler != NULL);
  return _device;
}

#define SYSTEM(...) (const device_t *[]){ __VA_ARGS__, NULL }
#define CHOOSES(expected, name, ...)                                                                                  \
  do                                                                                                                  \
  {                                                                                                                   \
    const device_t **const chosen = _choose(SYSTEM(__VA_ARGS__), name);                                               \
    assert_non_null(chosen);                                                                                          \
    assert_ptr_equal(*chosen, expected);                                                                              \
  } while(0)

static void test_automatic(void **state)
{
  // a discrete GPU wins on any platform, in any order
  CHOOSES(&_geforce, NULL, &_iris, &_geforce);
  CHOOSES(&_geforce, "", &_geforce, &_iris);
  CHOOSES(&_radeon_mesa, NULL, &_vega_mesa, &_radeon_mesa);
  CHOOSES(&_radeon_mesa, NULL, &_iris, &_radeon_mesa);
  CHOOSES(&_iris, NULL, &_processor, &_iris);
  // the larger of two discrete GPUs
  CHOOSES(&_radeon, NULL, &_geforce, &_radeon);
  // one GPU behind two drivers
  CHOOSES(&_radeon, NULL, &_radeon_mesa, &_radeon);
  CHOOSES(&_radeon, NULL, &_radeon, &_radeon_mesa);
  // translation to Direct3D 12 is the last resort
  CHOOSES(&_iris, NULL, &_geforce_on12, &_iris);
  CHOOSES(&_geforce_on12, NULL, &_processor, &_geforce_on12);
  // more platforms than Halide enumerates
  CHOOSES(&_geforce, NULL, &_processor, &_geforce_on12, &_vega_mesa, &_iris, &_geforce);
}

static void test_no_gpu(void **state)
{
  assert_null(_choose(NULL, NULL));
  assert_null(_choose((const device_t *[]){ NULL }, NULL));
  assert_null(_choose(SYSTEM(&_processor), NULL));
  const device_t absent = { &_nvidia, "GeForce", GPU, 8, FALSE, TRUE };
  assert_null(_choose(SYSTEM(&absent), NULL));
  CHOOSES(&_iris, NULL, &absent, &_iris);
}

static void test_named(void **state)
{
  CHOOSES(&_iris, "Intel(R) OpenCL Graphics/Iris", &_iris, &_geforce);
  CHOOSES(&_iris, "intel(r) opencl graphics/iris", &_iris, &_geforce);
  CHOOSES(&_radeon_mesa, "rusticl/Radeon", &_radeon, &_radeon_mesa);
  CHOOSES(&_processor, "Portable Computing Language/cpu", &_processor, &_geforce);
  CHOOSES(&_geforce, "removed card", &_iris, &_geforce);
  assert_null(_choose(SYSTEM(&_processor), "removed card"));

  const device_t **const twins = SYSTEM(&_geforce, &_geforce, &_geforce);
  assert_ptr_equal(_choose(twins, NULL), twins);
  assert_ptr_equal(_choose(twins, "NVIDIA CUDA/GeForce"), twins);
  assert_ptr_equal(_choose(twins, "NVIDIA CUDA/GeForce #2"), twins + 1);
  assert_ptr_equal(_choose(twins, "NVIDIA CUDA/GeForce #3"), twins + 2);
}

static void test_context(void **state)
{
  const device_t **const chosen = _choose(SYSTEM(&_iris, &_geforce), NULL);
  void *context = &context, *queue = &queue;
  // releasing an unused device must not create it
  assert_int_equal(_handler(NULL, &context, &queue, false), 0);
  assert_null(context);
  assert_null(queue);
  assert_int_equal(_contexts, 0);

  for(int i = 0; i < 2; i++)
  {
    assert_int_equal(_handler(NULL, &context, &queue, true), 0);
    assert_ptr_equal(context, chosen);
    assert_ptr_equal(queue, &_queues);
    assert_int_equal(_contexts, 1);
    assert_int_equal(_queues, 1);
  }
  dt_halide_opencl_cleanup();
  dt_halide_opencl_cleanup();
  assert_int_equal(_contexts, 0);
  assert_int_equal(_queues, 0);

  // Halide reports the empty context and still releases its lock
  _refuse_queue = TRUE;
  assert_int_equal(_handler(NULL, &context, &queue, true), 0);
  assert_null(context);
  assert_null(queue);
  assert_int_equal(_contexts, 0);
  _refuse_queue = FALSE;
}

int main(void)
{
  const struct CMUnitTest tests[] = {
    cmocka_unit_test(test_automatic),
    cmocka_unit_test(test_no_gpu),
    cmocka_unit_test(test_named),
    cmocka_unit_test(test_context),
  };
  return cmocka_run_group_tests(tests, NULL, NULL);
}
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
