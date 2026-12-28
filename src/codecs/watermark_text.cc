/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "codecs/watermark_text.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <format>
#include <pango/pango.h>
#include <stdexcept>

namespace dt
{
pinned_asset
expand_watermark_svg (const pinned_asset &svg, std::string_view text,
                      const std::string &font, std::array<float, 3> color,
                      output_variables variables)
{
  const auto bytes = svg.bytes ();
  const auto *raw = std::bit_cast<const char *> (bytes.data ());
  if (bytes.empty () || !g_utf8_validate (raw, bytes.size (), nullptr)
      || !g_utf8_validate (font.data (), font.size (), nullptr)
      || (!text.empty ()
          && !g_utf8_validate (text.data (), text.size (), nullptr)))
    throw std::invalid_argument ("invalid watermark text");
  g_autoptr (GString) document = g_string_new_len (raw, bytes.size ());
  const auto substitute = [&] (const char *token, std::string_view value)
    {
      g_autofree auto *escaped
          = g_markup_escape_text (value.data (), value.size ());
      g_string_replace (document, token, escaped, 0);
    };
  if (!text.empty ())
    substitute ("$(WATERMARK_TEXT)", text);
  g_autoptr (PangoFontDescription) description
      = pango_font_description_from_string (font.c_str ());
  const char *family = pango_font_description_get_family (description);
  const auto style = pango_font_description_get_style (description);
  substitute ("$(WATERMARK_FONT_FAMILY)", family ? family : "");
  substitute ("$(WATERMARK_FONT_STYLE)",
              style == PANGO_STYLE_OBLIQUE  ? "oblique"
              : style == PANGO_STYLE_ITALIC ? "italic"
                                            : "normal");
  substitute (
      "$(WATERMARK_FONT_WEIGHT)",
      std::to_string (pango_font_description_get_weight (description)));
  const auto channel = [] (float value)
    {
      if (!std::isfinite (value))
        throw std::invalid_argument ("invalid watermark color");
      return std::lround (255. * std::clamp (value, 0.f, 1.f));
    };
  substitute ("$(WATERMARK_COLOR)",
              std::format ("rgb({},{},{})", channel (color[0]),
                           channel (color[1]), channel (color[2])));
  variables.jobcode = "infos";
  variables.sequence = 0;
  variables.html_newline = true;
  const auto result = expand_variables ({ document->str, document->len },
                                        variables, variable_context::svg);
  return pinned_asset ({ std::bit_cast<const std::uint8_t *> (result.data ()),
                         result.size () });
}
}
