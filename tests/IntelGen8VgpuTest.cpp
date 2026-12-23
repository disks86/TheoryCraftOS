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

// GVT-g guest support (docs/Hardware/Intel/Gen8Broadwell.md 17.2): PVINFO detection and its refusals, the range checks and the
// balloons, the notifications in their write order, a page with every bit of every field flipped, and two threads announcing at once
// (the lock keeps each announcement's writes together).
#include <stdio.h>
#include <mutex>
#include <thread>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Vgpu.hpp"

using namespace hardware::intel_gen8;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

// BAR 0's register half (8 MiB) with only the PVINFO page backed; everything else reads 0 (or all-ones when `dead`).
class FakePvinfo final : public hardware::driver::IRegisterSpace {
 public:
  struct Write {
    uint32_t offset, value;
  };
  uint32_t page[kPvinfoBytes / 4] = {};
  bool dead = false;
  std::mutex mutex;
  std::vector<Write> writes;

  void guest(uint16_t major = 1, uint16_t minor = 0, uint32_t caps = kVgpuCapFullPpgtt | kVgpuCapHwspEmulation) {
    set(kPvinfoMagicOffset, static_cast<uint32_t>(kPvinfoMagic));
    set(kPvinfoMagicOffset + 4, static_cast<uint32_t>(kPvinfoMagic >> 32));
    set(kPvinfoVersionMajor, uint32_t{major} | (uint32_t{minor} << 16));
    set(kPvinfoVgpuId, 7);
    set(kPvinfoCapabilities, caps);
    set(kPvinfoMappableBase, 0x0800'0000);    // 128 MiB into a 256 MiB aperture
    set(kPvinfoMappableSize, 0x0400'0000);    // 64 MiB
    set(kPvinfoUnmappableBase, 0x2000'0000);  // 512 MiB into a 4 GiB GGTT
    set(kPvinfoUnmappableSize, 0x1000'0000);  // 256 MiB
    set(kPvinfoFenceCount, 4);
  }
  void set(uint32_t offset, uint32_t value) { page[offset / 4] = value; }

  uint64_t read(uint64_t offset, uint8_t bytes) override {
    if (dead) return ~uint64_t{0};
    if (bytes != 4 || offset < kPvinfoBase || offset >= kPvinfoBase + kPvinfoBytes) return 0;
    return page[(offset - kPvinfoBase) / 4];
  }
  void write(uint64_t offset, uint8_t bytes, uint64_t value) override {
    if (bytes != 4 || offset < kPvinfoBase || offset >= kPvinfoBase + kPvinfoBytes) return;
    std::lock_guard<std::mutex> hold(mutex);
    writes.push_back({static_cast<uint32_t>(offset - kPvinfoBase), static_cast<uint32_t>(value)});
    page[(offset - kPvinfoBase) / 4] = static_cast<uint32_t>(value);
  }
  uint64_t length() const override { return 8u << 20; }
};

class ShortSpace final : public hardware::driver::IRegisterSpace {
 public:
  uint64_t read(uint64_t, uint8_t) override { return 0; }
  void write(uint64_t, uint8_t, uint64_t) override {}
  uint64_t length() const override { return kPvinfoBase + kPvinfoBytes - 4; }
};

constexpr uint64_t kAperture = 256ull << 20;
constexpr uint64_t kGgtt = 4ull << 30;

void test_detection() {
  FakePvinfo bar;
  bool present = true;
  Gen8VgpuInfo info;
  CHECK(gen8_detect_vgpu(bar, &present, &info) == MemStatus::Ok && !present);   // bare metal

  bar.guest(1, 0);
  CHECK(gen8_detect_vgpu(bar, &present, &info) == MemStatus::Ok && present);
  CHECK(info.version_major == 1 && info.version_minor == 0 && info.vgpu_id == 7);
  CHECK(info.mappable_base == 0x0800'0000 && info.mappable_size == 0x0400'0000);
  CHECK(info.unmappable_base == 0x2000'0000 && info.unmappable_size == 0x1000'0000);
  CHECK(info.fence_count == 4 && !info.huge_gtt);

  bar.guest(1, 3, kVgpuCapFullPpgtt | kVgpuCapHwspEmulation | kVgpuCapHugeGtt);
  CHECK(gen8_detect_vgpu(bar, &present, &info) == MemStatus::Ok && info.huge_gtt && info.version_minor == 3);

  // Rule 1: refuse without full PPGTT or HWSP emulation, and an unknown version 0.
  bar.guest(1, 0, kVgpuCapHwspEmulation);
  CHECK(gen8_detect_vgpu(bar, &present, &info) == MemStatus::Unsupported && present);
  bar.guest(1, 0, kVgpuCapFullPpgtt);
  CHECK(gen8_detect_vgpu(bar, &present, &info) == MemStatus::Unsupported);
  bar.guest(0, 9);
  CHECK(gen8_detect_vgpu(bar, &present, &info) == MemStatus::Unsupported);

  bar.dead = true;
  CHECK(gen8_detect_vgpu(bar, &present, &info) == MemStatus::Dead && !present);
  ShortSpace short_space;
  CHECK(gen8_detect_vgpu(short_space, &present, &info) == MemStatus::BadArgument);
  CHECK(gen8_detect_vgpu(bar, nullptr, &info) == MemStatus::BadArgument);
}

void test_ranges_and_balloons() {
  FakePvinfo bar;
  bar.guest();
  bool present = false;
  Gen8VgpuInfo info;
  CHECK(gen8_detect_vgpu(bar, &present, &info) == MemStatus::Ok);
  CHECK(gen8_vgpu_check_ranges(info, kAperture, kGgtt) == MemStatus::Ok);

  Gen8GgttRange ranges[4];
  uint32_t count = 0;
  CHECK(gen8_vgpu_balloons(info, kAperture, kGgtt, ranges, &count) == MemStatus::Ok);
  CHECK(count == 4);
  CHECK(ranges[0].start == 0 && ranges[0].end == 0x0800'0000);
  CHECK(ranges[1].start == 0x0c00'0000 && ranges[1].end == kAperture);
  CHECK(ranges[2].start == kAperture && ranges[2].end == 0x2000'0000);
  CHECK(ranges[3].start == 0x3000'0000 && ranges[3].end == kGgtt);

  // A share that starts at 0 and fills the rest of the aperture: two balloons fewer.
  Gen8VgpuInfo edge = info;
  edge.mappable_base = 0;
  edge.mappable_size = static_cast<uint32_t>(kAperture);
  edge.unmappable_base = static_cast<uint32_t>(kAperture);
  CHECK(gen8_vgpu_balloons(edge, kAperture, kGgtt, ranges, &count) == MemStatus::Ok);
  CHECK(count == 1 && ranges[0].start == kAperture + 0x1000'0000 && ranges[0].end == kGgtt);
  // No non-mappable share: everything above the aperture is reserved.
  edge.unmappable_size = 0;
  CHECK(gen8_vgpu_balloons(edge, kAperture, kGgtt, ranges, &count) == MemStatus::Ok);
  CHECK(count == 1 && ranges[0].start == kAperture && ranges[0].end == kGgtt);

  // Rule 3 refusals.
  Gen8VgpuInfo bad = info;
  bad.mappable_size = static_cast<uint32_t>(kAperture);   // runs past the aperture
  CHECK(gen8_vgpu_check_ranges(bad, kAperture, kGgtt) == MemStatus::Invalid);
  bad = info;
  bad.mappable_size = 0;
  CHECK(gen8_vgpu_check_ranges(bad, kAperture, kGgtt) == MemStatus::Invalid);
  bad = info;
  bad.unmappable_base = 0x0100'0000;   // inside the aperture
  CHECK(gen8_vgpu_check_ranges(bad, kAperture, kGgtt) == MemStatus::Invalid);
  bad = info;
  bad.unmappable_base = 0xf000'0000;
  bad.unmappable_size = 0xf000'0000;   // past the GGTT (and past 32 bits when added)
  CHECK(gen8_vgpu_check_ranges(bad, kAperture, kGgtt) == MemStatus::Invalid);
  bad = info;
  bad.mappable_base += 0x800;          // not page aligned
  CHECK(gen8_vgpu_check_ranges(bad, kAperture, kGgtt) == MemStatus::Invalid);
  CHECK(gen8_vgpu_check_ranges(info, kGgtt + 1, kGgtt) == MemStatus::BadArgument);
  CHECK(gen8_vgpu_balloons(bad, kAperture, kGgtt, ranges, &count) == MemStatus::Invalid);
  Gen8GgttRange few[3];
  CHECK(gen8_vgpu_balloons(info, kAperture, kGgtt, few, &count) == MemStatus::BadArgument);
}

// Every bit of every host-written field flipped: detection never reads outside the page, and the range check accepts only ranges
// that lie inside the aperture and GGTT.
void test_bit_flips() {
  const uint32_t fields[] = {kPvinfoMagicOffset,  kPvinfoMagicOffset + 4, kPvinfoVersionMajor,   kPvinfoVgpuId,
                             kPvinfoCapabilities, kPvinfoMappableBase,    kPvinfoMappableSize,   kPvinfoUnmappableBase,
                             kPvinfoUnmappableSize, kPvinfoFenceCount};
  for (const uint32_t field : fields) {
    for (uint32_t bit = 0; bit < 32; ++bit) {
      FakePvinfo bar;
      bar.guest();
      bar.set(field, bar.page[field / 4] ^ (1u << bit));
      bool present = false;
      Gen8VgpuInfo info;
      const MemStatus status = gen8_detect_vgpu(bar, &present, &info);
      if (field <= kPvinfoMagicOffset + 4) {
        CHECK(status == MemStatus::Ok && !present);   // a damaged magic is bare metal
        continue;
      }
      if (status != MemStatus::Ok) continue;
      Gen8GgttRange ranges[4];
      uint32_t count = 0;
      if (gen8_vgpu_balloons(info, kAperture, kGgtt, ranges, &count) != MemStatus::Ok) continue;
      uint64_t reserved = 0;
      for (uint32_t i = 0; i < count; ++i) {
        CHECK(ranges[i].start < ranges[i].end && ranges[i].end <= kGgtt);
        reserved += ranges[i].end - ranges[i].start;
      }
      CHECK(reserved + info.mappable_size + info.unmappable_size == kGgtt);   // the balloons and the shares tile the GGTT
    }
  }
}

void test_notifications() {
  FakePvinfo bar;
  bar.guest();
  IntelGen8VgpuNotifier notifier(bar);
  const uint64_t pml4[1] = {0x1'2345'6000ull};
  CHECK(notifier.announce_ppgtt(true, pml4) == MemStatus::Ok);
  CHECK(bar.writes.size() == 3);
  CHECK(bar.writes[0].offset == kPvinfoPdp0Low && bar.writes[0].value == 0x2345'6000u);
  CHECK(bar.writes[1].offset == kPvinfoPdp0Low + 4 && bar.writes[1].value == 0x1u);
  CHECK(bar.writes[2].offset == kPvinfoG2vNotify && bar.writes[2].value == 4);
  bar.writes.clear();
  CHECK(notifier.announce_ppgtt(false, pml4) == MemStatus::Ok);
  CHECK(bar.writes.size() == 3 && bar.writes[2].value == 5);

  bar.writes.clear();
  const uint64_t pds[4] = {0x1000, 0x2000, 0x3000, 0xf'0000'4000ull};
  CHECK(notifier.announce_ppgtt(true, pds) == MemStatus::Ok);
  CHECK(bar.writes.size() == 9);
  for (uint32_t n = 0; n < 4; ++n) {
    CHECK(bar.writes[2 * n].offset == kPvinfoPdp0Low + 8 * n && bar.writes[2 * n].value == static_cast<uint32_t>(pds[n]));
    CHECK(bar.writes[2 * n + 1].offset == kPvinfoPdp0Low + 8 * n + 4 && bar.writes[2 * n + 1].value == static_cast<uint32_t>(pds[n] >> 32));
  }
  CHECK(bar.writes[8].offset == kPvinfoG2vNotify && bar.writes[8].value == 2);
  bar.writes.clear();
  CHECK(notifier.announce_ppgtt(false, pds) == MemStatus::Ok && bar.writes.back().value == 3);

  // Refusals write nothing.
  bar.writes.clear();
  const uint64_t two[2] = {0x1000, 0x2000};
  CHECK(notifier.announce_ppgtt(true, two) == MemStatus::BadArgument);
  const uint64_t unaligned[1] = {0x1234};
  CHECK(notifier.announce_ppgtt(true, unaligned) == MemStatus::BadArgument);
  CHECK(notifier.announce_ppgtt(true, ArrayView<const uint64_t>()) == MemStatus::BadArgument);
  CHECK(bar.writes.empty());

  notifier.announce_context(true, 0x0000'0042'0000'1019ull);
  CHECK(bar.writes.size() == 3);
  CHECK(bar.writes[0].offset == kPvinfoContextDescriptorLow && bar.writes[0].value == 0x1019u);
  CHECK(bar.writes[1].offset == kPvinfoContextDescriptorHigh && bar.writes[1].value == 0x42u);
  CHECK(bar.writes[2].offset == kPvinfoG2vNotify && bar.writes[2].value == 6);
  bar.writes.clear();
  notifier.announce_context(false, 0);
  CHECK(bar.writes.back().value == 7);

  bar.writes.clear();
  notifier.display_ready();
  CHECK(bar.writes.size() == 1 && bar.writes[0].offset == kPvinfoDisplayReady && bar.writes[0].value == 1);
}

// Two threads announce tables and contexts at once: each announcement's root writes are followed by its own message.
void test_threads() {
  FakePvinfo bar;
  bar.guest();
  IntelGen8VgpuNotifier notifier(bar);
  constexpr int kRounds = 400;
  std::thread a([&] {
    const uint64_t pml4[1] = {0xa000};
    for (int i = 0; i < kRounds; ++i) (void)notifier.announce_ppgtt((i & 1) == 0, pml4);
  });
  std::thread b([&] {
    const uint64_t pds[4] = {0xb000, 0xb000, 0xb000, 0xb000};
    for (int i = 0; i < kRounds; ++i) (void)notifier.announce_ppgtt((i & 1) == 0, pds);
  });
  std::thread c([&] {
    for (int i = 0; i < kRounds; ++i) notifier.announce_context((i & 1) == 0, 0xc000);
  });
  a.join();
  b.join();
  c.join();
  CHECK(bar.writes.size() == static_cast<size_t>(kRounds) * (3 + 9 + 3));
  size_t i = 0;
  uint32_t messages = 0;
  while (i < bar.writes.size()) {
    const uint32_t first = bar.writes[i].offset;
    if (first == kPvinfoContextDescriptorLow) {
      CHECK(bar.writes[i + 1].offset == kPvinfoContextDescriptorHigh && bar.writes[i + 2].offset == kPvinfoG2vNotify);
      CHECK(bar.writes[i + 2].value == 6 || bar.writes[i + 2].value == 7);
      i += 3;
    } else if (first == kPvinfoPdp0Low && bar.writes[i].value == 0xa000) {
      CHECK(bar.writes[i + 2].offset == kPvinfoG2vNotify && (bar.writes[i + 2].value == 4 || bar.writes[i + 2].value == 5));
      i += 3;
    } else {
      CHECK(first == kPvinfoPdp0Low && bar.writes[i].value == 0xb000);
      for (uint32_t n = 0; n < 8; ++n) CHECK(bar.writes[i + n].offset == kPvinfoPdp0Low + 4 * n);
      CHECK(bar.writes[i + 8].offset == kPvinfoG2vNotify && (bar.writes[i + 8].value == 2 || bar.writes[i + 8].value == 3));
      i += 9;
    }
    ++messages;
    if (g_failed != 0) break;
  }
  CHECK(messages == 3u * kRounds || g_failed != 0);
}

}  // namespace

int main() {
  test_detection();
  test_ranges_and_balloons();
  test_bit_flips();
  test_notifications();
  test_threads();
  if (g_failed != 0) {
    printf("IntelGen8VgpuTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelGen8VgpuTest: passed\n");
  return 0;
}
