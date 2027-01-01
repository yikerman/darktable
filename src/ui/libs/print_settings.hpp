/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "session/cups_print.hpp"
#include "ui/gtk_ffi.hpp"
#include "ui/gui/preferences_dialogs.hpp"

#include <filesystem>
#include <optional>

namespace dt::printing
{
enum class action
{
  preview,
  proof,
  grid,
  select,
  add,
  area,
  remove,
  clear,
  full,
  position,
  discover,
  print,
  cancel,
  apply,
  reset
};

class controls
{
public:
  controls (GtkBox *root, std::vector<std::string> styles,
            std::function<void (action)> respond,
            std::optional<std::filesystem::path> host_config = {});
  ~controls ();
  controls (const controls &) = delete;

  void destinations (std::vector<printer> found);
  std::function<layout ()> read_layout (const std::vector<box> &photos) const;
  page read_page () const;
  ticket destination (const sheet &images) const;
  void selection (const box *photo, const geometry &paper);
  void position (box &photo, const geometry &paper) const;
  double spacing (bool snap) const;
  bool
  remembers_printer () const
  {
    return !wanted.printer.empty ();
  }
  bool orient (bool landscape);

  void save ();
  std::string capture_preset (const std::vector<box> &areas);
  void apply_preset (const std::string &value, std::vector<box> &areas);
  std::map<std::string, std::string> legacy_presets () const;
  void reset ();
  void availability (bool ready, bool service, bool searching, bool active,
                     bool busy, bool proof_ready);

private:
  GtkWidget *discover, *submit, *proof, *cancel, *settings, *editing;
  GtkDropDown *queue, *paper, *medium, *orientation, *unit, *style, *align,
      *intent, *bits;
  GtkCheckButton *lock, *grid, *snap, *append, *fill, *bpc, *simulate, *force;
  GtkSpinButton *dpi, *pitch;
  std::array<GtkSpinButton *, 4> margin, bounds;
  GtkEntry *profile, *title;
  std::unique_ptr<files::profile_fields> output;
  bool updating = true;
  unsigned current_unit = 0;
  const std::filesystem::path settings_file;
  std::vector<std::string> styles;
  std::vector<printer> devices;
  std::function<void (action)> respond;
  gtk::connections links;
  struct
  {
    std::string printer, paper;
    std::optional<std::string> medium;
  } wanted;
  std::unique_ptr<GKeyFile, decltype (&g_key_file_unref)> file{
    g_key_file_new (), g_key_file_unref
  };

  void change (GtkWidget *field);
  void changed (GtkWidget *field, const char *signal);
  void sensitivity ();
  void choose_printer ();
  void remember_printer ();
  void select_printer ();
  enum class setting_io
  {
    read,
    save,
    capture
  };
  void exchange (GKeyFile *file, setting_io mode);
  void units (unsigned index);
};
}
