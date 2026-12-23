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

// Host test of the A5xx firmware loading (docs/Hardware/Qualcomm/AdrenoA5xx.md 7 probe step 6, 8): the qcom/ lookup order, the CP images copied
// without their header into read-only GPU buffers, CP_WHERE_AM_I detection, the GPMU IB on A530/A540 (missing file fatal, invalid file skipped),
// truncated and bit-flipped images, and allocation and mapping failure at every step with nothing left behind.
#include <stdio.h>
#include <string.h>
#include <string>
#include <vector>
#include "DmaArena.hpp"
#include "FakeAdrenoA5xxGpuMap.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxFirmware.hpp"

using namespace hardware;
using namespace hardware::adreno_a5xx;
using drivertest::DmaArena;
using drivertest::FakeAdrenoA5xxGpuMap;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

const ChipInfo& chip(ChipKind kind) {
  for (const ChipInfo& c : kChips)
    if (c.kind == kind) return c;
  return kChips[0];
}

std::vector<uint8_t> bytes_of_words(const std::vector<uint32_t>& words) {
  std::vector<uint8_t> out;
  for (uint32_t v : words)
    for (uint32_t b = 0; b < 4; ++b) out.push_back(static_cast<uint8_t>(v >> (b * 8)));
  return out;
}

// A CP file: a header dword, then `dwords` microcode dwords. For the PFP, loaded dwords 0 and 2 decide CP_WHERE_AM_I.
std::vector<uint8_t> cp_file(uint32_t tag, uint32_t dwords, bool where_am_i) {
  std::vector<uint32_t> w{0x00000001};
  for (uint32_t i = 0; i < dwords; ++i) w.push_back(tag | i);
  if (dwords >= 3) {
    w[1] = where_am_i ? 0x0000000a : 0x00000005;
    w[3] = where_am_i ? 0x00000001 : 0x00000000;
  }
  return bytes_of_words(w);
}

std::vector<uint8_t> fw2(uint32_t header, uint32_t code) {
  std::vector<uint32_t> g{2 + header + code, kGpmuImageId, header};
  for (uint32_t i = 0; i < header; ++i) g.push_back(0xEE000000 | i);
  for (uint32_t i = 0; i < code; ++i) g.push_back(0xC0DE0000 | i);
  return bytes_of_words(g);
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

Files standard(bool prefix, bool where_am_i, bool gpmu = true) {
  Files f;
  const std::string p = prefix ? "qcom/" : "";
  f.add(p + "a530_pm4.fw", cp_file(0x4D000000, 300, false));
  f.add(p + "a530_pfp.fw", cp_file(0x50000000, 200, where_am_i));
  if (gpmu) {
    f.add(p + "a530v3_gpmu.fw2", fw2(2, 300));
    f.add(p + "a540_gpmu.fw2", fw2(0, 128));
  }
  return f;
}

bool content_is(const AdrenoA5xxGpuBuffer& buffer, const std::vector<uint8_t>& file) {
  if (file.size() < 4 || buffer.size() < file.size() - 4) return false;
  return memcmp(buffer.view().data(), file.data() + 4, file.size() - 4) == 0;
}

void test_load() {
  for (bool prefix : {true, false}) {
    DmaArena arena;
    FakeAdrenoA5xxGpuMap map;
    Files files = standard(prefix, true);
    auto source = files.source();
    AdrenoA5xxFirmware fw;
    CHECK(fw.load(&source, arena, map, chip(ChipKind::A530)) == FirmwareStatus::Ok);
    CHECK(fw.loaded());
    CHECK(fw.where_am_i());
    CHECK(content_is(fw.pm4_buffer(), files.data[0]));
    CHECK(content_is(fw.pfp_buffer(), files.data[1]));
    CHECK(fw.pm4_address() != 0 && fw.pfp_address() != 0 && fw.pm4_address() != fw.pfp_address());
    CHECK(map.mapping_at(fw.pm4_address()) && map.mapping_at(fw.pm4_address())->flags == kMapReadOnly);
    CHECK(map.mapping_at(fw.pfp_address()) && map.mapping_at(fw.pfp_address())->flags == kMapReadOnly);
    // GPMU IB: 300 dwords in chunks of 127 (3 headers), the first a PKT4 to GPMU_INST_RAM_BASE.
    CHECK_EQ(fw.gpmu_ib_dwords(), 300 + 3);
    CHECK(fw.gpmu_ib_address() != 0);
    CHECK(map.mapping_at(fw.gpmu_ib_address()) && map.mapping_at(fw.gpmu_ib_address())->flags == kMapReadOnly);
    uint32_t first = 0;
    memcpy(&first, fw.gpmu_buffer().view().data(), 4);
    CHECK_EQ((first >> 28), 4);                 // type 4
    CHECK_EQ((first >> 8) & 0x3ffff, 0x8800);   // GPMU_INST_RAM_BASE
    CHECK_EQ(first & 0x7f, 127);
    CHECK(fw.gpmu_error() == GpmuImageError::None);
    CHECK_EQ(map.live(), 3);
    // Loaded once: a second call reads nothing.
    CHECK(fw.load(&source, arena, map, chip(ChipKind::A530)) == FirmwareStatus::Ok);
    CHECK_EQ(map.live(), 3);
    CHECK(fw.release(map));
    CHECK_EQ(map.live(), 0);
    CHECK_EQ(arena.live_device_allocations(), 0);
    CHECK_EQ(arena.live_heap_allocations(), 0);
    // After release (the debug reset) the files are read again.
    CHECK(fw.load(&source, arena, map, chip(ChipKind::A540)) == FirmwareStatus::Ok);
    CHECK_EQ(fw.gpmu_ib_dwords(), 128 + 2);
    CHECK(fw.release(map));
  }
  {
    // A chip without a GPMU needs no .fw2; old microcode has no CP_WHERE_AM_I.
    DmaArena arena;
    FakeAdrenoA5xxGpuMap map;
    Files files = standard(true, false, false);
    auto source = files.source();
    AdrenoA5xxFirmware fw;
    CHECK(fw.load(&source, arena, map, chip(ChipKind::A505)) == FirmwareStatus::Ok);
    CHECK(!fw.where_am_i());
    CHECK_EQ(fw.gpmu_ib_dwords(), 0);
    CHECK_EQ(fw.gpmu_ib_address(), 0);
    CHECK_EQ(map.live(), 2);
    CHECK(fw.release(map));
  }
}

void test_missing() {
  struct Case {
    const char* drop;
    ChipKind chip;
    const char* missing;
  };
  for (const Case& c : {Case{"qcom/a530_pm4.fw", ChipKind::A530, "a530_pm4.fw"}, Case{"qcom/a530_pfp.fw", ChipKind::A512, "a530_pfp.fw"},
                        Case{"qcom/a530v3_gpmu.fw2", ChipKind::A530, "a530v3_gpmu.fw2"}, Case{"qcom/a540_gpmu.fw2", ChipKind::A540, "a540_gpmu.fw2"}}) {
    DmaArena arena;
    FakeAdrenoA5xxGpuMap map;
    Files all = standard(true, true);
    Files files;
    for (size_t i = 0; i < all.names.size(); ++i)
      if (all.names[i] != c.drop) files.add(all.names[i], all.data[i]);
    auto source = files.source();
    AdrenoA5xxFirmware fw;
    CHECK(fw.load(&source, arena, map, chip(c.chip)) == FirmwareStatus::Missing);
    CHECK(fw.missing() && strcmp(fw.missing(), c.missing) == 0);
    CHECK(!fw.loaded());
    CHECK_EQ(map.live(), 0);
    CHECK_EQ(arena.live_device_allocations(), 0);
  }
  {
    DmaArena arena;
    FakeAdrenoA5xxGpuMap map;
    AdrenoA5xxFirmware fw;
    CHECK(fw.load(nullptr, arena, map, chip(ChipKind::A530)) == FirmwareStatus::NoSource);
    CHECK(fw.missing() != nullptr);
  }
  CHECK(firmware_status_name(FirmwareStatus::Missing)[0] != 0);
}

void test_bad_images() {
  {
    // A CP file that is not whole dwords, or only a header.
    for (const std::vector<uint8_t>& pm4 : {std::vector<uint8_t>{1, 2, 3, 4, 5}, std::vector<uint8_t>{1, 0, 0, 0}}) {
      DmaArena arena;
      FakeAdrenoA5xxGpuMap map;
      Files files = standard(true, true);
      files.data[0] = pm4;
      auto source = files.source();
      AdrenoA5xxFirmware fw;
      CHECK(fw.load(&source, arena, map, chip(ChipKind::A530)) == FirmwareStatus::BadImage);
      CHECK_EQ(map.live(), 0);
      CHECK_EQ(arena.live_device_allocations(), 0);
    }
  }
  {
    // A .fw2 that fails the checks: no IB, the load still succeeds.
    DmaArena arena;
    FakeAdrenoA5xxGpuMap map;
    Files files = standard(true, true);
    files.data[2][4] = 3;   // image ID 3
    auto source = files.source();
    AdrenoA5xxFirmware fw;
    CHECK(fw.load(&source, arena, map, chip(ChipKind::A530)) == FirmwareStatus::Ok);
    CHECK_EQ(fw.gpmu_ib_dwords(), 0);
    CHECK(fw.gpmu_error() == GpmuImageError::NotGpmu);
    CHECK_EQ(map.live(), 2);
    CHECK(fw.release(map));
  }
  // Every truncated prefix and every single-bit flip of the PFP and the .fw2: no crash; the result follows the checks.
  Files base = standard(true, true);
  for (int which : {1, 2}) {
    const std::vector<uint8_t> original = base.data[which];
    for (size_t n = 0; n <= original.size(); n += (which == 1 ? 1 : 3)) {
      DmaArena arena;
      FakeAdrenoA5xxGpuMap map;
      Files files = base;
      files.data[which].resize(n);
      auto source = files.source();
      AdrenoA5xxFirmware fw;
      const FirmwareStatus s = fw.load(&source, arena, map, chip(ChipKind::A530));
      if (which == 1) {
        // Empty: missing (the source refuses empty files); not whole dwords or header only: bad; else fine.
        const FirmwareStatus want = n == 0 ? FirmwareStatus::Missing : (n % 4 != 0 || n == 4) ? FirmwareStatus::BadImage : FirmwareStatus::Ok;
        CHECK(s == want);
        if (s == FirmwareStatus::Ok) CHECK(fw.where_am_i() == (n >= 16));
      } else {
        CHECK(s == (n == 0 ? FirmwareStatus::Missing : FirmwareStatus::Ok));
        if (s == FirmwareStatus::Ok) CHECK((fw.gpmu_ib_dwords() != 0) == (n == original.size()));
      }
      CHECK(fw.release(map));
      CHECK_EQ(arena.live_device_allocations(), 0);
    }
    for (size_t bit = 0; bit < original.size() * 8; bit += (which == 1 ? 7 : 3)) {
      DmaArena arena;
      FakeAdrenoA5xxGpuMap map;
      Files files = base;
      files.data[which][bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
      auto source = files.source();
      AdrenoA5xxFirmware fw;
      CHECK(fw.load(&source, arena, map, chip(ChipKind::A530)) == FirmwareStatus::Ok);
      if (which == 1) CHECK(content_is(fw.pfp_buffer(), files.data[1]));
      if (which == 2 && bit < 12 * 8) {
        // A flip in g[0..2] that breaks a rule leaves no IB.
        if (fw.gpmu_ib_dwords() == 0) CHECK(fw.gpmu_error() != GpmuImageError::None);
      }
      CHECK(fw.release(map));
      CHECK_EQ(arena.live_device_allocations(), 0);
    }
  }
}

void test_failures() {
  // Allocation failure at every index, then mapping failure at every map call.
  for (uint32_t n = 0;; ++n) {
    DmaArena arena;
    FakeAdrenoA5xxGpuMap map;
    Files files = standard(true, true);
    auto source = files.source();
    arena.fail_after(n);
    AdrenoA5xxFirmware fw;
    const FirmwareStatus s = fw.load(&source, arena, map, chip(ChipKind::A530));
    if (s != FirmwareStatus::Ok) {
      CHECK(s == FirmwareStatus::OutOfMemory || s == FirmwareStatus::Missing);   // a file buffer that cannot grow reads as missing
      CHECK(!fw.loaded());
      CHECK_EQ(map.live(), 0);
      CHECK_EQ(arena.live_device_allocations(), 0);
      CHECK_EQ(arena.live_heap_allocations(), 0);
      continue;
    }
    CHECK(fw.release(map));
    break;
  }
  for (int n = 0; n < 3; ++n) {
    DmaArena arena;
    FakeAdrenoA5xxGpuMap map;
    map.fail_map_after = n;
    Files files = standard(true, true);
    auto source = files.source();
    AdrenoA5xxFirmware fw;
    CHECK(fw.load(&source, arena, map, chip(ChipKind::A530)) == FirmwareStatus::OutOfMemory);
    CHECK_EQ(map.live(), 0);
    CHECK_EQ(arena.live_device_allocations(), 0);
  }
}

}  // namespace

int main() {
  test_load();
  test_missing();
  test_bad_images();
  test_failures();
  if (g_failed) {
    printf("AdrenoA5xxFirmwareTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AdrenoA5xxFirmwareTest: all passed\n");
  return 0;
}
