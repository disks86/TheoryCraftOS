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

#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallJm/MaliValhallJmModel.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallJm/MaliValhallJmRegisters.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::mali_valhall_jm {

namespace {

constexpr FeatureSet kV9Features = feature_bit(Feature::JobchainDisambiguation) | feature_bit(Feature::PwronDuringPwroffTrans) |
                                   feature_bit(Feature::Xaffinity) | feature_bit(Feature::FlushReduction) | feature_bit(Feature::ProtectedMode) |
                                   feature_bit(Feature::ProtectedDebugMode) | feature_bit(Feature::CoherencyReg) | feature_bit(Feature::Aarch64Mmu) |
                                   feature_bit(Feature::IdvsGroupSize) | feature_bit(Feature::CleanOnlySafe) |
                                   feature_bit(Feature::FlushInvShaderOther);
constexpr FeatureSet kV92Features = kV9Features | feature_bit(Feature::L2Config);

// Section 1 and 16. The L2_MMU_CONFIG limit fields: [12:7]/[17:13] on tTRx and tNAx, [10:5]/[16:12] on tBEx, lBEx and tBAx. Tile buffers from Mesa's
// model table (G57, G68), assumed for the others (status file).
constexpr ModelInfo kModels[] = {
    {Product::G77, "Mali-G77", "tTRx", 0x9000, kV9Features, CounterLayout::G77, 16384, 8192, 7, 6, 13, 5},
    {Product::G57, "Mali-G57", "tNAx", 0x9001, kV9Features, CounterLayout::G77, 16384, 8192, 7, 6, 13, 5},
    {Product::G78, "Mali-G78", "tBEx", 0x9002, kV92Features, CounterLayout::G78, 16384, 8192, 5, 6, 12, 5},
    {Product::G57Mt8192, "Mali-G57", "tNAx (MediaTek product 3)", 0x9003, kV9Features, CounterLayout::G77, 16384, 8192, 7, 6, 13, 5},
    {Product::G68, "Mali-G68", "lBEx", 0x9004, kV92Features, CounterLayout::G78, 16384, 8192, 5, 6, 12, 5},
    {Product::G78Ae, "Mali-G78AE", "tBAx", 0x9005, kV92Features, CounterLayout::G78, 16384, 8192, 5, 6, 12, 5},
};

constexpr ErrataSet bit(Erratum e) { return erratum_bit(e); }

// Every revision of every product (the table's last row, 9435, TTRX_2968/3162, TTRX_921).
constexpr ErrataSet kAllV9 = bit(Erratum::Issue9435) | bit(Erratum::Ttrx2968Ttrx3162) | bit(Erratum::Ttrx921) | bit(Erratum::Tsix2033) |
                             bit(Erratum::Ttrx1337) | bit(Erratum::Ttrx3414) | bit(Erratum::Ttrx3083) | bit(Erratum::Ttrx3470) |
                             bit(Erratum::Ttrx3464) | bit(Erratum::Titanhw2710) | bit(Erratum::Gpu2022pro148) | bit(Erratum::Titanhw2938);
constexpr ErrataSet kTtrxFamily = kAllV9 | bit(Erratum::Ttrx3076) | bit(Erratum::Gpu2017_1336) | bit(Erratum::Krakehw2151);   // G77, G57
constexpr ErrataSet kTbexFamily = kAllV9 | bit(Erratum::Krakehw2151) | bit(Erratum::Krakehw2321);                                // G78, G68
constexpr ErrataSet kTbax = kAllV9 | bit(Erratum::Krakehw2321);                                                                    // G78AE

struct Revision {
  Product product;
  uint8_t major, minor;
  ErrataSet errata;
};

// kbase's revision table (section 16). The status variants it also lists carry the set of their revision, so the status is not compared. G78 r1p1 is
// not listed: it falls back to r1p0, whose list is identical.
constexpr Revision kRevisions[] = {
    {Product::G77, 0, 0, kTtrxFamily | bit(Erratum::Ttrx3485)}, {Product::G77, 0, 1, kTtrxFamily | bit(Erratum::Ttrx3485)},
    {Product::G77, 0, 2, kTtrxFamily},
    {Product::G57, 0, 0, kTtrxFamily | bit(Erratum::Ttrx3485)}, {Product::G57, 0, 1, kTtrxFamily},
    {Product::G78, 0, 0, kTbexFamily | bit(Erratum::Ttrx3485)}, {Product::G78, 0, 1, kTbexFamily},
    {Product::G78, 1, 0, kTbexFamily},
    {Product::G68, 1, 0, kTbexFamily | bit(Erratum::Ttrx3485)}, {Product::G68, 1, 1, kTbexFamily},
    {Product::G78Ae, 0, 0, kTbax}, {Product::G78Ae, 0, 1, kTbax}, {Product::G78Ae, 0, 2, kTbax},
};

// The errata every revision of a product has (what a software model, whose GPU_ID kbase does not look up, is given).
constexpr ErrataSet base_errata(Product product) {
  switch (product) {
    case Product::G77:
    case Product::G57:
    case Product::G57Mt8192: return kTtrxFamily;
    case Product::G78:
    case Product::G68: return kTbexFamily;
    case Product::G78Ae: return kTbax;
  }
  return kAllV9;
}

constexpr uint32_t version_key(uint32_t major, uint32_t minor) { return (major << 8) | minor; }

constexpr const char* kErratumNames[] = {"BASE_HW_ISSUE_9435", "TTRX_2968_TTRX_3162", "TTRX_921",       "TTRX_3076",     "GPU2017_1336",
                                         "TTRX_3485",          "KRAKEHW_2151",        "KRAKEHW_2321",   "TSIX_2033",     "TTRX_1337",
                                         "TTRX_3414",          "TTRX_3083",           "TTRX_3470",      "TTRX_3464",     "TITANHW_2710",
                                         "GPU2022PRO_148",     "TITANHW_2938"};
static_assert(sizeof(kErratumNames) / sizeof(kErratumNames[0]) == static_cast<uint32_t>(Erratum::Count));
static_assert(static_cast<uint32_t>(Erratum::Count) <= 32 && static_cast<uint32_t>(Feature::Count) <= 32);

}  // namespace

uint16_t GpuId::masked_product_id() const {
  const uint16_t id = product_id();
  return (id & 0xF000u) != 0 ? static_cast<uint16_t>(id & 0xF00Fu) : id;
}

GpuId decode_gpu_id(uint32_t raw) {
  GpuId id;
  id.raw = raw;
  id.arch_major = static_cast<uint8_t>(raw >> 28);
  id.arch_minor = static_cast<uint8_t>((raw >> 24) & 0xF);
  id.arch_rev = static_cast<uint8_t>((raw >> 20) & 0xF);
  id.product_major = static_cast<uint8_t>((raw >> 16) & 0xF);
  id.version_major = static_cast<uint8_t>((raw >> 12) & 0xF);
  id.version_minor = static_cast<uint8_t>((raw >> 4) & 0xFF);
  id.version_status = static_cast<uint8_t>(raw & 0xF);
  return id;
}

const char* erratum_name(Erratum erratum) {
  const uint32_t index = static_cast<uint32_t>(erratum);
  return index < static_cast<uint32_t>(Erratum::Count) ? ArrayView<const char* const>(kErratumNames)[index] : "unknown erratum";
}

Optional<Identity> identify(uint32_t gpu_id, ImplementationTechnology technology) {
  const GpuId id = decode_gpu_id(gpu_id);
  // arch_major 0xF would be the 64-bit ID layout of v15; anything but 9 is another document's GPU.
  if (id.arch_major != 9) [[unlikely]] return {};
  const ModelInfo* model = nullptr;
  for (const ModelInfo& candidate : kModels) {
    if (candidate.masked_id == id.masked_product_id()) model = &candidate;
  }
  if (!model) [[unlikely]] return {};
  Identity identity;
  identity.model = model;
  identity.id = id;
  if (technology == ImplementationTechnology::SoftwareModel) {
    identity.errata = base_errata(model->product);
    return identity;
  }
  // MT8192/MT8188 report product 3, which kbase does not list: they are G57s (Linux, Mesa) and take the G57 revisions.
  const Product table_product = model->product == Product::G57Mt8192 ? Product::G57 : model->product;
  const uint32_t key = version_key(id.version_major, id.version_minor);
  const Revision* best = nullptr;     // the highest listed version at or below this one
  const Revision* lowest = nullptr;   // for a version below every listed one
  for (const Revision& revision : kRevisions) {
    if (revision.product != table_product) continue;
    const uint32_t listed = version_key(revision.major, revision.minor);
    if (!lowest || listed < version_key(lowest->major, lowest->minor)) lowest = &revision;
    if (listed <= key && (!best || listed > version_key(best->major, best->minor))) best = &revision;
  }
  const Revision* chosen = best ? best : lowest;
  identity.errata = chosen ? chosen->errata : base_errata(model->product);
  identity.listed_revision = best && version_key(best->major, best->minor) == key;
  return identity;
}

GpuProperties derive_properties(const RawFeatures& raw) {
  GpuProperties p;
  p.l2_slices = ((raw.mem_features >> 8) & 0xF) + 1;
  p.bus_width_bits = 1u << ((raw.l2_features >> 24) & 0xF);
  const uint32_t line_log2 = raw.l2_features & 0xFF;
  p.l2_line_bytes = line_log2 < 32 ? 1u << line_log2 : 0;
  p.l2_slice_log2_bytes = (raw.l2_features >> 16) & 0xFF;
  p.tiler_bin_bytes = 1u << (raw.tiler_features & 0x1F);
  p.tiler_max_levels = (raw.tiler_features >> 8) & 0xF;
  p.afbc = raw.afbc_features == 0;
  p.compressed_formats = raw.texture_features[0];
  p.core_count = static_cast<uint32_t>(__builtin_popcountll(raw.shader_present));
  p.core_id_range = raw.shader_present ? 64u - static_cast<uint32_t>(__builtin_clzll(raw.shader_present)) : 0;
  p.threads_per_core = raw.thread_max_threads ? raw.thread_max_threads : 512;
  p.max_workgroup_threads = raw.thread_max_workgroup_size ? raw.thread_max_workgroup_size : p.threads_per_core;
  const uint32_t task_queue = (raw.thread_features >> 16) & 0xFF;
  p.max_tasks_per_core = task_queue ? task_queue : 1;
  const uint32_t registers = raw.thread_features & 0xFFFF;
  p.registers_per_core = registers ? registers : p.threads_per_core * 32;
  p.tls_instances_per_core = p.threads_per_core;
  p.thread_group_split = (raw.thread_features >> 24) & 0x3F;
  p.technology = technology_from(raw.thread_features);
  p.va_bits = raw.mmu_features & 0xFF;
  p.pa_bits = (raw.mmu_features >> 8) & 0xFF;
  p.coherent_core_groups = (raw.mem_features & 1u) != 0;
  p.address_spaces = static_cast<uint32_t>(__builtin_popcount(raw.as_present));
  p.job_slots = static_cast<uint32_t>(__builtin_popcount(raw.js_present));
  return p;
}

uint64_t core_group_mask(uint64_t l2_present, uint64_t shader_present) {
  if (l2_present == 0 || (l2_present & (l2_present - 1)) == 0) return shader_present;
  const uint64_t first = l2_present & (0 - l2_present);         // the lowest L2 bit
  const uint64_t rest = l2_present & ~first;
  const uint64_t second = rest & (0 - rest);                    // the next one
  return shader_present & (second - 1) & ~(first - 1);
}

const char* exception_name(uint32_t code) {
  const uint32_t key = code & 0xFF;
  for (const reg::ExceptionName& entry : reg::kExceptionNames) {
    if (entry.code == key) return entry.name;
  }
  return "UNKNOWN_EXCEPTION";
}

const char* access_type_name(uint32_t fault_status) {
  static constexpr const char* kNames[] = {"atomic", "execute", "read", "write"};
  return ArrayView<const char* const>(kNames)[(fault_status >> 8) & 3];
}

FaultSource decode_fault_source(uint32_t fault_status) {
  FaultSource source;
  const uint32_t id = fault_status >> 16;
  source.core_id = (id >> 9) & 0x7F;
  source.utlb = ((id >> 8) & 1) != 0;
  source.requester = (id >> 4) & 0xF;
  const bool write = ((fault_status >> 8) & 3) == 3;
  if (source.core_id < 32) {
    source.unit = "shader core";
    static constexpr const char* kReads[16] = {"ic", "adc", "", "", "scm", "vl", "plr", "fsdc", "lsc", "cse", "tb", "tmdi", "tmu0", "tmu1", "tma0", "tma1"};
    static constexpr const char* kWrites[16] = {"pcb", "", "", "", "", "", "", "", "lsc", "", "tb", "", "", "", "", ""};
    if (!source.utlb) source.requester_name = ArrayView<const char* const>(write ? kWrites : kReads)[source.requester];
    else source.requester_name = "lsc";   // uTLB 1 on a shader core: the load/store cache
    return source;
  }
  switch (source.core_id) {
    case 41: source.unit = "L2 slice 3"; break;
    case 43: source.unit = "L2 slice 2"; break;
    case 45: source.unit = "L2 slice 1"; break;
    case 46: source.unit = "performance-monitor block"; break;
    case 47: source.unit = "L2 slice 0"; break;
    case 51:
      source.unit = "tiler";
      source.requester_name = source.utlb ? "polygon-list writer" : "";
      break;
    case 55: source.unit = "MMU"; break;
    case 62:
      source.unit = "job manager";
      source.requester_name = source.requester == 0 ? "js" : source.requester == 1 ? "pcm" : "";
      break;
    default: source.unit = "unknown unit"; break;
  }
  return source;
}

}  // namespace hardware::mali_valhall_jm
