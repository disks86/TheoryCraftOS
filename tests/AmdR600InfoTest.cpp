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

// The section 17 information queries of an R600/R700 (R600R700/AmdR600Info, docs/Hardware/AMD/R600R700.md 17 and 6.6) through
// RadeonKmsCore's AmdRadeonInfo, on the made-up board of tests/FakeAmdR600Board.hpp after the whole start-up: the facts (tiling word
// as written to GB_TILING_CONFIG, backends, tile pipes, backend map, quad pipes, crystal, maximum engine clock) on RV670 and RV770;
// acceleration and ring readiness (GFX, DMA only on R7xx, UVD off without the block) before init, while running, while suspended and
// after teardown and without microcode; the timestamp through the RLC capture; the temperature of 15.6 (none on R600); the clocks of
// DPM or the firmware defaults; VRAM and GTT usage following allocations; the reset counter after recover(); CRTC objects; READ_REG
// of exactly the 6.6 list; every request from 4 threads at once.
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <atomic>
#include <map>
#include <mutex>
#include <thread>
#include <vector>
#include "FakeAmdR600Board.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Info.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Reset.hpp"

using namespace hardware;
using namespace hardware::amd_r600;
using namespace drivertest;
namespace info = amd_radeon::info;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

// User memory: one 128-byte slot per pointer value, per thread object.
class UserMemory final : public amd_radeon::IAmdRadeonUserMemory {
 public:
  bool copy_from_user(uint64_t address, ByteView out) override {
    if (address == 0) return false;
    uint8_t* slot = slots_[address];
    for (size_t i = 0; i < out.size() && i < 128; ++i) out[i] = slot[i];
    return true;
  }
  bool copy_to_user(uint64_t address, ConstByteView in) override {
    if (address == 0) return false;
    uint8_t* slot = slots_[address];
    for (size_t i = 0; i < in.size() && i < 128; ++i) slot[i] = in[i];
    written = in.size();
    return true;
  }
  void put(uint64_t address, uint32_t value) { memcpy(slots_[address], &value, 4); }
  uint32_t get32(uint64_t address) { uint32_t v; memcpy(&v, slots_[address], 4); return v; }
  uint64_t get64(uint64_t address) { uint64_t v; memcpy(&v, slots_[address], 8); return v; }
  size_t written = 0;

 private:
  struct Slot { uint8_t bytes[128] = {}; operator uint8_t*() { return bytes; } };
  std::map<uint64_t, Slot> slots_;
};

amd_radeon::CsError ask(amd_radeon::AmdRadeonInfo& query, UserMemory& memory, uint32_t request, uint64_t pointer = 0x1000) {
  uint8_t bytes[16] = {};
  memcpy(bytes, &request, 4);
  memcpy(bytes + 8, &pointer, 8);
  return query.query(ConstByteView(bytes, 16), memory, 7);
}
uint32_t answer32(amd_radeon::AmdRadeonInfo& query, UserMemory& memory, uint32_t request, uint32_t input = 0) {
  memory.put(0x1000, input);
  if (ask(query, memory, request) != amd_radeon::CsError::Ok) return 0xDEADBEEF;
  return memory.get32(0x1000);
}

class FakeClocks final : public IAmdR600ClockReadout {
 public:
  bool current_clocks(uint32_t* sclk, uint32_t* mclk) override {
    if (!running) return false;
    *sclk = 50000;
    *mclk = 90000;
    return true;
  }
  std::atomic<bool> running{true};
};

class FakeCrtcs final : public IAmdR600CrtcObjects {
 public:
  bool crtc_from_object(uint32_t id, uint32_t* index) override {
    if (id == 31) { *index = 0; return true; }
    if (id == 32) { *index = 1; return true; }
    return false;
  }
};

constexpr AmdR600BiosClocks kBios{2700, 77500, 100000, 0};

void test_facts(const AmdR600Chip& chip) {
  FakeAmdR600Board b(chip);
  AmdR600Asic asic(b.mmio, b.arena, b.config());
  b.asic = &asic;
  CHECK(asic.init() == AmdR600AsicStatus::Ok && asic.accelerated());
  const amd_radeon::AmdRadeonInfoFacts facts = info_facts(chip, asic.engine(), kBios);
  const AmdR600Capacity capacity = chip.capacity();
  CHECK(facts.tile_config == asic.engine().tiling_config);
  // 17: the word written to GB_TILING_CONFIG at bring-up, unchanged.
  CHECK(!b.bar.writes_to(r6::kGbTilingConfig).empty() && b.bar.writes_to(r6::kGbTilingConfig).back() == facts.tile_config);
  CHECK(facts.max_backends == capacity.backends && facts.max_tile_pipes == capacity.tile_pipes && facts.max_pipes == capacity.quad_pipes);
  CHECK(facts.backend_map == asic.engine().backend_map);
  CHECK(facts.reference_clock_10khz == 2700 && facts.max_sclk_10khz == 77500);
  AmdR600BiosClocks with_max = kBios;
  with_max.max_sclk_10khz = 85000;
  CHECK(info_facts(chip, asic.engine(), with_max).max_sclk_10khz == 85000);

  AmdR600InfoState state(asic, b.mmio, kBios, nullptr, nullptr);
  amd_radeon::AmdRadeonInfo query(chip.radeon(), facts, state);
  UserMemory memory;
  CHECK(answer32(query, memory, info::kDeviceId) == chip.device_id());
  CHECK(answer32(query, memory, info::kTilingConfig) == asic.engine().tiling_config);
  CHECK(answer32(query, memory, info::kNumBackends) == capacity.backends);
  CHECK(answer32(query, memory, info::kNumTilePipes) == capacity.tile_pipes);
  CHECK(answer32(query, memory, info::kBackendMap) == asic.engine().backend_map);
  CHECK(answer32(query, memory, info::kMaxPipes) == capacity.quad_pipes);
  CHECK(answer32(query, memory, info::kClockCrystalFreq) == 27000);   // kHz
  CHECK(answer32(query, memory, info::kMaxSclk) == 775000);
  CHECK(answer32(query, memory, info::kAccelWorking) == 1 && answer32(query, memory, info::kAccelWorking2) == 1);
  CHECK(answer32(query, memory, info::kRingWorking, amd_radeon::cs::kRingGfx) == 1);
  CHECK(answer32(query, memory, info::kRingWorking, amd_radeon::cs::kRingDma) == (chip.r7xx() ? 1u : 0u));
  CHECK(answer32(query, memory, info::kRingWorking, amd_radeon::cs::kRingUvd) == 0);   // no UVD block configured
  CHECK(answer32(query, memory, info::kRingWorking, amd_radeon::cs::kRingVce) == 0);
  CHECK(answer32(query, memory, info::kRingWorking, 9) == 0xDEADBEEF);                // not a ring
  // Cayman-only requests are refused on these chips.
  CHECK(answer32(query, memory, info::kVaStart) == 0xDEADBEEF && answer32(query, memory, info::kSiTileModeArray) == 0xDEADBEEF);

  // Timestamp (8.3): capture, then the two halves.
  b.bar.poke(r6::kRlcGpuClockCountLsb, 0x89ABCDEF);
  b.bar.poke(r6::kRlcGpuClockCountMsb, 0x1234567);
  const size_t captures = b.bar.writes_to(r6::kRlcCaptureGpuClockCount).size();
  CHECK(ask(query, memory, info::kTimestamp) == amd_radeon::CsError::Ok && memory.get64(0x1000) == 0x123456789ABCDEFull);
  CHECK(b.bar.writes_to(r6::kRlcCaptureGpuClockCount).size() == captures + 1);

  // Temperature (15.6).
  if (chip.r7xx()) {
    b.bar.poke(r7::kCgMultThermalStatus, r7::kCgMultThermalStatus_AsicT.place(61));
    CHECK(answer32(query, memory, info::kCurrentGpuTemp) == static_cast<uint32_t>(decode_r7xx_temperature(61)));
  } else {
    b.bar.poke(r6::kCgThermalStatus, r6::kCgThermalStatus_AsicT.place(58));
    CHECK(answer32(query, memory, info::kCurrentGpuTemp) == static_cast<uint32_t>(decode_rv6xx_temperature(58)));
  }
  // Clocks without DPM: the firmware defaults (MHz).
  CHECK(answer32(query, memory, info::kCurrentGpuSclk) == 775 && answer32(query, memory, info::kCurrentGpuMclk) == 1000);

  // VRAM: the firmware framebuffer plus the GART table and the scratch page; it follows allocations.
  const uint64_t vram = asic.vram_usage();
  CHECK(vram >= kDefaultReservedVram + kVramScratchBytes);
  CHECK(ask(query, memory, info::kVramUsage) == amd_radeon::CsError::Ok && memory.get64(0x1000) == vram);
  const uint64_t extra = asic.allocate_vram(1u << 20, 4096);
  CHECK(extra != 0 && asic.vram_usage() == vram + (1u << 20));
  asic.release_vram(extra);
  CHECK(asic.vram_usage() == vram);
  // GTT: the rings, the write-back page, the IH ring, the IB pool.
  const uint64_t gtt = asic.gtt_usage();
  uint64_t expected = amd_radeon::writeback::kPageBytes + kGfxRingBytes + kIhRingBytes + amd_radeon::ib_pool::kBytes;
  if (chip.r7xx()) expected += kDmaRingBytes;
  CHECK(gtt == expected);
  driver::DmaBuffer page;
  CHECK(page.allocate(b.arena, 8192, 4096, driver::DmaZone::Below4G));
  const uint64_t gpu = asic.bind_gtt(page);
  CHECK(gpu != 0 && asic.gtt_usage() == gtt + 8192);
  CHECK(ask(query, memory, info::kGttUsage) == amd_radeon::CsError::Ok && memory.get64(0x1000) == gtt + 8192);
  asic.unbind_gtt(gpu, 8192);
  CHECK(asic.gtt_usage() == gtt);
  page.release();
  CHECK(ask(query, memory, info::kNumBytesMoved) == amd_radeon::CsError::Ok && memory.get64(0x1000) == 0);
  state.note_bytes_moved(4096);
  CHECK(ask(query, memory, info::kNumBytesMoved) == amd_radeon::CsError::Ok && memory.get64(0x1000) == 4096);

  // READ_REG: exactly the 6.6 list.
  b.bar.poke(r6::kGrbmStatus, 0x11);
  b.bar.poke(r6::kGrbmStatus2, 0x22);
  b.bar.poke(r6::kSrbmStatus, 0x33);
  b.bar.poke(r6::kDmaStatusReg, 0x44);
  b.bar.poke(r6::kUvdStatus, 0x55);
  CHECK(answer32(query, memory, info::kReadReg, r6::kGrbmStatus) == 0x11);
  CHECK(answer32(query, memory, info::kReadReg, r6::kGrbmStatus2) == 0x22);
  CHECK(answer32(query, memory, info::kReadReg, r6::kSrbmStatus) == 0x33);
  CHECK(answer32(query, memory, info::kReadReg, r6::kDmaStatusReg) == 0x44);
  CHECK(answer32(query, memory, info::kReadReg, r6::kUvdStatus) == 0x55);
  const size_t reads = b.bar.read_count(r6::kGbTilingConfig);
  CHECK(answer32(query, memory, info::kReadReg, r6::kGbTilingConfig) == 0xDEADBEEF);   // not listed
  CHECK(answer32(query, memory, info::kReadReg, 0x8018) == 0xDEADBEEF);               // Evergreen's list only
  CHECK(b.bar.read_count(r6::kGbTilingConfig) == reads);
  CHECK(state.read_register(r6::kGbTilingConfig) == 0);   // the adapter refuses too, without a read
  CHECK(b.bar.read_count(r6::kGbTilingConfig) == reads);
  for (uint32_t reg : {r6::kGrbmStatus, r6::kGrbmStatus2, r6::kSrbmStatus, r6::kUvdStatus}) b.bar.poke(reg, 0);   // idle again
  b.bar.poke(r6::kDmaStatusReg, r6::kDmaStatusReg_DmaIdle.mask());

  // CRTC objects: none before mode setting, then the mode-setting layer's.
  CHECK(answer32(query, memory, info::kCrtcFromId, 31) == 0xDEADBEEF);
  FakeCrtcs crtcs;
  state.set_crtc_objects(&crtcs);
  CHECK(answer32(query, memory, info::kCrtcFromId, 32) == 1 && answer32(query, memory, info::kCrtcFromId, 31) == 0);
  CHECK(answer32(query, memory, info::kCrtcFromId, 5) == 0xDEADBEEF);

  // Reset counter: every recover() that ran.
  CHECK(answer32(query, memory, info::kGpuResetCounter) == 0);
  CHECK(asic.recover() == AmdR600AsicStatus::Ok);
  CHECK(answer32(query, memory, info::kGpuResetCounter) == 1 && asic.reset_count() == 1);

  // Suspended: nothing works, the chip is not touched for the clock counter.
  CHECK(asic.suspend() == AmdR600AsicStatus::Ok);
  const size_t before = b.bar.writes_to(r6::kRlcCaptureGpuClockCount).size();
  CHECK(answer32(query, memory, info::kAccelWorking2) == 0);
  CHECK(answer32(query, memory, info::kRingWorking, amd_radeon::cs::kRingGfx) == 0);
  CHECK(ask(query, memory, info::kTimestamp) == amd_radeon::CsError::Ok && memory.get64(0x1000) == 0);
  CHECK(b.bar.writes_to(r6::kRlcCaptureGpuClockCount).size() == before);
  CHECK(answer32(query, memory, info::kCurrentGpuTemp) == 0);
  CHECK(asic.resume() == AmdR600AsicStatus::Ok);
  CHECK(answer32(query, memory, info::kAccelWorking2) == 1);
  asic.fini();
  CHECK(answer32(query, memory, info::kAccelWorking) == 0 && answer32(query, memory, info::kRingWorking, 0) == 0);
  CHECK(asic.vram_usage() == 0 && asic.gtt_usage() == 0);
  CHECK(answer32(query, memory, info::kTilingConfig) == facts.tile_config);   // a fact, kept
}

void test_dpm_clocks() {
  const AmdR600Chip chip = AmdR600Chip::for_tests(Family::RV730, 0x9490);
  FakeAmdR600Board b(chip);
  AmdR600Asic asic(b.mmio, b.arena, b.config());
  b.asic = &asic;
  CHECK(asic.init() == AmdR600AsicStatus::Ok);
  FakeClocks clocks;
  AmdR600InfoState state(asic, b.mmio, kBios, &clocks, nullptr);
  CHECK(state.current_sclk_10khz() == 50000 && state.current_mclk_10khz() == 90000);
  clocks.running = false;   // DPM stopped: the firmware's clocks
  CHECK(state.current_sclk_10khz() == 77500 && state.current_mclk_10khz() == 100000);
  asic.fini();
}

void test_igp_and_r600() {
  {
    // RS780: the IGP's memory clock is the system's, so without a DPM readout the answer is 0 (no init needed for the default path).
    const AmdR600Chip chip = AmdR600Chip::for_tests(Family::RS780, 0x9610, true, false, false);
    FakeAmdR600Board b(chip);
    AmdR600Asic asic(b.mmio, b.arena, b.config());
    AmdR600InfoState state(asic, b.mmio, kBios, nullptr, nullptr);
    CHECK(state.current_mclk_10khz() == 0 && state.current_sclk_10khz() == 77500);
    CHECK(!state.accel_working() && !state.ring_ready(amd_radeon::RingIndex::Gfx));   // not running
  }
  const AmdR600Chip chip = AmdR600Chip::for_tests(Family::R600, 0x9400);
  FakeAmdR600Board b(chip);
  AmdR600Asic asic(b.mmio, b.arena, b.config());
  b.asic = &asic;
  CHECK(asic.init() == AmdR600AsicStatus::Ok);
  AmdR600InfoState state(asic, b.mmio, kBios, nullptr, nullptr);
  int32_t t = 1;
  CHECK(!state.temperature(&t));   // 15.6: no read-out on R600
  amd_radeon::AmdRadeonInfo query(chip.radeon(), info_facts(chip, asic.engine(), kBios), state);
  UserMemory memory;
  CHECK(answer32(query, memory, info::kCurrentGpuTemp) == 0);
  asic.fini();
}

void test_no_microcode() {
  const AmdR600Chip chip = AmdR600Chip::for_tests(Family::RV770, 0x9440);
  FakeAmdR600Board b(chip);
  b.files.clear();
  b.refresh_source();
  AmdR600Asic asic(b.mmio, b.arena, b.config());
  b.asic = &asic;
  CHECK(asic.init() == AmdR600AsicStatus::Ok && !asic.accelerated());
  AmdR600InfoState state(asic, b.mmio, kBios, nullptr, nullptr);
  CHECK(!state.accel_working() && !state.ring_ready(amd_radeon::RingIndex::Gfx) && !state.ring_ready(amd_radeon::RingIndex::Dma0));
  asic.fini();
}

void test_threads() {
  const AmdR600Chip chip = AmdR600Chip::for_tests(Family::RV770, 0x9440);
  FakeAmdR600Board b(chip);
  AmdR600Asic asic(b.mmio, b.arena, b.config());
  b.asic = &asic;
  CHECK(asic.init() == AmdR600AsicStatus::Ok);
  AmdR600InfoState state(asic, b.mmio, kBios, nullptr, nullptr);
  amd_radeon::AmdRadeonInfo query(chip.radeon(), info_facts(chip, asic.engine(), kBios), state);
  std::atomic<int> wrong{0};
  std::vector<std::thread> threads;
  for (int t = 0; t < 4; ++t) {
    threads.emplace_back([&, t] {
      UserMemory memory;
      for (int i = 0; i < 200; ++i) {
        if (answer32(query, memory, info::kTilingConfig) != asic.engine().tiling_config) ++wrong;
        if (answer32(query, memory, info::kRingWorking, 0) != 1) ++wrong;
        if (ask(query, memory, info::kTimestamp) != amd_radeon::CsError::Ok) ++wrong;
        if (ask(query, memory, info::kVramUsage) != amd_radeon::CsError::Ok) ++wrong;
        if (t == 0) {
          const uint64_t mc = asic.allocate_vram(4096, 4096);
          if (mc == 0) ++wrong;
          asic.release_vram(mc);
        }
      }
    });
  }
  for (std::thread& thread : threads) thread.join();
  CHECK(wrong == 0);
  asic.fini();
}

}  // namespace

int main() {
  test_facts(AmdR600Chip::for_tests(Family::RV670, 0x9501));
  test_facts(AmdR600Chip::for_tests(Family::RV770, 0x9440));
  test_dpm_clocks();
  test_igp_and_r600();
  test_no_microcode();
  test_threads();
  if (g_failed) {
    printf("AmdR600InfoTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdR600InfoTest: all passed\n");
  return 0;
}
