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

// Host test of the SMU 8 job list and load sequence (AmdFwSmu8) against docs/Hardware/AMD/FirmwarePspSmu.md sections 5.4, 7.5 and 8.6.2.
// The SMU is modelled inline on a RegisterModel: MP1 SRAM behind MP0PUB_IND_INDEX / _DATA, a mailbox that answers 1 and records the
// messages, and the firmware setting UcodeLoadStatus once the boot-up job runs (with `load_bits` naming the bits it sets).
#include <stdio.h>
#include <map>
#include <vector>
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwSmu8.hpp"
#include "RegisterModel.hpp"
#include "Utility/ByteStream.hpp"

using namespace hardware::amd_fw;
using drivertest::FakeDriverTime;
using drivertest::RegisterModel;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

struct Task {
  uint8_t type, argument;
  uint16_t next;
  uint64_t address;
  uint32_t bytes;
};

Task task_at(const std::vector<uint8_t>& toc, uint32_t index) {
  ByteReader r(ConstByteView(toc.data(), toc.size()));
  r.seek(32 + index * 16);
  Task t;
  t.type = r.u8();
  t.argument = r.u8();
  t.next = r.le16();
  const uint32_t hi = r.le32();
  t.address = (uint64_t{hi} << 32) | r.le32();
  t.bytes = r.le32();
  return t;
}

Smu8TocInput input(bool stoney) {
  Smu8TocInput in;
  in.stoney = stoney;
  for (uint32_t i = 0; i < kSmu8FwIdCount; ++i) in.images[i] = Smu8Image{0x400000000000ull + uint64_t{i} * 0x100000, 0x1000 + i * 0x10};
  if (stoney) {
    in.images[static_cast<int>(Smu8FwId::Sdma1)] = Smu8Image{};
    in.images[static_cast<int>(Smu8FwId::CpMecJt2)] = Smu8Image{};
  }
  in.scratch_address = 0x400010000000ull;
  return in;
}

// The argument (firmware ID) of each task in a chain starting at `first`.
std::vector<uint8_t> chain(const std::vector<uint8_t>& toc, uint32_t first, std::vector<uint8_t>* types = nullptr) {
  std::vector<uint8_t> ids;
  for (uint32_t i = first; i != 0xFFFF && ids.size() < 64; i = task_at(toc, i).next) {
    ids.push_back(task_at(toc, i).argument);
    if (types) types->push_back(task_at(toc, i).type);
  }
  return ids;
}

void test_scratch() {
  CHECK(smu8_scratch_area(Smu8Scratch::RlcScratch).offset == 0 && smu8_scratch_area(Smu8Scratch::RlcScratch).bytes == 132);
  CHECK(smu8_scratch_area(Smu8Scratch::RlcSrmAram).offset == 160 && smu8_scratch_area(Smu8Scratch::RlcSrmAram).bytes == 8192);
  CHECK(smu8_scratch_area(Smu8Scratch::RlcSrmDram).offset == 8352 && smu8_scratch_area(Smu8Scratch::RlcSrmDram).bytes == 4096);
  CHECK(smu8_scratch_area(Smu8Scratch::MmPowerLog).offset == 12448 && smu8_scratch_area(Smu8Scratch::MmPowerLog).bytes == 48);
  CHECK(smu8_scratch_area(Smu8Scratch::ClockTable).offset == 12512 && smu8_scratch_area(Smu8Scratch::ClockTable).bytes == 744);
  CHECK(smu8_scratch_bytes() == 13280);
  for (uint32_t i = 0; i < kSmu8ScratchCount; ++i) CHECK(smu8_scratch_area(static_cast<Smu8Scratch>(i)).offset % 32 == 0);
  CHECK(smu8_load_mask(false) == 0x17F && smu8_load_mask(true) == 0x13D);
}

void test_toc(bool stoney) {
  std::vector<uint8_t> toc(4096, 0xCC);
  Smu8Toc out;
  const Smu8TocInput in = input(stoney);
  CHECK(smu8_build_toc(ByteView(toc.data(), toc.size()), in, &out) == Smu8Error::None);
  CHECK(out.task_count == (stoney ? 20u : 22u));
  // The job list: jobs 0 and 1, the rest 0xFF.
  CHECK(toc[0] == 1 && toc[1] == 3);
  for (int i = 2; i < 32; ++i) CHECK(toc[i] == 0xFF);
  // 1. ARAM save.
  const Task aram = task_at(toc, out.aram_save);
  CHECK(out.aram_save == 0 && aram.type == 2 && aram.argument == 10 && aram.next == 0xFFFF);
  CHECK(aram.address == in.scratch_address + 160 && aram.bytes == 8192);
  // 2. Job 0.
  std::vector<uint8_t> types;
  CHECK(chain(toc, toc[0], &types) == std::vector<uint8_t>({9, 11}));
  CHECK(types == std::vector<uint8_t>({2, 2}));
  // 3. Job 1.
  types.clear();
  const std::vector<uint8_t> restore = stoney ? std::vector<uint8_t>{2, 3, 4, 5, 5, 8, 9, 10, 11} : std::vector<uint8_t>{2, 3, 4, 5, 6, 8, 9, 10, 11};
  CHECK(chain(toc, toc[1], &types) == restore);
  CHECK(types == std::vector<uint8_t>(9, 1));
  const Task ce = task_at(toc, toc[1]);
  CHECK(ce.address == in.images[2].address && ce.bytes == in.images[2].bytes);
  // 4. Power profiling.
  const Task power = task_at(toc, out.power_profiling);
  CHECK(power.type == 5 && power.argument == 0 && power.next == 0xFFFF && power.address == in.scratch_address + 12448 && power.bytes == 48);
  // 5. Boot-up.
  const std::vector<uint8_t> boot = stoney ? std::vector<uint8_t>{0, 2, 3, 4, 5, 8} : std::vector<uint8_t>{0, 1, 2, 3, 4, 5, 6, 8};
  CHECK(chain(toc, out.boot_up) == boot);
  // 6. Clock table.
  const Task clock = task_at(toc, out.clock_table);
  CHECK(clock.type == 5 && clock.argument == 1 && clock.address == in.scratch_address + 12512 && clock.bytes == 744);
  CHECK(out.clock_table == out.task_count - 1);
  // The rest of the 4 KiB is cleared.
  for (uint32_t i = 32 + out.task_count * 16; i < 4096; ++i) {
    if (toc[i] != 0) {
      CHECK(false);
      break;
    }
  }
}

void test_toc_failures() {
  std::vector<uint8_t> small(4095);
  Smu8Toc out;
  CHECK(smu8_build_toc(ByteView(small.data(), small.size()), input(false), &out) == Smu8Error::BufferTooSmall);
  std::vector<uint8_t> toc(4096);
  Smu8TocInput in = input(false);
  in.images[static_cast<int>(Smu8FwId::CpMecJt2)] = Smu8Image{};
  CHECK(smu8_build_toc(ByteView(toc.data(), toc.size()), in, &out) == Smu8Error::MissingImage);
  // Stoney does not need SDMA1 and JT2, but needs everything else.
  in = input(true);
  in.images[static_cast<int>(Smu8FwId::RlcG)] = Smu8Image{};
  CHECK(smu8_build_toc(ByteView(toc.data(), toc.size()), in, &out) == Smu8Error::MissingImage);
}

struct FakeSmu8 {
  explicit FakeSmu8(RegisterModel& m) : mmio(m) {
    mmio.define(4 * 0x180).on_write([this](uint64_t v) { index = static_cast<uint32_t>(v); });
    mmio.define(4 * 0x181)
        .on_write([this](uint64_t v) { sram[index] = static_cast<uint32_t>(v); })
        .on_read([this](uint64_t) -> uint64_t { return sram[index]; });
    mmio.poke(4 * 0x1D0, 1);
    mmio.define(4 * 0x1C0).on_write([this](uint64_t v) {
      messages.push_back(static_cast<uint32_t>(v));
      arguments.push_back(static_cast<uint32_t>(mmio.peek(4 * 0x1E0)));
      if (v == 0x254 && mmio.peek(4 * 0x1E0) == boot_up) sram[0x1001FF98] |= load_bits;
      mmio.poke(4 * 0x1D0, response);
    });
  }
  RegisterModel& mmio;
  uint32_t index = 0;
  std::map<uint32_t, uint32_t> sram;
  std::vector<uint32_t> messages, arguments;
  uint32_t boot_up = 0, load_bits = 0x17F, response = 1;
};

ResolvedMailbox smu8_mailbox() {
  ResolvedMailbox m;
  m.message = 4 * 0x1C0;
  m.response = 4 * 0x1D0;
  m.arguments[0] = 4 * 0x1E0;
  m.argument_count = 1;
  return m;
}

void test_load() {
  RegisterModel mmio("mmio", 0x40000);
  FakeDriverTime time;
  FakeSmu8 fake(mmio);
  LegacyMailbox mailbox(mmio, time, smu8_mailbox(), LegacyKind::Smu8);
  AmdFwSmu8 smu(mmio, time, mailbox);
  fake.sram[0x1001FF80] = 0x001A2B03;
  CHECK(smu.firmware_version() == 0x001A2B03);
  std::vector<uint8_t> toc(4096);
  Smu8Toc t;
  CHECK(smu8_build_toc(ByteView(toc.data(), toc.size()), input(false), &t) == Smu8Error::None);
  fake.boot_up = t.boot_up;
  fake.sram[0x1001FF98] = 0xFFFF;   // stale: cleared first
  CHECK(smu.load_firmware(t, 0x0000004512340000ull, false) == SmuStatus::Ok);
  CHECK(fake.messages == std::vector<uint32_t>({0x33, 0x34, 0x252, 0x254, 0x254, 0x254}));
  CHECK(fake.arguments[0] == 0x45 && fake.arguments[1] == 0x12340000);
  CHECK(fake.arguments[3] == t.aram_save && fake.arguments[4] == t.power_profiling && fake.arguments[5] == t.boot_up);
  CHECK(mmio.wrote_in_order({{4 * 0x180, 0x1001FF98}, {4 * 0x181, 0}, {4 * 0x1C0, 0x33}}));
  // A bit missing: the poll runs out.
  RegisterModel mmio2("mmio", 0x40000);
  FakeSmu8 fake2(mmio2);
  LegacyMailbox mailbox2(mmio2, time, smu8_mailbox(), LegacyKind::Smu8);
  AmdFwSmu8 smu2(mmio2, time, mailbox2);
  fake2.boot_up = t.boot_up;
  fake2.load_bits = 0x17F & ~(1u << 8);
  const uint64_t before = time.total_delay_us();
  CHECK(smu2.load_firmware(t, 0x1000, false) == SmuStatus::Timeout);
  CHECK(time.total_delay_us() - before >= kPowerplayPolls);
  // Stoney: the mask without SDMA1 and JT2 is enough.
  fake2.load_bits = 0x13D;
  std::vector<uint8_t> toc_s(4096);
  Smu8Toc ts;
  CHECK(smu8_build_toc(ByteView(toc_s.data(), toc_s.size()), input(true), &ts) == Smu8Error::None);
  fake2.boot_up = ts.boot_up;
  fake2.sram.clear();
  CHECK(smu2.load_firmware(ts, 0x1000, true) == SmuStatus::Ok);
  // A refused message stops the sequence.
  fake2.response = 0xFF;
  fake2.messages.clear();
  CHECK(smu2.load_firmware(ts, 0x1000, true) != SmuStatus::Ok);
  CHECK(fake2.messages.size() == 1);
}

void test_mec_and_clock_table() {
  RegisterModel mmio("mmio", 0x40000);
  FakeDriverTime time;
  FakeSmu8 fake(mmio);
  LegacyMailbox mailbox(mmio, time, smu8_mailbox(), LegacyKind::Smu8);
  AmdFwSmu8 smu(mmio, time, mailbox);
  mmio.poke(4 * kGc8CpCpcIcBaseCntl, 0x1F80000Fu);   // VMID 15, ATC, CACHE_POLICY, MTYPE 3, bits 26:25
  mmio.poke(4 * kGc8CpMecCntl, 0x1);
  smu.point_mec(0x0000400012345000ull);
  CHECK_EQ(mmio.peek(4 * kGc8CpMecCntl), 0x50000001);
  CHECK_EQ(mmio.peek(4 * kGc8CpCpcIcBaseCntl), 0x0E000000);   // MTYPE 1, bits 26:25 outside the fields kept, the rest cleared
  CHECK_EQ(mmio.peek(4 * kGc8CpCpcIcBaseLo), 0x12345000);
  CHECK_EQ(mmio.peek(4 * kGc8CpCpcIcBaseHi), 0x4000);
  CHECK(mmio.wrote_in_order({{4 * kGc8CpMecCntl, 0x50000001}, {4 * kGc8CpCpcIcBaseLo, 0x12345000}, {4 * kGc8CpCpcIcBaseHi, 0x4000}}));
  Smu8Toc t;
  t.clock_table = 21;
  CHECK(smu.clock_table_to_dram(t, 0x0000000712345678ull) == SmuStatus::Ok);
  CHECK(fake.messages == std::vector<uint32_t>({0x49, 0x4A, 0x254, 0x267}));
  CHECK(fake.arguments[0] == 7 && fake.arguments[1] == 0x12345678 && fake.arguments[2] == 21);
  fake.messages.clear();
  CHECK(smu.clock_table_to_smu(t, 0x1000) == SmuStatus::Ok);
  CHECK(fake.messages == std::vector<uint32_t>({0x49, 0x4A, 0x254, 0x268}));
  fake.response = 0xFF;
  fake.messages.clear();
  CHECK(smu.clock_table_to_smu(t, 0x1000) != SmuStatus::Ok);
  CHECK(fake.messages.size() == 1);
}

}  // namespace

int main() {
  test_scratch();
  test_toc(false);
  test_toc(true);
  test_toc_failures();
  test_load();
  test_mec_and_clock_table();
  if (g_failed) {
    printf("AmdFwSmu8Test: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdFwSmu8Test: all passed\n");
  return 0;
}
