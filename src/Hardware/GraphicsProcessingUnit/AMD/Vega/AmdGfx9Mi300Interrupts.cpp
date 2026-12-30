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

#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9Mi300Interrupts.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreRegisterTables.hpp"

namespace hardware::amd_gfx9 {

namespace {

namespace clients = amd_core::reg::client_soc15;

// The logical number of a present physical instance: the present instances below it.
Optional<uint8_t> logical_of(uint32_t mask, uint32_t physical) {
  if (physical >= 32 || (mask & (1u << physical)) == 0) [[unlikely]] {
    return {};
  }
  return static_cast<uint8_t>(__builtin_popcount(mask & ((1u << physical) - 1u)));
}

// Client ID to SDMA slot within an AID (7.6); 0xFF for another client.
constexpr uint8_t sdma_slot(uint8_t client) {
  switch (client) {
    case clients::kSdma0: return 0;
    case clients::kSdma1: return 1;
    case clients::kAcp: return 2;   // SDMA2 shares client ID 0x01
    case clients::kDce: return 3;   // SDMA3 shares client ID 0x04
    default: return 0xFF;
  }
}

}  // namespace

Optional<Mi300IhNode> mi300_decode_ih_node(uint32_t node) {
  const uint32_t part = node & 3u;
  if (node >= kMi300IhNodeCount || part == 3) [[unlikely]] {
    return {};
  }
  Mi300IhNode out;
  out.aid = static_cast<uint8_t>(node / 4);
  out.xcd = part != 0;
  out.physical_xcc = out.xcd ? static_cast<uint8_t>(2 * out.aid + (part - 1)) : 0;
  return out;
}

Optional<uint8_t> mi300_xcc_ih_node(uint32_t physical_xcc) {
  if (physical_xcc >= kMi300MaxXcc) [[unlikely]] {
    return {};
  }
  return static_cast<uint8_t>(4 * (physical_xcc / 2) + 1 + (physical_xcc & 1));
}

Optional<uint8_t> mi300_aid_ih_node(uint32_t aid) {
  if (aid >= kMi300MaxAid) [[unlikely]] {
    return {};
  }
  return static_cast<uint8_t>(4 * aid);
}

bool mi300_release_retry_cam(driver::IRegisterSpace& doorbells, uint16_t cam_index) {
  const uint64_t offset = uint64_t{mi300_doorbell_dword(kMi300DoorbellIhRetryCam)} * 4;
  if (doorbells.length() < offset + 4) [[unlikely]] {
    return false;
  }
  doorbells.write32(offset, cam_index & kMi300RetryCamIndexMask);
  return true;
}

Optional<uint8_t> mi300_fault_hub(const Mi300Topology& topology, const amd_core::IvEntry& iv) {
  const Optional<Mi300IhNode> node = mi300_decode_ih_node(iv.node);
  if (!node.has_value()) [[unlikely]] {
    return {};
  }
  if (iv.client == clients::kVmc) {
    if ((topology.aid_mask() & (1u << node->aid)) == 0) [[unlikely]] {
      return {};
    }
    return static_cast<uint8_t>(kMi300MmHubBase + node->aid);
  }
  if (iv.client != clients::kUtcl2 || !node->xcd) [[unlikely]] {
    return {};
  }
  const Optional<uint8_t> logical = logical_of(topology.xcc_mask(), node->physical_xcc);
  if (!logical.has_value()) [[unlikely]] {
    return {};
  }
  return static_cast<uint8_t>(kMi300GfxHubBase + *logical);
}

bool mi300_partition_accepts(const Mi300Topology& topology, uint32_t partition, uint32_t bitmap, uint32_t vmid_mask,
                             const amd_core::IvEntry& iv) {
  if (topology.aid_count() <= 1) {
    return partition == 0;
  }
  const bool node_in = iv.node < 32 && ((bitmap >> iv.node) & 1u) != 0;
  const bool vmid_in = iv.vmid < 32 && ((vmid_mask >> iv.vmid) & 1u) != 0;
  return node_in & vmid_in;
}

Optional<uint8_t> mi300_cp_entry_xcc(const Mi300Topology& topology, const amd_core::IvEntry& iv) {
  const Optional<Mi300IhNode> node = mi300_decode_ih_node(iv.node);
  if (!node.has_value() || !node->xcd) [[unlikely]] {
    return {};
  }
  return logical_of(topology.xcc_mask(), node->physical_xcc);
}

Optional<uint8_t> mi300_sdma_entry_engine(const Mi300Topology& topology, const amd_core::IvEntry& iv, bool vf_xcc0_only) {
  const uint8_t slot = sdma_slot(iv.client);
  if (slot == 0xFF) [[unlikely]] {
    return {};
  }
  if (vf_xcc0_only) {
    // The VF's two engines report as SDMA2 and SDMA3.
    if (slot < 2) [[unlikely]] {
      return {};
    }
    const uint8_t engine = static_cast<uint8_t>(slot - 2);
    if (engine >= topology.sdma_count()) [[unlikely]] {
      return {};
    }
    return engine;
  }
  const Optional<Mi300IhNode> node = mi300_decode_ih_node(iv.node);
  if (!node.has_value()) [[unlikely]] {
    return {};
  }
  return logical_of(topology.sdma_mask(), slot + kMi300SdmaPerAid * node->aid);
}

Optional<uint32_t> mi300_osssys_base(const AmdGfx9Mi300Mmio& mmio) {
  return mmio.word(Mi300Block::kOsssys, 0, reg::Reg{0, 0});
}

}  // namespace hardware::amd_gfx9
