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

// The GPU state capture of the A8xx (docs/Hardware/Qualcomm/AdrenoA8xx.md section 15, "GPU state capture"; the lists are generated from
// AdrenoA8xx.Snapshot.md into AdrenoA8xxSnapshotTables.hpp). In the document's order, with the OOB "GPU set" vote taken first and GX found on:
//
//   1. RBBM_SNAPSHOT_STATUS = bit 0 | bit 1 | (enabled slices << 4); 0 again at the end.
//   2. The pre-crash-dumper lists over AHB (GBIF, the registers the dumper disturbs, the secure block), each slice's copy with USESLICEID.
//   3. The plain register lists through the crash dumper (AdrenoA8xxCrashDumper), over AHB when it cannot run.
//   4. The indexed CP state (ADDR = 0, DATA read Count times through the pipe), then the CP memory pools with the stabilise bit (bit 2 of
//      CP_CHICKEN_DBG_PIPE and of each slice's CP_SLICE_CHICKEN_DBG_PIPE) set around the reads.
//   5. The CP registers per pipe, the cluster registers (CP_APERTURE_CNTL_CD or _HOST with the cluster, context and slice, and the RB sub-block
//      select), the SP/TP/HLSQ registers and the shader memories through SP_READ_SEL and the SP_AHB_READ_APERTURE window.
//   6. The debug bus: GX DBGC (the family's blocks and the GBIF GX block 8), CX_DBGC blocks 1 and 2, block 3 through the internal trace buffer;
//      the GMU-side lists (GMU GX side, the external blocks, GMU, RSCC, CX_MISC) through the GMU region.
//   then the DBGC trace buffer and the first 128 KiB of the current ring's preemption record (and 16 KiB of its AQE record).
//
// The crash dumper is not used while the SMMU is stalled on a fault or the faulting bank was terminated (the caller says so), nor after one of
// its runs timed out in this capture: those groups are read over AHB.
//
// The result is a flat array of dwords (format below), kept by the object until the next capture.
//
// Not locked: the device calls it under its own lock; capture() holds the aperture lock throughout.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxAperture.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxCrashDumper.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxSnapshotTables.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuHfiChannel.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuRegisterMap.hpp"
#include "ObjectContainer/List.hpp"

namespace hardware::adreno_a8xx {

// The capture's output: sections of [type, payload dwords, payload...].
namespace snapshot_format {
inline constexpr uint32_t kVersion = 1;
enum Section : uint32_t {
  kHeader = 1,         // version, chip id, slice mask, family (KGSL minor of the chip), parts, flags (kFlagSmmuStalled), RBBM_STATUS
  kRegisters = 2,      // group (Group), table index, slice (kUnslice), source (Source), aperture value (0: none), sub-block (kNone), then ranges
  kIndexed = 3,        // kind (0 indexed state, 1 memory pool), table index, slice, count, values
  kSpRegisters = 4,    // table index, slice, sp, uSPTP, source, SP_READ_SEL value, then ranges
  kShaderMemory = 5,   // table index, slice, sp, context, source, SP_READ_SEL value, size, values
  kDebugBus = 6,       // bus (0 GX DBGC, 1 CX_DBGC), block id, then 0x100 entries of (TRACE_BUF2 or the low half, TRACE_BUF1 or the high half, side)
  kTraceBuffer = 7,    // DBGC_TRACE_BUFFER_STATUS, count, values
  kMemory = 8,         // kind (0 preemption record, 1 AQE record), ring, GPU address low, high, bytes, then bytes / 4 dwords
  kEnd = 9,            // sections before this one, flags (kFlag*); missing when the capture was cut (SnapshotStatus::Truncated)
};
// A range in a register section: first register, count (| kUnreadable: no value follows; no window reaches it), then the values.
inline constexpr uint32_t kUnreadable = 1u << 31;
enum Group : uint32_t { kPreCrashDumper = 0, kPlain = 1, kGmuGx = 2, kExternal = 3, kGmuSide = 4, kCpPipe = 5, kCluster = 6 };
enum Source : uint32_t { kAhb = 0, kCrashDumper = 1 };
inline constexpr uint32_t kUnslice = 0xffffffffu, kNone = 0xffffffffu;
inline constexpr uint32_t kFlagCrashDumperUsed = 1u << 0, kFlagSmmuStalled = 1u << 1, kFlagCrashDumperFailed = 1u << 2, kFlagNoCxDbgc = 1u << 4;
inline constexpr uint32_t kDebugBusIndices = 0x100;
inline constexpr uint32_t kTraceBufferDwords = 512;   // 2 KiB
}  // namespace snapshot_format

// What capture() collects (bits).
inline constexpr uint32_t kSnapshotPreCrashDumper = 1u << 0, kSnapshotPlain = 1u << 1, kSnapshotIndexed = 1u << 2, kSnapshotMemPool = 1u << 3,
                          kSnapshotCpPipe = 1u << 4, kSnapshotCluster = 1u << 5, kSnapshotSpRegisters = 1u << 6, kSnapshotShaderMemory = 1u << 7,
                          kSnapshotDebugBus = 1u << 8, kSnapshotGmu = 1u << 9, kSnapshotTraceBuffer = 1u << 10, kSnapshotRecord = 1u << 11;
inline constexpr uint32_t kSnapshotAll = (1u << 12) - 1;

// CX_DBGC in the GPU numbering (section 15 "Debug bus": `CX_DBGC` from 0x18400 on); the GX DBGC starts at DBGC_CFG_DBGBUS_SEL_A (0x600).
inline constexpr uint32_t kCxDbgcFirstRegister = 0x18400;
inline constexpr uint32_t kGxDbgcFirstRegister = reg::gpu::kDbgcCfgDbgbusSelA;

// The register windows beyond the GPU block (GPU-base byte offsets from the device tree; section 4 gives cx_mem at +0x9e000).
struct SnapshotWindows {
  driver::IRegisterSpace* cx_mem = nullptr;
  uint64_t cx_mem_offset = 0x9e000;
  driver::IRegisterSpace* cx_dbgc = nullptr;   // optional: without it CX_DBGC is reached in the GPU block when the block covers it
  uint64_t cx_dbgc_offset = uint64_t{kCxDbgcFirstRegister} * 4;
};

struct SnapshotDevice {
  const ChipInfo* chip = nullptr;
  uint32_t chip_id = 0;                              // for the header (with the slice count on GEN2)
  AdrenoA8xxAperture* aperture = nullptr;
  adreno_gmu::AdrenoGmuRegisterMap* map = nullptr;   // the GPU block, the GMU region, CX_MISC
  driver::ITimeSource* time = nullptr;
  adreno_gmu::AdrenoGmuOob* oob = nullptr;           // the OOB "GPU set" vote; null: the caller holds GX on itself
  SnapshotWindows windows;
};

struct SnapshotRequest {
  uint32_t parts = kSnapshotAll;
  bool smmu_stalled = false;       // the SMMU holds a faulting transaction, or the faulting bank was terminated: no crash dumper
  bool use_crash_dumper = true;
  // The current ring's preemption record (host view and GPU address) and how many bytes at its end are the AQE record (0: none).
  ConstByteView record;
  uint64_t record_address = 0;
  uint64_t aqe_bytes = 0;
  uint32_t ring = 0;
  uint64_t max_dwords = 4u << 20;  // the output is cut (kFlagTruncated) beyond this
};

enum class SnapshotStatus : uint8_t {
  Ok,
  Truncated,    // the output ran out of room or memory; what fits is kept
  BadInput,     // a part of SnapshotDevice is missing
  GxOff,        // GX is off: nothing can be read
  NoVote,       // the GMU did not acknowledge the OOB GPU vote
};
const char* snapshot_status_name(SnapshotStatus status);

struct SnapshotReport {
  SnapshotStatus status = SnapshotStatus::BadInput;
  uint32_t sections = 0;
  uint64_t dwords = 0;
  uint32_t scripts = 0;                    // crash-dumper runs that succeeded
  uint32_t ahb_groups = 0;                 // register groups read over AHB (the pre-dumper lists included)
  bool crash_dumper_failed = false;        // a run timed out; the rest went over AHB
  AdrenoA8xxCrashDumper::Status crash_dumper_status = AdrenoA8xxCrashDumper::Status::Ok;   // of the run that failed
  uint32_t unreadable = 0;                 // registers no window reaches
  uint32_t debug_bus_blocks = 0;
  bool cx_dbgc = false;                    // CX_DBGC was reachable
  bool ok() const { return status == SnapshotStatus::Ok; }
};

// The KGSL table family of a chip: 8.0 for the A830, 8.3 for the A810, 8.2 for the A840 and the GEN2 chips without KGSL tables (status file).
const snapshot::FamilyTables& snapshot_family(const ChipInfo& chip);
// SP_READ_SEL (bits 30:26 context, 25:21 slice, 20:18 location, 17:16 pipe, 15:8 state type, 7:4 uSPTP, 3:0 SP).
constexpr uint32_t sp_read_select(uint32_t context, uint32_t slice, snapshot::Location location, Pipe pipe, uint32_t state_type, uint32_t usptp,
                                  uint32_t sp) {
  return (context & 0x1fu) << 26 | (slice & 0x1fu) << 21 | (static_cast<uint32_t>(location) & 0x7u) << 18 |
         (static_cast<uint32_t>(pipe) & 0x3u) << 16 | (state_type & 0xffu) << 8 | (usptp & 0xfu) << 4 | (sp & 0xfu);
}

class AdrenoA8xxSnapshot {
 public:
  explicit AdrenoA8xxSnapshot(allocators::IAllocator& allocator) : out_(allocator) {}
  AdrenoA8xxSnapshot(const AdrenoA8xxSnapshot&) = delete;
  AdrenoA8xxSnapshot& operator=(const AdrenoA8xxSnapshot&) = delete;

  // The crash dumper's buffer (probe time). False: no memory (nothing is left allocated).
  [[nodiscard]] bool prepare(AdrenoA8xxGpuMemory& memory) { return dumper_.allocate(memory) == AdrenoA8xxCrashDumper::Status::Ok; }
  void release(AdrenoA8xxGpuMemory& memory) { dumper_.release(memory); }
  bool prepared() const { return dumper_.allocated(); }

  [[nodiscard]] SnapshotReport capture(const SnapshotDevice& device, const SnapshotRequest& request);
  // The last capture's dwords (empty before the first).
  ArrayView<const uint32_t> data() const { return out_.view(); }
  uint32_t captures() const { return captures_; }
  const AdrenoA8xxCrashDumper& dumper() const { return dumper_; }

 private:
  class Run;
  List<uint32_t> out_;
  AdrenoA8xxCrashDumper dumper_;
  uint32_t scratch_[snapshot_format::kDebugBusIndices * 3] = {};
  uint32_t captures_ = 0;
};

}  // namespace hardware::adreno_a8xx
