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

// The probe-time GPU buffers of the A8xx (docs/Hardware/Qualcomm/AdrenoA8xx.md section 7 "Probe" steps 3 and 4, section 10):
//
//   - the SQE image without its first dword in a read-only buffer, and the AQE image the same way when the chip has one (section 8 "Files");
//   - one 32 KiB ring per priority level (1 to 4) and the per-ring memptrs blocks (AdrenoCommandStream 9.4) in one privileged buffer: the BR and BV
//     read-pointer shadows the CP writes through CP_RB_RPTR_ADDR / _BV (APRIV, hardware shadow), the BR and BV fences, the statistics, the TTBR0
//     slot of the pagetable switch;
//   - with more than one ring: per ring a preemption record (privileged, writable: the CP saves into it) and an SMMU-info block (4 KiB), and one
//     postamble buffer.
//
// Decisions (status file, open gaps): the record of a ring holds the CP record plus the AQE record when AQE is loaded (the AQE uses the ring's
// record as scratch, section 8); the postamble is the A8xx one from the start (section 10: Linux's first postamble uses A6xx offsets), Linux's
// unsliced form (CP_REG_RMW of RBBM_PERFCTR_SRAM_INIT_CMD 0x449 and the wait on RBBM_PERFCTR_SRAM_INIT_STATUS 0x19f).
//
// Not locked: the device creates the buffers at probe and resets them at hw_init, both serialized by its own lock.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxGpuMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsRing.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsSubmit.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::adreno_a8xx {

// CP_RB_CNTL as Linux writes it (section 5): BUFSZ 12 (32 KiB), BLKSZ 2 (32-byte RPTR blocks), the hardware shadow updated.
inline constexpr uint32_t kRbCntlValue = 0x20c;
inline constexpr uint32_t kMaxRings = adreno_cs::kMaxRings;
// Section 10: the SMMU-info block of each ring starts with the global table, ASID 0xdecafbad and context IDR 0.
inline constexpr uint32_t kSmmuInfoInitialAsid = adreno_cs::kSmmuInfoInitialAsid;

struct BufferConfig {
  uint32_t rings = 1;               // 1 to 4: more than one turns preemption on (section 10)
  uint64_t record_bytes = 0;        // RecordSizes::record_bytes (needed with more than one ring)
  uint64_t aqe_record_bytes = 0;    // RecordSizes::aqe_bytes, added to each record when AQE is loaded
  bool sysprof = false;             // the postamble starts disabled (system profiling keeps the counters)
};

enum class BufferStatus : uint8_t {
  Ok,
  BadConfig,     // no ring, more than four, a preemption setup without a record size, or buffers already allocated
  NoMemory,      // a GPU buffer could not be allocated or mapped
  BadImage,      // the SQE (or AQE) file is not a dword image with at least one loaded dword
  NotAllocated,  // reset or microcode before allocate()
};
const char* buffer_status_name(BufferStatus status);

class AdrenoA8xxBuffers {
 public:
  AdrenoA8xxBuffers() = default;
  AdrenoA8xxBuffers(const AdrenoA8xxBuffers&) = delete;
  AdrenoA8xxBuffers& operator=(const AdrenoA8xxBuffers&) = delete;

  // Step 4 of the probe. On failure everything allocated here is freed again.
  [[nodiscard]] BufferStatus allocate(AdrenoA8xxGpuMemory& memory, const BufferConfig& config);
  // Step 3 of the probe: the SQE file (header dword included) and, when `aqe_file` is not empty, the AQE file. On failure nothing stays loaded.
  [[nodiscard]] BufferStatus load_microcode(AdrenoA8xxGpuMemory& memory, ConstByteView sqe_file, ConstByteView aqe_file);
  // Frees every buffer of this object.
  void release(AdrenoA8xxGpuMemory& memory);
  bool allocated() const { return rings_ != 0; }

  uint32_t rings() const { return rings_; }
  bool preemption() const { return rings_ > 1; }
  adreno_cs::Ring& ring(uint32_t index) { return ring_[index < kMaxRings ? index : 0]; }
  adreno_cs::Memptrs& memptrs(uint32_t index) { return memptrs_[index < kMaxRings ? index : 0]; }
  const adreno_cs::Memptrs& memptrs(uint32_t index) const { return memptrs_[index < kMaxRings ? index : 0]; }
  uint64_t record_address(uint32_t index) const { return index < rings_ && preemption() ? record_[index].gpu_address : 0; }
  ByteView record(uint32_t index) const { return index < rings_ && preemption() ? record_[index].host : ByteView(); }
  uint64_t smmu_info_address(uint32_t index) const { return index < rings_ && preemption() ? smmu_info_[index].gpu_address : 0; }
  ByteView smmu_info(uint32_t index) const { return index < rings_ && preemption() ? smmu_info_[index].host : ByteView(); }
  uint64_t postamble_address() const { return postamble_.gpu_address; }
  bool postamble_enabled() const { return postamble_enabled_; }
  uint64_t sqe_address() const { return sqe_.gpu_address; }
  uint64_t aqe_address() const { return aqe_.gpu_address; }
  bool aqe_loaded() const { return aqe_.gpu_address != 0; }

  // hw_init step 24 for the buffers: every ring back to empty, the BR and BV read-pointer shadows 0 (the
  // fences are kept: sequence numbers carry on); with preemption each ring's record header (magic, the
  // zeros, cntl 0x20c, the read-pointer shadow, the ring base, the BV read-pointer slot) and SMMU-info block (`global_ttbr0`, ASID 0xdecafbad,
  // context IDR 0). Cleaned for the GPU.
  [[nodiscard]] BufferStatus reset_for_init(uint64_t global_ttbr0);
  // Section 10: the postamble for the profiling state (enabled: the SRAM clear; disabled: one CP_NOP of the same length). Cleaned for the GPU.
  [[nodiscard]] BufferStatus set_postamble(bool enabled);

 private:
  [[nodiscard]] BufferStatus write_postamble(bool enabled);
  adreno_gmu::GpuBuffer ring_buffer_[kMaxRings]{};
  adreno_gmu::GpuBuffer memptrs_buffer_{};
  adreno_gmu::GpuBuffer record_[kMaxRings]{};
  adreno_gmu::GpuBuffer smmu_info_[kMaxRings]{};
  adreno_gmu::GpuBuffer postamble_{};
  adreno_gmu::GpuBuffer sqe_{}, aqe_{};
  adreno_cs::Ring ring_[kMaxRings];
  adreno_cs::Memptrs memptrs_[kMaxRings];
  uint32_t rings_ = 0;
  bool postamble_enabled_ = false;
};

}  // namespace hardware::adreno_a8xx
