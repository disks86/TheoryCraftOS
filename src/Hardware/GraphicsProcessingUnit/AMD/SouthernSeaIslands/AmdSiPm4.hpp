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

// The PM4 command encoder of the GFX6 / GFX7 command processor (docs/Hardware/AMD/SouthernSeaIslands.md section 10):
//   - packet headers of types 0, 2 and 3 and the padding rules of 10.1 (GFX6 type-2 words, GFX7 header-only NOPs);
//   - the register-setting packets with their ranges (10.1), the start-up packets of 7.8 (ME_INITIALIZE, SET_BASE, CLEAR_STATE),
//     PREAMBLE_CNTL, CONTEXT_CONTROL and SWITCH_BUFFER (10.6);
//   - indirect buffers (10.3) with the opcode the loaded firmware takes (10.1), the cache flushes of 10.3 (SURFACE_SYNC, ACQUIRE_MEM);
//   - fences (10.4: GFX6 EVENT_WRITE_EOP, GFX7 doubled EVENT_WRITE_EOP, GFX7 RELEASE_MEM), WAIT_REG_MEM and the pipeline sync,
//     MEM_SEMAPHORE, PFP_SYNC_ME, COND_EXEC, WRITE_DATA;
//   - the HDP flush from a ring (10.5), CP DMA copies and fills split at the packet limit (10.7);
//   - the TLB flush from a ring (9.4, the graphics and compute ring form).
//
// The writer appends whole packets to a caller's buffer of words. A packet that does not fit, or whose arguments the hardware cannot encode
// (a register outside the packet's range, an unaligned or too wide address, a field that overflows), is not written at all and makes the
// writer fail; once failed it writes nothing more. The caller checks ok() before submitting.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiChip.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_si {

// 10.1 headers.
inline constexpr uint32_t kPm4Type2 = 0x80000000u;
// GFX7 filler: a type-3 NOP whose count field is 0x3FFF, which the microcode takes as a header-only packet.
inline constexpr uint32_t kPm4Gfx7Filler = 0xFFFF1000u;
inline constexpr uint32_t kPm4MaxBody = 0x4000;   // bits 29:16 hold body words - 1
constexpr uint32_t pm4_type0(uint32_t offset, uint32_t count) { return ((count - 1) & 0x3FFF) << 16 | ((offset >> 2) & 0xFFFF); }
constexpr uint32_t pm4_type3(uint32_t opcode, uint32_t body_words, bool compute = false, bool predicate = false) {
  return 3u << 30 | ((body_words - 1) & 0x3FFF) << 16 | (opcode & 0xFF) << 8 | uint32_t{compute} << 1 | uint32_t{predicate};
}

// 10.4: the address widths the packets carry. GFX6 addresses are 40 bits (the MC space), GFX7 packets take 48.
inline constexpr uint64_t kGfx6PacketAddressLimit = uint64_t{1} << 40;
inline constexpr uint64_t kGfx7PacketAddressLimit = uint64_t{1} << 48;

enum class Pm4Engine : uint8_t { Me = 0, Pfp = 1, Ce = 2 };
enum class RingKind : uint8_t { Graphics, Compute };
// WRITE_DATA destination (10.4).
enum class WriteDestination : uint8_t { Register = 0, Memory = 1, TcL2 = 2, Gds = 3, MemoryAsync = 5 };
// WAIT_REG_MEM function (10.4).
enum class WaitFunction : uint8_t { Always = 0, Less = 1, LessEqual = 2, Equal = 3, NotEqual = 4, GreaterEqual = 5, Greater = 6 };
// The register ranges of the register-setting packets (10.1).
enum class RegisterRange : uint8_t { Config, Sh, Context, Uconfig };
// MEM_SEMAPHORE client (10.4).
enum class SemaphoreClient : uint8_t { Cp = 0, Cb = 1, Db = 2 };
// Indirect buffers: draw engine or constant engine (10.3).
enum class IbEngine : uint8_t { Draw, Constant };

// 10.4: SURFACE_SYNC / ACQUIRE_MEM action bits TCL1 22, TC 23, SH_KCACHE 27, SH_ICACHE 29.
inline constexpr uint32_t kCoherTcl1 = 1u << 22;
inline constexpr uint32_t kCoherTc = 1u << 23;
inline constexpr uint32_t kCoherShKcache = 1u << 27;
inline constexpr uint32_t kCoherShIcache = 1u << 29;
inline constexpr uint32_t kCoherShaderCaches = kCoherTcl1 | kCoherTc | kCoherShKcache | kCoherShIcache;
// 10.4 event: CACHE_FLUSH_AND_INV_TS_EVENT with event index 5.
inline constexpr uint32_t kEventCacheFlushAndInvTs = 0x14;
// 10.6 events used around a context switch.
inline constexpr uint32_t kEventVsPartialFlush = 0x0F;
inline constexpr uint32_t kEventVgtFlush = 0x24;
// 10.6: CE RAM size (amdgpu, GFX7; the same RAM is used on GFX6).
inline constexpr uint32_t kCeRamBytes = 0x8000;
// GFX7 GDS partition registers (byte offsets; not in the Registers companion, taken from AMD's register headers: status file).
inline constexpr uint32_t kGdsVmid0Base = 0xCC00;     // GDS_VMIDn_BASE = 0xCC00 + 8n, GDS_VMIDn_SIZE = 0xCC04 + 8n
inline constexpr uint32_t kGdsGwsVmid0 = 0xCC80;      // + 4n
inline constexpr uint32_t kGdsOaVmid0 = 0xCCC0;       // + 4n
inline constexpr uint32_t kGdsComputeMaxWaveId = 0xCD20;
// 10.7: at most this many bytes per CP DMA packet.
inline constexpr uint32_t kCpDmaMaxBytes = 0x1FFFFF;

// 10.5: the GPU_HDP_FLUSH_REQ / _DONE bit of a requester (GFX7). `mec` 1 or 2, `pipe` 0 to 3; returns 0xFF for no such requester.
uint8_t hdp_flush_requester_bit(RingKind kind, uint32_t mec, uint32_t pipe);
uint8_t hdp_flush_sdma_bit(uint32_t engine);

struct Pm4WaitRegMem {
  WaitFunction function = WaitFunction::Always;
  bool memory = false;            // word 1 bit 4: memory (address) or register (offset)
  bool write_wait_write = false;  // word 1 bits 7:6 = 1: write `mask` to the first register, wait on the second (GFX7)
  Pm4Engine engine = Pm4Engine::Me;   // Me or Pfp
  uint64_t address = 0;           // memory address (4-aligned), or the register byte offset
  uint32_t second_register = 0;   // write-wait-write: the register waited on (byte offset)
  uint32_t reference = 0;
  uint32_t mask = 0xFFFFFFFFu;
  uint32_t interval = 0;          // poll interval in units of 16 clocks
};

class AmdSiPm4Writer {
 public:
  // `ib_opcode` is the draw-engine INDIRECT_BUFFER opcode the loaded CP images take (AmdSiFirmware::indirect_buffer_opcode); 0 picks the
  // generation's own (0x32 on GFX6, 0x3F on GFX7).
  AmdSiPm4Writer(Generation generation, ArrayView<uint32_t> buffer, uint8_t ib_opcode = 0);

  Generation generation() const { return generation_; }
  [[nodiscard]] bool ok() const { return ok_; }
  uint32_t position() const { return position_; }
  uint32_t remaining() const { return static_cast<uint32_t>(buffer_.size()) - position_; }
  ArrayView<const uint32_t> written() const { return ArrayView<const uint32_t>(buffer_.data(), position_); }
  // Starts again at word 0 and clears a failure.
  void reset();
  uint8_t ib_opcode() const { return ib_opcode_; }

  // --- 10.1 raw packets ---
  void raw(ArrayView<const uint32_t> words);
  // Type 0: count values to consecutive registers from `offset` (kernel use only).
  void type0(uint32_t offset, ArrayView<const uint32_t> values);
  void type3(uint32_t opcode, ArrayView<const uint32_t> body, bool compute = false, bool predicate = false);
  // A NOP that skips `body_words` words of zero (body_words >= 1).
  void nop(uint32_t body_words);
  // 10.2, 10.3: fills with the generation's filler to a multiple of `alignment` words (a power of two).
  void pad(uint32_t alignment);

  // --- 10.1 register-setting packets ---
  void set_registers(RegisterRange range, uint32_t offset, ArrayView<const uint32_t> values);
  void set_register(RegisterRange range, uint32_t offset, uint32_t value);
  // 7.11: the ring-test write of `value` to SCRATCH_REG0 (GFX6 SET_CONFIG_REG, GFX7 SET_UCONFIG_REG).
  void scratch_write(uint32_t value);
  static uint32_t scratch_register(Generation generation);

  // --- 7.8, 7.12, 10.6 ---
  // GFX6 ME_INITIALIZE: body 1, 0, hardware contexts - 1, DEVICE_ID 1 << 16, 0, 0.
  void me_initialize(uint32_t hardware_contexts);
  // SET_BASE with base index 3 (CE partition bases).
  void set_ce_partition_bases(uint32_t first, uint32_t second);
  void clear_state(bool compute = false);
  void preamble_begin_clear_state();
  void preamble_end_clear_state();
  void context_control(uint32_t load_enables, uint32_t shadow_enables);
  void switch_buffer();
  void event_write(uint32_t event_type, uint32_t event_index);

  // --- 10.3 ---
  // An INDIRECT_BUFFER (draw engine) or INDIRECT_BUFFER_CONST packet: address 4-aligned and below 2^48, length 1 to 0xFFFFF words and a
  // multiple of 8 (the IB's padding), VMID below 16; `valid` sets bit 23 (GFX7 compute rings).
  void indirect_buffer(IbEngine engine, uint64_t address, uint32_t words, uint32_t vmid, bool valid = false);
  void surface_sync(uint32_t actions, uint32_t size, uint32_t base, uint32_t interval);
  // GFX7: ACQUIRE_MEM with the same action bits, size 0xFFFFFFFF / 0xFF, base 0, interval 0xA.
  void acquire_mem(uint32_t actions);
  // 10.3 step 3 (GFX6): CP_COHER_CNTL2 = vmid, then SURFACE_SYNC of the shader caches. GFX7: SURFACE_SYNC (graphics) or ACQUIRE_MEM
  // (compute) of the shader caches.
  void flush_shader_caches(RingKind ring, uint32_t vmid);

  // --- 10.4 ---
  // The end-of-pipe fence: writes `sequence` (32 bits, or 64 with `data64` on GFX7) to `address` once all earlier work finished, with an
  // interrupt when `interrupt`. GFX6 flushes the caches for VMID 0 first and writes 32 bits only (data64 refused).
  void fence(RingKind ring, uint64_t address, uint64_t sequence, bool interrupt, bool data64 = false);
  void wait_reg_mem(const Pm4WaitRegMem& wait);
  // The pipeline sync: wait until the fence word at `address` equals `sequence` (PFP on the graphics ring, ME on compute).
  void pipeline_sync(RingKind ring, uint64_t address, uint32_t sequence);
  void mem_semaphore(uint64_t address, bool signal, SemaphoreClient client = SemaphoreClient::Cp, bool mailbox = false);
  void pfp_sync_me();
  // GFX7: skip the next `count` words when the word at `address` is zero.
  void cond_exec(uint64_t address, uint32_t count);
  // WRITE_DATA of `data` to a register (byte offset) or memory address. `increment` false sets the address-increment disable bit.
  void write_data(WriteDestination destination, Pm4Engine engine, uint64_t address, ArrayView<const uint32_t> data, bool confirm = true,
                  bool increment = true);
  void write_register(Pm4Engine engine, uint32_t offset, uint32_t value);

  // --- 10.5 ---
  // GFX6: WRITE_DATA of 1 to HDP_MEM_COHERENCY_FLUSH_CNTL. GFX7: WAIT_REG_MEM write-wait-write on GPU_HDP_FLUSH_REQ / _DONE with the
  // requester's bit (hdp_flush_requester_bit); the engine is PFP on the graphics ring and ME on compute.
  void hdp_flush(RingKind ring, uint8_t requester_bit = 0);

  // --- 10.7 ---
  // Copies `bytes` from `source` to `destination` (GFX6 CP_DMA, GFX7 DMA_DATA), as many packets as the 0x1FFFFF-byte limit needs, CP_SYNC on
  // the last one so later packets wait for it. `bytes` 0 writes nothing.
  void cp_dma_copy(uint64_t destination, uint64_t source, uint64_t bytes, Pm4Engine engine = Pm4Engine::Me);
  // Fills with `value` (source select "data").
  void cp_dma_fill(uint64_t destination, uint32_t value, uint64_t bytes, Pm4Engine engine = Pm4Engine::Me);
  static uint32_t cp_dma_packets(uint64_t bytes);

  // --- 9.4 ---
  // The TLB flush after a change of VMID `vmid`'s page directory to `directory` (a 4 KiB aligned MC address): WRITE_DATA of the base
  // register, on GFX7 with `program_sh_mem` the SH_MEM_* reset of the VMID through SRBM_GFX_CNTL (radeon), the HDP flush, the invalidate
  // request, the short WAIT_REG_MEM delay and, on the graphics ring, PFP_SYNC_ME.
  void vm_flush(RingKind ring, uint32_t vmid, uint64_t directory, bool program_sh_mem = true, uint8_t hdp_requester_bit = 0);

  // --- 10.6 the constant engine and its counters ---
  // The body words are not in the document; they were resolved from AMD's PM4 definitions for these chips (facts only; status file):
  // INCREMENT_CE_COUNTER one word with bit 0 = increment the CE counter; INCREMENT_DE_COUNTER one dummy word; WAIT_ON_CE_COUNTER one word,
  // bit 0 = conditional surface sync (CE buffer wrap), bit 1 = force sync; WAIT_ON_DE_COUNTER_DIFF one word, the allowed difference.
  void increment_ce_counter();
  void increment_de_counter();
  void wait_on_ce_counter(bool conditional_surface_sync = false, bool force_sync = false);
  void wait_on_de_counter_diff(uint32_t difference);
  // WRITE_CONST_RAM: `data` into CE RAM at byte `offset` (4-aligned, the data inside kCeRamBytes).
  void write_const_ram(uint32_t offset, ArrayView<const uint32_t> data);
  // LOAD_CONST_RAM: `dwords` (a non-zero multiple of 8, below 2^15) from memory at `address` (32-byte aligned) into CE RAM at byte `offset`
  // (32-byte aligned, inside kCeRamBytes).
  void load_const_ram(uint64_t address, uint32_t dwords, uint32_t offset);
  // DUMP_CONST_RAM: `dwords` (1 to 2^15 - 1) of CE RAM from byte `offset` (4-aligned) to memory at `address` (4-aligned).
  void dump_const_ram(uint32_t offset, uint32_t dwords, uint64_t address);
  // --- 10.6 GDS, GWS and OA of a VMID (GFX7, amdgpu's set-up when a VMID is assigned) ---
  // WRITE_DATA (ME) of GDS_VMIDn_BASE = gds_base, GDS_VMIDn_SIZE = gds_size, GDS_GWS_VMIDn = gws_size << 16 | gws_base and
  // GDS_OA_VMIDn = (1 << (oa_size + oa_base)) - (1 << oa_base). Refused on GFX6 (no per-VMID partition registers), for a VMID above 15,
  // gws fields above 16 bits or oa_base + oa_size above 16 (the 16 ordered-append units).
  void gds_switch(uint32_t vmid, uint32_t gds_base, uint32_t gds_size, uint32_t gws_base, uint32_t gws_size, uint32_t oa_base, uint32_t oa_size);
  // GFX7: GDS_COMPUTE_MAX_WAVE_ID reset to `value` before a compute IB (written with WRITE_DATA: the register lies outside the config range
  // that SET_CONFIG_REG reaches).
  void gds_compute_max_wave_id(uint32_t value);

 private:
  // Space for `words` more, or a failure.
  [[nodiscard]] bool room(uint64_t words);
  void fail() { ok_ = false; }
  void put(uint32_t word) { buffer_[position_++] = word; }
  [[nodiscard]] bool address_fits(uint64_t address, uint64_t alignment) const;
  uint64_t address_limit() const;
  void cp_dma_one(uint64_t destination, uint64_t source_or_data, uint32_t bytes, bool fill, bool sync, Pm4Engine engine);

  Generation generation_;
  ArrayView<uint32_t> buffer_;
  uint32_t position_ = 0;
  uint8_t ib_opcode_;
  bool ok_ = true;
};

}  // namespace hardware::amd_si
