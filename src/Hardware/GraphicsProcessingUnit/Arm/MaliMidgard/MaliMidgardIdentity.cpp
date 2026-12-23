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

#include "Hardware/GraphicsProcessingUnit/Arm/MaliMidgard/MaliMidgardIdentity.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliIsa/MaliIsaBits.hpp"

namespace hardware::mali_midgard {

namespace {

using mali_isa::bits::popcount;

// Index of the highest set bit + 1 (0 for 0).
constexpr uint32_t fls64(uint64_t v) { return v == 0 ? 0 : 64 - static_cast<uint32_t>(__builtin_clzll(v)); }

bool same_text(const char* a, const char* b, uint32_t b_length) {
  uint32_t i = 0;
  for (; i < b_length; ++i)
    if (a[i] == '\0' || a[i] != b[i]) return false;
  return a[i] == '\0';
}

}  // namespace

const tables::ProductInfo* find_product(uint16_t reported_product) {
  if (reported_product == kLegacyT600ProductId) reported_product = 0x0600;
  const bool new_format = (reported_product & 0xF000) != 0;
  for (const tables::ProductInfo& p : tables::kProducts) {
    // (Section 1.2: a Bifrost-format id is compared on its 0xF00F bits against rows of the same format; every Midgard row has [15:12] = 0.)
    if (new_format) {
      if ((p.product & 0xF000) != 0 && (p.product & 0xF00F) == (reported_product & 0xF00F)) return &p;
      continue;
    }
    if (p.product == reported_product) return &p;
  }
  return nullptr;
}

const tables::ProductInfo* find_product_by_compatible(const char* compatible, uint32_t length) {
  if (!compatible) [[unlikely]] return nullptr;
  for (const tables::ProductInfo& p : tables::kProducts)
    for (uint32_t i = 0; i < p.compatible_count && i < 2; ++i)
      if (same_text(p.compatible[i], compatible, length)) return &p;
  return nullptr;
}

uint8_t Identity::max_samples() const {
  if (!product) return 1;
  if (product->product == 0x0750 && fields.major == 0) return product->max_msaa < 8 ? product->max_msaa : 8;
  return product->max_msaa;
}

bool identify(uint32_t gpu_id, Identity* out) {
  const GpuIdFields fields = split_gpu_id(gpu_id);
  const tables::ProductInfo* product = find_product(fields.reported_product);
  if (!product || !out) [[unlikely]] return false;
  Identity id;
  id.product = product;
  id.gpu_id = gpu_id;
  id.fields = fields;
  id.issues.add(Issue::kI9435);
  // 1. Arm's table, on the whole GPU_ID.
  for (const tables::RevisionInfo& r : tables::kRevisions) {
    if (r.gpu_id != gpu_id) continue;
    id.issues.add(r.issues);
    id.errata_source = ErrataSource::kKbaseExact;
    id.revision_label = r.label;
    *out = id;
    return true;
  }
  // 2. The mainline rule on GPU_ID[15:0]: the model's base set, then at most one revision set.
  for (const tables::MainlineBase& b : tables::kMainlineBases)
    if (b.product == product->product) id.issues.add(b.issues);
  const uint16_t revision = fields.revision();
  const uint16_t cleared = static_cast<uint16_t>(revision & ~0xFu);
  const tables::MainlineRevision* chosen = nullptr;
  for (const tables::MainlineRevision& r : tables::kMainlineRevisions) {
    if (r.product != product->product) continue;
    if (r.stored == revision) {
      chosen = &r;
      id.errata_source = ErrataSource::kMainlineExact;
      break;
    }
    // (An entry stored with a status nibble can only match exactly: its stored value never equals a cleared revision.)
    if (!r.exact_only && r.stored == cleared) {
      chosen = &r;
      id.errata_source = ErrataSource::kMainlineStatus;
    }
  }
  if (chosen) id.issues.add(chosen->issues);
  *out = id;
  return true;
}

const tables::ExceptionInfo* find_exception(uint8_t code) {
  for (const tables::ExceptionInfo& e : tables::kExceptions)
    if (e.code == code) return &e;
  return nullptr;
}

const char* exception_name(uint8_t code) {
  if (const tables::ExceptionInfo* e = find_exception(code)) return e->name;
  switch (mmu_fault_class(code)) {
    case MmuFaultClass::kTranslation: return "TRANSLATION_FAULT";
    case MmuFaultClass::kPermission: return "PERMISSION_FAULT";
    case MmuFaultClass::kTranstabBus: return "TRANSTAB_BUS_FAULT";
    case MmuFaultClass::kAccessFlag: return "ACCESS_FLAG";
    case MmuFaultClass::kAddressSize: return "ADDRESS_SIZE_FAULT";
    case MmuFaultClass::kMemoryAttributes: return "MEMORY_ATTRIBUTES_FAULT";
    case MmuFaultClass::kOther:
    case MmuFaultClass::kNotMmu: break;
  }
  return "UNKNOWN_EXCEPTION";
}

uint32_t Features::threads_per_core(uint32_t work_registers) const {
  uint32_t rounded = 4;
  while (rounded < work_registers && rounded < 16) rounded <<= 1;
  const uint32_t by_registers = registers_per_core / rounded;
  return by_registers < max_threads ? by_registers : max_threads;
}

Features decode_features(const FeatureRegisters& r) {
  Features f;
  f.l2_line_log2 = static_cast<uint8_t>(r.l2_features & 0xFF);
  f.l2_associativity = static_cast<uint8_t>((r.l2_features >> 8) & 0xFF);
  f.l2_size_log2 = static_cast<uint8_t>((r.l2_features >> 16) & 0xFF);
  f.l2_bus_width_log2 = static_cast<uint8_t>(r.l2_features >> 24);
  f.tiler_bin_log2 = static_cast<uint8_t>(r.tiler_features & 0x3F);
  const uint8_t levels = static_cast<uint8_t>((r.tiler_features >> 8) & 0xF);
  f.tiler_max_levels = levels ? levels : 8;
  f.groups_l2_coherent = (r.mem_features & 1) != 0;
  f.l2_slices = static_cast<uint8_t>(((r.mem_features >> 8) & 0xF) + 1);
  f.va_bits = static_cast<uint8_t>(r.mmu_features & 0xFF);
  f.pa_bits = static_cast<uint8_t>((r.mmu_features >> 8) & 0xFF);
  f.max_threads = r.thread_max_threads ? r.thread_max_threads : 256;
  f.max_workgroup_size = r.thread_max_workgroup_size ? r.thread_max_workgroup_size : f.max_threads;
  f.max_barrier_size = r.thread_max_barrier_size ? r.thread_max_barrier_size : 256;
  const uint32_t registers = r.thread_features & 0xFFFF, tasks = (r.thread_features >> 16) & 0xFF, split = (r.thread_features >> 24) & 0x3F;
  f.registers_per_core = registers ? registers : 1024;
  f.max_tasks_per_core = tasks ? tasks : 4;
  f.thread_group_split = split ? split : 10;
  f.implementation_technology = static_cast<uint8_t>(r.thread_features >> 30);
  for (uint32_t i = 0; i < 3; ++i) f.texture_features[i] = r.texture_features[i];
  f.as_present = r.as_present;
  f.js_present = r.js_present;
  for (uint32_t i = 0; i < 16; ++i) f.js_features[i] = ((r.js_present >> i) & 1) ? r.js_features[i] : 0;
  f.shader_present = r.shader_present;
  f.tiler_present = r.tiler_present;
  f.l2_present = r.l2_present;
  f.core_count = popcount(r.shader_present);
  f.core_id_range = fls64(r.shader_present);
  f.core_groups = popcount(r.l2_present);
  return f;
}

uint64_t usable_core_mask(uint64_t shader_present, uint64_t l2_present, uint64_t* l2_mask) {
  uint64_t mask = ~uint64_t{0};
  if (popcount(l2_present) > 1) mask = ~(l2_present - 1) & (l2_present - 2);   // the cores below the second L2 bit (15.1)
  if (l2_mask) *l2_mask = l2_present & mask;
  return shader_present & mask;
}

uint64_t core_group_mask(uint64_t shader_present, uint64_t l2_present, uint32_t group) {
  uint64_t remaining = l2_present;
  for (uint32_t n = 0; remaining != 0; ++n) {
    const uint64_t start = remaining & (0 - remaining);   // this group's first bit
    remaining &= remaining - 1;
    if (n != group) continue;
    const uint64_t next = remaining & (0 - remaining);    // the next group's first bit, 0 for the last group
    const uint64_t from = ~(start - 1);                   // bits at or above `start`
    const uint64_t below_next = next ? next - 1 : ~uint64_t{0};
    return shader_present & from & below_next;
  }
  return 0;
}

uint32_t coherent_group_count(const Features& features) {
  return features.groups_l2_coherent ? features.core_groups : features.core_count;
}

uint64_t coherent_group_mask(const Features& features, uint32_t group) {
  if (features.groups_l2_coherent) return core_group_mask(features.shader_present, features.l2_present, group);
  uint64_t cores = features.shader_present;
  for (uint32_t n = 0; cores != 0; ++n) {
    const uint64_t core = cores & (0 - cores);
    if (n == group) return core;
    cores &= cores - 1;
  }
  return 0;
}

}  // namespace hardware::mali_midgard
