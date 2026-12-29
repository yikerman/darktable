/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/rawdenoise/panel.hpp"
#include "ops/rawdenoise/settings.h"
#include "ui/gui/actions.hpp"
#include "ui/panels/denoise_graph.hpp"
#include "ui/panels/tabs.hpp"

namespace dt::ops
{
namespace
{
constexpr std::array elements{ tab_element ("channel/all", N_ ("all")),
                               tab_element ("channel/red", N_ ("red")),
                               tab_element ("channel/green", N_ ("green")),
                               tab_element ("channel/blue", N_ ("blue")),
                               panel_element{ "graph", N_ ("graph"),
                                              panel_element::kind::passive } };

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
  bind_tabs (
      fields, context, id, graph->rgb,
      { .elements = std::span (elements).first<4> (), .focusable = true });
  return fields;
}
}
