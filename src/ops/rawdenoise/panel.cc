/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/rawdenoise/panel.hpp"
#include "ops/rawdenoise/settings.h"
#include "ui/panels/denoise_graph.hpp"

namespace dt::ops
{
namespace
{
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
