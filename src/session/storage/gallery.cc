/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "session/storage/share.hpp"

#include <glib/gi18n.h>

namespace dt::share::detail
{
static std::string
_html (const std::string &text)
{
  g_autofree auto *escaped
      = g_markup_escape_text (text.c_str (), text.size ());
  return escaped;
}

static std::string
_url (const std::filesystem::path &file)
{
  g_autofree auto *name
      = g_uri_escape_string (file.filename ().c_str (), nullptr, false);
  return "./" + std::string (name);
}

void
web (report &result, const photo_batch &batch, const gallery &settings,
     std::stop_token stop)
{
  auto thumbs = batch;
  thumbs.delivery = { .filters = batch.delivery.filters };
  thumbs.delivery.profile
      = bind_target ({ DT_COLORSPACE_SRGB, "", DT_INTENT_RELATIVE_COLORIMETRIC,
                       0, DT_HDR_REFERENCE_WHITE_NITS });
  thumbs.delivery.depth = precision::u8;
  thumbs.delivery.max_width = thumbs.delivery.max_height = 200;
  for (auto &photo : thumbs.items)
    {
      const auto &path = photo.output.path;
      photo.output
          = { path.parent_path () / (path.stem ().string () + "-thumb.png"),
              export_format::png };
    }
  auto previews = run_batch (thumbs, stop);
  bool complete = true;
  for (const auto &p : previews)
    {
      if (p.file)
        result.companions.push_back ({ p.path, *p.file });
      complete &= p.file && p.file->status == file_status::delivered;
    }
  check_canceled (stop);
  if (!complete)
    throw std::runtime_error (
        _ ("a thumbnail failed - no gallery index was published"));

  const auto title = _html (settings.title);
  std::string page = R"html(<!doctype html>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>)html" + title + R"html(</title>
<style>
:root{color-scheme:dark;font:16px/1.4 system-ui;background:#151515;color:#eee}
body{max-width:80rem;margin:3rem auto;padding:0 4vw}h1{font-weight:450}
main{display:grid;grid-template-columns:repeat(auto-fit,minmax(min(13rem,100%),1fr));gap:1.5rem}
figure{margin:0}main img{object-fit:contain;background:#202020;width:100%;height:13rem}
figcaption{overflow-wrap:anywhere}small{display:block;color:#bbb;white-space:pre-wrap}
dialog{max-width:100vw;width:100vw;max-height:100vh;height:100vh;padding:0;border:none;background:#111}
dialog[open]{display:flex;flex-direction:column}nav{display:flex;align-items:center;gap:.6rem;padding:.6rem}
nav span{margin-right:auto}button,nav a{padding:.5rem;color:inherit;background:#333;border:0;cursor:pointer}
section{flex:1;overflow:auto;text-align:center}section img{max-height:100%;max-width:100%;cursor:zoom-in}
section img.zoom{max-height:none;max-width:none;cursor:zoom-out}
</style>
<h1>)html" + title + "</h1>\n<main>\n";
  for (std::size_t i = 0; i < batch.items.size (); ++i)
    {
      check_canceled (stop);
      const auto &full = result.photos[i], &thumb = previews[i];
      verified (full);
      verified (thumb);
      const auto &photo = batch.items[i].output;
      const auto name = text (photo, "title");
      const auto caption
          = _html (name.empty () ? full.path.filename ().string () : name);
      page += "<figure><a href=\"" + _url (full.path)
              + "\"><img loading=\"lazy\" alt=\"" + caption + "\" src=\""
              + _url (thumb.path) + "\"></a><figcaption>" + caption + "<small>"
              + _html (text (photo, "description"))
              + "</small></figcaption></figure>\n";
    }
  const auto button = [&] (const char *key, const char *label)
    {
      page += "<button id=\"" + std::string (key) + "\">" + _html (label)
              + "</button>";
    };
  page += "</main>\n<dialog><nav><span aria-live=\"polite\"></span>";
  button ("previous", _ ("previous"));
  button ("next", _ ("next"));
  button ("full", _ ("full screen"));
  button ("share", _ ("share"));
  page += "<a download>" + _html (_ ("download")) + "</a>";
  button ("close", _ ("close"));
  // all user strings stay in text and URL contexts above
  page += R"html(</nav><section><img alt=""></section></dialog>
<script>
const find = selector => document.querySelector(selector);
const links = [...document.querySelectorAll('main a')], viewer = find('dialog'), photo = find('section img');
let index = 0;
function show(i) {
  index = (i + links.length) % links.length;
  const link = links[index];
  photo.classList.remove('zoom');
  photo.src = find('nav a').href = link.href;
  photo.alt = link.firstChild.alt;
  find('nav span').textContent = (index + 1) + ' / ' + links.length + '   ' + photo.alt;
  if (!viewer.open) viewer.showModal();
}
links.forEach((link,i) => link.onclick = event => {
  if (event.ctrlKey || event.metaKey || event.shiftKey) return;
  event.preventDefault();
  show(i);
});
photo.onclick = () => photo.classList.toggle('zoom');
photo.onerror = () => { if (photo.src !== links[index].firstChild.src) photo.src = links[index].firstChild.src; };
find('#previous').onclick = () => show(index-1);
find('#next').onclick = () => show(index+1);
find('#close').onclick = () => viewer.close();
find('#full').hidden = !document.fullscreenEnabled;
find('#full').onclick = () => document.fullscreenElement ? document.exitFullscreen() : document.documentElement.requestFullscreen();
find('#share').hidden = !navigator.share || location.protocol === 'file:';
find('#share').onclick = () => navigator.share({title:photo.alt,url:links[index].href});
let start = null;
viewer.ontouchstart = event => { start = event.touches.length === 1 && !photo.classList.contains('zoom') ? event.touches[0].clientX : null; };
viewer.ontouchend = event => {
  const distance = start === null ? 0 : event.changedTouches[0].clientX - start;
  if (Math.abs(distance) > 50) show(index - Math.sign(distance));
};
viewer.onkeydown = event => {
  if (event.key === 'ArrowLeft') show(index-1);
  if (event.key === 'ArrowRight') show(index+1);
};
</script>
)html";
  document (result, result.photos.front ().path.parent_path () / "index.html",
            page, stop);
}
}
