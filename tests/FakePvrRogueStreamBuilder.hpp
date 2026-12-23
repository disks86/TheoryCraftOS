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

// Host tests only: a PowerVR Rogue command stream (docs/Hardware/Imagination/PowerVrRogue.KernelStreams.md) as user space writes it, for a core
// without uAPI quirks: the main entries present on the core in table order, each at its natural alignment, no extension part. Every value is derived
// from its destination offset (value_at), so a test can check where the kernel put it.
#pragma once
#include <stdint.h>
#include <string.h>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueStream.hpp"

namespace pvrtest {

// The byte at destination offset `offset` of a stream built by build_stream (`seed` tells streams apart).
inline uint8_t stream_byte(uint32_t offset, uint8_t seed) { return static_cast<uint8_t>(offset * 7u + seed + 1u); }

inline std::vector<uint8_t> build_stream(hardware::pvr_rogue::streams::StreamKind kind, const hardware::pvr_rogue::PvrRogueDeviceInfo& info,
                                         uint8_t seed = 0) {
  namespace st = hardware::pvr_rogue::streams;
  std::vector<uint8_t> out(8, 0);
  const st::StreamDef& def = st::kStreams[static_cast<uint32_t>(kind)];
  for (uint32_t i = 0; i < def.main_count; ++i) {
    const st::Entry& entry = st::kEntries[def.main_first + i];
    if (!hardware::pvr_rogue::stream_entry_present(entry, info)) continue;
    const size_t align = entry.kind == st::EntryKind::U32 ? 4 : 8;
    while (out.size() % align) out.push_back(0);
    for (uint32_t b = 0; b < entry.bytes; ++b) out.push_back(stream_byte(entry.offset + b, seed));
  }
  const uint32_t length = static_cast<uint32_t>(out.size());
  memcpy(out.data(), &length, 4);
  return out;
}

}  // namespace pvrtest
