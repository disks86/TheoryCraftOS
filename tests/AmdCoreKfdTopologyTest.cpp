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

// Host test of the KFD topology (AmdgpuCore.md 17.2.2): the exact text of every sysfs file for a CPU and a GPU node (property order,
// the CPU node's zeros and missing GPU lines, array_count times the XCCs, 64-bit values), mem banks, caches with and without a
// sibling map, I/O links; the properties the topology adds (gfx_target_version, watch points, Tonga, per-SDMA-queue reset, the
// PCIe-atomics flags); the node name; the one-page limit and allocation failure; the node list (CPU nodes first, unique gpu_ids
// from the CRC-16 hash, generation_id on each change, removal) including from several threads.
#include <stdio.h>
#include <string.h>
#include <atomic>
#include <string>
#include <thread>
#include <vector>
#include "DmaArena.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreKfdTopology.hpp"

using namespace hardware::amd_core;
namespace kfd = hardware::amd_core::uapi::kfd;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

std::string text(const ByteBuffer& b) {
  const ConstByteView v = b.view();
  return std::string(reinterpret_cast<const char*>(v.data()), v.size());
}

void test_added_properties() {
  CHECK(kfd_gfx_target_version(IpVersion{11, 0, 0}) == 110000);
  CHECK(kfd_gfx_target_version(IpVersion{9, 4, 2}) == 90402);
  CHECK(kfd_gfx_target_version(IpVersion{10, 3, 1}) == 100301);
  CHECK(kfd_gfx_target_version(IpVersion{12, 0, 1}) == 120001);

  CHECK(kfd_topology_capability(0, 0, false) == 0);
  CHECK(kfd_topology_capability(0, 1, false) == 0);   // log2(1) = 0: nothing
  CHECK(kfd_topology_capability(0, 4, false) == (kfd::kHsaCapWatchPointsSupported | 2u << 8));
  CHECK(kfd_topology_capability(0, 5, false) == (kfd::kHsaCapWatchPointsSupported | 2u << 8));
  CHECK(kfd_topology_capability(0x1, 0x10000, false) == (0x1u | kfd::kHsaCapWatchPointsSupported));   // log2 16 overflows the field
  CHECK(kfd_topology_capability(0, 0, true) == kfd::kHsaCapAqlQueueDoubleMap);

  CHECK(kfd_topology_capability2(0, IpVersion{9, 4, 3}, true) == kfd::kHsaCap2PerSdmaQueueResetSupported);
  CHECK(kfd_topology_capability2(0, IpVersion{12, 1, 0}, true) == kfd::kHsaCap2PerSdmaQueueResetSupported);
  CHECK(kfd_topology_capability2(0, IpVersion{11, 0, 0}, true) == 0);
  CHECK(kfd_topology_capability2(0, IpVersion{9, 4, 3}, false) == 0);
  CHECK(kfd_topology_capability2(2, IpVersion{12, 0, 0}, true) == 2);

  CHECK(kfd_iolink_atomic_flags(1, true, true) == 1);
  CHECK(kfd_iolink_atomic_flags(1, false, true) == (1u | 4u));
  CHECK(kfd_iolink_atomic_flags(1, true, false) == (1u | 8u));
  CHECK(kfd_iolink_atomic_flags(0, false, false) == 12u);

  char name[kKfdTopologyNameBytes];
  kfd_node_name("PHOENIX", name);
  CHECK(strcmp(name, "phoenix") == 0);
  kfd_node_name("Navi31-XT_1", name);
  CHECK(strcmp(name, "navi31-xt_1") == 0);
  kfd_node_name("ABCDEFGHIJKLMNOPQRSTUVWXYZABCDEFGHIJ", name);
  CHECK(strlen(name) == 31 && strcmp(name, "abcdefghijklmnopqrstuvwxyzabcde") == 0);
  kfd_node_name("", name);
  CHECK(name[0] == '\0');
}

void test_files() {
  drivertest::DmaArena arena;
  ByteBuffer out(arena);
  CHECK(kfd_sysfs_generation_id(7, out) && text(out) == "7\n");
  CHECK(kfd_sysfs_gpu_id(0, out) && text(out) == "0\n");
  CHECK(kfd_sysfs_gpu_id(54321, out) && text(out) == "54321\n");
  CHECK(kfd_sysfs_name("gfx1100", out) && text(out) == "gfx1100\n");
  KfdSystemProperties sys;
  sys.platform_oem = 0x414D44;
  sys.platform_id = 0xFFFFFFFFFFFFFFFFull;
  sys.platform_rev = 2;
  CHECK(kfd_sysfs_system_properties(sys, out));
  CHECK(text(out) == "platform_oem 4279620\nplatform_id 18446744073709551615\nplatform_rev 2\n");

  // A CPU node: simd_count and array_count read 0, no GPU lines.
  KfdNodeProperties cpu;
  cpu.cpu_cores_count = 16;
  cpu.simd_count = 99;
  cpu.array_count = 5;
  cpu.mem_banks_count = 1;
  cpu.io_links_count = 1;
  cpu.max_engine_clk_ccompute = 5100;
  cpu.fw_version = 77;
  CHECK(kfd_sysfs_node_properties(cpu, out));
  const std::string want_cpu =
      "cpu_cores_count 16\nsimd_count 0\nmem_banks_count 1\ncaches_count 0\nio_links_count 1\np2p_links_count 0\n"
      "cpu_core_id_base 0\nsimd_id_base 0\nmax_waves_per_simd 0\nlds_size_in_kb 0\ngds_size_in_kb 0\nnum_gws 0\n"
      "wave_front_size 0\narray_count 0\nsimd_arrays_per_engine 0\ncu_per_simd_array 0\nsimd_per_cu 0\n"
      "max_slots_scratch_cu 0\ngfx_target_version 0\nvendor_id 0\ndevice_id 0\nlocation_id 0\ndomain 0\n"
      "drm_render_minor 0\nhive_id 0\nnum_sdma_engines 0\nnum_sdma_xgmi_engines 0\nnum_sdma_queues_per_engine 0\n"
      "num_cp_queues 0\ncwsr_size 0\nctl_stack_size 0\nmax_engine_clk_ccompute 5100\n";
  CHECK(text(out) == want_cpu);

  // A GPU node with every line.
  KfdNodeProperties gpu;
  gpu.gpu = true;
  gpu.simd_count = 24;
  gpu.mem_banks_count = 1;
  gpu.caches_count = 3;
  gpu.io_links_count = 1;
  gpu.p2p_links_count = 2;
  gpu.simd_id_base = 2147487744u;
  gpu.max_waves_per_simd = 16;
  gpu.lds_size_in_kb = 64;
  gpu.num_gws = 64;
  gpu.wave_front_size = 32;
  gpu.array_count = 2;
  gpu.num_xcc = 3;
  gpu.simd_arrays_per_engine = 2;
  gpu.cu_per_simd_array = 6;
  gpu.simd_per_cu = 2;
  gpu.max_slots_scratch_cu = 32;
  gpu.gfx_target_version = 110000;
  gpu.vendor_id = 0x1002;
  gpu.device_id = 0x15BF;
  gpu.location_id = 0xC300;
  gpu.drm_render_minor = 128;
  gpu.hive_id = 0x123456789ABCull;
  gpu.num_sdma_engines = 1;
  gpu.num_sdma_queues_per_engine = 6;
  gpu.num_cp_queues = 32;
  gpu.cwsr_size = 0x1E8000;
  gpu.ctl_stack_size = 0x3000;
  gpu.max_engine_clk_fcompute = 2700;
  gpu.fw_version = 2080;
  gpu.capability = 0x80000000u;
  gpu.capability2 = 1;
  gpu.debug_prop = 0x1FFFFFFFFull;
  gpu.sdma_fw_version = 21;
  gpu.unique_id = 99;
  gpu.max_engine_clk_ccompute = 5100;
  CHECK(kfd_sysfs_node_properties(gpu, out));
  const std::string want_gpu =
      "cpu_cores_count 0\nsimd_count 24\nmem_banks_count 1\ncaches_count 3\nio_links_count 1\np2p_links_count 2\n"
      "cpu_core_id_base 0\nsimd_id_base 2147487744\nmax_waves_per_simd 16\nlds_size_in_kb 64\ngds_size_in_kb 0\nnum_gws 64\n"
      "wave_front_size 32\narray_count 6\nsimd_arrays_per_engine 2\ncu_per_simd_array 6\nsimd_per_cu 2\n"
      "max_slots_scratch_cu 32\ngfx_target_version 110000\nvendor_id 4098\ndevice_id 5567\nlocation_id 49920\ndomain 0\n"
      "drm_render_minor 128\nhive_id 20015998343868\nnum_sdma_engines 1\nnum_sdma_xgmi_engines 0\nnum_sdma_queues_per_engine 6\n"
      "num_cp_queues 32\ncwsr_size 1998848\nctl_stack_size 12288\nmax_engine_clk_fcompute 2700\nlocal_mem_size 0\n"
      "fw_version 2080\ncapability 2147483648\ncapability2 1\ndebug_prop 8589934591\nsdma_fw_version 21\nunique_id 99\n"
      "num_xcc 3\nmax_engine_clk_ccompute 5100\n";
  CHECK(text(out) == want_gpu);

  KfdMemBankProperties bank;
  bank.heap_type = kfd::kHsaMemHeapTypeFbPrivate;
  bank.size_in_bytes = 0x400000000ull;
  bank.width = 64;
  bank.mem_clk_max = 2400;
  CHECK(kfd_sysfs_mem_bank_properties(bank, out));
  CHECK(text(out) == "heap_type 2\nsize_in_bytes 17179869184\nflags 0\nwidth 64\nmem_clk_max 2400\n");

  KfdCacheProperties cache;
  cache.processor_id_low = 2147487744u;
  cache.level = 2;
  cache.size = 2048;
  cache.cache_line_size = 128;
  cache.cache_lines_per_tag = 1;
  cache.association = 16;
  cache.latency = 1;
  cache.type = kfd::kHsaCacheTypeData | kfd::kHsaCacheTypeHsacu;
  CHECK(kfd_sysfs_cache_properties(cache, out));
  CHECK(text(out) == "processor_id_low 2147487744\nlevel 2\nsize 2048\ncache_line_size 128\ncache_lines_per_tag 1\n"
                     "association 16\nlatency 1\ntype 9\nsibling_map\n");
  const uint8_t map[2] = {0x05, 0x80};
  cache.sibling_map = ConstByteView(map, 2);
  CHECK(kfd_sysfs_cache_properties(cache, out));
  const std::string s = text(out);
  CHECK(s.size() > 32 && s.substr(s.find("sibling_map")) == "sibling_map 1,0,1,0,0,0,0,0,0,0,0,0,0,0,0,1\n");

  KfdIoLinkProperties link;
  link.type = kfd::kHsaIolinkTypePciexpress;
  link.version_major = 3;
  link.node_from = 1;
  link.node_to = 0;
  link.weight = 20;
  link.max_bandwidth = 0xFFFFFFFFu;
  link.recommended_sdma_engine_id_mask = 3;
  link.flags = kfd_iolink_atomic_flags(kfd::kHsaIolinkFlagsEnabled, true, false);
  CHECK(kfd_sysfs_iolink_properties(link, out));
  CHECK(text(out) == "type 2\nversion_major 3\nversion_minor 0\nnode_from 1\nnode_to 0\nweight 20\nmin_latency 0\nmax_latency 0\n"
                     "min_bandwidth 0\nmax_bandwidth 4294967295\nrecommended_transfer_size 0\nrecommended_sdma_engine_id_mask 3\n"
                     "flags 9\n");

  // More than one page of text (a 256-byte sibling map is 4096 characters) is refused.
  std::vector<uint8_t> big(256, 0xFF);
  cache.sibling_map = ConstByteView(big.data(), big.size());
  CHECK(!kfd_sysfs_cache_properties(cache, out));
  CHECK(out.size() <= kKfdSysfsPageBytes);
  // Out of memory at every growth step.
  for (uint32_t n = 0; n < 12; ++n) {
    drivertest::DmaArena failing;
    ByteBuffer b(failing);
    failing.fail_after(n);
    const bool ok = kfd_sysfs_node_properties(gpu, b);
    failing.clear_failures();
    if (ok) CHECK(text(b) == want_gpu);
  }
}

void test_node_list() {
  AmdCoreKfdTopology topo;
  CHECK(topo.add_cpu());
  CHECK(topo.add_cpu());
  CHECK(topo.generation() == 0);
  KfdGpuIdentity a;
  a.devfn = 0x08;
  a.device_id = 0x744C;
  a.bus = 3;
  a.local_mem_bytes = 0x600000000ull;
  const uint32_t hash = kfd_gpu_id_hash(a);
  const Optional<uint32_t> id_a = topo.add_gpu(a);
  CHECK(id_a.has_value() && *id_a == (hash == 0 ? 1u : hash));
  CHECK(topo.generation() == 1);
  CHECK(!topo.add_cpu());   // CPU nodes come first
  // The same identity again (two partitions that hash alike): the next free id.
  const Optional<uint32_t> id_b = topo.add_gpu(a);
  CHECK(id_b.has_value() && *id_b != *id_a && *id_b == ((*id_a + 1) & 0xFFFF ? (*id_a + 1) & 0xFFFF : 1));
  CHECK(topo.node_count() == 4);
  CHECK(*topo.node_gpu_id(0) == 0 && *topo.node_gpu_id(1) == 0 && *topo.node_gpu_id(2) == *id_a && *topo.node_gpu_id(3) == *id_b);
  CHECK(!topo.node_gpu_id(4).has_value());
  CHECK(*topo.node_of(*id_b) == 3);
  CHECK(!topo.node_of(0).has_value());
  CHECK(topo.remove_gpu(*id_a));
  CHECK(topo.generation() == 3);
  CHECK(topo.node_count() == 3 && *topo.node_of(*id_b) == 2);
  CHECK(!topo.remove_gpu(*id_a));
  CHECK(!topo.remove_gpu(0));   // CPU nodes are not GPUs
  CHECK(topo.generation() == 3);
  // The freed id is given out again.
  const Optional<uint32_t> id_c = topo.add_gpu(a);
  CHECK(id_c.has_value() && *id_c == *id_a);

  // Filling the list.
  AmdCoreKfdTopology full;
  uint32_t added = 0;
  for (uint32_t i = 0; i < kKfdTopologyMaxNodes + 5; ++i) {
    KfdGpuIdentity g;
    g.bus = static_cast<uint8_t>(i);
    g.devfn = i;
    if (full.add_gpu(g).has_value()) ++added;
  }
  CHECK(added == kKfdTopologyMaxNodes);
  CHECK(!full.add_cpu());

  // Several threads adding and removing GPUs: every id stays unique and the generation counts every change.
  AmdCoreKfdTopology shared;
  CHECK(shared.add_cpu());
  std::atomic<int> errors{0};
  std::vector<std::thread> threads;
  for (int t = 0; t < 4; ++t) {
    threads.emplace_back([&shared, &errors, t]() {
      for (int i = 0; i < 300; ++i) {
        KfdGpuIdentity g;
        g.domain = static_cast<uint32_t>(t);
        g.bus = static_cast<uint8_t>(i % 7);
        const Optional<uint32_t> id = shared.add_gpu(g);
        if (!id.has_value()) { ++errors; continue; }
        if (!shared.remove_gpu(*id)) ++errors;
      }
    });
  }
  for (std::thread& t : threads) t.join();
  CHECK(errors == 0);
  CHECK(shared.node_count() == 1);
  CHECK(shared.generation() == 4 * 300 * 2);
}

}  // namespace

int main() {
  test_added_properties();
  test_files();
  test_node_list();
  if (g_failed != 0) {
    printf("AmdCoreKfdTopologyTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdCoreKfdTopologyTest: all passed\n");
  return 0;
}
