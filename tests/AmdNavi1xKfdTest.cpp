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

// Host test of the Navi 1x compute (KFD) side of Navi1x.md 17.1 against the unit's register model: the device values of the table, the
// CWSR sizes and the worked examples of 17.1 (Navi 10 with 40 CUs, Navi 14 with 24), the trap-handler registers of a VMID, every write
// of the five debugger sequences, their refusals (nothing written), and four threads running the stall brackets at once.
#include <stdio.h>
#include <thread>
#include <vector>
#include "FakeAmdNavi1xDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xKfd.hpp"

using namespace hardware::amd_navi1x;
using navi1xtest::FakeAmdNavi1xDevice;
using W = drivertest::RegisterModel::Write;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

void test_device_info() {
  const KfdDeviceInfo n10 = kfd_device_info(Chip::kNavi10, 144);
  CHECK(n10.gfx_target_version == 100100 && n10.needs_pci_atomics && !n10.compute_on_vf);
  CHECK(n10.doorbell_bytes == 8 && n10.watch_points == 4 && n10.eop_bytes == 4096);
  CHECK(!kfd_device_info(Chip::kNavi10, 145).needs_pci_atomics);
  CHECK(kfd_device_info(Chip::kNavi12, 0).gfx_target_version == 100101 && kfd_device_info(Chip::kNavi12, 0).compute_on_vf);
  CHECK(kfd_device_info(Chip::kNavi14, 0).gfx_target_version == 100102 && !kfd_device_info(Chip::kNavi14, 0).compute_on_vf);
  CHECK(kfd_device_info(Chip::kCyanSkillfish, 0).gfx_target_version == 100103);
}

void test_cwsr_sizes() {
  // 17.1: Navi 10 with 40 CUs.
  Optional<hardware::amd_core::KfdNodeSizes> n10 = kfd_queue_sizes(Chip::kNavi10, 40);
  CHECK(n10.has_value());
  if (n10.has_value()) {
    CHECK(n10->waves == 1280 && n10->ctl_stack_bytes == 0x4000 && uint64_t{n10->wg_data_bytes} * 40 == 0xD48000);
    CHECK(n10->cwsr_bytes == 0xD4C000 && n10->debug_memory_bytes == 0xA000);
  }
  // Navi 14 with 24 CUs.
  Optional<hardware::amd_core::KfdNodeSizes> n14 = kfd_queue_sizes(Chip::kNavi14, 24);
  CHECK(n14.has_value());
  if (n14.has_value()) {
    CHECK(n14->waves == 768 && n14->ctl_stack_bytes == 0x3000 && uint64_t{n14->wg_data_bytes} * 24 == 0x7F8000);
    CHECK(n14->cwsr_bytes == 0x7FB000 && n14->debug_memory_bytes == 0x6000);
  }
  // The control stack is capped at 0x7000 (a part with many CUs).
  Optional<hardware::amd_core::KfdNodeSizes> big = kfd_queue_sizes(Chip::kNavi10, 80);
  CHECK(big.has_value() && big->ctl_stack_bytes == 0x7000);
  CHECK(!kfd_queue_sizes(Chip::kNavi10, 0).has_value());
  CHECK(!kfd_queue_sizes(Chip::kNavi10, 40, 3000).has_value());
}

void test_trap_handler() {
  FakeAmdNavi1xDevice d;
  for (uint32_t r : {kSqShaderTbaLo, kSqShaderTbaHi, kSqShaderTmaLo, kSqShaderTmaHi}) d.bank_by_vmid(r);
  CHECK(trap_tma(0x7FFF'0000'0000ull) == 0x7FFF'0000'1800ull);
  const uint64_t tba = 0x0000'7FFF'FFFF'E000ull;   // 8 KiB in the 47-bit user half
  CHECK(program_trap_handler(d.gc, 9, tba));
  uint32_t v = 0;
  CHECK(d.vmid_written(kSqShaderTbaLo, 9, &v) && v == static_cast<uint32_t>(tba >> 8));
  CHECK(d.vmid_written(kSqShaderTbaHi, 9, &v) && v == (0x7Fu | kSqShaderTbaHiTrapEn));
  CHECK(d.vmid_written(kSqShaderTmaLo, 9, &v) && v == static_cast<uint32_t>((tba + 0x1800) >> 8));
  CHECK(d.vmid_written(kSqShaderTmaHi, 9, &v) && v == 0x7Fu);
  CHECK(d.bar.peek(reg::gc::kGrbmGfxCntl) == 0);
  // Refusals write nothing.
  const uint64_t before = d.bar.write_count();
  CHECK(!program_trap_handler(d.gc, 0, 0x1000));
  CHECK(!program_trap_handler(d.gc, 16, 0x1000));
  CHECK(!program_trap_handler(d.gc, 1, 0x1800));                       // not page aligned
  CHECK(!program_trap_handler(d.gc, 1, 0x0000'FFFF'FFFF'F000ull));     // the second page lies past 48 bits
  CHECK(!program_trap_handler(d.gc, 1, 0x0001'0000'0000'0000ull));
  CHECK(d.bar.write_count() == before);
}

void test_stall_and_trap() {
  FakeAmdNavi1xDevice d;
  AmdNavi1xDebugger dbgr(d.gc);
  uint64_t from = d.bar.write_count();
  const uint64_t reads = d.bar.read_count(dbg::kSpiGdbgWaveCntl);
  CHECK(dbgr.stall(5, true) == DebugStatus::kOk);
  CHECK(d.bar.wrote_exactly({{dbg::kSpiGdbgWaveCntl, 1u << 6}}, from));
  CHECK(d.bar.read_count(dbg::kSpiGdbgWaveCntl) - reads == 110);
  from = d.bar.write_count();
  CHECK(dbgr.stall(5, false) == DebugStatus::kOk);
  CHECK(d.bar.wrote_exactly({{dbg::kSpiGdbgWaveCntl, 0}}, from));

  from = d.bar.write_count();
  CHECK(dbgr.enable_trap(15, true) == DebugStatus::kOk);
  CHECK(d.bar.wrote_exactly({{dbg::kSpiGdbgWaveCntl, 1u << 16},
                             {dbg::kSpiGdbgTrapConfig, (1u << 15) << 16 | 1u << 15},
                             {dbg::kSpiGdbgTrapData0, 0},
                             {dbg::kSpiGdbgTrapData1, 0},
                             {dbg::kSpiGdbgWaveCntl, 0}},
                            from));
  from = d.bar.write_count();
  CHECK(dbgr.enable_trap(3, false) == DebugStatus::kOk);
  CHECK(d.bar.wrote_exactly({{dbg::kSpiGdbgWaveCntl, 1u << 4}, {dbg::kSpiGdbgTrapMask, 0}, {dbg::kSpiGdbgWaveCntl, 0}}, from));
  from = d.bar.write_count();
  CHECK(dbgr.disable_trap(3) == DebugStatus::kOk);
  CHECK(d.bar.wrote_exactly({{dbg::kSpiGdbgWaveCntl, 1u << 4}, {dbg::kSpiGdbgTrapMask, 0}, {dbg::kSpiGdbgWaveCntl, 0}}, from));

  from = d.bar.write_count();
  CHECK(dbgr.stall(16, true) == DebugStatus::kBadArgument && dbgr.enable_trap(16, true) == DebugStatus::kBadArgument &&
        dbgr.disable_trap(16) == DebugStatus::kBadArgument);
  CHECK(d.bar.write_count() == from);
}

void test_override() {
  FakeAmdNavi1xDevice d;
  AmdNavi1xDebugger dbgr(d.gc);
  // A stall from a launch-mode request is kept: WAVE_CNTL is written back as it was.
  d.bar.poke(dbg::kSpiGdbgWaveCntl, 1u << 3);
  d.bar.poke(dbg::kSpiGdbgTrapMask, 0x101u);   // bits 0 and 8 set
  uint64_t from = d.bar.write_count();
  uint32_t previous = 0;
  CHECK(dbgr.override_exceptions(2, dbg::kOverrideOr, 0x80, 0x80, &previous) == DebugStatus::kOk);
  CHECK(previous == 0x101u);
  CHECK(d.bar.wrote_exactly({{dbg::kSpiGdbgWaveCntl, 1u << 3}, {dbg::kSpiGdbgTrapMask, 0x181u}, {dbg::kSpiGdbgWaveCntl, 1u << 3}}, from));
  // Clearing the watch exception through the request mask keeps the other bits.
  from = d.bar.write_count();
  CHECK(dbgr.override_exceptions(2, dbg::kOverrideOr, 0, 0x80, nullptr) == DebugStatus::kOk);
  CHECK(d.bar.peek(dbg::kSpiGdbgTrapMask) == 0x101u);
  // Replace mode and other exceptions are refused, bad arguments too; nothing is written.
  from = d.bar.write_count();
  CHECK(dbgr.override_exceptions(2, dbg::kOverrideReplace, 0x80, 0x80, nullptr) == DebugStatus::kUnsupported);
  CHECK(dbgr.override_exceptions(2, dbg::kOverrideOr, 0x01, 0x01, nullptr) == DebugStatus::kUnsupported);
  CHECK(dbgr.override_exceptions(2, dbg::kOverrideOr, 0x80, 0x180, nullptr) == DebugStatus::kUnsupported);
  CHECK(dbgr.override_exceptions(2, 2, 0x80, 0x80, nullptr) == DebugStatus::kBadArgument);
  CHECK(dbgr.override_exceptions(16, dbg::kOverrideOr, 0x80, 0x80, nullptr) == DebugStatus::kBadArgument);
  CHECK(d.bar.write_count() == from);
}

void test_launch_mode() {
  FakeAmdNavi1xDevice d;
  AmdNavi1xDebugger dbgr(d.gc);
  uint64_t from = d.bar.write_count();
  CHECK(dbgr.set_launch_mode(7, 2) == DebugStatus::kOk);
  CHECK(d.bar.wrote_exactly({{dbg::kSpiGdbgWaveCntl, 1u << 8}, {dbg::kSpiGdbgWaveCntl2, 1u << 7 | 2u << 16}, {dbg::kSpiGdbgWaveCntl, 0}},
                            from));
  from = d.bar.write_count();
  CHECK(dbgr.set_launch_mode(7, 0) == DebugStatus::kOk);
  CHECK(d.bar.wrote_exactly({{dbg::kSpiGdbgWaveCntl, 1u << 8}, {dbg::kSpiGdbgWaveCntl2, 0}, {dbg::kSpiGdbgWaveCntl, 0}}, from));
  from = d.bar.write_count();
  CHECK(dbgr.set_launch_mode(7, 4) == DebugStatus::kBadArgument && dbgr.set_launch_mode(16, 1) == DebugStatus::kBadArgument);
  CHECK(d.bar.write_count() == from);
}

void test_watch_points() {
  FakeAmdNavi1xDevice d;
  AmdNavi1xDebugger dbgr(d.gc);
  CHECK(AmdNavi1xDebugger::tcp_watch(0, 0) == 4 * (0x1260 + 0x2040) && AmdNavi1xDebugger::sq_watch(3, 2) == 4 * (0x1260 + 0x10D0 + 9 + 2));
  const uint64_t address = 0x0000'1234'5678'9AC0ull, mask = 0x0000'FFFF'FFFF'FFC0ull;
  uint64_t from = d.bar.write_count();
  CHECK(dbgr.set_watch(2, 11, address, mask, 3) == DebugStatus::kOk);
  const uint32_t common = 11u << 24 | 3u << 29;
  const uint32_t tcp = common | (static_cast<uint32_t>(mask >> 7) & 0x7FFFFFu);
  const uint32_t sq = common | (static_cast<uint32_t>(mask >> 6) & 0xFFFFFFu);
  using D = AmdNavi1xDebugger;
  CHECK(d.bar.wrote_exactly({{D::tcp_watch(2, 2), tcp},
                             {D::sq_watch(2, 2), sq},
                             {D::tcp_watch(2, 0), 0x1234u},
                             {D::sq_watch(2, 0), 0x1234u},
                             {D::tcp_watch(2, 1), 0x56789AC0u},
                             {D::sq_watch(2, 1), 0x56789AC0u},
                             {D::tcp_watch(2, 2), tcp | 1u << 31},
                             {D::sq_watch(2, 2), sq | 1u << 31}},
                            from));
  from = d.bar.write_count();
  CHECK(dbgr.clear_watch(2) == DebugStatus::kOk);
  CHECK(d.bar.wrote_exactly({{D::tcp_watch(2, 2), 0}, {D::sq_watch(2, 2), 0}}, from));
  from = d.bar.write_count();
  CHECK(dbgr.set_watch(4, 1, address, mask, 0) == DebugStatus::kBadArgument);
  CHECK(dbgr.set_watch(0, 16, address, mask, 0) == DebugStatus::kBadArgument);
  CHECK(dbgr.set_watch(0, 1, address, mask, 4) == DebugStatus::kBadArgument);
  CHECK(dbgr.set_watch(0, 1, uint64_t{1} << 48, mask, 0) == DebugStatus::kBadArgument);
  CHECK(dbgr.clear_watch(4) == DebugStatus::kBadArgument);
  CHECK(d.bar.write_count() == from);
}

// Four threads run trap brackets on their own VMIDs: every bracket (stall, TRAP_MASK, unstall) stays whole in the write log.
void test_threads() {
  FakeAmdNavi1xDevice d;
  AmdNavi1xDebugger dbgr(d.gc);
  const uint64_t from = d.bar.write_count();
  std::vector<std::thread> threads;
  for (uint32_t t = 0; t < 4; ++t) {
    threads.emplace_back([&dbgr, t] {
      for (int i = 0; i < 50; ++i) {
        if (dbgr.disable_trap(4 + t) != DebugStatus::kOk) return;
      }
    });
  }
  for (std::thread& thread : threads) thread.join();
  const std::vector<W> all = d.bar.writes();
  CHECK(all.size() - from == 4 * 50 * 3);
  bool whole = true;
  for (uint64_t i = from; i + 2 < all.size() && whole; i += 3) {
    const uint64_t stall = all[i].value;
    whole = all[i].offset == dbg::kSpiGdbgWaveCntl && (stall == 1u << 5 || stall == 1u << 6 || stall == 1u << 7 || stall == 1u << 8) &&
            all[i + 1].offset == dbg::kSpiGdbgTrapMask && all[i + 2].offset == dbg::kSpiGdbgWaveCntl && all[i + 2].value == 0;
  }
  CHECK(whole);
  CHECK(d.bar.violations().empty());
}

}  // namespace

int main() {
  test_device_info();
  test_cwsr_sizes();
  test_trap_handler();
  test_stall_and_trap();
  test_override();
  test_launch_mode();
  test_watch_points();
  test_threads();
  if (g_failed != 0) {
    printf("AmdNavi1xKfdTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdNavi1xKfdTest: all passed\n");
  return 0;
}
