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

// The feature registers of a Bifrost GPU, read once after the first reset, and everything the driver derives from them (docs/Hardware/Arm/MaliBifrost.md
// sections 5 "Feature registers and their decoding", 7 steps 7 to 9, 11 "Thread-local and workgroup-local storage", 15 "Performance counters"), plus the
// implementation-specific configuration values of section 5 that a reset must program again.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliBifrost/MaliBifrostModel.hpp"

namespace hardware::mali_bifrost {

// The raw registers of section 7 step 7.
struct RawFeatures {
  uint32_t gpu_id = 0;
  uint32_t l2_features = 0, core_features = 0, tiler_features = 0, mem_features = 0, mmu_features = 0;
  uint32_t as_present = 0, js_present = 0;
  uint32_t thread_max_threads = 0, thread_max_workgroup_size = 0, thread_max_barrier_size = 0, thread_features = 0, thread_tls_alloc = 0;
  uint32_t texture_features[4] = {};
  uint32_t afbc_features = 0;
  uint32_t js_features[16] = {};   // read for i below popcount(JS_PRESENT); the rest stay 0
  uint64_t shader_present = 0, tiler_present = 0, l2_present = 0, stack_present = 0;
  uint32_t coherency_features = 0;   // read when the model has COHERENCY_REG (every Bifrost part), else ACE-Lite only
};
// Reads them in the order of section 7 step 7. `has_coherency_reg`: Feature::CoherencyReg of the model.
void read_raw_features(driver::IRegisterSpace& registers, bool has_coherency_reg, RawFeatures* out);

// What the drivers decode from them.
struct Properties {
  RawFeatures raw;
  Identification id;
  // L2_FEATURES
  uint32_t l2_line_bytes = 0;          // 1 << [7:0]
  uint64_t l2_bytes = 0;               // 1 << [23:16]
  uint32_t bus_width_bits = 0;         // 1 << [27:24]
  // TILER_FEATURES
  uint32_t tiler_bin_bytes = 0;        // 1 << [4:0]
  uint32_t tiler_max_levels = 0;       // [11:8]
  // MEM_FEATURES
  uint32_t l2_slices = 0;              // [11:8] + 1
  bool core_groups_coherent = false;   // bit 0
  // MMU_FEATURES
  uint32_t va_bits = 0, pa_bits = 0;
  // Threads (0 in a register: the per-architecture default)
  uint32_t max_threads = 0;            // THREAD_MAX_THREADS, else 384 (v6) / 768 (v7)
  uint32_t max_workgroup_size = 0;     // THREAD_MAX_WORKGROUP_SIZE, else max_threads
  uint32_t max_barrier_size = 0;       // THREAD_MAX_BARRIER_SIZE as read
  uint32_t registers_per_core = 0;     // THREAD_FEATURES[15:0], else max_threads x 64 (v6) / x 32 (v7)
  uint32_t max_tasks_per_core = 0;     // THREAD_FEATURES[31:24], at least 1
  uint32_t tls_instances_per_core = 0; // THREAD_TLS_ALLOC, else max_threads
  uint32_t execution_engines = 0;      // CORE_FEATURES[3:0] on G52 (kbase), 0 elsewhere
  // Units
  uint32_t core_mask = 0;              // the shader cores used: SHADER_PRESENT (one core group on every Bifrost part)
  uint32_t core_count = 0;             // popcount(SHADER_PRESENT)
  uint32_t core_id_range = 0;          // highest set bit of SHADER_PRESENT + 1 (holes count)
  uint32_t address_space_count = 0;    // popcount(AS_PRESENT)
  uint32_t job_slot_count = 0;         // popcount(JS_PRESENT)
  bool afbc = false;                   // AFBC_FEATURES reads 0
};

enum class PropertiesError : uint8_t { None, NotBifrost, NoShaderCores, NoAddressSpace, NoJobSlot, NoTiler, NoL2 };
const char* properties_error_name(PropertiesError error);
// Decodes `raw` and identifies the part. NotBifrost for an unknown product id (the probe fails, section 7 step 7); the other errors for a part whose
// present-bitmaps leave the driver nothing to run on.
[[nodiscard]] PropertiesError decode_properties(const RawFeatures& raw, Reading reading, Properties* out);

// The number of threads per core a shader using `work_registers` registers can run (section 5): min(max_threads, registers_per_core / R), R = 32 for at
// most 32 registers, else 64.
uint32_t threads_per_core(const Properties& properties, uint32_t work_registers);
// The counter dump size (section 15 "Performance counters" step 3): (L2 slices + fls(SHADER_PRESENT) + 2) blocks x 64 counters x 4 bytes.
uint64_t counter_dump_bytes(const Properties& properties);

// --- Coherency (section 7 step 8).
struct CoherencyChoice {
  uint32_t protocol = 31;   // reg::kCoherencyAceLite (0), kCoherencyAce (1), kCoherencyNone (31)
  bool warning = false;     // the device tree says dma-coherent but the GPU offers neither protocol
};
CoherencyChoice choose_coherency(bool dma_coherent, uint32_t coherency_features);
// COHERENCY_ENABLE = the protocol, after every reset (the reset returns it to its default). Parts without COHERENCY_REG have no such register and
// are left alone.
void program_coherency(driver::IRegisterSpace& registers, uint32_t protocol, bool has_coherency_reg);

// --- The implementation-specific configuration registers (section 5) and the vendor override, as they are written at every power-on.
struct ConfigOverrides {
  // kbase device-tree properties (section 5): a value that replaces the computed one for that register. Linux has none of them.
  bool has_jm = false, has_shader = false, has_tiler = false, has_mmu = false;
  uint32_t jm = 0, shader = 0, tiler = 0, mmu = 0;
  bool has_idvs_group_size = false;   // `idvs-group-size` (0 to 0x3F); default 0xF
  uint32_t idvs_group_size = 0xF;
  bool amlogic_power_override = false;   // the Amlogic compatibles: PWR_KEY then PWR_OVERRIDE1 = 0x00200FFF
};
struct ConfigValues {
  // JM_CONFIG and SHADER_CONFIG are written (whole) only when non-zero, as Linux does.
  uint32_t jm_config = 0;
  uint32_t shader_config = 0;
  // TILER_CONFIG and L2_MMU_CONFIG are read-modify-write: the bits of the mask take the value.
  uint32_t tiler_mask = 0, tiler_value = 0;
  uint32_t l2_mmu_mask = 0, l2_mmu_value = 0;
  bool power_override = false;
  uint32_t power_override1 = 0x00200FFF;
};
// `coherency`: the protocol chosen above. `idvs_group_size` out of range (above 0x3F) is clamped to 0x3F.
ConfigValues config_values(const Properties& properties, uint32_t coherency, const ConfigOverrides& overrides);
// Writes them (section 7 step 11.1).
void program_config(driver::IRegisterSpace& registers, const ConfigValues& values);

}  // namespace hardware::mali_bifrost
