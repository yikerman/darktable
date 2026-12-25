/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "session/cups_print.hpp"
#include "catalog/activity.h"

#include <algorithm>
#include <cmath>
#include <format>
#include <gio/gio.h>
#include <glib/gi18n.h>
#include <stdexcept>
#include <unistd.h>
#ifdef DT_USE_CUPS
#include <cups/cups.h>
#include <cups/ppd.h>
#endif

namespace dt::printing
{
namespace
{
[[noreturn]] void
_error (GError *error)
{
  std::runtime_error failure (error->message);
  g_error_free (error);
  throw failure;
}

// TurboPrint collects the driver options in its own dialog, then prints the
// document through the ordinary queue. nothing has been submitted at this
// point.
std::optional<ticket>
_turboprint (ticket settings, std::stop_token stop)
{
  GError *error = nullptr;
  g_autofree char *path = nullptr;
  const int fd = g_file_open_tmp ("dt-print-XXXXXX", &path, &error);
  if (fd < 0)
    _error (error);
  close (fd);
  const auto unlink = [] (char *name) { ::unlink (name); };
  const std::unique_ptr<char, decltype (unlink)> temporary (path, unlink);

  std::vector<std::string> words{ "turboprint", "--printer=" + settings.queue,
                                  "--options",
                                  std::string ("--output=") + path };
  for (const auto &[name, value] : settings.options)
    {
      words.push_back ("-o");
      words.push_back (name + "=" + value);
    }
  std::vector<const char *> arguments;
  for (const auto &word : words)
    arguments.push_back (word.c_str ());
  arguments.push_back (nullptr);
  const auto flags = GSubprocessFlags (G_SUBPROCESS_FLAGS_STDOUT_SILENCE
                                       | G_SUBPROCESS_FLAGS_STDERR_SILENCE);
  g_autoptr (GSubprocess) dialog
      = g_subprocess_newv (arguments.data (), flags, &error);
  if (!dialog)
    _error (error);
  {
    const std::stop_callback close (stop,
                                    [&] { g_subprocess_force_exit (dialog); });
    if (!g_subprocess_wait (dialog, nullptr, &error))
      _error (error);
  }
  check_canceled (stop);
  if (!g_subprocess_get_successful (dialog))
    return {};

  g_autofree char *text = nullptr;
  if (!g_file_get_contents (path, &text, nullptr, &error))
    _error (error);
  settings.options.clear ();
  int count = 0;
  g_auto (GStrv) options = nullptr;
  if (!g_shell_parse_argv (text, &count, &options, &error))
    _error (error);
  for (const std::string_view option : std::span (options, count))
    if (const auto split = option.find ('='); split != option.npos && split)
      settings.options.emplace (option.substr (0, split),
                                option.substr (split + 1));
  return settings;
}

#ifdef DT_USE_CUPS
struct destination
{
  static void
  release (cups_dest_t *d)
  {
    cupsFreeDests (1, d);
  }
  std::unique_ptr<cups_dest_t, decltype (&release)> name{ nullptr, release };
  std::unique_ptr<http_t, decltype (&httpClose)> server{ nullptr, httpClose };
  std::unique_ptr<cups_dinfo_t, decltype (&cupsFreeDestInfo)> info{
    nullptr, cupsFreeDestInfo
  };

  explicit destination (const std::string &queue)
      : name (cupsGetNamedDest (CUPS_HTTP_DEFAULT, queue.c_str (), nullptr),
              release)
  {
    if (!name)
      return;
    char path[1024];
    server.reset (cupsConnectDest (name.get (), CUPS_DEST_FLAGS_NONE, 3000,
                                   nullptr, path, sizeof (path), nullptr,
                                   nullptr));
    if (!server)
      return;
    httpSetTimeout (server.get (), 10., nullptr, nullptr);
    info.reset (cupsCopyDestInfo (server.get (), name.get ()));
  }

  printer
  describe () const
  {
    const auto h = server.get ();
    const auto dest = name.get ();
    const auto data = info.get ();
    printer result{ dest->name, {}, {} };
    const int n
        = cupsGetDestMediaCount (h, dest, data, CUPS_MEDIA_FLAGS_DEFAULT);
    for (int i = 0; i < n; ++i)
      {
        cups_size_t s;
        if (cupsGetDestMediaByIndex (h, dest, data, i,
                                     CUPS_MEDIA_FLAGS_DEFAULT, &s))
          {
            const auto *known = pwgMediaForPWG (s.media);
            stock paper{ s.media,
                         s.width / 100.,
                         s.length / 100.,
                         { s.top / 100., s.right / 100., s.bottom / 100.,
                           s.left / 100. },
                         known && known->ppd ? known->ppd : s.media };
            // the media database repeats a sheet for every tray and coating
            if (paper.width > 0 && paper.height > 0
                && std::ranges::find (result.papers, paper)
                       == result.papers.end ())
              result.papers.push_back (std::move (paper));
          }
      }
    std::ranges::stable_sort (
        result.papers, {},
        [] (const stock &s) { return std::pair (s.label.size (), s.label); });
    _driver (result);
    if (auto *media = cupsFindDestSupported (h, dest, data, "media-type");
        media && result.media.empty ())
      for (int i = 0; i < ippGetCount (media); ++i)
        if (const auto *type = ippGetString (media, i, nullptr))
          result.media.push_back ({ type });
    if (auto *res = cupsFindDestDefault (h, dest, data, "printer-resolution"))
      {
        ipp_res_t units;
        int y = 0;
        const int x = ippGetResolution (res, 0, &y, &units);
        int dpi
            = int (std::min (x, y) * (units == IPP_RES_PER_CM ? 2.54 : 1.));
        while (dpi > 360)
          dpi /= 2;
        if (dpi > 0)
          result.dpi = dpi;
      }
    result.cmyk
        = result.cmyk
          || cupsCheckDestSupported (h, dest, data, "pwg-raster-document-type",
                                     "cmyk_8")
          || cupsCheckDestSupported (h, dest, data, "pwg-raster-document-type",
                                     "cmyk_16")
          || cupsCheckDestSupported (h, dest, data, "ColorModel", "CMYK");
    return result;
  }

private:
// vendor drivers expose media names, CMYK input and TurboPrint only in their
// PPD. CUPS 2 deprecates this API without another way to read these options.
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wdeprecated-declarations"
  static void
  _driver (printer &result)
  {
    const char *path = cupsGetPPD (result.name.c_str ());
    if (!path)
      return;
    const std::unique_ptr<ppd_file_t, decltype (&ppdClose)> driver (
        ppdOpenFile (path), ppdClose);
    unlink (path);
    const auto ppd = driver.get ();
    if (!ppd)
      return;
    if (const auto *model = ppdFindAttr (ppd, "ModelName", nullptr);
        model && model->value)
      result.turboprint = std::string_view (model->value).find ("TurboPrint")
                          != std::string_view::npos;
    for (const char *name : { "MediaType", "CNIJMediaType" })
      if (const auto *option = ppdFindOption (ppd, name))
        {
          result.media_option = name;
          for (int i = 0; i < option->num_choices; ++i)
            result.media.push_back (
                { option->choices[i].choice, option->choices[i].text });
          break;
        }
    if (auto *model = ppdFindOption (ppd, "ColorModel"))
      result.cmyk = ppdFindChoice (model, "CMYK");
  }
#pragma GCC diagnostic pop
};

std::vector<printer>
_discover (std::stop_token stop)
{
  struct scan
  {
    std::stop_token stop;
    std::set<std::string> queues;
    std::exception_ptr error;
  } state{ stop, {}, {} };
  const auto collect
      = +[] (void *raw, unsigned flags, cups_dest_t *device) -> int
    {
      auto &s = *static_cast<scan *> (raw);
      if (s.stop.stop_requested ())
        return 0;
      try
        {
          if (flags & CUPS_DEST_FLAGS_REMOVED)
            s.queues.erase (device->name);
          else
            {
              const auto *status = cupsGetOption (
                  "printer-state", device->num_options, device->options);
              if (!device->instance && status
                  && std::atoi (status) < IPP_PSTATE_STOPPED)
                s.queues.emplace (device->name);
            }
          return 1;
        }
      catch (...)
        {
          s.error = std::current_exception ();
          return 0;
        }
    };
  check_canceled (stop);
  const auto ok = cupsEnumDests (CUPS_DEST_FLAGS_NONE, 1800, nullptr, 0, 0,
                                 collect, &state);
  check_canceled (stop);
  if (state.error)
    std::rethrow_exception (state.error);
  if (!ok)
    throw std::runtime_error (cupsLastErrorString ());
  std::vector<printer> devices;
  for (const auto &id : state.queues)
    {
      check_canceled (stop);
      const destination d (id);
      if (!d.info)
        continue;
      auto printer = d.describe ();
      if (!printer.papers.empty ())
        devices.push_back (std::move (printer));
    }
  return devices;
}

handoff_status
_submit (const ticket &request, const pinned_asset &pdf, std::stop_token stop)
{
  using enum handoff_status;
  const destination d (request.queue);
  if (!d.info)
    return undelivered;
  const auto h = d.server.get ();
  const auto dest = d.name.get ();
  const auto data = d.info.get ();
  cups_option_t *options = nullptr;
  int n = 0;
  // the user's queue defaults apply unless this print chose the same setting.
  // TurboPrint returns a complete set.
  if (!request.turboprint)
    for (const auto &[name, value] :
         std::span (dest->options, dest->num_options))
      {
        static const std::set<std::string_view> sheet{ "media", "media-col",
                                                       "PageSize",
                                                       "PageRegion" };
        static const std::set<std::string_view> coating{ "media-type",
                                                         "MediaType",
                                                         "CNIJMediaType" };
        const bool typed = std::ranges::any_of (
            coating, [&] (auto key)
              { return request.options.contains (std::string (key)); });
        if (!sheet.contains (name) && !(typed && coating.contains (name)))
          n = cupsAddOption (name, value, n, &options);
      }
  // a later option replaces an earlier one, ignoring case
  for (const auto &[key, value] : request.options)
    n = cupsAddOption (key.c_str (), value.c_str (), n, &options);
  const auto free = [n] (cups_option_t *p) { cupsFreeOptions (n, p); };
  std::unique_ptr<cups_option_t, decltype (free)> owned (options, free);
  if (stop.stop_requested ())
    return undelivered;

  // do not poll for cancellation once a device can have accepted the job.
  // finish this exact submission and preserve its receipt on close.
  int id = 0;
  const auto status = cupsCreateDestJob (h, dest, data, &id,
                                         request.title.c_str (), n, options);
  if (status < IPP_STATUS_OK || status > IPP_STATUS_OK_EVENTS_COMPLETE
      || id <= 0)
    {
      // a reply in this range is a refusal by the server. CUPS also reports
      // its own timeouts there.
      const bool refused = status >= IPP_STATUS_ERROR_BAD_REQUEST
                           && status < IPP_STATUS_ERROR_INTERNAL
                           && status != IPP_STATUS_ERROR_TIMEOUT;
      return refused ? undelivered : unknown;
    }
  // a job waits for its last document. canceling it earlier proves that
  // nothing prints.
  const auto abandon = [&]
    {
      return cupsCancelDestJob (h, dest, id) == IPP_STATUS_OK ? undelivered
                                                              : unknown;
    };
  if (cupsStartDestDocument (h, dest, data, id, request.title.c_str (),
                             CUPS_FORMAT_PDF, 0, nullptr, 1)
      != HTTP_STATUS_CONTINUE)
    return abandon ();
  auto bytes = pdf.bytes ();
  while (!bytes.empty ())
    {
      const auto count = std::min<std::size_t> (bytes.size (), 1 << 20);
      if (cupsWriteRequestData (
              h, reinterpret_cast<const char *> (bytes.data ()), count)
          != HTTP_STATUS_CONTINUE)
        return abandon ();
      bytes = bytes.subspan (count);
    }
  const auto receipt = cupsFinishDestDocument (h, dest, data);
  return receipt >= IPP_STATUS_OK && receipt <= IPP_STATUS_OK_EVENTS_COMPLETE
             ? delivered
             : unknown;
}
#endif

handoff_request
_request (const std::string &key, const ticket &settings,
          const pinned_asset &pdf)
{
  // keep only the content identity in the durable receipt. no queue can
  // print from a stale temporary filename after the application restarts
  const auto id = pdf.id ();
  handoff_request result{ key,
                          "cups:" + settings.queue,
                          { id.bytes.begin (), id.bytes.end () } };
  const auto append = [&] (const std::string &value)
    {
      if (value.find ('\0') != std::string::npos)
        throw std::invalid_argument (_ ("invalid print option"));
      result.item.insert (result.item.end (), value.begin (), value.end ());
      result.item.push_back (0);
    };
  append (settings.title);
  for (const auto &[name, value] : settings.options)
    {
      append (name);
      append (value);
    }
  return result;
}
}

service
cups_service ()
{
#ifdef DT_USE_CUPS
  return { _discover, _submit };
#else
  return {};
#endif
}

ticket
make_ticket (const printer &device, const layout &plan,
             const job_settings &settings)
{
  const auto &paper = plan.setup.paper;
  const auto &coating = settings.medium;
  measure (plan.setup);
  if (device.name.empty ()
      || std::ranges::find (device.papers, paper) == device.papers.end ())
    throw std::invalid_argument (_ ("paper is unavailable on this printer"));
  if (!coating.empty ()
      && std::ranges::find (device.media, coating, &medium::name)
             == device.media.end ())
    throw std::invalid_argument (
        _ ("media type is unavailable on this printer"));
  const auto &profile = plan.color.printer;
  const bool cmyk = profile && profile->model == color_model::cmyk;
  if (cmyk && !device.cmyk)
    throw std::invalid_argument (_ ("printer does not advertise CMYK input"));

  ticket result{ device.name, settings.title, {}, device.turboprint };
  auto &options = result.options;
  if (!coating.empty ())
    options[device.media_option] = coating;
  if (device.turboprint)
    {
      constexpr const char *intents[]{ "perception_0",
                                       "colorimetric-relative_1",
                                       "saturation_1",
                                       "colorimetric-absolute_1" };
      options.insert (
          { { "copies", "1" },
            { "PageSize", paper.label.empty () ? paper.name : paper.label },
            { "InputSlot", "AutoSelect" },
            { "zedoIntent", intents[settings.intent] } });
      return result;
    }
  options.insert ({ { "sides", "one-sided" },
                    { "number-up", "1" },
                    { "print-scaling", "none" },
                    { "cm-calibration", profile ? "true" : "false" } });
  const auto &m = paper.hardware;
  // one paper name can cover sheets with and without borders
  if (std::ranges::count (device.papers, paper.name, &stock::name) > 1)
    {
      const auto unit = [] (double mm) { return std::lround (mm * 100); };
      options["media-col"] = std::format (
          "{{media-size={{x-dimension={} y-dimension={}}} media-top-margin={} "
          "media-right-margin={} media-bottom-margin={} "
          "media-left-margin={}{}}}",
          unit (paper.width), unit (paper.height), unit (m.top),
          unit (m.right), unit (m.bottom), unit (m.left),
          !coating.empty () && device.media_option == "media-type"
              ? " media-type=" + coating
              : "");
    }
  else
    options["media"] = paper.name;
  if (cmyk)
    options["ColorModel"] = "CMYK";
  if (!m.top || !m.right || !m.bottom || !m.left)
    for (const char *name : { "Borderless", "StpFullBleed", "STP_FullBleed" })
      options[name] = "true";
  if (settings.force_orientation)
    options["landscape"] = plan.setup.landscape ? "true" : "false";
  return result;
}

receipt
submit (catalog_store &store, const service &device, const std::string &key,
        ticket settings, const sheet &photos, render_dispatch &engine,
        std::stop_token stop)
{
  if (!device.submit)
    throw std::invalid_argument (_ ("print service unavailable"));
  check_canceled (stop);
  if (settings.turboprint)
    {
      auto chosen = _turboprint (std::move (settings), stop);
      if (!chosen)
        return { handoff_status::undelivered };
      settings = std::move (*chosen);
    }
  const auto pdf = document (photos, engine, stop);
  const auto request = _request (key, settings, pdf);
  bool sent = false;
  handoff_destination destination{ request.destination, false,
                                   [&] (const auto &, std::stop_token token)
                                     {
                                       sent = true;
                                       return device.submit (settings, pdf,
                                                             token);
                                     } };
  receipt result{ deliver_handoff (store, request, destination, stop) };
  if (sent && result.status == handoff_status::delivered)
    {
      // recording the print is a separate catalog action. a failure here
      // cannot turn a confirmed handoff into a failed print
      try
        {
          std::vector<version_id> ids;
          for (const auto &[id, photo] : photos.photos)
            ids.push_back (id);
          edit_events local;
          record_delivery (store, local, ids, delivery::printed);
          result.recorded = std::move (ids);
        }
      catch (const std::exception &)
        {
        }
    }
  return result;
}
}
