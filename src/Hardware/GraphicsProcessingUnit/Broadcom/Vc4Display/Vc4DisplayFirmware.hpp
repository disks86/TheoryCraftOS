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

// What the display needs from the VideoCore firmware (docs/Hardware/Broadcom/Vc4Display.md sections 8 and 15): the mailbox (channel 8, through the
// shared VcMailbox of Hardware/Platform/RaspberryPi), NOTIFY_DISPLAY_DONE at handover, the maximum core clock and what it allows, and the firmware power
// domains of the BCM2835/6/7 display blocks.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayChip.hpp"
#include "Hardware/Platform/RaspberryPi/VcMailbox.hpp"
#include "Utility/Optional.hpp"

namespace hardware::vc4_display {

inline constexpr uint32_t kTagNotifyDisplayDone = 0x00030066;
inline constexpr uint32_t kTagGetDomainState = 0x00030030;
inline constexpr uint32_t kTagSetDomainState = 0x00038030;
inline constexpr uint32_t kProbeDomain = 22;   // the ARM domain, asked with state 0xffffffff to detect the interface
inline constexpr uint32_t kProbeState = 0xffffffff;
inline constexpr uint64_t kMailboxTimeoutUs = 1000000;   // Linux: 1 s

// The mailbox registers through a register space (the unit's own window, so that tests and the board need no MmioRegion): MAIL0_RD 0x00, MAIL0_STA 0x18
// (bit 30 EMPTY), MAIL1_WRT 0x20, MAIL1_STA 0x38 (bit 31 FULL).
class RegisterMailboxPort final : public IVcMailboxPort {
 public:
  RegisterMailboxPort(driver::IRegisterSpace& regs, driver::ITimeSource& time, uint64_t timeout_us = kMailboxTimeoutUs)
      : regs_(regs), time_(time), timeout_us_(timeout_us) {}
  bool send(uint32_t channel, uint32_t value) override;
  bool receive(uint32_t channel, uint32_t* value) override;

  static constexpr uint32_t kRead = 0x00, kReadStatus = 0x18, kWrite = 0x20, kWriteStatus = 0x38;
  static constexpr uint32_t kFull = 1u << 31, kEmpty = 1u << 30;

 private:
  driver::IRegisterSpace& regs_;
  driver::ITimeSource& time_;
  uint64_t timeout_us_;
};

// The property-message buffer (section 8): DMA memory below 4 GiB, at the bus address the firmware sees it at (the chip's DMA window of section 4:
// physical + 0x40000000 on BCM2835, + 0xc0000000 on BCM2836/7 and BCM2711, unchanged on BCM2712), 16-byte aligned, the whole message inside 32 bits.
// clean() before the firmware reads the request, invalidate() before the CPU reads the answer.
class DmaMessageMemory final : public IVcMessageMemory {
 public:
  static constexpr uint32_t kWords = 64;      // 256 bytes: the display's largest message (two value words per tag, a few tags) fits many times
  static constexpr uint32_t kAlignment = 16;  // the low four bits of the mailbox word carry the channel

  DmaMessageMemory() = default;
  DmaMessageMemory(const DmaMessageMemory&) = delete;
  DmaMessageMemory& operator=(const DmaMessageMemory&) = delete;

  // False (nothing kept) when the memory could not be allocated or lies outside what the firmware can reach.
  [[nodiscard]] bool allocate(allocators::IAllocator& allocator, const ChipInfo& chip);
  void release();
  bool valid() const { return !words_.empty(); }

  ArrayView<uint32_t> words() override { return words_; }
  uint32_t bus_address() const override { return bus_; }
  void clean() override { buffer_.clean(); }
  void invalidate() override { buffer_.invalidate(); }

 private:
  driver::DmaBuffer buffer_;
  ArrayView<uint32_t> words_;
  uint32_t bus_ = 0;
};

// Section 8, handover step 1. A failure is only a warning for the caller.
[[nodiscard]] bool notify_display_done(VcMailbox& mailbox);
// GET_MAX_CLOCK_RATE(CORE = 4) in Hz; empty if the firmware did not answer or answered for another clock.
[[nodiscard]] Optional<uint32_t> max_core_clock(VcMailbox& mailbox);

// What the maximum core clock allows (section 8, "Core clock").
struct CoreClockLimits {
  bool hdmi_above_340mhz;   // >= 550 MHz: TMDS character rates above 340 MHz (HDMI 2.0, scrambling)
  bool wide_4k_50hz;        // >= 600 MHz: wider than 3840 with 2160 or more lines at 50 Hz or more
};
CoreClockLimits core_clock_limits(uint32_t max_core_hz);

// The BCM2835/6/7 display power domains, by devicetree index (the firmware's number is the index + 1, section 15).
enum class PowerDomain : uint8_t { Hdmi = 5, Vec = 7, Dsi0 = 17, Dsi1 = 18 };
constexpr uint32_t firmware_domain(PowerDomain domain) { return static_cast<uint32_t>(domain) + 1; }

class FirmwarePowerDomains {
 public:
  explicit FirmwarePowerDomains(VcMailbox& mailbox) : mailbox_(mailbox) {}
  // GET_DOMAIN_STATE(22, 0xffffffff): the interface exists if the call succeeds and the state comes back changed. Without it the domains are not offered.
  bool detect();
  bool available() const { return available_; }
  // SET_DOMAIN_STATE; false without the interface, on a failed call, or when the firmware reports another state than the one asked for.
  [[nodiscard]] bool set(PowerDomain domain, bool on);

 private:
  VcMailbox& mailbox_;
  bool available_ = false;
};

}  // namespace hardware::vc4_display
