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

// The interrupt handler of Navi 1x (docs/Hardware/AMD/Navi1x.md section 14, OSSSYS 5.0): the client and source ids of 14.1 and 14.4, the
// classification of an IV entry into the events the unit handles, the IH bring-up of 14.2 in its exact register order (with the
// protected-register path of a virtual function and the IH clock gating), and the source enables of 14.4 in the CP and SDMA registers.
//
// The ring itself (the 32-byte vectors, the write-pointer copy, the overflow recovery of 14.3 step 1, the dispatch loop, the doorbell or
// IH_RB_RPTR update and the virtual function's lost-doorbell guard of step 3) is amd_core::AmdCoreIhRing, whose behaviour is 14.3; this
// class owns the order in which the OSSSYS 5.0 and NBIO registers are written, which differs from amd_core's generic bring-up (14.2 sets
// RB_GPU_TS_ENABLE, writes no storm or retry-CAM registers, and routes IH_RB_CNTL through the PSP on a protected virtual function).
//
// Locking: init() and disable() run in thread context from the device's bring-up and suspend paths, never concurrently with each other;
// process() may run from the deferred work while the fast routine calls pending() (both are AmdCoreIhRing's, which is safe for that).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreIh.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xDoorbells.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xGc.hpp"

namespace hardware::amd_navi1x {

// --- 14.1 client ids ----------------------------------------------------------------------------------------------------------------
namespace ih_client {
inline constexpr uint8_t kIh = 0x00, kAthub = 0x02, kBif = 0x03, kDce = 0x04, kPcie0 = 0x06, kRlc = 0x07, kSdma0 = 0x08, kSdma1 = 0x09;
inline constexpr uint8_t kSe0Sh = 0x0A, kSe1Sh = 0x0B, kSe2Sh = 0x0C, kSe3Sh = 0x0D, kThm = 0x0F, kVcn = 0x10, kVmc = 0x12;
inline constexpr uint8_t kGrbmCp = 0x14, kAts = 0x15, kRomSmuio = 0x16, kDf = 0x17, kPwr = 0x19, kUtcl2 = 0x1B, kEa = 0x1C;
inline constexpr uint8_t kUtcl2Log = 0x1D, kMp0 = 0x1E, kMp1 = 0x1F;
}  // namespace ih_client

// --- 14.4 source ids ----------------------------------------------------------------------------------------------------------------
namespace ih_source {
// Graphics core (client GRBM_CP).
inline constexpr uint8_t kCpGeneric = 177, kCpGeneric2 = 178, kCpEndOfPipe = 181, kCpBadOpcode = 183, kCpPrivilegedRegister = 184;
inline constexpr uint8_t kCpPrivilegedInstruction = 185, kCpEccError = 197, kCpFatalError = 201;
// SDMA 5.0 (clients SDMA0, SDMA1).
inline constexpr uint8_t kSdmaAtomicReturnDone = 217, kSdmaAtomicTimeout = 218, kSdmaIbPreempt = 219, kSdmaEcc = 220;
inline constexpr uint8_t kSdmaPageFault = 221, kSdmaPageNull = 222, kSdmaXnack = 223, kSdmaTrap = 224;
inline constexpr uint8_t kSdmaSemaphoreIncompleteTimeout = 225, kSdmaSemaphoreWaitFailTimeout = 226, kSdmaSramEcc = 228;
inline constexpr uint8_t kSdmaPreempt = 240, kSdmaVmHole = 242, kSdmaContextEmpty = 243, kSdmaDoorbellInvalid = 244, kSdmaFrozen = 245;
inline constexpr uint8_t kSdmaPollTimeout = 246, kSdmaSrbmWrite = 247;
// Memory faults (clients VMC and UTCL2), and the virtual function's mailbox (client BIF, 6.8).
inline constexpr uint8_t kVmFault = 0;
inline constexpr uint8_t kMailboxReceived = 135, kMailboxAcknowledged = 138;
}  // namespace ih_source

// --- classification -----------------------------------------------------------------------------------------------------------------

enum class IhEvent : uint8_t {
  kOther,                    // a (client, source) pair this unit does not handle itself
  kCpEndOfPipe,              // fence reached on the queue of `queue`
  kCpBadOpcode,
  kCpPrivilegedRegister,
  kCpPrivilegedInstruction,
  kCpGeneric,
  kKiqFence,                 // generic 2: the KIQ fence write to CPC_INT_STATUS
  kCpEccError,
  kCpFatalError,
  kSdmaTrap,                 // fence of SDMA engine `instance`, queue `queue` (0 = the kernel "gfx" queue)
  kSdmaError,                // another SDMA 5.0 source (`source` keeps which)
  kVmFault,                  // `instance` 0 GFXHUB, 1 MMHUB (the VMID source bit)
  kThermal,
  kDisplay,
  kVideo,
  kSmu,
  kMailboxReceived,
  kMailboxAcknowledged,
};

struct IhClassified {
  IhEvent event = IhEvent::kOther;
  uint8_t instance = 0;
  uint8_t source = 0;
  amd_core::CpRingId queue{};   // CP events: micro engine (0 graphics, 1 and 2 compute), pipe, queue; SDMA: queue in `queue.queue`
};
[[nodiscard]] IhClassified classify_interrupt(const amd_core::IvEntry& iv);

// Adds every (client, source) pair the core of the unit handles to `table`, all to one handler that calls classify_interrupt(): the CP sources of
// 14.4, the SDMA trap of each instance (only source 224, as the reference driver attaches), the memory faults of VMC and UTCL2, and on a
// virtual function the two mailbox sources. False when the table is full or already sealed (nothing more is added then).
[[nodiscard]] bool add_core_sources(amd_core::AmdCoreIrqTable& table, amd_core::AmdCoreIrqTable::Handler handler, void* context,
                                    uint32_t sdma_instances, bool virtual_function);
// 15.6: the power sources of a discrete chip: THM sources 0 (above THERM_INTH) and 1 (below THERM_INTL), ROM_SMUIO source 83 (the hardware
// critical-temperature fault) and the MP1 software interrupt (source 0xFE). False when the table is full or sealed.
inline constexpr uint8_t kRomSmuioSourceCtf = 83, kMp1SourceSoftware = 0xFE;
[[nodiscard]] bool add_power_sources(amd_core::AmdCoreIrqTable& table, amd_core::AmdCoreIrqTable::Handler handler, void* context);

// --- 14.2 bring-up -------------------------------------------------------------------------------------------------------------------

// The IH_RB_CNTL write of a virtual function whose host protects the IH registers: the PSP's register-programming command
// (FirmwarePspSmu.md). Bare metal passes no such path.
class IAmdNavi1xIhProtectedWrite {
 public:
  [[nodiscard]] virtual bool write_ih_rb_cntl(uint32_t value) = 0;

 protected:
  constexpr IAmdNavi1xIhProtectedWrite() = default;
  ~IAmdNavi1xIhProtectedWrite() = default;
};

// Step 9 belongs to the PCI layer.
class IAmdNavi1xBusMaster {
 public:
  [[nodiscard]] virtual bool enable_bus_mastering() = 0;

 protected:
  constexpr IAmdNavi1xBusMaster() = default;
  ~IAmdNavi1xBusMaster() = default;
};

// 14.1: the ring is addressed by bus address on a discrete chip whose firmware is loaded directly, by GPU virtual address otherwise.
constexpr bool ih_uses_bus_address(bool apu, bool psp_loads_firmware) { return !apu && !psp_loads_firmware; }
// The amd_core ring configuration of the Navi 1x IH ring 0 (doorbell slot 0x178 * 2).
constexpr amd_core::IhRingConfig ih_ring_config(bool bus_address, bool use_doorbell, bool virtual_function, bool sriov_runtime) {
  amd_core::IhRingConfig config;
  config.index = 0;
  config.bus_address = bus_address;
  config.use_doorbell = use_doorbell;
  config.doorbell_slot = use_doorbell ? doorbell::slot(doorbell::kIh) : 0;
  config.virtual_function = virtual_function;
  config.sriov_runtime = sriov_runtime;
  return config;
}

inline constexpr uint32_t kIhRingBytes = 256 * 1024;   // the reference size (14.1)
inline constexpr uint32_t kIhMcSpaceGpuVa = 4, kIhMcSpaceBusAddress = 1;

struct IhSetup {
  uint64_t dummy_page = 0;              // step 2: the dummy page's bus address
  bool msi = true;                      // RPTR_REARM
  bool direct_firmware_load = false;    // with a bus-address ring: IH_CHICKEN.MC_SPACE_GPA_ENABLE
};

enum class IhStatus : uint8_t {
  kOk,
  kBadRing,          // the ring is not an initialized ring 0, or its doorbell is not slot 0x178 * 2
  kProtectedWrite,   // the PSP refused an IH_RB_CNTL write of a virtual function
  kBusMaster,        // step 9 failed; the ring is left disabled
  kDeviceLost,       // IH_RB_CNTL read all-ones (bits 6 and 23 are unused and read 0 on a live device): nothing more was written
};

class AmdNavi1xIh {
 public:
  // `protected_write` is null on bare metal and on a virtual function whose host does not protect the IH registers.
  AmdNavi1xIh(AmdNavi1xGc& gc, amd_core::AmdCoreIhRing& ring, IAmdNavi1xIhProtectedWrite* protected_write = nullptr)
      : gc_(gc), ring_(ring), protected_(protected_write) {}
  AmdNavi1xIh(const AmdNavi1xIh&) = delete;
  AmdNavi1xIh& operator=(const AmdNavi1xIh&) = delete;

  // 14.2 steps 1-10. On any failure the ring is left disabled (RB_ENABLE and ENABLE_INTR clear).
  [[nodiscard]] IhStatus init(const IhSetup& setup, IAmdNavi1xBusMaster& bus);
  // 14.2 "Disabling": RB_ENABLE = 0 and ENABLE_INTR = 0 with RB_GPU_TS_ENABLE kept 1, then IH_RB_RPTR = IH_RB_WPTR = 0.
  [[nodiscard]] bool disable();
  // Read by the fast routine and the thread half while start/stop write it: an atomic flag (release on write, acquire on read).
  bool enabled() const { return __atomic_load_n(&enabled_, __ATOMIC_ACQUIRE); }

  // 14.2 "IH clock gating": clears the five soft overrides (`allow` true) or sets them (clocks forced on). Write only on change.
  void clock_gating(bool allow);

  // 14.3 through the ring; returns the entries handled.
  uint32_t process(const amd_core::AmdCoreIrqTable& table) { return enabled() ? ring_.process(table) : 0; }
  bool pending() const { return enabled() && ring_.pending(); }
  amd_core::AmdCoreIhRing& ring() const { return ring_; }

  // The IH_RB_CNTL value step 4 computes from `current` (the register as read), for the ring's size and addressing.
  static uint32_t ring_control(uint32_t current, uint32_t ring_bytes, bool bus_address, bool msi);
  // The five soft-override bits of IH_CLK_CTRL.
  static constexpr uint32_t kClockOverrides = 1u << 27 | 1u << 28 | 1u << 29 | 1u << 30 | 1u << 31;

 private:
  [[nodiscard]] bool write_cntl(uint32_t value);
  [[nodiscard]] bool disable_ring();
  void set_enabled(bool value) { __atomic_store_n(&enabled_, value, __ATOMIC_RELEASE); }

  AmdNavi1xGc& gc_;
  amd_core::AmdCoreIhRing& ring_;
  IAmdNavi1xIhProtectedWrite* protected_;
  bool enabled_ = false;   // atomic: see enabled()
};

// --- 14.4 source enables ------------------------------------------------------------------------------------------------------------

// The CP sources an interrupt-control register enables.
enum class CpInterrupt : uint8_t { kEndOfPipe, kBadOpcode, kPrivilegedRegister, kPrivilegedInstruction, kGeneric0, kGeneric1, kGeneric2, kEccError };
// The enable bit of `source` in CP_INT_CNTL_RINGn (graphics) or CP_MEn_PIPEm_INT_CNTL / CPC_INT_CNTL (compute); 0 when the register has
// none (the compute registers have no privileged-instruction enable).
uint32_t cp_interrupt_bit(CpInterrupt source, bool compute);

// Graphics pipe `pipe` (0 or 1): CP_INT_CNTL_RING0/1.
[[nodiscard]] bool set_gfx_interrupt(AmdNavi1xGc& gc, uint32_t pipe, CpInterrupt source, bool enable);
// Compute pipe `pipe` (0-3) of micro engine 1, the only compute engine the kernel uses (7.8): CP_ME1_PIPEn_INT_CNTL (0x0C214 + 4n).
[[nodiscard]] bool set_compute_interrupt(AmdNavi1xGc& gc, uint32_t pipe, CpInterrupt source, bool enable);
// The KIQ's generic-2 interrupt (its queue is on ME 1, 7.8): its pipe's register and CPC_INT_CNTL. The idle-state interrupts of clock
// gating are AmdNavi1xGating's.
[[nodiscard]] bool set_kiq_interrupt(AmdNavi1xGc& gc, uint32_t pipe, bool enable);

// SDMA engine `instance` (0 or 1): SDMA0_CNTL.TRAP_ENABLE by read-modify-write.
[[nodiscard]] bool set_sdma_trap(AmdNavi1xGc& gc, uint32_t instance, bool enable);
// SDMA engine `instance` with only the trap able to interrupt: TRAP_ENABLE set, and SEM_WAIT_INT, PAGE_INT, CTXEMPTY_INT, FROZEN_INT
// and IB_PREEMPT_INT cleared (14.4: their reset values are unknown, so a driver that handles only the trap clears them).
[[nodiscard]] bool set_sdma_trap_only(AmdNavi1xGc& gc, uint32_t instance);
inline constexpr uint32_t kSdmaOtherInterruptBits = 1u << 2 | 1u << 7 | 1u << 28 | 1u << 29 | 1u << 30;

}  // namespace hardware::amd_navi1x
