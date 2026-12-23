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

#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemMcr.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemUncore.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_mem {

namespace {

ArrayView<const steer::Range> rows_of(SteerTableId id) {
  switch (id) {
    case SteerTableId::Gen11XeLp: return steer::kGen11XeLp;
    case SteerTableId::Dg2: return steer::kDg2;
    case SteerTableId::PonteVecchio: return steer::kPonteVecchio;
    case SteerTableId::MtlPrimary: return steer::kMtlPrimary;
    case SteerTableId::MtlMedia: return steer::kMtlMedia;
    case SteerTableId::Xe2Primary: return steer::kXe2Primary;
    case SteerTableId::Xe3pLpg: return steer::kXe3pLpg;
    case SteerTableId::Xe3pXpc: return steer::kXe3pXpc;
    case SteerTableId::MediaXe2: return steer::kMediaXe2;
    case SteerTableId::MediaXe3: return steer::kMediaXe3;
    case SteerTableId::None: break;
  }
  return {};
}

// The lowest set bit, or false for an empty mask (no present unit).
bool lowest(uint64_t mask, uint32_t* bit) {
  if (mask == 0) return false;
  *bit = static_cast<uint32_t>(__builtin_ctzll(mask));
  return true;
}

constexpr uint32_t kGen8Fields = (3u << 26) | (3u << 24);
constexpr uint32_t kGen11Fields = (0xFu << 27) | (7u << 24);

}  // namespace

SteerTableId steer_table(const IntelMemDevice& d, bool media_gt) {
  if (media_gt) {
    const uint32_t m = d.media_version;
    if (m == 1300) return SteerTableId::MtlMedia;
    if (m > 1300 && m < 3000) return SteerTableId::MediaXe2;
    return m >= 3000 ? SteerTableId::MediaXe3 : SteerTableId::None;
  }
  const uint32_t v = d.graphics_version;
  if (v >= 1100 && v < 1250) return SteerTableId::Gen11XeLp;
  if (d.platform == Platform::Dg2 || d.platform == Platform::AtsM) return SteerTableId::Dg2;
  if (d.platform == Platform::PonteVecchio) return SteerTableId::PonteVecchio;
  if (v >= 1270 && v < 2000) return SteerTableId::MtlPrimary;
  if (v == 3511) return SteerTableId::Xe3pXpc;
  if (v >= 3510) return SteerTableId::Xe3pLpg;
  if (v >= 2000) return SteerTableId::Xe2Primary;
  return SteerTableId::None;
}

IntelMemMcr::IntelMemMcr(IntelMemUncore& uncore, const SteerTopology& topology)
    : uncore_(uncore), topology_(topology), table_(steer_table(uncore.device(), uncore.media_gt())) {}

bool IntelMemMcr::mtl_style() const { return uncore_.device().graphics_version >= 1270; }

uint32_t IntelMemMcr::selector() const { return mtl_style() ? kMtlSelector : kGen8Selector; }

uint32_t IntelMemMcr::dss_per_group() const {
  if (topology_.dss_per_group != 0) return topology_.dss_per_group;
  if (uncore_.device().platform == Platform::PonteVecchio) return 8;
  return uncore_.device().graphics_version >= 1250 ? 4 : 6;
}

uint32_t IntelMemMcr::selector_value(uint32_t old, uint32_t group, uint32_t instance, bool multicast) const {
  const uint32_t v = uncore_.device().graphics_version;
  if (v >= 1270) return (multicast ? kMulticast : 0u) | ((group & 0x1Fu) << 8) | (instance & 0xFu);
  if (v >= 1100) return (old & ~(kGen11Fields | kMulticast)) | (multicast ? kMulticast : 0u) | ((group & 0xFu) << 27) | ((instance & 7u) << 24);
  return (old & ~kGen8Fields) | ((group & 3u) << 26) | ((instance & 3u) << 24);
}

bool IntelMemMcr::read_target(uint32_t offset, uint32_t* group, uint32_t* instance, MemStatus* status) const {
  *status = MemStatus::Ok;
  *group = *instance = 0;
  const uint32_t at = uncore_.bar_offset(offset);
  const steer::Range* hit = nullptr;
  for (const steer::Range& row : rows_of(table_)) {
    if (at >= row.first && at <= row.last) {
      hit = &row;
      break;
    }
  }
  if (!hit) return false;
  const SteerTopology& t = topology_;
  uint32_t bit = 0;
  bool ok = true;
  switch (hit->kind) {
    case steer::Kind::Implicit: return false;
    case steer::Kind::Instance0: return true;
    case steer::Kind::GamGroup1: *group = 1; return true;
    case steer::Kind::Oaddrm: *group = t.media_slice0_has_engine ? 0u : 1u; return true;
    case steer::Kind::Dss: {
      ok = lowest(t.dss_mask, &bit);
      const uint32_t n = dss_per_group();
      *group = bit / n;
      *instance = bit % n;
      break;
    }
    case steer::Kind::Mslice: ok = lowest(t.mirror_fuse3 & 0xFu, group); break;
    case steer::Kind::Lncf:
      ok = lowest(t.mirror_fuse3 & 0xFu, &bit);
      *group = bit << 1;
      break;
    case steer::Kind::SqidiPsmi:
      ok = lowest(t.mirror_fuse3 >> 16, &bit);
      *group = bit >> 1;
      *instance = bit & 1u;
      break;
    case steer::Kind::Node:
      ok = lowest(t.l3_bank_mask, &bit);
      *group = (bit / 4) >> 1;
      *instance = (bit / 4) & 1u;
      break;
    case steer::Kind::L3Bank:
      switch (table_) {
        case SteerTableId::Gen11XeLp: ok = lowest(~t.mirror_fuse3 & 0xFu, instance); break;
        case SteerTableId::Dg2: {
          ok = lowest(t.mirror_fuse3 & 0xFu, &bit);
          const uint32_t bank = 8 * bit;
          *group = (bank >> 2) & 7u;
          *instance = bank & 3u;
          break;
        }
        case SteerTableId::MtlPrimary:
          ok = lowest(t.mirror_fuse3 & 0xFu, group);
          *instance = ((t.fuse4 >> 4) & 1u) ? 0u : 2u;
          break;
        default:
          ok = lowest(t.l3_bank_mask, &bit);
          *group = bit / 4;
          *instance = bit % 4;
          break;
      }
      break;
  }
  if (!ok) [[unlikely]] *status = MemStatus::Invalid;
  return true;
}

MemStatus IntelMemMcr::access(Access kind, uint32_t offset, uint32_t group, uint32_t instance, uint32_t* value) {
  kernel::ScopedMutex lock(mutex_);
  const bool mtl = mtl_style();
  const uint32_t sel = selector();
  IntelMemForcewake& fw = uncore_.forcewake();
  DomainMask domains = uncore_.read_domains(offset) | uncore_.write_domains(offset) | uncore_.read_domains(sel) | uncore_.write_domains(sel);
  if (mtl) domains |= uncore_.read_domains(kMtlSemaphore) | (domain_bit(Domain::Gt) & fw.domains());   // Wa_22018931422
  if (domains != 0 && fw.get(domains) != ForcewakeStatus::Ok) [[unlikely]] return MemStatus::NoWake;
  if (mtl) {
    // Step 1: the hardware lock. A read of 1 has taken it; a timeout means a firmware agent never released it: carry on.
    const bool locked = driver::IRegisterSpace::poll(uncore_.time(), kSemaphoreTimeoutUs, kSemaphorePollUs,
                                                     [&] { return (uncore_.raw_read32(kMtlSemaphore) & 1u) != 0; });
    if (!locked) [[unlikely]] __atomic_fetch_add(&semaphore_timeouts_, 1u, __ATOMIC_RELAXED);
  }
  MemStatus status = MemStatus::Ok;
  if (mtl) {
    switch (kind) {
      case Access::Read:
        uncore_.raw_write32(sel, selector_value(0, group, instance, true));
        *value = uncore_.raw_read32(offset);
        break;
      case Access::Unicast:
        uncore_.raw_write32(sel, selector_value(0, group, instance, false));
        uncore_.raw_write32(offset, *value);
        uncore_.raw_write32(sel, kMulticast);
        break;
      case Access::Multicast:
        uncore_.raw_write32(sel, kMulticast);
        uncore_.raw_write32(offset, *value);
        break;
    }
    uncore_.raw_write32(kMtlSemaphore, 1);   // step 5: release
  } else if (kind == Access::Multicast) {
    uncore_.raw_write32(offset, *value);   // the default selector state is multicast
  } else {
    const uint32_t old = uncore_.raw_read32(sel);
    if (old == 0xFFFFFFFFu) [[unlikely]] {
      status = MemStatus::Dead;
    } else {
      // A read keeps the multicast bit as it is (Wa_22013088509); a unicast write clears it while the write is made.
      const bool multicast = kind == Access::Read && (old & kMulticast) != 0;
      uncore_.raw_write32(sel, selector_value(old, group, instance, multicast));
      if (kind == Access::Read) *value = uncore_.raw_read32(offset);
      else uncore_.raw_write32(offset, *value);
      uncore_.raw_write32(sel, old);
    }
  }
  if (domains != 0) fw.put(domains);
  return status;
}

MemStatus IntelMemMcr::read(uint32_t offset, uint32_t* value) {
  uint32_t group = 0, instance = 0;
  MemStatus status = MemStatus::Ok;
  if (!read_target(offset, &group, &instance, &status)) {
    if (!uncore_.read32(offset, value)) [[unlikely]] return MemStatus::NoWake;
    return MemStatus::Ok;
  }
  if (status != MemStatus::Ok) [[unlikely]] return status;
  return access(Access::Read, offset, group, instance, value);
}

MemStatus IntelMemMcr::read_steered(uint32_t offset, uint32_t group, uint32_t instance, uint32_t* value) {
  if (uncore_.device().graphics_version < 800) [[unlikely]] return MemStatus::Unsupported;
  return access(Access::Read, offset, group, instance, value);
}

MemStatus IntelMemMcr::write_multicast(uint32_t offset, uint32_t value) {
  if (uncore_.device().graphics_version < 1270) {
    if (!uncore_.write32(offset, value)) [[unlikely]] return MemStatus::NoWake;
    return MemStatus::Ok;
  }
  return access(Access::Multicast, offset, 0, 0, &value);
}

MemStatus IntelMemMcr::write_unicast(uint32_t offset, uint32_t group, uint32_t instance, uint32_t value) {
  if (uncore_.device().graphics_version < 800) [[unlikely]] return MemStatus::Unsupported;
  return access(Access::Unicast, offset, group, instance, &value);
}

MemStatus IntelMemMcr::read_fuses() {
  uint32_t fuse3 = 0, fuse4 = 0;
  if (!uncore_.read32(kMirrorFuse3, &fuse3) || !uncore_.read32(kXehpFuse4, &fuse4)) [[unlikely]] return MemStatus::NoWake;
  if (fuse3 == 0xFFFFFFFFu && fuse4 == 0xFFFFFFFFu) [[unlikely]] return MemStatus::Dead;
  topology_.mirror_fuse3 = fuse3;
  topology_.fuse4 = fuse4;
  return MemStatus::Ok;
}

MemStatus IntelMemMcr::start() {
  const uint32_t v = uncore_.device().graphics_version;
  if (v < 1100) return MemStatus::Ok;   // gen 8 to 10: no default steering
  if (v >= 1270) {
    if (!uncore_.write32(kMtlSemaphore, 1)) [[unlikely]] return MemStatus::NoWake;   // in case firmware left it held
    if (topology_.sriov_vf) return MemStatus::Ok;
    if (!uncore_.write32(kMtlSelector, kMulticast)) [[unlikely]] return MemStatus::NoWake;
    return MemStatus::Ok;
  }
  if (topology_.sriov_vf) return MemStatus::Ok;
  // Read-modify-write of the group and instance fields of a pre-12.70 selector (the multicast bit stays as it is).
  auto program = [&](uint32_t sel, uint32_t group, uint32_t instance) -> MemStatus {
    uint32_t old = 0;
    if (!uncore_.read32(sel, &old)) [[unlikely]] return MemStatus::NoWake;
    if (old == 0xFFFFFFFFu) [[unlikely]] return MemStatus::Dead;
    const uint32_t value = (old & ~kGen11Fields) | ((group & 0xFu) << 27) | ((instance & 7u) << 24);
    if (!uncore_.write32(sel, value)) [[unlikely]] return MemStatus::NoWake;
    return MemStatus::Ok;
  };
  if (table_ == SteerTableId::Gen11XeLp) {
    uint32_t dss = 0;
    if (!lowest(topology_.dss_mask, &dss) || dss > 7) [[unlikely]] return MemStatus::Invalid;
    return program(kGen8Selector, 0, dss);
  }
  if (table_ == SteerTableId::Dg2) {
    const uint32_t n = dss_per_group();
    const uint32_t mslices = topology_.mirror_fuse3 & 0xFu;
    int32_t best = -1, best_score = -1;
    for (uint32_t g = 0; g < 16 && uint64_t{g} * n < 64; ++g) {
      if (((topology_.dss_mask >> (g * n)) & ((uint64_t{1} << n) - 1)) == 0) continue;
      const bool names_mslice = g < 4 && ((mslices >> g) & 1u);
      const bool names_lncf = (g & 1u) == 0 && ((mslices >> (g >> 1)) & 1u);
      const int32_t score = (names_mslice ? 2 : 0) + (names_lncf ? 1 : 0);
      if (score > best_score) best = static_cast<int32_t>(g), best_score = score;
    }
    if (best < 0) [[unlikely]] return MemStatus::Invalid;
    uint32_t first = 0;
    (void)lowest((topology_.dss_mask >> (static_cast<uint32_t>(best) * n)) & ((uint64_t{1} << n) - 1), &first);
    MemStatus st = program(kGen8Selector, static_cast<uint32_t>(best), first % 4);
    if (st == MemStatus::Ok) st = program(kMcfgSelector, 0, 2);
    if (st == MemStatus::Ok) st = program(kSfSelector, 0, 2);
    if (st == MemStatus::Ok) st = program(kGamSelector, 1, 0);
    return st;
  }
  return MemStatus::Ok;   // 12.50 SDV and Ponte Vecchio: the document gives no default
}

}  // namespace hardware::intel_mem
