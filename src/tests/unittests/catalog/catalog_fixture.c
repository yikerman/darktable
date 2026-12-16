/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    darktable is free software: you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation, either version 3 of the License, or
    (at your option) any later version.

    darktable is distributed in the hope that it will be useful,
    but WITHOUT ANY WARRANTY; without even the implied warranty of
    MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
    GNU General Public License for more details.

    You should have received a copy of the GNU General Public License
    along with darktable.  If not, see <http://www.gnu.org/licenses/>.
*/

#include "catalog_fixture.h"
#include "common/database.h"
#include "common/debug.h"
#include "common/film.h"
#include "common/image.h"
#include "develop/develop.h"

#include <glib/gstdio.h>

static const char *_images[] = { "mire1.cr2", "hlrecovery.arw", "bayer4.crw", NULL };
static gchar *_tmpdir = NULL;

#ifdef HAVE_OPENCL
// the legacy executor tests need a real device operation with a known
// gain. Equal white balance coefficients multiply all three color channels
static int _gain_kernel = -1;
int dt_test_gain_cl(dt_iop_module_t *self, dt_dev_pixelpipe_iop_t *piece,
                    cl_mem input, cl_mem output, const dt_iop_roi_t *in, const dt_iop_roi_t *out)
{
  g_assert(piece->linear.offset == 0.f);
  const int devid = piece->pipe->devid;
  const float gain = piece->linear.scale;
  dt_aligned_pixel_t rgb = { gain, gain, gain, 1.f };
  const cl_mem coeffs = dt_opencl_copy_host_to_device_constant(devid, sizeof(rgb), rgb);
  if(!coeffs) return CL_MEM_OBJECT_ALLOCATION_FAILURE;
  const cl_mem xtrans = NULL;
  const int err = dt_opencl_enqueue_kernel_2d_args(devid, _gain_kernel, in->width, in->height,
    CLARG(input), CLARG(output), CLARG(in->width), CLARG(in->height),
    CLARG(coeffs), CLARGINT(0), CLARG(xtrans));
  dt_opencl_release_mem_object(coeffs);
  return err;
}
#endif

int dt_test_catalog_init(const gboolean opencl)
{
  _tmpdir = g_dir_make_tmp("dt-catalog-test-XXXXXX", NULL);
  if(!_tmpdir) return -1;

  // the build tree layout, passed by CMake: the test binary is not next to
  // darktable's data and modules
  char *argv[] = { "darktable-test",
                   "--library", ":memory:",
                   "--configdir", _tmpdir,
                   "--cachedir", _tmpdir,
                   "--datadir", DT_TEST_DATADIR,
                   "--moduledir", DT_TEST_MODULEDIR,
                   "--conf", "opencl=TRUE",
                   "--conf", "opencl_device_priority=+*/+*/+*/*/*",
                   "--conf", "write_sidecar_files=never",
                   opencl ? NULL : "--disable-opencl",
                   NULL };
  const int argc = g_strv_length(argv);
  if(dt_init(argc, argv, FALSE, FALSE, NULL)) return -1;
#ifdef HAVE_OPENCL
  if(opencl) _gain_kernel = dt_opencl_create_kernel(2, "whitebalance_4f");
#endif

  dt_film_t film;
  dt_film_init(&film);
  const dt_filmid_t filmid = dt_film_new(&film, DT_TEST_IMAGES);
  dt_film_cleanup(&film);
  if(!dt_is_valid_filmid(filmid)) return -1;

  for(int i = 0; _images[i]; i++)
  {
    gchar *path = g_build_filename(DT_TEST_IMAGES, _images[i], NULL);
    const dt_imgid_t imgid = dt_image_import(filmid, path, TRUE, FALSE);
    g_free(path);
    if(!dt_is_valid_imgid(imgid)) return -1;
  }
  return 0;
}

void dt_test_catalog_create_nodes(dt_dev_pixelpipe_t *pipe, dt_develop_t *dev)
{
  dt_dev_clear_document(dev);
  for(GList *n = dev->iop; n; n = n->next)
    dt_dev_publish_edit(dev, n->data);
  dt_dev_pixelpipe_create_nodes(pipe, dev);
}

int dt_test_catalog_setup(void **state)
{
  return dt_test_catalog_init(FALSE);
}

static void _rm_rf(const char *path)
{
  GDir *d = g_dir_open(path, 0, NULL);
  if(d)
  {
    const char *name;
    while((name = g_dir_read_name(d)))
    {
      gchar *full = g_build_filename(path, name, NULL);
      if(g_file_test(full, G_FILE_TEST_IS_DIR)
         && !g_file_test(full, G_FILE_TEST_IS_SYMLINK))
        _rm_rf(full);
      else
        g_remove(full);
      g_free(full);
    }
    g_dir_close(d);
  }
  g_rmdir(path);
}

int dt_test_catalog_teardown(void **state)
{
#ifdef HAVE_OPENCL
  dt_opencl_free_kernel(_gain_kernel);
#endif
  dt_cleanup();
  if(_tmpdir)
  {
    // configdir and cachedir hold darktablerc, data.db and mipmap folders
    _rm_rf(_tmpdir);
    const int rc = g_file_test(_tmpdir, G_FILE_TEST_EXISTS) ? -1 : 0;
    g_free(_tmpdir);
    _tmpdir = NULL;
    return rc;
  }
  return 0;
}

dt_imgid_t dt_test_catalog_image(const char *filename)
{
  dt_imgid_t imgid = NO_IMGID;
  sqlite3_stmt *stmt;
  DT_DEBUG_SQLITE3_PREPARE_V2(dt_database_get(darktable.db),
                              "SELECT id FROM main.images WHERE filename = ?1 AND version = 0",
                              -1, &stmt, NULL);
  DT_DEBUG_SQLITE3_BIND_TEXT(stmt, 1, filename, -1, SQLITE_TRANSIENT);
  if(sqlite3_step(stmt) == SQLITE_ROW)
    imgid = sqlite3_column_int(stmt, 0);
  sqlite3_finalize(stmt);
  return imgid;
}
