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

// Hang recovery of the AMD video rings (docs/Hardware/AMD/VideoCodecs.md section 15.5 and VideoCodecs.Sequences.md section 5.3). When a
// ring's job timed out (AmdVideoRing::timed_out), the reset method of the engine decides what happens:
//
// - VCN 2.0, 2.2, 2.5, 2.6, 3.0, 3.1 (separate decode and encode rings) and VCN 4.0, 4.0.5, 4.0.6, 5.0.0, 5.3 (the unified ring): stop
//   every ring of the instance, stop and start the instance, then restart every ring: each one's ring test, the hung job failed and the
//   others emitted again on the hung ring, every job emitted again on the other rings (one engine reset affects all its rings).
// - VCN 4.0.3 and 5.0.1, when offered (smu_ring_reset_offered): the SMU resets the instance (ResetVCN, 1 << physical instance) with the
//   instance's JPEG rings stopped first and their fences completed, then the instance is initialised again with its DPG start; the
//   JPEG doorbells are written again, every JPEG ring tested and started again. VCN 5.0.2 has no per-queue reset.
// - JPEG 2.0 to 5.3 rings: stop and start the JPEG block; JPEG 4.0.3 and 5.0.1 / 5.0.2: reset the single core of the ring
//   (AmdVideoJpegCores::core_reset), holding the VCN instance's reset lock.
// - UVD, VCE, VCN 1.0 and JPEG 1.0: no ring reset (FullGpuReset): the caller resets the GPU and fails every job (abandon_all).
//
// The instance-level operations (stop, start with the rings at their write pointers, the SMU message, the JPEG gate) are the family
// unit's, through AmdVideoResetHooks; this class keeps the order, the per-instance reset lock and the rings. A ring whose test fails
// after the reset is left detached with its jobs failed, and the reset reports TestFailed (the caller escalates to a GPU reset).
//
// Locks: `reset_mutex_` (the instance's engine-reset lock) is taken first and held across every hook; a hook may take ring mutexes
// (attach, detach). Never call reset() from a ring's begin_use/end_use or from inside a hook.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoCatalog.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoRing.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/Optional.hpp"

namespace hardware::amd_video {

enum class RingReset : uint8_t {
  FullGpuReset,       // no ring reset for this engine
  InstanceRestart,    // stop and start the VCN instance
  SmuInstanceReset,   // VCN 4.0.3 / 5.0.1: ResetVCN through the SMU, then hardware init and DPG start
  JpegBlockRestart,   // stop and start the JPEG block
  JpegCoreReset,      // JPEG 4.0.3 / 5.0.1 / 5.0.2: reset the ring's core
};

// What decides whether the SMU reset of 4.0.3 / 5.0.1 is offered (Sequences 5.3).
struct SmuResetInfo {
  IpVersion smu;                 // MP1 version: 13.0.6, 13.0.12, 13.0.14, 15.0.8
  uint32_t smu_firmware = 0;     // the SMU firmware version (its top byte is the program)
  IpVersion mp0;                 // MP0 (PSP) version: 5.0.1 needs 13.0.12
  uint32_t psp_sos_version = 0;  // the PSP SOS firmware version
  bool virtual_function = false;
};

// The SMU firmware sets the VCN reset capability: 13.0.6 program 0 from 0x00558200, program 4 from 0x04557100, program 7 from
// 0x07551400; 13.0.12 above 0x04560900; 13.0.14 from 0x05551800; 15.0.8 never.
bool smu_vcn_reset_capable(IpVersion smu, uint32_t smu_firmware);
// The ResetVCN message id of the SMU: 13.0.6 and 13.0.14 0x5B, 13.0.12 0x5E, 15.0.8 0x2E; empty for any other SMU.
[[nodiscard]] Optional<uint32_t> smu_reset_vcn_message(IpVersion smu);
// 4.0.3: SMU capability, not a VF, and PSP SOS >= 0x0036015F when the SOS program byte ((version >> 8) & 0xFF) is 1. 5.0.1: MP0 13.0.12,
// PSP SOS >= 0x00450025, SMU capability, not a VF. Every other version: false.
bool smu_ring_reset_offered(VcnModel vcn, const SmuResetInfo& info);

// The method for a hung ring of `kind` on an instance of `vcn` (JPEG rings: `jpeg` is the instance's JPEG block). `smu` (may be null)
// tells whether the 4.0.3 / 5.0.1 SMU reset is offered; without it those versions answer FullGpuReset. UVD and VCE: pass VcnModel::None
// and JpegModel::None (FullGpuReset).
RingReset ring_reset_method(VcnModel vcn, JpegModel jpeg, RingKind kind, const SmuResetInfo* smu);

// The family unit's side of a reset. Every hook returns false when its step failed.
class AmdVideoResetHooks {
 public:
  // InstanceRestart: stop the VCN instance (the rings are already detached), then start it with every ring at its write pointer and its
  // port attached again.
  [[nodiscard]] virtual bool stop_instance() = 0;
  [[nodiscard]] virtual bool start_instance() = 0;
  // SmuInstanceReset (Sequences 5.3): ungate JPEG if gated (reports whether it was), the ResetVCN message with the instance mask,
  // re-read RRMT (4.0.3) and initialise the instance with its DPG start (the rings attached again), restore the JPEG gate, then write
  // VCN_JPEG_DB_CTRL for every JPEG ring (ring k's copy at (pipe ? pipe - 0x15 : 0) from ring 0's).
  [[nodiscard]] virtual bool jpeg_ungate(bool* was_gated) = 0;
  [[nodiscard]] virtual bool send_smu_message(uint32_t message, uint32_t argument) = 0;
  [[nodiscard]] virtual bool reinit_instance_dpg() = 0;
  virtual void jpeg_restore_gate(bool was_gated) = 0;
  [[nodiscard]] virtual bool jpeg_doorbells() = 0;
  // JpegBlockRestart: stop and start the JPEG block (AmdVideoJpeg), rings attached again at their write pointers.
  [[nodiscard]] virtual bool stop_jpeg() = 0;
  [[nodiscard]] virtual bool start_jpeg() = 0;
  // JpegCoreReset: AmdVideoJpegCores::core_reset of `ring` (the JPEG ring index inside the instance), attached again.
  [[nodiscard]] virtual bool jpeg_core_reset(uint32_t ring) = 0;

 protected:
  AmdVideoResetHooks() = default;
  ~AmdVideoResetHooks() = default;
};

enum class ResetStatus : uint8_t {
  Ok,             // the hung job failed, the others run again
  FullGpuReset,   // the engine has no ring reset: reset the GPU (nothing was done)
  BadConfig,      // the hung ring is not one of the instance's, or a ring list is too long
  HookFailed,     // a step of the family unit failed: every job of the affected rings was failed, reset the GPU
  TestFailed,     // a ring test after the reset failed: that ring is detached with its jobs failed
};

class AmdVideoRingReset {
 public:
  static constexpr uint32_t kMaxRings = 12;   // VCN rings of an instance (decode + 2 encode, or unified) and up to ten JPEG rings

  struct Instance {
    VcnModel vcn = VcnModel::None;
    JpegModel jpeg = JpegModel::None;
    uint32_t physical_instance = 0;      // for the ResetVCN mask
    const SmuResetInfo* smu = nullptr;   // 4.0.3 / 5.0.1
    ArrayView<AmdVideoRing* const> vcn_rings;    // decode / encode / unified rings of the instance
    ArrayView<AmdVideoRing* const> jpeg_rings;   // JPEG rings of the instance, in ring index order
  };

  AmdVideoRingReset(AmdVideoResetHooks& hooks, AmdVideoRegisters& regs, driver::ITimeSource& time, const Instance& instance)
      : hooks_(hooks), regs_(regs), time_(time), instance_(instance) {}

  // Recovers from a hang of `hung` (one of the instance's rings). `*failed`: the jobs signalled failed.
  [[nodiscard]] ResetStatus reset(AmdVideoRing& hung, uint32_t* failed);

 private:
  [[nodiscard]] bool contains(ArrayView<AmdVideoRing* const> rings, const AmdVideoRing& ring, uint32_t* index) const;
  void detach(ArrayView<AmdVideoRing* const> rings);
  uint32_t fail(ArrayView<AmdVideoRing* const> rings);
  // Ring test of each ring, then the hung one's guilty job failed and everything else emitted again.
  [[nodiscard]] ResetStatus restart(ArrayView<AmdVideoRing* const> rings, const AmdVideoRing* hung, uint32_t* failed);
  [[nodiscard]] ResetStatus smu_reset(AmdVideoRing& hung, uint32_t* failed);

  AmdVideoResetHooks& hooks_;
  AmdVideoRegisters& regs_;
  driver::ITimeSource& time_;
  const Instance instance_;
  kernel::Mutex reset_mutex_;
};

}  // namespace hardware::amd_video
