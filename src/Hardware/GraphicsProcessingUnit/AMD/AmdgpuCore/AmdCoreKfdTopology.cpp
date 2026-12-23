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

#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreKfdTopology.hpp"

namespace hardware::amd_core {

namespace k = uapi::kfd;

namespace {

// Appends text to a sysfs file, refusing to grow past one page.
class SysfsText {
 public:
  explicit SysfsText(ByteBuffer& out) : out_(out) { out_.clear(); }
  [[nodiscard]] bool ok() const { return ok_; }

  void text(const char* s) {
    for (; *s != '\0'; ++s) byte(static_cast<uint8_t>(*s));
  }
  void byte(uint8_t c) {
    if (!ok_) [[unlikely]] return;
    if (out_.size() >= kKfdSysfsPageBytes || !out_.put8(c)) [[unlikely]] ok_ = false;
  }
  void decimal(uint64_t value) {
    char digits[20];
    uint32_t n = 0;
    do {
      digits[n++] = static_cast<char>('0' + value % 10);
      value /= 10;
    } while (value != 0);
    while (n != 0) byte(static_cast<uint8_t>(digits[--n]));
  }
  // "name value\n"
  void property(const char* name, uint64_t value) {
    text(name);
    byte(' ');
    decimal(value);
    byte('\n');
  }

 private:
  ByteBuffer& out_;
  bool ok_ = true;
};

}  // namespace

void kfd_node_name(const char* asic_name, char (&out)[kKfdTopologyNameBytes]) {
  uint32_t i = 0;
  for (; i < kKfdTopologyNameBytes - 1 && asic_name[i] != '\0'; ++i) {
    const char c = asic_name[i];
    out[i] = static_cast<uint32_t>(c - 'A') < 26 ? static_cast<char>(c - 'A' + 'a') : c;
  }
  out[i] = '\0';
}

uint32_t kfd_topology_capability(uint32_t capability, uint32_t num_watch_points, bool tonga) {
  const uint32_t log2 = num_watch_points == 0 ? 0 : 31 - static_cast<uint32_t>(__builtin_clz(num_watch_points));
  if (log2 != 0) {
    capability |= k::kHsaCapWatchPointsSupported;
    capability |= (log2 << k::kHsaCapWatchPointsTotalbitsShift) & k::kHsaCapWatchPointsTotalbitsMask;
  }
  if (tonga) capability |= k::kHsaCapAqlQueueDoubleMap;
  return capability;
}

uint32_t kfd_topology_capability2(uint32_t capability2, IpVersion gc, bool sdma_per_queue_reset) {
  const uint32_t v = gc.base();
  const bool generation = v < ip_version(10, 0, 0) || v == ip_version(12, 1, 0);
  if (generation && sdma_per_queue_reset) capability2 |= k::kHsaCap2PerSdmaQueueResetSupported;
  return capability2;
}

uint32_t kfd_iolink_atomic_flags(uint32_t flags, bool atomics32, bool atomics64) {
  flags |= atomics32 ? 0u : k::kHsaIolinkFlagsNoAtomics32Bit;
  flags |= atomics64 ? 0u : k::kHsaIolinkFlagsNoAtomics64Bit;
  return flags;
}

bool kfd_sysfs_generation_id(uint32_t generation, ByteBuffer& out) {
  SysfsText t(out);
  t.decimal(generation);
  t.byte('\n');
  return t.ok();
}

bool kfd_sysfs_system_properties(const KfdSystemProperties& props, ByteBuffer& out) {
  SysfsText t(out);
  t.property("platform_oem", props.platform_oem);
  t.property("platform_id", props.platform_id);
  t.property("platform_rev", props.platform_rev);
  return t.ok();
}

bool kfd_sysfs_gpu_id(uint32_t gpu_id, ByteBuffer& out) {
  SysfsText t(out);
  t.decimal(gpu_id);
  t.byte('\n');
  return t.ok();
}

bool kfd_sysfs_name(const char* name, ByteBuffer& out) {
  SysfsText t(out);
  t.text(name);
  t.byte('\n');
  return t.ok();
}

bool kfd_sysfs_node_properties(const KfdNodeProperties& p, ByteBuffer& out) {
  SysfsText t(out);
  t.property("cpu_cores_count", p.cpu_cores_count);
  t.property("simd_count", p.gpu ? p.simd_count : 0);
  t.property("mem_banks_count", p.mem_banks_count);
  t.property("caches_count", p.caches_count);
  t.property("io_links_count", p.io_links_count);
  t.property("p2p_links_count", p.p2p_links_count);
  t.property("cpu_core_id_base", p.cpu_core_id_base);
  t.property("simd_id_base", p.simd_id_base);
  t.property("max_waves_per_simd", p.max_waves_per_simd);
  t.property("lds_size_in_kb", p.lds_size_in_kb);
  t.property("gds_size_in_kb", p.gds_size_in_kb);
  t.property("num_gws", p.num_gws);
  t.property("wave_front_size", p.wave_front_size);
  // The arrays of the whole node: per XCC times the XCCs (a 32-bit value, as the file shows it).
  t.property("array_count", p.gpu ? static_cast<uint32_t>(p.array_count * p.num_xcc) : 0);
  t.property("simd_arrays_per_engine", p.simd_arrays_per_engine);
  t.property("cu_per_simd_array", p.cu_per_simd_array);
  t.property("simd_per_cu", p.simd_per_cu);
  t.property("max_slots_scratch_cu", p.max_slots_scratch_cu);
  t.property("gfx_target_version", p.gfx_target_version);
  t.property("vendor_id", p.vendor_id);
  t.property("device_id", p.device_id);
  t.property("location_id", p.location_id);
  t.property("domain", p.domain);
  t.property("drm_render_minor", p.drm_render_minor);
  t.property("hive_id", p.hive_id);
  t.property("num_sdma_engines", p.num_sdma_engines);
  t.property("num_sdma_xgmi_engines", p.num_sdma_xgmi_engines);
  t.property("num_sdma_queues_per_engine", p.num_sdma_queues_per_engine);
  t.property("num_cp_queues", p.num_cp_queues);
  t.property("cwsr_size", p.cwsr_size);
  t.property("ctl_stack_size", p.ctl_stack_size);
  if (p.gpu) {
    t.property("max_engine_clk_fcompute", p.max_engine_clk_fcompute);
    t.property("local_mem_size", 0);   // always 0: the sizes are in mem_banks
    t.property("fw_version", p.fw_version);
    t.property("capability", p.capability);
    t.property("capability2", p.capability2);
    t.property("debug_prop", p.debug_prop);
    t.property("sdma_fw_version", p.sdma_fw_version);
    t.property("unique_id", p.unique_id);
    t.property("num_xcc", p.num_xcc);
  }
  t.property("max_engine_clk_ccompute", p.max_engine_clk_ccompute);
  return t.ok();
}

bool kfd_sysfs_mem_bank_properties(const KfdMemBankProperties& p, ByteBuffer& out) {
  SysfsText t(out);
  t.property("heap_type", p.heap_type);
  t.property("size_in_bytes", p.size_in_bytes);
  t.property("flags", p.flags);
  t.property("width", p.width);
  t.property("mem_clk_max", p.mem_clk_max);
  return t.ok();
}

bool kfd_sysfs_cache_properties(const KfdCacheProperties& p, ByteBuffer& out) {
  SysfsText t(out);
  t.property("processor_id_low", p.processor_id_low);
  t.property("level", p.level);
  t.property("size", p.size);
  t.property("cache_line_size", p.cache_line_size);
  t.property("cache_lines_per_tag", p.cache_lines_per_tag);
  t.property("association", p.association);
  t.property("latency", p.latency);
  t.property("type", p.type);
  // "sibling_map " and one "0," or "1," per bit; the last separator (the space when the map is empty) becomes the newline.
  t.text("sibling_map");
  if (p.sibling_map.size() == 0) {
    t.byte('\n');
    return t.ok();
  }
  t.byte(' ');
  bool first = true;
  for (const uint8_t byte : p.sibling_map) {
    for (uint32_t bit = 0; bit < 8; ++bit) {
      if (!first) t.byte(',');
      first = false;
      t.byte(static_cast<uint8_t>('0' + ((byte >> bit) & 1u)));
    }
  }
  t.byte('\n');
  return t.ok();
}

bool kfd_sysfs_iolink_properties(const KfdIoLinkProperties& p, ByteBuffer& out) {
  SysfsText t(out);
  t.property("type", p.type);
  t.property("version_major", p.version_major);
  t.property("version_minor", p.version_minor);
  t.property("node_from", p.node_from);
  t.property("node_to", p.node_to);
  t.property("weight", p.weight);
  t.property("min_latency", p.min_latency);
  t.property("max_latency", p.max_latency);
  t.property("min_bandwidth", p.min_bandwidth);
  t.property("max_bandwidth", p.max_bandwidth);
  t.property("recommended_transfer_size", p.recommended_transfer_size);
  t.property("recommended_sdma_engine_id_mask", p.recommended_sdma_engine_id_mask);
  t.property("flags", p.flags);
  return t.ok();
}

// --- node list ---------------------------------------------------------------------------------------------------------------------

bool AmdCoreKfdTopology::add_cpu() {
  kernel::ScopedMutex hold(lock_);
  if (count_ == kKfdTopologyMaxNodes || count_ != cpu_count_) [[unlikely]] return false;
  gpu_ids_[count_++] = 0;
  ++cpu_count_;
  return true;
}

Optional<uint32_t> AmdCoreKfdTopology::add_gpu(const KfdGpuIdentity& identity) {
  kernel::ScopedMutex hold(lock_);
  if (count_ == kKfdTopologyMaxNodes) [[unlikely]] return {};
  // The ids in use: the GPU nodes after the CPU nodes.
  const ArrayView<const uint32_t> in_use = ArrayView<const uint32_t>(gpu_ids_).subview(cpu_count_, count_ - cpu_count_);
  const Optional<uint32_t> id = kfd_assign_gpu_id(kfd_gpu_id_hash(identity), in_use);
  if (!id.has_value()) [[unlikely]] return {};
  gpu_ids_[count_++] = *id;
  ++generation_;
  return id;
}

bool AmdCoreKfdTopology::remove_gpu(uint32_t gpu_id) {
  kernel::ScopedMutex hold(lock_);
  for (uint32_t i = cpu_count_; i < count_; ++i) {
    if (gpu_ids_[i] != gpu_id) continue;
    for (uint32_t j = i + 1; j < count_; ++j) gpu_ids_[j - 1] = gpu_ids_[j];
    --count_;
    ++generation_;
    return true;
  }
  return false;
}

uint32_t AmdCoreKfdTopology::generation() const {
  kernel::ScopedMutex hold(lock_);
  return generation_;
}

uint32_t AmdCoreKfdTopology::node_count() const {
  kernel::ScopedMutex hold(lock_);
  return count_;
}

Optional<uint32_t> AmdCoreKfdTopology::node_gpu_id(uint32_t index) const {
  kernel::ScopedMutex hold(lock_);
  if (index >= count_) return {};
  return gpu_ids_[index];
}

Optional<uint32_t> AmdCoreKfdTopology::node_of(uint32_t gpu_id) const {
  kernel::ScopedMutex hold(lock_);
  if (gpu_id == 0) return {};
  for (uint32_t i = cpu_count_; i < count_; ++i) {
    if (gpu_ids_[i] == gpu_id) return i;
  }
  return {};
}

}  // namespace hardware::amd_core
