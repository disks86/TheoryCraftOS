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

// The on-card SPI flash of Battlemage and Crescent Island (docs/Hardware/Intel/Xe2Xe3.md 15.8), through the G-unit access window in
// BAR 0 at 0x102040 and the debug register at 0x101018.
//
// probe() checks the signature, reads the flash map (the master's access permissions) and the region table. read(), write() and
// erase() work inside one region at byte offsets of that region: accesses are 32 or 64 bits wide, a 64-bit access only at an 8-byte
// aligned address (an unaligned one that crosses a 1 KiB boundary fails on the hardware), unaligned heads and tails by a 32-bit
// read-modify-write, and the access-error register checked after every access. Erase works in 4 KiB blocks.
//
// Threading: one operation at a time (the instance's mutex); not for interrupt context (erase waits up to 30 s per block).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Mmio.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_xe2 {

inline constexpr uint64_t kNvmWindow = 0x102040;
inline constexpr uint64_t kNvmTrigger = kNvmWindow + 0x00, kNvmValidSignature = kNvmWindow + 0x10, kNvmAddress = kNvmWindow + 0x40,
                          kNvmRegionSelect = kNvmWindow + 0x44, kNvmErase = kNvmWindow + 0x48, kNvmAccessError = kNvmWindow + 0x70,
                          kNvmAddressError = kNvmWindow + 0x74;
inline constexpr uint64_t kNvmDebug = 0x101018;
inline constexpr uint32_t kNvmEraseDone = 1u << 23;
inline constexpr uint32_t kNvmSignature = 0x0FF0A55A;
inline constexpr uint32_t kNvmFlmap1 = 0x18;
inline constexpr uint32_t kNvmRegionTable = 0x40;
inline constexpr uint32_t kNvmEraseBlock = 4096;
inline constexpr uint32_t kNvmErase4KiB = 0x10;
inline constexpr uint64_t kNvmErasePollUs = 10'000;
inline constexpr uint32_t kNvmErasePolls = 3000;
inline constexpr uint64_t kNvmEraseGapUs = 50'000;
inline constexpr uint32_t kNvmRegionCount = 16;
inline constexpr uint64_t kGuCntlProtectedOffset = 0x10100C;
inline constexpr uint32_t kNvmErasePosted = 1u << 13;        // GU_CNTL_PROTECTED bit 13: erase is posted (no completion bit)
inline constexpr uint64_t kHeci2Fwsts2 = 0x374000 + 0xC48;   // Battlemage: bit 3 clear means the write-protection override jumper is set
inline constexpr uint32_t kHeciFwsts2NoOverride = 1u << 3;

// The regions the driver exposes.
enum class NvmRegionId : uint8_t { Descriptor = 0, Gsc = 2, SystemController = 5, Padding = 9, OptionRom = 11, Dam = 12 };
ArrayView<const NvmRegionId> exposed_nvm_regions();
const char* nvm_region_name(NvmRegionId id);

enum class NvmStatus : uint8_t {
  Ok,
  NotProbed,
  Dead,          // the window reads all-ones
  NoSignature,   // region 0 does not read 0x0FF0A55A
  AccessError,   // the access-error register reported a failed access (cleared again)
  NoRegion,      // the region is absent (or the ID is out of range)
  NoReadAccess,  // the master may not read the region
  NoWriteAccess, // the master may not write it and the override is off
  OutOfRange,    // the range leaves the region
  Unaligned,     // an erase not on 4 KiB blocks
  EraseTimeout,  // a non-posted erase did not report done within 3000 polls
};
const char* nvm_status_name(NvmStatus status);

struct NvmRegion {
  bool present = false;
  uint32_t base = 0;     // byte address in the flash
  uint32_t limit = 0;    // last byte address, inclusive
  bool readable = false, writable = false;
  uint64_t size() const { return present ? uint64_t{limit} - base + 1 : 0; }
};

// The access map word of the master (15.8 step 2) taken apart.
bool nvm_map_readable(uint32_t access_map, uint32_t region);
bool nvm_map_writable(uint32_t access_map, uint32_t region);
// A region-table word (15.8 step 3).
NvmRegion nvm_decode_region(uint32_t word);

struct NvmOptions {
  bool erase_non_posted = false;   // wait for the debug register's erase-done bit
  bool write_override = false;     // regions without write permission are writable (jumper or FDO mode)
};
// Battlemage: override from HECI2 FWSTS2 bit 3 clear; Crescent Island: FDO mode (PCODE_SCRATCH(0) bit 4, `fdo_mode`). Erase is
// non-posted on both when GU_CNTL_PROTECTED bit 13 is clear. False when the platform has no NVM interface (1.5). Only the identity's
// platform is used (a device in boot survivability has no IP versions).
[[nodiscard]] bool nvm_options(const Xe2Identity& identity, IntelXe2Mmio& mmio, bool fdo_mode, NvmOptions* out);

class IntelXe2Nvm {
 public:
  IntelXe2Nvm(IntelXe2Mmio& mmio, driver::ITimeSource& time) : mmio_(mmio), time_(time) {}
  IntelXe2Nvm(const IntelXe2Nvm&) = delete;
  IntelXe2Nvm& operator=(const IntelXe2Nvm&) = delete;

  // Steps 1 to 3.
  [[nodiscard]] NvmStatus probe(const NvmOptions& options);
  bool probed() const { return probed_; }
  // A region of the table (absent for an ID of 16 or more).
  NvmRegion region(uint32_t id) const { return id < kNvmRegionCount ? regions_[id] : NvmRegion{}; }

  // Step 4.
  [[nodiscard]] NvmStatus read(uint32_t region, uint64_t offset, ByteView out);
  [[nodiscard]] NvmStatus write(uint32_t region, uint64_t offset, ConstByteView data);
  // Step 5: `offset` and `bytes` multiples of 4 KiB.
  [[nodiscard]] NvmStatus erase(uint32_t region, uint64_t offset, uint64_t bytes);

  // The last access-error and address-error values seen (diagnostics).
  uint32_t last_access_error() const { return last_access_error_; }
  uint32_t last_address_error() const { return last_address_error_; }

 private:
  NvmStatus check_error();
  NvmStatus read32_at(uint32_t address, uint32_t* value);
  NvmStatus read64_at(uint32_t address, uint64_t* value);
  NvmStatus write32_at(uint32_t address, uint32_t value);
  NvmStatus write64_at(uint32_t address, uint64_t value);
  NvmStatus check_range(uint32_t region, uint64_t offset, uint64_t bytes) const;
  NvmStatus read_locked(uint32_t region, uint64_t offset, ByteView out);
  NvmStatus write_locked(uint32_t region, uint64_t offset, ConstByteView data);

  IntelXe2Mmio& mmio_;
  driver::ITimeSource& time_;
  kernel::Mutex mutex_;
  NvmRegion regions_[kNvmRegionCount];
  NvmOptions options_;
  bool probed_ = false;
  uint32_t last_access_error_ = 0, last_address_error_ = 0;
};

}  // namespace hardware::intel_xe2
