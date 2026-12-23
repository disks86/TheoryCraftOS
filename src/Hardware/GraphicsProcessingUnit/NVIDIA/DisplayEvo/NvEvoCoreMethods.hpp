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

// Core channel methods of the display (docs/Hardware/Nvidia/DisplayEvo.md 12.4.1, 12.14.3): a batch of (method, data) pairs that the
// encoders fill and submit() sends through a channel's push buffer, merging consecutive methods into one METHOD command (10.1); and the
// OR SET_CONTROL encoder for DACs, SORs and PIORs of every core class family (507d to 887d, 907d to 987d, c37d and later), built from the
// generated method tables.
//
// Locking: a list is a plain value owned by its builder; submit() writes the push buffer, which its channel's owner serializes.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoPush.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoStatus.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::nv_evo {

// A batch of methods for one channel, in the order they are to be sent. Offsets and data are kept in two arrays so that a run of
// consecutive methods is sent as one view of the data array.
class NvEvoMethodList {
 public:
  static constexpr uint32_t kCapacity = 256;

  // NoSpace when the list is full; BadArgument for an offset that is not word aligned or above the widest header field (0xfffc).
  [[nodiscard]] NvEvoStatus add(uint32_t offset, uint32_t data);
  void clear() { count_ = 0; }
  uint32_t size() const { return count_; }
  ArrayView<const uint32_t> offsets() const { return ArrayView<const uint32_t>(offsets_, count_); }
  ArrayView<const uint32_t> data() const { return ArrayView<const uint32_t>(data_, count_); }
  // The data of the last method written to `offset` (true), or false when the list has none.
  [[nodiscard]] bool find(uint32_t offset, uint32_t& data) const;

  // Sends the list: each run of methods at consecutive offsets (at most kNvEvoMaxCount long) becomes one METHOD command. The list is
  // kept, so the caller can kick() or send it again. A failure from the push buffer is passed up; the methods before it are written.
  [[nodiscard]] NvEvoStatus submit(NvEvoPushBuffer& push) const;

 private:
  uint32_t offsets_[kCapacity] = {};
  uint32_t data_[kCapacity] = {};
  uint32_t count_ = 0;
};

// Output resources of 12.4.1.
enum class NvEvoOrType : uint8_t { Dac, Sor, Pior };

// One OR SET_CONTROL. `head_mask` 0 detaches the OR (owner none). Polarities and depth exist in the method only on 507d to 887d (on
// 837d and later EVO1 classes for the depth); from 907d they are the head's (HEAD_SET_CONTROL_OUTPUT_RESOURCE) and are not encoded here.
struct NvEvoOrControl {
  NvEvoOrType type = NvEvoOrType::Sor;
  uint32_t index = 0;
  uint32_t head_mask = 0;
  uint8_t protocol = 0;           // dac_protocol / sor_protocol / pior_protocol codes of the class
  bool hsync_negative = false;    // 507d to 887d SOR and PIOR
  bool vsync_negative = false;
  bool de_sync_negative = false;  // SOR and PIOR of every class
  uint8_t pixel_depth = 0;        // 837d, 857d, 887d SOR and PIOR (12.14.3 codes: 2 18 bpp, 5 24 bpp, 6 30 bpp, 0 default)
};

namespace pior_protocol {
inline constexpr uint8_t kExtTmdsEnc = 0, kExtTvEnc = 1;
}
namespace dac_protocol {
inline constexpr uint8_t kRgbCrt = 0;
}

// Appends the SET_CONTROL method of `control` for the chip's core class. BadArgument for an OR index the class has no method for, a
// head mask with heads the family does not have, more than one head on 507d to 887d (OWNER names one head), a PIOR owned by a head
// other than 0 or 1, a protocol or depth wider than its field; Unsupported for an OR type the class has no method for (DACs on
// NVDisplay, PIORs from c57d, PIORs of 907d to 987d on chips without them, every OR on NV04). NoSpace when the list is full.
[[nodiscard]] NvEvoStatus nv_evo_or_control(const NvEvoChip& chip, const NvEvoOrControl& control, NvEvoMethodList& out);

// The method offset of an OR's SET_CONTROL for the chip's core class (0 when there is none): for tests and the decoder of a submitted
// batch.
uint32_t nv_evo_or_control_offset(const NvEvoChip& chip, NvEvoOrType type, uint32_t index);

}  // namespace hardware::nv_evo
