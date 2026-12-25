/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "gui/preferences.hpp"
#include "gui/preferences_dialogs.hpp"

#include <glib/gi18n.h>
#include <algorithm>

namespace dt
{
namespace
{
struct profile_choice
{
  dt_colorspaces_color_profile_type_t type;
  const char *name;
};

constexpr profile_choice profiles[]{
  {DT_COLORSPACE_SRGB, "sRGB"},
  {DT_COLORSPACE_LIN_REC709, N_("linear Rec. 709")},
  {DT_COLORSPACE_LIN_REC2020, N_("linear Rec. 2020")},
  {DT_COLORSPACE_DISPLAY_P3, "Display P3"},
  {DT_COLORSPACE_ADOBERGB, "Adobe RGB"},
  {DT_COLORSPACE_PROPHOTO_RGB, N_("linear ProPhoto RGB")},
  {DT_COLORSPACE_REC709, "Rec. 709"},
  {DT_COLORSPACE_SRGB_TRC_REC2020, "Rec. 2020 (sRGB)"},
  {DT_COLORSPACE_PQ_REC2020, "Rec. 2020 PQ"},
  {DT_COLORSPACE_PQ_P3, "P3 PQ"},
  {DT_COLORSPACE_HLG_REC2020, "Rec. 2020 HLG"},
  {DT_COLORSPACE_HLG_P3, "P3 HLG"},
  {DT_COLORSPACE_FILE, N_("ICC file")},
  {DT_COLORSPACE_NONE, N_("image output")}
};

unsigned _index(dt_colorspaces_color_profile_type_t type)
{
  auto it = std::ranges::find(profiles, type, &profile_choice::type);
  if(it == std::end(profiles)) throw std::invalid_argument(_("unsupported profile"));
  return it - profiles;
}

std::vector<const char *> _names(bool external, bool image)
{
  std::vector<const char *> names;
  for(auto [type, name] : profiles)
    if((external || type != DT_COLORSPACE_FILE) && (image || type != DT_COLORSPACE_NONE))
      names.push_back(_(name));
  return names;
}

bound_target _bind(dt_color_target_t settings, const std::string &path)
{
  if(settings.type != DT_COLORSPACE_FILE) return bind_target(settings);
  const auto profile = pinned_asset::read(path);
  if(!profile) throw std::invalid_argument(_("cannot read ICC profile"));
  if(path.size() >= sizeof settings.filename) throw std::invalid_argument(_("ICC filename too long"));
  std::ranges::copy(path, settings.filename);
  settings.filename[path.size()] = 0;
  return bind_target(settings, profile);
}

std::filesystem::path _config()
{
  return std::filesystem::path(g_get_user_config_dir()) / "darktable" / "desktop-gtk4.ini";
}

[[noreturn]] void _error(GError *error)
{
  std::runtime_error failure(error->message);
  g_error_free(error);
  throw failure;
}

void _settings(GKeyFile *file, desktop_preferences &p, bool write)
{
  auto number = [=](const char *group, const char *key, int value, int min, int max) -> int {
    if(write) g_key_file_set_integer(file, group, key, value);
    else if(g_key_file_has_key(file, group, key, nullptr))
    {
      GError *error = nullptr;
      value = g_key_file_get_integer(file, group, key, &error);
      if(error) _error(error);
    }
    if(value < min || value > max) throw std::invalid_argument(std::string(_("invalid preference")) + " - " + key);
    return value;
  };
  auto text = [=](const char *group, const char *key, const std::string &value) -> std::string {
    if(write) g_key_file_set_string(file, group, key, value.c_str());
    else if(g_key_file_has_key(file, group, key, nullptr))
    {
      GError *error = nullptr;
      g_autofree char *s = g_key_file_get_string(file, group, key, &error);
      if(error) _error(error);
      return s;
    }
    return value;
  };

  auto &i = p.imports;
  i.output = dt_colorspaces_color_profile_type_t(number("import", "output", i.output, 1, DT_COLORSPACE_LAST - 1));
  _index(i.output);
  i.recursive = number("import", "recursive", i.recursive, 0, 1);
  i.ignore_jpeg = number("import", "ignore_jpeg", i.ignore_jpeg, 0, 1);
  for(auto key : {"title", "description", "artist", "copyright"})
  {
    auto value = text("import", key, i.metadata[key]);
    if(value.empty()) i.metadata.erase(key);
    else i.metadata[key] = std::move(value);
  }

  constexpr auto mib = 1u << 20;
  auto &e = p.execution;
  e.device = backend(number("processing", "device", int(e.device), 0, 2));
  e.edge = number("processing", "tile", e.edge, 32, 8192);
  e.work_bytes = std::size_t(number("processing", "work_mib", e.work_bytes / mib, 64, 65536)) * mib;
  e.cache_bytes = std::size_t(number("processing", "cache_mib", e.cache_bytes / mib, 0, 65536)) * mib;

  auto m = p.monitor.settings;
  m.type = dt_colorspaces_color_profile_type_t(number("display", "type", m.type, 0, DT_COLORSPACE_LAST - 1));
  _index(m.type);
  m.intent = dt_iop_color_intent_t(number("display", "intent", m.intent, 0, DT_INTENT_LAST - 1));
  m.bpc = number("display", "bpc", m.bpc, 0, 1);
  m.peak = number("display", "peak", m.peak, DT_HDR_REFERENCE_WHITE_NITS, DT_HDR_PQ_PEAK_NITS);
  auto path = text("display", "profile", m.filename);
  if(!write)
  {
    m.filename[0] = 0;
    p.monitor = _bind(m, path);
  }
  if(p.monitor.model != color_model::rgb) throw std::invalid_argument(_("the display requires RGB"));

  auto &t = p.theme;
  t.colors = palette(number("ui", "palette", int(t.colors), 0, 3));
  t.highlight = accent(number("ui", "accent", int(t.highlight), 0, 6));
  t.focused = accent(number("ui", "focused", int(t.focused), 0, 6));
  t.expanded = accent(number("ui", "expanded", int(t.expanded), 0, 6));
  t.icons = number("ui", "icons", t.icons, 0, 1);
  t.compact = number("ui", "compact", t.compact, 0, 1);
  t.rounded_headers = number("ui", "rounded", t.rounded_headers, 0, 1);
  t.stylesheet = text("ui", "stylesheet", t.stylesheet);
  p.slideshow_delay = number("ui", "slideshow_delay", p.slideshow_delay, 1, 60);
}
}

desktop_preferences load_preferences()
{
  desktop_preferences p;
  const auto path = _config();
  if(!std::filesystem::exists(path)) return p;
  g_autoptr(GKeyFile) file = g_key_file_new();
  GError *error = nullptr;
  if(!g_key_file_load_from_file(file, path.c_str(), G_KEY_FILE_NONE, &error)) _error(error);
  _settings(file, p, false);
  return p;
}

void save_preferences(const desktop_preferences &preferences)
{
  auto p = preferences;
  g_autoptr(GKeyFile) file = g_key_file_new();
  _settings(file, p, true);
  const auto path = _config();
  std::filesystem::create_directories(path.parent_path());
  GError *error = nullptr;
  gsize length;
  g_autofree char *data = g_key_file_to_data(file, &length, &error);
  if(!data) _error(error);
  const auto flags = GFileSetContentsFlags(G_FILE_SET_CONTENTS_CONSISTENT | G_FILE_SET_CONTENTS_DURABLE);
  if(!g_file_set_contents_full(path.c_str(), data, length, flags, 0600, &error)) _error(error);
}

files::profile_fields::profile_fields(GtkBox *body, const dt_color_target_t &initial, bool allow_image)
{
  type = choice(body, _("profile"), _names(true, allow_image), _index(initial.type));
  icc = path(body, _("ICC file"), file_choice::open, initial.filename);
  intent = choice(body, _("intent"), {_("perceptual"), _("relative colorimetric"), _("saturation"),
                                      _("absolute colorimetric")}, initial.intent);
  bpc = toggle(body, _("black point compensation"), initial.bpc);
  peak = number(body, _("peak (nits)"), DT_HDR_REFERENCE_WHITE_NITS, DT_HDR_PQ_PEAK_NITS,
                initial.peak ? initial.peak : DT_HDR_DEFAULT_PEAK_NITS);
  changed(intent, [control = bpc](unsigned i) {
    gtk_widget_set_sensitive(GTK_WIDGET(control), i == DT_INTENT_RELATIVE_COLORIMETRIC);
  });
  changed(type, [f = *this](unsigned i) {
    const auto t = profiles[i].type;
    const bool own = t != DT_COLORSPACE_NONE;
    gtk_widget_set_visible(gtk_widget_get_parent(GTK_WIDGET(f.icc)), t == DT_COLORSPACE_FILE);
    gtk_widget_set_visible(gtk_widget_get_parent(GTK_WIDGET(f.intent)), own);
    gtk_widget_set_visible(GTK_WIDGET(f.bpc), own);
    gtk_widget_set_visible(gtk_widget_get_parent(GTK_WIDGET(f.peak)), t == DT_COLORSPACE_FILE
       || t == DT_COLORSPACE_LIN_REC709 || t == DT_COLORSPACE_LIN_REC2020 || t == DT_COLORSPACE_PROPHOTO_RGB
       || dt_colorspaces_hdr_transfer(t) == DT_HDR_PQ);
  });
}

std::optional<bound_target> files::profile_fields::target() const
{
  const auto profile = profiles[read(type)].type;
  if(profile == DT_COLORSPACE_NONE) return {};
  return _bind({profile, "", dt_iop_color_intent_t(read(intent)), read(bpc), float(read(peak))}, read(icc));
}

dt_color_target_t files::profile_fields::settings() const
{
  dt_color_target_t values{profiles[read(type)].type, "", dt_iop_color_intent_t(read(intent)), read(bpc),
                           float(read(peak))};
  g_strlcpy(values.filename, read(icc).c_str(), sizeof values.filename);
  return values;
}

void files::profile_fields::set(const dt_color_target_t &values) const
{
  gtk_drop_down_set_selected(type, _index(values.type));
  gtk_editable_set_text(GTK_EDITABLE(icc), values.filename);
  gtk_drop_down_set_selected(intent, values.intent);
  gtk_check_button_set_active(bpc, values.bpc);
  gtk_spin_button_set_value(peak, values.peak);
}

void show_preferences(GtkWindow *parent, const desktop_preferences &p,
                      std::function<void(desktop_preferences)> apply)
{
  using namespace files;
  form dialog(parent, _("preferences"));
  auto *imports = section(dialog.body, _("defaults for new photographs"));
  auto *output = choice(imports, _("output profile"), _names(false, false), _index(p.imports.output));
  auto *recursive = toggle(imports, _("include subfolders"), p.imports.recursive);
  auto *ignore = toggle(imports, _("ignore JPEG files in folders"), p.imports.ignore_jpeg);
  metadata_inputs metadata(imports, p.imports.metadata);

  auto *execution = section(dialog.body, _("processing"));
  auto *device = choice(execution, _("device"), {"CPU", "OpenCL", "Vulkan"}, unsigned(p.execution.device));
  auto *tile = number(execution, _("tile size (pixels)"), 32, 8192, p.execution.edge);
  auto *work = number(execution, _("working memory (MiB)"), 64, 65536, p.execution.work_bytes >> 20);
  auto *cache = number(execution, _("cache (MiB)"), 0, 65536, p.execution.cache_bytes >> 20);

  profile_fields display(section(dialog.body, _("display")), p.monitor.settings, false);
  auto *ui = section(dialog.body, _("interface"));
  auto *colors = choice(ui, _("theme"), {_("gray"), _("dark"), _("darker"), _("high contrast")},
                        unsigned(p.theme.colors));
  auto *compact = toggle(ui, _("compact spacing"), p.theme.compact);
  auto *icons = toggle(ui, _("module icons"), p.theme.icons);
  auto *rounded = toggle(ui, _("rounded headers"), p.theme.rounded_headers);
  const std::vector<const char *> accents{_("default"), _("light"), _("dark"), _("green"), _("blue"),
                                          _("yellow"), _("orange")};
  auto *accent_color = choice(ui, _("accent"), accents, unsigned(p.theme.highlight));
  auto *focused = choice(ui, _("focused module"), accents, unsigned(p.theme.focused));
  auto *expanded = choice(ui, _("expanded module"), accents, unsigned(p.theme.expanded));
  auto *css = path(ui, _("custom stylesheet"), file_choice::open, p.theme.stylesheet);
  auto *delay = number(ui, _("slideshow delay (seconds)"), 1, 60, p.slideshow_delay);

  dialog.accept(_("apply"), [=] {
    desktop_preferences next;
    next.imports = {profiles[read(output)].type, metadata.get(), read(recursive), read(ignore)};
    next.execution = {backend(read(device)), read(tile), std::size_t(read(work)) << 20,
                      std::size_t(read(cache)) << 20};
    next.monitor = display.target().value();
    if(next.monitor.model != color_model::rgb) throw std::invalid_argument(_("the display requires RGB"));
    next.theme = {palette(read(colors)), read(icons), read(compact), read(rounded),
                  accent(read(accent_color)), accent(read(focused)), accent(read(expanded)), read(css)};
    next.slideshow_delay = read(delay);
    apply(std::move(next));
  });
}
}
