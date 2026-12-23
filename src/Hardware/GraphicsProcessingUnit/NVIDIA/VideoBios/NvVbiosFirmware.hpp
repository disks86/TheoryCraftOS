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

// The falcon programs the NVIDIA video BIOS carries (docs/Hardware/Nvidia/VideoBios.md sections 5, 7 and 8): the falcon application
// table of BIT 'p', the PMU application descriptors and the GM20x - GV100 devinit run on the PMU, the FWSEC choice and descriptor (v2,
// v3) of Turing to Ada with its signature choice, application interface table, DMEM mapper and FRTS/SB command buffers, and the checks
// after FWSEC has run.
//
// Running FWSEC itself (heavy-secure mode on the GSP falcon) and resetting a falcon belong to Falcon.md and GspRm.md: this unit prepares
// the image (the DMEM part patched in a buffer the caller lends) and resets the PMU through INvVbiosFalconControl.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosPerf.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosRom.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosTokens.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware {
namespace nv_vbios {

// --- Falcon application table (BIT 'p' version 2) ----------------------------------------------------------------------------------------

inline constexpr uint8_t kFalconAppPreOs = 0x01, kFalconAppDevinit = 0x04, kFalconAppFwsecLic = 0x05, kFalconAppFwsecDebug = 0x45,
                         kFalconAppFwsecProduction = 0x85;

struct NvVbiosFalconTable {
  uint32_t address = 0;
  uint8_t version = 0, header_length = 0, entry_length = 0, entry_count = 0;
  bool has_descriptor_info = false;   // open RM's 6-byte header (version 1): descriptor version and size
  uint8_t descriptor_version = 0, descriptor_size = 0;
};
// `address` is BIT 'p' +0 (NvVbiosTokenInfo::falcon_table). On an image with FWSEC images the table must lie past the PC-AT image
// (nova: its offset into the FWSEC section may not be negative).
[[nodiscard]] NvVbiosTableStatus parse_falcon_table(const NvVbiosRom& rom, uint32_t address, NvVbiosFalconTable* out);

struct NvVbiosFalconApp {
  uint8_t index = 0, type = 0, target = 0;
  uint32_t descriptor = 0;   // ROM address of the application's descriptor (relocated on read)
};
[[nodiscard]] NvVbiosTableStatus read_falcon_app(const NvVbiosRom& rom, const NvVbiosFalconTable& table, uint8_t index,
                                                 NvVbiosFalconApp* out);
[[nodiscard]] NvVbiosTableStatus find_falcon_app(const NvVbiosRom& rom, const NvVbiosFalconTable& table, uint8_t type,
                                                 NvVbiosFalconApp* out);

// --- PMU applications (PRE_OS, DEVINIT) --------------------------------------------------------------------------------------------------

struct NvVbiosPmuApp {
  uint32_t descriptor = 0;
  uint32_t init_address = 0;      // +0x08: entry in IMEM
  uint32_t args_address = 0;      // +0x0c: arguments in DMEM
  uint32_t imem_base = 0;         // +0x10
  uint32_t boot_start = 0, boot_end = 0;   // +0x18, +0x1c
  uint32_t code_size = 0;         // +0x20
  uint32_t data_offset = 0;       // +0x24 (from descriptor + 0x30)
  uint32_t data_dmem = 0;         // +0x28
  uint32_t data_size = 0;         // +0x2c
  // Derived load parameters.
  ConstByteView boot, code, data;
  uint32_t boot_imem = 0;         // imem_base + boot_start
  uint32_t code_imem = 0;         // boot_imem + boot size
};
[[nodiscard]] NvVbiosTableStatus read_pmu_app(const NvVbiosRom& rom, uint32_t descriptor, NvVbiosPmuApp* out);

// PMU falcon registers (section 5).
inline constexpr uint32_t kPmuMailbox = 0x10a040, kPmuCpuCtl = 0x10a100, kPmuBootVector = 0x10a104, kPmuDmaCtl = 0x10a10c,
                          kPmuImemCtl = 0x10a180, kPmuImemData = 0x10a184, kPmuImemTag = 0x10a188, kPmuDmemCtl = 0x10a1c0,
                          kPmuDmemData = 0x10a1c4;
inline constexpr uint32_t kPmuDevinitDone = 0x2000;
inline constexpr uint64_t kPmuDevinitTimeoutUs = 2'000'000, kPmuPollIntervalUs = 1000;

// The falcon reset of Falcon.md, done by whoever owns the falcon code.
class INvVbiosFalconControl {
 public:
  [[nodiscard]] virtual bool reset_pmu() = 0;
 protected:
  INvVbiosFalconControl() = default;
  INvVbiosFalconControl(const INvVbiosFalconControl&) = default;
  INvVbiosFalconControl& operator=(const INvVbiosFalconControl&) = default;
  ~INvVbiosFalconControl() = default;
};

enum class NvVbiosDevinitStatus : uint8_t {
  Done,
  NoInitTable,     // BIT 'I' is not version 1 of at least 0x1c bytes
  NoApplication,   // no DEVINIT entry in the falcon table
  ResetFailed,
  Truncated,       // a descriptor or image part runs past the ROM
  Invalid,         // a descriptor field breaks a rule (boot end before start, a size that wraps)
  Timeout,         // 0x10a040 bit 13 not set within 2 s (the PMU is reset again, so the program does not keep running)
};
const char* devinit_status_name(NvVbiosDevinitStatus status);

struct NvVbiosDevinitResult {
  NvVbiosDevinitStatus status = NvVbiosDevinitStatus::Invalid;
  bool pre_os_started = false;
  uint32_t opcode_tables_dmem = 0, boot_scripts_dmem = 0;   // argument slots 0x08 and 0x10
};
// Steps 2 - 12 of section 7 "devinit on the PMU": upload and run DEVINIT with the opcode tables and boot scripts of BIT 'I', wait for
// it, then (with `start_pre_os`) load and start PRE_OS.
NvVbiosDevinitResult run_pmu_devinit(const NvVbiosRom& rom, const NvVbiosInitTable& init, const NvVbiosFalconTable& falcons,
                                     driver::IRegisterSpace& bar0, driver::ITimeSource& time, INvVbiosFalconControl& falcon,
                                     bool start_pre_os);
// Uploads `bytes` to IMEM at `address` (secure pages with `secure`), with a tag per 256-byte block and zero padding to 256 bytes.
void pmu_imem_upload(driver::IRegisterSpace& bar0, uint32_t address, ConstByteView bytes, bool secure);
// Uploads `bytes` to DMEM at `address` (the last word zero-padded).
void pmu_dmem_upload(driver::IRegisterSpace& bar0, uint32_t address, ConstByteView bytes);

// --- FWSEC (Turing - Ada) ----------------------------------------------------------------------------------------------------------------

inline constexpr uint32_t kFuseGspDebugDisTu10x = 0x02174c, kFuseGspDebugDisGa100 = 0x82074c;
// Debug mode: fuse NV_FUSE_OPT_SECURE_GSP_DEBUG_DIS bit 0 = 0. False before TU102.
bool fwsec_debug_mode(driver::IRegisterSpace& bar0, uint16_t chipset);
// Open RM's choice: the first entry that is 0x05, or 0x45 in debug mode, or 0x85 otherwise.
[[nodiscard]] NvVbiosTableStatus find_fwsec_app(const NvVbiosRom& rom, const NvVbiosFalconTable& table, bool debug_mode,
                                                NvVbiosFalconApp* out);

inline constexpr uint32_t kFwsecSignatureBytes = 384;
inline constexpr uint32_t kFwsecV2Bytes = 60, kFwsecV3Bytes = 0x2c;

struct NvVbiosFwsecDescriptor {
  uint32_t address = 0;
  uint32_t header = 0;
  uint8_t version = 0;        // 2 or 3
  bool encrypted = false;     // Hdr bit 2
  uint32_t size = 0;          // Hdr bits 31:16: the image starts at address + size
  uint32_t stored_size = 0;
  uint32_t interface_offset = 0;
  uint32_t imem_phys_base = 0, imem_load_size = 0, imem_virt_base = 0;
  uint32_t dmem_phys_base = 0, dmem_load_size = 0;
  // Version 2.
  uint32_t uncompressed_size = 0, virtual_entry = 0, imem_sec_base = 0, imem_sec_size = 0, dmem_offset = 0, alt_imem_load_size = 0,
           alt_dmem_load_size = 0;
  // Version 3.
  uint32_t pkc_data_offset = 0;
  uint16_t engine_id_mask = 0;
  uint8_t ucode_id = 0, signature_count = 0;
  uint16_t signature_versions = 0;
};
[[nodiscard]] NvVbiosTableStatus parse_fwsec_descriptor(const NvVbiosRom& rom, uint32_t address, NvVbiosFwsecDescriptor* out);

struct NvVbiosFalconPart {
  uint32_t image_offset = 0, bytes = 0, destination = 0;
};
struct NvVbiosFwsecLoad {
  ConstByteView image;            // the ucode image: IMEM part, then DMEM part
  NvVbiosFalconPart imem;         // non-secure IMEM (v2) or all of IMEM (v3)
  NvVbiosFalconPart imem_secure;  // v2 only (bytes 0 when there is none)
  uint32_t imem_secure_padded = 0;   // its size rounded up to 256
  NvVbiosFalconPart dmem;
  uint32_t dmem_padded = 0;       // DMEM bytes to load (v3: padded to 256)
  uint32_t boot_address = 0;      // v2 VirtualEntry, v3 0
  uint32_t interface_offset = 0;  // in the DMEM part
};
[[nodiscard]] NvVbiosTableStatus fwsec_load_layout(const NvVbiosRom& rom, const NvVbiosFwsecDescriptor& descriptor, NvVbiosFwsecLoad* out);

// The signature to patch for the falcon's fuse version `fuse_version` (Falcon.md): bit `fuse_version` of SignatureVersions must be set,
// and the index is the number of set bits below it. Absent when the descriptor carries no signatures (v2, or a count of 0).
[[nodiscard]] NvVbiosTableStatus fwsec_signature(const NvVbiosRom& rom, const NvVbiosFwsecDescriptor& descriptor, uint32_t fuse_version,
                                                 uint32_t* index, ConstByteView* signature);

inline constexpr uint32_t kFwsecCommandFrts = 0x15, kFwsecCommandSb = 0x19;
inline constexpr uint32_t kFwsecMapperId = 4;
inline constexpr uint32_t kFrtsDefaultBytes = 0x100000;   // 0x100 pages of 4 KiB

struct NvVbiosFwsecDmem {
  uint32_t bytes = 0;              // DMEM bytes written into the buffer (the padded DMEM part)
  uint32_t mapper_offset = 0;      // the DMEM mapper (interface id 4)
  uint32_t command_in_offset = 0, command_in_size = 0;
  bool signature_patched = false;
  uint32_t signature_index = 0;
};
// Builds the DMEM image for `command` (FRTS 0x15 or SB 0x19) in `dmem`: the DMEM part copied and padded, the signature patched at
// PKCDataOffset (v3 with signatures), the mapper's init command set, and the command-in buffer filled (read_vbios; FRTS adds
// frts_region with `frts_offset` and `frts_bytes`, both 4 KiB aligned). Invalid on an interface table that is not version 1, has fewer
// than 2 entries or no mapper, a command buffer too small, or a buffer too small for the DMEM part.
[[nodiscard]] NvVbiosTableStatus prepare_fwsec_dmem(const NvVbiosRom& rom, const NvVbiosFwsecDescriptor& descriptor,
                                                    const NvVbiosFwsecLoad& load, uint32_t fuse_version, uint32_t command,
                                                    uint64_t frts_offset, uint64_t frts_bytes, ByteView dmem, NvVbiosFwsecDmem* out);

// --- After FWSEC (section 8) -------------------------------------------------------------------------------------------------------------

inline constexpr uint32_t kSwScratch = 0x001400, kWpr2Low = 0x1fa824, kWpr2High = 0x1fa828;

enum class NvVbiosFwsecCheck : uint8_t {
  Ok,
  CommandError,    // FRTS: scratch 0x0e bits 31:16 non-zero; SB: scratch 0x15 bits 15:0 non-zero
  NoWpr2,          // FRTS: the WPR2 upper bound is 0
  Wpr2Mismatch,    // FRTS: the WPR2 lower bound is not the requested FRTS address
  BootIncomplete,  // SB: the GPU firmware boot progress does not read "completed"
};
const char* fwsec_check_name(NvVbiosFwsecCheck check);

struct NvVbiosFwsecStatus {
  NvVbiosFwsecCheck check = NvVbiosFwsecCheck::Ok;
  uint16_t error = 0;
  uint64_t wpr2_low = 0, wpr2_high = 0;   // byte addresses (register bits 31:4 = address >> 12)
};
NvVbiosFwsecStatus check_fwsec_frts(driver::IRegisterSpace& bar0, uint64_t frts_offset);
// The checks the document gives for SB (the PRIV level mask check of open RM names no register in the document: see the status file).
NvVbiosFwsecStatus check_fwsec_sb(driver::IRegisterSpace& bar0);

}  // namespace nv_vbios
}  // namespace hardware
