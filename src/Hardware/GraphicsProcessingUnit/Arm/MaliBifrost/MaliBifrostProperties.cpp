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

#include "Hardware/GraphicsProcessingUnit/Arm/MaliBifrost/MaliBifrostProperties.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliBifrost/MaliBifrostRegisters.hpp"

namespace hardware::mali_bifrost {

namespace {

uint64_t read_pair(driver::IRegisterSpace& registers, uint32_t low) { return registers.read64_split(low); }

// 1 << n for a field that came from the hardware: a shift of 32 or more would be undefined, so it saturates at the top bit.
uint32_t power_of_two32(uint32_t n) { return n < 32 ? 1u << n : 0x80000000u; }
uint64_t power_of_two64(uint32_t n) { return n < 64 ? uint64_t{1} << n : uint64_t{1} << 63; }

uint32_t fls64(uint64_t value) { return value ? 64u - static_cast<uint32_t>(__builtin_clzll(value)) : 0u; }

}  // namespace

void read_raw_features(driver::IRegisterSpace& registers, bool has_coherency_reg, RawFeatures* out) {
  RawFeatures& r = *out;
  r = RawFeatures();
  r.gpu_id = registers.read32(reg::kGpuId);
  r.l2_features = registers.read32(reg::kL2Features);
  r.core_features = registers.read32(reg::kCoreFeatures);
  r.tiler_features = registers.read32(reg::kTilerFeatures);
  r.mem_features = registers.read32(reg::kMemFeatures);
  r.mmu_features = registers.read32(reg::kMmuFeatures);
  r.thread_max_threads = registers.read32(reg::kThreadMaxThreads);
  r.thread_max_workgroup_size = registers.read32(reg::kThreadMaxWorkgroupSize);
  r.thread_max_barrier_size = registers.read32(reg::kThreadMaxBarrierSize);
  r.thread_features = registers.read32(reg::kThreadFeatures);
  for (uint32_t n = 0; n < reg::kTextureFeaturesCount; ++n) r.texture_features[n] = registers.read32(reg::texture_features(n));
  r.afbc_features = registers.read32(reg::kAfbcFeatures);
  r.js_present = registers.read32(reg::kJsPresent);
  const uint32_t slots = static_cast<uint32_t>(__builtin_popcount(r.js_present));
  for (uint32_t n = 0; n < slots && n < reg::kJsFeaturesCount; ++n) r.js_features[n] = registers.read32(reg::js_features(n));
  r.as_present = registers.read32(reg::kAsPresent);
  r.shader_present = read_pair(registers, reg::kShaderPresentLo);
  r.tiler_present = read_pair(registers, reg::kTilerPresentLo);
  r.l2_present = read_pair(registers, reg::kL2PresentLo);
  r.stack_present = read_pair(registers, reg::kStackPresentLo);
  r.thread_tls_alloc = registers.read32(reg::kThreadTlsAlloc);
  r.coherency_features = has_coherency_reg ? registers.read32(reg::kCoherencyFeatures) : reg::kCoherencyFeatureAceLite;
}

const char* properties_error_name(PropertiesError error) {
  switch (error) {
    case PropertiesError::None: return "ok";
    case PropertiesError::NotBifrost: return "not a Bifrost GPU";
    case PropertiesError::NoShaderCores: return "no shader cores present";
    case PropertiesError::NoAddressSpace: return "no MMU address space present";
    case PropertiesError::NoJobSlot: return "job slots 0 and 1 not both present";
    case PropertiesError::NoTiler: return "no tiler present";
    case PropertiesError::NoL2: return "no L2 cache present";
  }
  return "unknown";
}

PropertiesError decode_properties(const RawFeatures& raw, Reading reading, Properties* out) {
  Properties& p = *out;
  p = Properties();
  p.raw = raw;
  p.id = identify(decode_gpu_id(raw.gpu_id), reading);
  if (!p.id.model) [[unlikely]] return PropertiesError::NotBifrost;
  const bool v6 = p.id.arch_major == 6;

  p.l2_line_bytes = power_of_two32(raw.l2_features & 0xFF);
  p.l2_bytes = power_of_two64((raw.l2_features >> 16) & 0xFF);
  p.bus_width_bits = power_of_two32((raw.l2_features >> 24) & 0xF);
  p.tiler_bin_bytes = power_of_two32(raw.tiler_features & 0x1F);
  p.tiler_max_levels = (raw.tiler_features >> 8) & 0xF;
  p.l2_slices = ((raw.mem_features >> 8) & 0xF) + 1;
  p.core_groups_coherent = (raw.mem_features & 1) != 0;
  p.va_bits = raw.mmu_features & 0xFF;
  p.pa_bits = (raw.mmu_features >> 8) & 0xFF;

  p.max_threads = raw.thread_max_threads ? raw.thread_max_threads : (v6 ? 384u : 768u);
  p.max_workgroup_size = raw.thread_max_workgroup_size ? raw.thread_max_workgroup_size : p.max_threads;
  p.max_barrier_size = raw.thread_max_barrier_size;
  const uint32_t registers = reg::kThreadFeaturesMaxRegisters.take(raw.thread_features);
  p.registers_per_core = registers ? registers : p.max_threads * (v6 ? 64u : 32u);
  const uint32_t tasks = reg::kThreadFeaturesMaxTasks.take(raw.thread_features);
  p.max_tasks_per_core = tasks ? tasks : 1u;
  p.tls_instances_per_core = raw.thread_tls_alloc ? raw.thread_tls_alloc : p.max_threads;
  p.execution_engines = p.id.model->product == Product::G52 || p.id.model->product == Product::G52R1 ? (raw.core_features & 0xF) : 0u;

  // Bifrost has at most 32 shader cores, and only the low word is used (section 3); every part has a single core group, so the mask is
  // SHADER_PRESENT (section 7 step 11.2).
  p.core_mask = static_cast<uint32_t>(raw.shader_present);
  p.core_count = static_cast<uint32_t>(__builtin_popcount(p.core_mask));
  p.core_id_range = fls64(p.core_mask);
  p.address_space_count = static_cast<uint32_t>(__builtin_popcount(raw.as_present & 0xFFFF));
  p.job_slot_count = static_cast<uint32_t>(__builtin_popcount(raw.js_present & 0xFFFF));
  p.afbc = raw.afbc_features == 0;

  if (p.core_mask == 0) [[unlikely]] return PropertiesError::NoShaderCores;
  if ((raw.as_present & 0xFFFF) == 0) [[unlikely]] return PropertiesError::NoAddressSpace;
  if ((raw.js_present & 3) != 3) [[unlikely]] return PropertiesError::NoJobSlot;   // slot 0 fragment, slot 1 everything else
  if ((raw.tiler_present & 0xFFFFFFFF) == 0) [[unlikely]] return PropertiesError::NoTiler;
  if ((raw.l2_present & 0xFFFFFFFF) == 0) [[unlikely]] return PropertiesError::NoL2;
  return PropertiesError::None;
}

uint32_t threads_per_core(const Properties& properties, uint32_t work_registers) {
  const uint32_t per_thread = work_registers <= 32 ? 32u : 64u;
  const uint32_t by_registers = properties.registers_per_core / per_thread;
  return properties.max_threads < by_registers ? properties.max_threads : by_registers;
}

uint64_t counter_dump_bytes(const Properties& properties) {
  const uint64_t blocks = uint64_t{properties.l2_slices} + fls64(properties.core_mask) + 2;
  return blocks * 64 * 4;
}

CoherencyChoice choose_coherency(bool dma_coherent, uint32_t coherency_features) {
  CoherencyChoice choice;
  if (!dma_coherent) return choice;   // NONE
  if (coherency_features & reg::kCoherencyFeatureAce) {
    choice.protocol = reg::kCoherencyAce;
  } else if (coherency_features & reg::kCoherencyFeatureAceLite) {
    choice.protocol = reg::kCoherencyAceLite;
  } else {
    choice.warning = true;   // NONE, with a warning
  }
  return choice;
}

void program_coherency(driver::IRegisterSpace& registers, uint32_t protocol, bool has_coherency_reg) {
  if (has_coherency_reg) registers.write32(reg::kCoherencyEnable, protocol);
}

ConfigValues config_values(const Properties& properties, uint32_t coherency, const ConfigOverrides& overrides) {
  ConfigValues v;
  const Model& m = *properties.id.model;
  const uint32_t features = properties.id.features;
  // JM_CONFIG: G71 whose COHERENCY_FEATURES reads ACE only gets ACE-Lite and ACE force-advertised (Linux's value, 0xC: see the open gap); the IDVS group
  // size on parts with that feature.
  if (m.product == Product::G71 && properties.raw.coherency_features == reg::kCoherencyFeatureAce)
    v.jm_config |= (reg::kCoherencyFeatureAceLite | reg::kCoherencyFeatureAce) << reg::kJmConfigForceCoherencyFeaturesShift;
  if (has(features, Feature::IdvsGroupSize)) {
    const uint32_t group = overrides.has_idvs_group_size ? (overrides.idvs_group_size > 0x3F ? 0x3Fu : overrides.idvs_group_size) : 0xFu;
    v.jm_config |= reg::kJmConfigIdvsGroupSize.place(group);
  }
  if (overrides.has_jm) v.jm_config = overrides.jm;
  // SHADER_CONFIG: TLS hashing.
  if (has(features, Feature::TlsHashing)) v.shader_config |= reg::kShaderConfigTlsHashEnable;
  if (overrides.has_shader) v.shader_config = overrides.shader;
  // TILER_CONFIG: the clock-gate override for T76X_3953.
  if (has(properties.id.issues, Issue::T76x3953)) {
    v.tiler_mask = reg::kTilerConfigClockGateOverride;
    v.tiler_value = reg::kTilerConfigClockGateOverride;
  }
  if (overrides.has_tiler) {
    v.tiler_mask = 0xFFFFFFFFu;
    v.tiler_value = overrides.tiler;
  }
  // L2_MMU_CONFIG: the read and write limits at "no limit" (0) in the product's field positions, and ALLOW_SNOOP_DISPARITY under ACE (kbase).
  if (has(features, Feature::ThreeBitExtRwL2MmuConfig)) {
    v.l2_mmu_mask = reg::kL2MmuConfigLimitExternalReads3bit.mask() | reg::kL2MmuConfigLimitExternalWrites3bit.mask();
  } else {
    v.l2_mmu_mask = reg::kL2MmuConfigLimitExternalReads2bit.mask() | reg::kL2MmuConfigLimitExternalWrites2bit.mask();
  }
  v.l2_mmu_value = 0;
  if (coherency == reg::kCoherencyAce) {
    v.l2_mmu_mask |= reg::kL2MmuConfigAllowSnoopDisparity;
    v.l2_mmu_value |= reg::kL2MmuConfigAllowSnoopDisparity;
  }
  if (overrides.has_mmu) {
    v.l2_mmu_mask = 0xFFFFFFFFu;
    v.l2_mmu_value = overrides.mmu;
  }
  v.power_override = overrides.amlogic_power_override;
  return v;
}

void program_config(driver::IRegisterSpace& registers, const ConfigValues& values) {
  if (values.jm_config != 0) registers.write32(reg::kJmConfig, values.jm_config);
  if (values.shader_config != 0) registers.write32(reg::kShaderConfig, values.shader_config);
  if (values.tiler_mask != 0) (void)registers.update32(reg::kTilerConfig, values.tiler_mask, values.tiler_value);
  if (values.l2_mmu_mask != 0) (void)registers.update32(reg::kL2MmuConfig, values.l2_mmu_mask, values.l2_mmu_value);
  if (values.power_override) {
    registers.write32(reg::kPwrKey, reg::kPwrKeyUnlock);
    registers.write32(reg::kPwrOverride1, values.power_override1);
  }
}

}  // namespace hardware::mali_bifrost
