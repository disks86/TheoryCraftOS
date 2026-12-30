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

// Motion estimation (VME) on the render engine, the first half of AVC encode (docs/Hardware/Intel/Gen7IvyBridgeHaswell.Video.md
// section 7 step 1; the media pipeline of Gen6SandyBridge.Video.md section 4, a "(doc)" dependency; the messages of
// docs/Hardware/Intel/ExecutionUnitIsa.Media.md section 3 and ExecutionUnitIsa.Vme.md through the EuIsa unit):
//
//  - the kernels (IntelGen7VmeKernels): one per picture kind, assembled with the EuIsa unit's KernelBuilder. Ivy Bridge and Bay Trail
//    send the Gen7 intra message (I pictures) or the mixed intra-and-inter message (P pictures) to SFID 8, the descriptor taken from the
//    CURBE because its look-up index follows the QP (Media 3.1). Haswell sends SIC to the check-and-refinement engine (SFID 13) for the
//    intra check, and for P pictures IME (SFID 8) first. The message registers are filled as Media 3.2 to 3.5 give them: the universal
//    M0 and M1 from the CURBE's templates and the macroblock's inline data, the top neighbour row (32 x 1 media block read at X - 8,
//    Y - 1, DW0 cleared, DW1 masked to its top byte, Haswell SIC byte 5 = 1), the left column (4 x 16 read at X - 4, Y, byte 3 of each
//    row; DW4 0x11111111; Haswell SIC DW7 0x010101 and the top-left chroma pair), on Haswell the chroma neighbours and the cost table
//    and search path of the CURBE. Each kernel writes its macroblock's record (below) with media block writes and ends its thread;
//  - the batch (build_vme_batch): PIPELINE_SELECT media, STATE_BASE_ADDRESS, MEDIA_VFE_STATE with 60 threads and 16 URB entries of
//    59 rows, MEDIA_CURBE_LOAD, MEDIA_INTERFACE_DESCRIPTOR_LOAD of both kernels, MI_BATCH_BUFFER_START into the second-level batch of
//    W x H + 1 entries of 64 bytes (a MEDIA_OBJECT with 10 inline dwords per macroblock, then MI_BATCH_BUFFER_END), the binding table
//    of Gen6.Video 5.1 (0 the source as a VME surface, 1 the list-0 reference, 3 the record buffer, 4 the source as a media surface),
//    the interface descriptors, the CURBE and on Ivy Bridge / Bay Trail the VME state of Media 3.1 (8 entries of 32 dwords);
//  - the records (Video 7 step 1): 16 bytes per macroblock for an I picture, 160 for a P picture (128 bytes of motion vectors, then
//    32 bytes of mode, cost and reference data), contiguous in raster order, and their conversion into the PAK objects of
//    IntelGen7Mfc (vme_macroblock), with the intra / inter choice of avc_pak_choose_intra.
//
// The records are this unit's own layout (the document gives their sizes and parts, the kernels that write them are this unit's):
//   intra, 4 dwords: the response's DW0 (macroblock type and mode bits), then its DW4 to DW6 (the intra prediction modes);
//   inter, the 32 vector pairs of the response's registers 1 to 4, then 8 dwords: [0] the inter mode dword (DW0 of the mixed or IME
//   response), [1] its DW6 (the sub-macroblock shape in byte 1, the prediction directions in byte 2), [2] the best intra distortion
//   (bits 15:0), [3] the inter distortion (Ivy Bridge: the whole DW2; Haswell: bits 15:0), [4..6] the intra modes, [7] the intra mode
//   dword (the mixed response's DW0 again; Haswell: the SIC response's DW0).
//
// Every builder checks its whole request before it writes.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Mfc.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Platform.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/Optional.hpp"

namespace hardware::intel_gen7 {

namespace vme {
// Video 7 step 1.
inline constexpr uint32_t kThreads = 60;
inline constexpr uint32_t kUrbEntries = 16;
inline constexpr uint32_t kUrbEntryRegisters = 59;           // the driver writes the field as size - 1 (Gen6.Video 5.1)
inline constexpr uint32_t kObjectBytes = 64;                 // one second-level entry
inline constexpr uint32_t kObjectDwords = kObjectBytes / 4;
inline constexpr uint32_t kObjectHeaderDwords = 6;           // MEDIA_OBJECT DW0 to DW5
inline constexpr uint32_t kInlineDwords = kObjectDwords - kObjectHeaderDwords;
inline constexpr uint32_t kIntraRecordBytes = 16;
inline constexpr uint32_t kInterRecordBytes = 160;
inline constexpr uint32_t kInterVectorBytes = 128;
inline constexpr uint32_t kRecordVectors = 32;               // 16 X, Y pairs per list
// The CURBE: 6 registers (r1 to r6 of every thread), loaded once per picture.
inline constexpr uint32_t kCurbeRegisters = 6;
inline constexpr uint32_t kCurbeBytes = kCurbeRegisters * 32;
inline constexpr uint32_t kVfeCurbeField = 8;                 // the MEDIA_VFE_STATE allocation: room under either reading of the field
// The binding table (Gen6.Video 5.1's numbering).
inline constexpr uint32_t kBtiSource = 0, kBtiReference0 = 1, kBtiReference1 = 2, kBtiOutput = 3, kBtiMedia = 4;
inline constexpr uint32_t kBindingEntries = 5;
// The state buffer: surface state in the first 4 KiB, dynamic state (descriptors, CURBE, VME state) in the second.
inline constexpr uint32_t kStateBytes = 8192;
inline constexpr uint32_t kSurfaceRegion = 0, kDynamicRegion = 4096;
inline constexpr uint32_t kBindingTableOffset = 0;            // from the surface base
inline constexpr uint32_t kSurfaceStateOffset = 64;           // + 32 x binding index
inline constexpr uint32_t kDescriptorOffset = 0;              // from the dynamic base: one per kernel, 32 bytes each
inline constexpr uint32_t kCurbeOffset = 64;
inline constexpr uint32_t kVmeStateOffset = 512;              // Ivy Bridge / Bay Trail: 8 entries x 128 bytes
inline constexpr uint32_t kVmeStateEntries = 8, kVmeStateEntryDwords = 32;
// Media 3.3 / 3.4 values.
inline constexpr uint32_t kWindowWidth = 48, kWindowHeight = 40;
inline constexpr uint32_t kSearchQuarterPel = 0x3000;          // M0 DW3 sub-pixel mode
inline constexpr uint32_t kM1Adaptive = 0x2;                   // M1 DW0
inline constexpr uint32_t kM1MaxVectors = 0x20;                // M1 DW1 byte 4
inline constexpr uint32_t kM1SearchLengths = 0x30003030;       // M1 DW2 (P kernels)
inline constexpr uint32_t kNeighbourModes = 0x11111111;        // the left register's DW4
inline constexpr uint32_t kIntraModePenalty = 0x010101;        // Haswell SIC left register DW7
inline constexpr uint8_t kAvailLeft = 0x60, kAvailTop = 0x10, kAvailTopRight = 0x08, kAvailTopLeft = 0x04, kSliceEdgeMask = 0xE0;
inline constexpr uint8_t kPartitionNo8x8 = 0x2;                // M1 byte 28 without the 8x8 transform
inline constexpr uint32_t kSearchPathBytes = 56;
// The mode and vector costs (Gen6.Video 5.1's values; the Gen7 per-QP tables are not in the document, status file gap).
inline constexpr uint32_t kModeCost16 = 0x4A4A, kModeCostDword = 0x4A4A4A4A, kMvCostLow = 0x21110100, kMvCostHigh = 0x61514131;
}  // namespace vme

enum class VmeKernel : uint8_t { Intra = 0, Inter = 1 };
inline constexpr uint32_t kVmeKernelCount = 2;

// Both kernels of a chip, assembled once and laid out 64-byte aligned in one binary (the instruction heap).
class IntelGen7VmeKernels {
 public:
  explicit IntelGen7VmeKernels(allocators::IAllocator& allocator) : allocator_(allocator), binary_(allocator) {}
  // False when the EuIsa unit refuses a kernel (the reason in status()) or memory ran out.
  [[nodiscard]] bool build(const Gen7Variant& variant);
  bool ready() const { return ready_; }
  ConstByteView binary() const { return binary_.view(); }
  uint32_t offset(VmeKernel k) const { return offsets_[static_cast<uint32_t>(k)]; }
  uint32_t size(VmeKernel k) const { return sizes_[static_cast<uint32_t>(k)]; }
  // Where a refusal came from: the kernel and the assembler status (intel_eu::AssembleStatus; 0x100 + the step for an
  // instruction the EuIsa unit refused; 0xFF when memory ran out).
  uint32_t failed_kernel() const { return failed_kernel_; }
  uint32_t status() const { return status_; }

 private:
  allocators::IAllocator& allocator_;
  ByteBuffer binary_;
  uint32_t offsets_[kVmeKernelCount] = {};
  uint32_t sizes_[kVmeKernelCount] = {};
  uint32_t failed_kernel_ = 0, status_ = 0;
  bool ready_ = false;
};

// The neighbour availability byte of a macroblock (Media 3.4 byte 29) in a picture of `width_mbs` columns whose slice begins at
// `slice_first_mb`: left, top, top-right and top-left as the picture has them; the left pair cleared on the slice's first macroblock,
// the top ones (AND 0xE0) on the macroblocks whose upper neighbour row lies before the slice.
uint8_t vme_neighbour_flags(uint32_t mb_x, uint32_t mb_y, uint32_t width_mbs, uint32_t slice_first_mb);

// The reference window origin of a macroblock, relative to it (Media 3.3): (-16, -12) for the 48 x 40 window, moved so that the window
// stays inside the picture where the picture is large enough. `x` in the low word, `y` in the high word (signed words).
uint32_t vme_window_origin(uint32_t mb_x, uint32_t mb_y, uint32_t width_mbs, uint32_t height_mbs);

// The search path of Media 3.4 (56 bytes, one step per byte: X in bits 3:0, Y in bits 7:4, two's complement): a square spiral round the
// start, 1, 1, 2, 2, ... 7, 7 steps.
void vme_search_path(uint8_t (&path)[vme::kSearchPathBytes]);

struct VmePicture {
  uint32_t width_mbs = 0, height_mbs = 0;
  bool inter = false;                // a P picture: list 0 reference 0 is searched
  bool transform_8x8 = false;
  uint32_t qp = 26;                  // 0 .. 51
  ArrayView<const uint32_t> slice_first_mb;   // the first macroblock of every slice, ascending, the first 0 (empty: one slice)
};

struct VmeJob {
  VmePicture picture;
  uint32_t source_layout_pitch = 0;  // the NV12 source and reference: Y-tiled, these dimensions
  uint32_t chroma_row = 0, surface_rows = 0;   // the CbCr plane's first row and the surface's rows (luma + chroma)
  uint32_t width = 0, height = 0;    // pixels (width_mbs x 16 x height_mbs x 16)
  uint32_t source = 0, reference = 0;   // PPGTT addresses (reference: P pictures)
  uint32_t output = 0;               // the record buffer, 4 KiB aligned, vme_output_bytes()
  uint32_t state = 0;                // the state buffer (vme::kStateBytes), 4 KiB aligned
  uint32_t kernels = 0;              // the instruction base (IntelGen7VmeKernels::binary()), 4 KiB aligned
  uint32_t kernels_bytes = 0;
  uint32_t kernel_offset[kVmeKernelCount] = {};
  uint32_t objects = 0;              // the second-level batch, 64-byte aligned
  uint32_t tlb_scratch_ggtt = 0;     // the PIPE_CONTROL target of the flushes (IntelGen7StateEmitter)
  uint8_t mocs = 0;
};

[[nodiscard]] bool vme_job_ok(const Gen7Variant& variant, const VmeJob& job);
uint64_t vme_output_bytes(const VmePicture& p);
uint64_t vme_object_bytes(const VmePicture& p);   // (W x H + 1) x 64
inline constexpr uint32_t kVmeBatchMaxDwords = 256;

// The VME state of Ivy Bridge / Bay Trail (Media 3.1): 8 entries of 32 dwords, the search path in DW0 to DW13 of each, the four cost sets
// in DW14 to DW31.
void vme_state_table(ArrayView<uint32_t> out);   // 256 dwords
// The descriptor a Gen7 kernel takes from the CURBE (intra or mixed, with the QP's look-up index). Empty on Haswell.
[[nodiscard]] Optional<uint32_t> vme_gen7_descriptor(const Gen7Variant& variant, VmeKernel kernel, uint32_t qp);
// The CURBE (kCurbeBytes): r1 the M0 template, r2 the M1 template, r3 the Gen7 descriptors (DW0 intra, DW1 mixed) or the Haswell cost
// table, r4 and r5 the Haswell search path, r6 0.
[[nodiscard]] bool vme_curbe(const Gen7Variant& variant, const VmePicture& p, ByteView out);
// The 10 inline dwords of a macroblock's MEDIA_OBJECT (the kernels' r7 and r8):
//   [0] the window origin (vme_window_origin), [1] the source position X | Y << 16 in pixels, [2] M1 DW7 (byte 28 the partition mask,
//   byte 29 the neighbour flags), [3] X - 8, [4] X - 4, [5] Y - 1, [6] Y, [7] the top chroma row (chroma_row + Y / 2 - 1),
//   [8] the left chroma row (chroma_row + Y / 2), [9] the record's byte offset in its row (bits 15:0) and its row (31:16).
void vme_inline_data(const VmeJob& job, uint32_t mb_x, uint32_t mb_y, uint32_t (&out)[vme::kInlineDwords]);

// The state buffer (`state`, vme::kStateBytes: binding table, surface states, descriptors, CURBE, VME state), the second-level batch
// (`objects`, vme_object_bytes()) and the first-level batch (`batch`, ending with the jump into the objects). BadArgument for an invalid
// job, NoSpace when a buffer is too small; nothing is written either way.
[[nodiscard]] intel_mem::MemStatus build_vme_batch(const Gen7Variant& variant, const VmeJob& job, ByteView state, ArrayView<uint32_t> objects,
                                                   intel_mem::IntelMemCommandWriter& batch);

// The PAK object of macroblock (x, y) from the records (`records`: the whole output buffer). Empty for a record outside the buffer.
[[nodiscard]] Optional<AvcPakMacroblock> vme_macroblock(const Gen7Variant& variant, const VmePicture& p, ConstByteView records, uint32_t mb_x,
                                                        uint32_t mb_y);

}  // namespace hardware::intel_gen7
