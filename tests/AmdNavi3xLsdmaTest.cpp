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

// Host test of LSDMA 6.0.x (Navi3x.md 13.2) against a register model of the engine: the exact write order of a copy and of a fill, the
// 32 MiB pieces, the poll for PIO_IDLE and PIO_FIFO_EMPTY, the timeout, an error bit, a device that reads all ones, the argument and
// configuration checks, memory power gating per version, and four threads copying at once (the model counts any register write that
// arrives while a command is still running).
#include <stdio.h>
#include <atomic>
#include <thread>
#include <vector>
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xLsdma.hpp"
#include "RegisterModel.hpp"

using namespace hardware::amd_navi3x;
namespace amd_core = hardware::amd_core;
using drivertest::FakeDriverTime;
using drivertest::RegisterModel;
namespace ls = hardware::amd_navi3x::reg::lsdma_6_0_0;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

using W = RegisterModel::Write;
constexpr uint32_t kBase = 0x7400;   // LSDMA segment 0 (dwords)
const uint32_t kBases[] = {kBase};
uint64_t at(reg::Reg r) { return (uint64_t{kBase} + r.index) * 4; }
constexpr amd_core::IpVersion v(uint8_t revision) { return amd_core::IpVersion{6, 0, revision, 0, 0}; }

// The engine: a command makes it busy; it reports idle with an empty FIFO after `busy_reads` status reads, with `error` ORed in.
struct Engine {
  RegisterModel mmio{"lsdma", 0x100000};
  FakeDriverTime time;
  std::atomic<int> busy{0};
  std::atomic<int> reads_left{0};
  std::atomic<int> overlaps{0};
  std::atomic<int> commands{0};
  int busy_reads = 3;
  uint32_t error = 0;
  bool never_done = false;

  Engine() {
    for (reg::Reg r : {ls::LsdmaPioSrcAddrLo::kRegister, ls::LsdmaPioSrcAddrHi::kRegister, ls::LsdmaPioDstAddrLo::kRegister,
                       ls::LsdmaPioDstAddrHi::kRegister, ls::LsdmaPioControl::kRegister, ls::LsdmaPioConstfillData::kRegister}) {
      mmio.define(at(r)).on_write([this](uint64_t) { if (busy.load()) ++overlaps; });
    }
    mmio.define(at(ls::LsdmaPioCommand::kRegister)).on_write([this](uint64_t) {
      if (busy.exchange(1)) ++overlaps;
      reads_left = busy_reads;
      ++commands;
    });
    mmio.define(at(ls::LsdmaPioStatus::kRegister)).on_read([this](uint64_t) -> uint64_t {
      if (!busy.load()) return kLsdmaDone;
      if (never_done || --reads_left > 0) return 0x1;   // one command in the FIFO
      busy = 0;
      return kLsdmaDone | error;
    });
  }
};

std::vector<W> piece(uint64_t src, uint64_t dst, uint32_t bytes) {
  return {{at(ls::LsdmaPioSrcAddrLo::kRegister), static_cast<uint32_t>(src)},
          {at(ls::LsdmaPioSrcAddrHi::kRegister), static_cast<uint32_t>(src >> 32)},
          {at(ls::LsdmaPioDstAddrLo::kRegister), static_cast<uint32_t>(dst)},
          {at(ls::LsdmaPioDstAddrHi::kRegister), static_cast<uint32_t>(dst >> 32)},
          {at(ls::LsdmaPioControl::kRegister), 0},
          {at(ls::LsdmaPioCommand::kRegister), bytes}};
}

void test_copy() {
  Engine e;
  AmdNavi3xLsdma lsdma(e.mmio, kBases, v(0), e.time);
  CHECK(lsdma.check() == LsdmaStatus::kOk);
  LsdmaReport report;
  CHECK(lsdma.copy(0x1'2345'6000, 0x80'0000'0000, 0x1000, &report) == LsdmaStatus::kOk);
  CHECK(e.mmio.wrote_exactly(piece(0x1'2345'6000, 0x80'0000'0000, 0x1000)));
  CHECK(report.pieces == 1 && report.bytes_done == 0x1000 && report.last_status == kLsdmaDone);
  CHECK(e.time.total_delay_us() == 2);   // two reads saw it busy, 1 us apart

  // 100 MiB: three 32 MiB pieces and the 4 MiB rest, each started after the previous one finished.
  e.mmio.clear_log();
  const uint64_t mib = 1 << 20;
  CHECK(lsdma.copy(0x10000000, 0x40000000, 100 * mib, &report) == LsdmaStatus::kOk);
  std::vector<W> want;
  for (uint64_t i = 0; i < 3; ++i) {
    const std::vector<W> p = piece(0x10000000 + i * 32 * mib, 0x40000000 + i * 32 * mib, 32 * mib);
    want.insert(want.end(), p.begin(), p.end());
  }
  const std::vector<W> last = piece(0x10000000 + 96 * mib, 0x40000000 + 96 * mib, 4 * mib);
  want.insert(want.end(), last.begin(), last.end());
  CHECK(e.mmio.wrote_exactly(want));
  CHECK(report.pieces == 4 && report.bytes_done == 100 * mib && e.overlaps == 0);

  // A piece that crosses 4 GiB carries into the high halves.
  e.mmio.clear_log();
  CHECK(lsdma.copy(0xFFFFF000, 0x1FFFFF000, 0x2000) == LsdmaStatus::kOk);
  CHECK(e.mmio.wrote_exactly(piece(0xFFFFF000, 0x1FFFFF000, 0x2000)));

  // Nothing to do.
  e.mmio.clear_log();
  CHECK(lsdma.copy(0x1000, 0x2000, 0, &report) == LsdmaStatus::kOk && e.mmio.writes().empty() && report.pieces == 0);
  // A range that wraps the address space is refused before anything is written.
  CHECK(lsdma.copy(0xFFFFFFFFFFFFF000ull, 0x2000, 0x2000) == LsdmaStatus::kBadArgument);
  CHECK(lsdma.copy(0x1000, 0xFFFFFFFFFFFFFFFFull, 2) == LsdmaStatus::kBadArgument);
  CHECK(lsdma.copy(0xFFFFFFFFFFFFF000ull, 0x2000, 0x1000) == LsdmaStatus::kOk);   // ends on the last byte exactly
  CHECK(e.mmio.violations().empty());
}

void test_fill() {
  Engine e;
  AmdNavi3xLsdma lsdma(e.mmio, kBases, v(2), e.time);
  LsdmaReport report;
  CHECK(lsdma.fill(0x2'0000'0000, 0xDEADBEEF, 0x2000004, &report) == LsdmaStatus::kOk);
  const uint32_t kFill = 1u << 31;
  CHECK(e.mmio.wrote_exactly({{at(ls::LsdmaPioConstfillData::kRegister), 0xDEADBEEF},
                              {at(ls::LsdmaPioDstAddrLo::kRegister), 0},
                              {at(ls::LsdmaPioDstAddrHi::kRegister), 2},
                              {at(ls::LsdmaPioControl::kRegister), 0},
                              {at(ls::LsdmaPioCommand::kRegister), kFill | 0x2000000},
                              {at(ls::LsdmaPioDstAddrLo::kRegister), 0x2000000},
                              {at(ls::LsdmaPioDstAddrHi::kRegister), 2},
                              {at(ls::LsdmaPioControl::kRegister), 0},
                              {at(ls::LsdmaPioCommand::kRegister), kFill | 4}}));
  CHECK(report.pieces == 2 && report.bytes_done == 0x2000004);
  // The source registers are never written for a fill.
  CHECK(e.mmio.writes_to(at(ls::LsdmaPioSrcAddrLo::kRegister)).empty());
  CHECK(lsdma.fill(0xFFFFFFFFFFFFFFFCull, 0, 8) == LsdmaStatus::kBadArgument);
}

void test_failures() {
  {
    // The engine never reports idle: the documented usec timeout in 1 us steps.
    Engine e;
    e.never_done = true;
    AmdNavi3xLsdma lsdma(e.mmio, kBases, v(0), e.time);
    LsdmaReport report;
    CHECK(lsdma.copy(0x1000, 0x2000, 3 * kLsdmaMaxPieceBytes, &report) == LsdmaStatus::kTimeout);
    CHECK(e.time.total_delay_us() >= kLsdmaUsecTimeout && e.time.total_delay_us() <= kLsdmaUsecTimeout + 1);
    CHECK(report.pieces == 1 && report.bytes_done == 0 && e.commands == 1);   // nothing more started behind a hung command
  }
  {
    // The second piece ends with a VM hole: the first piece counts, the third is never started.
    Engine e;
    AmdNavi3xLsdma lsdma(e.mmio, kBases, v(0), e.time);
    e.mmio.define(at(ls::LsdmaPioCommand::kRegister)).on_write([&e](uint64_t) {
      e.busy = 1;
      e.reads_left = 1;
      e.error = ++e.commands == 2 ? (1u << 8) : 0;
    });
    LsdmaReport report;
    CHECK(lsdma.copy(0x1000, 0x2000, 3 * kLsdmaMaxPieceBytes, &report) == LsdmaStatus::kFault);
    CHECK(report.pieces == 2 && report.bytes_done == kLsdmaMaxPieceBytes && (report.last_status & (1u << 8)) && e.commands == 2);
  }
  for (uint32_t bit : {9u, 10u, 11u, 15u, 16u, 17u, 18u}) {
    Engine e;
    e.error = 1u << bit;
    AmdNavi3xLsdma lsdma(e.mmio, kBases, v(1), e.time);
    CHECK(lsdma.fill(0x1000, 1, 64) == LsdmaStatus::kFault);
  }
  {
    // A device that fell off the bus reads all ones: "done", but with every error bit.
    Engine e;
    AmdNavi3xLsdma lsdma(e.mmio, kBases, v(0), e.time);
    e.mmio.set_dead(true);
    CHECK(lsdma.copy(0x1000, 0x2000, 0x100) == LsdmaStatus::kFault);
  }
  {
    // Configuration: not 6.0.x, no segment base, a base past the BAR.
    Engine e;
    CHECK(AmdNavi3xLsdma(e.mmio, kBases, amd_core::IpVersion{6, 1, 0, 0, 0}, e.time).check() == LsdmaStatus::kBadConfig);
    CHECK(AmdNavi3xLsdma(e.mmio, kBases, amd_core::IpVersion{7, 0, 0, 0, 0}, e.time).check() == LsdmaStatus::kBadConfig);
    CHECK(AmdNavi3xLsdma(e.mmio, kBases, v(4), e.time).check() == LsdmaStatus::kBadConfig);
    CHECK(AmdNavi3xLsdma(e.mmio, ArrayView<const uint32_t>(), v(0), e.time).check() == LsdmaStatus::kBadConfig);
    const uint32_t far[] = {0x40000 - 0x70};   // the PIO registers lie past 1 MiB
    AmdNavi3xLsdma outside(e.mmio, far, v(0), e.time);
    CHECK(outside.check() == LsdmaStatus::kBadConfig);
    CHECK(outside.copy(0x1000, 0x2000, 4) == LsdmaStatus::kBadConfig && outside.set_memory_power_gating(true) == LsdmaStatus::kBadConfig);
    CHECK(e.mmio.writes().empty());
  }
}

void test_power_gating() {
  for (uint8_t revision = 0; revision <= 3; ++revision) {
    Engine e;
    const uint64_t power = at(ls::LsdmaMemPowerCtrl::kRegister);
    e.mmio.poke(power, 0xF0000001);
    AmdNavi3xLsdma lsdma(e.mmio, kBases, v(revision), e.time);
    const bool has = revision == 0 || revision == 2;
    CHECK(lsdma.has_memory_power_gating() == has);
    if (!has) {
      CHECK(lsdma.set_memory_power_gating(true) == LsdmaStatus::kNotApplicable && e.mmio.writes().empty());
      continue;
    }
    CHECK(lsdma.set_memory_power_gating(false) == LsdmaStatus::kOk);
    CHECK(e.mmio.wrote_exactly({{power, 0xF0000000}, {power, 0xF0000000}}));
    e.mmio.clear_log();
    CHECK(lsdma.set_memory_power_gating(true) == LsdmaStatus::kOk);
    CHECK(e.mmio.wrote_exactly({{power, 0xF0000000}, {power, 0xF0000001}}));
  }
}

void test_threads() {
  Engine e;
  e.busy_reads = 2;
  AmdNavi3xLsdma lsdma(e.mmio, kBases, v(0), e.time);
  std::atomic<int> failures{0};
  std::vector<std::thread> threads;
  for (int t = 0; t < 4; ++t) {
    threads.emplace_back([&, t] {
      for (int i = 0; i < 50; ++i) {
        const uint64_t base = (uint64_t(t) << 32) + uint64_t(i) * 0x10000;
        const LsdmaStatus s = (i & 1) ? lsdma.fill(base, uint32_t(t), 0x3000000) : lsdma.copy(base, base + 0x8000, 0x1000);
        if (s != LsdmaStatus::kOk) ++failures;
      }
    });
  }
  for (std::thread& t : threads) t.join();
  CHECK(failures == 0 && e.overlaps == 0);
  CHECK(e.commands == 4 * (25 + 25 * 2));   // a 48 MiB fill is two pieces
  CHECK(e.mmio.violations().empty());
}

}  // namespace

int main() {
  test_copy();
  test_fill();
  test_failures();
  test_power_gating();
  test_threads();
  if (g_failed) {
    printf("AmdNavi3xLsdmaTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdNavi3xLsdmaTest: all passed\n");
  return 0;
}
