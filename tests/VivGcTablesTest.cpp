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

// The generated tables of the Vivante GC unit (2D states, formats, ISA, Mesa features and the vendor database) against values read by hand
// from the companions of GCSeries.md, their structural rules (no overlapping ranges, unique names, every opcode on a format of its class),
// and the vendor database lookup and 3D view of section 1 (FormalRelease, rev & 0xFFF0, NO_ASTC, the 512-instruction fix).
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGc2dRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcFormats.hpp"
#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcIdentify.hpp"
#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcIsaTables.hpp"
#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcRegisters.hpp"
#include "RegisterModel.hpp"

using namespace hardware;
using namespace hardware::viv_gc;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

void test_2d_states() {
  CHECK(reg2d::kDeSrcAddress == 0x01200);
  CHECK(reg2d::kDeSrcStride == 0x01204);
  CHECK(reg2d::kDeSrcStride_Stride.shift == 0 && reg2d::kDeSrcStride_Stride.bits == 18);
  CHECK(reg2d::kDeDestConfig == 0x01234);
  CHECK(reg2d::kDeDestConfig_Command.shift == 12 && reg2d::kDeDestConfig_Command.bits == 4);
  CHECK(reg2d::kDeDestConfig_Command_Clear == 0x0 && reg2d::kDeDestConfig_Command_BitBlt == 0x2 &&
        reg2d::kDeDestConfig_Command_MultiSourceBlt == 0x8);
  // INTER_TILE_PER_FIX has the inverted values of the database.
  CHECK(reg2d::kDeDestConfig_InterTilePerFix_Disabled == 0x1 && reg2d::kDeDestConfig_InterTilePerFix_Enabled == 0x0);
  CHECK(reg2d::kDeFilterKernel.base == 0x01800 && reg2d::kDeFilterKernel.count == 128 && reg2d::kDeFilterKernel.at(127) == 0x019FC);
  CHECK(reg2d::kDeIndexColorTable.count == 256);
  CHECK(reg2d::kDeBlock8Rop.at(7) == 0x12AFC);
  CHECK(reg2d::kDeBlock8Rop_Type_Rop3 == 0x2);
  CHECK(reg2d::kDeBlock8Control_Yuv_V601 == 0 && reg2d::kDeBlock8Control_Yuv_V709 == 1);
  CHECK(reg2d::kDeBlock8SrcExAddress.at(0) == 0x12CE0);
  // Enumerations.
  CHECK(reg2d::kDeFormat_A8r8g8b8 == 0x6 && reg2d::kDeFormat_Rg16 == 0x13 && reg2d::kDeFormat_Nv12 == 0x11);
  CHECK(reg2d::kDeRotMode_Rot270 == 0x6 && reg2d::kDeMirrorMode_MirrorXy == 0x3);
  CHECK(reg2d::kDeColor_Alpha.shift == 24 && reg2d::kDeColor_Alpha.bits == 8);
  CHECK(reg2d::kDeBlendmode_SaturatedDestAlpha == 0x7);
  // The array index check.
  CHECK(reg2d::kDeBlock4Rop.count == 4);
}

void test_formats() {
  CHECK(kFormatCount == 147);
  for (uint32_t i = 0; i < kFormatCount; ++i) {
    for (uint32_t j = i + 1; j < kFormatCount; ++j) CHECK(strcmp(kFormats[i].name, kFormats[j].name) != 0);
    // Only the texture column has extended and ASTC codes.
    const FormatInfo& f = kFormats[i];
    for (const FormatCode* code : {&f.vertex, &f.pe, &f.depth, &f.ts, &f.rs, &f.blt}) CHECK(code->kind == FormatCodeKind::Base);
    if (!f.texture.present) CHECK(f.texture.needs == kNoFeature);
  }
  const FormatInfo& r8 = kFormats[kFormatR8Unorm];
  CHECK(strcmp(r8.name, "R8_UNORM") == 0);
  CHECK(r8.vertex.present && r8.vertex.code == 0x1 && r8.vertex.needs == kNoFeature);
  CHECK(r8.texture.present && r8.texture.code == 0x2 && r8.texture.needs == MesaFeature::Halti0);
  CHECK(r8.pe.present && r8.pe.code == 0x23 && r8.pe.needs == MesaFeature::Halti5);
  CHECK(!r8.depth.present && !r8.ts.present && !r8.rs.present);
  CHECK(r8.blt.present && r8.blt.code == 0x23);
  const FormatInfo& r8s = kFormats[kFormatR8Snorm];
  CHECK(r8s.texture.kind == FormatCodeKind::Extended && r8s.texture.code == 0xE && r8s.texture.needs == MesaFeature::Halti1);
  const FormatInfo& z16 = kFormats[kFormatZ16Unorm];
  CHECK(z16.depth.present && z16.depth.code == 0x0 && z16.ts.code == 0x8 && z16.rs.code == 0x18 && z16.rs.needs == MesaFeature::Halti5);
  const FormatInfo& astc = kFormats[kFormatAstc12x12];
  CHECK(astc.texture.kind == FormatCodeKind::Astc && astc.texture.code == 0xD && astc.texture.needs == MesaFeature::TextureAstc);
  const FormatInfo& nv12 = kFormats[kFormatNv12];
  CHECK(nv12.texture.code == 0xE && nv12.texture.needs == MesaFeature::Yuv420Tiler);
  uint32_t rb_swaps = 0, depth32f = 0, wide = 0;
  for (const FormatInfo& f : kFormats) {
    rb_swaps += f.rb_swap;
    depth32f += f.emulation == FormatEmulation::Depth32FAsS8Z24;
    wide += f.emulation == FormatEmulation::As128BitR32G32Float || f.emulation == FormatEmulation::As128BitR32G32Uint ||
            f.emulation == FormatEmulation::As128BitR32G32Sint;
  }
  CHECK(rb_swaps > 0 && depth32f == 2 && wide >= 3);   // Z32_FLOAT and Z32_FLOAT_S8X24_UINT
}

uint32_t popcount(uint32_t v) { return uint32_t(__builtin_popcount(v)); }

void test_isa() {
  using namespace isa;
  CHECK(sizeof(kIsaFormats) / sizeof(kIsaFormats[0]) == 30);
  CHECK(sizeof(kIsaOpcodes) / sizeof(kIsaOpcodes[0]) == 99);
  // Every format: ranges inside 128 bits, no overlap, fixed patterns fit their width.
  for (const IsaFormat& format : kIsaFormats) {
    uint64_t covered[2] = {0, 0};
    for (uint32_t r = format.first_range; r < uint32_t(format.first_range) + format.range_count; ++r) {
      const IsaRange& range = kIsaRanges[r];
      CHECK(range.width >= 1 && uint32_t(range.low) + range.width <= 128);
      for (uint32_t bit = range.low; bit < uint32_t(range.low) + range.width; ++bit) {
        CHECK(((covered[bit >> 6] >> (bit & 63)) & 1) == 0);
        covered[bit >> 6] |= uint64_t{1} << (bit & 63);
      }
      if (range.field == IsaField::Fixed) {
        CHECK(range.width <= 32 && (range.fixed_value & ~range.fixed_mask) == 0);
        if (range.width < 32) CHECK((range.fixed_mask >> range.width) == 0);
      }
    }
    if (format.extends >= 0) CHECK(uint32_t(format.extends) < 30);
  }
  // A full ALU format: SRC2 RGROUP at 126:124, SRC1 swizzle block at 90:81, DST at 26:13, and bit 80 (OPCODE_BIT6) left out.
  const IsaFormat& alu3 = kIsaFormats[kFormatInstructionAluSrc0Src1Src2];
  CHECK(strcmp(alu3.name, "instruction-alu-src0-src1-src2") == 0 && alu3.has_dest && alu3.valid_sources == 0x7 && alu3.derived_thread);
  bool rgroup = false, dst = false, bit80 = false, opc = false;
  for (uint32_t r = alu3.first_range; r < uint32_t(alu3.first_range) + alu3.range_count; ++r) {
    const IsaRange& range = kIsaRanges[r];
    if (range.field == IsaField::Src2Rgroup) rgroup = range.low == 124 && range.width == 3 && range.type == IsaType::RegGroup;
    if (range.field == IsaField::Dst) dst = range.low == 13 && range.width == 14 && range.type == IsaType::InstructionDst;
    if (range.low <= 80 && uint32_t(range.low) + range.width > 80) bit80 = true;
    if (range.low <= 5) opc = true;
  }
  CHECK(rgroup && dst && !bit80 && !opc);
  // The extended formats fix OPC = 0x3F and bit 80.
  const IsaFormat& ext = kIsaFormats[kFormatExtendedInstructionAluSrc0];
  bool ext_opc = false;
  for (uint32_t r = ext.first_range; r < uint32_t(ext.first_range) + ext.range_count; ++r) {
    const IsaRange& range = kIsaRanges[r];
    if (range.field == IsaField::Fixed && range.low == 0) ext_opc = range.width == 6 && range.fixed_value == 0x3F && range.fixed_mask == 0x3F;
  }
  CHECK(ext_opc);
  // The control-flow format has an "x" bit (34) outside the fixed mask.
  const IsaFormat& cf = kIsaFormats[kFormatInstructionCf];
  bool dont_care = false;
  for (uint32_t r = cf.first_range; r < uint32_t(cf.first_range) + cf.range_count; ++r) {
    const IsaRange& range = kIsaRanges[r];
    if (range.field == IsaField::Fixed && range.low == 34) dont_care = range.width == 1 && range.fixed_mask == 0;
  }
  CHECK(dont_care);
  // Opcodes: opcode = OPC | BIT6 << 6; extended only on 0x7F; the format's sources and destination match the opcode's.
  for (const IsaOpcode& op : kIsaOpcodes) {
    CHECK(op.opcode == (op.opc | (op.bit6 << 6)));
    CHECK((op.extended >= 0) == (op.opcode == 0x7F));
    CHECK(op.format < 30);
    const IsaFormat& format = kIsaFormats[op.format];
    CHECK(format.valid_sources == op.sources);
    // The opcode's own destination flag is authoritative: movai uses the ALU src2 format but writes no destination register.
    if (strcmp(op.mnemonic, "movai") == 0) {
      CHECK(format.has_dest && !op.has_dest);
    } else {
      CHECK(format.has_dest == op.has_dest);
    }
    CHECK(popcount(op.sources) <= 3);
  }
  const IsaOpcode* mov = nullptr;
  const IsaOpcode* findlsb = nullptr;
  for (const IsaOpcode& op : kIsaOpcodes) {
    if (strcmp(op.mnemonic, "mov") == 0) mov = &op;
    if (strcmp(op.mnemonic, "bit_findlsb") == 0) findlsb = &op;
  }
  CHECK(mov && mov->opcode == 0x09 && mov->format == kFormatInstructionAluSrc2 && mov->sources == 0x4 && mov->cls == IsaClass::Alu);
  CHECK(findlsb && findlsb->extended == 0x00B && findlsb->format == kFormatExtendedInstructionAluSrc0);
  // Enumerations and sub-fields.
  CHECK(kCondValues[1].value == 1 && strcmp(kCondValues[1].suffix, ".gt") == 0);
  CHECK(strcmp(kRegGroupValues[5].name, "immed") == 0 && kRegGroupValues[5].value == 7);
  CHECK(kWrmaskValues[15].value == 15 && strcmp(kWrmaskValues[15].name, "xyzw") == 0);
  CHECK(kInstructionDst_Comps.shift == 10 && kInstructionDst_Comps.bits == 4);
  CHECK(kInstructionSrc_SrcAbs.shift == 9 && kSrcSwizzle_SwizW.shift == 6);
}

void test_mesa_features_from_words() {
  CHECK(kMesaFeatureCount == 75 && kMesaFeatureCount <= 128);
  uint32_t words[kFeatureWords] = {};
  words[kFeatures_FastClear.word] |= kFeatures_FastClear.mask();
  words[kMinor1_Halti0.word] |= kMinor1_Halti0.mask();
  words[kMinor0_Texture8k.word] |= kMinor0_Texture8k.mask();
  MesaFeatureSet set = mesa_features_from_words(words, 0);
  CHECK(set.has(MesaFeature::FastClear) && set.has(MesaFeature::Halti0) && set.has(MesaFeature::Texture8k));
  CHECK(!set.has(MesaFeature::Halti1) && !set.has(MesaFeature::CoreGpu) && !set.has(MesaFeature::CoreNpu));
  words[kFeatures_Pipe2d.word] |= kFeatures_Pipe2d.mask();
  set = mesa_features_from_words(words, 2);
  CHECK(set.has(MesaFeature::CoreGpu) && set.has(MesaFeature::CoreNpu));
  // A bit without a Mesa feature changes nothing.
  uint32_t debug[kFeatureWords] = {};
  debug[kFeatures_DebugMode.word] |= kFeatures_DebugMode.mask();
  CHECK(mesa_features_from_words(debug, 0) == MesaFeatureSet{});
}

void test_vendor_database_table() {
  CHECK(sizeof(kVendorDatabase) / sizeof(kVendorDatabase[0]) == 49);
  const VendorDatabaseEntry& first = kVendorDatabase[0];
  CHECK(first.model == 0x320 && first.revision == 0x5007 && first.formal_release && strcmp(first.vendors, "nxp") == 0);
  CHECK(first.temp_registers == 0x40 && first.thread_count == 0x400 && first.num_shader_cores == 4 && first.instruction_count == 0x100);
  CHECK(first.number_of_constants == 0x100 && first.streams == 1 && first.varying_count == 8 && first.vertex_output_buffer_size == 0x400);
  CHECK(first.buffer_size == 8 && first.vertex_cache_size == 0x10 && first.num_pixel_pipes == 2 && first.num_resolve_pipes == 1);
  CHECK(first.virtual_address_bits == 0x20);
  // Its flags (by hand from "Flags set per entry"): FE20BitIndex, MSAA, ... RS_NEW_BASEADDR; no FastClear, no Pipe3D.
  CHECK(first.features.has(MesaFeature::Has32BitIndices) && first.features.has(MesaFeature::Msaa) &&
        first.features.has(MesaFeature::Has2bitpertile) && first.features.has(MesaFeature::RsNewBaseaddr) &&
        first.features.has(MesaFeature::Yuv420Tiler));
  CHECK(!first.features.has(MesaFeature::FastClear) && !first.features.has(MesaFeature::Pipe3d) && !first.features.has(MesaFeature::MmuVersion));
  for (const VendorDatabaseEntry& entry : kVendorDatabase) {
    // CORE_GPU / CORE_NPU are never stored: they follow from the entry.
    CHECK(!entry.features.has(MesaFeature::CoreGpu) && !entry.features.has(MesaFeature::CoreNpu));
    CHECK((entry.features.words[1] >> (kMesaFeatureCount - 64)) == 0);
  }
  // NPU-only cores (model 0x9000 with COMPUTE_ONLY): no CORE_GPU, CORE_NPU from the NN cores.
  const VendorDatabaseEntry* npu = find_vendor_database_entry(0x9000, 0x9003, 0x5090009, 0x6000000, 0x10000016);
  CHECK(npu && npu->nn_core_count == 6 && npu->tp_engine_core_count == 2 && npu->vip_sram_size == 0x80000);
  if (npu) {
    const MesaFeatureSet set = vendor_entry_features(*npu);
    CHECK(!set.has(MesaFeature::CoreGpu) && set.has(MesaFeature::CoreNpu) && set.has(MesaFeature::ComputeOnly));
  }
}

void test_vendor_lookup_rules() {
  // FormalRelease entries: everything exact.
  CHECK(find_vendor_database_entry(0x320, 0x5007, 0, 0, 0) == &kVendorDatabase[0]);
  CHECK(find_vendor_database_entry(0x320, 0x5008, 0, 0, 0) == nullptr);        // low bits are not ignored for a formal entry
  CHECK(find_vendor_database_entry(0x320, 0x5007, 0, 0, 1) == nullptr);
  // Entries without FormalRelease: revision & 0xFFF0 on both sides, ids exact.
  const VendorDatabaseEntry* gc320 = find_vendor_database_entry(0x320, 0x5341, 0x3202, 0, 0);
  CHECK(gc320 && gc320->revision == 0x5341 && !gc320->formal_release && gc320->product_id == 0x3202);
  CHECK(find_vendor_database_entry(0x320, 0x534F, 0x3202, 0, 0) == gc320);
  CHECK(find_vendor_database_entry(0x320, 0x5340, 0x3202, 0, 0) == gc320);
  CHECK(find_vendor_database_entry(0x320, 0x5351, 0x3202, 0, 0) == nullptr);
  CHECK(find_vendor_database_entry(0x320, 0x5341, 0x3203, 0, 0) == nullptr);   // product id differs
  CHECK(find_vendor_database_entry(0x320, 0x5341, 0x3202, 1, 0) == nullptr);   // eco id differs
  // Two entries that differ only in the customer id.
  const VendorDatabaseEntry* plain = find_vendor_database_entry(0x520, 0x5341, 0x5202, 0, 0);
  const VendorDatabaseEntry* customer = find_vendor_database_entry(0x520, 0x5341, 0x5202, 0, 0x204);
  CHECK(plain && customer && plain != customer && customer->customer_id == 0x204);
  // A formal entry wins over a non-formal one that would also match (none in the table shares a key; the formal pass runs first).
  CHECK(find_vendor_database_entry(0x7000, 0x6214, 0x70002, 0, 0x30)->formal_release);
}

// GC7000 r6214 with the ids of the nxp entry: the kernel database gives the kernel words, the vendor database the 3D view.
void test_identify_with_vendor_entry() {
  RegisterModel hi("hi", 0x4000);
  hi.poke(reg::kHiChipModel, 0x7000);
  hi.poke(reg::kHiChipRev, 0x6214);
  hi.poke(reg::kHiChipProductId, 0x70002);
  hi.poke(reg::kHiChipEcoId, 0);
  hi.poke(reg::kHiChipCustomerId, 0x30);
  VivGcIdentity id;
  CHECK(identify(hi, id) == IdentifyStatus::Ok);
  CHECK(id.from_kernel_database);
  CHECK(id.view.vendor_entry && id.view.vendor_entry->model == 0x7000 && id.view.vendor_entry->customer_id == 0x30);
  CHECK(id.view.halti == 5);
  CHECK(id.view.has(MesaFeature::CoreGpu) && !id.view.has(MesaFeature::CoreNpu));
  // The entry has TXEnhancements4 (TEXTURE_ASTC) and NO_ASTC: TEXTURE_ASTC is cleared.
  CHECK(id.view.vendor_entry->features.has(MesaFeature::TextureAstc) && id.view.has(MesaFeature::NoAstc));
  CHECK(!id.view.has(MesaFeature::TextureAstc));
  CHECK(id.view.instruction_count == 0x200 && id.view.shader_core_count == 4 && id.view.num_constants == 0x140);
  CHECK(id.view.stream_count == 0x10 && id.view.varyings_count == 0x10 && id.view.pixel_pipes == 2 && id.view.thread_count == 0x400);
  CHECK(id.limits.vs_outputs == 32 && id.limits.max_varyings == 16 && id.limits.shader_instructions == 0x200);
  CHECK(id.limits.unified_uniforms && id.limits.vs_uniforms == 0x140 - 64);
  // The kernel's numbers are untouched by the vendor entry.
  CHECK(id.shader_core_count == kKernelDatabase[5].shader_core_count);
}

// Without a vendor entry: the kernel words, the 512-instruction fix and NO_ASTC.
void test_view_from_words() {
  VivGcIdentity id;
  id.model = 0x3000;
  id.revision = 0x5450;
  id.instruction_count = 256;
  id.num_constants = 576;
  id.varyings_count = 16;
  id.shader_core_count = 4;
  id.set(kMinor3_InstructionCache);
  id.set(kMinor1_Halti0);
  id.set(kMinor2_Halti1);
  id.set(kMinor4_TextureAstc);
  id.set(kFeatures_Pipe3d);
  derive_decisions(id);
  CHECK(id.view.vendor_entry == nullptr);
  CHECK(id.view.instruction_count == 512 && id.limits.shader_instructions == 512);
  CHECK(id.view.has(MesaFeature::TextureAstc) && id.view.halti == 1 && id.view.has(MesaFeature::CoreGpu));
  CHECK(id.view.num_constants == 576 && id.limits.vs_uniforms == 512);
  id.set(kMinor6_NoAstc);
  derive_decisions(id);
  CHECK(!id.view.has(MesaFeature::TextureAstc) && id.has(kMinor4_TextureAstc));   // the kernel word keeps its bit
  // No instruction cache: no fix.
  id.clear(kMinor3_InstructionCache);
  derive_decisions(id);
  CHECK(id.view.instruction_count == 256);
}

}  // namespace

int main() {
  test_2d_states();
  test_formats();
  test_isa();
  test_mesa_features_from_words();
  test_vendor_database_table();
  test_vendor_lookup_rules();
  test_identify_with_vendor_entry();
  test_view_from_words();
  if (g_failed) {
    printf("VivGcTablesTest: %d failed\n", g_failed);
    return 1;
  }
  printf("VivGcTablesTest: all passed\n");
  return 0;
}
