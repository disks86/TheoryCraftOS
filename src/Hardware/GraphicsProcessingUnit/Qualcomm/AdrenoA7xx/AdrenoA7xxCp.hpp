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

// The command processor of the A7xx (docs/Hardware/Qualcomm/AdrenoA7xx.md):
//
//   fenced writes (6.2)          CP_RB_WPTR (status bit 0) and the context-switch registers (bit 1) through the GMU AHB fence, and the
//                                wake-on-fence poll of RPMH_POWER_STATE before a preemption; plain writes on the A702 (no GMU)
//   AdrenoA7xxKernelBuffers      the kernel's GPU buffers of 7.1 step 7: rings of 32 KiB, memptrs (10.1), the privileged read-pointer shadow
//                                (one dword per ring), the power-up list (10.5), the preemption and SMMU-info records (10.6) and the kernel
//                                postamble, all GPU-privileged except the SMMU-info records and the postamble (GPU read-only)
//   run_cp_start()               steps 32 to 42 of section 7.3: SQE base, ring registers, shadow and BV read-pointer addresses, the preemption
//                                hardware init, SQE start, the power-up list, CP_ME_INIT (10.2) and the idle wait, the zap shader or
//                                RBBM_SECVID_TRUST_CNTL, the preemption start
//   wait_for_idle()              section 15.6: both read pointers at the write pointer, then RBBM_STATUS, HANG_DETECT and the GMU busy bit
//
// The GPU address space and its memory come through adreno_gmu::IAdrenoGmuGpuMemory (the unit's address-space code implements it over the GPU
// SMMU). Nothing here locks: the device instance runs start and recovery from one thread, and submission (AdrenoA7xxSubmit) owns the rings
// afterwards.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA7xx/AdrenoA7xxCatalog.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsCp.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsRing.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuAccess.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuGpuInit.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuPowerUpList.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuRegisterMap.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuSecureWorld.hpp"

namespace hardware::adreno_a7xx {

// The command-stream generation of the chip: the A702 is an A6xx design (A6xx packet set, one pipe), the others are A7xx.
adreno_cs::Generation cs_generation(const ChipConfig& chip);

// ------------------------------------------------------------------------------------------------------------------- fenced writes (6.2)

// CP_RB_WPTR through the fence (WRITEDROPPED0). The A702 writes it directly.
[[nodiscard]] adreno_gmu::FencedWrite write_wptr(adreno_gmu::AdrenoGmuRegisterMap& map, const ChipConfig& chip, driver::ITimeSource& time,
                                                 uint32_t wptr);
// A register of the fenced range from CP_CONTEXT_SWITCH_CNTL (0x8a0, 0x32 registers) through the fence (WRITEDROPPED1); 64-bit registers as two
// fenced writes, low dword first. False-equivalent (Lost) for a register outside the range.
[[nodiscard]] adreno_gmu::FencedWrite write_context_switch(adreno_gmu::AdrenoGmuRegisterMap& map, const ChipConfig& chip, driver::ITimeSource& time,
                                                           uint32_t reg, uint32_t value);
[[nodiscard]] adreno_gmu::FencedWrite write_context_switch64(adreno_gmu::AdrenoGmuRegisterMap& map, const ChipConfig& chip,
                                                             driver::ITimeSource& time, uint32_t reg, uint64_t value);
inline constexpr uint32_t kFencedRangeFirst = 0x008a0, kFencedRangeCount = 0x32;
// Wake on fence (KGSL): after the first fenced write before a preemption, poll GPU_GMU_CX_GMU_RPMH_POWER_STATE bits 3:0 for 0 (ACTIVE), every
// 100 us for up to 100 ms. True at once on the A702.
inline constexpr uint64_t kWakePollUs = 100, kWakeTimeoutUs = 100'000;
inline constexpr uint32_t kRpmhPowerStateMask = 0xf, kRpmhPowerStateActive = 0;
[[nodiscard]] bool wait_gmu_active(adreno_gmu::AdrenoGmuRegisterMap& map, const ChipConfig& chip, driver::ITimeSource& time);

// ------------------------------------------------------------------------------------------------------------------- kernel buffers (7.1, 10)

inline constexpr uint32_t kMaxRings = 4;
inline constexpr uint32_t kRingBytes = 32 * 1024;
inline constexpr uint32_t kRbCntlValue = 0x20c;            // BUFSZ 12 (32 KiB), BLKSZ 2; NO_UPDATE clear: the CP writes the shadow (APRIV)
inline constexpr uint32_t kRptrBlockBytes = 32;
inline constexpr uint32_t kSmmuInfoBytes = 4096;
inline constexpr uint32_t kShadowBytes = 4096;             // one dword per ring
// The preemption record header offsets that the host writes after init (10.6).
inline constexpr uint32_t kRecordRptr = 0x14, kRecordWptr = 0x18;
inline constexpr uint32_t kSmmuInfoTtbr0 = 0x08, kSmmuInfoAsid = 0x10, kSmmuInfoContextIdr = 0x14;

class AdrenoA7xxKernelBuffers {
 public:
  enum class Status : uint8_t { Ok, NoMemory, BadInput };

  // `rings`: 1, or 2 to 4 on a chip with the PREEMPTION quirk (one per priority level, section 10.1). Everything zeroed; the postamble built
  // (10.6), the power-up list allocated (not filled: run_cp_start() does that). On a failure nothing stays allocated.
  [[nodiscard]] Status allocate(adreno_gmu::IAdrenoGmuGpuMemory& memory, const ChipConfig& chip, uint32_t rings);
  void release(adreno_gmu::IAdrenoGmuGpuMemory& memory);
  bool allocated() const { return rings_ != 0; }

  uint32_t rings() const { return rings_; }
  bool preemption() const { return rings_ > 1; }
  adreno_cs::Ring& ring(uint32_t index) { return slots_[index].ring; }
  adreno_cs::Memptrs& memptrs(uint32_t index) { return slots_[index].memptrs; }
  uint64_t shadow_address(uint32_t index) const { return shadow_.gpu_address + uint64_t{index} * 4; }
  // The BR read pointer the CP last wrote to the ring's shadow dword (invalidated first).
  uint32_t shadow_rptr(uint32_t index) const;
  // The BV read pointer in memptrs (invalidated first).
  uint32_t bv_rptr(uint32_t index);
  ByteView record(uint32_t index) const { return slots_[index].record.host; }
  uint64_t record_address(uint32_t index) const { return slots_[index].record.gpu_address; }
  ByteView smmu_info(uint32_t index) const { return slots_[index].smmu_info.host; }
  uint64_t smmu_info_address(uint32_t index) const { return slots_[index].smmu_info.gpu_address; }
  uint64_t postamble_address() const { return postamble_.gpu_address; }
  ConstByteView postamble() const { return postamble_.host; }
  adreno_gmu::AdrenoGmuPowerUpList& power_up_list() { return power_up_list_; }

  // Rings and memptrs back to empty and every shadow dword 0 (section 7.3 before the ring registers, and 15.7 step 10).
  void reset_rings();
  // Section 10.6 hardware init and 15.7 step 10: each record zeroed and its header written (magic, cntl 0x20c, the shadow, ring base, counter 0,
  // the BV read pointer); each SMMU-info record set to the global page table `global_ttbr0` with ASID 0xdecafbad. False without preemption.
  [[nodiscard]] bool reset_preemption_records(uint64_t global_ttbr0);
  // 10.6 trigger step 2: the SMMU-info record of `index` (the process now on that ring) and the record's saved write pointer.
  void prepare_switch(uint32_t index, uint64_t ttbr0, uint32_t asid, uint32_t context_idr, uint32_t wptr);

 private:
  struct Slot {
    adreno_gmu::GpuBuffer ring_buffer{}, memptrs_buffer{}, record{}, smmu_info{};
    adreno_cs::Ring ring;
    adreno_cs::Memptrs memptrs;
  };
  [[nodiscard]] bool allocate_slot(adreno_gmu::IAdrenoGmuGpuMemory& memory, Slot& slot, uint64_t record_bytes);
  void release_slot(adreno_gmu::IAdrenoGmuGpuMemory& memory, Slot& slot);
  Slot slots_[kMaxRings];
  adreno_gmu::GpuBuffer shadow_{}, postamble_{};
  adreno_gmu::AdrenoGmuPowerUpList power_up_list_;
  uint32_t rings_ = 0;
};

// ------------------------------------------------------------------------------------------------------------------- idle (15.6)

inline constexpr uint64_t kIdleTimeoutUs = 1'000'000, kIdlePollUs = 10;
inline constexpr uint32_t kRbbmStatusCpAhbBusyCxMaster = 1u << 0;
enum class IdleStatus : uint8_t { Idle, RingNotDrained, Busy };
const char* idle_status_name(IdleStatus status);
// The busy test alone: RBBM_STATUS & ~CP_AHB_BUSY_CX_MASTER == 0, no HANG_DETECT in RBBM_INT_0_STATUS, and on GMU chips GPUBUSYIGNAHB clear in
// GPU_GMU_AO_GPU_CX_BUSY_STATUS.
bool gpu_idle(adreno_gmu::AdrenoGmuRegisterMap& map, const ChipConfig& chip);
// Waits (1 s each) until ring `index`'s BR read pointer, and on chips with BV its BV read pointer, equal `wptr`, then until gpu_idle().
[[nodiscard]] IdleStatus wait_for_idle(adreno_gmu::AdrenoGmuRegisterMap& map, const ChipConfig& chip, AdrenoA7xxKernelBuffers& buffers,
                                       uint32_t index, uint32_t wptr, driver::ITimeSource& time);

// ------------------------------------------------------------------------------------------------------------------- CP start (7.3 32-42)

// Appends `stream` to ring `index`, commits it and rings the doorbell (fenced). The ring waits for space on the shadow read pointer.
enum class RingWrite : uint8_t { Ok, Stream, Doorbell };
[[nodiscard]] RingWrite write_to_ring(adreno_gmu::AdrenoGmuRegisterMap& map, const ChipConfig& chip, AdrenoA7xxKernelBuffers& buffers,
                                      uint32_t index, ArrayView<const uint32_t> stream, driver::ITimeSource& time, uint32_t* wptr_out = nullptr);

struct CpStartInput {
  const ChipConfig* chip = nullptr;
  const adreno_gmu::ChipInfo* gmu_chip = nullptr;
  AdrenoA7xxKernelBuffers* buffers = nullptr;
  uint64_t sqe_address = 0;                 // the loaded SQE image (adreno_gmu::AdrenoGmuSqe::sqe_address)
  adreno_gmu::AdrenoGmuZap* zap = nullptr;  // the zap decision of this boot (prepare() done)
  uint64_t global_ttbr0 = 0;                // the kernel page table, for the SMMU-info records
};

enum class CpStartError : uint8_t {
  None,
  BadInput,      // missing pieces, buffers not allocated, no SQE
  Ring,          // CP_RB_CNTL cannot be expressed (never with 32 KiB)
  Preemption,    // the records could not be written
  PowerUpList,   // the list could not be filled (its status is in the report)
  OutOfMemory,   // a packet stream could not be built
  Stream,        // a stream did not fit the ring
  Doorbell,      // the fenced WPTR write was lost
  NotIdle,       // the CP did not drain or go idle after CP_ME_INIT or CP_SET_SECURE_MODE
  Zap,           // no zap decision (prepare() failed or not called)
};
const char* cp_start_error_name(CpStartError error);

struct CpStartReport {
  CpStartError error = CpStartError::BadInput;
  uint32_t step = 0;                        // the step of section 7.3 that failed (32-42), 0 on success
  IdleStatus idle = IdleStatus::Idle;
  adreno_gmu::AdrenoGmuPowerUpList::Status list = adreno_gmu::AdrenoGmuPowerUpList::Status::Ok;
  bool secure_mode_left = false;            // CP_SET_SECURE_MODE 0 was sent (zap shader), false: RBBM_SECVID_TRUST_CNTL written 0
  bool preemption_started = false;
  bool sqe_halted = false;                  // a failure after step 38 halted the SQE again (CP_SQE_CNTL = 3)
  [[nodiscard]] bool ok() const { return error == CpStartError::None; }
};

// Steps 32 to 42 after run_hw_init() (the caller still holds the OOB GPU_SET vote). The rings are reset first. A failure after the SQE was
// started halts it again; the caller then powers the GPU down.
[[nodiscard]] CpStartReport run_cp_start(adreno_gmu::AdrenoGmuRegisterMap& map, const CpStartInput& input, driver::ITimeSource& time,
                                         allocators::IAllocator& allocator);

// The CP_ME_INIT stream of section 10.2 for the chip (A7xx: CP_THREAD_CONTROL 0x08000000 then the 7-dword CP_ME_INIT with the power-up list;
// A702: the 8-dword A6xx form). False when it cannot be built.
[[nodiscard]] bool build_cp_init_stream(const ChipConfig& chip, const adreno_gmu::ChipInfo& gmu_chip, uint64_t power_up_list,
                                        adreno_cs::StreamWriter& out);

}  // namespace hardware::adreno_a7xx
