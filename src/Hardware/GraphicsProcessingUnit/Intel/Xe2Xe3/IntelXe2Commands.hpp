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

// The commands a kernel driver puts in rings and batches on Xe2/Xe3 (docs/Hardware/Intel/Xe2Xe3.md 10.1, 10.7): the MI commands with
// their flag bits, MI_MATH ALU words, PIPE_CONTROL with every bit, and the copy-engine commands XY_FAST_COLOR_BLT, XY_FAST_COPY_BLT,
// MEM_COPY (with the choice between page, matrix and linear mode), MEM_SET and XY_CTRL_SURF_COPY_BLT.
//
// Xe2CommandWriter writes into a caller's buffer and never past it: each emitter writes a whole command or nothing and returns false
// when the command does not fit or an operand cannot be encoded (an address that is not aligned as its field requires, a length that
// does not fit its field). The packet layouts of the companion (IntelXe2CommandTables.hpp, generated from Xe2Xe3.Commands.md) are
// a second reading of the same bits; the host test checks the two against each other.
#pragma once
#include <stdint.h>
#include "Utility/ArrayView.hpp"

namespace hardware::intel_xe2 {

class Xe2CommandWriter {
 public:
  explicit Xe2CommandWriter(ArrayView<uint32_t> out) : out_(out) {}

  uint32_t size() const { return used_; }               // dwords written
  uint32_t space() const { return static_cast<uint32_t>(out_.size()) - used_; }
  bool ok() const { return !failed_; }                  // no emitter has failed
  ArrayView<const uint32_t> written() const { return ArrayView<const uint32_t>(out_.data(), used_); }

  // `count` dwords to fill, or an empty view (and ok() turns false) when they do not fit.
  ArrayView<uint32_t> take(uint32_t count);
  // Copies `dwords` in whole, or nothing.
  [[nodiscard]] bool raw(ArrayView<const uint32_t> dwords);
  // Marks the writer failed (an emitter refused its operands).
  bool refuse() {
    failed_ = true;
    return false;
  }

 private:
  ArrayView<uint32_t> out_;
  uint32_t used_ = 0;
  bool failed_ = false;
};

// --- MI commands (10.1)

inline constexpr uint32_t kMiNoop = 0x00000000;
inline constexpr uint32_t kMiUserInterrupt = 0x01000000;
inline constexpr uint32_t kMiArbCheck = 0x02800000;
inline constexpr uint32_t kMiArbOnOff = 0x04000000;
inline constexpr uint32_t kMiBatchBufferEnd = 0x05000000;
inline constexpr uint32_t kMiSetAppid = 0x07000000;
inline constexpr uint32_t kMiMath = 0x0D000000;
inline constexpr uint32_t kMiSemaphoreWait = 0x0E000003;
inline constexpr uint32_t kMiForceWakeup = 0x0E800000;
inline constexpr uint32_t kMiStoreDataImm = 0x10000000;
inline constexpr uint32_t kMiLoadRegisterImm = 0x11000000;
inline constexpr uint32_t kMiStoreRegisterMem = 0x12000002;
inline constexpr uint32_t kMiFlushDw = 0x13000000;
inline constexpr uint32_t kMiLoadRegisterMem = 0x14800002;
inline constexpr uint32_t kMiLoadRegisterReg = 0x15000001;
inline constexpr uint32_t kMiCopyMemMem = 0x17000003;
inline constexpr uint32_t kMiBatchBufferStart = 0x18800001;

inline constexpr uint32_t kMiGgtt = 1u << 22;                 // store/load/semaphore: the address is in the GGTT
inline constexpr uint32_t kMiStoreQword = 1u << 21;           // MI_STORE_DATA_IMM: the data are qwords
inline constexpr uint32_t kMiLriEngineRelative = 1u << 19;    // MI_LOAD_REGISTER_IMM / MI_STORE_REGISTER_MEM: add the engine base
inline constexpr uint32_t kMiLriRemap = 1u << 17;             // MI_LOAD_REGISTER_IMM: remap legacy offsets
inline constexpr uint32_t kMiLriForcePosted = 1u << 12;
inline constexpr uint32_t kMiLrrDestinationRelative = 1u << 19;
inline constexpr uint32_t kMiLrrSourceRelative = 1u << 18;
inline constexpr uint32_t kMiLrmAsync = 1u << 21;
inline constexpr uint32_t kMiCopySourceGgtt = 1u << 22, kMiCopyDestinationGgtt = 1u << 21;
inline constexpr uint32_t kMiBbsPpgtt = 1u << 8;              // MI_BATCH_BUFFER_START: the context's own address space
inline constexpr uint32_t kMiArbCheckPreParser = 1u << 8;     // MI_ARB_CHECK: bit 0 then sets or clears "pre-parser disable"
inline constexpr uint32_t kMaxStoreDataDwords = 0x3FF - 1;    // the 10-bit length field: total - 2

// MI_SEMAPHORE_WAIT (10.1): bit 16 register poll, bit 15 polling mode, bits 14:12 the compare operation.
enum class SemaphoreCompare : uint8_t { Greater = 0, GreaterOrEqual = 1, Less = 2, LessOrEqual = 3, Equal = 4, NotEqual = 5 };
inline constexpr uint32_t kMiSemaphoreRegisterPoll = 1u << 16;
inline constexpr uint32_t kMiSemaphorePolling = 1u << 15;

// MI_FLUSH_DW (10.1).
inline constexpr uint32_t kFlushDwProtectedMemory = 1u << 22;
inline constexpr uint32_t kFlushDwStoreIndex = 1u << 21;
inline constexpr uint32_t kFlushDwInvalidateTlb = 1u << 18;
inline constexpr uint32_t kFlushDwFlushCcs = 1u << 16;
inline constexpr uint32_t kFlushDwPostSyncImmediate = 1u << 14;
inline constexpr uint32_t kFlushDwAddressGgtt = 1u << 2;      // in the address dword
inline constexpr uint32_t kFlushDwFlags = kFlushDwProtectedMemory | kFlushDwStoreIndex | kFlushDwInvalidateTlb | kFlushDwFlushCcs |
                                          kFlushDwPostSyncImmediate;

[[nodiscard]] bool mi_noop(Xe2CommandWriter& w, uint32_t count = 1);
[[nodiscard]] bool mi_user_interrupt(Xe2CommandWriter& w);
[[nodiscard]] bool mi_arb_check(Xe2CommandWriter& w);
// MI_ARB_CHECK with bit 8: sets (true) or clears "pre-parser disable".
[[nodiscard]] bool mi_arb_check_pre_parser(Xe2CommandWriter& w, bool disable);
[[nodiscard]] bool mi_arb_on_off(Xe2CommandWriter& w, bool enable);
[[nodiscard]] bool mi_batch_buffer_end(Xe2CommandWriter& w);
// `session`: 0 to 127.
[[nodiscard]] bool mi_set_appid(Xe2CommandWriter& w, uint32_t session);
[[nodiscard]] bool mi_force_wakeup(Xe2CommandWriter& w, uint32_t value);
// MI_MATH with `alu` ALU dwords (1 to 256).
[[nodiscard]] bool mi_math(Xe2CommandWriter& w, ArrayView<const uint32_t> alu);
// `token` 0 to 255 (bits 9:2 of the last dword).
[[nodiscard]] bool mi_semaphore_wait(Xe2CommandWriter& w, uint64_t address, uint32_t data, SemaphoreCompare compare, bool ggtt,
                                     bool polling, bool register_poll = false, uint32_t token = 0);
// MI_STORE_DATA_IMM of dwords (address 4-byte aligned) or qwords (8-byte aligned; `qwords` true, an even number of dwords).
[[nodiscard]] bool mi_store_data_imm(Xe2CommandWriter& w, uint64_t address, ArrayView<const uint32_t> data, bool ggtt, bool qwords = false);
// MI_LOAD_REGISTER_IMM of (offset, value) pairs: `pairs` holds offset, value, offset, value, ... (1 to 127 pairs, offsets 4-aligned).
[[nodiscard]] bool mi_load_register_imm(Xe2CommandWriter& w, ArrayView<const uint32_t> pairs, uint32_t flags = 0);
[[nodiscard]] bool mi_store_register_mem(Xe2CommandWriter& w, uint32_t reg, uint64_t address, bool ggtt, bool engine_relative = false);
[[nodiscard]] bool mi_load_register_mem(Xe2CommandWriter& w, uint32_t reg, uint64_t address, bool ggtt, bool async = false);
[[nodiscard]] bool mi_load_register_reg(Xe2CommandWriter& w, uint32_t source, uint32_t destination, bool source_relative = false,
                                        bool destination_relative = false);
[[nodiscard]] bool mi_copy_mem_mem(Xe2CommandWriter& w, uint64_t destination, uint64_t source, bool destination_ggtt, bool source_ggtt);
// `ppgtt`: the address is in the context's own address space (else the GGTT).
[[nodiscard]] bool mi_batch_buffer_start(Xe2CommandWriter& w, uint64_t address, bool ppgtt);
// MI_FLUSH_DW with `flags` (kFlushDw*). With a post-sync write: `address` (8-byte aligned) and `data`; `qword` adds the high data dword.
[[nodiscard]] bool mi_flush_dw(Xe2CommandWriter& w, uint32_t flags, uint64_t address = 0, bool ggtt = false, uint64_t data = 0,
                               bool qword = false);

// --- MI_MATH ALU (10.1)
enum class AluOp : uint16_t {
  Noop = 0x000, Load = 0x080, LoadInv = 0x480, Load0 = 0x081, Load1 = 0x481, Add = 0x100, Sub = 0x101, And = 0x102, Or = 0x103,
  Xor = 0x104, Shl = 0x105, Shr = 0x106, Sar = 0x107, Store = 0x180, StoreInv = 0x580, LoadInd = 0x082, StoreInd = 0x181,
  FenceRead = 0x001, FenceWrite = 0x002,
};
inline constexpr uint32_t kAluSrcA = 0x20, kAluSrcB = 0x21, kAluAccu = 0x31, kAluZf = 0x32, kAluCf = 0x33;
constexpr uint32_t alu_gpr(uint32_t n) { return n & 0xFu; }
constexpr uint32_t alu(AluOp op, uint32_t operand1 = 0, uint32_t operand2 = 0) {
  return (static_cast<uint32_t>(op) << 20) | ((operand1 & 0x3FFu) << 10) | (operand2 & 0x3FFu);
}
// General register n: a 64-bit register at engine base + 0x600 + 8n.
constexpr uint32_t gpr_offset(uint32_t engine_base, uint32_t n) { return engine_base + 0x600 + 8 * (n & 0xFu); }

// --- PIPE_CONTROL (10.1): 6 dwords

inline constexpr uint32_t kPipeControl = 0x7A000004;
struct PipeControlBits {
  // DW0
  static constexpr uint32_t kHdcPipelineFlush = 1u << 9;
  static constexpr uint32_t kL3ReadOnlyInvalidate = 1u << 10;
  static constexpr uint32_t kUntypedDataPortFlush = 1u << 11;
  static constexpr uint32_t kQueueDrainMode = 1u << 12;            // Xe3P multi-queue: replaces the command-streamer stall
  static constexpr uint32_t kFlushCcs = 1u << 13;
  // DW1
  static constexpr uint32_t kDepthCacheFlush = 1u << 0;
  static constexpr uint32_t kStallAtPixelScoreboard = 1u << 1;
  static constexpr uint32_t kStateCacheInvalidate = 1u << 2;
  static constexpr uint32_t kConstantCacheInvalidate = 1u << 3;
  static constexpr uint32_t kVfCacheInvalidate = 1u << 4;
  static constexpr uint32_t kForceDeviceCoherency = 1u << 5;
  static constexpr uint32_t kFlushEnable = 1u << 7;
  static constexpr uint32_t kIndirectStatePointersDisable = 1u << 9;
  static constexpr uint32_t kTextureCacheInvalidate = 1u << 10;
  static constexpr uint32_t kInstructionCacheInvalidate = 1u << 11;
  static constexpr uint32_t kRenderTargetCacheFlush = 1u << 12;
  static constexpr uint32_t kDepthStall = 1u << 13;
  static constexpr uint32_t kPsdSync = 1u << 17;
  static constexpr uint32_t kTlbInvalidate = 1u << 18;
  static constexpr uint32_t kCsStall = 1u << 20;
  static constexpr uint32_t kStoreDataIndex = 1u << 21;
  static constexpr uint32_t kProtectedMemory = 1u << 22;
  static constexpr uint32_t kAddressGgtt = 1u << 24;
  static constexpr uint32_t kTileCacheFlush = 1u << 28;
  static constexpr uint32_t kCommandCacheInvalidate = 1u << 29;
};
inline constexpr uint32_t kPipeControlDw0Flags = PipeControlBits::kHdcPipelineFlush | PipeControlBits::kL3ReadOnlyInvalidate |
                                                 PipeControlBits::kUntypedDataPortFlush | PipeControlBits::kQueueDrainMode |
                                                 PipeControlBits::kFlushCcs;
inline constexpr uint32_t kPipeControlDw1Flags =   // every DW1 flag of 10.1 (the post-sync field is set through PipeControl::post_sync)
    PipeControlBits::kDepthCacheFlush | PipeControlBits::kStallAtPixelScoreboard | PipeControlBits::kStateCacheInvalidate |
    PipeControlBits::kConstantCacheInvalidate | PipeControlBits::kVfCacheInvalidate | PipeControlBits::kForceDeviceCoherency |
    PipeControlBits::kFlushEnable | PipeControlBits::kIndirectStatePointersDisable | PipeControlBits::kTextureCacheInvalidate |
    PipeControlBits::kInstructionCacheInvalidate | PipeControlBits::kRenderTargetCacheFlush | PipeControlBits::kDepthStall |
    PipeControlBits::kPsdSync | PipeControlBits::kTlbInvalidate | PipeControlBits::kCsStall | PipeControlBits::kStoreDataIndex |
    PipeControlBits::kProtectedMemory | PipeControlBits::kAddressGgtt | PipeControlBits::kTileCacheFlush |
    PipeControlBits::kCommandCacheInvalidate;
enum class PostSync : uint8_t { None = 0, WriteImmediate = 1, WriteDepthCount = 2, WriteTimestamp = 3 };

struct PipeControl {
  uint32_t dw0_flags = 0;      // PipeControlBits::k* of DW0
  uint32_t dw1_flags = 0;      // PipeControlBits::k* of DW1 (kAddressGgtt, kStoreDataIndex among them)
  PostSync post_sync = PostSync::None;
  uint64_t address = 0;        // post-sync address (4-byte aligned; 8 for a timestamp or a qword immediate)
  uint64_t data = 0;           // immediate data
};
// False for a flag bit outside the table, or a misaligned post-sync address.
[[nodiscard]] bool pipe_control(Xe2CommandWriter& w, const PipeControl& pc);

// --- copy-engine commands (10.7)

inline constexpr uint32_t kXyFastColorBlt = 0x51000000;
inline constexpr uint32_t kXyFastCopyBlt = 0x50800000;
inline constexpr uint32_t kMemCopy = 0x56800000;
inline constexpr uint32_t kMemSet = 0x56C00000;
inline constexpr uint32_t kXyCtrlSurfCopyBlt = 0x52000003;
inline constexpr uint32_t kMemCopyPageMode = 1u << 19;
inline constexpr uint32_t kMemMatrix = 1u << 17;
inline constexpr uint32_t kCtrlSurfSourceDirect = 1u << 21;
inline constexpr uint32_t kCtrlSurfDestinationDirect = 1u << 20;
inline constexpr uint64_t kCtrlSurfMaxPages = 1024;           // bits 18:9 hold pages - 1: one command covers 4 MiB of main surface

enum class BltTiling : uint8_t { Linear = 0, XMajor = 1, Tile4 = 2, Tile64 = 3 };

// XY_FAST_COLOR_BLT (16 dwords): `width` x `height` pixels of `depth` (2 = 32 bits) at `address`, rows `pitch` bytes apart.
struct FastColorBlt {
  uint64_t address = 0;
  uint32_t pitch = 0;          // bytes, 1 to 2^18
  uint32_t width = 0, height = 0;   // pixels, below 2^16
  uint32_t depth = 2;          // bits 21:19
  BltTiling tiling = BltTiling::Linear;
  uint32_t mocs = 0;           // index (9.6), 0 to 15
  bool system_memory = false;  // DW6 bit 31
  uint32_t color[4] = {};
};
[[nodiscard]] bool xy_fast_color_blt(Xe2CommandWriter& w, const FastColorBlt& blt);
// A byte clear of `bytes` (a multiple of `pitch`, `pitch` a multiple of 4) at `address` with 32-bit pixels.
[[nodiscard]] bool xy_fast_color_clear(Xe2CommandWriter& w, uint64_t address, uint64_t bytes, uint32_t pitch, uint32_t mocs,
                                       bool system_memory);

// XY_FAST_COPY_BLT (10 dwords). On Xe2 both Y-type bits are set whatever the tiling (10.7).
struct FastCopyBlt {
  uint64_t source = 0, destination = 0;
  uint32_t source_pitch = 0, destination_pitch = 0;   // bytes, below 2^16
  uint32_t source_x = 0, source_y = 0;
  uint32_t destination_x = 0, destination_y = 0;
  uint32_t width = 0, height = 0;                     // destination rectangle
  uint32_t depth = 0;                                 // 0 = 8, 1 = 16, 3 = 32, 4 = 64 bits
  BltTiling source_tiling = BltTiling::Linear, destination_tiling = BltTiling::Linear;
  uint32_t source_mocs = 0, destination_mocs = 0;
  bool protected_access = false;
};
[[nodiscard]] bool xy_fast_copy_blt(Xe2CommandWriter& w, const FastCopyBlt& blt);

// MEM_COPY (version 20 and later, 10 dwords).
enum class MemCopyMode : uint8_t { Page, Matrix, Linear };
// The mode 10.7 picks: page-copy when the size and the low 32 bits of both addresses are multiples of 256; else a matrix copy when
// the pitch is more than 1; else a linear byte copy.
MemCopyMode mem_copy_mode(uint64_t source, uint64_t destination, uint64_t bytes, uint32_t pitch);
// Copies `bytes` (a multiple of `pitch` in matrix mode: rows of `pitch` bytes) from `source` to `destination`.
[[nodiscard]] bool mem_copy(Xe2CommandWriter& w, uint64_t source, uint64_t destination, uint64_t bytes, uint32_t pitch,
                            uint32_t source_mocs, uint32_t destination_mocs);
// A matrix copy of `height` rows of `width` bytes.
[[nodiscard]] bool mem_copy_matrix(Xe2CommandWriter& w, uint64_t source, uint64_t destination, uint32_t width, uint32_t height,
                                   uint32_t source_pitch, uint32_t destination_pitch, uint32_t source_mocs, uint32_t destination_mocs);

// MEM_SET in matrix mode (7 dwords): `height` rows of `width` bytes, `pitch` apart, set to `fill`.
[[nodiscard]] bool mem_set(Xe2CommandWriter& w, uint64_t destination, uint32_t width, uint32_t height, uint32_t pitch, uint8_t fill,
                           uint32_t mocs);
// The clear of main memory of 9.8: `bytes` at `destination` to zero, rows of 4 KiB when `bytes` is a multiple of 4 KiB, else one row.
[[nodiscard]] bool mem_set_clear(Xe2CommandWriter& w, uint64_t destination, uint64_t bytes, uint32_t mocs);

// XY_CTRL_SURF_COPY_BLT (5 dwords): the CCS of `pages` 4 KiB pages of main surface (1 to 1024). A direct access type means the address
// is the CCS data itself; indirect, the main surface's.
[[nodiscard]] bool xy_ctrl_surf_copy_blt(Xe2CommandWriter& w, uint64_t source, bool source_direct, uint64_t destination,
                                         bool destination_direct, uint64_t pages, uint32_t mocs);

}  // namespace hardware::intel_xe2
