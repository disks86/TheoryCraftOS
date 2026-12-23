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

#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf/MaliCsfGpuId.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf/MaliCsfRegisters.hpp"

namespace hardware::mali_csf {

Status read_gpu_id(driver::IRegisterSpace& gpu, GpuId* out) {
  const uint32_t value = gpu.read32(reg::gpu::kGpuId);
  if (value == 0 || value == 0xFFFFFFFFu) [[unlikely]] return Status::NotResponding;
  if ((value >> 28) != kGpuIdCompatibilityArch) {
    *out = decode_gpu_id(value);
    return Status::Ok;
  }
  // v15: GPU_WIDE_ID at the same offset, with one 64-bit access (section 1).
  const uint64_t wide = gpu.read64(reg::discover::kGpuId);
  if (wide == 0 || wide == ~uint64_t{0}) [[unlikely]] return Status::NotResponding;
  *out = decode_gpu_wide_id(value, wide);
  return Status::Ok;
}

Status read_gpu_info(driver::IRegisterSpace& gpu, const GpuId& id, uint64_t shader_present_override, GpuInfo* out) {
  const PowerFamily family = power_family(id);
  if (family == PowerFamily::Unsupported) [[unlikely]] return Status::Unsupported;
  namespace g = reg::gpu;
  GpuInfo info;
  info.csf_id = id.arch_major >= 14 ? 0 : gpu.read32(g::kCsfId);   // not in kbase's v14.8 map (5.1)
  info.revidr = gpu.read32(g::kRevidr);
  info.core_features = id.arch_id() >= arch_id(10, 10, 0) ? gpu.read32(g::kCoreFeatures) : 0;
  info.l2_features = gpu.read32(g::kL2Features);
  info.tiler_features = gpu.read32(g::kTilerFeatures);
  info.mem_features = gpu.read32(g::kMemFeatures);
  info.mmu_features = gpu.read32(g::kMmuFeatures);
  info.thread_features = gpu.read32(g::kThreadFeatures);
  info.thread_max_threads = gpu.read32(g::kThreadMaxThreads);
  info.thread_max_workgroup_size = gpu.read32(g::kThreadMaxWorkgroupSize);
  info.thread_max_barrier_size = gpu.read32(g::kThreadMaxBarrierSize);
  info.thread_tls_alloc = gpu.read32(g::kThreadTlsAlloc);
  info.coherency_features = gpu.read32(g::kCoherencyFeatures);
  for (uint32_t i = 0; i < 4; ++i) info.texture_features[i] = gpu.read32(g::kTextureFeatures + 4 * i);
  info.as_present = gpu.read32(g::kAsPresent);
  info.gpu_features = id.arch_major >= 11 ? gpu.read64_split(g::kGpuFeatures) : 0;
  const bool has_prfcnt_features = id.arch_major > 11 || (id.arch_major == 11 && id.arch_rev >= 7);
  info.prfcnt_features = has_prfcnt_features ? gpu.read32(g::kPrfcntFeatures) : 0;
  if (family == PowerFamily::GpuControl) {
    info.shader_present = gpu.read64_split(g::kShaderPresent);
    info.tiler_present = gpu.read64_split(g::kTilerPresent);
    info.l2_present = gpu.read64_split(g::kL2Present);
  } else {
    info.shader_present = gpu.read64_split(reg::pwr::kShaderPresent);
    info.tiler_present = gpu.read64_split(reg::pwr::kTilerPresent);
    info.l2_present = gpu.read64_split(reg::pwr::kL2Present);
  }
  if (shader_present_override != 0) {
    info.shader_present = shader_present_override;
    info.shader_present_overridden = true;
  }
  *out = info;
  return Status::Ok;
}

namespace {

struct NameRule {
  uint8_t arch_major, prod_major;
  uint8_t min_cores;       // 0: any
  bool needs_ray;          // GPU_FEATURES.RAY_INTERSECTION
  const char* name;
};
// Most specific first: the Immortalis and core-count rows of a product come before its fallback row.
constexpr NameRule kNames[] = {
    {10, 2, 0, false, "Mali-G710"},
    {10, 3, 0, false, "Mali-G510"},
    {10, 4, 0, false, "Mali-G310"},
    {10, 7, 0, false, "Mali-G610"},
    {11, 2, 10, true, "Mali-G715-Immortalis"},
    {11, 2, 7, false, "Mali-G715"},
    {11, 2, 0, false, "Mali-G615"},
    {11, 3, 0, false, "Mali-G615"},
    {12, 0, 10, true, "Mali-G720-Immortalis"},
    {12, 0, 6, false, "Mali-G720"},
    {12, 0, 0, false, "Mali-G620"},
    {12, 1, 0, false, "Mali-G620"},
    {13, 0, 10, true, "Mali-G925-Immortalis"},
    {13, 0, 6, false, "Mali-G725"},
    {13, 0, 0, false, "Mali-G625"},
    {13, 1, 0, false, "Mali-G625"},
    {14, 0, 0, false, "Mali-G1-Ultra"},
    {14, 1, 0, false, "Mali-G1-Premium"},
    {14, 3, 0, false, "Mali-G1-Pro"},
    {15, 0, 0, false, "Mali-G2-Ultra"},
    {15, 1, 0, false, "Mali-G2-Premium"},
    {15, 3, 0, false, "Mali-G2-Pro"},
};

struct Codename {
  uint8_t arch_major, prod_major;
  const char* name;
};
constexpr Codename kCodenames[] = {
    {10, 2, "TODX"}, {10, 3, "TGRX"}, {10, 4, "TVAX"}, {10, 7, "LODX"}, {11, 2, "TTUX"}, {11, 3, "LTUX"}, {12, 0, "TTIX"},
    {12, 1, "LTIX"}, {13, 0, "TKRX"}, {13, 1, "LKRX"}, {14, 0, "IDRX"}, {14, 1, "TDRX"}, {14, 3, "LDRX"},
};

struct ModelRule {
  uint32_t product;        // Mesa product id (arch.minor.prod)
  int16_t variant;         // core variant (CORE_FEATURES[7:0]); -1: any
  uint8_t min_cores;
  bool needs_ray;
  ModelConstants constants;
};
constexpr uint32_t product(uint32_t major, uint32_t minor, uint32_t prod) { return major << 16 | minor << 8 | prod; }
// Section 1, Mesa per-model constants. Immortalis rows first (they are more specific than the row of the same product id).
constexpr ModelRule kModels[] = {
    {product(10, 8, 2), -1, 0, false, {"Mali-G710", 32768, 16384, 4, 8, 64}},
    {product(10, 8, 7), -1, 0, false, {"Mali-G610", 32768, 16384, 4, 8, 64}},
    {product(10, 12, 4), 0, 0, false, {"Mali-G310v1", 16384, 8192, 2, 2, 16}},
    {product(10, 12, 4), 1, 0, false, {"Mali-G310v2", 16384, 8192, 2, 4, 32}},
    {product(10, 12, 4), 2, 0, false, {"Mali-G310v3", 16384, 8192, 4, 4, 48}},
    {product(10, 12, 4), 3, 0, false, {"Mali-G310v4", 32768, 16384, 4, 8, 48}},
    {product(10, 12, 4), 4, 0, false, {"Mali-G310v5", 32768, 16384, 4, 8, 64}},
    {product(11, 8, 2), 4, 10, true, {"Mali-G715-Immortalis", 32768, 16384, 4, 8, 64}},
    {product(11, 8, 2), 4, 0, false, {"Mali-G715", 32768, 16384, 4, 8, 128}},
    {product(11, 8, 3), 4, 0, false, {"Mali-G615", 32768, 16384, 4, 8, 128}},
    {product(12, 8, 0), 4, 10, true, {"Mali-G720-Immortalis", 65536, 32768, 4, 8, 128}},
    {product(12, 8, 0), 4, 0, false, {"Mali-G720", 65536, 32768, 4, 8, 128}},
    {product(13, 8, 0), 4, 10, true, {"Mali-G925-Immortalis", 65536, 65536, 4, 8, 128}},
    {product(13, 8, 0), 4, 0, false, {"Mali-G725", 65536, 65536, 4, 8, 128}},
    {product(14, 8, 0), 4, 0, false, {"Mali-G1-Ultra", 65536, 65536, 4, 8, 128}},
    {product(14, 8, 1), 4, 0, false, {"Mali-G1-Premium", 65536, 65536, 4, 8, 128}},
    {product(14, 8, 3), 4, 0, false, {"Mali-G1-Pro", 65536, 65536, 4, 8, 128}},
    {product(14, 8, 3), 1, 0, false, {"Mali-G1-Pro", 65536, 65536, 4, 4, 64}},
};

}  // namespace

const char* gpu_name(const GpuId& id, const GpuInfo& info) {
  const uint32_t cores = info.shader_core_count();
  for (const NameRule& rule : kNames) {
    if (rule.arch_major != id.arch_major || rule.prod_major != id.prod_major) continue;
    if (cores < rule.min_cores || (rule.needs_ray && !info.ray_intersection())) continue;
    return rule.name;
  }
  return "Mali-unknown";
}

const char* gpu_codename(const GpuId& id) {
  for (const Codename& c : kCodenames)
    if (c.arch_major == id.arch_major && c.prod_major == id.prod_major) return c.name;
  return nullptr;
}

const ModelConstants* model_constants(const GpuId& id, const GpuInfo& info) {
  const uint32_t key = id.mesa_product_id();
  const uint32_t cores = info.shader_core_count();
  for (const ModelRule& rule : kModels) {
    if (rule.product != key) continue;
    if (rule.variant >= 0 && static_cast<uint32_t>(rule.variant) != info.core_variant()) continue;
    if (cores < rule.min_cores || (rule.needs_ray && !info.ray_intersection())) continue;
    return &rule.constants;
  }
  return nullptr;
}

bool firmware_name(const GpuId& id, FirmwareName* out) {
  out->clear();
  return out->append("arm/mali/arch") && out->append_uint(id.arch_major) && out->append(".") && out->append_uint(id.arch_minor) &&
         out->append("/mali_csffw.bin");
}

}  // namespace hardware::mali_csf
