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

// The KFD topology that user mode reads under /sys/devices/virtual/kfd/kfd/topology/ (docs/Hardware/AMD/AmdgpuCore.md 17.2.2,
// AmdgpuCore.Kfd.md "Topology property bits"): the text of every file (generation_id, system_properties, a node's gpu_id, name and
// properties, mem_banks/<m>/properties, caches/<c>/properties, io_links/<l>/properties and p2p_links/<l>/properties: one
// "name value" line per property, values in decimal), the properties the topology adds itself (gfx_target_version, the watch-point,
// Tonga double-map and per-SDMA-queue-reset capability bits, the PCIe-atomics I/O-link flags), and the node list: CPU nodes first,
// then GPUs, with the gpu_id of 17.2.2 made unique and generation_id counting every change.
//
// The sysfs directory tree itself (kobjects, the file operations) is the system's sysfs layer; this unit gives it the text.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreIdentify.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreKfd.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/Optional.hpp"

namespace hardware::amd_core {

inline constexpr uint32_t kKfdTopologyNameBytes = 32;   // KFD_TOPOLOGY_PUBLIC_NAME_SIZE, with the terminating zero
inline constexpr uint32_t kKfdTopologyMaxNodes = 128;
inline constexpr uint32_t kKfdSysfsPageBytes = 4096;    // a sysfs file is at most one page

// gfx_target_version: major * 10000 + minor * 100 + stepping (110000 for GC 11.0.0).
constexpr uint32_t kfd_gfx_target_version(IpVersion gc) {
  return uint32_t{gc.major} * 10000 + uint32_t{gc.minor} * 100 + gc.revision;
}
// The node name: the ASIC name in lower case, cut to 31 characters. `out` must hold kKfdTopologyNameBytes.
void kfd_node_name(const char* asic_name, char (&out)[kKfdTopologyNameBytes]);

// The capability bits the topology adds when it shows a GPU node: HSA_CAP_WATCH_POINTS_SUPPORTED and log2 of the watch points in
// WATCH_POINTS_TOTALBITS (only when that log2 is not 0), AQL_QUEUE_DOUBLE_MAP on Tonga.
uint32_t kfd_topology_capability(uint32_t capability, uint32_t num_watch_points, bool tonga);
// capability2: PER_SDMA_QUEUE_RESET_SUPPORTED when SDMA supports per-queue reset on GC before 10 or GC 12.1.0.
uint32_t kfd_topology_capability2(uint32_t capability2, IpVersion gc, bool sdma_per_queue_reset);
// The I/O-link flags of the GPU's PCIe link (4.3): NO_ATOMICS_32_BIT / NO_ATOMICS_64_BIT when the link cannot carry them.
uint32_t kfd_iolink_atomic_flags(uint32_t flags, bool atomics32, bool atomics64);

struct KfdSystemProperties {
  uint64_t platform_oem = 0, platform_id = 0, platform_rev = 0;
};

// A node's `properties` file. For a CPU node (gpu false) simd_count and array_count read 0 and the GPU-only lines from
// max_engine_clk_fcompute to num_xcc are left out.
struct KfdNodeProperties {
  bool gpu = false;
  uint32_t cpu_cores_count = 0, simd_count = 0, mem_banks_count = 0, caches_count = 0, io_links_count = 0, p2p_links_count = 0;
  uint32_t cpu_core_id_base = 0, simd_id_base = 0, max_waves_per_simd = 0, lds_size_in_kb = 0, gds_size_in_kb = 0, num_gws = 0;
  uint32_t wave_front_size = 0, array_count = 0, simd_arrays_per_engine = 0, cu_per_simd_array = 0, simd_per_cu = 0;
  uint32_t max_slots_scratch_cu = 0, gfx_target_version = 0, vendor_id = 0, device_id = 0, location_id = 0, domain = 0;
  uint32_t drm_render_minor = 0;
  uint64_t hive_id = 0;
  uint32_t num_sdma_engines = 0, num_sdma_xgmi_engines = 0, num_sdma_queues_per_engine = 0, num_cp_queues = 0;
  uint32_t cwsr_size = 0, ctl_stack_size = 0;
  uint32_t max_engine_clk_fcompute = 0;
  uint32_t fw_version = 0;               // the MEC firmware
  uint32_t capability = 0, capability2 = 0;
  uint64_t debug_prop = 0;
  uint32_t sdma_fw_version = 0;
  uint64_t unique_id = 0;
  uint32_t num_xcc = 1;                  // array_count is shown per node: the per-XCC count times this
  uint32_t max_engine_clk_ccompute = 0;  // the CPU's maximum clock in MHz
};

struct KfdMemBankProperties {
  uint32_t heap_type = 0;      // HSA_MEM_HEAP_TYPE_*
  uint64_t size_in_bytes = 0;
  uint32_t flags = 0, width = 0, mem_clk_max = 0;
};

struct KfdCacheProperties {
  uint32_t processor_id_low = 0, level = 0, size = 0, cache_line_size = 0, cache_lines_per_tag = 0, association = 0, latency = 0;
  uint32_t type = 0;                       // HSA_CACHE_TYPE_*
  ConstByteView sibling_map;   // the CUs (or CPUs) sharing the cache, 8 per byte, bit 0 first ("sibling_map 1,0,...")
};

// io_links and p2p_links.
struct KfdIoLinkProperties {
  uint32_t type = 0;   // HSA_IOLINK_TYPE_*
  uint32_t version_major = 0, version_minor = 0, node_from = 0, node_to = 0, weight = 0;
  uint32_t min_latency = 0, max_latency = 0, min_bandwidth = 0, max_bandwidth = 0, recommended_transfer_size = 0;
  uint32_t recommended_sdma_engine_id_mask = 0, flags = 0;
};

// The file texts. Each replaces `out`'s contents; false when memory runs out or the text would pass one page.
[[nodiscard]] bool kfd_sysfs_generation_id(uint32_t generation, ByteBuffer& out);
[[nodiscard]] bool kfd_sysfs_system_properties(const KfdSystemProperties& props, ByteBuffer& out);
[[nodiscard]] bool kfd_sysfs_gpu_id(uint32_t gpu_id, ByteBuffer& out);
[[nodiscard]] bool kfd_sysfs_name(const char* name, ByteBuffer& out);
[[nodiscard]] bool kfd_sysfs_node_properties(const KfdNodeProperties& props, ByteBuffer& out);
[[nodiscard]] bool kfd_sysfs_mem_bank_properties(const KfdMemBankProperties& props, ByteBuffer& out);
[[nodiscard]] bool kfd_sysfs_cache_properties(const KfdCacheProperties& props, ByteBuffer& out);
[[nodiscard]] bool kfd_sysfs_iolink_properties(const KfdIoLinkProperties& props, ByteBuffer& out);

// The node list. CPU nodes are added first (from CRAT or one per NUMA node); each GPU (or compute partition) is appended with its
// gpu_id: the hash of its identity made unique among the nodes present. Every addition or removal of a GPU advances generation_id.
class AmdCoreKfdTopology {
 public:
  AmdCoreKfdTopology() = default;
  AmdCoreKfdTopology(const AmdCoreKfdTopology&) = delete;
  AmdCoreKfdTopology& operator=(const AmdCoreKfdTopology&) = delete;

  // A CPU node: false when the list is full or a GPU was already added (CPU nodes come first).
  [[nodiscard]] bool add_cpu();
  // A GPU node: its gpu_id, or empty when the list is full or every id is taken.
  [[nodiscard]] Optional<uint32_t> add_gpu(const KfdGpuIdentity& identity);
  // Removes the GPU node with `gpu_id` (the later nodes move up). False when there is none.
  [[nodiscard]] bool remove_gpu(uint32_t gpu_id);

  uint32_t generation() const;
  uint32_t node_count() const;
  // The gpu_id of node `index` (0 for a CPU node); empty past the end.
  [[nodiscard]] Optional<uint32_t> node_gpu_id(uint32_t index) const;
  // The node index of a GPU; empty when unknown.
  [[nodiscard]] Optional<uint32_t> node_of(uint32_t gpu_id) const;

 private:
  mutable kernel::Mutex lock_;
  uint32_t gpu_ids_[kKfdTopologyMaxNodes] = {};   // 0 for CPU nodes
  uint32_t count_ = 0;
  uint32_t cpu_count_ = 0;
  uint32_t generation_ = 0;
};

}  // namespace hardware::amd_core
