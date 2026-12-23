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

// The queue descriptors of docs/Hardware/AMD/Navi4x.md 10.3 with their initial values: v12_compute_mqd (kernel compute, KIQ, MES and
// compute user queues), v12_gfx_mqd (kernel and user graphics queues) and v12_sdma_mqd (SDMA user queues). Layouts are the generated
// dword offsets of Navi4x.Structures.md section 1 (AmdNavi4xMqdTables.hpp); field values use the register fields of the
// KernelRegisters companion.
//
// Each builder checks every input first (alignment, sizes that the fields can hold, 48-bit addresses) and writes nothing when one is
// wrong; on success the whole descriptor is written (every dword the section does not name is zero).
//
// Two values 10.3 gives only as "register default" (CP_HQD_PQ_DOORBELL_CONTROL, and CP_HQD_QUANTUM of a MES queue) are inputs: the
// caller reads the register under the queue's GRBM_GFX_CNTL selection (6.1) before it builds the descriptor.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xMqdTables.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xRegisters.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_navi4x {

inline constexpr uint32_t kComputeMqdHeader = 0xC0310800u;
inline constexpr uint32_t kCpHqdEopControlDefault = 6, kCpMqdControlDefault = 0x100;
inline constexpr uint32_t kCpHqdPqControlDefault = 0x00308509u, kCpHqdPersistentStateDefault = 0x0BE05501u;
inline constexpr uint32_t kCpHqdIbControlDefault = 0x00300000u;
inline constexpr uint32_t kCpGfxMqdControlDefault = 0x100, kCpGfxHqdQuantumDefault = 0x00000A01u, kCpGfxHqdCntlDefault = 0x00F00000u;
inline constexpr uint32_t kEopBytes = 2048;               // per compute and MES queue (section 3)
inline constexpr uint32_t kMesQueueFlagDword = 184;       // reserved_184 of v12_compute_mqd: bit 15 set on MES queues
inline constexpr uint32_t kMesQueueFlag = 1u << 15;
inline constexpr uint32_t kSdmaRbAqlCntl = 0x4000, kSdmaDummyReg = 0xF, kSdmaRptrWritebackTimer = 4;
// User-queue buffers (10.3 last paragraph), each aligned to 256 bytes.
inline constexpr uint32_t kUserShadowBytes = 73728, kUserFwWorkAreaBytes = 484, kUserEopBytes = 2048, kUserBufferAlignment = 256;

enum class MqdStatus : uint8_t {
  kOk,
  kShort,          // the output holds fewer dwords than the descriptor
  kBadAlignment,   // an address without the alignment its field needs (256 bytes for >> 8 fields, 4 bytes otherwise)
  kBadAddress,     // an address above 48 bits
  kBadSize,        // a ring that is not a power of two or whose size field cannot hold it
  kBadValue,       // a doorbell index or priority that does not fit its field
};
const char* mqd_status_name(MqdStatus status);

// --- v12_compute_mqd
enum class ComputeQueueKind : uint8_t { kKernel, kKiq, kMes, kUser };
struct ComputeQueueConfig {
  ComputeQueueKind kind = ComputeQueueKind::kKernel;
  uint64_t mqd_address = 0;          // GPU address of the descriptor itself
  uint64_t ring_address = 0;         // 256-byte aligned
  uint32_t ring_bytes = 0;           // a power of two, 8 bytes to 2^66 (QUEUE_SIZE is 6 bits)
  uint64_t eop_address = 0;          // 256-byte aligned, kEopBytes
  uint64_t rptr_report_address = 0;  // 4-byte aligned
  uint64_t wptr_poll_address = 0;    // 4-byte aligned
  bool doorbell = false;
  uint32_t doorbell_index = 0;       // dword index in the doorbell BAR
  uint32_t doorbell_control_default = 0;   // CP_HQD_PQ_DOORBELL_CONTROL as read (header comment)
  uint32_t mes_quantum_default = 0;        // CP_HQD_QUANTUM as read, for kMes
  uint32_t pipe_priority = 0, queue_priority = 0;   // 0 for kernel queues
  bool tunnel = false;               // a tunnelled user queue
  bool tmz = false;                  // a protected queue
  uint64_t fence_address = 0;        // user queues: dwords 446, 447
};
[[nodiscard]] MqdStatus build_compute_mqd(const ComputeQueueConfig& config, ArrayView<uint32_t> out);
// CP_HQD_PQ_CONTROL alone (10.3), for the KIQ and the kernel queues the driver programs through registers (7.3.4).
[[nodiscard]] MqdStatus compute_pq_control(const ComputeQueueConfig& config, uint32_t* out);

// --- v12_gfx_mqd
struct GfxQueueConfig {
  bool user = false;
  uint64_t mqd_address = 0;
  uint64_t ring_address = 0;         // 256-byte aligned
  uint32_t ring_bytes = 0;           // a power of two of at least 32 bytes (RB_BLKSZ = RB_BUFSZ - 2), RB_BUFSZ 6 bits
  uint64_t rptr_report_address = 0;  // 4-byte aligned
  uint64_t wptr_poll_address = 0;    // 4-byte aligned
  uint32_t doorbell_index = 0;
  bool tmz = false;
  bool big_endian_host = false;      // BUF_SWAP
  uint64_t shadow_address = 0;       // user queues: kUserShadowBytes, 256-byte aligned
  uint64_t fw_work_area_address = 0; // user queues: kUserFwWorkAreaBytes, 256-byte aligned
  uint64_t fence_address = 0;        // user queues: dwords 510, 511
};
[[nodiscard]] MqdStatus build_gfx_mqd(const GfxQueueConfig& config, ArrayView<uint32_t> out);

// --- v12_sdma_mqd
struct SdmaQueueConfig {
  uint64_t ring_address = 0;         // 256-byte aligned
  uint32_t ring_bytes = 0;           // a power of two; RB_SIZE = log2(ring dwords)
  uint64_t rptr_report_address = 0;  // 4-byte aligned
  uint64_t wptr_poll_address = 0;    // 4-byte aligned
  uint32_t ib_cntl = 0;              // the current value of SDMA0_QUEUE0_IB_CNTL
  uint32_t doorbell_index = 0;
  uint64_t csa_address = 0;          // 32 bytes, 4-byte aligned
  uint64_t fence_address = 0;        // mcu_dbg0 / mcu_dbg1
};
[[nodiscard]] MqdStatus build_sdma_mqd(const SdmaQueueConfig& config, ArrayView<uint32_t> out);

}  // namespace hardware::amd_navi4x
