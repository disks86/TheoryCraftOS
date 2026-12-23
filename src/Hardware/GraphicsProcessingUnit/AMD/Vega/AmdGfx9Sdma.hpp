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

// SDMA 4 (docs/Hardware/AMD/Vega.md 13.1, 10.12) on every GFX9 chip: 2 engines on Vega 10/12/20, 1 on the Raven and Renoir families,
// 8 on Arcturus, 5 on Aldebaran, each addressed from its own base (4.2). This class programs the engines:
//   - the start sequence of 13.1 on bare metal (direct microcode load, un-halt, context switching with the phase quantum, the utilisation
//     counter and the UTCL1 timeout, the gfx and page queues, UTC L1, power gating) and the different order of a virtual function;
//   - the queue resume of 13.1 for the gfx and the page queue (identical register sets 0x60 dwords apart);
//   - the phase-quantum encoding, clock gating (13.1.1), power gating (13.1.2), fini (13.1.3), the trap enable and the idle test;
//   - the interrupt decoding of 13.1 (client ID per engine, the queue of a trap's ring ID, the source IDs).
// The packets on the rings and the ring tests are AmdgpuCore's (AmdCoreSdmaWriter, ring_test_sdma).
//
// Locking: none of its own. The bring-up, fini and the power calls run from the device's power path one at a time; the trap enable is a
// read-modify-write of SDMA_CNTL that the interrupt owner serializes with them.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9Chip.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9Registers.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"

namespace hardware::amd_gfx9 {

inline constexpr uint32_t kSdmaMaxEngines = 8;
inline constexpr uint32_t kSdmaDefaultTimeSlice = 32;     // 13.1 step 3: the driver default, in 1K clock cycles
inline constexpr uint32_t kSdmaUtcl1Timeout = 0x00800080u;
inline constexpr uint32_t kSdmaPageRegisterStride = 0x60; // SDMA0_PAGE_* = SDMA0_GFX_* + 0x60 dwords
inline constexpr uint64_t kSdmaAddressLimit = 1ull << 48;
inline constexpr uint32_t kSdmaMinRingBytes = 256;

enum class SdmaStatus : uint8_t {
  kOk,
  kBadArgument,     // a queue the registers cannot take, a missing page queue, an engine the chip does not have
  kAbsent,          // the chip has no such feature (power gating, a clock-gating kind)
  kNoPowerControl,  // an APU whose SMU power request (13.1.2) has no one to carry it out
  kPowerFailed,     // the SMU refused to power the engines up
};

enum class SdmaQueue : uint8_t { kGfx, kPage };

// 13.1.2: "On APUs the SMU is asked to power SDMA up before init and down after fini" (the SMU owner, F3/F4).
class ISdmaPowerControl {
 public:
  [[nodiscard]] virtual bool power_up_sdma() = 0;
  virtual void power_down_sdma() = 0;

 protected:
  constexpr ISdmaPowerControl() = default;
  ~ISdmaPowerControl() = default;
};

// One queue (gfx or page) of an engine. Addresses are GPU addresses.
struct SdmaQueueParams {
  uint64_t ring_address = 0;        // 256-byte aligned
  uint32_t ring_bytes = 0;          // a power of two from kSdmaMinRingBytes to 2^33 / 4 (RB_SIZE has 5 bits)
  uint64_t rptr_address = 0;        // 4-byte aligned
  uint64_t wptr_poll_address = 0;   // 4-byte aligned
  bool use_doorbell = true;
  uint32_t doorbell_dword = 0;      // 10.12
  uint64_t write_pointer = 0;       // the ring's current write pointer in dwords (13.1 queue resume step 7)
};

struct SdmaEngineSetup {
  SdmaQueueParams gfx;
  bool has_page = false;            // page-queue parameters given (needed when sdma_page_queue_used())
  SdmaQueueParams page;
  ArrayView<const uint32_t> microcode;   // direct load only (13.1 step 1): the image's microcode words
};

struct SdmaStartOptions {
  bool direct_load = false;         // the PSP does not load the firmware
  uint32_t firmware_version = 0;    // the SDMA firmware version (8.3 gates; written to UCODE_ADDR after a direct load)
  uint32_t time_slice = kSdmaDefaultTimeSlice;   // 0: no phase quantum is written
  bool virtual_function = false;
  bool power_gating = true;         // when the chip has it (power_gating_flags() kPgSdma)
};

// 13.1 step 3: the PHASEn_QUANTUM value for a time slice of `slice` (1K clocks): UNIT [3:0], VALUE [23:8].
uint32_t sdma_phase_quantum(uint32_t slice);
// 13.1 interrupts: the engine of an IV client ID (SDMA0 0x08, SDMA1 0x09, SDMA2 0x01, SDMA3 0x04, SDMA4 0x05, SDMA5 0x11, SDMA6 0x13,
// SDMA7 0x18), absent for another client or an engine the chip does not have.
[[nodiscard]] Optional<uint32_t> sdma_engine_of_client(Chip chip, uint32_t client_id);
uint32_t sdma_client_id(uint32_t engine);   // 0 for an engine above 7
// The queue a trap IV's ring ID names: 0 the gfx queue; the page queue is 1 on SDMA 4.2.0 and 3 otherwise. Absent for any other ID.
[[nodiscard]] Optional<SdmaQueue> sdma_queue_of_ring_id(Chip chip, uint32_t ring_id);
// 13.1 interrupt source IDs.
enum SdmaSource : uint32_t {
  kSdmaSrcAtomicReturnDone = 217, kSdmaSrcAtomicTimeout = 218, kSdmaSrcIbPreempted = 219, kSdmaSrcEccError = 220, kSdmaSrcPageFault = 221,
  kSdmaSrcPageNull = 222, kSdmaSrcXnack = 223, kSdmaSrcTrap = 224, kSdmaSrcSemaphoreIncomplete = 225, kSdmaSrcSemaphoreWaitFail = 226,
  kSdmaSrcSramEcc = 228, kSdmaSrcPreempt = 240, kSdmaSrcVmHole = 242, kSdmaSrcContextEmpty = 243, kSdmaSrcInvalidDoorbell = 244,
  kSdmaSrcFrozen = 245, kSdmaSrcPollTimeout = 246, kSdmaSrcSrbmWrite = 247,
};
// 8.3 and 10.12: whether the page queue is created (SDMA 4.0.0 and 4.2.0 with new enough firmware, not on a Vega 10 VF).
bool sdma_page_queue_used(Chip chip, uint32_t firmware_version, bool virtual_function);
// 13.1.2: SDMA 4.1.x (Raven family, Renoir family) power gating.
bool sdma_power_gating_supported(Chip chip);

class AmdGfx9Sdma {
 public:
  // `power` carries out the SMU requests of an APU (13.1.2); null on a discrete chip, or where no SMU owner exists yet.
  AmdGfx9Sdma(amd_core::AmdCoreMmio& mmio, Chip chip, const Bases& bases, ISdmaPowerControl* power = nullptr)
      : mmio_(mmio), chip_(chip), bases_(bases), power_(power) {}
  AmdGfx9Sdma(const AmdGfx9Sdma&) = delete;
  AmdGfx9Sdma& operator=(const AmdGfx9Sdma&) = delete;

  uint32_t engines() const;
  // The register word of an SDMA0-indexed register on engine `engine`; false for an engine the chip does not have.
  [[nodiscard]] bool word(uint32_t engine, reg::Reg r, uint32_t* out) const;
  uint32_t read(uint32_t engine, reg::Reg r);
  void write(uint32_t engine, reg::Reg r, uint32_t value);
  // Read-modify-write (always written: the sequences of 13.1 write even a value that is already there, such as the second un-halt).
  void update(uint32_t engine, reg::Reg r, uint32_t mask, uint32_t value);

  // 13.1: brings every engine up. `setups` has one entry per engine (engines()). Nothing is written when an argument is refused.
  [[nodiscard]] SdmaStatus start(ArrayView<const SdmaEngineSetup> setups, const SdmaStartOptions& options);
  // 13.1 step 1 on one engine: halt, UCODE_ADDR = 0, every word to UCODE_DATA, UCODE_ADDR = the version.
  [[nodiscard]] SdmaStatus load_microcode(uint32_t engine, ArrayView<const uint32_t> microcode, uint32_t version);
  // 13.1 queue resume (steps 1-9) of one queue.
  [[nodiscard]] SdmaStatus resume_queue(uint32_t engine, SdmaQueue queue, const SdmaQueueParams& params, bool virtual_function);
  // RB_ENABLE = 0, IB_ENABLE = 0 on one queue.
  void stop_queue(uint32_t engine, SdmaQueue queue);
  // 13.1 step 3 (enable) / 13.1.3 (disable) on every engine.
  void context_switch(bool enable, const SdmaStartOptions& options);
  // F32_CNTL.HALT on every engine.
  void halt(bool halted);
  // 13.1.3: context switching off, every queue off, halt; then, on an APU, the SMU powers SDMA down.
  void fini();

  // 13.1.1: kAbsent when the chip's clock-gating flags do not have the kind (kCgSdmaMgcg / kCgSdmaLs).
  [[nodiscard]] SdmaStatus set_medium_grain_clock_gating(bool enable);
  [[nodiscard]] SdmaStatus set_light_sleep(bool enable);
  // 13.1.2 on every engine; kAbsent where the chip has no SDMA power gating.
  [[nodiscard]] SdmaStatus init_power_gating();
  // 13.1: SDMA_CNTL.TRAP_ENABLE.
  [[nodiscard]] SdmaStatus set_trap_interrupt(uint32_t engine, bool enable);
  // 13.1: STATUS_REG.IDLE on every engine.
  bool idle();

 private:
  struct QueueRegs;
  // The clock-gating writes of 13.1.1, made only when the value changes.
  void update_if_changed(uint32_t engine, reg::Reg r, uint32_t mask, uint32_t value);
  [[nodiscard]] static bool valid_queue(const SdmaQueueParams& params);

  amd_core::AmdCoreMmio& mmio_;
  Chip chip_;
  Bases bases_;
  ISdmaPowerControl* power_;
};

}  // namespace hardware::amd_gfx9
