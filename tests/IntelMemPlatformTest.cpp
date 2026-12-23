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

// Platform facts of the Intel memory-and-submission unit (MemoryAndSubmission.md 2 to 4, 9) and the generated tables.
#include <stdio.h>
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemContextLayouts.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemPlatform.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemRegisters.hpp"

using namespace hardware::intel_mem;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

void test_versions_and_schemes() {
  CHECK(make_device(Platform::I830).graphics_version == 200);
  CHECK(make_device(Platform::Haswell).graphics_version == 750);
  CHECK(make_device(Platform::Skylake).gen() == 9);
  CHECK(make_device(Platform::Dg2).graphics_version == 1255 && platform_info(Platform::Dg2).discrete);
  CHECK(make_device(Platform::MeteorLake).media_version == 1300 && has_media_gt(make_device(Platform::MeteorLake)));
  CHECK(!has_media_gt(make_device(Platform::TigerLake)));
  for (uint32_t p = 0; p < static_cast<uint32_t>(Platform::Count); ++p) {
    const IntelMemDevice d = make_device(static_cast<Platform>(p));
    CHECK(d.valid());
    CHECK(platform_info(d.platform).name != nullptr);
    CHECK(ggtt_entry_bytes(d) == (d.graphics_version >= 800 ? 8u : 4u));
    if (d.graphics_version < 600) CHECK(forcewake_table(d, false) == ForcewakeTable::None);
  }
  CHECK(forcewake_scheme(make_device(Platform::I965G)) == ForcewakeScheme::None);
  CHECK(forcewake_scheme(make_device(Platform::Ironlake)) == ForcewakeScheme::IronlakeDummy);
  CHECK(forcewake_scheme(make_device(Platform::SandyBridge)) == ForcewakeScheme::SandyBridge);
  CHECK(forcewake_scheme(make_device(Platform::IvyBridge)) == ForcewakeScheme::IvyBridge);
  CHECK(forcewake_scheme(make_device(Platform::Broadwell)) == ForcewakeScheme::Haswell);
  CHECK(forcewake_scheme(make_device(Platform::Cherryview)) == ForcewakeScheme::Valleyview);
  CHECK(forcewake_scheme(make_device(Platform::CoffeeLake)) == ForcewakeScheme::Gen9);
  CHECK(forcewake_scheme(make_device(Platform::Dg2)) == ForcewakeScheme::Gen11);
  CHECK(forcewake_scheme(make_device(Platform::MeteorLake)) == ForcewakeScheme::MeteorLake);
  CHECK(forcewake_table(make_device(Platform::Broadwell), false) == ForcewakeTable::Gen6To8);
  CHECK(forcewake_table(make_device(Platform::Geminilake), false) == ForcewakeTable::Gen9);
  CHECK(forcewake_table(make_device(Platform::AlderLake), false) == ForcewakeTable::Gen12);
  CHECK(forcewake_table(make_device(Platform::MeteorLake), true) == ForcewakeTable::MtlMedia);
  CHECK(forcewake_table(make_device(Platform::LunarLake), false) == ForcewakeTable::None);
  CHECK(shadow_table(make_device(Platform::IvyBridge), false) == ShadowTable::None);
  CHECK(shadow_table(make_device(Platform::Broadwell), false) == ShadowTable::Gen8Gen9);
  CHECK(ppgtt_kind(make_device(Platform::Haswell)) == PpgttKind::Aliasing);
  CHECK(ppgtt_kind(make_device(Platform::Cherryview)) == PpgttKind::Full3);
  CHECK(ppgtt_kind(make_device(Platform::TigerLake)) == PpgttKind::Full4);
  CHECK(ppgtt_kind(make_device(Platform::I965G)) == PpgttKind::None);
}

void test_memory_facts() {
  CHECK(fence_count(make_device(Platform::I830)) == 8);
  CHECK(fence_count(make_device(Platform::I945G)) == 16);
  CHECK(fence_count(make_device(Platform::IvyBridge)) == 32);
  CHECK(fence_count(make_device(Platform::Skylake)) == 32);
  CHECK(fence_count(make_device(Platform::Cherryview)) == 16);
  CHECK(fence_count(make_device(Platform::Dg2)) == 0 && !has_aperture(make_device(Platform::Dg2)));
  CHECK(has_physical_status_page(make_device(Platform::I830)) && !has_physical_status_page(make_device(Platform::G33)));
  IntelMemDevice ilk = make_device(Platform::Ironlake);
  CHECK(gtt_write_combining_allowed(ilk));
  ilk.vtd_active = true;
  CHECK(!gtt_write_combining_allowed(ilk));
  CHECK(!gtt_write_combining_allowed(make_device(Platform::Broxton)));
  CHECK(gtt_write_combining_allowed(make_device(Platform::Skylake)));
  CHECK(dma_address_bits(make_device(Platform::I830)) == 32);
  CHECK(dma_address_bits(make_device(Platform::Dg2)) == 46);
}

void test_engines() {
  uint32_t base = 0;
  const IntelMemDevice skl = make_device(Platform::Skylake);
  CHECK(engine_base(skl, EngineClass::Render, 0, &base) && base == 0x2000);
  CHECK(engine_base(skl, EngineClass::Video, 0, &base) && base == 0x12000);
  CHECK(engine_base(skl, EngineClass::Video, 1, &base) && base == 0x1c000);
  CHECK(engine_base(skl, EngineClass::VideoEnhance, 0, &base) && base == 0x1a000);
  CHECK(engine_base(skl, EngineClass::Copy, 0, &base) && base == 0x22000);
  CHECK(!engine_base(skl, EngineClass::Compute, 0, &base));
  CHECK(!engine_base(skl, EngineClass::Render, 1, &base));
  const IntelMemDevice tgl = make_device(Platform::TigerLake);
  CHECK(engine_base(tgl, EngineClass::Video, 2, &base) && base == 0x1d0000);
  CHECK(!engine_base(tgl, EngineClass::Video, 4, &base));
  CHECK(engine_base(tgl, EngineClass::VideoEnhance, 1, &base) && base == 0x1d8000);
  CHECK(!engine_base(tgl, EngineClass::VideoEnhance, 2, &base));
  const IntelMemDevice dg2 = make_device(Platform::Dg2);
  CHECK(engine_base(dg2, EngineClass::Compute, 3, &base) && base == 0x26000);
  CHECK(engine_base(dg2, EngineClass::Video, 7, &base) && base == 0x1f4000);
  CHECK(engine_base(make_device(Platform::PonteVecchio), EngineClass::Copy, 8, &base) && base == 0x3ee000);
  CHECK(engine_base(make_device(Platform::Ironlake), EngineClass::Video, 0, &base) && base == 0x4000);
  CHECK(!engine_base(make_device(Platform::I945G), EngineClass::Video, 0, &base));
  CHECK(!engine_base(make_device(Platform::Ironlake), EngineClass::Copy, 0, &base));
  CHECK(engine_base(make_device(Platform::MeteorLake), EngineClass::Other, 0, &base) && base == 0x11a000);
  // Fuses: before 12.55 a set bit disables the engine, from 12.55 a set bit enables it.
  const MediaEngineMask a = media_engines_from_fuse(tgl, 0x00010002);
  CHECK(a.video == 0xFD && a.video_enhance == 0xE);
  const MediaEngineMask b = media_engines_from_fuse(dg2, 0x00010002);
  CHECK(b.video == 0x02 && b.video_enhance == 0x1);
  // GMD_ID
  GmdId id;
  CHECK(gmd_id_decode((12u << 22) | (70u << 14) | 4, &id) && id.version() == 1270 && id.revision == 4);
  CHECK(!gmd_id_decode(0, &id) && !gmd_id_decode(0xFFFFFFFFu, &id) && !gmd_id_decode(70u << 14, &id));
}

void test_generated() {
  CHECK(reg::kRingTailEngine == 0x30);
  CHECK(reg::kRingHeadEngine == 0x34);
  uint32_t tables = 0;
  for (const layout::Table* table : layout::kAllTables) {
    ++tables;
    CHECK(table->row_count > 0 && table->rows != nullptr);
    uint32_t dword = 0;
    for (uint32_t i = 0; i < table->row_count; ++i) {
      CHECK(table->rows[i].dword >= dword);
      dword = table->rows[i].dword;
    }
    CHECK(table->end_dword >= dword);
  }
  CHECK(tables == 20);
}

}  // namespace

int main() {
  test_versions_and_schemes();
  test_memory_facts();
  test_engines();
  test_generated();
  if (g_failed) {
    printf("IntelMemPlatformTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelMemPlatformTest: all passed\n");
  return 0;
}
