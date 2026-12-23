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

// The interrupt sources of a GC 11 part and what is done with them (Navi3x.md 14.4, 14.5, 7.3 step 16):
//   - the SOC21 client ids and the GC 11 source ids the driver handles;
//   - AmdNavi3xIrqRouter, which registers the handlers of 14.4 in an AmdCoreIrqTable and decodes each entry: the CP end-of-pipe interrupt
//     goes to the fence sequence of the kernel ring with that (ME, pipe, queue) and otherwise, by the doorbell in its context word, to the
//     user queue; ME 3 entries are MES messages; the SDMA trap goes to the kernel SDMA ring of its instance (queue 0) or a user queue; the
//     SDMA fence names a user queue by its doorbell; bad opcode, privileged register and privileged instruction faults, VM faults (MMHUB
//     and GFX UTCL2, decoded with AmdgpuCore's decoder), the RLC fatal error, the DF ECC error and the IH self-interrupt go to the sink;
//   - the CP and SDMA interrupt enables of 14.5 and the privileged-register lookup of a user gfx queue's doorbell.
//
// Locking: the router's ring bindings are made on the bring-up thread before seal(); after seal() they are only read, from the IH
// processing thread (the table is sealed by the caller at the same time). The fence sequences lock themselves. The CP enables and the
// doorbell lookup select banks in GRBM_GFX_CNTL: their callers hold the GC lock.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreIh.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreRing.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xGc.hpp"
#include "Utility/Optional.hpp"

namespace hardware::amd_navi3x {

// --- 14.4 client and source ids ------------------------------------------------------------------------------------------------------
namespace irq_client {
inline constexpr uint8_t kIh = 0x00, kAthub = 0x02, kBif = 0x03, kDcn = 0x04, kIsp = 0x05, kMp3 = 0x06, kRlc = 0x07, kGfx = 0x0A, kImu = 0x0B,
                         kVcn1 = 0x0E, kThm = 0x0F, kVcn = 0x10, kVpe1 = 0x11, kVmc = 0x12, kGrbmCp = 0x14, kRomSmuio = 0x16, kDf = 0x17,
                         kVpe = 0x18, kPwr = 0x19, kLsdma = 0x1A, kUtcl2 = 0x1B, kMp0 = 0x1E, kMp1 = 0x1F;
}
// The name of a SOC21 client id (14.4), or null for an id the table does not list.
const char* irq_client_name(uint8_t client);

namespace irq_source {
inline constexpr uint8_t kUtcl2PageFault = 0, kUtcl2Poison = 1, kSdmaTrap = 49, kSdmaFence = 67, kRlcFatal = 128, kCpGeneric = 177,
                         kCpReservedBit = 180, kCpEndOfPipe = 181, kCpBadOpcode = 183, kCpPrivilegedRegister = 184,
                         kCpPrivilegedInstruction = 185, kSelf = 0, kDfEcc = 0, kVmcFault = 0;
}

// The decoded meaning of the entries the driver handles.
enum class QueueFault : uint8_t { kBadOpcode, kPrivilegedRegister, kPrivilegedInstruction };
enum class FaultHub : uint8_t { kGfx, kMm };
struct SdmaRingId {
  uint8_t instance = 0, queue = 0;   // ring_id bits 7:4 and 3:0 (queue 0 is the kernel ring)
};
constexpr SdmaRingId sdma_ring_id(uint8_t ring_id) { return SdmaRingId{static_cast<uint8_t>(ring_id >> 4), static_cast<uint8_t>(ring_id & 0xF)}; }
// SDMA fence (67): src_data[0] is the user queue's SDMA0_QUEUE0_DOORBELL_OFFSET value; the doorbell is that >> 2.
constexpr uint32_t sdma_fence_doorbell(uint32_t data0) { return data0 >> 2; }

class IAmdNavi3xIrqSink {
 public:
  // An end-of-pipe interrupt that no kernel ring claims: a user queue's, named by the doorbell offset in src_data[0] (14.4).
  virtual void user_queue_fence(const amd_core::CpRingId& ring, uint32_t doorbell_offset) = 0;
  // An SDMA trap of a user queue (queue > 0) or an SDMA fence (67), with its doorbell (32-bit slot) when known.
  virtual void user_sdma_fence(const SdmaRingId& ring, bool doorbell_known, uint32_t doorbell) = 0;
  // ME 3: a message of the MES firmware; `type` is bits 31:26 of src_data[0] (7 a debug message).
  virtual void mes_message(uint8_t type, const amd_core::IvEntry& iv) = 0;
  // Bad opcode, privileged register, privileged instruction: report and schedule a reset of the queue.
  virtual void queue_fault(QueueFault fault, const amd_core::CpRingId& ring, const amd_core::IvEntry& iv) = 0;
  // A page fault from MMHUB (VMC) or the GFX UTCL2; the hub's status registers are read by the sink (9.6).
  virtual void vm_fault(FaultHub hub, const amd_core::VmFault& fault, const amd_core::IvEntry& iv) = 0;
  // The RLC fatal error (128) and the DF ECC error: RAS.
  virtual void fatal_error(const amd_core::IvEntry& iv) = 0;
  // The IH self-interrupt (used to process the soft ring).
  virtual void self_interrupt(const amd_core::IvEntry& iv) = 0;

 protected:
  constexpr IAmdNavi3xIrqSink() = default;
  ~IAmdNavi3xIrqSink() = default;
};

class AmdNavi3xIrqRouter {
 public:
  static constexpr uint32_t kMaxKernelRings = 16;
  static constexpr uint32_t kMaxSdmaInstances = 2;

  // `retry_cam`: the IH has a retry CAM (the fault entries carry a CAM index).
  AmdNavi3xIrqRouter(IAmdNavi3xIrqSink& sink, bool retry_cam) : sink_(sink), retry_cam_(retry_cam) {}
  AmdNavi3xIrqRouter(const AmdNavi3xIrqRouter&) = delete;
  AmdNavi3xIrqRouter& operator=(const AmdNavi3xIrqRouter&) = delete;

  // J5: the fence sequence of the kernel ring at (ME 0..2, pipe, queue); false after seal(), for a duplicate, a bad selector or a full table.
  [[nodiscard]] bool bind_kernel_ring(uint8_t me, uint8_t pipe, uint8_t queue, amd_core::AmdCoreFences& fences);
  // The fence sequence of SDMA instance `instance`'s kernel ring (queue 0).
  [[nodiscard]] bool bind_sdma_ring(uint8_t instance, amd_core::AmdCoreFences& fences);
  // The handlers of 14.4 into `table` (which must not be sealed). False when the table is full.
  [[nodiscard]] bool register_handlers(amd_core::AmdCoreIrqTable& table);
  // No more bindings; from here the IH thread reads them.
  void seal() { __atomic_store_n(&sealed_, true, __ATOMIC_RELEASE); }

  // Entries that named a ring no binding and no sink claims (ME 0..2 end-of-pipe interrupts always go somewhere: a kernel ring or the
  // sink's user queue path), counted for diagnostics.
  uint64_t kernel_fences() const { return __atomic_load_n(&kernel_fences_, __ATOMIC_RELAXED); }

 private:
  struct KernelRing {
    uint8_t me, pipe, queue;
    amd_core::AmdCoreFences* fences;
  };
  static void on_eop(void* context, const amd_core::IvEntry& iv);
  static void on_queue_fault(void* context, const amd_core::IvEntry& iv);
  static void on_sdma_trap(void* context, const amd_core::IvEntry& iv);
  static void on_sdma_fence(void* context, const amd_core::IvEntry& iv);
  static void on_vm_fault(void* context, const amd_core::IvEntry& iv);
  static void on_fatal(void* context, const amd_core::IvEntry& iv);
  static void on_self(void* context, const amd_core::IvEntry& iv);
  amd_core::AmdCoreFences* kernel_ring(const amd_core::CpRingId& id) const;

  IAmdNavi3xIrqSink& sink_;
  bool retry_cam_;
  bool sealed_ = false;
  KernelRing rings_[kMaxKernelRings] = {};
  uint32_t ring_count_ = 0;
  amd_core::AmdCoreFences* sdma_[kMaxSdmaInstances] = {};
  uint64_t kernel_fences_ = 0;
};

// --- 14.5 enables -----------------------------------------------------------------------------------------------------------------------
struct CpInterruptSet {
  uint8_t gfx_pipes = 1;            // CP_INT_CNTL_RING0 / _RING1
  bool end_of_pipe = true;          // TIME_STAMP_INT_ENABLE and GENERIC0_INT_ENABLE (gfx pipes and ME 1 pipes 0..3)
  bool faults = true;               // PRIV_REG_INT_ENABLE and OPCODE_ERROR_INT_ENABLE (both), PRIV_INSTR_INT_ENABLE (gfx only)
  bool gui_idle = false;            // CP_INT_CNTL_RING0: CNTX_BUSY, CNTX_EMPTY, CMP_BUSY, GFX_IDLE (clock gating)
  uint32_t sdma_instances = 0;      // SDMAn_CNTL.TRAP_ENABLE
  bool mes_debug = false;           // CPC_INT_CNTL.TIME_STAMP_INT_ENABLE with ME 3 pipe 0 selected
  bool legacy_kiq = false;          // GENERIC2_INT_ENABLE in CPC_INT_CNTL and CP_ME1_PIPEn_INT_CNTL of the KIQ's pipe
  uint8_t kiq_pipe = 0;
};
// 7.3 step 16 / 14.5: sets (enable) or clears (disable) the bits of `set`, leaving every other bit as it is. False (nothing written) for
// more than 2 gfx pipes or SDMA instances or a KIQ pipe above 3. Selects ME 3 pipe 0 for CPC_INT_CNTL and selects 0 again.
[[nodiscard]] bool set_cp_interrupts(AmdNavi3xGc& gc, const CpInterruptSet& set, bool enable);

// 14.4: the doorbell offset of the user gfx queue at (ME 0, pipe, queue) of a privileged-register fault: CP_RB_DOORBELL_CONTROL's
// DOORBELL_OFFSET with the queue selected (select 0 again). Empty for a ring id that is not ME 0.
[[nodiscard]] Optional<uint32_t> user_gfx_queue_doorbell(AmdNavi3xGc& gc, const amd_core::CpRingId& ring);

}  // namespace hardware::amd_navi3x
