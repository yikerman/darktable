/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ui/gui/preferences_ai.hpp"
#include "ui/gui/preferences_dialogs.hpp"
#include "ui/gui/view_router.hpp"

#include <format>
#include <sstream>

namespace dt::neural
{
namespace
{
const setting<bool> align{ "plugins/lighttable", "hdr_merge_auto_align",
                           N_ ("auto-align frames when merging HDR brackets"),
                           true };
const setting<bool> reference{
  "plugins/lighttable", "hdr_merge_auto_reference",
  N_ ("pick the HDR alignment reference automatically")
};
const setting<double> proxy{ "plugins/lighttable",
                             "hdr_merge_proxy_scale",
                             N_ ("alignment detail (proxy scale)"),
                             .625,
                             .25,
                             1 };
const setting<double> gamma{ "plugins/lighttable",
                             "hdr_merge_feature_gamma",
                             N_ ("shadow lift for feature detection (gamma)"),
                             2.2,
                             1,
                             6 };
const setting<double> clip{
  "plugins/lighttable",
  "hdr_merge_clahe_clip",
  N_ ("local contrast for feature detection (CLAHE clip)"),
  0,
  0,
  16
};
const setting<int> budget{ "plugins/lighttable",
                           "hdr_merge_sift_keypoints",
                           N_ ("feature budget per frame (keypoints)"),
                           5000,
                           500,
                           20000 };
const setting<bool> debug{ "plugins/lighttable", "hdr_merge_debug_images",
                           N_ ("save alignment debug images") };

const setting<std::string> repository{ "plugins/ai", "repository",
                                       N_ ("AI models GitHub repository"),
                                       "darktable-org/darktable-ai" };
const setting<std::string> others{ "plugins/ai", "third_party_repositories",
                                   N_ ("additional AI model repositories") };
const setting<bool> check{
  "plugins/ai", "auto_check_updates",
  N_ ("check for model updates when opening preferences")
};

struct inventory
{
  std::vector<ai::model> local;
  std::vector<ai::release> remote;
  std::string message;
};

struct manager
{
  desk &host;
  GtkBox *box;
  GtkLabel *status;
  GtkBox *rows;
  std::filesystem::path folder;
  std::optional<job<inventory>> pending;
  gtk::wakeup done{ [this] { finish (); } };
  gtk::connections actions, controls;
  explicit manager (desk &d, GtkBox *body)
      : host (d), box (body), folder (preferences (d.settings ()).folder)
  {
    auto *buttons = _bar (box);
    _button (
        buttons, _ ("install from file"),
        [this]
          {
            choose_files (
                GTK_WIDGET (box), file_choice::open,
                _ ("select a .dtmodel package or config.json"),
                [this] (file_reply reply)
                  {
                    if (!reply.error.empty ())
                      gtk_label_set_text (status, reply.error.c_str ());
                    if (!reply.paths.empty ())
                      run (
                          [file = reply.paths.front (), root = folder] (
                              inventory &next, std::stop_token stop)
                            {
                              auto installed = ai::install (root, file, stop);
                              next.message = std::string (_ ("installed"))
                                             + " " + installed.name;
                            });
                  });
          },
        controls);
    if (ai::archives_available ())
      _button (
          buttons, _ ("check for updates"), [this] { refresh (true); },
          controls);
    _button (
        buttons, _ ("cancel"),
        [this]
          {
            if (pending)
              pending->cancel ();
          },
        controls);
    status = _label (box, "");
    rows = GTK_BOX (gtk_box_new (GTK_ORIENTATION_VERTICAL, 6));
    gtk_box_append (box, GTK_WIDGET (rows));
    refresh (ai::archives_available () && host.settings ().get (check));
  }
  ~manager ()
  {
    if (pending)
      pending->cancel ();
  }
  static GtkBox *
  _bar (GtkBox *parent)
  {
    auto *row = GTK_BOX (gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 3));
    gtk_box_append (parent, GTK_WIDGET (row));
    return row;
  }
  static GtkLabel *
  _label (GtkBox *parent, const std::string &value)
  {
    auto *text = GTK_LABEL (gtk_label_new (value.c_str ()));
    gtk_label_set_wrap (text, true);
    gtk_label_set_wrap_mode (text, PANGO_WRAP_WORD_CHAR);
    gtk_label_set_xalign (text, 0);
    gtk_box_append (parent, GTK_WIDGET (text));
    return text;
  }
  static void
  _button (GtkBox *row, const char *text, std::function<void ()> run,
           gtk::connections &links)
  {
    auto *w = gtk_button_new_with_label (text);
    links.push_back (gtk::connect (w, "clicked", std::move (run)));
    gtk_box_append (row, w);
  }
  void
  run (std::function<void (inventory &, std::stop_token)> task)
  {
    if (pending)
      return;
    gtk_label_set_text (status, _ ("working..."));
    pending = host.workers ().submit (
        [root = folder, task = std::move (task)] (std::stop_token stop)
          {
            inventory next;
            task (next, stop);
            next.local = ai::installed (root);
            return next;
          },
        done.remote ());
  }
  void
  refresh (bool online)
  {
    run (
        [online, repos = host.settings ().get (repository) + ","
                         + host.settings ().get (others)] (
            inventory &next, std::stop_token stop)
          {
            if (!online)
              return;
            std::istringstream entries (repos);
            std::string name;
            while (std::getline (entries, name, ','))
              {
                if (name.empty ())
                  continue;
                next.remote.append_range (
                    ai::check_updates (name, ai::download, stop));
              }
            next.message = _ ("model update check complete");
          });
  }
  void
  finish ()
  {
    auto work = take_finished (pending);
    if (!work)
      return;
    try
      {
        auto current = work->get ();
        actions.clear ();
        while (auto *row = gtk_widget_get_first_child (GTK_WIDGET (rows)))
          gtk_box_remove (rows, row);
        if (current.message.empty () && current.local.empty ())
          current.message = _ ("no models installed");
        gtk_label_set_text (status, current.message.c_str ());
        for (auto &m : current.local)
          {
            _label (rows,
                    std::format ("{} {} - {}\n{}\n{} {}", m.name, m.version,
                                 m.task, m.license, m.origin, m.source));
            auto *buttons = _bar (rows);
            _button (
                buttons, _ ("use model"),
                [this, m]
                  {
                    host.change_settings (
                        [&] (settings_store &s)
                          { s.set_text ("plugins/ai/active", m.task, m.id); });
                    gtk_label_set_text (status, m.name.c_str ());
                  },
                actions);
            _button (
                buttons, _ ("verify"),
                [this, m]
                  {
                    run (
                        [m] (inventory &next, std::stop_token)
                          {
                            ai::verify (m);
                            next.message = _ ("model verified");
                          });
                  },
                actions);
            _button (
                buttons, _ ("remove"),
                [this, m]
                  {
                    confirm (
                        GTK_WIDGET (box), _ ("remove model"), m.name.c_str (),
                        [this, m]
                          {
                            run (
                                [m] (inventory &next, std::stop_token stop)
                                  {
                                    check_canceled (stop);
                                    ai::remove (m);
                                    next.message = _ ("model removed");
                                  });
                          });
                  },
                actions);
          }
        for (auto &item : current.remote)
          {
            _label (rows,
                    std::format ("{} {} - {}\n{}\n{}", item.name, item.version,
                                 item.task, item.license, item.repository));
            _button (
                _bar (rows), _ ("install or update"),
                [this, item]
                  {
                    confirm (GTK_WIDGET (box),
                             _ ("install or replace this model?"),
                             (item.name + " - " + item.repository).c_str (),
                             [this, item]
                               {
                                 run (
                                     [item, root = folder] (
                                         inventory &next, std::stop_token stop)
                                       {
                                         ai::install (root, item, ai::download,
                                                      stop);
                                         next.message = _ ("model installed");
                                       });
                               });
                  },
                actions);
          }
      }
    catch (const std::exception &error)
      {
        gtk_label_set_text (status, error.what ());
      }
  }
};

void
_models (desk &owner, GtkBox *body)
{
  if (!ai::inference_available ())
    manager::_label (body, _ ("ONNX Runtime support not built"));
  else if (!owner.settings ().get (enabled))
    manager::_label (body, _ ("apply settings to enable model management"));
  else
    gtk::attach<manager> (body, owner, body);
}

std::vector<settings_spec>
_sections ()
{
  std::vector<settings_spec> result;
  if (hdr_alignment_available ())
    result.push_back (
        { "hdr_alignment",
          N_ ("HDR alignment"),
          { &align, &reference, &proxy, &gamma, &clip, &budget, &debug } });
  settings_spec ai{ "ai", N_ ("AI"), {}, apply, _models };
  if (ai::inference_available ())
    {
      ai.values
          = { &enabled, &provider, &library, &models, &cuda, &migraphx, &dml };
      if (ai::archives_available ())
        ai.values.insert (ai.values.end (), { &repository, &others, &check });
    }
  result.push_back (std::move (ai));
  return result;
}
}

hdr_settings
alignment (const settings_store &s)
{
  return { s.get (align), s.get (reference), s.get (proxy), s.get (gamma),
           s.get (clip),  s.get (budget),    s.get (debug) };
}
}

namespace dt::parts
{
extern const part ai_preferences{ .settings = neural::_sections () };
}
