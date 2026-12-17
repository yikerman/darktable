/*
    This file is part of darktable,
    Copyright (C) 2022-2026 darktable developers.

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

/* Internal segmentation algorithms
   All segmentation stuff works on int32 arrays, to allow performant operations we use an additional border.

   The segmentation algorithm uses a modified floodfill, while floodfilling it
   - also takes keeps track of the surrounding rectangle of every segment and
   - marks the segment border locations.

   Hanno Schwalm 2022/05
*/

#define DT_SEG_ID_MASK 0x40000
#define DT_SEG_ID_CANDIDATE 0x80000

typedef struct dt_pos_t
{
  int xpos;
  int ypos;
} dt_pos_t;

typedef struct dt_iop_segmentation_t
{
  uint32_t *data; // holding segment id's for every location
  int *xmin;      // bounding rectangle for each segment
  int *xmax;
  int *ymin;
  int *ymax;
  float *val1;    // val1 and val2 are free to be used by the segmentation user
  float *val2;
  int nr;         // next index for found segments, starting with 2
  int border;     // while segmentizing we have a border region not used by the algo
  int slots;      // available segment id's
  int width;
  int height;
} dt_iop_segmentation_t;

typedef struct dt_ff_stack_t
{
  int pos;
  int size;
  dt_pos_t *el;
} dt_ff_stack_t;

static inline void _push_stack(int xpos, int ypos, dt_ff_stack_t *stack)
{
  const int i = stack->pos;
  if(i >= stack->size - 1)
  {
    dt_print(DT_DEBUG_ALWAYS, "[segmentation stack overflow] %i", stack->size);
    return;
  }
  stack->el[i].xpos = xpos;
  stack->el[i].ypos = ypos;
  stack->pos++;
}

static inline void _clear_segment_slot(dt_iop_segmentation_t *seg, uint32_t id)
{
  if(id > seg->slots-1)
    return;

  seg->xmin[id] = seg->xmax[id] = seg->ymin[id] = seg->ymax[id] = 0;
  seg->val1[id] = seg->val2[id] = 0.0f;
}

static inline dt_pos_t * _pop_stack(dt_ff_stack_t *stack)
{
  if(stack->pos > 0)
    stack->pos--;
  else
    dt_print(DT_DEBUG_ALWAYS, "[segmentation stack underflow]");
  return &stack->el[stack->pos];
}

static inline uint32_t _get_segment_id(dt_iop_segmentation_t *seg, const size_t loc)
{
  if(loc >= (size_t)(seg->width * (seg->height-seg->border)))
    return 0;

  const uint32_t id = seg->data[loc] & (DT_SEG_ID_MASK-1);
  return ((id < seg->nr) && (id > 1)) ? id : 0;
}

static gboolean _floodfill_segmentize(int yin,
                                      int xin,
                                      dt_iop_segmentation_t *seg,
                                      const int w,
                                      const int h,
                                      const int id,
                                      dt_ff_stack_t *stack)
{
  if(id >= seg->slots - 2) return FALSE;

  const int border = seg->border;
  uint32_t *d = seg->data;
  int xp = 0;
  int yp = 0;
  size_t rp = 0;
  int min_x = xin;
  int max_x = xin;
  int min_y = yin;
  int max_y = yin;
  int cnt = 0;
  stack->pos = 0;
  _clear_segment_slot(seg, id);

  _push_stack(xin, yin, stack);
  while(stack->pos)
  {
    dt_pos_t *coord = _pop_stack(stack);
    const int x = coord->xpos;
    const int y = coord->ypos;
    if(d[y*w+x] == 1)
    {
      int yUp = y - 1, yDown = y + 1;
      gboolean lastXUp = FALSE, lastXDown = FALSE, firstXUp = FALSE, firstXDown = FALSE;
      d[y*w+x] = id;
      cnt++;
      if(yUp >= border && d[yUp*w+x] == 1)
      {
        _push_stack(x, yUp, stack); firstXUp = lastXUp = TRUE;
      }
      else
      {
        xp = x;
        yp = yUp;
        rp = yp*w + xp;
        if(xp > border+1 && d[rp] == 0)
        {
          min_x = MIN(min_x, xp);
          max_x = MAX(max_x, xp);
          min_y = MIN(min_y, yp);
          max_y = MAX(max_y, yp);
          d[rp] = DT_SEG_ID_MASK | id;
        }
      }

      if(yDown < h-border && d[yDown*w+x] == 1)
      {
        _push_stack(x, yDown, stack); firstXDown = lastXDown = TRUE;
      }
      else
      {
        xp = x;
        yp = yDown;
        rp = yp*w + xp;
        if(yp < h-border-2 && d[rp] == 0)
        {
          min_x = MIN(min_x, xp);
          max_x = MAX(max_x, xp);
          min_y = MIN(min_y, yp);
          max_y = MAX(max_y, yp);
          d[rp] = DT_SEG_ID_MASK | id;
        }
      }

      int xr = x + 1;
      while(xr < w-border && d[y*w+xr] == 1)
      {
        d[y*w+xr] = id;
        cnt++;
        if(yUp >= border && d[yUp*w + xr] == 1)
        {
          if(!lastXUp) { _push_stack(xr, yUp, stack); lastXUp = TRUE; }
        }
        else
        {
          xp = xr;
          yp = yUp;
          rp = yp*w + xp;
          if(yp > border+1 && d[rp] == 0)
          {
            min_x = MIN(min_x, xp);
            max_x = MAX(max_x, xp);
            min_y = MIN(min_y, yp);
            max_y = MAX(max_y, yp);
            d[rp] = DT_SEG_ID_MASK | id;
          }
          lastXUp = FALSE;
        }

        if(yDown < h-border && d[yDown*w+xr] == 1)
        {
          if(!lastXDown) { _push_stack(xr, yDown, stack); lastXDown = TRUE; }
        }
        else
        {
          xp = xr;
          yp = yDown;
          rp = yp*w + xp;
          if(yp < h-border-2 && d[rp] == 0)
          {
            min_x = MIN(min_x, xp);
            max_x = MAX(max_x, xp);
            min_y = MIN(min_y, yp);
            max_y = MAX(max_y, yp);
            d[rp] = DT_SEG_ID_MASK | id;
          }
          lastXDown = FALSE;
        }
        xr++;
      }

      xp = xr;
      yp = y;
      rp = yp*w + xp;
      if(xp < w-border-2 && d[rp] == 0)
      {
        min_x = MIN(min_x, xp);
        max_x = MAX(max_x, xp);
        min_y = MIN(min_y, yp);
        max_y = MAX(max_y, yp);
        d[rp] = DT_SEG_ID_MASK | id;
      }

      int xl = x - 1;
      lastXUp = firstXUp;
      lastXDown = firstXDown;
      while(xl >= border && d[y*w+xl] == 1)
      {
        d[y*w+xl] = id;
        cnt++;
        if(yUp >= border && d[yUp*w+xl] == 1)
        {
          if(!lastXUp) { _push_stack(xl, yUp, stack); lastXUp = TRUE; }
        }
        else
        {
          xp = xl;
          yp = yUp;
          rp = yp*w + xp;
          if(yp > border+1 && d[rp] == 0)
          {
            min_x = MIN(min_x, xp);
            max_x = MAX(max_x, xp);
            min_y = MIN(min_y, yp);
            max_y = MAX(max_y, yp);
            d[rp] = DT_SEG_ID_MASK | id;
          }
          lastXUp = FALSE;
        }

        if(yDown < h-border && d[yDown*w+xl] == 1)
        {
          if(!lastXDown) { _push_stack(xl, yDown, stack); lastXDown = TRUE; }
        }
        else
        {
          xp = xl;
          yp = yDown;
          rp = yp*w + xp;
          if(yp < h-border-2 && d[rp] == 0)
          {
            min_x = MIN(min_x, xp);
            max_x = MAX(max_x, xp);
            min_y = MIN(min_y, yp);
            max_y = MAX(max_y, yp);
            d[rp] = DT_SEG_ID_MASK | id;
          }
          lastXDown = FALSE;
        }
        xl--;
      }

      d[y*w+x] = id;

      xp = xl;
      yp = y;
      rp = yp*w + xp;
      if(xp > border+1 && d[rp] == 0)
      {
        min_x = MIN(min_x, xp);
        max_x = MAX(max_x, xp);
        min_y = MIN(min_y, yp);
        max_y = MAX(max_y, yp);
        d[rp] = DT_SEG_ID_MASK | id;
      }
    }
  }

  const gboolean success = cnt > 3;
  if(!success) // To avoid oversegmentizing we only use segments with a minimum size of 4
  {
    // data in too In any case we want to revert border markings too
    for(int row = min_y; row <= max_y; row++)
    {
      for(int col = min_x; col <= max_x; col++)
      {
        size_t loc = (size_t)w*row + col;
        if(d[loc] == id)
          d[loc] = 1;
        else if(d[loc] == (id | DT_SEG_ID_MASK))
          d[loc] = 0;
      }
    }
  }
  else
  {
    seg->xmin[id] = min_x;
    seg->xmax[id] = max_x;
    seg->ymin[id] = min_y;
    seg->ymax[id] = max_y;

    seg->nr += 1;
    _clear_segment_slot(seg, id+1);
  }

  return success;
}

static void _segmentize_plane(dt_iop_segmentation_t *seg)
{
  dt_ff_stack_t stack;
  const int width = seg->width;
  const int height = seg->height;
  stack.size = (size_t)width * height / 32;
  stack.el = dt_alloc_align_type(dt_pos_t, stack.size);
  if(!stack.el)
  {
    dt_print(DT_DEBUG_ALWAYS, "[segmentize_plane] can't allocate segmentation stack");
    return;
  }
  const int border = seg->border;
  int id = 2;
  for(int row = border; row < height - border; row++)
  {
    for(int col = border; col < width - border; col++)
    {
      if(id >= (seg->slots - 2))
        goto finish;
      if(seg->data[(size_t)width * row + col] == 1)
      {
        if(_floodfill_segmentize(row, col, seg, width, height, id, &stack))
          id++;
      }
    }
  }

  finish:

  if(id >= (seg->slots - 2))
    dt_print(DT_DEBUG_ALWAYS, "[segmentize_plane] %ix%i number of segments exceeds maximum=%i",
             (int)width, (int)height, seg->slots);

  dt_free_align(stack.el);
}

// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
