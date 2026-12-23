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

// Fenced writes and keepalives of the Adreno GMU unit (AdrenoGmu/AdrenoGmuAccess, docs/Hardware/Qualcomm/AdrenoGmu.md sections 6.3 and 6.4),
// against a register model whose AHB fence drops writes as the document describes.
#include <stdint.h>
#include <stdio.h>
#include "FakeAdrenoGmuFence.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuAccess.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuRegisters.hpp"
#include "RegisterModel.hpp"

using namespace hardware;
using namespace hardware::adreno_gmu;
using drivertest::RegisterModel;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint64_t kGmuOffset = 0x1a000 * 4;
constexpr uint32_t kRbWptr = 0x839;   // CP_RB_WPTR (any GPU register works the same)

struct World {
  RegisterModel gpu{"gpu", 0x90000};
  RegisterModel gmu{"gmu", 0x30000};
  RegisterModel rscc{"rscc", 0x10000};
  drivertest::FakeDriverTime time;
  AdrenoGmuRegisterMap map;
  uint64_t status_offset = 0;
  // The fence drops writes (the status bit stays set) until `open_at_us` microseconds after the world was made (FakeDriverTime does not start at 0).
  uint64_t start_us = 0;
  uint64_t open_at_us = 0;
  uint32_t drop_bits = kFenceDroppedWrite;

  explicit World(uint32_t chip_id, PowerControl power = PowerControl::Gmu) {
    AdrenoGmuRegisterMap::Spaces spaces{&gpu, &gmu, kGmuOffset, &rscc};
    if (map.bind(*find_chip(chip_id, {}), power, spaces) != AdrenoGmuRegisterMap::Status::Ok) printf("bind failed\n");
    status_offset = map.gmu_byte(reg::gmu::kGmuAhbFenceStatus);
    start_us = time.now_us();
    gmu.define(status_offset).on_read([this](uint64_t) -> uint64_t { return elapsed() < open_at_us ? drop_bits : 0; });
  }
  uint64_t elapsed() const { return time.now_us() - start_us; }
};

void test_fence_open() {
  World w(0x06050002);
  CHECK(fenced_write(w.map, PowerControl::Gmu, w.time, kRbWptr, 0x40, kFenceDroppedWrite) == FencedWrite::Ok);
  CHECK(w.gpu.writes_to(kRbWptr * 4).size() == 1 && w.gpu.peek(kRbWptr * 4) == 0x40 && w.gmu.read_count(w.status_offset) == 1);
  CHECK(w.time.total_delay_us() == 0);
  // A drop of the other kind does not concern this write.
  w.open_at_us = 5000;
  w.drop_bits = kFenceDroppedContextSwitch;
  CHECK(fenced_write(w.map, PowerControl::Gmu, w.time, kRbWptr, 0x41, kFenceDroppedWrite) == FencedWrite::Ok);
}

void test_fence_retries() {
  World w(0x06050002);
  w.open_at_us = 25;   // three drops: at 0, 10 and 20 us
  CHECK(fenced_write(w.map, PowerControl::Gmu, w.time, kRbWptr, 0x80, kFenceDroppedWrite) == FencedWrite::Ok);
  CHECK(w.gpu.writes_to(kRbWptr * 4).size() == 4 && w.time.total_delay_us() == 30);
  CHECK(w.gmu.read_count(w.status_offset) == 4);
}

void test_fence_second_window() {
  World w(0x06050002);
  w.open_at_us = 1500;
  CHECK(fenced_write(w.map, PowerControl::Gmu, w.time, kRbWptr, 0x90, kFenceDroppedWrite) == FencedWrite::Delayed);
  CHECK(w.elapsed() >= 1500 && w.elapsed() < 2000 + kFenceRetryDelayUs);
  for (uint64_t v : w.gpu.writes_to(kRbWptr * 4)) CHECK(v == 0x90);
}

void test_fence_lost() {
  World w(0x06050002);
  w.open_at_us = ~uint64_t{0};
  CHECK(fenced_write(w.map, PowerControl::Gmu, w.time, kRbWptr, 0x90, kFenceDroppedWrite) == FencedWrite::Lost);
  // Two windows of 1 ms, then the loop gives up.
  CHECK(w.elapsed() >= 2 * kFenceWindowUs && w.elapsed() <= 2 * kFenceWindowUs + 2 * kFenceRetryDelayUs);
  CHECK(!succeeded(FencedWrite::Lost) && succeeded(FencedWrite::Delayed));
  // 64-bit: a lost low half leaves the high half unwritten.
  const uint64_t before = w.gpu.writes_to((kRbWptr + 1) * 4).size();
  CHECK(fenced_write64(w.map, PowerControl::Gmu, w.time, kRbWptr, 0x1111222233334444ull, kFenceDroppedWrite) == FencedWrite::Lost);
  CHECK(w.gpu.writes_to((kRbWptr + 1) * 4).size() == before);
}

void test_fence_64() {
  World w(0x43050a01);
  CHECK(fenced_write64(w.map, PowerControl::Gmu, w.time, 0x8a0, 0xaabbccdd11223344ull, kFenceDroppedContextSwitch) == FencedWrite::Ok);
  CHECK(w.gpu.wrote_exactly({{0x8a0 * 4, 0x11223344}, {0x8a1 * 4, 0xaabbccdd}}));
  // The high half delayed: the result says so.
  w.drop_bits = kFenceDroppedContextSwitch;
  uint32_t reads = 0;
  w.gmu.define(w.status_offset).on_read([&](uint64_t) -> uint64_t {
    ++reads;
    return reads >= 2 && w.elapsed() < 1200 ? kFenceDroppedContextSwitch : 0;
  });
  CHECK(fenced_write64(w.map, PowerControl::Gmu, w.time, 0x8a0, 5, kFenceDroppedContextSwitch) == FencedWrite::Delayed);
}

void test_wrapper_direct() {
  RegisterModel gpu("gpu", 0x90000), gmu("gmu", 0x10);
  AdrenoGmuRegisterMap map;
  AdrenoGmuRegisterMap::Spaces spaces{&gpu, &gmu, reg::gmu::kGpuGmuAoGmuCgcModeCntl * 4};
  CHECK(map.bind(*find_chip(0x06010000, {}), PowerControl::Wrapper, spaces) == AdrenoGmuRegisterMap::Status::Ok);
  drivertest::FakeDriverTime time;
  CHECK(fenced_write(map, PowerControl::Wrapper, time, kRbWptr, 7, kFenceDroppedWrite) == FencedWrite::Ok);
  CHECK(gpu.wrote_exactly({{kRbWptr * 4, 7}}) && gmu.accesses().empty() && map.bad_accesses() == 0);
}

void test_keepalive() {
  World a650(0x06050002);
  set_keepalive(a650.map, true);
  set_preempt_keepalive(a650.map, true);
  set_keepalive(a650.map, false);
  CHECK(a650.gmu.wrote_exactly({{a650.map.gmu_byte(0x1f8c3), 1}, {a650.map.gmu_byte(0x1f8c4), 1}, {a650.map.gmu_byte(0x1f8c3), 0}}));
  RegisterModel gpu("gpu", 0x60000), gmu("gmu", 0x30000);
  AdrenoGmuRegisterMap map;
  AdrenoGmuRegisterMap::Spaces spaces{&gpu, &gmu, kGmuOffset};
  CHECK(map.bind(*find_chip(0x44050001, {}), PowerControl::Gmu, spaces) == AdrenoGmuRegisterMap::Status::Ok);
  set_keepalive(map, true);
  set_preempt_keepalive(map, false);
  CHECK(gmu.wrote_exactly({{map.gmu_byte(0x1f7e4), 1}, {map.gmu_byte(0x1f7e5), 0}}));
}

void test_fence_allow() {
  World w(0x06050002);
  const uint64_t ctrl = w.map.gmu_byte(reg::gmu::kGmuAoAhbFenceCtrl);
  w.gmu.define(ctrl).script({1, 1, 0});
  CHECK(wait_fence_allow(w.map, w.time));
  CHECK(w.gmu.read_count(ctrl) == 3);
  w.gmu.poke(ctrl, 1);
  const uint64_t start = w.time.now_us();
  CHECK(!wait_fence_allow(w.map, w.time));
  CHECK(w.time.now_us() - start >= 100 && w.time.now_us() - start <= 102);
}

// Against the fence model of tests/FakeAdrenoGmuFence.hpp: an IFPC collapse closes the fence, the first fenced write is dropped and wakes the
// GMU, a retry lands once the fence reopens; the keepalive holds a collapse off and wakes a collapsed GMU; context-switch registers flag bit 1.
void test_fence_model() {
  using drivertest::FakeAdrenoGmuFence;
  RegisterModel gpu("gpu", 0x90000), gmu("gmu", 0x30000), rscc("rscc", 0x10000);
  drivertest::FakeDriverTime time;
  AdrenoGmuRegisterMap map;
  AdrenoGmuRegisterMap::Spaces spaces{&gpu, &gmu, kGmuOffset, &rscc};
  CHECK(map.bind(*find_chip(0x43050a01, {}), PowerControl::Gmu, spaces) == AdrenoGmuRegisterMap::Status::Ok);
  FakeAdrenoGmuFence fence(gpu, gmu, kGmuOffset, time, map.set().keepalive, {kRbWptr});
  // The boot programs the range (section 7.4 step 7) and allow mode.
  map.gmu_write(reg::gmu::kGmuAhbFenceRange0, 0x80000000u | 0x32u << 18 | map.set().cp_context_switch_cntl);
  map.gmu_write(reg::gmu::kGmuAoAhbFenceCtrl, 0);
  fence.watch_range();
  // Open fence: lands at once.
  CHECK(fenced_write(map, PowerControl::Gmu, time, kRbWptr, 0x10, kFenceDroppedWrite) == FencedWrite::Ok);
  CHECK(fence.value(kRbWptr) == 0x10 && fence.dropped == 0);
  // Collapsed: dropped, the GMU wakes 35 us later, a retry lands.
  CHECK(fence.collapse() && fence.closed());
  const uint64_t before = time.now_us();
  CHECK(fenced_write(map, PowerControl::Gmu, time, kRbWptr, 0x20, kFenceDroppedWrite) == FencedWrite::Ok);
  CHECK(fence.value(kRbWptr) == 0x20 && fence.wakes == 1 && fence.dropped >= 1 && !fence.closed());
  CHECK(time.now_us() - before >= 35 && time.now_us() - before <= 35 + kFenceRetryDelayUs);
  CHECK((map.gmu_read(reg::gmu::kGmuAhbFenceStatus) & kFenceDroppedWrite) == 0);
  // A context-switch register (64-bit) in the range: drops flag bit 1, both halves land.
  const uint32_t cs = map.set().cp_context_switch_cntl + 2;
  CHECK(fence.collapse());
  CHECK(fenced_write64(map, PowerControl::Gmu, time, cs, 0x0000000500000004ull, kFenceDroppedContextSwitch) == FencedWrite::Ok);
  CHECK(fence.value(cs) == 4 && fence.value(cs + 1) == 5 && fence.wakes == 2);
  // The keepalive holds a collapse off, and wakes a GMU that already collapsed; the fence then reports "allow".
  set_keepalive(map, true);
  CHECK(!fence.collapse() && fence.refused == 1);
  set_keepalive(map, false);
  CHECK(fence.collapse());
  set_keepalive(map, true);
  CHECK(wait_fence_allow(map, time) && fence.wakes == 3);
  set_keepalive(map, false);
  // A GMU that never wakes: both windows run out and the write is lost; the register keeps the old value.
  fence.never_wake = true;
  CHECK(fence.collapse());
  CHECK(fenced_write(map, PowerControl::Gmu, time, kRbWptr, 0x30, kFenceDroppedWrite) == FencedWrite::Lost);
  CHECK(fence.value(kRbWptr) == 0x20 && gpu.peek(kRbWptr * 4) == 0x20);
  set_keepalive(map, true);
  CHECK(!wait_fence_allow(map, time));
}

}  // namespace

int main() {
  test_fence_model();
  test_fence_open();
  test_fence_retries();
  test_fence_second_window();
  test_fence_lost();
  test_fence_64();
  test_wrapper_direct();
  test_keepalive();
  test_fence_allow();
  if (g_failed) {
    printf("AdrenoGmuAccessTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AdrenoGmuAccessTest: all passed\n");
  return 0;
}
