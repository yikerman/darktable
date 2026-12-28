/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ui/panels/color_boundary.hpp"
#include "catalog/edit_style.h"
#include "codecs/icc.h"
#include "codecs/input.h"
#include "runtime/camera_profile.h"
#include "runtime/photo.h"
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
  GtkWidget *profile = nullptr;
  GtkEntry *path = nullptr;
  std::vector<files::profile_file> installed;
  bool attached = true;
  bool showing = false; // the edit, so the controls send nothing

  std::optional<job<pinned_asset>> reading;
  std::optional<gtk::wakeup> ready;
  std::optional<job<std::vector<files::profile_file>>> checking;
  std::optional<gtk::wakeup> checked;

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

  void
  show_profile (int choice, const std::optional<asset_id> &active) const
  {
    const char *name = "";
    if (active)
      for (std::size_t i = 0; i < installed.size (); ++i)
        if (installed[i].asset.id () == *active)
          {
            choice = DT_COLORSPACE_LAST + int (i);
            name = installed[i].path.c_str ();
            break;
          }
    gtk_editable_set_text (GTK_EDITABLE (path), name);
    gtk_editable_set_position (GTK_EDITABLE (path), -1);
    bauhaus::set_choice (profile, choice);
  }

  void
  populate (std::vector<files::profile_file> entries,
            const std::optional<asset_id> &active)
  {
    installed = std::move (entries);
    for (std::size_t i = 0; i < installed.size (); ++i)
      bauhaus::append_choice (
          profile, { DT_COLORSPACE_LAST + int (i), installed[i].name });
    // do not replace an unfinished file choice on a late reply
    if (active && !reading && files::read (path).empty ())
      show_profile (DT_COLORSPACE_FILE, active);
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
    if (checking)
      checking->cancel ();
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
         std::function<void (int)> changed, int reset)
{
  auto *chooser = bauhaus::chooser (label, options, selected,
                                    std::move (changed), reset);
  gtk_widget_set_sensitive (chooser, options.size () > 1);
  gtk_widget_set_hexpand (chooser, true);
  gtk_box_append (box, chooser);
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
  if (type == DT_COLORSPACE_SRGB)
    return _ ("sRGB");
  const auto found = std::ranges::find (files::profiles, type,
                                        &files::profile_choice::type);
  return found == std::end (files::profiles) ? _ ("none") : _ (found->name);
}

const char *
_original_name (const input_facts &facts)
{
  if (facts.raw ())
    return !facts.xyz_to_camera ? _ ("none")
           : facts.dng          ? _ ("embedded matrix")
                                : _ ("standard color matrix");
  return facts.embedded_profile                ? _ ("embedded ICC profile")
         : facts.encoding == DT_COLORSPACE_LAB ? _ ("Lab")
                                               : _name (facts.encoding);
}

std::string
_embedded_info (const input_facts &facts)
{
  if (!facts.embedded_profile)
    return {};
  icc::profile_handle profile (nullptr, cmsCloseProfile);
  try
    {
      profile = icc::open (*facts.embedded_profile);
    }
  catch (const std::invalid_argument &)
    {
      // the edit may already replace a damaged embedded profile
      return {};
    }
  const auto info = [&] (cmsInfoType field)
    {
      const auto size = cmsGetProfileInfoASCII (profile.get (), field, "en",
                                                "US", nullptr, 0);
      std::string value (size, '\0');
      if (size)
        cmsGetProfileInfoASCII (profile.get (), field, "en", "US",
                                value.data (), size);
      g_autofree char *text = g_utf8_make_valid (value.c_str (), -1);
      return std::string (text);
    };
  const auto version = cmsGetEncodedICCversion (profile.get ());
  const char *kind
      = cmsIsMatrixShaper (profile.get ()) ? "Matrix"
        : cmsIsCLUT (profile.get (), INTENT_PERCEPTUAL, LCMS_USED_AS_INPUT)
            ? "LUT"
            : "";
  g_autofree char *text = g_markup_printf_escaped (
      _ ("embedded ICC profile properties:\n\n"
         "name: <b>%s</b>\n"
         "version: <b>%d.%d</b>\n"
         "type: <b>%s</b>\n"
         "manufacturer: <b>%s</b>\n"
         "model: <b>%s</b>\n"
         "copyright: <b>%s</b>\n\n"),
      info (cmsInfoDescription).c_str (), int (version >> 24),
      int ((version >> 20) & 15), kind, info (cmsInfoManufacturer).c_str (),
      info (cmsInfoModel).c_str (), info (cmsInfoCopyright).c_str ());
  return text;
}

bool
_takes_file (const input_facts &facts)
{
  return facts.samples != color_model::lab
         && assignable (DT_COLORSPACE_FILE, facts.traits ());
}

bool
_has_look (const input_facts &facts)
{
  return facts.dng && facts.dng->profile
         && std::ranges::any_of (
             facts.dng->profile->lights, [] (const auto &light)
               { return light.forward || !light.map.empty (); });
}

// only what this original can use, without a second name for its own colors
std::vector<bauhaus::option>
_profiles (const input_facts &facts, int selected)
{
  std::vector<bauhaus::option> list{ { DT_COLORSPACE_NONE,
                                       _original_name (facts) } };
  if (_has_look (facts)
      && assignable (DT_COLORSPACE_DNG_LOOK, facts.traits ()))
    {
      const bool forward = std::ranges::any_of (
          facts.dng->profile->lights,
          [] (const auto &light) { return light.forward.has_value (); });
      list.push_back (
          { DT_COLORSPACE_DNG_LOOK,
            forward ? _ ("DNG forward matrix") : _ ("DNG embedded look") });
    }
  else if (selected == DT_COLORSPACE_DNG_LOOK)
    list.push_back (
        { DT_COLORSPACE_DNG_LOOK, _ ("DNG calibration (legacy)") });
  if (facts.dng && facts.dng->standard)
    list.push_back (
        { DT_COLORSPACE_STANDARD_MATRIX, _ ("standard color matrix") });
  for (const auto &[type, name] :
       { bauhaus::option{ DT_COLORSPACE_ENHANCED_MATRIX,
                          _ ("enhanced color matrix") },
         bauhaus::option{ DT_COLORSPACE_VENDOR_MATRIX,
                          _ ("vendor color matrix") },
         bauhaus::option{ DT_COLORSPACE_ALTERNATE_MATRIX,
                          _ ("alternate color matrix") } })
    if (facts.matrices.contains (dt_colorspaces_color_profile_type_t (type)))
      list.push_back ({ type, name });
  if (facts.raw () || facts.samples == color_model::rgb)
    for (const auto &[type, name] : files::profiles)
      if (type != DT_COLORSPACE_NONE && type != DT_COLORSPACE_FILE
          && (type != facts.encoding || facts.embedded_profile)
          && assignable (type, facts.traits ()))
        list.push_back ({ type, _name (type) });
  if (_takes_file (facts))
    list.push_back ({ DT_COLORSPACE_FILE,
                      facts.raw () ? _ ("ICC or DCP file") : _ ("ICC file") });
  return list;
}

struct input_panel : panel
{
  input_color shown{};
  std::optional<asset_id> file{}; // the last one, to come back to it
  GtkWidget *working = nullptr, *gamut = nullptr;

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
    if (type == DT_COLORSPACE_STANDARD_MATRIX && !facts ().dng)
      return DT_COLORSPACE_NONE;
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
    if (shown.icc && shown.icc != file)
      {
        file = shown.icc;
        describe (path, *file);
      }
    show_profile (selected (), shown.icc);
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
  apply (const pinned_asset &asset)
  {
    auto next = now ().color;
    next.profile = DT_COLORSPACE_FILE;
    next.icc = asset.id ();
    document.change ({ .input = next }, { { asset.id (), asset } });
  }

  void
  assign (int choice)
  {
    attempt (
        [&]
          {
            report ("");
            cancel ();
            if (choice >= DT_COLORSPACE_LAST)
              return apply (installed.at (choice - DT_COLORSPACE_LAST).asset);
            const auto type = dt_colorspaces_color_profile_type_t (choice);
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
        path, [this] (const pinned_asset &asset) { apply (asset); },
        [this] { restore (); });
  }

  void
  inputs (const std::vector<files::profile_file> &entries)
  {
    checked.emplace (
        [this]
          {
            if (auto done = take_finished (checking); attached && done)
              populate (done->get (), now ().color.icc);
          });
    checking = document.workers.submit (
        [original = document.original,
         entries = entries] (std::stop_token stop) mutable
          {
            std::erase_if (entries,
                           [&] (const auto &entry)
                             {
                               check_canceled (stop);
                               try
                                 {
                                   check_input_profile (entry.asset,
                                                        original->facts);
                                   return false;
                                 }
                               catch (const std::invalid_argument &)
                                 {
                                   return true;
                                 }
                             });
            return std::move (entries);
          },
        checked->remote ());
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
  p->profile = _choose (p->box, _ ("input profile"),
                        _profiles (p->facts (), p->selected ()),
                        p->selected (), p->sends (p, &input_panel::assign),
                        initial_color (p->now ().input).profile);
  p->path = files::path (p->box, _ ("file"), file_choice::open, {});
  _compact (p->path);
  gtk::on (p->path, "changed", _run (p, &panel::cancel));
  gtk::on (p->path, "activate", _run (p, &input_panel::open));
  if (document.installed)
    {
      document.installed->tooltip (p->profile, files::profile_role::input,
                                   _ ("external ICC profiles"),
                                   _embedded_info (p->facts ()));
      if (_takes_file (p->facts ()))
        document.installed->when_ready (
            [weak = std::weak_ptr (p)] (const auto &files)
              {
                if (auto self = weak.lock ();
                    self && self->attached && !files.input.empty ())
                  self->inputs (files.input);
              });
    }
  std::vector<bauhaus::option> spaces;
  for (const auto &[type, name] : files::profiles)
    if (linear_working (type))
      spaces.push_back ({ type, _ (name) });
  p->working
      = _choose (p->box, _ ("working profile"), spaces, p->now ().working,
                 p->sends (p, &input_panel::convert), default_working);
  p->gamut = _choose (
      p->box, _ ("gamut clipping"),
      { { int (color_gamut::unlimited), _ ("off") },
        { int (color_gamut::srgb), _name (DT_COLORSPACE_SRGB) },
        { int (color_gamut::adobe_rgb), _name (DT_COLORSPACE_ADOBERGB) },
        { int (color_gamut::rec709), _name (DT_COLORSPACE_LIN_REC709) },
        { int (color_gamut::rec2020), _name (DT_COLORSPACE_LIN_REC2020) } },
      int (p->shown.gamut), p->sends (p, &input_panel::confine),
      int (color_gamut::unlimited));
  gtk_box_append (p->box, GTK_WIDGET (p->problem));
  p->restore ();
  return { GTK_WIDGET (p->box), [p] { p->unbind (); },
           [p] (bool reset) { p->refresh (reset); } };
}

struct output_panel : panel
{
  std::optional<output_color> shown{}, file{};
  GtkWidget *intent = nullptr, *peak = nullptr, *pq = nullptr;
  GtkCheckButton *bpc = nullptr;

  using panel::panel;

  output_color
  current () const
  {
    return { now ().output, now ().output_profile };
  }

  void
  visibility (bool external, bool intents, bool linear, bool hdr) const
  {
    gtk_widget_set_visible (gtk_widget_get_parent (GTK_WIDGET (path)),
                            external);
    gtk_widget_set_visible (intent, intents);
    gtk_widget_set_visible (
        GTK_WIDGET (bpc),
        intents && now ().output.intent == DT_INTENT_RELATIVE_COLORIMETRIC);
    gtk_widget_set_visible (peak, linear);
    gtk_widget_set_visible (pq, hdr);
  }

  void
  restore ()
  {
    display (
        [&]
          {
            cancel ();
            shown = current ();
            const auto &target = shown->target;
            std::optional<pinned_asset> icc;
            if (shown->profile)
              {
                if (!file || file->profile != shown->profile)
                  describe (path, *shown->profile);
                file = shown;
                icc = document.image->document.resources.assets.at (
                    *shown->profile);
              }
            const bool hdr
                = dt_colorspaces_hdr_transfer (target.type) == DT_HDR_PQ;
            show_profile (shown->profile ? DT_COLORSPACE_FILE : target.type,
                          shown->profile);
            bauhaus::set_choice (intent, target.intent);
            gtk_check_button_set_active (bpc, target.bpc);
            const auto effective = bind_target (target, icc);
            visibility (icc.has_value (), icc && profile_has_intents (*icc),
                        effective.linear_rgb, hdr);
            if (effective.linear_rgb || hdr)
              bauhaus::set_value (hdr ? pq : peak, effective.settings.peak);
          });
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
  apply (const pinned_asset &asset)
  {
    auto target = now ().output;
    target.type = DT_COLORSPACE_FILE;
    target.filename[0] = 0;
    document.change ({ .output = output_color{ target, asset.id () } },
                     { { asset.id (), asset } });
    restore ();
  }

  void
  open ()
  {
    load (
        path, [this] (const pinned_asset &asset) { apply (asset); },
        [this] { restore (); });
  }

  void
  send (output_color next)
  {
    attempt (
        [&]
          {
            report ("");
            cancel ();
            if (next.target.type == DT_COLORSPACE_FILE && !next.profile)
              {
                visibility (true, false, false, false);
                report (_ ("output profile not found"));
                gtk_widget_grab_focus (GTK_WIDGET (path));
                return;
              }
            document.change ({ .output = next });
            restore ();
          },
        [&] { restore (); });
  }

  void
  choose (int type)
  {
    if (type >= DT_COLORSPACE_LAST)
      return attempt (
          [&]
            {
              report ("");
              cancel ();
              apply (installed.at (type - DT_COLORSPACE_LAST).asset);
            },
          [&] { restore (); });
    auto next = current ();
    next.target.type = dt_colorspaces_color_profile_type_t (type);
    next.profile.reset ();
    next.target.filename[0] = 0;
    if (type == DT_COLORSPACE_FILE && file)
      {
        next.profile = file->profile;
        next.target.type = file->target.type;
        g_strlcpy (next.target.filename, file->target.filename,
                   sizeof next.target.filename);
      }
    send (next);
  }

  void
  compensate ()
  {
    if (attached && !showing)
      {
        auto next = current ();
        next.target.bpc = files::read (bpc);
        send (next);
      }
  }
};

color_controls
_output (const color_document &document)
{
  const auto p = std::make_shared<output_panel> (document);
  std::vector<bauhaus::option> profiles;
  for (const auto &[type, name] : files::profiles)
    if (files::output_choice (type, document.allow_lab_output)
        || type == p->now ().output.type)
      profiles.push_back ({ type, _ (name) });
  const auto weak = std::weak_ptr (p);
  p->profile = _choose (
      p->box, _ ("output profile"), profiles, edit{}.output.type,
      [weak] (int type)
        {
          if (auto self = weak.lock (); self && self->attached)
            self->choose (type);
        },
      edit{}.output.type);
  p->path = files::path (p->box, _ ("ICC file"), file_choice::open, {});
  _compact (p->path);
  gtk::on (p->path, "changed", _run (p, &panel::cancel));
  gtk::on (p->path, "activate", _run (p, &output_panel::open));
  if (document.installed)
    {
      document.installed->tooltip (p->profile, files::profile_role::output,
                                   _ ("output ICC profiles"));
      document.installed->when_ready (
          [weak] (const auto &files)
            {
              if (auto self = weak.lock (); self && self->attached)
                self->populate (files.output, self->now ().output_profile);
            });
    }
  p->intent = _choose (
      p->box, _ ("output intent"),
      { { DT_INTENT_PERCEPTUAL, _ ("perceptual") },
        { DT_INTENT_RELATIVE_COLORIMETRIC, _ ("relative colorimetric") },
        { DT_INTENT_SATURATION, C_ ("rendering intent", "saturation") },
        { DT_INTENT_ABSOLUTE_COLORIMETRIC, _ ("absolute colorimetric") } },
      edit{}.output.intent,
      [weak] (int value)
        {
          if (auto self = weak.lock (); self && self->attached)
            {
              auto next = self->current ();
              next.target.intent = dt_iop_color_intent_t (value);
              self->send (next);
            }
        },
      edit{}.output.intent);
  p->bpc = files::toggle (p->box, _ ("black point compensation"), true);
  gtk::on (p->bpc, "toggled", _run (p, &output_panel::compensate));
  const auto slider = [&] (double minimum, double reset)
    {
      auto *control = bauhaus::slider (
          _ ("target peak"),
          { .min = minimum,
            .max = DT_HDR_PQ_PEAK_NITS,
            .reset = reset,
            .suffix = _ (" nits"),
            .logarithmic = true },
          reset,
          [weak] (drag_phase phase, double value)
            {
              if (auto self = weak.lock ();
                  self && self->attached && phase == drag_phase::end)
                {
                  auto next = self->current ();
                  next.target.peak = float (value);
                  self->send (next);
                }
            });
      gtk_box_append (p->box, control);
      return control;
    };
  p->peak = slider (DT_HDR_REFERENCE_WHITE_NITS, DT_HDR_REFERENCE_WHITE_NITS);
  p->pq = slider (DT_HDR_REFERENCE_WHITE_NITS + 1, DT_HDR_DEFAULT_PEAK_NITS);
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
      if (facts.raw () && input->profile != DT_COLORSPACE_NONE)
        {
          if (!matches (**next, *original)
              || (input->profile == DT_COLORSPACE_DNG_LOOK
                  && !_has_look (facts)
                  && document.editor.current ()->color.profile
                         != DT_COLORSPACE_DNG_LOOK))
            throw std::invalid_argument (_ ("this photograph has no profile"));
          // a profile can be valid on its own and still fail to balance this
          // sensor
          const auto &assets = input->icc && profiles.contains (*input->icc)
                                   ? profiles
                                   : document.resources.assets;
          camera_profile (facts, *input, assets, (*next)->working,
                          camera_levels (*next, original_frame (*original)));
        }
      else if (input->icc)
        check_input_profile (profile (*input->icc), facts);
    }
  if (auto &output = colors.output)
    {
      if (!allow_lab_output && output->target.type == DT_COLORSPACE_XYZ
          && document.editor.current ()->output.type != DT_COLORSPACE_XYZ)
        throw std::invalid_argument (_ ("XYZ output is disabled"));
      const auto icc = output->profile
                           ? std::optional (profile (*output->profile))
                           : std::nullopt;
      output->target.peak = bind_target (output->target, icc).settings.peak;
    }
  for (const auto &[id, asset] : profiles)
    document.own (asset);
  if (image->actions.send (document.editor.id (), set_colors{ colors })
      == action_result::rejected)
    throw std::invalid_argument (_ ("finish the current change first"));
}

const color_panel input_colors{
  input_color_panel, N_ ("input color profile"), _input,
  [] (const input_traits &input)
    {
      return color_change{ .input = initial_color (input),
                           .working = default_working };
    }
};
const color_panel output_colors{
  output_color_panel, N_ ("output color profile"), _output,
  [] (const input_traits &)
    { return color_change{ .output = output_color{ edit{}.output } }; }
};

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
