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

// The MP0 (PSP) and MP1 (SMU) firmware of a Navi 1x chip as far as the reset of Navi1x.md 15.1 sees them, on the unit's register model
// (tests/FakeAmdNavi1xDevice.hpp). Written from Navi1x.md, Navi1x.KernelRegisters.md and FirmwarePspSmu.md 6.5, 8.12 and 15.8.
//
// Assumptions of this model:
//   - The SMU answers every message at once: the response register (C2PMSG_90) gets `response` (1 = OK unless a test sets another for that
//     message number) and the argument register (C2PMSG_82) is left as written.
//   - The PSP's sOS is ready: C2PMSG_64 reads 0x80000000 unless `psp_ready` is false. A write of MODE1_RST (0x70000) resets the chip:
//     RCC_CONFIG_MEMSIZE reads 0xFFFFFFFF until `reset_us` later (never when `stays_in_reset`), then the VRAM size again.
//   - BACO exit leaves THM_BACO_CNTL bit 8 clear (the exit is complete at once).
//   - Every event goes into `log`, in order, as text, so that a test can check the order across the PCI layer, the registers and the
//     firmware.
#pragma once
#include <stdint.h>
#include <stdio.h>
#include <functional>
#include <map>
#include <string>
#include <vector>
#include "FakeAmdNavi1xDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xReset.hpp"

namespace navi1xtest {

class FakeAmdNavi1xFirmware {
 public:
  static constexpr uint32_t kMessage = 0x58A08, kArgument = 0x58A48, kResponse = 0x58A68;   // MP1_SMN_C2PMSG_66 / 82 / 90
  static constexpr uint32_t kPspControl = 0x58200;                                          // MP0_SMN_C2PMSG_64
  static constexpr uint32_t kMode1Rst = 0x70000;

  FakeAmdNavi1xFirmware(FakeAmdNavi1xDevice& dev, uint32_t vram_mib) : dev_(dev), vram_mib_(vram_mib) {
    dev_.bar.poke(reg::nbio::kRccDev0Epf0RccConfigMemsize, vram_mib);
    dev_.bar.define(kMessage).on_write([this](uint64_t value) {
      const uint32_t number = static_cast<uint32_t>(value);
      const uint32_t argument = static_cast<uint32_t>(dev_.bar.peek(kArgument));
      sent.push_back({number, argument});
      log.push_back("smu " + hex(number) + " " + hex(argument));
      if (!answer) return;
      const auto found = responses.find(number);
      dev_.bar.poke(kResponse, found == responses.end() ? 1 : found->second);
    });
    dev_.bar.define(kPspControl).on_read([this](uint64_t value) -> uint64_t { return psp_ready ? 0x80000000u : value & 0x7FFF0000u; })
        .on_write([this](uint64_t value) {
          log.push_back("psp " + hex(static_cast<uint32_t>(value)));
          if (value != kMode1Rst) return;
          ++mode1_resets;
          dev_.bar.poke(reg::nbio::kRccDev0Epf0RccConfigMemsize, 0xFFFFFFFFu);
          if (!stays_in_reset) dev_.time.at(reset_us, [this] { dev_.bar.poke(reg::nbio::kRccDev0Epf0RccConfigMemsize, vram_mib_); });
        });
    dev_.bar.define(reg::nbio::kBifDoorbellIntCntl).on_write([this](uint64_t value) {
      log.push_back("doorbell_int " + hex(static_cast<uint32_t>(value)));
    });
  }

  static std::string hex(uint32_t v) {
    char text[16];
    snprintf(text, sizeof(text), "0x%x", v);
    return text;
  }
  bool logged_in_order(const std::vector<std::string>& wanted) const {
    size_t at = 0;
    for (const std::string& line : log) {
      if (at < wanted.size() && line == wanted[at]) ++at;
    }
    return at == wanted.size();
  }

  struct Sent {
    uint32_t number, argument;
    bool operator==(const Sent&) const = default;
  };
  std::vector<Sent> sent;
  std::map<uint32_t, uint32_t> responses;
  std::vector<std::string> log;
  bool answer = true;
  bool psp_ready = true;
  bool stays_in_reset = false;
  uint64_t reset_us = 520'000;   // the PSP waits 500 ms after the write; the chip comes back 20 ms after that
  uint32_t mode1_resets = 0;

 private:
  FakeAmdNavi1xDevice& dev_;
  uint32_t vram_mib_;
};

// The PCI layer of one function.
class FakeAmdNavi1xPci final : public hardware::amd_navi1x::IAmdNavi1xPciFunction {
 public:
  explicit FakeAmdNavi1xPci(std::vector<std::string>& log) : log_(log) {}
  void set_bus_master(bool enable) override {
    bus_master = enable;
    log_.push_back(enable ? "bus_master 1" : "bus_master 0");
  }
  bool save_config() override {
    log_.push_back("save");
    return save_ok;
  }
  bool restore_config() override {
    log_.push_back("restore");
    return restore_ok;
  }
  bool function_reset() override {
    log_.push_back("flr");
    if (on_reset) on_reset();
    return reset_ok;
  }
  bool bus_master = true;
  bool save_ok = true, restore_ok = true, reset_ok = true;
  std::function<void()> on_reset;

 private:
  std::vector<std::string>& log_;
};

}  // namespace navi1xtest
