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

// The PGRAPH context program (ctxprog) and the initial context image (ctxvals) of the NV50 family (docs/Hardware/Nvidia/NV50Tesla.md
// 8.1 and NV50Tesla.Context.md). One description, the listing of the companion, generated into Nv50CtxprogBlocks.hpp by
// generate_ctxprog.py, is walked twice over an Nv50CtxBuilder:
//
// - program mode encodes the instructions of 8.1 into at most 512 words, with forward branches emitted as placeholders (bits 31:24 =
//   0xff) and patched when their label is reached;
// - values mode writes the initial words (DEF, D and X lines) into a channel's context image.
//
// Both walks track the image position the same way, so the final position (the image size in words, the 0x400-word pad included) is
// known after either; nv50_ctxvals_fill checks that the image it was given is that large.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV50Tesla/Nv50Chip.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::nv_nv50 {

// ctxprog instruction groups (8.1).
inline constexpr uint32_t kCpCtx = 0x00100000, kCpLoadSr = 0x00200000, kCpBra = 0x00400000, kCpWait = 0x00500000,
                          kCpSet = 0x00700000, kCpSetContextPointer = 0x00600006;
inline constexpr uint32_t kCpCtxMaxCount = 15;          // CTX bits 19:16; longer runs load the count into the scratch register first
inline constexpr uint32_t kCpLoadSrMax = (1u << 20) - 1; // LOAD_SR carries 20 bits
inline constexpr uint32_t kCpBraClear = 0x80;           // BRA: branch when the flag is 0
inline constexpr uint32_t kCpFlagOne = 0x80;            // WAIT / SET: the state 1
inline constexpr uint32_t kCpPlaceholder = 0xff000000;  // bits 31:24 of an unpatched forward branch
inline constexpr uint32_t kCpMaxWords = 512;
inline constexpr uint32_t kCtxMmioStart = 0x40;         // word 0x40 (byte 0x100): the MMIO area
inline constexpr uint32_t kCtxPadWords = 0x400;         // the pad after the state (8.1, section 16)

enum class Nv50CtxError : uint8_t {
  None,
  ProgramTooLong,     // more than 512 words
  UnresolvedBranch,   // a branch whose label never came (the description is broken)
  BadOperand,         // a LOAD_SR operand beyond 20 bits, a branch target beyond 511, a register outside PGRAPH
  BadDefine,          // a DEF outside the MMIO run declared last
  ImageTooSmall,      // values mode: the image is smaller than the description
  Unsupported,        // not an NV50-family chipset
};
const char* nv50_ctx_error_name(Nv50CtxError error);

// The walker the generated blocks run on. Public members are what the listing reads and writes by name (Nv50CtxprogBlocks.hpp maps
// them); the methods are its statements.
class Nv50CtxBuilder {
 public:
  enum class Mode : uint8_t { Program, Values };
  static constexpr uint8_t kMaxLabels = 8;
  static constexpr uint8_t kMaxFixups = 16;

  // Program mode writes into `out` (at least 512 words); values mode writes into the image `out` (zeroed by the caller).
  Nv50CtxBuilder(Mode mode, uint16_t chipset, uint32_t unit_mask, bool gddr5, ArrayView<uint32_t> out);

  // Inputs (the companion's `chip`, `units`, NVA3F, NVAAF and the memory type).
  uint32_t chip;
  uint32_t units;
  bool nva3f, nvaaf, gddr5;
  // State.
  uint32_t pos = 0;           // image position in words
  uint32_t base_pos = 0;      // start of transfer area 1, for the trailing save of generate
  uint32_t area_offset = 0;   // current transfer area
  uint32_t area_size = 0;     // its longest strand so far, in 8-word rows

  // Statements.
  void mmio(uint32_t reg, uint32_t count);
  void def(uint32_t reg, uint32_t value);
  void ddata(uint32_t count, uint32_t value);
  void xfer(uint32_t count, uint32_t value);
  void begin_area(uint32_t offset);
  void strand(uint32_t index);
  void prog_set(uint8_t flag, uint8_t state);
  void prog_wait(uint8_t flag, uint8_t state);
  void prog_bra(uint8_t flag, uint8_t state, uint8_t label);
  void prog_label(uint8_t label);
  void prog_out(uint32_t word);
  void prog_lsr(uint32_t value);
  void prog_pos(uint32_t position);

  // After the walk: the first error (None if there was none), the number of program words, and whether a branch is still open.
  [[nodiscard]] Nv50CtxError finish();
  uint32_t words() const { return count_; }

 private:
  void emit(uint32_t word);
  void fail(Nv50CtxError error) {
    if (error_ == Nv50CtxError::None) error_ = error;
  }
  void store(uint32_t index, uint32_t value);

  Mode mode_;
  ArrayView<uint32_t> out_;
  uint32_t count_ = 0;
  uint32_t mmio_reg_ = 0, mmio_base_ = 0, mmio_count_ = 0;   // the MMIO run declared last
  int16_t labels_[kMaxLabels];
  struct Fixup {
    uint16_t word;
    uint8_t label;
  };
  Fixup fixups_[kMaxFixups] = {};
  uint8_t fixup_count_ = 0;
  Nv50CtxError error_ = Nv50CtxError::None;
};

struct Nv50Ctxprog {
  uint32_t words[kCpMaxWords] = {};
  uint32_t count = 0;         // program words
  uint32_t image_words = 0;   // context image size in words (bytes = 4 x this)
};

// Generates the program for `chip` with unit mask `unit_mask` (0x1540) and memory type `gddr5` (0x100714 & 7 == 4, 5.5). On success the
// program passes nv50_ctxprog_valid.
[[nodiscard]] Nv50CtxError nv50_ctxprog_generate(const Nv50Chip& chip, uint32_t unit_mask, bool gddr5, Nv50Ctxprog* out);

// Fills a new channel's context image with its initial values. `image` must hold at least the image size nv50_ctxprog_generate
// reported; it is zeroed first, so only the non-zero words are written.
[[nodiscard]] Nv50CtxError nv50_ctxvals_fill(const Nv50Chip& chip, uint32_t unit_mask, bool gddr5, ArrayView<uint32_t> image,
                                             uint32_t* image_words);

}  // namespace hardware::nv_nv50
