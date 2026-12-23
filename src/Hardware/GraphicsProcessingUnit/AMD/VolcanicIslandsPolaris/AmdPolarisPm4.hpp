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
// The GFX8 PM4 encoder (docs/Hardware/AMD/VolcanicIslandsPolaris.md 10.2 to 10.4, 10.6, 9.4; packet numbers from the Commands companion
// through the generated AmdPolarisPackets.hpp): headers, padding, the set-register packets with their ranges, and every packet sequence
// the kernel emits on the graphics, compute and KIQ rings: fences, pipeline sync, HDP flush, cache flushes, register writes and reads,
// the VM flush, the GDS switch, wave limiting, the indirect-buffer job sequence of 10.3 and the KIQ queue-management packets. The two
// register-side operations of 10.4 (killing a VMID's waves, the GPU clock counter) are here as well.
//
// Every builder writes a whole packet (or a whole sequence) or nothing: a writer without room is marked failed and keeps what it had, so a
// caller checks ok() once after a sequence. Invalid arguments write nothing and return false without failing the writer, except inside a
// multi-packet sequence, which gives its words back and fails the writer.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisAccess.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisPackets.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_polaris {

// A dword stream into caller-owned memory (a staging buffer, an IB, a ring's free part).
class AmdPolarisCommandWriter {
 public:
  explicit AmdPolarisCommandWriter(ArrayView<uint32_t> words) : words_(words) {}
  // Room for `count` more dwords; false marks the writer failed.
  [[nodiscard]] bool room(uint64_t count) {
    if (failed_ || count > words_.size() - used_) [[unlikely]] {
      failed_ = true;
      return false;
    }
    return true;
  }
  // Only after room().
  void put(uint32_t word) { words_[used_++] = word; }
  bool ok() const { return !failed_; }
  uint64_t size() const { return used_; }
  ArrayView<const uint32_t> written() const { return ArrayView<const uint32_t>(words_.data(), used_); }
  void reset() { used_ = 0; failed_ = false; }
  // Replaces a word already written (a count that is known only after the words it counts, as COND_EXEC's). Bounds-checked.
  void patch(uint64_t index, uint32_t word) {
    if (index < used_) words_[index] = word;
  }
  // Gives back the words written after `size` and marks the writer failed: a multi-packet sequence that could not be finished leaves no
  // part of itself behind.
  void abandon(uint64_t size) {
    used_ = size < used_ ? size : used_;
    failed_ = true;
  }

 private:
  ArrayView<uint32_t> words_;
  uint64_t used_ = 0;
  bool failed_ = false;
};

// ------------------------------------------------------------------------------------------------------------------- 10.2 headers

inline constexpr uint32_t kPm4MaxBody = 0x4000;               // count field: 14 bits of (body words - 1)
inline constexpr uint32_t kPm4NopPad = 0xFFFF1000;            // type-3 NOP with the maximum count: a one-word NOP
inline constexpr uint32_t kPm4Type2 = 0x80000000;
inline constexpr uint32_t kPm4RingAlignDwords = 256;          // alignment mask 0xFF of the graphics, compute and KIQ rings
inline constexpr uint32_t kPm4IbAlignDwords = 8;              // IBs: 32-byte start and size alignment

inline constexpr uint32_t pm4_type0(uint32_t register_index, uint32_t count) {
  return ((count - 1) & 0x3FFF) << 16 | (register_index & 0xFFFF);
}
// `body` words 1..0x4000. `compute`: the packet addresses compute state (bit 1); `predicate`: bit 0.
inline constexpr uint32_t pm4_type3(uint32_t opcode, uint32_t body, bool compute = false, bool predicate = false) {
  return 3u << 30 | ((body - 1) & 0x3FFF) << 16 | (opcode & 0xFF) << 8 | uint32_t{compute} << 1 | uint32_t{predicate};
}

// A packet from the header fields and its body; false (nothing written) for an empty or too long body.
[[nodiscard]] bool pm4_packet(AmdPolarisCommandWriter& writer, uint32_t opcode, ArrayView<const uint32_t> body, bool compute = false);
// NOP words until (`position` + the words written so far) is a multiple of `alignment` (a power of two).
[[nodiscard]] bool pm4_pad(AmdPolarisCommandWriter& writer, uint64_t position, uint32_t alignment);

enum class Pm4RegisterRange : uint8_t { Config, Context, Sh, Uconfig };
// 10.2: the range a register dword index belongs to; false outside the four.
[[nodiscard]] bool pm4_register_range(uint32_t register_index, Pm4RegisterRange* out);
// SET_CONFIG_REG / SET_CONTEXT_REG / SET_SH_REG / SET_UCONFIG_REG of consecutive registers from `register_index`, the packet chosen by the
// range; false when the registers do not all lie in one range, or there are none.
[[nodiscard]] bool pm4_set_registers(AmdPolarisCommandWriter& writer, uint32_t register_index, ArrayView<const uint32_t> values,
                                     bool compute = false);
[[nodiscard]] bool pm4_set_register(AmdPolarisCommandWriter& writer, uint32_t register_index, uint32_t value, bool compute = false);

// ------------------------------------------------------------------------------------------------------------------- 10.4

enum class Pm4Ring : uint8_t { Graphics, Compute, Kiq };
enum class Pm4Engine : uint8_t { Me = 0, Pfp = 1, Ce = 2 };

// WRITE_DATA control word fields (10.4).
inline constexpr uint32_t kWriteDataDstRegister = 0, kWriteDataDstMemory = 5, kWriteDataDstMetadata = 8;
// WAIT_REG_MEM functions.
enum class Pm4Compare : uint8_t { Always = 0, Less = 1, LessEqual = 2, Equal = 3, NotEqual = 4, GreaterEqual = 5, Greater = 6 };

// One register from the ring (WRITE_DATA, destination register): graphics PFP | confirm, KIQ no-increment, compute confirm.
[[nodiscard]] bool pm4_write_register(AmdPolarisCommandWriter& writer, Pm4Ring ring, uint32_t register_index, uint32_t value);
// WRITE_DATA of `values` to memory with write-confirm by `engine`. Address dword aligned.
[[nodiscard]] bool pm4_write_memory(AmdPolarisCommandWriter& writer, Pm4Engine engine, uint64_t address, ArrayView<const uint32_t> values);
// COPY_DATA register -> memory with confirm (the KIQ register read).
[[nodiscard]] bool pm4_copy_register_to_memory(AmdPolarisCommandWriter& writer, uint32_t register_index, uint64_t address);

struct Pm4WaitRegMem {
  Pm4Compare compare = Pm4Compare::Equal;
  bool memory = false;          // bit 4: memory (address) or register (dword indices)
  bool write_wait_write = false;   // operation 1
  Pm4Engine engine = Pm4Engine::Me;   // ME or PFP
  uint64_t address = 0;         // memory: the address; register: word 2 = first register
  uint32_t register2 = 0;       // register write-wait-write: the register polled
  uint32_t reference = 0, mask = 0, interval = 0;
};
[[nodiscard]] bool pm4_wait_reg_mem(AmdPolarisCommandWriter& writer, const Pm4WaitRegMem& wait);

// The fences. Graphics: the dummy EOP (sequence - 1, no interrupt) then the real one; `trailing` adds EOP_EXEC. Compute: RELEASE_MEM. KIQ:
// WRITE_DATA of the sequence; with `interrupt` a second WRITE_DATA of GENERIC2 to CPC_INT_STATUS (the driver polls KIQ fences instead).
[[nodiscard]] bool pm4_fence_graphics(AmdPolarisCommandWriter& writer, uint64_t address, uint64_t sequence, bool bits64, bool interrupt,
                                      bool trailing = false);
[[nodiscard]] bool pm4_fence_compute(AmdPolarisCommandWriter& writer, uint64_t address, uint64_t sequence, bool bits64, bool interrupt);
[[nodiscard]] bool pm4_fence_kiq(AmdPolarisCommandWriter& writer, uint64_t address, uint32_t sequence, bool interrupt);
// WAIT_REG_MEM equal on the ring's fence memory (PFP on the graphics ring), mask 0xFFFFFFFF, interval 4.
[[nodiscard]] bool pm4_pipeline_sync(AmdPolarisCommandWriter& writer, Pm4Ring ring, uint64_t fence_address, uint32_t sequence);
// The ring's GPU_HDP_FLUSH bit: CP0 for the graphics ring, CP2 << pipe for MEC1, CP6 << pipe for MEC2 (`me` 1 or 2).
uint32_t pm4_hdp_flush_bit(Pm4Ring ring, uint32_t me, uint32_t pipe);
// WAIT_REG_MEM write-wait-write on GPU_HDP_FLUSH_REQ / _DONE with the ring's bit, interval 0x20.
[[nodiscard]] bool pm4_hdp_flush(AmdPolarisCommandWriter& writer, Pm4Ring ring, uint32_t me, uint32_t pipe);
// Cache flush: SURFACE_SYNC on the graphics ring, ACQUIRE_MEM on compute rings (TCL1 | TC | SH_KCACHE | SH_ICACHE | TC_WB).
inline constexpr uint32_t kPm4CacheFlushActions = (1u << 22) | (1u << 23) | (1u << 27) | (1u << 29) | (1u << 18);
[[nodiscard]] bool pm4_cache_flush(AmdPolarisCommandWriter& writer, Pm4Ring ring);
// EVENT_WRITE type | index << 8 (VS_PARTIAL_FLUSH 0xF index 4, VGT_FLUSH 0x24 index 0, CS_PARTIAL_FLUSH 7 index 4).
inline constexpr uint32_t kEventCsPartialFlush = 7, kEventVsPartialFlush = 0xF, kEventCacheFlushAndInvTs = 0x14, kEventVgtFlush = 0x24;
[[nodiscard]] bool pm4_event_write(AmdPolarisCommandWriter& writer, uint32_t event_type, uint32_t event_index);
[[nodiscard]] bool pm4_pfp_sync_me(AmdPolarisCommandWriter& writer);
// 9.4 from a ring: the VMID's page-table base = directory >> 12, VM_INVALIDATE_REQUEST = 1 << vmid, the WAIT_REG_MEM "always" delay on
// VM_INVALIDATE_REQUEST (interval 0x20), and on the graphics ring PFP_SYNC_ME.
[[nodiscard]] bool pm4_vm_flush(AmdPolarisCommandWriter& writer, Pm4Ring ring, uint32_t vmid, uint64_t directory_address);
// IH_VMID_0_LUT + vmid = pasid.
[[nodiscard]] bool pm4_set_vmid_pasid(AmdPolarisCommandWriter& writer, Pm4Ring ring, uint32_t vmid, uint16_t pasid);
// The GDS partition switch: GDS_VMIDn_BASE, _SIZE, GDS_GWS_VMIDn = base | size << 16, GDS_OA_VMIDn = (1 << (size + base)) - (1 << base).
struct Pm4GdsPartition {
  uint32_t gds_base = 0, gds_size = 0, gws_base = 0, gws_size = 0, oa_base = 0, oa_size = 0;
};
[[nodiscard]] bool pm4_gds_switch(AmdPolarisCommandWriter& writer, Pm4Ring ring, uint32_t vmid, const Pm4GdsPartition& partition);
// Wave limiting: SPI_WCL_PIPE_PERCENT_GFX = 0x1F (off: 0x07FFFFFF) and SPI_WCL_PIPE_PERCENT_CS0..3 = 1 (off: 0x7F) for the compute pipes
// whose bit in `exempt_pipes` is clear.
inline constexpr uint32_t kWaveLimitGfx = 0x1F, kWaveLimitGfxDefault = 0x07FFFFFF, kWaveLimitCs = 1, kWaveLimitCsDefault = 0x7F;
[[nodiscard]] bool pm4_wave_limit(AmdPolarisCommandWriter& writer, Pm4Ring ring, bool limit, uint32_t exempt_pipes);
// GDS_COMPUTE_MAX_WAVE_ID with SET_CONFIG_REG (the compute-ring wave-ID reset of 10.3; the register lies above the config range).
[[nodiscard]] bool pm4_reset_wave_id(AmdPolarisCommandWriter& writer, uint32_t value_at_start);

// ------------------------------------------------------------------------------------------------------------------- 10.3

// CONTEXT_CONTROL word 1 (10.3 step 3).
uint32_t pm4_context_control_load(bool context_switch, bool preamble, bool first_preamble);
[[nodiscard]] bool pm4_context_control(AmdPolarisCommandWriter& writer, uint32_t load);
// INDIRECT_BUFFER (or _CONST on the graphics ring): address (4-byte aligned, 48 bits), length in dwords (1..0xFFFFF), VMID; compute
// rings add INDIRECT_BUFFER_VALID; `preemptible` sets PRE_ENB (SR-IOV).
[[nodiscard]] bool pm4_indirect_buffer(AmdPolarisCommandWriter& writer, Pm4Ring ring, bool constant_engine, uint64_t address,
                                       uint32_t dwords, uint32_t vmid, bool preemptible = false);
[[nodiscard]] bool pm4_switch_buffer(AmdPolarisCommandWriter& writer);
// COND_EXEC: skip `dwords` following dwords when the dword at `address` is 0.
[[nodiscard]] bool pm4_cond_exec(AmdPolarisCommandWriter& writer, uint64_t address, uint32_t dwords);

// ------------------------------------------------------------------------------------------------------------------- 10.9

// The SR-IOV preemption metadata of one context (Tonga and Fiji virtual functions): its context-save area holds a vi_gfx_meta_data (or
// the chained-IB form), and the GDS backup lies 4096 bytes after it.
struct Pm4SriovMetadata {
  uint64_t csa_address = 0;     // 4-byte aligned; the page of vi_gfx_meta_data
  bool chained = false;         // the chained-IB structures (pm4_metadata_chained)
};
inline constexpr uint64_t kPm4CsaGdsBackupOffset = 4096;
// The chained-IB variants are used when both the CE and the PFP firmware feature versions are at least 46.
inline constexpr bool pm4_metadata_chained(uint32_t ce_feature_version, uint32_t pfp_feature_version) {
  return ce_feature_version >= 46 && pfp_feature_version >= 46;
}
// WRITE_DATA, engine CE, destination select 8, write-confirm: a zeroed vi_ce_ib_state (4 dwords; chained 10) at the CE payload offset.
[[nodiscard]] bool pm4_ce_metadata(AmdPolarisCommandWriter& writer, const Pm4SriovMetadata& metadata);
// WRITE_DATA, engine PFP, destination select 8, write-confirm: a vi_de_ib_state (17 dwords; chained 27) at the DE payload offset whose
// GDS backup address is the CSA + 4096, every other member 0.
[[nodiscard]] bool pm4_de_metadata(AmdPolarisCommandWriter& writer, const Pm4SriovMetadata& metadata);

struct Pm4Ib {
  uint64_t address = 0;
  uint32_t dwords = 0;
  bool constant_engine = false;
};
// One graphics-ring job (10.3 steps 1 to 6). Under SR-IOV (`sriov` set) the CE metadata precedes CONTEXT_CONTROL and, for a preemptible
// job, every draw-engine IB gets PRE_ENB and is preceded by the DE metadata. With `cond_exec_address` the job starts with the COND_EXEC
// guard, whose skip count covers everything after it up to the fence: the fence is always written, so a skipped job still signals.
struct Pm4GraphicsJob {
  ArrayView<const Pm4Ib> ibs;
  uint32_t vmid = 0;
  bool vm_flush = false;              // the VMID or its directory changed
  uint64_t directory_address = 0;
  uint64_t previous_fence_address = 0;   // the pipeline sync before the VM flush
  uint32_t previous_sequence = 0;
  bool context_switch = false;        // the previous job belonged to another context, or this is the first
  bool preamble = false;              // the job carries a CE preamble
  bool first_preamble = false;        // the first job with a preamble (without a context switch)
  uint64_t fence_address = 0;
  uint64_t sequence = 0;
  bool fence64 = false;
  bool interrupt = true;
  uint64_t cond_exec_address = 0;      // 0: no guard
  const Pm4SriovMetadata* sriov = nullptr;
  bool preemptible = false;           // SR-IOV only: PRE_ENB on the draw-engine IBs
};
[[nodiscard]] bool pm4_graphics_job(AmdPolarisCommandWriter& writer, const Pm4GraphicsJob& job);

// ------------------------------------------------------------------------------------------------------------------- 10.6 KIQ

// SET_RESOURCES with only the queue mask (bit = (me - 1) * 32 + pipe * 8 + queue).
[[nodiscard]] bool pm4_set_resources(AmdPolarisCommandWriter& writer, uint64_t queue_mask);
inline constexpr uint64_t kiq_queue_bit(uint32_t me, uint32_t pipe, uint32_t queue) {
  return uint64_t{1} << (((me - 1) & 1) * 32 + (pipe & 3) * 8 + (queue & 7));
}
// MAP_QUEUES of one compute queue (queue select 0, type 0, engine 0, one queue); `me` 1 or 2.
struct Pm4MapQueue {
  uint32_t doorbell = 0, me = 1, pipe = 0, queue = 0;
  uint64_t mqd_address = 0, wptr_address = 0;
};
[[nodiscard]] bool pm4_map_queues(AmdPolarisCommandWriter& writer, const Pm4MapQueue& queue);
enum class Pm4UnmapAction : uint8_t { Preempt = 0, Reset = 1, DisableProcess = 2 };
// UNMAP_QUEUES of one queue by doorbell (queue select 0, engine 0, one queue).
[[nodiscard]] bool pm4_unmap_queues(AmdPolarisCommandWriter& writer, Pm4UnmapAction action, uint32_t doorbell);
// QUERY_STATUS by doorbell (engine select in bits 27:25 of word 2) with a fence.
struct Pm4QueryStatus {
  uint32_t context_id = 0, interrupt_select = 0, command = 0;
  uint32_t doorbell = 0, engine = 0;
  uint64_t fence_address = 0, fence_value = 0;
};
[[nodiscard]] bool pm4_query_status(AmdPolarisCommandWriter& writer, const Pm4QueryStatus& query);

// ------------------------------------------------------------------------------------------------------------------- 10.4, registers

// Soft recovery: SQ_CMD with CMD 3, MODE 1, CHECK_VMID 1, VM_ID = vmid.
void kill_vmid_waves(AmdPolarisAccess& access, uint32_t vmid);
// Under `lock`: RLC_CAPTURE_GPU_CLOCK_COUNT = 1, then the LSB and MSB.
uint64_t gpu_clock_counter(AmdPolarisAccess& access, kernel::Mutex& lock);

// The ring test of 10.8: the packet that writes 0xDEADBEEF to SCRATCH_REG0 (SET_UCONFIG_REG).
inline constexpr uint32_t kRingTestPreset = 0xCAFEDEAD, kRingTestValue = 0xDEADBEEF;
[[nodiscard]] bool pm4_ring_test(AmdPolarisCommandWriter& writer);

}  // namespace hardware::amd_polaris
