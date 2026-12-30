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

// The RLC resume and the direct microcode loads of docs/Hardware/AMD/Vega.md:
//   - the gfx v1.0 (PFP, CE, ME, MEC) and RLC v2.0 / v2.1 firmware headers (field order of FirmwarePspSmu.md 8.3 and
//     VolcanicIslandsPolaris.md 8.2; decision D31 of the status file), checked against the file before anything is read from it;
//   - the RLC v2.1 save/restore list of 7.10 (indirect-register scan, ARAM restore list, the GPM scratch format list with the indirect
//     registers replaced by their index, the list size, the start offsets, the SRM index registers);
//   - the direct loads of 7.11 (PFP, CE, ME through their UCODE registers with the graphics pipe halted; MEC through the instruction
//     cache base and the jump table with the MEC halted) and of the RLC (7.7 step 7);
//   - the whole RLC resume of 7.7 (steps 1-10), on AmdGfx9Gc (stop, start, CSB address) and AmdGfx9GfxPower (steps 6 and 8).
// The firmware views are untrusted input (files): every offset and size is checked, and a file that fails a check writes nothing.
// No state of its own; the bring-up calls it from the device's power path, one call at a time.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreFirmware.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9Gc.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9GfxPower.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_gfx9 {

using amd_core::FirmwareImageError;

// Header sizes: the 32-byte common header, then the extension's 4-byte fields.
inline constexpr uint32_t kGfxHeaderV1Bytes = 44;     // + ucode_feature_version, jt_offset, jt_size
inline constexpr uint32_t kRlcHeaderV20Bytes = 104;   // + 18 fields
inline constexpr uint32_t kRlcHeaderV21Bytes = 108;   // + reg_list_format_direct_reg_list_length
inline constexpr uint32_t kRlcHeaderV21ListsBytes = 156;   // + 3 x {version, feature version, size, offset} of the restore-list images
inline constexpr uint32_t kRlcUcodeLoadAddress = 0x2000;   // 7.7 step 7
inline constexpr uint32_t kRlcMaxIndirectRegisters = 8;    // 7.10 step 1
inline constexpr uint32_t kRlcStartOffsets = 10;           // 7.10 steps 1 and 5
inline constexpr uint32_t kRlcFormatMarker = 0xFFFFFFFFu;
inline constexpr uint32_t kRlcSpmVmid = 0xF;               // 7.7 step 9
inline constexpr uint64_t kMecImageAlignment = 4096;       // 7.11 compute step 1

// A gfx v1.0 file (PFP, CE, ME, MEC).
struct GfxFirmware {
  uint32_t version = 0;            // common ucode_version
  uint32_t feature_version = 0;
  uint32_t jt_offset = 0, jt_size = 0;   // dwords inside `ucode`
  ConstByteView ucode;             // the payload, a whole number of dwords
  uint32_t words() const { return static_cast<uint32_t>(ucode.size() / 4); }
};
// Header major 1, at least kGfxHeaderV1Bytes, the payload inside the file and a multiple of 4 bytes, the jump table inside the payload.
[[nodiscard]] FirmwareImageError parse_gfx_firmware(ConstByteView file, GfxFirmware* out);

// An RLC v2.x file.
struct RlcFirmware {
  uint32_t version = 0, feature_version = 0;
  uint16_t header_minor = 0;
  ConstByteView ucode;                     // the payload, a whole number of dwords
  uint32_t reg_restore_list_size = 0;      // GPM scratch location of the list size (7.10 step 4)
  uint32_t reg_list_format_start = 0;      // GPM scratch location of the format list (step 3)
  uint32_t starting_offsets_start = 0;     // GPM scratch location of the start offsets (step 5)
  ConstByteView reg_list_format;           // the format list (dwords)
  ConstByteView reg_list;                  // the restore list (register / value pairs)
  uint32_t direct_reg_list_length = 0;     // v2.1: dwords of the direct part of the format list
  // v2.1 (FirmwarePspSmu.md 8.3): the save/restore list CNTL, GPM and SRM images the PSP loads (8.2), each {version, feature version,
  // size, offset} after the direct length (decision D38). Empty when the header is shorter than kRlcHeaderV21ListsBytes or a size is 0.
  ConstByteView restore_list_cntl, restore_list_gpm, restore_list_srm;
  uint32_t restore_list_version[3] = {};
  bool v2_1() const { return header_minor >= 1; }
  uint32_t words() const { return static_cast<uint32_t>(ucode.size() / 4); }
};
// Header major 2, the v2.0 fields (and the v2.1 length when minor >= 1), every array inside the file and a whole number of dwords, the
// restore list an even number of dwords, the direct length inside the format list.
[[nodiscard]] FirmwareImageError parse_rlc_firmware(ConstByteView file, RlcFirmware* out);

// 7.10 step 1: the indirect blocks of the format list.
struct SaveRestorePlan {
  uint32_t start_offsets[kRlcStartOffsets] = {};
  uint32_t start_count = 0;
  uint32_t indirect[kRlcMaxIndirectRegisters] = {};
  uint32_t indirect_count = 0;
};
// False for a format list whose indirect part has more than 10 blocks, more than 8 distinct registers, a triple cut short or a block
// without its 0xFFFFFFFF marker.
[[nodiscard]] bool plan_save_restore(const RlcFirmware& firmware, SaveRestorePlan* out);

enum class RlcStatus : uint8_t {
  kOk,
  kBadFirmware,      // a list or image the checks above refuse (nothing written)
  kBadArgument,      // a missing input, an unaligned address, a VF asked to load microcode, a chip without the engine
  kRlcRefused,       // the RLC path of 6.2 refused a write (VF)
  kTimeout,          // the RLC path of 6.2 did not answer (VF), or the MEC halt through it
  kBadRegister,      // a block without a base (PWR for the power-gating handshake)
};

// LBPW choice of 7.7 step 8: GC 9.1.0 / 9.2.2 enable it unless kOff, GC 9.4.0 only with kOn.
enum class LbpwOption : uint8_t { kDefault, kOn, kOff };

struct RlcResumeParams {
  GcConfig config;
  uint64_t csb_address = 0;                // the CSB (7.9), 4-byte aligned
  uint32_t csb_bytes = 0;
  const RlcFirmware* firmware = nullptr;   // required on bare metal: v2.1, the save/restore list and the direct load come from it
  bool psp_loaded = true;                  // false: the RLC microcode is loaded here (step 7)
  uint32_t pg_flags = 0;                   // power_gating_flags(chip, gfxoff)
  uint64_t cp_table_address = 0;           // the CP jump table (step 6), 256-byte aligned when power gating is used
  LbpwOption lbpw = LbpwOption::kDefault;
  const CuInfo* cus = nullptr;             // the CU discovery of 11.8; required on chips with LBPW values
  bool debug_rlc = false;                  // 16: after step 10, program the timers a debug RLC build expects (if it is one)
};
struct RlcResumeResult {
  RlcStatus status = RlcStatus::kOk;
  bool serdes_timeout = false;             // step 2: logged by the caller, not fatal
  bool debug_rlc_build = false;            // 16: a debug RLC build was found and its timers written (debug_rlc only)
};

class AmdGfx9Rlc {
 public:
  AmdGfx9Rlc(AmdGfx9Gc& gc, AmdGfx9GfxPower& power) : gc_(gc), power_(power) {}
  AmdGfx9Rlc(const AmdGfx9Rlc&) = delete;
  AmdGfx9Rlc& operator=(const AmdGfx9Rlc&) = delete;

  // 7.7 steps 1-10. Every input is checked before the first write (kBadArgument / kBadFirmware, nothing written); a failure later stops
  // the sequence with the RLC stopped.
  [[nodiscard]] RlcResumeResult resume(const RlcResumeParams& params);

  // 7.10 steps 1-6 (bare metal; kBadArgument on a VF).
  [[nodiscard]] RlcStatus load_save_restore_list(const RlcFirmware& firmware);
  // 7.7 step 5: RLC_SRM_CNTL.SRM_ENABLE = 1.
  void enable_save_restore_machine();
  // 7.7 step 7.
  [[nodiscard]] RlcStatus load_rlc_microcode(const RlcFirmware& firmware);
  // 7.11 graphics: halts the graphics pipe, then PFP, CE, ME. kBadArgument on a chip without a graphics pipe or on a VF.
  [[nodiscard]] RlcStatus load_gfx_microcode(const GfxFirmware& pfp, const GfxFirmware& ce, const GfxFirmware& me);
  // 7.11 compute: halts the MEC; `image_address` is where the caller copied mec.ucode (4 KiB aligned, below 2^48).
  [[nodiscard]] RlcStatus load_mec_microcode(const GfxFirmware& mec, uint64_t image_address);

 private:
  void write_ucode(reg::Reg address_reg, reg::Reg data_reg, uint32_t start, ConstByteView words, uint32_t version);

  AmdGfx9Gc& gc_;
  AmdGfx9GfxPower& power_;
};

}  // namespace hardware::amd_gfx9
