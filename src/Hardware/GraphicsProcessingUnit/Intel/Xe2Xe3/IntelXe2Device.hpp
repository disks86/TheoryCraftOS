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

// The bring-up of one Xe2/Xe3 device (docs/Hardware/Intel/Xe2Xe3.md 7.1 steps 1 to 22) and its removal, over the parts of this unit:
//
//   1  PCI match (1.2) of the IDs the bus driver read; enabling the function and bus mastering is the bus driver's (M1).
//   3  BAR 0 (its first 16 MiB) is mapped by the caller and handed in.
//   4  physical function only: the unit drives no virtual function.
//   5  discrete: the power controller's ready wait and the boot status (IntelXe2Survivability); survivability mode ends the probe.
//   6  discrete: GU_CNTL bit 7 (local memory initialised), else the device is unusable.
//   7  GMD_ID of both GTs, the IP versions (1.3); 2: the device workarounds (they need the IP steppings, so after 7).
//   8  the display IP is the display unit's (H1); only the version expected for the platform is recorded.
//   9/12 the PAT table is selected per GT from the graphics version; workaround 16029380221 is page_tables_cached().
//   10 the DMA width is the platform's (dma_address_bits(), for the caller's allocator).
//   11 every GT's early init (IntelXe2Gt::early_init).
//   13 the GGTT: 4 GiB, the WOPCM size from STOLEN_RESERVED, every entry at a scratch page this class allocates.
//   14 the function-level reset is run by fini() (15.5) when the options ask for it.
//   15 flat CCS: the platform's claim and XE2_FLAT_CCS_BASE_RANGE_LOWER bit 0 (steered).
//   16 local and stolen memory (9.1); the memory managers on top are the submission backend's.
//   17 error reporting at load (14.5, IntelXe2HwError::scan_at_load); the SoC remapper and system controller are J5/J7's.
//   19 the interrupt registers reset (14.2 steps 1 to 3); the handler is installed by the caller around handle_interrupt().
//   20 every GT's init (7.2); then 14.2 step 5 (post_install).
//   22 FUSE2 bit 2: pre-production hardware is reported.
//
// A failure at any step undoes the steps before it in reverse order; the device is then Failed and probe() may be called again.
// Threading: probe, suspend, resume and fini are called one at a time by the device's owner; handle_interrupt from the interrupt line.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/Driver/FirmwareSource.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Gt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2HwError.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Memory.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Pcode.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Survivability.hpp"
#include "Utility/Optional.hpp"

namespace hardware::intel_xe2 {

struct Xe2PciInfo {
  uint16_t vendor = 0, device = 0;
  uint8_t revision = 0, class_code = 0, subclass = 0;
  bool force = false;              // the administrator's force-probe list names the device (1.2)
  uint64_t bar2_base = 0, bar2_size = 0;   // BAR 2 (local memory on discrete parts, the stolen aperture on integrated ones)
};

struct Xe2DeviceParts {
  driver::IRegisterSpace* bar0 = nullptr;     // BAR 0 from its start, at least 16 MiB
  driver::ITimeSource* time = nullptr;
  allocators::IAllocator* allocator = nullptr;
  driver::IFirmwareSource* firmware = nullptr;
  IXe2GtClient* client = nullptr;             // the submission backend (golden images, migration contexts, scheduling)
  IXe2WedgeSink* wedge = nullptr;             // null: the device only records the wedge
  IXe2InterruptSink* events = nullptr;        // engine, GSC/KCR, tile-0 and G-unit sources; null: counted and dropped
  IXe2StolenMemory* stolen = nullptr;         // null: the GuC is given no stolen memory
  intel_uc::IUcLogSink* log_sink = nullptr;
  intel_uc::IUcGgtt* uc_ggtt = nullptr;       // null: the device's own IntelXe2UcGgtt (the memory backend may give its own)
};

struct Xe2DeviceOptions {
  bool force_survivability = false;      // 15.6: the administrator's switch
  uint64_t ready_timeout_us = IntelXe2Pcode::kDiscreteReadyUs;
  bool msix = false;
  bool psmi = false;
  bool multi_queue_disabled = false;
  uint32_t compute_engines_shared = 1;
  bool gsc_firmware = true;              // look for a GSC file (7.4)
  bool flr_at_removal = true;            // 7.1 step 14
  uint64_t ggtt_bytes = kGgttMaxBytes;   // the span of the GGTT (4 GiB; less only in a test)
  intel_uc::UcGucOptions guc;
};

enum class DeviceStep : uint8_t {
  None,
  Arguments,       // a part missing
  Match,           // step 1: not a device of this unit
  Survivability,   // step 5: the pcode ready wait failed or the mailbox reads all-ones
  LocalMemory,     // step 6 or 16: memory not trained, or the local-memory registers are invalid
  Identify,        // step 7
  EarlyGt,         // step 11
  Ggtt,            // step 13 (also: no memory for the scratch page, an invalid WOPCM code)
  Gt,              // step 20 (gt_failed() names the GT, the GT's failed_step() the step)
  WrongState,
};
const char* device_step_name(DeviceStep step);

enum class DeviceState : uint8_t { Off, Survivability, Running, Suspended, Failed };
const char* device_state_name(DeviceState state);

class IntelXe2Device final : private IXe2WedgeSink, private IXe2InterruptSink {
 public:
  IntelXe2Device(const Xe2DeviceParts& parts, const Xe2DeviceOptions& options);
  ~IntelXe2Device();
  IntelXe2Device(const IntelXe2Device&) = delete;
  IntelXe2Device& operator=(const IntelXe2Device&) = delete;

  // 7.1. True when the device runs (state Running) or stopped in survivability mode (state Survivability: only the services
  // IntelXe2Survivability::allowed() names may be offered). False: failed_step() says where; everything done was undone.
  [[nodiscard]] bool probe(const Xe2PciInfo& pci);
  // Removal: every GT unloaded, interrupts off, the GGTT and the scratch page given back, then the FLR of 15.5 if asked for.
  void fini();
  // 15.3 for the GTs (the display is its unit's, the eviction of local memory the memory backend's: IntelXe2Stack). resume(true)
  // after a power loss (D3cold) runs resume steps 1 to 3 first: on a discrete part the pcode ready wait (6.5, 180 s) and the
  // local-memory check of 7.1 step 6, then the GGTT written again from its copies (IntelXe2Ggtt::restore) and invalidated. A failure
  // there leaves the device Suspended with DeviceStep::Survivability, LocalMemory or Ggtt, and the owner re-probes it. Then, after
  // any resume, step 2's RC_CONTROL = RC_STATE = 0 and step 5's restart of each GT (IntelXe2Gt::resume).
  [[nodiscard]] bool suspend();
  [[nodiscard]] bool resume(bool lost_state);
  // Resumes after a power loss that restored the GGTT (counted for the status).
  uint32_t ggtt_restores() const { return __atomic_load_n(&ggtt_restores_, __ATOMIC_RELAXED); }

  // The interrupt line's handler (14.4). False: the interrupt was not this device's.
  bool handle_interrupt();

  DeviceState state() const { return static_cast<DeviceState>(__atomic_load_n(&state_, __ATOMIC_ACQUIRE)); }
  DeviceStep failed_step() const { return failed_step_; }
  Gt gt_failed() const { return gt_failed_; }
  IdentifyStatus identify_status() const { return identify_status_; }
  const Xe2Identity& identity() const { return identity_; }
  bool discrete() const { return identity_.valid() && identity_.properties().discrete; }
  uint8_t dma_address_bits() const { return identity_.valid() ? identity_.properties().dma_address_bits : 0; }
  bool flat_ccs() const { return flat_ccs_; }
  bool preproduction() const { return preproduction_; }
  bool page_tables_cached() const { return page_tables_cached_; }
  const Xe2LocalMemory& local_memory() const { return local_; }
  // Stolen memory as probed (size 0: none, or the probe gave up as 9.1 allows).
  const Xe2Stolen& stolen_memory() const { return stolen_; }
  bool wedged() const { return __atomic_load_n(&wedged_, __ATOMIC_ACQUIRE); }
  uint32_t dropped_interrupts() const { return __atomic_load_n(&dropped_interrupts_, __ATOMIC_RELAXED); }

  IntelXe2Gt* gt(Gt which);
  uint32_t gt_count() const { return gt_count_; }
  IntelXe2Mmio* mmio() { return mmio_.has_value() ? &*mmio_ : nullptr; }
  IntelXe2Ggtt* ggtt() { return ggtt_.has_value() ? &*ggtt_ : nullptr; }
  IntelXe2Tlb* tlb() { return tlb_.has_value() ? &*tlb_ : nullptr; }
  IntelXe2Survivability* survivability() { return survivability_.has_value() ? &*survivability_ : nullptr; }
  IntelXe2Interrupts* interrupts() { return interrupts_.has_value() ? &*interrupts_ : nullptr; }
  IntelXe2Steering* steering() { return steering_.has_value() ? &*steering_ : nullptr; }
  IntelXe2Forcewake* forcewake() { return forcewake_.has_value() ? &*forcewake_ : nullptr; }
  // The GGTT memory the GuC and the contexts live in (the parts' uc_ggtt, else the device's own) from step 16 of probe() on; null before.
  intel_uc::IUcGgtt* uc_ggtt() { return uc_ggtt_; }

 private:
  // IXe2WedgeSink
  void declare_wedged(WedgeRecovery recovery) override;
  // IXe2InterruptSink
  void engine_interrupt(EngineId engine, uint16_t bits) override;
  void guc_interrupt(Gt gt, uint16_t bits) override;
  void other_interrupt(Xe2IrqOther source, uint16_t bits) override;
  void hardware_error(uint32_t severities) override;
  void tile0_interrupt(Xe2Tile0Source source) override;
  void gunit_misc_interrupt(uint32_t identity) override;
  void unknown_identity(uint32_t word, uint32_t identity) override;

  [[nodiscard]] bool fail(DeviceStep step);
  void set_state(DeviceState state) { __atomic_store_n(&state_, static_cast<uint8_t>(state), __ATOMIC_RELEASE); }
  [[nodiscard]] bool probe_memory();
  [[nodiscard]] bool init_ggtt();
  // Undo in reverse: the GTs from `gts_inited` down, interrupts, the GGTT, the per-device objects.
  void teardown(uint32_t gts_inited, bool interrupts_reset);
  void drop_objects();

  Xe2DeviceParts parts_;
  Xe2DeviceOptions options_;
  Xe2Identity identity_;
  Xe2PciInfo pci_;

  Optional<IntelXe2Mmio> mmio_;
  Optional<IntelXe2Pcode> pcode_;
  Optional<IntelXe2Survivability> survivability_;
  Optional<IntelXe2HwError> hw_error_;
  Optional<IntelXe2Forcewake> forcewake_;
  Optional<IntelXe2Steering> steering_;
  Optional<IntelXe2Ggtt> ggtt_;
  Optional<IntelXe2Interrupts> interrupts_;
  Optional<IntelXe2Tlb> tlb_;
  Optional<IntelXe2UcGgtt> own_uc_ggtt_;
  intel_uc::IUcGgtt* uc_ggtt_ = nullptr;
  Optional<IntelXe2Gt> gts_[2];
  uint32_t gt_count_ = 0;
  driver::DmaBuffer scratch_;

  Xe2LocalMemory local_;
  Xe2Stolen stolen_;
  bool flat_ccs_ = false;
  bool preproduction_ = false;
  uint32_t ggtt_restores_ = 0;
  bool page_tables_cached_ = false;
  uint8_t state_ = static_cast<uint8_t>(DeviceState::Off);
  DeviceStep failed_step_ = DeviceStep::None;
  Gt gt_failed_ = Gt::Primary;
  IdentifyStatus identify_status_ = IdentifyStatus::Ok;
  bool wedged_ = false;
  uint32_t dropped_interrupts_ = 0;
};

}  // namespace hardware::intel_xe2
