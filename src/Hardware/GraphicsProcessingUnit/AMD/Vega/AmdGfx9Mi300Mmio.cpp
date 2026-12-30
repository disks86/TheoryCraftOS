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

#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9Mi300Mmio.hpp"

namespace hardware::amd_gfx9 {

namespace {

constexpr uint32_t kAllOnes = 0xFFFFFFFFu;
// The highest segment each block's generated registers use, plus one (Vega.Mi300Registers.md).
constexpr uint8_t kGcSegments = 2;
constexpr uint8_t kMmhubSegments = 1;
constexpr uint8_t kSdmaSegments = 1;
constexpr uint8_t kOsssysSegments = 1;
constexpr uint8_t kNbioSegments = 9;
constexpr uint8_t kNbioSegment8 = 8;
constexpr uint32_t kMaxSmnWord = 0x40000000u;   // the byte offset must fit the 32 low bits of the SMN address

bool covers(const Mi300InstanceBases& b, uint8_t segments) { return b.count >= segments; }

// Copies the bases of one discovery entry (at most amd_core::kMaxSegments of them).
bool copy_entry(const amd_core::DiscoveryTable& table, amd_core::Ip ip, uint8_t instance, Mi300InstanceBases* out) {
  const amd_core::IpEntry* e = table.find(ip, instance);
  if (e == nullptr) [[unlikely]] return false;
  const uint8_t n = e->base_count < kMi300MaxSegments ? e->base_count : kMi300MaxSegments;
  out->count = n;
  for (uint8_t s = 0; s < n; ++s) out->base[s] = e->base[s];
  return true;
}

}  // namespace

const char* mi300_status_name(Mi300Status status) {
  switch (status) {
    case Mi300Status::kOk: return "ok";
    case Mi300Status::kBadConfig: return "bad configuration";
    case Mi300Status::kMissingBase: return "missing discovery base";
    case Mi300Status::kTimeout: return "timeout";
    case Mi300Status::kDeviceLost: return "device lost";
    case Mi300Status::kFirmware: return "firmware refused";
    case Mi300Status::kNotSupported: return "not supported";
  }
  return "?";
}

Mi300Status mi300_check_bases(const Mi300Bases& bases, const Mi300Topology& topology) {
  if (topology.xcc_mask() == 0) [[unlikely]] return Mi300Status::kBadConfig;
  for (uint32_t x = 0; x < kMi300MaxXcc; ++x) {
    if ((topology.xcc_mask() >> x) & 1u) {
      if (!covers(bases.gc[x], kGcSegments)) [[unlikely]] return Mi300Status::kMissingBase;
    }
  }
  for (uint32_t a = 0; a < kMi300MaxAid; ++a) {
    if ((topology.aid_mask() >> a) & 1u) {
      if (!covers(bases.mmhub[a], kMmhubSegments)) [[unlikely]] return Mi300Status::kMissingBase;
    }
  }
  for (uint32_t d = 0; d < kMi300MaxSdma; ++d) {
    if ((topology.sdma_mask() >> d) & 1u) {
      if (!covers(bases.sdma[d], kSdmaSegments)) [[unlikely]] return Mi300Status::kMissingBase;
    }
  }
  if (!covers(bases.osssys, kOsssysSegments) || !covers(bases.nbio, kNbioSegments)) [[unlikely]] return Mi300Status::kMissingBase;
  return Mi300Status::kOk;
}

Mi300Status mi300_bases_from_discovery(const amd_core::DiscoveryTable& table, const Mi300Topology& topology,
                                       Optional<uint32_t> nbio_segment8, Mi300Bases* out) {
  if (!table.valid) [[unlikely]] return Mi300Status::kBadConfig;
  Mi300Bases b;
  for (uint32_t x = 0; x < kMi300MaxXcc; ++x) {
    if (((topology.xcc_mask() >> x) & 1u) && !copy_entry(table, amd_core::Ip::kGc, static_cast<uint8_t>(x), &b.gc[x])) [[unlikely]] {
      return Mi300Status::kMissingBase;
    }
  }
  for (uint32_t a = 0; a < kMi300MaxAid; ++a) {
    if (((topology.aid_mask() >> a) & 1u) && !copy_entry(table, amd_core::Ip::kMmhub, static_cast<uint8_t>(a), &b.mmhub[a])) [[unlikely]] {
      return Mi300Status::kMissingBase;
    }
  }
  for (uint32_t d = 0; d < kMi300MaxSdma; ++d) {
    if (((topology.sdma_mask() >> d) & 1u) && !copy_entry(table, amd_core::Ip::kSdma0, static_cast<uint8_t>(d), &b.sdma[d])) [[unlikely]] {
      return Mi300Status::kMissingBase;
    }
  }
  if (!copy_entry(table, amd_core::Ip::kOsssys, 0, &b.osssys) || !copy_entry(table, amd_core::Ip::kNbio, 0, &b.nbio)) [[unlikely]] {
    return Mi300Status::kMissingBase;
  }
  // Segment 8 of NBIO 7.9 is past what AmdgpuCore keeps per entry (G-MI300SEG8): it must be supplied, after segments 0-7.
  if (b.nbio.count < kNbioSegment8 || !nbio_segment8.has_value()) [[unlikely]] return Mi300Status::kMissingBase;
  b.nbio.base[kNbioSegment8] = *nbio_segment8;
  b.nbio.count = kNbioSegment8 + 1;
  const Mi300Status s = mi300_check_bases(b, topology);
  if (s != Mi300Status::kOk) [[unlikely]] return s;
  *out = b;
  return Mi300Status::kOk;
}

AmdGfx9Mi300Mmio::AmdGfx9Mi300Mmio(amd_core::AmdCoreMmio& mmio, const Mi300Topology& topology, const Mi300Bases& bases)
    : mmio_(mmio), topology_(topology), bases_(bases), status_(mi300_check_bases(bases, topology)) {
  if (status_ != Mi300Status::kOk) [[unlikely]] return;
  // The NBIO 7.9 indirect pair (segment 0: PCIE_INDEX2 0x0E, PCIE_DATA2 0x0F, PCIE_INDEX2_HI 0x11) for the SMN path of 2.1.
  const uint32_t nb0 = bases_.nbio.base[0];
  mmio_.set_pcie_pair(nb0 + reg::mi300::nbio::kBifBx0PcieIndex2.offset, nb0 + reg::mi300::nbio::kBifBx0PcieData2.offset,
                      nb0 + reg::mi300::nbio::kBifBx0PcieIndex2Hi.offset);
}

const Mi300InstanceBases* AmdGfx9Mi300Mmio::instance(Mi300Block block, uint32_t n) const {
  switch (block) {
    case Mi300Block::kGc: return (n < kMi300MaxXcc && ((topology_.xcc_mask() >> n) & 1u)) ? &bases_.gc[n] : nullptr;
    case Mi300Block::kMmhub: return (n < kMi300MaxAid && ((topology_.aid_mask() >> n) & 1u)) ? &bases_.mmhub[n] : nullptr;
    case Mi300Block::kSdma: return (n < kMi300MaxSdma && ((topology_.sdma_mask() >> n) & 1u)) ? &bases_.sdma[n] : nullptr;
    case Mi300Block::kOsssys: return n == 0 ? &bases_.osssys : nullptr;
    case Mi300Block::kNbio: return n == 0 ? &bases_.nbio : nullptr;
  }
  return nullptr;
}

Optional<uint32_t> AmdGfx9Mi300Mmio::word(Mi300Block block, uint32_t n, reg::Reg r) const {
  if (status_ != Mi300Status::kOk || !r.present()) [[unlikely]] return {};
  const Mi300InstanceBases* b = instance(block, n);
  if (b == nullptr || r.segment >= b->count) [[unlikely]] return {};
  return b->base[r.segment] + r.offset;
}

uint32_t AmdGfx9Mi300Mmio::read(Mi300Block block, uint32_t n, reg::Reg r) {
  const Optional<uint32_t> w = word(block, n, r);
  if (!w.has_value()) [[unlikely]] {
    __atomic_add_fetch(&misses_, 1u, __ATOMIC_RELAXED);
    return kAllOnes;
  }
  return mmio_.read(*w);
}

void AmdGfx9Mi300Mmio::write(Mi300Block block, uint32_t n, reg::Reg r, uint32_t value) {
  const Optional<uint32_t> w = word(block, n, r);
  if (!w.has_value()) [[unlikely]] {
    __atomic_add_fetch(&misses_, 1u, __ATOMIC_RELAXED);
    return;
  }
  mmio_.write(*w, value);
}

uint32_t AmdGfx9Mi300Mmio::update(Mi300Block block, uint32_t n, reg::Reg r, uint32_t mask, uint32_t value) {
  const Optional<uint32_t> w = word(block, n, r);
  if (!w.has_value()) [[unlikely]] {
    __atomic_add_fetch(&misses_, 1u, __ATOMIC_RELAXED);
    return kAllOnes;
  }
  return mmio_.update(*w, mask, value);
}

Mi300Status AmdGfx9Mi300Mmio::wait(Mi300Block block, uint32_t n, reg::Reg r, uint32_t mask, uint32_t expected) {
  const Optional<uint32_t> w = word(block, n, r);
  if (!w.has_value()) [[unlikely]] {
    __atomic_add_fetch(&misses_, 1u, __ATOMIC_RELAXED);
    return Mi300Status::kBadConfig;
  }
  uint32_t last = 0;
  const bool done = mmio_.wait(*w, mask, expected, amd_core::AmdCoreMmio::kWaitIterations, &last);
  if (last == kAllOnes && (expected & mask) != mask) [[unlikely]] return Mi300Status::kDeviceLost;
  if (!done) [[unlikely]] return Mi300Status::kTimeout;
  return Mi300Status::kOk;
}

bool AmdGfx9Mi300Mmio::nbio_aid_read(uint32_t aid, reg::Reg r, uint32_t* value) {
  if (aid >= kMi300MaxAid || !((topology_.aid_mask() >> aid) & 1u)) [[unlikely]] return false;
  const Optional<uint32_t> w = word(Mi300Block::kNbio, 0, r);
  if (!w.has_value()) [[unlikely]] return false;
  if (aid == 0) {
    *value = mmio_.read(*w);
    return true;
  }
  if (*w >= kMaxSmnWord) [[unlikely]] return false;
  const Optional<uint64_t> smn = mi300_smn_address(*w * 4u, aid);
  if (!smn.has_value()) [[unlikely]] return false;
  return mmio_.pcie_read(*smn, value);
}

bool AmdGfx9Mi300Mmio::nbio_aid_write(uint32_t aid, reg::Reg r, uint32_t value) {
  if (aid >= kMi300MaxAid || !((topology_.aid_mask() >> aid) & 1u)) [[unlikely]] return false;
  const Optional<uint32_t> w = word(Mi300Block::kNbio, 0, r);
  if (!w.has_value()) [[unlikely]] return false;
  if (aid == 0) {
    mmio_.write(*w, value);
    return true;
  }
  if (*w >= kMaxSmnWord) [[unlikely]] return false;
  const Optional<uint64_t> smn = mi300_smn_address(*w * 4u, aid);
  if (!smn.has_value()) [[unlikely]] return false;
  return mmio_.pcie_write(*smn, value);
}

}  // namespace hardware::amd_gfx9
