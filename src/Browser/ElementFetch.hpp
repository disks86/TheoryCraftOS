/*
 * TheoryCraftOS - a minimal UEFI x86_64 operating system.
 * Copyright (C) 2026 Christopher Schaefer
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU Affero General Public License as published
 * by the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU Affero General Public License for more details.
 *
 * You should have received a copy of the GNU Affero General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

// What an element (a picture, a video, a sound, a script, a style sheet) asks the browser for, and the CORS settings attribute that decides how
// (HTML, "CORS settings attributes"). Without `crossorigin` the request is the browser's own no-cors load: it reaches any server, and the answer is
// CORS-same-origin only if every address on the way, redirects included, was of the page's origin. With it the request is a CORS request; an answer from
// another origin is used only if that server allows the page (Access-Control-Allow-Origin, and -Credentials for "use-credentials"), and is then
// CORS-same-origin too. Only what is CORS-same-origin may be read back by the page: a canvas that draws anything else is tainted (see Canvas.hpp).
#pragma once
#include "Dom/Dom.hpp"
#include "Utility/StringView.hpp"

namespace browser {

enum class CorsSetting : uint8_t {
  None,            // no attribute: no-cors, credentials included
  Anonymous,       // "anonymous", "" and any value that is not the next: CORS, credentials only to the page's own origin
  UseCredentials,  // "use-credentials": CORS, credentials included (the server must say Access-Control-Allow-Credentials: true)
};

// The CORS setting the element's crossorigin attribute gives.
CorsSetting cors_setting_of(const dom::Node* element);

struct ElementFetch {
  StringView address;              // absolute (http or https; data: and blob: addresses are the page's own business)
  StringView page_address;         // the document that asks, whose origin decides what is same-origin (the page fills it in)
  CorsSetting cors = CorsSetting::None;
  StringView destination = "image";   // what a service worker is told the request is for: image, video, audio, script, style
  uint64_t limit = 0;              // the most bytes taken
};

}  // namespace browser
