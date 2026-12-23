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

// The driver's macro library for the Turing macro engine (docs/Hardware/Nvidia/TuringAndLater.md 11.9) and the push-buffer builders that
// upload it (11.2 step 2) and call it: SET_PRIV_REG through FECS (11.10), indirect and multi-draws (11.7, with and without a draw count
// read from memory) and indirect compute dispatch (11.6 step 6).
//
// The macros are assembled at run time with the unit's encoder (NvTuringMme.hpp) into one program, uploaded at instruction word 0, and
// every one passes nv_turing_mme_check. They use only the documented operations (no EXTENDED other than the DMA FIFO barrier, no DREAD
// or DWRITE), so the same code runs from Turing to Blackwell.
//
// Methods the Commands companion does not list but 11.9 names with their offsets: LOAD_MME_INSTRUCTION_RAM 0x0118 and CALL_MME_DATA(j)
// 0x3804 + 8j. MME_DMA_READ_FIFOED is named by 11.9 without an offset (the companion folds it into the MME_DMA_READ row); its offset
// 0x0560 is taken from the class header clc597.h and recorded in the status file.
//
// Decisions where 11.9 is silent (status file): the data of an MME_DMA_READ_FIFOED request issued before CALL_MME_MACRO reaches the
// macro after the call's own parameters, and two requests deliver their words in the order they were issued; the macros read every
// inline parameter before the EXTENDED barrier. The DMA FIFO holds 4 KiB (1024 words) once SET_MME_DATA_FIFO_CONFIG = SIZE_4KB is sent
// (Turing to Hopper); a call never asks for more than kNvTuringMacroFifoWords words. BLACKWELL_A/B have no SET_MME_DATA_FIFO_CONFIG and
// their FIFO size is not published, so the builders that read memory through the FIFO refuse the Blackwell 3D classes.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoPush.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringMme.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::nv_turing {

// Method offsets of 11.9 the Commands companion does not carry (see above).
inline constexpr uint32_t kNvTuringLoadMmeInstructionRam = 0x0118;
inline constexpr uint32_t kNvTuringCallMmeData = 0x3804;            // + 8 * macro
inline constexpr uint32_t kNvTuringMmeDmaReadFifoed = 0x0560;
// SET_MME_SHADOW_SCRATCH(i) as a STATE address: (0x3400 + 4 i) / 4.
inline constexpr uint32_t kNvTuringScratchState = 0x3400 / 4;

// The macros of the library; the value is the macro number used with CALL_MME_MACRO(j).
enum class NvTuringMacro : uint8_t { SetPrivReg = 0, DrawIndirect = 1, DrawIndexedIndirect = 2, DispatchIndirect = 3 };
inline constexpr uint32_t kNvTuringMacroCount = 4;
// Words of FIFOed memory data one call may ask for (the 4 KiB FIFO, less room for the call's inline parameters).
inline constexpr uint32_t kNvTuringMacroFifoWords = 1024 - 8;

// The assembled library for one 3D class.
class NvTuringMacroLibrary {
 public:
  static constexpr uint32_t kCapacityWords = 768;

  // Assembles every macro and checks the result with nv_turing_mme_check. False for a class that is not a Turing-or-later 3D class (or
  // if the program would not fit, which a test rules out).
  [[nodiscard]] bool build(uint16_t threed_class);
  [[nodiscard]] bool built() const { return used_ != 0; }
  uint16_t threed_class() const { return class_; }
  ArrayView<const uint32_t> words() const { return ArrayView<const uint32_t>(words_, used_); }
  // Start of a macro in instruction RAM, in 32-bit words (what LOAD_MME_START_ADDRESS_RAM takes).
  uint32_t start_word(NvTuringMacro macro) const { return start_[static_cast<uint32_t>(macro)]; }
  uint32_t start_instruction(NvTuringMacro macro) const { return start_word(macro) / kMmeWordsPerInst; }

 private:
  uint32_t words_[kCapacityWords] = {};
  uint32_t used_ = 0;
  uint32_t start_[kNvTuringMacroCount] = {};
  uint16_t class_ = 0;
};

// 11.2 step 2 on the 3D subchannel: for each macro m LOAD_MME_START_ADDRESS_RAM_POINTER = m, LOAD_MME_START_ADDRESS_RAM = its start;
// then LOAD_MME_INSTRUCTION_RAM_POINTER = 0 and the whole program with LOAD_MME_INSTRUCTION_RAM (non-incrementing); on Turing to Hopper
// SET_MME_DATA_FIFO_CONFIG = SIZE_4KB. `library` must have been built for `threed_class`.
[[nodiscard]] bool nv_turing_upload_macros(nv_memfifo::NvMemFifoPushWriter& push, uint16_t threed_class, const NvTuringMacroLibrary& library);

// CALL_MME_MACRO(macro) with the first parameter and CALL_MME_DATA(macro) with the rest, as one one-increment sequence. `params` holds
// 1 to 64 words.
[[nodiscard]] bool nv_turing_call_macro(nv_memfifo::NvMemFifoPushWriter& push, uint16_t threed_class, NvTuringMacro macro,
                                        ArrayView<const uint32_t> params);

// 11.10 through the SetPrivReg macro: WAIT_FOR_IDLE, SET_MME_SHADOW_SCRATCH(0) = 0, (1) = value, (2) = mask, SET_FALCON04 = register,
// then spin (STATE scratch 0, NO_OPERATION) until FECS has written 1 to scratch 0. `reg` is a 4-byte aligned BAR0 offset below 16 MiB.
// The FECS firmware does `reg = (reg & ~mask) | (value & mask)`; it needs FECS support for the method (GSP-RM provides it).
[[nodiscard]] bool nv_turing_set_priv_reg(nv_memfifo::NvMemFifoPushWriter& push, uint16_t threed_class, uint32_t reg, uint32_t value,
                                          uint32_t mask);

// An indirect draw or multi-draw (11.7). The records are VkDrawIndirectCommand {vertex count, instance count, first vertex, first
// instance} or, indexed, VkDrawIndexedIndirectCommand {index count, instance count, first index, vertex offset, first instance}, `stride`
// bytes apart. With `count_address` set the number of draws is min(the 32-bit word there, `max_draws`); otherwise `max_draws`. Each draw
// whose count or instance count is zero is skipped, as nv_turing_draw does; every other one emits what nv_turing_draw emits for the
// same values (the base vertex and instance, SET_DRAW_CONTROL_A/B and the begin/end pair). The records are read with MME DMA: the
// caller makes earlier writes visible first (kNvTuringBarrierMacroReadsMemory). Draws are split into calls of at most
// kNvTuringMacroFifoWords FIFOed words.
struct NvTuringIndirectDraw {
  bool indexed = false;
  uint32_t topology = 0;          // SET_DRAW_CONTROL_A TOPOLOGY
  uint64_t buffer = 0;            // the first record, 4-byte aligned, below 2^40
  uint32_t stride = 0;            // a multiple of 4, at least the record size (16 or 20 bytes)
  uint32_t max_draws = 0;         // 0: nothing is appended
  uint64_t count_address = 0;     // 0: no count buffer; else 4-byte aligned, below 2^40
};
[[nodiscard]] bool nv_turing_draw_indirect(nv_memfifo::NvMemFifoPushWriter& push, uint16_t threed_class, const NvTuringIndirectDraw& draw);

// An indirect dispatch (11.6 step 6) followed by the launch: on the 3D subchannel SET_RENDER_ENABLE_OVERRIDE = ALWAYS_RENDER, the three
// group counts at `indirect` read through the DMA FIFO by the DispatchIndirect macro, which writes them into the QMD's grid fields with
// one-word semaphore releases (width as is, height and depth cut to their 16-bit fields), SET_RENDER_ENABLE_OVERRIDE =
// USE_RENDER_ENABLE and WAIT_FOR_IDLE; then on the compute subchannel INVALIDATE_SKED_CACHES and nv_turing_compute_launch. The QMD was
// built for `compute_class` with nv_turing_build_qmd (its grid fields are overwritten), 256-byte aligned below 2^40; `indirect` is
// 4-byte aligned below 2^40.
[[nodiscard]] bool nv_turing_dispatch_indirect(nv_memfifo::NvMemFifoPushWriter& push, uint16_t threed_class, uint16_t compute_class,
                                               uint64_t qmd_address, uint64_t indirect);

}  // namespace hardware::nv_turing
