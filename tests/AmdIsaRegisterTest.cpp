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

// The generated shader register table (GcnShaderIsa.ShaderRegisters.md) and the program binding of GcnShaderIsa.md 10.1, 11.1 and 11.3:
// the table's consistency, field placement and refusal, PGM_LO/HI, RSRC1-4 of every stage on the levels that differ (values worked out by
// hand from the companion's bit positions), GFX12.5 compute (5.9.9), the user-data and merged-pointer registers, and the VGPR_COMP_CNT
// choices.
#include "FakeAmdIsaHost.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/GcnIsa/AmdIsaProgram.hpp"

using namespace hardware::amd_isa;
using amdisatest::level;

namespace {

void test_table() {
  // Every variant is well formed: fields inside 32 bits, no two fields of one variant overlapping (except GFX6
  // COMPUTE_RESOURCE_LIMITS, which lists WAVES_PER_SH twice under two names), every generation at most once per register.
  uint32_t variants = 0;
  for (const RegVariant& v : all_register_variants()) {
    ++variants;
    CHECK(v.levels != 0 && v.levels < (1u << kRegLevelCount));
    uint32_t used = 0;
    bool duplicate_ok = v.reg == ShaderReg::ComputeResourceLimits && v.levels == 1u;
    for (const RegFieldDef& f : register_fields(v)) {
      CHECK(f.width >= 1 && f.lo + f.width <= 32);
      const uint32_t mask = (f.width == 32 ? 0xFFFFFFFFu : ((1u << f.width) - 1)) << f.lo;
      if (!duplicate_ok) CHECK((used & mask) == 0);
      used |= mask;
    }
    if (v.space == RegSpace::Mmio) CHECK((v.address & 3) == 0);
  }
  CHECK(variants == 241);
  for (uint32_t r = 0; r < kShaderRegCount; ++r) {
    uint32_t seen = 0;
    for (const RegVariant& v : all_register_variants())
      if (v.reg == static_cast<ShaderReg>(r)) {
        CHECK((seen & v.levels) == 0);
        seen |= v.levels;
      }
    CHECK(seen != 0);
  }

  // Spot checks against the companion.
  const RegVariant* ps9 = find_register(ShaderReg::SpiShaderPgmRsrc1Ps, RegLevel::Gfx9);
  CHECK(ps9 && ps9->address == 0xB028 && ps9->space == RegSpace::Mmio);
  const RegFieldDef* ovfl = ps9 ? find_field(*ps9, RegField::Fp16Ovfl) : nullptr;
  CHECK(ovfl && ovfl->lo == 29 && ovfl->width == 1);
  CHECK(ps9 && find_field(*ps9, RegField::MemOrdered) == nullptr);
  const RegFieldDef* fm = ps9 ? find_field(*ps9, RegField::FloatMode) : nullptr;
  CHECK(fm && field_values(*fm).size() == 4 && field_value_by_name(*fm, "FP_16_64_DENORMS") == Optional<uint32_t>(192u));
  CHECK(fm && !field_value_by_name(*fm, "FP_NOT_A_MODE"));
  struct Wavesize {
    RegLevel level;
    uint8_t width;
  };
  const Wavesize wavesizes[] = {{RegLevel::Gfx6, 13}, {RegLevel::Gfx10_3, 13}, {RegLevel::Gfx11, 15}, {RegLevel::Gfx12, 18}};
  for (const Wavesize w : wavesizes) {
    const RegVariant* v = find_register(ShaderReg::SpiTmpringSize, w.level);
    const RegFieldDef* f = v ? find_field(*v, RegField::Wavesize) : nullptr;
    CHECK(v && v->address == 0x286E8 && f && f->lo == 12 && f->width == w.width);
  }
  const RegVariant* cs12 = find_register(ShaderReg::ComputePgmRsrc2, RegLevel::Gfx12);
  CHECK(cs12 && find_field(*cs12, RegField::DynamicVgpr) && find_field(*cs12, RegField::DynamicVgpr)->lo == 6);
  CHECK(cs12 && find_field(*cs12, RegField::TrapPresent) == nullptr);
  const RegVariant* mode10 = find_register(ShaderReg::SqWaveMode, RegLevel::Gfx10);
  CHECK(mode10 && mode10->space == RegSpace::SqIndex && mode10->address == 0x101);
  const RegVariant* col = find_register(ShaderReg::SpiShaderColFormat, RegLevel::Gfx12);
  const RegFieldDef* col7 = col ? find_field(*col, RegField::Col7ExportFormat) : nullptr;
  CHECK(col && col->address == 0x28654 && col7 && col7->lo == 28 && field_value_by_name(*col7, "SPI_SHADER_32_ABGR") == Optional<uint32_t>(9u));
  CHECK(find_register(ShaderReg::SpiShaderPgmLoVs, RegLevel::Gfx11) == nullptr);
  CHECK(find_register(ShaderReg::SpiShaderPgmLoVs, RegLevel::Gfx8_1) != nullptr);
  // GFX8 and GFX8.1 share every group.
  for (const RegVariant& v : all_register_variants()) CHECK(((v.levels >> 2) & 1) == ((v.levels >> 3) & 1));
  CHECK(shader_reg_name(ShaderReg::SpiShaderPgmRsrc1Ps)[0] == 'S' && reg_field_name(RegField::Vgprs)[0] == 'V');

  // Levels.
  CHECK(register_level(level(GfxLevel::Gfx6)) == Optional<RegLevel>(RegLevel::Gfx6));
  CHECK(register_level(level(GfxLevel::Gfx8)) == Optional<RegLevel>(RegLevel::Gfx8));
  CHECK(register_level(level(GfxLevel::Gfx12)) == Optional<RegLevel>(RegLevel::Gfx12));
  CHECK(register_level(cdna_target(Cdna::Gfx942)) == Optional<RegLevel>(RegLevel::Gfx9));
  CHECK(!register_level(level(GfxLevel::Gfx11_7)) && !register_level(level(GfxLevel::Gfx12_5)) && !register_level(level(GfxLevel::Gfx13)));
}

void test_builder() {
  RegisterBuilder b(ShaderReg::SpiShaderPgmRsrc1Ps, RegLevel::Gfx10);
  b.set(RegField::Vgprs, 63).set(RegField::MemOrdered, 1);
  CHECK(b.value() == Optional<uint32_t>(63u | 1u << 25));
  b.set(RegField::Vgprs, 64);   // 6 bits
  CHECK(b.status() == RegStatus::ValueTooLarge && b.failed_field() == RegField::Vgprs && !b.value());
  b.set(RegField::Priority, 1);   // sticky: ignored
  CHECK(b.status() == RegStatus::ValueTooLarge);

  RegisterBuilder c(ShaderReg::SpiShaderPgmRsrc1Ps, RegLevel::Gfx10);
  c.set(RegField::DebugMode, 1);   // GFX10 PS has no DEBUG_MODE
  CHECK(c.status() == RegStatus::NoField && c.failed_field() == RegField::DebugMode);
  RegisterBuilder d(ShaderReg::SpiShaderPgmRsrc1Ps, RegLevel::Gfx10);
  d.set_if_nonzero(RegField::DebugMode, 0).set(RegField::Sgprs, 2);
  CHECK(d.value() == Optional<uint32_t>(2u << 6) && d.has(RegField::Sgprs) && !d.has(RegField::DebugMode) && d.width(RegField::FloatMode) == 8);
  d.set_if_nonzero(RegField::DebugMode, 1);
  CHECK(d.status() == RegStatus::NoField);

  RegisterBuilder e(ShaderReg::SpiShaderPgmLoVs, RegLevel::Gfx11);
  CHECK(e.status() == RegStatus::NoRegister && !e.value() && e.address() == 0);
  RegisterBuilder f(ShaderReg::SpiShaderPgmLoPs, RegLevel::Gfx11);
  f.set_raw(0x12345678);
  CHECK(f.value() == Optional<uint32_t>(0x12345678u) && f.address() == 0xB020);

  CHECK(get_field(ShaderReg::SpiShaderPgmRsrc2Ps, RegLevel::Gfx9, 0x10000000u, RegField::UserSgprMsb) == Optional<uint32_t>(1u));
  CHECK(get_field(ShaderReg::SpiShaderPgmRsrc2Ps, RegLevel::Gfx10, 0x08000000u, RegField::UserSgprMsb) == Optional<uint32_t>(1u));
  CHECK(!get_field(ShaderReg::SpiShaderPgmRsrc2Ps, RegLevel::Gfx6, 0, RegField::UserSgprMsb));
  CHECK(!get_field(ShaderReg::SpiShaderPgmLoVs, RegLevel::Gfx12, 0, RegField::MemBase));
  for (uint32_t s = 0; s <= static_cast<uint32_t>(RegStatus::ValueTooLarge); ++s) CHECK(reg_status_name(static_cast<RegStatus>(s))[0] != '?');
}

ProgramRegisters build(const IsaTarget& t, const ShaderProgram& p, uint64_t address, ProgramStatus expect, bool hi = true) {
  ProgramRegisters r;
  ProgramError e;
  const ProgramStatus s = build_program_registers(t, p, address, hi, &r, &e);
  if (s != expect) printf("  status %s (field %s)\n", program_status_name(s), reg_field_name(e.field));
  CHECK(s == expect);
  if (s != ProgramStatus::Ok) CHECK(r.count == 0);
  return r;
}

uint32_t addr_of(const ProgramRegisters& r, ShaderReg reg) {
  for (const RegWrite& w : r.view())
    if (w.reg == reg) return w.address;
  return 0;
}

void test_program_registers() {
  // GFX9 PS, wave64: VGPRS (24 - 1) / 4 = 5, SGPRS (20 + 5 - 1) / 8 = 3, FLOAT_MODE 0xC0, DX10_CLAMP [21]; 4 KiB of extra LDS = 8 units.
  {
    ShaderProgram p;
    p.vgprs = 24;
    p.sgprs = 20;
    p.float_mode = 0xC0;
    p.user_sgprs = 32;
    p.exceptions = kExcpMemoryViolation;
    p.lds_bytes = 4096;
    const ProgramRegisters r = build(level(GfxLevel::Gfx9), p, 0x12'3456'7800ull, ProgramStatus::Ok);
    CHECK(r.find(ShaderReg::SpiShaderPgmLoPs) == Optional<uint32_t>(0x12345678u) && addr_of(r, ShaderReg::SpiShaderPgmLoPs) == 0xB020);
    CHECK(r.find(ShaderReg::SpiShaderPgmHiPs) == Optional<uint32_t>(0u));
    CHECK(r.find(ShaderReg::SpiShaderPgmRsrc1Ps) == Optional<uint32_t>(5u | 3u << 6 | 0xC0u << 12 | 1u << 21));
    // USER_SGPR 32 = 0 + MSB [28] (11.3: up to 32); EXCP_EN bit 8 at 16 + 8; EXTRA_LDS_SIZE 8 at [15:8].
    CHECK(r.find(ShaderReg::SpiShaderPgmRsrc2Ps) == Optional<uint32_t>(1u << 28 | 1u << 24 | 8u << 8));
    // RSRC3: CU_EN 0xFFFF, WAVE_LIMIT 0x3F (no limit). No RSRC4 on GFX9 PS.
    CHECK(r.find(ShaderReg::SpiShaderPgmRsrc3Ps) == Optional<uint32_t>(0xFFFFu | 0x3Fu << 16));
    CHECK(!r.find(ShaderReg::SpiShaderPgmRsrc4Ps) && r.count == 5);
  }
  // A 1 TiB address: PGM_HI.MEM_BASE = address >> 40.
  {
    ShaderProgram p;
    const ProgramRegisters r = build(level(GfxLevel::Gfx10_3), p, 0x0000'2300'0000'0100ull, ProgramStatus::Ok);
    CHECK(r.find(ShaderReg::SpiShaderPgmHiPs) == Optional<uint32_t>(0x23u) && r.find(ShaderReg::SpiShaderPgmLoPs) == Optional<uint32_t>(1u));
    const ProgramRegisters no_hi = build(level(GfxLevel::Gfx10_3), p, 0x100, ProgramStatus::Ok, false);
    CHECK(!no_hi.find(ShaderReg::SpiShaderPgmHiPs));
    build(level(GfxLevel::Gfx10_3), p, 0x180, ProgramStatus::Misaligned);
    build(level(GfxLevel::Gfx10_3), p, 1ull << 48, ProgramStatus::AddressTooHigh);
  }
  // GFX10 NGG GS, wave32: address in the ES slot (0xB320), RSRC1_GS VGPRS (40 - 1) / 8 = 4, MEM_ORDERED [25], GS_VGPR_COMP_CNT [30:29],
  // RSRC2 USER_SGPR 18, ES_VGPR_COMP_CNT [17:16], LDS 8 KiB = 16 units at [26:19]; RSRC4_GS CU_EN upper and LATE_ALLOC [22:16].
  {
    ShaderProgram p;
    p.stage = HwStage::Gs;
    p.ngg = true;
    p.wave32 = true;
    p.vgprs = 40;
    p.vgpr_comp_cnt = 3;
    p.es_vgpr_comp_cnt = 3;
    p.user_sgprs = 18;
    p.lds_bytes = 8192;
    p.cu_mask = 0x0003FFFF;
    p.late_alloc = 5;
    const ProgramRegisters r = build(level(GfxLevel::Gfx10), p, 0x200, ProgramStatus::Ok);
    CHECK(addr_of(r, ShaderReg::SpiShaderPgmLoEs) == 0xB320 && r.find(ShaderReg::SpiShaderPgmLoEs) == Optional<uint32_t>(2u));
    CHECK(addr_of(r, ShaderReg::SpiShaderPgmRsrc1Gs) == 0xB228);
    CHECK(r.find(ShaderReg::SpiShaderPgmRsrc1Gs) == Optional<uint32_t>(4u | 1u << 21 | 1u << 25 | 3u << 29));
    CHECK(r.find(ShaderReg::SpiShaderPgmRsrc2Gs) == Optional<uint32_t>(18u << 1 | 3u << 16 | 16u << 19));
    CHECK(r.find(ShaderReg::SpiShaderPgmRsrc4Gs) == Optional<uint32_t>(3u | 5u << 16));
    // WGP mode on NGG: allowed on GFX10, not above (11.3).
    p.wgp_mode = true;
    const ProgramRegisters w = build(level(GfxLevel::Gfx10), p, 0x200, ProgramStatus::Ok);
    CHECK((*w.find(ShaderReg::SpiShaderPgmRsrc1Gs) >> 27 & 1) == 1);
    build(level(GfxLevel::Gfx10_3), p, 0x200, ProgramStatus::NotAllowed);
  }
  // GFX9 merged HS: the LS slot (0xB410), LS_VGPR_COMP_CNT [29:28], LDS 4 KiB = 8 units at [24:16] of RSRC2_HS, USER_SGPR_MSB [28];
  // RSRC4_HS GROUP_FIFO_DEPTH; RSRC3 CU_EN in [31:16].
  {
    ShaderProgram p;
    p.stage = HwStage::Hs;
    p.vgpr_comp_cnt = 2;
    p.lds_bytes = 4000;   // rounded up to 4096 (512-byte granule)
    p.user_sgprs = 32;
    p.group_fifo_depth = 9;
    p.cu_mask = 0x00FF;
    const ProgramRegisters r = build(level(GfxLevel::Gfx9), p, 0x400, ProgramStatus::Ok);
    CHECK(addr_of(r, ShaderReg::SpiShaderPgmLoLs) == 0xB410 && addr_of(r, ShaderReg::SpiShaderPgmHiLs) == 0xB414);
    CHECK((*r.find(ShaderReg::SpiShaderPgmRsrc1Hs) >> 28 & 3) == 2);
    CHECK(r.find(ShaderReg::SpiShaderPgmRsrc2Hs) == Optional<uint32_t>(1u << 28 | 8u << 16));
    CHECK(r.find(ShaderReg::SpiShaderPgmRsrc3Hs) == Optional<uint32_t>(0x3Fu | 0x00FFu << 16));
    CHECK(r.find(ShaderReg::SpiShaderPgmRsrc4Hs) == Optional<uint32_t>(9u));
    p.user_sgprs = 33;
    build(level(GfxLevel::Gfx9), p, 0x400, ProgramStatus::TooMany);
  }
  // GFX11 PS: EXTRA_LDS_SIZE in 1 KiB units, LDS_GROUP_SIZE [23:22] of RSRC3, RSRC4 CU_EN + INST_PREF_SIZE ceil(1000 / 128) = 8.
  {
    ShaderProgram p;
    p.wave32 = true;
    p.vgprs = 8;
    p.lds_bytes = 2048;
    p.lds_group_size = 1;
    p.code_bytes = 1000;
    p.image_op = true;
    const ProgramRegisters r = build(level(GfxLevel::Gfx11), p, 0x100, ProgramStatus::Ok);
    CHECK(r.find(ShaderReg::SpiShaderPgmRsrc1Ps) == Optional<uint32_t>(0u | 1u << 21 | 1u << 25));
    CHECK(r.find(ShaderReg::SpiShaderPgmRsrc2Ps) == Optional<uint32_t>(2u << 8));
    CHECK(r.find(ShaderReg::SpiShaderPgmRsrc3Ps) == Optional<uint32_t>(0xFFFFu | 0x3Fu << 16 | 1u << 22));
    CHECK(r.find(ShaderReg::SpiShaderPgmRsrc4Ps) == Optional<uint32_t>(0xFFFFu | 8u << 16 | 1u << 31));
    // LOCK_LOW_THRESHOLD has no place in GFX11 RSRC3_PS.
    p.lock_low_threshold = 1;
    build(level(GfxLevel::Gfx11), p, 0x100, ProgramStatus::Register);
  }
  // GFX12 PS: no DX10_CLAMP (bit 21 is WG_RR_EN), no IEEE; RSRC3 at 0xB018 keeps CU_EN; RSRC4 at 0xB01C has WAVE_LIMIT and
  // INST_PREF_SIZE [23:16], capped at 128.
  {
    ShaderProgram p;
    p.code_bytes = 64 * 1024;
    const ProgramRegisters r = build(level(GfxLevel::Gfx12), p, 0x100, ProgramStatus::Ok);
    CHECK(r.find(ShaderReg::SpiShaderPgmRsrc1Ps) == Optional<uint32_t>(0u));
    CHECK(addr_of(r, ShaderReg::SpiShaderPgmRsrc3Ps) == 0xB018 && r.find(ShaderReg::SpiShaderPgmRsrc3Ps) == Optional<uint32_t>(0xFFFFu));
    CHECK(addr_of(r, ShaderReg::SpiShaderPgmRsrc4Ps) == 0xB01C && r.find(ShaderReg::SpiShaderPgmRsrc4Ps) == Optional<uint32_t>(0x3FFu | 128u << 16));
    p.ieee_mode = true;
    ProgramError e;
    ProgramRegisters bad;
    CHECK(build_program_registers(level(GfxLevel::Gfx12), p, 0x100, true, &bad, &e) == ProgramStatus::Register);
    CHECK(e.reg == ShaderReg::SpiShaderPgmRsrc1Ps && e.field == RegField::IeeeMode && e.status == RegStatus::NoField);
  }
  // GFX12 NGG GS (0xB224) and HS (0xB424): MEM_ORDERED gone from graphics, compute keeps it unset.
  {
    ShaderProgram p;
    p.stage = HwStage::Gs;
    p.ngg = true;
    const ProgramRegisters r = build(level(GfxLevel::Gfx12), p, 0x100, ProgramStatus::Ok);
    CHECK(addr_of(r, ShaderReg::SpiShaderPgmLoEs) == 0xB224 && addr_of(r, ShaderReg::SpiShaderPgmHiEs) == 0xB218);
    CHECK(addr_of(r, ShaderReg::SpiShaderPgmRsrc4Gs) == 0xB220 && r.find(ShaderReg::SpiShaderPgmRsrc3Gs) == Optional<uint32_t>(0u));
    p.stage = HwStage::Hs;
    p.ngg = false;
    const ProgramRegisters h = build(level(GfxLevel::Gfx12), p, 0x100, ProgramStatus::Ok);
    CHECK(addr_of(h, ShaderReg::SpiShaderPgmLoLs) == 0xB424 && addr_of(h, ShaderReg::SpiShaderPgmRsrc4Hs) == 0xB420);
    // Legacy GS does not exist on GFX11+.
    p.stage = HwStage::Gs;
    build(level(GfxLevel::Gfx11), p, 0x100, ProgramStatus::NotOnLevel);
  }
  // Compute: GFX10.3 (RSRC3 SHARED_VGPR_CNT), GFX12 (EXCP_EN_MSB, DYNAMIC_VGPR, no TRAP_PRESENT).
  {
    ShaderProgram p;
    p.stage = HwStage::Cs;
    p.vgprs = 64;
    p.user_sgprs = 4;
    p.tgid_x = p.tgid_y = true;
    p.tidig_comp_cnt = 2;
    p.exceptions = kExcpInvalid | kExcpMemoryViolation;
    p.lds_bytes = 32768;
    p.shared_vgprs = 9;   // two blocks of 8
    const ProgramRegisters r = build(level(GfxLevel::Gfx10_3), p, 0x1000, ProgramStatus::Ok);
    CHECK(addr_of(r, ShaderReg::ComputePgmLo) == 0xB830 && addr_of(r, ShaderReg::ComputePgmRsrc1) == 0xB848);
    CHECK(r.find(ShaderReg::ComputePgmRsrc1) == Optional<uint32_t>(15u | 1u << 21 | 1u << 30));
    // LDS: 32 KiB / 512 = 64 at [23:15]; EXCP_EN bit 0 at 24; memory violation at EXCP_EN_MSB bit 1 (14).
    CHECK(r.find(ShaderReg::ComputePgmRsrc2) == Optional<uint32_t>(4u << 1 | 1u << 7 | 1u << 8 | 2u << 11 | 1u << 14 | 64u << 15 | 1u << 24));
    CHECK(r.find(ShaderReg::ComputePgmRsrc3) == Optional<uint32_t>(2u));
    p.shared_vgprs = 0;
    p.dynamic_vgpr = true;
    const ProgramRegisters g = build(level(GfxLevel::Gfx12), p, 0x1000, ProgramStatus::Ok);
    CHECK((*g.find(ShaderReg::ComputePgmRsrc2) >> 6 & 1) == 1 && (*g.find(ShaderReg::ComputePgmRsrc1) >> 30 & 1) == 0);
    p.trap_present = true;
    build(level(GfxLevel::Gfx12), p, 0x1000, ProgramStatus::Register);
    p.trap_present = false;
    build(level(GfxLevel::Gfx11), p, 0x1000, ProgramStatus::Register);   // DYNAMIC_VGPR before GFX12
    p.dynamic_vgpr = false;
    // Compute RSRC3 does not exist before GFX10: shared VGPRs or IMAGE_OP there are refused.
    p.image_op = true;
    build(level(GfxLevel::Gfx9), p, 0x1000, ProgramStatus::NotOnLevel);
  }
  // GFX12.5 compute (5.9.9): USER_SGPR [6:1] with 40 SGPRs, FLAT_SCRATCH_IS_NV [27], NAMED_BAR_CNT [16:14], dynamic VGPRs in RSRC3 [17],
  // TCP_SPLIT [20:18], DIDT [21]; LDS in 2 KiB units (320 KiB = 160); VGPRS in 16-VGPR granules (1024 VGPRs = 63).
  {
    ShaderProgram p;
    p.stage = HwStage::Cs;
    p.wave32 = true;
    p.vgprs = 1024;
    p.user_sgprs = 40;
    p.flat_scratch_is_nv = true;
    p.named_barriers = 8;
    p.dynamic_vgpr = true;
    p.tcp_split = 7;
    p.didt_throttle = true;
    p.lds_bytes = 320 * 1024;
    const ProgramRegisters r = build(level(GfxLevel::Gfx12_5), p, 0x1000, ProgramStatus::Ok);
    CHECK(r.find(ShaderReg::ComputePgmRsrc1) == Optional<uint32_t>(63u | 1u << 27));
    CHECK(r.find(ShaderReg::ComputePgmRsrc2) == Optional<uint32_t>(40u << 1 | 160u << 15));
    CHECK(r.find(ShaderReg::ComputePgmRsrc3) == Optional<uint32_t>(2u << 14 | 1u << 17 | 7u << 18 | 1u << 21));
    p.named_barriers = 6;
    build(level(GfxLevel::Gfx12_5), p, 0x1000, ProgramStatus::NotAllowed);
    p.named_barriers = 0;
    p.wave32 = false;
    build(level(GfxLevel::Gfx12_5), p, 0x1000, ProgramStatus::TooMany);
    p.wave32 = true;
    p.wgp_mode = true;
    build(level(GfxLevel::Gfx12_5), p, 0x1000, ProgramStatus::NotAllowed);
    ShaderProgram ps;
    build(level(GfxLevel::Gfx12_5), ps, 0x1000, ProgramStatus::NotOnLevel);
    ps.tcp_split = 1;
    build(level(GfxLevel::Gfx12), ps, 0x1000, ProgramStatus::NotAllowed);
  }
  // GFX6: seven EXCP_EN bits in RSRC2_PS (the memory violation bit does not fit); no RSRC3.
  {
    ShaderProgram p;
    p.exceptions = kExcpMemoryViolation;
    build(level(GfxLevel::Gfx6), p, 0x100, ProgramStatus::Register);
    p.exceptions = kExcpIntDivideByZero;
    const ProgramRegisters r = build(level(GfxLevel::Gfx6), p, 0x100, ProgramStatus::Ok);
    CHECK(r.find(ShaderReg::SpiShaderPgmRsrc2Ps) == Optional<uint32_t>(1u << 22) && !r.find(ShaderReg::SpiShaderPgmRsrc3Ps));
    CHECK(r.find(ShaderReg::SpiShaderPgmRsrc1Ps) == Optional<uint32_t>(0u | 0u << 6 | 1u << 21));
  }
  // Legacy VS on GFX7: SPI_SHADER_LATE_ALLOC_VS; on GFX6 there is none. Streamout bits.
  {
    ShaderProgram p;
    p.stage = HwStage::Vs;
    p.late_alloc = 7;
    p.streamout = true;
    p.streamout_buffers = 0x5;
    p.vgpr_comp_cnt = 2;
    const ProgramRegisters r = build(level(GfxLevel::Gfx7), p, 0x100, ProgramStatus::Ok);
    CHECK(r.find(ShaderReg::SpiShaderLateAllocVs) == Optional<uint32_t>(7u) && addr_of(r, ShaderReg::SpiShaderLateAllocVs) == 0xB11C);
    CHECK(r.find(ShaderReg::SpiShaderPgmRsrc2Vs) == Optional<uint32_t>(1u << 8 | 1u << 10 | 1u << 12));
    CHECK((*r.find(ShaderReg::SpiShaderPgmRsrc1Vs) >> 24 & 3) == 2);
    build(level(GfxLevel::Gfx6), p, 0x100, ProgramStatus::NotOnLevel);
    build(level(GfxLevel::Gfx11), p, 0x100, ProgramStatus::NotOnLevel);
    p.late_alloc = 0;
    p.streamout_buffers = 0x10;
    build(level(GfxLevel::Gfx7), p, 0x100, ProgramStatus::TooMany);
  }
  // SGPRs: Tonga's init bug programs 96; too many SGPRs; wave32 before GFX10; ES and LS gone from GFX9; GFX11.7 and GFX13 refused.
  {
    IsaTarget tonga = *target_for_chip(Chip::Tonga);
    CHECK(rsrc1_sgprs(tonga, 10) == Optional<uint32_t>(11u));
    CHECK(rsrc1_sgprs(level(GfxLevel::Gfx8), 10) == Optional<uint32_t>(1u));
    CHECK(rsrc1_sgprs(level(GfxLevel::Gfx8), 100) == Optional<uint32_t>(12u));   // capped at 102
    CHECK(!rsrc1_sgprs(level(GfxLevel::Gfx8), 103));
    CHECK(rsrc1_sgprs(level(GfxLevel::Gfx10), 100) == Optional<uint32_t>(0u));
    CHECK(rsrc1_vgprs(level(GfxLevel::Gfx10), true, 256) == Optional<uint32_t>(31u));
    CHECK(rsrc1_vgprs(level(GfxLevel::Gfx10), false, 256) == Optional<uint32_t>(63u));
    CHECK(rsrc1_vgprs(level(GfxLevel::Gfx10), false, 0) == Optional<uint32_t>(0u));
    CHECK(!rsrc1_vgprs(level(GfxLevel::Gfx10), false, 257) && !rsrc1_vgprs(level(GfxLevel::Gfx9), true, 8));
    CHECK(!rsrc1_vgprs(cdna_target(Cdna::Gfx90a), false, 300));
    ShaderProgram p;
    p.sgprs = 110;
    build(level(GfxLevel::Gfx9), p, 0x100, ProgramStatus::TooMany);
    p.sgprs = 1;
    p.wave32 = true;
    build(level(GfxLevel::Gfx9), p, 0x100, ProgramStatus::NotAllowed);
    p.wave32 = false;
    p.stage = HwStage::Es;
    build(level(GfxLevel::Gfx9), p, 0x100, ProgramStatus::NotOnLevel);
    p.stage = HwStage::Ls;
    const ProgramRegisters ls = build(level(GfxLevel::Gfx8), p, 0x100, ProgramStatus::Ok);
    CHECK(addr_of(ls, ShaderReg::SpiShaderPgmLoLs) == 0xB520);
    p.stage = HwStage::Ps;
    build(level(GfxLevel::Gfx11_7), p, 0x100, ProgramStatus::NotOnLevel);
    build(level(GfxLevel::Gfx13), p, 0x100, ProgramStatus::NotOnLevel);
    p.vgpr_comp_cnt = 1;
    build(level(GfxLevel::Gfx9), p, 0x100, ProgramStatus::NotAllowed);
    p.vgpr_comp_cnt = 0;
    p.late_alloc = 1;
    build(level(GfxLevel::Gfx9), p, 0x100, ProgramStatus::NotAllowed);
    p.late_alloc = 0;
    p.lds_bytes = 65 * 1024;
    build(level(GfxLevel::Gfx9), p, 0x100, ProgramStatus::TooMany);
  }
  for (uint32_t s = 0; s <= static_cast<uint32_t>(ProgramStatus::Register); ++s) CHECK(program_status_name(static_cast<ProgramStatus>(s))[0] != '?');
}

void test_stage_registers() {
  CHECK(stage_exists(level(GfxLevel::Gfx6), HwStage::Es, false) && !stage_exists(level(GfxLevel::Gfx9), HwStage::Es, false));
  CHECK(stage_exists(level(GfxLevel::Gfx10_3), HwStage::Vs, false) && !stage_exists(level(GfxLevel::Gfx11), HwStage::Vs, false));
  CHECK(!stage_exists(level(GfxLevel::Gfx9), HwStage::Gs, true) && stage_exists(level(GfxLevel::Gfx10), HwStage::Gs, true));
  CHECK(!stage_exists(level(GfxLevel::Gfx11), HwStage::Gs, false) && !stage_exists(level(GfxLevel::Gfx12_5), HwStage::Ps, false));

  // User data: GFX9 merged GS uses ES_0 (0xB330), GFX9 merged HS LS_0 (0xB430), GFX10 GS_0 (0xB230); compute 0xB900.
  CHECK(user_data_address(level(GfxLevel::Gfx9), HwStage::Gs, 2) == Optional<uint32_t>(0xB338u));
  CHECK(user_data_address(level(GfxLevel::Gfx9), HwStage::Hs, 0) == Optional<uint32_t>(0xB430u));
  CHECK(user_data_address(level(GfxLevel::Gfx10), HwStage::Gs, 0) == Optional<uint32_t>(0xB230u));
  CHECK(user_data_address(level(GfxLevel::Gfx12), HwStage::Cs, 15) == Optional<uint32_t>(0xB93Cu));
  CHECK(user_data_address(level(GfxLevel::Gfx9), HwStage::Ps, 31) == Optional<uint32_t>(0xB030u + 31 * 4));
  CHECK(!user_data_address(level(GfxLevel::Gfx9), HwStage::Ps, 32) && !user_data_address(level(GfxLevel::Gfx8), HwStage::Ps, 31));
  CHECK(!user_data_address(level(GfxLevel::Gfx11), HwStage::Vs, 0));
  CHECK(user_data_address(level(GfxLevel::Gfx12_5), HwStage::Cs, 40) == Optional<uint32_t>(0xB900u + 160));
  CHECK(max_user_sgprs(level(GfxLevel::Gfx8), HwStage::Gs) == 31 && max_user_sgprs(level(GfxLevel::Gfx10), HwStage::Gs) == 32);

  // The merged-stage pointer registers of section 7.
  struct Case {
    GfxLevel level;
    HwStage stage;
    uint32_t lo, hi;
  };
  const Case cases[] = {{GfxLevel::Gfx9, HwStage::Gs, 0xB208, 0xB20C},  {GfxLevel::Gfx10_3, HwStage::Hs, 0xB408, 0xB40C},
                        {GfxLevel::Gfx11, HwStage::Gs, 0xB220, 0xB224}, {GfxLevel::Gfx11_5, HwStage::Hs, 0xB420, 0xB424},
                        {GfxLevel::Gfx12, HwStage::Gs, 0xB210, 0xB214}, {GfxLevel::Gfx12, HwStage::Hs, 0xB410, 0xB414}};
  for (const Case& c : cases) {
    const Optional<RegisterPair> p = merged_pointer_registers(level(c.level), c.stage);
    CHECK(p && p->lo == c.lo && p->hi == c.hi);
  }
  CHECK(!merged_pointer_registers(level(GfxLevel::Gfx8), HwStage::Gs) && !merged_pointer_registers(level(GfxLevel::Gfx10), HwStage::Ps));
  CHECK(!merged_pointer_registers(level(GfxLevel::Gfx13), HwStage::Gs));
  const RegisterPair pair{0xB208, 0xB20C};
  CHECK(pointer_low(pair, 0x1234'5678'9ABC'DEF0ull).value == 0x9ABCDEF0u && pointer_high(pair, 0x1234'5678'9ABC'DEF0ull).value == 0x12345678u);

  CHECK(program_address(0x0000'FFFF'FFFF'FF00ull) && program_address(0x0000'FFFF'FFFF'FF00ull)->hi == 0xFF);
  CHECK(!program_address(0x80) && !program_address(1ull << 48));
  CHECK(lds_size_field(level(GfxLevel::Gfx6), HwStage::Hs, 300) == Optional<uint32_t>(2u));       // 512 bytes / 256
  CHECK(lds_size_field(level(GfxLevel::Gfx10_3), HwStage::Hs, 300) == Optional<uint32_t>(2u));    // 1024 bytes / 512
  CHECK(lds_size_field(level(GfxLevel::Gfx11), HwStage::Ps, 300) == Optional<uint32_t>(1u));      // 1024 bytes / 1024
  CHECK(lds_size_field(level(GfxLevel::Gfx13), HwStage::Cs, 192 * 1024) == Optional<uint32_t>(192u));
  CHECK(!lds_size_field(level(GfxLevel::Gfx12), HwStage::Cs, 64 * 1024 + 1));
  for (uint32_t s = 0; s <= static_cast<uint32_t>(HwStage::Cs); ++s) CHECK(hw_stage_name(static_cast<HwStage>(s))[0] != '?');
}

void test_comp_cnt() {
  const VertexInputsUsed none, inst{true, false}, prim{false, true}, both{true, true};
  // Legacy VS.
  CHECK(vertex_vgpr_comp_cnt(level(GfxLevel::Gfx8), HwStage::Vs, VertexSource::Vertex, inst) == Optional<uint8_t>(uint8_t{1}));
  CHECK(vertex_vgpr_comp_cnt(level(GfxLevel::Gfx8), HwStage::Vs, VertexSource::Vertex, both) == Optional<uint8_t>(uint8_t{2}));
  CHECK(vertex_vgpr_comp_cnt(level(GfxLevel::Gfx10), HwStage::Vs, VertexSource::Vertex, inst) == Optional<uint8_t>(uint8_t{3}));
  CHECK(vertex_vgpr_comp_cnt(level(GfxLevel::Gfx10), HwStage::Vs, VertexSource::Vertex, prim) == Optional<uint8_t>(uint8_t{2}));
  CHECK(vertex_vgpr_comp_cnt(level(GfxLevel::Gfx9), HwStage::Vs, VertexSource::Vertex, none) == Optional<uint8_t>(uint8_t{0}));
  CHECK(!vertex_vgpr_comp_cnt(level(GfxLevel::Gfx11), HwStage::Vs, VertexSource::Vertex, none));
  // LS and ES (GFX6-8).
  CHECK(vertex_vgpr_comp_cnt(level(GfxLevel::Gfx7), HwStage::Ls, VertexSource::Vertex, inst) == Optional<uint8_t>(uint8_t{2}));
  CHECK(vertex_vgpr_comp_cnt(level(GfxLevel::Gfx7), HwStage::Ls, VertexSource::Vertex, none) == Optional<uint8_t>(uint8_t{1}));
  CHECK(vertex_vgpr_comp_cnt(level(GfxLevel::Gfx6), HwStage::Es, VertexSource::Vertex, inst) == Optional<uint8_t>(uint8_t{1}));
  CHECK(!vertex_vgpr_comp_cnt(level(GfxLevel::Gfx9), HwStage::Ls, VertexSource::Vertex, inst));
  // TES.
  CHECK(vertex_vgpr_comp_cnt(level(GfxLevel::Gfx8), HwStage::Es, VertexSource::TessEval, prim) == Optional<uint8_t>(uint8_t{3}));
  CHECK(vertex_vgpr_comp_cnt(level(GfxLevel::Gfx11), HwStage::Gs, VertexSource::TessEval, none) == Optional<uint8_t>(uint8_t{2}));
  // Merged HS (LS_VGPR_COMP_CNT) per level.
  const GfxLevel hs_levels[] = {GfxLevel::Gfx9, GfxLevel::Gfx10, GfxLevel::Gfx10_3, GfxLevel::Gfx11, GfxLevel::Gfx11_5, GfxLevel::Gfx12};
  const uint8_t hs_inst[] = {2, 3, 3, 3, 3, 1}, hs_none[] = {1, 1, 1, 0, 0, 0};
  for (uint32_t i = 0; i < 6; ++i) {
    CHECK(vertex_vgpr_comp_cnt(level(hs_levels[i]), HwStage::Hs, VertexSource::Vertex, inst) == Optional<uint8_t>(hs_inst[i]));
    CHECK(vertex_vgpr_comp_cnt(level(hs_levels[i]), HwStage::Hs, VertexSource::Vertex, none) == Optional<uint8_t>(hs_none[i]));
  }
  // Merged GS ES part.
  CHECK(vertex_vgpr_comp_cnt(level(GfxLevel::Gfx9), HwStage::Gs, VertexSource::Vertex, inst) == Optional<uint8_t>(uint8_t{1}));
  CHECK(vertex_vgpr_comp_cnt(level(GfxLevel::Gfx11), HwStage::Gs, VertexSource::Vertex, inst) == Optional<uint8_t>(uint8_t{3}));
  CHECK(vertex_vgpr_comp_cnt(level(GfxLevel::Gfx12), HwStage::Gs, VertexSource::Vertex, inst) == Optional<uint8_t>(uint8_t{1}));
  CHECK(vertex_vgpr_comp_cnt(level(GfxLevel::Gfx12), HwStage::Gs, VertexSource::Vertex, none) == Optional<uint8_t>(uint8_t{0}));
  CHECK(vertex_vgpr_comp_cnt(level(GfxLevel::Gfx11), HwStage::Gs, VertexSource::Mesh, inst) == Optional<uint8_t>(uint8_t{0}));
  CHECK(!vertex_vgpr_comp_cnt(level(GfxLevel::Gfx10), HwStage::Gs, VertexSource::Mesh, inst));
  CHECK(!vertex_vgpr_comp_cnt(level(GfxLevel::Gfx11_7), HwStage::Gs, VertexSource::Vertex, inst));
  CHECK(!vertex_vgpr_comp_cnt(level(GfxLevel::Gfx9), HwStage::Cs, VertexSource::Vertex, inst));
  // GS_VGPR_COMP_CNT.
  GsInputsUsed g;
  CHECK(gs_vgpr_comp_cnt(level(GfxLevel::Gfx10), g) == Optional<uint8_t>(uint8_t{0}));
  g.vertex_offsets_2_3 = true;
  CHECK(gs_vgpr_comp_cnt(level(GfxLevel::Gfx10), g) == Optional<uint8_t>(uint8_t{1}));
  g.primitive_id = true;
  CHECK(gs_vgpr_comp_cnt(level(GfxLevel::Gfx9), g) == Optional<uint8_t>(uint8_t{2}));
  CHECK(gs_vgpr_comp_cnt(level(GfxLevel::Gfx12), g) == Optional<uint8_t>(uint8_t{1}));
  g.invocation_id = true;
  CHECK(gs_vgpr_comp_cnt(level(GfxLevel::Gfx11), g) == Optional<uint8_t>(uint8_t{3}));
  g.four_or_more_vertices = true;
  CHECK(gs_vgpr_comp_cnt(level(GfxLevel::Gfx12), g) == Optional<uint8_t>(uint8_t{2}));
  g.mesh = true;
  CHECK(gs_vgpr_comp_cnt(level(GfxLevel::Gfx11), g) == Optional<uint8_t>(uint8_t{0}));
  CHECK(!gs_vgpr_comp_cnt(level(GfxLevel::Gfx8), g) && !gs_vgpr_comp_cnt(level(GfxLevel::Gfx13), g));
}

}  // namespace

int main() {
  test_table();
  test_builder();
  test_program_registers();
  test_stage_registers();
  test_comp_cnt();
  if (amdisatest::g_failed != 0) {
    printf("AmdIsaRegisterTest: %d failed\n", amdisatest::g_failed);
    return 1;
  }
  printf("AmdIsaRegisterTest: all passed\n");
  return 0;
}
