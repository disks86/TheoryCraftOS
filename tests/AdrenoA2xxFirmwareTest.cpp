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

// Host test of the A2xx microcode images (docs/Hardware/Qualcomm/AdrenoA2xx.md 8): the lookup order and the remembered location, the PM4 and
// PFP size rules, the version words and protected-mode support, the A225 patch-5 image and sync-lock test, and every truncation and a bit flip
// in every byte of an image (none may crash; a bad one is refused and nothing is kept).
#include <stdio.h>
#include <string>
#include <vector>
#include "DmaArena.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA2xx/AdrenoA2xxFirmware.hpp"

using namespace hardware;
using namespace hardware::adreno_a2xx;
using drivertest::DmaArena;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

std::vector<uint8_t> image(uint32_t dwords, uint32_t version_index, uint32_t version) {
  std::vector<uint8_t> bytes(dwords * 4u);
  for (uint32_t i = 1; i < dwords; ++i) {
    const uint32_t v = i == version_index ? version : 0x1000u + i;
    for (uint32_t b = 0; b < 4; ++b) bytes[i * 4 + b] = static_cast<uint8_t>(v >> (8 * b));
  }
  return bytes;
}
std::vector<uint8_t> pm4_image(uint32_t instructions, uint32_t version) { return image(1 + 3 * instructions, 1, version); }
std::vector<uint8_t> pfp_image(uint32_t instructions, uint32_t version) { return image(1 + instructions, 5, version); }
ConstByteView view(const std::vector<uint8_t>& v) { return ConstByteView(v.data(), v.size()); }

// Records the names asked for.
struct RecordingSource final : driver::IFirmwareSource {
  std::vector<std::pair<std::string, const std::vector<uint8_t>*>> images;
  std::vector<std::string> asked;
  bool read(StringView name, ByteBuffer& out) override {
    asked.emplace_back(name.data(), name.size());
    for (auto& [n, bytes] : images) {
      if (name == StringView(n.data(), n.size())) {
        out.clear();
        return out.append(view(*bytes));
      }
    }
    return false;
  }
};

void test_rules() {
  CHECK(check_pm4_image(view(pm4_image(1, 1))) == ImageRule::Ok);
  CHECK(check_pm4_image(view(pm4_image(768, 1))) == ImageRule::Ok);
  CHECK(check_pm4_image(view(pm4_image(769, 1))) == ImageRule::TooLarge);
  CHECK(check_pm4_image(view(image(1, 0, 0))) == ImageRule::Empty);
  CHECK(check_pm4_image(ConstByteView()) == ImageRule::Empty);
  CHECK(check_pm4_image(view(image(3, 1, 1))) == ImageRule::NotInstructions);   // 12 bytes: not 4 mod 12
  std::vector<uint8_t> odd = pm4_image(2, 1);
  odd.pop_back();
  CHECK(check_pm4_image(view(odd)) == ImageRule::NotDwords);
  CHECK(check_pfp_image(view(pfp_image(288, 1))) == ImageRule::Ok);
  CHECK(check_pfp_image(view(pfp_image(289, 1))) == ImageRule::TooLarge);
  CHECK(check_pfp_image(view(image(1, 0, 0))) == ImageRule::Empty);
  CHECK(StringView(image_rule_name(ImageRule::NotInstructions)).size() > 0);
}

void test_lookup(DmaArena& arena) {
  const ChipIdentity a220 = *identify_device_tree(0x02020000u);
  const std::vector<uint8_t> pm4 = pm4_image(10, 0x00220470u), pfp = pfp_image(10, 0x00220471u);
  {
    // Both in qcom/.
    RecordingSource source;
    source.images = {{"qcom/leia_pm4_470.fw", &pm4}, {"qcom/leia_pfp_470.fw", &pfp}};
    AdrenoA2xxFirmware fw(arena);
    CHECK(fw.load(&source, a220) == FirmwareError::None);
    CHECK(fw.loaded() && fw.location() == 0);
    CHECK_EQ(fw.pm4_version(), 0x00220470u);
    CHECK_EQ(fw.pfp_version(), 0x00220471u);
    CHECK(fw.supports_protection());
    CHECK_EQ(fw.pm4().loaded_dwords(), 30);
    CHECK_EQ(fw.pfp().loaded_dwords(), 10);
    CHECK(source.asked.size() == 2 && source.asked[0] == "qcom/leia_pm4_470.fw" && source.asked[1] == "qcom/leia_pfp_470.fw");
  }
  {
    // The legacy location works: the PFP is tried there first.
    RecordingSource source;
    source.images = {{"leia_pm4_470.fw", &pm4}, {"leia_pfp_470.fw", &pfp}};
    AdrenoA2xxFirmware fw(arena);
    CHECK(fw.load(&source, a220) == FirmwareError::None);
    CHECK(fw.location() == 1);
    CHECK(source.asked.size() == 3 && source.asked[0] == "qcom/leia_pm4_470.fw" && source.asked[1] == "leia_pm4_470.fw" &&
          source.asked[2] == "leia_pfp_470.fw");
  }
  {
    // Mixed: PM4 in qcom/, PFP only in the legacy place.
    RecordingSource source;
    source.images = {{"qcom/leia_pm4_470.fw", &pm4}, {"leia_pfp_470.fw", &pfp}};
    AdrenoA2xxFirmware fw(arena);
    CHECK(fw.load(&source, a220) == FirmwareError::None);
  }
  {
    RecordingSource source;
    AdrenoA2xxFirmware fw(arena);
    CHECK(fw.load(&source, a220) == FirmwareError::MissingPm4);
    CHECK(StringView(fw.missing_name()) == "leia_pm4_470.fw" && !fw.loaded());
    source.images = {{"qcom/leia_pm4_470.fw", &pm4}};
    CHECK(fw.load(&source, a220) == FirmwareError::MissingPfp);
    CHECK(StringView(fw.missing_name()) == "leia_pfp_470.fw" && !fw.loaded());
    CHECK(fw.load(nullptr, a220) == FirmwareError::NoSource);
  }
  {
    // Legacy PM4 (version 0): no protected mode.
    const std::vector<uint8_t> legacy = pm4_image(10, 0);
    RecordingSource source;
    source.images = {{"qcom/yamato_pm4.fw", &legacy}, {"qcom/yamato_pfp.fw", &pfp}};
    AdrenoA2xxFirmware fw(arena);
    CHECK(fw.load(&source, *identify_device_tree(0x02000000u)) == FirmwareError::None);
    CHECK(!fw.supports_protection());
  }
  {
    // A225 patch 5 asks for a225p5_pm4.fw and the normal PFP; the sync lock follows the versions.
    const std::vector<uint8_t> new_pm4 = pm4_image(10, 0x225011), new_pfp = pfp_image(10, 0x225002), old_pfp = pfp_image(10, 0x225001);
    RecordingSource source;
    source.images = {{"qcom/a225p5_pm4.fw", &new_pm4}, {"qcom/a225_pfp.fw", &new_pfp}};
    const ChipIdentity patch5 = *identify_kgsl(make_chip_id(2, 2, 0, 5));
    AdrenoA2xxFirmware fw(arena);
    CHECK(fw.load(&source, patch5) == FirmwareError::None);
    CHECK(fw.supports_iommu_sync_lock(patch5.info()));
    CHECK(!fw.supports_iommu_sync_lock(chip_info(Model::A220)));
    source.images = {{"qcom/a225_pm4.fw", &new_pm4}, {"qcom/a225_pfp.fw", &old_pfp}};
    CHECK(fw.load(&source, *identify_kgsl(make_chip_id(2, 2, 0, 6))) == FirmwareError::None);
    CHECK(!fw.supports_iommu_sync_lock(chip_info(Model::A225)));
  }
  {
    // A bad image found is refused and named.
    const std::vector<uint8_t> bad = image(3, 1, 1);
    RecordingSource source;
    source.images = {{"qcom/leia_pm4_470.fw", &bad}, {"qcom/leia_pfp_470.fw", &pfp}};
    AdrenoA2xxFirmware fw(arena);
    CHECK(fw.load(&source, a220) == FirmwareError::BadPm4);
    CHECK(StringView(fw.missing_name()) == "leia_pm4_470.fw" && !fw.loaded());
    source.images = {{"qcom/leia_pm4_470.fw", &pm4}, {"qcom/leia_pfp_470.fw", &bad}};
    CHECK(fw.load(&source, a220) == FirmwareError::None);   // 12-byte PFP: 2 instructions is fine for the PFP rule
    const std::vector<uint8_t> empty = image(1, 0, 0);
    source.images = {{"qcom/leia_pm4_470.fw", &pm4}, {"qcom/leia_pfp_470.fw", &empty}};
    CHECK(fw.load(&source, a220) == FirmwareError::BadPfp);
    CHECK(StringView(fw.missing_name()) == "leia_pfp_470.fw");
  }
  {
    // Out of memory while reading.
    RecordingSource source;
    source.images = {{"qcom/leia_pm4_470.fw", &pm4}, {"qcom/leia_pfp_470.fw", &pfp}};
    AdrenoA2xxFirmware fw(arena);
    arena.fail_after(0);
    CHECK(fw.load(&source, a220) != FirmwareError::None);
    arena.clear_failures();
    CHECK(!fw.loaded());
  }
}

void test_truncation_and_bit_flips(DmaArena& arena) {
  const std::vector<uint8_t> pm4 = pm4_image(4, 0x123), pfp = pfp_image(6, 0x456);
  AdrenoA2xxFirmware fw(arena);
  // Every truncation: accepted only at the sizes the rules allow.
  for (size_t n = 0; n <= pm4.size(); ++n) {
    std::vector<uint8_t> cut(pm4.begin(), pm4.begin() + static_cast<long>(n));
    const bool ok = n > 4 && n % 4 == 0 && (n - 4) % 12 == 0;
    CHECK((fw.adopt(view(cut), view(pfp)) == FirmwareError::None) == ok);
    CHECK(fw.loaded() == ok);
  }
  for (size_t n = 0; n <= pfp.size(); ++n) {
    std::vector<uint8_t> cut(pfp.begin(), pfp.begin() + static_cast<long>(n));
    const bool ok = n > 4 && n % 4 == 0;
    CHECK((fw.adopt(view(pm4), view(cut)) == FirmwareError::None) == ok);
    if (ok) CHECK_EQ(fw.pfp_version(), n >= 24 ? 0x456u : 0u);
  }
  // A flipped bit in any byte changes contents, never the size rule: always accepted, and the version follows the flipped word.
  for (size_t i = 0; i < pm4.size(); ++i) {
    for (uint32_t bit = 0; bit < 8; bit += 3) {
      std::vector<uint8_t> flipped = pm4;
      flipped[i] = static_cast<uint8_t>(flipped[i] ^ (1u << bit));
      CHECK(fw.adopt(view(flipped), view(pfp)) == FirmwareError::None);
      if (i >= 4 && i < 8) CHECK_EQ(fw.pm4_version(), 0x123u ^ (1u << (8 * (i - 4) + bit)));
      else CHECK_EQ(fw.pm4_version(), 0x123u);
    }
  }
}

}  // namespace

int main() {
  DmaArena arena;
  const uint64_t heap = arena.live_heap_allocations();
  const uint64_t device = arena.live_device_allocations();
  test_rules();
  test_lookup(arena);
  test_truncation_and_bit_flips(arena);
  CHECK(arena.live_heap_allocations() == heap && arena.live_device_allocations() == device);
  if (g_failed) {
    printf("AdrenoA2xxFirmwareTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AdrenoA2xxFirmwareTest: all passed\n");
  return 0;
}
