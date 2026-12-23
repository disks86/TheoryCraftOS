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

// The Gen7 pcode commands of docs/Hardware/Intel/Gen7IvyBridgeHaswell.md section 6 and the ring frequency table of section 15, over the
// wave 1 mailbox and the GT model's pcode switch: the exact mailbox traffic of each command, the completion codes, the busy mailbox,
// both time-outs (read 500 us + 20 ms, write 250 us + 1 ms), a dead device, and the table values worked out by hand.
#include <stdio.h>
#include <vector>
#include "FakeDriverTime.hpp"
#include "FakeIntelGen7Gt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Pcode.hpp"

using namespace hardware::intel_gen7;
namespace im = hardware::intel_mem;
using im::PcodeStatus;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

Gen7Variant variant(uint16_t device) {
  Gen7Variant v;
  if (!variant_of_device(device, &v)) printf("bad device %04x\n", device);
  return v;
}

struct Rig {
  explicit Rig(uint16_t device) : v(variant(device)), mailbox(gt.regs, time, mem_device(v)), pcode(mailbox, v) { gt.pcode_model(); }
  Gen7Variant v;
  drivertest::FakeDriverTime time;
  drivertest::FakeIntelGen7Gt gt;
  im::IntelMemPcode mailbox;
  IntelGen7Pcode pcode;
};

void test_codes() {
  for (uint32_t code = 0; code < 256; ++code) {
    const PcodeStatus s = gen7_pcode_code(code);
    switch (code) {
      case 0x00: CHECK(s == PcodeStatus::Ok); break;
      case 0x01: CHECK(s == PcodeStatus::IllegalCommand); break;
      case 0x02: CHECK(s == PcodeStatus::FirmwareTimeout); break;
      case 0x03: CHECK(s == PcodeStatus::IllegalData); break;
      case 0x10: CHECK(s == PcodeStatus::MinFrequencyRatioOutOfRange); break;
      default: CHECK(s == PcodeStatus::UnknownError); break;
    }
  }
  CHECK(gen7_pcode_code(0x8000'0100u) == PcodeStatus::Ok);   // only bits 7:0
}

void test_commands() {
  Rig r(0x0416);
  // 0x08: DATA0 the entry, DATA1 0, MAILBOX 0x80000008.
  CHECK(r.pcode.write_min_frequency({0x16, 0x00, 0x1b}) == PcodeStatus::Ok);
  CHECK(r.gt.pcode_log.size() == 1 && r.gt.pcode_log[0].command == 0x08 && r.gt.pcode_log[0].data0 == 0x001b0016u && r.gt.pcode_log[0].data1 == 0);
  CHECK(r.gt.regs.wrote_in_order({{0x138128, 0x001b0016u}, {0x13812c, 0}, {0x138124, 0x80000008u}}));
  // 0x09: the GPU frequency in, the entry out.
  r.gt.pcode_reply = [](uint32_t command, uint32_t data0, uint32_t* r0, uint32_t*) {
    if (command == 0x09) *r0 = data0 | (0x22u << 8) | (0x0cu << 16);
    if (command == 0x0c) *r0 = 0x80000024u;
    if (command == 0x1a) *r0 = 0x00001400u;
  };
  MinFrequencyEntry entry;
  CHECK(r.pcode.read_min_frequency(0x11, &entry) == PcodeStatus::Ok && entry.gpu == 0x11 && entry.ia == 0x22 && entry.ring == 0x0c);
  CHECK(r.gt.pcode_log.back().command == 0x09 && r.gt.pcode_log.back().data0 == 0x11);
  // 0x0c.
  bool supported = false;
  uint8_t max = 0;
  CHECK(r.pcode.read_overclocking(&supported, &max) == PcodeStatus::Ok && supported && max == 0x24);
  r.gt.pcode_reply = [](uint32_t, uint32_t, uint32_t* r0, uint32_t*) { *r0 = 0x24u; };
  CHECK(r.pcode.read_overclocking(&supported, &max) == PcodeStatus::Ok && !supported);
  // 0x1a: DATA0 = 0 in, bits 15:8 out, clamped to [RPn, RP0].
  r.gt.pcode_reply = [](uint32_t, uint32_t, uint32_t* r0, uint32_t*) { *r0 = 0x00001400u; };
  uint8_t rpe = 0;
  CHECK(r.pcode.read_efficient(6, 22, &rpe) == PcodeStatus::Ok && rpe == 0x14 && r.gt.pcode_log.back().data0 == 0);
  CHECK(r.gt.pcode_log.back().command == 0x1a);
  CHECK(r.pcode.read_efficient(0x15, 22, &rpe) == PcodeStatus::Ok && rpe == 0x15);
  CHECK(r.pcode.read_efficient(6, 0x10, &rpe) == PcodeStatus::Ok && rpe == 0x10);
  const size_t calls = r.gt.pcode_log.size();
  CHECK(r.pcode.read_efficient(9, 8, &rpe) == PcodeStatus::IllegalData && r.gt.pcode_log.size() == calls);
  // Ivy Bridge has no command 0x1a; Bay Trail no mailbox at all.
  Rig ivb(0x0162);
  CHECK(ivb.pcode.read_efficient(6, 22, &rpe) == PcodeStatus::Unsupported && ivb.gt.pcode_log.empty());
  Rig byt(0x0f31);
  CHECK(byt.pcode.write_min_frequency({1, 2, 3}) == PcodeStatus::Unsupported);
  CHECK(byt.pcode.read_min_frequency(1, &entry) == PcodeStatus::Unsupported);
  CHECK(byt.pcode.read_overclocking(&supported, &max) == PcodeStatus::Unsupported);
  CHECK(byt.pcode.program_ring_table(1, 2, 4, 3000) == PcodeStatus::Unsupported);
  CHECK(byt.gt.pcode_log.empty() && byt.gt.regs.writes_to(0x138124).empty());
}

void test_failures() {
  {
    Rig r(0x0162);
    r.gt.pcode_error = 0x10;
    CHECK(r.pcode.write_min_frequency({1, 8, 0}) == PcodeStatus::MinFrequencyRatioOutOfRange);
    r.gt.pcode_error = 0x01;
    MinFrequencyEntry entry;
    CHECK(r.pcode.read_min_frequency(1, &entry) == PcodeStatus::IllegalCommand);
    r.gt.pcode_error = 0x02;
    CHECK(r.pcode.write_min_frequency({1, 8, 0}) == PcodeStatus::FirmwareTimeout);
    r.gt.pcode_error = 0x03;
    CHECK(r.pcode.write_min_frequency({1, 8, 0}) == PcodeStatus::IllegalData);
    // Codes of later generations are not Gen7's.
    for (const uint32_t code : {0x04u, 0x06u, 0x11u, 0xffu, 0x05u}) {
      r.gt.pcode_error = code;
      CHECK(r.pcode.write_min_frequency({1, 8, 0}) == PcodeStatus::UnknownError);
    }
  }
  {
    // The mailbox is busy before the command: nothing is written.
    Rig r(0x0416);
    r.gt.regs.poke(0x138124, 0x80000009u);
    CHECK(r.pcode.write_min_frequency({1, 0, 9}) == PcodeStatus::Busy);
    CHECK(r.gt.regs.writes_to(0x138124).empty() && r.gt.regs.writes_to(0x138128).empty());
  }
  {
    // A read that never completes: 500 us busy-polled, then sleeping polls up to 20 ms; the mailbox is left as it is.
    Rig r(0x0416);
    r.gt.pcode_never_done = true;
    uint8_t rpe = 0;
    CHECK(r.pcode.read_efficient(6, 22, &rpe) == PcodeStatus::Timeout);
    CHECK(r.time.total_delay_us() >= 20'500 && r.time.total_delay_us() < 22'000);
    CHECK(r.gt.regs.writes_to(0x138124).size() == 1);
  }
  {
    // A write: 250 us, then up to 1 ms.
    Rig r(0x0162);
    r.gt.pcode_never_done = true;
    CHECK(r.pcode.write_min_frequency({1, 8, 0}) == PcodeStatus::Timeout);
    CHECK(r.time.total_delay_us() >= 1'250 && r.time.total_delay_us() < 2'000);
  }
  {
    // Done after a few polls: fine.
    Rig r(0x0162);
    r.gt.pcode_busy_reads = 5;
    CHECK(r.pcode.write_min_frequency({1, 8, 0}) == PcodeStatus::Ok);
  }
  {
    Rig r(0x0416);
    r.gt.regs.set_dead(true);
    CHECK(r.pcode.write_min_frequency({1, 0, 9}) == PcodeStatus::Dead);
  }
}

void test_ring_table() {
  // Haswell: DCLK 4 (1066 MHz): min_ring = round(32 / 3) = 11; ring = max(11, g x 5 / 4); ia 0.
  const Gen7Variant hsw = variant(0x0416), ivb = variant(0x0162);
  CHECK(ring_frequency_entry(hsw, 6, 22, 4, 0).pack() == (6u | (11u << 16)));
  CHECK(ring_frequency_entry(hsw, 9, 22, 4, 0).pack() == (9u | (11u << 16)));
  CHECK(ring_frequency_entry(hsw, 10, 22, 4, 0).pack() == (10u | (12u << 16)));
  CHECK(ring_frequency_entry(hsw, 22, 22, 4, 0).pack() == (22u | (27u << 16)));
  CHECK(ring_frequency_entry(hsw, 6, 22, 5, 0).ring == 13);   // round(40 / 3) = 13
  CHECK(ring_frequency_entry(hsw, 6, 22, 0x14, 0).ring == 11);   // bits 3:0 only
  // Ivy Bridge: ring 0; ia 800 MHz below 15, else (cpu - (max - g) x 90) / 100 rounded.
  CHECK(ring_frequency_entry(ivb, 14, 22, 0, 3400).pack() == (14u | (8u << 8)));
  CHECK(ring_frequency_entry(ivb, 22, 22, 0, 3400).pack() == (22u | (34u << 8)));
  CHECK(ring_frequency_entry(ivb, 20, 22, 0, 3400).ia == 32);    // 3220 -> 32
  CHECK(ring_frequency_entry(ivb, 19, 22, 0, 3420).ia == 32);    // 3150 -> 32 (round half up: 31.5 -> 32)
  CHECK(ring_frequency_entry(ivb, 15, 255, 0, 1000).ia == 0);    // not positive
  // The whole table, highest first.
  Rig r(0x0416);
  r.gt.regs.poke(0x145e04, 4);
  uint32_t written = 0;
  CHECK(r.pcode.program_ring_table(6, 22, 4, 0, &written) == PcodeStatus::Ok && written == 17);
  CHECK(r.gt.pcode_log.size() == 17);
  for (uint32_t i = 0; i < r.gt.pcode_log.size(); ++i) {
    const uint32_t g = 22 - i;
    CHECK(r.gt.pcode_log[i].command == 0x08 && r.gt.pcode_log[i].data0 == ring_frequency_entry(hsw, g, 22, 4, 0).pack());
  }
  // A failure stops the table.
  Rig f(0x0162);
  f.gt.pcode_error = 0x10;
  CHECK(f.pcode.program_ring_table(6, 22, 0, 3400, &written) == PcodeStatus::MinFrequencyRatioOutOfRange && written == 0);
  CHECK(f.gt.pcode_log.size() == 1);
  CHECK(f.pcode.program_ring_table(7, 6, 0, 3400) == PcodeStatus::IllegalData && f.pcode.program_ring_table(0, 256, 0, 0) == PcodeStatus::IllegalData);
  // One entry when min == max; and g = 0 is included.
  Rig one(0x0162);
  CHECK(one.pcode.program_ring_table(0, 0, 0, 3400, &written) == PcodeStatus::Ok && written == 1 && one.gt.pcode_log[0].data0 == (8u << 8));
}

}  // namespace

int main() {
  test_codes();
  test_commands();
  test_failures();
  test_ring_table();
  if (g_failed) {
    printf("IntelGen7PcodeTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelGen7PcodeTest: all passed\n");
  return 0;
}
