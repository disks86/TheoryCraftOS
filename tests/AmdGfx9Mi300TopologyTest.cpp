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

// Host test of the MI300 identification and topology (docs/Hardware/AMD/Vega.md 1.2, 1.5; Vega.Mi300.md 2.1-2.3, 7.1-7.2): GC version
// and external revision, GET_INST over every mask, AID presence, IH node mapping, compute/memory partition decode, validity,
// compatibility and the auto choice, CP_HYP_XCP_CTL and the PSP command, partition instance masks, doorbell layout 1, the NBIO 7.9
// routing words of every SDMA slot, IH and VCN, the SMN address and the packet register offset, each against the document's values,
// plus every out-of-range input.
#include <stdio.h>
#include <string.h>
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9Mi300Topology.hpp"

using namespace hardware::amd_gfx9;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

Mi300Topology topo(uint32_t xcc, uint32_t sdma, uint32_t vcn) {
  const Optional<Mi300Topology> t = Mi300Topology::create(xcc, sdma, vcn);
  CHECK(t.has_value());
  return t.has_value() ? *t : *Mi300Topology::create(1, 0, 0);
}

void test_identification() {
  CHECK(*mi300_gc_from_version(9, 4, 3) == Mi300Gc::k943);
  CHECK(*mi300_gc_from_version(9, 4, 4) == Mi300Gc::k944);
  CHECK(*mi300_gc_from_version(9, 5, 0) == Mi300Gc::k950);
  CHECK(!mi300_gc_from_version(9, 4, 2).has_value());
  CHECK(!mi300_gc_from_version(9, 0, 1).has_value());
  CHECK(!mi300_gc_from_version(10, 4, 3).has_value());
  CHECK(!mi300_gc_from_version(9, 5, 1).has_value());
  CHECK_EQ(mi300_external_revision(Mi300Gc::k943, 0), 0x46);
  CHECK_EQ(mi300_external_revision(Mi300Gc::k944, 2), 0x48);
  CHECK_EQ(mi300_external_revision(Mi300Gc::k950, 1), 0x51);
  CHECK_EQ(mi300_external_revision(Mi300Gc::k950, 0xFF), 0x14F);
  CHECK(strcmp(mi300_sdma_firmware(Mi300Gc::k943), "amdgpu/sdma_4_4_2.bin") == 0);
  CHECK(strcmp(mi300_sdma_firmware(Mi300Gc::k944), "amdgpu/sdma_4_4_4.bin") == 0);
  CHECK(strcmp(mi300_sdma_firmware(Mi300Gc::k950), "amdgpu/sdma_4_4_5.bin") == 0);
}

void test_instances() {
  CHECK_EQ(*mi300_physical_instance(0b10110100, 0), 2);
  CHECK_EQ(*mi300_physical_instance(0b10110100, 1), 4);
  CHECK_EQ(*mi300_physical_instance(0b10110100, 2), 5);
  CHECK_EQ(*mi300_physical_instance(0b10110100, 3), 7);
  CHECK(!mi300_physical_instance(0b10110100, 4).has_value());
  CHECK(!mi300_physical_instance(0, 0).has_value());
  CHECK_EQ(*mi300_physical_instance(0x80000000u, 0), 31);
  // Every mask of 8 bits: logical n is the n-th set bit.
  for (uint32_t mask = 1; mask < 256; ++mask) {
    uint32_t logical = 0;
    for (uint32_t bit = 0; bit < 8; ++bit) {
      if (mask & (1u << bit)) {
        CHECK_EQ(*mi300_physical_instance(mask, logical), bit);
        ++logical;
      }
    }
    CHECK(!mi300_physical_instance(mask, logical).has_value());
  }

  // Bad masks.
  CHECK(!Mi300Topology::create(0, 0xFFFF, 0xF).has_value());
  CHECK(!Mi300Topology::create(0x100, 0xFFFF, 0xF).has_value());
  CHECK(!Mi300Topology::create(0xFF, 0x10000, 0xF).has_value());
  CHECK(!Mi300Topology::create(0xFF, 0xFFFF, 0x10).has_value());

  // MI300X-like: 8 XCCs, 16 SDMA, 4 VCN.
  const Mi300Topology full = topo(0xFF, 0xFFFF, 0xF);
  CHECK_EQ(full.aid_mask(), 0xF);
  CHECK_EQ(full.xcc_count(), 8);
  CHECK_EQ(full.sdma_count(), 16);
  CHECK_EQ(full.vcn_count(), 4);
  CHECK_EQ(full.aid_count(), 4);
  CHECK_EQ(*full.sdma_aid(5), 1);
  CHECK_EQ(*full.sdma_aid(15), 3);
  CHECK(!full.sdma_aid(16).has_value());
  CHECK_EQ(*full.xcc_vm_hub(7), 7);
  CHECK(!full.xcc_vm_hub(8).has_value());
  CHECK_EQ(*full.sdma_vm_hub(0), 8);
  CHECK_EQ(*full.sdma_vm_hub(13), 11);
  CHECK_EQ(full.xcc_doorbell_fence_aid0(), 0);

  // AID presence: groups 0xF, 0x3 and 0xC count, others do not; AID 0 always.
  CHECK_EQ(topo(0x3, 0x0000, 0).aid_mask(), 0x1);
  CHECK_EQ(topo(0x3, 0x0030, 0).aid_mask(), 0x3);
  CHECK_EQ(topo(0x3, 0x00C0, 0).aid_mask(), 0x3);
  CHECK_EQ(topo(0x3, 0x0F00, 0).aid_mask(), 0x5);
  CHECK_EQ(topo(0x3, 0x1000, 0).aid_mask(), 0x1);
  CHECK_EQ(topo(0x3, 0x7000, 0).aid_mask(), 0x1);
  CHECK_EQ(topo(0x3, 0x6000, 0).aid_mask(), 0x1);
  CHECK_EQ(topo(0x3, 0x5000, 0).aid_mask(), 0x1);
  CHECK_EQ(topo(0x3, 0xC0F0, 0).aid_mask(), 0xB);

  // Harvested XCCs: logical numbering skips missing ones; the fence holds the absent ones.
  const Mi300Topology harvested = topo(0b11101101, 0x0F0F, 0x5);
  CHECK_EQ(harvested.xcc_count(), 6);
  CHECK_EQ(*harvested.physical_xcc(1), 2);
  CHECK_EQ(*harvested.physical_xcc(5), 7);
  CHECK_EQ(harvested.xcc_doorbell_fence_aid0(), 0b00010010);
  CHECK_EQ(*harvested.physical_sdma(4), 8);
  CHECK_EQ(*harvested.sdma_aid(4), 2);
  CHECK_EQ(*harvested.sdma_vm_hub(4), 10);

  // IH node mapping: (present XCCs among physical 0..node/2) - 1.
  CHECK_EQ(*harvested.ih_node_to_xcc(0), 0);   // physical 0
  CHECK_EQ(*harvested.ih_node_to_xcc(1), 0);
  CHECK_EQ(*harvested.ih_node_to_xcc(2), 0);   // physical 1 absent: still XCC 0
  CHECK_EQ(*harvested.ih_node_to_xcc(4), 1);   // physical 2
  CHECK_EQ(*harvested.ih_node_to_xcc(6), 2);   // physical 3
  CHECK_EQ(*harvested.ih_node_to_xcc(15), 5);  // physical 7
  CHECK(!harvested.ih_node_to_xcc(16).has_value());
  CHECK(!topo(0b10, 0, 0).ih_node_to_xcc(0).has_value());
  CHECK_EQ(*topo(0b10, 0, 0).ih_node_to_xcc(3), 0);

  CHECK_EQ(mi300_xcc_doorbell_fence_other_aid(0x3), 0x10003);
  CHECK_EQ(*mi300_smn_address(0x1E9F4, 1), 0x1E9F4ull + (1ull << 32) + (1ull << 34));
  CHECK_EQ(*mi300_smn_address(0x100, 3), 0x100ull + (3ull << 32) + (1ull << 34));
  CHECK(!mi300_smn_address(0x100, 0).has_value());
  CHECK(!mi300_smn_address(0x100, 4).has_value());
}

void test_partition_decode() {
  CHECK(*mi300_decode_compute_status(0x00) == Mi300ComputeMode::kSpx);
  CHECK(*mi300_decode_compute_status(0x10) == Mi300ComputeMode::kDpx);
  CHECK(*mi300_decode_compute_status(0x20) == Mi300ComputeMode::kTpx);
  CHECK(*mi300_decode_compute_status(0x30) == Mi300ComputeMode::kQpx);
  CHECK(*mi300_decode_compute_status(0x4F) == Mi300ComputeMode::kCpx);
  CHECK(*mi300_decode_compute_status(0xFFFFFF0F) == Mi300ComputeMode::kSpx);
  for (uint32_t m = 5; m < 16; ++m) CHECK(!mi300_decode_compute_status(m << 4).has_value());

  CHECK(*mi300_decode_xcp_ctl(8 << 3, 8) == Mi300ComputeMode::kSpx);
  CHECK(*mi300_decode_xcp_ctl(4 << 3, 8) == Mi300ComputeMode::kDpx);
  CHECK(*mi300_decode_xcp_ctl(2 << 3, 8) == Mi300ComputeMode::kQpx);
  CHECK(*mi300_decode_xcp_ctl((1 << 3) | 5, 8) == Mi300ComputeMode::kCpx);
  CHECK(*mi300_decode_xcp_ctl(2 << 3, 6) == Mi300ComputeMode::kTpx);
  CHECK(*mi300_decode_xcp_ctl(1 << 3, 1) == Mi300ComputeMode::kSpx);
  CHECK(*mi300_decode_xcp_ctl(1 << 3, 4) == Mi300ComputeMode::kCpx);
  CHECK(!mi300_decode_xcp_ctl(0, 8).has_value());
  CHECK(!mi300_decode_xcp_ctl(3 << 3, 8).has_value());
  CHECK(!mi300_decode_xcp_ctl(1 << 3, 0).has_value());
  CHECK(!mi300_decode_xcp_ctl(1 << 3, 9).has_value());

  const Mi300ComputeCaps caps = mi300_decode_compute_caps(0x1F | (0xA5u << 10));
  CHECK(caps.spx && caps.dpx && caps.tpx && caps.qpx && caps.cpx);
  CHECK_EQ(caps.cpx_availability, 0xA5);
  const Mi300ComputeCaps some = mi300_decode_compute_caps(0x11);
  CHECK(some.supports(Mi300ComputeMode::kSpx) && some.supports(Mi300ComputeMode::kCpx));
  CHECK(!some.supports(Mi300ComputeMode::kDpx) && !some.supports(Mi300ComputeMode::kTpx) && !some.supports(Mi300ComputeMode::kQpx));

  CHECK(mi300_decode_memory_status(0x010)->mode == Mi300MemoryMode::kNps1);
  CHECK(mi300_decode_memory_status(0x020)->mode == Mi300MemoryMode::kNps2);
  CHECK(mi300_decode_memory_status(0x040)->mode == Mi300MemoryMode::kNps3);
  CHECK(mi300_decode_memory_status(0x080)->mode == Mi300MemoryMode::kNps4);
  CHECK(mi300_decode_memory_status(0x200)->mode == Mi300MemoryMode::kNps6);
  CHECK(mi300_decode_memory_status(0x800)->mode == Mi300MemoryMode::kNps8);
  CHECK(mi300_decode_memory_status(0x0A0)->mode == Mi300MemoryMode::kNps2);  // lowest set bit wins
  CHECK(mi300_decode_memory_status(0x018)->change_requested);
  CHECK(!mi300_decode_memory_status(0x019)->change_requested);
  CHECK(!mi300_decode_memory_status(0x010)->change_requested);
  CHECK(!mi300_decode_memory_status(0x000).has_value());
  CHECK(!mi300_decode_memory_status(0x008).has_value());
  CHECK(!mi300_decode_memory_status(0x100).has_value());  // NPS5
  CHECK(!mi300_decode_memory_status(0x400).has_value());  // NPS7

  CHECK(mi300_memory_mode_supported(0x01, Mi300MemoryMode::kNps1));
  CHECK(!mi300_memory_mode_supported(0x01, Mi300MemoryMode::kNps2));
  CHECK(mi300_memory_mode_supported(0x08, Mi300MemoryMode::kNps4));
  CHECK(mi300_memory_mode_supported(0x20, Mi300MemoryMode::kNps6));
  CHECK(mi300_memory_mode_supported(0x80, Mi300MemoryMode::kNps8));
  CHECK(!mi300_memory_mode_supported(0x7F, Mi300MemoryMode::kNps8));
}

void test_partition_rules() {
  CHECK_EQ(*mi300_partition_count(Mi300ComputeMode::kSpx, 8), 1);
  CHECK_EQ(*mi300_partition_count(Mi300ComputeMode::kDpx, 8), 2);
  CHECK_EQ(*mi300_partition_count(Mi300ComputeMode::kTpx, 6), 3);
  CHECK_EQ(*mi300_partition_count(Mi300ComputeMode::kQpx, 8), 4);
  CHECK_EQ(*mi300_partition_count(Mi300ComputeMode::kCpx, 6), 6);
  CHECK(!mi300_partition_count(Mi300ComputeMode::kTpx, 8).has_value());
  CHECK(!mi300_partition_count(Mi300ComputeMode::kSpx, 0).has_value());
  CHECK(!mi300_partition_count(Mi300ComputeMode::kSpx, 9).has_value());
  CHECK_EQ(*mi300_xccs_per_partition(Mi300ComputeMode::kDpx, 8), 4);
  CHECK_EQ(*mi300_xccs_per_partition(Mi300ComputeMode::kCpx, 8), 1);

  const Mi300Gc g = Mi300Gc::k943;
  CHECK(mi300_modes_compatible(g, Mi300ComputeMode::kSpx, Mi300MemoryMode::kNps1));
  CHECK(!mi300_modes_compatible(g, Mi300ComputeMode::kSpx, Mi300MemoryMode::kNps2));
  CHECK(mi300_modes_compatible(g, Mi300ComputeMode::kDpx, Mi300MemoryMode::kNps2));
  CHECK(!mi300_modes_compatible(g, Mi300ComputeMode::kDpx, Mi300MemoryMode::kNps4));
  CHECK(mi300_modes_compatible(g, Mi300ComputeMode::kTpx, Mi300MemoryMode::kNps4));
  CHECK(!mi300_modes_compatible(g, Mi300ComputeMode::kTpx, Mi300MemoryMode::kNps2));
  CHECK(mi300_modes_compatible(g, Mi300ComputeMode::kQpx, Mi300MemoryMode::kNps4));
  CHECK(!mi300_modes_compatible(g, Mi300ComputeMode::kQpx, Mi300MemoryMode::kNps2));
  CHECK(!mi300_modes_compatible(Mi300Gc::k944, Mi300ComputeMode::kCpx, Mi300MemoryMode::kNps2));
  CHECK(mi300_modes_compatible(Mi300Gc::k950, Mi300ComputeMode::kCpx, Mi300MemoryMode::kNps2));
  CHECK(mi300_modes_compatible(Mi300Gc::k950, Mi300ComputeMode::kQpx, Mi300MemoryMode::kNps2));
  CHECK(!mi300_modes_compatible(Mi300Gc::k950, Mi300ComputeMode::kCpx, Mi300MemoryMode::kNps8));

  CHECK(mi300_compute_mode_valid(g, Mi300ComputeMode::kSpx, Mi300MemoryMode::kNps1, 3));
  CHECK(mi300_compute_mode_valid(g, Mi300ComputeMode::kDpx, Mi300MemoryMode::kNps1, 8));
  CHECK(mi300_compute_mode_valid(g, Mi300ComputeMode::kDpx, Mi300MemoryMode::kNps2, 4));
  CHECK(!mi300_compute_mode_valid(g, Mi300ComputeMode::kDpx, Mi300MemoryMode::kNps1, 6));
  CHECK(!mi300_compute_mode_valid(g, Mi300ComputeMode::kDpx, Mi300MemoryMode::kNps1, 2));
  CHECK(mi300_compute_mode_valid(g, Mi300ComputeMode::kTpx, Mi300MemoryMode::kNps1, 6));
  CHECK(!mi300_compute_mode_valid(g, Mi300ComputeMode::kTpx, Mi300MemoryMode::kNps1, 8));
  CHECK(mi300_compute_mode_valid(g, Mi300ComputeMode::kQpx, Mi300MemoryMode::kNps4, 8));
  CHECK(!mi300_compute_mode_valid(g, Mi300ComputeMode::kQpx, Mi300MemoryMode::kNps4, 4));
  CHECK(mi300_compute_mode_valid(g, Mi300ComputeMode::kCpx, Mi300MemoryMode::kNps4, 8));
  CHECK(!mi300_compute_mode_valid(g, Mi300ComputeMode::kCpx, Mi300MemoryMode::kNps1, 1));
  CHECK(!mi300_compute_mode_valid(g, Mi300ComputeMode::kCpx, Mi300MemoryMode::kNps2, 8));

  CHECK(*mi300_auto_compute_mode(g, Mi300MemoryMode::kNps1, 8, false) == Mi300ComputeMode::kSpx);
  CHECK(*mi300_auto_compute_mode(g, Mi300MemoryMode::kNps4, 4, false) == Mi300ComputeMode::kCpx);   // = XCCs
  CHECK(*mi300_auto_compute_mode(g, Mi300MemoryMode::kNps4, 8, false) == Mi300ComputeMode::kCpx);   // = XCCs / 2
  CHECK(!mi300_auto_compute_mode(g, Mi300MemoryMode::kNps4, 8, true).has_value());  // TPX invalid on 8 XCCs
  CHECK(!mi300_auto_compute_mode(g, Mi300MemoryMode::kNps2, 6, true).has_value());
  CHECK(*mi300_auto_compute_mode(g, Mi300MemoryMode::kNps2, 8, false) == Mi300ComputeMode::kDpx);
  CHECK(!mi300_auto_compute_mode(g, Mi300MemoryMode::kNps2, 8, true).has_value());
  CHECK(!mi300_auto_compute_mode(g, Mi300MemoryMode::kNps8, 4, false).has_value());

  for (uint32_t i = 0; i < 8; ++i) {
    CHECK_EQ(*mi300_xcp_ctl_value(Mi300ComputeMode::kSpx, 8, i), (8u << 3) | i);
    CHECK_EQ(*mi300_xcp_ctl_value(Mi300ComputeMode::kDpx, 8, i), (4u << 3) | (i % 4));
    CHECK_EQ(*mi300_xcp_ctl_value(Mi300ComputeMode::kQpx, 8, i), (2u << 3) | (i % 2));
    CHECK_EQ(*mi300_xcp_ctl_value(Mi300ComputeMode::kCpx, 8, i), 1u << 3);
    CHECK(*mi300_decode_xcp_ctl(*mi300_xcp_ctl_value(Mi300ComputeMode::kQpx, 8, i), 8) == Mi300ComputeMode::kQpx);
  }
  CHECK(!mi300_xcp_ctl_value(Mi300ComputeMode::kSpx, 8, 8).has_value());
  CHECK(!mi300_xcp_ctl_value(Mi300ComputeMode::kTpx, 8, 0).has_value());

  const Mi300SpatialPartitionCommand cpx = *mi300_spatial_partition_command(Mi300ComputeMode::kCpx, 8);
  CHECK_EQ(cpx.command_id, 0x27);
  CHECK_EQ(cpx.body[0], 8);
  CHECK_EQ(cpx.body[1] | cpx.body[2] | cpx.body[3], 0);
  CHECK_EQ(mi300_spatial_partition_command(Mi300ComputeMode::kDpx, 8)->body[0], 2);
  CHECK_EQ(mi300_spatial_partition_command(Mi300ComputeMode::kSpx, 8)->body[0], 1);
  CHECK(!mi300_spatial_partition_command(Mi300ComputeMode::kTpx, 4).has_value());
}

void test_partition_instances() {
  const Mi300Topology full = topo(0xFF, 0xFFFF, 0xF);
  const Mi300PartitionInstances spx = *mi300_partition_instances(full, Mi300ComputeMode::kSpx, 0);
  CHECK_EQ(spx.xcc_mask, 0xFF);
  CHECK_EQ(spx.sdma_mask, 0xFFFF);
  CHECK_EQ(spx.vcn_mask, 0xF);
  const Mi300PartitionInstances dpx1 = *mi300_partition_instances(full, Mi300ComputeMode::kDpx, 1);
  CHECK_EQ(dpx1.xcc_mask, 0xF0);
  CHECK_EQ(dpx1.sdma_mask, 0xFF00);
  CHECK_EQ(dpx1.vcn_mask, 0xC);
  // CPX on 8 XCCs: 2 SDMA each; 4 VCNs shared by pairs (q = p / 2).
  for (uint32_t p = 0; p < 8; ++p) {
    const Mi300PartitionInstances cpx = *mi300_partition_instances(full, Mi300ComputeMode::kCpx, p);
    CHECK_EQ(cpx.xcc_mask, 1u << p);
    CHECK_EQ(cpx.sdma_mask, 0x3u << (2 * p));
    CHECK_EQ(cpx.vcn_mask, 1u << (p / 2));
  }
  CHECK(!mi300_partition_instances(full, Mi300ComputeMode::kCpx, 8).has_value());
  CHECK(!mi300_partition_instances(full, Mi300ComputeMode::kTpx, 0).has_value());
  // TPX on 6 XCCs with 8 SDMA (ceil 8/3 = 3) and 2 VCNs (ceil 2/3 = 1; partitions exceed VCNs: q = p / (3 / 2) = p).
  const Mi300Topology six = topo(0x3F, 0x00FF, 0x3);
  const Mi300PartitionInstances t2 = *mi300_partition_instances(six, Mi300ComputeMode::kTpx, 2);
  CHECK_EQ(t2.xcc_mask, 0x30);
  CHECK_EQ(t2.sdma_mask, 0xC0);  // bits 6..8 clipped to the 8 engines
  CHECK_EQ(t2.vcn_mask, 0x0);    // q = 2 lies past the 2 VCNs
  const Mi300PartitionInstances t1 = *mi300_partition_instances(six, Mi300ComputeMode::kTpx, 1);
  CHECK_EQ(t1.sdma_mask, 0x38);
  CHECK_EQ(t1.vcn_mask, 0x2);
  // No SDMA or VCN at all.
  const Mi300PartitionInstances bare = *mi300_partition_instances(topo(0x3, 0, 0), Mi300ComputeMode::kCpx, 1);
  CHECK_EQ(bare.xcc_mask, 0x2);
  CHECK_EQ(bare.sdma_mask, 0);
  CHECK_EQ(bare.vcn_mask, 0);

  CHECK_EQ(*mi300_partition_memory_range(Mi300ComputeMode::kSpx, Mi300MemoryMode::kNps1, 8, 0), 0);
  CHECK_EQ(*mi300_partition_memory_range(Mi300ComputeMode::kDpx, Mi300MemoryMode::kNps2, 8, 1), 1);
  CHECK_EQ(*mi300_partition_memory_range(Mi300ComputeMode::kDpx, Mi300MemoryMode::kNps1, 8, 1), 0);
  for (uint32_t p = 0; p < 8; ++p) {
    CHECK_EQ(*mi300_partition_memory_range(Mi300ComputeMode::kCpx, Mi300MemoryMode::kNps4, 8, p), p / 2);
  }
  CHECK(!mi300_partition_memory_range(Mi300ComputeMode::kSpx, Mi300MemoryMode::kNps2, 8, 0).has_value());
  CHECK(!mi300_partition_memory_range(Mi300ComputeMode::kTpx, Mi300MemoryMode::kNps2, 6, 0).has_value());
  CHECK(!mi300_partition_memory_range(Mi300ComputeMode::kCpx, Mi300MemoryMode::kNps4, 8, 8).has_value());
}

void test_doorbells() {
  for (uint32_t n = 0; n < 8; ++n) {
    CHECK_EQ(*mi300_doorbell_kiq(n), 0x20 * n);
    CHECK_EQ(*mi300_doorbell_hiq(n), 0x20 * n + 1);
    CHECK_EQ(*mi300_doorbell_diq(n), 0x20 * n + 2);
    for (uint32_t r = 0; r < 8; ++r) CHECK_EQ(*mi300_doorbell_kernel_compute_ring(n, r), 0x008 + 0x20 * n + r);
    CHECK(!mi300_doorbell_kernel_compute_ring(n, 8).has_value());
    CHECK_EQ(*mi300_doorbell_user_queue_first(n), 0x010 + 0x20 * n);
    CHECK_EQ(*mi300_doorbell_user_queue_last(n), 0x01F + 0x20 * n);
    CHECK(*mi300_doorbell_user_queue_last(n) < kMi300DoorbellSdmaFirst);
  }
  CHECK(!mi300_doorbell_kiq(8).has_value());
  CHECK(!mi300_doorbell_hiq(8).has_value());
  CHECK(!mi300_doorbell_diq(8).has_value());
  CHECK(!mi300_doorbell_user_queue_first(8).has_value());
  for (uint32_t e = 0; e < 16; ++e) {
    CHECK_EQ(*mi300_doorbell_sdma(e), 0x100 + 10 * e);
    CHECK_EQ(mi300_doorbell_dword(*mi300_doorbell_sdma(e)), 0x200 + 20 * e);
    CHECK(*mi300_doorbell_sdma(e) + kMi300DoorbellSdmaStride - 1 <= kMi300DoorbellSdmaLast);
  }
  CHECK(!mi300_doorbell_sdma(16).has_value());
  CHECK_EQ(mi300_doorbell_dword(kMi300DoorbellIhRing0), 0x340);
  CHECK_EQ(mi300_doorbell_dword(kMi300DoorbellIhRing1), 0x342);
  CHECK_EQ(mi300_doorbell_dword(kMi300DoorbellIhRetryCam), 0x346);
  CHECK_EQ(kMi300DoorbellVcnLast, kMi300DoorbellMaxAssignment);
}

void test_routing() {
  Mi300S2aEntry all;
  all.enable = true;
  all.awid = 0x1F;
  all.fence_enable = true;
  all.range_offset = 0x3FF;
  all.range_size = 0xFF;
  all.awaddr_31_28 = 0xF;
  CHECK_EQ(mi300_s2a_value(all), 0xF1FFFFFFu);  // bits 25-27 stay clear
  CHECK_EQ(*mi300_doorbell0_value(0x3FF, 0x1F, 0x1F), 0x001F7FFFu);
  CHECK(!mi300_doorbell0_value(0x400, 0, 0).has_value());
  CHECK(!mi300_doorbell0_value(0, 0x20, 0).has_value());
  CHECK(!mi300_doorbell0_value(0, 0, 0x20).has_value());

  struct Expect {
    uint32_t d0_entry, s2a_entry, awid, offset, awaddr;
  };
  const Expect slots[4] = {{1, 1, 0xE, 0xE, 0x1}, {2, 2, 0x8, 0x8, 0x2}, {3, 5, 0x9, 0x9, 0x8}, {4, 6, 0xA, 0xA, 0x9}};
  const Mi300Topology full = topo(0xFF, 0xFFFF, 0xF);
  for (uint32_t e = 0; e < 16; ++e) {
    const Mi300DoorbellRoute r = *mi300_sdma_doorbell_route(full, e);
    const Expect& x = slots[e % 4];
    const uint32_t aid = e / 4;
    CHECK_EQ(r.doorbell0_register, 0xCD00 + x.d0_entry + 4 * aid);
    CHECK_EQ(r.doorbell0_value, (0x200 + 20 * e) | (20u << 10));
    CHECK_EQ(r.s2a_aid, aid);
    CHECK_EQ(r.s2a_register, 0x7A80 + x.s2a_entry);
    CHECK_EQ(r.s2a_value, 1u | (x.awid << 1) | (x.offset << 7) | (20u << 17) | (x.awaddr << 28));
  }
  CHECK(!mi300_sdma_doorbell_route(full, 16).has_value());
  // Harvested SDMA: logical 4 is physical 8 (AID 2, slot 0); its doorbell is still logical.
  const Mi300DoorbellRoute h = *mi300_sdma_doorbell_route(topo(0x3, 0x0F0F, 0), 4);
  CHECK_EQ(h.doorbell0_register, 0xCD00 + 1 + 8);
  CHECK_EQ(h.doorbell0_value, (0x200 + 80) | (20u << 10));
  CHECK_EQ(h.s2a_aid, 2);
  CHECK_EQ(h.s2a_register, 0x7A81);
  CHECK(!mi300_sdma_doorbell_route(topo(0x3, 0, 0), 0).has_value());

  const Mi300DoorbellRoute ih = mi300_ih_doorbell_route(true);
  CHECK_EQ(ih.doorbell0_register, 0xCD00);
  CHECK_EQ(ih.doorbell0_value, 0x340 | (8u << 10));
  CHECK_EQ(ih.s2a_aid, 0);
  CHECK_EQ(ih.s2a_register, 0x7A83);
  CHECK_EQ(ih.s2a_value, 1u | (8u << 17));
  const Mi300DoorbellRoute ih_off = mi300_ih_doorbell_route(false);
  CHECK_EQ(ih_off.doorbell0_value, 0x340);
  CHECK_EQ(ih_off.s2a_value, 1u);

  const Mi300DoorbellRoute v0 = *mi300_vcn_doorbell_route(Mi300Gc::k943, 0, 0x360);
  CHECK_EQ(v0.doorbell0_register, 0xCD11);
  CHECK_EQ(v0.doorbell0_value, 0x360 | (9u << 10));
  CHECK_EQ(v0.s2a_register, 0x7A84);
  CHECK_EQ(v0.s2a_value, 1u | (4u << 1) | (4u << 7) | (9u << 17) | (4u << 28));
  const Mi300DoorbellRoute v2 = *mi300_vcn_doorbell_route(Mi300Gc::k950, 2, 0x380);
  CHECK_EQ(v2.doorbell0_register, 0xCD13);
  CHECK_EQ(v2.doorbell0_value, 0x380 | (0xBu << 10) | (4u << 16));
  CHECK_EQ(v2.s2a_aid, 2);
  CHECK_EQ(v2.s2a_value, 1u | (4u << 1) | (4u << 7) | (0xBu << 17) | (4u << 28));
  CHECK(!mi300_vcn_doorbell_route(Mi300Gc::k943, 4, 0x360).has_value());
  CHECK(!mi300_vcn_doorbell_route(Mi300Gc::k943, 0, 0x400).has_value());
}

void test_packet_offsets_and_golden() {
  CHECK_EQ(mi300_packet_register_offset(0x1FFF), 0x1FFF);
  CHECK_EQ(mi300_packet_register_offset(0x2000), 0x2000);
  CHECK_EQ(mi300_packet_register_offset(0x33FF), 0x33FF);
  CHECK_EQ(mi300_packet_register_offset(0x3400), 0x3400);
  CHECK_EQ(mi300_packet_register_offset(0x9FFF), 0x9FFF);
  CHECK_EQ(mi300_packet_register_offset(0xA000), 0xA000);
  CHECK_EQ(mi300_packet_register_offset(0x12345), 0x2345);  // low 0x2345: local
  CHECK_EQ(mi300_packet_register_offset(0x52345), 0x2345);
  CHECK_EQ(mi300_packet_register_offset(0x4A100), 0xA100);
  CHECK_EQ(mi300_packet_register_offset(0x43400), 0x43400);
  CHECK_EQ(mi300_packet_register_offset(0x1FFFF), 0xFFFF);
  CHECK_EQ(mi300_tcp_utcl1_cntl2(0xABCDEF55u), 0xABCDEF01u);
  CHECK_EQ(mi300_tcp_utcl1_cntl2(0), 1);
  CHECK_EQ(kMi300GbAddrConfig, 0x2A114042u);
  CHECK_EQ(kMi300RegGbAddrConfig, 0x063E);
  CHECK_EQ(kMi300RegTcpUtcl1Cntl2, 0x12B6);
}

}  // namespace

int main() {
  test_identification();
  test_instances();
  test_partition_decode();
  test_partition_rules();
  test_partition_instances();
  test_doorbells();
  test_routing();
  test_packet_offsets_and_golden();
  if (g_failed) {
    printf("AmdGfx9Mi300TopologyTest: %d failure(s)\n", g_failed);
    return 1;
  }
  printf("AmdGfx9Mi300TopologyTest: all passed\n");
  return 0;
}
