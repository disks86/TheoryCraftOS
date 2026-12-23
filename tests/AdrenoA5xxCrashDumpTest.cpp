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

// Host test of the A5xx state capture (docs/Hardware/Qualcomm/AdrenoA5xx.md 6, 15 "State capture"): the script entry encodings and their
// bounds, the aperture script, the generated range tables, the run sequence with its poll, the SMMU-stall refusal and the timeout, and the
// whole capture (clock gating off around it, the AHB and GPMU values, the aperture data through a crash-dumper model), with allocation and
// mapping failures at every step.
#include <stdio.h>
#include <string.h>
#include "DmaArena.hpp"
#include "FakeAdrenoA5xxCrashDumper.hpp"
#include "FakeAdrenoA5xxGpuMap.hpp"
#include "FakeDriverTime.hpp"
#include "RegisterModel.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxCrashDump.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxHwInit.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxRegisters.hpp"

using namespace hardware;
using namespace hardware::adreno_a5xx;
using drivertest::DmaArena;
using drivertest::FakeAdrenoA5xxCrashDumper;
using drivertest::FakeAdrenoA5xxGpuMap;
using drivertest::FakeDriverTime;
using drivertest::RegisterModel;
using W = RegisterModel::Write;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

constexpr uint64_t kSpace = 0x40000 * 4;

const ChipInfo& chip(ChipKind kind) {
  for (const ChipInfo& c : kChips)
    if (c.kind == kind) return c;
  return kChips[0];
}

W at(uint32_t dword, uint64_t value) { return W{reg::byte(dword), value}; }

uint64_t word(const uint8_t* p, uint32_t index) {
  uint64_t v = 0;
  memcpy(&v, p + index * 8, 8);
  return v;
}

void test_entries() {
  uint8_t storage[64] = {};
  CrashScriptWriter writer(ByteView(storage, sizeof storage));
  CHECK(writer.write_register(0xbc00, 0x3500));
  CHECK(writer.read_registers(0xa000, 0x32, 0x1'0004'0000ull));
  CHECK(writer.end());
  CHECK_EQ(writer.entries(), 3);
  CHECK_EQ(word(storage, 0), 0x3500);
  CHECK_EQ(word(storage, 1), (uint64_t{0xbc00} << 44) | (1u << 21) | 1);
  CHECK_EQ(word(storage, 2), 0x1'0004'0000ull);
  CHECK_EQ(word(storage, 3), (uint64_t{0xa000} << 44) | 0x32);
  CHECK_EQ(word(storage, 4), 0);
  CHECK_EQ(word(storage, 5), 0);
  // Full: the fourth entry fits, the fifth does not and writes nothing.
  CHECK(writer.end());
  CHECK(!writer.end());
  CHECK_EQ(writer.bytes(), 64);
  // Field limits: register above 20 bits, a zero or too large count, an unaligned destination; nothing is written for them.
  uint8_t small[32] = {};
  CrashScriptWriter w2(ByteView(small, sizeof small));
  CHECK(!w2.write_register(0x100000, 1));
  CHECK(w2.write_register(0xFFFFF, 1));
  CHECK(!w2.read_registers(0x10, 0, 0x1000));
  CHECK(!w2.read_registers(0x10, 1u << 21, 0x1000));
  CHECK(!w2.read_registers(0x10, 1, 0x1002));
  CHECK(!w2.read_registers(0x100000, 1, 0x1000));
  CHECK_EQ(w2.entries(), 1);
  CHECK(w2.read_registers(0x10, (1u << 21) - 1, 0x1000));
  CHECK_EQ(word(small, 3), (uint64_t{0x10} << 44) | 0x1FFFFF);
  // An empty script takes nothing.
  CrashScriptWriter w3{ByteView()};
  CHECK(!w3.end());
}

void test_aperture_script() {
  static uint8_t script[(2 * kApertureBlockCount + 1) * 16];
  ApertureLayout layout;
  const uint64_t data = 0x0200'0000;
  CHECK(build_aperture_script(ByteView(script, sizeof script), data, &layout));
  uint64_t offset = 0;
  for (uint32_t i = 0; i < kApertureBlockCount; ++i) {
    CHECK_EQ(word(script, 4 * i + 0), uint64_t{kApertureBlocks[i].type} << 8);
    CHECK_EQ(word(script, 4 * i + 1), (uint64_t{reg::kHlsqDbgReadSel} << 44) | (1u << 21) | 1);
    CHECK_EQ(word(script, 4 * i + 2), data + offset);
    CHECK_EQ(word(script, 4 * i + 3), (uint64_t{reg::kHlsqDbgAhbReadAperture} << 44) | kApertureBlocks[i].count);
    CHECK_EQ(layout.offset[i], offset);
    offset += kApertureBlocks[i].count * 4;
  }
  CHECK_EQ(word(script, 4 * kApertureBlockCount), 0);
  CHECK_EQ(word(script, 4 * kApertureBlockCount + 1), 0);
  CHECK_EQ(layout.data_bytes, uint64_t{kApertureDumpDwords} * 4);
  // Every shorter script buffer is refused.
  for (uint64_t n = 0; n < sizeof script; n += 8) CHECK(!build_aperture_script(ByteView(script, n), data, nullptr));
  // The data area must stay inside 1 MiB - 256 KiB.
  CHECK(layout.data_bytes <= crash::kBufferBytes - crash::kDataOffset);
  CHECK(sizeof script <= crash::kDataOffset);
}

void test_tables() {
  // Section 15: the first and the last aperture blocks.
  CHECK_EQ(kApertureBlocks[0].type, 0x35);
  CHECK_EQ(kApertureBlocks[0].first_register, 0x0e00);
  CHECK_EQ(kApertureBlocks[0].count, 0x32);
  CHECK_EQ(kApertureBlocks[14].type, 0x37);
  CHECK_EQ(kApertureBlocks[14].count, 0x80);
  uint32_t sum = 0;
  for (const ApertureBlock& b : kApertureBlocks) sum += b.count;
  CHECK_EQ(sum, kApertureDumpDwords);
  // Ranges are ordered within a block and inclusive; the 3D context 1 ranges are those of context 0 plus 0x800.
  uint32_t total = 0, ctx0 = 0, ctx1 = 0;
  for (const RegisterRange& r : kAhbDumpRanges) {
    CHECK(r.last >= r.first);
    total += r.last - r.first + 1;
    ctx0 += r.first >= 0xe000 && r.last < 0xe800;
    ctx1 += r.first >= 0xe800 && r.last < 0xf000;
  }
  CHECK_EQ(total, kAhbDumpDwords);
  CHECK_EQ(ctx0, 22);
  CHECK_EQ(ctx0, ctx1);
  for (uint32_t i = 0; i < sizeof(kAhbDumpRanges) / sizeof(kAhbDumpRanges[0]); ++i) {
    const RegisterRange& r = kAhbDumpRanges[i];
    if (r.first >= 0xe800 && r.last < 0xf000) {
      const RegisterRange& c0 = kAhbDumpRanges[i - ctx0];
      CHECK_EQ(c0.first + 0x800, r.first);
      CHECK_EQ(c0.last + 0x800, r.last);
    }
  }
  CHECK_EQ(kAhbDumpRanges[0].first, 0x0000);
  CHECK_EQ(kAhbDumpRanges[0].last, 0x0002);
  // GPMU: 0xA800, 0xA820-0xA828, 0xA840-0xA87D, 0xA880-0xA88D, 0xA890-0xA8A3, 0xA8D0-0xA8D8, 0xA8E0-0xA8F5, 0xAC60.
  CHECK_EQ(kGpmuDumpDwords, 1 + 9 + 0x3e + 14 + 20 + 9 + 22 + 1);
  CHECK_EQ(kGpmuDumpRanges[7].first, 0xac60);
  CHECK_EQ(ahb_dump_dwords(chip(ChipKind::A505)), kAhbDumpDwords);
  CHECK_EQ(ahb_dump_dwords(chip(ChipKind::A540)), kAhbDumpDwords + kGpmuDumpDwords);
  // Value index to register.
  CHECK_EQ(ahb_dump_register(chip(ChipKind::A505), 0), 0x0000);
  CHECK_EQ(ahb_dump_register(chip(ChipKind::A505), 3), 0x0004);   // after 0x0000-0x0002
  CHECK_EQ(ahb_dump_register(chip(ChipKind::A505), kAhbDumpDwords - 1), 0xecf0);
  CHECK_EQ(ahb_dump_register(chip(ChipKind::A505), kAhbDumpDwords), kNoDumpRegister);
  CHECK_EQ(ahb_dump_register(chip(ChipKind::A530), kAhbDumpDwords), 0xa800);
  CHECK_EQ(ahb_dump_register(chip(ChipKind::A530), kAhbDumpDwords + kGpmuDumpDwords - 1), 0xac60);
  CHECK_EQ(ahb_dump_register(chip(ChipKind::A530), kAhbDumpDwords + kGpmuDumpDwords), kNoDumpRegister);
}

void test_run() {
  {
    RegisterModel gpu("gpu", kSpace);
    FakeDriverTime time;
    gpu.define(reg::byte(reg::kCpCrashDumpCntl)).script({0, 0, 1u << 2});
    CHECK(run_crash_script(gpu, time, 0x1'2345'6000ull) == DumpStatus::Ok);
    CHECK(gpu.wrote_exactly({at(reg::kCpCrashScriptBaseLo, 0x2345'6000), at(reg::kCpCrashScriptBaseHi, 0x1), at(reg::kCpCrashDumpCntl, 1)}));
    CHECK_EQ(time.total_delay_us(), 2 * crash::kPollUs);   // polled every 100 us
  }
  {
    // A GPU stalled on an SMMU fault: nothing is written.
    RegisterModel gpu("gpu", kSpace);
    FakeDriverTime time;
    gpu.poke(reg::byte(reg::kRbbmStatus3), crash::kStatus3SmmuStall);
    CHECK(run_crash_script(gpu, time, 0x1000) == DumpStatus::SmmuStalled);
    CHECK_EQ(gpu.write_count(), 0);
  }
  {
    // Bit 2 never comes: 10 ms, then Timeout.
    RegisterModel gpu("gpu", kSpace);
    FakeDriverTime time;
    CHECK(run_crash_script(gpu, time, 0x1000) == DumpStatus::Timeout);
    CHECK(time.total_delay_us() >= crash::kTimeoutUs);
    CHECK(time.total_delay_us() <= crash::kTimeoutUs + crash::kPollUs);
  }
  {
    // A dead GPU reads all-ones: RBBM_STATUS3 bit 24 reads set, so the script is never started.
    RegisterModel gpu("gpu", kSpace);
    FakeDriverTime time;
    gpu.set_dead(true);
    CHECK(run_crash_script(gpu, time, 0x1000) == DumpStatus::SmmuStalled);
  }
  CHECK(dump_status_name(DumpStatus::Timeout)[0] != 0);
}

void check_capture(ChipKind kind, bool stalled) {
  const ChipInfo& c = chip(kind);
  DmaArena arena;
  FakeAdrenoA5xxGpuMap map;
  RegisterModel gpu("gpu", kSpace);
  FakeDriverTime time;
  FakeAdrenoA5xxCrashDumper model(gpu, map);
  // Distinctive values in the ranges the CPU reads.
  gpu.poke(reg::byte(0x0001), 0x11111111);
  gpu.poke(reg::byte(0x0b78), 0xfeed0001);
  gpu.poke(reg::byte(0xe405), 0x0e405e40);
  gpu.poke(reg::byte(0xa8e0), 0xBABEFACE);
  if (stalled) gpu.poke(reg::byte(reg::kRbbmStatus3), crash::kStatus3SmmuStall);

  AdrenoA5xxCrashDumper dumper;
  CHECK(dumper.prepare(arena, map));
  CHECK(dumper.prepared());
  CHECK_EQ(map.live(), 1);
  CHECK(map.mapping_at(dumper.script_address()) != nullptr && map.mapping_at(dumper.script_address())->bytes == crash::kBufferBytes);
  CHECK(dumper.prepare(arena, map));   // a second call keeps the buffer
  CHECK_EQ(map.live(), 1);

  static uint32_t values[kAhbDumpDwords + kGpmuDumpDwords];
  memset(values, 0, sizeof values);
  // Too small a buffer: nothing happens.
  const AdrenoA5xxCrashDumper::Capture refused = dumper.capture(gpu, c, time, ArrayView<uint32_t>(values, ahb_dump_dwords(c) - 1));
  CHECK(refused.script == DumpStatus::TooSmall);
  CHECK_EQ(gpu.write_count(), 0);

  const AdrenoA5xxCrashDumper::Capture got = dumper.capture(gpu, c, time, ArrayView<uint32_t>(values, sizeof values / 4));
  CHECK_EQ(got.ahb_dwords, ahb_dump_dwords(c));
  for (uint32_t i = 0; i < got.ahb_dwords; ++i) {
    const uint32_t r = ahb_dump_register(c, i);
    if (r == 0x0001) CHECK_EQ(values[i], 0x11111111);
    if (r == 0x0b78) CHECK_EQ(values[i], 0xfeed0001);
    if (r == 0xe405) CHECK_EQ(values[i], 0x0e405e40);
    if (r == 0xa8e0) CHECK_EQ(values[i], 0xBABEFACE);
  }
  // Clock gating off before anything else (the first write is a gating register written 0), and back on at the end.
  const auto writes = gpu.writes();
  CHECK(!writes.empty() && writes.front().value == 0);
  CHECK(writes.size() >= 2 && writes[writes.size() - 2].offset == reg::byte(reg::kRbbmClockCntl) && writes[writes.size() - 2].value == kClockCntlOn);
  CHECK(writes.back().offset == reg::byte(reg::kRbbmIsdbCnt) && writes.back().value == kIsdbCntOn);
  CHECK(gpu.wrote_in_order({at(reg::kRbbmClockCntl, 0), at(reg::kRbbmIsdbCnt, kIsdbCntOff)}));
  if (stalled) {
    CHECK(got.script == DumpStatus::SmmuStalled);
    CHECK_EQ(model.runs, 0);
    CHECK(gpu.writes_to(reg::byte(reg::kCpCrashDumpCntl)).empty());
    CHECK(dumper.aperture_block(0).empty());
  } else {
    CHECK(got.script == DumpStatus::Ok);
    CHECK_EQ(model.runs, 1);
    CHECK_EQ(model.faults, 0);
    CHECK_EQ(model.writes, kApertureBlockCount);
    CHECK_EQ(model.reads, kApertureBlockCount);
    // The script ran between gating off and gating on.
    CHECK(gpu.wrote_in_order({at(reg::kRbbmClockCntl, 0), at(reg::kCpCrashDumpCntl, 1), at(reg::kRbbmClockCntl, kClockCntlOn)}));
    for (uint32_t i = 0; i < kApertureBlockCount; ++i) {
      const ConstByteView block = dumper.aperture_block(i);
      CHECK_EQ(block.size(), kApertureBlocks[i].count * 4);
      for (uint32_t k = 0; k < kApertureBlocks[i].count && block.size() == kApertureBlocks[i].count * 4; ++k) {
        uint32_t v = 0;
        memcpy(&v, block.data() + k * 4, 4);
        CHECK_EQ(v, ((kApertureBlocks[i].type << 8) << 8) ^ k);
      }
    }
    CHECK(dumper.aperture_block(kApertureBlockCount).empty());
  }
  CHECK(dumper.release(map));
  CHECK_EQ(map.live(), 0);
  CHECK_EQ(arena.live_device_allocations(), 0);
  CHECK(gpu.violations().empty());
}

void test_capture_timeout() {
  DmaArena arena;
  FakeAdrenoA5xxGpuMap map;
  RegisterModel gpu("gpu", kSpace);
  FakeDriverTime time;
  FakeAdrenoA5xxCrashDumper model(gpu, map);
  model.never_finish = true;
  AdrenoA5xxCrashDumper dumper;
  CHECK(dumper.prepare(arena, map));
  static uint32_t values[kAhbDumpDwords + kGpmuDumpDwords];
  const auto got = dumper.capture(gpu, chip(ChipKind::A512), time, ArrayView<uint32_t>(values, sizeof values / 4));
  CHECK(got.script == DumpStatus::Timeout);
  CHECK(dumper.aperture_block(0).empty());
  // Gating is back on after the timeout too.
  const auto writes = gpu.writes();
  CHECK(!writes.empty() && writes.back().offset == reg::byte(reg::kRbbmIsdbCnt) && writes.back().value == kIsdbCntOn);
  // Without a prepared buffer only the AHB values are taken.
  AdrenoA5xxCrashDumper bare;
  const auto ahb_only = bare.capture(gpu, chip(ChipKind::A512), time, ArrayView<uint32_t>(values, sizeof values / 4));
  CHECK(ahb_only.script == DumpStatus::NotPrepared);
  CHECK_EQ(ahb_only.ahb_dwords, kAhbDumpDwords);
  CHECK(dumper.release(map));
  CHECK_EQ(arena.live_device_allocations(), 0);
}

void test_failures() {
  // Allocation failure at every index of prepare(), then a map failure, then an unmap failure at release.
  for (uint32_t n = 0;; ++n) {
    DmaArena arena;
    FakeAdrenoA5xxGpuMap map;
    arena.fail_after(n);
    AdrenoA5xxCrashDumper dumper;
    const bool ok = dumper.prepare(arena, map);
    if (!ok) {
      CHECK(!dumper.prepared());
      CHECK_EQ(arena.live_device_allocations(), 0);
      CHECK_EQ(map.live(), 0);
      continue;
    }
    CHECK(dumper.release(map));
    CHECK_EQ(arena.live_device_allocations(), 0);
    break;
  }
  {
    DmaArena arena;
    FakeAdrenoA5xxGpuMap map;
    map.fail_map_after = 0;
    AdrenoA5xxCrashDumper dumper;
    CHECK(!dumper.prepare(arena, map));
    CHECK_EQ(arena.live_device_allocations(), 0);
  }
  {
    DmaArena arena;
    FakeAdrenoA5xxGpuMap map;
    AdrenoA5xxCrashDumper dumper;
    CHECK(dumper.prepare(arena, map));
    map.fail_unmap = true;
    CHECK(!dumper.release(map));        // the GPU may still reach it: kept
    CHECK_EQ(arena.live_device_allocations(), 1);
    map.fail_unmap = false;
    CHECK(dumper.release(map));
    CHECK_EQ(arena.live_device_allocations(), 0);
  }
}

}  // namespace

int main() {
  test_entries();
  test_aperture_script();
  test_tables();
  test_run();
  check_capture(ChipKind::A530, false);
  check_capture(ChipKind::A505, false);
  check_capture(ChipKind::A540, true);
  test_capture_timeout();
  test_failures();
  if (g_failed) {
    printf("AdrenoA5xxCrashDumpTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AdrenoA5xxCrashDumpTest: all passed\n");
  return 0;
}
