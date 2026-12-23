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

// A swsmu PMFW model for the AMD firmware unit's host tests (docs/Hardware/AMD/FirmwarePspSmu.md section 6.5): it watches the MP1 message
// register of a chip's mailbox, records every message with its first argument, answers with a response (1 unless the test set another for
// that message number) and puts an output into the first argument register (from a per-message function of the argument, 0 by default).
// SwsmuRig puts it together with the GPU fake, the mailbox, the time source and AmdFwSmuControl for one MP1 version.
#pragma once
#include <functional>
#include <map>
#include <memory>
#include <vector>
#include "FakeAmdFwGpu.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwSmu.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwSmuControl.hpp"

namespace amd_fw_test {

struct SentMessage {
  uint32_t number;
  uint32_t argument;
  bool operator==(const SentMessage&) const = default;
};

class FakeAmdFwSmu {
 public:
  FakeAmdFwSmu(FakeAmdFwGpu& gpu, const ResolvedMailbox& mailbox) : gpu_(gpu), mb_(mailbox) {
    gpu_.mmio.define(mb_.message).on_write([this](uint64_t value) { on_message(static_cast<uint32_t>(value)); });
  }

  std::vector<SentMessage> sent;
  std::map<uint32_t, std::function<uint32_t(uint32_t)>> outputs;   // message number -> output for an argument
  std::map<uint32_t, uint32_t> responses;                         // message number -> response (default 1)
  bool answer = true;

 private:
  void on_message(uint32_t number) {
    const uint32_t argument = static_cast<uint32_t>(gpu_.mmio.peek(mb_.arguments[0]));
    sent.push_back({number, argument});
    if (!answer) return;
    const auto out = outputs.find(number);
    gpu_.mmio.poke(mb_.arguments[0], out == outputs.end() ? 0 : out->second(argument));
    const auto response = responses.find(number);
    gpu_.mmio.poke(mb_.response, response == responses.end() ? 1 : response->second);
  }

  FakeAmdFwGpu& gpu_;
  ResolvedMailbox mb_;
};

inline constexpr uint32_t kRigMp1Seg0 = 0x16000, kRigMp1Seg1 = 0x40000, kRigMp1Seg2 = 0x60000, kRigThmSeg0 = 0x16600;

// One MP1 version, wired up: MP1 segments 0 to 2 and THM segment 0 at the bases above.
struct SwsmuRig {
  FakeAmdFwGpu gpu;
  drivertest::FakeDriverTime time;
  SmuTraits traits;
  ResolvedMailbox mailbox;
  std::unique_ptr<FakeAmdFwSmu> fw;
  std::unique_ptr<SwsmuMailbox> smu;
  std::unique_ptr<AmdFwSmuControl> control;
  bool ok = false;

  SwsmuRig(Chip chip, IpVersion mp1, bool apu = false) {
    gpu.set_segment(Ip::Mp1, 0, kRigMp1Seg0);
    gpu.set_segment(Ip::Mp1, 1, kRigMp1Seg1);
    gpu.set_segment(Ip::Mp1, 2, kRigMp1Seg2);
    gpu.set_segment(Ip::Thm, 0, kRigThmSeg0);
    if (!smu_traits(chip, mp1, apu, &traits) || traits.family != SmuFamily::Swsmu) return;
    if (!resolve_mailbox(gpu, traits.mailbox, &mailbox)) return;
    fw = std::make_unique<FakeAmdFwSmu>(gpu, mailbox);
    smu = std::make_unique<SwsmuMailbox>(gpu.mmio, time, mailbox, swsmu::kBackends[static_cast<uint32_t>(traits.backend)], 5000);
    control = std::make_unique<AmdFwSmuControl>(*smu, mp1, traits.backend);
    ok = true;
  }

  // This back end's number of a generic message (kAbsent if it has none).
  uint32_t number(swsmu::Message message) const {
    return swsmu::kBackends[static_cast<uint32_t>(traits.backend)].messages[static_cast<uint32_t>(message)].number;
  }
  SentMessage msg(swsmu::Message message, uint32_t argument) const { return {number(message), argument}; }
  uint8_t feature(swsmu::Feature f) const { return swsmu::kBackends[static_cast<uint32_t>(traits.backend)].features[static_cast<uint32_t>(f)]; }
  uint8_t clock(swsmu::Clock c) const { return swsmu::kBackends[static_cast<uint32_t>(traits.backend)].clocks[static_cast<uint32_t>(c)]; }
  uint8_t workload(swsmu::Workload w) const { return swsmu::kBackends[static_cast<uint32_t>(traits.backend)].workloads[static_cast<uint32_t>(w)]; }
  uint8_t power_source(swsmu::PowerSource s) const {
    return swsmu::kBackends[static_cast<uint32_t>(traits.backend)].power_sources[static_cast<uint32_t>(s)];
  }
  // Answers `message` with `fn(argument)` as its output.
  void output(swsmu::Message message, std::function<uint32_t(uint32_t)> fn) { fw->outputs[number(message)] = std::move(fn); }
  void respond(swsmu::Message message, uint32_t response) { fw->responses[number(message)] = response; }
};

}  // namespace amd_fw_test
