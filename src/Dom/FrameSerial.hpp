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

// What an element is called in the picture of a page that also shows the pages in its <iframe>s: the serial it has in its own document, and above that the number
// of the page it is in (its tag; 0: the page itself). A page numbers the pages in its frames, and those in theirs, for itself.
#pragma once
#include <stdint.h>

namespace dom {

constexpr uint32_t kSerialBits = 20;                                 // (Document::kMaxNodes is below this)
constexpr uint32_t kMaxFrameTag = (1u << (32 - kSerialBits)) - 1;    // the largest tag there can be

constexpr uint32_t frame_tag_of(uint32_t serial) { return serial >> kSerialBits; }
constexpr uint32_t serial_in_frame(uint32_t serial) { return serial & ((1u << kSerialBits) - 1); }
constexpr uint32_t framed_serial(uint32_t tag, uint32_t serial) { return tag << kSerialBits | serial_in_frame(serial); }

}  // namespace dom
