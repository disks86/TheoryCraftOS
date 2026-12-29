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

// State capture of the Adreno A6xx (docs/Hardware/Qualcomm/AdrenoA6xx.md 6.4-6.6, 15.6 step 1, 18 item 14; register lists of
// AdrenoA6xx.Tables.md section 5, generated as AdrenoA6xxSnapshotTables.hpp):
//
//   6.4 banked access   cluster registers through CP_APERTURE_CNTL_CD = (cluster << 8) | (ctx << 4) | ctx (the PS rows with the RB_RAC / RB_RBP
//                       select written to RB_SUB_BLOCK_SEL_CNTL_CD first), the HLSQ debug aperture (HLSQ_DBG_READ_SEL = (state_type + 2 * ctx) << 8,
//                       register R at HLSQ_DBG_AHB_READ_APERTURE + R - base / 4), the shader / state RAM banks (HLSQ_DBG_READ_SEL = type << 8 | bank),
//                       and the indexed CP debug pairs (SQE_STAT 0x33, DRAW_STATE 0x100, SQE_UCODE_DBG 0x8000, ROQ_DBG CP_ROQ_THRESHOLDS_2 >> 14
//                       words, MEM_POOL_DBG 0x2060 with the pool frozen: AdrenoGmu's CpDebug for all but DRAW_STATE)
//   6.5 crash dumper    the same cluster, HLSQ and shader reads as scripts for adreno_gmu::AdrenoGmuCrashDumper (16-byte entries, the CP runs them; STATUS
//                       bit 1 polled every 100 us for 10 ms), split over as many runs as the 8 KiB script area needs
//   6.6 debug bus       the GX DBGC (0x00600 block of the GPU space) and the CX DBGC (`cx_dbgc` region) set up once, then per entry SEL_A..D =
//                       (block << 8) | index, 1 us, TRACE_BUF2 then TRACE_BUF1; the block lists per chip; the A630 VBIF test bus instead of the
//                       VBIF block
//
// capture_state() takes everything into an AdrenoA6xxSnapshot: plain register lists, clusters, HLSQ, shader banks (through the dumper when one is
// given and allowed to run, else directly: 6.4 says both work), the CP debug pairs, the debug buses, and on GMU parts the GMU, RSCC and GPU CC
// lists. GX must be powered and nothing else may touch the apertures meanwhile: the device core calls it from its serialized recovery path.
//
// Points the document leaves open, taken from the Linux crash-state code (facts, recorded in the status file): the Tables.md cluster ids
// (FE 0 ... NONE 7) are the values written to CP_APERTURE_CNTL_CD (6.4's list, NONE 0 / FE 1, is the register database's other enum); the FE
// row 0x9807 exists on the a660 family only; the plain PS row is read as VPC_PS on the a650 family; `a660_registers` only on the a660 family;
// the GPU CC list is a621's on the A621, a623's on the A623, the A6xx one elsewhere.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxCatalog.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxSnapshotTables.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuCrashDumper.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuRegisterMap.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::adreno_a6xx {

// ------------------------------------------------------------------------------------------------------------------ 6.4 banked access

inline constexpr uint32_t kSnapshotContexts = 2;   // context registers exist in two banks
inline constexpr uint32_t kRbSelectRac = 0x0, kRbSelectRbp = 0x9;

inline constexpr uint32_t cluster_aperture_value(snapshot::ClusterId id, uint32_t context) {
  return (uint32_t(id) << 8) | (context << 4) | context;
}
inline constexpr uint32_t hlsq_select_value(uint32_t state_type, uint32_t context) { return (state_type + 2 * context) << 8; }
inline constexpr uint32_t shader_select_value(uint32_t type, uint32_t bank) { return (type << 8) | bank; }
// The aperture register that shows register `reg` of an HLSQ block whose window starts at byte `base`.
inline constexpr uint32_t hlsq_aperture_register(uint32_t base, uint32_t reg) {
  return reg::gpu::kHlsqDbgAhbReadAperture + (reg - base / 4);
}

// Whether a cluster row is read on the chip (the a660-only FE row) and the id it is read under (PS as VPC_PS on the a650 family).
bool cluster_read_on(const ChipEntry& chip, const snapshot::Cluster& cluster);
snapshot::ClusterId cluster_read_id(const ChipEntry& chip, const snapshot::Cluster& cluster);
// The dwords a list of ranges holds.
uint32_t range_words(ArrayView<const snapshot::Range> ranges);

// Direct (CPU) reads of 6.4. `out` must hold exactly range_words() (or the bank size); false otherwise, touching no register. Each leaves the
// aperture / select register as it found it.
[[nodiscard]] bool read_cluster_direct(adreno_gmu::AdrenoGmuRegisterMap& map, const ChipEntry& chip, const snapshot::Cluster& cluster,
                                       uint32_t context, ArrayView<uint32_t> out);
[[nodiscard]] bool read_dbgahb_direct(adreno_gmu::AdrenoGmuRegisterMap& map, const snapshot::DbgAhbCluster& cluster, uint32_t context,
                                      ArrayView<uint32_t> out);
[[nodiscard]] bool read_hlsq_direct(adreno_gmu::AdrenoGmuRegisterMap& map, const snapshot::HlsqRegisters& list, ArrayView<uint32_t> out);
[[nodiscard]] bool read_shader_bank_direct(adreno_gmu::AdrenoGmuRegisterMap& map, const snapshot::ShaderBlock& block, uint32_t bank,
                                           ArrayView<uint32_t> out);
// A plain list (RB_SUB_BLOCK_SEL_CNTL_CD = `select` first when `with_select`).
[[nodiscard]] bool read_list_direct(adreno_gmu::AdrenoGmuRegisterMap& map, ArrayView<const snapshot::Range> ranges, bool with_select,
                                    uint32_t select, ArrayView<uint32_t> out);

// The indexed CP debug pairs (write the index 0 to ADDR, read DATA repeatedly).
enum class CpIndexedPort : uint8_t { SqeStat, DrawState, UcodeDbg, Roq, MemPool };
inline constexpr uint32_t kCpIndexedPorts = 5;
inline constexpr uint32_t kCpDrawStateWords = 0x100;
const char* cp_indexed_port_name(CpIndexedPort port);
// The words the port holds (the ROQ size is read from CP_ROQ_THRESHOLDS_2).
uint32_t cp_indexed_words(adreno_gmu::AdrenoGmuRegisterMap& map, const ChipInfo& chip, CpIndexedPort port);
// Reads the whole port into `out` (at least cp_indexed_words()); `*words` gets the count. The memory pool is frozen around the read (6.4).
[[nodiscard]] bool read_cp_indexed(adreno_gmu::AdrenoGmuRegisterMap& map, const ChipInfo& chip, CpIndexedPort port, ArrayView<uint32_t> out,
                                   uint32_t* words);

// ------------------------------------------------------------------------------------------------------------------ 6.6 debug bus

// One debug controller: its register space and the dword offsets of the registers used (GX: the 0x00600 block of the GPU space; CX: the
// `cx_dbgc` region from 0).
struct DebugBusController {
  driver::IRegisterSpace* space = nullptr;
  uint32_t sel[4]{}, cntlt = 0, cntlm = 0, ivtl[4]{}, maskl[4]{}, bytel0 = 0, bytel1 = 0, trace_buf1 = 0, trace_buf2 = 0;
};
DebugBusController gx_debug_bus(driver::IRegisterSpace& gpu);
DebugBusController cx_debug_bus(driver::IRegisterSpace& cx_dbgc);
inline constexpr uint32_t kDbgbusSegt = 0xfu << 28, kDbgbusEnable = 0xfu << 24;
inline constexpr uint32_t kDbgbusBytel0 = 0x76543210, kDbgbusBytel1 = 0xfedcba98;
inline constexpr uint64_t kDebugBusSettleUs = 1;
inline constexpr uint32_t kDebugBusEntryWords = 2;
// Step 1: CNTLT, CNTLM, IVTL_0..3, BYTEL_0/1, MASKL_0..3.
void program_debug_bus(const DebugBusController& controller);
// Step 2 for `count` indices of `block`: `out` holds 2 * count words (TRACE_BUF2, TRACE_BUF1 per entry).
[[nodiscard]] bool read_debug_bus(const DebugBusController& controller, uint8_t block, uint32_t count, driver::ITimeSource& time,
                                  ArrayView<uint32_t> out);
// The GX blocks the chip reads: a6xx_debugbus_blocks, the VBIF/GBIF block 0x3 on GBIF parts, a650_debugbus_blocks on the a650 family. Returns
// the count written (at most out.size()).
inline constexpr uint32_t kMaxGxDebugBusBlocks = 64;
uint32_t gx_debug_bus_blocks(const ChipEntry& chip, ArrayView<snapshot::DebugBusEntry> out);

// Step 4: the A630 VBIF test bus (16 entries for each of the two AXI arbiters, 18 for each of the five XIN AXI ports on TEST_BUS2, 12 for each
// of the four XIN cores on TEST_BUS1), VBIF_CLKON restored.
inline constexpr uint32_t kVbifTestBusWords = 2 * 16 + 5 * 18 + 4 * 12;
[[nodiscard]] bool read_vbif_test_bus(driver::IRegisterSpace& gpu, ArrayView<uint32_t> out);

// ------------------------------------------------------------------------------------------------------------------ the snapshot

enum class SectionKind : uint8_t {
  Registers,      // a plain list: `index` names it (PlainList), one section per range
  Cluster,        // `index` = row of snapshot::kClusters, `context`; one section per range
  DbgAhb,         // `index` = row of snapshot::kDbgAhbClusters, `context`
  Hlsq,           // `index` = row of snapshot::kHlsqRegisters
  Shader,         // `index` = row of snapshot::kShaderBlocks, `context` = bank
  CpIndexed,      // `index` = CpIndexedPort
  DebugBus,       // `index` = block id (GX DBGC)
  CxDebugBus,     // `index` = block id (CX DBGC)
  VbifTestBus,
  Gmu,            // GMU-space lists (`index` = PlainList)
  Rscc,
};
enum class PlainList : uint8_t { A6xx, A660, RbRac, RbRbp, Ahb, Vbif, Gbif, GmuCx, GmuGx, GmuGpucc, A621Gpucc, A623Gpucc, GmuRscc };
const char* section_kind_name(SectionKind kind);

struct SnapshotSection {
  SectionKind kind = SectionKind::Registers;
  uint8_t context = 0;
  uint16_t index = 0;
  uint32_t first_register = 0;   // for register ranges; 0 for blocks
  uint32_t words = 0;
  uint64_t offset = 0;           // into the word store
};

class AdrenoA6xxSnapshot {
 public:
  explicit AdrenoA6xxSnapshot(allocators::IAllocator& allocator) : allocator_(allocator), sections_(allocator), words_(allocator) {}
  void clear() {
    sections_.clear();
    words_.clear();
  }
  ArrayView<const SnapshotSection> sections() const { return sections_.view(); }
  uint64_t total_words() const { return words_.count(); }
  // The words of one section (empty for a section that is not this snapshot's).
  ArrayView<const uint32_t> words(const SnapshotSection& section) const;
  // The section with these keys, or nullptr.
  const SnapshotSection* find(SectionKind kind, uint16_t index, uint8_t context = 0, uint32_t first_register = 0) const;
  // Adds a section of `words` words and gives its writable storage. False: out of memory (nothing added).
  [[nodiscard]] bool add(SectionKind kind, uint16_t index, uint8_t context, uint32_t first_register, uint32_t words, ArrayView<uint32_t>* out);
  // Removes the last section (a read that failed after add()).
  void drop_last();
  // The words of a section of this snapshot, writable (empty for any other section).
  ArrayView<uint32_t> writable_words(const SnapshotSection& section);
  allocators::IAllocator& allocator() { return allocator_; }

 private:
  allocators::IAllocator& allocator_;
  List<SnapshotSection> sections_;
  List<uint32_t> words_;
};

struct CaptureInput {
  adreno_gmu::AdrenoGmuRegisterMap* map = nullptr;
  ChipInfo chip;
  adreno_gmu::PowerControl power = adreno_gmu::PowerControl::Gmu;
  driver::ITimeSource* time = nullptr;
  adreno_gmu::AdrenoGmuCrashDumper* dumper = nullptr;   // allocated, or null: the banked reads go directly
  driver::IRegisterSpace* cx_dbgc = nullptr;            // the `cx_dbgc` region, or null
  bool gpu_initialized = false;   // hw_init ran since the last power-up (the dumper refuses otherwise)
  bool after_hang = false;        // the dumper halts the SQE first (CP_SQE_CNTL = 3)
  bool smmu_stalled = false;
};

struct CaptureReport {
  bool gx_off = false;            // GX was off: only the GMU lists were taken
  bool out_of_memory = false;     // a section could not be stored (the capture stopped there)
  bool used_dumper = false;
  adreno_gmu::AdrenoGmuCrashDumper::Status dumper = adreno_gmu::AdrenoGmuCrashDumper::Status::Ok;   // the first refusal or failure
  uint32_t dumper_runs = 0;
  uint32_t sections = 0;
  bool ok() const { return !gx_off && !out_of_memory; }
};

// The whole capture (6.4-6.6). The snapshot is cleared first.
[[nodiscard]] CaptureReport capture_state(const CaptureInput& input, AdrenoA6xxSnapshot& snapshot);

}  // namespace hardware::adreno_a6xx
