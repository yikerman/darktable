/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ui/gui/settings.hpp"
#include "session/interpolation.hpp"

#include <algorithm>
#include <charconv>
#include <glib/gi18n.h>
#include <memory>

namespace dt
{
namespace
{
using key_file = std::unique_ptr<GKeyFile, decltype (&g_key_file_unref)>;

[[noreturn]] void
_throw (GError *error)
{
  std::runtime_error failure (error->message);
  g_error_free (error);
  throw failure;
}

key_file
_read (const std::filesystem::path &path)
{
  key_file file (g_key_file_new (), g_key_file_unref);
  GError *error = nullptr;
  if (!g_key_file_load_from_file (file.get (), path.c_str (),
                                  G_KEY_FILE_KEEP_COMMENTS, &error)
      && !g_error_matches (error, G_FILE_ERROR, G_FILE_ERROR_NOENT))
    _throw (error);
  g_clear_error (&error);
  return file;
}

template <typename T>
std::optional<T>
_parse (const std::string &text)
{
  if constexpr (std::is_same_v<T, std::string>)
    return text;
  else if constexpr (std::is_same_v<T, bool>)
    {
      if (text == "1" || text == "true")
        return true;
      if (text == "0" || text == "false")
        return false;
      return {};
    }
  else
    {
      T value;
      const auto [end, error]
          = std::from_chars (text.data (), text.data () + text.size (), value);
      if (error != std::errc{} || end != text.data () + text.size ())
        return {};
      return value;
    }
}

template <typename T>
std::string
_format (const T &value)
{
  if constexpr (std::is_same_v<T, std::string>)
    return value;
  else if constexpr (std::is_same_v<T, bool>)
    return value ? "1" : "0";
  else
    {
      char text[64];
      return { text, std::to_chars (text, text + sizeof text, value).ptr };
    }
}

template <typename T>
bool
_valid (const setting<T> &s, const T &value)
{
  if constexpr (std::is_same_v<T, int>)
    if (!s.choices.empty ())
      return std::ranges::find (s.choices, value, &setting_choice::value)
             != s.choices.end ();
  if constexpr (std::is_same_v<T, int> || std::is_same_v<T, double>)
    return value >= s.minimum && value <= s.maximum;
  return true;
}
}

static setting<int>
_filter (const filter_preference &pref, const char *label)
{
  setting<int> choice{ pref.group, pref.key, label, int (pref.initial) };
  for (const auto *name : pref.names)
    choice.choices.push_back ({ int (pref.read (name)), name, name });
  return choice;
}

const setting<int> warp_interpolator
    = _filter (warp_preference, N_ ("pixel interpolator (warp)"));
const setting<int> scaling_interpolator
    = _filter (scaling_preference, N_ ("pixel interpolator (scaling)"));

interpolation_filters
preferred_filters (const settings_store &s)
{
  return { pixel_filter (s.get (warp_interpolator)),
           pixel_filter (s.get (scaling_interpolator)) };
}

settings_store::settings_store (std::filesystem::path file)
    : path (std::move (file))
{
  try
    {
      const auto stored = _read (path);
      gsize groups;
      g_auto (GStrv) names = g_key_file_get_groups (stored.get (), &groups);
      for (gsize g = 0; g < groups; ++g)
        {
          gsize count = 0;
          g_auto (GStrv) keys
              = g_key_file_get_keys (stored.get (), names[g], &count, nullptr);
          for (gsize k = 0; k < count; ++k)
            if (g_autofree char *text = g_key_file_get_string (
                    stored.get (), names[g], keys[k], nullptr))
              values.emplace (name{ names[g], keys[k] }, text);
        }
    }
  catch (const std::exception &error)
    {
      failure = error.what ();
    }
}

settings_store::~settings_store () = default;

std::optional<std::string>
settings_store::raw (const char *group, const char *key) const
{
  for (const auto *source : { &overrides, &values })
    if (const auto it = source->find ({ group, key }); it != source->end ())
      return it->second;
  return {};
}

template <typename T>
T
settings_store::get (const setting<T> &s) const
{
  if (const auto text = raw (s.group, s.key))
    {
      if constexpr (std::is_same_v<T, int>)
        if (!s.choices.empty () && !s.choices.front ().key.empty ())
          {
            const auto i
                = std::ranges::find (s.choices, *text, &setting_choice::key);
            return i == s.choices.end () ? s.initial : i->value;
          }
      if (auto value = _parse<T> (*text); value && _valid (s, *value))
        return *value;
    }
  return s.initial;
}

template <typename T>
void
settings_store::set (const setting<T> &s, T value)
{
  if (!_valid (s, value))
    throw std::invalid_argument (std::string (_ ("invalid preference")) + " - "
                                 + _ (s.label));
  if (get (s) == value)
    return;
  if constexpr (std::is_same_v<T, int>)
    if (!s.choices.empty () && !s.choices.front ().key.empty ())
      {
        const auto i
            = std::ranges::find (s.choices, value, &setting_choice::value);
        return set_text (s.group, s.key, std::string (i->key));
      }
  set_text (s.group, s.key, _format (value));
}

template bool settings_store::get (const setting<bool> &) const;
template int settings_store::get (const setting<int> &) const;
template double settings_store::get (const setting<double> &) const;
template std::string settings_store::get (const setting<std::string> &) const;
template void settings_store::set (const setting<bool> &, bool);
template void settings_store::set (const setting<int> &, int);
template void settings_store::set (const setting<double> &, double);
template void settings_store::set (const setting<std::string> &, std::string);

std::string
settings_store::text (const std::string &group, const std::string &key,
                      const std::string &initial) const
{
  return raw (group.c_str (), key.c_str ()).value_or (initial);
}

std::map<std::string, std::string>
settings_store::entries (const std::string &group) const
{
  std::map<std::string, std::string> result;
  for (const auto *source : { &overrides, &values })
    for (auto it = source->lower_bound ({ group, {} });
         it != source->end () && it->first.first == group; ++it)
      result.try_emplace (it->first.second, it->second);
  return result;
}

void
settings_store::set_text (const std::string &group, const std::string &key,
                          const std::string &value)
{
  const name id{ group, key };
  if (!overrides.erase (id))
    if (const auto it = values.find (id);
        it != values.end () && it->second == value)
      return;
  values.insert_or_assign (id, value);
  changed.insert (id);
}

struct settings_store::snapshot
{
  std::map<name, std::string> values, overrides;
  std::set<name> changed;
};

std::shared_ptr<const settings_store::snapshot>
settings_store::capture () const
{
  return std::make_shared<const snapshot> (values, overrides, changed);
}

void
settings_store::restore (const snapshot &before)
{
  values = before.values;
  overrides = before.overrides;
  changed = before.changed;
}

void
settings_store::override (std::string_view assignment)
{
  const auto equals = assignment.find ('='),
             slash = assignment.substr (0, equals).rfind ('/');
  if (equals == assignment.npos || slash == assignment.npos || !slash
      || slash + 1 == equals)
    throw std::invalid_argument (std::string (_ ("expected GROUP/KEY=VALUE"))
                                 + " - " + std::string (assignment));
  overrides.insert_or_assign (
      { std::string (assignment.substr (0, slash)),
        std::string (assignment.substr (slash + 1, equals - slash - 1)) },
      std::string (assignment.substr (equals + 1)));
}

static void
_write (const std::filesystem::path &path, const auto &values,
        const auto &changed, bool unreadable)
{
  if (changed.empty ())
    return;
  // never overwrite a file that could not be understood
  if (unreadable)
    std::filesystem::rename (path, path.string () + ".unreadable");
  const auto file = _read (path);
  for (const auto &id : changed)
    g_key_file_set_string (file.get (), id.first.c_str (), id.second.c_str (),
                           values.at (id).c_str ());
  std::filesystem::create_directories (path.parent_path ());
  gsize length;
  g_autofree char *data = g_key_file_to_data (file.get (), &length, nullptr);
  const auto flags = GFileSetContentsFlags (G_FILE_SET_CONTENTS_CONSISTENT
                                            | G_FILE_SET_CONTENTS_DURABLE);
  GError *error = nullptr;
  if (!g_file_set_contents_full (path.c_str (), data, length, flags, 0600,
                                 &error))
    _throw (error);
}

void
settings_store::save ()
{
  if (changed.empty ())
    return;
  _write (path, values, changed, !failure.empty ());
  changed.clear ();
  failure.clear ();
}

std::function<void ()>
settings_store::final_save ()
{
  auto state = capture ();
  const bool unreadable = !failure.empty ();
  if (!changed.empty ())
    {
      changed.clear ();
      failure.clear ();
    }
  return [path = path, state, unreadable]
    { _write (path, state->values, state->changed, unreadable); };
}
}
