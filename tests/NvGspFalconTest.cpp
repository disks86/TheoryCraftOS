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

// The falcon operations of the GSP boot (GspRm.md 5.1, 7.2, 8.10; Falcon.md 6, 7.1 to 7.5) and the CPU sequencer (GspRm.md 8.10) against
// register models: exact write orders of reset, core select, the RISC-V switch, PIO and DMA loads, the boot ROM registers and boot; every
// poll running out; every sequencer opcode; malformed programs, every truncated prefix and every single-bit flip of a valid program.
#include <stdio.h>
#include <string.h>
#include <vector>
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspFalcon.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspSequencer.hpp"
#include "RegisterModel.hpp"

using namespace hardware::nv_gsp;
using drivertest::FakeDriverTime;
using drivertest::RegisterModel;
using W = RegisterModel::Write;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

using F = NvGspFalconStatus;
constexpr uint32_t G = 0x110000;      // GSP falcon
constexpr uint32_t G2 = 0x111000;     // GSP falcon2 / RISC-V
constexpr uint32_t SEC = 0x840000;    // SEC2
constexpr uint32_t kBoot0Value = 0x172000a1;

struct Rig {
  RegisterModel bar0{"bar0", 16u << 20};
  FakeDriverTime time;
  NvGspFalcon gsp;
  NvGspFalcon sec2;
  explicit Rig(bool ga102) : gsp(bar0, time, G, ga102), sec2(bar0, time, SEC, ga102) {
    bar0.poke(0x000000, kBoot0Value);
    if (ga102) {
      bar0.define(G + 0x0f4).reset_value(1u << 31);    // HWCFG2: reset ready, not scrubbing
      bar0.define(SEC + 0x0f4).reset_value(1u << 31);
    }
  }
  void dump() { bar0.dump_writes(); }
};

void test_reset_turing() {
  Rig rig(false);
  rig.bar0.define(G + 0x048).reset_value(0x7);                // ITFEN
  rig.bar0.define(G + 0x10c).script({0x6, 0x2, 0x6, 0x4});    // DMACTL: scrubbing for a while after each engine reset
  rig.bar0.define(G + 0x040).reset_value(0x1234);
  CHECK(rig.gsp.reset() == F::Ok);
  CHECK(rig.bar0.wrote_exactly({{G + 0x048, 0x4}, {G + 0x014, 0xffffffff}, {G + 0x3c0, 1}, {G + 0x3c0, 0}, {G + 0x3c0, 1}, {G + 0x3c0, 0},
                                {G + 0x040, 0x1234}, {G + 0x084, kBoot0Value}}));
  CHECK(rig.time.total_delay_us() >= 2 * NvGspFalcon::kEngineResetHoldUs);
  // reset_into_riscv is the same reset before GA102.
  Rig again(false);
  CHECK(again.gsp.reset_into_riscv() == F::Ok);
  CHECK_EQ(again.bar0.writes_to(G + 0x3c0).size(), 4);
  CHECK(again.bar0.writes_to(G2 + 0x668).empty());
}

void test_reset_ga102() {
  Rig rig(true);
  // BCR_CTRL: the RISC-V core is selected; writing 0 selects the falcon core and the valid bit comes up.
  rig.bar0.define(G2 + 0x668).reset_value(0x111).on_write([&](uint64_t value) {
    if (value == 0) rig.bar0.poke(G2 + 0x668, 1);
  });
  rig.bar0.define(G + 0x0f4).script({0, 0, 1u << 12, 1u << 12}).reset_value(1u << 31);   // not ready twice, then scrubbing twice
  CHECK(rig.gsp.reset() == F::Ok);
  CHECK(rig.bar0.wrote_exactly({{G2 + 0x668, 0}, {G + 0x048, 0}, {G + 0x014, 0xffffffff}, {G + 0x3c0, 1}, {G + 0x3c0, 0}, {G + 0x3c0, 1},
                                {G + 0x3c0, 0}, {G + 0x040, 0}, {G + 0x084, kBoot0Value}}));
  // Into RISC-V: engine reset, then BCR_CTRL = 0x111.
  rig.bar0.clear_log();
  CHECK(rig.gsp.reset_into_riscv() == F::Ok);
  CHECK(rig.bar0.wrote_exactly({{G + 0x3c0, 1}, {G + 0x3c0, 0}, {G2 + 0x668, 0x111}}));
}

void test_reset_timeouts() {
  {  // Turing scrubbing never ends: 10 ms.
    Rig rig(false);
    rig.bar0.define(G + 0x10c).reset_value(0x6);
    CHECK(rig.gsp.reset() == F::Timeout);
    CHECK(rig.time.total_delay_us() >= NvGspFalcon::kScrubTimeoutUs);
    CHECK(rig.time.total_delay_us() < NvGspFalcon::kScrubTimeoutUs + 200);
    CHECK(rig.bar0.writes_to(G + 0x084).empty());
  }
  {  // GA102 scrubbing never ends: 20 ms (and the reset preparation waited its 150 us without failing).
    Rig rig(true);
    rig.bar0.define(G + 0x0f4).reset_value(1u << 12);
    CHECK(rig.gsp.reset() == F::Timeout);
    CHECK(rig.time.total_delay_us() >= NvGspFalcon::kScrubTimeoutGa102Us + NvGspFalcon::kResetReadyUs);
  }
  {  // Core select never valid: 10 ms.
    Rig rig(true);
    rig.bar0.define(G2 + 0x668).reset_value(0x110);
    CHECK(rig.gsp.reset() == F::Timeout);
    CHECK(rig.time.total_delay_us() >= NvGspFalcon::kCoreSelectUs);
    CHECK(rig.bar0.writes_to(G + 0x3c0).empty());
  }
  {  // Core select locked.
    Rig rig(true);
    rig.bar0.define(G2 + 0x668).reset_value(0xbadf1100);
    CHECK(rig.gsp.reset() == F::Locked);
    CHECK(rig.bar0.writes().empty());
  }
}

void test_pio() {
  Rig rig(false);
  std::vector<uint8_t> code(300);
  for (uint32_t i = 0; i < code.size(); ++i) code[i] = static_cast<uint8_t>(i * 3 + 1);
  CHECK(rig.gsp.load_imem(0x100, 5, ConstByteView(code.data(), code.size()), true) == F::Ok);
  const std::vector<W> writes = rig.bar0.writes();
  CHECK_EQ(writes.size(), 1 + 2 * 65);
  CHECK(writes[0].offset == G + 0x180 && writes[0].value == 0x11000100);
  CHECK(writes[1].offset == G + 0x188 && writes[1].value == 5);
  CHECK(writes[66].offset == G + 0x188 && writes[66].value == 6);
  bool words_right = true;
  for (uint32_t block = 0; block < 2; ++block) {
    for (uint32_t w = 0; w < 64; ++w) {
      const W& write = writes[2 + block * 65 + w];
      uint32_t expected = 0;
      for (uint32_t b = 0; b < 4; ++b) {
        const uint32_t at = block * 256 + w * 4 + b;
        expected |= at < code.size() ? uint32_t{code[at]} << (8 * b) : 0;
      }
      words_right = words_right && write.offset == G + 0x184 && write.value == expected;
    }
  }
  CHECK(words_right);
  rig.bar0.clear_log();
  CHECK(rig.gsp.load_imem(0x180, 0, ConstByteView(code.data(), 4), false) == F::BadArgument);
  CHECK(rig.gsp.load_dmem(0x12, ConstByteView(code.data(), 4)) == F::BadArgument);
  CHECK(rig.bar0.writes().empty());

  const uint8_t data[6] = {0x11, 0x22, 0x33, 0x44, 0x55, 0x66};
  CHECK(rig.gsp.load_dmem(0x10, ConstByteView(data, 6)) == F::Ok);
  CHECK(rig.bar0.wrote_exactly({{G + 0x1c0, 0x01000010}, {G + 0x1c4, 0x44332211}, {G + 0x1c4, 0x6655}}));
  rig.bar0.clear_log();
  rig.bar0.define(G + 0x1c4).script({0x44332211, 0x88776655});
  uint8_t back[6] = {};
  CHECK(rig.gsp.read_dmem(0x10, ByteView(back, 6)) == F::Ok);
  CHECK(memcmp(back, data, 6) == 0);
  CHECK(rig.bar0.wrote_exactly({{G + 0x1c0, 0x02000010}}));
  CHECK(rig.gsp.read_dmem(0x11, ByteView(back, 6)) == F::BadArgument);
}

void test_dma() {
  Rig rig(true);
  rig.bar0.define(G + 0x600).reset_value(0x10002);
  rig.bar0.define(G + 0x624).reset_value(0x1);
  rig.bar0.define(G + 0x118).on_read([](uint64_t v) { return v | 2; });   // idle once started
  CHECK(rig.gsp.dma_load(0x12345600, 0x100, 0, 0x200, true, true) == F::Ok);
  CHECK(rig.bar0.wrote_exactly({{G + 0x624, 0x81}, {G + 0x10c, 0}, {G + 0x600, 0x5}, {G + 0x110, 0x123456}, {G + 0x128, 0},
                                {G + 0x114, 0}, {G + 0x11c, 0x100}, {G + 0x118, 0x614},
                                {G + 0x114, 0x100}, {G + 0x11c, 0x200}, {G + 0x118, 0x614}}));
  rig.bar0.clear_log();
  CHECK(rig.gsp.dma_load(0x10000000000ull, 0, 0x400, 0x100, false, false) == F::Ok);   // DMEM, high address bits in BASE1
  CHECK(rig.bar0.writes_to(G + 0x128).back() == 1);
  CHECK(rig.bar0.writes_to(G + 0x118).back() == 0x600);
  // Bad arguments: nothing written.
  rig.bar0.clear_log();
  CHECK(rig.gsp.dma_load(0x12345680, 0, 0, 0x100, true, true) == F::BadArgument);
  CHECK(rig.gsp.dma_load(0x12345600, 0x10, 0, 0x100, true, true) == F::BadArgument);
  CHECK(rig.gsp.dma_load(0x12345600, 0, 0, 0, true, true) == F::BadArgument);
  CHECK(rig.gsp.dma_load(0x12345600, 0xffffff00, 0, 0x200, true, true) == F::BadArgument);
  CHECK(rig.bar0.writes().empty());
  // A chunk that never completes: 2 s.
  Rig stuck(true);
  stuck.bar0.define(G + 0x118).on_read([](uint64_t v) { return v & ~uint64_t{2}; });
  CHECK(stuck.gsp.dma_load(0x1000, 0, 0, 0x200, true, false) == F::Timeout);
  CHECK(stuck.time.total_delay_us() >= NvGspFalcon::kDmaChunkTimeoutUs);
  CHECK_EQ(stuck.bar0.writes_to(G + 0x118).size(), 1);   // no second chunk after the failure
}

void test_brom_start_boot() {
  Rig rig(true);
  rig.gsp.set_brom(0x2340, 0x400, 0x109);
  CHECK(rig.bar0.wrote_exactly({{G2 + 0x210, 0x2340}, {G2 + 0x19c, 0x400}, {G2 + 0x198, 0x09}, {G2 + 0x180, 1}}));
  rig.bar0.clear_log();
  rig.gsp.start();
  CHECK(rig.bar0.wrote_exactly({{G + 0x100, 2}}));
  rig.bar0.clear_log();
  rig.bar0.poke(G + 0x100, 0x40);   // alias enable
  rig.gsp.start();
  CHECK(rig.bar0.wrote_exactly({{G + 0x130, 2}}));

  Rig boot(false);
  boot.bar0.define(SEC + 0x100).script({0, 0, 0}).on_read([](uint64_t v) { return v | 0x10; });
  boot.bar0.define(SEC + 0x040).on_write([&](uint64_t) {});
  uint32_t m0 = 1, m1 = 1;
  CHECK(boot.sec2.boot(0x1000, 0x2, 0x300, &m0, &m1) == F::Ok);
  CHECK(boot.bar0.wrote_exactly({{SEC + 0x040, 0x1000}, {SEC + 0x044, 0x2}, {SEC + 0x104, 0x300}, {SEC + 0x100, 2}}));
  CHECK_EQ(m0, 0x1000);
  CHECK_EQ(m1, 0x2);
  Rig hang(false);
  CHECK(hang.sec2.boot(0, 0, 0, &m0, nullptr) == F::Timeout);
  CHECK(hang.time.total_delay_us() >= NvGspFalcon::kHaltTimeoutUs);

  // RISC-V state in both layouts.
  Rig tu(false);
  CHECK(!tu.gsp.riscv_active());
  tu.bar0.poke(G2 + 0x240, 1);
  CHECK(tu.gsp.riscv_active());
  CHECK(!tu.gsp.riscv_halted());
  Rig ga(true);
  ga.bar0.poke(G2 + 0x240, 1);
  CHECK(!ga.gsp.riscv_active());
  ga.bar0.poke(G2 + 0x388, 0x80);
  CHECK(ga.gsp.riscv_active());
  ga.bar0.poke(G2 + 0x388, 0x10);
  CHECK(ga.gsp.riscv_halted());
  for (uint32_t s = 0; s <= static_cast<uint32_t>(F::BadArgument); ++s) CHECK(strcmp(nv_gsp_falcon_status_name(static_cast<F>(s)), "unknown") != 0);
}

// --- the sequencer

using Q = NvGspSequencerStatus;

struct Program {
  std::vector<uint32_t> words;
  uint32_t save[8] = {};
  Program& op(NvGspSeqOpcode opcode, std::initializer_list<uint32_t> payload) {
    words.push_back(static_cast<uint32_t>(opcode));
    words.insert(words.end(), payload);
    return *this;
  }
  std::vector<uint8_t> bytes(int32_t buffer_words = -1, int32_t used = -1) const {
    std::vector<uint8_t> out(0x28 + words.size() * 4);
    const uint32_t header[2] = {buffer_words < 0 ? static_cast<uint32_t>(words.size()) : static_cast<uint32_t>(buffer_words),
                                used < 0 ? static_cast<uint32_t>(words.size()) : static_cast<uint32_t>(used)};
    memcpy(out.data(), header, 8);
    memcpy(out.data() + 8, save, 32);
    if (!words.empty()) memcpy(out.data() + 0x28, words.data(), words.size() * 4);
    return out;
  }
};

NvGspSequencerResult run(Rig& rig, const std::vector<uint8_t>& payload, uint64_t libos = 0x123456789000ull, uint32_t app = 0x5a5a) {
  NvGspSequencerContext context;
  context.gsp = &rig.gsp;
  context.sec2 = &rig.sec2;
  context.libos_address = libos;
  context.app_version = app;
  return nv_gsp_run_sequencer(ConstByteView(payload.data(), payload.size()), context, rig.bar0, rig.time);
}

void test_sequencer_registers() {
  Rig rig(false);
  rig.bar0.poke(0x2000, 0xff00ff00);
  rig.bar0.poke(0x3000, 0xabcd);
  rig.bar0.define(0x4000).script({0x0, 0x10}).reset_value(0x13);   // the poll needs two delays
  Program p;
  p.save[7] = 77;
  p.op(NvGspSeqOpcode::RegWrite, {0x1000, 0xdeadbeef})
      .op(NvGspSeqOpcode::RegModify, {0x2000, 0x0000ff00, 0x00000011})
      .op(NvGspSeqOpcode::RegPoll, {0x4000, 0x13, 0x13, 1000, 0xe1})
      .op(NvGspSeqOpcode::DelayUs, {250})
      .op(NvGspSeqOpcode::RegStore, {0x3000, 2});
  const NvGspSequencerResult result = run(rig, p.bytes());
  CHECK(result.status == Q::Ok);
  CHECK_EQ(result.commands, 5);
  CHECK(rig.bar0.wrote_exactly({{0x1000, 0xdeadbeef}, {0x2000, 0xff000011}}));
  CHECK_EQ(result.reg_save_area[2], 0xabcd);
  CHECK_EQ(result.reg_save_area[7], 77);   // the event's values are kept
  CHECK(rig.time.total_delay_us() >= 250 + 2 * kSequencerPollIntervalUs);

  // A poll that runs out reports the command's error value; timeout 0 means 4 s.
  Rig slow(false);
  Program q;
  q.op(NvGspSeqOpcode::RegPoll, {0x4000, 1, 1, 0, 0xbad0001}).op(NvGspSeqOpcode::RegWrite, {0x1000, 1});
  const NvGspSequencerResult timed = run(slow, q.bytes());
  CHECK(timed.status == Q::PollTimeout);
  CHECK_EQ(timed.error, 0xbad0001);
  CHECK(slow.time.total_delay_us() >= kSequencerPollDefaultUs);
  CHECK(slow.time.total_delay_us() < kSequencerPollDefaultUs + 100);
  CHECK(slow.bar0.writes().empty());   // stopped at the failing command
  Rig quick(false);
  Program r;
  r.op(NvGspSeqOpcode::RegPoll, {0x4000, 1, 1, 500, 7});
  CHECK(run(quick, r.bytes()).status == Q::PollTimeout);
  CHECK(quick.time.total_delay_us() < 600);

  // DELAY_US above 4 s is refused before any delay; exactly 4 s is accepted.
  Rig stall(false);
  Program d;
  d.op(NvGspSeqOpcode::DelayUs, {static_cast<uint32_t>(kSequencerMaxDelayUs + 1)}).op(NvGspSeqOpcode::RegWrite, {0x1000, 1});
  CHECK(run(stall, d.bytes()).status == Q::Malformed);
  CHECK_EQ(stall.time.total_delay_us(), 0);
  CHECK(stall.bar0.writes().empty());
  Rig longest(false);
  Program e;
  e.op(NvGspSeqOpcode::DelayUs, {static_cast<uint32_t>(kSequencerMaxDelayUs)});
  CHECK(run(longest, e.bytes()).status == Q::Ok);
  CHECK(longest.time.total_delay_us() >= kSequencerMaxDelayUs);
}

void test_sequencer_core() {
  {  // CORE_RESET, CORE_START (with alias), CORE_WAIT_FOR_HALT on Turing.
    Rig rig(false);
    rig.bar0.define(G + 0x100).reset_value(0x40).script({0x40, 0x40, 0x40}).on_read([](uint64_t v) { return v | 0x10; });
    rig.bar0.define(G + 0x624).reset_value(0x3);
    Program p;
    p.op(NvGspSeqOpcode::CoreReset, {}).op(NvGspSeqOpcode::CoreStart, {}).op(NvGspSeqOpcode::CoreWaitForHalt, {});
    const NvGspSequencerResult result = run(rig, p.bytes());
    CHECK(result.status == Q::Ok);
    CHECK(rig.bar0.wrote_in_order({{G + 0x3c0, 1}, {G + 0x3c0, 0}, {G + 0x084, kBoot0Value}, {G + 0x624, 0x83}, {G + 0x10c, 0}, {G + 0x130, 2}}));
  }
  {  // CORE_WAIT_FOR_HALT runs out after 2 s.
    Rig rig(false);
    rig.bar0.define(G + 0x100).on_read([](uint64_t v) { return v & ~uint64_t{0x10}; });
    Program p;
    p.op(NvGspSeqOpcode::CoreWaitForHalt, {});
    CHECK(run(rig, p.bytes()).status == Q::HaltTimeout);
    CHECK(rig.time.total_delay_us() >= kSequencerHaltUs);
  }
  {  // CORE_RESET whose scrub never ends.
    Rig rig(false);
    rig.bar0.define(G + 0x10c).reset_value(0x6);
    Program p;
    p.op(NvGspSeqOpcode::CoreReset, {});
    CHECK(run(rig, p.bytes()).status == Q::FalconFailed);
  }
}

void test_sequencer_resume() {
  {  // GA102: the full CORE_RESUME.
    Rig rig(true);
    rig.bar0.define(0x1180f8).script({0, 0}).reset_value(1u << 26);   // hand-off after two polls
    rig.bar0.poke(G2 + 0x388, 0x80);                                 // RISC-V active
    Program p;
    p.op(NvGspSeqOpcode::CoreResume, {});
    const NvGspSequencerResult result = run(rig, p.bytes(), 0x0000001234567000ull, 0x77);
    CHECK(result.status == Q::Ok);
    CHECK(rig.bar0.wrote_exactly({{G + 0x3c0, 1}, {G + 0x3c0, 0}, {G2 + 0x668, 0x111}, {G + 0x040, 0x34567000}, {G + 0x044, 0x12},
                                  {SEC + 0x100, 2}, {G + 0x080, 0x77}}));
  }
  {  // Hand-off never signalled: 2 s, OS not written.
    Rig rig(true);
    Program p;
    p.op(NvGspSeqOpcode::CoreResume, {});
    CHECK(run(rig, p.bytes()).status == Q::ResumeHandoff);
    CHECK(rig.time.total_delay_us() >= kSequencerHandoffUs);
    CHECK(rig.bar0.writes_to(G + 0x080).empty());
  }
  {  // The booter reports an error.
    Rig rig(true);
    rig.bar0.poke(0x1180f8, 1u << 26);
    rig.bar0.poke(SEC + 0x040, 0x3f);
    Program p;
    p.op(NvGspSeqOpcode::CoreResume, {});
    const NvGspSequencerResult result = run(rig, p.bytes());
    CHECK(result.status == Q::ResumeBooter);
    CHECK_EQ(result.error, 0x3f);
  }
  {  // RISC-V not active afterwards (Turing layout).
    Rig rig(false);
    rig.bar0.poke(0x1180f8, 1u << 26);
    Program p;
    p.op(NvGspSeqOpcode::CoreResume, {});
    CHECK(run(rig, p.bytes()).status == Q::ResumeNotActive);
    CHECK_EQ(rig.bar0.writes_to(G + 0x080).size(), 1);
  }
}

void test_sequencer_malformed() {
  Rig rig(false);
  Program good;
  good.op(NvGspSeqOpcode::RegWrite, {0x1000, 1});
  CHECK(run(rig, std::vector<uint8_t>(0x27, 0)).status == Q::Malformed);           // shorter than the header
  CHECK(run(rig, good.bytes(2, 3)).status == Q::Malformed);                          // cmdIndex above bufferSizeDWord
  CHECK(run(rig, good.bytes(8, 4)).status == Q::Malformed);                          // cmdIndex past the payload
  CHECK(run(rig, good.bytes(3, 2)).status == Q::Malformed);                          // a command cut short
  CHECK(run(rig, good.bytes(3, 0)).status == Q::Ok);                                 // nothing to do
  const std::vector<std::vector<uint32_t>> bad = {
      {9},                                  // unknown opcode
      {0, 0x1002, 1},                       // unaligned register
      {0, 0x1000000, 1},                    // outside BAR0
      {0, 0xfffffffc, 1},
      {1, 0x1000001, 0, 0},
      {2, 0x2000000, 1, 1, 1, 1},
      {4, 0x1000, 8},                       // save index out of range
      {4, 0x1000000, 0},
  };
  for (const auto& words : bad) {
    Program p;
    p.words = words;
    CHECK(run(rig, p.bytes()).status == Q::Malformed);
  }
  CHECK(rig.bar0.writes().empty());
  NvGspSequencerContext none;
  CHECK(nv_gsp_run_sequencer(ConstByteView(), none, rig.bar0, rig.time).status == Q::Malformed);
  // FMC chips pass no SEC2: register commands run, CORE_RESUME is refused before it touches anything.
  NvGspSequencerContext fmc;
  fmc.gsp = &rig.gsp;
  Program w;
  w.op(NvGspSeqOpcode::RegWrite, {0x2000, 0x77});
  const std::vector<uint8_t> wb = w.bytes();
  CHECK(nv_gsp_run_sequencer(ConstByteView(wb.data(), wb.size()), fmc, rig.bar0, rig.time).status == Q::Ok);
  CHECK(rig.bar0.writes_to(0x2000) == std::vector<uint64_t>({0x77}));
  rig.bar0.clear_log();
  Program resume;
  resume.op(NvGspSeqOpcode::CoreResume, {});
  const std::vector<uint8_t> rb = resume.bytes();
  CHECK(nv_gsp_run_sequencer(ConstByteView(rb.data(), rb.size()), fmc, rig.bar0, rig.time).status == Q::Malformed);
  CHECK(rig.bar0.writes().empty());
  for (uint32_t s = 0; s <= static_cast<uint32_t>(Q::ResumeNotActive); ++s) CHECK(strcmp(nv_gsp_sequencer_status_name(static_cast<Q>(s)), "unknown") != 0);
}

void test_sequencer_fuzz() {
  Program p;
  p.op(NvGspSeqOpcode::RegWrite, {0x1000, 5}).op(NvGspSeqOpcode::RegModify, {0x1000, 1, 2}).op(NvGspSeqOpcode::RegStore, {0x1000, 3}).op(NvGspSeqOpcode::DelayUs, {3});
  const std::vector<uint8_t> valid = p.bytes();
  // Every truncated prefix: never past the buffer; a prefix that cuts the commands is malformed.
  for (size_t length = 0; length < valid.size(); ++length) {
    Rig rig(false);
    std::vector<uint8_t> cut(valid.begin(), valid.begin() + static_cast<long>(length));
    CHECK(run(rig, cut).status == Q::Malformed);
  }
  // Every single-bit flip: whatever it does, it stays inside BAR0 and the buffer, and the model sees no violation.
  uint32_t ok = 0, rejected = 0;
  for (size_t bit = 0; bit < valid.size() * 8; ++bit) {
    Rig rig(bit / 8 % 2 == 0);
    std::vector<uint8_t> flipped = valid;
    flipped[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    const NvGspSequencerResult result = run(rig, flipped);
    (result.status == Q::Ok ? ok : rejected) += 1;
    CHECK(rig.bar0.violations().empty());
    for (const W& write : rig.bar0.writes()) CHECK(write.offset < (16u << 20));
  }
  CHECK(ok > 0 && rejected > 0);
}

}  // namespace

int main() {
  test_reset_turing();
  test_reset_ga102();
  test_reset_timeouts();
  test_pio();
  test_dma();
  test_brom_start_boot();
  test_sequencer_registers();
  test_sequencer_core();
  test_sequencer_resume();
  test_sequencer_malformed();
  test_sequencer_fuzz();
  if (g_failed) {
    printf("NvGspFalconTest: %d failed\n", g_failed);
    return 1;
  }
  printf("NvGspFalconTest: all passed\n");
  return 0;
}
