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

// The master control block of Maxwell and Pascal (docs/Hardware/Nvidia/MaxwellPascal.md sections 4, 5.1, 6, 7.1, 15 and 16): unit enables and
// resets through PMC_ENABLE, the two interrupt schemes (GK20A-style allow mask plus arm bit; Pascal's EN_SET / EN_CLEAR), the service frame
// around every interrupt, the decode of PMC_INTR into units, and the MSI re-arm.
//
//   NvMaxwellInterrupts irq(chip, bar0);
//   if (NvMaxwellStatus s = nvmaxwell_mc_init(chip, bar0); s != NvMaxwellStatus::Ok) [[unlikely]] return s;   // every bit blocked
//   irq.allow(0, reg::kIntrPfifo | reg::kIntrLtc);                         // once the units are set up (7.1 step 3)
//   irq.arm();                                                             // 7.1 step 4
//   // fast routine:  const NvMaxwellPending p = irq.begin_service();  ... hand each unit its bits ...  irq.end_service();
//
// Concurrency: begin_service() / end_service() run in the interrupt routine and touch only registers and the atomic copies of the allowed
// masks. allow() and block() may run on any thread at the same time as the routine: each publishes the new mask first and then writes the
// hardware, and end_service() checks after its own write whether a mask changed meanwhile and writes again, so the hardware always ends at
// the published masks. Two threads calling allow()/block() for the same leaf at once are also safe (the same re-check). PMC_ENABLE
// read-modify-writes (nvmaxwell_pmc_*) are NOT synchronized: the device calls them under its own lock (bring-up, recovery, resets).
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellStatus.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::nv_maxwell {

// 7.1 steps 1 and 2: every unit out of reset (PMC_ENABLE all-ones, read back), GP10B's ELPG enable, every interrupt bit blocked.
// DeviceLost when PMC_ENABLE reads back all-ones... a dead GPU reads all-ones too, so PMC_BOOT_0 is read first and must not be.
[[nodiscard]] NvMaxwellStatus nvmaxwell_mc_init(const NvMaxwellChip& chip, driver::IRegisterSpace& bar0);

// PMC_ENABLE changes with the read-back of section 6. `bits` must be non-zero.
[[nodiscard]] NvMaxwellStatus nvmaxwell_pmc_disable(driver::IRegisterSpace& bar0, uint32_t bits);
[[nodiscard]] NvMaxwellStatus nvmaxwell_pmc_enable(driver::IRegisterSpace& bar0, uint32_t bits);
// Disable, wait `hold_us`, enable (each with the read-back): a unit reset through PMC_ENABLE (15).
[[nodiscard]] NvMaxwellStatus nvmaxwell_pmc_reset(driver::IRegisterSpace& bar0, driver::ITimeSource& time, uint32_t bits, uint64_t hold_us);
// The GP107/GP108 quirk of section 16 (7.9 step 1): GR held in reset for 50 ms before PGRAPH init. Ok without doing anything on other chips.
inline constexpr uint64_t kGrResetQuirkUs = 50'000;
[[nodiscard]] NvMaxwellStatus nvmaxwell_gr_reset_quirk(const NvMaxwellChip& chip, driver::IRegisterSpace& bar0, driver::ITimeSource& time);

// Section 4: the MSI re-arm at the end of an interrupt (config byte 0x68 = 0xff on GM107..GM206, config dword 0x704 = 0 on Pascal dGPUs,
// nothing on Tegra), written through the BAR0 mirror of the configuration space.
void nvmaxwell_msi_rearm(const NvMaxwellChip& chip, driver::IRegisterSpace& bar0);

// The pending bits of both trees, as read at the start of a service.
struct NvMaxwellPending {
  uint32_t leaf[2] = {0, 0};   // 0 = stall tree (0x000100), 1 = non-stall tree (0x000104)
  bool dead = false;           // a leaf read all-ones: the GPU is gone, nothing is handled
};

class NvMaxwellInterrupts {
 public:
  NvMaxwellInterrupts(const NvMaxwellChip& chip, driver::IRegisterSpace& bar0) : pascal_(chip.mc != NvMaxwellMc::Gk20a), chip_(chip), bar0_(bar0) {}

  // 7.1 step 3: lets `bits` of `leaf` (0 or 1) through. Maxwell: the allow mask 0x640 + 4*leaf; Pascal: EN_SET 0x160 + 4*leaf.
  void allow(uint32_t leaf, uint32_t bits);
  // Stops `bits` of `leaf`. Maxwell: the allow mask; Pascal: EN_CLEAR 0x180 + 4*leaf.
  void block(uint32_t leaf, uint32_t bits);
  uint32_t allowed(uint32_t leaf) const { return leaf < 2 ? allowed_[leaf].load() : 0; }

  // 7.1 step 4: delivery on. Maxwell: 0x140 = 1, 0x144 = 1, read 0x140. Pascal: the allowed masks to EN_SET (the set/clear writes take
  // effect directly, so this only matters after a hold_off()).
  void arm();
  // Delivery off. Maxwell: 0x140 = 0, 0x144 = 0, read 0x140 back. Pascal: 0xffffffff to EN_CLEAR of both leaves.
  void hold_off();

  // The service frame of 7.1: hold off, read 0x000100 and 0x000104. The caller then handles every unit whose bits are set.
  NvMaxwellPending begin_service();
  // Re-arm with the allowed masks (Maxwell: 0x140/0x144 = 1; Pascal: EN_SET with the saved masks), then the MSI re-arm of section 4.
  void end_service();

 private:
  void publish_mask(uint32_t leaf);   // writes the GK20A-style allow mask until it matches the published value
  void set_pascal(uint32_t leaf);     // writes EN_SET, then corrects for a mask changed meanwhile

  // One allow mask, shared between allow()/block() callers on any core and the interrupt service frame. It is a lock-free word rather
  // than a Synchronized<T>: end_service() runs in the fast interrupt routine, which must not take a lock that a thread interrupted on the
  // same core may hold. Only these three operations touch it; the register is written from the published value afterwards.
  class AtomicMask {
   public:
    uint32_t load() const { return __atomic_load_n(&bits_, __ATOMIC_ACQUIRE); }
    void add(uint32_t bits) { (void)__atomic_fetch_or(&bits_, bits, __ATOMIC_ACQ_REL); }
    void remove(uint32_t bits) { (void)__atomic_fetch_and(&bits_, ~bits, __ATOMIC_ACQ_REL); }

   private:
    uint32_t bits_ = 0;
  };

  bool pascal_;
  NvMaxwellChip chip_;
  driver::IRegisterSpace& bar0_;
  AtomicMask allowed_[2];
};

// The units named by the PMC_INTR bits of one leaf (5.1). Engines that PTOP lists (GR, CE, NVDEC, NVENC, SEC2) carry their interrupt bit
// from PTOP (`engine_bits`, one bit number per engine, as K2 decodes it); the fixed units have their fixed bits.
enum class NvMaxwellUnit : uint8_t { Pfifo, ReplayableFault, Therm, Ptimer, GpioI2c, Pmu, Ltc, Disp, Pfb, Pbus, Privring, Software, Count };
struct NvMaxwellUnitsPending {
  uint32_t units = 0;       // bit (1 << NvMaxwellUnit)
  uint64_t engines = 0;     // bit i = engine_bits[i] is pending
  uint32_t unclaimed = 0;   // pending bits no unit and no engine owns: block them, as for every bit that is not understood
  bool has(NvMaxwellUnit unit) const { return (units >> static_cast<uint32_t>(unit)) & 1; }
};
// `engine_bits` holds at most 64 entries; a bit number above 31 is ignored. The replayable fault bit (9) and the SW bit (31) are units only
// on Pascal; before Pascal they are unclaimed unless PTOP names an engine there.
NvMaxwellUnitsPending nvmaxwell_decode_pending(const NvMaxwellChip& chip, uint32_t pending, ArrayView<const uint8_t> engine_bits);

}  // namespace hardware::nv_maxwell
