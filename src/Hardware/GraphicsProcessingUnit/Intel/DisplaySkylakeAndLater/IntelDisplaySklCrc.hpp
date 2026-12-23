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

// Pipe CRC (docs/Hardware/Intel/DisplaySkylakeAndLater.md 12.16.8) and the legacy VGA plane (12.16.9).
//
//   IntelDisplaySklCrc   PIPE_CRC_CTL source codes, start/stop, the expected value, and the CRC-done handling that drops the first two
//                        results after an enable. start/stop run in a thread, done() in the interrupt thread half: the per-pipe state
//                        is atomic.
//   disable_vga_plane    the start-up / power-well sequence: host bridge VGA_DISABLE, I/O decode around the sequencer blank and the
//                        miscellaneous output write, the 300 us wait, CPU_VGACNTRL. Sleeps: thread context.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklPlatform.hpp"

namespace hardware::intel_display_skl {

enum class CrcSource : uint8_t { Plane1, Plane2, Plane3, Plane4, Plane5, Plane6, Plane7, PipeOutput };
// The PIPE_CRC_CTL [30:28] code (plane 1 0, 2 2, 3 6, 4 7, 5 5, 6 3, 7 1, pipe output 4).
[[nodiscard]] uint32_t crc_source_code(CrcSource source);

enum class [[nodiscard]] CrcStatus : uint8_t { Ok, NoSuchPipe, NoSuchPlane, DeviceNotAnswering };
const char* crc_status_name(CrcStatus status);

class IntelDisplaySklCrc {
 public:
  static constexpr uint32_t kCtl = 0x60050, kExpected = 0x60054, kResult = 0x60064;
  static constexpr uint32_t kCtlEnable = 1u << 31;
  static constexpr uint32_t kSkipResults = 2;   // version 9+: the first two results after enabling are not valid

  IntelDisplaySklCrc(driver::IRegisterSpace& registers, const DisplayInfo& info) : r_(registers), info_(info) {}

  // The pipe's CRC-done interrupt must be unmasked by the caller (it is in the always-unmasked set, 14.2).
  [[nodiscard]] CrcStatus start(uint8_t pipe, CrcSource source);
  void stop(uint8_t pipe);
  void set_expected(uint8_t pipe, uint32_t value);
  // The CRC-done interrupt of `pipe` (thread half): true with the frame's CRC, false for one of the first two results or when no
  // capture runs.
  [[nodiscard]] bool done(uint8_t pipe, uint32_t* crc);
  bool running(uint8_t pipe) const { return pipe < 4 && __atomic_load_n(&running_[pipe], __ATOMIC_ACQUIRE); }

 private:
  driver::IRegisterSpace& r_;
  DisplayInfo info_;
  bool running_[4] = {};
  uint32_t skip_[4] = {};
};

// What the VGA sequence can reach. Any pointer may be null: without the host bridge the decode is assumed on; without the I/O space
// (or on a discrete part that does not own the legacy range) only CPU_VGACNTRL is written.
struct VgaAccess {
  driver::IRegisterSpace* host_bridge_config = nullptr;   // bus 0, device 0, function 0 configuration space
  driver::IRegisterSpace* gpu_config = nullptr;           // the GPU's configuration space (integrated: I/O decode enable)
  driver::IRegisterSpace* io = nullptr;                   // legacy I/O ports, offset = port number
  bool legacy_io_owned = false;                           // discrete: the VGA arbiter / bridge gave the GPU the legacy range
};

enum class [[nodiscard]] VgaStatus : uint8_t {
  Ok,                // blanked through the sequencer and disabled
  DecodeOff,         // VGA_DISABLE set in the host bridge: only CPU_VGACNTRL written
  NoLegacyIo,        // the I/O range is not reachable: only CPU_VGACNTRL written
  DeviceNotAnswering,
};
const char* vga_status_name(VgaStatus status);

inline constexpr uint32_t kCpuVgaCntrl = 0x41000, kVgaDispDisable = 1u << 31;
[[nodiscard]] VgaStatus disable_vga_plane(driver::IRegisterSpace& mmio, driver::ITimeSource& time, const DisplayInfo& info, const VgaAccess& access);

}  // namespace hardware::intel_display_skl
