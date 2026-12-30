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

// The interrupt handler of the GFX9 chips (OSSSYS 4.x), docs/Hardware/AMD/Vega.md 14.1-14.3 with the PSP register programming of a
// virtual function (13.2a, last part):
//   - the two variants ("Vega 10 IH": OSSSYS 4.0.x, 4.1.x, 4.3.0; "Vega 20 IH": OSSSYS 4.2.x, 4.4.0) and their register indices;
//   - which rings a chip has (ring 0; rings 1 and 2 on discrete chips), their sizes and doorbells, the retry-fault CAM;
//   - IH init in the order of 14.2, the enable writes of each variant, the disable of 14.3;
//   - the ring read of 14.3: the write pointer from the write-back slot (ring 0) or the register (rings 1, 2), overflow recovery, the
//     read-pointer update through the doorbell or IH_RB_RPTR with the VF re-arm, self-interrupts that ask for ring 1 or 2.
//
// The IV entry, its decode and the source dispatch table are AmdgpuCore's (decode_iv, AmdCoreIrqTable); the write-back slots are its
// AmdCoreWriteback. AmdCoreIh / AmdCoreIhRing are not used: they follow the OSSSYS 6 sequence of AmdgpuCore.md 14 (a retry CAM at
// ih + 2, one enable sequence, every write pointer from memory), which differs from 14.1-14.3 (status file, decision D7).
//
// Locking: init / disable / enable are called by the owner, serialized with each other. process_all() runs from one thread at a time
// (a second caller returns at once); pending() only reads memory and is safe from the interrupt routine.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/InterruptLines.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreIh.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreRing.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9Nbio.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_gfx9 {

enum class IhVariant : uint8_t { kVega10, kVega20 };
IhVariant ih_variant(Chip chip);

inline constexpr uint32_t kIhRingCount = 3;
inline constexpr uint32_t kIhRing0Bytes = 256 * 1024;
inline constexpr uint32_t kIhRing1Bytes = 4096;
inline constexpr uint32_t kIhRing2Bytes = 4096;
inline constexpr uint32_t kIhSoftRingBytes = 16 * 1024;
inline constexpr uint64_t kIhDisableWaitUs = 1000;      // 14.3: 1 ms after disabling before reprogramming
inline constexpr uint32_t kIhVfRptrRetries = 10;        // 14.3
inline constexpr uint32_t kIhEntriesPerPass = 31;

// 14.1: whether a chip has ring 1 / ring 2 (ring 0 always), and the retry CAM.
bool ih_ring_present(Chip chip, uint32_t ring);
bool ih_has_retry_cam(Chip chip);
uint32_t ih_ring_bytes(uint32_t ring);
// The dword doorbell of a ring (ring 0 ih << 1, ring 1 (ih + 1) << 1, ring 2 (ih + 2) << 1) and of the retry CAM ((ih + 3) << 1).
constexpr uint32_t ih_ring_doorbell_dword(uint32_t ih_doorbell_index, uint32_t ring) { return (ih_doorbell_index + ring) << 1; }
constexpr uint32_t ih_retry_cam_doorbell_dword(uint32_t ih_doorbell_index) { return (ih_doorbell_index + 3) << 1; }

// OSSSYS segment 0 indices of 14.1.
struct IhRingRegisterIndices {
  uint32_t cntl, base, base_hi, rptr, wptr, doorbell_rptr;
};
IhRingRegisterIndices ih_ring_registers(IhVariant variant, uint32_t ring);
namespace ih_reg {
inline constexpr uint32_t kRbWptrAddrHi = 0x85;
inline constexpr uint32_t kRbWptrAddrLo = 0x86;
inline constexpr uint32_t kDoorbellRetryCam = 0x88;             // Vega 20 variant
inline constexpr uint32_t kIhCntl = 0xC0;
inline constexpr uint32_t kRetryIntCamCntl = 0xE9;              // Vega 20 variant (Aldebaran 0xEA)
inline constexpr uint32_t kRetryIntCamCntlAldebaran = 0xEA;
inline constexpr uint32_t kChicken = 0x18C;                     // Aldebaran 0x18D
inline constexpr uint32_t kChickenAldebaran = 0x18D;
// IH_RB_CNTL fields.
inline constexpr uint32_t kRbEnable = 1u << 0;
inline constexpr uint32_t kRbSizeShift = 1;
inline constexpr uint32_t kRbSizeMask = 0x1Fu << 1;
inline constexpr uint32_t kRbGpuTsEnable = 1u << 7;
inline constexpr uint32_t kWptrWritebackEnable = 1u << 8;
inline constexpr uint32_t kRbFullDrainEnable = 1u << 9;
inline constexpr uint32_t kWptrOverflowEnable = 1u << 16;
inline constexpr uint32_t kEnableIntr = 1u << 17;
inline constexpr uint32_t kMcSnoop = 1u << 20;
inline constexpr uint32_t kRptrRearm = 1u << 21;
inline constexpr uint32_t kMcRo = 1u << 22;
inline constexpr uint32_t kMcVmidMask = 0xFu << 24;
inline constexpr uint32_t kMcSpaceShift = 28;
inline constexpr uint32_t kMcSpaceMask = 0x7u << 28;
inline constexpr uint32_t kMcSpaceBusAddress = 1;
inline constexpr uint32_t kMcSpaceMcAddress = 4;
inline constexpr uint32_t kWptrOverflowClear = 1u << 31;
// IH_RB_WPTR / IH_RB_RPTR.
inline constexpr uint32_t kRbOverflow = 1u << 0;
inline constexpr uint32_t kPointerOffsetMask = ~uint32_t{3};
// IH_DOORBELL_RPTR / IH_DOORBELL_RETRY_CAM.
inline constexpr uint32_t kDoorbellOffsetMask = 0x0FFFFFFFu;
inline constexpr uint32_t kDoorbellEnable = 1u << 28;
inline constexpr uint32_t kChickenMcSpaceGpaEnable = 1u << 4;
inline constexpr uint32_t kRetryIntCamEnable = 1u << 16;
// PSP GFX_CMD_ID_PROG_REG register IDs (13.2a).
inline constexpr uint32_t kPspRegIhRbCntl = 0;
inline constexpr uint32_t kPspRegIhRbCntlRing1 = 1;
inline constexpr uint32_t kPspRegIhRbCntlRing2 = 2;
}  // namespace ih_reg

// The NBIO steps of IH init (14.2 steps 2 and 5): the interrupt control with the dummy page, and the IH doorbell range (nothing on a
// VF). False when the NBIO refused.
class IAmdGfx9IhNbio {
 public:
  [[nodiscard]] virtual bool ih_interrupt_control(uint64_t dummy_page_bus_address) = 0;
  [[nodiscard]] virtual bool ih_doorbell_range(uint32_t ih_doorbell_index, bool enable) = 0;

 protected:
  constexpr IAmdGfx9IhNbio() = default;
  ~IAmdGfx9IhNbio() = default;
};

// AmdGfx9Nbio's steps (NBIO 6.1, 7.0, 7.4) behind IAmdGfx9IhNbio.
class AmdGfx9NbioIhSteps final : public IAmdGfx9IhNbio {
 public:
  explicit AmdGfx9NbioIhSteps(AmdGfx9Nbio* nbio) : nbio_(nbio) {}
  bool ih_interrupt_control(uint64_t dummy_page_bus_address) override {
    return nbio_ != nullptr && nbio_->program_interrupt_control(dummy_page_bus_address) == NbioStatus::kOk;
  }
  bool ih_doorbell_range(uint32_t ih_doorbell_index, bool enable) override {
    return nbio_ != nullptr && nbio_->set_ih_doorbell_range(ih_doorbell_index, enable) == NbioStatus::kOk;
  }

 private:
  AmdGfx9Nbio* nbio_;
};

// What 14.1-14.3 depend on in one OSSSYS: the variant, which rings exist, where IH_CHICKEN and IH_RETRY_INT_CAM_CNTL are, and when
// step 3 sets IH_CHICKEN.MC_SPACE_GPA_ENABLE.
enum class IhGpaRule : uint8_t {
  kNever,
  kBusRings,          // when ring 0 uses bus addresses (OSSSYS 4.3.0, Renoir; OSSSYS 4.4.2 on bare metal, Vega.Mi300.md 6.3 step 3)
  kDirectLoad,        // when firmware is loaded directly (OSSSYS 4.2.1)
};
struct IhProfile {
  IhVariant variant = IhVariant::kVega10;
  bool ring_present[kIhRingCount] = {true, false, false};
  uint32_t chicken = ih_reg::kChicken;
  uint32_t retry_int_cam_cntl = ih_reg::kRetryIntCamCntl;
  IhGpaRule gpa = IhGpaRule::kNever;
  bool gpa_bare_metal_only = false;   // the rule applies only off a VF (the PSP does not program it on OSSSYS 4.4.2 either)
};
IhProfile ih_profile(Chip chip);
// OSSSYS 4.4.2 of the MI300 family (Vega.Mi300.md 6.2, 6.3): the Vega 20 variant with rings 0 and 1, IH_CHICKEN at 0x18D,
// IH_RETRY_INT_CAM_CNTL at 0xEA, GPA mode on bare metal when the rings use bus addresses.
IhProfile ih_profile_mi300();

// The parts of IH init that belong to other blocks.
class IAmdGfx9IhPlatform {
 public:
  // 14.2 step 6.
  [[nodiscard]] virtual bool enable_bus_mastering() = 0;
  // 13.2a: GFX_CMD_ID_PROG_REG on a VF (the PSP writes the register). False when the PSP refused or did not answer.
  [[nodiscard]] virtual bool psp_program_register(uint32_t register_id, uint32_t value) = 0;

 protected:
  constexpr IAmdGfx9IhPlatform() = default;
  ~IAmdGfx9IhPlatform() = default;
};

// The VM fault entries (9.7, AmdgpuCore.md 9.12) of every ring are offered here before the dispatch table (AmdGfx9Faults).
class IAmdGfx9FaultSink {
 public:
  // True: the entry is a VM fault and was consumed. `ring` is the IH ring (0-2) it came from; `ring_processed` the timestamp of the
  // last entry of that ring's previous pass (0: none yet), for the fault filter.
  virtual bool fault_entry(const amd_core::IvEntry& iv, uint32_t ring, uint64_t ring_processed) = 0;

 protected:
  constexpr IAmdGfx9FaultSink() = default;
  ~IAmdGfx9FaultSink() = default;
};

// One ring's memory: `memory` the CPU view (exactly the ring's bytes / 4 words), `gpu_address` what the IH writes to (256-byte aligned),
// `bus_address` whether that address is a bus (GPA) address rather than an MC address.
struct IhRingMemory {
  ArrayView<uint32_t> memory;
  uint64_t gpu_address = 0;
  bool bus_address = true;
};

struct IhConfig {
  uint32_t ih_doorbell_index = 0;          // 4.3 (64-bit units)
  bool use_doorbells = true;
  bool msi = true;                         // RPTR_REARM on ring 0
  bool virtual_function = false;
  bool ih_registers_indirect = true;       // Vega 20 variant on a VF: the host says IH_RB_CNTL goes through the PSP
  bool direct_firmware_load = false;       // 14.2 step 3 on OSSSYS 4.2.1
  uint64_t dummy_page_bus_address = 0;     // 14.2 step 2 (256-byte aligned)
};

enum class IhStatus : uint8_t {
  kOk,
  kBadConfig,      // a ring the chip does not have or lacks, a size or alignment that does not fit, no doorbell BAR
  kNoWriteback,    // no free write-back slot
  kNbioFailed,     // the NBIO interrupt control or doorbell range was refused
  kBusMaster,      // PCI bus mastering could not be enabled
  kPspFailed,      // a VF's PSP register write failed
};

class AmdGfx9Ih {
 public:
  // `doorbells` is the doorbell BAR (may be null when config.use_doorbells is false).
  AmdGfx9Ih(amd_core::AmdCoreMmio& mmio, Chip chip, const Bases& bases, AmdGfx9Nbio& nbio, amd_core::AmdCoreWriteback& writeback,
            driver::IRegisterSpace* doorbells)
      : mmio_(mmio), profile_(ih_profile(chip)), variant_(profile_.variant), osssys_(bases.osssys), nbio_adapter_(&nbio),
        nbio_(nbio_adapter_), wb_(writeback), doorbells_(doorbells) {}
  // Another OSSSYS (the MI300 family's 4.4.2, Vega.Mi300.md 6.3) at segment base `osssys_base`, with its NBIO steps behind `nbio`.
  AmdGfx9Ih(amd_core::AmdCoreMmio& mmio, const IhProfile& profile, uint32_t osssys_base, IAmdGfx9IhNbio& nbio,
            amd_core::AmdCoreWriteback& writeback, driver::IRegisterSpace* doorbells)
      : mmio_(mmio), profile_(profile), variant_(profile.variant), osssys_(osssys_base), nbio_adapter_(nullptr), nbio_(nbio),
        wb_(writeback), doorbells_(doorbells) {}
  ~AmdGfx9Ih();
  AmdGfx9Ih(const AmdGfx9Ih&) = delete;
  AmdGfx9Ih& operator=(const AmdGfx9Ih&) = delete;

  IhVariant variant() const { return variant_; }
  uint32_t word(uint32_t index) const { return osssys_ + index; }

  // 14.2. `rings[i]` must be given for every ring the chip has (ih_ring_present), with ih_ring_bytes(i) bytes; the others are ignored.
  // On failure nothing is left enabled and every write-back slot is given back.
  [[nodiscard]] IhStatus init(const IhConfig& config, ArrayView<const IhRingMemory> rings, IAmdGfx9IhPlatform& platform);
  // 14.3 last item: every ring off, the pointers 0, then 1 ms. Safe to call when not initialised (it only disables).
  [[nodiscard]] IhStatus disable();
  bool enabled() const { return enabled_; }

  // 14.3: processes ring 0, then any ring a self-interrupt asked for (and rings 1 and 2 when they have entries). Returns the entries
  // handled (self-interrupts included). One caller at a time; a second returns 0.
  uint32_t process_all(const amd_core::AmdCoreIrqTable& table);
  // Ring 0 has entries (reads memory only; for the fast interrupt routine).
  bool pending() const;
  // The fault sink (null: none, the fault entries go to the table). Set before init or while the IH is off.
  void set_fault_sink(IAmdGfx9FaultSink* sink) { __atomic_store_n(&fault_sink_, sink, __ATOMIC_RELEASE); }
  // The timestamp of the last entry of a ring's last processing pass (0: none).
  uint64_t processed_timestamp(uint32_t ring) const {
    return ring < kIhRingCount ? __atomic_load_n(&rings_[ring].processed_ts, __ATOMIC_ACQUIRE) : 0;
  }
  // The timestamp of the newest entry the IH wrote to a ring (the entry before its write pointer), without touching the read side
  // (AmdgpuCore.md 9.12 step 7, the filter expiry); 0 on a ring never written. False: the ring is absent or the IH is off.
  [[nodiscard]] bool last_written_timestamp(uint32_t ring, uint64_t* out) const;

  uint64_t overflows(uint32_t ring) const { return ring < kIhRingCount ? rings_[ring].overflows : 0; }
  bool overflowed_in_software(uint32_t ring) const { return ring < kIhRingCount && rings_[ring].sw_overflow; }
  uint64_t unhandled() const { return unhandled_; }
  uint32_t read_pointer(uint32_t ring) const { return ring < kIhRingCount ? rings_[ring].rptr : 0; }
  uint64_t wptr_writeback_address() const { return wb_.gpu_address(rings_[0].wptr_slot); }
  bool soft_ring_enabled() const { return soft_ring_enabled_; }

  // The fast routine on an interrupt line: wakes `work`, whose routine calls process_all(). False: no line, poll instead.
  [[nodiscard]] bool attach(driver::IInterruptLines& lines, uint32_t line, driver::DeferredWork& work);
  void detach(driver::IInterruptLines& lines, uint32_t line);

 private:
  struct Ring {
    bool present = false;
    ArrayView<uint32_t> memory;
    uint64_t gpu = 0;
    bool bus = true;
    uint32_t bytes = 0, mask = 0;
    uint32_t rptr = 0;
    uint32_t rptr_slot = kNoSlot, wptr_slot = kNoSlot;
    uint32_t doorbell_dword = 0;
    IhRingRegisterIndices regs{};
    uint64_t overflows = 0;
    uint64_t processed_ts = 0;
    bool sw_overflow = false;
  };
  static constexpr uint32_t kNoSlot = 0xFFFFFFFFu;

  [[nodiscard]] bool write_cntl(uint32_t ring, uint32_t value);
  uint32_t cntl_value(uint32_t ring, const Ring& r) const;
  uint32_t read_wptr(uint32_t ring);
  void write_rptr(uint32_t ring);
  uint32_t process_ring(uint32_t ring, const amd_core::AmdCoreIrqTable& table, bool* self_ring1, bool* self_ring2);
  void release_slots();
  static bool interrupt_routine(void* context);

  amd_core::AmdCoreMmio& mmio_;
  IhProfile profile_;
  IhVariant variant_;
  uint32_t osssys_;
  AmdGfx9NbioIhSteps nbio_adapter_;   // the GFX9 NBIO behind IAmdGfx9IhNbio (unused with the profile constructor)
  IAmdGfx9IhNbio& nbio_;
  amd_core::AmdCoreWriteback& wb_;
  driver::IRegisterSpace* doorbells_;
  IAmdGfx9IhPlatform* platform_ = nullptr;
  IAmdGfx9FaultSink* fault_sink_ = nullptr;
  IhConfig config_{};
  Ring rings_[kIhRingCount];
  uint64_t unhandled_ = 0;
  bool enabled_ = false;
  bool soft_ring_enabled_ = false;
  bool busy_ = false;
  driver::DeferredWork* work_ = nullptr;
};

}  // namespace hardware::amd_gfx9
