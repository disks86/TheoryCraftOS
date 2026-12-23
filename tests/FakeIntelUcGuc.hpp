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

// A model of the GuC shim as docs/Hardware/Intel/GuCHuC.md 5.1, 6.2, 7.2 and 7.4 describe it, for the GuC/HuC unit's tests. It is written from
// the document, with register offsets typed in from the document's tables (not taken from the unit's generated header), so that a test
// compares two readings of the document.
//
// Assumptions of this model (the document does not say, or says only through the drivers' behaviour):
//   - GDRST's GuC bit clears itself on the first read after it was written, and the reset puts GUC_STATUS to MIA_IN_RESET with all other
//     fields 0. `reset_sticks` keeps the bit set (reset timeout).
//   - DMA_CTRL is a masked register; START_DMA set with UOS_MOVE or HUC_UKERNEL copies at once (the bit reads 0 on the next read) unless
//     `dma_sticks`. A GuC copy (UOS_MOVE) starts the boot ROM: it checks the CSS header in memory, the copy size (128 + code) and the RSA
//     signature in UOS_RSA_SCRATCH (or, when the image's key is longer than 256 bytes, the GGTT address in UOS_RSA_SCRATCH(0)) against the
//     signature bytes after the code. A good image: boot ROM 0x76, auth 2, ukernel 0x01, then `boot_ukernel` after `boot_us` microseconds.
//     A bad signature: boot ROM 0x50, auth 1.
//   - The boot ROM refuses (boot ROM 0x74, WOPCM_FAILED) when the WOPCM registers are not both valid and locked, and the model records a
//     violation when a DMA starts while the GuC is not in reset, or when a HuC copy follows the GuC copy.
//   - MMIO transport: a write to the doorbell register calls `mmio`, which sees the request dwords and returns the dwords to put back into
//     the data registers (an empty answer: the request is "lost" and nothing changes).
#pragma once
#include <stdint.h>
#include <functional>
#include <mutex>
#include <string>
#include <vector>
#include "FakeDriverTime.hpp"
#include "RegisterModel.hpp"

namespace drivertest {

class FakeIntelUcGuc {
 public:
  // Offsets from GuCHuC.md 5.1 and 5.4.
  static constexpr uint32_t kGucStatus = 0xC000, kBootHashChk = 0xC010, kWopcmSize = 0xC050, kShimControl = 0xC064, kShimControl2 = 0xC068;
  static constexpr uint32_t kSoftScratch0 = 0xC180, kRsaScratch0 = 0xC200, kDmaAddr0Low = 0xC300, kDmaAddr0High = 0xC304, kDmaAddr1Low = 0xC308;
  static constexpr uint32_t kDmaAddr1High = 0xC30C, kDmaCopySize = 0xC310, kDmaCtrl = 0xC314, kWopcmOffset = 0xC340, kSramStatus = 0xC398;
  static constexpr uint32_t kMaxIdleCount = 0xC3E4, kSendInterrupt = 0xC4C8, kGdrst = 0x941C, kPmintrmsk = 0xA168, kMisccpctl = 0x9424;
  static constexpr uint32_t kAratC6dis = 0xA178, kGtPmConfig = 0x13816C, kGtPmConfigLp = 0x138140, kHostInterrupt = 0x1901F0;
  static constexpr uint32_t kMedHostInterrupt = 0x190304, kVfSwFlag0 = 0x190240, kMedVfSwFlag0 = 0x190310;

  struct Copy {
    uint64_t source;
    uint32_t destination_low, destination_high, size, flags;
  };

  RegisterModel gt;
  FakeDriverTime& time;
  // GGTT address to memory; null: the address is not mapped.
  std::function<const uint8_t*(uint64_t ggtt, uint64_t bytes)> memory;
  std::function<std::vector<uint32_t>(const std::vector<uint32_t>& request)> mmio;
  // Called when GDRST resets the GuC (the firmware and everything it held are gone).
  std::function<void()> on_reset;
  bool gen9 = false, media = false;
  bool reset_sticks = false, dma_sticks = false;
  bool huc_dma_sticks = false;   // only a HuC copy (HUC_UKERNEL) never finishes
  uint64_t boot_us = 50'000;
  uint8_t boot_ukernel = 0xF0;
  std::vector<Copy> copies;
  uint32_t resets = 0, doorbells = 0;

  FakeIntelUcGuc(FakeDriverTime& clock, bool is_gen9 = false, bool is_media = false, EventLog* log = nullptr)
      : gt("gt", 0x400000, log), time(clock), gen9(is_gen9), media(is_media) {
    const uint32_t reset_bit = gen9 ? 1u << 5 : 1u << 3;
    gt.define(kGdrst).on_write([this, reset_bit](uint64_t v) {
      if (!(v & reset_bit)) return;
      ++resets;
      gt.poke(kGucStatus, 1);   // MIA_IN_RESET, everything else 0
      gt.poke(kBootHashChk, 0);
      guc_since_reset_ = false;
      if (on_reset) on_reset();
      if (reset_sticks) return;
      gt.define(kGdrst).script({v});   // one more read still sees the bit, then it is clear
      gt.poke(kGdrst, 0);
    });
    gt.define(kDmaCtrl).on_write([this](uint64_t v) { dma_write(static_cast<uint32_t>(v)); });
    const uint32_t doorbell = gen9 ? kSendInterrupt : (media ? kMedHostInterrupt : kHostInterrupt);
    gt.define(doorbell).on_write([this](uint64_t) { doorbell_rang(); });
  }

  uint32_t data_register(uint32_t i) const { return gen9 ? kSoftScratch0 + 4 * i : (media ? kMedVfSwFlag0 : kVfSwFlag0) + 4 * i; }
  std::vector<std::string> violations() const {
    std::lock_guard<std::mutex> guard(mutex_);
    std::vector<std::string> out = violations_;
    for (const std::string& v : gt.violations()) out.push_back(v);
    return out;
  }
  bool guc_copied() const {
    for (const Copy& c : copies)
      if (c.flags & 0x10) return true;
    return false;
  }

 private:
  void violation(const std::string& text) {
    std::lock_guard<std::mutex> guard(mutex_);
    violations_.push_back(text);
  }
  static uint32_t le32(const uint8_t* p) { return uint32_t{p[0]} | uint32_t{p[1]} << 8 | uint32_t{p[2]} << 16 | uint32_t{p[3]} << 24; }

  void dma_write(uint32_t v) {
    // Masked register: bits 31:16 enable bits 15:0.
    const uint32_t enable = v >> 16;
    const uint32_t value = ((dma_ctrl_ & ~enable) | (v & enable)) & 0xFFFF;
    dma_ctrl_ = value;
    gt.poke(kDmaCtrl, value);
    if (!(enable & value & 1)) return;   // START_DMA not set by this write
    Copy copy{gt.peek(kDmaAddr0Low) | (gt.peek(kDmaAddr0High) & 0xFFFF) << 32, static_cast<uint32_t>(gt.peek(kDmaAddr1Low)),
              static_cast<uint32_t>(gt.peek(kDmaAddr1High)), static_cast<uint32_t>(gt.peek(kDmaCopySize)), value};
    if ((gt.peek(kDmaAddr0High) >> 16 & 0x1F) != 8) violation("DMA source not in the GGTT space");
    if ((copy.destination_high >> 16 & 0x1F) != 7) violation("DMA destination not in the WOPCM space");
    if (!(gt.peek(kGucStatus) & 1)) violation("DMA while the GuC is not in reset");
    copies.push_back(copy);
    if (dma_sticks || (huc_dma_sticks && (value & 0x200))) return;
    dma_ctrl_ &= ~1u;
    gt.poke(kDmaCtrl, dma_ctrl_);
    if (value & 0x200) {   // HuC
      if (guc_since_reset_) violation("HuC copied after the GuC");
      if (copy.destination_low != 0) violation("HuC destination not 0");
      return;
    }
    if (value & 0x10) {
      guc_since_reset_ = true;
      boot(copy);
    }
  }

  void boot(const Copy& copy) {
    if (copy.destination_low != 0x2000) violation("GuC destination not 0x2000");
    const bool wopcm_locked = (gt.peek(kWopcmOffset) & 1) && (gt.peek(kWopcmSize) & 1);
    const uint8_t* header = memory ? memory(copy.source, 128) : nullptr;
    bool good = header != nullptr && wopcm_locked;
    if (good) {
      const uint32_t header_dw = le32(header + 4), size_dw = le32(header + 0x18), key_dw = le32(header + 0x1C);
      const uint32_t ucode = (size_dw - header_dw) * 4;
      good = copy.size == 128 + ucode;
      const uint8_t* signature = good ? memory(copy.source + 128 + ucode, key_dw * 4) : nullptr;
      good = signature != nullptr;
      if (good && key_dw == 64) {
        for (uint32_t i = 0; i < 64 && good; ++i) good = gt.peek(kRsaScratch0 + 4 * i) == le32(signature + 4 * i);
      } else if (good) {
        good = gt.peek(kRsaScratch0) == copy.source + 128 + ucode;   // passed by address
      }
    }
    uint32_t status = 0;
    if (!wopcm_locked) {
      status = 0x74u << 1;   // WOPCM_FAILED
    } else if (!good) {
      status = (1u << 30) | (0x50u << 1);   // auth bad, RSA_FAILED
    } else {
      status = (2u << 30) | (0x01u << 8) | (0x76u << 1);   // auth good, START, JUMP_PASSED
      const uint8_t result = boot_ukernel;
      time.at(boot_us, [this, result] {
        gt.poke(kGucStatus, (gt.peek(kGucStatus) & ~0xFF00ull) | uint64_t{result} << 8);
        if (result == 0xF0) gt.poke(kBootHashChk, 1u << 31);
      });
    }
    gt.poke(kGucStatus, status);
  }

  void doorbell_rang() {
    ++doorbells;
    if (!mmio) return;
    std::vector<uint32_t> request;
    for (uint32_t i = 0; i < 4; ++i) request.push_back(static_cast<uint32_t>(gt.peek(data_register(i))));
    const std::vector<uint32_t> reply = mmio(request);
    for (uint32_t i = 0; i < reply.size() && i < 4; ++i) gt.poke(data_register(i), reply[i]);
  }

  mutable std::mutex mutex_;
  std::vector<std::string> violations_;
  uint32_t dma_ctrl_ = 0;
  bool guc_since_reset_ = false;   // a GuC copy was made since the last GuC reset
};

}  // namespace drivertest
