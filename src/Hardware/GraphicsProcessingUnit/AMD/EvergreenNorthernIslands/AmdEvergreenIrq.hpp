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

// Interrupts of docs/Hardware/AMD/EvergreenNorthernIslands.md section 14 (the IH ring of R600R700.md 14.1):
//
// - the IH ring set-up, enable and disable (ih_disable / ih_program / ih_enable; the caller starts the RLC between the first two,
//   R600R700.md 14.1 step 2);
// - AmdEvergreenIrqHardware: RadeonKmsCore's IAmdRadeonIrqHardware, the source enables of 14.1 (CP rings, DMA traps, VBLANK, page
//   flip, HPD, HDMI audio, thermal), the disable list, and the posting read of SRBM_STATUS (6.2);
// - acknowledge_display: the display acknowledgement of 14.2;
// - AmdEvergreenIh: the fast routine. It reads the write pointer, handles an overflow, acknowledges the display sources once, walks the
//   16-byte records, decodes the source ids of 14.3 into lock-free pending sets (fence rings, vblank, vline, page flips, VM faults, SRBM
//   read errors, UVD, GUI idle), passes hot-plug, DP short pulse, audio and thermal events to RadeonKmsCore's AmdRadeonIrq, writes the
//   read pointer and re-reads the write pointer before it leaves. The thread half takes the pending sets (take_*()).
//
// Locking: the fast routine touches only registers, the IH ring memory and atomics. Only one caller runs it at a time (the `busy_`
// flag: a second core entering while the first walks the ring returns at once, the first re-reads the write pointer before leaving).
#pragma once
#include <stdint.h>
#include "Hardware/Driver/InterruptLines.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenCp.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenHardware.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonIrq.hpp"

namespace hardware::amd_evergreen {

namespace ih {
inline constexpr uint32_t kEntryBytes = 16;
// 14.3 source ids.
inline constexpr uint32_t kSrcCrtcFirst = 1, kSrcCrtcLast = 6, kSrcPflipFirst = 8, kSrcPflipLast = 18, kSrcHpd = 42, kSrcAfmt = 44,
                          kSrcSrbmReadError = 96, kSrcUvd = 124, kSrcVmFault0 = 146, kSrcVmFault1 = 147, kSrcCpRb = 176,
                          kSrcCpIb1 = 177, kSrcCpIb2 = 178, kSrcCpEop = 181, kSrcDma0Trap = 224, kSrcThermalLowToHigh = 230,
                          kSrcThermalHighToLow = 231, kSrcGuiIdle = 233, kSrcDma1Trap = 244;
}  // namespace ih

// What the IH ring set-up programs.
struct IhSetup {
  uint64_t ring_address = 0;        // MC address, 256-byte aligned
  uint32_t ring_bytes = kIhRingBytes;   // power of two, 4 KiB .. 256 KiB
  uint64_t writeback_address = 0;   // MC address of the write-back page (wptr at + 2048)
  bool writeback = true;
  uint64_t dummy_page_address = 0;  // 256-byte aligned
  bool msi = false;                 // RPTR_REARM
};
// R600R700.md 14.1 step 1 (without the source disable, which is AmdEvergreenIrqHardware::clear_all()).
void ih_disable(AmdEvergreenHardware& hw);
// Steps 3-7. False, nothing written, for a bad configuration.
[[nodiscard]] bool ih_program(AmdEvergreenHardware& hw, const IhSetup& setup);
// Step 8, after the sources were disabled again and bus mastering enabled: ENABLE_INTR and IH_RB_ENABLE.
void ih_enable(AmdEvergreenHardware& hw);
bool ih_enabled(AmdEvergreenHardware& hw);

// 14.2: what the acknowledgement saw (one bit per CRTC, HPD pin, AFMT block).
struct DisplayInterrupts {
  uint32_t vblank = 0, vline = 0, pflip = 0, hpd = 0, hpd_rx = 0, afmt = 0;
};
// Reads every display status register of the chip's pipes and acknowledges what it found. Registers only (interrupt context).
DisplayInterrupts acknowledge_display(AmdEvergreenHardware& hw);

// 9.4: the memory client of a fault's client id, "unknown" for one the document does not list.
const char* vm_fault_client_name(uint32_t client_id);
struct VmFault {
  uint32_t page = 0;         // VM_CONTEXT1_PROTECTION_FAULT_ADDR (page number)
  uint32_t status = 0;
  uint32_t protections() const { return status & 0xF; }
  uint32_t client() const { return (status >> 12) & 0xFF; }
  bool write() const { return ((status >> 24) & 1) != 0; }
  uint32_t vmid() const { return (status >> 25) & 7; }
};

class AmdEvergreenIrqHardware final : public amd_radeon::IAmdRadeonIrqHardware {
 public:
  explicit AmdEvergreenIrqHardware(AmdEvergreenHardware& hw) : hw_(hw) {}
  void set_enables(uint64_t enabled) override;
  void clear_all() override;

 private:
  AmdEvergreenHardware& hw_;
};

class AmdEvergreenIh {
 public:
  // `ring`: the CPU view of the IH ring (ring_bytes / 4 words). `writeback`: the write-back page, empty when write-back is off. `common`:
  // RadeonKmsCore's interrupt layer (hot-plug, DP short pulse, audio and thermal go there). `work`: signalled when something is
  // pending for the thread half (may be null: the owner then polls take_*()).
  AmdEvergreenIh(AmdEvergreenHardware& hw, ArrayView<uint32_t> ring, ArrayView<uint32_t> writeback, amd_radeon::AmdRadeonIrq& common,
                 driver::DeferredWork* work)
      : hw_(hw), ring_(ring), writeback_(writeback), common_(common), work_(work) {}

  // The fast routine: true if the IH had records (the interrupt was this device's).
  bool on_interrupt();
  static bool on_interrupt_entry(void* context) { return static_cast<AmdEvergreenIh*>(context)->on_interrupt(); }
  // After ih_program the software read pointer starts at 0.
  void reset() { __atomic_store_n(&rptr_, 0u, __ATOMIC_RELEASE); }

  // Thread half: what is pending, cleared by the call.
  uint32_t take_rings() { return __atomic_exchange_n(&rings_, 0u, __ATOMIC_ACQ_REL); }   // bits of amd_radeon::RingIndex
  uint32_t take_vblank() { return __atomic_exchange_n(&vblank_, 0u, __ATOMIC_ACQ_REL); }
  uint32_t take_vline() { return __atomic_exchange_n(&vline_, 0u, __ATOMIC_ACQ_REL); }
  uint32_t take_pflip() { return __atomic_exchange_n(&pflip_, 0u, __ATOMIC_ACQ_REL); }
  bool take_gui_idle() { return __atomic_exchange_n(&gui_idle_, false, __ATOMIC_ACQ_REL); }
  // The last VM fault (false when none arrived since the last call).
  bool take_vm_fault(VmFault* fault);
  // Counters.
  uint32_t overflows() const { return __atomic_load_n(&overflows_, __ATOMIC_RELAXED); }
  uint32_t unknown_sources() const { return __atomic_load_n(&unknown_, __ATOMIC_RELAXED); }
  uint32_t srbm_read_errors() const { return __atomic_load_n(&srbm_errors_, __ATOMIC_RELAXED); }
  uint32_t last_srbm_read_error() const { return __atomic_load_n(&srbm_error_value_, __ATOMIC_RELAXED); }
  uint32_t vm_faults() const { return __atomic_load_n(&vm_faults_, __ATOMIC_RELAXED); }
  uint32_t rptr() const { return __atomic_load_n(&rptr_, __ATOMIC_ACQUIRE); }

 private:
  uint32_t read_wptr(bool* overflow);
  void decode(uint32_t source, uint32_t data);
  void mark(uint32_t* set, uint32_t bit) { __atomic_fetch_or(set, bit, __ATOMIC_RELEASE); }

  AmdEvergreenHardware& hw_;
  ArrayView<uint32_t> ring_;
  ArrayView<uint32_t> writeback_;
  amd_radeon::AmdRadeonIrq& common_;
  driver::DeferredWork* work_;
  bool busy_ = false;
  uint32_t rptr_ = 0;
  uint32_t rings_ = 0, vblank_ = 0, vline_ = 0, pflip_ = 0;
  bool gui_idle_ = false;
  bool fault_pending_ = false;
  uint32_t fault_page_ = 0, fault_status_ = 0;
  uint32_t overflows_ = 0, unknown_ = 0, srbm_errors_ = 0, srbm_error_value_ = 0, vm_faults_ = 0;
  bool wake_ = false;
};

}  // namespace hardware::amd_evergreen
