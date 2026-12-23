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

// The GMU address space and the firmware load of the Adreno GMU unit (AdrenoGmu/AdrenoGmuMemory, docs/Hardware/Qualcomm/AdrenoGmu.md sections
// 8.4 and 9.1): the buffers of each generation at their addresses, memory requests, failure at every map() with everything undone, and the
// TCM and buffer load checked word by word against the register model and the GMU memory model; every bit flip of an image either fails to
// parse or loads without a stray access.
#include <stdint.h>
#include <stdio.h>
#include <vector>
#include "FakeAdrenoGmuMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuVrb.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuRegisters.hpp"
#include "RegisterModel.hpp"

using namespace hardware;
using namespace hardware::adreno_gmu;
using drivertest::FakeAdrenoGmuMemory;
using drivertest::RegisterModel;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

using Bytes = std::vector<uint8_t>;
constexpr uint64_t kGmuOffset = 0x1a000 * 4;

const ChipInfo& chip(uint32_t id) { return *find_chip(id, {}); }
ConstByteView view(const Bytes& b) { return ConstByteView(b.data(), b.size()); }
void put32(Bytes& out, uint32_t value) {
  for (int i = 0; i < 4; ++i) out.push_back(static_cast<uint8_t>(value >> (8 * i)));
}
void block(Bytes& out, uint32_t address, uint32_t bytes, uint32_t type, uint32_t value, uint8_t fill = 0x10) {
  put32(out, address);
  put32(out, bytes);
  put32(out, type);
  put32(out, value);
  for (uint32_t i = 0; i < bytes; ++i) out.push_back(static_cast<uint8_t>(fill + i));
}
uint32_t le32(const uint8_t* p) { return p[0] | (p[1] << 8) | (p[2] << 16) | (uint32_t{p[3]} << 24); }

bool live_ranges_disjoint(const FakeAdrenoGmuMemory& memory) {
  uint64_t end = 0;
  for (const auto& [start, region] : memory.regions) {
    if (start < end) return false;
    end = uint64_t{start} + region.bytes;
  }
  return true;
}

void test_layout_a630() {
  FakeAdrenoGmuMemory memory;
  AdrenoGmuBuffers buffers;
  CHECK(buffers.allocate(chip(0x06030001), PowerControl::LegacyGmu, memory) == AdrenoGmuBuffers::Status::Ok);
  CHECK(buffers.has(AdrenoGmuBuffers::kDummy) && buffers.buffer(AdrenoGmuBuffers::kDummy).gmu_address == 0x60000000 &&
        buffers.buffer(AdrenoGmuBuffers::kDummy).bytes == 4096);
  // The A630 family's debug buffer has no fixed address; nothing else lies at or below the dummy page.
  CHECK(buffers.has(AdrenoGmuBuffers::kDebug) && buffers.buffer(AdrenoGmuBuffers::kDebug).bytes == 16 * 1024);
  CHECK(buffers.buffer(AdrenoGmuBuffers::kDebug).gmu_address >= 0x60001000);
  CHECK(!buffers.has(AdrenoGmuBuffers::kIcache) && !buffers.has(AdrenoGmuBuffers::kDcache));
  CHECK(buffers.buffer(AdrenoGmuBuffers::kLog).bytes == 16 * 1024 && buffers.buffer(AdrenoGmuBuffers::kHfi).bytes == 16 * 1024);
  CHECK(memory.regions.size() == 4 && live_ranges_disjoint(memory) && memory.violations.empty());
  CHECK(memory.region(0x60000000)->access == IAdrenoGmuMemory::Access::Privileged);
  CHECK(memory.region(buffers.buffer(AdrenoGmuBuffers::kHfi).gmu_address)->access == IAdrenoGmuMemory::Access::WriteCombined);
  for (const auto& [start, region] : memory.regions) CHECK(start >= 0x60000000 && uint64_t{start} + region.bytes <= 0x80000000);
  // The layout holds the TCMs and the dummy page only.
  CHECK(buffers.layout().buffer_count == 1 && buffers.layout().dtcm.address == 0x40000);
  buffers.release();
  CHECK(memory.regions.empty() && memory.unmaps == 4 && !buffers.allocated());
}

void test_layout_a640() {
  FakeAdrenoGmuMemory memory;
  AdrenoGmuBuffers buffers;
  CHECK(buffers.allocate(chip(0x06040001), PowerControl::Gmu, memory) == AdrenoGmuBuffers::Status::Ok);
  CHECK(buffers.buffer(AdrenoGmuBuffers::kIcache).gmu_address == 0x4000 && buffers.buffer(AdrenoGmuBuffers::kIcache).bytes == 256 * 1024 - 16 * 1024);
  CHECK(buffers.buffer(AdrenoGmuBuffers::kDcache).gmu_address == 0x44000 && buffers.buffer(AdrenoGmuBuffers::kDcache).bytes == 256 * 1024 - 16 * 1024);
  CHECK(!buffers.has(AdrenoGmuBuffers::kDebug));
  CHECK(buffers.layout().buffer_count == 3 && memory.violations.empty() && live_ranges_disjoint(memory));
}

void test_layout_a660_a7xx_a8xx() {
  for (uint32_t id : {0x06060001u, 0x43050a01u, 0x44050001u}) {
    FakeAdrenoGmuMemory memory;
    AdrenoGmuBuffers buffers;
    CHECK(buffers.allocate(chip(id), PowerControl::Gmu, memory) == AdrenoGmuBuffers::Status::Ok);
    CHECK(buffers.buffer(AdrenoGmuBuffers::kDummy).bytes == 16 * 1024);
    CHECK(buffers.buffer(AdrenoGmuBuffers::kDebug).gmu_address == 0x60400000 && buffers.buffer(AdrenoGmuBuffers::kDebug).bytes == 7 * 4096);
    CHECK(buffers.buffer(AdrenoGmuBuffers::kIcache).gmu_address == 0x4000 && buffers.buffer(AdrenoGmuBuffers::kIcache).bytes == 16 * 1024 * 1024 - 16 * 1024);
    // The buffers without a fixed address stay clear of the 16 KiB dummy buffer.
    CHECK(buffers.buffer(AdrenoGmuBuffers::kLog).gmu_address >= 0x60004000 && buffers.buffer(AdrenoGmuBuffers::kHfi).gmu_address >= 0x60004000);
    CHECK(memory.violations.empty() && live_ranges_disjoint(memory) && buffers.layout().dtcm.address == 0x10004000);
  }
  // A650: the A650 family but not the A660 family: 4 KiB dummy, no debug buffer, the big cache.
  FakeAdrenoGmuMemory memory;
  AdrenoGmuBuffers buffers;
  CHECK(buffers.allocate(chip(0x06050002), PowerControl::Gmu, memory) == AdrenoGmuBuffers::Status::Ok);
  CHECK(buffers.buffer(AdrenoGmuBuffers::kDummy).bytes == 4096 && !buffers.has(AdrenoGmuBuffers::kDebug) && buffers.has(AdrenoGmuBuffers::kIcache));
}

void test_not_gmu() {
  FakeAdrenoGmuMemory memory;
  AdrenoGmuBuffers buffers;
  CHECK(buffers.allocate(chip(0x06010000), PowerControl::Wrapper, memory) == AdrenoGmuBuffers::Status::NotGmu);
  CHECK(buffers.allocate(chip(0x06010200), PowerControl::Rgmu, memory) == AdrenoGmuBuffers::Status::NotGmu);
  CHECK(memory.map_calls == 0 && !buffers.allocated());
  const AdrenoGmuImage::Request request{0x60800000, 0x1000};
  CHECK(buffers.back_requests(ArrayView<const AdrenoGmuImage::Request>(&request, 1)) == AdrenoGmuBuffers::Status::NotGmu);
}

void test_map_failure_every_index() {
  for (uint32_t id : {0x06030001u, 0x06040001u, 0x06060001u, 0x43051401u}) {
    const PowerControl power = id == 0x06030001u ? PowerControl::LegacyGmu : PowerControl::Gmu;
    FakeAdrenoGmuMemory probe;
    AdrenoGmuBuffers counting;
    CHECK(counting.allocate(chip(id), power, probe) == AdrenoGmuBuffers::Status::Ok);
    const uint32_t needed = probe.map_calls;
    for (uint32_t n = 0; n < needed; ++n) {
      FakeAdrenoGmuMemory memory;
      memory.fail_at = static_cast<int>(n);
      AdrenoGmuBuffers buffers;
      CHECK(buffers.allocate(chip(id), power, memory) == AdrenoGmuBuffers::Status::MapFailed);
      CHECK(memory.regions.empty() && memory.violations.empty() && !buffers.allocated());
    }
  }
}

void test_requests() {
  FakeAdrenoGmuMemory memory;
  AdrenoGmuBuffers buffers;
  CHECK(buffers.allocate(chip(0x43051401), PowerControl::Gmu, memory) == AdrenoGmuBuffers::Status::Ok);
  const uint32_t before = buffers.layout().buffer_count;
  // Covered by the cache buffer: nothing to do. Outside everything: mapped at its pages.
  const AdrenoGmuImage::Request requests[] = {{0x10000, 0x8000}, {0x60800010, 0x1800}, {0xc0000000u, 0x2000}};
  CHECK(buffers.back_requests(requests) == AdrenoGmuBuffers::Status::Ok);
  CHECK(buffers.request_count() == 2 && buffers.layout().buffer_count == before + 2);
  CHECK(memory.region(0x60800000) && memory.region(0x60800000)->bytes == 0x2000 && memory.region(0xc0000000u)->bytes == 0x2000);
  CHECK(memory.region(0x60800000)->access == IAdrenoGmuMemory::Access::Privileged);
  // The layout views are the mapped memory.
  CHECK(buffers.layout_view(before).data() == memory.region(0x60800000)->memory.data());
  CHECK(buffers.layout_view(99).empty());
  // A request that overlaps the log buffer cannot be mapped beside it; nothing of this call stays.
  const IAdrenoGmuMemory::Mapping log = buffers.buffer(AdrenoGmuBuffers::kLog);
  const AdrenoGmuImage::Request clash[] = {{0x61000000, 0x1000}, {log.gmu_address + log.bytes - 0x10, 0x100}};
  const size_t regions = memory.regions.size();
  CHECK(buffers.back_requests(clash) == AdrenoGmuBuffers::Status::Overlap);
  CHECK(memory.regions.size() == regions && buffers.request_count() == 2 && buffers.layout().buffer_count == before + 2);
  // Bad requests.
  const AdrenoGmuImage::Request empty{0x62000000, 0};
  CHECK(buffers.back_requests(ArrayView<const AdrenoGmuImage::Request>(&empty, 1)) == AdrenoGmuBuffers::Status::BadRequest);
  const AdrenoGmuImage::Request wrap{0xfffff000u, 0x2000};
  CHECK(buffers.back_requests(ArrayView<const AdrenoGmuImage::Request>(&wrap, 1)) == AdrenoGmuBuffers::Status::BadRequest);
  // A map failure undoes the call.
  memory.fail_at = static_cast<int>(memory.map_calls) + 1;
  const AdrenoGmuImage::Request two[] = {{0x63000000, 0x1000}, {0x64000000, 0x1000}};
  CHECK(buffers.back_requests(two) == AdrenoGmuBuffers::Status::MapFailed);
  CHECK(memory.regions.size() == regions && !memory.region(0x63000000) && buffers.request_count() == 2);
  // Too many requests for the table.
  memory.fail_at = -1;
  std::vector<AdrenoGmuImage::Request> many;
  for (uint32_t i = 0; i < AdrenoGmuBuffers::kMaxRequests; ++i) many.push_back({0x70000000u + i * 0x10000, 0x1000});
  CHECK(buffers.back_requests(ArrayView<const AdrenoGmuImage::Request>(many.data(), many.size())) == AdrenoGmuBuffers::Status::TooMany);
  CHECK(memory.regions.size() == regions && memory.violations.empty());
  buffers.release();
  CHECK(memory.regions.empty() && memory.violations.empty());
}

// Loading: an A750-style image with ITCM, DTCM, cache and requested-memory blocks.
Bytes a750_image() {
  Bytes out;
  block(out, 0, 0, AdrenoGmuImage::kCoreVersion, 0x30020001);
  block(out, 0x60900000, 0, AdrenoGmuImage::kPrealloc, 0x1000);
  block(out, 0x00000000, 0x40, 0, 0, 0x20);
  block(out, 0x10004010, 0x20, 0, 0, 0x60);
  block(out, 0x00010100, 0x13, 0, 0, 0x80);
  block(out, 0x60900020, 0x8, 0, 0, 0xa0);
  block(out, 0x00000040, 0x8, 0, 0, 0xc0);
  return out;
}

struct LoadWorld {
  RegisterModel gpu{"gpu", 0x90000};
  RegisterModel gmu{"gmu", 0x30000};
  RegisterModel rscc{"rscc", 0x10000};
  AdrenoGmuRegisterMap map;
  explicit LoadWorld(uint32_t id, PowerControl power = PowerControl::Gmu) {
    AdrenoGmuRegisterMap::Spaces spaces{&gpu, &gmu, kGmuOffset, &rscc};
    if (map.bind(chip(id), power, spaces) != AdrenoGmuRegisterMap::Status::Ok) printf("bind failed\n");
  }
  uint64_t itcm(uint32_t dword) const { return map.gmu_byte(reg::gmu::kGmuCm3ItcmStart + dword); }
  uint64_t dtcm(uint32_t dword) const { return map.gmu_byte(reg::gmu::kGmuCm3DtcmStart + dword); }
};

void test_load_blocks() {
  LoadWorld w(0x43051401);
  FakeAdrenoGmuMemory memory;
  AdrenoGmuBuffers buffers;
  CHECK(buffers.allocate(chip(0x43051401), PowerControl::Gmu, memory) == AdrenoGmuBuffers::Status::Ok);
  const Bytes file = a750_image();
  AdrenoGmuImage image;
  CHECK(image.parse_blocks(view(file), buffers.layout()) == GmuImageStatus::Unplaced);
  CHECK(buffers.back_requests(image.requests()) == AdrenoGmuBuffers::Status::Ok);
  CHECK(image.revalidate(buffers.layout()) == GmuImageStatus::Ok);
  CHECK(load_gmu_image(w.map, image, buffers) == GmuLoadStatus::Ok);
  // ITCM: 16 dwords from dword 0, then 2 more at dword 16; DTCM: 8 dwords from dword 4.
  std::vector<RegisterModel::Write> expected;
  for (uint32_t i = 0; i < 16; ++i) expected.push_back({w.itcm(i), le32(&file[16 * 3 + 4 * i])});
  CHECK(w.gmu.wrote_in_order(expected));
  for (uint32_t i = 0; i < 16; ++i) CHECK(w.gmu.peek(w.itcm(i)) == (0x20u + 4 * i) * 0x01010101u + 0x03020100u);
  for (uint32_t i = 0; i < 8; ++i) CHECK(w.gmu.peek(w.dtcm(4 + i)) == (0x60u + 4 * i) * 0x01010101u + 0x03020100u);
  CHECK(w.gmu.peek(w.itcm(16)) == 0xc3c2c1c0u && w.gmu.peek(w.itcm(17)) == 0xc7c6c5c4u);
  CHECK(w.gmu.writes_to(w.dtcm(3)).empty() && w.gmu.writes_to(w.dtcm(12)).empty());
  // The 0x13-byte cache block and the block in the requested memory are in the host buffers, byte for byte.
  for (uint32_t i = 0; i < 0x13; ++i) CHECK(memory.byte_at(0x10100 + i) == static_cast<int>(0x80 + i));
  CHECK(memory.byte_at(0x10100 + 0x13) == 0);
  for (uint32_t i = 0; i < 8; ++i) CHECK(memory.byte_at(0x60900020 + i) == static_cast<int>(0xa0 + i));
  CHECK(w.map.bad_accesses() == 0 && w.gmu.violations().empty());
}

void test_load_raw_and_errors() {
  LoadWorld w(0x06030001, PowerControl::LegacyGmu);
  Bytes raw;
  for (uint32_t i = 0; i < 64; ++i) put32(raw, 0xa0000000u + i);
  AdrenoGmuImage image;
  CHECK(image.parse_raw(view(raw)) == GmuImageStatus::Ok);
  const GmuLayout layout = gmu_layout(chip(0x06030001));
  CHECK(load_gmu_image(w.map, image, layout) == GmuLoadStatus::Ok);
  for (uint32_t i = 0; i < 64; ++i) CHECK(w.gmu.peek(w.itcm(i)) == 0xa0000000u + i);
  CHECK(w.gmu.writes().size() == 64);

  // An image that was never parsed: nothing is written.
  LoadWorld fresh(0x43051401);
  AdrenoGmuImage unparsed;
  CHECK(load_gmu_image(fresh.map, unparsed, layout) == GmuLoadStatus::NotParsed && fresh.gmu.writes().empty());
  // A block in a buffer that the bare layout knows but nothing backs: NoBacking.
  GmuLayout with_buffer = gmu_layout(chip(0x43051401));
  CHECK(with_buffer.add_buffer(0x4000, 0x10000));
  Bytes file;
  block(file, 0x5000, 8, 0, 0);
  CHECK(image.parse_blocks(view(file), with_buffer) == GmuImageStatus::Ok);
  CHECK(load_gmu_image(fresh.map, image, with_buffer) == GmuLoadStatus::NoBacking);
  // Parsed against one layout, loaded against another where the block lands nowhere: NotParsed.
  CHECK(load_gmu_image(fresh.map, image, gmu_layout(chip(0x43051401))) == GmuLoadStatus::NotParsed);
  CHECK(StringView(gmu_load_status_name(GmuLoadStatus::NoBacking)).size() > 0);
}

// Every single-bit flip of an image: it either fails to parse, or (if still valid) loads without touching anything outside the TCM windows and
// the buffers, and without a stray register access.
void test_bit_flips() {
  FakeAdrenoGmuMemory memory;
  AdrenoGmuBuffers buffers;
  CHECK(buffers.allocate(chip(0x43051401), PowerControl::Gmu, memory) == AdrenoGmuBuffers::Status::Ok);
  const AdrenoGmuImage::Request request{0x60900000, 0x1000};
  CHECK(buffers.back_requests(ArrayView<const AdrenoGmuImage::Request>(&request, 1)) == AdrenoGmuBuffers::Status::Ok);
  const Bytes file = a750_image();
  uint32_t loaded = 0;
  for (size_t bit = 0; bit < file.size() * 8; ++bit) {
    Bytes flipped = file;
    flipped[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    AdrenoGmuImage image;
    if (image.parse_blocks(view(flipped), buffers.layout()) != GmuImageStatus::Ok) continue;
    LoadWorld w(0x43051401);
    CHECK(load_gmu_image(w.map, image, buffers) == GmuLoadStatus::Ok);
    for (const auto& write : w.gmu.writes()) {
      const uint64_t itcm0 = w.itcm(0), dtcm0 = w.dtcm(0);
      CHECK((write.offset >= itcm0 && write.offset < itcm0 + 16 * 1024) || (write.offset >= dtcm0 && write.offset < dtcm0 + 16 * 1024));
    }
    CHECK(w.map.bad_accesses() == 0);
    ++loaded;
  }
  CHECK(loaded > 0 && memory.violations.empty());
}

// KGSL's 64 KiB log, and the sizes the log word cannot describe.
void test_log_size() {
  FakeAdrenoGmuMemory memory;
  AdrenoGmuBuffers buffers;
  CHECK(buffers.allocate(chip(0x43050a01), PowerControl::Gmu, memory, AdrenoGmuBuffers::kKgslLogBytes) == AdrenoGmuBuffers::Status::Ok);
  CHECK(buffers.buffer(AdrenoGmuBuffers::kLog).bytes == 64 * 1024 && (buffers.buffer(AdrenoGmuBuffers::kLog).gmu_address & 0xfff) == 0);
  CHECK(live_ranges_disjoint(memory) && memory.violations.empty());
  CHECK(buffers.allocate(chip(0x43050a01), PowerControl::Gmu, memory, AdrenoGmuBuffers::kMaxLogBytes) == AdrenoGmuBuffers::Status::Ok);
  for (uint32_t bad : {0u, 100u, 4096u + 4u, AdrenoGmuBuffers::kMaxLogBytes + 4096u}) {
    FakeAdrenoGmuMemory m;
    AdrenoGmuBuffers b;
    CHECK(b.allocate(chip(0x43050a01), PowerControl::Gmu, m, bad) == AdrenoGmuBuffers::Status::BadRequest && m.map_calls == 0 && !b.allocated());
  }
}

void test_extras() {
  FakeAdrenoGmuMemory memory;
  AdrenoGmuBuffers buffers;
  IAdrenoGmuMemory::Mapping mapping;
  CHECK(buffers.map_extra(4096, &mapping) == AdrenoGmuBuffers::Status::NotGmu);
  CHECK(buffers.allocate(chip(0x44050001), PowerControl::Gmu, memory) == AdrenoGmuBuffers::Status::Ok);
  const uint32_t before = static_cast<uint32_t>(memory.regions.size());
  CHECK(buffers.map_extra(0, &mapping) == AdrenoGmuBuffers::Status::BadRequest && buffers.map_extra(100, &mapping) == AdrenoGmuBuffers::Status::BadRequest);
  // Extra buffers go in the non-cached window, write-combined, clear of every other buffer.
  std::vector<uint32_t> addresses;
  for (uint32_t i = 0; i < AdrenoGmuBuffers::kMaxExtras; ++i) {
    CHECK(buffers.map_extra(4096 * (1 + i % 3), &mapping) == AdrenoGmuBuffers::Status::Ok);
    CHECK(mapping.gmu_address >= AdrenoGmuBuffers::kUncachedStart && mapping.gmu_address < AdrenoGmuBuffers::kUncachedEnd);
    CHECK(memory.region(mapping.gmu_address) && memory.region(mapping.gmu_address)->access == IAdrenoGmuMemory::Access::WriteCombined);
    addresses.push_back(mapping.gmu_address);
  }
  CHECK(buffers.extra_count() == AdrenoGmuBuffers::kMaxExtras && live_ranges_disjoint(memory));
  CHECK(buffers.map_extra(4096, &mapping) == AdrenoGmuBuffers::Status::TooMany);
  // Unmapping one frees its slot and its range; an unknown address is refused.
  CHECK(buffers.unmap_extra(addresses[3]) && !buffers.unmap_extra(addresses[3]) && !buffers.unmap_extra(0x12345000));
  CHECK(buffers.extra_count() == AdrenoGmuBuffers::kMaxExtras - 1 && !memory.region(addresses[3]));
  CHECK(buffers.map_extra(8192, &mapping) == AdrenoGmuBuffers::Status::Ok && live_ranges_disjoint(memory));
  // A mapping failure gives the range back.
  CHECK(buffers.unmap_extra(addresses[0]));
  memory.fail_at = static_cast<int>(memory.map_calls);
  CHECK(buffers.map_extra(4096, &mapping) == AdrenoGmuBuffers::Status::MapFailed && buffers.extra_count() == AdrenoGmuBuffers::kMaxExtras - 1);
  memory.fail_at = -1;
  CHECK(buffers.map_extra(4096, &mapping) == AdrenoGmuBuffers::Status::Ok);
  // release() unmaps the extras too.
  buffers.release();
  CHECK(memory.regions.empty() && memory.violations.empty() && before > 0);
}

void test_vrb() {
  FakeAdrenoGmuMemory memory;
  AdrenoGmuBuffers buffers;
  AdrenoGmuVrb vrb;
  CHECK(!vrb.present() && !vrb.write(0, 1) && !vrb.read(0).has_value() && !vrb.preempt_counts().has_value());
  CHECK(vrb.create(buffers) == AdrenoGmuVrb::Status::MapFailed && !vrb.present());   // buffers not allocated
  CHECK(buffers.allocate(chip(0x44050001), PowerControl::Gmu, memory) == AdrenoGmuBuffers::Status::Ok);
  CHECK(vrb.create(buffers) == AdrenoGmuVrb::Status::Ok && vrb.present() && vrb.create(buffers) == AdrenoGmuVrb::Status::AlreadyCreated);
  const uint32_t base = vrb.gmu_address();
  CHECK(base >= AdrenoGmuBuffers::kUncachedStart && memory.region(base) && memory.region(base)->bytes == 4096);
  // Index 0 says how many dwords the bank has; every other dword starts at 0.
  CHECK(memory.word_at(base) == 1024 && vrb.read(AdrenoGmuVrb::kSupportedDwords).value_or(0) == 1024 && memory.word_at(base + 4) == 0);
  CHECK(vrb.write(AdrenoGmuVrb::kTraceBuffer, 0x60100000) && memory.word_at(base + 8) == 0x60100000);
  CHECK(vrb.write(AdrenoGmuVrb::kCxDebugFault, 1) && memory.word_at(base + 17 * 4) == 1);
  CHECK(vrb.write(AdrenoGmuVrb::kDwords - 1, 0xabcd) && memory.word_at(base + 4092) == 0xabcd);
  CHECK(!vrb.write(AdrenoGmuVrb::kDwords, 1) && !vrb.read(AdrenoGmuVrb::kDwords).has_value() && !vrb.read(0xffffffffu).has_value());
  // The counters the GMU writes.
  for (uint32_t i = 0; i < 4; ++i) {
    for (uint32_t b = 0; b < 4; ++b) memory.regions[base].memory[(5 + i) * 4 + b] = static_cast<uint8_t>((100 + i) >> (8 * b));
  }
  const Optional<AdrenoGmuVrb::PreemptCounts> counts = vrb.preempt_counts();
  CHECK(counts.has_value() && counts.value().total == 100 && counts.value().level0 == 101 && counts.value().level1a == 102 &&
        counts.value().level1b == 103);
  vrb.destroy(buffers);
  CHECK(!vrb.present() && !memory.region(base) && buffers.extra_count() == 0);
  vrb.destroy(buffers);   // twice: nothing
  // A mapping failure leaves no bank.
  memory.fail_at = static_cast<int>(memory.map_calls);
  CHECK(vrb.create(buffers) == AdrenoGmuVrb::Status::MapFailed && !vrb.present() && buffers.extra_count() == 0);
  CHECK(memory.violations.empty());
}

}  // namespace

int main() {
  test_log_size();
  test_extras();
  test_vrb();
  test_layout_a630();
  test_layout_a640();
  test_layout_a660_a7xx_a8xx();
  test_not_gmu();
  test_map_failure_every_index();
  test_requests();
  test_load_blocks();
  test_load_raw_and_errors();
  test_bit_flips();
  if (g_failed) {
    printf("AdrenoGmuMemoryTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AdrenoGmuMemoryTest: all passed\n");
  return 0;
}
