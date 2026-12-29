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
// The one place in the unit that reinterprets a GPU buffer's CPU bytes as dwords (CLAUDE.md: keep every reinterpret_cast in one small
// helper). The rings, write-back slots, IH ring and firmware buffers the unit fills are all reached through it.
#pragma once

#include <stdint.h>
#include "Utility/ArrayView.hpp"

namespace hardware::amd_navi1x {

// A GPU buffer's CPU view as dwords. Safe: the memory layer hands out page-aligned views (VRAM through BAR 0, GTT and DMA blocks from
// DMA pages), so the cast is 4-byte aligned; a misaligned view gives an empty result, which every caller refuses. The length is rounded
// down to whole words. The view does not own the memory: the buffer that owns it must outlive the view (every caller releases the
// buffer only after the engine using it has stopped).
[[nodiscard]] inline ArrayView<uint32_t> words_of(ByteView bytes) {
  if ((reinterpret_cast<uintptr_t>(bytes.data()) & 3) != 0) [[unlikely]] return ArrayView<uint32_t>();
  return ArrayView<uint32_t>(reinterpret_cast<uint32_t*>(bytes.data()), bytes.size() / 4);
}

}  // namespace hardware::amd_navi1x
