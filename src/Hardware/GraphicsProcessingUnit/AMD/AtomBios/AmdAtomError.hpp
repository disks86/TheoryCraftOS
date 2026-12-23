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

// The one error enumeration of the AtomBios unit (docs/Hardware/AMD/AtomBios.md): image validation and parsing, the interpreter, and the
// protocols built on them. Every fallible call of the unit returns it (or a struct carrying it) and is [[nodiscard]].
#pragma once
#include <stdint.h>

namespace hardware::amd_atom {

enum class AtomError : uint8_t {
  None,
  // The image (AtomBios.md 7.2, 7.3, 8.1-8.4)
  TooShort,              // fewer than 0x49 bytes
  NoRomSignature,        // bytes 0-1 are not 0x55 0xAA
  NoRomHeader,           // the u16 at 0x48 is 0, or header + 8 is outside the image
  NoAtomSignature,       // header + 4 is neither "ATOM" nor "MOTA"
  NoAtiSignature,        // the ten characters at 0x30 are not " 761295520"
  BadMasterTable,        // a master table offset or its declared size leaves the image
  TableMissing,          // the master entry of the table asked for is 0 (or beyond the master table)
  TableMalformed,        // the table's header or declared size leaves the image, or is too small to be a table
  // The interpreter (AtomBios.md 8.5, 8.6)
  NotOpen,               // the interpreter or the image was not set up
  BadRead,               // an instruction or an ID operand reads outside the image
  InvalidOpcode,         // opcode 0 or 127-255 (8.5.6: an error, unlike Linux)
  NotImplemented,        // REPEAT, BEEP, SAVE_REG, RESTORE_REG (8.5.6: the vendor parser fails these)
  BadSwitchCase,         // a SWITCH case list byte that is neither 0x63 nor the start of 0x5A5A
  PsOutOfRange,          // a PS index at or beyond the parameter space in dwords
  WsOutOfRange,          // a WS index whose dword does not lie inside the declared workspace
  FbOutOfRange,          // an FB access whose dword does not lie inside the FB scratch
  BadDestination,        // an instruction names ID or IMM as its destination
  TooDeep,               // CALL_TABLE nested more than 32 deep
  Stuck,                 // the loop watchdog: the same jump target taken for longer than the timeout
  TooManyOperations,     // the operation budget of one top-level execution ran out
  CalledTableFailed,     // a table called with CALL_TABLE failed
  OutOfMemory,
  // Protocols built on the interpreter (AtomBios.md 7.4-7.6, 12, 15)
  NoClocks,              // ASIC_Init: the firmware info has no default engine or memory clock
  BadRevision,           // a table has a format or content revision the protocol does not handle
  BadArgument,
  // Fetching the image (AtomBios.md 7.1)
  NoImage,               // no source gave an image (or a source had none for this GPU)
  Timeout,               // a bounded register poll ran out (the RV730 SPLL wait of 7.1.3)
  // Channel transactions through command tables (AtomBios.md 12.6, 12.7)
  I2cFailed,             // ProcessI2cChannelTransaction did not report HW_ASSISTED_I2C_STATUS_SUCCESS
  ScratchTooSmall,       // the FB scratch cannot hold the request and reply areas of a transaction
  // DisplayPort (AtomBios.md 12.8)
  AuxFailed,             // a DPCD access was not acknowledged (NACK, DEFER past the retries, a short reply, an AUX error)
  LinkTrainingFailed,    // clock recovery or channel equalization did not succeed
  NoLinkConfig,          // no link rate and lane count carries the mode
};

constexpr const char* atom_error_name(AtomError error) {
  switch (error) {
    case AtomError::None: return "ok";
    case AtomError::TooShort: return "image shorter than 0x49 bytes";
    case AtomError::NoRomSignature: return "no 55 AA option ROM signature";
    case AtomError::NoRomHeader: return "no ATOM ROM header";
    case AtomError::NoAtomSignature: return "no ATOM signature";
    case AtomError::NoAtiSignature: return "no ATI signature";
    case AtomError::BadMasterTable: return "master table outside the image";
    case AtomError::TableMissing: return "table not present";
    case AtomError::TableMalformed: return "table outside the image";
    case AtomError::NotOpen: return "not set up";
    case AtomError::BadRead: return "read outside the image";
    case AtomError::InvalidOpcode: return "invalid opcode";
    case AtomError::NotImplemented: return "opcode without defined behaviour";
    case AtomError::BadSwitchCase: return "bad SWITCH case";
    case AtomError::PsOutOfRange: return "parameter space index out of range";
    case AtomError::WsOutOfRange: return "workspace index out of range";
    case AtomError::FbOutOfRange: return "FB scratch access out of range";
    case AtomError::BadDestination: return "invalid destination operand";
    case AtomError::TooDeep: return "tables nested too deep";
    case AtomError::Stuck: return "stuck in a loop";
    case AtomError::TooManyOperations: return "operation budget exhausted";
    case AtomError::CalledTableFailed: return "called table failed";
    case AtomError::OutOfMemory: return "out of memory";
    case AtomError::NoClocks: return "no default clocks";
    case AtomError::BadRevision: return "unsupported table revision";
    case AtomError::BadArgument: return "bad argument";
    case AtomError::NoImage: return "no image";
    case AtomError::Timeout: return "timed out";
    case AtomError::I2cFailed: return "I2C transaction failed";
    case AtomError::ScratchTooSmall: return "FB scratch too small for the transaction";
    case AtomError::AuxFailed: return "DP AUX access failed";
    case AtomError::LinkTrainingFailed: return "DP link training failed";
    case AtomError::NoLinkConfig: return "no DP link configuration carries the mode";
  }
  return "unknown";
}

}  // namespace hardware::amd_atom
