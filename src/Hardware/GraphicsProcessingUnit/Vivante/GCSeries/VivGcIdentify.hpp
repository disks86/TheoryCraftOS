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

// Who a Vivante GC core is (GCSeries.md section 1) and what it can do (section 7 "Limits"): the identification algorithm over the host
// interface registers, the kernel hardware database, the feature fixups and the identity quirks of section 16, the decoded specs with their
// defaults, and the decisions taken at probe time (HALTI level, idle mask, MMU generation, security mode, PPU flop reset). The 3D limits
// that Mesa derives from the features (section 7, second table; section 11 uniform limits) are computed here too, so that every consumer
// of a core reads one structure.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcFeatures.hpp"

namespace hardware::viv_gc {

enum class MmuVersion : uint8_t { V1, V2 };
enum class SecurityMode : uint8_t { None, KernelSecure };

struct VivGcLimits {
  uint32_t vs_outputs = 0;            // vec4 vertex shader outputs, position included
  uint32_t max_varyings = 0;          // user varyings
  uint32_t max_texture_size = 0;      // texels per side
  uint32_t max_render_target_size = 0;
  uint32_t vertex_elements = 0;
  uint32_t fragment_samplers = 0;
  uint32_t vertex_samplers = 0;
  uint32_t vertex_sampler_offset = 0; // first sampler index of the vertex stage
  bool unified_samplers = false;      // one shared pool (HALTI5 descriptor mode with UNIFIED_SAMPLERS)
  uint32_t shader_instructions = 0;   // instruction_count with the 512-instruction fix
  bool unified_uniforms = false;      // SH_UNIFORMS (HALTI1+)
  uint32_t vs_uniforms = 0;           // vec4
  uint32_t ps_uniforms = 0;           // vec4
  bool one_const_limit = true;        // an instruction may read one distinct uniform register only
  bool vs_needs_z_div = false;        // the vertex shader divides z by w itself
};

// What the 3D driver works from (section 1, last paragraph; section 7 "Limits"; section 16): the vendor database entry when the chip has
// one (it replaces the kernel feature words and limits entirely), otherwise the kernel's feature words mapped to Mesa features and the
// kernel's limits. NO_ASTC clears TEXTURE_ASTC in both cases. The kernel's own decisions (MMU, security, idle mask) never use this view.
struct VivGc3dView {
  const VendorDatabaseEntry* vendor_entry = nullptr;
  MesaFeatureSet features;
  int8_t halti = -1;                  // highest HALTIn Mesa feature, -1 when none
  uint32_t stream_count = 0;
  uint32_t register_max = 0;
  uint32_t thread_count = 0;
  uint32_t shader_core_count = 0;
  uint32_t vertex_cache_size = 0;
  uint32_t vertex_output_buffer_size = 0;
  uint32_t buffer_size = 0;
  uint32_t pixel_pipes = 0;
  uint32_t instruction_count = 0;     // with the 512-instruction fix when there is no vendor entry
  uint32_t num_constants = 0;
  uint32_t varyings_count = 0;
  constexpr bool has(MesaFeature feature) const { return features.has(feature); }
};

struct VivGcIdentity {
  // --- Identification registers (after the fixes of section 1)
  uint32_t model = 0;
  uint32_t revision = 0;
  uint32_t product_id = 0;
  uint32_t customer_id = 0;
  uint32_t eco_id = 0;
  uint32_t date = 0;
  uint32_t time = 0;
  uint32_t features[kFeatureWords] = {};
  bool from_kernel_database = false;

  // --- Specs (section 7 "Limits"), defaults filled in
  uint32_t stream_count = 0;
  uint32_t register_max = 0;
  uint32_t thread_count = 0;
  uint32_t vertex_cache_size = 0;
  uint32_t shader_core_count = 0;
  uint32_t nn_core_count = 0;
  uint32_t pixel_pipes = 0;
  uint32_t vertex_output_buffer_size = 0;
  uint32_t buffer_size = 0;
  uint32_t instruction_count = 0;
  uint32_t num_constants = 0;
  uint32_t varyings_count = 0;
  uint32_t gpu_core_count = 0;        // SPECS_3.GPU_CORE_COUNT as read (0 when not read)

  // --- Decisions taken at probe time
  int8_t halti = -1;                  // highest HALTIn bit set, -1 when none
  uint32_t idle_mask = 0;             // the HI_IDLE_STATE bits every idle check compares
  MmuVersion mmu = MmuVersion::V1;
  SecurityMode security = SecurityMode::None;
  bool needs_ppu_flop_reset = false;  // GC8000 r6205
  bool experimental_npu = false;      // the core has NN cores (VipNpu.md drives them)
  bool fast_clear_disabled_by_window = false;   // set by the linear-window choice (VivGcHardware) on MC1.0 3D cores
  VivGc3dView view;                   // the 3D driver's features and counts (vendor database or kernel words)
  VivGcLimits limits;                 // derived from `view`

  bool has(Feature feature) const { return (features[feature.word] & feature.mask()) != 0; }
  void set(Feature feature) { features[feature.word] |= feature.mask(); }
  void clear(Feature feature) { features[feature.word] &= ~feature.mask(); }
  bool is(uint32_t m, uint32_t r) const { return model == m && revision == r; }
  bool has_blt_engine() const { return has(kMinor5_BltEngine); }
  bool pipe_3d() const { return has(kFeatures_Pipe3d); }
  bool pipe_2d() const { return has(kFeatures_Pipe2d); }
  // The PM block's offset: GC300 before revision 0x2000 has it 0x100 higher (section 6).
  uint32_t pm_offset() const { return (model == kModelGc300 && revision < 0x2000) ? 0x100u : 0u; }
};

enum class IdentifyStatus : uint8_t {
  Ok,
  NoGpu,          // model 0 after the fixes: nothing answered (Linux: ENXIO)
};
const char* identify_status_name(IdentifyStatus status);

// The whole of section 1 and 7 "Limits" over the core's MMIO window (32-bit reads only). The core must be clocked.
[[nodiscard]] IdentifyStatus identify(driver::IRegisterSpace& registers, VivGcIdentity& out);

// The parts, for tests and for a caller that has the values already.
// The kernel hardware database entry for the read identity, or nullptr.
const KernelDatabaseEntry* find_kernel_database_entry(uint32_t model, uint32_t revision, uint32_t product_id, uint32_t customer_id, uint32_t eco_id);
// The vendor database entry (section 1): a FormalRelease entry matching model, revision, product, eco and customer id exactly; failing
// that, an entry without FormalRelease matching model, product, eco and customer id whose revision equals the chip's with bits 3:0 ignored.
const VendorDatabaseEntry* find_vendor_database_entry(uint32_t model, uint32_t revision, uint32_t product_id, uint32_t eco_id, uint32_t customer_id);
// The Mesa features of a vendor entry: its flags, CORE_GPU (cleared again by COMPUTE_ONLY) and CORE_NPU when it has NN cores.
MesaFeatureSet vendor_entry_features(const VendorDatabaseEntry& entry);
// The Mesa features of the kernel feature words (kFeatureWordMesaFeatures), CORE_GPU with a 2D or 3D pipe, CORE_NPU with NN cores.
MesaFeatureSet mesa_features_from_words(const uint32_t (&words)[kFeatureWords], uint32_t nn_core_count);
// Fills identity.view from the vendor database or the kernel words.
void derive_3d_view(VivGcIdentity& identity);
// Section 7 "Limits": decode the four specs words (when `specs_read`), fill defaults, apply the varyings list.
void decode_specs(VivGcIdentity& identity, bool specs_read, const uint32_t specs[4]);
// HALTI level, idle mask, MMU generation, security mode, PPU flop reset, NPU flag and the derived 3D limits.
void derive_decisions(VivGcIdentity& identity);
// The chip's product name ("GC2000"), or "GC (unknown model)".
const char* model_name(uint32_t model);

}  // namespace hardware::viv_gc
