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

// The user-mode side of the kernel command streams (docs/Hardware/Imagination/PowerVrRogue.KernelStreams.md): the writer is the inverse of
// process_stream (PvrRogueStream.hpp). Values are set by their destination member (the offset of the member in the firmware structure, as
// PvrRogueFwif.hpp names it); write() lays them out as the kernel reads them:
//
//   u32 main_stream_len, u32 0; the main entries present on this core in table order, each at its natural alignment (4 for u32, 8 for u64 and
//   arrays) with zero padding before it, an entry set to nothing written as 0; main_stream_len = the end of the last main entry. Then, when the
//   core has a uAPI quirk with an extension bit (BRN49927: GEOM, FRAG and COMPUTE header 0), one header per header type that has a bit to send
//   (type in bits 31:29, bit 28 when another header follows, the data bits), each followed by the entries of its bits.
//
// A core whose must-have bit is outside its header's valid mask cannot submit that command (FRAG with BRN47217, KernelStreams "Must-have bits"):
// write() answers Invalid, as the kernel would. A quirk bit that is not a must-have and not in the valid mask is left out.
//
// Not thread-safe: one writer per command being built.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueStream.hpp"
#include "Utility/ByteBuffer.hpp"

namespace hardware::pvr_rogue {

inline constexpr uint32_t kStreamWriterMaxDest = 480;   // the largest destination (rogue_fwif_cmd_frag)

class PvrRogueStreamWriter {
 public:
  PvrRogueStreamWriter(streams::StreamKind kind, const PvrRogueDeviceInfo& info);

  // Whether a value set for this member reaches the firmware on this core: a main entry present on the core (a feature-conditional entry is
  // absent on cores without the feature), or an entry of an extension bit the core sends (BRN49927's tpu only on BRN49927 cores).
  bool present(uint32_t dest_offset) const;
  // Sets a u32 or u64 entry. False (nothing changed) when the member is not present (above), is an array, or a value for a u32 entry does not
  // fit 32 bits.
  [[nodiscard]] bool set(uint32_t dest_offset, uint64_t value);
  // Sets an array entry (the whole member, `bytes` exactly its size), or part of it from `byte_offset` within the member.
  [[nodiscard]] bool set_array(uint32_t dest_offset, ConstByteView bytes, uint32_t byte_offset = 0);
  // The value last set for an entry (0 when none was).
  uint64_t value(uint32_t dest_offset) const;

  // Appends the stream to `out` (cleared first). Invalid: this core cannot send this command (above); NoMemory; Ok.
  [[nodiscard]] GpuStatus write(ByteBuffer& out) const;

 private:
  const streams::Entry* find(uint32_t dest_offset) const;
  bool sends(const streams::HeaderType& header, const streams::HeaderBit& bit) const;
  [[nodiscard]] bool write_entries(ArrayView<const streams::Entry> list, ByteBuffer& out) const;

  streams::StreamKind kind_;
  const PvrRogueDeviceInfo& info_;
  uint32_t dest_bytes_ = 0;
  uint8_t dest_[kStreamWriterMaxDest] = {};   // the destination image the values are kept in (little-endian, as the firmware reads them)
};

}  // namespace hardware::pvr_rogue
