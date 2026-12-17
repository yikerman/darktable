/*
    This file is part of darktable,
    Copyright (C) 2009-2026 darktable developers.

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

#include "colorspace.h"
#include "color_conversion.h"
#include "common.h"

kernel void
invert_1f(read_only image2d_t in, write_only image2d_t out, const int width, const int height, global float *color,
          const unsigned int filters, const int rx, const int ry)
{
  const int x = get_global_id(0);
  const int y = get_global_id(1);
  if(x >= width || y >= height) return;
  const float pixel = Areadsingle(in, x, y);
  const float inv_pixel = color[FC(ry+y, rx+x, filters)] - pixel;

  write_imagef (out, (int2)(x, y), (float4)(clipf(inv_pixel), 0.0f, 0.0f, 0.0f));
}

kernel void
invert_4f(read_only image2d_t in, write_only image2d_t out, const int width, const int height, global float *color,
                const unsigned int filters, const int rx, const int ry)
{
  const int x = get_global_id(0);
  const int y = get_global_id(1);
  if(x >= width || y >= height) return;
  float4 pixel = Areadpixel(in, x, y);
  pixel.x = color[0] - pixel.x;
  pixel.y = color[1] - pixel.y;
  pixel.z = color[2] - pixel.z;
  pixel.xyz = clip4(pixel).xyz;

  write_imagef (out, (int2)(x, y), pixel);
}

kernel void
whitebalance_1f(read_only image2d_t in, write_only image2d_t out, const int width, const int height, global float *coeffs,
    const unsigned int filters, global const unsigned char (*const xtrans)[6])
{
  const int x = get_global_id(0);
  const int y = get_global_id(1);
  if(x >= width || y >= height) return;
  float pixel = Areadsingle(in, x, y);
  write_imagef(out, (int2)(x, y), pixel * coeffs[FC(y, x, filters)]);
}

kernel void
whitebalance_1f_xtrans(read_only image2d_t in, write_only image2d_t out, const int width, const int height, global float *coeffs,
    const unsigned int filters, global const unsigned char (*const xtrans)[6])
{
  const int x = get_global_id(0);
  const int y = get_global_id(1);
  if(x >= width || y >= height) return;
  float pixel = Areadsingle(in, x, y);
  write_imagef(out, (int2)(x, y), pixel * coeffs[FCxtrans(y, x, xtrans)]);
}


kernel void
whitebalance_4f(read_only image2d_t in, write_only image2d_t out, const int width, const int height, global float *coeffs,
    const unsigned int filters, global const unsigned char (*const xtrans)[6])
{
  const int x = get_global_id(0);
  const int y = get_global_id(1);
  if(x >= width || y >= height) return;
  float4 pixel = Areadpixel(in, x, y);
  write_imagef (out, (int2)(x, y), (float4)(pixel.x * coeffs[0], pixel.y * coeffs[1], pixel.z * coeffs[2], pixel.w));
}

void
mul_mat_vec_2(const float4 m, const float2 *p, float2 *o)
{
  (*o).x = (*p).x*m.x + (*p).y*m.y;
  (*o).y = (*p).x*m.z + (*p).y*m.w;
}

void
backtransform(float2 *p, float2 *o, const float4 m, const float2 t)
{
  (*p).y /= (1.0f + (*p).x*t.x);
  (*p).x /= (1.0f + (*p).y*t.y);
  mul_mat_vec_2(m, p, o);
}

void
keystone_backtransform(float2 *i, const float4 k_space, const float2 ka, const float4 ma, const float2 mb)
{
  float xx = (*i).x - k_space.x;
  float yy = (*i).y - k_space.y;

  /*float u = ka.x-kb.x+kc.x-kd.x;
  float v = ka.x-kb.x;
  float w = ka.x-kd.x;
  float z = ka.x;
  //(*i).x = (xx/k_space.z)*(yy/k_space.w)*(ka.x-kb.x+kc.x-kd.x) - (xx/k_space.z)*(ka.x-kb.x) - (yy/k_space.w)*(ka.x-kd.x) + ka.x + k_space.x;
  (*i).x = (xx/k_space.z)*(yy/k_space.w)*u - (xx/k_space.z)*v - (yy/k_space.w)*w + z + k_space.x;
  u = ka.y-kb.y+kc.y-kd.y;
  v = ka.y-kb.y;
  w = ka.y-kd.y;
  z = ka.y;
  //(*i).y = (xx/k_space.z)*(yy/k_space.w)*(ka.y-kb.y+kc.y-kd.y) - (xx/k_space.z)*(ka.y-kb.y) - (yy/k_space.w)*(ka.y-kd.y) + ka.y + k_space.y;
  (*i).y = (xx/k_space.z)*(yy/k_space.w)*u - (xx/k_space.z)*v - (yy/k_space.w)*w + z + k_space.y;*/
  float div = ((ma.z*xx-ma.x*yy)*mb.y+(ma.y*yy-ma.w*xx)*mb.x+ma.x*ma.w-ma.y*ma.z);

  (*i).x = (ma.w*xx-ma.y*yy)/div + ka.x;
  (*i).y =-(ma.z*xx-ma.x*yy)/div + ka.y;
}


float
interpolation_func_bicubic(float t)
{
  float r;
  t = fabs(t);

  r = (t >= 2.0f) ? 0.0f : ((t > 1.0f) ? (0.5f*(t*(-t*t + 5.0f*t - 8.0f) + 4.0f)) : (0.5f*(t*(3.0f*t*t - 5.0f*t) + 2.0f)));

  return r;
}

#define DT_LANCZOS_EPSILON (1e-9f)

#if 0
float
interpolation_func_lanczos(float width, float t)
{
  float ta = fabs(t);

  float r = (ta > width) ? 0.0f : ((ta < DT_LANCZOS_EPSILON) ? 1.0f : width*native_sin(M_PI_F*t)*native_sin(M_PI_F*t/width)/(M_PI_F*M_PI_F*t*t));

  return r;
}
#else
float
sinf_fast(float t)
{
  /***** if you change this function, you must also change the copy in src/common/math.h *****/
  const float a = 0x1.9f02f4p-2f; // 4.0f/(M_PI_F*M_PI_F);
  const float p = 0.225f;

  const float s = (a*t)*(M_PI_F - fabs(t));
  return s * (p * (fabs(s) - 1.0f) + 1.0f);
}

float
interpolation_func_lanczos(float width, float t)
{
  /* Compute a value for sinf(pi.t) in [-pi pi] for which the value will be
   * correct */
  int a = (int)t;
  float r = t - (float)a;

  // Compute the correct sign for sinf(pi.r)
  union { float f; unsigned int i; } sign;
  sign.i = ((a&1)<<31) | 0x3f800000;

  return fp32_div(DT_LANCZOS_EPSILON + width*sign.f*sinf_fast(M_PI_F*r)*sinf_fast(fp32_div(M_PI_F*t,width)), DT_LANCZOS_EPSILON + M_PI_F*M_PI_F*t*t);
}
#endif


// keep in sync with the defines in src/common/interpolation.c. The maketaps
// functions write taps in groups of 4, so the 6 lanczos3 taps need 8 floats
#define MAX_HALF_FILTER_WIDTH 3
#define MAX_KERNEL_REQ ((2 * (MAX_HALF_FILTER_WIDTH) + 3) & (~3))

float compute_upsampling_taps(const int itor_mode, const int itor_width, float *taps, float tt);

// one output pixel as dt_interpolation_compute_pixel4c() does on the CPU: separable taps from
// compute_upsampling_taps(), horizontal sum first, then vertical, mirrored borders, zero outside
static inline float4 _interpolation_pixel4(read_only image2d_t in,
                                           const float px,
                                           const float py,
                                           const int in_width,
                                           const int in_height,
                                           const int itype,
                                           const int iwidth)
{
  const int ix = (int)floor(px);
  const int iy = (int)floor(py);

  if(ix < -1 || iy < -1 || ix >= in_width || iy >= in_height)
    return (float4)0.0f;

  float kh[MAX_KERNEL_REQ], kv[MAX_KERNEL_REQ];
  const float normh = compute_upsampling_taps(itype, iwidth, kh, px);
  const float normv = compute_upsampling_taps(itype, iwidth, kv, py);

  const int fx = ix - iwidth + 1;
  const int fy = iy - iwidth + 1;

  float4 pixel = (float4)0.0f;
  for(int i = 0; i < 2 * iwidth; i++)
  {
    const int yy = clip_mirror(fy + i, in_height - 1);
    float4 h = (float4)0.0f;
    for(int j = 0; j < 2 * iwidth; j++)
      h += kh[j] * readpixel(in, clip_mirror(fx + j, in_width - 1), yy);
    pixel += kv[i] * h;
  }

  return pixel * dtcl_recip(normh * normv);
}

// rotate pixels: one output pixel at the back transformed position
kernel void
rotatepixels(read_only image2d_t in,
             write_only image2d_t out,
             const int width,
             const int height,
             const int in_width,
             const int in_height,
             const int2 roi_out,
             const int2 roi_in,
             const float4 m,
             const float2 center,
             const int itype,
             const int iwidth)
{
  const int x = get_global_id(0);
  const int y = get_global_id(1);
  if(x >= width || y >= height) return;

  const float pix = roi_out.x + x;
  const float piy = roi_out.y + y;
  const float px = pix * m.x + piy * m.y + center.x - roi_in.x;
  const float py = pix * m.z + piy * m.w + center.y - roi_in.y;

  write_imagef(out, (int2)(x, y), _interpolation_pixel4(in, px, py, in_width, in_height, itype, iwidth));
}

// scale pixels: one output pixel at ((x, y) + shift) * scale - offset of the
// input, see _sampling_grid() in src/iop/scalepixels.c
kernel void
scalepixels(read_only image2d_t in,
            write_only image2d_t out,
            const int width,
            const int height,
            const int in_width,
            const int in_height,
            const float2 scale,
            const int2 shift,
            const float2 offset,
            const int itype,
            const int iwidth)
{
  const int x = get_global_id(0);
  const int y = get_global_id(1);
  if(x >= width || y >= height) return;

  const float px = (x + shift.x) * scale.x - offset.x;
  const float py = (y + shift.y) * scale.y - offset.y;

  write_imagef(out, (int2)(x, y), _interpolation_pixel4(in, px, py, in_width, in_height, itype, iwidth));
}

/* kernel for clip&rotate: bilinear interpolation */
__kernel void
clip_rotate_bilinear(read_only image2d_t in, write_only image2d_t out, const int width, const int height,
            const int in_width, const int in_height,
            const int2 roi_in, const float2 roi_out, const float scale_in, const float scale_out,
            const int flip, const float2 t, const float2 k, const float4 mat,
            const float4 k_space, const float2 ka, const float4 ma, const float2 mb)
{
  const int x = get_global_id(0);
  const int y = get_global_id(1);

  if(x >= width || y >= height) return;

  float2 pi, po;

  pi.x = roi_out.x + x + 0.5f;
  pi.y = roi_out.y + y + 0.5f;

  pi.x -= flip ? t.y * scale_out : t.x * scale_out;
  pi.y -= flip ? t.x * scale_out : t.y * scale_out;

  pi /= scale_out;
  backtransform(&pi, &po, mat, k);
  po *= scale_in;

  po.x += t.x * scale_in;
  po.y += t.y * scale_in;

  if (k_space.z > 0.0f) keystone_backtransform(&po,k_space,ka,ma,mb);

  po.x -= roi_in.x + 0.5f;
  po.y -= roi_in.y + 0.5f;

  const int ii = (int)po.x;
  const int jj = (int)po.y;

  float4 o = (ii >=0 && jj >= 0 && ii < in_width && jj < in_height) ? read_imagef(in, samplerf, po) : (float4)0.0f;

  write_ipixel(out, (int2)(x, y), o);
}



/* kernel for clip&rotate: bicubic interpolation */
__kernel void
clip_rotate_bicubic(read_only image2d_t in,
                    write_only image2d_t out,
                    const int width,
                    const int height,
                    const int in_width,
                    const int in_height,
                    const int2 roi_in,
                    const float2 roi_out,
                    const float scale_in,
                    const float scale_out,
                    const int flip,
                    const float2 t,
                    const float2 k,
                    const float4 mat,
                    const float4 k_space,
                    const float2 ka,
                    const float4 ma,
                    const float2 mb)
{
  const int x = get_global_id(0);
  const int y = get_global_id(1);

  const int kwidth = 2;

  if(x >= width || y >= height) return;

  float2 pi, po;

  pi.x = roi_out.x + x + 0.5f;
  pi.y = roi_out.y + y + 0.5f;

  pi.x -= flip ? t.y * scale_out : t.x * scale_out;
  pi.y -= flip ? t.x * scale_out : t.y * scale_out;

  pi /= scale_out;
  backtransform(&pi, &po, mat, k);
  po *= scale_in;

  po.x += t.x * scale_in;
  po.y += t.y * scale_in;

  if (k_space.z > 0.0f) keystone_backtransform(&po,k_space,ka,ma,mb);

  po.x -= roi_in.x + 0.5f;
  po.y -= roi_in.y + 0.5f;

  int tx = po.x;
  int ty = po.y;

  float4 pixel = (float4)0.0f;
  float weight = 0.0f;

  for(int jj = 1 - kwidth; jj <= kwidth; jj++)
    for(int ii= 1 - kwidth; ii <= kwidth; ii++)
  {
    const int i = tx + ii;
    const int j = ty + jj;

    float wx = interpolation_func_bicubic((float)i - po.x);
    float wy = interpolation_func_bicubic((float)j - po.y);
    float w = wx * wy;

    pixel += Areadpixel(in, clip_mirror(i, in_width-1), clip_mirror(j, in_height-1)) * (float4)w;
    weight += w;
  }

  pixel = (tx >= 0 && ty >= 0 && tx < in_width && ty < in_height) ? pixel / weight : (float4)0.0f;

  write_ipixel(out, (int2)(x, y), pixel);
}


/* kernel for clip&rotate: lanczos2 interpolation */
__kernel void
clip_rotate_lanczos2(read_only image2d_t in, write_only image2d_t out, const int width, const int height,
            const int in_width, const int in_height,
            const int2 roi_in, const float2 roi_out, const float scale_in, const float scale_out,
            const int flip, const float2 t, const float2 k, const float4 mat,
            const float4 k_space, const float2 ka, const float4 ma, const float2 mb)
{
  const int x = get_global_id(0);
  const int y = get_global_id(1);

  const int kwidth = 2;

  if(x >= width || y >= height) return;

  float2 pi, po;

  pi.x = roi_out.x + x + 0.5f;
  pi.y = roi_out.y + y + 0.5f;

  pi.x -= flip ? t.y * scale_out : t.x * scale_out;
  pi.y -= flip ? t.x * scale_out : t.y * scale_out;

  pi /= scale_out;
  backtransform(&pi, &po, mat, k);
  po *= scale_in;

  po.x += t.x * scale_in;
  po.y += t.y * scale_in;

  if (k_space.z > 0.0f) keystone_backtransform(&po,k_space,ka,ma,mb);

  po.x -= roi_in.x + 0.5f;
  po.y -= roi_in.y + 0.5f;

  int tx = po.x;
  int ty = po.y;

  float4 pixel = (float4)0.0f;
  float weight = 0.0f;

  for(int jj = 1 - kwidth; jj <= kwidth; jj++)
    for(int ii= 1 - kwidth; ii <= kwidth; ii++)
  {
    const int i = tx + ii;
    const int j = ty + jj;

    float wx = interpolation_func_lanczos(2, (float)i - po.x);
    float wy = interpolation_func_lanczos(2, (float)j - po.y);
    float w = wx * wy;

    pixel += Areadpixel(in, clip_mirror(i, in_width-1), clip_mirror(j, in_height-1)) * (float4)w;
    weight += w;
  }

  pixel = (tx >= 0 && ty >= 0 && tx < in_width && ty < in_height) ? pixel / weight : (float4)0.0f;

  write_ipixel(out, (int2)(x, y), pixel);
}



/* kernel for clip&rotate: lanczos3 interpolation */
__kernel void
clip_rotate_lanczos3(read_only image2d_t in, write_only image2d_t out, const int width, const int height,
            const int in_width, const int in_height,
            const int2 roi_in, const float2 roi_out, const float scale_in, const float scale_out,
            const int flip, const float2 t, const float2 k, const float4 mat,
            const float4 k_space, const float2 ka, const float4 ma, const float2 mb)
{
  const int x = get_global_id(0);
  const int y = get_global_id(1);

  const int kwidth = 3;

  if(x >= width || y >= height) return;

  float2 pi, po;

  pi.x = roi_out.x + x + 0.5f;
  pi.y = roi_out.y + y + 0.5f;

  pi.x -= flip ? t.y * scale_out : t.x * scale_out;
  pi.y -= flip ? t.x * scale_out : t.y * scale_out;

  pi /= scale_out;
  backtransform(&pi, &po, mat, k);
  po *= scale_in;

  po.x += t.x * scale_in;
  po.y += t.y * scale_in;

  if (k_space.z > 0.0f) keystone_backtransform(&po,k_space,ka,ma,mb);

  po.x -= roi_in.x + 0.5f;
  po.y -= roi_in.y + 0.5f;

  int tx = (int)po.x;
  int ty = (int)po.y;

  float4 pixel = (float4)0.0f;
  float weight = 0.0f;

  for(int jj = 1 - kwidth; jj <= kwidth; jj++)
    for(int ii= 1 - kwidth; ii <= kwidth; ii++)
  {
    const int i = tx + ii;
    const int j = ty + jj;

    float wx = interpolation_func_lanczos(3, (float)i - po.x);
    float wy = interpolation_func_lanczos(3, (float)j - po.y);
    float w = wx * wy;

    pixel += Areadpixel(in, clip_mirror(i, in_width-1), clip_mirror(j, in_height-1)) * (float4)w;
    weight += w;
  }

  pixel = (tx >= 0 && ty >= 0 && tx < in_width && ty < in_height) ? pixel / weight : (float4)0.0f;

  write_ipixel(out, (int2)(x, y), pixel);
}

float maketaps_bilinear(float *taps,
                        const int num_taps,
                        const float width,
                        const float first_tap,
                        const float interval)
{
  float iter[4];
  float vt[4];
  for(int c = 0; c < 4; c++)
    iter[c] = 4.0f * interval;
  for(int c = 0; c < 4; c++)
    vt[c] = first_tap + (float)c * interval;

  const int runs = (num_taps + 3) / 4;

  for(int i = 0; i < runs; i++)
  {
    for(int c = 0; c < 4; c++)
      taps[4*i + c] = 1.0f - (vt[c] < 0.0f ? -vt[c] : vt[c]);
    // prepare next iteration
    for(int c = 0; c < 4; c++)
      vt[c] += iter[c];
  }
  return 1.0f; //kernel norm is 1.0f by construction
}

float maketaps_bicubic(float *taps,
                       const int num_taps,
                       const float width,
                       const float first_tap,
                       const float interval)
{
  float iter[4];
  float vt[4];
  for(int c = 0; c < 4; c++)
    iter[c] = 4.0f * interval;
  for(int c = 0; c < 4; c++)
    vt[c] = first_tap + (float)c * interval;

  const int runs = (num_taps + 3) / 4;

  for(int i = 0; i < runs; i++)
  {
    // compute and store the values for the current four taps
    float vt_abs[4];
    float t2[4];   // tap-squared
    for(int c = 0; c < 4; c++)
    {
      vt_abs[c] = vt[c] < 0.0f ? -vt[c] : vt[c];
      t2[c] = vt[c] * vt[c];
    }
    float t5[4];
    float mt2_add_t5_sub_8[4];
    for(int c = 0; c < 4; c++)
    {
      t5[c] = 5.0f * vt_abs[c];
      mt2_add_t5_sub_8[c] = t5[c] - 8.0f - t2[c];
    }
    float b[4];
    float r12[4];
    for(int c = 0; c < 4; c++)
    {
      b[c] = vt_abs[c] * mt2_add_t5_sub_8[c] + 4.0f;
      r12[c] = b[c] * 0.5f; // the value for 1 < t < 2
    }
    float t23[4];
    float e[4];
    float r01[4];
    for(int c = 0; c < 4; c++)
    {
      t23[c] = 3.0f * t2[c] - t5[c];
      e[c] = t23[c] * vt_abs[c] + 2.0f;
      r01[c] = e[c] * 0.5f;
    }
    // combine the values depending on whether abs(tap) is less than one or not
    for(int c = 0; c < 4; c++)
    {
      taps[4*i + c] = vt_abs[c] <= 1.0f ? r01[c] : r12[c];
    }
    // prepare next iteration
    for(int c = 0; c < 4; c++)
      vt[c] += iter[c];
  }
  return 1.0f; //kernel norm is 1.0f by construction
}

void vector_sin(const float *arg, float *sine)
{
  const float a = 0x1.9f02f4p-2f; //4.0f / (M_PI_F * M_PI_F);
  float abs_arg[4];
  for(int c = 0; c < 4; c++)
    abs_arg[c] = (arg[c] < 0.0f) ? -arg[c] : arg[c];

  float scaled[4];
  for(int c = 0; c < 4; c++)
    scaled[c] = a * arg[c] * (M_PI_F - abs_arg[c]);

  float abs_scaled[4];
  for(int c = 0; c < 4; c++)
    abs_scaled[c] = (scaled[c] < 0.0f) ? -scaled[c] : scaled[c];
  for(int c = 0; c < 4; c++)
    sine[c] = scaled[c] * (0.225f * (abs_scaled[c] - 1.0f) + 1.0f);
}

float maketaps_lanczos(float *taps,
                       const int num_taps,
                       const float width,
                       const float first_tap,
                       const float interval)
{
  float iter[4];
  float vt[4];
  for(int c = 0; c < 4; c++)
    iter[c] = 4.0f * interval;
  for(int c = 0; c < 4; c++)
    vt[c] = first_tap + (float)c * interval;
  float vw[4];
  for(int c = 0; c < 4; c++)
    vw[c] = width;

  const int runs = (num_taps + 3) / 4;

  for(int i = 0; i < runs; i++)
  {
    float r[4];
    float sign[4];
    for(int c = 0; c < 4; c++)
    {
      const int a = (int)vt[c];
      r[c] = vt[c] - (float)a;
      sign[c] = (a & 1) ? -1.0f : 1.0f;
    }
    float sine_arg1[4];
    float sine_arg2[4];
    for(int c = 0; c < 4; c++)
    {
      sine_arg1[c] = M_PI_F * r[c];
      sine_arg2[c] = M_PI_F * fp32_div(vt[c], vw[c]);
    }
    float sine1[4];
    float sine2[4];
    vector_sin(sine_arg1, sine1);
    vector_sin(sine_arg2, sine2);
    float num[4];
    float denom[4];
    for(int c = 0; c < 4; c++)
    {
      num[c] = (vw[c] * sign[c] * sine1[c] * sine2[c]) + 1e-9f;
      denom[c] = (M_PI_F*M_PI_F * vt[c] * vt[c]) + 1e-9f;
    }
    for(int c = 0; c < 4; c++)
    {
      taps[4*i + c] = fp32_div(num[c], denom[c]);
    }
    // prepare next iteration
    for(int c = 0; c < 4; c++)
      vt[c] += iter[c];
  }
  float norm = 0.0f;
  for(int i = 0; i < num_taps; i++)
    norm += taps[i];
  return norm;
}

float compute_upsampling_taps(const int itor_mode,
                              const int itor_width,
                              float *taps,
                              float tt)
{
  const int f = (int)floor(tt) - itor_width + 1;
  const float t = tt - (float)f;

  // itor_mode is the dt_interpolation_type: lanczos2 and lanczos3 share the
  // lanczos taps and differ only in width, as in src/common/interpolation.c
  if(itor_mode == 1)
    return maketaps_bicubic(taps, 2*itor_width, (float)itor_width, t, -1.0f);
  else if(itor_mode == 2 || itor_mode == 3)
    return maketaps_lanczos(taps, 2*itor_width, (float)itor_width, t, -1.0f);
  else
    return maketaps_bilinear(taps, 2*itor_width, (float)itor_width, t, -1.0f);
}

static inline float _get_image_channel(read_only image2d_t in,
                                      const int x,
                                      const int y,
                                      const int c)
{
  float4 pixel = Areadpixel(in, x, y);  // we ensure secure locations in callers
  if(c == 0)
    return pixel.x;
  else if(c == 1)
    return pixel.y;
  else if(c == 2)
    return pixel.z;

  return pixel.w;
}

static float _compute_single(read_only image2d_t in,
                             const int itor_mode,
                             const int itor_width,
                             const float x,
                             const float y,
                             const int width,
                             const int height,
                             const int channel)
{
  float kernelh[MAX_KERNEL_REQ];
  float kernelv[MAX_KERNEL_REQ];

  int ix = (int)floor(x);
  int iy = (int)floor(y);

  float s = 0.0f;
  if(ix >= -1 && iy >= -1 && ix < width && iy < height)
  {
    // Compute both horizontal and vertical kernels
    float normh = compute_upsampling_taps(itor_mode, itor_width, kernelh, x);
    float normv = compute_upsampling_taps(itor_mode, itor_width, kernelv, y);
    float oonorm = dtcl_recip(normh * normv);
    iy -= itor_width - 1;
    ix -= itor_width - 1;

    // Apply the kernel
    for(int i = 0; i < 2 * itor_width; i++)
    {
      float h = 0.0f;
      for(int j = 0; j < 2 * itor_width; j++)
      {
        h += kernelh[j] * _get_image_channel(in, clip_mirror(ix+j, width-1), clip_mirror(iy+i, height-1), channel);
      }
      s += kernelv[i] * h;
    }
    s = s * oonorm;
  }
  return s;
}

/* lens plugin: the lensfun values of pixel (x, y), interpolated bilinearly
   from a grid of every step-th pixel, gwidth points to a row and stride floats
   to a point. This is the OpenCL version of _lens_grid_row() in
   src/iop/lens.cc */
static inline float _lens_grid_lerp(const float a, const float b, const float t)
{
  // mixf() of the CPU path, except that a weight of zero skips b: a grid of
  // step 1 can hold non-finite values, which must not leak into the
  // neighboring pixels
  return t > 0.0f ? fma(t, b - a, a) : a;
}

static inline void _lens_grid_sample(global const float *grid, const int x, const int y,
                                     const int step, const int gwidth, const int stride,
                                     const int count, float *out)
{
  const int i = x / step;
  const int j = y / step;
  // for some steps like 3 we need a precise division
  const float tx = precise_div((float)(x - i * step), (float)step);
  const float ty = precise_div((float)(y - j * step), (float)step);
  global const float *p00 = grid + (j * gwidth + i) * stride;
  global const float *p01 = p00 + gwidth * stride;
  for(int n = 0; n < count; n++)
  {
    const float left = _lens_grid_lerp(p00[n], p01[n], ty);
    const float right = _lens_grid_lerp(p00[stride + n], p01[stride + n], ty);
    out[n] = _lens_grid_lerp(left, right, tx);
  }
}

/* lens plugin: a lensfun coordinate relative to the input, held inside it as
   in the CPU path of src/iop/lens.cc. Coordinates past the edge sample the
   edge pixel there; mirroring the taps alone would reflect them back into the
   image.
   Using fmin() and fmax() to map NaN to an edge (as the CPU path does) is not
   safe as this depends on compiler flags.
*/
static inline float _lens_coord(const float v, const int offset, const int size)
{
  return fmax(fmin(v - (float)offset, (float)size - 1.0f), 0.0f);
}

/* lens plugin: samples each channel at its lensfun coordinate with the taps
   and summation order of the CPU path, as md_lens_correction does, so that
   both paths agree to rounding. As on the CPU, alpha is only sampled, at the
   green coordinate, while a mask is displayed. The kernels below pass the
   interpolator as constants, which lets the compiler unroll the taps.
*/
static inline void
_lens_distort(read_only image2d_t in,
              write_only image2d_t out,
              const int width,
              const int height,
              const int iwidth,
              const int iheight,
              const int roi_in_x,
              const int roi_in_y,
              global float *pi,
              const int do_nan_checks,
              const int step,
              const int gwidth,
              const int show_mask,
              const int itor_mode,
              const int itor_width)
{
  const int x = get_global_id(0);
  const int y = get_global_id(1);

  if(x >= width || y >= height) return;

  float ppi[6];
  _lens_grid_sample(pi, x, y, step, gwidth, 6, 6, ppi);

  if(do_nan_checks)
  {
    bool valid = true;

    for(int i = 0; i < 6; i++) valid = valid && isfinite(ppi[i]);

    if(!valid)
    {
      write_imagef(out, (int2)(x, y), (float4)0.0f);
      return;
    }
  }

  // channels spelled out, so that each image read picks a constant channel
  float4 pixel = (float4)0.0f;
  pixel.x = _compute_single(in, itor_mode, itor_width, _lens_coord(ppi[0], roi_in_x, iwidth),
                            _lens_coord(ppi[1], roi_in_y, iheight), iwidth, iheight, 0);
  pixel.y = _compute_single(in, itor_mode, itor_width, _lens_coord(ppi[2], roi_in_x, iwidth),
                            _lens_coord(ppi[3], roi_in_y, iheight), iwidth, iheight, 1);
  pixel.z = _compute_single(in, itor_mode, itor_width, _lens_coord(ppi[4], roi_in_x, iwidth),
                            _lens_coord(ppi[5], roi_in_y, iheight), iwidth, iheight, 2);
  if(show_mask)
    pixel.w = _compute_single(in, itor_mode, itor_width, _lens_coord(ppi[2], roi_in_x, iwidth),
                              _lens_coord(ppi[3], roi_in_y, iheight), iwidth, iheight, 3);

  pixel = all(isfinite(pixel.xyz)) ? pixel : (float4)0.0f;
  write_ipixel(out, (int2)(x, y), pixel);
}

kernel void
lens_distort_bilinear(read_only image2d_t in, write_only image2d_t out, const int width, const int height,
                    const int iwidth, const int iheight, const int roi_in_x, const int roi_in_y,
                    global float *pi, const int do_nan_checks, const int step, const int gwidth,
                    const int show_mask)
{
  _lens_distort(in, out, width, height, iwidth, iheight, roi_in_x, roi_in_y, pi, do_nan_checks,
                step, gwidth, show_mask, 0, 1);
}

kernel void
lens_distort_bicubic(read_only image2d_t in, write_only image2d_t out, const int width, const int height,
                    const int iwidth, const int iheight, const int roi_in_x, const int roi_in_y,
                    global float *pi, const int do_nan_checks, const int step, const int gwidth,
                    const int show_mask)
{
  _lens_distort(in, out, width, height, iwidth, iheight, roi_in_x, roi_in_y, pi, do_nan_checks,
                step, gwidth, show_mask, 1, 2);
}

kernel void
lens_distort_lanczos2(read_only image2d_t in, write_only image2d_t out, const int width, const int height,
                    const int iwidth, const int iheight, const int roi_in_x, const int roi_in_y,
                    global float *pi, const int do_nan_checks, const int step, const int gwidth,
                    const int show_mask)
{
  _lens_distort(in, out, width, height, iwidth, iheight, roi_in_x, roi_in_y, pi, do_nan_checks,
                step, gwidth, show_mask, 2, 2);
}

kernel void
lens_distort_lanczos3(read_only image2d_t in, write_only image2d_t out, const int width, const int height,
                    const int iwidth, const int iheight, const int roi_in_x, const int roi_in_y,
                    global float *pi, const int do_nan_checks, const int step, const int gwidth,
                    const int show_mask)
{
  _lens_distort(in, out, width, height, iwidth, iheight, roi_in_x, roi_in_y, pi, do_nan_checks,
                step, gwidth, show_mask, 3, 3);
}

/* kernel for the ashift module: bilinear interpolation */
kernel void
ashift_bilinear(read_only image2d_t in, write_only image2d_t out, const int width, const int height,
                const int iwidth, const int iheight, const int2 roi_in, const int2 roi_out,
                const float in_scale, const float out_scale, const float2 clip, global float *homograph)
{
  const int x = get_global_id(0);
  const int y = get_global_id(1);

  if(x >= width || y >= height) return;

  float pin[3], pout[3];

  // convert output pixel coordinates to original image coordinates
  pout[0] = roi_out.x + x + clip.x;
  pout[1] = roi_out.y + y + clip.y;
  pout[0] = precise_div(pout[0], out_scale);
  pout[1] = precise_div(pout[1], out_scale);
  pout[2] = 1.0f;

  // apply homograph
  for(int i = 0; i < 3; i++)
  {
    pin[i] = 0.0f;
    for(int j = 0; j < 3; j++) pin[i] = fma(homograph[3 * i + j], pout[j], pin[i]);
  }

  // convert to input pixel coordinates
  pin[0] = precise_div(pin[0], pin[2]);
  pin[1] = precise_div(pin[1], pin[2]);
  pin[0] *= in_scale;
  pin[1] *= in_scale;
  pin[0] -= roi_in.x;
  pin[1] -= roi_in.y;
  const float rx = pin[0];
  const float ry = pin[1];

  write_ipixel(out, (int2)(x, y), _interpolation_pixel4(in, rx, ry, iwidth, iheight, 0, 1));
}

/* kernel for the ashift module: bicubic interpolation */
kernel void
ashift_bicubic (read_only image2d_t in,
                write_only image2d_t out,
                const int width,
                const int height,
                const int iwidth,
                const int iheight,
                const int2 roi_in,
                const int2 roi_out,
                const float in_scale,
                const float out_scale,
                const float2 clip,
                global float *homograph)
{
  const int x = get_global_id(0);
  const int y = get_global_id(1);
  if(x >= width || y >= height) return;

  float pin[3], pout[3];

  // convert output pixel coordinates to original image coordinates
  pout[0] = roi_out.x + x + clip.x;
  pout[1] = roi_out.y + y + clip.y;
  pout[0] = precise_div(pout[0], out_scale);
  pout[1] = precise_div(pout[1], out_scale);
  pout[2] = 1.0f;

  // apply homograph
  for(int i = 0; i < 3; i++)
  {
    pin[i] = 0.0f;
    for(int j = 0; j < 3; j++) pin[i] = fma(homograph[3 * i + j], pout[j], pin[i]);
  }

  // convert to input pixel coordinates
  pin[0] = precise_div(pin[0], pin[2]);
  pin[1] = precise_div(pin[1], pin[2]);
  pin[0] *= in_scale;
  pin[1] *= in_scale;
  pin[0] -= roi_in.x;
  pin[1] -= roi_in.y;

  write_ipixel(out, (int2)(x, y), _interpolation_pixel4(in, pin[0], pin[1], iwidth, iheight, 1, 2));
}

/* kernel for the ashift module: lanczos2 interpolation */
kernel void
ashift_lanczos2(read_only image2d_t in,
                write_only image2d_t out,
                const int width,
                const int height,
                const int iwidth,
                const int iheight,
                const int2 roi_in,
                const int2 roi_out,
                const float in_scale,
                const float out_scale,
                const float2 clip,
                global float *homograph)
{
  const int x = get_global_id(0);
  const int y = get_global_id(1);
  if(x >= width || y >= height) return;

  float pin[3], pout[3];

  // convert output pixel coordinates to original image coordinates
  pout[0] = roi_out.x + x + clip.x;
  pout[1] = roi_out.y + y + clip.y;
  pout[0] = precise_div(pout[0], out_scale);
  pout[1] = precise_div(pout[1], out_scale);
  pout[2] = 1.0f;

  // apply homograph
  for(int i = 0; i < 3; i++)
  {
    pin[i] = 0.0f;
    for(int j = 0; j < 3; j++) pin[i] = fma(homograph[3 * i + j], pout[j], pin[i]);
  }

  // convert to input pixel coordinates
  pin[0] = precise_div(pin[0], pin[2]);
  pin[1] = precise_div(pin[1], pin[2]);
  pin[0] *= in_scale;
  pin[1] *= in_scale;
  pin[0] -= roi_in.x;
  pin[1] -= roi_in.y;

  write_ipixel(out, (int2)(x, y), _interpolation_pixel4(in, pin[0], pin[1], iwidth, iheight, 2, 2));
}


/* kernels for the ashift module: lanczos3 interpolation */
kernel void
ashift_lanczos3(read_only image2d_t in,
                write_only image2d_t out,
                const int width,
                const int height,
                const int iwidth,
                const int iheight,
                const int2 roi_in,
                const int2 roi_out,
                const float in_scale,
                const float out_scale,
                const float2 clip,
                global float *homograph)
{
  const int x = get_global_id(0);
  const int y = get_global_id(1);
  if(x >= width || y >= height) return;

  float pin[3], pout[3];

  // convert output pixel coordinates to original image coordinates
  pout[0] = roi_out.x + x + clip.x;
  pout[1] = roi_out.y + y + clip.y;
  pout[0] = precise_div(pout[0], out_scale);
  pout[1] = precise_div(pout[1], out_scale);
  pout[2] = 1.0f;

  // apply homograph
  for(int i = 0; i < 3; i++)
  {
    pin[i] = 0.0f;
    for(int j = 0; j < 3; j++) pin[i] = fma(homograph[3 * i + j], pout[j], pin[i]);
  }

  // convert to input pixel coordinates
  pin[0] = precise_div(pin[0], pin[2]);
  pin[1] = precise_div(pin[1], pin[2]);
  pin[0] *= in_scale;
  pin[1] *= in_scale;
  pin[0] -= roi_in.x;
  pin[1] -= roi_in.y;

  write_ipixel(out, (int2)(x, y), _interpolation_pixel4(in, pin[0], pin[1], iwidth, iheight, 3, 3));
}

float _calc_vignette_spline(const float radius,
                            global float *spline,
                            const int splinesize)
{
  if(radius >= 1.0f) return spline[splinesize-1];

  const float r = radius * (float)(splinesize-1);
  const float frac = r - trunc(r);
  const int i = (int)r;

  const float p0 = spline[i];
  return fma(spline[i+1] - p0, frac, p0);
}

float _linear_spline(global float *xi,
                     global float *yi,
                     const int ni,
                     const float x)
{
  if(x < xi[0]) return yi[0];
  for(int i = 1; i < ni; i++)
  {
    if(x >= xi[i - 1] && x <= xi[i])
    {
      const float dx = x - xi[i - 1];
      const float dy = yi[i] - yi[i - 1];
      const float span = xi[i] - xi[i - 1];
      const float dydx = precise_div(dy, span);
      return fma(dx, dydx, yi[i - 1]);
    }
  }
  return yi[ni - 1];
}

kernel void md_vignette(read_only image2d_t in,
                        write_only image2d_t out,
                        global float *knots_vig,
                        global float *vig,
                        const int width,
                        const int height,
                        const float w2,
                        const float h2,
                        const float r,
                        const int roix,
                        const int roiy,
                        const int knots)
{
  const int x = get_global_id(0);
  const int y = get_global_id(1);
  if(x >= width || y >= height) return;

  const float cx = ((float)(roix + x) - w2);
  const float cy = ((float)(roiy + y) - h2);
  const float4 spline = _linear_spline(knots_vig, vig, knots, r * hypot_refined(cx, cy));

  float4 pixel  = Areadpixel(in, x, y);
  float mask = pixel.w;
  pixel.x = fp32_div(pixel.x, fmax(1e-4f, spline.x));
  pixel.y = fp32_div(pixel.y, fmax(1e-4f, spline.y));
  pixel.z = fp32_div(pixel.z, fmax(1e-4f, spline.z));
  pixel.w = mask;
  write_imagef (out, (int2)(x, y), pixel);
}

kernel void lens_man_vignette(read_only image2d_t in,
                              write_only image2d_t out,
                              global float *spline,
                              const int width,
                              const int height,
                              const float w2,
                              const float h2,
                              const int roix,
                              const int roiy,
                              const float inv_maxr,
                              const float intensity,
                              const int splinesize,
                              const int vigmask)
{
  const int x = get_global_id(0);
  const int y = get_global_id(1);
  if(x >= width || y >= height) return;

  const float dx = ((float)(roix + x) - w2);
  const float dy = ((float)(roiy + y) - h2);
  const float radius = hypot_refined(dx, dy) * inv_maxr;
  const float4 val = fmax(0.0f, intensity * _calc_vignette_spline(radius, spline, splinesize));

  float4 pixel  = Areadpixel(in, x, y);
  const float mask = pixel.w;
  pixel *= (1.0f + val);
  pixel.w = (vigmask) ? val.w : mask;

  write_imagef (out, (int2)(x, y), pixel);
}

kernel void
lens_vignette (read_only image2d_t in,
               write_only image2d_t out,
               const int width,
               const int height,
               global float *pi,
               const int step,
               const int gwidth)
{
  const int x = get_global_id(0);
  const int y = get_global_id(1);

  if(x >= width || y >= height) return;

  float4 pixel = Areadpixel(in, x, y);
  float scale[3];
  _lens_grid_sample(pi, x, y, step, gwidth, 4, 3, scale);

  pixel.xyz *= (float3)(scale[0], scale[1], scale[2]);

  write_imagef (out, (int2)(x, y), pixel);
}


#define MAXKNOTS 16
kernel void md_lens_correction(read_only image2d_t in,
                               write_only image2d_t out,
                               global float *knots_dist,
                               global float *cor_rgb,
                               const int owidth,
                               const int oheight,
                               const int iwidth,
                               const int iheight,
                               const float w2,
                               const float h2,
                               const float r,
                               const float scale,
                               const int roix,
                               const int roiy,
                               const int roox,
                               const int rooy,
                               const int knots,
                               const int itor_mode,
                               const int itor_width,
                               const int pass_mode)
{
  const int x = get_global_id(0);
  const int y = get_global_id(1);
  if(x >= owidth || y >= oheight) return;

  const float iscale = dtcl_recip(scale);
  const float cx = ((float)(roox + x) - w2) * iscale;
  const float cy = ((float)(rooy + y) - h2) * iscale;
  const float radius = r * hypot_refined(cx, cy);
  const float limw = (float)iwidth - 1.0f;
  const float limh = (float)iheight - 1.0f;
  float output[4];
  for(int c = 0; c < 4; c++)
  {
    const int plane = (c == 3 || pass_mode) ? 1 : c;
    const float dr = _linear_spline(knots_dist, &cor_rgb[plane * MAXKNOTS], knots, radius);
    const float xs = clamp(fma(dr, cx, w2) - roix, 0.0f, limw);
    const float ys = clamp(fma(dr, cy, h2) - roiy, 0.0f, limh);
    output[c] = _compute_single(in, itor_mode, itor_width, xs, ys, iwidth, iheight, c);
  }

  float4 pixel = {output[0], output[1], output[2], output[3]};
  write_ipixel(out, (int2)(x, y), pixel);
}
#undef MAXKNOTS

/* kernel for the overexposed plugin. */
typedef enum dt_clipping_preview_mode_t
{
  DT_CLIPPING_PREVIEW_GAMUT = 0,
  DT_CLIPPING_PREVIEW_ANYRGB = 1,
  DT_CLIPPING_PREVIEW_LUMINANCE = 2,
  DT_CLIPPING_PREVIEW_SATURATION = 3
} dt_clipping_preview_mode_t;

kernel void
overexposed (read_only image2d_t in,
             write_only image2d_t out,
             read_only image2d_t tmp,
             const int width,
             const int height,
             const float lower,
             const float upper,
             const float upper_luminance,
             const float4 lower_color,
             const float4 upper_color,
             constant dt_colorspaces_iccprofile_info_cl_t *profile_info,
             read_only image2d_t lut,
             dt_clipping_preview_mode_t mode)
{
  const int x = get_global_id(0);
  const int y = get_global_id(1);

  if(x >= width || y >= height) return;

  float4 pixel = readpixel(in, x, y);
  float4 pixel_tmp = readpixel(tmp, x, y);

  const float4 light = apply_trc_in(pixel_tmp, profile_info, lut);
  if(mode == DT_CLIPPING_PREVIEW_ANYRGB)
  {
    if(any(light.xyz >= upper_luminance))
      pixel.xyz = upper_color.xyz;

    else if(all(light.xyz <= lower))
      pixel.xyz = lower_color.xyz;

  }
  else if(mode == DT_CLIPPING_PREVIEW_LUMINANCE)
  {
    const float luminance = matrix_product(light, profile_info->matrix_in).y;

    if(luminance >= upper_luminance)
      pixel.xyz = upper_color.xyz;

    else if(luminance <= lower)
      pixel.xyz = lower_color.xyz;
  }
  else
  {
    const float luminance = matrix_product(light, profile_info->matrix_in).y;

    if(luminance >= upper_luminance)
    {
      if(mode == DT_CLIPPING_PREVIEW_GAMUT) pixel.xyz = upper_color.xyz;
    }
    else if(luminance <= lower)
    {
      if(mode == DT_CLIPPING_PREVIEW_GAMUT) pixel.xyz = lower_color.xyz;
    }
    else
    {
      const float4 delta = light - luminance;
      const float4 saturation = dtcl_sqrt(delta * delta / (luminance * luminance + light * light));

      if(saturation.x > upper || saturation.y > upper || saturation.z > upper ||
         any(light.xyz >= upper_luminance))
        pixel.xyz = upper_color.xyz;
      else if(all(light.xyz <= lower))
        pixel.xyz = lower_color.xyz;
    }
  }

  write_imagef (out, (int2)(x, y), pixel);
}


/* kernel for the rawoverexposed plugin. */
kernel void
rawoverexposed(read_only image2d_t in,
               write_only image2d_t out,
               global const float2 *coords,
               const int width,
               const int height,
               read_only image2d_t raw,
               const int raw_width,
               const int raw_height,
               const unsigned int filters,
               global const unsigned char (*const xtrans)[6],
               const unsigned int level,
               const int false_color,
               const float4 red, const float4 green, const float4 blue, const float4 black)
{
  const int x = get_global_id(0);
  const int y = get_global_id(1);
  if(x >= width || y >= height) return;

  float4 pixel = readpixel(in, x, y);
  const int2 p = convert_int2_rtz(coords[mad24(y, width, x)]);
  if(p.x >= 0 && p.y >= 0 && p.x < raw_width && p.y < raw_height
     && read_imageui(raw, sampleri, p).x >= level)
  {
    const int c = fcol(p.y, p.x, filters, xtrans);
    const float4 colors[4] = { red, green, blue, black };
    if(false_color)
      pixel[c] = 0.0f;
    else
      pixel.xyz = colors[c].xyz;
  }
  write_imagef(out, (int2)(x, y), pixel);
}


/* kernel for the interpolation resample helper */
kernel void
interpolation_resample (read_only image2d_t in,
                        write_only image2d_t out,
                        const int width,
                        const int height,
                        const global int *hmeta,
                        const global int *vmeta,
                        const global int *hlength,
                        const global int *vlength,
                        const global int *hindex,
                        const global int *vindex,
                        const global float *hkernel,
                        const global float *vkernel,
                        const int htaps,
                        const int vtaps,
                        local float *lkernel,
                        local int *lindex,
                        local float4 *buffer)
{
  const int x = get_global_id(0);
  const int yi = get_global_id(1);
  const int ylsz = get_local_size(1);
  const int xlid = get_local_id(0);
  const int ylid = get_local_id(1);
  const int y = yi / vtaps;
  const int iy = yi % vtaps;

  // Initialize resampling indices
  const int xm = min(x, width - 1);
  const int ym = min(y, height - 1);
  const int hlidx = hmeta[xm*3];   // H(orizontal) L(ength) I(n)d(e)x
  const int hkidx = hmeta[xm*3+1]; // H(orizontal) K(ernel) I(n)d(e)x
  const int hiidx = hmeta[xm*3+2]; // H(orizontal) I(ndex) I(n)d(e)x
  const int vlidx = vmeta[ym*3];   // V(ertical) L(ength) I(n)d(e)x
  const int vkidx = vmeta[ym*3+1]; // V(ertical) K(ernel) I(n)d(e)x
  const int viidx = vmeta[ym*3+2]; // V(ertical) I(ndex) I(n)d(e)x

  const int hl = hlength[hlidx];   // H(orizontal) L(ength)
  const int vl = vlength[vlidx];   // V(ertical) L(ength)

  // generate local copy of horizontal index field and kernel
  for(int n = 0; n <= htaps/ylsz; n++)
  {
    int k = mad24(n, ylsz, ylid);
    if(k >= hl) continue;
    lindex[k] = hindex[hiidx+k];
    lkernel[k] = hkernel[hkidx+k];
  }

  barrier(CLK_LOCAL_MEM_FENCE);

  // horizontal convolution kernel; store intermediate result in local buffer
  if(x < width && y < height)
  {
    const int yvalid = iy < vl;

    const int yy = yvalid ? vindex[viidx+iy] : -1;

    float4 vpixel = (float4)0.0f;

    for (int ix = 0; ix < hl && yvalid; ix++)
    {
      const int xx = lindex[ix];
      float4 hpixel = readpixel(in, xx, yy);
      vpixel += hpixel * lkernel[ix];
    }

    buffer[ylid] = yvalid ? vpixel * vkernel[vkidx+iy] : (float4)0.0f;
  }
  else
    buffer[ylid] = (float4)0.0f;

  barrier(CLK_LOCAL_MEM_FENCE);

  // recursively reduce local buffer (vertical convolution kernel)
  for(int offset = vtaps / 2; offset > 0; offset >>= 1)
  {
    if (iy < offset)
    {
      buffer[ylid] += buffer[ylid + offset];
    }
    barrier(CLK_LOCAL_MEM_FENCE);
  }

  // store final result
  if (iy == 0 && x < width && y < height)
  {
    write_ipixel(out, (int2)(x, y), buffer[ylid]);
  }
}

/* the statistics of dt_color_picker_helper() in src/common/color_picker.c,
   reduced on the device. Each work item reduces one tile of the box and
   writes 16 floats: the sums, minima, maxima and pixel counts of the four
   channels. The host adds up the tiles, so only those come back. */
#define DT_PICK_PLAIN 0
#define DT_PICK_LCH 1
#define DT_PICK_HSL 2
#define DT_PICK_JZCZHZ 3

typedef struct dt_picker_stats_t
{
  float4 sum, low, high, count;
} dt_picker_stats_t;

static inline void _picker_stats_store(const dt_picker_stats_t *s, global float *stats, const int item)
{
  vstore4(s->sum, 4 * item, stats);
  vstore4(s->low, 4 * item + 1, stats);
  vstore4(s->high, 4 * item + 2, stats);
  vstore4(s->count, 4 * item + 3, stats);
}

// blur_2D_Bspline() at one scale and without clipping, as the picker's
// denoise does over the whole image, with the edges clamped to the image
static inline float4 _picker_denoised(read_only image2d_t in, const int x, const int y,
                                      const int width, const int height)
{
  const float filter[5] = { 1.0f / 16.0f, 4.0f / 16.0f, 6.0f / 16.0f, 4.0f / 16.0f, 1.0f / 16.0f };
  float4 acc = (float4)0.0f;
  for(int ii = 0; ii < 5; ii++)
  {
    const int xx = clamp(x + ii - 2, 0, width - 1);
    float4 v = (float4)0.0f;
    for(int jj = 0; jj < 5; jj++)
      v += filter[jj] * readpixel(in, xx, clamp(y + jj - 2, 0, height - 1));
    acc += filter[ii] * v;
  }
  return acc;
}

// rgb_to_JzCzhz() of color_picker.c: the profile's matrix to XYZ D50, then
// the Bradford adaptation to D65
static inline float4 _picker_jzczhz(const float4 rgb,
                                    constant const dt_colorspaces_iccprofile_info_cl_t *const profile_info,
                                    read_only image2d_t lut)
{
  const float4 D50 = rgb_matrix_to_xyz(rgb, profile_info, profile_info->matrix_in, lut);
  const float4 D65 = (float4)(0.9555766f * D50.x - 0.0230393f * D50.y + 0.0631636f * D50.z,
                              -0.0282895f * D50.x + 1.0099416f * D50.y + 0.0210077f * D50.z,
                              0.0122982f * D50.x - 0.0204830f * D50.y + 1.3299098f * D50.z,
                              0.0f);
  const float4 JzAzBz = XYZ_to_JzAzBz(D65);
  const float h = atan2(JzAzBz.z, JzAzBz.y) / DT_2PI_F;
  return (float4)(JzAzBz.x, dt_fast_hypot(JzAzBz.y, JzAzBz.z), h >= 0.0f ? h : 1.0f + h, 0.0f);
}

kernel void
color_picker_stats_4ch(read_only image2d_t in,
                       global float *stats,
                       const int width,
                       const int height,
                       const int bx0,
                       const int by0,
                       const int bx1,
                       const int by1,
                       const int tile_w,
                       const int tile_h,
                       const int tiles_x,
                       const int tiles_y,
                       const int mode,
                       const int denoise,
                       constant const dt_colorspaces_iccprofile_info_cl_t *const profile_info,
                       read_only image2d_t lut)
{
  const int tx = get_global_id(0);
  const int ty = get_global_id(1);
  if(tx >= tiles_x || ty >= tiles_y) return;

  const int x0 = bx0 + tx * tile_w;
  const int y0 = by0 + ty * tile_h;
  const int x1 = min(x0 + tile_w, bx1);
  const int y1 = min(y0 + tile_h, by1);

  dt_picker_stats_t s = { (float4)0.0f, (float4)FLT_MAX, (float4)(-FLT_MAX), (float4)0.0f };
  for(int y = y0; y < y1; y++)
    for(int x = x0; x < x1; x++)
    {
      const float4 p = denoise ? _picker_denoised(in, x, y, width, height)
                               : readpixel(in, x, y);
      float4 pick = p;
      if(mode != DT_PICK_PLAIN)
      {
        pick = mode == DT_PICK_LCH ? Lab_2_LCH(p)
             : mode == DT_PICK_HSL ? RGB_2_HSL(p)
             : _picker_jzczhz(p, profile_info, lut);
        // the hue shifted by half a turn, for sensible minima and maxima,
        // as _update_stats_4ch() does
        pick.w = pick.z < 0.5f ? pick.z + 0.5f : pick.z - 0.5f;
      }
      s.sum += pick;
      s.low = fmin(s.low, pick);
      s.high = fmax(s.high, pick);
      s.count += 1.0f;
    }
  _picker_stats_store(&s, stats, ty * tiles_x + tx);
}

// a Bayer or X-Trans mosaic, per CFA color
kernel void
color_picker_stats_mosaic(read_only image2d_t in,
                          global float *stats,
                          const int bx0,
                          const int by0,
                          const int bx1,
                          const int by1,
                          const int tile_w,
                          const int tile_h,
                          const int tiles_x,
                          const int tiles_y,
                          const int rx,
                          const int ry,
                          const unsigned int filters,
                          global const unsigned char (*const xtrans)[6])
{
  const int tx = get_global_id(0);
  const int ty = get_global_id(1);
  if(tx >= tiles_x || ty >= tiles_y) return;

  const int x0 = bx0 + tx * tile_w;
  const int y0 = by0 + ty * tile_h;
  const int x1 = min(x0 + tile_w, bx1);
  const int y1 = min(y0 + tile_h, by1);

  float sum[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
  float low[4] = { FLT_MAX, FLT_MAX, FLT_MAX, FLT_MAX };
  float high[4] = { -FLT_MAX, -FLT_MAX, -FLT_MAX, -FLT_MAX };
  float count[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
  for(int y = y0; y < y1; y++)
    for(int x = x0; x < x1; x++)
    {
      const int c = fcol(y + ry, x + rx, filters, xtrans);
      const float v = readsingle(in, x, y);
      sum[c] += v;
      low[c] = fmin(low[c], v);
      high[c] = fmax(high[c], v);
      count[c] += 1.0f;
    }
  const dt_picker_stats_t s = { vload4(0, sum), vload4(0, low), vload4(0, high), vload4(0, count) };
  _picker_stats_store(&s, stats, ty * tiles_x + tx);
}

/* kernel for the interpolation copy helper */
kernel void
interpolation_copy(read_only image2d_t dev_in,
                   write_only image2d_t dev_out,
                   const int owidth,
                   const int oheight,
                   const int iwidth,
                   const int iheight,
                   const int dx,
                   const int dy)
{
  const int ocol = get_global_id(0);
  const int orow = get_global_id(1);

  if(ocol >= owidth || orow >= oheight) return;

  float4 pix = (float4)0.0f;

  const int irow = orow + dy;
  const int icol = ocol + dx;

  if(irow < iheight && irow >= 0 && icol < iwidth && icol >= 0)
  {
    pix = Areadpixel(dev_in, icol, irow);
  }
  write_imagef(dev_out, (int2)(ocol, orow), pix);
}


// process() of src/iop/hotpixels.c: each work item writes its own sensel,
// either copied or replaced by the largest of its four like-colored
// neighbors. mode 0 is Bayer, with the neighbors 2 sensels away; 1 is a
// monochrome sensor, with the direct neighbors; 2 is X-Trans, with the
// neighbors from offsets[(row % 6) * 6 + col % 6], as (x, y) pairs
kernel void
hotpixels(read_only image2d_t in,
          write_only image2d_t out,
          const int width,
          const int height,
          const float threshold,
          const float multiplier,
          const int min_neighbours,
          const int mode,
          global const int4 *offsets,
          global unsigned int *fixed)
{
  const int x = get_global_id(0);
  const int y = get_global_id(1);
  if(x >= width || y >= height) return;

  const float pixel = Areadsingle(in, x, y);
  float o = pixel;
  const int margin = mode == 1 ? 1 : 2;
  if(pixel > threshold && x >= margin && y >= margin && x < width - margin && y < height - margin)
  {
    int2 n[4];
    if(mode == 2)
    {
      const int k = (y % 6) * 6 + x % 6;
      const int4 a = offsets[2 * k];
      const int4 b = offsets[2 * k + 1];
      n[0] = a.xy;
      n[1] = a.zw;
      n[2] = b.xy;
      n[3] = b.zw;
    }
    else
    {
      const int s = mode == 1 ? 1 : 2;
      n[0] = (int2)(-s, 0);
      n[1] = (int2)(0, -s);
      n[2] = (int2)(s, 0);
      n[3] = (int2)(0, s);
    }

    const float mid = pixel * multiplier;
    int count = 0;
    float maxin = 0.0f;
    for(int i = 0; i < 4; i++)
    {
      const float other = Areadsingle(in, x + n[i].x, y + n[i].y);
      if(mid > other)
      {
        count++;
        maxin = fmax(maxin, other);
      }
    }
    if(count >= min_neighbours)
    {
      o = maxin;
      atomic_inc(fixed);
    }
  }
  write_imagef(out, (int2)(x, y), o);
}


// the module histograms of dt_histogram_helper() in src/common/histogram.c,
// counted on the device so that only the bins are read back. bins holds 4
// counts per bin as on the CPU and must be zeroed by the caller. With
// use_local each work group counts into lhist (3 * bins_count) first and
// adds that to bins; without, for bin counts too large for local memory,
// every pixel goes to bins directly.
#define DT_HISTOGRAM_RGB 0
#define DT_HISTOGRAM_RGB_COMPENSATED 1
#define DT_HISTOGRAM_LAB 2
#define DT_HISTOGRAM_LCH 3

// dt_ioppr_compensate_middle_grey(): the lightness of a gray of value x
static inline float _histogram_compensate(const float x,
                                          constant const dt_colorspaces_iccprofile_info_cl_t *const profile_info,
                                          read_only image2d_t lut)
{
  const float4 xyz = rgb_matrix_to_xyz((float4)(x, x, x, 0.0f), profile_info, profile_info->matrix_in, lut);
  return XYZ_to_Lab(xyz).x * 0.01f;
}

kernel void
histogram_collect(read_only image2d_t in,
                  const int x0,
                  const int y0,
                  const int x1,
                  const int y1,
                  const int bins_count,
                  const int mode,
                  const int use_local,
                  constant const dt_colorspaces_iccprofile_info_cl_t *const profile_info,
                  read_only image2d_t lut,
                  global unsigned int *bins,
                  local unsigned int *lhist)
{
  const int x = x0 + get_global_id(0);
  const int y = y0 + get_global_id(1);
  const int l = mad24((int)get_local_id(1), (int)get_local_size(0), (int)get_local_id(0));
  const int lsz = mul24((int)get_local_size(0), (int)get_local_size(1));

  if(use_local)
  {
    for(int i = l; i < 3 * bins_count; i += lsz) lhist[i] = 0;
    barrier(CLK_LOCAL_MEM_FENCE);
  }

  if(x < x1 && y < y1)
  {
    const float4 p = readpixel(in, x, y);
    const float max_bin = bins_count - 1;
    float4 b;
    if(mode == DT_HISTOGRAM_RGB)
      b = max_bin * p;
    else if(mode == DT_HISTOGRAM_RGB_COMPENSATED)
      b = max_bin * (float4)(_histogram_compensate(p.x, profile_info, lut),
                             _histogram_compensate(p.y, profile_info, lut),
                             _histogram_compensate(p.z, profile_info, lut), 0.0f);
    else if(mode == DT_HISTOGRAM_LAB)
      b = (float4)(max_bin / 100.0f, max_bin / 256.0f, max_bin / 256.0f, 0.0f)
          * (p + (float4)(0.0f, 128.0f, 128.0f, 0.0f));
    else
      b = (float4)(max_bin / 100.0f, max_bin / (128.0f * M_SQRT2_F), max_bin, 0.0f) * Lab_2_LCH(p);

    const int4 bin = convert_int4(clamp(b, 0.0f, max_bin));
    if(use_local)
    {
      atomic_inc(&lhist[bin.x]);
      atomic_inc(&lhist[bins_count + bin.y]);
      atomic_inc(&lhist[2 * bins_count + bin.z]);
    }
    else
    {
      atomic_inc(&bins[4 * bin.x]);
      atomic_inc(&bins[4 * bin.y + 1]);
      atomic_inc(&bins[4 * bin.z + 2]);
    }
  }
  if(!use_local) return;
  barrier(CLK_LOCAL_MEM_FENCE);

  for(int i = l; i < 3 * bins_count; i += lsz)
  {
    const unsigned int count = lhist[i];
    if(count) atomic_add(&bins[4 * (i % bins_count) + i / bins_count], count);
  }
}
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
