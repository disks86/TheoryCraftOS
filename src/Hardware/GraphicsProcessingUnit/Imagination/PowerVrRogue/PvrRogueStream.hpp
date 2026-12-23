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

// The kernel command and context-state streams of a PowerVR Rogue core (docs/Hardware/Imagination/PowerVrRogue.KernelStreams.md): user space describes
// a job command (GEOM, FRAG, COMPUTE, TRANSFER) or the static context-switch state of a render or compute context as a packed stream, and the kernel
// copies each value into its member of the firmware structure.
//
//   u32 main_stream_len (at least 8, at most the stream), u32 padding (0); the main entries in order, each at its natural alignment (4 for u32, 8 for
//   u64 and arrays), an entry whose condition is false for this core absent; then, if bytes remain after the last main entry, u32 extension headers
//   (bits 31:29 type, bit 28 another follows, 27:0 data bits, every set bit inside the type's valid mask and its uAPI quirk present on the core), each
//   followed by the entries of its set bits. A core with a must-have bit (BRN47217, BRN49927) must send it; with no extension part such a core is
//   refused. Bytes after the last header are ignored, as Linux does.
//
// The tables are generated (PvrRogueStreams.hpp, generate_streams.py). The stream is untrusted: every read is bounds-checked.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueStatus.hpp"
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueStreams.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::pvr_rogue {

inline constexpr uint32_t kStreamHeaderTypeShift = 29, kStreamHeaderContinuation = 1u << 28, kStreamHeaderDataMask = (1u << 28) - 1;

// The destination size of a stream kind (the size of its firmware structure).
uint32_t stream_dest_bytes(streams::StreamKind kind);
// Whether an entry is present on this core.
bool stream_entry_present(const streams::Entry& entry, const PvrRogueDeviceInfo& info);
// The device has a uAPI quirk (one of those reported to user space, section 17).
bool has_uapi_quirk(const PvrRogueDeviceInfo& info, uint32_t brn);
// The bits of extension header `type` this core must send (probe step 6 of the Linux driver: computed once per device).
uint32_t stream_musthave_mask(streams::StreamKind kind, uint32_t type, const PvrRogueDeviceInfo& info);

// Builds the firmware structure: `dest` (stream_dest_bytes(kind) bytes) is zeroed and filled from `stream`. Invalid for any rule broken; `dest` is
// then left zeroed.
[[nodiscard]] GpuStatus process_stream(streams::StreamKind kind, const PvrRogueDeviceInfo& info, ConstByteView stream, ByteView dest);

}  // namespace hardware::pvr_rogue
