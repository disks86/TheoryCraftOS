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

// The SR-IOV virtual function of Navi 12 (docs/Hardware/AMD/Navi1x.md 6.8, 14.4; AmdgpuCore.md 6.7 and 6.8): exclusive access from the
// host through amd_core's "NV" mailbox (AmdCoreVfMailbox) for initialisation, teardown and reset, the host's init data, the access path
// of every register access (amd_core's vf_route: direct, the RLC-guarded exchange of AmdCoreRlcg, or the KIQ in runtime mode), the
// mailbox interrupt enable (MAILBOX_INT_CNTL bits 0 and 1) and its two IH sources on client BIF (135 message received, 138 host
// acknowledged), and the function-level reset the host announces with FLR_NOTIFICATION.
//
// What is the unit's: the GC 10.1 RLCG registers of the 6.8 table (resolved from the generated register header), the mapping of the IH
// sources, and the order of the access requests around the unit's bring-up. The protocol itself is amd_core's.
//
// Concurrency: the capability word is written by the exclusive-access calls under one kernel::Mutex and read with atomic loads by the
// routing (any thread). The interrupt half only reads RCV_DW0 and sets an atomic flag; the reset itself runs in the thread half.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreSriov.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xKiq.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xRegisters.hpp"
#include "Kernel/Sync.hpp"

namespace hardware::amd_navi1x {

// 6.8: the RLCG registers of GC 10.1 as dword indices (SCRATCH_REG0..3 at 0xC040..0xC043, GRBM_GFX_CNTL GC segment 0 word 0x0DC2,
// GRBM_GFX_INDEX segment 1 word 0x2200, RLC_SPARE_INT segment 1 word 0x4CCC).
constexpr amd_core::RlcgRegisters vf_rlcg_registers() {
  amd_core::RlcgRegisters r;
  r.scratch0 = reg::gc::kScratchReg0 / 4;
  r.scratch1 = reg::gc::kScratchReg1 / 4;
  r.scratch2 = reg::gc::kScratchReg2 / 4;
  r.scratch3 = reg::gc::kScratchReg3 / 4;
  r.grbm_gfx_cntl = reg::gc::kGrbmGfxCntl / 4;
  r.grbm_gfx_index = reg::gc::kGrbmGfxIndex / 4;
  r.spare_int = reg::gc::kRlcSpareInt / 4;
  return r;
}
static_assert(vf_rlcg_registers().scratch0 == 0xC040 && vf_rlcg_registers().scratch3 == 0xC043, "6.8 SCRATCH_REG0..3");
static_assert(vf_rlcg_registers().grbm_gfx_cntl == reg::gc::kSegmentBases[0] + 0x0DC2 &&
              vf_rlcg_registers().grbm_gfx_index == reg::gc::kSegmentBases[1] + 0x2200 &&
              vf_rlcg_registers().spare_int == reg::gc::kSegmentBases[1] + 0x4CCC,
              "6.8 GRBM_GFX_CNTL, GRBM_GFX_INDEX, RLC_SPARE_INT");

enum class VfStatus : uint8_t {
  kOk,
  kNotVf,           // the function is not a virtual function
  kTimeout,         // the host or the RLC did not answer in time
  kFailed,          // the host answered FAIL, or the RLC refused the access
  kUnrecoverable,   // the host reported the VF unusable
  kNotSupported,    // the host does not support the request (init data)
  kNoKiq,           // runtime mode, but no KIQ to carry the access yet
  kBadRequest,
};
VfStatus vf_status(amd_core::MailboxStatus status);

// What the interrupt half found, for the thread half.
enum class MailboxWork : uint8_t { kNone, kFlr, kUnusable };

class AmdNavi1xVf {
 public:
  // `caps` is the capability word of amd_core::detect_virtualization (a VF starts in runtime mode). `rlcg` is the RLC-guarded path when
  // the host supports it (null otherwise: guarded accesses go direct, amd_core's rule for no RLC interface).
  AmdNavi1xVf(amd_core::AmdCoreMmio& mmio, amd_core::AmdCoreVfMailbox& mailbox, amd_core::AmdCoreRlcg* rlcg, uint32_t caps)
      : mmio_(mmio), mailbox_(mailbox), rlcg_(rlcg), caps_(caps) {}
  AmdNavi1xVf(const AmdNavi1xVf&) = delete;
  AmdNavi1xVf& operator=(const AmdNavi1xVf&) = delete;

  bool virtual_function() const { return amd_core::sriov_is_vf(caps()); }
  uint32_t caps() const { return __atomic_load_n(&caps_, __ATOMIC_ACQUIRE); }
  bool exclusive() const { return virtual_function() && !amd_core::sriov_runtime(caps()); }
  // The register-access feature word from the host's init data (amd_core::reg_access_feature).
  void set_features(uint32_t features) { __atomic_store_n(&features_, features, __ATOMIC_RELEASE); }
  uint32_t features() const { return __atomic_load_n(&features_, __ATOMIC_ACQUIRE); }
  // The KIQ that carries register accesses in runtime mode, once it runs (null to stop using it, before it is torn down).
  void set_kiq(AmdNavi1xKiq* kiq) { __atomic_store_n(&kiq_, kiq, __ATOMIC_RELEASE); }

  // Exclusive access (AmdgpuCore.md 6.7): around the bring-up (init), the teardown (fini) and a reset. kNotVf on bare metal.
  [[nodiscard]] VfStatus begin_init();
  [[nodiscard]] VfStatus end_init();
  [[nodiscard]] VfStatus begin_fini();
  [[nodiscard]] VfStatus end_fini();
  [[nodiscard]] VfStatus begin_reset();
  // REQ_GPU_INIT_DATA (format 2). kNotSupported: carry on without init data.
  [[nodiscard]] VfStatus init_data(amd_core::InitDataLocation* location);

  // The access path of one access (amd_core::vf_route with the GC 10.1 RLC interface).
  amd_core::VfRoute route(amd_core::RegisterClass register_class, bool write, bool marked_for_rlc) const;
  // A register access (dword index) along its path. `can_sleep` applies to the KIQ path.
  [[nodiscard]] VfStatus write(uint32_t reg, uint32_t value, amd_core::RegisterClass register_class, bool marked_for_rlc = false,
                               bool can_sleep = true);
  [[nodiscard]] VfStatus read(uint32_t reg, uint32_t* value, amd_core::RegisterClass register_class, bool marked_for_rlc = false,
                              bool can_sleep = true);

  // 6.8: MAILBOX_INT_CNTL bit 0 (message received, source 135) and bit 1 (host acknowledged, source 138). Nothing on bare metal.
  void enable_mailbox_interrupts(bool enable);
  // The interrupt half for an IV of client BIF: on source 135 the event in RCV_DW0 is read. FLR_NOTIFICATION asks for the reset,
  // UNRECOV_ERR_NOTIFICATION marks the VF unusable; any other event is left in the buffer for the request that waits for it (the
  // request acknowledges it). Source 138 needs no work (requests poll the acknowledge bit).
  MailboxWork on_interrupt(uint8_t client, uint32_t source);
  bool flr_pending() const { return __atomic_load_n(&flr_pending_, __ATOMIC_ACQUIRE); }
  bool unusable() const { return __atomic_load_n(&unusable_, __ATOMIC_ACQUIRE); }
  // The thread half of FLR_NOTIFICATION (the caller has stopped all work): READY_TO_RESET and the wait for FLR_NOTIFICATION_CMPL (10 s).
  // On success the function is back in runtime mode and must be re-initialised (begin_init() first).
  [[nodiscard]] VfStatus service_flr();

 private:
  amd_core::RlcInterface rlc_interface() const;
  void set_caps(uint32_t caps) { __atomic_store_n(&caps_, caps, __ATOMIC_RELEASE); }
  template <class Request>
  VfStatus access(Request&& request);

  amd_core::AmdCoreMmio& mmio_;
  amd_core::AmdCoreVfMailbox& mailbox_;
  amd_core::AmdCoreRlcg* rlcg_;
  uint32_t caps_;
  uint32_t features_ = 0;
  AmdNavi1xKiq* kiq_ = nullptr;
  bool flr_pending_ = false;
  bool unusable_ = false;
  kernel::Mutex lock_;   // the exclusive-access requests and the reset
};

}  // namespace hardware::amd_navi1x
