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

// The WOPCM layout (GuCHuC/IntelUcWopcm, docs/Hardware/Intel/GuCHuC.md 7.2) against a register model whose two registers are write-once: the
// sizes per platform, the computed layout and the exact writes, locked registers (xe and i915 rules), every validation rule, registers that do
// not take the write, and sizes that would wrap.
#include <stdint.h>
#include <stdio.h>
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcWopcm.hpp"
#include "RegisterModel.hpp"

using namespace hardware::intel_uc;
using namespace drivertest;
using W = RegisterModel::Write;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint32_t K = 1024;

UcPlatform platform(UcPlatformId id, uint16_t graphics, bool discrete = false) {
  UcPlatform p;
  p.platform = id;
  p.graphics_ip = graphics;
  p.media_ip = graphics;
  p.discrete = discrete;
  return p;
}

// The two WOPCM registers as write-once registers: the first write sticks, later writes are ignored. `ignore_writes`: a register that never
// takes a write (already locked by someone with other values, or a dead shim).
struct Gt {
  RegisterModel model{"gt", 0x400000};
  Gt(bool ignore_size = false, bool ignore_offset = false) {
    once(reg::kGucWopcmSize, ignore_size);
    once(reg::kDmaGucWopcmOffset, ignore_offset);
  }
  void once(uint32_t offset, bool ignore) {
    if (ignore) {
      model.define(offset).read_only();
      return;
    }
    model.define(offset).on_write([this, offset](uint64_t) { model.define(offset).read_only(); });
  }
};

void test_sizes() {
  CHECK(uc_wopcm_size(platform(UcPlatformId::Skylake, 900)) == 1024 * K);
  CHECK(uc_wopcm_size(platform(UcPlatformId::IceLake, 1100)) == 2048 * K);
  CHECK(uc_wopcm_size(platform(UcPlatformId::TigerLake, 1200)) == 2048 * K);
  CHECK(uc_wopcm_size(platform(UcPlatformId::AlderLakeP, 1200)) == 2048 * K);
  CHECK(uc_wopcm_size(platform(UcPlatformId::MeteorLake, 1270)) == 4096 * K);
  CHECK(uc_wopcm_size(platform(UcPlatformId::Dg1, 1200, true)) == 4096 * K);
  CHECK(uc_wopcm_size(platform(UcPlatformId::Dg2, 1255, true)) == 4096 * K);
  CHECK(uc_wopcm_size(platform(UcPlatformId::Battlemage, 2001, true)) == 8192 * K);   // Lunar Lake or later first, not "discrete"
  CHECK(uc_wopcm_size(platform(UcPlatformId::LunarLake, 2004)) == 8192 * K);
  CHECK(uc_wopcm_size(platform(UcPlatformId::PantherLake, 3000)) == 8192 * K);
  CHECK(uc_wopcm_context_reserved(platform(UcPlatformId::Skylake, 900)) == 0);
  CHECK(uc_wopcm_context_reserved(platform(UcPlatformId::Broxton, 900)) == 24 * K);
  CHECK(uc_wopcm_context_reserved(platform(UcPlatformId::GeminiLake, 900)) == 24 * K);
  CHECK(uc_wopcm_context_reserved(platform(UcPlatformId::IceLake, 1100)) == 36 * K);
  CHECK(uc_wopcm_locked_size(platform(UcPlatformId::TigerLake, 1200), true) == 8192 * K);
  CHECK(uc_wopcm_locked_size(platform(UcPlatformId::NovaLakeP, 3000), false) == 16384 * K);
  CHECK(uc_wopcm_locked_size(platform(UcPlatformId::Skylake, 900), true) == 1024 * K);    // i915: privileged keeps the table size
  CHECK(uc_wopcm_locked_size(platform(UcPlatformId::Skylake, 900), false) == 8192 * K);   // deprivileged: the maximum
}

void test_program() {
  const UcPlatform tgl = platform(UcPlatformId::TigerLake, 1200);
  Gt gt;
  UcWopcmLayout layout;
  CHECK(uc_wopcm_program(gt.model, tgl, 400 * K, 300 * K, &layout) == UcWopcmError::None);
  // guc_base = align_up(300K + 16K, 16K) = 320K; guc_size = (2048K - 36K - 320K) & ~0xFFF.
  CHECK(layout.wopcm_size == 2048 * K && layout.guc_base == 320 * K && layout.guc_size == 1692 * K && !layout.was_locked && layout.huc_loading_agent);
  CHECK(layout.ggtt_floor() == 2048 * K);
  CHECK(gt.model.wrote_exactly({{reg::kGucWopcmSize, 1692 * K | 1}, {reg::kDmaGucWopcmOffset, 320 * K | 2 | 1}}));
  CHECK(gt.model.read_count(reg::kGucWopcmSize) == 2 && gt.model.read_count(reg::kDmaGucWopcmOffset) == 2);   // first look, then read-back
  CHECK(gt.model.violations().empty());

  // A second load after the registers locked takes the locked layout and writes nothing (xe: the maximum WOPCM size).
  gt.model.clear_log();
  CHECK(uc_wopcm_program(gt.model, tgl, 400 * K, 300 * K, &layout) == UcWopcmError::None);
  CHECK(layout.was_locked && layout.guc_base == 320 * K && layout.guc_size == 1692 * K && layout.wopcm_size == 8192 * K && layout.huc_loading_agent);
  CHECK(gt.model.writes().empty());
  // ... but a GuC that grew too large for the locked part fails.
  CHECK(uc_wopcm_program(gt.model, tgl, 1692 * K, 300 * K, &layout) == UcWopcmError::NoRoom);
  CHECK(gt.model.writes().empty());

  // No HuC: the GuC starts after the reserved head and the loading agent bit stays clear.
  Gt plain;
  CHECK(uc_wopcm_program(plain.model, tgl, 400 * K, 0, &layout) == UcWopcmError::None);
  CHECK(layout.guc_base == 16 * K && !layout.huc_loading_agent);
  CHECK(plain.model.writes_to(reg::kDmaGucWopcmOffset).back() == (16 * K | 1));
}

void test_locked_by_firmware() {
  // Registers locked before the driver (firmware or an earlier load), with a layout of their own.
  const UcPlatform skl = platform(UcPlatformId::Skylake, 900);
  Gt gt;
  gt.model.poke(reg::kDmaGucWopcmOffset, 0x40000 | 2 | 1);
  gt.model.poke(reg::kGucWopcmSize, 0xC0000 | 1);
  gt.model.poke(reg::kGucShimControl2, 1u << 29);   // GUC_IS_PRIVILEGED: i915 keeps the table size
  UcWopcmLayout layout;
  CHECK(uc_wopcm_program(gt.model, skl, 200 * K, 100 * K, &layout) == UcWopcmError::None);
  CHECK(layout.was_locked && layout.guc_base == 0x40000 && layout.guc_size == 0xC0000 && layout.wopcm_size == 1024 * K);
  CHECK(gt.model.writes().empty());
  // Only one of the two bits set: not a locked layout; the driver computes and writes (and the write-once registers take it).
  Gt half;
  half.model.poke(reg::kGucWopcmSize, 0xC0000 | 1);
  half.model.define(reg::kGucWopcmSize).read_only();   // ... already locked with another size
  CHECK(uc_wopcm_program(half.model, platform(UcPlatformId::TigerLake, 1200), 400 * K, 300 * K, &layout) == UcWopcmError::SizeWriteFailed);
  CHECK(half.model.writes_to(reg::kDmaGucWopcmOffset).empty());   // stopped at the first failure
}

void test_rules() {
  UcWopcmLayout layout;
  const UcPlatform tgl = platform(UcPlatformId::TigerLake, 1200);
  // guc_size >= guc_upload + 16K + 8K.
  CHECK(uc_wopcm_compute(tgl, 2048 * K, 1692 * K - 24 * K, 300 * K, &layout) == UcWopcmError::None);
  CHECK(uc_wopcm_compute(tgl, 2048 * K, 1692 * K - 24 * K + 1, 300 * K, &layout) == UcWopcmError::NoRoom);
  // A HuC so large the GuC base is clamped to the top: no room.
  CHECK(uc_wopcm_compute(tgl, 2048 * K, 4 * K, 2040 * K, &layout) == UcWopcmError::NoRoom);
  // Sizes that would wrap a 32-bit sum.
  CHECK(uc_wopcm_compute(tgl, 2048 * K, 0xFFFFFFFF, 0, &layout) == UcWopcmError::NoRoom);
  CHECK(uc_wopcm_compute(tgl, 2048 * K, 4 * K, 0xFFFFFFFF, &layout) == UcWopcmError::NoRoom);
  CHECK(uc_wopcm_compute(tgl, 16 * K, 4 * K, 0, &layout) == UcWopcmError::NoRoom);   // smaller than the context area
  // Hand-made layouts against each rule.
  UcWopcmLayout l;
  l.wopcm_size = 2048 * K;
  l.guc_base = 320 * K;
  l.guc_size = 1692 * K;
  CHECK(uc_wopcm_valid(tgl, l, 400 * K, 300 * K));
  l.guc_base = 2012 * K;   // base at the end of the usable part
  CHECK(!uc_wopcm_valid(tgl, l, 4 * K, 0));
  l.guc_base = 320 * K;
  l.guc_size = 1692 * K + 4 * K;   // runs into the context area
  CHECK(!uc_wopcm_valid(tgl, l, 400 * K, 300 * K));
  l.guc_size = 1692 * K;
  CHECK(!uc_wopcm_valid(tgl, l, 400 * K, 320 * K - 16 * K + 1));   // guc_base < huc_upload + 16K
  // Gen9: the 144 KiB dword gap, and the HuC against guc_size - 16K.
  const UcPlatform skl = platform(UcPlatformId::Skylake, 900);
  UcWopcmLayout g;
  g.wopcm_size = 1024 * K;
  g.guc_base = 16 * K;
  g.guc_size = 16 * K + 144 * K + 4;   // exactly 4 bytes left: allowed
  CHECK(uc_wopcm_valid(skl, g, 100 * K, 0));
  g.guc_size = 16 * K + 144 * K + 3;
  CHECK(!uc_wopcm_valid(skl, g, 100 * K, 0));
  // (The Gen9 rule "huc_upload <= guc_size - 16K" is implied by the others: guc_base >= huc + 16K and guc_size >= guc_base + 148K.)
  CHECK(uc_wopcm_compute(skl, 1024 * K, 200 * K, 200 * K, &g) == UcWopcmError::None && g.guc_base == 224 * K && g.guc_size == 800 * K);
  // The same layout is fine on Gen11 (no Gen9 rules) but would fail them: base + 144K + 4 > size.
  UcWopcmLayout tight{1024 * K, 512 * K, 148 * K, false, false};
  CHECK(!uc_wopcm_valid(skl, tight, 100 * K, 0));
  CHECK(uc_wopcm_valid(platform(UcPlatformId::IceLake, 1100), tight, 100 * K, 0));
}

void test_offset_write_fails() {
  Gt gt(false, true);
  UcWopcmLayout layout;
  CHECK(uc_wopcm_program(gt.model, platform(UcPlatformId::TigerLake, 1200), 400 * K, 0, &layout) == UcWopcmError::OffsetWriteFailed);
  Gt dead;
  dead.model.set_dead(true);   // all-ones: VALID and LOCKED read as set, and the all-ones layout fails validation
  CHECK(uc_wopcm_program(dead.model, platform(UcPlatformId::TigerLake, 1200), 400 * K, 0, &layout) == UcWopcmError::NoRoom);
  CHECK(uc_wopcm_error_name(UcWopcmError::OffsetWriteFailed) != nullptr);
}

}  // namespace

int main() {
  test_sizes();
  test_program();
  test_locked_by_firmware();
  test_rules();
  test_offset_write_fails();
  if (g_failed) {
    printf("IntelUcWopcmTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelUcWopcmTest: all passed\n");
  return 0;
}
