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

// The command and data buffers of the PMPEG object, class 0x3174 (docs/Hardware/Nvidia/NV30NV40.md section 13, "MPEG object methods",
// "Command buffer words", "Decoding a picture"):
//   - the object set-up and flush methods, written with MemoryAndFifo's NV04 push-buffer writer;
//   - Nv30MpegStream: the encoder of one picture's macroblocks into command words (macroblock and motion-vector headers with their
//     coordinates, the absolute-scan DATA_SETUP of each batch) and data (IDCT coefficient words or motion-compensation residual blocks),
//     following the procedure of the document step by step;
//   - nv30_mpeg_check_commands: the validator of a command list, which the driver runs on a list before EXEC and which the tests run on
//     every truncated prefix and every bit flip.
//
// The inverse-quantisation and encrypted-block words (IQ_SETUP, IQ_MATRIX, BLOCK_DATA) are known to the validator (their lengths) but are
// never produced: no driver exercises them and their behaviour is unknown (section 19). Dual-prime motion in a field picture is refused:
// the document gives the vector forms of dual prime for frame pictures only.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoPush.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Status.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::nv_nv30 {

// ---- Class 0x3174 methods (section 13) ----
inline constexpr uint32_t kNv30MpegMethodObject = 0x0000;
inline constexpr uint32_t kNv30MpegMethodPitch = 0x0160;
inline constexpr uint32_t kNv30MpegMethodSize = 0x0164;
inline constexpr uint32_t kNv30MpegMethodDmaCmd = 0x0190;
inline constexpr uint32_t kNv30MpegMethodDmaData = 0x01a0;
inline constexpr uint32_t kNv30MpegMethodDmaImage = 0x01b0;
inline constexpr uint32_t kNv30MpegMethodImageY = 0x0200;      // + 8i
inline constexpr uint32_t kNv30MpegMethodImageC = 0x0204;      // + 8i
inline constexpr uint32_t kNv30MpegMethodFormat = 0x0310;
inline constexpr uint32_t kNv30MpegMethodMode = 0x0314;
inline constexpr uint32_t kNv30MpegMethodCmdOffset = 0x0380;
inline constexpr uint32_t kNv30MpegMethodCmdSize = 0x0384;
inline constexpr uint32_t kNv30MpegMethodDataOffset = 0x038c;
inline constexpr uint32_t kNv30MpegMethodDataSize = 0x0390;
inline constexpr uint32_t kNv30MpegMethodExec = 0x0394;
inline constexpr uint32_t kNv30MpegSurfaces = 8;

struct Nv30MpegObjectSetup {
  uint32_t object = 0;          // handle of the 0x3174 object
  uint32_t dma_command = 0;     // a GART DMA object (Mesa)
  uint32_t dma_data = 0;        // a GART DMA object
  uint32_t dma_image = 0;       // a VRAM DMA object
  uint32_t pitch = 0;           // bytes, a multiple of 32 below 0x2000 (Mesa: the width aligned to 64)
  uint32_t width = 0;           // up to 0xffff
  uint32_t height = 0;          // up to 0xffff
  bool idct = true;             // MODE: the data buffer holds DCT coefficients
};
// OBJECT, the three DMA objects, PITCH = pitch | 0x10000, SIZE, FORMAT = 0, MODE (Mesa's order). BadArgument for a value outside the
// fields; OutOfMemory when the push buffer is full (nothing of the group is left in it).
[[nodiscard]] Nv30Status nv30_mpeg_push_setup(nv_memfifo::NvMemFifoPushWriter& push, uint32_t subchannel, const Nv30MpegObjectSetup& setup);
// IMAGE_Y_OFFSET(i) / IMAGE_C_OFFSET(i) of surface i (< 8): the luma and the interleaved CbCr plane in DMA_IMAGE.
[[nodiscard]] Nv30Status nv30_mpeg_push_surface(nv_memfifo::NvMemFifoPushWriter& push, uint32_t subchannel, uint32_t surface, uint32_t luma_offset,
                                                uint32_t chroma_offset);
// CMD_OFFSET, CMD_SIZE, DATA_OFFSET, DATA_SIZE, EXEC = 1 (step 6).
[[nodiscard]] Nv30Status nv30_mpeg_push_execute(nv_memfifo::NvMemFifoPushWriter& push, uint32_t subchannel, uint32_t command_offset,
                                                uint32_t command_bytes, uint32_t data_offset, uint32_t data_bytes);

// ---- Command words (section 13 table) ----
inline constexpr uint32_t kNv30MpegCmdNop = 0x10000000;
inline constexpr uint32_t kNv30MpegCmdSyncInterrupt = 0x70000001;
inline constexpr uint32_t kNv30MpegCmdDataSetupAbsolute = 0x720000c0;   // DATA_SETUP, coefficient coding 3 (absolute raster index)
inline constexpr uint32_t kNv30MpegMbSingleRun = 1u << 16;
inline constexpr uint32_t kNv30MpegMbEvenColumn = 1u << 15;
inline constexpr uint32_t kNv30MpegMbBottomField = 1u << 17;
inline constexpr uint32_t kNv30MpegMbFramePicture = 1u << 19;
inline constexpr uint32_t kNv30MpegMbFieldDct = 1u << 23;
inline constexpr uint32_t kNv30MpegMvTwoVectors = 1u << 16;
inline constexpr uint32_t kNv30MpegMvBottomField = 1u << 17;
inline constexpr uint32_t kNv30MpegMvFramePrediction = 1u << 19;
inline constexpr uint32_t kNv30MpegMvSecond = 1u << 23;
inline constexpr uint32_t kNv30MpegMvHalfMacroblock = 1u << 24;
inline constexpr uint32_t kNv30MpegMvHalfPelY = 1u << 25;
inline constexpr uint32_t kNv30MpegMvHalfPelX = 1u << 26;
inline constexpr uint32_t kNv30MpegMvBackward = 1u << 27;

// One picture being decoded.
struct Nv30MpegPicture {
  uint32_t width = 0;           // luma plane, pixels: 16..2047, a multiple of 16
  uint32_t height = 0;          // luma plane (frame) height: 16..2047, a multiple of 16
  uint32_t surface = 0;         // the target surface (< 8)
  uint32_t past = 0;            // reference of forward vectors
  uint32_t future = 0;          // reference of backward vectors
  bool frame_picture = true;    // false: a field picture
  bool bottom_field = false;    // a field picture of the bottom field
  bool idct = true;             // the data buffer holds coefficients (IDCT) or residuals (MC)
};

enum class Nv30MpegMotion : uint8_t { Frame, Field, DualPrime, Mc16x8 };

struct Nv30MpegVector {
  int32_t x = 0;                // half-pel units, luma
  int32_t y = 0;
  bool bottom = false;          // the vertical field select: predict from the bottom field
};

struct Nv30MpegMacroblock {
  uint32_t mb_x = 0;
  uint32_t mb_y = 0;            // macroblock row of the picture (of the field, in a field picture)
  bool intra = false;
  uint32_t cbp = 0;             // coded block pattern: 0x20 = Y0, 0x10 = Y1, 0x08 = Y2, 0x04 = Y3, 0x02 = Cb, 0x01 = Cr
  bool field_dct = false;
  Nv30MpegMotion motion = Nv30MpegMotion::Frame;
  bool forward = false;
  bool backward = false;
  Nv30MpegVector vectors[2][2];  // [vector][0 forward, 1 backward]
  // The six blocks in the order Y0, Y1, Y2, Y3, Cb, Cr, 64 values each in raster order: DCT coefficients (IDCT) or residuals (MC).
  // Only the coded blocks are read. 384 values.
  ArrayView<const int16_t> blocks;
};
inline constexpr uint32_t kNv30MpegBlockValues = 64;
inline constexpr uint32_t kNv30MpegMacroblockValues = 6 * kNv30MpegBlockValues;

// The encoder. Command words go into `commands`, data into `data` (bytes, little-endian). Each call writes all of its words or none: a
// call that does not fit, or whose arguments break the document's ranges, fails and leaves both buffers as they were.
class Nv30MpegStream {
 public:
  Nv30MpegStream(ArrayView<uint32_t> commands, ByteView data) : commands_(commands), data_(data) {}

  // DATA_SETUP (absolute scan order) with the current data position in words: the start of a batch (step 1).
  [[nodiscard]] bool begin_batch();
  // One macroblock of `picture` (steps 2-5). BadArgument for a picture or macroblock outside the document's ranges (a frame-motion
  // vector in a field picture, 16x8 in a frame picture, dual prime in a field picture, an inter macroblock with no direction, a
  // surface above 7, too few block values); OutOfMemory when either buffer is full.
  [[nodiscard]] Nv30Status macroblock(const Nv30MpegPicture& picture, const Nv30MpegMacroblock& mb);
  // SYNC with its interrupt bit (PMPEG INTR bit 0 when the engine reaches it).
  [[nodiscard]] bool sync();
  // Both buffers start again at 0 (after the engine is done with them, step 6).
  void restart() { command_words_ = 0; data_bytes_ = 0; }

  uint32_t command_bytes() const { return command_words_ * 4; }
  uint32_t data_bytes() const { return data_bytes_; }
  ArrayView<const uint32_t> words() const { return ArrayView<const uint32_t>(commands_.data(), command_words_); }

 private:
  ArrayView<uint32_t> commands_;
  ByteView data_;
  uint32_t command_words_ = 0;
  uint32_t data_bytes_ = 0;
};

// Validation of a command list (the words between CMD_OFFSET and CMD_OFFSET + CMD_SIZE).
enum class Nv30MpegCheckError : uint8_t {
  None,
  ReservedOpcode,     // opcode 0x0, 0x3n above 0x32, 0x7n above 0x72, 0xb, 0xf
  ReservedBits,       // a bit outside the fields of a header or coordinate word
  Truncated,          // a word that needs following words (IQ_MATRIX, SEQUENCE, DATA_SETUP, a header) at the end of the list
  MissingCoords,      // a macroblock or motion-vector header not followed by its coordinates
  StrayCoords,        // coordinates with no header before them
  OutsidePicture,     // coordinates outside the plane, a data position past the data buffer
};
struct Nv30MpegCheckLimits {
  uint32_t width = 0;          // luma pixels
  uint32_t height = 0;
  uint32_t data_words = 0;     // the data buffer's length in words
};
struct Nv30MpegCheck {
  Nv30MpegCheckError error = Nv30MpegCheckError::None;
  uint32_t word = 0;           // index of the word that broke the rule
  uint32_t macroblock_headers = 0;
  uint32_t vector_headers = 0;
};
// Walks the list. True when every word follows the rules above.
[[nodiscard]] bool nv30_mpeg_check_commands(ArrayView<const uint32_t> words, const Nv30MpegCheckLimits& limits, Nv30MpegCheck* out);

}  // namespace hardware::nv_nv30
