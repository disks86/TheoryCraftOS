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

// Analog load detection on the NV04-style display (docs/Hardware/Nvidia/DisplayEvo.md 12.1.8): the NV04 to NV1x method, which drives
// palette entry 0 through a blue ramp and reads the DAC sense bit of input status 0 at blanking edges, and the NV17+ test-point method,
// which routes the DAC to a running head, drives TESTPOINT_DATA and reads the per-channel sense bits of TEST_CONTROL (VGA: all
// channels high; TV: the pin mask decoded into composite, S-video, component or SCART). Both restore every register they touch, on
// success and on failure. They sleep (10 ms, 5 ms, ...), so they run in a thread with the display lock held.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoBios.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoGpio.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoNv04Vga.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoStatus.hpp"

namespace hardware::nv_evo {

enum class NvEvoNv04Sense : uint8_t { None, Present, Composite, SVideo, Component, Scart };

// The TV pin mask (TEST_CONTROL bits 31:29 as (sample >> 28) & 0xe) to the connection (12.1.8 step 6).
constexpr NvEvoNv04Sense nv_evo_nv17_tv_sense(uint32_t pins, bool component_output) {
  switch (pins & 0xeu) {
    case 0x2:
    case 0x4: return NvEvoNv04Sense::Composite;
    case 0xc: return NvEvoNv04Sense::SVideo;
    case 0xe: return component_output ? NvEvoNv04Sense::Component : NvEvoNv04Sense::Scart;
    default: return NvEvoNv04Sense::None;
  }
}

class NvEvoNv04LoadDetect {
 public:
  static constexpr uint64_t kEdgeTimeoutUs = 10000;   // each blanking-edge wait of the NV04 sample
  static constexpr uint32_t kSampleTries = 10;        // pairs of samples per blue level before they are taken to disagree
  static constexpr uint32_t kSettleReads = 10;        // input status 0 rereads until two agree (the "HBLANK oscillation limit")

  NvEvoNv04LoadDetect(NvEvoNv04Vga& vga, INvEvoBios& bios, NvEvoGpio& gpio) : vga_(vga), bios_(bios), gpio_(gpio) {}

  // NV04 to NV1x: is a monitor loading DAC 0 (head 0)? Timeout when the display does not blank (no edge on input status 1 bit 0).
  [[nodiscard]] NvEvoStatus detect_vga_sense(bool& present);

  // NV17 and later: load on DAC `dac` (0 or 1). `tv` selects the TV test value, GPIOs and pin decode; `component_output` is the DCB TV
  // entry's component flag. BadArgument for a DAC above 1 or a chip without the test-point method (before the GeForce4-class display).
  [[nodiscard]] NvEvoStatus detect_test_point(uint32_t dac, bool tv, bool component_output, NvEvoNv04Sense& out);

 private:
  [[nodiscard]] NvEvoStatus wait_display_bit(bool set);
  [[nodiscard]] NvEvoStatus sample(bool& sense);

  NvEvoNv04Vga& vga_;
  INvEvoBios& bios_;
  NvEvoGpio& gpio_;
};

}  // namespace hardware::nv_evo
