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

// Intermediate Pixel Storage (docs/Hardware/Intel/DisplayLegacy.md section 15.4): Haswell ULT and Broadwell keep pipe A's pixels in a
// compressed on-die buffer so that the memory path can idle. The conditions (pipe A, at most 24 bpp, an enabled plane, on Broadwell a
// pixel rate of at most 95% of the CDCLK), the enable (Haswell IPS_CTL with the readback wait; Broadwell pcode DISPLAY_IPS_CONTROL) and the
// disable (Haswell write and posting read; Broadwell pcode, then the wait for IPS_ENABLE to clear; then one vblank before the plane may go
// off). The IPS line time of WM_LINETIME is written with the watermarks (write_linetime, IntelDisplayLegacyWatermarks.hpp), and the CDCLK
// minimum for IPS is part of the CDCLK choice (IntelDisplayLegacyClocks.hpp, CdclkPipeInputs::ips).
//
// Only Haswell ULT and Broadwell have IPS: the document names "Haswell", the reference driver (HAS_IPS) enables it only on the ULT parts
// of Haswell; see the status file. Used under the mode-set lock, one thread at a time.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyIo.hpp"

namespace hardware::intel_display_legacy {

inline constexpr uint64_t kIpsHswEnableTimeoutUs = 50000;    // IPS_ENABLE reads back set within 50 ms (it is set at the next vblank)
inline constexpr uint64_t kIpsBdwDisableTimeoutUs = 100000;  // IPS_ENABLE clears within 100 ms after the pcode request
inline constexpr uint32_t kIpsMaxPipeBpp = 24;
inline constexpr uint32_t kIpsCdclkPercent = 95;              // Broadwell: pixel rate <= 95% of the CDCLK

// Why IPS cannot be used on a pipe (bits; 0 = it can).
enum IpsBlocker : uint32_t {
  kIpsNotSupported = 1u << 0,   // not Haswell ULT or Broadwell
  kIpsNotPipeA = 1u << 1,
  kIpsPipeTooDeep = 1u << 2,    // pipe bpp above 24
  kIpsPixelRate = 1u << 3,      // Broadwell: pixel rate above 95% of the CDCLK
  kIpsNoPlane = 1u << 4,        // no primary or sprite plane enabled on the pipe
};

struct IpsCandidate {
  uint8_t pipe = 0;
  uint32_t pipe_bpp = 24;
  uint32_t pixel_rate_khz = 0;
  uint32_t cdclk_khz = 0;
  bool plane_enabled = false;
};

[[nodiscard]] bool ips_supported(const Chip& chip);
// The IpsBlocker bits for this pipe configuration.
[[nodiscard]] uint32_t ips_blockers(const Chip& chip, const IpsCandidate& candidate);
// Haswell: IPS must be off while a split-gamma palette (the 512/512 mode of section 5.6) is loaded.
[[nodiscard]] bool ips_blocks_split_gamma_load(const Chip& chip);

class IntelDisplayLegacyIps {
 public:
  explicit IntelDisplayLegacyIps(const DisplayIo& io) : io_(io) {}
  IntelDisplayLegacyIps(const IntelDisplayLegacyIps&) = delete;
  IntelDisplayLegacyIps& operator=(const IntelDisplayLegacyIps&) = delete;

  // Turns IPS on for pipe A after its plane came on: one vblank first, then the platform's enable. WrongPlatform without IPS,
  // WrongState when `candidate` has a blocker, Timeout when pipe A has no vblank or (Haswell) IPS_ENABLE does not read back within 50 ms
  // (IPS_CTL is then written 0 again), SidebandFailed / NoSideband when the Broadwell pcode request fails (IPS stays off).
  [[nodiscard]] DisplayStatus enable(const IpsCandidate& candidate);
  // Turns IPS off before the last plane of pipe A goes off, then waits one vblank (`pipe_running` false: pipe A has already stopped and
  // there is no vblank to wait for). Nothing happens when IPS is off. Broadwell: SidebandFailed when pcode refuses (IPS is then
  // treated as still on), Timeout when IPS_ENABLE does not clear within 100 ms.
  [[nodiscard]] DisplayStatus disable(bool pipe_running = true);
  // Whether this object turned IPS on (Broadwell's IPS_CTL is not a reliable readback, section 15.4).
  bool enabled() const { return enabled_; }
  // Takes over a state found at start-up (firmware): IPS_CTL IPS_ENABLE. Returns it.
  bool read_state();

  // Runs `load` (a palette load) with IPS off when ips_blocks_split_gamma_load(); IPS is turned on again afterwards with `candidate`.
  // Returns the first failure of disable, load (a DisplayStatus) or enable.
  template <typename Load>
  [[nodiscard]] DisplayStatus around_split_gamma_load(const IpsCandidate& candidate, Load&& load) {
    const bool cycle = enabled_ && ips_blocks_split_gamma_load(io_.chip());
    if (cycle) {
      const DisplayStatus off = disable(true);
      if (off != DisplayStatus::Ok) [[unlikely]] return off;
    }
    const DisplayStatus loaded = load();
    if (!cycle) return loaded;
    const DisplayStatus on = enable(candidate);
    return loaded != DisplayStatus::Ok ? loaded : on;
  }

 private:
  const DisplayIo& io_;
  bool enabled_ = false;
};

}  // namespace hardware::intel_display_legacy
