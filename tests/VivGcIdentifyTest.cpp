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

// Vivante GC identification (GCSeries.md section 1, 7 "Limits", 16) against a register model of the host interface: the read sequence, the
// identity fixes, the kernel database, the feature fixups, the specs with their defaults and the decisions taken at probe time. Expected
// values are worked out by hand from the document.
#include <stdint.h>
#include <stdio.h>
#include <utility>
#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcIdentify.hpp"
#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcRegisters.hpp"
#include "RegisterModel.hpp"

using namespace hardware;
using namespace hardware::viv_gc;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint32_t kMoreMinor = 1u << 21;   // chipMinorFeatures0.MORE_MINOR_FEATURES

struct Chip {
  RegisterModel hi{"hi", 0x4000};
  Chip(uint32_t model, uint32_t revision) {
    hi.poke(reg::kHiChipModel, model);
    hi.poke(reg::kHiChipRev, revision);
  }
  // specs: SPECS, SPECS_2, SPECS_3, SPECS_4.
  void specs(uint32_t s0, uint32_t s2, uint32_t s3, uint32_t s4) {
    hi.poke(reg::kHiChipSpecs, s0);
    hi.poke(reg::kHiChipSpecs2, s2);
    hi.poke(reg::kHiChipSpecs3, s3);
    hi.poke(reg::kHiChipSpecs4, s4);
  }
  IdentifyStatus run(VivGcIdentity& id) { return identify(hi, id); }
};

uint32_t specs_word(uint32_t stream, uint32_t reg_max_log, uint32_t thread_log, uint32_t vcache, uint32_t cores, uint32_t pipes, uint32_t vob_log) {
  return stream | (reg_max_log << 4) | (thread_log << 8) | (vcache << 12) | (cores << 20) | (pipes << 25) | (vob_log << 28);
}

void test_gc2000_from_registers() {
  Chip chip(0x2000, 0x5108);
  chip.hi.poke(reg::kHiChipCustomerId, 0x7);
  chip.hi.poke(reg::kHiChipProductId, 0x20000);
  chip.hi.poke(reg::kHiChipEcoId, 0x3);
  chip.hi.poke(reg::kHiChipFeature, 0xE0296CAD);
  chip.hi.poke(reg::kHiChipMinorFeature0, kMoreMinor | (1u << 22) /*MC20*/);
  chip.hi.poke(reg::kHiChipMinorFeature1, (1u << 23) /*HALTI0*/);
  chip.hi.poke(reg::kHiChipMinorFeature2, 0x11);
  chip.hi.poke(reg::kHiChipMinorFeature3, 0x22);
  chip.hi.poke(reg::kHiChipMinorFeature4, 0x33);
  chip.hi.poke(reg::kHiChipMinorFeature5, 0x44);
  // 8 streams, 64 temps, 1024 threads, vertex cache 16, 4 shader cores, 2 pixel pipes, 512 vertex output buffer;
  // buffer 0, instruction field 0, 168 constants; varyings 12; SPECS_4 stream 0.
  chip.specs(specs_word(8, 6, 10, 16, 4, 2, 9), (168u << 16), (12u << 4) | 1, 0);
  VivGcIdentity id;
  CHECK(chip.run(id) == IdentifyStatus::Ok);
  CHECK(id.model == 0x2000 && id.revision == 0x5108);
  CHECK(id.customer_id == 0x7 && id.product_id == 0x20000 && id.eco_id == 0x3);
  CHECK(!id.from_kernel_database);
  CHECK(id.features[0] == 0xE0296CAD && id.features[1] == (kMoreMinor | (1u << 22)) && id.features[2] == (1u << 23));
  CHECK(id.features[3] == 0x11 && id.features[4] == 0x22 && id.features[5] == 0x33 && id.features[6] == 0x44);
  for (uint32_t w = 7; w < kFeatureWords; ++w) CHECK(id.features[w] == 0);
  CHECK(id.stream_count == 8);
  CHECK(id.register_max == 64);
  CHECK(id.thread_count == 1024);
  CHECK(id.vertex_cache_size == 16);
  CHECK(id.shader_core_count == 4);
  CHECK(id.pixel_pipes == 2);
  CHECK(id.vertex_output_buffer_size == 512);
  CHECK(id.instruction_count == 512);         // field 0 on GC2000 r5108
  CHECK(id.num_constants == 168);
  CHECK(id.varyings_count == 11);             // 12, minus one: 0x2000/0x5108 is on the list
  CHECK(id.gpu_core_count == 1);
  CHECK(id.halti == 0);
  CHECK(id.idle_mask == 0x7FFFFFFF);
  CHECK(id.mmu == MmuVersion::V1);
  CHECK(id.security == SecurityMode::None);
  CHECK(!id.needs_ppu_flop_reset && !id.experimental_npu);
  CHECK(id.limits.vs_outputs == 16 && id.limits.max_varyings == 11);
  CHECK(id.limits.vertex_elements == 16);
  CHECK(id.limits.fragment_samplers == 8 && id.limits.vertex_samplers == 4 && id.limits.vertex_sampler_offset == 8);
  CHECK(!id.limits.unified_uniforms && id.limits.vs_uniforms == 168 && id.limits.ps_uniforms == 64);
  CHECK(id.pm_offset() == 0);
  // The read order of step 2: model, revision, customer id, date, time, product id, eco id; then feature, minor 0..5 and specs.
  CHECK(chip.hi.read_count(reg::kHiChipProductId) == 1 && chip.hi.read_count(reg::kHiChipEcoId) == 1);
  CHECK(chip.hi.read_count(reg::kHiChipSpecs4) == 1);
  CHECK(chip.hi.write_count() == 0);          // identification never writes
}

void test_gc500_by_family() {
  Chip chip(0x1234, 0x9999);                  // (not read on this path)
  chip.hi.poke(reg::kHiChipIdentity, (0x01u << 24) | (0x1u << 12));
  chip.hi.poke(reg::kHiChipFeature, 0x4);
  VivGcIdentity id;
  CHECK(chip.run(id) == IdentifyStatus::Ok);
  CHECK(id.model == 0x500 && id.revision == 1);
  CHECK(chip.hi.read_count(reg::kHiChipModel) == 0 && chip.hi.read_count(reg::kHiChipProductId) == 0);
  CHECK(id.has(kFeatures_Pipe2d));            // GC500 rev <= 2
  CHECK(chip.hi.read_count(reg::kHiChipMinorFeature0) == 0);   // rev < 2: no minor words
  CHECK(id.features[1] == 0);
  CHECK(id.thread_count == 128 && id.register_max == 64 && id.stream_count == 1 && id.shader_core_count == 1);
  CHECK(id.instruction_count == 256 && id.num_constants == 168 && id.varyings_count == 8 && id.vertex_output_buffer_size == 512);
}

void test_gc600_r19_skips_ids() {
  Chip chip(0x600, 0x19);
  chip.hi.poke(reg::kHiChipProductId, 0xBAD);
  VivGcIdentity id;
  CHECK(chip.run(id) == IdentifyStatus::Ok);
  CHECK(chip.hi.read_count(reg::kHiChipProductId) == 0 && chip.hi.read_count(reg::kHiChipEcoId) == 0);
  CHECK(id.product_id == 0);
  CHECK(id.idle_mask == 0xFF);                // TX RA SE PA SH PE DE FE
}

void test_model_normalisation() {
  for (uint32_t model : {0x410u, 0x450u, 0x428u}) {
    Chip chip(model, 0x4600);
    VivGcIdentity id;
    CHECK(chip.run(id) == IdentifyStatus::Ok);
    CHECK(id.model == 0x400);                 // (the vendor driver also keeps GC428 apart; Linux, followed here, only GC420)
  }
  Chip gc420(0x420, 0x4600);
  VivGcIdentity id;
  CHECK(gc420.run(id) == IdentifyStatus::Ok);
  CHECK(id.model == 0x420);
}

void test_gc300_fixes() {
  Chip chip(0x300, 0x2201);
  chip.hi.poke(reg::kHiChipDate, 0x20080814);
  chip.hi.poke(reg::kHiChipTime, 0x12051100);
  VivGcIdentity id;
  CHECK(chip.run(id) == IdentifyStatus::Ok);
  CHECK(id.revision == 0x1051);
  CHECK(id.has(kFeatures_Pipe2d));
  CHECK(chip.hi.read_count(reg::kHiChipMinorFeature0) == 0);   // rev < 0x2000 after the fix
  CHECK(id.pm_offset() == 0x100);
  CHECK(id.idle_mask == 0xFF);
  // Another date: the revision stays and the minor words are read.
  Chip other(0x300, 0x2201);
  other.hi.poke(reg::kHiChipDate, 0x20080815);
  other.hi.poke(reg::kHiChipTime, 0x12051100);
  CHECK(other.run(id) == IdentifyStatus::Ok);
  CHECK(id.revision == 0x2201 && other.hi.read_count(reg::kHiChipMinorFeature0) == 1 && id.pm_offset() == 0);
}

void test_gc2000_plus_is_gc3000() {
  Chip chip(0x2000, 0xFFFF5450);
  VivGcIdentity id;
  CHECK(chip.run(id) == IdentifyStatus::Ok);
  CHECK(id.model == 0x3000 && id.revision == 0x5450);
}

void test_eco_fixes() {
  Chip gc1000(0x1000, 0x5037);
  gc1000.hi.poke(reg::kHiChipDate, 0x20120617);
  VivGcIdentity id;
  CHECK(gc1000.run(id) == IdentifyStatus::Ok);
  CHECK(id.eco_id == 1);
  Chip gc320(0x320, 0x5303);
  gc320.hi.poke(reg::kHiChipDate, 0x20140511);
  CHECK(gc320.run(id) == IdentifyStatus::Ok);
  CHECK(id.eco_id == 1);
  Chip gc320b(0x320, 0x5303);
  gc320b.hi.poke(reg::kHiChipDate, 0x20140512);
  CHECK(gc320b.run(id) == IdentifyStatus::Ok);
  CHECK(id.eco_id == 0);
}

void test_no_gpu() {
  Chip chip(0, 0);
  VivGcIdentity id;
  CHECK(chip.run(id) == IdentifyStatus::NoGpu);
  Chip dead(0x2000, 0x5108);
  dead.hi.set_dead(true);
  CHECK(dead.run(id) == IdentifyStatus::NoGpu);
}

void test_kernel_database() {
  // 0x7000/0x6214: product, customer "any", eco "any".
  Chip chip(0x7000, 0x6214);
  chip.hi.poke(reg::kHiChipProductId, 0x12345);
  chip.hi.poke(reg::kHiChipCustomerId, 0x77);
  chip.hi.poke(reg::kHiChipEcoId, 0x5);
  chip.hi.poke(reg::kHiChipFeature, 0xDEAD);
  VivGcIdentity id;
  CHECK(chip.run(id) == IdentifyStatus::Ok);
  CHECK(id.from_kernel_database);
  CHECK(chip.hi.read_count(reg::kHiChipFeature) == 0 && chip.hi.read_count(reg::kHiChipSpecs) == 0);
  CHECK(id.product_id == 0x12345 && id.customer_id == 0x77 && id.eco_id == 0x5);   // the read ids are put back
  CHECK(id.features[0] == 0xe0287cad && id.features[1] == 0xc1799eff && id.features[12] == 0x00000024 && id.features[13] == 0);
  CHECK(id.thread_count == 1024 && id.shader_core_count == 4 && id.pixel_pipes == 2 && id.stream_count == 16);
  CHECK(id.instruction_count == 512 && id.num_constants == 320 && id.varyings_count == 16 && id.vertex_output_buffer_size == 1024);
  CHECK(id.halti == 5);
  CHECK(id.mmu == MmuVersion::V2);
  CHECK(id.has_blt_engine());                 // minor 5 = 0xbb5ac333: bit 31
  CHECK(id.limits.vs_outputs == 32 && id.limits.max_varyings == 16);
  CHECK(id.limits.unified_uniforms && id.limits.vs_uniforms == 256 && id.limits.ps_uniforms == 256);
  CHECK(id.limits.fragment_samplers == 16 && id.limits.vertex_sampler_offset == 16);

  // 0x400/0x4652 needs customer 0x100: another customer falls back to the registers.
  Chip gc400(0x400, 0x4652);
  gc400.hi.poke(reg::kHiChipProductId, 0x70001);
  gc400.hi.poke(reg::kHiChipCustomerId, 0x101);
  CHECK(gc400.run(id) == IdentifyStatus::Ok);
  CHECK(!id.from_kernel_database);
  gc400.hi.poke(reg::kHiChipCustomerId, 0x100);
  CHECK(gc400.run(id) == IdentifyStatus::Ok);
  CHECK(id.from_kernel_database && id.features[0] == 0xa0e9e004 && id.num_constants == 320);

  // GC8000 r6205 (product 0x80003, customer 0x15, eco 0): PPU flop reset, 2 NN cores (experimental NPU).
  Chip gc8000(0x8000, 0x6205);
  gc8000.hi.poke(reg::kHiChipProductId, 0x80003);
  gc8000.hi.poke(reg::kHiChipCustomerId, 0x15);
  CHECK(gc8000.run(id) == IdentifyStatus::Ok);
  CHECK(id.from_kernel_database && id.needs_ppu_flop_reset && id.nn_core_count == 2 && id.experimental_npu);

  CHECK(find_kernel_database_entry(0x8000, 0x8002, 0x5080009, 0x9f, 0x6000000) != nullptr);
  CHECK(find_kernel_database_entry(0x8000, 0x8002, 0x5080009, 0x9f, 0) == nullptr);
  CHECK(find_kernel_database_entry(0x7000, 0x6204, 0x1, 0x2, 0) != nullptr);
  CHECK(find_kernel_database_entry(0x7000, 0x6204, 0x1, 0x2, 1) == nullptr);   // eco must be 0 there
}

void test_feature_fixups() {
  Chip gc700(0x700, 0x4000);
  gc700.hi.poke(reg::kHiChipFeature, 0x5);   // FAST_CLEAR | PIPE_3D
  VivGcIdentity id;
  CHECK(gc700.run(id) == IdentifyStatus::Ok);
  CHECK(!id.has(kFeatures_FastClear) && id.has(kFeatures_Pipe3d));
  // No MORE_MINOR_FEATURES: minor 1..5 and the specs are not read; defaults by model.
  Chip gc1000(0x1000, 0x5000);
  gc1000.hi.poke(reg::kHiChipMinorFeature0, 0x1);
  gc1000.hi.poke(reg::kHiChipMinorFeature1, 0xFFFFFFFF);
  CHECK(gc1000.run(id) == IdentifyStatus::Ok);
  CHECK(id.features[1] == 0x1 && id.features[2] == 0);
  CHECK(gc1000.hi.read_count(reg::kHiChipMinorFeature1) == 0 && gc1000.hi.read_count(reg::kHiChipSpecs) == 0);
  CHECK(id.stream_count == 4 && id.shader_core_count == 2 && id.thread_count == 256 && id.vertex_cache_size == 8);
  // PIPE_VG with FE20 (which Linux refuses) is identified: VivGcGpu drives it through FE20 (VivGcVgTest).
  Chip gc355(0x355, 0x1215);
  gc355.hi.poke(reg::kHiChipFeature, (1u << 26) | (1u << 28));
  CHECK(gc355.run(id) == IdentifyStatus::Ok);
  CHECK(id.model == 0x355 && id.has(kFeatures_PipeVg) && id.has(kFeatures_Fe20) && !id.pipe_3d() && id.mmu == MmuVersion::V1);
}

void test_specs_defaults_and_fields() {
  VivGcIdentity id;
  const uint32_t none[4] = {};
  // GC400 vertex output buffer by revision.
  for (auto [rev, want] : {std::pair<uint32_t, uint32_t>{0x3FFF, 512}, {0x4000, 256}, {0x41FF, 256}, {0x4200, 128}}) {
    id = VivGcIdentity{};
    id.model = 0x400;
    id.revision = rev;
    decode_specs(id, false, none);
    CHECK(id.vertex_output_buffer_size == want);
    CHECK(id.register_max == 32 && id.thread_count == 64 && id.stream_count == 1);
  }
  // Instruction count field.
  for (auto [field, want] : {std::pair<uint32_t, uint32_t>{0, 256}, {1, 1024}, {2, 2048}, {3, 256}, {0xFF, 256}}) {
    id = VivGcIdentity{};
    id.model = 0x3000;
    id.revision = 0x5450;
    const uint32_t specs[4] = {0, field << 8, 0, 0};
    decode_specs(id, true, specs);
    CHECK(id.instruction_count == want);
  }
  id = VivGcIdentity{};
  id.model = 0x880;
  id.revision = 0x5106;
  decode_specs(id, false, none);
  CHECK(id.instruction_count == 512);
  CHECK(id.varyings_count == 7);              // 8 by default (no HALTI0), minus one for 0x880/0x5106
  // SPECS_4 stream count wins over SPECS.
  id = VivGcIdentity{};
  id.model = 0x7000;
  const uint32_t specs[4] = {specs_word(4, 0, 0, 0, 0, 0, 0), 0, 0, 16u << 12};
  decode_specs(id, true, specs);
  CHECK(id.stream_count == 16);
  CHECK(id.register_max == 1 && id.thread_count == 1);   // "1 << field" with field 0
  CHECK(id.shader_core_count == 2 && id.pixel_pipes == 1 && id.vertex_cache_size == 8 && id.num_constants == 168);
  // GC500 and GC530 threads.
  id = VivGcIdentity{};
  id.model = 0x530;
  decode_specs(id, false, none);
  CHECK(id.thread_count == 128);
}

void test_decisions() {
  VivGcIdentity id;
  id.model = 0x7000;
  id.revision = 0x6009;
  id.num_constants = 320;
  id.varyings_count = 16;
  id.instruction_count = 256;
  id.set(kMinor1_Halti0);
  id.set(kMinor2_Halti1);
  id.set(kMinor4_Halti2);
  id.set(kMinor5_Halti4);
  id.set(kMinor7_BitSecurity);
  derive_decisions(id);
  CHECK(id.halti == 4);
  CHECK(id.security == SecurityMode::None);   // BIT_SECURITY alone
  id.set(kMinor10_SecurityAhb);
  id.set(kMinor3_InstructionCache);
  id.set(kMinor0_Texture8k);
  id.set(kMinor8_ShNoOneconstLimit);
  derive_decisions(id);
  CHECK(id.security == SecurityMode::KernelSecure);
  CHECK(id.limits.shader_instructions == 512);   // INSTRUCTION_CACHE and fewer than 512
  CHECK(id.limits.max_texture_size == 8192 && id.limits.max_render_target_size == 2048);
  CHECK(!id.limits.one_const_limit);
  CHECK(!id.limits.vs_needs_z_div);
  // Split uniforms.
  struct Case {
    uint32_t model, revision, constants, vs, ps;
  };
  for (const Case& c : {Case{0x2000, 0x5118, 168, 256, 64}, Case{0x2000, 0x5140, 168, 256, 64}, Case{0x500, 0, 320, 256, 64},
                        Case{0x1000, 0, 576, 256, 64}, Case{0x3000, 0, 576, 256, 256}, Case{0x3000, 0, 256, 256, 256},
                        Case{0x3000, 0, 168, 168, 64}}) {
    VivGcIdentity s;
    s.model = c.model;
    s.revision = c.revision;
    s.num_constants = c.constants;
    s.varyings_count = 8;
    derive_decisions(s);
    CHECK(s.halti == -1);
    CHECK(s.limits.vs_uniforms == c.vs && s.limits.ps_uniforms == c.ps);
    CHECK(s.limits.vertex_elements == 10);
  }
  VivGcIdentity gc400;
  gc400.model = 0x400;
  gc400.varyings_count = 8;
  derive_decisions(gc400);
  CHECK(gc400.limits.vertex_samplers == 0 && gc400.limits.vs_needs_z_div);
  VivGcIdentity gc880;
  gc880.model = 0x880;
  derive_decisions(gc880);
  CHECK(!gc880.limits.vs_needs_z_div);
  CHECK(model_name(0x2000)[2] == '2' && model_name(0x1234)[0] == 'G');
  CHECK(identify_status_name(IdentifyStatus::NoGpu)[0] != 0);
}

}  // namespace

int main() {
  test_gc2000_from_registers();
  test_gc500_by_family();
  test_gc600_r19_skips_ids();
  test_model_normalisation();
  test_gc300_fixes();
  test_gc2000_plus_is_gc3000();
  test_eco_fixes();
  test_no_gpu();
  test_kernel_database();
  test_feature_fixups();
  test_specs_defaults_and_fields();
  test_decisions();
  if (g_failed) {
    printf("VivGcIdentifyTest: %d failed\n", g_failed);
    return 1;
  }
  printf("VivGcIdentifyTest: all passed\n");
  return 0;
}
