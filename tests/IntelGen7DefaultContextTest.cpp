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

// Section 7 step 11 and section 10 "Logical context switch" of docs/Hardware/Intel/Gen7IvyBridgeHaswell.md: the image size of each
// chip, the golden batch's relocations, the recording sequence in the document's order, the kept copy that new contexts start from,
// and every failure (each allocation, the ring) leaving nothing behind.
#include <stdio.h>
#include <map>
#include <vector>
#include "FakeIntelGen7Gt.hpp"
#include "DmaArena.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7DefaultContext.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7GoldenState.hpp"

using namespace hardware::intel_gen7;
using hardware::intel_mem::MemStatus;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

Gen7Variant variant(uint16_t device) {
  Gen7Variant v;
  if (!variant_of_device(device, &v)) printf("bad device %04x\n", device);
  return v;
}

struct Objects final : IIntelGen7GgttObjects {
  std::map<uint64_t, std::vector<uint8_t>> live;
  std::vector<std::pair<uint32_t, Gen7Usage>> made;
  uint64_t next = 1;
  int fail_at = -1;   // the allocation (0-based) that fails
  uint32_t calls = 0;
  MemStatus allocate(uint32_t bytes, Gen7Usage usage, Gen7GgttObject* out) override {
    if (static_cast<int>(calls++) == fail_at) return MemStatus::OutOfMemory;
    const uint32_t size = (bytes + 4095u) & ~4095u;
    const uint64_t h = next++;
    auto& memory = live[h];
    memory.assign(size, 0xcc);
    out->handle = h;
    out->ggtt = static_cast<uint32_t>(0x01000000u + h * 0x00100000u);
    out->cpu = ByteView(memory.data(), memory.size());
    made.push_back({bytes, usage});
    return MemStatus::Ok;
  }
  void release(const Gen7GgttObject& o) override { live.erase(o.handle); }
};

// The render ring: records the commands and, as the hardware would on the switch away, writes the saved state into the first image.
struct Ring final : IIntelGen7RenderRing {
  Objects* objects = nullptr;
  std::vector<uint32_t> ran;
  MemStatus result = MemStatus::Ok;
  MemStatus run(ArrayView<const uint32_t> commands) override {
    ran.assign(commands.begin(), commands.end());
    if (result != MemStatus::Ok) return result;
    auto& image = objects->live.begin()->second;
    for (size_t i = 0; i < image.size(); ++i) image[i] = static_cast<uint8_t>(i * 7 + 1);
    return MemStatus::Ok;
  }
};

bool contains(const std::vector<uint32_t>& stream, std::initializer_list<uint32_t> run, size_t* at) {
  const std::vector<uint32_t> want(run);
  for (size_t i = *at; i + want.size() <= stream.size(); ++i) {
    bool same = true;
    for (size_t k = 0; k < want.size() && same; ++k) same = stream[i + k] == want[k];
    if (same) {
      *at = i + want.size();
      return true;
    }
  }
  return false;
}

void test_size() {
  drivertest::FakeIntelGen7Gt gt;
  IntelGen7RawMmio mmio(gt.regs);
  uint32_t bytes = 0;
  CHECK(context_image_bytes(variant(0x0416), mmio, &bytes) == MemStatus::Ok && bytes == 17 * 4096);
  gt.plain(0x21a8, (0x50u << 9) | 0x21u);   // (80 + 33) x 64 = 7232 -> 8192
  CHECK(context_image_bytes(variant(0x0162), mmio, &bytes) == MemStatus::Ok && bytes == 8192);
  gt.plain(0x21a8, (0x7fu << 9) | 0x3fu);   // (127 + 63) x 64 = 12160 -> 12288
  CHECK(context_image_bytes(variant(0x0f31), mmio, &bytes) == MemStatus::Ok && bytes == 12288);
  gt.plain(0x21a8, 0x1c0u);                 // bits 8:6 only: no size
  CHECK(context_image_bytes(variant(0x0162), mmio, &bytes) == MemStatus::BadArgument);
  gt.regs.set_dead(true);
  CHECK(context_image_bytes(variant(0x0162), mmio, &bytes) == MemStatus::Dead);
}

void test_golden() {
  std::vector<uint8_t> out(golden::kBatchDwords * 4);
  CHECK(write_golden_batch(ByteView(out.data(), out.size()), 0x00400000) == MemStatus::Ok);
  auto dword = [&](uint32_t i) {
    return uint32_t{out[4 * i]} | uint32_t{out[4 * i + 1]} << 8 | uint32_t{out[4 * i + 2]} << 16 | uint32_t{out[4 * i + 3]} << 24;
  };
  CHECK(dword(0) == 0x69040000u);                 // PIPELINE_SELECT
  CHECK(dword(3) == 0x00400001u && dword(4) == 0x00400001u && dword(6) == 0x00400001u);   // relocated base addresses
  CHECK(dword(5) == 0 && dword(123) == golden::kBatch[123] + 0x00400000u);
  CHECK(write_golden_batch(ByteView(out.data(), out.size() - 4), 0) == MemStatus::BadArgument);
  CHECK(write_golden_batch(ByteView(out.data(), out.size()), 0xffffffffu) == MemStatus::BadArgument);
}

void test_create(uint16_t device) {
  const Gen7Variant v = variant(device);
  drivertest::FakeIntelGen7Gt gt;
  gt.plain(0x21a8, (0x60u << 9) | 0x10u);
  IntelGen7RawMmio mmio(gt.regs);
  IntelGen7Commands commands(v, 0x2000);
  Objects objects;
  Ring ring;
  ring.objects = &objects;
  drivertest::DmaArena allocator{1u << 20};
  IntelGen7DefaultContext context(v, mmio, commands, objects, ring, allocator);
  CHECK(context.fill_new_image(ByteView()) == MemStatus::NotReady);
  CHECK(context.create() == MemStatus::Ok && context.ready());
  CHECK(context.create() == MemStatus::Busy);
  const uint32_t bytes = context.image_bytes();
  CHECK(bytes == (v.hsw() ? 17u * 4096 : 8192u));
  CHECK(objects.made.size() == 3 && objects.made[0].second == Gen7Usage::ContextImage && objects.made[1].second == Gen7Usage::ContextImage);
  CHECK(objects.live.size() == 1);   // only the default image is kept
  const uint32_t image = context.image_ggtt();
  const uint32_t save = 0x01000000u + 2 * 0x00100000u, batch = 0x01000000u + 3 * 0x00100000u;
  // The recording: switch to the new image (restore inhibit), flush, the context workarounds, flush, the golden batch privileged,
  // then the switch away (the hardware saves the default image).
  size_t at = 0;
  CHECK(contains(ring.ran, {0x0c000001u, image | 0x100u | 0x8u | 0x1u, 0}, &at));
  const size_t after_switch = at;
  CHECK(contains(ring.ran, {0x18800000u, batch}, &at));
  bool lri = false;
  for (size_t i = after_switch; i < at; ++i) lri |= (ring.ran[i] & 0xff800000u) == 0x11000000u;
  CHECK(lri);
  CHECK(contains(ring.ran, {0x0c000001u, save | 0x100u | 0x8u | 0x1u, 0}, &at));
  // The kept copy is the saved image; a new image is filled from it.
  CHECK(context.kept().size() == bytes && context.kept()[1] == 8 && context.kept()[100] == static_cast<uint8_t>(701));
  std::vector<uint8_t> fresh(bytes, 0);
  CHECK(context.fill_new_image(ByteView(fresh.data(), fresh.size())) == MemStatus::Ok && fresh[100] == static_cast<uint8_t>(701));
  CHECK(context.fill_new_image(ByteView(fresh.data(), fresh.size() - 1)) == MemStatus::BadArgument);
  context.destroy();
  CHECK(objects.live.empty() && !context.ready());

  // Failures: each allocation, the ring; nothing is kept.
  for (int n = 0; n < 3; ++n) {
    Objects o;
    o.fail_at = n;
    Ring r;
    r.objects = &o;
    IntelGen7DefaultContext c(v, mmio, commands, o, r, allocator);
    CHECK(c.create() == MemStatus::OutOfMemory && !c.ready() && o.live.empty() && c.kept().size() == 0);
  }
  {
    Objects o;
    Ring r;
    r.objects = &o;
    r.result = MemStatus::Timeout;
    IntelGen7DefaultContext c(v, mmio, commands, o, r, allocator);
    CHECK(c.create() == MemStatus::Timeout && o.live.empty() && !c.ready());
  }
  // The recording into a writer too small for it: nothing written.
  {
    uint32_t small[8] = {};
    hardware::intel_mem::IntelMemCommandWriter w(ArrayView<uint32_t>(small, 8));
    CHECK(context.record(w, 0x1000, 0x2000, 0x3000) == MemStatus::NoSpace && w.count() == 0);
  }
}

}  // namespace

int main() {
  test_size();
  test_golden();
  for (uint16_t device : {uint16_t{0x0162}, uint16_t{0x0f31}, uint16_t{0x0416}}) test_create(device);
  if (g_failed) {
    printf("IntelGen7DefaultContextTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelGen7DefaultContextTest: all passed\n");
  return 0;
}
