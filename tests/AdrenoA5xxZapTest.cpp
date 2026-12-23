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

// Host test of the A5xx zap shader (docs/Hardware/Qualcomm/AdrenoA5xx.md 8 "Zap shader (secure world)"): the MDT parser (on every truncated
// prefix and every bit flip of its headers), the load with split `.bNN` segments, fixed and relocatable images, the PAS call order, the
// resume on later inits and the A506 CPZ retention, and every failure with what is remembered: no node, PAS not up, no region, no image name,
// missing image or segment, short segment, too large, "not supported", authentication and resume failures.
#include <stdio.h>
#include <string.h>
#include <string>
#include <vector>
#include "DmaArena.hpp"
#include "FakeAdrenoA5xxSecureWorld.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxZap.hpp"

using namespace hardware;
using namespace hardware::adreno_a5xx;
using drivertest::DmaArena;
using drivertest::FakeAdrenoA5xxSecureWorld;
using adreno_cs::ZapResult;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

const ChipInfo& chip(ChipKind kind) {
  for (const ChipInfo& c : kChips)
    if (c.kind == kind) return c;
  return kChips[0];
}

constexpr uint64_t kRegion = 0x9000'0000;

void put32(std::vector<uint8_t>& v, size_t at, uint32_t x) {
  if (v.size() < at + 4) v.resize(at + 4);
  memcpy(v.data() + at, &x, 4);
}
void put16(std::vector<uint8_t>& v, size_t at, uint16_t x) {
  if (v.size() < at + 2) v.resize(at + 2);
  memcpy(v.data() + at, &x, 2);
}

struct Phdr {
  uint32_t type, offset, paddr, filesz, memsz, flags;
};

// An MDT: ELF32 header, the program headers, and the hash segment at 0x200 (inside the .mdt, as split images have it).
std::vector<uint8_t> build_mdt(const std::vector<Phdr>& phdrs, size_t extra = 0) {
  std::vector<uint8_t> v(52, 0);
  v[0] = 0x7f, v[1] = 'E', v[2] = 'L', v[3] = 'F', v[4] = 1, v[5] = 1, v[6] = 1;
  put16(v, 0x10, 2);       // e_type
  put16(v, 0x12, 0xa4);    // e_machine (Hexagon)
  put32(v, 0x1c, 52);      // e_phoff
  put16(v, 0x28, 52);
  put16(v, 0x2a, 32);
  put16(v, 0x2c, static_cast<uint16_t>(phdrs.size()));
  for (size_t i = 0; i < phdrs.size(); ++i) {
    const size_t at = 52 + i * 32;
    put32(v, at, phdrs[i].type);
    put32(v, at + 4, phdrs[i].offset);
    put32(v, at + 8, phdrs[i].paddr);
    put32(v, at + 12, phdrs[i].paddr);
    put32(v, at + 16, phdrs[i].filesz);
    put32(v, at + 20, phdrs[i].memsz);
    put32(v, at + 24, phdrs[i].flags);
    put32(v, at + 28, 0x1000);
  }
  const bool hash_fits = v.size() <= 0x200;   // (a test with very many headers has no hash)
  if (v.size() < 0x200 + 0x40 + extra) v.resize(0x200 + 0x40 + extra, 0);
  for (size_t i = 0; hash_fits && i < 0x40; ++i) v[0x200 + i] = static_cast<uint8_t>(0xA0 + i);   // the hash segment
  return v;
}

std::vector<Phdr> fixed_layout(uint32_t base = kRegion) {
  return {{0, 0, 0, 52 + 4 * 32, 0, 0x07000000},      // the headers (not loaded)
          {0, 0x200, 0, 0x40, 0x1000, 0x02200000},    // hash
          {1, 0x1000, base, 0x100, 0x200, 0x80000000},
          {1, 0x2000, base + 0x1000, 0x80, 0x80, 0x80000000}};
}

std::vector<uint8_t> filled(size_t n, uint8_t seed) {
  std::vector<uint8_t> v(n);
  for (size_t i = 0; i < n; ++i) v[i] = static_cast<uint8_t>(seed + i);
  return v;
}

struct Files {
  std::vector<std::string> names;
  std::vector<std::vector<uint8_t>> data;
  std::vector<driver::MemoryFirmwareSource::Image> images;
  void add(const std::string& name, std::vector<uint8_t> bytes) {
    names.push_back(name);
    data.push_back(std::move(bytes));
  }
  driver::MemoryFirmwareSource source() {
    images.clear();
    for (size_t i = 0; i < names.size(); ++i)
      images.push_back({StringView(names[i].data(), names[i].size()), ConstByteView(data[i].data(), data[i].size())});
    return driver::MemoryFirmwareSource(ArrayView<const driver::MemoryFirmwareSource::Image>(images.data(), images.size()));
  }
};

Files standard_files(const std::string& base = "qcom/a530_zap") {
  Files f;
  f.add(base + ".mdt", build_mdt(fixed_layout()));
  f.add(base + ".b02", filled(0x100, 0x10));
  f.add(base + ".b03", filled(0x80, 0x50));
  return f;
}

struct Region {
  std::vector<uint8_t> bytes;
  explicit Region(size_t n = 0x2000) : bytes(n, 0xEE) {}
  ZapNode node(StringView firmware_name = StringView()) {
    ZapNode n;
    n.present = true;
    n.region_resolved = true;
    n.region_physical = kRegion;
    n.region = ByteView(bytes.data(), bytes.size());
    n.firmware_name = firmware_name;
    return n;
  }
};

// --- the parser ---

void test_parse() {
  const std::vector<uint8_t> mdt = build_mdt(fixed_layout());
  MdtLayout layout;
  CHECK(parse_mdt(ConstByteView(mdt.data(), mdt.size()), &layout) == MdtError::None);
  CHECK(layout.count == 2 && layout.phnum == 4);
  CHECK(layout.segments[0].index == 2 && layout.segments[1].index == 3);
  CHECK(layout.has_hash && layout.hash.index == 1 && layout.hash.file_offset == 0x200 && layout.hash.file_bytes == 0x40);
  CHECK(layout.min_address == kRegion && layout.max_address == kRegion + 0x1080);
  CHECK(layout.load_bytes() == 0x1080 && !layout.relocatable);
  CHECK(layout.headers_bytes == 52 + 4 * 32);

  // Every truncated prefix of the headers is refused.
  for (size_t n = 0; n < layout.headers_bytes; ++n) CHECK(parse_mdt(ConstByteView(mdt.data(), n), &layout) != MdtError::None);
  // Every single-bit flip of the headers: no crash, and whatever is accepted is self-consistent.
  for (size_t bit = 0; bit < (52 + 4 * 32) * 8; ++bit) {
    std::vector<uint8_t> flipped = mdt;
    flipped[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    MdtLayout l;
    if (parse_mdt(ConstByteView(flipped.data(), flipped.size()), &l) == MdtError::None) {
      CHECK(l.count >= 1 && l.max_address >= l.min_address && l.headers_bytes <= flipped.size());
      for (uint32_t i = 0; i < l.count; ++i) CHECK(l.segments[i].file_bytes <= l.segments[i].memory_bytes);
    }
  }
  // Specific refusals.
  std::vector<uint8_t> bad = mdt;
  bad[4] = 2;   // ELF64
  CHECK(parse_mdt(ConstByteView(bad.data(), bad.size()), &layout) == MdtError::NotElf32);
  bad = mdt;
  bad[5] = 2;   // big-endian
  CHECK(parse_mdt(ConstByteView(bad.data(), bad.size()), &layout) == MdtError::NotElf32);
  std::vector<Phdr> over = fixed_layout();
  over[2].filesz = 0x300;   // more file bytes than memory bytes
  bad = build_mdt(over);
  CHECK(parse_mdt(ConstByteView(bad.data(), bad.size()), &layout) == MdtError::BadSegment);
  bad = build_mdt({{0, 0, 0, 0, 0, 0}});
  CHECK(parse_mdt(ConstByteView(bad.data(), bad.size()), &layout) == MdtError::NoSegments);
  std::vector<Phdr> many(kMdtMaxSegments + 1, Phdr{1, 0, 0x1000, 0, 0x10, 0});
  bad = build_mdt(many, 0x800);
  CHECK(parse_mdt(ConstByteView(bad.data(), bad.size()), &layout) == MdtError::TooMany);
}

// --- the load ---

void test_load_and_resume() {
  DmaArena arena;
  Files files = standard_files();
  driver::MemoryFirmwareSource source = files.source();
  FakeAdrenoA5xxSecureWorld secure;
  Region region;
  AdrenoA5xxZapShader zap;
  CHECK(zap.prepare(region.node(), chip(ChipKind::A530), &source, &secure, arena) == ZapResult::Loaded);
  CHECK(zap.loaded() && zap.error() == ZapError::None);
  CHECK(secure.calls == std::vector<std::string>({"init 13 244", "mem 13 0x90000000 0x1080", "auth 13"}));
  // The metadata: ELF header, program headers, then the hash segment.
  CHECK(secure.metadata.size() == 180 + 0x40);
  CHECK(memcmp(secure.metadata.data(), files.data[0].data(), 180) == 0);
  CHECK(secure.metadata[180] == 0xA0 && secure.metadata.back() == 0xA0 + 0x3f);
  // The segments at their physical addresses, the rest of a segment's memory zero, the region beyond untouched.
  const std::vector<uint8_t> s2 = filled(0x100, 0x10), s3 = filled(0x80, 0x50);
  CHECK(memcmp(region.bytes.data(), s2.data(), 0x100) == 0);
  bool zero = true;
  for (size_t i = 0x100; i < 0x200; ++i) zero &= region.bytes[i] == 0;
  CHECK(zero);
  CHECK(region.bytes[0x200] == 0xEE && region.bytes[0xfff] == 0xEE);
  CHECK(memcmp(region.bytes.data() + 0x1000, s3.data(), 0x80) == 0);
  CHECK(region.bytes[0x1080] == 0xEE);
  // Later inits: resume only.
  secure.calls.clear();
  CHECK(zap.prepare(region.node(), chip(ChipKind::A530), &source, &secure, arena) == ZapResult::Loaded);
  CHECK(secure.calls == std::vector<std::string>({"resume 0 13"}));
  // A failing resume fails the init.
  secure.resume_result = PasStatus::Failed;
  CHECK(zap.prepare(region.node(), chip(ChipKind::A530), &source, &secure, arena) == ZapResult::Failed);
  CHECK(zap.error() == ZapError::ResumeFailed);
  CHECK(arena.live_heap_allocations() == 0);
}

void test_a506_cpz_retention() {
  DmaArena arena;
  Files files = standard_files("qcom/a506_zap");
  driver::MemoryFirmwareSource source = files.source();
  FakeAdrenoA5xxSecureWorld secure;
  Region region;
  AdrenoA5xxZapShader zap;
  CHECK(zap.prepare(region.node(), chip(ChipKind::A506), &source, &secure, arena) == ZapResult::Loaded);
  secure.calls.clear();
  CHECK(zap.prepare(region.node(), chip(ChipKind::A506), &source, &secure, arena) == ZapResult::Loaded);
  CHECK(secure.calls.empty());   // the CPZ retention keeps the zap state: no resume call
}

void test_relocatable_and_unsplit() {
  DmaArena arena;
  // Relocatable, addresses from 0: the lowest segment goes to the region's start; the segments are inside the image itself (an .mbn).
  std::vector<Phdr> layout = {{0, 0x200, 0, 0x40, 0x1000, 0x02200000}, {1, 0x300, 0x4000, 0x20, 0x20, 0x08000000}, {1, 0x400, 0x5000, 0x10, 0x10, 0}};
  std::vector<uint8_t> image = build_mdt(layout, 0x400);
  for (size_t i = 0; i < 0x20; ++i) image[0x300 + i] = static_cast<uint8_t>(0x30 + i);
  for (size_t i = 0; i < 0x10; ++i) image[0x400 + i] = static_cast<uint8_t>(0x70 + i);
  Files files;
  files.add("vendor/gpu_zap.mbn", image);
  driver::MemoryFirmwareSource source = files.source();
  FakeAdrenoA5xxSecureWorld secure;
  Region region;
  AdrenoA5xxZapShader zap;
  CHECK(zap.prepare(region.node(StringView("vendor/gpu_zap.mbn")), chip(ChipKind::A510), &source, &secure, arena) == ZapResult::Loaded);
  CHECK(region.bytes[0] == 0x30 && region.bytes[0x1f] == 0x4f);
  CHECK(region.bytes[0x1000] == 0x70 && region.bytes[0x100f] == 0x7f);
  CHECK(secure.calls.size() == 3 && secure.calls[1] == "mem 13 0x90000000 0x1010");
}

void test_names_and_missing_files() {
  DmaArena arena;
  FakeAdrenoA5xxSecureWorld secure;
  Region region;
  // A510 has no table name: without firmware-name, "no such file".
  {
    Files files;
    driver::MemoryFirmwareSource source = files.source();
    AdrenoA5xxZapShader zap;
    CHECK(zap.prepare(region.node(), chip(ChipKind::A510), &source, &secure, arena) == ZapResult::Failed);
    CHECK(zap.error() == ZapError::NoImageName);
  }
  // firmware-name: exactly that path, the segments next to it.
  {
    Files files = standard_files("qcom/msm8996/devicezap");
    driver::MemoryFirmwareSource source = files.source();
    AdrenoA5xxZapShader zap;
    CHECK(zap.prepare(region.node(StringView("qcom/msm8996/devicezap.mdt")), chip(ChipKind::A530), &source, &secure, arena) == ZapResult::Loaded);
  }
  // The table name without the qcom/ prefix, segments looked up there too.
  {
    Files files = standard_files("a530_zap");
    driver::MemoryFirmwareSource source = files.source();
    AdrenoA5xxZapShader zap;
    CHECK(zap.prepare(region.node(), chip(ChipKind::A530), &source, &secure, arena) == ZapResult::Loaded);
  }
  // The image in neither place.
  {
    Files files;
    driver::MemoryFirmwareSource source = files.source();
    AdrenoA5xxZapShader zap;
    CHECK(zap.prepare(region.node(), chip(ChipKind::A530), &source, &secure, arena) == ZapResult::Failed);
    CHECK(zap.error() == ZapError::NoSuchFile);
    CHECK(zap.missing().equals(StringView("qcom/a530_zap.mdt")));
  }
  // A segment missing (and not inside the .mdt).
  {
    Files files = standard_files();
    files.names.pop_back(), files.data.pop_back();
    driver::MemoryFirmwareSource source = files.source();
    AdrenoA5xxZapShader zap;
    CHECK(zap.prepare(region.node(), chip(ChipKind::A530), &source, &secure, arena) == ZapResult::Failed);
    CHECK(zap.error() == ZapError::NoSuchFile);
    CHECK(zap.missing().equals(StringView("qcom/a530_zap.b03")));
  }
  // A segment file shorter than its header says.
  {
    Files files = standard_files();
    files.data[1].resize(0x80);
    driver::MemoryFirmwareSource source = files.source();
    AdrenoA5xxZapShader zap;
    CHECK(zap.prepare(region.node(), chip(ChipKind::A530), &source, &secure, arena) == ZapResult::Failed);
    CHECK(zap.error() == ZapError::BadImage);
  }
  // No firmware source at all.
  {
    AdrenoA5xxZapShader zap;
    CHECK(zap.prepare(region.node(), chip(ChipKind::A530), nullptr, &secure, arena) == ZapResult::Failed);
  }
  CHECK(arena.live_heap_allocations() == 0);
}

void test_region_checks() {
  DmaArena arena;
  Files files = standard_files();
  driver::MemoryFirmwareSource source = files.source();
  FakeAdrenoA5xxSecureWorld secure;
  {
    Region small(0x1000);   // load size 0x1080
    AdrenoA5xxZapShader zap;
    CHECK(zap.prepare(small.node(), chip(ChipKind::A530), &source, &secure, arena) == ZapResult::Failed);
    CHECK(zap.error() == ZapError::TooLarge);
    CHECK(secure.calls.empty());   // nothing sent to the secure world
  }
  {
    Files outside;
    outside.add("qcom/a530_zap.mdt", build_mdt(fixed_layout(kRegion - 0x1000)));
    outside.add("qcom/a530_zap.b02", filled(0x100, 0));
    outside.add("qcom/a530_zap.b03", filled(0x80, 0));
    driver::MemoryFirmwareSource s = outside.source();
    Region region;
    AdrenoA5xxZapShader zap;
    CHECK(zap.prepare(region.node(), chip(ChipKind::A530), &s, &secure, arena) == ZapResult::Failed);
    CHECK(zap.error() == ZapError::TooLarge);   // a fixed address below the region
  }
  {
    Region region;
    ZapNode node = region.node();
    node.region_resolved = false;
    AdrenoA5xxZapShader zap;
    CHECK(zap.prepare(node, chip(ChipKind::A530), &source, &secure, arena) == ZapResult::Failed);
    CHECK(zap.error() == ZapError::NoRegion);
    // Remembered: "not available" even once the node looks right.
    CHECK(zap.prepare(region.node(), chip(ChipKind::A530), &source, &secure, arena) == ZapResult::Failed);
    CHECK(zap.error() == ZapError::NoRegion);
  }
}

void test_presence_and_pas() {
  DmaArena arena;
  Files files = standard_files();
  driver::MemoryFirmwareSource source = files.source();
  Region region;
  // No node: "not present", remembered.
  {
    FakeAdrenoA5xxSecureWorld secure;
    AdrenoA5xxZapShader zap;
    ZapNode none;
    CHECK(zap.prepare(none, chip(ChipKind::A530), &source, &secure, arena) == ZapResult::NoNode);
    CHECK(zap.prepare(region.node(), chip(ChipKind::A530), &source, &secure, arena) == ZapResult::NoNode);
    CHECK(secure.calls.empty());
  }
  // PAS not up: defer (not remembered).
  {
    FakeAdrenoA5xxSecureWorld secure;
    secure.available = false;
    AdrenoA5xxZapShader zap;
    CHECK(zap.prepare(region.node(), chip(ChipKind::A530), &source, &secure, arena) == ZapResult::PasUnavailable);
    CHECK(zap.prepare(region.node(), chip(ChipKind::A530), &source, nullptr, arena) == ZapResult::PasUnavailable);
    secure.available = true;
    CHECK(zap.prepare(region.node(), chip(ChipKind::A530), &source, &secure, arena) == ZapResult::Loaded);
  }
  // "Not supported": this init fails, later ones treat the zap shader as not present.
  {
    FakeAdrenoA5xxSecureWorld secure;
    secure.auth_result = PasStatus::NotSupported;
    AdrenoA5xxZapShader zap;
    CHECK(zap.prepare(region.node(), chip(ChipKind::A530), &source, &secure, arena) == ZapResult::Failed);
    CHECK(zap.error() == ZapError::NotSupported);
    CHECK(zap.prepare(region.node(), chip(ChipKind::A530), &source, &secure, arena) == ZapResult::NoNode);
  }
  // Authentication failures are not remembered: the next init tries again.
  for (int step = 0; step < 3; ++step) {
    FakeAdrenoA5xxSecureWorld secure;
    if (step == 0) secure.init_result = PasStatus::Failed;
    if (step == 1) secure.mem_result = PasStatus::Failed;
    if (step == 2) secure.auth_result = PasStatus::Failed;
    AdrenoA5xxZapShader zap;
    CHECK(zap.prepare(region.node(), chip(ChipKind::A530), &source, &secure, arena) == ZapResult::Failed);
    CHECK(zap.error() == ZapError::PasFailed);
    CHECK(secure.calls.size() == static_cast<size_t>(step + 1));
    secure.init_result = secure.mem_result = secure.auth_result = PasStatus::Ok;
    CHECK(zap.prepare(region.node(), chip(ChipKind::A530), &source, &secure, arena) == ZapResult::Loaded);
  }
}

void test_out_of_memory() {
  Files files = standard_files();
  driver::MemoryFirmwareSource source = files.source();
  FakeAdrenoA5xxSecureWorld secure;
  Region region;
  for (uint32_t n = 0; n < 32; ++n) {
    DmaArena arena;
    AdrenoA5xxZapShader zap;
    arena.fail_after(n);
    const ZapResult r = zap.prepare(region.node(), chip(ChipKind::A530), &source, &secure, arena);
    arena.clear_failures();
    CHECK(arena.live_heap_allocations() == 0);
    if (r == ZapResult::Loaded) break;
    CHECK(r == ZapResult::Failed);
    CHECK(n < 31);
  }
}

}  // namespace

int main() {
  test_parse();
  test_load_and_resume();
  test_a506_cpz_retention();
  test_relocatable_and_unsplit();
  test_names_and_missing_files();
  test_region_checks();
  test_presence_and_pas();
  test_out_of_memory();
  if (g_failed) {
    printf("AdrenoA5xxZapTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AdrenoA5xxZapTest: all passed\n");
  return 0;
}
