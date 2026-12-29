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

// A synthetic PPLib PowerPlay table (frev 4, ATOM_PPLIB_POWERPLAYTABLE version 1 header; docs/Hardware/AMD/AtomBios.PowerPlay.md) for the
// R600/R700 DPM tests: states, R600 or RS780 clock entries and non-clock entries written at their offsets, inside an ATOM image built
// with FakeAmdAtomImage's ImageBuilder, and the opened image and PowerPlay view the unit parses.
#pragma once
#include <stdint.h>
#include <vector>
#include "FakeAmdAtomImage.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomImage.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomMasterTables.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomPowerPlay.hpp"

namespace amd_r600_test {

struct PpClockEntry {
  uint32_t sclk = 0, mclk = 0;   // R600 form; RS780: sclk is the low engine clock
  uint32_t sclk_high = 0;        // RS780
  uint16_t vddc = 0;             // R600: mV; RS780: voltage code
  uint32_t flags = 0;
};
struct PpNonClockEntry {
  uint16_t classification = 0, classification2 = 0;
  uint32_t caps = 0, vclk = 0, dclk = 0;
};
struct PpStateEntry {
  uint8_t non_clock = 0;
  std::vector<uint8_t> clocks;
};
struct PpTableSpec {
  bool rs780 = false;
  uint8_t non_clock_size = 24;
  uint8_t state_entry_size = 4;   // non-clock index + 3 clock indices
  uint16_t backbias_time = 0, voltage_time = 0;
  uint32_t platform_caps = 0;
  std::vector<PpStateEntry> states;
  std::vector<PpClockEntry> clocks;
  std::vector<PpNonClockEntry> non_clocks;
};

inline std::vector<uint8_t> build_powerplay(const PpTableSpec& spec) {
  std::vector<uint8_t> bytes;   // without the 4-byte table header (the image builder adds it)
  const auto grow = [&](uint32_t end) { if (bytes.size() < end - 4) bytes.resize(end - 4, 0); };
  const auto u8 = [&](uint32_t at, uint32_t v) { grow(at + 1); bytes.at(at - 4) = static_cast<uint8_t>(v); };
  const auto u16 = [&](uint32_t at, uint32_t v) { u8(at, v & 0xFF); u8(at + 1, (v >> 8) & 0xFF); };
  const auto u32 = [&](uint32_t at, uint32_t v) { u16(at, v & 0xFFFF); u16(at + 2, v >> 16); };
  const auto clock24 = [&](uint32_t at, uint32_t v) { u16(at, v & 0xFFFF); u8(at + 2, v >> 16); };
  constexpr uint32_t kHeaderBytes = 0x25;
  const uint32_t clock_size = spec.rs780 ? 20 : 16;
  const uint32_t state_array = 0x30;
  const uint32_t clock_array = state_array + static_cast<uint32_t>(spec.states.size()) * spec.state_entry_size;
  const uint32_t non_clock_array = clock_array + static_cast<uint32_t>(spec.clocks.size()) * clock_size;
  const uint32_t end = non_clock_array + static_cast<uint32_t>(spec.non_clocks.size()) * spec.non_clock_size;
  grow(end > kHeaderBytes ? end : kHeaderBytes);
  u8(0x04, 1);
  u8(0x05, static_cast<uint32_t>(spec.states.size()));
  u8(0x06, spec.state_entry_size);
  u8(0x07, clock_size);
  u8(0x08, spec.non_clock_size);
  u16(0x09, state_array);
  u16(0x0B, clock_array);
  u16(0x0D, non_clock_array);
  u16(0x0F, spec.backbias_time);
  u16(0x11, spec.voltage_time);
  u16(0x13, kHeaderBytes);
  u32(0x15, spec.platform_caps);
  for (size_t i = 0; i < spec.states.size(); ++i) {
    const uint32_t at = state_array + static_cast<uint32_t>(i) * spec.state_entry_size;
    u8(at, spec.states[i].non_clock);
    for (size_t c = 0; c < spec.states[i].clocks.size() && c + 1 < spec.state_entry_size; ++c) u8(at + 1 + static_cast<uint32_t>(c), spec.states[i].clocks[c]);
  }
  for (size_t i = 0; i < spec.clocks.size(); ++i) {
    const uint32_t at = clock_array + static_cast<uint32_t>(i) * clock_size;
    const PpClockEntry& c = spec.clocks[i];
    if (spec.rs780) {
      clock24(at, c.sclk);
      clock24(at + 3, c.sclk_high);
      clock24(at + 6, c.mclk);
      u16(at + 0x0A, c.vddc);
      u32(at + 0x10, c.flags);
    } else {
      clock24(at, c.sclk);
      clock24(at + 3, c.mclk);
      u16(at + 6, c.vddc);
      u32(at + 0x0C, c.flags);
    }
  }
  for (size_t i = 0; i < spec.non_clocks.size(); ++i) {
    const uint32_t at = non_clock_array + static_cast<uint32_t>(i) * spec.non_clock_size;
    const PpNonClockEntry& n = spec.non_clocks[i];
    u16(at, n.classification);
    u32(at + 4, n.caps);
    if (spec.non_clock_size >= 11) u16(at + 9, n.classification2);
    if (spec.non_clock_size >= 24) {
      u32(at + 11, n.vclk);
      u32(at + 15, n.dclk);
    }
  }
  return bytes;
}

// The image with only the PowerPlay table, opened.
struct PpOpened {
  std::vector<uint8_t> bytes;
  hardware::amd_atom::AmdAtomImage image;
  hardware::amd_atom::AmdAtomPowerPlay powerplay;
  bool open(const PpTableSpec& spec) {
    amdatomtest::ImageBuilder b;
    (void)b.data(hardware::amd_atom::data::kPowerPlayInfo, build_powerplay(spec), 4, 1);
    bytes = b.build();
    if (image.open(ConstByteView(bytes.data(), bytes.size())) != hardware::amd_atom::AtomError::None) return false;
    return powerplay.open(image) == hardware::amd_atom::AtomError::None;
  }
};

}  // namespace amd_r600_test
