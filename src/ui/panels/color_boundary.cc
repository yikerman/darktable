/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ui/panels/color_boundary.hpp"
#include "catalog/edit_style.h"
#include "codecs/input.h"
#include "ops/rawprepare/settings.h"
#include "runtime/camera_profile.h"
#include "ui/bauhaus/controls.h"
#include "ui/gtk_ffi.hpp"
#include "ui/gui/preferences_dialogs.hpp"

namespace dt
{
namespace
{
struct panel
{
  color_document document;
  GtkBox *box = GTK_BOX (gtk_box_new (GTK_ORIENTATION_VERTICAL, 4));
  GtkLabel *problem = GTK_LABEL (gtk_label_new (nullptr));
  bool attached = true;
  bool showing = false; // the edit, so the controls send nothing

  std::optional<job<pinned_asset>> reading;
  std::optional<gtk::wakeup> ready;

  explicit panel (const color_document &d) : document (d)
  {
    gtk_label_set_wrap (problem, true);
    gtk_label_set_wrap_mode (problem, PANGO_WRAP_WORD_CHAR);
    gtk_label_set_xalign (problem, 0);
    gtk_widget_add_css_class (GTK_WIDGET (problem), "error");
    report ("");
  }

  const edit &
  now () const
  {
    return *document.image->document.editor.current ();
  }

  void
  report (const char *text) const
  {
    gtk_label_set_text (problem, text);
    gtk_widget_set_visible (GTK_WIDGET (problem), *text);
  }

  void
  describe (GtkEntry *path, const asset_id &id) const
  {
    const auto name
        = profile_name (document.image->document.resources.assets.at (id));
    gtk_entry_set_placeholder_text (
        path,
        g_utf8_validate (name.c_str (), -1, nullptr) ? name.c_str () : "");
  }

  // what the user did, or the reason why not and the edit as it is
  void
  attempt (auto run, auto show)
  {
    if (!attached || showing)
      return;
    try
      {
        run ();
      }
    catch (const std::exception &e)
      {
        show ();
        report (e.what ());
      }
  }

  void
  cancel ()
  {
    if (auto task = std::exchange (reading, {}))
      task->cancel ();
  }

  void
  unbind ()
  {
    attached = false;
    cancel ();
  }

  // a new choice, an undo or an unbind revokes the pending reply
  void
  load (GtkEntry *path, auto apply, auto restore)
  {
    attempt (
        [&]
          {
            cancel ();
            const auto name = files::read (path);
            if (name.empty ())
              return;
            report ("");
            ready.emplace (
                [this, apply, restore]
                  {
                    if (auto done = take_finished (reading))
                      attempt ([&] { apply (done->get ()); }, restore);
                  });
            reading = document.workers.submit (
                [name] (std::stop_token)
                  {
                    auto asset = pinned_asset::read (name);
                    if (!asset)
                      throw std::invalid_argument (
                          _ ("cannot read the profile"));
                    return *asset;
                  },
                ready->remote ());
            if (!reading)
              throw std::runtime_error (_ ("image queue closed"));
          },
        restore);
  }

  void
  display (auto run)
  {
    showing = true;
    run ();
    showing = false;
  }
};

// calls a panel that is still there
template <class T>
auto
_run (const std::shared_ptr<T> &panel, auto act)
{
  return [weak = std::weak_ptr (panel), act]
    {
      if (const auto p = weak.lock ())
        (*p.*act) ();
    };
}

GtkWidget *
_choose (GtkBox *box, const char *label,
         const std::vector<bauhaus::option> &options, int selected,
         std::function<void (int)> changed)
{
  auto *row = GTK_BOX (gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 8));
  auto *title = gtk_label_new (label);
  gtk_label_set_xalign (GTK_LABEL (title), 0);
  gtk_label_set_wrap (GTK_LABEL (title), true);
  gtk_box_append (row, title);
  auto *chooser
      = bauhaus::chooser (label, options, selected, std::move (changed));
  gtk_widget_set_sensitive (chooser, options.size () > 1);
  gtk_widget_set_hexpand (chooser, true);
  gtk_box_append (row, chooser);
  gtk_box_append (box, GTK_WIDGET (row));
  return chooser;
}

// a dialog reserves twenty characters for labels. the sidebar has less room
GtkWidget *
_compact (auto *control)
{
  auto *row = gtk_widget_get_parent (GTK_WIDGET (control));
  gtk_label_set_width_chars (GTK_LABEL (gtk_widget_get_first_child (row)), -1);
  return row;
}

const char *
_name (dt_colorspaces_color_profile_type_t type)
{
  const auto found = std::ranges::find (files::profiles, type,
                                        &files::profile_choice::type);
  return found == std::end (files::profiles) ? _ ("none") : _ (found->name);
}

const char *
_original_name (const input_facts &facts)
{
  if (facts.mosaic ())
    return facts.xyz_to_camera ? _ ("camera matrix") : _ ("none");
  return facts.embedded_profile                ? _ ("embedded ICC profile")
         : facts.encoding == DT_COLORSPACE_LAB ? _ ("Lab")
                                               : _name (facts.encoding);
}

bool
_takes_file (const input_facts &facts)
{
  return facts.samples != color_model::lab
         && assignable (DT_COLORSPACE_FILE, facts.traits ());
}

// only what this original can use, without a second name for its own colors
std::vector<bauhaus::option>
_profiles (const input_facts &facts)
{
  std::vector<bauhaus::option> list{ { DT_COLORSPACE_NONE,
                                       _original_name (facts) } };
  if (facts.dng && facts.dng->profile
      && assignable (DT_COLORSPACE_DNG_LOOK, facts.traits ()))
    {
      const bool forward = std::ranges::any_of (
          facts.dng->profile->lights,
          [] (const auto &light) { return light.forward.has_value (); });
      list.push_back (
          { DT_COLORSPACE_DNG_LOOK,
            forward ? _ ("DNG forward matrix") : _ ("DNG embedded look") });
    }
  if (facts.mosaic () || facts.samples == color_model::rgb)
    for (const auto &[type, name] : files::profiles)
      if (type != DT_COLORSPACE_NONE && type != DT_COLORSPACE_FILE
          && (type != facts.encoding || facts.embedded_profile)
          && assignable (type, facts.traits ()))
        list.push_back ({ type, _ (name) });
  if (_takes_file (facts))
    list.push_back ({ DT_COLORSPACE_FILE, facts.mosaic ()
                                              ? _ ("ICC or DCP file")
                                              : _ ("ICC file") });
  return list;
}

struct input_panel : panel
{
  input_color shown{};
  std::optional<asset_id> file{}; // the last one, to come back to it
  GtkWidget *profile = nullptr, *working = nullptr, *gamut = nullptr;
  GtkEntry *path = nullptr;

  using panel::panel;

  const input_facts &
  facts () const
  {
    return document.original->facts;
  }

  int
  selected () const
  {
    const auto type = shown.profile;
    return type == facts ().encoding && !facts ().embedded_profile
               ? DT_COLORSPACE_NONE
               : type;
  }

  void
  show_path (bool visible) const
  {
    gtk_widget_set_visible (gtk_widget_get_parent (GTK_WIDGET (path)),
                            visible);
  }

  void
  show ()
  {
    cancel ();
    shown = now ().color;
    gtk_editable_set_text (GTK_EDITABLE (path), "");
    if (shown.icc && shown.icc != file)
      {
        file = shown.icc;
        describe (path, *file);
      }
    bauhaus::set_choice (profile, selected ());
    bauhaus::set_choice (gamut, int (shown.gamut));
    show_path (shown.icc.has_value ());
  }

  void
  refresh (bool reset)
  {
    if (attached)
      display (
          [&]
            {
              bauhaus::set_choice (working, now ().working);
              // a file can still be missing for the choice of the user
              if (reset || now ().color != shown)
                {
                  report ("");
                  show ();
                }
            });
  }

  void
  restore ()
  {
    display ([&] { show (); });
  }

  void
  assign (dt_colorspaces_color_profile_type_t type)
  {
    attempt (
        [&]
          {
            report ("");
            cancel ();
            auto next = now ().color;
            next.profile = type;
            next.icc.reset ();
            show_path (type == DT_COLORSPACE_FILE);
            if (type == DT_COLORSPACE_FILE)
              {
                if (!file)
                  {
                    gtk_widget_grab_focus (GTK_WIDGET (path));
                    return;
                  }
                next.icc = file;
              }
            document.change ({ .input = next });
          },
        [&] { restore (); });
  }

  void
  open ()
  {
    load (
        path,
        [this] (const pinned_asset &asset)
          {
            auto next = now ().color;
            next.profile = DT_COLORSPACE_FILE;
            next.icc = asset.id ();
            document.change ({ .input = next }, { { asset.id (), asset } });
          },
        [this] { restore (); });
  }

  void
  confine (color_gamut value)
  {
    attempt (
        [&]
          {
            report ("");
            auto next = now ().color;
            next.gamut = value;
            document.change ({ .input = next });
          },
        [&] { restore (); });
  }

  void
  convert (dt_colorspaces_color_profile_type_t space)
  {
    attempt (
        [&]
          {
            report ("");
            document.change ({ .working = space });
          },
        [&]
          {
            display ([&] { bauhaus::set_choice (working, now ().working); });
          });
  }

  template <class T>
  static std::function<void (int)>
  sends (const std::shared_ptr<input_panel> &panel,
         void (input_panel::*act) (T))
  {
    return [weak = std::weak_ptr (panel), act] (int value)
      {
        if (const auto p = weak.lock ())
          (*p.*act) (T (value));
      };
  }
};

color_controls
_input (const color_document &document)
{
  const auto p = std::make_shared<input_panel> (document);
  p->shown = p->now ().color;
  p->profile = _choose (p->box, _ ("input profile"), _profiles (p->facts ()),
                        p->selected (), p->sends (p, &input_panel::assign));
  p->path = files::path (p->box, _ ("file"), file_choice::open, {});
  _compact (p->path);
  gtk::on (p->path, "changed", _run (p, &panel::cancel));
  gtk::on (p->path, "activate", _run (p, &input_panel::open));
  std::vector<bauhaus::option> spaces;
  for (const auto &[type, name] : files::profiles)
    if (linear_working (type))
      spaces.push_back ({ type, _ (name) });
  p->working
      = _choose (p->box, _ ("working profile"), spaces, p->now ().working,
                 p->sends (p, &input_panel::convert));
  p->gamut = _choose (
      p->box, _ ("gamut clipping"),
      { { int (color_gamut::unlimited), _ ("off") },
        { int (color_gamut::rec709), _name (DT_COLORSPACE_SRGB) },
        { int (color_gamut::adobe_rgb), _name (DT_COLORSPACE_ADOBERGB) },
        { int (color_gamut::rec2020), _ ("Rec. 2020") } },
      int (p->shown.gamut), p->sends (p, &input_panel::confine));
  gtk_box_append (p->box, GTK_WIDGET (p->problem));
  p->restore ();
  return { GTK_WIDGET (p->box), [p] { p->unbind (); },
           [p] (bool reset) { p->refresh (reset); } };
}

struct output_panel : panel
{
  std::optional<output_color> shown{};
  std::optional<output_color> file{}; // the last one, to come back to it
  files::profile_fields fields;

  explicit output_panel (const color_document &d)
      : panel (d), fields (box, edit{}.output, false, _ ("export profile"),
                           _ ("output intent"))
  {
  }

  output_color
  current () const
  {
    return { now ().output, now ().output_profile };
  }

  void
  show ()
  {
    cancel ();
    shown = current ();
    auto target = shown->target;
    // an assigned ICC profile already belongs to the document, even when
    // its old path is no longer readable
    if (shown->profile)
      {
        if (!file || file->profile != shown->profile)
          describe (fields.icc, *shown->profile);
        file = shown;
        target.type = DT_COLORSPACE_FILE;
      }
    target.filename[0] = 0;
    fields.set (target);
  }

  void
  refresh (bool reset)
  {
    if (attached && (reset || current () != shown))
      {
        report ("");
        restore ();
      }
  }

  void
  restore ()
  {
    display ([&] { show (); });
  }

  void
  open ()
  {
    load (
        fields.icc,
        [this] (const pinned_asset &asset)
          {
            auto target = fields.settings ();
            target.filename[0] = 0;
            document.change ({ .output = output_color{ target, asset.id () } },
                             { { asset.id (), asset } });
          },
        [this] { restore (); });
  }

  void
  send ()
  {
    attempt (
        [&]
          {
            output_color next{ fields.settings () };
            next.target.filename[0] = 0;
            if (next.target.type == DT_COLORSPACE_FILE)
              {
                if (!file)
                  {
                    report ("");
                    gtk_widget_grab_focus (GTK_WIDGET (fields.icc));
                    return;
                  }
                next.profile = file->profile;
                next.target.type = file->target.type;
                g_strlcpy (next.target.filename, file->target.filename,
                           sizeof next.target.filename);
              }
            // GTK can notify again after restore() rolled back a change
            if (next == current ())
              return;
            report ("");
            document.change ({ .output = next });
            if (next != current ())
              restore ();
          },
        [&] { restore (); });
  }

  void
  choose ()
  {
    cancel ();
    send ();
  }
};

color_controls
_output (const color_document &document)
{
  const auto p = std::make_shared<output_panel> (document);
  _compact (p->fields.type);
  _compact (p->fields.icc);
  _compact (p->fields.peak);
  gtk_box_reorder_child_after (p->box, _compact (p->fields.intent), nullptr);
  const auto send = _run (p, &output_panel::send);
  gtk::on (p->fields.type, "notify::selected",
           _run (p, &output_panel::choose));
  gtk::on (p->fields.intent, "notify::selected", send);
  gtk::on (p->fields.bpc, "toggled", send);
  gtk::on (p->fields.peak, "value-changed", send);
  gtk::on (p->fields.icc, "changed", _run (p, &panel::cancel));
  gtk::on (p->fields.icc, "activate", _run (p, &output_panel::open));
  gtk_box_append (p->box, GTK_WIDGET (p->problem));
  p->restore ();
  return { GTK_WIDGET (p->box), [p] { p->unbind (); },
           [p] (bool reset) { p->refresh (reset); } };
}
}

void
color_document::change (color_change colors,
                        const std::map<asset_id, pinned_asset> &profiles) const
{
  auto &document = image->document;
  const auto profile = [&] (asset_id id) -> const pinned_asset &
    {
      const auto found = profiles.find (id);
      return found == profiles.end () ? document.resources.assets.at (id)
                                      : found->second;
    };
  const auto next
      = validate_order (with_colors (*document.editor.current (), colors));
  if (!next)
    throw std::invalid_argument (
        _ ("the profile does not fit this photograph"));
  if (const auto &input = colors.input)
    {
      const auto &facts = original->facts;
      if (input->profile != DT_COLORSPACE_NONE
          && (facts.samples == color_model::lab
              || (facts.samples == color_model::cmyk && !input->icc)))
        throw std::invalid_argument (
            _ ("the profile does not fit this photograph"));
      if (facts.mosaic () && input->profile != DT_COLORSPACE_NONE)
        {
          if (input->profile == DT_COLORSPACE_DNG_LOOK
              && !(facts.dng && facts.dng->profile))
            throw std::invalid_argument (_ ("this photograph has no profile"));
          // a profile can be valid on its own and still fail to balance this
          // sensor
          const auto &settings = next->operations ()
                                     .front ()
                                     .settings.as<rawprepare_settings> ();
          const auto &assets = input->icc && profiles.contains (*input->icc)
                                   ? profiles
                                   : document.resources.assets;
          camera_profile (facts, *input, assets, (*next)->working,
                          sensor_gains (settings, facts));
        }
      else if (input->icc)
        check_input_profile (profile (*input->icc), facts);
    }
  if (auto &output = colors.output)
    {
      const auto icc = output->profile
                           ? std::optional (profile (*output->profile))
                           : std::nullopt;
      output->target = bind_target (output->target, icc).settings;
    }
  for (const auto &[id, asset] : profiles)
    document.own (asset);
  if (image->actions.send (document.editor.id (), set_colors{ colors })
      == action_result::rejected)
    throw std::invalid_argument (_ ("finish the current change first"));
}

const color_panel input_colors{ input_color_panel,
                                N_ ("input color profile"),
                                _input,
                                { .input = input_color{},
                                  .working = edit{}.working } };
const color_panel output_colors{ output_color_panel,
                                 N_ ("output color profile"),
                                 _output,
                                 { .output = output_color{ edit{}.output } } };

const color_panel *
changed_colors (const edit &before, const edit &after)
{
  if (before.color != after.color || before.working != after.working)
    return &input_colors;
  if (before.output != after.output
      || before.output_profile != after.output_profile)
    return &output_colors;
  return nullptr;
}
}
