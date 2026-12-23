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

// The encode job of the existing VCE H.264 encoder, carried to the unit's VCE ring (docs/Hardware/AMD/VideoCodecs.md sections 8.3, 10.5
// and VideoCodecs.EncodeCommands.md part 3).
//
// AmdVce3Encoder (VideoCodec/AMD) builds the firmware's task packets itself (session, create, the configuration, feedback, encode, destroy:
// `[size in bytes][command id][payload]`) and hands every task to an AmdVce3Ring, which frames it as a VCE 3 VM-mode job: IB_VM (VMID 0,
// address low, high, length), FENCE (address low, high, sequence), TRAP, END, NO_OP padding to 16 dwords, and moves the ring's write
// pointer through GRBM_GFX_INDEX and VCE_RB_WPTR. Those files are not the unit's and are used unchanged: AmdVideoVceEncodeBridge is the
// register space and memory such an AmdVce3Ring is built on, a VCE ring that exists only for the CPU, as AmdVideoUvdDecodeBridge is for
// AmdUvd6Ring:
//
// - when AmdVce3Ring moves the write pointer, the bridge reads the ring words it framed, takes the task IB out of its indirect buffer (the
//   NO_OP dwords AmdVce3Ring pads it with are not packets: the IB goes on as Mesa submits it, without them) and writes it again for the engine:
//   - physical mode (VCE 1.0, 2.0, and VCE 3.x of Tonga, Fiji, Carrizo and the older parts, 8.3): through the unit's 10.5 checker
//     (vce_check_ib): sessions, create and destroy bookkeeping, image sizes, the 4 GiB rule, packet 0x0500000c only on Kaveri, Mullins and
//     Carrizo, and the relocation of every buffer to the address the engine reaches it at (the IIbResolver of the configuration: the work
//     memory); the unit's ring then frames it with `IB` (no VMID, flavor Vce);
//   - VM mode (VCE 3.x of Stoney, Polaris 10/11/12 and VegaM, and VCE 4.x): the 10.5 VM-mode check (sessions only), then `IB_VM` with VMID 0
//     (flavor VceVm: the buffers carry addresses of the system context);
// - it submits that IB on the unit's AmdVideoRing and waits for its fence through the ITimeSource; only then does it write the sequence
//   number into the fence word AmdVce3Ring polls. A refused or unfinished job writes nothing, so AmdVce3Ring reports TimedOut and stays
//   wedged, as it does on its own hardware, and clock() makes its wait end at once (AmdVideoBridgeClock).
//
// AmdVce3Ring's own ring test (test(): END through the ring) is answered by the bridge's register file: the read pointer moves when the
// write pointer does. The engine's ring test is the unit's AmdVideoRing::ring_test, which the family unit runs when it starts the instance.
//
// Thread safety: write() (the whole job) runs under the bridge's kernel::Mutex; the counters and the clock are atomics. One AmdVce3Ring per
// bridge. The checker's session table has its own lock.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/Mmio.hpp"
#include "Hardware/VideoCodec/AMD/AmdVce3Ring.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoChecker.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoDecodeBridge.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoRing.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::amd_video {

// 8.3: whether a chip runs its VCE IBs in VM mode (VCE_CMD_IB_VM, in-place checking): Stoney, Polaris 10/11/12 and VegaM, and every VCE 4
// chip (Vega 10, 12, 20). False for the physical-mode chips and for chips without VCE.
bool vce_vm_mode(Chip chip);
// 10.5: packet 0x0500000c (hw config) is accepted on Kaveri, Mullins and Carrizo only.
bool vce_hw_config_allowed(Chip chip);

struct AmdVideoVceBridgeConfig {
  VceModel model = VceModel::None;   // VCE 1.0 to 4.x
  bool vm_mode = false;              // vce_vm_mode(chip); must be true on VCE 4 and false on VCE 1.0 / 2.0
  bool hw_config_allowed = false;    // vce_hw_config_allowed(chip)
  AmdVideoRing* ring = nullptr;      // the instance's VCE ring, attached: flavor Vce in physical mode, VceVm in VM mode
  IIbResolver* resolver = nullptr;   // physical mode: where the sessions' buffers are
  uint64_t job_timeout_us = AmdVideoRing::kJobTimeoutUs;
};

class AmdVideoVceEncodeBridge final : public IVcnRegisters {
 public:
  // The registers AmdVce3Ring reads and writes for its ring 0 (the VCE 3 MMIO dwords; the GRBM_GFX_INDEX selects around them and the HDP
  // flush have nothing to do here).
  static constexpr uint32_t kRptrRegister = reg::vce30::kVceRbRptr.dword;
  static constexpr uint32_t kWptrRegister = reg::vce30::kVceRbWptr.dword;
  static constexpr uint32_t kRingDwords = AmdVce3Ring::kRingDwords;
  static constexpr uint32_t kIbDwords = AmdVce3Ring::kMaxIndirectBufferDwords;
  // The harvest configuration to build the AmdVce3Ring with: its registers are those of instance 0.
  static constexpr uint32_t kRingHarvest = AmdVce3::kHarvestVce1;

  explicit AmdVideoVceEncodeBridge(driver::ITimeSource& time) : time_(time), clock_(time) {}
  AmdVideoVceEncodeBridge(const AmdVideoVceEncodeBridge&) = delete;
  AmdVideoVceEncodeBridge& operator=(const AmdVideoVceEncodeBridge&) = delete;

  // Allocates the CPU ring, IB and fence word, and the DMA IB the engine reads (below 4 GiB: the 4 GiB rule of VCE before 4.0). BadConfig:
  // no VCE model, no ring or one of the wrong flavor or kind, VM mode on VCE 1.0 / 2.0 or physical mode on VCE 4, physical mode without a
  // resolver, a zero timeout, or a second init.
  [[nodiscard]] BridgeStatus init(allocators::IAllocator& allocator, const AmdVideoVceBridgeConfig& config);

  const AmdVce3Ring::Memory& ring_memory() const { return memory_; }
  const IClock& clock() const { return clock_; }

  // IVcnRegisters: the read pointer of the CPU ring; every other register reads 0 and ignores writes. The write pointer runs the job.
  uint32_t read(uint32_t dword) override;
  void write(uint32_t dword, uint32_t value) override;

  uint64_t jobs_done() const { return __atomic_load_n(&done_, __ATOMIC_RELAXED); }
  uint64_t jobs_failed() const { return __atomic_load_n(&failed_, __ATOMIC_RELAXED); }
  enum class Failure : uint8_t { None, RingMalformed, IbRefused, CheckRefused, SubmitRefused, Timeout, JobFailed };
  Failure last_failure() const { return static_cast<Failure>(__atomic_load_n(&last_failure_, __ATOMIC_RELAXED)); }
  CheckStatus last_check_status() const { return static_cast<CheckStatus>(__atomic_load_n(&last_check_, __ATOMIC_RELAXED)); }
  RingStatus last_ring_status() const { return static_cast<RingStatus>(__atomic_load_n(&last_ring_status_, __ATOMIC_RELAXED)); }
  // The last failed job was refused by the bridge itself (its ring words, its IB or the 10.5 checker): nothing of it reached the engine.
  bool last_failure_refused() const {
    const Failure f = last_failure();
    return f == Failure::RingMalformed || f == Failure::IbRefused || f == Failure::CheckRefused;
  }
  // Frees every session the checker holds for the bridge (after an AmdVce3Ring was wedged by a refusal its destroy task never reached the
  // checker). Only with no session open.
  void release_sessions() {
    if (sessions_) sessions_->release_owner(kOwner);
  }
  // The VCE sessions the checker holds open.
  uint32_t live_sessions() const { return sessions_ ? sessions_->live() : 0; }

  // The task packets of an IB without AmdVce3Ring's NO_OP padding: the dwords up to the end of the last packet, provided every packet
  // has a size of at least 8 bytes, a multiple of 4, inside the IB, and every dword after the packets is 0. 0 when the IB is not such a
  // list (the walk stops at the first size dword of 0).
  static uint32_t packet_dwords(ArrayView<const uint32_t> ib);

 private:
  struct RingJob {
    bool has_ib = false;
    uint64_t ib_address = 0;
    uint32_t ib_dwords = 0;
    uint64_t fence_address = 0;
    uint32_t sequence = 0;
  };
  [[nodiscard]] bool parse_ring(uint32_t from, uint32_t to, RingJob* out) const;
  void run(uint32_t wptr);
  void fail(Failure why);

  // The bridge's ownership value in the checker's session table (one process for every session made through this bridge).
  static constexpr uint64_t kOwner = 1;

  driver::ITimeSource& time_;
  AmdVideoBridgeClock clock_;
  AmdVideoVceBridgeConfig config_;
  VceCheckConfig check_;
  UniquePointer<VceSessionTable> sessions_;
  driver::DmaBuffer cpu_ring_, cpu_ib_, cpu_fence_, engine_ib_;
  ArrayView<uint32_t> ring_words_, ib_words_, engine_words_;
  AmdVce3Ring::Memory memory_;
  bool initialized_ = false;

  kernel::Mutex mutex_;
  uint32_t rptr_ = 0;   // dwords of the CPU ring consumed (mutex_)
  uint64_t done_ = 0, failed_ = 0;
  uint8_t last_failure_ = 0, last_check_ = 0, last_ring_status_ = 0;
};

}  // namespace hardware::amd_video
