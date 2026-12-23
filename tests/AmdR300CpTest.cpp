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

// The R300-R500 command processor (AMD/R300/AmdR300Cp) against the CP model of tests/FakeAmdR300Cp.hpp: docs/Hardware/AMD/R300.md 8
// (microcode), 10.1 (packets), 10.2 (set-up and stop), 7.6 (ring start, both forms), 10.4 (ring and IB tests, and a hung CP), 10.5
// (indirect buffers), 10.6 (fences through RadeonKmsCore's fence ring), 10.7 (page copy), 10.8 (CP DMA copy) and the R420 entries of 16.
#include <stdint.h>
#include <initializer_list>
#include <stdio.h>
#include <string.h>
#include <vector>
#include "FakeAmdR300Chip.hpp"
#include "FakeAmdR300Cp.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300Cp.hpp"
#include "RegisterModel.hpp"

using namespace hardware;
using namespace hardware::amd_r300;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

AmdR300Chip make(uint16_t id) {
  BusFacts bus;
  bus.pcie_capability = true;
  AmdR300Chip chip;
  if (!AmdR300Chip::identify(id, bus, &chip)) CHECK(false);
  return chip;
}

constexpr uint64_t kRingGpu = 0x00100000, kWbGpu = 0x00200000, kIbGpu = 0x00300000, kSrcGpu = 0x01000000;
constexpr uint32_t kRingWords = 1024;

struct Rig {
  explicit Rig(uint16_t id)
      : chip(make(id)), model("mmio", 0x10000), spaces(model, FakeMc::None, chip.pcie_index_mask()), access(model, chip, time),
        cp_model(model, [this](uint64_t gpu, uint64_t bytes) { return translate(gpu, bytes); }), cp(access) {
    model.poke(0x00E0, 1u << 16);
    model.poke(0x0E40, 64);
    memset(wb, 0, sizeof(wb));
  }
  uint8_t* translate(uint64_t gpu, uint64_t bytes) {
    auto in = [&](uint64_t base, uint64_t size) { return gpu >= base && bytes <= size && gpu - base <= size - bytes; };
    if (in(kRingGpu, sizeof(ring))) return reinterpret_cast<uint8_t*>(ring) + (gpu - kRingGpu);
    if (in(kWbGpu, sizeof(wb))) return wb + (gpu - kWbGpu);
    if (in(kIbGpu, sizeof(ib))) return reinterpret_cast<uint8_t*>(ib) + (gpu - kIbGpu);
    return nullptr;
  }
  CpStatus start(bool writeback = true) {
    return cp.start(ArrayView<uint32_t>(ring, kRingWords), kRingGpu, writeback ? ByteView(wb, sizeof(wb)) : ByteView(), kWbGpu);
  }
  uint32_t wb_word(uint32_t offset) const { uint32_t v; memcpy(&v, wb + offset, 4); return v; }

  AmdR300Chip chip;
  RegisterModel model;
  FakeAmdR300Spaces spaces;
  FakeDriverTime time;
  AmdR300Access access;
  alignas(4096) uint32_t ring[kRingWords] = {};
  alignas(4096) uint8_t wb[4096];
  alignas(64) uint32_t ib[16] = {};
  FakeAmdR300Cp cp_model;
  AmdR300Cp cp;
};

void test_packets() {
  CHECK(packet::type0(0x15E0, 1) == 0x00000578u);
  CHECK(packet::type0(0x0738, 2) == 0x000101CEu);
  CHECK(packet::type0_one_reg(0x4000, 4) == (0x00030000u | 0x8000u | 0x1000u));
  CHECK(packet::type3(packet::kBitbltMulti, 9) == 0xC0089B00u);
  CHECK(packet::type_of(0xC0089B00u) == 3 && packet::count_of(0xC0089B00u) == 9 && packet::opcode_of(0xC0089B00u) == 0x9B);
  CHECK(packet::reg_of(0x000101CEu) == 0x0738 && packet::count_of(0x000101CEu) == 2);
  CHECK(AmdR300Cp::ring_bufsz(1024 * 1024) == 17 && AmdR300Cp::ring_bufsz(4096) == 9 && AmdR300Cp::ring_bufsz(4104) == 10);
}

void test_microcode() {
  Rig rig(0x4E44);
  const uint8_t image[16] = {0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08};
  bool timeout = true;
  CHECK(rig.cp.load_microcode(ConstByteView(image, 16), &timeout) == CpStatus::Ok && !timeout);
  CHECK(rig.model.wrote_exactly({{0x07D4, 0}, {0x07DC, 0x11223344}, {0x07E0, 0x55667788}, {0x07DC, 0x01020304}, {0x07E0, 0x05060708}}));
  CHECK(rig.cp.load_microcode(ConstByteView(image, 12)) == CpStatus::BadMicrocode);
  CHECK(rig.cp.load_microcode(ConstByteView()) == CpStatus::BadMicrocode);
  rig.model.poke(0x0E40, 64 | (1u << 31));   // GUI busy: reported, not fatal
  CHECK(rig.cp.load_microcode(ConstByteView(image, 8), &timeout) == CpStatus::Ok && timeout);
}

void test_start_and_stop() {
  Rig rig(0x4E44);
  CHECK(rig.start() == CpStatus::Ok && rig.cp.running());
  const uint32_t cntl = 9u | (9u << 8) | (1u << 18);   // 4 KiB ring: bufsz 9
  CHECK(rig.cp.rb_cntl() == cntl);
  CHECK(rig.model.wrote_in_order({{0x0718, 64}, {0x0704, cntl | (1u << 27)}, {0x0700, kRingGpu}, {0x0704, cntl | (1u << 31) | (1u << 27)},
                                  {0x071C, 0}, {0x0714, 0}, {0x070C, (kWbGpu + 1024) >> 2}, {0x0774, kWbGpu}, {0x0770, 0xFF}, {0x0704, cntl},
                                  {0x0744, (16u << 8) | 80u}, {0x0718, 0}, {0x0744, 0x4D4D}, {0x0740, 4u << 28}}));
  CHECK(rig.model.violations().empty());
  CHECK(rig.cp.stop() == Wait::Ok && !rig.cp.running());
  CHECK(rig.model.peek(0x0744) == 0 && rig.model.peek(0x0740) == 0 && rig.model.peek(0x0770) == 0);
  // Without write-back: RB_NO_UPDATE stays, no scratch copies.
  Rig plain(0x4E44);
  CHECK(plain.start(false) == CpStatus::Ok && plain.cp.rb_cntl() == (cntl | (1u << 27)) && plain.model.peek(0x0770) == 0);
  // Bad rings.
  Rig bad(0x4E44);
  CHECK(bad.cp.start(ArrayView<uint32_t>(bad.ring, 1000), kRingGpu, ByteView(), 0) == CpStatus::BadRing);
  CHECK(bad.cp.start(ArrayView<uint32_t>(bad.ring, 8), kRingGpu, ByteView(), 0) == CpStatus::BadRing);
  CHECK(bad.cp.start(ArrayView<uint32_t>(bad.ring, kRingWords), kRingGpu + 4, ByteView(), 0) == CpStatus::BadRing);
  CHECK(bad.cp.start(ArrayView<uint32_t>(bad.ring, kRingWords), kRingGpu, ByteView(bad.wb, 100), kWbGpu) == CpStatus::BadRing);
  CHECK(!bad.cp.running() && bad.cp.ring_test(0x15E0) == CpStatus::NotRunning);
}

void test_ring_start() {
  {
    Rig rig(0x4E44);
    CHECK(rig.start() == CpStatus::Ok);
    CHECK(rig.cp.emit_ring_start(2, 0x17) == CpStatus::Ok);
    CHECK(rig.cp_model.faults() == 0 && rig.cp.ring().wptr() % 16 == 0 && rig.cp_model.rptr() == rig.cp.ring().wptr());
    const auto& w = rig.cp_model.cp_writes();
    CHECK(w.size() == 17 && w[0] == std::make_pair(0x1724u, 0x33u) && w[1] == std::make_pair(0x4018u, 0x17u));
    CHECK(rig.model.peek(0x4010) == 0x66666666u && rig.model.peek(0x4014) == 0x06666666u);
    CHECK(rig.model.peek(0x4288) == 0x120u && rig.model.peek(0x428C) == 0x5u && rig.model.peek(0x4274) == 0x3u);
    CHECK(rig.model.peek(0x4E4C) == 0xA && rig.model.peek(0x4F18) == 0x3 && rig.model.peek(0x1720) == ((1u << 16) | (1u << 17)));
    CHECK(rig.wb_word(1024) == rig.cp.ring().wptr());   // the read pointer written back
  }
  {
    Rig rig(0x7140);   // R500 form: no GB_TILE_CONFIG, SU_REG_DEST and VAP_INDEX_OFFSET after GB_ENABLE, 0x20C8 last
    CHECK(rig.start() == CpStatus::Ok && rig.cp.emit_ring_start(1, 0x11) == CpStatus::Ok);
    const auto& w = rig.cp_model.cp_writes();
    CHECK(w.size() == 19);
    for (const auto& write : w) CHECK(write.first != 0x4018);
    CHECK(w[4].first == 0x4008 && w[5] == std::make_pair(0x42C8u, 1u) && w[6] == std::make_pair(0x208Cu, 0u));
    CHECK(w.back() == std::make_pair(0x20C8u, 0u));
  }
}

void test_ring_and_ib_tests() {
  {
    Rig rig(0x4E44);
    CHECK(rig.start() == CpStatus::Ok);
    CHECK(rig.cp.ring_test(0x15E4) == CpStatus::Ok && rig.model.peek(0x15E4) == 0xDEADBEEF);
    CHECK(rig.wb_word(4) == 0xDEADBEEF);   // scratch 1 written back
    CHECK(rig.cp.ib_test(0x15E8, ArrayView<uint32_t>(rig.ib, 16), kIbGpu) == CpStatus::Ok && rig.cp_model.executed_ibs() == 1);
    CHECK(rig.ib[0] == packet::type0(0x15E8, 1) && rig.ib[2] == packet::kType2 && rig.ib[7] == packet::kType2);
    CHECK(rig.cp.ring_test(0x1234) == CpStatus::BadRing);
    CHECK(rig.cp.ib_test(0x15E8, ArrayView<uint32_t>(rig.ib, 4), kIbGpu) == CpStatus::BadRing);
  }
  {
    Rig rig(0x4E44);   // a hung CP: the test value never arrives
    CHECK(rig.start() == CpStatus::Ok);
    rig.cp_model.set_hung(true);
    CHECK(rig.cp.ring_test(0x15E0) == CpStatus::Timeout && rig.model.peek(0x15E0) == 0xCAFEDEAD);
    CHECK(rig.time.total_delay_us() >= AmdR300Access::kStandardPolls);
  }
  {
    Rig rig(0x4E44);   // an IB at an address the chip cannot reach: the model faults, the test times out
    CHECK(rig.start() == CpStatus::Ok);
    CHECK(rig.cp.ib_test(0x15E0, ArrayView<uint32_t>(rig.ib, 16), 0x7000000) == CpStatus::Timeout && rig.cp_model.faults() == 1);
  }
}

void test_ib_attribution() {
  Rig rig(0x7140);
  CHECK(rig.start() == CpStatus::Ok);
  rig.ib[0] = packet::type0(0x15EC, 1), rig.ib[1] = 77;
  const uint32_t before = rig.cp.ring().wptr();
  CHECK(rig.cp.emit_indirect_buffer(kIbGpu, 2, 0x15F0) == CpStatus::Ok);
  CHECK(rig.model.peek(0x15F0) == before + 5 && rig.model.peek(0x15EC) == 77);
  CHECK(rig.cp.emit_indirect_buffer(kIbGpu + 2, 2) == CpStatus::BadRing);
  CHECK(rig.cp.emit_indirect_buffer(1ull << 32, 2) == CpStatus::BadRing);
}

void test_fences() {
  Rig rig(0x4E44);
  CHECK(rig.start() == CpStatus::Ok);
  AmdR300FenceSource source(rig.cp, rig.access, 0x15E0);
  amd_radeon::AmdRadeonFenceRing fences(source);
  const uint64_t first = fences.next();
  CHECK(rig.cp.emit_fence(0x15E0, static_cast<uint32_t>(first), 0x1000) == CpStatus::Ok);
  CHECK(fences.process() == first && fences.last_complete() == first);
  const auto& w = rig.cp_model.cp_writes();
  CHECK(w.size() == 9);
  CHECK(w[0] == std::make_pair(0x43E0u, 0u) && w[1] == std::make_pair(0x43E4u, 0u) && w[2] == std::make_pair(0x4E4Cu, 2u));
  CHECK(w[3] == std::make_pair(0x4F18u, 1u) && w[4] == std::make_pair(0x1720u, (1u << 17) | (1u << 16) | (1u << 9)));
  CHECK(w[5] == std::make_pair(0x0130u, 0x1000u | (1u << 27)) && w[6] == std::make_pair(0x0130u, 0x1000u));
  CHECK(w[7] == std::make_pair(0x15E0u, static_cast<uint32_t>(first)) && w[8] == std::make_pair(0x0044u, 1u << 26));
  // A second fence not yet executed: the CP hangs, the GUI is busy, the read pointer stands; after the lock-up time the wait reports a
  // deadlock.
  rig.cp_model.set_hung(true);
  rig.model.poke(0x0E40, 64 | (1u << 31));
  const uint64_t second = fences.next();
  CHECK(rig.cp.emit_fence(0x15E0, static_cast<uint32_t>(second), 0x1000) == CpStatus::Ok);
  CHECK(fences.process() == first);
  CHECK(!source.locked_up());
  rig.time.advance(11'000'000);
  CHECK(source.locked_up());
  rig.model.poke(0x0E40, 64);   // GUI idle: not a lock-up
  CHECK(!source.locked_up());
  // Without write-back the fence comes from the register.
  Rig plain(0x4E44);
  CHECK(plain.start(false) == CpStatus::Ok && plain.cp.emit_fence(0x15E4, 5, 0) == CpStatus::Ok && plain.cp.read_scratch(0x15E4) == 5);
  CHECK(plain.cp.read_rptr() == plain.cp.ring().wptr());
  CHECK(plain.cp.emit_fence(0x1500, 5, 0) == CpStatus::BadRing);
}

void test_copies() {
  {
    Rig rig(0x4E44);
    CHECK(rig.start() == CpStatus::Ok);
    CHECK(rig.cp.emit_page_copy(kSrcGpu, kSrcGpu + 0x10000000, 8191 + 10) == CpStatus::Ok);
    const auto& p = rig.cp_model.packets3();
    CHECK(p.size() == 2 && p[0].opcode == 0x9B && p[0].body.size() == 9);
    // From the end of the range: the 8191 pages from page 10 on first, then the 10 pages at the start.
    CHECK(p[0].body[0] == 0x52CC36FFu && p[0].body[1] == ((64u << 22) | static_cast<uint32_t>((kSrcGpu + 10ull * 4096) >> 10)));
    CHECK(p[0].body[8] == (8191u | (1024u << 16)) && p[1].body[8] == (10u | (1024u << 16)));
    CHECK(p[1].body[2] == ((64u << 22) | static_cast<uint32_t>((kSrcGpu + 0x10000000) >> 10)));
    CHECK(p[0].body[3] == 0x1FFF1FFFu && p[0].body[4] == 0 && p[0].body[5] == 0x1FFF1FFFu && p[0].body[6] == 0 && p[0].body[7] == 0);
    CHECK(rig.model.peek(0x1714) == 0xF && rig.model.peek(0x1720) == ((1u << 16) | (1u << 18) | (1u << 9)));
    CHECK(rig.cp.emit_page_copy(kSrcGpu + 8, kSrcGpu, 1) == CpStatus::BadRing);
    CHECK(rig.cp.emit_page_copy(0xFFFFF000, kSrcGpu, 2) == CpStatus::BadRing);
    CHECK(rig.cp.emit_page_copy(kSrcGpu, kSrcGpu, 0) == CpStatus::BadRing);
    CHECK(rig.cp.emit_dma_copy(kSrcGpu, kSrcGpu, 4096) == CpStatus::BadRing);   // not an RS690
  }
  {
    Rig rig(0x791E);
    CHECK(rig.start() == CpStatus::Ok);
    CHECK(rig.cp.emit_dma_copy(kSrcGpu, 0x02000000, 0x1FFFFF + 0x100) == CpStatus::Ok);
    const auto& w = rig.cp_model.cp_writes();
    CHECK(w.size() == 8);
    CHECK(w[0] == std::make_pair(0x1720u, 1u << 16));
    CHECK(w[1] == std::make_pair(0x0720u, static_cast<uint32_t>(kSrcGpu)) && w[2] == std::make_pair(0x0724u, 0x02000000u));
    CHECK(w[3] == std::make_pair(0x0728u, 0x1FFFFFu | (3u << 30)));
    CHECK(w[4].second == static_cast<uint32_t>(kSrcGpu + 0x1FFFFF) && w[6].second == (0x100u | (3u << 30)));
    CHECK(w[7] == std::make_pair(0x1720u, 1u << 9));
  }
}

void test_r420_resync_and_ring_full() {
  Rig rig(0x4A48);
  CHECK(rig.start() == CpStatus::Ok);
  CHECK(rig.cp.emit_resync(0x15E8) == CpStatus::Ok);
  const auto& w = rig.cp_model.cp_writes();
  CHECK(w.size() == 2 && w[0] == std::make_pair(0x0778u, 0x15E8u) && w[1] == std::make_pair(0x077Cu, 0xDEADBEEFu));
  CHECK(rig.cp.emit_dc_finish() == CpStatus::Ok && rig.model.peek(0x4E4C) == (1u << 4));
  CHECK(rig.cp.emit_resync(0x15E1) == CpStatus::BadRing);
  // A hung CP: the ring fills up and further emits report RingFull without overwriting unread words.
  rig.cp_model.set_hung(true);
  CpStatus status = CpStatus::Ok;
  uint32_t emitted = 0;
  while ((status = rig.cp.emit_dc_finish()) == CpStatus::Ok && emitted < 1000) ++emitted;
  CHECK(status == CpStatus::RingFull && emitted == kRingWords / 16 - 1);
  CHECK(rig.cp.ring().overruns() == 0);
}

}  // namespace

int main() {
  test_packets();
  test_microcode();
  test_start_and_stop();
  test_ring_start();
  test_ring_and_ib_tests();
  test_ib_attribution();
  test_fences();
  test_copies();
  test_r420_resync_and_ring_full();
  if (g_failed) {
    printf("AmdR300CpTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdR300CpTest: all passed\n");
  return 0;
}
