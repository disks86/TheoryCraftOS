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

// CP firmware (docs/Hardware/Qualcomm/AdrenoCommandStream.md 8): reading the image files, the version checks that decide whether an image is
// accepted and whether it has CP_WHERE_AM_I, the A8xx preemption-record table inside the SQE image, and loading: through the upload ports on
// A2xx-A4xx (with the A3xx bootstrap and jump-table paths of the vendor driver), into a GPU buffer named by the instruction-base registers on A5xx and
// later.
//
// Image files are untrusted input (they come from the firmware folder): every offset read from them is bounds checked.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/Driver/FirmwareSource.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsWriter.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/Optional.hpp"
#include "Utility/StringView.hpp"

namespace hardware::adreno_cs {

// Firmware slots (8.1).
enum class FirmwareSlot : uint8_t { Pm4 = 0, Pfp = 1, Gpmu = 2, Sqe = 0, Gmu = 1, Aqe = 3 };

// --- Image container (8.2) ---
enum class ImageError : uint8_t { None, Empty, NotDwords, TooLarge };
const char* image_error_name(ImageError error);

inline constexpr uint64_t kMaxImageBytes = 16u * 1024 * 1024;

// A firmware file: little-endian dwords, the first a header that is not microcode.
class FirmwareImage {
 public:
  FirmwareImage() = default;
  // Reads `file` (it must outlive the image). False, with error(), when it is empty, holds only the header, is not whole dwords, or is over 16 MiB.
  [[nodiscard]] bool parse(ConstByteView file);
  ImageError error() const { return error_; }
  // The file as dwords (header included) and its size.
  uint32_t file_dwords() const { return static_cast<uint32_t>(file_.size() / 4); }
  // The loaded part: the file without its header dword (what goes into GPU memory or to the upload port).
  ConstByteView loaded_bytes() const { return file_.size() >= 4 ? file_.subview(4) : ConstByteView(); }
  uint32_t loaded_dwords() const { return file_dwords() == 0 ? 0 : file_dwords() - 1; }
  // Dword `index` of the file (0 = header) / of the loaded buffer; empty past the end.
  [[nodiscard]] Optional<uint32_t> file_dword(uint32_t index) const;
  [[nodiscard]] Optional<uint32_t> loaded_dword(uint32_t index) const { return index >= loaded_dwords() ? Optional<uint32_t>() : file_dword(index + 1); }

 private:
  ConstByteView file_;
  ImageError error_ = ImageError::Empty;
};

// The version word (8.2): PM4 file dword 1, PFP file dword 5 (A2xx-A4xx, diagnostic).
[[nodiscard]] Optional<uint32_t> pm4_version(const FirmwareImage& image);
[[nodiscard]] Optional<uint32_t> pfp_version(const FirmwareImage& image);
// The [KGSL-gen8] get_ucode_version form: dword 1 if its bits 3:0 are not 0xa, else dword 1 with bits 11:0 replaced by bits 23:12 of dword 3.
[[nodiscard]] Optional<uint32_t> ucode_version(const FirmwareImage& image);

// --- Acceptance (8.2) ---
enum class SqeImage : uint8_t { A630, A650, A660, A702, OtherA6xx, A7xxOrLater };
// Which rule applies to an SQE image of `generation` called `name` ("a630_sqe.fw"; a "qcom/" prefix is ignored). A6xx names other than the
// four listed are OtherA6xx (refused). A702 is an A7xx-numbered chip with an A6xx-style CP; it is accepted without a check.
SqeImage classify_sqe(Generation generation, StringView name);

enum class FirmwareVerdict : uint8_t { Accepted, Refused };
struct FirmwareCheck {
  FirmwareVerdict verdict = FirmwareVerdict::Refused;
  bool where_am_i = false;   // the image supports CP_WHERE_AM_I (RPTR shadow without APRIV, 10.5)
  bool ok() const { return verdict == FirmwareVerdict::Accepted; }
};
// A5xx PFP: always accepted; CP_WHERE_AM_I when loaded dword 0 bits 3:0 = 0xa and loaded dword 2 bits 3:0 >= 1.
FirmwareCheck check_a5xx_pfp(const FirmwareImage& pfp);
// A6xx and later SQE, by the rules of 8.2. `where_am_i` follows the a630 rule for a630 (the only image the document ties it to); for a650 and later
// images that are accepted it is reported as the a630 patched-image test (Linux checks only a630 and uses APRIV on the others).
FirmwareCheck check_sqe(Generation generation, StringView name, const FirmwareImage& sqe);

// --- A8xx preemption-record table (8.2.2) ---
inline constexpr uint32_t kPreemptTableMagic = 0xADDED;
struct PreemptTableEntry {
  uint8_t major = 0;
  uint16_t minor = 0;
  uint32_t record_kib = 0;
  uint32_t aqe_kib = 0;
};
struct PreemptTable {
  uint32_t version_major = 0, version_minor = 0;
  uint32_t count = 0;
  uint32_t dwords_per_gpu = 0;
  uint32_t header_dword = 0;     // offset of the header in the loaded buffer
};
enum class PreemptTableStatus : uint8_t { Found, NoTable, Truncated, BadLayout, NoEntry };
// Reads the table header; NoTable when dword 5 is not the magic, Truncated/BadLayout when it does not lie inside the image or its entries are
// shorter than 3 dwords.
[[nodiscard]] PreemptTableStatus read_preempt_table(const FirmwareImage& sqe, PreemptTable* table);
// Entry `index` (< table.count) of a table read_preempt_table accepted.
PreemptTableEntry preempt_table_entry(const FirmwareImage& sqe, const PreemptTable& table, uint32_t index);
// The record size in bytes for the chip of `major`.`minor`: the entry's KiB, plus `gmem_bytes` from table minor version 2 on; the AQE part in bytes.
[[nodiscard]] PreemptTableStatus preempt_record_from_table(const FirmwareImage& sqe, uint8_t major, uint16_t minor, uint64_t gmem_bytes, uint64_t* record_bytes,
                                             uint64_t* aqe_bytes);

// --- Loading through the upload ports (A2xx-A4xx, 8.2, 7 steps 1 and 4) ---
inline constexpr uint32_t kMeCntlHalt = 1u << 28, kMeCntlBusy = 1u << 29, kMeCntlHang = (1u << 27) | (1u << 28);
inline constexpr uint32_t kCpDebugMiu128BitWriteEnable = 1u << 25, kCpDebugDynamicClkDisable = 1u << 27;
// The CP_DEBUG value written before the upload: A2xx 0x02000000, A3xx 0x0a000000; empty for A4xx (no source gives one: nothing is written).
[[nodiscard]] Optional<uint32_t> cp_debug_value(Generation generation);
// CP_QUEUE_THRESHOLDS written after the upload (A2xx: 0x000C0804; A3xx per chip: 0x000E0602 for A305/A306/A306A/A320, 0x003E2008 for A330/A305B).
inline constexpr uint32_t kQueueThresholdsA2xx = 0x000C0804, kQueueThresholdsA3xx = 0x000E0602, kQueueThresholdsA330 = 0x003E2008;

enum class LoadError : uint8_t { None, NotInGeneration, BadImage, OutOfMemory, TooLarge, NotSupported };
const char* load_error_name(LoadError error);

// Halts the ME (CP_ME_CNTL = HALT), as a driver does before reloading a CP that may be running (7 step 1).
[[nodiscard]] LoadError halt_me(driver::IRegisterSpace& registers, Generation generation);
// Writes CP_DEBUG (when the generation has a value), then the PM4 image to the ME port and the PFP image to the PFP port, each from address 0.
[[nodiscard]] LoadError upload_through_ports(driver::IRegisterSpace& registers, Generation generation, const FirmwareImage& pm4, const FirmwareImage& pfp);
// Releases the ME (CP_ME_CNTL = 0), A2xx-A4xx (7 step 7).
[[nodiscard]] LoadError start_me(driver::IRegisterSpace& registers, Generation generation);

// --- A3xx bootstrap and jump-table reload ([KGSL-3.4], 8.2.1) ---
struct BootstrapParams {
  uint32_t pm4_bootstrap_dwords = 6;
  uint32_t pfp_bootstrap_dwords = 0x20;
  uint32_t pfp_min_version = 0x330020;
  uint32_t pm4_jt_index = 0x8ad, pm4_jt_address = 0x2e4;   // file dword index, ME RAM address
  uint32_t pfp_jt_index = 0x201, pfp_jt_address = 0x200;
};
// The values of A330 and A305B (the only chips the vendor driver gives them for).
inline constexpr BootstrapParams kA330Bootstrap{};
inline constexpr uint32_t kPfpBootstrapOpcodeAddress = 0x200, kPfpBootstrapRegistration = 0x006f0005;
// The bootstrap may be used when the PFP image version (file dword 5) is at least the minimum; otherwise fall back to upload_through_ports().
[[nodiscard]] bool bootstrap_usable(const BootstrapParams& params, const FirmwareImage& pm4, const FirmwareImage& pfp);
// MMIO part of a full bootstrap: the PM4 dispatcher (file dwords 1..6) to ME 0, the PFP loader (file dwords 1..0x20) to PFP 0, the opcode 0x6f
// registration, and CP_ME_CNTL = 0.
[[nodiscard]] LoadError upload_bootstrap_loaders(driver::IRegisterSpace& registers, const BootstrapParams& params, const FirmwareImage& pm4,
                                                 const FirmwareImage& pfp);
// The CP_BOOTSTRAP_UCODE packet: whole images (`jump_tables_only` false: counts loaded_dwords, addresses 0) or the jump tables only (warm start).
// The caller flushes it and waits for idle before CP_ME_INIT. TooLarge when the payload does not fit one type-3 packet.
[[nodiscard]] LoadError write_bootstrap_packet(StreamWriter& writer, allocators::IAllocator& allocator, const BootstrapParams& params,
                                               const FirmwareImage& pm4, const FirmwareImage& pfp, bool jump_tables_only);
// Warm start by MMIO: the jump tables to their RAM addresses through the upload ports.
[[nodiscard]] LoadError upload_jump_tables(driver::IRegisterSpace& registers, const BootstrapParams& params, const FirmwareImage& pm4, const FirmwareImage& pfp);

// --- Loading into GPU memory (A5xx and later, 8.2) ---
// Copies the loaded part of `image` into a new device buffer (cleaned to memory). The caller maps it read-only for the GPU and keeps it while the GPU
// runs.
[[nodiscard]] LoadError copy_to_buffer(allocators::IAllocator& allocator, const FirmwareImage& image, driver::DmaBuffer& out);
// A5xx: CP_PFP_INSTR_BASE and CP_ME_INSTR_BASE. A6xx and later: CP_SQE_INSTR_BASE (`pfp_address` ignored). With an AQE image (`aqe_address`
// non-zero; A8xx, and A750-class A7xx parts, 13): CP_AQE_INSTR_BASE_0 (AQE0, the BV pipe's), also CP_AQE_INSTR_BASE_1 (AQE1, the LPAC pipe's)
// when `lpac_enabled`, and on A7xx bit 0 of CP_AQE_APRIV_CNTL (privileged AQE instruction fetches) by read-modify-write. A6xx has no AQE.
[[nodiscard]] LoadError program_instruction_bases(driver::IRegisterSpace& registers, Generation generation, uint64_t pm4_or_sqe_address,
                                                  uint64_t pfp_address, uint64_t aqe_address = 0, bool lpac_enabled = false);

// --- Lookup (8.1) ---
// Reads firmware `name`, first as "qcom/<name>", then as "<name>". `used` gets 0 or 1.
[[nodiscard]] bool read_firmware(driver::IFirmwareSource& source, StringView name, ByteBuffer& out, uint32_t* used = nullptr);

}  // namespace hardware::adreno_cs
