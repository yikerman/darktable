/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "photobook.h"
#include "session/storage/share.hpp"

#include <algorithm>
#include <glib/gi18n.h>

namespace dt::share::detail
{
static std::string
_escape (const std::string &value)
{
  std::string escaped;
  for (const unsigned char c : value)
    switch (c)
      {
      case '\\':
        escaped += "\\textbackslash{}";
        break;
      case '~':
        escaped += "\\textasciitilde{}";
        break;
      case '^':
        escaped += "\\textasciicircum{}";
        break;
      case '&':
      case '%':
      case '#':
      case '$':
      case '_':
      case '{':
      case '}':
        escaped += '\\';
        escaped += c;
        break;
      default:
        escaped += c < 32 ? ' ' : c;
      }
  return escaped;
}

std::string
book_name (const export_output &photo, std::size_t index)
{
  // TeX scans comments, braces and control sequences even inside filename
  // arguments
  const auto name = photo.path.filename ().string ();
  const char *suffix = photo.format == export_format::jpeg  ? ".jpg"
                       : photo.format == export_format::png ? ".png"
                                                            : ".pdf";
  if (name.ends_with (suffix)
      && std::ranges::all_of (name,
                              [] (char c)
                                {
                                  return g_ascii_isalnum (c) || c == '.'
                                         || c == '-' || c == '_';
                                }))
    return name;
  return "photobook-" + std::to_string (index + 1) + suffix;
}

void
latex (report &result, const photo_batch &batch, const book &settings,
       std::stop_token stop)
{
  const auto folder = result.photos.front ().path.parent_path ();
  // photobook.cls inserts its arguments verbatim into PDF syntax. supply
  // the actual title and author via LaTeX and hyperref after loading it
  std::string page = R"tex(\newcommand{\dttitle}{darktable}
\newcommand{\dtauthor}{}
\newcommand{\dtsubject}{}
\newcommand{\dtkeywords}{}
\documentclass{photobook}
\color{white}
\pagecolor{black}
)tex";
  const auto title = _escape (settings.title),
             author = _escape (settings.author);
  page += "\\title{" + title + "}\n\\author{" + author
          + "}\n\\date{}\n"
            "\\hypersetup{pdftitle={"
          + title + "},pdfauthor={" + author
          + "}}\n"
            "\\begin{document}\n\\maketitle\n\\pagestyle{empty}\n";
  for (std::size_t i = 0; i < result.photos.size (); ++i)
    {
      check_canceled (stop);
      const auto &photo = result.photos[i];
      const auto name = book_name (batch.items[i].output, i);
      const auto bytes = verified (photo);
      if (name != photo.path.filename ())
        companion (result, folder / name, bytes, stop);
      page += "\\begin{minipage}{\\imgwidth}%\n\\drawtrimcorners%\n\\vskip0pt "
              "plus 1filll\n"
              "\\centering\\includegraphics[width=\\imgwidth,height="
              "\\imgheight,keepaspectratio]{./"
              + name + "}\n\\end{minipage}\n\\newpage\n";
    }
  page += "\\end{document}\n";
  document (result, folder / "photobook.cls", photobook, stop);
  document (result, folder / "main.tex", page, stop);
}
}
