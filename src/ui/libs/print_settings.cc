/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ui/libs/print_settings.hpp"

#include <algorithm>
#include <cmath>
#include <glib/gi18n.h>

namespace dt::printing
{
namespace
{
constexpr double mm[]{ 1, 10, 25.4 };

void
_choices (GtkDropDown *drop, const std::vector<std::string> &labels)
{
  auto *items = gtk_string_list_new (nullptr);
  for (const auto &label : labels)
    gtk_string_list_append (items, label.c_str ());
  gtk_drop_down_set_model (drop, G_LIST_MODEL (items));
  g_object_unref (items);
}

constexpr char current[] = "settings", prefix[] = "preset ";

std::string
_preset_value (GKeyFile *file)
{
  gsize size = 0;
  g_autofree char *data = g_key_file_to_data (file, &size, nullptr);
  return { data, size };
}

std::string
_name (const stock &paper)
{
  const auto &name = paper.label.empty () ? paper.name : paper.label;
  return paper.hardware == margins{} ? name + _ (" (borderless)") : name;
}

std::string
_name (const medium &m)
{
  return m.label.empty () ? m.name : m.label;
}
std::string
_name (const printer &p)
{
  return p.name;
}

std::vector<std::string>
_names (const auto &items)
{
  std::vector<std::string> result;
  for (const auto &item : items)
    result.push_back (_name (item));
  return result;
}

unsigned
_find (const std::vector<std::string> &names, const std::string &name,
       unsigned missing = 0)
{
  const auto it = std::ranges::find (names, name);
  return it == names.end () ? missing : it - names.begin ();
}
}

controls::controls (GtkBox *root, std::vector<std::string> names,
                    std::function<void (action)> callback,
                    std::optional<std::filesystem::path> host_config)
    : settings_file ((host_config
                          ? *host_config
                          : std::filesystem::path (g_get_user_config_dir ())
                                / "darktable")
                     / "print-gtk4.ini"),
      styles (std::move (names)), respond (std::move (callback))
{
  const bool hosted = host_config.has_value ();
  if (hosted)
    files::compact (root);
  const auto button = [&] (GtkBox *row, const char *text, action a)
    { return files::button (row, text, [a, call = respond] { call (a); }); };
  auto *buttons = GTK_BOX (gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 6));
  gtk_box_append (root, GTK_WIDGET (buttons));
  submit = button (buttons, _ ("print"), action::print);
  gtk_widget_add_css_class (submit, "suggested-action");
  cancel = button (buttons, _ ("cancel"), action::cancel);
  button (buttons, _ ("refresh proof"), action::preview);

  settings = gtk_box_new (GTK_ORIENTATION_VERTICAL, 12);
  if (hosted)
    gtk_box_append (root, settings);
  else
    {
      auto *scroll = GTK_SCROLLED_WINDOW (gtk_scrolled_window_new ());
      gtk_widget_set_vexpand (GTK_WIDGET (scroll), true);
      gtk_scrolled_window_set_policy (scroll, GTK_POLICY_NEVER,
                                      GTK_POLICY_AUTOMATIC);
      gtk_box_append (root, GTK_WIDGET (scroll));
      gtk_scrolled_window_set_child (scroll, settings);
    }

  auto *device = files::group (GTK_BOX (settings), _ ("printer"), true);
  discover = button (device, _ ("find printers"), action::discover);
  queue = files::choice (device, _ ("printer"), { _ ("no printer selected") },
                         0);
  paper = files::choice (device, _ ("paper"), { "A4" }, 0);
  medium = files::choice (device, _ ("media"), { _ ("printer default") }, 0);
  title = files::text (device, _ ("job title"), {});
  gtk_entry_set_placeholder_text (title, _ ("name of the photo"));
  dpi = files::number (device, _ ("resolution (dpi)"), 1, 5000, 300);
  force = files::toggle (device, _ ("send orientation to driver"), false);

  auto *profile_box
      = files::group (GTK_BOX (settings), _ ("printer color"), hosted);
  profile = files::path (profile_box, _ ("printer ICC profile"),
                         file_choice::open, {});
  gtk_entry_set_placeholder_text (profile, _ ("managed by driver"));
  intent = files::choice (profile_box, _ ("intent"),
                          { _ ("perceptual"), _ ("relative colorimetric"),
                            _ ("saturation"), _ ("absolute colorimetric") },
                          1);
  bpc = files::toggle (profile_box, _ ("black point compensation"), true);
  simulate = files::toggle (profile_box, _ ("simulate paper"), false);
  bits = files::choice (profile_box, _ ("precision"),
                        { _ ("8 bit"), _ ("16 bit"), _ ("automatic") }, 2);
  proof = button (profile_box, _ ("softproof"), action::proof);
  gtk_widget_set_tooltip_text (
      proof, _ ("softproof in darkroom with these printer settings"));

  auto *sheet = files::group (GTK_BOX (settings), _ ("page"), true);
  orientation = files::choice (sheet, _ ("orientation"),
                               { _ ("portrait"), _ ("landscape") }, 0);
  unit = files::choice (sheet, _ ("unit"), { _ ("mm"), _ ("cm"), _ ("inch") },
                        0);
  lock = files::toggle (sheet, _ ("link margins"), false);
  const char *sides[]{ _ ("top margin"), _ ("right margin"),
                       _ ("bottom margin"), _ ("left margin") };
  for (int i = 0; i < 4; ++i)
    margin[i] = files::number (sheet, sides[i], 0, 5080, 17);
  grid = files::toggle (sheet, _ ("display grid"), false);
  snap = files::toggle (sheet, _ ("snap to grid"), false);
  pitch = files::number (sheet, _ ("grid spacing"), 1, 5080, 10);

  auto *area = files::group (GTK_BOX (settings), _ ("layout"), !hosted);
  const auto layout_row = [] (GtkBox *parent)
    {
      auto *row = GTK_BOX (gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 6));
      gtk_box_set_homogeneous (row, true);
      gtk_box_append (parent, GTK_WIDGET (row));
      return row;
    };
  auto *row = layout_row (area);
  button (row, _ ("use selection"), action::select);
  button (row, _ ("add photo"), action::add);
  row = layout_row (area);
  gtk_widget_set_tooltip_text (button (row, _ ("add area"), action::area),
                               _ ("drag on the page to place the area, then "
                                  "drop a photo on it"));
  button (row, _ ("clear"), action::clear);
  editing = gtk_box_new (GTK_ORIENTATION_VERTICAL, 4);
  gtk_box_append (area, editing);
  auto *box = GTK_BOX (editing);
  row = layout_row (box);
  button (row, _ ("fill page"), action::full);
  button (row, _ ("remove photo"), action::remove);
  align = files::choice (
      box, _ ("alignment"),
      { _ ("top left"), _ ("top"), _ ("top right"), _ ("left"), _ ("center"),
        _ ("right"), _ ("bottom left"), _ ("bottom"), _ ("bottom right") },
      4);
  fill = files::toggle (box, _ ("crop to fill the box"), false);
  const char *positions[]{ _ ("left"), _ ("top"), _ ("width"), _ ("height") };
  for (int i = 0; i < 4; ++i)
    bounds[i] = files::number (box, positions[i], 0, 5080, 0);

  auto *color = files::group (GTK_BOX (settings), _ ("image output"));
  output = std::make_unique<files::profile_fields> (
      color,
      dt_color_target_t{ DT_COLORSPACE_NONE, "", DT_INTENT_PERCEPTUAL, 0,
                         DT_HDR_REFERENCE_WHITE_NITS },
      true);
  std::vector<const char *> choices{ _ ("none") };
  for (const auto &name : styles)
    choices.push_back (name.c_str ());
  style = files::choice (color, _ ("print style"), choices, 0);
  append = files::toggle (color, _ ("append style to the edit"), true);

  units (0);
  if (std::filesystem::exists (settings_file))
    {
      g_autoptr (GError) error = nullptr;
      if (!g_key_file_load_from_file (file.get (), settings_file.c_str (),
                                      G_KEY_FILE_NONE, &error))
        g_warning ("cannot read print settings - %s", error->message);
    }
  exchange (file.get (), setting_io::read);
  for (auto *c : { queue, paper, medium, orientation, unit, align, intent,
                   bits, style, output->type, output->intent })
    changed (GTK_WIDGET (c), "notify::selected");
  for (auto *c :
       { lock, grid, snap, fill, bpc, simulate, force, append, output->bpc })
    changed (GTK_WIDGET (c), "toggled");
  for (auto *c : margin)
    changed (GTK_WIDGET (c), "value-changed");
  for (auto *c : bounds)
    changed (GTK_WIDGET (c), "value-changed");
  for (auto *c : { dpi, pitch, output->peak })
    changed (GTK_WIDGET (c), "value-changed");
  for (auto *c : { profile, output->icc })
    changed (GTK_WIDGET (c), "changed");
  sensitivity ();
  updating = false;
}

controls::~controls () = default;

void
controls::changed (GtkWidget *field, const char *signal)
{
  // a collapsed expander detaches its children from the widget tree
  links.push_back (
      gtk::connect (field, signal, [this] (GtkWidget *w) { change (w); }));
}

void
controls::units (unsigned index)
{
  const auto set = [&] (GtkSpinButton *w, double minimum)
    {
      const double value
          = gtk_spin_button_get_value (w) * mm[current_unit] / mm[index];
      const double step = .1 / mm[index];
      gtk_spin_button_set_digits (w, index + 1);
      gtk_spin_button_set_range (w, minimum / mm[index], 5080 / mm[index]);
      gtk_spin_button_set_increments (w, step, 10 * step);
      gtk_spin_button_set_value (w, value);
    };
  for (auto *c : margin)
    set (c, 0);
  for (auto *c : bounds)
    set (c, 0);
  set (pitch, 1);
  current_unit = index;
}

void
controls::change (GtkWidget *field)
{
  if (updating)
    return;
  updating = true;
  if (field == GTK_WIDGET (unit))
    units (files::read (unit));
  if (field == GTK_WIDGET (queue))
    choose_printer ();
  if (field == GTK_WIDGET (queue) || field == GTK_WIDGET (paper)
      || field == GTK_WIDGET (medium))
    remember_printer ();
  if (field == GTK_WIDGET (lock)
      || (field == GTK_WIDGET (margin.front ()) && files::read (lock)))
    for (auto *other : std::span (margin).subspan (1))
      gtk_spin_button_set_value (other,
                                 gtk_spin_button_get_value (margin.front ()));
  sensitivity ();
  updating = false;
  const std::array<void *, 6> passive{
    grid, pitch, snap, unit, medium, force
  };
  if (std::ranges::find (passive, static_cast<void *> (field))
      != passive.end ())
    respond (action::grid);
  else
    respond (gtk_widget_is_ancestor (field, editing) ? action::position
                                                     : action::preview);
}

void
controls::sensitivity ()
{
  for (auto *other : std::span (margin).subspan (1))
    gtk_widget_set_sensitive (GTK_WIDGET (other), !files::read (lock));
  const bool managed = !files::read (profile).empty ();
  gtk_widget_set_sensitive (GTK_WIDGET (intent), managed);
  gtk_widget_set_sensitive (
      GTK_WIDGET (bpc),
      managed && files::read (intent) == DT_INTENT_RELATIVE_COLORIMETRIC);
  gtk_widget_set_sensitive (GTK_WIDGET (simulate), managed);
  gtk_widget_set_sensitive (GTK_WIDGET (append), files::read (style) != 0);
}

void
controls::choose_printer ()
{
  if (files::read (queue) >= devices.size ())
    return;
  const auto &device = devices[files::read (queue)];
  const auto sizes = _names (device.papers);
  _choices (paper, sizes);
  gtk_drop_down_set_selected (paper, _find (sizes, wanted.paper));
  auto media = _names (device.media);
  const unsigned coating
      = media.empty () || (wanted.medium && wanted.medium->empty ()) ? 0
        : wanted.medium ? 1 + _find (media, *wanted.medium)
                        : 1;
  media.insert (media.begin (), _ ("printer default"));
  _choices (medium, media);
  gtk_drop_down_set_selected (medium, coating);
  gtk_spin_button_set_value (dpi, device.dpi);
}

void
controls::remember_printer ()
{
  if (files::read (queue) >= devices.size ())
    return;
  const auto &device = devices[files::read (queue)];
  const auto coating = files::read (medium);
  wanted.printer = device.name;
  wanted.paper = _name (device.papers.at (files::read (paper)));
  if (!device.media.empty ())
    wanted.medium
        = coating ? _name (device.media.at (coating - 1)) : std::string{};
}

void
controls::select_printer ()
{
  if (devices.empty ())
    return;
  gtk_drop_down_set_selected (queue, _find (_names (devices), wanted.printer));
  choose_printer ();
}

void
controls::exchange (GKeyFile *f, setting_io mode)
{
  const bool write = mode != setting_io::read;
  const auto *g = current;
  const auto known = [&] (const char *key)
    { return g_key_file_has_key (f, g, key, nullptr); };
  const auto text = [&] (const char *key, std::string &value)
    {
      if (write)
        {
          g_key_file_set_string (f, g, key, value.c_str ());
          return;
        }
      g_autofree char *stored = g_key_file_get_string (f, g, key, nullptr);
      value = stored ? stored : "";
    };
  const auto integer = [&] (const char *key, int value, int initial)
    {
      if (write)
        g_key_file_set_integer (f, g, key, value);
      else
        value = known (key) ? g_key_file_get_integer (f, g, key, nullptr)
                            : initial;
      return value;
    };
  const auto pick = [&] (const char *key, GtkDropDown *w, int initial)
    {
      const auto value = integer (key, files::read (w), initial);
      if (!write && value >= 0
          && unsigned (value)
                 < g_list_model_get_n_items (gtk_drop_down_get_model (w)))
        gtk_drop_down_set_selected (w, value);
    };
  const auto flag = [&] (const char *key, GtkCheckButton *w, bool initial)
    {
      const auto value = integer (key, files::read (w), initial);
      if (!write)
        gtk_check_button_set_active (w, value);
    };
  const auto length = [&] (const char *key, GtkSpinButton *w, double initial)
    {
      if (write)
        g_key_file_set_double (
            f, g, key, gtk_spin_button_get_value (w) * mm[current_unit]);
      else
        gtk_spin_button_set_value (
            w, (known (key) ? g_key_file_get_double (f, g, key, nullptr)
                            : initial)
                   / mm[current_unit]);
    };

  if (mode == setting_io::save || (!write && known ("unit")))
    {
      pick ("unit", unit, 0);
      if (!write)
        units (files::read (unit));
    }
  pick ("orientation", orientation, 0);
  if (mode == setting_io::save || (!write && known ("link_margins")))
    flag ("link_margins", lock, false);
  const char *sides[]{ "top", "right", "bottom", "left" };
  for (int i = 0; i < 4; ++i)
    length (sides[i], margin[i], 17);
  if (mode == setting_io::save || (!write && known ("grid")))
    length ("grid", pitch, 10);
  flag ("force_orientation", force, false);

  auto icc = files::read (profile);
  text ("printer_profile", icc);
  if (!write)
    gtk_editable_set_text (GTK_EDITABLE (profile), icc.c_str ());
  pick ("printer_intent", intent, DT_INTENT_PERCEPTUAL);
  flag ("printer_bpc", bpc, true);
  flag ("paper_white", simulate, false);
  pick ("precision", bits, 2);

  auto image = output->settings ();
  std::string filename = image.filename;
  text ("image_profile", filename);
  image.type = dt_colorspaces_color_profile_type_t (
      integer ("image_type", image.type, DT_COLORSPACE_NONE));
  image.intent = dt_iop_color_intent_t (
      integer ("image_intent", image.intent, DT_INTENT_PERCEPTUAL));
  image.bpc = integer ("image_bpc", image.bpc, 0);
  image.peak = integer ("image_peak", image.peak, DT_HDR_REFERENCE_WHITE_NITS);
  if (!write)
    {
      g_strlcpy (image.filename, filename.c_str (), sizeof image.filename);
      try
        {
          output->set (image);
        }
      catch (const std::invalid_argument &e)
        {
          g_warning ("cannot restore print profile - %s", e.what ());
        }
    }

  const auto i = files::read (style);
  std::string applied = i ? styles.at (i - 1) : "";
  text ("style", applied);
  if (!write)
    {
      const auto index = _find (styles, applied, styles.size ());
      gtk_drop_down_set_selected (style,
                                  index < styles.size () ? index + 1 : 0);
    }
  flag ("append_style", append, true);
  text ("printer", wanted.printer);
  text ("paper", wanted.paper);
  if (write)
    {
      if (wanted.medium)
        text ("medium", *wanted.medium);
      else
        g_key_file_remove_key (f, g, "medium", nullptr);
    }
  else
    {
      if (known ("medium"))
        text ("medium", wanted.medium.emplace ());
      else
        wanted.medium.reset ();
      select_printer ();
    }
}

void
controls::save ()
{
  exchange (file.get (), setting_io::save);
  std::filesystem::create_directories (settings_file.parent_path ());
  g_autoptr (GError) error = nullptr;
  if (!g_key_file_save_to_file (file.get (), settings_file.c_str (), &error))
    throw std::runtime_error (error->message);
}

std::map<std::string, std::string>
controls::legacy_presets () const
{
  std::map<std::string, std::string> result;
  g_auto (GStrv) groups = g_key_file_get_groups (file.get (), nullptr);
  for (auto **group = groups; *group; ++group)
    if (g_str_has_prefix (*group, prefix))
      {
        g_autofree char *label
            = g_uri_unescape_string (*group + sizeof prefix - 1, nullptr);
        if (!label || !*label)
          continue;
        g_autoptr (GKeyFile) preset = g_key_file_new ();
        g_auto (GStrv) keys
            = g_key_file_get_keys (file.get (), *group, nullptr, nullptr);
        for (auto **key = keys; *key; ++key)
          {
            g_autofree char *value
                = g_key_file_get_value (file.get (), *group, *key, nullptr);
            g_key_file_set_value (preset, current, *key, value);
          }
        if (!g_key_file_has_key (preset, current, "areas", nullptr))
          g_key_file_set_value (preset, current, "areas", "");
        result.emplace (label, _preset_value (preset));
      }
  return result;
}

std::string
controls::capture_preset (const std::vector<box> &areas)
{
  g_autoptr (GKeyFile) preset = g_key_file_new ();
  exchange (preset, setting_io::capture);
  std::vector<double> values;
  for (const auto &[version, a, anchor, crop] : areas)
    values.insert (values.end (), { a.x, a.y, a.width, a.height,
                                    double (anchor), double (crop) });
  if (values.empty ())
    g_key_file_set_value (preset, current, "areas", "");
  else
    g_key_file_set_double_list (preset, current, "areas", values.data (),
                                values.size ());
  return _preset_value (preset);
}

void
controls::apply_preset (const std::string &value, std::vector<box> &areas)
{
  g_autoptr (GKeyFile) preset = g_key_file_new ();
  gsize count = 0;
  if (!g_key_file_load_from_data (preset, value.data (), value.size (),
                                  G_KEY_FILE_NONE, nullptr))
    throw std::invalid_argument (_ ("invalid print preset"));
  g_autoptr (GError) error = nullptr;
  g_autofree double *values
      = g_key_file_get_double_list (preset, current, "areas", &count, &error);
  if (error || count % 6)
    throw std::invalid_argument (_ ("invalid print preset"));

  std::vector<box> next;
  for (std::size_t k = 0; k < count; k += 6)
    {
      const auto *v = values + k;
      if (!std::isfinite (v[4]) || v[4] < 0 || v[4] > 8
          || v[4] != std::trunc (v[4]) || (v[5] != 0 && v[5] != 1))
        throw std::invalid_argument (_ ("invalid print preset"));
      box area{
        {}, { v[0], v[1], v[2], v[3] }, alignment (int (v[4])), v[5] != 0
      };
      physical ({ 1, 1, { 0, 0, 1, 1 }, false }, area.area);
      if (next.size () < areas.size ())
        area.version = areas[next.size ()].version;
      next.push_back (std::move (area));
    }
  updating = true;
  exchange (preset, setting_io::read);
  sensitivity ();
  updating = false;
  areas = std::move (next);
}

void
controls::reset ()
{
  const auto destination = wanted;
  updating = true;
  g_autoptr (GKeyFile) defaults = g_key_file_new ();
  g_key_file_set_double (defaults, current, "grid", 10);
  exchange (defaults, setting_io::read);
  wanted = destination;
  select_printer ();
  sensitivity ();
  updating = false;
}

bool
controls::orient (bool landscape)
{
  if (bool (files::read (orientation)) == landscape)
    return false;
  updating = true;
  gtk_drop_down_set_selected (orientation, landscape);
  updating = false;
  return true;
}

void
controls::destinations (std::vector<printer> found)
{
  updating = true;
  devices = std::move (found);
  auto names = _names (devices);
  if (names.empty ())
    {
      names.push_back (_ ("no printers found"));
      _choices (paper, { "A4" });
      _choices (medium, { _ ("printer default") });
    }
  _choices (queue, names);
  select_printer ();
  remember_printer ();
  updating = false;
}

page
controls::read_page () const
{
  page result;
  const auto selected = files::read (queue);
  if (selected < devices.size ())
    result.paper = devices[selected].papers.at (files::read (paper));
  result.dpi = files::read (dpi);
  result.landscape = files::read (orientation);
  const auto edge = [&] (int i)
    { return gtk_spin_button_get_value (margin[i]) * mm[current_unit]; };
  result.inset = { edge (0), edge (1), edge (2), edge (3) };
  return result;
}

std::function<layout ()>
controls::read_layout (const std::vector<box> &photos) const
{
  layout plan;
  plan.boxes = photos;
  plan.setup = read_page ();
  const auto path = files::read (profile);
  const auto depth = files::read (bits);
  plan.color.depth = depth == 0 || (depth == 2 && path.empty ())
                         ? precision::u8
                         : precision::u16;
  plan.color.paper = !path.empty () && files::read (simulate);
  if (const auto i = files::read (style))
    plan.style = styles.at (i - 1);
  plan.append = files::read (append);
  const dt_color_target_t target{ DT_COLORSPACE_FILE, "",
                                  dt_iop_color_intent_t (files::read (intent)),
                                  files::read (bpc),
                                  DT_HDR_REFERENCE_WHITE_NITS };
  // read the chosen ICC files on the same worker that captures the sheet
  return [plan = std::move (plan), path, target, color = output->settings (),
          image_path = files::read (output->icc)] () mutable
    {
      if (color.type != DT_COLORSPACE_NONE)
        plan.color.image = files::bind_profile (color, image_path);
      if (!path.empty ())
        plan.color.printer = files::bind_profile (target, path);
      return std::move (plan);
    };
}

ticket
controls::destination (const sheet &images) const
{
  const auto selected = files::read (queue);
  if (selected >= devices.size ())
    throw std::invalid_argument (_ ("select a printer"));
  const auto &device = devices[selected];
  const auto type = files::read (medium);
  const auto own = files::read (title);
  return make_ticket (device, images.plan,
                      { type ? device.media.at (type - 1).name : "",
                        own.empty () ? images.title : own, files::read (force),
                        dt_iop_color_intent_t (files::read (intent)) });
}

void
controls::selection (const box *photo, const geometry &page)
{
  updating = true;
  gtk_widget_set_sensitive (editing, bool (photo));
  if (photo)
    {
      const auto p = physical (page, photo->area);
      const double values[]{ p.x, p.y, p.width, p.height };
      for (int i = 0; i < 4; ++i)
        gtk_spin_button_set_value (bounds[i], values[i] / mm[current_unit]);
      gtk_drop_down_set_selected (align, unsigned (photo->anchor));
      gtk_check_button_set_active (fill, photo->fill);
    }
  updating = false;
}

void
controls::position (box &photo, const geometry &page) const
{
  const auto &r = page.printable;
  const auto value = [&] (int i)
    { return gtk_spin_button_get_value (bounds[i]) * mm[current_unit]; };
  photo.anchor = alignment (files::read (align));
  photo.fill = files::read (fill);
  const auto width = std::clamp (value (2) / r.width, .0001, 1.);
  const auto height = std::clamp (value (3) / r.height, .0001, 1.);
  photo.area = { std::clamp ((value (0) - r.x) / r.width, 0., 1. - width),
                 std::clamp ((value (1) - r.y) / r.height, 0., 1. - height),
                 width, height };
}

double
controls::spacing (bool snapping) const
{
  return files::read (snapping ? snap : grid)
             ? gtk_spin_button_get_value (pitch) * mm[current_unit]
             : 0;
}

void
controls::availability (bool ready, bool service, bool searching, bool active,
                        bool busy, bool proof_ready)
{
  gtk_widget_set_sensitive (proof, proof_ready && !active && !searching);
  gtk_widget_set_sensitive (discover, service && !searching);
  gtk_widget_set_sensitive (submit, ready && service && !searching && !active
                                        && !devices.empty ());
  gtk_widget_set_sensitive (settings, !active);
  gtk_widget_set_sensitive (cancel, busy);
}
}
