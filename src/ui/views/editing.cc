/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "catalog/edit_presets.h"
#include "codecs/icc.h"
#include "codecs/input.h"
#include "runtime/photo.h"
#include "session/prepare_import.h"
#include "ui/bauhaus/controls.h"
#include "ui/dtgtk/paint.hpp"
#include "ui/gui/metadata_tags.hpp"
#include "ui/gui/module_header.hpp"
#include "ui/gui/preferences_dialogs.hpp"
#include "ui/gui/presets.hpp"
#include "ui/gui/view_router.hpp"
#include "ui/libs/history.hpp"
#include "ui/masks/editor.hpp"
#include "ui/masks/options.hpp"
#include "ui/panels/color_boundary.hpp"
#include "ui/views/darkroom.hpp"
#include "ui/views/preview.hpp"

#include <algorithm>
#include <format>
#include <glib/gi18n.h>
#include <iomanip>
#include <ranges>
#include <sstream>

namespace dt
{
namespace
{
constexpr const char *page_names[]{ "modules", "modulegroups", "history",
                                    "masks" }; // by panel_page

constexpr std::array displays{
  files::profile_choice{ DT_COLORSPACE_SRGB, N_ ("sRGB (web-safe)") },
  files::profile_choice{ DT_COLORSPACE_ADOBERGB,
                         N_ ("Adobe RGB (compatible)") },
  files::profile_choice{ DT_COLORSPACE_LIN_REC2020,
                         N_ ("linear Rec2020 RGB") },
  files::profile_choice{ DT_COLORSPACE_DISPLAY_P3, N_ ("Display P3 RGB") }
};

struct proof_device
{
  std::string name;
  bound_target target;
  bool bpc = true;
  std::array<bool, DT_INTENT_LAST> intents{ false, true, false, false };

  bool
  configure (dt_iop_color_intent_t intent, bool compensate, float peak)
  {
    if (!intents.at (intent))
      return false;
    bpc = compensate;
    auto &t = target.settings;
    t.intent = intent;
    t.bpc = bpc && intent == DT_INTENT_RELATIVE_COLORIMETRIC;
    if (target.device == device_kind::matrix_display)
      t.peak = std::clamp (peak, DT_HDR_REFERENCE_WHITE_NITS,
                           DT_HDR_PQ_PEAK_NITS);
    return true;
  }

  std::string
  key () const
  {
    const auto &t = target.settings;
    if (t.type != DT_COLORSPACE_FILE)
      return std::to_string (t.type);
    g_autofree char *escaped = g_uri_escape_string (t.filename, "/", false);
    return escaped;
  }
};

std::vector<proof_device>
_displays ()
{
  std::vector<proof_device> devices;
  for (const auto &[type, label] : displays)
    devices.push_back (
        { _ (label), bind_proof ({ type, "", DT_INTENT_RELATIVE_COLORIMETRIC,
                                   1, DT_HDR_REFERENCE_WHITE_NITS }) });
  return devices;
}

proof_device
_device (dt_color_target_t target, const pinned_asset &asset,
         const std::string &name)
{
  proof_device device{
    name.empty ()
        ? std::filesystem::path (target.filename).filename ().string ()
        : name,
    bind_proof (target, asset)
  };
  if (device.target.device == device_kind::printer)
    {
      const auto profile = icc::open (asset);
      for (int i = 0; i < DT_INTENT_LAST; ++i)
        device.intents[i]
            = cmsIsIntentSupported (profile.get (), i, LCMS_USED_AS_OUTPUT);
    }
  return device;
}

struct profiles
{
  files::installed_profiles installed;
  std::vector<proof_device> devices;
};

profiles
_profiles (const std::filesystem::path &config, std::stop_token stop)
{
  profiles result{ files::discover_profiles (config, stop), {} };
  for (const auto &file : result.installed.output)
    {
      check_canceled (stop);
      dt_color_target_t t{ DT_COLORSPACE_FILE, "",
                           DT_INTENT_RELATIVE_COLORIMETRIC, 1,
                           DT_HDR_REFERENCE_WHITE_NITS };
      g_strlcpy (t.filename, file.path.c_str (), sizeof t.filename);
      try
        {
          result.devices.push_back (_device (t, file.asset, file.name));
        }
      catch (const std::invalid_argument &)
        {
          // a profile without both directions is not a proof device
        }
    }
  std::stable_partition (
      result.devices.begin (), result.devices.end (),
      [] (const auto &p) { return p.target.device != device_kind::printer; });
  return result;
}

// selection and individual adjustments survive a restart. proof and paper
// belong to the open desk, even when it leaves the darkroom
struct proof_session
{
  std::vector<proof_device> devices;
  unsigned selected = GTK_INVALID_LIST_POSITION;
  bool enabled = false, paper = false;
  gtk::weak<GtkWidget> popup;
  gtk::weak<GtkCheckButton> second;

  void
  add (const settings_store &s, std::vector<proof_device> incoming)
  {
    const auto key = s.text ("proof", "device");
    for (auto &device : incoming)
      {
        if (std::ranges::find (devices, device.key (), &proof_device::key)
            != devices.end ())
          continue;
        if (device.key () == key)
          selected = devices.size ();
        std::istringstream stored (s.text ("proof", device.key ()));
        int intent, bpc, nits;
        if (stored >> intent >> bpc >> nits && intent >= 0
            && intent < DT_INTENT_LAST)
          device.configure (dt_iop_color_intent_t (intent), bpc != 0, nits);
        devices.push_back (std::move (device));
      }
  }

  void
  apply (darkroom &room) const
  {
    if (!enabled)
      return room.set_proof ({});
    const auto &profile = devices.at (selected);
    room.set_proof (profile.target,
                    paper && profile.target.device == device_kind::printer,
                    profile.name);
  }

  void
  select (desk &d, unsigned index)
  {
    const auto &device = devices.at (index);
    const auto &t = device.target.settings;
    const auto key = device.key ();
    d.settings ().set_text ("proof", "device", key);
    d.settings ().set_text ("proof", key,
                            std::format ("{} {} {:.0f}", int (t.intent),
                                         int (device.bpc), t.peak));
    selected = index;
    enabled = true;
    apply (*d.editor ());
  }
};

proof_session &
_proof (desk &d)
{
  return *gtk::attached<proof_session> (d.window ());
}

std::shared_ptr<void>
_start_proof (desk &d)
{
  gtk::attach<proof_session> (d.window ()).add (d.settings (), _displays ());
  d.jobs ().start (
      _ ("ICC profiles"),
      [config = d.settings ().file ().parent_path ()] (std::stop_token stop,
                                                       job_progress &)
        { return _profiles (config, stop); },
      [&d] (std::optional<profiles> result, bool canceled)
        {
          if (!d.window ())
            return job_report{};
          auto &state = _proof (d);
          files::profiles_for (d.window ())
              ->publish (!canceled && result ? std::move (result->installed)
                                             : files::installed_profiles{});
          if (!canceled && result && !result->devices.empty ())
            {
              state.add (d.settings (), std::move (result->devices));
              if (state.popup && gtk_widget_get_mapped (state.popup.get ()))
                d.show_options ("proof");
            }
          if (!d.settings ().text ("proof", "device").empty ()
              && state.selected == GTK_INVALID_LIST_POSITION)
            return job_report{ _ ("softproof profile unavailable"),
                               severity::warning };
          return job_report{};
        });
  return {};
}

GtkWidget *
_profile_options (desk &d)
{
  auto &state = _proof (d);
  auto *body = GTK_BOX (gtk_box_new (GTK_ORIENTATION_VERTICAL, 3));
  state.popup = GTK_WIDGET (body);
  gtk_widget_set_size_request (GTK_WIDGET (body), 280, -1);
  auto *choice = GTK_MENU_BUTTON (gtk_menu_button_new ());
  files::profiles_for (d.window ())
      ->tooltip (GTK_WIDGET (choice), files::profile_role::output,
                 _ ("softproof ICC profiles"));
  auto *row = GTK_BOX (gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 6));
  gtk_box_append (row, gtk_label_new (_ ("device")));
  gtk_widget_set_hexpand (GTK_WIDGET (choice), true);
  gtk_menu_button_set_always_show_arrow (choice, true);
  gtk_accessible_update_property (GTK_ACCESSIBLE (choice),
                                  GTK_ACCESSIBLE_PROPERTY_LABEL, _ ("device"),
                                  -1);
  auto *label = GTK_LABEL (gtk_label_new (nullptr));
  gtk_label_set_xalign (label, 1);
  gtk_label_set_ellipsize (label, PANGO_ELLIPSIZE_MIDDLE);
  gtk_menu_button_set_child (choice, GTK_WIDGET (label));
  gtk_box_append (row, GTK_WIDGET (choice));
  gtk_box_append (body, GTK_WIDGET (row));
  auto *printer = GTK_BOX (gtk_box_new (GTK_ORIENTATION_VERTICAL, 3));
  auto *intent = files::choice (
      printer, _ ("rendering intent"),
      { _ ("perceptual"), _ ("relative colorimetric"),
        C_ ("rendering intent", "saturation"), _ ("absolute colorimetric") },
      DT_INTENT_RELATIVE_COLORIMETRIC);
  gtk_widget_set_tooltip_text (
      GTK_WIDGET (intent),
      _ ("rendering intent from the image to the softproof profile"));
  auto *bpc = files::toggle (printer, _ ("black point compensation"), true);
  auto *paper = files::toggle (printer, _ ("simulate paper"), state.paper);
  gtk_widget_set_tooltip_text (
      GTK_WIDGET (paper),
      _ ("show paper white and black of the softproof profile"));
  auto *peak = bauhaus::slider (_ ("peak brightness"),
                                { .min = DT_HDR_REFERENCE_WHITE_NITS,
                                  .max = DT_HDR_PQ_PEAK_NITS,
                                  .reset = DT_HDR_REFERENCE_WHITE_NITS,
                                  .suffix = _ (" nits"),
                                  .logarithmic = true },
                                DT_HDR_REFERENCE_WHITE_NITS, {});
  gtk_widget_set_tooltip_text (
      peak, _ ("peak brightness of the display\n203 nits - SDR white"));
  gtk_box_append (body, peak);
  gtk_box_append (body, GTK_WIDGET (printer));

  auto &links = gtk::attach<gtk::connections> (body);
  auto &updating = gtk::attach<bool> (body);
  const auto sync = [=, &state, &updating]
    {
      updating = true;
      const auto selected = state.selected != GTK_INVALID_LIST_POSITION;
      const auto *device
          = selected ? &state.devices.at (state.selected) : nullptr;
      gtk_widget_set_visible (peak, device
                                        && device->target.device
                                               == device_kind::matrix_display);
      gtk_widget_set_visible (
          GTK_WIDGET (printer),
          device && device->target.device == device_kind::printer);
      gtk_label_set_text (label, device ? device->name.c_str () : "");
      if (device)
        {
          const auto &t = device->target.settings;
          gtk_widget_set_visible (GTK_WIDGET (bpc),
                                  t.intent == DT_INTENT_RELATIVE_COLORIMETRIC);
          gtk_drop_down_set_selected (intent, t.intent);
          gtk_check_button_set_active (bpc, device->bpc);
          bauhaus::set_value (peak, t.peak);
        }
      updating = false;
    };
  sync ();
  auto *popup = GTK_POPOVER (gtk_popover_new ());
  auto *list = GTK_BOX (gtk_box_new (GTK_ORIENTATION_VERTICAL, 0));
  auto *scroll = GTK_SCROLLED_WINDOW (gtk_scrolled_window_new ());
  gtk_scrolled_window_set_policy (scroll, GTK_POLICY_NEVER,
                                  GTK_POLICY_AUTOMATIC);
  gtk_widget_set_size_request (GTK_WIDGET (scroll), 258, -1);
  gtk_scrolled_window_set_max_content_height (scroll, 360);
  gtk_scrolled_window_set_propagate_natural_height (scroll, true);
  gtk_scrolled_window_set_child (scroll, GTK_WIDGET (list));
  gtk_popover_set_child (popup, GTK_WIDGET (scroll));
  gtk_menu_button_set_popover (choice, GTK_WIDGET (popup));
  const auto select = [&state, &d, sync] (unsigned index)
    {
      state.select (d, index);
      sync ();
    };
  std::vector<GtkWidget *> rows;
  bool printers = false;
  for (unsigned i = 0; i < state.devices.size (); ++i)
    {
      const auto &device = state.devices[i];
      const bool print = device.target.device == device_kind::printer;
      if (i == 0 || print != printers)
        {
          printers = print;
          auto *heading
              = gtk_label_new (print ? _ ("printers") : _ ("displays"));
          gtk_widget_add_css_class (heading, "heading");
          gtk_widget_set_halign (heading, GTK_ALIGN_START);
          gtk_box_append (list, heading);
        }
      auto *button = gtk_button_new_with_label (device.name.c_str ());
      auto *name = GTK_LABEL (gtk_button_get_child (GTK_BUTTON (button)));
      gtk_label_set_max_width_chars (name, 36);
      gtk_label_set_ellipsize (name, PANGO_ELLIPSIZE_MIDDLE);
      gtk_label_set_xalign (name, 1);
      gtk_widget_add_css_class (button, "flat");
      gtk_box_append (list, button);
      rows.push_back (button);
      links.push_back (gtk::connect (button, "clicked",
                                     [choice, select, i]
                                       {
                                         gtk_menu_button_popdown (choice);
                                         select (i);
                                       }));
    }
  bind_input (GTK_WIDGET (popup),
              { .key =
                    [rows = std::move (rows), &state,
                     select] (guint key, GdkModifierType mods)
                  {
                    if (mods)
                      return false;
                    const int last = int (rows.size ()) - 1;
                    int index = state.selected == GTK_INVALID_LIST_POSITION
                                    ? -1
                                    : int (state.selected);
                    switch (key)
                      {
                      case GDK_KEY_Home:
                      case GDK_KEY_KP_Home:
                        index = 0;
                        break;
                      case GDK_KEY_End:
                      case GDK_KEY_KP_End:
                        index = last;
                        break;
                      case GDK_KEY_Left:
                      case GDK_KEY_KP_Left:
                      case GDK_KEY_Up:
                      case GDK_KEY_KP_Up:
                      case GDK_KEY_Page_Up:
                      case GDK_KEY_KP_Page_Up:
                        index = std::max (0, index - 1);
                        break;
                      case GDK_KEY_Right:
                      case GDK_KEY_KP_Right:
                      case GDK_KEY_Down:
                      case GDK_KEY_KP_Down:
                      case GDK_KEY_Page_Down:
                      case GDK_KEY_KP_Page_Down:
                        index = std::min (last, index + 1);
                        break;
                      default:
                        return false;
                      }
                    gtk_widget_grab_focus (rows[index]);
                    if (!state.enabled || unsigned (index) != state.selected)
                      select (index);
                    return true;
                  },
                .capture = true });
  const auto update = [=, &state, &d, &updating]
    {
      if (updating)
        return;
      auto &device = state.devices.at (state.selected);
      const auto next = dt_iop_color_intent_t (files::read (intent));
      if (!device.configure (next, files::read (bpc),
                             device.target.settings.peak))
        {
          sync ();
          d.report (_ ("unsupported ICC output intent"), severity::warning);
          return;
        }
      state.paper = files::read (paper);
      state.select (d, state.selected);
      gtk_widget_set_visible (GTK_WIDGET (bpc),
                              next == DT_INTENT_RELATIVE_COLORIMETRIC);
    };
  links.push_back (gtk::connect (intent, "notify::selected", update));
  links.push_back (gtk::connect (bpc, "toggled", update));
  links.push_back (gtk::connect (paper, "toggled", update));
  bauhaus::set_change (
      peak,
      [&state, &d] (drag_phase phase, double value)
        {
          if (phase == drag_phase::end)
            {
              state.devices.at (state.selected).target.settings.peak = value;
              state.select (d, state.selected);
            }
        });
  links.push_back (gtk::connect (body, "unmap",
                                 [&links, peak, popup]
                                   {
                                     unbind_input (GTK_WIDGET (popup));
                                     bauhaus::set_change (peak, {});
                                     links.clear ();
                                   }));
  return GTK_WIDGET (body);
}

const setting<bool> loading_screen{ "darkroom/ui", "loading_screen",
                                    N_ ("show loading screen between images"),
                                    true };
const setting<bool> assessment{
  "second_window", "color_assessment",
  N_ ("second preview window color assessment")
};

GtkWidget *
_second_options (desk &d)
{
  auto *check = gtk_check_button_new_with_label (_ (assessment.label));
  gtk_check_button_set_active (GTK_CHECK_BUTTON (check),
                               d.settings ().get (assessment));
  _proof (d).second = GTK_CHECK_BUTTON (check);
  auto &links = gtk::attach<gtk::connections> (check);
  links.push_back (gtk::connect (check, "toggled",
                                 [&d] (GtkCheckButton *self)
                                   {
                                     if (d.settings ().get (assessment)
                                         != files::read (self))
                                       d.run ("second_assessment");
                                   }));
  links.push_back (
      gtk::connect (check, "unmap", [&links] { links.clear (); }));
  return check;
}

struct second_preview_session
{
  bool visible = false;
};

second_preview_session &
_second_preview (desk &d)
{
  auto *state = gtk::attached<second_preview_session> (d.window ());
  return state ? *state : gtk::attach<second_preview_session> (d.window ());
}

// binds the editor to the current photograph of the desk, in both directions
struct editing : std::enable_shared_from_this<editing>
{
  desk &owner;
  std::optional<version_id> bound;
  module_layouts layouts;
  std::unique_ptr<darkroom> room;

  explicit editing (desk &d) : owner (d), layouts (d.store (), d.settings ())
  {
    auto hooks = d.modules ();
    hooks.installed = files::profiles_for (d.window ());
    hooks.bind_move = labels::bind_row_move;
    hooks.layouts = &layouts;
    hooks.layout_menu = [this] (GtkWidget *button)
      {
        auto &room = *this->room;
        auto &layouts = this->layouts;
        owner.panels ().menu ("modulegroups", button,
                              { module_layouts::kind,
                                [&layouts] { return layouts.capture (); },
                                [&room, &layouts] (const auto &value)
                                  {
                                    layouts.apply (value);
                                    if (auto *p = room.panels ())
                                      {
                                        p->groups ().rebuild ();
                                        p->groups ().show (layouts.tab ());
                                      }
                                  },
                                layouts.builtins (),
                                [&room]
                                  {
                                    if (auto *p = room.panels ())
                                      p->groups ().manage ();
                                  } });
      };
    hooks.report = [&d] (const auto &message)
      { d.report (message, severity::warning); };
    hooks.create_style = [&d] { d.run ("history/create style from history"); };
    auto &second = _second_preview (d);
    room = std::make_unique<darkroom> (
        editor_host{
            .window = d.window (),
            .report = [&d] (const std::string &text) { d.report (text); },
            .unsaved =
                [this] (const std::string &reason)
              {
                condition state;
                if (!reason.empty ())
                  state = { std::string (_ ("the edit is not saved")) + " - "
                                + reason,
                            _ ("try again"), [weak = weak_from_this ()]
                              {
                                if (const auto view = weak.lock ())
                                  (void)view->room->save ();
                              } };
                owner.messages ().set_condition (_ ("saving"),
                                                 std::move (state));
              },
            .changed = [this] (auto previous) { follow (previous); },
            .sync_focus =
                [this]
              {
                if (owner.browse ().edit_target ())
                  update ();
              },
            .reveal =
                [&d] (panel_page page)
              {
                if (page == panel_page::modules)
                  d.panels ().reveal ("modulegroups");
                d.panels ().reveal (page_names[unsigned (page)]);
              },
            .modules = std::move (hooks),
            .display_changed =
                [this, &d, &second]
              {
                auto *window = room->window (true);
                second.visible
                    = window && gtk_widget_get_visible (GTK_WIDGET (window));
                d.changed ();
              },
            .shortcut = [&d] (guint key, GdkModifierType modifiers)
              { return d.shortcut (key, modifiers); },
            .shortcut_event =
                [&d] (GdkEvent *event)
              {
                const auto capture = d.actions ().capture;
                return capture && capture (event);
              },
            .cancel_shortcut =
                [&d]
              {
                if (d.actions ().cancel)
                  d.actions ().cancel ();
              },
            .unavailable = [&d] { d.show ("lighttable"); },
            .preferences = &d.settings (),
            .hide_masks = [&d] { d.panels ().show ("masks", false); },
            .output = &d.output () },
        d.store (), d.events (), d.workers (), d.engine ());
    room->set_monitor (d.monitor (), d.second_source ());
    room->set_peaking (d.settings ().get (peaking));
    room->assess_second (d.settings ().get (assessment));
    if (second.visible)
      room->toggle_second ();
    if (const auto *state = gtk::attached<proof_session> (d.window ());
        state && state->enabled)
      state->apply (*room);
  }

  ~editing () { owner.messages ().set_condition (_ ("saving"), {}); }

  void
  focus (version_id id)
  {
    auto &browse = owner.browse ();
    if (browse.edit_target () != id && find_version (owner.store (), id))
      browse.focus_edit (id);
  }

  // the editor has settled on a photograph, or failed to open one
  void
  follow (std::optional<version_id> replace)
  {
    if (!room)
      return;
    const auto image = room->current ();
    const auto previous = bound;
    bound
        = image ? std::optional (image->document.version ().id) : std::nullopt;
    if (bound && replace && owner.browse ().edit_target () == replace)
      focus (*bound);
    if (auto *tiles = owner.table (); tiles && previous && previous != bound)
      tiles->reload (*previous);
    owner.changed ();
  }

  void
  update ()
  {
    const auto next = owner.browse ().edit_target ();
    if (!next)
      {
        owner.show ("lighttable");
        return;
      }
    const auto pending = room->requested ();
    if (room->leaving () || next == (pending ? pending : bound))
      return;
    (void)room->open (*next, owner.browse ().filename (*next),
                      owner.settings ().get (loading_screen));
  }
};

view_instance
_build (desk &d)
{
  if (!d.browse ().edit_target ())
    throw std::invalid_argument (_ ("select a photograph"));
  auto view = std::make_shared<editing> (d);
  auto *e = view.get ();
  return { .widget = e->room->widget (),
           .owner = view,
           .update = [e] { e->update (); },
           .display =
               [e]
             {
               e->room->set_monitor (e->owner.monitor (),
                                     e->owner.second_source ());
             },
           .key = [e] (guint key, GdkModifierType modifiers)
             { return e->room->key (key, modifiers); },
           .busy = [e] { return e->room->busy (); },
           .editor = e->room.get () };
}

module_order
_rgb_order (const valid_edit &image)
{
  module_order order;
  for (const auto &item : image->stack | std::views::drop (first_rgb (*image)))
    order.emplace_back (item.params.name, item.name);
  return order;
}

double
_rank (const module_order::value_type &entry)
{
  return operation (entry.first).order;
}

std::string
_encode (const module_order &order)
{
  std::ostringstream out;
  for (const auto &[operation, name] : order)
    out << operation << ' ' << std::quoted (name) << '\n';
  return std::move (out).str ();
}

void
_order (desk &d, module_order order)
{
  const auto photo = d.editor ()->current ();
  if (!photo)
    return;
  const auto &editor = photo->document.editor;
  const auto before = editor.current ();
  const auto recipe = validate_fragment ({}, { .order = std::move (order) });
  if (!recipe)
    return d.report (explain (recipe.error ()));
  const auto next = append_fragment (*before, *recipe);
  if (!next)
    return d.report (explain (next.error ()));
  photo->actions.send (editor.id (), apply_revision{ before, *next });
}

panel_instance
_order_panel (desk &d)
{
  auto *row = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 4);
  gtk_widget_add_css_class (row, "module-header");
  const auto label = [row] (const char *caption)
    {
      auto *w = gtk_label_new (caption);
      gtk_label_set_ellipsize (GTK_LABEL (w), PANGO_ELLIPSIZE_END);
      gtk_label_set_xalign (GTK_LABEL (w), 0);
      gtk_box_append (GTK_BOX (row), w);
      return GTK_LABEL (w);
    };
  label (_ ("module order"));
  auto *status = label ("");
  gtk_widget_set_hexpand (GTK_WIDGET (status), true);
  auto *reset = icon_button (_ ("reset module order"), paint_reset);
  auto *menu = icon_button (_ ("presets"), paint_presets);
  gtk_box_append (GTK_BOX (row), reset);
  gtk_box_append (GTK_BOX (row), menu);
  const auto restore = [&d]
    {
      if (const auto photo = d.editor ()->current ())
        {
          auto order = _rgb_order (photo->document.editor.current ());
          std::ranges::stable_sort (order, {}, _rank);
          _order (d, std::move (order));
        }
    };
  struct order_display
  {
    module_order shown;
    edit_events::subscription listener;
    gtk::connections links;
  };
  auto display = std::make_shared<order_display> ();
  display->links.push_back (gtk::connect (reset, "clicked", restore));
  display->links.push_back (gtk::connect (
      menu, "clicked", [&d, menu] { d.panels ().menu ("ioporder", menu); }));
  const auto update
      = [&d, row, status, state = display.get ()] (bool presets_changed)
    {
      const auto photo = d.editor ()->current ();
      gtk_widget_set_sensitive (row, bool (photo));
      if (!photo)
        return gtk_label_set_text (status, "");
      const auto &image = photo->document.editor.current ();
      const auto rgb = image->stack | std::views::drop (first_rgb (*image));
      if (!presets_changed
          && std::ranges::equal (rgb, state->shown,
                                 [] (const instance &item, const auto &entry)
                                   {
                                     return item.params.name == entry.first
                                            && item.name == entry.second;
                                   }))
        return;
      auto &order = state->shown;
      order = _rgb_order (image);
      if (std::ranges::is_sorted (order, {}, _rank))
        return gtk_label_set_text (status, _ ("default"));
      const auto value = _encode (order);
      for (const auto &[name, text] : saved_settings (d.store (), "ioporder"))
        if (text == value)
          return gtk_label_set_text (status, name.c_str ());
      gtk_label_set_text (status, _ ("custom"));
    };
  display->listener = d.events ().subscribe (
      [update] (const edit_event &event)
        {
          if (std::holds_alternative<live_edit> (event))
            update (false);
        });
  return { row,
           display,
           [update] { update (true); },
           restore,
           { "ioporder",
             [&d]
               {
                 const auto photo = d.editor ()->current ();
                 return photo ? _encode (_rgb_order (
                                    photo->document.editor.current ()))
                              : std::string{};
               },
             [&d] (const std::string &value)
               {
                 std::istringstream in (value);
                 module_order order;
                 for (std::string op, name; in >> op;)
                   {
                     if (!(in >> std::quoted (name)))
                       return d.report (_ ("invalid module order"));
                     order.emplace_back (op, name);
                   }
                 _order (d, std::move (order));
               } } };
}

void
_discard_history (desk &d)
{
  auto *room = d.editor ();
  const auto image = room ? room->current () : nullptr;
  if (!image || image->document.editor.dragging ())
    return;
  const auto &editor = image->document.editor;
  const auto discard = [&d, id = editor.id (), before = editor.accepted ()]
    {
      if (auto *room = d.editor ())
        try
          {
            room->reset_history (id, before);
          }
        catch (const std::exception &error)
          {
            d.report (error.what (), severity::error);
          }
    };
  if (!d.settings ().get (ask_discard))
    return discard ();
  confirm (GTK_WIDGET (d.window ()), _ ("delete image's history?"),
           _ ("do you really want to clear history of current image?"),
           discard);
}

panel_spec
_page (panel_page page, const char *label, panel_side side, int position,
       bool expanded, const char *help)
{
  return { .name = page_names[unsigned (page)],
           .label = label,
           .views = { "darkroom" },
           .side = side,
           .position = position,
           .build =
               [page] (desk &d)
             {
               auto &room = *d.editor ();
               panel_instance panel{ room.page (page) };
               if (page == panel_page::history)
                 panel.reset = [&d] { _discard_history (d); };
               return panel;
             },
           .expanded = expanded,
           .shown = page != panel_page::masks,
           .heading = page != panel_page::modules,
           .resettable = page == panel_page::history,
           .help = help };
}

action_spec
_edit (const char *name, const char *label, std::vector<accelerator> keys,
       int position, void (*run) (darkroom &),
       std::optional<action_place> place = action_place::menu,
       painter icon = {})
{
  return { name,
           label,
           [run] (const action_call &c) { run (*c.host.editor ()); },
           { "darkroom" },
           std::move (keys),
           place,
           position,
           [] (const action_call &c)
             { return c.host.editor () && c.host.editor ()->current (); },
           {},
           std::move (icon) };
}

action_spec
_colors (const char *name, const char *label, const color_panel &panel)
{
  return { name,
           label,
           [&panel] (const action_call &c)
             { c.host.editor ()->panels ()->focus (panel); },
           { "darkroom" },
           {},
           {},
           0,
           [] (const action_call &c)
             { return c.host.editor () && c.host.editor ()->panels (); } };
}

// other specifications are not readable before main, so these come at start
std::shared_ptr<void>
_operations (desk &d)
{
  auto list = std::make_shared<std::vector<action_list::handle>> ();
  for (const auto *spec : operations ())
    list->push_back (
        d.actions ().add ({ std::string ("add/") + spec->name,
                            spec->label,
                            [name = spec->name] (const action_call &c)
                              { c.host.editor ()->add_operation (name); },
                            { "darkroom" } }));
  return list;
}
}

void
darkroom::reset_history (session_id id, const valid_edit &before)
{
  const auto image = current ();
  if (!image || leaving () || image->document.editor.id () != id
      || image->document.editor.accepted () != before
      || image->document.editor.dragging ())
    return;
  auto fresh = *initial_edit (shown->source ());
  // reopening decodes RGB in the saved working space, unlike import
  fresh.working = default_working;
  fresh.output = before->output;
  fresh.output_profile = before->output_profile;
  const auto film = image->actions.film_pack;
  auto initial = catalog_detail::apply_defaults (
      store, checked (validate_order (std::move (fresh))),
      read_metadata (store, before->source),
      geometry_of (original_frame (shown->source ())),
      host.preferences ? std::optional (host.preferences->get (automatic_name))
                       : std::nullopt);
  check_default_profile (initial, shown->source ().facts);
  if (film)
    initial.supply (film_asset (*film));
  const auto discard = [this, image, id, before,
                        automatic = initial.automatic] (valid_edit root)
    {
      const auto result = image->actions.send (
          id, discard_history{ before, { root, automatic } });
      if (result != action_result::changed
          && result != action_result::unchanged)
        return;
      if (host.modules.layouts)
        modules->groups ().show (layouts ().tab ());
      masks->fold_unmasked ();
    };
  modules->apply_recipe (initial.root, std::move (initial.resources), discard);
}

void
proof_in_darkroom (desk &d, version_id id, const bound_target &printer,
                   bool override_output)
{
  const auto &profile = printer.profile.value ();
  auto next = _device (printer.settings, profile, profile_name (profile));
  next.bpc = printer.settings.bpc;
  if (!d.open (id))
    return;
  auto &state = _proof (d);
  auto it = std::ranges::find (state.devices, next.key (), &proof_device::key);
  const auto index = it - state.devices.begin ();
  if (it == state.devices.end ())
    state.devices.push_back (std::move (next));
  else
    *it = std::move (next);
  state.select (d, index);
  if (override_output)
    d.report (_ ("softproof uses the image settings, not the print profile"));
}

namespace parts
{
extern const part darkroom{
  .views = { { "darkroom",
               N_ ("darkroom"),
               10,
               _build,
               { { GDK_KEY_d } },
               false,
               "darkroom/overview/" } },
  .actions
  = { _edit ("undo", N_ ("undo"), { { GDK_KEY_z, GDK_CONTROL_MASK } }, 50,
             [] (dt::darkroom &r) { r.history (false); }),
      _edit ("redo", N_ ("redo"), { { GDK_KEY_y, GDK_CONTROL_MASK } }, 51,
             [] (dt::darkroom &r) { r.history (true); }),
      _edit ("flip/left", N_ ("rotate 90 degrees CCW"),
             { { GDK_KEY_bracketleft } }, 56,
             [] (dt::darkroom &r) { r.orient (ops::orientation::left); }, {}),
      _edit ("flip/right", N_ ("rotate 90 degrees CW"),
             { { GDK_KEY_bracketright } }, 57,
             [] (dt::darkroom &r) { r.orient (ops::orientation::right); }, {}),
      _edit ("flip/horizontal", N_ ("flip horizontally"), {}, 58,
             [] (dt::darkroom &r) { r.orient (ops::orientation::horizontal); },
             {}),
      _edit ("flip/vertical", N_ ("flip vertically"), {}, 59,
             [] (dt::darkroom &r) { r.orient (ops::orientation::vertical); },
             {}),
      _edit ("add_exposure", N_ ("add exposure"), {}, 60,
             [] (dt::darkroom &r) { r.add_exposure (); }),
      _edit ("fit", N_ ("fit"), { { GDK_KEY_3, GDK_ALT_MASK } }, 70,
             [] (dt::darkroom &r)
               {
                 auto *secondary = r.window (true);
                 if (auto *canvas = r.canvas (
                         secondary && gtk_window_is_active (secondary)))
                   fit_canvas (canvas);
               }),
      { "next",
        N_ ("next photograph"),
        [] (const action_call &c) { c.host.table ()->step (1); },
        { "darkroom" },
        { { GDK_KEY_space } },
        {},
        0,
        [] (const action_call &c) { return c.host.table () != nullptr; } },
      { "previous",
        N_ ("previous photograph"),
        [] (const action_call &c) { c.host.table ()->step (-1); },
        { "darkroom" },
        { { GDK_KEY_BackSpace } },
        {},
        0,
        [] (const action_call &c) { return c.host.table () != nullptr; } } },
  .settings = { { "darkroom", N_ ("darkroom"), { &loading_screen } } }
};
extern const part operations{ .start = _operations };
extern const part colors{
  .actions
  = { _colors ("input_colors", N_ ("input color profile"), input_colors),
      _colors ("output_colors", N_ ("output color profile"), output_colors) }
};
}

namespace parts
{
extern const part proof{
  .actions
  = { { "second_window",
        N_ ("second preview window"),
        [] (const action_call &c) { c.host.editor ()->toggle_second (); },
        { "darkroom" },
        {},
        action_place::footer,
        60,
        {},
        [] (desk &d)
          {
            auto *window = d.editor ()->window (true);
            return window && gtk_widget_get_visible (GTK_WIDGET (window));
          },
        [] (const paint_context &ctx)
          {
            auto *cr = ctx.cr;
            cairo_move_to (cr, .225, .95);
            cairo_line_to (cr, .575, .95);
            cairo_rectangle (cr, .05, .25, .7, .5);
            cairo_move_to (cr, .25, .15);
            cairo_line_to (cr, .25, .05);
            cairo_line_to (cr, .95, .05);
            cairo_line_to (cr, .95, .55);
            cairo_line_to (cr, .85, .55);
            cairo_move_to (cr, .4, .8);
            cairo_line_to (cr, .4, .9);
            cairo_stroke (cr);
          },
        _second_options },
      { "second_assessment",
        N_ ("color assessment second preview"),
        [] (const action_call &c)
          {
            auto &settings = c.host.settings ();
            const bool enabled = !settings.get (assessment);
            settings.set (assessment, enabled);
            c.host.editor ()->assess_second (enabled);
            if (auto *check = _proof (c.host).second.get ())
              gtk_check_button_set_active (check, enabled);
          },
        { "darkroom" },
        { { GDK_KEY_b, GDK_ALT_MASK } } },
      { "proof",
        N_ ("toggle softproofing\nright-click for profile options"),
        [] (const action_call &c)
          {
            auto &state = _proof (c.host);
            auto &room = *c.host.editor ();
            if (!room.proofing ()
                && state.selected == GTK_INVALID_LIST_POSITION)
              return c.host.show_options ("proof");
            state.enabled = !room.proofing ();
            state.apply (room);
          },
        { "darkroom" },
        { { GDK_KEY_s, GDK_CONTROL_MASK } },
        action_place::footer_end,
        71,
        {},
        [] (desk &d) { return d.editor ()->proofing (); },
        [] (const paint_context &ctx)
          {
            auto *cr = ctx.cr;
            cairo_move_to (cr, .3, 1);
            cairo_curve_to (cr, .14, .91, .03, .12, .18, 0);
            cairo_curve_to (cr, .32, -.08, .69, .37, .97, .68);
            cairo_close_path (cr);
            cairo_move_to (cr, .28, .93);
            cairo_line_to (cr, .37, .25);
            cairo_line_to (cr, .82, .58);
            cairo_set_fill_rule (cr, CAIRO_FILL_RULE_EVEN_ODD);
            cairo_fill (cr);
          },
        _profile_options } },
  .start = _start_proof
};
extern const part scopes{
  .panels
  = { { .name = "scopes",
        .label = N_ ("scopes"),
        .views = { "darkroom" },
        .side = panel_side::right,
        .position = 0,
        .build
        = [] (desk &d) { return panel_instance{ d.editor ()->scopes () }; },
        .heading = false,
        .slot = panel_slot::start,
        .help = "module-reference/utility-modules/shared/scopes/" } }
};
extern const part modules{
  .panels
  = { { .name = "modulegroups",
        .label = N_ ("module groups"),
        .views = { "darkroom" },
        .side = panel_side::right,
        .position = 10,
        .build = [] (desk &d)
          { return panel_instance{ d.editor ()->page (panel_page::quick) }; },
        .heading = false,
        .slot = panel_slot::start,
        .help = "darkroom/organization/manage-module-layouts/" },
      _page (panel_page::modules, N_ ("modules"), panel_side::right, 20, true,
             "darkroom/organization/manage-module-layouts/"),
      { .name = "ioporder",
        .label = N_ ("module order"),
        .views = { "darkroom" },
        .side = panel_side::right,
        .position = 880,
        .build = _order_panel,
        .heading = false,
        .slot = panel_slot::end,
        .help = "module-reference/utility-modules/darkroom/module-order/" } },
  .actions
  = { _edit ("search modules", N_ ("search modules"), {}, 0,
             [] (dt::darkroom &room)
               {
                 room.panels ()->show (panel_page::modules);
                 room.panels ()->groups ().search ();
               },
             {}),
      _edit ("modulegroups/quick access panel", N_ ("quick access panel"), {},
             0, [] (dt::darkroom &room)
               { room.panels ()->show (panel_page::quick); }, {}),
      _edit ("modulegroups/active modules", N_ ("active modules"), {}, 0,
             [] (dt::darkroom &room)
               {
                 room.panels ()->show (panel_page::modules);
                 room.panels ()->groups ().show (module_view::active);
               },
             {}) },
  .settings
  = { { "modules",
        N_ ("modules"),
        { &single_module, &group_only, &activate_expand, &scroll_to_module,
          &automatic_name, &rename_new, &module_warnings, &header_buttons,
          &dt::masks::channel_display },
        [] (desk &d)
          {
            set_preset_naming (d.store (), d.settings ().get (automatic_name));
            if (auto *room = d.editor ())
              {
                if (room->panels ())
                  room->panels ()->refresh ();
                room->configure_masks ();
              }
          } } }
};
extern const part history{
  .panels
  = { _page (panel_page::history, N_ ("history"), panel_side::left, 10, false,
             "module-reference/utility-modules/darkroom/history-stack/") },
  .actions
  = { { "history/create style from history",
        N_ ("create style from history"),
        [] (const action_call &call)
          {
            auto &d = call.host;
            const auto &doc = d.editor ()->current ()->document;
            edit_style_dialog (
                d, d.editor ()->widget (),
                { checked (detach (doc.editor.accepted ())), doc.resources });
          },
        { "darkroom" },
        {},
        {},
        0,
        [] (const action_call &call)
          { return call.host.editor () && call.host.editor ()->current (); } },
      _edit ("history/compress history stack", N_ ("compress history stack"),
             {}, 0,
             [] (dt::darkroom &room)
               {
                 auto photo = room.current ();
                 photo->actions.send (photo->document.editor.id (),
                                      history_edit::compress);
               },
             {}) }
};
extern const part masks{
  .panels
  = { _page (panel_page::masks, N_ ("masking"), panel_side::left, 20, false,
             "module-reference/utility-modules/darkroom/mask-manager/") },
  .settings
  = { { "mask tools",
        N_ ("masking"),
        { &dt::masks::position, &dt::masks::always, &dt::masks::focus_row,
          &dt::masks::notes, &dt::masks::scroll_down },
        [] (desk &d)
          {
            if (d.editor ())
              d.editor ()->configure_masks ();
          } } }
};
}
}
