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

// Who the GPU is and what follows from it (docs/Hardware/Arm/MaliValhallJm.md sections 1, 5.1, 5.4, 5.5, 7.2 and 16): GPU_ID decoding, the product
// and revision tables, the feature and erratum sets, the values derived from the feature registers, the exception names and the fault source IDs.
// Pure functions and constant tables: no registers, no state.
//
//   const Optional<Identity> who = identify(gpu_id, technology_from(thread_features));
//   if (!who) [[unlikely]] return Status::NotValhallJm;          // not an arch 9 job-manager Mali
//   if (who->has(Erratum::Ttrx921)) ...                          // clean the L2 before shader cores power down
#pragma once
#include <stdint.h>
#include "Utility/Optional.hpp"

namespace hardware::mali_valhall_jm {

// --- GPU_ID (section 1)
struct GpuId {
  uint32_t raw = 0;
  uint8_t arch_major = 0, arch_minor = 0, arch_rev = 0, product_major = 0;
  uint8_t version_major = 0, version_minor = 0, version_status = 0;
  // Bits 31:16: the product ID, and the ID after the Linux mask (bits 15:12 and 3:0 kept when 15:12 is not zero).
  uint16_t product_id() const { return static_cast<uint16_t>(raw >> 16); }
  uint16_t masked_product_id() const;
};
GpuId decode_gpu_id(uint32_t raw);

// THREAD_FEATURES[31:30] in kbase's JM layout (5.1).
enum class ImplementationTechnology : uint8_t { Unspecified = 0, Silicon = 1, Fpga = 2, SoftwareModel = 3 };
constexpr ImplementationTechnology technology_from(uint32_t thread_features) { return static_cast<ImplementationTechnology>(thread_features >> 30); }

enum class Product : uint8_t { G77, G57, G78, G57Mt8192, G68, G78Ae };

// Section 16. Bit positions in an ErrataSet.
enum class Erratum : uint8_t {
  Issue9435,
  Ttrx2968Ttrx3162,
  Ttrx921,
  Ttrx3076,
  Gpu2017_1336,
  Ttrx3485,
  Krakehw2151,
  Krakehw2321,
  Tsix2033,
  Ttrx1337,
  Ttrx3414,
  Ttrx3083,
  Ttrx3470,
  Ttrx3464,
  Titanhw2710,
  Gpu2022pro148,
  Titanhw2938,
  Count,
};
using ErrataSet = uint32_t;
constexpr ErrataSet erratum_bit(Erratum e) { return ErrataSet{1} << static_cast<uint32_t>(e); }
const char* erratum_name(Erratum erratum);

// Section 16. Bit positions in a FeatureSet.
enum class Feature : uint8_t {
  JobchainDisambiguation,
  PwronDuringPwroffTrans,
  Xaffinity,
  FlushReduction,
  ProtectedMode,
  ProtectedDebugMode,
  CoherencyReg,
  Aarch64Mmu,
  IdvsGroupSize,
  CleanOnlySafe,
  FlushInvShaderOther,
  L2Config,
  Count,
};
using FeatureSet = uint32_t;
constexpr FeatureSet feature_bit(Feature f) { return FeatureSet{1} << static_cast<uint32_t>(f); }

enum class CounterLayout : uint8_t { G77, G78 };

struct ModelInfo {
  Product product;
  const char* name;          // "Mali-G57"
  const char* code_name;     // "tNAx"
  uint16_t masked_id;        // GPU_ID[31:16] after the 0xF00F mask
  FeatureSet features;
  CounterLayout counters;
  uint32_t tile_colour_bytes, tile_depth_bytes;   // per core (11.8); halved for pipelining by the tile-size rule
  // L2_MMU_CONFIG outstanding read and write limit fields (5.1): {shift, bits}.
  uint8_t read_limit_shift, read_limit_bits, write_limit_shift, write_limit_bits;
};

struct Identity {
  const ModelInfo* model = nullptr;
  GpuId id;
  ErrataSet errata = 0;
  bool listed_revision = false;   // the version is in kbase's table (false: the fallback of section 16 chose the set)
  bool has(Erratum e) const { return (errata & erratum_bit(e)) != 0; }
  bool has(Feature f) const { return model && (model->features & feature_bit(f)) != 0; }
};

// Empty for anything that is not a v9 job-manager Mali of the table in section 1.
Optional<Identity> identify(uint32_t gpu_id, ImplementationTechnology technology = ImplementationTechnology::Silicon);

// --- The identification registers (7.2 step 2) and what follows from them.
struct RawFeatures {
  uint32_t gpu_id = 0, l2_features = 0, tiler_features = 0, mem_features = 0, mmu_features = 0, thread_features = 0, afbc_features = 0;
  uint32_t coherency_features = 0, thread_max_threads = 0, thread_max_workgroup_size = 0, thread_max_barrier_size = 0;
  uint32_t texture_features[4] = {};
  uint32_t js_features[16] = {};
  uint64_t shader_present = 0, tiler_present = 0, l2_present = 0, stack_present = 0;
  uint32_t as_present = 0, js_present = 0;
};

struct GpuProperties {
  uint32_t l2_slices = 0;              // MEM_FEATURES[11:8] + 1
  uint32_t bus_width_bits = 0;         // 1 << L2_FEATURES[27:24] (Mesa's reading)
  uint32_t l2_line_bytes = 0;          // 1 << L2_FEATURES[7:0]
  uint32_t l2_slice_log2_bytes = 0;    // L2_FEATURES[23:16]
  uint32_t tiler_bin_bytes = 0;        // 1 << TILER_FEATURES[4:0]
  uint32_t tiler_max_levels = 0;       // TILER_FEATURES[11:8]
  bool afbc = false;                   // AFBC_FEATURES == 0
  uint32_t compressed_formats = 0;     // TEXTURE_FEATURES_0
  uint32_t core_count = 0;             // popcount(SHADER_PRESENT)
  uint32_t core_id_range = 0;          // highest set bit of SHADER_PRESENT + 1
  uint32_t threads_per_core = 0;       // THREAD_MAX_THREADS, or 512
  uint32_t max_workgroup_threads = 0;  // THREAD_MAX_WORKGROUP_SIZE, or threads per core
  uint32_t max_tasks_per_core = 0;     // max(task queue, 1), task queue = THREAD_FEATURES[23:16] (JM layout)
  uint32_t registers_per_core = 0;     // THREAD_FEATURES[15:0], or threads x 32
  uint32_t tls_instances_per_core = 0; // threads per core (THREAD_TLS_ALLOC is not in the v9 map)
  uint32_t thread_group_split = 0;     // THREAD_FEATURES[29:24]
  ImplementationTechnology technology = ImplementationTechnology::Unspecified;
  uint32_t va_bits = 0, pa_bits = 0;   // MMU_FEATURES[7:0], [15:8]
  bool coherent_core_groups = false;   // MEM_FEATURES bit 0
  uint32_t address_spaces = 0;         // popcount(AS_PRESENT)
  uint32_t job_slots = 0;              // popcount(JS_PRESENT)
};
GpuProperties derive_properties(const RawFeatures& raw);

// The shader cores to use (7.4 step 2): all of SHADER_PRESENT with one L2, else the first core group (the cores from the lowest L2 bit up to just
// below the next one).
uint64_t core_group_mask(uint64_t l2_present, uint64_t shader_present);

// --- JS_FEATURES (5.1): the job types a slot accepts. The bit index is the job type number of the job header (1 null ... 9 fragment).
inline constexpr uint32_t kJsFeatureNull = 1u << 1, kJsFeatureWriteValue = 1u << 2, kJsFeatureCacheFlush = 1u << 3, kJsFeatureCompute = 1u << 4,
                          kJsFeatureVertex = 1u << 5, kJsFeatureGeometry = 1u << 6, kJsFeatureTiler = 1u << 7, kJsFeatureFused = 1u << 8,
                          kJsFeatureFragment = 1u << 9;

// --- Exceptions (5.4)
// The name of an exception code ("TRANSLATION_FAULT_2"), "UNKNOWN_EXCEPTION" for a code the table does not list.
const char* exception_name(uint32_t code);
// Codes up to 0x3F are not faults.
constexpr bool exception_is_fault(uint32_t code) { return (code & 0xFFu) > 0x3Fu; }
// (exception & 0xF8) == 0xC0: a translation fault at any level (9.5).
constexpr bool exception_is_translation_fault(uint32_t code) { return (code & 0xF8u) == 0xC0u; }

// Access type in FAULTSTATUS[9:8].
const char* access_type_name(uint32_t fault_status);

// --- Fault source IDs (5.5): FAULTSTATUS[31:16].
struct FaultSource {
  uint32_t core_id = 0;     // bits 15:9
  bool utlb = false;        // bit 8
  uint32_t requester = 0;   // bits 7:4
  const char* unit = "";    // "shader core", "tiler", "job manager", ...
  const char* requester_name = "";   // the short name kbase prints, "" when it names none
};
FaultSource decode_fault_source(uint32_t fault_status);

}  // namespace hardware::mali_valhall_jm
