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

// DisplayPort link training on Radeon (RadeonKmsCore/AmdRadeonDpTrain over hardware::DpLinkTrainer) against
// docs/Hardware/AMD/RadeonKmsCore.md 12.12 "Link training": the source path of step 0 for each display generation and DPEncoderService
// revision, pattern 3 only on DCE5 and later, the DPCD writes and the table calls in their exact order on a made-up sink that needs a
// voltage swing level before its clock recovers and two rounds before it equalizes, the internal DP2 scrambler, the waits, clock
// recovery giving up (and the finish steps still run), a sink that cannot be read, the refusals, and the retrain test.
#include <stdint.h>
#include <stdio.h>
#include <string>
#include <vector>
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonDpTrain.hpp"

using namespace hardware;
using namespace hardware::amd_radeon;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

using Log = std::vector<std::string>;

std::string hex(uint32_t v) {
  char b[16];
  snprintf(b, sizeof(b), "%x", v);
  return b;
}

// A sink: clock recovery once lane 0 is driven at `cr_swing` or more (it asks for that swing until then), equalization after
// `eq_rounds` status reads in pattern 2 or 3. Every DPCD write and every table call goes into one log.
struct Sink final : IDpcdAux, IAmdRadeonDpTables {
  uint8_t dpcd[0x800] = {};
  Log log;
  uint32_t lanes = 4;
  uint8_t cr_swing = 1;
  uint32_t eq_rounds = 2, eq_reads = 0;
  bool readable = true, never_recovers = false, tables_ok = true;
  bool dpcd_read(uint32_t address, ByteView out) override {
    if (!readable || address + out.size() > sizeof(dpcd)) return false;
    if (address <= Dpcd::kLaneStatus && address + out.size() > Dpcd::kLaneStatus) update_status();
    for (uint64_t i = 0; i < out.size(); ++i) out[i] = dpcd[address + i];
    return true;
  }
  bool dpcd_write(uint32_t address, ConstByteView data) override {
    std::string line = "dpcd " + hex(address) + ":";
    for (uint64_t i = 0; i < data.size(); ++i) {
      dpcd[address + i] = data[i];
      line += " " + hex(data[i]);
    }
    log.push_back(line);
    return true;
  }
  bool dig_encoder_command(uint8_t command) override {
    log.push_back("dig " + hex(command));
    return tables_ok;
  }
  bool encoder_service(DpServiceAction action, uint32_t rate, uint32_t n, uint8_t pattern) override {
    const char* names[] = {"start", "pattern", "complete"};
    log.push_back(std::string("service ") + names[static_cast<int>(action)] + " " + std::to_string(rate) + " " + std::to_string(n) + " " +
                  std::to_string(pattern));
    return tables_ok;
  }
  bool transmitter_vsemph(uint8_t lane, uint8_t set) override {
    log.push_back("vsemph " + std::to_string(lane) + " " + hex(set));
    return tables_ok;
  }
  void update_status() {
    const uint8_t pattern = dpcd[Dpcd::kTrainingPatternSet] & 3;
    const uint8_t swing = dpcd[Dpcd::kTrainingLane0Set] & 3;
    const bool cr = !never_recovers && swing >= cr_swing;
    bool eq = false;
    if (pattern >= 2) eq = ++eq_reads > eq_rounds;
    const uint8_t nibble = static_cast<uint8_t>((cr ? 1 : 0) | (eq ? 6 : 0));
    const uint8_t pair = static_cast<uint8_t>(nibble | nibble << 4);
    dpcd[0x202] = pair;
    dpcd[0x203] = lanes > 2 ? pair : 0;
    dpcd[0x204] = eq ? 1 : 0;
    const uint8_t ask = never_recovers ? 3 : cr_swing;   // voltage in bits 1:0 (lane 0) and 5:4 (lane 1), pre-emphasis 1 asked by lane 1
    dpcd[0x206] = static_cast<uint8_t>(ask | ask << 4 | 1 << 6);
    dpcd[0x207] = static_cast<uint8_t>(ask | ask << 4);
  }
};

Dpcd::Capabilities caps(uint8_t revision = 0x12, bool tps3 = false) {
  Dpcd::Capabilities c;
  c.valid = true;
  c.revision = revision;
  c.max_link_rate_code = 0x14;
  c.max_lanes = 4;
  c.tps3 = tps3;
  c.enhanced_framing = true;
  c.max_downspread = true;
  return c;
}

DpTrainRequest request(const AmdRadeonChip& chip, uint32_t lanes = 4, uint32_t rate = 270000, bool tps3 = false) {
  DpTrainRequest r;
  r.chip = &chip;
  r.sink = caps(0x12, tps3);
  r.link = {lanes, rate};
  return r;
}

const AmdRadeonChip kCedar(Family::Cedar, flag::kPcie, 0x68e0), kBarts(Family::Barts, flag::kPcie, 0x6738),
    kRv770(Family::RV770, flag::kPcie, 0x9440), kRs780(Family::RS780, flag::kIgp, 0x9610);

void paths() {
  CHECK(dp_train_path(kCedar, 0) == DpTrainPath::DigEncoder && dp_train_path(kCedar, 1) == DpTrainPath::DigEncoder);
  CHECK(dp_train_path(kRv770, 0) == DpTrainPath::EncoderService && dp_train_path(kRv770, 1) == DpTrainPath::EncoderService);
  CHECK(dp_train_path(kRv770, 2) == DpTrainPath::DigEncoder && dp_train_path(kRs780, 3) == DpTrainPath::DigEncoder);
  CHECK(!dp_use_pattern3(kCedar, true) && dp_use_pattern3(kBarts, true) && !dp_use_pattern3(kBarts, false));
}

void dce4_training() {
  Sink sink;
  FakeDriverTime time;
  const DpLinkTrainer::Outcome out = dp_train_link(request(kCedar, 4, 270000, true), sink, sink, time);
  CHECK(out.trained() && out.lanes == 4 && out.bandwidth_code == 0x0a);
  // Pattern 2 (Cedar is not DCE5, the sink's pattern 3 is not used); swing 1 for clock recovery, the highest pre-emphasis (1) of any
  // lane applied to all.
  CHECK(sink.log == (Log{"dpcd 600: 1", "dpcd 107: 10", "dpcd 101: 84", "dpcd 100: a", "dig 8", "dpcd 102: 0",
                         "dig 9", "dpcd 102: 1", "vsemph 0 0", "dpcd 103: 0 0 0 0",
                         "vsemph 0 9", "dpcd 103: 9 9 9 9",
                         "dig a", "dpcd 102: 2", "vsemph 0 9", "dpcd 103: 9 9 9 9", "vsemph 0 9", "dpcd 103: 9 9 9 9",
                         "dpcd 102: 0", "dig b"}));
  CHECK(out.clock_recovery_reads == 2 && out.channel_eq_reads == 3);
  // Waits: 1 ms after D0, 400 us, two clock-recovery waits of 100 us, three equalization waits of 400 us, 400 us at the end.
  CHECK(time.total_delay_us() == 1000 + 400 + 2 * 100 + 3 * 400 + 400);
}

void dce5_pattern3_and_edp() {
  Sink sink;
  sink.cr_swing = 0;
  sink.eq_rounds = 0;
  FakeDriverTime time;
  DpTrainRequest r = request(kBarts, 2, 540000, true);
  r.panel_mode = DpPanelMode::InternalDp2;
  r.sink.training_read_interval = 2;   // 8 ms waits
  const DpLinkTrainer::Outcome out = dp_train_link(r, sink, sink, time);
  CHECK(out.trained() && out.bandwidth_code == 0x14);
  CHECK(sink.log == (Log{"dpcd 600: 1", "dpcd 107: 10", "dpcd 10a: 1", "dpcd 101: 82", "dpcd 100: 14", "dig 8", "dpcd 102: 0",
                         "dig 9", "dpcd 102: 1", "vsemph 0 0", "dpcd 103: 0 0", "dig 13", "dpcd 102: 3", "dpcd 102: 0", "dig b"}));
  CHECK(time.total_delay_us() == 1000 + 400 + 8000 + 8000 + 400);
}

void encoder_service() {
  Sink sink;
  sink.cr_swing = 0;
  sink.eq_rounds = 0;
  FakeDriverTime time;
  DpTrainRequest r = request(kRv770, 1, 162000);
  r.sink.revision = 0x10;   // DPCD 1.0: no power state
  r.sink.max_downspread = false;
  r.sink.enhanced_framing = false;
  r.service_content_revision = 1;
  const DpLinkTrainer::Outcome out = dp_train_link(r, sink, sink, time);
  CHECK(out.trained());
  CHECK(sink.log == (Log{"dpcd 107: 0", "dpcd 101: 1", "dpcd 100: 6", "service start 162000 1 0", "dpcd 102: 0",
                         "service pattern 162000 1 0", "dpcd 102: 1", "vsemph 0 0", "dpcd 103: 0",
                         "service pattern 162000 1 1", "dpcd 102: 2", "dpcd 102: 0", "service complete 162000 1 0"}));
  // The service path has no pattern 3; the DIG path no pattern 4.
  AmdRadeonDpSource service(sink, time, DpTrainPath::EncoderService, {1, 162000});
  CHECK(!service.set_pattern(3) && !service.set_pattern(0));
  AmdRadeonDpSource dig(sink, time, DpTrainPath::DigEncoder, {1, 162000});
  CHECK(!dig.set_pattern(4) && dig.set_pattern(3) && sink.log.back() == "dig 13");
}

void failures() {
  {
    // The clock never recovers: every lane reaches the maximum swing and training ends; the finish steps still run.
    Sink sink;
    sink.never_recovers = true;
    FakeDriverTime time;
    const DpLinkTrainer::Outcome out = dp_train_link(request(kCedar), sink, sink, time);
    CHECK(out.result == DpLinkTrainer::Result::ClockRecoveryMaxSwing);
    CHECK(sink.log[sink.log.size() - 2] == "dpcd 102: 0" && sink.log.back() == "dig b");
    for (const std::string& line : sink.log) CHECK(line != "dig a");   // no equalization
  }
  {
    // Equalization never finishes: after six adjustments.
    Sink sink;
    sink.eq_rounds = 100;
    FakeDriverTime time;
    const DpLinkTrainer::Outcome out = dp_train_link(request(kCedar), sink, sink, time);
    CHECK(out.result == DpLinkTrainer::Result::ChannelEqualization && out.channel_eq_reads == 7 && sink.log.back() == "dig b");
  }
  {
    Sink sink;
    sink.readable = false;
    FakeDriverTime time;
    CHECK(dp_train_link(request(kCedar), sink, sink, time).result == DpLinkTrainer::Result::StatusRead && sink.log.back() == "dig b");
  }
  {
    Sink sink;
    sink.tables_ok = false;
    FakeDriverTime time;
    CHECK(dp_train_link(request(kCedar), sink, sink, time).result == DpLinkTrainer::Result::SourceStart);
  }
  {
    Sink sink;
    FakeDriverTime time;
    CHECK(dp_train_link(request(kCedar, 0), sink, sink, time).result == DpLinkTrainer::Result::SinkSetup && sink.log.empty());
    DpTrainRequest r = request(kCedar);
    r.chip = nullptr;
    CHECK(dp_train_link(r, sink, sink, time).result == DpLinkTrainer::Result::SinkSetup && sink.log.empty());
  }
}

void retrain() {
  Sink sink;
  sink.cr_swing = 0;
  sink.eq_rounds = 0;
  sink.dpcd[Dpcd::kTrainingPatternSet] = 2;
  CHECK(!dp_needs_retrain(sink, 4));   // equalized
  sink.eq_rounds = 1000;
  sink.eq_reads = 0;
  CHECK(dp_needs_retrain(sink, 4));
  sink.readable = false;
  CHECK(dp_needs_retrain(sink, 1));
}

}  // namespace

int main() {
  paths();
  dce4_training();
  dce5_pattern3_and_edp();
  encoder_service();
  failures();
  retrain();
  if (g_failed != 0) {
    printf("AmdRadeonDpTrainTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdRadeonDpTrainTest: all passed\n");
  return 0;
}
