/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "codecs/input.h"
#include "ir/edit_codec.h"
#include "ops/ashift/settings.h"
#include "ops/basecurve/settings.h"
#include "ops/channelmixerrgb/settings.h"
#include "ops/colormapping/settings.h"
#include "ops/demosaic/settings.h"
#include "ops/denoiseprofile/settings.h"
#include "ops/filmicrgb/settings.h"
#include "ops/highlights/settings.h"
#include "ops/watermark/settings.h"
#include "runtime/photo.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/RECORDS/state.h"
#include "tests/unit/support/edits.h"
#include "ui/gtk_ffi.hpp"
#include "ui/gui/module_defaults.hpp"
#include "ui/gui/presets.hpp"
#include "ui/panels/operation_gui.hpp"

#include <algorithm>
#include <cmath>
#include <numeric>

using namespace dt;
using cases::check;

namespace
{
using calibration = channelmixerrgb_settings;
using enum scene_illuminant;

void
_availability ()
{
  using enum input_kind;
  const auto verify = [] (input_kind kind, bool passthrough,
                          std::initializer_list<std::string_view> blocked)
    {
      edit image{};
      image.input.kind = kind;
      if (kind != rgb)
        image.stack.push_back ({ { 1 }, defaults ("rawprepare") });
      if (kind != rgb && kind != linear_raw)
        image.stack.push_back (
            { { 2 },
              default_demosaic (passthrough ? input_kind::monochrome
                                            : kind) });
      edit_session editor (cases::valid (image));
      edit_events events;
      edit_actions actions (editor, events);
      panel_context c{ editor, actions, events, {} };
      for (const auto *spec : operations ())
        check (bool (module_unavailable (c, spec->name))
               == std::ranges::contains (blocked, spec->name));
      if (kind == input_kind::monochrome || passthrough)
        {
          const auto exposure
              = module_defaults (c, "exposure").as<exposure_settings> ();
          check (exposure.ev == 0 && exposure.black == 0
                 && exposure.compensate_bias);
          check (module_defaults (c, calibration::name)
                     .as<calibration> ()
                     .adaptation
                 == ops::calibration_space::rgb);
          check (
              module_defaults (c, "demosaic").as<demosaic_settings> ().method
              == reconstruction::monochrome);
        }
      check (*editor.current () == image);
    };
  verify (
      rgb, false,
      { "rawprepare", "hotpixels", "cacorrect", "demosaic", "rawdenoise" });
  verify (linear_raw, false,
          { "hotpixels", "cacorrect", "demosaic", "rawdenoise" });
  verify (input_kind::monochrome, false,
          { "cacorrect", "colorreconstruct", "highlights", "rawdenoise" });
  verify (bayer, true, { "cacorrect", "colorreconstruct", "highlights" });
  verify (xtrans, false, { "cacorrect" });
  verify (four_color, false, { "cacorrect" });
  verify (bayer, false, {});
}

GtkWidget *
_field (GtkWidget *root, std::string_view name)
{
  if (const auto *address = gtk::attached<field_address> (root);
      address && address->key == name)
    return root;
  for (auto *child = gtk_widget_get_first_child (root); child;
       child = gtk_widget_get_next_sibling (child))
    if (auto *found = _field (child, name))
      return found;
  return nullptr;
}

void
_adaptation (const panel_context &c)
{
  auto &editor = c.editor;
  const auto root = editor.current ();
  const auto &first = cases::step<calibration> (*root);
  const auto id = first.id;
  check (module_defaults (c, calibration::name, id) == first.params);
  const auto mixer = module_defaults (c, calibration::name).as<calibration> ();
  check (mixer.adaptation == ops::calibration_space::rgb
         && mixer.illuminant == pipeline);
  check (!module_warning (c, first));
  const auto send = [&] (const auto &command)
    {
      check (c.actions.send (editor.id (), command) == action_result::changed);
    };
  const auto panel = std::ranges::find (editor_panels (),
                                        std::string_view (calibration::name),
                                        &panel_definition::name)
                         ->build (c, id);
  auto *window = GTK_WINDOW (gtk_window_new ());
  gtk_window_set_child (window, panel.widget);
  gtk_window_present (window);
  gtk_test_widget_wait_for_draw (panel.widget);
  auto *illuminant = GTK_DROP_DOWN (_field (panel.widget, "illuminant"));
  const auto label = [&] () -> std::string_view
    {
      return gtk_string_object_get_string (
          GTK_STRING_OBJECT (gtk_drop_down_get_selected_item (illuminant)));
    };
  check (label () == "as shot in camera");
  check (!gtk_widget_is_sensitive (_field (panel.widget, "adaptation")));
  const auto copy = duplicate_instance (editor, id).value ();
  send (copy.change);
  const auto conflict = [&] (bool expected)
    {
      panel.refresh (present (c.find (id)));
      check (bool (module_warning (c, present (c.find (id)))) == expected);
      check (bool (module_warning (c, present (c.find (copy.id))))
             == expected);
      check (bool (gtk_widget_get_visible (
                 gtk_widget_get_first_child (panel.widget)))
             == expected);
    };
  conflict (true);
  const mask_id coverage{ 5 };
  send (
      set_masks{ copy.id, coverage, { { coverage, mask{ copy.id, .5f } } } });
  conflict (false);
  send (set_masks{
      .target = copy.id, .coverage = coverage, .blend_enabled = false });
  conflict (true);
  send (set_enabled{ copy.id, false });
  conflict (false);
  send (replace_settings{ id, calibration{} });
  panel.refresh (present (c.find (id)));
  check (label () == "D (daylight)");
  bauhaus::reset (GTK_WIDGET (illuminant));
  check (label () == "as shot in camera"
         && c.find<calibration> (id)->illuminant == as_shot);
  panel.unbind ();
  gtk_window_destroy (window);
}

void
_jpeg (const cases::profile &paths)
{
  const auto path = paths.output / "color.jpg";
  gtk::owned<GdkPixbuf> rgb (
      gdk_pixbuf_new (GDK_COLORSPACE_RGB, false, 8, 4, 4));
  gdk_pixbuf_fill (rgb.get (), 0xfe1030ff);
  check (
      gdk_pixbuf_save (rgb.get (), path.c_str (), "jpeg", nullptr, nullptr));
  auto photo = std::make_shared<decoded_image> (
      decode_source (pinned_source::read (path).value ()));
  edit_session editor (initial_edit (*photo));
  edit_events events;
  edit_actions actions (editor, events);
  panel_context c{ .editor = editor,
                   .actions = actions,
                   .events = events,
                   .facts = {},
                   .original = photo };
  check (module_defaults (c, "filmicrgb") == ops::filmicrgb_settings{});
  check (module_defaults (c, calibration::name) == calibration{});
  check (module_defaults (c, "exposure") == exposure_settings{});
  check (
      module_unavailable (c, "hotpixels")
      == std::string_view ("hot pixel correction\nonly works for raw images"));
  check (module_unavailable (c, "rawdenoise")
         == std::string_view ("raw denoising\nonly works for raw images"));
  check (editor.current ()->stack.empty ());
}

void
_source (const cases::profile &paths)
{
  const auto path = paths.output / "camera.dng";
  cases::write_bayer (path);
  auto photo = std::make_shared<decoded_image> (
      decode_source (pinned_source::read (path).value ()));
  photo->facts.make = "Nikon";
  photo->facts.model = "D5100";
  photo->facts.highlight_bias = 1;
  photo->facts.dng_noise = noise_profile{ { .001f, .002f, .004f } };
  photo->facts.linear_response_limit = .83f;
  photo->metadata = { { "make", "NIKON CORPORATION" },
                      { "model", "NIKON D5100" },
                      { "focal_length", "85" },
                      { "crop_factor", "1.5" },
                      { "exposure_bias", "-0.3" } };
  settings_store prefs (paths.config / "settings");
  edit_session editor (initial_edit (*photo));
  edit_events events;
  edit_actions actions (editor, events);
  panel_context c{ .editor = editor,
                   .actions = actions,
                   .events = events,
                   .facts = {},
                   .original = photo,
                   .preferences = &prefs };
  const auto root = editor.current ();
  const auto exposure = cases::step<exposure_settings> (*root).id;
  const auto first
      = module_defaults (c, "exposure", exposure).as<exposure_settings> ();
  check (first.ev == .95f && first.black == -1.f / 4096
         && first.compensate_bias);
  check (module_defaults (c, "exposure")
         == exposure_settings{ .compensate_highlights = false });
  const auto film
      = module_defaults (c, "filmicrgb").as<ops::filmicrgb_settings> ();
  check (film.black_point_source == -7.5f && film.white_point_source == 4.8f);
  c.workflow = pixel_workflow::display;
  check (module_defaults (c, "exposure", exposure) == exposure_settings{});
  check (module_defaults (c, "filmicrgb") == ops::filmicrgb_settings{});
  check (module_defaults (c, "highlights").as<ops::highlights_settings> ().clip
         == .83f);
  prefs.set (ashift_autocrop_choice, int (ops::ashift_crop::original));
  const auto perspective
      = module_defaults (c, "ashift").as<ops::ashift_settings> ();
  check (perspective.f_length == 85 && perspective.crop_factor == 1.5f
         && perspective.cropmode == ops::ashift_crop::original);
  const auto noise = module_defaults (c, "denoiseprofile")
                         .as<ops::denoiseprofile_settings> ();
  check (noise.compensate_hilite_pres && noise.radius == 8
         && noise.scattering == 1);
  check (module_defaults (c, "watermark") == ops::watermark_settings{});
  const auto curve = [&] (std::optional<instance_id> id = {})
    {
      return module_defaults (c, "basecurve", id)
          .as<ops::basecurve_settings> ()
          .points;
    };
  check (curve ().size () == 6);
  prefs.set (per_camera, true);
  check (curve ().size () == 20);
  check (editor.current () == root);
  const instance_id manual{ 50 };
  const auto prior
      = preset ("basecurve", operation ("basecurve").presets.front ());
  check (actions.send (editor.id (), add_default{ { manual, prior } })
         == action_result::changed);
  check (curve (manual).size () == 20 && curve ().size () == 2);
  auto next = std::make_shared<decoded_image> (*photo);
  next->facts.make = "Canon";
  next->facts.model = "Canon EOS 6D";
  next->metadata = { { "focal_length", "40" } };
  c.original = next;
  check (curve (manual).size () == 12);
  const auto before = editor.current ();
  const auto changed = checked (reset_instance (
      *before, manual, module_defaults (c, "basecurve", manual)));
  check (actions.send (editor.id (), apply_revision{ before, changed })
         == action_result::changed);
  check (c.find<ops::basecurve_settings> (manual)->points.size () == 12);
  check (actions.send (editor.id (), undo{}) == action_result::changed);
  check (present (c.find (manual)).params == prior);
  c.original = photo;

  ops::colormapping_settings mapping{ .n = 1 };
  mapping.source.clusters.push_back ({ 8, -4, 1, 1, 1 });
  std::iota (mapping.source.cdf.begin (), mapping.source.cdf.end (), 0);
  const auto bytes = encode_settings ({ mapping, { "n", "source" } });
  g_autofree auto *encoded = g_base64_encode (bytes.data (), bytes.size ());
  prefs.set_text ("colormapping", "source", encoded);
  check (module_defaults (c, "colormapping") == mapping);
  const instance_id mapped{ 51 };
  check (actions.send (editor.id (),
                       add_default{ { mapped, defaults ("colormapping") } })
         == action_result::changed);
  check (module_defaults (c, "colormapping", mapped) == mapping);
  const instance_id denoise{ 52 };
  check (actions.send (editor.id (),
                       add_default{ { denoise, defaults ("denoiseprofile") } })
         == action_result::changed);
  auto fields = field_panel (c, denoise);
  const auto keep = gtk::hold (fields.widget);
  bauhaus::reset (field_control (fields, "radius"));
  check (c.find<ops::denoiseprofile_settings> (denoise)->radius == 8);
  fields.unbind ();
  _adaptation (c);
}
}

int
main ()
{
  cases::profile paths;
  gtk_init ();
  _availability ();
  _jpeg (paths);
  _source (paths);
}
