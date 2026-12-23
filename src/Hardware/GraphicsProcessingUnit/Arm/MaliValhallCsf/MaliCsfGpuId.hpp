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

// Which Mali CSF GPU this is, and what it has (docs/Hardware/Arm/MaliValhallCsf.md sections 1, 5.1, 5.6, 5.8 and 7.1 step 4).
//
//   GpuId id;
//   if (read_gpu_id(gpu, &id) != Status::Ok) ...            // GPU_ID 0 (or all-ones): no power or clock
//   if (power_family(id) == PowerFamily::Unsupported) ...  // only arch 10..14 have a documented register map
//   GpuInfo info;
//   read_gpu_info(gpu, id, &info);                          // every feature register and the PRESENT masks
//   gpu_name(id, info);                                     // "Mali-G610"
//   FirmwareName name; firmware_name(id, &name);            // "arm/mali/arch10.8/mali_csffw.bin"
//
// Pure functions of registers and values; nothing here waits or keeps state.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf/MaliCsfStatus.hpp"
#include "Utility/FixedString.hpp"

namespace hardware::mali_csf {

// GPU_ID decoded. On v10..v14 from the 32-bit register; on v15 the 32-bit arch_major reads 0xF and the fields come from the 64-bit GPU_WIDE_ID at the
// same offset (section 1).
struct GpuId {
  uint32_t raw32 = 0;
  uint64_t raw64 = 0;   // GPU_WIDE_ID; 0 when the 32-bit register is the whole ID
  uint8_t arch_major = 0, arch_minor = 0, arch_rev = 0, prod_major = 0;
  uint8_t ver_major = 0, ver_minor = 0, ver_status = 0;
  bool wide = false;

  // kbase's derived values: every "from architecture x.y.z" rule compares arch_id().
  constexpr uint32_t arch_id() const { return uint32_t{arch_major} << 16 | uint32_t{arch_minor} << 8 | arch_rev; }
  constexpr uint32_t product_id() const { return uint32_t{arch_major} << 24 | uint32_t{arch_minor} << 16 | uint32_t{arch_rev} << 8 | prod_major; }
  // Mesa's model key: (arch_major << 16) | (arch_minor << 8) | prod_major.
  constexpr uint32_t mesa_product_id() const { return uint32_t{arch_major} << 16 | uint32_t{arch_minor} << 8 | prod_major; }
};
constexpr uint32_t arch_id(uint32_t major, uint32_t minor, uint32_t rev) { return major << 16 | minor << 8 | rev; }

// The 32-bit and the 64-bit layout of section 1.
constexpr GpuId decode_gpu_id(uint32_t value) {
  GpuId id;
  id.raw32 = value;
  id.arch_major = static_cast<uint8_t>(value >> 28);
  id.arch_minor = static_cast<uint8_t>((value >> 24) & 0xF);
  id.arch_rev = static_cast<uint8_t>((value >> 20) & 0xF);
  id.prod_major = static_cast<uint8_t>((value >> 16) & 0xF);
  id.ver_major = static_cast<uint8_t>((value >> 12) & 0xF);
  id.ver_minor = static_cast<uint8_t>((value >> 4) & 0xFF);
  id.ver_status = static_cast<uint8_t>(value & 0xF);
  return id;
}
constexpr GpuId decode_gpu_wide_id(uint32_t value32, uint64_t value) {
  GpuId id;
  id.raw32 = value32;
  id.raw64 = value;
  id.wide = true;
  id.arch_major = static_cast<uint8_t>(value >> 56);
  id.arch_minor = static_cast<uint8_t>(value >> 48);
  id.arch_rev = static_cast<uint8_t>(value >> 40);
  id.prod_major = static_cast<uint8_t>(value >> 32);
  id.ver_major = static_cast<uint8_t>(value >> 16);
  id.ver_minor = static_cast<uint8_t>(value >> 8);
  id.ver_status = static_cast<uint8_t>(value);
  return id;
}
inline constexpr uint32_t kGpuIdCompatibilityArch = 0xF;   // GPU_ID[31:28] on v15: read GPU_WIDE_ID

// Reads GPU_ID (and on v15 GPU_WIDE_ID with one 64-bit access). NotResponding for 0 (panthor's probe failure) and for all-ones (a block without power
// reads all-ones on these SoCs' buses; the unit's decision, the document names only 0).
[[nodiscard]] Status read_gpu_id(driver::IRegisterSpace& gpu, GpuId* out);

// Which power and reset operations the GPU uses (7.1 step 3).
enum class PowerFamily : uint8_t { GpuControl, PwrControl, Unsupported };
constexpr PowerFamily power_family(const GpuId& id) {
  return id.arch_major >= 10 && id.arch_major <= 13 ? PowerFamily::GpuControl : id.arch_major == 14 ? PowerFamily::PwrControl : PowerFamily::Unsupported;
}

// Everything 7.1 step 4 reads, raw, plus the decoded fields the unit uses.
struct GpuInfo {
  uint32_t csf_id = 0, revidr = 0, core_features = 0, l2_features = 0, tiler_features = 0, mem_features = 0, mmu_features = 0;
  uint32_t thread_features = 0, thread_max_threads = 0, thread_max_workgroup_size = 0, thread_max_barrier_size = 0, thread_tls_alloc = 0;
  uint32_t coherency_features = 0, texture_features[4] = {}, as_present = 0, prfcnt_features = 0;
  uint64_t gpu_features = 0;
  uint64_t shader_present = 0, tiler_present = 0, l2_present = 0;
  bool shader_present_overridden = false;   // the devicetree's nvmem `shader-present` replaced SHADER_PRESENT

  uint32_t va_bits() const { return mmu_features & 0xFF; }
  uint32_t pa_bits() const { return (mmu_features >> 8) & 0xFF; }
  uint32_t l2_line_bytes() const { return 1u << (l2_features & 0x1F); }
  uint32_t l2_slices() const { return ((mem_features >> 8) & 0xF) + 1; }
  uint32_t shader_core_count() const { return static_cast<uint32_t>(__builtin_popcountll(shader_present)); }
  uint32_t core_variant() const { return core_features & 0xFF; }
  bool ray_intersection() const { return (gpu_features & (uint64_t{1} << 2)) != 0; }
  bool ray_traversal() const { return (gpu_features & (uint64_t{1} << 5)) != 0; }
  bool cross_stream_sync() const { return (gpu_features & (uint64_t{1} << 3)) != 0; }
  bool neural_engine() const { return (gpu_features & (uint64_t{1} << 4)) != 0; }
  bool ace_lite() const { return (coherency_features & 1u) != 0; }
  uint32_t tiler_bin_bytes_log2() const { return tiler_features & 0x3F; }
  uint32_t tiler_max_levels() const { return (tiler_features >> 8) & 0xF; }
  uint32_t thread_max_registers() const { return thread_features & 0x3FFFFF; }
  uint32_t thread_max_task_queue() const { return thread_features >> 24; }
  // PRFCNT_FEATURES[7:0] * 256 where the register exists (11.x.7 on), else 256 (64 values of 4 bytes) (5.1, 10.12).
  uint32_t counter_block_bytes() const { return (prfcnt_features & 0xFF) ? (prfcnt_features & 0xFF) * 256u : 256u; }
};

// Reads every register of 7.1 step 4 for a supported GPU (arch 10..14): the PRESENT masks from GPU_CONTROL on v10..v13 and from PWR_CONTROL on v14,
// CORE_FEATURES from v10.10 on (kbase does not map it on v10.8), GPU_FEATURES from v11 on (0 on v10, where its value is not used), PRFCNT_FEATURES from
// 11.x.7 on. `shader_present_override` (the nvmem cell; 0: none) replaces SHADER_PRESENT. Unsupported for other architectures.
[[nodiscard]] Status read_gpu_info(driver::IRegisterSpace& gpu, const GpuId& id, uint64_t shader_present_override, GpuInfo* out);

// The marketing name (section 1, panthor's table with the core-count and RAY_INTERSECTION rules); "Mali-unknown" if not listed. v15 names come from the
// unmerged RFC.
const char* gpu_name(const GpuId& id, const GpuInfo& info);
// kbase's product codename by (arch_major, prod_major): "LODX" for the G610; nullptr if not listed.
const char* gpu_codename(const GpuId& id);

// Mesa's per-model constants (section 1).
struct ModelConstants {
  const char* name;
  uint32_t colour_tile_buffer_bytes, z_tile_buffer_bytes;
  uint8_t pixel_rate, texel_rate, fma_rate;   // per clock per core
};
// The Mesa row for this GPU (Immortalis rows are tried first); nullptr when Mesa has none (G510, G620, G625).
const ModelConstants* model_constants(const GpuId& id, const GpuInfo& info);

// `arm/mali/arch<major>.<minor>/mali_csffw.bin` (8.1).
using FirmwareName = FixedString<48>;
[[nodiscard]] bool firmware_name(const GpuId& id, FirmwareName* out);

// The number of doorbell pages the MMIO window holds (5.6): (window - 0x80000) / 0x10000; 0 when it is below 1 or above 64 (the window is unusable).
constexpr uint32_t doorbell_count(uint64_t window_bytes) {
  if (window_bytes <= 0x80000) return 0;
  const uint64_t count = (window_bytes - 0x80000) / 0x10000;
  return count >= 1 && count <= 64 ? static_cast<uint32_t>(count) : 0;
}

// The coherency protocol COHERENCY_ENABLE takes (7.1 step 7): 0 ACE-Lite when the devicetree says `dma-coherent` (the GPU must support ACE-Lite, else
// the GPU cannot be used), 31 none otherwise. ACE (1) is never chosen on CSF parts.
inline constexpr uint32_t kCoherencyAceLite = 0, kCoherencyAce = 1, kCoherencyNone = 31;
[[nodiscard]] constexpr bool choose_coherency(bool dma_coherent, uint32_t coherency_features, uint32_t* protocol) {
  if (!dma_coherent) {
    *protocol = kCoherencyNone;
    return true;
  }
  if ((coherency_features & 1u) == 0) [[unlikely]] return false;
  *protocol = kCoherencyAceLite;
  return true;
}

}  // namespace hardware::mali_csf
