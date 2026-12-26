/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "core/identity.h"

#include <filesystem>
#include <functional>
#include <gtk/gtk.h>
#include <optional>
#include <span>
#include <string_view>
#include <variant>
#include <vector>

namespace dt
{
struct version_transfer
{
  session_id session;
  std::vector<version_id> versions;
  std::vector<std::filesystem::path> files{};
  bool operator== (const version_transfer &) const = default;
};

struct mask_transfer
{
  session_id session;
  instance_id instance;
  mask_id mask;
  bool operator== (const mask_transfer &) const = default;
};

using local_files = std::vector<std::filesystem::path>;
using transfer_payload
    = std::variant<version_transfer, mask_transfer, local_files>;
struct drop_point
{
  double x, y;
};
using transfer_receiver
    = std::function<bool (transfer_payload, std::optional<drop_point>)>;
using drag_provider = std::function<std::optional<transfer_payload> ()>;

// capture the destination by value. rebinding or unmapping cancels pending
// reads. the receiver checks the source session before using any catalog-local
// IDs.
void bind_transfer (GtkWidget *widget, transfer_receiver receive,
                    drag_provider provide = {});
void cancel_transfer (GtkWidget *widget);
void unbind_transfer (GtkWidget *widget);
bool paste_transfer (GtkWidget *receiver);
bool copy_transfer (GtkWidget *source, const transfer_payload &payload);

// published files must outlive the clipboard. the optional encoded image is
// copied.
bool copy_export (GtkWidget *source, const local_files &files,
                  std::string_view mime = {},
                  std::span<const std::uint8_t> encoded = {});
}
