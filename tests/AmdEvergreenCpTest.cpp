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

// cp_resume (docs/Hardware/AMD/EvergreenNorthernIslands.md 10.4) on both paths, with and without write-back, its refusals, and the
// CP start (10.3) through RadeonKmsCore's ring: the exact packet stream, CP_ME_CNTL, and a ring without room.
#include <stdint.h>
#include <stdio.h>
#include <initializer_list>
#include <vector>
#include "FakeAmdEvergreenGpu.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenCp.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenTables.hpp"

using namespace hardware::amd_evergreen;
using drivertest::FakeAmdEvergreenGpu;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

AmdEvergreenChip chip(uint16_t device) {
  AmdEvergreenChip out;
  CHECK(AmdEvergreenChip::identify(device, &out));
  return out;
}

struct FakeRingHardware final : hardware::amd_radeon::IAmdRadeonRingHardware {
  uint32_t rptr = 0;
  std::vector<uint32_t> wptrs;
  uint32_t read_rptr() override { return rptr; }
  void write_wptr(uint32_t w) override { wptrs.push_back(w); }
};

// True when the offsets were written in this order (other writes may come between).
bool offsets_in_order(const drivertest::RegisterModel& model, std::initializer_list<uint32_t> wanted) {
  auto next = wanted.begin();
  for (const auto& w : model.writes()) {
    if (next != wanted.end() && w.offset == *next) ++next;
  }
  return next == wanted.end();
}

CpRings rings() {
  CpRings r;
  r.ring_address[0] = 0x0000000140000000ull;
  r.ring_address[1] = 0x0000000140100000ull;
  r.ring_address[2] = 0x0000000140200000ull;
  r.writeback_address = 0x000000AB12345600ull;
  return r;
}

void resume_evergreen() {
  CHECK(cp_ring_control(1u << 20) == 0x00000911);
  CHECK(cp_ring_control(4096) == 0x00000909);
  FakeAmdEvergreenGpu gpu(chip(0x6898));
  CHECK(cp_resume(gpu.hw, rings()));
  CHECK(gpu.mmio.writes_to(0x8020) == (std::vector<uint64_t>{0x4721, 0}));   // CP | PA | SH | VGT | SPI | SX
  CHECK(gpu.mmio.read_count(0x8020) == 2 && gpu.time.total_delay_us() >= 16000);
  CHECK(gpu.mmio.writes_to(0xC104) == (std::vector<uint64_t>{0x911, 0x80000911u, 0x911}));
  for (const uint32_t r : {0x85BCu, 0x85C8u, 0x8704u, 0xC108u, 0xC114u}) CHECK(gpu.mmio.writes_to(r) == std::vector<uint64_t>{0});
  CHECK(gpu.mmio.peek(0xC10C) == 0x12345A00 && gpu.mmio.peek(0xC110) == 0xAB);
  CHECK(gpu.mmio.peek(0x8544) == 0xAB123456 && gpu.mmio.peek(0x8540) == 0xFF);
  CHECK(gpu.mmio.peek(0xC100) == 0x01400000 && gpu.mmio.peek(0xC1FC) == ((1u << 27) | (1u << 28)));
  CHECK(gpu.mmio.writes_to(0xC184).empty() && gpu.mmio.writes_to(0xC198).empty());
  CHECK(offsets_in_order(gpu.mmio, {0x8020, 0xC104, 0x85BC, 0xC104, 0xC10C, 0x8544, 0x8540, 0xC104, 0xC100, 0xC1FC}));
  // Without write-back: SCRATCH_UMSK 0 and RB_NO_UPDATE kept.
  FakeAmdEvergreenGpu nowb(chip(0x6898));
  CpRings r = rings();
  r.writeback = false;
  CHECK(cp_resume(nowb.hw, r));
  CHECK(nowb.mmio.peek(0x8540) == 0 && nowb.mmio.peek(0xC104) == (0x911u | (1u << 27)));
}

void resume_cayman() {
  FakeAmdEvergreenGpu gpu(chip(0x6718));
  CpRings r = rings();
  r.writeback = false;   // Cayman: SCRATCH_UMSK 0xFF whatever
  r.ring_bytes[1] = r.ring_bytes[2] = 64u << 10;
  CHECK(cp_resume(gpu.hw, r));
  CHECK(gpu.mmio.writes_to(0x8020) == (std::vector<uint64_t>{0x4721, 0}));
  CHECK(gpu.mmio.peek(0xC1FC) == (1u << 27) && gpu.mmio.peek(0x8540) == 0xFF && gpu.mmio.peek(0x8544) == 0xAB123456);
  const uint32_t cntl[3] = {0xC104, 0xC184, 0xC198}, base[3] = {0xC100, 0xC180, 0xC194};
  const uint32_t addr[3] = {0xC10C, 0xC188, 0xC19C}, addr_hi[3] = {0xC110, 0xC18C, 0xC1A0};
  const uint32_t rptr[3] = {0x8700, 0x86FC, 0x86F8}, wptr[3] = {0xC114, 0xC190, 0xC1A4};
  const uint32_t expect[3] = {0x911, 0x90D, 0x90D};
  for (uint32_t i = 0; i < 3; ++i) {
    CHECK(gpu.mmio.writes_to(cntl[i]) == (std::vector<uint64_t>{expect[i], expect[i] | 0x80000000u, expect[i]}));
    CHECK(gpu.mmio.peek(addr[i]) == 0x12345A00 && gpu.mmio.peek(addr_hi[i]) == 0xAB);   // all three at wb + 1024
    CHECK(gpu.mmio.writes_to(rptr[i]) == std::vector<uint64_t>{0} && gpu.mmio.writes_to(wptr[i]) == std::vector<uint64_t>{0});
  }
  CHECK(gpu.mmio.peek(base[0]) == 0x01400000 && gpu.mmio.peek(base[1]) == 0x01401000 && gpu.mmio.peek(base[2]) == 0x01402000);
  // All bases after all controls, before any pointer reset.
  CHECK(offsets_in_order(gpu.mmio, {0xC104, 0xC184, 0xC198, 0xC100, 0xC180, 0xC194, 0x8700, 0x86FC, 0x86F8}));
  CHECK(gpu.mmio.writes_to(0xC108).empty() && gpu.time.total_delay_us() >= 15000 + 3000);
}

void resume_refusals() {
  for (const uint16_t d : {0x6898, 0x9900}) {
    FakeAmdEvergreenGpu gpu(chip(d));
    CpRings r = rings();
    r.ring_bytes[0] = 3u << 12;
    CHECK(!cp_resume(gpu.hw, r));
    r = rings();
    r.ring_bytes[0] = 2048;
    CHECK(!cp_resume(gpu.hw, r));
    r = rings();
    r.ring_address[0] += 0x40;
    CHECK(!cp_resume(gpu.hw, r));
    r = rings();
    r.writeback_address += 4;
    CHECK(!cp_resume(gpu.hw, r));
    CHECK(gpu.mmio.write_count() == 0);
  }
  // CP1/CP2 sizes matter only on the Cayman path.
  FakeAmdEvergreenGpu eg(chip(0x6898));
  CpRings r = rings();
  r.ring_bytes[2] = 5;
  CHECK(cp_resume(eg.hw, r));
  FakeAmdEvergreenGpu cayman(chip(0x6718));
  CHECK(!cp_resume(cayman.hw, r));
}

void start(uint16_t device) {
  const AmdEvergreenChip c = chip(device);
  FakeAmdEvergreenGpu gpu(c);
  FakeRingHardware ring_hw;
  hardware::amd_radeon::AmdRadeonRing ring(ring_hw);
  std::vector<uint32_t> memory(1024, 0xDEADBEEF);
  CHECK(ring.init(ArrayView<uint32_t>(memory.data(), memory.size()), pm4::kType2Nop, 16));
  CHECK(cp_start(gpu.hw, ring));
  CHECK(gpu.mmio.writes_to(0x86D8) == std::vector<uint64_t>{c.cayman_path() ? 0u : 0xFFu});
  CHECK(ring_hw.wptrs.size() == 2 && ring.overruns() == 0);
  std::vector<uint32_t> expect = {0xC0054400, 1, 0, uint32_t{c.config().hw_contexts} - 1, 1u << 16, 0, 0};
  while (expect.size() % 16) expect.push_back(pm4::kType2Nop);
  CHECK(ring_hw.wptrs[0] == expect.size());
  expect.push_back(0xC0004A00);
  expect.push_back(0x20000000);
  if (c.cayman_path()) {
    for (const uint32_t w : tables::kCaymanDefaultState) expect.push_back(w);
  } else {
    for (const uint32_t w : tables::kEvergreenDefaultState) expect.push_back(w);
  }
  for (const uint32_t w : {0xC0004A00u, 0x30000000u, 0xC0001200u, 0u}) expect.push_back(w);
  if (!c.cayman_path()) {
    for (const uint32_t w : {0xC0026F00u, 0u, 0u, 0u, 0xC0036F00u, 0xBC4u, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xC0026900u, 0x316u,
                             0xEu, 0x10u}) {
      expect.push_back(w);
    }
  }
  CHECK(expect.size() - ring_hw.wptrs[0] == cp_start_state_words(c));
  CHECK(cp_start_state_words(c) == (c.cayman_path() ? 251u : 246u));
  while (expect.size() % 16) expect.push_back(pm4::kType2Nop);
  CHECK(ring_hw.wptrs[1] == expect.size());
  bool same = true;
  for (size_t i = 0; i < expect.size(); ++i) same &= memory[i] == expect[i];
  CHECK(same);
  CHECK(ring.wptr() == expect.size());
}

void start_without_room() {
  FakeAmdEvergreenGpu gpu(chip(0x6898));
  FakeRingHardware ring_hw;
  hardware::amd_radeon::AmdRadeonRing ring(ring_hw);
  std::vector<uint32_t> memory(256, 0);
  CHECK(ring.init(ArrayView<uint32_t>(memory.data(), memory.size()), pm4::kType2Nop, 16));
  CHECK(!cp_start(gpu.hw, ring));   // the state stream does not fit 256 words
  CHECK(ring_hw.wptrs.size() == 1 && gpu.mmio.writes_to(0x86D8).size() == 1);
  hardware::amd_radeon::AmdRadeonRing none(ring_hw);   // not initialised: nothing at all
  FakeAmdEvergreenGpu g2(chip(0x6898));
  CHECK(!cp_start(g2.hw, none) && g2.mmio.write_count() == 0);
}

void headers() {
  CHECK(pm4::type3(pm4::kNop, 1) == 0xC0001000);
  CHECK(pm4::type3(pm4::kIndirectBuffer, 3) == 0xC0023200);
  CHECK(pm4::type3(pm4::kSetConfigReg, 0x4000) == 0xFFFF6800);
  CHECK(wb::kCpRptr == 1024 && wb::kDma1Rptr == 2304 && wb::kDma1RingTest == 3592);
}

}  // namespace

int main() {
  resume_evergreen();
  resume_cayman();
  resume_refusals();
  start(0x6898);   // Cypress
  start(0x68E8);   // Cedar
  start(0x6718);   // Cayman
  start(0x9900);   // Aruba
  start_without_room();
  headers();
  if (g_failed) {
    printf("AmdEvergreenCpTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdEvergreenCpTest: all passed\n");
  return 0;
}
