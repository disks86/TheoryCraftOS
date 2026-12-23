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

// The image scan of docs/Hardware/AMD/AtomBios.md section 19: every command table of an image decoded with the encoding of 8.5 and
// counted, never executed (bytecode is data, so this needs no GPU). The counts answer the "no public source" questions of section 19:
// whether shipped tables use REPEAT/BEEP/SAVE_REG/RESTORE_REG, SET_PCI_PORT/SET_SYSIO_PORT, the PLL and MC operand spaces, CTB_DS, and
// which table revisions an image carries; plus the data-table facts section 19 asks for (firmware_info 3.5 bytes 0x08/0x0C,
// SupportedDevicesInfo sizes).
//
// The decode follows control flow from the first instruction (+6): fall-through, every JUMP target, every SWITCH case target. A path ends
// at EOT, at an opcode with no defined length (invalid, REPEAT, BEEP, SAVE_REG, RESTORE_REG: their operands are unknown, 8.5.6), at an
// instruction or target outside the table's declared size, or at a malformed SWITCH case list. Each instruction is counted once, however
// many paths reach it. Bytes no path reaches (data placed after EOT, padding) are not decoded.
//
// The scanner keeps its work list inside itself (about 136 KB): keep it in static storage or allocate it, not on a small stack. It is not
// thread-safe; use one per thread.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomImage.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomMasterTables.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomOpcodes.hpp"

namespace hardware::amd_atom {

// Why a decode path ended. A path that falls into an instruction another path decoded merges with it and records nothing.
enum class AtomScanStop : uint8_t {
  Eot,              // END_OF_TABLE
  InvalidOpcode,    // opcode 0 or 127-255
  UndefinedOpcode,  // REPEAT, BEEP, SAVE_REG, RESTORE_REG: no defined operands, so the length is unknown
  OutsideTable,     // an instruction runs past the declared size (or the image)
  JumpOutside,      // a JUMP or SWITCH target outside [+6, declared size)
  BadSwitchCase,    // a case-list byte that is neither 0x63 nor the start of 0x5A5A
};
inline constexpr uint32_t kAtomScanStops = 6;

// The counts over one image (or, through add(), over a set of images).
struct AtomScanCounts {
  uint32_t images = 0;
  uint32_t tables_present = 0, tables_absent = 0, tables_malformed = 0;   // command tables by master entry
  uint64_t instructions = 0;                                              // decoded instructions (with a known length)
  uint64_t opcode[256] = {};                                              // by opcode byte, the length-less ones that end a path too
  // Operand spaces (8.5.2 types: REG, PS, WS, FB, ID, IMM, PLL, MC): sources of every instruction with a source operand, destinations of the
  // grouped opcodes (MOVE..SHR, COMPARE, TEST, MUL32/DIV32).
  uint64_t source_space[bytecode::kOperandTypes] = {};
  uint64_t destination_space[bytecode::kOperandTypes] = {};
  uint64_t stops[kAtomScanStops] = {};                                    // decode paths by how they ended
  uint64_t call_absent_table = 0;                                         // CALL_TABLE of a table the image lacks
  uint64_t call_out_of_range = 0;                                         // CALL_TABLE index at or past the command count
  uint64_t ctb_ds_bytes = 0;                                              // data bytes CTB_DS instructions skip
  uint64_t undecoded_bytes = 0;                                           // table bytes after +6 no path reached
  void add(const AtomScanCounts& other);
  // Shorthands for the section 19 questions.
  uint64_t undefined_opcodes() const {
    return opcode[bytecode::kOpRepeat] + opcode[bytecode::kOpBeep] + opcode[bytecode::kOpSaveReg] + opcode[bytecode::kOpRestoreReg];
  }
  uint64_t pci_or_sysio_selects() const { return opcode[bytecode::kOpSetPciPort] + opcode[bytecode::kOpSetSysioPort]; }
  uint64_t pll_operands() const { return source_space[bytecode::kPll] + destination_space[bytecode::kPll]; }
  uint64_t mc_operands() const { return source_space[bytecode::kMc] + destination_space[bytecode::kMc]; }
};

struct AtomScanTable {
  AtomError error = AtomError::TableMissing;   // the master entry's state (None: present and decoded)
  uint8_t frev = 0, crev = 0;
  uint16_t size = 0;
  uint8_t ws_size = 0, ps_bytes = 0;
  uint32_t instructions = 0;
  uint32_t stops[kAtomScanStops] = {};
  uint32_t first_undefined = 0;   // image offset of the first REPEAT/BEEP/SAVE_REG/RESTORE_REG or invalid opcode reached, 0 when none
  bool uses_pci_or_sysio = false, uses_pll = false, uses_mc = false, uses_ctb_ds = false;
};

struct AtomScanDataTable {
  AtomError error = AtomError::TableMissing;
  uint8_t frev = 0, crev = 0;
  uint16_t size = 0;
};

struct AtomImageScan {
  AtomScanCounts counts;
  AtomScanTable command[command::kCount];
  AtomScanDataTable data[data::kCount];
  bool atomfirmware = false;            // ROM header 2.x
  // firmware_info 3.5 bootup_clk_reserved[2] (bytes 0x08 and 0x0C); has_* false when the image has no 3.5 firmware_info.
  bool has_firmware_info_35 = false;
  uint32_t firmware_info_35_word08 = 0, firmware_info_35_word0c = 0;
};

class AmdAtomScanner {
 public:
  // Decodes every command table of `image` (open) into `scan`. NotOpen for an image that is not open; otherwise None, with the tables the
  // master list names but that are malformed counted and listed, not fatal.
  [[nodiscard]] AtomError scan(const AmdAtomImage& image, AtomImageScan* scan);

 private:
  void scan_table(const AmdAtomImage& image, uint8_t index, const AtomTable& table, AtomImageScan* scan);
  // Queues the instruction at table-relative offset `at` (below 65536), once per table.
  void push(uint32_t at);
  static constexpr uint32_t kMaxTableBytes = 65536;
  uint64_t queued_[kMaxTableBytes / 64] = {};
  uint16_t work_[kMaxTableBytes] = {};
  uint32_t work_count_ = 0;
};

}  // namespace hardware::amd_atom
