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

// Register access of a Radeon from R100 to Sea Islands (docs/Hardware/AMD/RadeonKmsCore.md sections 5.1, 5.2 and 6): the direct and
// MM_INDEX/MM_DATA paths of the register aperture, the PLL index/data pair with its three errata, every other index/data pair of
// section 5.2, the "golden" register sequences of 6.3, and the ATOM BIOS host over all of them.
//
// Locking (section 5.2: "each pair needs its own lock"): one kernel::Mutex for the MM_INDEX pair, one for the PLL pair, one per other
// pair. A pair's lock is held from the index write to the last data access, so another thread can never use the pair in between. The
// locks are mutexes: everything here runs in threads, never in an interrupt routine (the routines of the family units read their
// status registers with direct accesses below the mapped size, which take no lock). The PLL path may wait 5 ms (RV100, RS100, RS200)
// with its lock held, through the ITimeSource it was given.
//
// The space is the register BAR as a driver::IRegisterSpace (an MmioRegisterSpace in the kernel, a RegisterModel in tests). It must
// cover at least 0x10000 bytes (section 4): valid() says whether it does, and nothing is touched otherwise.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonFamily.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_radeon {

// The index/data pairs of section 5.2 (MM and PLL have their own calls).
enum class IndexSpace : uint8_t {
  Pcie,         // 0x0030/0x0034, RV370 to R5xx PCIE: index = register AND the chip's mask (set_pcie_index_mask)
  McRs400,      // 0x0168/0x016c, RS400 and RS480
  McRs600,      // 0x0070/0x0074, RS600
  McRs690,      // 0x0078/0x007c, RS690 and RS740
  McRv515,      // 0x0070/0x0074, RV515 and R520 to R580
  McRs780,      // 0x28f8/0x28fc, RS780 and RS880 (the RS690 protocol)
  PciePort,     // 0x0038/0x003c, R600 and later: index, read back, data
  Rcu,          // 0x0100/0x0104, R600 and later: index = register AND 0x1fff
  UvdContext,   // 0xf4a0/0xf4a4, chips with UVD: index = register AND 0x1ff
  Smc,          // 0x0200/0x0204, Trinity (Aruba) and later
  Cg,           // 0x08f8/0x08fc, Evergreen and later: index = register AND 0xffff
  PifPhy0,      // 0x0008/0x000c, Evergreen and later: index = register AND 0xffff
  PifPhy1,      // 0x0010/0x0014, Evergreen and later
  CikPcie,      // 0x0038/0x003c, Sea Islands: index, read index back, data, read data back after a write
  Didt,         // 0xca00/0xca04, Sea Islands
};
inline constexpr uint32_t kIndexSpaceCount = static_cast<uint32_t>(IndexSpace::Didt) + 1;
const char* index_space_name(IndexSpace space);
// The memory-controller pair this chip has (section 5.2), or false for chips whose memory controller is directly mapped.
[[nodiscard]] bool memory_controller_space(const AmdRadeonChip& chip, IndexSpace* out);

// One triple of a golden register table (section 6.3).
struct GoldenRegister {
  uint32_t reg;
  uint32_t and_mask;
  uint32_t or_value;
};

class AmdRadeonRegisterAccess {
 public:
  // Register offsets this class uses (section 5.1).
  static constexpr uint32_t kMmIndex = 0x0000, kMmData = 0x0004;
  static constexpr uint32_t kClockCntlIndex = 0x0008, kClockCntlData = 0x000c;
  static constexpr uint32_t kCrtcGenCntl = 0x0050;
  static constexpr uint32_t kConfigCntl = 0x00e0;
  static constexpr uint32_t kPllIndexMask = 0x3f, kPllWriteEnable = 0x80;
  static constexpr uint32_t kRevisionMask = 0x000f0000, kRevisionA11 = 0;   // CONFIG_CNTL revision field, the R300 A11 code
  static constexpr uint64_t kPllDelayUs = 5000;                             // RV100, RS100, RS200

  // `space` is the register aperture; it must outlive this object.
  AmdRadeonRegisterAccess(driver::IRegisterSpace& space, const AmdRadeonChip& chip, driver::ITimeSource& time);
  AmdRadeonRegisterAccess(const AmdRadeonRegisterAccess&) = delete;
  AmdRadeonRegisterAccess& operator=(const AmdRadeonRegisterAccess&) = delete;

  // The aperture is at least 0x10000 bytes (section 4).
  bool valid() const { return space_.length() >= AmdRadeonChip::kMinRegisterAperture; }
  const AmdRadeonChip& chip() const { return chip_; }
  driver::IRegisterSpace& space() { return space_; }
  driver::ITimeSource& time() { return time_; }

  // --- 6.1: a register below the mapped size directly, anything else through MM_INDEX/MM_DATA under the MM lock. Offsets are bytes
  // and dword aligned: a misaligned offset (a caller's mistake; every register is 32 bits) is not accessed, reads all-ones and is
  // counted in rejected().
  uint32_t read(uint32_t reg);
  void write(uint32_t reg, uint32_t value);
  uint32_t update(uint32_t reg, uint32_t mask, uint32_t value);   // masked read-modify-write; returns the old value
  // Always through MM_INDEX/MM_DATA, even inside the aperture: the cursor show/hide writes (6.1 step 3, 12.13).
  uint32_t read_through_index(uint32_t reg);
  void write_through_index(uint32_t reg, uint32_t value);
  uint32_t rejected() const { return __atomic_load_n(&rejected_, __ATOMIC_RELAXED); }

  // --- 5.2 / 6.1 step 5: the I/O-port path. `io` is the chip's I/O BAR as a register space whose offsets are port offsets from the
  // BAR's base (in the kernel an x86 port space: integration request R1 of the status file; a RegisterModel in tests). Null: none.
  // Set once, before any io_ call; the space must outlive this object.
  void set_io_space(driver::IRegisterSpace* io) { io_ = io; }
  bool has_io() const { return io_ != nullptr; }
  // A register offset below the I/O BAR's size directly, anything else through port base + 0 (index) and + 4 (data) under the I/O
  // lock. False (and nothing touched) without an I/O BAR or for a misaligned offset (counted in rejected()).
  [[nodiscard]] bool io_read(uint32_t reg, uint32_t* value);
  [[nodiscard]] bool io_write(uint32_t reg, uint32_t value);

  // --- 6.2: the PLL registers of legacy chips and R500 (register numbers 0 to 0x3f).
  uint32_t pll_read(uint32_t reg);
  void pll_write(uint32_t reg, uint32_t value);
  uint32_t pll_update(uint32_t reg, uint32_t mask, uint32_t value);
  // 12.3 step 5: CLOCK_CNTL_INDEX bits 9:8 = `set` (the pixel PLL divider set the CRTC uses), as a masked write of the whole
  // register under the PLL lock, followed by the after-index erratum (the RV200/RS200 dummy reads).
  void select_pll_divider_set(uint32_t set);
  // Whether the R300 A11 clock-gating erratum applies: an R300 whose CONFIG_CNTL revision field is the A11 code. Read once, at the
  // first PLL access (or here).
  bool r300_a11();
  // LegacyDisplay 5 step 5 (RV410 after an LVDS mode set): CLOCK_CNTL_INDEX = 0, under the PLL lock so that no PLL access of another
  // thread is between its index and data accesses.
  void pll_park_index();
  // LegacyDisplay 9.6 (TV PLL lock test): PLL register `reg` selected in CLOCK_CNTL_INDEX (read, no write enable) and the after-index
  // erratum applied, then `body(space)` run with the PLL lock still held, so it can touch CLOCK_CNTL_DATA byte by byte.
  template <typename Body>
  void with_pll_selected(uint32_t reg, Body&& body) {
    (void)r300_a11();
    kernel::ScopedMutex guard(pll_lock_);
    space_.write8(kClockCntlIndex, static_cast<uint8_t>(reg & kPllIndexMask));
    pll_after_index();
    body(space_);
  }

  // --- 5.2: the other pairs.
  uint32_t indexed_read(IndexSpace space, uint32_t reg);
  void indexed_write(IndexSpace space, uint32_t reg, uint32_t value);
  uint32_t indexed_update(IndexSpace space, uint32_t reg, uint32_t mask, uint32_t value);
  // The per-chip mask of the RV370-to-R5xx PCIE index (the family document gives it). 0xffffffff until set.
  void set_pcie_index_mask(uint32_t mask) { pcie_mask_ = mask; }

  // --- 6.3: a golden register table, in order.
  void program_golden(ArrayView<const GoldenRegister> table);

 private:
  struct Pair {
    uint16_t index, data;
  };
  static Pair pair_of(IndexSpace space);
  uint32_t index_value(IndexSpace space, uint32_t reg, bool write) const;
  void pll_after_index();
  void pll_after_data();
  uint32_t pll_read_locked(uint32_t reg);
  void pll_write_locked(uint32_t reg, uint32_t value);
  uint32_t indexed_read_locked(IndexSpace space, uint32_t reg);
  void indexed_write_locked(IndexSpace space, uint32_t reg, uint32_t value);

  driver::IRegisterSpace& space_;
  AmdRadeonChip chip_;
  driver::ITimeSource& time_;
  driver::IRegisterSpace* io_ = nullptr;
  uint32_t pcie_mask_ = 0xffffffffu;
  int8_t r300_a11_ = -1;   // -1 not read yet
  uint32_t rejected_ = 0;
  kernel::Mutex mm_lock_;
  kernel::Mutex io_lock_;
  kernel::Mutex pll_lock_;
  kernel::Mutex pair_locks_[kIndexSpaceCount];
};

// The ATOM BIOS interpreter's view of the card (the existing hardware::AtomBios takes an IAtomHost): registers by dword index through
// the access paths above, the memory controller through the chip's MC pair (0 and a counted miss on chips that have none, as the
// interpreter expects), PLL registers through the PLL pair on chips before R600 (likewise 0 elsewhere), and delays through the time
// source.
class AmdRadeonAtomHost final : public IAtomHost {
 public:
  explicit AmdRadeonAtomHost(AmdRadeonRegisterAccess& access) : access_(access) {}
  uint32_t read_register(uint32_t reg) override;
  void write_register(uint32_t reg, uint32_t value) override;
  uint32_t read_mc(uint32_t reg) override;
  void write_mc(uint32_t reg, uint32_t value) override;
  uint32_t read_pll(uint32_t reg) override;
  void write_pll(uint32_t reg, uint32_t value) override;
  void delay_us(uint32_t microseconds) override;
  // 6.1: the "IIO" register accesses of the BIOS's indirect I/O programs (dword register index), through the I/O BAR when the chip has
  // one, else through the memory aperture (the fallback the reference driver takes). The existing interpreter routes IIO reads and
  // writes through read_register/write_register; integration request R2 asks for an IAtomHost hook that reaches these.
  uint32_t read_io(uint32_t reg);
  void write_io(uint32_t reg, uint32_t value);
  void delay_ms(uint32_t milliseconds) override;
  uint64_t now_us() override;
  // MC or PLL accesses the chip could not serve (the interpreter goes on with 0, as the Linux driver's callbacks do).
  uint32_t unserved() const { return unserved_; }

 private:
  bool pll_available() const { return access_.chip().before(Family::R600); }
  AmdRadeonRegisterAccess& access_;
  uint32_t unserved_ = 0;
};

}  // namespace hardware::amd_radeon
