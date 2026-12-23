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

// The AUX channels and GMBUS from several threads at once (document 12.16.1): two threads on each of two AUX channels write and read
// back their own DPCD bytes, while two more read EDIDs over GMBUS. Each channel's DATA registers and each GMBUS cycle belong to one
// transaction at a time, so every value read back must be the thread's own and the sinks must never see two transfers overlap.
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <atomic>
#include <chrono>
#include <thread>
#include <vector>
#include "FakeIntelDisplaySklDdc.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklAux.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklGmbus.hpp"
#include "RegisterModel.hpp"
#include "Utility/ByteBuffer.hpp"

using namespace hardware::intel_display_skl;
using drivertest::RegisterModel;

static int g_failed = 0;
#define CHECK(...)                                                        \
  do {                                                                    \
    if (!(__VA_ARGS__)) {                                                 \
      printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__);             \
      __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED);                 \
    }                                                                     \
  } while (0)

namespace {

class HostTime final : public hardware::driver::ITimeSource {
 public:
  uint64_t now_us() const override {
    return uint64_t(std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
  }
  void delay_us(uint64_t us) override { std::this_thread::sleep_for(std::chrono::microseconds(us)); }
};

struct TestAllocator final : allocators::IAllocator {
  void* allocate(uint64_t size) override { return malloc(size); }
  void* allocate_aligned(uint64_t size, uint64_t alignment) override {
    const uint64_t al = alignment < 16 ? 16 : alignment;
    return aligned_alloc(al, (size + al - 1) / al * al);
  }
  void deallocate(void* p) override { free(p); }
};

struct Hooks final : IntelDisplaySklAuxHooks, IntelDisplaySklGmbusHooks {
  std::atomic<int> aux_depth[2] = {0, 0};
  std::atomic<uint32_t> overlaps{0}, gmbus_holders{0};
  bool aux_begin(uint8_t channel, bool) override {
    if (aux_depth[channel].fetch_add(1) != 0) overlaps.fetch_add(1);
    return true;
  }
  void aux_end(uint8_t channel, bool) override { aux_depth[channel].fetch_sub(1); }
  bool gmbus_power(bool on) override {
    if (on && gmbus_holders.fetch_add(1) != 0) overlaps.fetch_add(1);
    if (!on) gmbus_holders.fetch_sub(1);
    return true;
  }
};

void test_threads() {
  RegisterModel r("ddc", 0x200000);
  HostTime time;
  Hooks hooks;
  DisplayInfo info;
  info.platform = Platform::Skylake;
  info.version = 9;
  IntelDisplaySklAux aux(r, time, info, hooks);
  ddcfake::FakeAuxSink sink0(r, IntelDisplaySklAux::ctl_offset(info, 0)), sink1(r, IntelDisplaySklAux::ctl_offset(info, 1));
  ddcfake::FakeAuxSink* sinks[2] = {&sink0, &sink1};
  IntelDisplaySklClockGating gating(r, info, PchType::Spt);
  IntelDisplaySklGmbus gmbus(r, time, info, PchType::Spt, gating, hooks);
  ddcfake::FakeGmbus fake(r);
  fake.pins[4].add_edid(ddcfake::make_edid(1));
  fake.pins[5].add_edid(ddcfake::make_edid(0));
  TestAllocator alloc;

  constexpr uint32_t kEach = 150;
  std::atomic<uint32_t> failed{0}, wrong{0};
  std::vector<std::thread> threads;
  for (uint32_t t = 0; t < 4; ++t) {
    threads.emplace_back([&, t] {
      IntelDisplaySklAuxChannel channel(aux, time, uint8_t(t / 2));
      for (uint32_t i = 0; i < kEach; ++i) {
        uint8_t data[6];
        for (uint32_t k = 0; k < 6; ++k) data[k] = uint8_t(t * 50 + i + k);
        const uint32_t address = 0x1000 * (t + 1) + (i % 64) * 8;
        if (!channel.dpcd_write(address, ConstByteView(data, 6))) failed.fetch_add(1);
        uint8_t back[6] = {};
        if (!channel.dpcd_read(address, ByteView(back, 6))) failed.fetch_add(1);
        else if (!ConstByteView(back, 6).equals(ConstByteView(data, 6))) wrong.fetch_add(1);
      }
    });
  }
  const std::vector<uint8_t> edid4 = ddcfake::make_edid(1), edid5 = ddcfake::make_edid(0);
  for (uint32_t t = 0; t < 2; ++t) {
    threads.emplace_back([&, t] {
      IntelDisplaySklGmbusBus bus(gmbus, uint8_t(4 + t));
      const std::vector<uint8_t>& want = t == 0 ? edid4 : edid5;
      for (uint32_t i = 0; i < kEach / 5; ++i) {
        ByteBuffer edid(alloc);
        if (!hardware::i2c_edid::read(bus, &edid)) failed.fetch_add(1);
        else if (!edid.view().equals(ConstByteView(want.data(), want.size()))) wrong.fetch_add(1);
      }
    });
  }
  for (std::thread& thread : threads) thread.join();
  CHECK(failed.load() == 0);
  CHECK(wrong.load() == 0);
  CHECK(hooks.overlaps.load() == 0);
  CHECK(sinks[0]->transfers == 2 * kEach * 2 && sinks[1]->transfers == 2 * kEach * 2);
}

}  // namespace

int main() {
  test_threads();
  if (g_failed) {
    printf("IntelDisplaySklDdcThreadsTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelDisplaySklDdcThreadsTest: all passed\n");
  return 0;
}
