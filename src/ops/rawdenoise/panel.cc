/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/rawdenoise/panel.hpp"
#include "ops/rawdenoise/settings.h"
#include "ui/gui/actions.hpp"
#include "ui/panels/denoise_graph.hpp"

namespace dt::ops
{
namespace
{
constexpr panel_element
_channel (const char *key, const char *label)
{
  return { key, label, panel_element::kind::tab, {}, shortcut_effect::up };
}

constexpr std::array elements{
  _channel ("channel/all", N_ ("all")), _channel ("channel/red", N_ ("red")),
  _channel ("channel/green", N_ ("green")),
  _channel ("channel/blue", N_ ("blue")),
  panel_element{ "graph", N_ ("graph"), panel_element::kind::passive }
};

const setting<int> graph_height{ "plugins/darkroom/rawdenoise",
                                 "graphheight",
                                 N_ ("height of raw denoise wavelets"),
                                 200,
                                 100,
                                 300 };

const setting<int> tab{
  "plugins/darkroom/rawdenoise", "gui_channel", N_ ("channel"), 0, 0, 3
};

}

std::span<const panel_element>
rawdenoise_actions ()
{
  return elements;
}

GtkWidget *
rawdenoise_unavailable ()
{
  return gtk_label_new (_ ("raw denoising\nonly works for raw images."));
}

panel_content
rawdenoise_panel (const panel_context &context, instance_id id)
{
  if (context.editor.current ()->input.kind == input_kind::rgb)
    return { rawdenoise_unavailable () };
  auto fields = field_panel (context, id);
  auto graph = std::make_shared<denoise_graph<rawdenoise_settings>> (
      graph_height, &tab, context, id);
  graph->insert (GTK_BOX (fields.widget), nullptr, _ ("raw denoise graph"));
  gtk::attach<field_address> (graph->area, id, elements.back ().key);
  for (int i = 0; i < gtk_notebook_get_n_pages (graph->rgb); ++i)
    {
      auto *page = gtk_notebook_get_nth_page (graph->rgb, i);
      auto *label = gtk_notebook_get_tab_label (graph->rgb, page);
      auto *target = gtk_widget_get_parent (label);
      gtk::attach<field_address> (target, id, elements[i].key);
      gtk::attach<tab_address> (target, i);
    }
  fields.unbind = [graph, unbind = std::move (fields.unbind)]
    {
      graph->unbind ();
      unbind ();
    };
  fields.refresh
      = [graph, refresh = std::move (fields.refresh)] (const instance &item)
    {
      refresh (item);
      gtk_widget_queue_draw (graph->area);
    };
  return fields;
}
}
