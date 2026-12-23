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

// COMBIOS scripts (RadeonKmsCore/AmdRadeonCombiosScripts) against docs/Hardware/AMD/RadeonKmsCore.Combios.md sections 4.3, 6 and 8:
// every command of the MMIO, PLL and RAM-reset scripts with the exact register traffic, the bounded waits and their time-outs, the
// memory size from DETECTED_MEM and MEM_CONFIG (with the probe against video memory that wraps), the board-initialisation order and
// its resume quirk, the external TMDS scripts and the built-in SiI 164 sequence, and the failure paths (truncated, malformed, I2C).
#include <stdint.h>
#include <stdio.h>
#include <vector>
#include "FakeAmdRadeonCombios.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonCombiosScripts.hpp"
#include "RegisterModel.hpp"

using namespace hardware;
using namespace hardware::amd_radeon;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

using PllWrite = FakeAmdRadeonPll::Write;

AmdRadeonChip chip(Family family, uint32_t flags = flag::kPci, uint16_t vendor = 0, uint16_t sub = 0) {
  return AmdRadeonChip(family, flags, 0x5144, vendor, sub);
}

constexpr uint8_t kPllInit = 0x46, kMemConfig = 0x48, kAsicInit1 = 0x0c, kAsicInit2 = 0x4e, kDynClk1 = 0x52, kExtTmdsInfo = 0x58,
                  kMiscInfo = 0x5e, kMobileInfo = 0x42;

uint16_t entry(uint32_t command, uint32_t field) { return static_cast<uint16_t>(command << 13 | field); }

// The register writes of a model, without the reads, as {offset, value}.
std::vector<RegisterModel::Write> writes_except(const RegisterModel& mmio, std::vector<uint64_t> skip) {
  std::vector<RegisterModel::Write> out;
  for (const RegisterModel::Write& w : mmio.writes()) {
    bool keep = true;
    for (uint64_t s : skip) keep = keep && w.offset != s;
    if (keep) out.push_back(w);
  }
  return out;
}
bool same(const std::vector<RegisterModel::Write>& a, const std::vector<RegisterModel::Write>& b) {
  if (a.size() != b.size()) return false;
  for (size_t i = 0; i < a.size(); ++i) if (a[i].offset != b[i].offset || a[i].value != b[i].value) return false;
  return true;
}

struct Board {
  explicit Board(Family family, uint32_t flags = flag::kPci, uint16_t vendor = 0, uint16_t sub = 0)
      : mmio("mmio", 0x10000), pll(mmio), access(mmio, chip(family, flags, vendor, sub), time) {}
  FakeDriverTime time;
  RegisterModel mmio;
  FakeAmdRadeonPll pll;
  AmdRadeonRegisterAccess access;
};

void mmio_script() {
  CombiosRomBuilder b;
  const uint32_t s = b.reserve(0x60);
  uint32_t at = s;
  const auto w16 = [&](uint16_t v) { b.put16(at, v); at += 2; };
  const auto w32 = [&](uint32_t v) { b.put32(at, v); at += 4; };
  w16(entry(0, 0x0100)); w32(0x11111111);                  // write
  w16(entry(1, 0x0104)); w32(0x22222222);                  // write (command 1)
  w16(entry(2, 0x0108)); w32(0xffff00ff); w32(0x00003300); // read-modify-write
  w16(entry(3, 0x010c)); w32(0x0000ffff); w32(0x00440000);
  w16(entry(4, 0)); w16(250);                              // 250 us
  w16(entry(5, 8)); w16(10);                               // MC_BUSY of PLL CLK_PWRMGT_CNTL
  w16(entry(5, 9)); w16(7);                                // MC_IDLE of MC_STATUS: never set here
  w16(0);
  Board board(Family::RV250);   // no PLL errata: the only delay is the script's
  board.mmio.poke(0x0108, 0xabcdefab);
  board.mmio.poke(0x010c, 0x12345678);
  board.pll.scripts[0x14] = {0x10000, 0x10000, 0};
  const AmdRadeonCombios rom = b.rom(board.access.chip());
  AmdRadeonCombiosScripts scripts(rom, board.access, nullptr);
  CHECK(scripts.run_mmio(s) == ScriptStatus::Ok);
  CHECK(same(writes_except(board.mmio, {0x0008}), {{0x0100, 0x11111111}, {0x0104, 0x22222222}, {0x0108, 0xabcd33ab}, {0x010c, 0x00445678}}));
  CHECK(board.time.total_delay_us() == 250);
  CHECK(board.mmio.read_count(0x0150) == 7 && scripts.wait_timeouts() == 1);
  CHECK(board.pll.scripts[0x14].empty() && board.pll.reads[0x14] == 0);   // three reads: the last one saw MC_BUSY clear
  CHECK(scripts.run_mmio(0) == ScriptStatus::Absent);

  // Every truncation of the script: Truncated, never a read outside.
  for (uint32_t length = s; length < at; ++length) {
    Board t(Family::RV100);
    const AmdRadeonCombios cut(ConstByteView(b.image.data(), length), CombiosRomBuilder::kHeader, t.access.chip());
    AmdRadeonCombiosScripts run(cut, t.access, nullptr);
    CHECK(run.run_mmio(s) == ScriptStatus::Truncated);
  }
  // Malformed: misaligned register, an undefined command, an undefined wait selector.
  const auto one = [&](uint16_t word, uint32_t operand) {
    CombiosRomBuilder m;
    const uint32_t x = m.reserve(16);
    m.put16(x, word);
    m.put32(x + 2, operand);
    Board t(Family::RV100);
    const AmdRadeonCombios r = m.rom(t.access.chip());
    AmdRadeonCombiosScripts run(r, t.access, nullptr);
    const ScriptStatus status = run.run_mmio(x);
    CHECK(t.mmio.writes().empty() || status == ScriptStatus::Ok);
    return status;
  };
  CHECK(one(entry(0, 0x0102), 1) == ScriptStatus::Malformed);
  CHECK(one(entry(2, 0x0101), 1) == ScriptStatus::Malformed);
  CHECK(one(entry(6, 0x0100), 1) == ScriptStatus::Malformed);
  CHECK(one(entry(7, 0x0100), 1) == ScriptStatus::Malformed);
  CHECK(one(entry(5, 7), 1) == ScriptStatus::Malformed);
}

void pll_script() {
  CombiosRomBuilder b;
  const uint32_t s = b.reserve(0x40);
  b.put(s, {0x02, 0x78, 0x56, 0x34, 0x12,     // write PLL 0x02 = 0x12345678
            0x40 | 0x03, 2, 0x0f, 0xa0,       // PLL 0x03 byte 2: AND 0x0f, OR 0xa0
            0x80 | 1, 0xc0 | 2,               // 150 us, 1 ms
            0x80 | 3, 0x80 | 4, 0x80 | 5, 0});
  Board board(Family::RV250);
  board.pll.regs[0x03] = 0x11ff2233;
  board.pll.scripts[0x14] = {0x10000, 0x0, 0x0, 0x80000, 0x1000000};   // wait 3: 2 reads; wait 4: 2 reads; wait 5: CG_NO1 set
  const AmdRadeonCombios rom = b.rom(board.access.chip());
  AmdRadeonCombiosScripts scripts(rom, board.access, nullptr);
  CHECK(scripts.run_pll(s) == ScriptStatus::Ok);
  CHECK(board.pll.writes == std::vector<PllWrite>({{0x02, 0x12345678}, {0x03, 0x11af2233}, {0x14, 0}}));
  CHECK(board.time.total_delay_us() == 150 + 1000 + 10000 && scripts.wait_timeouts() == 0);
  // Time-outs of waits 3 and 4: 1000 reads each, counted, the script goes on.
  CombiosRomBuilder w;
  const uint32_t ws = w.reserve(8);
  w.put(ws, {0x80 | 3, 0x80 | 4, 0x80 | 5, 0});
  Board t(Family::RV250);
  t.pll.regs[0x14] = 0x10000;   // MC_BUSY stays set, DLL_READY stays clear, CG_NO1 clear
  const AmdRadeonCombios wr = w.rom(t.access.chip());
  AmdRadeonCombiosScripts wrun(wr, t.access, nullptr);
  CHECK(wrun.run_pll(ws) == ScriptStatus::Ok && wrun.wait_timeouts() == 2 && t.pll.reads[0x14] == 2001 && t.pll.writes.empty());
  CHECK(t.time.total_delay_us() == 0);
  // Malformed and truncated.
  const auto run = [](std::vector<uint8_t> bytes) {
    CombiosRomBuilder m;
    const uint32_t x = m.reserve(16);
    m.put(x, bytes);
    Board t2(Family::RV250);
    const AmdRadeonCombios r = m.rom(t2.access.chip());
    AmdRadeonCombiosScripts sc(r, t2.access, nullptr);
    return sc.run_pll(x);
  };
  CHECK(run({0x40 | 3, 4, 0, 0, 0}) == ScriptStatus::Malformed);   // byte position 4
  CHECK(run({0x80 | 6, 0}) == ScriptStatus::Malformed);
  CHECK(run({0xc0 | 0, 0}) == ScriptStatus::Malformed);
  for (uint32_t length = s; length < s + 15; ++length) {
    Board t3(Family::RV250);
    const AmdRadeonCombios cut(ConstByteView(b.image.data(), length), CombiosRomBuilder::kHeader, t3.access.chip());
    AmdRadeonCombiosScripts sc(cut, t3.access, nullptr);
    CHECK(sc.run_pll(s) == ScriptStatus::Truncated);
  }
}

void ram_reset_script() {
  CombiosRomBuilder b;
  const uint32_t s = b.reserve(16);
  b.put(s, {0x0f, 0x23, 0x34, 0x12, 0xff});
  for (Family f : {Family::RV100, Family::R300}) {
    Board board(f);
    board.mmio.define(0x0150).script({0x1, 0x3, 0x7, 0xf});
    board.mmio.poke(0x0158, 0xfedcba98);
    const AmdRadeonCombios rom = b.rom(board.access.chip());
    AmdRadeonCombiosScripts scripts(rom, board.access, nullptr);
    CHECK(scripts.run_ram_reset(s) == ScriptStatus::Ok && scripts.wait_timeouts() == 0);
    CHECK(board.mmio.read_count(0x0150) == (f == Family::R300 ? 4u : 2u));
    // (0xfedcba98 & 0xffff0000) | 0x1234, then (that & 0x6fffffff) | 0x23 << 24.
    CHECK(board.mmio.writes_to(0x0158) == std::vector<uint64_t>({0xfedc1234, 0x6fdc1234 | 0x23000000}));
  }
  Board never(Family::RV100);
  const AmdRadeonCombios rom = b.rom(never.access.chip());
  AmdRadeonCombiosScripts scripts(rom, never.access, nullptr);
  CHECK(scripts.run_ram_reset(s) == ScriptStatus::Ok && scripts.wait_timeouts() == 1 && never.mmio.read_count(0x0150) == 20000);
  for (uint32_t length = s; length < s + 4; ++length) {
    Board t(Family::RV100);
    const AmdRadeonCombios cut(ConstByteView(b.image.data(), length), CombiosRomBuilder::kHeader, t.access.chip());
    AmdRadeonCombiosScripts sc(cut, t.access, nullptr);
    CHECK(sc.run_ram_reset(s) == ScriptStatus::Truncated);
  }
}

void memory_size() {
  uint32_t bytes = 0;
  // DETECTED_MEM (revision below 3): R100 writes MEM_CNTL; R200 does not.
  CombiosRomBuilder d;
  const uint32_t misc = d.table(kMiscInfo, 0x10);
  const uint32_t detected = d.reserve(8);
  d.put8(misc, 1);
  d.put16(misc + 7, detected);
  d.put8(detected, 2);
  d.put32(detected + 1, 0x29);
  d.put16(detected + 5, 64);
  {
    Board board(Family::R100);
    const AmdRadeonCombios rom = d.rom(board.access.chip());
    AmdRadeonCombiosScripts scripts(rom, board.access, nullptr);
    CHECK(scripts.memory_size(&bytes) && bytes == 64u << 20);
    CHECK(same(board.mmio.writes(), {{0x0140, 0x29}, {0x00f8, 64u << 20}}));
  }
  {
    Board board(Family::R200);
    const AmdRadeonCombios rom = d.rom(board.access.chip());
    AmdRadeonCombiosScripts scripts(rom, board.access, nullptr);
    CHECK(scripts.memory_size(&bytes) && bytes == 64u << 20 && same(board.mmio.writes(), {{0x00f8, 64u << 20}}));
  }
  {
    Board board(Family::RV100, flag::kIgp);   // IGP: skipped
    const AmdRadeonCombios rom = d.rom(board.access.chip());
    AmdRadeonCombiosScripts scripts(rom, board.access, nullptr);
    CHECK(!scripts.memory_size(&bytes) && board.mmio.writes().empty());
  }
  d.put16(detected + 5, 0xffff);   // too large for CONFIG_MEMSIZE: nothing written
  {
    Board board(Family::R200);
    const AmdRadeonCombios rom = d.rom(board.access.chip());
    AmdRadeonCombiosScripts scripts(rom, board.access, nullptr);
    CHECK(!scripts.memory_size(&bytes) && board.mmio.writes().empty());
  }

  // MEM_CONFIG revision 0 on an R100: the probe. The board has 32 MiB and its addresses wrap; the first pair claims 64 MiB (32
  // doubled). The companion's probe writes and reads back each MiB in turn, so wrapped memory reads its own write back and the first
  // pair is taken: the probe cannot see aliasing (status file, open gaps).
  CombiosRomBuilder m;
  const uint32_t config = m.table(kMemConfig, 0x10);
  m.put8(config - 1, 0);
  m.put(config, {32, 0x10, 16, 0x11, 0});
  {
    Board board(Family::R100);
    FakeAmdRadeonVram vram(board.mmio, 32);
    board.mmio.poke(0x0140, 0x21);   // RV100_HALF_MODE (bit 3) clear
    const AmdRadeonCombios rom = m.rom(board.access.chip());
    AmdRadeonCombiosScripts scripts(rom, board.access, nullptr);
    CHECK(scripts.memory_size(&bytes) && bytes == 64u << 20);
    CHECK(board.mmio.writes_to(0x0140) == std::vector<uint64_t>({0x1021}));
    CHECK(board.mmio.writes_to(0x00f8) == std::vector<uint64_t>({64u << 20}) && vram.writes == 64);
  }
  // A 0x25 mapping is not doubled, HALF_MODE halves. Rev 0 on R200 reads the size directly; revision 1 doubles it.
  CombiosRomBuilder h;
  const uint32_t hc = h.table(kMemConfig, 0x10);
  h.put(hc, {16, 0x25, 0});
  {
    Board board(Family::RV100);
    FakeAmdRadeonVram vram(board.mmio, 64);
    board.mmio.poke(0x0140, 0x8);   // RV100_HALF_MODE
    const AmdRadeonCombios rom = h.rom(board.access.chip());
    AmdRadeonCombiosScripts scripts(rom, board.access, nullptr);
    CHECK(scripts.memory_size(&bytes) && bytes == 8u << 20 && vram.writes == 8);
    CHECK(board.mmio.writes_to(0x0140) == std::vector<uint64_t>({0x2508}));
  }
  {
    Board board(Family::R200);
    const AmdRadeonCombios rom = h.rom(board.access.chip());
    AmdRadeonCombiosScripts scripts(rom, board.access, nullptr);
    CHECK(scripts.memory_size(&bytes) && bytes == 16u << 20 && same(board.mmio.writes(), {{0x00f8, 16u << 20}}));
  }
  h.put8(hc - 1, 1);
  {
    Board board(Family::R200);
    const AmdRadeonCombios rom = h.rom(board.access.chip());
    AmdRadeonCombiosScripts scripts(rom, board.access, nullptr);
    CHECK(scripts.memory_size(&bytes) && bytes == 32u << 20);
  }
  CHECK([] {
    Board board(Family::R200);
    const CombiosRomBuilder empty;
    const AmdRadeonCombios rom = empty.rom(board.access.chip());
    AmdRadeonCombiosScripts scripts(rom, board.access, nullptr);
    uint32_t b2 = 0;
    return !scripts.memory_size(&b2) && board.mmio.writes().empty();
  }());
}

// Video memory that holds the probe's pattern only where it was written within the board's size: writes beyond it are lost and reads
// beyond it return 0 (no aliasing), so a pair that claims too much fails at its top MiB.
void memory_probe_failure() {
  CombiosRomBuilder m;
  const uint32_t config = m.table(kMemConfig, 0x10);
  m.put8(config - 1, 0);
  m.put(config, {32, 0x10, 16, 0x11, 8, 0x12, 0});
  Board board(Family::R100);
  const uint64_t size = 32ull << 20;
  std::vector<uint32_t> memory(64, 0);   // one word per MiB is enough: the probe touches the start of each MiB
  board.mmio.define(0x0004)
      .on_read([&](uint64_t v) -> uint64_t {
        const uint32_t index = static_cast<uint32_t>(board.mmio.peek(0));
        if ((index & 0x80000000u) == 0) return v;
        const uint64_t address = index & 0x7fffffffu;
        return address < size ? memory[address >> 20] : 0;
      })
      .on_write([&](uint64_t v) {
        const uint32_t index = static_cast<uint32_t>(board.mmio.peek(0));
        if ((index & 0x80000000u) == 0) return;
        const uint64_t address = index & 0x7fffffffu;
        if (address < size) memory[address >> 20] = static_cast<uint32_t>(v);
      });
  const AmdRadeonCombios rom = m.rom(board.access.chip());
  AmdRadeonCombiosScripts scripts(rom, board.access, nullptr);
  uint32_t bytes = 0;
  CHECK(scripts.memory_size(&bytes) && bytes == 32u << 20);
  // First pair: 64 MiB, fails at MiB 63 at once (one write, one read). Second pair: 32 MiB, all 32 verify.
  CHECK(board.mmio.writes_to(0x0140) == std::vector<uint64_t>({0x1000, 0x1100}));
  CHECK(board.mmio.writes_to(0x0000).size() == 2 + 64);   // MM_INDEX before the write and before the read-back
  CHECK(board.mmio.writes_to(0x0000).front() == (0x80000000u | 63u << 20) && board.mmio.writes_to(0x0000).back() == 0x80000000u);
  // No pair fits: nothing written to CONFIG_MEMSIZE.
  CombiosRomBuilder n;
  const uint32_t nc = n.table(kMemConfig, 0x10);
  n.put8(nc - 1, 0);
  n.put(nc, {64, 0x10, 0});
  Board small(Family::R100);
  FakeAmdRadeonVram nothing(small.mmio, 0);
  small.mmio.define(0x0004).on_read([](uint64_t) -> uint64_t { return 0; });
  const AmdRadeonCombios nrom = n.rom(small.access.chip());
  AmdRadeonCombiosScripts nscripts(nrom, small.access, nullptr);
  CHECK(!nscripts.memory_size(&bytes) && small.mmio.writes_to(0x00f8).empty());
}

void board_init() {
  // Every script writes one marker register so the order shows.
  CombiosRomBuilder b;
  const auto mmio_marker = [&](uint8_t p, uint32_t reg) {
    const uint32_t at = p == 0 ? b.reserve(16) : b.table(p, 16);
    b.put16(at, entry(0, reg));
    b.put32(at + 2, 1);
    b.put16(at + 6, 0);
    return at;
  };
  const auto pll_marker = [&](uint8_t p, uint8_t reg) {
    const uint32_t at = b.table(p, 8);
    b.put(at, {reg, 1, 0, 0, 0, 0});
    return at;
  };
  mmio_marker(kAsicInit1, 0x0200);
  pll_marker(kPllInit, 0x01);
  mmio_marker(kAsicInit2, 0x0204);
  const uint32_t misc = b.table(kMiscInfo, 0x10);
  b.put8(misc, 1);
  b.put16(misc + 3, mmio_marker(0, 0x020c));   // ASIC_INIT_3
  b.put16(misc + 5, mmio_marker(0, 0x0208));   // ASIC_INIT_4
  const uint32_t config = b.table(kMemConfig, 0x10);
  b.put8(config - 1, 1);
  b.put(config, {8, 0, 0, 0, 0x2a, 0x34, 0x12, 0xff});   // revision 1: 16 MiB; RAM_RESET past the NUL at +1, then 2 bytes: +4
  pll_marker(kDynClk1, 0x02);
  {
    Board board(Family::R200);
    const AmdRadeonCombios rom = b.rom(board.access.chip());
    CHECK(rom.table(CombiosTable::RamReset) == config + 4);
    AmdRadeonCombiosScripts scripts(rom, board.access, nullptr);
    uint32_t bytes = 0;
    CHECK(scripts.board_init(false, &bytes) == ScriptStatus::Ok && bytes == 16u << 20);
    CHECK(same(writes_except(board.mmio, {0x0008, 0x000c}),
               {{0x0200, 1}, {0x0204, 1}, {0x0208, 1}, {0x0158, 0x1234}, {0x0158, 0x2a001234}, {0x020c, 1}, {0x00f8, 16u << 20}}));
    CHECK(board.pll.writes == std::vector<PllWrite>({{0x01, 1}, {0x02, 1}}));
  }
  {
    Board board(Family::RS480, flag::kIgp);   // IGP: no step 2
    const AmdRadeonCombios rom = b.rom(board.access.chip());
    AmdRadeonCombiosScripts scripts(rom, board.access, nullptr);
    CHECK(scripts.board_init(true) == ScriptStatus::Ok);
    CHECK(same(writes_except(board.mmio, {0x0008, 0x000c}), {{0x0200, 1}, {0x0204, 1}}));
    CHECK(board.pll.writes == std::vector<PllWrite>({{0x01, 1}, {0x02, 1}}));
  }
  // The resume quirk: DYN_CLK_1 skipped on resume of the listed laptops only.
  const struct { Family f; uint16_t vendor, sub; bool hangs; } quirks[] = {
      {Family::RS480, 0x103c, 0x308b, true}, {Family::RS480, 0x103c, 0x30a4, true}, {Family::RS480, 0x103c, 0x30ae, true},
      {Family::RS480, 0x103c, 0x280a, true}, {Family::RS400, 0x1179, 0xff31, true}, {Family::RS480, 0x1179, 0xff31, false},
      {Family::RS400, 0x103c, 0x308b, false}, {Family::RS480, 0x103c, 0x3000, false}};
  for (const auto& q : quirks) {
    CHECK(AmdRadeonCombiosScripts::dyn_clk_hangs_on_resume(chip(q.f, flag::kIgp, q.vendor, q.sub)) == q.hangs);
    Board board(q.f, flag::kIgp, q.vendor, q.sub);
    const AmdRadeonCombios rom = b.rom(board.access.chip());
    AmdRadeonCombiosScripts scripts(rom, board.access, nullptr);
    CHECK(scripts.board_init(true) == ScriptStatus::Ok);
    CHECK(board.pll.writes.size() == (q.hangs ? 1u : 2u));
    Board cold(q.f, flag::kIgp, q.vendor, q.sub);
    AmdRadeonCombiosScripts cold_scripts(rom, cold.access, nullptr);
    CHECK(cold_scripts.board_init(false) == ScriptStatus::Ok && cold.pll.writes.size() == 2);
  }
  // A failing script stops the order there.
  CombiosRomBuilder f = b;
  const uint32_t init2 = static_cast<uint32_t>(f.image[CombiosRomBuilder::kHeader + kAsicInit2] | f.image[CombiosRomBuilder::kHeader + kAsicInit2 + 1] << 8);
  f.put16(init2, entry(7, 0));
  Board board(Family::R200);
  const AmdRadeonCombios rom = f.rom(board.access.chip());
  AmdRadeonCombiosScripts scripts(rom, board.access, nullptr);
  CHECK(scripts.board_init(false) == ScriptStatus::Malformed);
  CHECK(same(writes_except(board.mmio, {0x0008, 0x000c}), {{0x0200, 1}}) && board.pll.writes.size() == 1);
  // No scripts at all: Ok, nothing written.
  Board none(Family::R200);
  const CombiosRomBuilder empty;
  const AmdRadeonCombios erom = empty.rom(none.access.chip());
  AmdRadeonCombiosScripts escripts(erom, none.access, nullptr);
  CHECK(escripts.board_init(false) == ScriptStatus::Ok && none.mmio.writes().empty());
}

void external_tmds() {
  using I2cWrite = FakeAmdRadeonCombiosI2c::Write;
  // Non-IGP: the EXT_TMDS_INFO script from +10, ended by 0xffff.
  CombiosRomBuilder b;
  const uint32_t info = b.table(kExtTmdsInfo, 0x60);
  b.put8(info, 2);
  b.put8(info + 6, 0x70);   // slave 0x38
  b.put8(info + 7, 2);      // DVI line
  uint32_t at = info + 10;
  const auto w16 = [&](uint16_t v) { b.put16(at, v); at += 2; };
  const auto w32 = [&](uint32_t v) { b.put32(at, v); at += 4; };
  w16(entry(0, 0x0300 / 4)); w32(0xaabbccdd);
  w16(entry(2, 0x0304 / 4)); w32(0xffff0000); w32(0x00000077);
  w16(entry(4, 0)); w16(40);
  w16(entry(5, 0x2d)); w32(0xfffffff0); w32(0x5);
  w16(entry(6, 0x08)); b.put8(at++, 0x3b);
  w16(entry(1, 0)); w16(entry(3, 0)); w16(entry(7, 0));   // skipped without data
  w16(0xffff);
  {
    Board board(Family::R300);
    board.mmio.poke(0x0304, 0x12345678);
    board.pll.regs[0x2d] = 0xabc;
    FakeAmdRadeonCombiosI2c i2c;
    const AmdRadeonCombios rom = b.rom(board.access.chip());
    AmdRadeonCombiosScripts scripts(rom, board.access, &i2c);
    const ExternalTmds tmds = rom.external_tmds();
    CHECK(scripts.external_tmds_init(tmds) == ScriptStatus::Ok);
    CHECK(same(writes_except(board.mmio, {0x0008, 0x000c}), {{0x0300, 0xaabbccdd}, {0x0304, 0x12340077}}));
    CHECK(board.pll.writes == std::vector<PllWrite>({{0x2d, 0xab5}}) && board.time.total_delay_us() == 40);
    CHECK(i2c.writes == std::vector<I2cWrite>({{2, 0x38, 0x08, 0x3b}}));
    // I2C failure and no I2C path.
    FakeAmdRadeonCombiosI2c broken;
    broken.fail_after = 0;
    AmdRadeonCombiosScripts failing(rom, board.access, &broken);
    CHECK(failing.external_tmds_init(tmds) == ScriptStatus::I2cFailed);
    AmdRadeonCombiosScripts without(rom, board.access, nullptr);
    CHECK(without.external_tmds_init(tmds) == ScriptStatus::NoI2c);
    CHECK(scripts.external_tmds_init(ExternalTmds{}) == ScriptStatus::Absent);
  }
  // Malformed operands: a PLL register above 0x3f, an I2C register above 0xff.
  CombiosRomBuilder m = b;
  m.put16(info + 10, entry(5, 0x40));
  {
    Board board(Family::R300);
    FakeAmdRadeonCombiosI2c i2c;
    const AmdRadeonCombios rom = m.rom(board.access.chip());
    AmdRadeonCombiosScripts scripts(rom, board.access, &i2c);
    CHECK(scripts.external_tmds_init(rom.external_tmds()) == ScriptStatus::Malformed);
  }
  m.put16(info + 10, entry(6, 0x100));
  {
    Board board(Family::R300);
    FakeAmdRadeonCombiosI2c i2c;
    const AmdRadeonCombios rom = m.rom(board.access.chip());
    AmdRadeonCombiosScripts scripts(rom, board.access, &i2c);
    CHECK(scripts.external_tmds_init(rom.external_tmds()) == ScriptStatus::Malformed && i2c.writes.empty());
  }
  // Truncations of the script: Truncated (no 0xffff), never a read outside.
  for (uint32_t length = info + 10; length < at; ++length) {
    Board board(Family::R300);
    FakeAmdRadeonCombiosI2c i2c;
    const AmdRadeonCombios rom(ConstByteView(b.image.data(), length), CombiosRomBuilder::kHeader, board.access.chip());
    AmdRadeonCombiosScripts scripts(rom, board.access, &i2c);
    ExternalTmds tmds;
    tmds.present = true;
    tmds.slave = 0x38;
    tmds.bus = rom.ddc_bus(DdcLine::Dvi);
    CHECK(scripts.external_tmds_init(tmds) == ScriptStatus::Truncated);
  }

  // IGP: TMDS_POWER_ON (revision above 1), counted entries.
  CombiosRomBuilder g;
  const uint32_t mobile = g.table(kMobileInfo, 0x20);
  const uint32_t power = g.reserve(8), on = g.reserve(0x40);
  g.put16(mobile + 0x17, power);
  g.put16(power + 2, on);
  g.put8(on, 2);
  g.put8(on + 3, 5);
  at = on + 4;
  const auto g16 = [&](uint16_t v) { g.put16(at, v); at += 2; };
  const auto g32 = [&](uint32_t v) { g.put32(at, v); at += 4; };
  g16(entry(0, 0x0310 / 4)); g32(7);
  g16(entry(2, 0x0314 / 4)); g32(0xff); g32(0x100);
  g16(entry(3, 0)); g16(20);
  g16(entry(4, 0)); g16(3);
  g16(entry(6, 0x72)); g.put(at, {0xee, 0x0c, 0x89}); at += 3;
  {
    Board board(Family::RS480, flag::kIgp);
    board.mmio.poke(0x0314, 0x12345678);
    FakeAmdRadeonCombiosI2c i2c;
    const AmdRadeonCombios rom = g.rom(board.access.chip());
    AmdRadeonCombiosScripts scripts(rom, board.access, &i2c);
    const ExternalTmds tmds = rom.external_tmds();
    CHECK(scripts.external_tmds_init(tmds) == ScriptStatus::Ok);
    CHECK(same(writes_except(board.mmio, {0x0008, 0x000c}), {{0x0310, 7}, {0x0314, 0x178}}));
    CHECK(board.time.total_delay_us() == 20 + 3000);
    CHECK(i2c.writes == std::vector<I2cWrite>({{1, 0x39, 0x0c, 0x89}}));
  }
  g.put8(on + 3, 6);   // a sixth entry with command 5, which TMDS_POWER_ON does not define
  g.put16(at, entry(5, 0));
  {
    Board board(Family::RS480, flag::kIgp);
    FakeAmdRadeonCombiosI2c i2c;
    const AmdRadeonCombios rom = g.rom(board.access.chip());
    AmdRadeonCombiosScripts scripts(rom, board.access, &i2c);
    CHECK(scripts.external_tmds_init(rom.external_tmds()) == ScriptStatus::Malformed);
  }
  // Revision 1: the built-in SiI 164 sequence at 0x38 on the MONID bus.
  g.put8(on, 1);
  {
    Board board(Family::RS480, flag::kIgp);
    FakeAmdRadeonCombiosI2c i2c;
    const AmdRadeonCombios rom = g.rom(board.access.chip());
    AmdRadeonCombiosScripts scripts(rom, board.access, &i2c);
    CHECK(scripts.external_tmds_init(rom.external_tmds()) == ScriptStatus::Ok);
    CHECK(i2c.writes == std::vector<I2cWrite>({{1, 0x38, 0x08, 0x30}, {1, 0x38, 0x09, 0x00}, {1, 0x38, 0x0a, 0x90}, {1, 0x38, 0x0c, 0x89},
                                               {1, 0x38, 0x08, 0x3b}}));
    FakeAmdRadeonCombiosI2c broken;
    broken.fail_after = 3;
    AmdRadeonCombiosScripts failing(rom, board.access, &broken);
    CHECK(failing.external_tmds_init(rom.external_tmds()) == ScriptStatus::I2cFailed && broken.writes.size() == 3);
  }
  CHECK(script_status_name(ScriptStatus::I2cFailed)[0] == 'I' && script_status_name(ScriptStatus::Ok)[0] == 'o');
}

// Every single-bit flip of a complete script ROM: an answer, never a read outside the image (ASan) and never an endless loop.
void bit_flips() {
  CombiosRomBuilder b;
  const uint32_t s1 = b.table(kAsicInit1, 0x20);
  b.put16(s1, entry(0, 0x0100)); b.put32(s1 + 2, 1); b.put16(s1 + 6, entry(4, 0)); b.put16(s1 + 8, 5); b.put16(s1 + 10, 0);
  const uint32_t p1 = b.table(kPllInit, 0x10);
  b.put(p1, {0x02, 1, 2, 3, 4, 0x80 | 1, 0});
  const uint32_t info = b.table(kExtTmdsInfo, 0x20);
  b.put8(info + 6, 0x70);
  b.put8(info + 7, 2);
  b.put16(info + 10, entry(6, 0x08)); b.put8(info + 12, 0x30); b.put16(info + 13, 0xffff);
  uint32_t ok = 0;
  for (uint32_t byte = 0x100; byte < 0x260; ++byte) {
    for (uint32_t bit = 0; bit < 8; ++bit) {
      CombiosRomBuilder f = b;
      f.image[byte] ^= static_cast<uint8_t>(1u << bit);
      Board board(Family::R300);
      FakeAmdRadeonCombiosI2c i2c;
      const AmdRadeonCombios rom = f.rom(board.access.chip());
      AmdRadeonCombiosScripts scripts(rom, board.access, &i2c);
      ok += scripts.board_init(false) == ScriptStatus::Ok;
      (void)scripts.external_tmds_init(rom.external_tmds());
    }
  }
  CHECK(ok > 0);
}

}  // namespace

int main() {
  mmio_script();
  pll_script();
  ram_reset_script();
  memory_size();
  memory_probe_failure();
  board_init();
  external_tmds();
  bit_flips();
  if (g_failed != 0) {
    printf("AmdRadeonCombiosScriptsTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdRadeonCombiosScriptsTest: all passed\n");
  return 0;
}
