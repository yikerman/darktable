/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "common/darktable.h"
#include "control/control.h"
#include "develop/pixelpipe.h"
#include "halide/device.h"
#include "halide/kernels.h"

// the platform runtime headers also declare C++-only convenience APIs
#define DECLARE_DEVICE(target, api) extern const struct halide_device_interface_t *api(void);
DT_HALIDE_DEVICES(DECLARE_DEVICE)
#undef DECLARE_DEVICE

// the default AOT error handler aborts the process. Let the pipe discard the attempt
static void _error(void *context, const char *message)
{
  dt_print(DT_DEBUG_ALWAYS, "[halide] %s", message);
}

#define KERNEL(op, target) .op = dt_hl_##op##_##target,
#define DEVICE(target, api) { #target, api, DT_HALIDE_KERNELS(KERNEL, target) },
static const dt_halide_backend_t _backends[] = {
  { "cpu", NULL, DT_HALIDE_KERNELS(KERNEL, cpu) },
  DT_HALIDE_DEVICES(DEVICE)
};
#undef DEVICE
#undef KERNEL

const dt_halide_backend_t *dt_halide_backend(const char *name)
{
  static gsize initialized;
  if(g_once_init_enter(&initialized))
  {
    halide_set_error_handler(_error);
    halide_set_num_threads(dt_get_num_threads());
    g_once_init_leave(&initialized, 1);
  }
  if(!name || !*name) return &_backends[0];
  for(size_t i = 0; i < G_N_ELEMENTS(_backends); i++)
    if(!g_ascii_strcasecmp(name, _backends[i].name)) return &_backends[i];
  dt_print(DT_DEBUG_ALWAYS, "[halide] unknown target '%s'", name);
  return NULL;
}

// the other backends keep the device that Halide chooses
typedef struct _choice_t
{
  const struct halide_device_interface_t *(*api)(void);
  GPtrArray *(*list)(void);
  void (*use)(const dt_halide_device_t *device);
} _choice_t;

static const _choice_t _choices[] = {
#ifdef DT_HALIDE_OPENCL
  { halide_opencl_device_interface, dt_halide_opencl_devices, dt_halide_opencl_use },
#endif
#ifdef DT_HALIDE_VULKAN
  { halide_vulkan_device_interface, dt_halide_vulkan_devices, dt_halide_vulkan_use },
#endif
  { NULL }
};

static const _choice_t *_choice(const dt_halide_backend_t *backend)
{
  for(const _choice_t *c = _choices; c->api; c++)
    if(c->api == backend->device) return c;
  return NULL;
}

const dt_halide_backend_t *dt_halide_init(const char *name)
{
  const dt_halide_backend_t *const cpu = &_backends[0];
  const dt_halide_backend_t *const backend = dt_halide_backend(name);
  if(!backend || !dt_halide_on_device(backend)) return cpu;

  const char *const wanted = dt_conf_get_string_const("gpu_device");
  const _choice_t *const choice = _choice(backend);
  if(!choice)
  {
    if(*wanted)
      dt_print(DT_DEBUG_ALWAYS, "[halide] can't choose a device for %s, using its default", backend->name);
    return backend;
  }

  GPtrArray *const devices = choice->list();
  const dt_halide_device_t *const device = dt_halide_devices_select(devices, wanted);
  dt_halide_devices_print(devices, device, wanted);
  if(device)
    choice->use(device);
  else
    dt_print(DT_DEBUG_ALWAYS, "[halide] no GPU found for %s, processing on the CPU", backend->name);
  g_ptr_array_free(devices, TRUE);
  return device ? backend : cpu;
}

GPtrArray *dt_halide_device_names(const char *backend_name)
{
  const dt_halide_backend_t *const backend = dt_halide_backend(backend_name);
  const _choice_t *const choice = backend ? _choice(backend) : NULL;
  if(!choice) return NULL;
  GPtrArray *const devices = choice->list();
  GPtrArray *const names = g_ptr_array_new_with_free_func(g_free);
  for(guint i = 0; i < devices->len; i++)
    g_ptr_array_add(names, g_strdup(((const dt_halide_device_t *)g_ptr_array_index(devices, i))->name));
  g_ptr_array_free(devices, TRUE);
  return names;
}

#ifdef DT_HALIDE_VULKAN
// Halide 23 exports these hooks from the AOT Vulkan runtime
extern bool halide_vulkan_is_initialized(void);
extern int halide_vulkan_release_unused_device_allocations(void *user_context);
#endif

void dt_halide_release_unused(void)
{
#ifdef DT_HALIDE_VULKAN
  if(!halide_vulkan_is_initialized()) return;
  dt_times_t start;
  dt_get_perf_times(&start);
  const int err = halide_vulkan_release_unused_device_allocations(NULL);
  dt_show_times_f(&start, "[halide]", "collected unused Vulkan allocations (status %d)", err);
#endif
}

// all views and exports share the device pool. Collect off the GUI thread
// after a quiet interval, preserving allocations still held by the renderer
G_LOCK_DEFINE_STATIC(pool);
static guint _renders, _timer;
static gint64 _idle_since;
enum { IDLE_SECONDS = 2 };

static int32_t _collect(dt_job_t *job)
{
  G_LOCK(pool);
  if(!_renders && !_timer) dt_halide_release_unused();
  G_UNLOCK(pool);
  return 0;
}

static gboolean _idle(gpointer data)
{
  G_LOCK(pool);
  const gboolean idle = !_renders && g_get_monotonic_time() - _idle_since >= IDLE_SECONDS * G_USEC_PER_SEC;
  if(idle) _timer = 0;
  G_UNLOCK(pool);
  if(!idle) return G_SOURCE_CONTINUE;

  dt_job_t *const job = dt_control_job_create(_collect, "release unused device memory");
  if(job) dt_control_add_job(DT_JOB_QUEUE_SYSTEM_BG, job);
  return G_SOURCE_REMOVE;
}

gboolean dt_halide_render_begin(const dt_halide_backend_t *backend, const gboolean exporting)
{
#ifdef DT_HALIDE_VULKAN
  if(backend->device != halide_vulkan_device_interface) return FALSE;
  G_LOCK(pool);
  // a full-size export can start before the editor's idle collection
  if(!_renders && exporting && darktable.gui) dt_halide_release_unused();
  _renders++;
  G_UNLOCK(pool);
  return TRUE;
#else
  return FALSE;
#endif
}

void dt_halide_render_end(const gboolean exported)
{
  G_LOCK(pool);
  _renders--;
  // the next image can need an entirely different set of allocation sizes
  if(!_renders && exported)
    dt_halide_release_unused();
  else if(!_renders && darktable.gui)
  {
    _idle_since = g_get_monotonic_time();
    if(!_timer) _timer = g_timeout_add_seconds(IDLE_SECONDS, _idle, NULL);
  }
  G_UNLOCK(pool);
}

void dt_halide_cleanup(void)
{
  g_clear_handle_id(&_timer, g_source_remove);
  // release shared contexts after all pipes finish, while the drivers are still loaded
  for(size_t i = 0; i < G_N_ELEMENTS(_backends); i++)
    if(_backends[i].device) halide_device_release(NULL, _backends[i].device());
#ifdef DT_HALIDE_OPENCL
  dt_halide_opencl_cleanup();
#endif
  halide_shutdown_thread_pool();
}

const char *dt_halide_name(const dt_halide_backend_t *backend)
{
  return backend->name;
}

gboolean dt_halide_on_device(const dt_halide_backend_t *backend)
{
  return backend->device != NULL;
}

void dt_halide_bind_channels(dt_halide_buffer_t *image, const dt_iop_roi_t *roi,
                             void *host, int channels)
{
  *image = (dt_halide_buffer_t){
    .refs = 1,
    .buffer = { .host = host, .type = { .code = halide_type_float, .bits = 32 },
                .dimensions = 3, .dim = image->shape },
    .shape = { { roi->x, roi->width, channels, 0 }, { roi->y, roi->height, channels * roi->width, 0 },
               { 0, channels, 1, 0 } }
  };
}

void dt_halide_bind(dt_halide_buffer_t *image, const dt_iop_roi_t *roi, void *host)
{
  dt_halide_bind_channels(image, roi, host, 4);
}

void dt_halide_bind_image(dt_halide_buffer_t *image, const dt_iop_roi_t *roi, void *host,
                          const dt_iop_buffer_dsc_t *format)
{
  dt_halide_bind_channels(image, roi, host, format->channels);
  if(format->datatype == TYPE_UINT16)
    image->buffer.type = (struct halide_type_t){ .code = halide_type_uint, .bits = 16 };
}

void dt_halide_bind_array(dt_halide_buffer_t *array, void *values, const halide_type_code_t code,
                          const int dimensions, const int *extents)
{
  *array = (dt_halide_buffer_t){
    .refs = 1,
    .buffer = { .host = values, .type = { .code = code, .bits = 32 },
                .dimensions = dimensions, .dim = array->shape }
  };
  int stride = 1;
  for(int i = 0; i < dimensions; i++)
  {
    array->shape[i] = (halide_dimension_t){ 0, extents[i], stride, 0 };
    stride *= extents[i];
  }
}

dt_halide_buffer_t *dt_halide_ref(dt_halide_buffer_t *image)
{
  image->refs++;
  return image;
}

void dt_halide_free(dt_halide_buffer_t *image)
{
  if(!image || --image->refs) return;
  halide_device_free(NULL, &image->buffer);
  g_clear_pointer(&image->published, g_bytes_unref);
  dt_free_align(image->storage);
  g_free(image);
}

dt_halide_buffer_t *dt_halide_wrap(const dt_iop_roi_t *roi, void *host,
                                   const dt_iop_buffer_dsc_t *format)
{
  dt_halide_buffer_t *const image = g_new(dt_halide_buffer_t, 1);
  dt_halide_bind_image(image, roi, host, format);
  dt_halide_host_written(image);
  return image;
}

dt_halide_buffer_t *dt_halide_table(const float *values, int length)
{
  dt_halide_buffer_t *const table = g_new(dt_halide_buffer_t, 1);
  dt_halide_bind_array(table, (void *)values, halide_type_float, 1, &length);
  dt_halide_host_written(table);
  return table;
}

dt_halide_buffer_t *dt_halide_bind_table(GSList **bindings, const float *values, int length)
{
  for(const GSList *l = *bindings; l; l = l->next)
  {
    dt_halide_buffer_t *const table = l->data;
    if(table->buffer.host != (const uint8_t *)values || table->shape[0].extent != length) continue;
    if(table->storage)
    {
      if(memcmp(table->storage, values, sizeof(float) * length))
        dt_halide_host_written(table);
      g_clear_pointer(&table->storage, dt_free_align_ptr);
    }
    return table;
  }
  dt_halide_buffer_t *const table = dt_halide_table(values, length);
  *bindings = g_slist_prepend(*bindings, table);
  return table;
}

void dt_halide_clear_tables(GSList **bindings)
{
  g_slist_free_full(g_steal_pointer(bindings), (GDestroyNotify)dt_halide_free);
}

dt_halide_buffer_t *dt_halide_coefficients(const dt_halide_call_t *call, const float *values, int length)
{
  dt_halide_arguments_t *const args = call->arguments;
  if(!args) return dt_halide_table(values, length);

  if(!args->values) args->values = g_ptr_array_new_with_free_func((GDestroyNotify)dt_halide_free);
  if(args->used == args->values->len) g_ptr_array_add(args->values, NULL);
  const guint index = args->used++;
  dt_halide_buffer_t *const prev = g_ptr_array_index(args->values, index);
  const size_t bytes = sizeof(float) * length;
  if(prev && prev->shape[0].extent == length && !memcmp(values, prev->storage, bytes))
    return dt_halide_ref(prev);

  float *const copy = dt_alloc_align_float(length);
  if(!copy) return dt_halide_table(values, length);
  memcpy(copy, values, bytes);
  dt_halide_buffer_t *const next = dt_halide_table(copy, length);
  next->storage = copy;
  dt_halide_free(prev);
  g_ptr_array_index(args->values, index) = next;
  return dt_halide_ref(next);
}

void dt_halide_release_device(dt_halide_buffer_t *input)
{
  if(input && input->buffer.device)
  {
    halide_device_free(NULL, &input->buffer);
    dt_halide_host_written(input);
  }
}

static size_t _image_bytes(const halide_buffer_t *b)
{
  return (size_t)b->dim[1].stride * b->dim[1].extent * (b->type.bits / 8);
}

GBytes *dt_halide_publish(dt_halide_buffer_t *image)
{
  if(!image->published)
  {
    // the worker can recycle storage only until it has been published
    float *const data = g_steal_pointer(&image->storage);
    image->published = g_bytes_new_with_free_func(data, _image_bytes(&image->buffer), dt_free_align_ptr, data);
  }
  return g_bytes_ref(image->published);
}

dt_halide_buffer_t *dt_halide_alloc_image(const dt_halide_backend_t *backend, const dt_iop_roi_t *roi,
                                         const dt_iop_buffer_dsc_t *format)
{
  dt_halide_buffer_t *const image = g_new(dt_halide_buffer_t, 1);
  dt_halide_bind_image(image, roi, NULL, format);
  // a buffer without host or device storage is a bounds query in the AOT ABI
  if(dt_halide_on_device(backend))
  {
    if(!halide_device_malloc(NULL, &image->buffer, backend->device())) return image;
  }
  else
  {
    image->storage = dt_alloc_aligned(_image_bytes(&image->buffer));
    image->buffer.host = (uint8_t *)image->storage;
    if(image->storage) return image;
  }
  g_free(image);
  return NULL;
}

dt_halide_buffer_t *dt_halide_alloc_channels(const dt_halide_backend_t *backend,
                                             const dt_iop_roi_t *roi, const int channels)
{
  const dt_iop_buffer_dsc_t format = { .channels = channels, .datatype = TYPE_FLOAT };
  return dt_halide_alloc_image(backend, roi, &format);
}

dt_halide_buffer_t *dt_halide_alloc(const dt_halide_backend_t *backend, const dt_iop_roi_t *roi)
{
  return dt_halide_alloc_channels(backend, roi, 4);
}

void *dt_halide_host(dt_halide_buffer_t *image)
{
  halide_buffer_t *const b = &image->buffer;
  if(!b->host)
  {
    image->storage = dt_alloc_aligned(_image_bytes(b));
    if(!image->storage) return NULL;
    b->host = (uint8_t *)image->storage;
  }
  if((b->flags & halide_buffer_flag_device_dirty) && halide_copy_to_host(NULL, b)) return NULL;
  return b->host;
}

int dt_halide_download(const dt_halide_buffer_t *image, void *host)
{
  halide_buffer_t view = image->buffer;
  if(!(view.flags & halide_buffer_flag_device_dirty))
  {
    memcpy(host, view.host, _image_bytes(&view));
    return 0;
  }
  view.host = host;
  return halide_copy_to_host(NULL, &view);
}
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
