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

// Method streams to push-buffer words (docs/Hardware/Nvidia/NVC0Fermi.md 10.6): the NvFermiPushMethod lists of NvFermiScreen,
// NvFermiShaders and NvFermi3dState packed with the headers of 10.6, so that a channel's push buffer carries them.
//
//   - a run of methods on one subchannel at consecutive addresses (each 4 bytes after the one before) becomes one increasing header
//     followed by the values;
//   - a run of writes to one address (LOAD_CONSTANT_BUFFER words, for instance) becomes one non-increasing header;
//   - a run of one method whose value fits 13 bits becomes an immediate header with no data word;
//   - a run is cut at kNvfPushMaxCount values (Mesa's maximum, 10.6; the 13-bit field would allow 8191).
//
// nvf_push_unpack is the inverse for every header type of 10.6 (the increase-once form included), for the host tests and for reading
// a push buffer back.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiScreen.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiStatus.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::nv_fermi {

inline constexpr uint32_t kNvfPushMaxCount = 2047;
inline constexpr uint32_t kNvfPushMethodLimit = 0x4000;    // the header's method field is bits 11:0 of method >> 2
inline constexpr uint32_t kNvfPushImmediateLimit = 0x2000; // 13 bits of data in an immediate header
inline constexpr uint32_t kNvfPushSubchannels = 8;

// Packs `methods` into `words`. BadArgument for a method that is not 4-aligned or at or above kNvfPushMethodLimit, or a subchannel of
// 8 or more; NoSpace when `words` is shorter than nvf_push_pack_count(methods) (count unchanged).
[[nodiscard]] NvFermiStatus nvf_push_pack(ArrayView<const NvFermiPushMethod> methods, ArrayView<uint32_t> words, uint32_t* count);
// The number of words nvf_push_pack writes (0 when it would refuse the methods).
uint32_t nvf_push_pack_count(ArrayView<const NvFermiPushMethod> methods);

// Decodes push-buffer words back into methods. BadArgument for a header of an unknown type (bits 31:29 other than 1, 3, 4, 5) or of a
// count of 0, or data words missing at the end; NoSpace when `methods` is too short.
[[nodiscard]] NvFermiStatus nvf_push_unpack(ArrayView<const uint32_t> words, ArrayView<NvFermiPushMethod> methods, uint32_t* count);

}  // namespace hardware::nv_fermi
