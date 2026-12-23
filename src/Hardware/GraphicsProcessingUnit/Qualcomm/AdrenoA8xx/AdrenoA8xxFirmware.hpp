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

// The A8xx firmware files and what the driver takes from them (docs/Hardware/Qualcomm/AdrenoA8xx.md section 8 "Files" and section 10 "Where the
// sizes come from"):
//
// - the SQE, GMU, AQE and zap file names per chip (the A810 has no AQE; its zap image is named by the chip table, the others' by the device tree);
// - reading the files through the firmware source by their linux-firmware names (`qcom/<name>`, then `<name>`), the AQE only when it exists;
// - the preemption-record sizes: from the SQE image's context-record table when it has an entry for the chip's KGSL revision, compared with the
//   fixed per-chip size of section 10.
//
// Decision (status file, open gaps): the record allocated per ring is the larger of the table's size and the fixed size. The document's two
// disagreements (A810: table 1038 KiB, fixed 4558 KiB; A845: no table entry) are both hardware-test items; a record larger than what the CP writes
// is harmless, a smaller one is not. The AQE part is the table's AQE size, or KGSL's 16 KiB when the table gives none, and 0 on a chip without AQE.
//
// The images are untrusted input: every read of them goes through the bounds-checked adreno_cs::FirmwareImage.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/FirmwareSource.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxCatalog.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsFirmware.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/StringView.hpp"

namespace hardware::adreno_a8xx {

// Section 8 "Files". Empty views where the chip has no such file (AQE on the A810; zap where the device tree names it).
struct FirmwareNames {
  StringView sqe, gmu, aqe, zap;
};
FirmwareNames firmware_names(const ChipInfo& chip);

enum class FirmwareStatus : uint8_t {
  Ok,
  NoSource,     // no firmware source (no file system on this image yet)
  NoSqe,        // the SQE file is not there
  NoGmu,        // the GMU file is not there
  BadSqe,       // the SQE file is not a dword image with at least one loaded dword
  BadAqe,       // the AQE file exists but is not a dword image
  OutOfMemory,
};
const char* firmware_status_name(FirmwareStatus status);

// The files of one chip as read from the firmware source. `missing` names the file that was not found (for status()).
struct FirmwareFiles {
  explicit FirmwareFiles(allocators::IAllocator& allocator) : sqe(allocator), gmu(allocator), aqe(allocator) {}
  ByteBuffer sqe, gmu, aqe;
  bool has_aqe = false;
  StringView missing;
};
// Reads the SQE and GMU files (both required) and the AQE file (optional: missing is an ordinary outcome, section 8 "AQE"). The SQE and AQE files
// are checked to be dword images; the GMU image is validated by AdrenoGmu when it is loaded.
[[nodiscard]] FirmwareStatus read_firmware_files(driver::IFirmwareSource* source, const ChipInfo& chip, FirmwareFiles* out);

// --- Preemption-record sizes (section 10) ---
inline constexpr uint64_t kPageBytes = 4096;
inline constexpr uint64_t kDefaultAqeRecordBytes = 16 * 1024;   // KGSL's fallback when the SQE table gives none
constexpr uint64_t page_round_up(uint64_t bytes) { return (bytes + kPageBytes - 1) & ~(kPageBytes - 1); }

struct RecordSizes {
  uint64_t record_bytes = 0;        // what the driver allocates per ring for the CP's record (page multiple)
  uint64_t aqe_bytes = 0;           // the AQE record part (page multiple; 0 without AQE)
  uint64_t fixed_bytes = 0;         // the fixed per-chip size of section 10 (page multiple)
  uint64_t table_bytes = 0;         // the table's record size, GMEM included where the table version asks for it (page multiple; 0: none)
  uint64_t table_aqe_bytes = 0;     // the table's AQE size (page multiple)
  adreno_cs::PreemptTableStatus table = adreno_cs::PreemptTableStatus::NoTable;
  bool table_differs = false;       // the table gave a size different from the fixed one (the A810 case): logged, the larger is used
};
// The sizes for `chip` from the SQE file `sqe_file` (the whole file, header dword included). A file that does not parse, has no table, a damaged
// table or no entry for the chip's KGSL revision falls back to the fixed size. GMEM added from table minor version 2 on is the chip's full GMEM.
RecordSizes record_sizes(const ChipInfo& chip, ConstByteView sqe_file);

}  // namespace hardware::adreno_a8xx
