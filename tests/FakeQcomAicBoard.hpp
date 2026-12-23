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

// The whole Cloud AI 100 card for the device and registration tests (contract section 7.2 "board harness"): the PCI function
// (tests/FakeQcomAicPci.hpp), the MHI register block and its rings (tests/FakeQcomAicMhi.hpp), the SBL's Sahara (tests/FakeQcomAicSahara.hpp),
// the QSM's control channel and MANAGE answers (tests/FakeQcomAicControl.hpp, tests/FakeQcomAicQsm.hpp), the DMA Bridge (tests/FakeQcomAicDbc.hpp)
// and the SSR side (tests/FakeQcomAicSsr.hpp), with the firmware images, a DMA arena, the virtual clock and the interrupt lines, and
// services() for a DriverHost or a QcomAicDevice.
//
// Assumptions of the board (on top of each model's own):
// - The SBL asks for its images as soon as the host posts the first Sahara receive buffer after a START of channel 3 (every boot runs the
//   script again), and starts the QSM, reporting EE AMSS, when the last image was answered with DONE (7.7).
// - The models' message handlers are chained: every model sees every message and keeps to its own channels.
#pragma once
#include <stdint.h>
#include <stdio.h>
#include <memory>
#include <string>
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "FakeInterruptLines.hpp"
#include "FakeQcomAicControl.hpp"
#include "FakeQcomAicDbc.hpp"
#include "FakeQcomAicMhi.hpp"
#include "FakeQcomAicPci.hpp"
#include "FakeQcomAicQsm.hpp"
#include "FakeQcomAicSahara.hpp"
#include "FakeQcomAicSsr.hpp"
#include "Hardware/Driver/DriverRegistry.hpp"
#include "Hardware/Driver/FirmwareSource.hpp"

namespace drivertest {

class QcomAicBoard {
 public:
  using Bytes = std::vector<uint8_t>;
  using Step = FakeQcomAicSahara::Step;

  DmaArena arena;
  FakeDriverTime time;
  FakeQcomAicPci pci;
  FakeQcomAicDmaOwnership ownership;
  FakeQcomAicMhi mhi;
  FakeQcomAicDbc dbc{arena};
  std::unique_ptr<FakeQcomAicSahara> sahara;
  std::unique_ptr<FakeQcomAicSsr> ssr;
  std::unique_ptr<FakeQcomAicControl> control;
  std::unique_ptr<FakeQcomAicQsm> qsm;
  FakeInterruptLines lines;

  Bytes sbl, fw1, fw2;
  std::vector<Step> script;     // what the SBL asks for on every boot
  bool arm_sahara = true;       // run the script when Sahara starts
  bool auto_amss = true;        // EE AMSS after the last DONE
  bool give_firmware = true;    // services().firmware set
  bool give_interrupts = true;  // services().interrupts set
  uint32_t sahara_boots = 0, amss_switches = 0;

  explicit QcomAicBoard(uint16_t device_id = 0xa100) : pci(device_id), spaces_(*this), firmware_(*this) {
    sbl = pattern(3000, 7);
    fw1 = pattern(70000, 11);
    fw2 = pattern(5000, 13);
    sahara = std::make_unique<FakeQcomAicSahara>(mhi);
    auto sahara_message = mhi.on_message;
    auto sahara_posted = mhi.on_posted;
    ssr = std::make_unique<FakeQcomAicSsr>(mhi);
    auto ssr_message = mhi.on_message;
    auto ssr_posted = mhi.on_posted;
    control = std::make_unique<FakeQcomAicControl>(mhi);
    auto control_message = mhi.on_message;
    auto control_posted = mhi.on_posted;
    qsm = std::make_unique<FakeQcomAicQsm>(*control, dbc, arena);
    mhi.on_message = [=, this](uint32_t channel, const Bytes& m) {
      sahara_message(channel, m);
      ssr_message(channel, m);
      control_message(channel, m);
      if (channel == FakeQcomAicSahara::kUp) after_sahara();
    };
    mhi.on_posted = [=, this](uint32_t channel) {
      if (channel == FakeQcomAicSahara::kDown) before_sahara_post();
      sahara_posted(channel);
      ssr_posted(channel);
      control_posted(channel);
    };
    sahara->images[1] = fw1;
    sahara->images[2] = fw2;
    script = {read(1, 0, 0x10000), read(1, 0x10000, 70000 - 0x10000), end(1, 0), read(2, 0, 5000), end(2, 0)};
  }

  static Step read(uint32_t image, uint32_t offset, uint32_t length) { return Step{Step::Read, image, offset, length, 0, {}, true}; }
  static Step end(uint32_t image, uint32_t status) { return Step{Step::End, image, 0, 0, status, {}, true}; }
  static Bytes pattern(size_t n, uint32_t seed) {
    Bytes b(n);
    for (size_t i = 0; i < n; ++i) b[i] = static_cast<uint8_t>((i * seed + (i >> 8)) & 0xff);
    return b;
  }

  hardware::driver::DriverServices services() {
    hardware::driver::DriverServices s;
    s.allocator = &arena;
    s.time = &time;
    s.pci = &pci;
    s.register_spaces = &spaces_;
    s.firmware = give_firmware ? &firmware_ : nullptr;
    s.interrupts = give_interrupts ? &lines : nullptr;
    return s;
  }

  // START commands the host sent for `channel`, and RESET commands.
  uint32_t commands(uint32_t type, uint32_t channel) const {
    uint32_t n = 0;
    for (uint32_t dword1 : mhi.commands) n += ((dword1 >> 16) & 0xff) == type && (dword1 >> 24) == channel;
    return n;
  }

  bool clean(int line) const {
    std::vector<std::string> all;
    auto add = [&](const char* who, const std::vector<std::string>& v) {
      for (const std::string& s : v) all.push_back(std::string(who) + ": " + s);
    };
    add("mhi", mhi.violations);
    add("mhi regs", mhi.regs.violations());
    add("dbc", dbc.violations);
    add("dbc regs", dbc.regs.violations());
    add("sahara", sahara->violations);
    add("ssr", ssr->violations);
    add("control", control->violations);
    add("qsm", qsm->violations);
    add("pci", pci.violations);
    if (all.empty()) return true;
    printf("FAILED line %d: model violations:\n", line);
    for (const std::string& s : all) printf("  %s\n", s.c_str());
    return false;
  }

 private:
  class Spaces final : public hardware::driver::IRegisterSpaceSource {
   public:
    explicit Spaces(QcomAicBoard& board) : board_(board) {}
    hardware::driver::IRegisterSpace* open(uint64_t physical, uint64_t bytes) override {
      const uint8_t mhi_bar = board_.pci.info.device_id == 0xa100 || board_.pci.info.device_id == 0xa080 ? 0 : 1;
      if (physical == board_.pci.bar_base(mhi_bar) && bytes <= 4096) return &board_.mhi.regs;
      if (physical == board_.pci.bar_base(2) && bytes <= FakeQcomAicDbc::kBarBytes) return &board_.dbc.regs;
      return nullptr;
    }

   private:
    QcomAicBoard& board_;
  };

  void before_sahara_post() {
    // A new START of channel 3 means a new SBL run: the device says HELLO and asks for its images again.
    const uint32_t starts = commands(18, FakeQcomAicSahara::kDown);
    if (!arm_sahara || starts <= sahara_boots) return;
    sahara_boots = starts;
    sahara->script.assign(script.begin(), script.end());
    sahara->answers.clear();
    sahara->start();
  }
  void after_sahara() {
    if (!auto_amss || amss_switches >= sahara_boots) return;
    if (!sahara->idle() || sahara->answers.empty() || sahara->answers.back().cmd != FakeQcomAicSahara::Done) return;
    ++amss_switches;
    mhi.change_exec_env(2);   // the SBL starts the QSM (7.7)
  }

  // The firmware directory: the SBL image and the two runtime images of the script (by their linux-firmware names, 8.3).
  class Firmware final : public hardware::driver::IFirmwareSource {
   public:
    explicit Firmware(QcomAicBoard& board) : board_(board) {}
    bool read(StringView name, ByteBuffer& out) override {
      const Bytes* image = nullptr;
      if (name.equals(StringView("qcom/aic100/sbl.bin")) || name.equals(StringView("qcom/aic200/sbl.bin"))) image = &board_.sbl;
      if (name.equals(StringView("qcom/aic100/fw1.bin")) || name.equals(StringView("qcom/aic200/uefi.elf"))) image = &board_.fw1;
      if (name.equals(StringView("qcom/aic100/fw2.bin"))) image = &board_.fw2;
      if (!image) return false;
      ++reads;
      out.clear();
      return out.append(ConstByteView(image->data(), image->size()));
    }
    uint32_t reads = 0;

   private:
    QcomAicBoard& board_;
  };

  Spaces spaces_;
  Firmware firmware_;

 public:
  uint32_t firmware_reads() const { return firmware_.reads; }
};

}  // namespace drivertest
