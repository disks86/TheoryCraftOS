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

// The SMU of one GC 10.3 chip on the firmware unit's PMFW model (FakeAmdFwSmu.hpp, unchanged): the register fake, the setup of
// prepare_smu and an AmdNavi2xSmu, with helpers for the messages sent. Shared by AmdNavi2xSmuTest and AmdNavi2xChipResetTest.
#pragma once
#include <stdlib.h>
#include <functional>
#include <memory>
#include <vector>
#include "FakeAmdFwSmu.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xSmu.hpp"

namespace navi2xtest {

using namespace hardware::amd_navi2x;
namespace fw = hardware::amd_fw;
namespace sw = hardware::amd_fw::swsmu;
using amd_fw_test::FakeAmdFwGpu;
using amd_fw_test::FakeAmdFwSmu;
using amd_fw_test::SentMessage;

inline IpVersion v(uint8_t major, uint8_t minor, uint8_t revision) { return IpVersion{major, minor, revision, 0, 0}; }

class HeapAllocator final : public allocators::IAllocator {
 public:
  void* allocate(uint64_t size) override { return malloc(size ? size : 1); }
  void* allocate_aligned(uint64_t size, uint64_t alignment) override {
    const uint64_t rounded = (size + alignment - 1) / alignment * alignment;
    return aligned_alloc(alignment, rounded ? rounded : alignment);
  }
  void deallocate(void* p) override { free(p); }
};

inline constexpr uint32_t kMp0Seg0 = 0x16000, kMp1Seg0 = 0x16000, kMp1Seg1 = 0x2400000 / 4, kThmSeg0 = 0x16600;

// One GC 10.3 chip's SMU: the firmware fake, the setup and the SMU object.
struct Rig {
  Rig(IpVersion gc, IpVersion mp1, bool apu, uint32_t smu_version = 0x003A4900) {
    gpu.set_segment(fw::Ip::Mp0, 0, kMp0Seg0);
    gpu.set_segment(fw::Ip::Mp1, 0, kMp1Seg0);
    gpu.set_segment(fw::Ip::Mp1, 1, kMp1Seg1);
    gpu.set_segment(fw::Ip::Thm, 0, kThmSeg0);
    // THM 11.0.2 has a layout in the firmware unit: the thermal interrupts of 7.3 step 12 are programmed on the discrete chips.
    status = prepare_smu(gpu, gc, mp1, apu ? v(0, 0, 0) : v(11, 0, 2), apu, false, 0x05C9, &setup);
    if (status != SmuSetupStatus::kOk) return;
    fake = std::make_unique<FakeAmdFwSmu>(gpu, setup.mailbox);
    smu = std::make_unique<AmdNavi2xSmu>(gpu, time, heap, setup);
    gpu.smn[fw::mp1_smn(setup.traits.firmware_flags)] = 1;   // the PMFW runs
    output(sw::Message::GetSmuVersion, [smu_version](uint32_t) { return smu_version; });
  }
  uint32_t number(sw::Message m) const { return sw::kBackends[static_cast<uint32_t>(setup.traits.backend)].messages[static_cast<uint32_t>(m)].number; }
  SentMessage msg(sw::Message m, uint32_t argument) const { return {number(m), argument}; }
  void output(sw::Message m, std::function<uint32_t(uint32_t)> fn) { fake->outputs[number(m)] = std::move(fn); }
  void respond(sw::Message m, uint32_t response) { fake->responses[number(m)] = response; }
  uint32_t count(sw::Message m) const {
    uint32_t n = 0;
    for (const auto& s : fake->sent) n += s.number == number(m);
    return n;
  }
  bool sent_in_order(std::initializer_list<SentMessage> wanted) const {
    size_t at = 0;
    for (const SentMessage& w : wanted) {
      while (at < fake->sent.size() && !(fake->sent[at] == w)) ++at;
      if (at == fake->sent.size()) return false;
      ++at;
    }
    return true;
  }
  uint8_t feature_bit(sw::Feature f) const { return sw::kBackends[static_cast<uint32_t>(setup.traits.backend)].features[static_cast<uint32_t>(f)]; }
  uint8_t clock_id(sw::Clock c) const { return sw::kBackends[static_cast<uint32_t>(setup.traits.backend)].clocks[static_cast<uint32_t>(c)]; }

  FakeAmdFwGpu gpu;
  drivertest::FakeDriverTime time;
  HeapAllocator heap;
  SmuSetup setup;
  SmuSetupStatus status = SmuSetupStatus::kNotNavi2x;
  std::unique_ptr<FakeAmdFwSmu> fake;
  std::unique_ptr<AmdNavi2xSmu> smu;
};

// A driver-interface version the back end accepts.
inline uint32_t accepted_if_version(sw::Backend backend) {
  for (uint32_t version = 0; version < 0x10000; ++version)
    if (fw::check_driver_if_version(backend, version) != fw::IfVersionCheck::Mismatch) return version;
  return 0;
}

// The answers of a PMFW that comes up (Sienna Cichlid layout): an accepted driver-interface version, GFXCLK fine-grained 500-2500 MHz,
// UCLK four levels, SOCCLK's DPM off; and the start inputs (a power-play table of the back end's size, the thermal range -5 to 118 C).
struct SmuPrimed {
  explicit SmuPrimed(Rig& rig) {
    const uint32_t if_version = accepted_if_version(rig.setup.traits.backend);
    rig.output(sw::Message::GetDriverIfVersion, [if_version](uint32_t) { return if_version; });
    uint64_t enabled = 0;
    for (sw::Feature f : {sw::Feature::DpmGfxclk, sw::Feature::DpmUclk}) {
      const uint8_t bit = rig.feature_bit(f);
      enabled |= bit < 64 ? 1ull << bit : 0;   // 0xFF: the back end has no such feature
    }
    rig.output(sw::Message::GetEnabledSmuFeaturesLow, [enabled](uint32_t) { return static_cast<uint32_t>(enabled); });
    rig.output(sw::Message::GetEnabledSmuFeaturesHigh, [enabled](uint32_t) { return static_cast<uint32_t>(enabled >> 32); });
    rig.output(sw::Message::GetEnabledSmuFeatures, [enabled](uint32_t a) { return static_cast<uint32_t>(a ? enabled >> 32 : enabled); });
    const uint32_t gfx = rig.clock_id(sw::Clock::Gfxclk), uclk = rig.clock_id(sw::Clock::Uclk);
    rig.output(sw::Message::GetDpmFreqByIndex, [gfx, uclk](uint32_t a) -> uint32_t {
      const uint32_t clock = a >> 16, level = a & 0xFF;
      if (clock == gfx) return level == 0xFF ? 0x80000002u : level == 0 ? 500 : 2500;
      if (clock == uclk) {
        static const uint32_t kLevels[] = {96, 456, 772, 1000};
        return level == 0xFF ? 4 : level < 4 ? kLevels[level] : 0;
      }
      return 0;
    });
    fw::SmuTableInfo info;
    pp_bytes = 0x4000;
    if (fw::swsmu_table(rig.setup.traits.backend, sw::Table::Pptable, &info) && info.size == fw::SmuTableSize::Fixed) pp_bytes = info.bytes;
    pptable.assign(pp_bytes, 0x5A);
    inputs.config.pptable = ConstByteView(pptable.data(), pptable.size());
    inputs.thermal_known = true;
    inputs.thermal_minimum_c = -5;
    inputs.shutdown_c = 118;
  }
  SmuPrimed(const SmuPrimed&) = delete;
  SmuPrimed& operator=(const SmuPrimed&) = delete;
  std::vector<uint8_t> pptable;
  uint32_t pp_bytes = 0;
  SmuStartInputs inputs;
};

}  // namespace navi2xtest
