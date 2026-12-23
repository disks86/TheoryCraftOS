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

#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcIdentify.hpp"
#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcRegisters.hpp"

namespace hardware::viv_gc {

namespace {

constexpr uint32_t kAny = 0xFFFFFFFFu;

constexpr bool id_matches(uint32_t entry, uint32_t value) { return entry == kAny || entry == value; }

// Section 7: the model/revision pairs on which the position output takes two varying slots.
struct ModelRevision {
  uint32_t model, revision;
};
constexpr ModelRevision kVaryingsMinusOne[] = {
    {0x5000, 0x5434}, {0x4000, 0x5222}, {0x4000, 0x5245}, {0x4000, 0x5208}, {0x3000, 0x5435}, {0x2200, 0x5244},
    {0x2100, 0x5108}, {0x2000, 0x5108}, {0x1500, 0x5246}, {0x880, 0x5107},  {0x880, 0x5106},
};

constexpr uint32_t min_u32(uint32_t a, uint32_t b) { return a < b ? a : b; }

}  // namespace

const char* identify_status_name(IdentifyStatus status) {
  switch (status) {
    case IdentifyStatus::Ok: return "identified";
    case IdentifyStatus::NoGpu: return "no GPU answered (model 0)";
  }
  return "unknown";
}

const char* model_name(uint32_t model) {
  for (const ModelName& entry : kModelNames) {
    if (entry.model == model) return entry.name;
  }
  return "GC (unknown model)";
}

const KernelDatabaseEntry* find_kernel_database_entry(uint32_t model, uint32_t revision, uint32_t product_id, uint32_t customer_id, uint32_t eco_id) {
  for (const KernelDatabaseEntry& entry : kKernelDatabase) {
    if (entry.model != model || entry.revision != revision) continue;
    if (id_matches(entry.product_id, product_id) && id_matches(entry.customer_id, customer_id) && id_matches(entry.eco_id, eco_id)) return &entry;
  }
  return nullptr;
}

void decode_specs(VivGcIdentity& id, bool specs_read, const uint32_t specs[4]) {
  if (specs_read) {
    const uint32_t s0 = specs[0], s2 = specs[1], s3 = specs[2], s4 = specs[3];
    const uint32_t stream4 = reg::kHiChipSpecs4_StreamCount.take(s4);
    id.stream_count = stream4 != 0 ? stream4 : reg::kHiChipSpecs_StreamCount.take(s0);
    // "1 << field" (section 7): a field that was read therefore never gives 0; the defaults below apply when the specs were not read.
    id.register_max = 1u << reg::kHiChipSpecs_RegisterMax.take(s0);
    id.thread_count = 1u << reg::kHiChipSpecs_ThreadCount.take(s0);
    id.vertex_cache_size = reg::kHiChipSpecs_VertexCacheSize.take(s0);
    id.shader_core_count = reg::kHiChipSpecs_ShaderCoreCount.take(s0);
    id.pixel_pipes = reg::kHiChipSpecs_PixelPipes.take(s0);
    id.vertex_output_buffer_size = 1u << reg::kHiChipSpecs_VertexOutputBufferSize.take(s0);
    id.buffer_size = reg::kHiChipSpecs2_BufferSize.take(s2);
    id.num_constants = reg::kHiChipSpecs2_NumConstants.take(s2);
    id.varyings_count = reg::kHiChipSpecs3_VaryingsCount.take(s3);
    id.gpu_core_count = reg::kHiChipSpecs3_GpuCoreCount.take(s3);
  }
  const uint32_t instruction_field = specs_read ? reg::kHiChipSpecs2_InstructionCount.take(specs[1]) : 0;

  const bool gc400 = id.model == kModelGc400;
  if (id.stream_count == 0) id.stream_count = id.model >= 0x1000 ? 4 : 1;
  if (id.register_max == 0) id.register_max = gc400 ? 32 : 64;
  if (id.thread_count == 0) id.thread_count = gc400 ? 64 : (id.model == kModelGc500 || id.model == kModelGc530) ? 128 : 256;
  if (id.vertex_cache_size == 0) id.vertex_cache_size = 8;
  if (id.shader_core_count == 0) id.shader_core_count = id.model >= 0x1000 ? 2 : 1;
  if (id.pixel_pipes == 0) id.pixel_pipes = 1;
  if (id.vertex_output_buffer_size == 0) {
    if (gc400) {
      id.vertex_output_buffer_size = id.revision < 0x4000 ? 512 : id.revision < 0x4200 ? 256 : 128;
    } else {
      id.vertex_output_buffer_size = 512;
    }
  }
  switch (instruction_field) {
    case 0: id.instruction_count = (id.is(kModelGc2000, 0x5108) || id.model == kModelGc880) ? 512 : 256; break;
    case 1: id.instruction_count = 1024; break;
    case 2: id.instruction_count = 2048; break;
    default: id.instruction_count = 256; break;
  }
  if (id.num_constants == 0) id.num_constants = 168;
  if (id.varyings_count == 0) id.varyings_count = id.has(kMinor1_Halti0) ? 12 : 8;

  for (const ModelRevision& pair : kVaryingsMinusOne) {
    if (id.is(pair.model, pair.revision)) {
      id.varyings_count -= 1;
      break;
    }
  }
}

const VendorDatabaseEntry* find_vendor_database_entry(uint32_t model, uint32_t revision, uint32_t product_id, uint32_t eco_id, uint32_t customer_id) {
  for (const VendorDatabaseEntry& entry : kVendorDatabase) {
    if (entry.formal_release && entry.model == model && entry.revision == revision && entry.product_id == product_id && entry.eco_id == eco_id &&
        entry.customer_id == customer_id) {
      return &entry;
    }
  }
  for (const VendorDatabaseEntry& entry : kVendorDatabase) {
    if (!entry.formal_release && entry.model == model && (entry.revision & 0xFFF0u) == (revision & 0xFFF0u) && entry.product_id == product_id &&
        entry.eco_id == eco_id && entry.customer_id == customer_id) {
      return &entry;
    }
  }
  return nullptr;
}

MesaFeatureSet vendor_entry_features(const VendorDatabaseEntry& entry) {
  MesaFeatureSet set = entry.features;
  set.set(MesaFeature::CoreGpu);
  if (entry.nn_core_count != 0) set.set(MesaFeature::CoreNpu);
  if (set.has(MesaFeature::ComputeOnly)) set.clear(MesaFeature::CoreGpu);
  return set;
}

MesaFeatureSet mesa_features_from_words(const uint32_t (&words)[kFeatureWords], uint32_t nn_core_count) {
  MesaFeatureSet set;
  for (const FeatureWordMesaFeature& entry : kFeatureWordMesaFeatures) {
    if ((words[entry.bit.word] & entry.bit.mask()) != 0) set.set(entry.feature);
  }
  if ((words[kFeatures_Pipe3d.word] & (kFeatures_Pipe3d.mask() | kFeatures_Pipe2d.mask())) != 0) set.set(MesaFeature::CoreGpu);
  if (nn_core_count != 0) set.set(MesaFeature::CoreNpu);
  return set;
}

void derive_3d_view(VivGcIdentity& id) {
  VivGc3dView& v = id.view;
  v = VivGc3dView{};
  v.vendor_entry = find_vendor_database_entry(id.model, id.revision, id.product_id, id.eco_id, id.customer_id);
  if (const VendorDatabaseEntry* entry = v.vendor_entry) {
    v.features = vendor_entry_features(*entry);
    v.stream_count = entry->streams;
    v.register_max = entry->temp_registers;
    v.thread_count = entry->thread_count;
    v.shader_core_count = entry->num_shader_cores;
    v.vertex_cache_size = entry->vertex_cache_size;
    v.vertex_output_buffer_size = entry->vertex_output_buffer_size;
    v.buffer_size = entry->buffer_size;
    v.pixel_pipes = entry->num_pixel_pipes;
    v.instruction_count = entry->instruction_count;
    v.num_constants = entry->number_of_constants;
    v.varyings_count = entry->varying_count;
  } else {
    v.features = mesa_features_from_words(id.features, id.nn_core_count);
    v.stream_count = id.stream_count;
    v.register_max = id.register_max;
    v.thread_count = id.thread_count;
    v.shader_core_count = id.shader_core_count;
    v.vertex_cache_size = id.vertex_cache_size;
    v.vertex_output_buffer_size = id.vertex_output_buffer_size;
    v.buffer_size = id.buffer_size;
    v.pixel_pipes = id.pixel_pipes;
    v.instruction_count = id.instruction_count;
    v.num_constants = id.num_constants;
    v.varyings_count = id.varyings_count;
    // Section 16: cores with an instruction cache report fewer than 512 instructions in SPECS_2.
    if (v.has(MesaFeature::InstructionCache) && v.instruction_count < 512) v.instruction_count = 512;
  }
  if (v.has(MesaFeature::NoAstc)) v.features.clear(MesaFeature::TextureAstc);
  constexpr MesaFeature kHalti[] = {MesaFeature::Halti0, MesaFeature::Halti1, MesaFeature::Halti2,
                                    MesaFeature::Halti3, MesaFeature::Halti4, MesaFeature::Halti5};
  for (int8_t level = 0; level < 6; ++level) {
    if (v.has(kHalti[level])) v.halti = level;
  }
}

void derive_decisions(VivGcIdentity& id) {
  id.halti = -1;
  if (id.has(kMinor1_Halti0)) id.halti = 0;
  if (id.has(kMinor2_Halti1)) id.halti = 1;
  if (id.has(kMinor4_Halti2)) id.halti = 2;
  if (id.has(kMinor5_Halti3)) id.halti = 3;
  if (id.has(kMinor5_Halti4)) id.halti = 4;
  if (id.has(kMinor5_Halti5)) id.halti = 5;

  // Every idle bit except AXI_LP, or on GC600 and GC300 exactly the units they have.
  if (id.model == kModelGc600 || id.model == kModelGc300) {
    id.idle_mask = reg::kHiIdleState_Tx.mask() | reg::kHiIdleState_Ra.mask() | reg::kHiIdleState_Se.mask() | reg::kHiIdleState_Pa.mask() |
                   reg::kHiIdleState_Sh.mask() | reg::kHiIdleState_Pe.mask() | reg::kHiIdleState_De.mask() | reg::kHiIdleState_Fe.mask();
  } else {
    id.idle_mask = ~reg::kHiIdleState_AxiLp.mask();
  }

  id.mmu = id.has(kMinor1_MmuVersion) ? MmuVersion::V2 : MmuVersion::V1;
  id.security = (id.has(kMinor7_BitSecurity) && id.has(kMinor10_SecurityAhb)) ? SecurityMode::KernelSecure : SecurityMode::None;
  id.needs_ppu_flop_reset = id.is(kModelGc8000, 0x6205);
  id.experimental_npu = id.nn_core_count > 0;

  // --- The 3D limits Mesa derives (section 7, second table; section 11 uniforms and samplers), from the 3D view.
  derive_3d_view(id);
  const VivGc3dView& v = id.view;
  VivGcLimits& l = id.limits;
  l = VivGcLimits{};
  l.vs_outputs = v.halti >= 5 ? 32 : 16;
  l.max_varyings = min_u32(min_u32(16, v.varyings_count), l.vs_outputs - 1);
  l.max_texture_size = v.has(MesaFeature::Texture8k) ? 8192 : 2048;
  l.max_render_target_size = v.has(MesaFeature::Rendertarget8k) ? 8192 : 2048;
  l.vertex_elements = v.halti >= 0 ? 16 : 10;
  if (v.halti >= 1) {
    l.fragment_samplers = 16;
    l.vertex_samplers = 16;
    l.vertex_sampler_offset = 16;
  } else {
    l.fragment_samplers = 8;
    l.vertex_samplers = id.model == kModelGc400 ? 0 : 4;
    l.vertex_sampler_offset = 8;
  }
  l.unified_samplers = v.halti >= 5 && v.has(MesaFeature::UnifiedSamplers);
  l.shader_instructions = v.instruction_count;

  l.unified_uniforms = v.halti >= 1;
  if (l.unified_uniforms) {
    const uint32_t each = v.num_constants > 64 ? min_u32(512, v.num_constants - 64) : 0;
    l.vs_uniforms = each;
    l.ps_uniforms = each;
  } else if (id.is(kModelGc2000, 0x5118) || id.is(kModelGc2000, 0x5140) || v.num_constants == 320) {
    l.vs_uniforms = 256;
    l.ps_uniforms = 64;
  } else if (v.num_constants > 256 && id.model == kModelGc1000) {
    l.vs_uniforms = 256;
    l.ps_uniforms = 64;
  } else if (v.num_constants >= 256) {
    l.vs_uniforms = 256;
    l.ps_uniforms = 256;
  } else {
    l.vs_uniforms = 168;
    l.ps_uniforms = 64;
  }
  l.one_const_limit = !v.has(MesaFeature::ShNoOneconstLimit);
  l.vs_needs_z_div = id.model < 0x1000 && id.model != kModelGc880;
}

IdentifyStatus identify(driver::IRegisterSpace& registers, VivGcIdentity& out) {
  VivGcIdentity id;
  // Step 1: the oldest cores say who they are in HI_CHIP_IDENTITY.
  const uint32_t identity = registers.read32(reg::kHiChipIdentity);
  const bool gc500_by_family = reg::kHiChipIdentity_Family.take(identity) == 0x01;
  if (gc500_by_family) {
    id.model = kModelGc500;
    id.revision = reg::kHiChipIdentity_Revision.take(identity);
  } else {
    // Step 2.
    id.model = registers.read32(reg::kHiChipModel);
    id.revision = registers.read32(reg::kHiChipRev);
    id.customer_id = registers.read32(reg::kHiChipCustomerId);
    id.date = registers.read32(reg::kHiChipDate);
    id.time = registers.read32(reg::kHiChipTime);
    // Reading these two on GC600 r0x19 raises an external abort.
    if (!id.is(kModelGc600, 0x19)) {
      id.product_id = registers.read32(reg::kHiChipProductId);
      id.eco_id = registers.read32(reg::kHiChipEcoId);
    }
    // GC410/GC450 and the like report as GC400 for every purpose (GC420 keeps its own model).
    if ((id.model & 0xFF00) == 0x0400 && id.model != kModelGc420) id.model &= 0x0400;
    if (id.is(kModelGc300, 0x2201) && id.date == 0x20080814 && id.time == 0x12051100) id.revision = 0x1051;
    // The i.MX6QP "GC2000+" is a GC3000 r5450.
    if (id.is(kModelGc2000, 0xFFFF5450)) {
      id.model = kModelGc3000;
      id.revision &= 0xFFFF;
    }
    if (id.is(kModelGc1000, 0x5037) && id.date == 0x20120617) id.eco_id = 1;
    if (id.is(kModelGc320, 0x5303) && id.date == 0x20140511) id.eco_id = 1;
  }
  // Step 3. All-ones is what a core that lost its clock or power answers on most buses: no GPU either (a decision of this unit; the document
  // names only 0).
  if (id.model == 0 || id.model == 0xFFFFFFFFu) [[unlikely]] return IdentifyStatus::NoGpu;

  // Step 4: the kernel database replaces the feature registers and the specs.
  if (const KernelDatabaseEntry* entry = find_kernel_database_entry(id.model, id.revision, id.product_id, id.customer_id, id.eco_id)) {
    for (uint32_t word = 0; word < kFeatureWords - 1; ++word) id.features[word] = entry->features[word];
    id.stream_count = entry->stream_count;
    id.register_max = entry->register_max;
    id.thread_count = entry->thread_count;
    id.shader_core_count = entry->shader_core_count;
    id.nn_core_count = entry->nn_core_count;
    id.vertex_cache_size = entry->vertex_cache_size;
    id.vertex_output_buffer_size = entry->vertex_output_buffer_size;
    id.pixel_pipes = entry->pixel_pipes;
    id.instruction_count = entry->instruction_count;
    id.num_constants = entry->num_constants;
    id.buffer_size = entry->buffer_size;
    id.varyings_count = entry->varyings_count;
    id.from_kernel_database = true;   // (the ids that were read are kept: the entry may hold "any" there)
  } else {
    // Step 5.
    id.features[0] = registers.read32(reg::kHiChipFeature);
    if (id.model == kModelGc700) id.clear(kFeatures_FastClear);
    if ((id.model == kModelGc500 && id.revision <= 2) || id.model == kModelGc300) id.set(kFeatures_Pipe2d);
    const bool no_minor = (id.model == kModelGc500 && id.revision < 2) || (id.model == kModelGc300 && id.revision < 0x2000);
    bool specs_read = false;
    uint32_t specs[4] = {};
    if (!no_minor) {
      // Step 6: minor words 0..5 from the registers; 6..12 only ever come from a database.
      id.features[1] = registers.read32(reg::kHiChipMinorFeature0);
      if (id.has(kMinor0_MoreMinorFeatures)) {
        id.features[2] = registers.read32(reg::kHiChipMinorFeature1);
        id.features[3] = registers.read32(reg::kHiChipMinorFeature2);
        id.features[4] = registers.read32(reg::kHiChipMinorFeature3);
        id.features[5] = registers.read32(reg::kHiChipMinorFeature4);
        id.features[6] = registers.read32(reg::kHiChipMinorFeature5);
        // Step 7.
        specs[0] = registers.read32(reg::kHiChipSpecs);
        specs[1] = registers.read32(reg::kHiChipSpecs2);
        specs[2] = registers.read32(reg::kHiChipSpecs3);
        specs[3] = registers.read32(reg::kHiChipSpecs4);
        specs_read = true;
      }
    }
    decode_specs(id, specs_read, specs);
  }

  derive_decisions(id);
  // A GC355-class core (PIPE_VG with FE20), which the Linux driver refuses, is identified as well: VivGcGpu drives it through FE20
  // (VivGcVgCore, section 13).
  out = id;
  return IdentifyStatus::Ok;
}

}  // namespace hardware::viv_gc
