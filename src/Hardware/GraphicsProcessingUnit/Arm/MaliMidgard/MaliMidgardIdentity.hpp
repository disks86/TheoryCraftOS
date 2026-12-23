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

// Which Midgard part this is, and what follows from that (docs/Hardware/Arm/MaliMidgard.md sections 1, 5.1, 15.1 and 16): GPU_ID decoding, the
// product table, the issue (erratum) set of the exact revision, the feature flags, and the decoding of the feature registers the driver reads at
// bring-up. Pure functions over the generated tables (MaliMidgardTables.hpp); nothing here touches the device.
//
// Errata selection (1.2): Arm's kbase revision table is matched first, on the whole 32-bit GPU_ID; a revision it does not list falls back to the
// mainline rule (an exact GPU_ID[15:0] entry of the model's list wins at once, otherwise the last entry equal to GPU_ID[15:0] with the status
// nibble cleared; entries stored with a status match only exactly), and with no entry either only the model's base set applies. Issue 9435
// (common to every Midgard part) is always in the set.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Arm/MaliMidgard/MaliMidgardIssues.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliMidgard/MaliMidgardTables.hpp"

namespace hardware::mali_midgard {

inline constexpr uint16_t kLegacyT600ProductId = 0x6956;   // what a T600/T604 reports; handled as 0x0600

// GPU_ID split into its fields (MaliMidgard.md 1.2).
struct GpuIdFields {
  uint16_t reported_product = 0;   // GPU_ID[31:16] as read
  uint8_t major = 0;               // [15:12] rN
  uint8_t minor = 0;               // [11:4]  pN
  uint8_t status = 0;              // [3:0]
  uint16_t revision() const { return static_cast<uint16_t>((major << 12) | (minor << 4) | status); }
};
constexpr GpuIdFields split_gpu_id(uint32_t gpu_id) {
  GpuIdFields f;
  f.reported_product = static_cast<uint16_t>(gpu_id >> 16);
  f.major = static_cast<uint8_t>((gpu_id >> 12) & 0xF);
  f.minor = static_cast<uint8_t>((gpu_id >> 4) & 0xFF);
  f.status = static_cast<uint8_t>(gpu_id & 0xF);
  return f;
}

// The product table row of a reported product id, or nullptr when it is not a Midgard part (the 0x6956 legacy id is the T600; an id with a bit
// of 0xF000 set is compared on its 0xF00F bits only, which no Midgard row has, so it never matches).
[[nodiscard]] const tables::ProductInfo* find_product(uint16_t reported_product);
// The row whose devicetree compatible is `compatible` ("arm,mali-t860"), or nullptr.
[[nodiscard]] const tables::ProductInfo* find_product_by_compatible(const char* compatible, uint32_t length);

// Where the issue set came from.
enum class ErrataSource : uint8_t {
  kKbaseExact,      // the whole GPU_ID is in Arm's revision table
  kMainlineExact,   // GPU_ID[15:0] equals a mainline entry
  kMainlineStatus,  // GPU_ID[15:0] with the status cleared equals a mainline entry
  kBaseOnly,        // no revision entry matched: the model's base set
};

struct Identity {
  const tables::ProductInfo* product = nullptr;
  uint32_t gpu_id = 0;
  GpuIdFields fields;
  IssueSet issues;
  ErrataSource errata_source = ErrataSource::kBaseOnly;
  const char* revision_label = nullptr;   // Arm's name of the revision ("T760 r0p1 status 9") when the kbase table matched, else nullptr

  uint16_t product_id() const { return product ? product->product : 0; }
  uint8_t architecture() const { return product ? product->architecture : 0; }
  bool v4() const { return architecture() == 4; }
  bool v5() const { return architecture() == 5; }
  bool has(Issue issue) const { return issues.has(issue); }
  bool has(Feature feature) const { return product && ((product->features >> static_cast<uint32_t>(feature)) & 1) != 0; }
  // The most samples per pixel to offer: the product's limit, 8 on a T760 before r1p0 (16x MSAA is broken there, 1.1 and 16).
  uint8_t max_samples() const;
  // Section 1.3 / 16: job-chain disambiguation (v5): two chains queued per slot and the flag-matched stop commands 4 to 7.
  bool job_chain_disambiguation() const { return has(Feature::kJobchainDisambiguation); }
};

// Fills `out` for a GPU_ID read from the device. False (and `out` untouched) when the product id is not a Midgard part: refuse to bind.
[[nodiscard]] bool identify(uint32_t gpu_id, Identity* out);

// --- Exception codes (Registers companion, "Exception codes").
// The table row of a code, or nullptr for a code the table does not name (an MMU fault of a listed class at another level is named by its class
// row: use mmu_fault_class()).
[[nodiscard]] const tables::ExceptionInfo* find_exception(uint8_t code);
// A name for any code: the table's, the MMU class's for 0xC0 to 0xEF, or "UNKNOWN_EXCEPTION".
const char* exception_name(uint8_t code);
// Codes up to 0x3F are status values, 0x40 and above faults (10.4).
constexpr bool exception_is_fault(uint8_t code) { return code >= 0x40; }
// A translation fault, the one class a heap may grow on ((type AND 0xF8) == 0xC0, 9.5).
constexpr bool exception_is_translation_fault(uint8_t code) { return (code & 0xF8) == 0xC0; }
// The MMU subclass of a fault code 0xC0 to 0xEF (Registers companion: bits [5:3]) and the table level in bits [2:0] (only 0 to 3 are levels).
enum class MmuFaultClass : uint8_t { kTranslation, kPermission, kTranstabBus, kAccessFlag, kAddressSize, kMemoryAttributes, kOther, kNotMmu };
constexpr MmuFaultClass mmu_fault_class(uint8_t code) {
  if (code < 0xC0 || code > 0xEF) return MmuFaultClass::kNotMmu;
  const uint32_t sub = (code >> 3) & 7;
  return sub <= 5 ? static_cast<MmuFaultClass>(sub) : MmuFaultClass::kOther;
}

// --- Feature registers (5.1), as read at bring-up in the order of section 7 step 4.
struct FeatureRegisters {
  uint32_t l2_features = 0, core_features = 0, tiler_features = 0, mem_features = 0, mmu_features = 0;
  uint32_t thread_features = 0, thread_max_threads = 0, thread_max_workgroup_size = 0, thread_max_barrier_size = 0;
  uint32_t texture_features[4] = {};   // [3] is read (section 7 lists it) but has no meaning on Midgard (5.1)
  uint32_t as_present = 0, js_present = 0;
  uint32_t js_features[16] = {};       // only present slots are read
  uint64_t shader_present = 0, tiler_present = 0, l2_present = 0;
  uint32_t gpu_id = 0;
};

// What the driver derives from them. Shift values that would not fit a 64-bit quantity are kept as the log2 only.
struct Features {
  // L2_FEATURES (kbase layout).
  uint8_t l2_line_log2 = 0, l2_associativity = 0, l2_size_log2 = 0, l2_bus_width_log2 = 0;
  // TILER_FEATURES.
  uint8_t tiler_bin_log2 = 0;          // [5:0] (kbase)
  uint8_t tiler_max_levels = 0;        // [11:8]; 8 when the field reads 0 (the default the companion names)
  // MEM_FEATURES.
  bool groups_l2_coherent = false;     // bit 0
  uint8_t l2_slices = 1;               // [11:8] + 1
  // MMU_FEATURES.
  uint8_t va_bits = 0, pa_bits = 0;
  // THREAD_* with kbase's defaults for a zero field.
  uint32_t max_threads = 256, max_workgroup_size = 256, max_barrier_size = 256;
  uint32_t registers_per_core = 1024, max_tasks_per_core = 4, thread_group_split = 10;
  uint8_t implementation_technology = 0;   // 1 silicon, 2 FPGA, 3 software model
  uint32_t texture_features[3] = {};
  uint32_t as_present = 0, js_present = 0;
  uint32_t js_features[16] = {};
  uint64_t shader_present = 0, tiler_present = 0, l2_present = 0;
  uint32_t core_count = 0;             // popcount(SHADER_PRESENT)
  uint32_t core_id_range = 0;          // highest set bit of SHADER_PRESENT + 1
  uint32_t core_groups = 0;            // popcount(L2_PRESENT)

  // Bit n of register k: Format enum value 32k + n can be sampled (5.1). Values above 95 are not covered: false.
  bool texture_format_supported(uint32_t format) const { return format < 96 && ((texture_features[format >> 5] >> (format & 31)) & 1) != 0; }
  // JSn_FEATURES bit t: slot n accepts job type t.
  bool slot_accepts(uint32_t slot, uint32_t job_type) const {
    return slot < 16 && job_type < 32 && ((js_present >> slot) & 1) != 0 && ((js_features[slot] >> job_type) & 1) != 0;
  }
  // Threads that fit on a core for a shader using `work_registers` registers (rounded up to 4, 8 or 16; 5.1).
  uint32_t threads_per_core(uint32_t work_registers) const;
};
[[nodiscard]] Features decode_features(const FeatureRegisters& registers);

// --- Core groups (15.1).
// The cores the driver powers and gives jobs, with panfrost's rule: every core with one core group, the cores below the second L2_PRESENT bit
// otherwise. `l2_mask` gets the L2 slices to power (the same mask ANDed with L2_PRESENT).
uint64_t usable_core_mask(uint64_t shader_present, uint64_t l2_present, uint64_t* l2_mask);
// kbase's core group n: the shader cores whose bits lie from L2_PRESENT bit n (inclusive) to the next L2_PRESENT bit (exclusive), the last group
// taking every remaining core. 0 for a group that does not exist.
uint64_t core_group_mask(uint64_t shader_present, uint64_t l2_present, uint32_t group);
// kbase's coherent group n: the core group when MEM_FEATURES bit 0 is set, otherwise the n-th present shader core alone.
uint64_t coherent_group_mask(const Features& features, uint32_t group);
uint32_t coherent_group_count(const Features& features);

}  // namespace hardware::mali_midgard
