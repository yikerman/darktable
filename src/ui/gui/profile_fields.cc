/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "codecs/icc.h"
#include "codecs/input.h"
#include "core/work_queue.h"
#include "ui/gtk_ffi.hpp"
#include "ui/gui/preferences_dialogs.hpp"

#include <algorithm>
#include <glib/gi18n.h>

namespace dt::files
{
namespace fs = std::filesystem;

static fs::path
_folder (const fs::path &root, profile_role role)
{
  return root / "color" / (role == profile_role::output ? "out" : "in");
}

static bool
_deliverable (const pinned_asset &asset)
{
  for (int i = 0; i < DT_INTENT_LAST; ++i)
    try
      {
        bind_target ({ DT_COLORSPACE_FILE, "", dt_iop_color_intent_t (i), 0,
                       DT_HDR_REFERENCE_WHITE_NITS },
                     asset);
        return true;
      }
    catch (const std::invalid_argument &)
      {
        // a printer may only have a table for one intent
      }
  return false;
}

static std::vector<profile_file>
_scan (const fs::path &config, const fs::path &data, profile_role role,
       std::stop_token stop)
{
  std::vector<profile_file> files;
  std::error_code error;
  const bool output = role == profile_role::output;
  auto folder = _folder (config, role);
  if (!fs::is_directory (folder, error))
    {
      if (data.empty ())
        return files;
      folder = _folder (data, role);
    }
  for (fs::directory_iterator it (folder, error);
       it != fs::directory_iterator (); it.increment (error))
    {
      check_canceled (stop);
      const auto &file = it->path ();
      const auto suffix = file.extension ().string ();
      const auto path = file.string ();
      if ((g_ascii_strcasecmp (suffix.c_str (), ".icc")
           && g_ascii_strcasecmp (suffix.c_str (), ".icm"))
          || !it->is_regular_file (error)
          || !g_utf8_validate (path.c_str (), -1, nullptr)
          || (output && path.size () >= DT_IOP_COLOR_ICC_LEN))
        continue;
      auto asset = pinned_asset::read (file);
      if (!asset)
        continue;
      if (output)
        {
          if (!_deliverable (*asset))
            continue;
        }
      else
        try
          {
            icc::open (*asset);
          }
        catch (const std::invalid_argument &)
          {
            continue;
          }
      auto name = profile_name (*asset);
      if (name.empty () || !g_utf8_validate (name.c_str (), -1, nullptr))
        name = file.filename ().string ();
      files.push_back ({ std::move (name), path, std::move (*asset) });
    }
  std::ranges::sort (files,
                     [] (const auto &a, const auto &b)
                       {
                         g_autofree char *first
                             = g_utf8_casefold (a.name.c_str (), -1);
                         g_autofree char *second
                             = g_utf8_casefold (b.name.c_str (), -1);
                         const int order = g_strcmp0 (first, second);
                         return order ? order < 0 : a.path < b.path;
                       });
  return files;
}

installed_profiles
discover_profiles (const fs::path &config, std::stop_token stop, fs::path data)
{
  if (data.empty ())
    {
      std::error_code error;
      const auto exe = fs::read_symlink ("/proc/self/exe", error);
      if (!error)
        data = exe.parent_path ().parent_path () / "share/darktable";
    }
  return { config, data, _scan (config, data, profile_role::input, stop),
           _scan (config, data, profile_role::output, stop) };
}

std::shared_ptr<profile_library>
profiles_for (GtkWindow *window)
{
  using library = std::shared_ptr<profile_library>;
  if (auto *current = gtk::attached<library> (window))
    return *current;
  return gtk::attach<library> (window, std::make_shared<profile_library> ());
}

void
profile_library::when_ready (receiver receive)
{
  if (installed)
    receive (*installed);
  else
    waiting.push_back (std::move (receive));
}

void
profile_library::publish (installed_profiles found)
{
  installed = std::move (found);
  for (const auto &receive : std::exchange (waiting, {}))
    receive (*installed);
}

void
profile_library::tooltip (GtkWidget *target, profile_role role,
                          const char *purpose, std::string prefix)
{
  when_ready (
      [widget = gtk::weak (target), role, label = std::string (purpose),
       prefix = std::move (prefix)] (const installed_profiles &found)
        {
          if (!widget)
            return;
          const auto user = _folder (found.config, role);
          const auto system = _folder (found.data, role);
          g_autofree char *text
              = found.data.empty ()
                    ? g_markup_printf_escaped (
                          _ ("darktable loads %s from\n<b>%s</b>"),
                          label.c_str (), user.c_str ())
                    : g_markup_printf_escaped (
                          _ ("darktable loads %s from\n<b>%s</b>\n"
                             "or, if this directory does not exist, "
                             "from\n<b>%s</b>"),
                          label.c_str (), user.c_str (), system.c_str ());
          gtk_widget_set_tooltip_markup (widget.get (),
                                         (prefix + text).c_str ());
        });
}

struct profile_fields::choices
{
  struct entry
  {
    dt_colorspaces_color_profile_type_t type;
    std::optional<profile_file> file{};
  };
  std::vector<entry> rows;
  bool refreshing = false, edited = false;

  unsigned
  index (dt_colorspaces_color_profile_type_t type,
         std::string_view path = {}) const
  {
    if (type == DT_COLORSPACE_FILE)
      for (std::size_t i = 0; i < rows.size (); ++i)
        if (rows[i].file && rows[i].file->path == path)
          return i;
    const auto it = std::ranges::find (rows, type, &entry::type);
    if (it == rows.end ())
      throw std::invalid_argument (_ ("unsupported profile"));
    return it - rows.begin ();
  }
};

bound_target
bind_profile (dt_color_target_t settings, const std::string &path)
{
  if (settings.type != DT_COLORSPACE_FILE)
    return bind_target (settings);
  const auto profile = pinned_asset::read (path);
  if (!profile)
    throw std::invalid_argument (_ ("cannot read ICC profile"));
  if (path.size () >= sizeof settings.filename)
    throw std::invalid_argument (_ ("ICC filename too long"));
  std::ranges::copy (path, settings.filename);
  settings.filename[path.size ()] = 0;
  return bind_target (settings, profile);
}

profile_fields::profile_fields (GtkBox *body, const dt_color_target_t &initial,
                                bool allow_image, bool allow_xyz,
                                const char *profile_label,
                                const char *intent_label)
    : options (std::make_shared<choices> ())
{
  std::vector<const char *> names;
  for (const auto &[profile, name] : profiles)
    if (output_choice (profile, allow_xyz)
        || (allow_image && profile == DT_COLORSPACE_NONE))
      {
        names.push_back (_ (name));
        options->rows.push_back ({ profile });
      }
  type = choice (body, profile_label, names, options->index (initial.type));
  icc = path (body, _ ("ICC file"), file_choice::open, initial.filename);
  intent = choice (body, intent_label,
                   { _ ("perceptual"), _ ("relative colorimetric"),
                     _ ("saturation"), _ ("absolute colorimetric") },
                   initial.intent);
  bpc = toggle (body, _ ("black point compensation"), initial.bpc);
  peak = number (body, _ ("peak (nits)"), DT_HDR_REFERENCE_WHITE_NITS,
                 DT_HDR_PQ_PEAK_NITS,
                 initial.peak ? initial.peak : DT_HDR_DEFAULT_PEAK_NITS);
  changed (intent,
           [control = gtk::weak (GTK_WIDGET (bpc))] (unsigned i)
             {
               if (control)
                 gtk_widget_set_sensitive (
                     control.get (), i == DT_INTENT_RELATIVE_COLORIMETRIC);
             });
  const auto row = [] (auto *control)
    { return gtk::weak (gtk_widget_get_parent (GTK_WIDGET (control))); };
  changed (type,
           [options = options, path = row (icc), intent = row (intent),
            peak = row (peak), bpc = gtk::weak (GTK_WIDGET (bpc))] (unsigned i)
             {
               // a retained chooser can outlive the other fields
               if (!path || !intent || !peak || !bpc)
                 return;
               const auto t = options->rows.at (i).type;
               const bool own = t != DT_COLORSPACE_NONE;
               gtk_widget_set_visible (path.get (), t == DT_COLORSPACE_FILE);
               gtk_widget_set_visible (intent.get (), own);
               gtk_widget_set_visible (bpc.get (), own);
               gtk_widget_set_visible (
                   peak.get (),
                   t == DT_COLORSPACE_FILE || linear_working (t)
                       || dt_colorspaces_hdr_transfer (t) == DT_HDR_PQ);
             });
}

void
profile_fields::install (profile_library &library)
{
  library.tooltip (GTK_WIDGET (type), profile_role::output,
                   _ ("output ICC profiles"));
  gtk::on (type, "notify::selected",
           [model = options, entry = gtk::weak (icc)] (GtkDropDown *drop)
             {
               if (!model->refreshing)
                 model->edited = true;
               const auto &file = model->rows.at (read (drop)).file;
               if (!entry || !file)
                 return;
               if (!model->refreshing)
                 {
                   model->refreshing = true;
                   gtk_editable_set_text (GTK_EDITABLE (entry.get ()),
                                          file->path.c_str ());
                   model->refreshing = false;
                 }
               gtk_editable_set_position (GTK_EDITABLE (entry.get ()), -1);
             });
  gtk::on (icc, "changed",
           [model = options, drop = gtk::weak (type)]
             {
               if (model->refreshing)
                 return;
               model->edited = true;
               if (drop && model->rows.at (read (drop.get ())).file)
                 gtk_drop_down_set_selected (
                     drop.get (), model->index (DT_COLORSPACE_FILE));
             });
  library.when_ready (
      [model = options, drop = gtk::weak (type),
       entry = gtk::weak (icc)] (const installed_profiles &found)
        {
          if (!drop || !entry)
            return;
          auto *labels
              = GTK_STRING_LIST (gtk_drop_down_get_model (drop.get ()));
          for (const auto &item : found.output)
            {
              model->rows.push_back ({ DT_COLORSPACE_FILE, item });
              gtk_string_list_append (labels, item.name.c_str ());
            }
          // only a restored path may be matched by a late inventory
          if (model->edited)
            return;
          const auto &current = model->rows.at (read (drop.get ()));
          const auto selected
              = model->index (current.type, read (entry.get ()));
          model->refreshing = true;
          gtk_drop_down_set_selected (drop.get (), selected);
          model->refreshing = false;
        });
}

bool
profile_fields::refreshing () const
{
  return options->refreshing;
}

std::optional<pinned_asset>
profile_fields::installed () const
{
  const auto &file = options->rows.at (read (type)).file;
  return file ? std::optional (file->asset) : std::nullopt;
}

std::optional<bound_target>
profile_fields::target () const
{
  auto target = settings ();
  if (target.type == DT_COLORSPACE_NONE)
    return {};
  if (const auto profile = installed ())
    return bind_target (target, profile);
  target.filename[0] = 0;
  return bind_profile (target, read (icc));
}

dt_color_target_t
profile_fields::settings () const
{
  const auto &row = options->rows.at (read (type));
  dt_color_target_t values{ row.type, "",
                            dt_iop_color_intent_t (read (intent)), read (bpc),
                            float (read (peak)) };
  const auto file = row.file ? row.file->path : read (icc);
  g_strlcpy (values.filename, file.c_str (), sizeof values.filename);
  return values;
}

void
profile_fields::set (const dt_color_target_t &values) const
{
  const auto selected = options->index (values.type, values.filename);
  options->edited = false;
  options->refreshing = true;
  gtk_editable_set_text (GTK_EDITABLE (icc), values.filename);
  gtk_drop_down_set_selected (type, selected);
  options->refreshing = false;
  gtk_drop_down_set_selected (intent, values.intent);
  gtk_check_button_set_active (bpc, values.bpc);
  gtk_spin_button_set_value (peak, values.peak);
}
}
