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

// The performance counters of a Mali CSF GPU through the firmware's global interface (docs/Hardware/Arm/MaliValhallCsf.md 10.12, kbase's protocol):
//
//   - counter_sizes(): the block size (PRFCNT_FEATURES [7:0] * 256, 256 without the register), the hardware, firmware and metadata bytes the
//     firmware publishes (perfcnt_size, prfcnt_features, 8.5), the firmware-block rule (0, one, or 1 + group_num blocks), the sample size, and where
//     each block lies in a sample (metadata, firmware, front end, tiler, one memory-system block per L2 slice, one shader block per bit position up
//     to the highest of SHADER_PRESENT, neural blocks on parts with a neural engine);
//   - MaliCsfCounters: the ring of `count` samples (a power of two, at most 128 since the count is an 8-bit field) mapped in the MCU VM, enable
//     (perfcnt_as, base, extract, the seven enable bitmaps, csg_select, config, the four ack_irq_mask bits, PRFCNT_ENABLE as a level, doorbell 0,
//     the ack), disable, sample (PRFCNT_SAMPLE toggled, doorbell 0, the ack), reading the samples extract .. insert - 1 and moving extract, and the
//     THRESHOLD / OVERFLOW events (acknowledged; THRESHOLD consumes, OVERFLOW counts lost data).
//
// Unit decisions:
//   - The document places the ring at MCU VA 0x1_0000_0000, which is outside the 4 GiB MCU VM of 9.3; the unit maps it in the MCU auto-VA range
//     (perfcnt_base takes any VA). The mapping is read-write, no-exec, uncached: the page format has no write-only permission.
//   - Sizes whose blocks do not fit the hardware bytes the firmware published are refused (BadFirmware) rather than read past.
//
// Locking: not synchronized. The GLB req word is shared with MaliCsfMcu (PING, CONFIG updates) and MaliCsfCsgSlots (IDLE): the device serializes
// all three. handle_events() runs in the JOB IRQ work for bit 31.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf/MaliCsfInterface.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf/MaliCsfMmu.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf/MaliCsfStatus.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::mali_csf {

inline constexpr uint32_t kMaxCounterSamples = 128;    // a power of two that fits perfcnt_config [7:0] (at most 255)
inline constexpr uint32_t kCounterHeaderWords = 4;      // timestamp (2 words), enable mask, a word with no name (10.12)

// What the GPU and the firmware report (A5, 8.5).
struct CounterHardware {
  uint32_t block_bytes = 256;        // GpuFeatures::counter_block_bytes()
  uint32_t l2_slices = 1;            // GpuFeatures::l2_slices()
  uint64_t shader_present = 0;
  bool neural = false;               // v14.8 parts with a neural engine
};

struct CounterSizes {
  uint32_t block_bytes = 0;
  uint32_t metadata_bytes = 0, firmware_bytes = 0, hardware_bytes = 0, sample_bytes = 0;
  uint32_t firmware_blocks = 0;      // 0, 1 (global) or 1 + group_num (global, then one per CSG slot)
  uint32_t l2_slices = 0, shader_blocks = 0, neural_blocks = 0;
  // Byte offsets in a sample.
  uint32_t firmware_offset = 0, csf_offset = 0, tiler_offset = 0, memsys_offset = 0, shader_offset = 0, neural_offset = 0;
  uint32_t memsys_block(uint32_t slice) const { return memsys_offset + slice * block_bytes; }
  uint32_t shader_block(uint32_t core) const { return shader_offset + core * block_bytes; }
  uint32_t firmware_block(uint32_t n) const { return firmware_offset + n * block_bytes; }   // 0: global, 1 + i: CSG slot i
};

// 10.12 sizes. Unsupported: a firmware-byte count outside the three allowed; BadFirmware: no hardware bytes, or the blocks do not fit them;
// InvalidArgument: a block size of 0 or no shader core.
[[nodiscard]] Status counter_sizes(const CounterHardware& hardware, const InterfaceLayout& layout, CounterSizes* out);

// The enable bitmaps (one bit per group of 4 counter values of a block) and the counter set.
struct CounterSelection {
  uint32_t csf = 0, shader = 0, tiler = 0, mmu_l2 = 0, firmware = 0, csg = 0, neural = 0;
  uint32_t set = 0;                  // 0 primary, 1 secondary, 2 tertiary
};

// One block header (10.12): the 64-bit GPU timestamp and the enable mask it was sampled with.
struct CounterBlockHeader {
  uint64_t timestamp = 0;
  uint32_t enable = 0;
};
// The header of the block at `offset` of `sample`, false when it does not fit.
[[nodiscard]] bool read_block_header(ConstByteView sample, uint32_t offset, CounterBlockHeader* out);
// Counter value `index` (0-based after the header) of the block at `offset`, false when outside the sample or the block.
[[nodiscard]] bool read_counter(ConstByteView sample, uint32_t offset, uint32_t block_bytes, uint32_t index, uint32_t* value);

class MaliCsfCounters {
 public:
  // `window` and `layout`: the MCU's interface (MaliCsfMcu::window(), layout()); `gpu` the MMIO window with the doorbell pages; `mcu_vm` the VM of AS0.
  MaliCsfCounters(driver::IRegisterSpace& window, const InterfaceLayout& layout, driver::IRegisterSpace& gpu, uint32_t doorbells,
                  driver::ITimeSource& time, allocators::IAllocator& allocator, MaliCsfVm& mcu_vm)
      : window_(window), layout_(layout), gpu_(gpu), doorbells_(doorbells), time_(time), allocator_(allocator), vm_(mcu_vm) {}
  ~MaliCsfCounters() {
    release();
    ring_.release();   // (a stale ring too: the unit goes after the GPU's ASes are off)
  }
  MaliCsfCounters(const MaliCsfCounters&) = delete;
  MaliCsfCounters& operator=(const MaliCsfCounters&) = delete;

  void set_wait_hook(WaitHook hook) { hook_ = hook; }

  // The ring of `count` samples of `sizes.sample_bytes`, zeroed and mapped. InvalidArgument (count not a power of two in 1..128, no sample size),
  // Busy (set up already, or a stale ring is kept: see release()), OutOfMemory, the VM's map status.
  [[nodiscard]] Status configure(const CounterSizes& sizes, uint32_t count);
  bool configured() const { return ring_va_ != 0; }
  uint64_t ring_va() const { return ring_va_; }
  uint32_t count() const { return count_; }

  // Enabling (10.12 steps 1..4) and the ack wait. InvalidArgument (not configured, set above 2, a neural bitmap without a neural engine), Busy
  // (enabled already), the ack wait's status (the request is withdrawn again on a timeout).
  [[nodiscard]] Status enable(const CounterSelection& selection);
  bool enabled() const { return enabled_; }
  // Disabling: PRFCNT_ENABLE cleared, doorbell 0, the ack, the four ack_irq_mask bits cleared. InvalidArgument when not enabled.
  [[nodiscard]] Status disable();
  // PRFCNT_SAMPLE toggled, doorbell 0, the ack (the firmware has written a new sample then). InvalidArgument when not enabled.
  [[nodiscard]] Status sample();
  // Copies the ready samples (extract .. insert - 1), whole ones, oldest first, as many as fit `out`, and moves extract past them. `*samples` says
  // how many. BadFirmware when insert is more than `count` samples ahead of extract (the firmware broke the ring); InvalidArgument when not
  // configured.
  [[nodiscard]] Status read_samples(ByteView out, uint32_t* samples);
  uint32_t ready() const;   // samples waiting (insert - extract), as the firmware reports them

  // The GLB THRESHOLD and OVERFLOW events (JOB IRQ bit 31): acknowledged; THRESHOLD counted as a request to consume (the owner reads the samples),
  // OVERFLOW counted as lost data. Returns the events seen.
  uint32_t handle_events();
  uint32_t thresholds() const { return thresholds_; }
  uint32_t overflows() const { return overflows_; }

  // Disables if enabled (best effort), unmaps and frees the ring. When the unmap finds the MMU stuck (9.4) the ring is kept (stale: the GPU's TLB
  // may still reach it) until the object goes away.
  void release();
  bool ring_stale() const { return ring_stale_; }

 private:
  [[nodiscard]] Status ring_global();
  uint32_t glb_in(uint32_t field) const { return layout_.glb_input + field; }
  uint32_t glb_out(uint32_t field) const { return layout_.glb_output + field; }

  driver::IRegisterSpace& window_;
  const InterfaceLayout& layout_;
  driver::IRegisterSpace& gpu_;
  uint32_t doorbells_;
  driver::ITimeSource& time_;
  allocators::IAllocator& allocator_;
  MaliCsfVm& vm_;
  WaitHook hook_;
  CounterSizes sizes_;
  driver::DmaBuffer ring_;
  uint64_t ring_va_ = 0;
  bool ring_stale_ = false;
  uint32_t count_ = 0;
  bool enabled_ = false;
  uint32_t thresholds_ = 0, overflows_ = 0;
};

}  // namespace hardware::mali_csf
