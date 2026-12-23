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

// CRC capture of the display (docs/Hardware/Nvidia/DisplayEvo.md 12.15): the capture points and HEAD_SET_CRC_CONTROL of every class
// family that has them (907d to 987d, c37d, c57d to c87d, c97d/ca7d), the notifier pointer (a ctxdma before c97d, an address on GB202),
// start and stop as core method batches (the caller appends UPDATE), the notifier layouts and their parser, and Linux's continuous
// capture over two notifiers per head (12.15.4). CRC_MODE (which part of the raster is summed) is HEAD_SET_CONTROL_OUTPUT_RESOURCE's,
// written by nv_evo_head_output_resource (NvEvoHeadMethods.hpp).
//
// Locking: the method builders are pure; an NvEvoCrcCapture belongs to the owner of its head's CRC and is used by one thread at a time.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoCoreMethods.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoCursorLut.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoInstance.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoStatus.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::nv_evo {

// Capture points of 12.15.1. `index` is the DAC, SOR or PIOR, or the head for RG and SF (on NVDisplay SF has no index: the head's own).
enum class NvEvoCrcSource : uint8_t { None, Dac, Rg, Sor, Sf, Pior };
struct NvEvoCrcPoint {
  NvEvoCrcSource source = NvEvoCrcSource::None;
  uint32_t index = 0;
};
// The capture point's code in HEAD_SET_CRC_CONTROL for the chip's core class. Unsupported for a class without CRC (EVO1, NV04) or a
// source it has no code for (RG and DAC on NVDisplay, PIOR from c57d, PIOR on a chip without PIORs); BadArgument for an index past its
// table.
[[nodiscard]] NvEvoStatus nv_evo_crc_point_code(const NvEvoChip& chip, const NvEvoCrcPoint& point, uint32_t& code);
// The capture point for an output (12.15.3 step 3): the PIOR of an external output, the SF of the head for DP, the DAC for analog, the
// SOR otherwise.
NvEvoCrcPoint nv_evo_crc_output_point(bool external, bool dp, bool analog, uint32_t or_index, uint32_t head);

// The controlling channel Linux uses (12.15.1): CORE on 907d to 987d and c57d on, window head * 4 on c37d.
uint32_t nv_evo_crc_default_channel(const NvEvoChip& chip, uint32_t head);
inline constexpr uint32_t kNvEvoCrcDefaultChannel = 0xffffffffu;

struct NvEvoCrcStart {
  uint32_t head = 0;
  NvEvoCrcPoint primary;
  NvEvoCrcPoint secondary;                           // None: off
  uint32_t channel = kNvEvoCrcDefaultChannel;        // 907d: 0 core, 1 base, 2 overlay; c37d: window 0 to 31; c57d+: 0 to 31 or 0x20 core
  NvEvoSurfaceRef notifier;                          // the ctxdma handle (before c97d) or the 4 KiB aligned address and target (GB202)
  bool wide_pipe = true;                             // 907d to 987d WIDE_PIPE_CRC (Linux sets it)
};
// Appends HEAD_SET_CONTEXT_DMA_CRC (or SURFACE_ADDRESS_HI/LO_CRC with ENABLE) and HEAD_SET_CRC_CONTROL (12.15.3 steps 2 and 3).
// BadArgument for a head past the class, a channel out of range, a primary of None, a zero handle, an unaligned GB202 address or bad
// target; the errors of nv_evo_crc_point_code; NoSpace when the list is full.
[[nodiscard]] NvEvoStatus nv_evo_crc_start(const NvEvoChip& chip, const NvEvoCrcStart& start, NvEvoMethodList& out);
// Appends the stop of 12.15.3 step 7 in Linux's order: HEAD_SET_CRC_CONTROL with no capture point (907d: PRIMARY and SECONDARY NONE;
// c37d on: 0), then the notifier pointer off (handle 0; GB202: LO_CRC with ENABLE 0).
[[nodiscard]] NvEvoStatus nv_evo_crc_stop(const NvEvoChip& chip, uint32_t head, NvEvoMethodList& out);
// The notifier pointer alone (12.15.4 flips): a handle, or 0 to detach (GB202: the address with ENABLE, or ENABLE 0 for a zero ref).
[[nodiscard]] NvEvoStatus nv_evo_crc_notifier(const NvEvoChip& chip, uint32_t head, const NvEvoSurfaceRef& notifier, bool attach,
                                              NvEvoMethodList& out);

// ---- Notifier (12.15.2) ----
struct NvEvoCrcLayout {
  uint32_t header_words = 0;     // 2 (907d) or 8 (c37d on)
  uint32_t entry_words = 0;      // 4 or 8
  uint32_t entries = 0;          // 255 or 2047
  uint32_t words = 0;            // header + entries * entry words
  uint32_t bytes = 0;            // rounded up to 4 KiB (4 KiB or 64 KiB)
  uint32_t flip_threshold = 0;   // 245 or 2017 (12.15.4)
  uint32_t overflow_mask = 0;    // 0x3e or 0x7e
};
// Unsupported for a chip without CRC.
[[nodiscard]] NvEvoStatus nv_evo_crc_layout(const NvEvoChip& chip, NvEvoCrcLayout& out);
// The ctxdma of a notifier at VRAM offset `start` (12.15.3 step 1): video memory, read-write, limit = start + bytes - 1.
NvEvoCtxDma nv_evo_crc_ctxdma(const NvEvoCrcLayout& layout, uint64_t start);

struct NvEvoCrcStatus {
  bool done = false;
  bool overrun = false;
  bool lost = false;      // any overflow bit (CRCs were dropped)
  uint32_t count = 0;     // entries written
  uint32_t raw = 0;
};
struct NvEvoCrcEntry {
  uint32_t tag = 0;
  bool present_interval_met = false;
  uint32_t timestamp = 0;   // 907d: AUDIT_TIMESTAMP; 0 on c37d on
  uint32_t status1 = 0;     // c37d on: interlace and dither state; 0 on 907d
  uint32_t compositor = 0, rg = 0, primary = 0, secondary = 0;
};
// BadArgument when `notifier` is smaller than the layout's words.
[[nodiscard]] NvEvoStatus nv_evo_crc_read_status(const NvEvoCrcLayout& layout, ArrayView<const uint32_t> notifier, NvEvoCrcStatus& out);
// Entry `index`; `written` is false while its primary CRC word is still 0 (12.15.3 step 6). BadArgument past the layout.
[[nodiscard]] NvEvoStatus nv_evo_crc_read_entry(const NvEvoCrcLayout& layout, ArrayView<const uint32_t> notifier, uint32_t index,
                                                NvEvoCrcEntry& out, bool& written);
// Zero-fills a notifier (12.15.3 step 1, 12.15.4 reset). BadArgument when it is smaller than the layout.
[[nodiscard]] NvEvoStatus nv_evo_crc_reset(const NvEvoCrcLayout& layout, ArrayView<uint32_t> notifier);
// Polls for DONE after the stop's UPDATE (Linux: up to 50 ms).
inline constexpr uint64_t kNvEvoCrcDoneTimeoutUs = 50'000;
[[nodiscard]] NvEvoStatus nv_evo_crc_wait_done(const NvEvoCrcLayout& layout, ArrayView<const uint32_t> notifier, driver::ITimeSource& time);

// ---- Continuous capture over two notifiers (12.15.4) ----
class NvEvoCrcCapture {
 public:
  // `notifiers[i]` is the memory of notifier i, `refs[i]` how the head names it (handle, or GB202 address). init() checks and zeroes them.
  NvEvoCrcCapture(const NvEvoChip& chip, uint32_t head) : chip_(chip), head_(head) {}

  // BadArgument for a notifier smaller than the layout or a head past the class; Unsupported without CRC.
  [[nodiscard]] NvEvoStatus init(ArrayView<uint32_t> notifier0, const NvEvoSurfaceRef& ref0, ArrayView<uint32_t> notifier1,
                                 const NvEvoSurfaceRef& ref1);
  // The start batch on notifier 0 (the caller appends UPDATE and commits).
  [[nodiscard]] NvEvoStatus start(const NvEvoCrcPoint& primary, const NvEvoCrcPoint& secondary, uint32_t channel, NvEvoMethodList& out);
  // Copies the entries written since the last call into `out` (in order, at most out.size()); `got` is how many. `lost` is set when the
  // notifier reports an overflow.
  [[nodiscard]] NvEvoStatus read(ArrayView<NvEvoCrcEntry> out, uint32_t& got, bool& lost);
  // True when the active notifier has reached the flip threshold.
  [[nodiscard]] bool flip_due();
  // The flip of 12.15.4: `detach` (pointer 0) and `attach` (the other notifier) are two batches, each to be followed by UPDATE in the
  // same vblank. After both are committed, call flipped(): the other notifier becomes the active one and the old one is read to its
  // end and zeroed.
  [[nodiscard]] NvEvoStatus flip(NvEvoMethodList& detach, NvEvoMethodList& attach);
  // NoSpace (nothing switched) when `out` is too small for the entries left in the old notifier: read them and call again.
  [[nodiscard]] NvEvoStatus flipped(ArrayView<NvEvoCrcEntry> out, uint32_t& got, bool& lost);
  // The stop batch (the caller appends UPDATE, commits, then reads the rest after nv_evo_crc_wait_done on active()).
  [[nodiscard]] NvEvoStatus stop(NvEvoMethodList& out);

  uint32_t active_index() const { return active_; }
  ArrayView<const uint32_t> active() const { return ArrayView<const uint32_t>(notifiers_[active_].data(), notifiers_[active_].size()); }
  const NvEvoCrcLayout& layout() const { return layout_; }

 private:
  [[nodiscard]] NvEvoStatus drain(uint32_t which, ArrayView<NvEvoCrcEntry> out, uint32_t& got, bool& lost);

  NvEvoChip chip_;
  uint32_t head_;
  NvEvoCrcLayout layout_;
  ArrayView<uint32_t> notifiers_[2];
  NvEvoSurfaceRef refs_[2];
  uint32_t active_ = 0;
  uint32_t next_ = 0;   // the next entry of the active notifier to read
  bool ready_ = false;
};

}  // namespace hardware::nv_evo
