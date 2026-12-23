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

// Hang detection, error capture and reset of the Gen3 unit (docs/Hardware/Intel/Gen3.md 14.3, 15.2), with the recovery sequence run
// against register models and the command-streamer model.
#include <stdio.h>
#include <string.h>
#include <string>
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "FakeIntelGen3Ring.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen3/IntelGen3Registers.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen3/IntelGen3Reset.hpp"
#include "RegisterModel.hpp"

using namespace hardware;
using namespace hardware::intel_gen3;
using drivertest::DmaArena;
using drivertest::FakeDriverTime;
using drivertest::FakeIntelGen3Ring;
using drivertest::RegisterModel;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

Chip chip_of(uint16_t id) {
  Chip c;
  if (!identify(id, &c)) printf("no chip %04x\n", id);
  return c;
}

void test_gdrst_915_945() {
  FakeDriverTime time;
  RegisterModel config("config", 256);
  // The device reads bit 1 set while held in reset (after the enable write), clear after 0 is written.
  config.define(reg::kDeviceGdrst).width(1).on_write([&](uint64_t v) { config.poke(reg::kDeviceGdrst, (v & 1) ? 0x03 : 0x00); });
  CHECK(IntelGen3Gdrst::pulse(chip_of(0x2772), config, time) == Status::Ok);
  CHECK(config.wrote_exactly({{reg::kDeviceGdrst, 1}, {reg::kDeviceGdrst, 0}}));
  CHECK(time.total_delay_us() == 100);   // the two 50 us settles; both polls succeed at once
  CHECK(config.violations().empty());
  // Bit 1 never sets: 50 ms, Timeout, and 0 is never written.
  RegisterModel stuck("config", 256);
  stuck.define(reg::kDeviceGdrst).width(1);
  FakeDriverTime t2;
  const uint64_t t0 = t2.now_us();
  CHECK(IntelGen3Gdrst::pulse(chip_of(0x2582), stuck, t2) == Status::Timeout);
  CHECK(t2.now_us() - t0 >= 50 + 50'000 && stuck.writes_to(reg::kDeviceGdrst) == std::vector<uint64_t>{1});
  // Bit 1 never clears.
  RegisterModel held("config", 256);
  held.define(reg::kDeviceGdrst).width(1).on_write([&](uint64_t) { held.poke(reg::kDeviceGdrst, 0x03); });
  CHECK(IntelGen3Gdrst::pulse(chip_of(0x2592), held, time) == Status::Timeout);
  RegisterModel dead("config", 256);
  dead.set_dead(true);
  CHECK(IntelGen3Gdrst::pulse(chip_of(0x2772), dead, time) == Status::Dead);
}

void test_gdrst_g33() {
  FakeDriverTime time;
  RegisterModel config("config", 256);
  config.define(reg::kDeviceGdrst).width(1).self_clearing(1, 3);
  CHECK(IntelGen3Gdrst::pulse(chip_of(0xa011), config, time) == Status::Ok);
  CHECK(config.wrote_exactly({{reg::kDeviceGdrst, 1}}));
  CHECK(time.total_delay_us() == 30);
  RegisterModel stuck("config", 256);
  stuck.define(reg::kDeviceGdrst).width(1);
  CHECK(IntelGen3Gdrst::pulse(chip_of(0x29c2), stuck, time) == Status::Timeout);
  // Gen2: no reset.
  RegisterModel g2("config", 256);
  CHECK(IntelGen3Gdrst::pulse(chip_of(0x2572), g2, time) == Status::Unsupported && g2.write_count() == 0);
}

void test_hang_check() {
  IntelGen3HangCheck check(1'000'000);
  CHECK(!check.sample(0, true, 5, 0x100, 0x40));
  CHECK(!check.sample(500'000, true, 5, 0x100, 0x40));
  CHECK(check.sample(1'000'000, true, 5, 0x100, 0x40));
  // Movement of any of the three restarts the clock.
  CHECK(!check.sample(1'100'000, true, 5, 0x104, 0x40));
  CHECK(!check.sample(2'000'000, true, 5, 0x104, 0x40));
  CHECK(!check.sample(2'050'000, true, 5, 0x104, 0x48));
  CHECK(!check.sample(2'100'000, true, 6, 0x104, 0x48));
  CHECK(check.sample(3'100'000, true, 6, 0x104, 0x48));
  // Nothing outstanding: never hung.
  CHECK(!check.sample(9'000'000, false, 6, 0x104, 0x48));
  CHECK(!check.sample(20'000'000, true, 6, 0x104, 0x48));
}

void test_decodes() {
  const Chip g3 = chip_of(0x2772), g2 = chip_of(0x3582);
  CHECK(std::string(instdone_unit_name(g3, 30)) == "IDCT" && std::string(instdone_unit_name(g3, 9)) == "pixel shader");
  CHECK(instdone_unit_name(g3, 4) == nullptr && instdone_unit_name(g3, 31) == nullptr && instdone_unit_name(g3, 32) == nullptr);
  CHECK(std::string(instdone_unit_name(g2, 26)) == "GMBUS" && std::string(instdone_unit_name(g2, 7)) == "blitter");
  CHECK(instdone_busy_units(g3, 0xffffffff) == 0);
  CHECK(instdone_busy_units(g3, ~(1u << 9) & ~(1u << 4)) == (1u << 9));   // bit 4 is not defined
  CHECK(instdone_busy_units(g2, 0) == 0x07ffffffu);
  CHECK(std::string(pgtbl_er_gen3_name(29)) == "cursor A invalid GTT PTE" && pgtbl_er_gen3_name(2) == nullptr);
  CHECK(std::string(pgtbl_er_gen3_name(19)) == "command streamer invalid GTT");
  const Gen2PageTableError e = decode_gen2_pgtbl_er(0x12345000 | (4u << 3) | 1u);
  CHECK(std::string(e.igt_client) == "render TLB" && std::string(e.i810_client) == "render");
  CHECK(std::string(e.igt_error) == "invalid GTT PTE" && std::string(e.i810_error) == "invalid PTE" && e.i810_address == 0x12345000);
  const Gen2PageTableError f = decode_gen2_pgtbl_er((0xcu << 3) | 7u);
  CHECK(std::string(f.igt_client) == "binner TLB" && std::string(f.i810_client) == "render" && f.i810_error == nullptr);
  CHECK(decode_gen2_pgtbl_er(0).igt_client == nullptr);
}

struct FakeDisplayReset final : IIntelGen3DisplayReset {
  std::vector<std::string>& log;
  bool ok = true;
  explicit FakeDisplayReset(std::vector<std::string>& l) : log(l) {}
  void save() override { log.push_back("display save"); }
  bool restore() override {
    log.push_back("display restore");
    return ok;
  }
};

struct NoOwners final : IIntelGen3FenceOwner {
  bool revoke_fence(uint32_t) override { return true; }
};

struct Machine {
  DmaArena arena;
  FakeDriverTime time;
  RegisterModel mmio{"mmio", 512 * 1024};
  RegisterModel gtt_space{"gtt", 256 * 1024};
  RegisterModel flush_page{"flush", 4096};
  RegisterModel bridge{"bridge", 256};
  RegisterModel config{"config", 256};
  FakeIntelGen3Ring streamer{mmio};
  driver::DmaBuffer ring, status;
  Chip chip;
  IntelGen3ChipsetFlush flush;
  IntelGen3Gtt gtt;
  IntelGen3Engine engine;
  IntelGen3Interrupts irq;
  NoOwners owners;
  IntelGen3Fences fences;
  explicit Machine(uint16_t id)
      : chip(chip_of(id)), flush(chip, mmio, time), gtt(chip, mmio, gtt_space, 0, flush), engine(chip, mmio, time), irq(chip, mmio),
        fences(chip, mmio, owners) {
    mmio.define(reg::kIir).write_one_to_clear();
    config.define(reg::kDeviceGdrst).width(1).self_clearing(1);
    if (!ring.allocate(arena, 16 * 1024, 4096) || !status.allocate(arena, 4096, 4096)) printf("no memory\n");
    streamer.ring = ring.view().cast<uint32_t>().data();
    streamer.ring_bytes = 16 * 1024;
    streamer.status = status.view().data();
    flush.attach(flush_page);
  }
  ArrayView<uint32_t> ring_words() { return ring.view().cast<uint32_t>(); }
  ResetParts parts(IIntelGen3DisplayReset* display) {
    ResetParts p;
    p.chip = &chip;
    p.mmio = &mmio;
    p.bridge = &bridge;
    p.device_config = &config;
    p.time = &time;
    p.engine = &engine;
    p.interrupts = &irq;
    p.gtt = &gtt;
    p.fences = &fences;
    p.display = display;
    p.saved_pgtbl_ctl = 0x2;
    return p;
  }
};

void test_recovery() {
  Machine m(0x29c2);   // G33
  MemoryLayout layout;
  layout.total_entries = layout.mappable_entries = 1024;
  CHECK(m.gtt.initialize(m.arena, layout) == Status::Ok);
  CHECK(m.engine.init(m.ring_words(), 0x100000, m.status.view(), 0x200000) == Status::Ok && m.engine.start() == Status::Ok);
  m.irq.enable();
  uint32_t idx = 0;
  CHECK(m.fences.acquire(7, 0x01000301, &idx) == Status::Ok);
  // Three requests; the GPU hangs in the first (nothing runs).
  m.streamer.execute = false;
  BatchSubmit b;
  b.address = 0x10000;
  b.bytes = 8;
  uint32_t seq = 0;
  for (int i = 0; i < 3; ++i) CHECK(m.engine.submit(b, &seq) == Status::Ok);
  ErrorState state;
  m.mmio.poke(reg::kActhd, 0x10000);
  capture_error_state(m.chip, m.mmio, m.engine, &state);
  CHECK(state.ring_tail == 3 * 504 && state.acthd == 0x10000 && state.fence_count == 16 && state.fences[0] == 0x01000301 && state.seqno == 0);
  // The reset clears the fences and the ring registers.
  m.config.define(reg::kDeviceGdrst).on_write([&](uint64_t) {
    for (uint32_t i = 0; i < 16; ++i) m.mmio.poke(reg::fence(i), 0);
    m.mmio.poke(reg::kRingCtl, 0);
    m.mmio.poke(reg::kRingHead, 0);
    m.mmio.poke(reg::kRingTail, 0);
  });
  std::vector<std::string> log;
  FakeDisplayReset display(log);
  m.streamer.execute = true;
  m.mmio.clear_log();
  CHECK(reset_and_recover(m.parts(&display)) == Status::Ok);
  CHECK(log == (std::vector<std::string>{"display save", "display restore"}));
  CHECK(m.config.writes_to(reg::kDeviceGdrst) == std::vector<uint64_t>{1});
  CHECK(m.mmio.peek(reg::fence(0)) == 0x01000301);
  CHECK(m.mmio.wrote_in_order({{reg::kMiMode, 0x01000100}, {reg::kEmr, 0xffffffff}, {reg::kGfxFlushControl, 0}, {reg::kPgtblCtl, 0x2},
                               {reg::kGfxFlushControl, 0}, {reg::kPgtblEr, 0}, {reg::fence(0), 0x01000301}, {reg::kDState, 0x0b},
                               {reg::kRingCtl, 0x3001}}));
  // The ring resumed after the guilty request: requests 2 and 3 ran.
  CHECK(m.engine.completed() == 3 && m.streamer.batches.size() == 2);
  CHECK(m.mmio.peek(reg::kIer) == 0x8002);
  // A failing display restore is reported.
  display.ok = false;
  CHECK(reset_and_recover(m.parts(&display)) == Status::Invalid);
  ResetParts missing;
  CHECK(reset_and_recover(missing) == Status::BadArgument);
}

void test_skip_guilty_without_record() {
  Machine m(0x2772);
  CHECK(m.engine.init(m.ring_words(), 0x100000, m.status.view(), 0x200000) == Status::Ok && m.engine.start() == Status::Ok);
  CHECK(m.engine.skip_guilty());   // nothing outstanding
  m.streamer.execute = false;
  BatchSubmit b;
  b.address = 0x10000;
  b.bytes = 8;
  uint32_t seq = 0;
  for (int i = 0; i < 2; ++i) CHECK(m.engine.submit(b, &seq) == Status::Ok);
  CHECK(m.engine.skip_guilty() && m.engine.ring().head() == 504);
}

}  // namespace

int main() {
  test_gdrst_915_945();
  test_gdrst_g33();
  test_hang_check();
  test_decodes();
  test_recovery();
  test_skip_guilty_without_record();
  if (g_failed) {
    printf("IntelGen3ResetTest: %d checks failed\n", g_failed);
    return 1;
  }
  printf("IntelGen3ResetTest: all checks passed\n");
  return 0;
}
