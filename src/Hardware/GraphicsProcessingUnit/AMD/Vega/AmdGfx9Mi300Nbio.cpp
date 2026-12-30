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

#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9Mi300Nbio.hpp"

namespace hardware::amd_gfx9 {

namespace {

namespace nb = reg::mi300::nbio;

constexpr uint32_t kAllOnes = 0xFFFFFFFFu;
constexpr uint32_t kRemapAddressMask = 0x7FFFCu;   // ADDRESS [18:2]

}  // namespace

Mi300Status AmdGfx9Mi300Nbio::common_init() {
  if (mmio_.status() != Mi300Status::kOk) [[unlikely]] {
    return mmio_.status();
  }
  const Mi300Topology& t = mmio_.topology();
  kernel::ScopedMutex guard(mutex_);
  // Vega.md 1.5: the doorbell fence of AID 0, then SHUB_SLV_MODE on every other AID (their own copy, through SMN).
  mmio_.write(Mi300Block::kNbio, 0, nb::kXccDoorbellFence, t.xcc_doorbell_fence_aid0());
  if (mmio_.read(Mi300Block::kNbio, 0, nb::kXccDoorbellFence) == kAllOnes) [[unlikely]] {
    return Mi300Status::kDeviceLost;
  }
  for (uint32_t aid = 1; aid < kMi300MaxAid; ++aid) {
    if ((t.aid_mask() & (1u << aid)) == 0) {
      continue;
    }
    uint32_t value = 0;
    if (!mmio_.nbio_aid_read(aid, nb::kXccDoorbellFence, &value) ||
        !mmio_.nbio_aid_write(aid, nb::kXccDoorbellFence, mi300_xcc_doorbell_fence_other_aid(value))) [[unlikely]] {
      return Mi300Status::kFirmware;
    }
  }
  mmio_.write(Mi300Block::kNbio, 0, nb::kBifcGfxIntMonitorMask, kMi300GfxIntMonitorMask);
  if (!config_.virtual_function) {
    // Bare metal: BACO_EN and BACO_DUMMY_EN off in each AID's BACO_CNTL (written only when either is set).
    for (uint32_t aid = 0; aid < kMi300MaxAid; ++aid) {
      if ((t.aid_mask() & (1u << aid)) == 0) {
        continue;
      }
      uint32_t value = 0;
      if (!mmio_.nbio_aid_read(aid, nb::kBifBx0BacoCntl, &value)) [[unlikely]] {
        return Mi300Status::kFirmware;
      }
      if ((value & kMi300BacoClearBits) != 0 && !mmio_.nbio_aid_write(aid, nb::kBifBx0BacoCntl, value & ~kMi300BacoClearBits)) [[unlikely]] {
        return Mi300Status::kFirmware;
      }
    }
  }
  // Vega.Mi300.md 3 step 1: the HDP flush remap (bare metal, 4 KiB pages), the doorbell aperture, then the SDMA routes.
  hdp_remapped_ = false;
  if (!config_.virtual_function && config_.cpu_page_bytes == kHdpRemapPageBytes) {
    mmio_.write(Mi300Block::kNbio, 0, nb::kBifBx0RemapHdpMemFlushCntl, kMi300HdpRemapMemFlushByte & kRemapAddressMask);
    mmio_.write(Mi300Block::kNbio, 0, nb::kBifBx0RemapHdpRegFlushCntl, kMi300HdpRemapRegFlushByte & kRemapAddressMask);
    hdp_remapped_ = true;
  }
  mmio_.write(Mi300Block::kNbio, 0, nb::kBifcDoorbellAccessEnPf, kMi300DoorbellAccessEnPf);
  (void)mmio_.update(Mi300Block::kNbio, 0, nb::kRccDev0Epf0RccDoorbellAperEn, 1u, 1u);
  if (config_.virtual_function) {
    return Mi300Status::kOk;
  }
  for (uint32_t e = 0; e < t.sdma_count(); ++e) {
    const Mi300Status s = sdma_range_locked(e);
    if (s != Mi300Status::kOk) [[unlikely]] {
      return s;
    }
  }
  return Mi300Status::kOk;
}

Mi300Status AmdGfx9Mi300Nbio::write_route(const Mi300DoorbellRoute& route) {
  // DOORBELL0_CTRL_ENTRY on NBIO 0 (segment 8), the S2A entry on the owning AID (segment 5).
  mmio_.write(Mi300Block::kNbio, 0, reg::Reg{8, route.doorbell0_register}, route.doorbell0_value);
  if (!mmio_.nbio_aid_write(route.s2a_aid, reg::Reg{5, route.s2a_register}, route.s2a_value)) [[unlikely]] {
    return Mi300Status::kFirmware;
  }
  return Mi300Status::kOk;
}

Mi300Status AmdGfx9Mi300Nbio::sdma_range_locked(uint32_t logical_engine) {
  const Optional<Mi300DoorbellRoute> route = mi300_sdma_doorbell_route(mmio_.topology(), logical_engine);
  if (!route.has_value()) [[unlikely]] {
    return Mi300Status::kBadConfig;
  }
  return write_route(*route);
}

Mi300Status AmdGfx9Mi300Nbio::set_sdma_doorbell_range(uint32_t logical_engine) {
  if (mmio_.status() != Mi300Status::kOk) [[unlikely]] {
    return mmio_.status();
  }
  if (logical_engine >= mmio_.topology().sdma_count()) [[unlikely]] {
    return Mi300Status::kBadConfig;
  }
  if (config_.virtual_function) {
    return Mi300Status::kOk;
  }
  kernel::ScopedMutex guard(mutex_);
  return sdma_range_locked(logical_engine);
}

Mi300Status AmdGfx9Mi300Nbio::set_all_sdma_doorbell_ranges() {
  if (mmio_.status() != Mi300Status::kOk) [[unlikely]] {
    return mmio_.status();
  }
  if (config_.virtual_function) {
    return Mi300Status::kOk;
  }
  kernel::ScopedMutex guard(mutex_);
  for (uint32_t e = 0; e < mmio_.topology().sdma_count(); ++e) {
    const Mi300Status s = sdma_range_locked(e);
    if (s != Mi300Status::kOk) [[unlikely]] {
      return s;
    }
  }
  return Mi300Status::kOk;
}

Mi300Status AmdGfx9Mi300Nbio::set_vcn_doorbell_range(Mi300Gc gc, uint32_t aid, uint32_t vcn_doorbell_dword) {
  if (mmio_.status() != Mi300Status::kOk) [[unlikely]] {
    return mmio_.status();
  }
  if (aid >= kMi300MaxAid || (mmio_.topology().aid_mask() & (1u << aid)) == 0) [[unlikely]] {
    return Mi300Status::kBadConfig;
  }
  const Optional<Mi300DoorbellRoute> route = mi300_vcn_doorbell_route(gc, aid, vcn_doorbell_dword);
  if (!route.has_value()) [[unlikely]] {
    return Mi300Status::kBadConfig;
  }
  if (config_.virtual_function) {
    return Mi300Status::kOk;
  }
  kernel::ScopedMutex guard(mutex_);
  return write_route(*route);
}

Mi300Status AmdGfx9Mi300Nbio::set_ih_doorbell_range(bool use_doorbell) {
  if (mmio_.status() != Mi300Status::kOk) [[unlikely]] {
    return mmio_.status();
  }
  if (config_.virtual_function) {
    return Mi300Status::kOk;
  }
  kernel::ScopedMutex guard(mutex_);
  return write_route(mi300_ih_doorbell_route(use_doorbell));
}

bool AmdGfx9Mi300Nbio::ih_doorbell_range(uint32_t ih_doorbell_index, bool enable) {
  // The IH route has a fixed offset (dword 0x340, 7.2): another IH doorbell cannot be routed.
  if (ih_doorbell_index != kMi300DoorbellIhRing0) [[unlikely]] {
    return false;
  }
  return set_ih_doorbell_range(enable) == Mi300Status::kOk;
}

Mi300Status AmdGfx9Mi300Nbio::program_interrupt_control(uint64_t dummy_page_bus_address) {
  if (mmio_.status() != Mi300Status::kOk) [[unlikely]] {
    return mmio_.status();
  }
  if ((dummy_page_bus_address & 0xFF) != 0 || (dummy_page_bus_address >> 40) != 0) [[unlikely]] {
    return Mi300Status::kBadConfig;
  }
  kernel::ScopedMutex guard(mutex_);
  mmio_.write(Mi300Block::kNbio, 0, nb::kBifBx0InterruptCntl2, static_cast<uint32_t>(dummy_page_bus_address >> 8));
  const uint32_t clear = nb::kBifBx0InterruptCntl_IhDummyRdOverride.mask() | nb::kBifBx0InterruptCntl_IhReqNonsnoopEn.mask();
  const uint32_t value = mmio_.update(Mi300Block::kNbio, 0, nb::kBifBx0InterruptCntl, clear, 0);
  if (value == kAllOnes) [[unlikely]] {
    return Mi300Status::kDeviceLost;
  }
  return Mi300Status::kOk;
}

Mi300Status AmdGfx9Mi300Nbio::set_selfring_aperture(bool enable, uint64_t doorbell_bus_address) {
  if (mmio_.status() != Mi300Status::kOk) [[unlikely]] {
    return mmio_.status();
  }
  if (config_.virtual_function) {
    return Mi300Status::kOk;
  }
  kernel::ScopedMutex guard(mutex_);
  if (!enable) {
    mmio_.write(Mi300Block::kNbio, 0, nb::kBifBxPf0DoorbellSelfringGpaAperCntl, 0);
    return Mi300Status::kOk;
  }
  mmio_.write(Mi300Block::kNbio, 0, nb::kBifBxPf0DoorbellSelfringGpaAperBaseLow, static_cast<uint32_t>(doorbell_bus_address));
  mmio_.write(Mi300Block::kNbio, 0, nb::kBifBxPf0DoorbellSelfringGpaAperBaseHigh, static_cast<uint32_t>(doorbell_bus_address >> 32));
  mmio_.write(Mi300Block::kNbio, 0, nb::kBifBxPf0DoorbellSelfringGpaAperCntl, kMi300SelfringCntlEnable);
  return Mi300Status::kOk;
}

Mi300Status AmdGfx9Mi300Nbio::fini() {
  if (mmio_.status() != Mi300Status::kOk) [[unlikely]] {
    return mmio_.status();
  }
  kernel::ScopedMutex guard(mutex_);
  (void)mmio_.update(Mi300Block::kNbio, 0, nb::kRccDev0Epf0RccDoorbellAperEn, 1u, 0u);
  if (!config_.virtual_function) {
    mmio_.write(Mi300Block::kNbio, 0, nb::kBifBxPf0DoorbellSelfringGpaAperCntl, 0);
  }
  return Mi300Status::kOk;
}

Optional<uint32_t> AmdGfx9Mi300Nbio::hdp_flush_word() const {
  if (hdp_remapped_) {
    return Optional<uint32_t>(kMi300HdpRemapMemFlushByte / 4);
  }
  return mmio_.word(Mi300Block::kNbio, 0, nb::kBifBxDev0Epf0Vf0HdpMemCoherencyFlushCntl);
}

void AmdGfx9Mi300Nbio::hdp_flush() {
  const Optional<uint32_t> w = hdp_flush_word();
  if (!w.has_value()) [[unlikely]] {
    return;
  }
  mmio_.core().write(*w, 0);
  (void)mmio_.read(Mi300Block::kNbio, 0, nb::kRccDev0Epf0RccConfigMemsize);   // posting read
}

}  // namespace hardware::amd_gfx9
