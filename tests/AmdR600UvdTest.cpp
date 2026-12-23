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

// The UVD bring-up of the R600/R700 unit (R600R700/AmdR600Uvd, docs/Hardware/AMD/R600R700.md 13.1) against a register model, a VRAM
// window and the made-up UVD block of tests/FakeAmdR600Uvd.hpp: which chips have UVD, the firmware file and its checks, the buffer size
// and alignment, the memory checks (window, alignment, 256 MiB segment, ring), the resume of UVD 1.0 (RV670) and 2.2 (RV730) register
// by register with the firmware in VRAM, the start with its clocks, ring test, initial packets and the chip fixes of RV610, RV670 and
// RV740, fences and the IB test with the kernel's create and destroy messages through the RadeonKmsCore scheduler (UVD 1.0 and 2.2),
// from several threads, and the failures: no VCPU (with the retry pulses), a VCPU that needs retries, clock failures, a failing ring
// test, a failing IB test, stop with pending fences, and every truncated firmware image.
#include <stdint.h>
#include <stdio.h>
#include <atomic>
#include <mutex>
#include <thread>
#include <utility>
#include <vector>
#include "DmaArena.hpp"
#include "FakeAmdR600Uvd.hpp"
#include "FakeAmdR600Vram.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Cp.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Uvd.hpp"
#include "RegisterModel.hpp"

using namespace hardware;
using namespace hardware::amd_r600;
using namespace drivertest;
using amd_radeon::RingIndex;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

constexpr uint64_t kVramMc = 0x10000000;           // the MC address of the VRAM window's offset 0
constexpr uint64_t kVramBytes = 4ull << 20;
constexpr uint32_t kFirmwareBytes = 0x2F00 + 3;   // not a multiple of 4: the padded last word

class FakeClocks final : public IAmdR600UvdClocks {
 public:
  bool set_uvd_clocks(uint32_t vclk, uint32_t dclk) override {
    std::lock_guard<std::mutex> guard(mutex);   // the IB test may run in several threads
    calls.push_back({vclk, dclk});
    return fail_at < 0 || static_cast<int>(calls.size()) - 1 != fail_at;
  }
  std::vector<std::pair<uint32_t, uint32_t>> calls;
  int fail_at = -1;
  std::mutex mutex;
};

std::vector<uint8_t> firmware_image(uint32_t bytes) {
  std::vector<uint8_t> image(bytes);
  for (uint32_t i = 0; i < bytes; ++i) image[i] = static_cast<uint8_t>(0x5A ^ (i * 13) ^ (i >> 8));
  return image;
}

struct Rig {
  explicit Rig(AmdR600Chip c, uint32_t firmware_bytes = kFirmwareBytes)
      : chip(c), mmio(bar, chip, time), uvd_model(bar, chip.radeon().at_least(Family::RV730)), engine(mmio, arena),
        packets(chip, writeback), pool(arena), scheduler(chip.radeon(), packets, pool, nullptr) {
    image = firmware_image(firmware_bytes);
    const char* name = chip.firmware_names().uvd;
    images.push_back({StringView(name ? name : "none"), ConstByteView(image.data(), image.size())});
    source = driver::MemoryFirmwareSource(ArrayView<const driver::MemoryFirmwareSource::Image>(images.data(), images.size()));
    uvd_model.resolve = [this](uint64_t address, uint64_t bytes) -> uint8_t* {
      if (address >= kVramMc && address - kVramMc < kVramBytes && bytes <= kVramBytes - (address - kVramMc)) {
        return vram.data() + (address - kVramMc);
      }
      return reinterpret_cast<uint8_t*>(static_cast<uintptr_t>(address));   // DMA memory: bus address = host address (DmaArena)
    };
    uvd_model.on_trap = [this] { (void)engine.fences().process(); };
    (void)ring_memory.allocate(arena, kUvdRingBytes, 4096, driver::DmaZone::Below4G);
    (void)pool_memory.allocate(arena, amd_radeon::ib_pool::kBytes, 4096, driver::DmaZone::Below4G);
  }
  ArrayView<uint32_t> ring_words() {
    return ArrayView<uint32_t>(reinterpret_cast<uint32_t*>(ring_memory.view().data()), ring_memory.size() / 4);
  }
  AmdR600UvdStatus prepare(uint64_t buffer_mc = kVramMc) {
    AmdR600UvdStatus s = engine.fetch(source);
    if (s != AmdR600UvdStatus::Ok) return s;
    window.emplace(vram, buffer_mc - kVramMc, engine.buffer_bytes());
    return engine.set_memory(window.value(), buffer_mc, ring_words(), ring_memory.bus());
  }
  // Start, then the ring in the scheduler as the sequence driver attaches it.
  AmdR600UvdStatus bring_up() {
    AmdR600UvdStatus s = prepare();
    if (s == AmdR600UvdStatus::Ok) s = engine.load();
    if (s == AmdR600UvdStatus::Ok) s = engine.start(clocks);
    if (s == AmdR600UvdStatus::Ok) {
      CHECK(pool.init(ArrayView<uint32_t>(reinterpret_cast<uint32_t*>(pool_memory.view().data()), pool_memory.size() / 4),
                      pool_memory.bus()));
      packets.set_uvd(engine.packets());
      scheduler.attach(RingIndex::Uvd, engine.ring(), engine.fences());
    }
    return s;
  }
  uint32_t vram32(uint64_t offset) { return static_cast<uint32_t>(vram.read(offset, 4)); }

  FakeDriverTime time;
  RegisterModel bar{"bar2", 0x10000};
  FakeAmdR600Vram vram{kVramBytes};
  DmaArena arena{16ull << 20};
  AmdR600Chip chip;
  AmdR600Mmio mmio;
  FakeAmdR600Uvd uvd_model;
  AmdR600UvdEngine engine;
  AmdR600Writeback writeback;
  AmdR600CpPackets packets;
  amd_radeon::AmdRadeonIbPool pool;
  amd_radeon::AmdRadeonScheduler scheduler;
  FakeClocks clocks;
  driver::DmaBuffer ring_memory, pool_memory;
  Optional<driver::RegisterWindow> window;
  std::vector<uint8_t> image;
  std::vector<driver::MemoryFirmwareSource::Image> images;
  driver::MemoryFirmwareSource source{ArrayView<const driver::MemoryFirmwareSource::Image>()};
};

AmdR600Chip chip(Family f, uint16_t id, bool igp = false) { return AmdR600Chip::for_tests(f, id, igp); }

uint64_t page_align(uint64_t v) { return (v + 4095) & ~uint64_t{4095}; }

void test_presence() {
  Rig r600(chip(Family::R600, 0x9400));
  CHECK(!r600.engine.present() && r600.engine.fetch(r600.source) == AmdR600UvdStatus::Absent && !r600.engine.fetched());
  Rig rs780_no_uvd(chip(Family::RS780, 0x9616, true));
  CHECK(!rs780_no_uvd.engine.present() && rs780_no_uvd.engine.fetch(rs780_no_uvd.source) == AmdR600UvdStatus::Absent);
  Rig rs780(chip(Family::RS780, 0x9610, true));
  CHECK(rs780.engine.present() && rs780.engine.version() == amd_radeon::UvdVersion::V1_0);
  Rig rv770(chip(Family::RV770, 0x9440));
  CHECK(rv770.engine.version() == amd_radeon::UvdVersion::V1_0);
  Rig rv730(chip(Family::RV730, 0x9490));
  CHECK(rv730.engine.version() == amd_radeon::UvdVersion::V2_2);
  Rig rv710(chip(Family::RV710, 0x9540));
  CHECK(rv710.engine.version() == amd_radeon::UvdVersion::V2_2);
  CHECK(uvd_status_name(AmdR600UvdStatus::NotResponding)[0] != '?');
}

void test_fetch() {
  Rig r(chip(Family::RV670, 0x9501));
  CHECK(r.engine.buffer_bytes() == 0 && r.engine.buffer_alignment() == 0);
  CHECK(r.engine.load() == AmdR600UvdStatus::NotFetched && r.engine.start(r.clocks) == AmdR600UvdStatus::NotFetched);
  CHECK(r.clocks.calls.empty());
  // The file of 8.1 (radeon/R600_uvd.bin for RV670), missing.
  driver::MemoryFirmwareSource empty{ArrayView<const driver::MemoryFirmwareSource::Image>()};
  CHECK(r.engine.fetch(empty) == AmdR600UvdStatus::NoFirmware && !r.engine.fetched());
  CHECK(StringView(r.chip.firmware_names().uvd).equals(StringView("radeon/R600_uvd.bin")));
  CHECK(r.engine.fetch(r.source) == AmdR600UvdStatus::Ok && r.engine.fetched());
  // 13.1: align_4KiB(firmware + 8) + 200 KiB stack + 256 KiB heap + 10 x 50 KiB sessions; the alignment the next power of two.
  const uint64_t bytes = page_align(kFirmwareBytes + 8) + 200 * 1024 + 256 * 1024 + 10 * 50 * 1024;
  CHECK(r.engine.buffer_bytes() == bytes);
  CHECK(r.engine.buffer_alignment() == 1ull << 20 && r.engine.buffer_alignment() >= bytes);
  CHECK(r.engine.fence_offset() == ((kFirmwareBytes + 7) & ~7u) && r.engine.message_offset() == bytes - 4096);
  r.engine.clear();
  CHECK(!r.engine.fetched() && r.engine.buffer_bytes() == 0);
  // Every truncation of the image: up to 0x200 bytes it cannot be UVD firmware; above, it is accepted (no header to check: 8.1).
  for (uint32_t size = 0; size <= 0x240; size += 4) {
    Rig t(chip(Family::RV670, 0x9501), size == 0 ? 1 : size);
    const AmdR600UvdStatus s = t.engine.fetch(t.source);
    CHECK(s == (size <= 0x200 ? AmdR600UvdStatus::BadFirmware : AmdR600UvdStatus::Ok));
    CHECK(t.engine.fetched() == (s == AmdR600UvdStatus::Ok));
  }
}

void test_memory_checks() {
  Rig r(chip(Family::RV670, 0x9501));
  CHECK(r.engine.set_memory(r.vram, kVramMc, r.ring_words(), r.ring_memory.bus()) == AmdR600UvdStatus::NotFetched);
  CHECK(r.engine.fetch(r.source) == AmdR600UvdStatus::Ok);
  const uint64_t bytes = r.engine.buffer_bytes();
  driver::RegisterWindow small(r.vram, 0, bytes - 4);
  CHECK(r.engine.set_memory(small, kVramMc, r.ring_words(), r.ring_memory.bus()) == AmdR600UvdStatus::BadBuffer);
  driver::RegisterWindow whole(r.vram, 0, bytes);
  CHECK(r.engine.set_memory(whole, kVramMc + 8, r.ring_words(), r.ring_memory.bus()) == AmdR600UvdStatus::BadBuffer);   // not 4 KiB
  CHECK(r.engine.set_memory(whole, 0x10000000ull - 4096, r.ring_words(), r.ring_memory.bus()) == AmdR600UvdStatus::BadBuffer);  // 256 MiB
  CHECK(r.engine.set_memory(whole, (1ull << 40) - 4096, r.ring_words(), r.ring_memory.bus()) == AmdR600UvdStatus::BadBuffer);   // 40 bits
  CHECK(r.engine.set_memory(whole, kVramMc, r.ring_words().first(512), r.ring_memory.bus()) == AmdR600UvdStatus::BadRing);
  CHECK(r.engine.set_memory(whole, kVramMc, r.ring_words(), r.ring_memory.bus() + 4) == AmdR600UvdStatus::BadRing);
  CHECK(r.engine.set_memory(whole, kVramMc, r.ring_words(), 1ull << 40) == AmdR600UvdStatus::BadRing);
  CHECK(r.engine.load() == AmdR600UvdStatus::NoMemory && r.engine.packets() == nullptr);
  CHECK(r.engine.set_memory(whole, kVramMc, r.ring_words(), r.ring_memory.bus()) == AmdR600UvdStatus::Ok);
  CHECK(r.engine.packets() != nullptr);
}

void test_resume_uvd10() {
  Rig r(chip(Family::RV670, 0x9501));
  // Leave junk in VRAM: the load must clear everything after the firmware.
  for (uint64_t o = 0; o < 2ull << 20; o += 4) r.vram.write(o, 4, 0xDEADBEEF);
  CHECK(r.prepare() == AmdR600UvdStatus::Ok);
  CHECK(r.engine.load() == AmdR600UvdStatus::Ok);
  // The image at offset 0, byte for byte; the padded last word; zeros to the end.
  bool same = true;
  for (uint32_t i = 0; i < kFirmwareBytes; ++i) same &= r.vram.data()[i] == r.image[i];
  CHECK(same);
  CHECK(r.vram.data()[kFirmwareBytes] == 0);
  bool zero = true;
  for (uint64_t o = page_align(kFirmwareBytes); o < r.engine.buffer_bytes(); o += 4) zero &= r.vram32(o) == 0;
  CHECK(zero);
  CHECK(r.vram32(r.engine.buffer_bytes()) == 0xDEADBEEF);   // nothing past the buffer
  // 13.1 resume, UVD 1.0: OFFSET0 = (address >> 3) + 16, SIZE0 = align_4KiB(firmware) >> 3, then heap and stack windows.
  const uint32_t off0 = static_cast<uint32_t>((kVramMc >> 3) + 16), size0 = static_cast<uint32_t>(page_align(kFirmwareBytes) >> 3);
  CHECK(r.bar.peek(0xF608) == off0 && r.bar.peek(0xF60C) == size0);
  CHECK(r.bar.peek(0xF610) == off0 + size0 && r.bar.peek(0xF614) == (256u * 1024) >> 3);
  CHECK(r.bar.peek(0xF618) == off0 + size0 + ((256u * 1024) >> 3) && r.bar.peek(0xF61C) == (200u * 1024 + 10 * 50 * 1024) >> 3);
  CHECK(r.bar.peek(0xF594) == ((1u << 12) | 1u));                 // UVD_LMI_ADDR_EXT: bits 31:28 = 1
  CHECK(r.bar.peek(0xF498) == ((0x9u << 16) | (1u << 31)));       // UVD_LMI_EXT40_ADDR: bits 39:32 = 0, index 9
  const uint32_t first = uint32_t{r.image[0]} | uint32_t{r.image[1]} << 8 | uint32_t{r.image[2]} << 16 | uint32_t{r.image[3]} << 24;
  CHECK(r.bar.peek(0xF51C) == first);                             // UVD_FW_START
  CHECK(r.bar.writes_to(0xF4D4).empty());                          // no chip id on 1.0
}

void test_resume_uvd22() {
  Rig r(chip(Family::RV730, 0x9490));
  CHECK(r.prepare() == AmdR600UvdStatus::Ok && r.engine.load() == AmdR600UvdStatus::Ok);
  const uint32_t off0 = static_cast<uint32_t>(kVramMc >> 3), size0 = static_cast<uint32_t>(page_align(kFirmwareBytes + 4) >> 3);
  CHECK(r.bar.peek(0xF4D8) == off0 && r.bar.peek(0xF4DC) == size0);
  CHECK(r.bar.peek(0xF4E0) == off0 + size0 && r.bar.peek(0xF4E4) == (256u * 1024) >> 3);
  CHECK(r.bar.peek(0xF4EC) == (200u * 1024 + 10 * 50 * 1024) >> 3);
  CHECK(r.bar.peek(0xF4D4) == 0x01000006);                        // UVD_VCPU_CHIP_ID of RV730
  CHECK(r.bar.writes_to(0xF51C).empty() && r.bar.writes_to(0xF608).empty());
  Rig rv710(chip(Family::RV710, 0x9540));
  CHECK(rv710.prepare() == AmdR600UvdStatus::Ok && rv710.engine.load() == AmdR600UvdStatus::Ok && rv710.bar.peek(0xF4D4) == 0x01000005);
  Rig rv740(chip(Family::RV740, 0x94B3));
  CHECK(rv740.prepare() == AmdR600UvdStatus::Ok && rv740.engine.load() == AmdR600UvdStatus::Ok && rv740.bar.peek(0xF4D4) == 0x01000007);
}

void test_start(Family family, uint16_t id) {
  Rig r(chip(family, id));
  CHECK(r.bring_up() == AmdR600UvdStatus::Ok);
  CHECK(r.engine.started());
  const bool rv740 = family == Family::RV740;
  // Step 1 and 13: the bring-up clocks, then 0/0.
  CHECK(r.clocks.calls.size() == 2);
  CHECK(r.clocks.calls[0] == (rv740 ? std::pair<uint32_t, uint32_t>{53300, 40000} : std::pair<uint32_t, uint32_t>{10000, 10000}));
  CHECK(r.clocks.calls[1] == (std::pair<uint32_t, uint32_t>{0, 0}));
  CHECK((r.bar.peek(0x0E60) & (1u << 18)) == 0);                  // out of the system reset
  CHECK(r.bar.peek(0xF6BC) == 2 && r.bar.peek(0xF680) == 0);      // VCPU running, all resets released
  CHECK((r.bar.peek(0xF500) & 6u) == 6u);                          // interrupts on
  CHECK((r.bar.peek(0xF6A4) & 0x11F1Fu) == ((1u << 8) | 12u));     // ring released, 4 KiB
  CHECK(r.bar.peek(0xF68C) == static_cast<uint32_t>(r.ring_memory.bus()));
  CHECK(r.bar.peek(0xF6F4) == 0xDEADBEEF);                         // the ring test's write
  CHECK(r.bar.peek(0xF400) == 3 && r.bar.peek(0xF6C0) == 8 && r.bar.peek(0xF6C8) == 0xFFFFF);   // the initial packets
  CHECK(r.uvd_model.unknown() == 0 && r.uvd_model.bad_addresses() == 0);
  // The chip fixes of 13.1 and 16.
  const bool granularity = family == Family::RV610 || family == Family::RV630 || family == Family::RV620;
  const bool write_clean = granularity || family == Family::RV670 || family == Family::RV635;
  CHECK(((r.bar.peek(0xF660) & 0x10u) != 0) == write_clean);
  if (granularity) {
    const std::vector<uint64_t> mc = r.bar.writes_to(0x2000);
    CHECK(mc.size() == 3 && mc[0] == 0 && mc[1] == 0x10 && mc[2] == 0x1F);
    CHECK(r.bar.peek(0x2348) == 0x3F);
  } else {
    CHECK(r.bar.writes_to(0x2000).empty() && r.bar.writes_to(0x2348).empty());
  }
}

void test_ib_test(Family family, uint16_t id) {
  Rig r(chip(family, id));
  CHECK(r.bring_up() == AmdR600UvdStatus::Ok);
  r.clocks.calls.clear();
  CHECK(r.engine.ib_test(r.scheduler, r.pool, r.clocks) == AmdR600UvdStatus::Ok);
  CHECK(r.clocks.calls.size() == 2 && r.clocks.calls[0] == (std::pair<uint32_t, uint32_t>{53300, 40000}) &&
        r.clocks.calls[1] == (std::pair<uint32_t, uint32_t>{0, 0}));
  const std::vector<FakeAmdR600Uvd::Message>& m = r.uvd_model.messages();
  CHECK(m.size() == 2);
  if (m.size() == 2) {
    CHECK(m[0].size == 0xDE4 && m[0].type == 0 && m[0].handle == 1 && m[0].width == 1920 && m[0].height == 1088);
    CHECK(m[1].size == 0xDE4 && m[1].type == 2 && m[1].handle == 1 && m[1].width == 0);
  }
  CHECK(r.uvd_model.handles().empty() && r.uvd_model.ibs() == 2 && r.uvd_model.traps() == 2 && r.uvd_model.fences() == 2);
  CHECK(r.engine.fences().last_complete() == r.engine.fences().last_emitted() && r.engine.fences().last_emitted() == 2);
  CHECK(r.vram32(r.engine.fence_offset()) == 2);   // the fence word in the VCPU buffer
  CHECK(r.packets.misrouted() == 0);
  // The message the VCPU read lies in the last page of the buffer.
  CHECK(r.vram32(r.engine.message_offset() + 4) == 2 && r.vram32(r.engine.message_offset() + 8) == 1);
  // Work from several threads (the message page is shared: one message at a time).
  std::atomic<int> failures{0};
  std::vector<std::thread> threads;
  for (int t = 0; t < 4; ++t) {
    threads.emplace_back([&] {
      for (int i = 0; i < 4; ++i) {
        if (r.engine.ib_test(r.scheduler, r.pool, r.clocks) != AmdR600UvdStatus::Ok) ++failures;
      }
    });
  }
  for (std::thread& t : threads) t.join();
  CHECK(failures == 0);
  CHECK(r.uvd_model.messages().size() == 2 + 32 && r.uvd_model.handles().empty());
  // One test at a time: every raise of the decode clocks is followed by its own 0/0 before the next raise.
  bool paired = r.clocks.calls.size() % 2 == 0;
  for (size_t i = 0; i + 1 < r.clocks.calls.size(); i += 2) {
    paired &= r.clocks.calls[i].first == 53300 && r.clocks.calls[i + 1].first == 0;
  }
  CHECK(paired);
  CHECK(r.engine.fences().last_complete() == 2 + 32);
  r.engine.stop();
  CHECK(!r.engine.started() && r.bar.peek(0xF660) == 0 && r.bar.peek(0xF6A4) == 0x11010101);
  CHECK(r.engine.ib_test(r.scheduler, r.pool, r.clocks) == AmdR600UvdStatus::NotStarted);
}

void test_failures() {
  {  // The VCPU never runs: 10 rounds of 100 polls with a reset pulse after each, then stopped, clocks off.
    Rig r(chip(Family::RV670, 0x9501));
    r.uvd_model.boot_after = 1000;
    CHECK(r.bring_up() == AmdR600UvdStatus::NotResponding && !r.engine.started());
    CHECK(r.uvd_model.pulses() == 1 + 10 + 1);   // step 4, the ten retry pulses, the stop
    CHECK(r.clocks.calls.size() == 2 && r.clocks.calls[1] == (std::pair<uint32_t, uint32_t>{0, 0}));
    CHECK(r.bar.peek(0xF660) == 0 && (r.bar.peek(0xF680) & 8u) != 0);   // VCPU clock off, in reset
  }
  {  // The VCPU needs two retries.
    Rig r(chip(Family::RV670, 0x9501));
    r.uvd_model.boot_after = 3;
    CHECK(r.bring_up() == AmdR600UvdStatus::Ok && r.engine.started() && r.uvd_model.pulses() == 3);
  }
  {  // The bring-up clocks fail: nothing started, the clocks put to sleep.
    Rig r(chip(Family::RV670, 0x9501));
    r.clocks.fail_at = 0;
    CHECK(r.bring_up() == AmdR600UvdStatus::ClockFailed && !r.engine.started());
    CHECK(r.clocks.calls.size() == 2 && r.clocks.calls[1] == (std::pair<uint32_t, uint32_t>{0, 0}));
    CHECK(r.bar.writes_to(0xF680).empty());
  }
  {  // The clocks cannot be lowered after start: stopped.
    Rig r(chip(Family::RV670, 0x9501));
    r.clocks.fail_at = 1;
    CHECK(r.bring_up() == AmdR600UvdStatus::ClockFailed && !r.engine.started() && r.bar.peek(0xF660) == 0);
  }
  {  // The ring does not write UVD_CONTEXT_ID.
    Rig r(chip(Family::RV670, 0x9501));
    r.uvd_model.drop_context_writes = true;
    CHECK(r.bring_up() == AmdR600UvdStatus::RingTestFailed && !r.engine.started());
    CHECK(r.bar.peek(0xF660) == 0 && r.bar.peek(0xF6A4) == 0x11010101);
    CHECK(r.clocks.calls.back() == (std::pair<uint32_t, uint32_t>{0, 0}));
    CHECK(r.bar.writes_to(0xF400).empty());   // no initial packets after a failed test
  }
  {  // A hung ring: the ring test times out the same way.
    Rig r(chip(Family::RV730, 0x9490));
    r.uvd_model.hung = true;
    CHECK(r.bring_up() == AmdR600UvdStatus::RingTestFailed);
  }
  {  // The VCPU never answers a message: the IB test fails after 1 s, the clocks go off, pending work fails at stop.
    Rig r(chip(Family::RV670, 0x9501));
    CHECK(r.bring_up() == AmdR600UvdStatus::Ok);
    r.uvd_model.ignore_messages = true;
    r.clocks.calls.clear();
    CHECK(r.engine.ib_test(r.scheduler, r.pool, r.clocks) == AmdR600UvdStatus::IbTestFailed);
    CHECK(r.clocks.calls.back() == (std::pair<uint32_t, uint32_t>{0, 0}));
    CHECK(r.engine.fences().last_complete() < r.engine.fences().last_emitted());
    r.scheduler.detach(RingIndex::Uvd);
    r.engine.stop();
    CHECK(r.engine.fences().last_complete() == r.engine.fences().last_emitted());   // completed as failed
  }
  {  // The decode clocks of the IB test fail.
    Rig r(chip(Family::RV670, 0x9501));
    CHECK(r.bring_up() == AmdR600UvdStatus::Ok);
    r.clocks.fail_at = static_cast<int>(r.clocks.calls.size());
    CHECK(r.engine.ib_test(r.scheduler, r.pool, r.clocks) == AmdR600UvdStatus::ClockFailed);
    CHECK(r.uvd_model.messages().empty());
  }
  {  // A dead window: the copy reads back all-ones.
    Rig r(chip(Family::RV670, 0x9501));
    CHECK(r.engine.fetch(r.source) == AmdR600UvdStatus::Ok);
    RegisterModel dead("dead", 4ull << 20);
    dead.set_dead(true);
    CHECK(r.engine.set_memory(dead, kVramMc, r.ring_words(), r.ring_memory.bus()) == AmdR600UvdStatus::Ok);
    CHECK(r.engine.load() == AmdR600UvdStatus::DeviceLost);
  }
}

}  // namespace

int main() {
  test_presence();
  test_fetch();
  test_memory_checks();
  test_resume_uvd10();
  test_resume_uvd22();
  test_start(Family::RV610, 0x94C1);
  test_start(Family::RV670, 0x9501);
  test_start(Family::RS780, 0x9610);
  test_start(Family::RV770, 0x9440);
  test_start(Family::RV740, 0x94B3);
  test_ib_test(Family::RV670, 0x9501);
  test_ib_test(Family::RV730, 0x9490);
  test_failures();
  if (g_failed) {
    printf("AmdR600UvdTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdR600UvdTest: all passed\n");
  return 0;
}
