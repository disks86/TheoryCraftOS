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

// How the common code reaches the device's registers and its VRAM (docs/Hardware/AMD/AmdgpuCore.md sections 5 and 6): direct access to the
// register BAR with the PCIE indirect fallback beyond its end (6.1), the PCIE indirect pair with read-back and the extended (SMN) form (6.2),
// the other index/data pairs (5.3, 6.3), VRAM through MM_INDEX/MM_DATA or the frame-buffer aperture (6.4), the standard register wait (6.5),
// and the location of the IP discovery binary (7.2 "Locating it").
//
// Locking: each index/data pair has its own kernel::Mutex held across the index write and the data access (6, first paragraph). A mutex may
// sleep, so the indirect paths are for thread context only; the interrupt routine of the unit uses direct registers alone. Direct accesses
// take no lock (a 32-bit MMIO access is atomic).
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_core {

// The fixed-address registers of 5.2, as 32-bit word offsets.
namespace fixed_reg {
inline constexpr uint32_t kMmIndex = 0x0000;
inline constexpr uint32_t kMmData = 0x0001;
inline constexpr uint32_t kMmIndexHi = 0x0006;
inline constexpr uint32_t kPcieIndex = 0x000E;
inline constexpr uint32_t kPcieData = 0x000F;
inline constexpr uint32_t kPcieIndexHi = 0x0011;
inline constexpr uint32_t kDriverScratch0 = 0x0094;
inline constexpr uint32_t kDriverScratch1 = 0x0095;
inline constexpr uint32_t kDriverScratch2 = 0x0096;
inline constexpr uint32_t kRccConfigMemsize = 0x0DE3;
inline constexpr uint32_t kRccHwDebug = 0x10C01;
inline constexpr uint32_t kMp0SmnC2pmsg33 = 0x16061;
inline constexpr uint32_t kIpDiscoveryVersion = 0x16A00;
}  // namespace fixed_reg

inline constexpr uint32_t kMmIndexVram = 0x80000000u;   // MM_INDEX bit 31: the index selects VRAM
inline constexpr uint32_t kMemsizeNotReady = 0xFFFFFFFFu;
inline constexpr uint32_t kPspBootDone = 1u << 31;       // MP0_SMN_C2PMSG_33 bit 31

// An index/data pair (5.3): word offsets of the two registers, the mask applied to an index, and whether the index is read back after it
// is written (only the PCIE pair needs that, 6.3).
struct IndexDataPair {
  uint32_t index_word = 0;
  uint32_t data_word = 0;
  uint32_t index_mask = 0xFFFFFFFFu;
  bool read_back_index = false;
};
// The legacy pairs of 5.3 (SI, CIK, VI). On SOC15 the UVD-context, DIDT, GC-CAC and SE-CAC pairs are IP registers whose word offsets the
// per-generation code supplies; the access pattern is the same.
namespace legacy_pair {
inline constexpr IndexDataPair kPcie{0x000E, 0x000F, 0xFFFFFFFFu, true};
inline constexpr IndexDataPair kSmc{0x01AC, 0x01AD, 0xFFFFFFFFu, false};
inline constexpr IndexDataPair kUvdContext{0x3D28, 0x3D29, 0x1FFu, false};
inline constexpr IndexDataPair kDidt{0x3280, 0x3281, 0xFFFFFFFFu, false};
inline constexpr IndexDataPair kGcCac{0x129A, 0x129B, 0xFFFFFFFFu, false};
}  // namespace legacy_pair

// The IPs whose SMN addresses move on a secondary die (6.2).
enum class SmnIp : uint8_t { kXgmi, kNbio, kMp0, kUmc, kDf, kOther };
// The SMN offset to add for die `die` of device `device` (0 for die 0, for other devices and other IPs).
uint64_t smn_die_offset(uint16_t device, uint32_t die, SmnIp ip);

class AmdCoreMmio {
 public:
  // `registers` is the register BAR. The PCIE pair starts as the fallback pair of 5.2 (index 0x0E, data 0x0F, index-high 0x11) until the
  // NBIO implementation names its own with set_pcie_pair().
  AmdCoreMmio(driver::IRegisterSpace& registers, driver::ITimeSource& time) : registers_(registers), time_(time) {}
  AmdCoreMmio(const AmdCoreMmio&) = delete;
  AmdCoreMmio& operator=(const AmdCoreMmio&) = delete;

  driver::IRegisterSpace& space() const { return registers_; }
  driver::ITimeSource& time() const { return time_; }

  // The NBIO's PCIE_INDEX2/PCIE_DATA2 (and its index-high register; 0: none) as word offsets, and the "PCIE port" pair.
  void set_pcie_pair(uint32_t index_word, uint32_t data_word, uint32_t index_hi_word);
  void set_pcie_port_pair(uint32_t index_word, uint32_t data_word);

  // 6.1: the 32-bit register at word `reg`; beyond the end of the BAR through the PCIE pair at address 4 * reg.
  uint32_t read(uint32_t reg);
  void write(uint32_t reg, uint32_t value);
  // A masked read-modify-write of a direct register (the caller serializes it with other writers of the same register).
  uint32_t update(uint32_t reg, uint32_t mask, uint32_t value);

  // 6.2: PCIE indirect access. An address above 32 bits uses the extended form; without an index-high register that is refused (false, and
  // a read gives 0xFFFFFFFF).
  [[nodiscard]] bool pcie_read(uint64_t address, uint32_t* value);
  [[nodiscard]] bool pcie_write(uint64_t address, uint32_t value);
  [[nodiscard]] bool pcie_read64(uint64_t address, uint64_t* value);   // low half at address, high half at address + 4
  [[nodiscard]] bool pcie_write64(uint64_t address, uint64_t value);
  // The PCIE port space: index 4 * reg on the port pair (false when no port pair was set).
  [[nodiscard]] bool pcie_port_read(uint32_t reg, uint32_t* value);
  [[nodiscard]] bool pcie_port_write(uint32_t reg, uint32_t value);

  // 6.3: another index/data pair. The pair's own lock is taken; pairs are told apart by their index word.
  uint32_t indexed_read(const IndexDataPair& pair, uint32_t index);
  void indexed_write(const IndexDataPair& pair, uint32_t index, uint32_t value);

  // 6.4: one 32-bit word of VRAM at byte offset `offset` (4-byte aligned) through MM_INDEX/MM_INDEX_HI/MM_DATA. False for a misaligned
  // offset or one above bit 62.
  [[nodiscard]] bool vram_read32(uint64_t offset, uint32_t* value);
  [[nodiscard]] bool vram_write32(uint64_t offset, uint32_t value);
  // Copies `out.size()` bytes (a multiple of 4) from VRAM at `offset`: from `aperture` (the frame-buffer BAR, may be null) for the part
  // below its length, the rest through MM_INDEX.
  [[nodiscard]] bool vram_read(uint64_t offset, ByteView out, driver::IRegisterSpace* aperture);

  // 6.5: reads every microsecond until (value & mask) == expected. The counter of `iterations` (100000 = 100 ms; ten times that under
  // emulation) restarts whenever the value read changes. False on a time-out; `last` gets the last value read.
  static constexpr uint32_t kWaitIterations = 100'000;
  [[nodiscard]] bool wait(uint32_t reg, uint32_t mask, uint32_t expected, uint32_t iterations = kWaitIterations, uint32_t* last = nullptr);

  // The register BAR's length in 32-bit words.
  uint64_t words() const { return registers_.length() / 4; }

 private:
  bool direct(uint32_t reg) const { return uint64_t{reg} < words(); }
  [[nodiscard]] bool pcie_access(uint64_t address, uint32_t* value, bool write);
  void select_vram(uint64_t offset);

  driver::IRegisterSpace& registers_;
  driver::ITimeSource& time_;
  uint32_t pcie_index_ = fixed_reg::kPcieIndex, pcie_data_ = fixed_reg::kPcieData, pcie_index_hi_ = fixed_reg::kPcieIndexHi;
  uint32_t port_index_ = 0, port_data_ = 0;
  kernel::Mutex pcie_lock_, port_lock_, mm_lock_, pair_lock_;
};

// Where the IP discovery binary was found (7.2 "Locating it").
struct DiscoveryLocation {
  enum class Source : uint8_t { kVram, kSystemMemory };
  Source source = Source::kVram;
  uint64_t offset = 0;      // VRAM byte offset, or system-memory bus address
  uint32_t bytes = 0;
  uint32_t vram_mib = 0;    // RCC_CONFIG_MEMSIZE (or RCC_HW_DEBUG on a VF that reads 0)
};
enum class LocateError : uint8_t {
  kNone,
  kPspNotReady,        // bit 31 of MP0_SMN_C2PMSG_33 never set (2000 polls, 1 ms apart)
  kNotReady,           // RCC_CONFIG_MEMSIZE reads 0xFFFFFFFF
  kNotFound,           // no signature at the default location, no scratch location, and no system-memory location
  kBadCriticalRegion,  // a VF critical-region entry of size 0 or above 16 KiB
};
struct LocateOptions {
  bool bare_metal = true;             // not a VF (the PSP is polled only on bare metal)
  bool virtual_function = false;
  uint32_t hw_debug_word = fixed_reg::kRccHwDebug;   // RCC_HW_DEBUG (NBIF 7.10: the NBIO segment 3 word 0x0801 resolved by the caller)
  // A VF whose host publishes a dynamic critical-region table: the IP discovery entry of that table.
  bool vf_critical_region = false;
  uint64_t vf_region_offset = 0;
  uint32_t vf_region_bytes = 0;
  // An APU with no carved-out VRAM: the trusted-memory region from the platform's ACPI interface (both 0: unknown).
  uint64_t tmr_offset = 0, tmr_bytes = 0;
  driver::IRegisterSpace* aperture = nullptr;   // the frame-buffer BAR for the signature probe (null: MM_INDEX only)
};
[[nodiscard]] LocateError locate_discovery(AmdCoreMmio& mmio, const LocateOptions& options, DiscoveryLocation* location);
// After a failed discovery: whether IP_DISCOVERY_VERSION reads 4 (the RAS boot status then explains the failure, 7.2 step 5 of validating).
bool discovery_failure_has_ras_status(AmdCoreMmio& mmio);

}  // namespace hardware::amd_core
