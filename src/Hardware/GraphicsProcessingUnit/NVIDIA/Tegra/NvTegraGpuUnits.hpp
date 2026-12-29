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

// The Tegra K1/X1/X2 integrated GPU's privring, mc and ltc units (docs/Hardware/Nvidia/Tegra.md 7.8; the sequences of the families they come from:
// NVE0Kepler.md 5.7, 7.3, 7.4, 14.1, 14.2 for GK20A, MaxwellPascal.md 5.4, 5.6, 6, 7.1, 7.3, 7.5, 14.1 for GM20B and GP10B).
//
//   mc       GK20A, GM20B: PMC_ENABLE = ~0; per-source masks 0x640/0x644 and arming 0x140/0x144 (Kepler/Maxwell scheme).
//            GP10B: PMC_ENABLE = ~0 and PMC_ELPG_ENABLE = ~0; EN_SET 0x160/0x164 and EN_CLEAR 0x180/0x184 (Pascal scheme).
//   privring GK20A, GM20B: the gk20a start-up (GPC2CLK bypass divider, the PRIV_RING bit of PMC_ENABLE pulsed, enumerate and start, the three ring
//            clock timeouts); the interrupt re-runs it when the ring is down (0x120058 bits 2:0). GP10B: ring master SLCG, enumerate and start,
//            the PTIMER PRI timeout. Every chip: the station error words of each station that reports one, then the acknowledge (2 s).
//   ltc      GK20A (gk104): LTCs from the FBP count and disable mask, slices from 0x17e8dc; GM20B (gm200), GP10B: from ENUM_LTC and CBC_PARAM. The init
//            writes of each chip, with GP10B's L2 stream ID. Compression is not used (no tag RAM: the GPU has no VRAM), so the tag base is 0. The
//            slice interrupts, the L2 flush and invalidate, and the ZBC table entries.
//
//   NvTegraGpuUnits units;
//   if (!units.initialize(config)) ...
//   if (units.init() != 0) ...             // after NvTegraGpu::power_up: mc, privring, ltc (MaxwellPascal.md 7 steps 2 and 4)
//   units.mc_allow(0, kGpuMcIntrPrivring | kGpuMcIntrLtc | ...);
//   units.mc_arm();
//   // the GPU instance's threaded interrupt handler:
//   units.mc_hold_off();
//   uint32_t pending = units.mc_pending(0);
//   pending &= ~units.service(pending);    // PRIVRING and LTC; the rest goes to the other units (G6, G7)
//   units.mc_arm();
//
// Thread safety: one mutex serialises every call. Calls sleep (delays, polls): call them from a thread (the threaded handler), never from the
// interrupt itself.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraGpuClock.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::nv_tegra {

// PMC_INTR bits these units own (NVE0Kepler.md 14.1, MaxwellPascal.md 5.1: same places on all three chips).
inline constexpr uint32_t kGpuMcIntrLtc = 0x02000000;
inline constexpr uint32_t kGpuMcIntrPrivring = 0x40000000;
inline constexpr uint32_t kGpuMcLeaves = 2;                // 0 = the stall tree, 1 = the non-stall tree
inline constexpr uint32_t kGpuStreamIdNone = 0xFFFFFFFF;   // no `iommus` on the node: 0x160000 is left alone (GP10B)
inline constexpr uint32_t kGpuZbcEntries = 16;             // the ZBC index field is bits 3:0
inline constexpr uint32_t kGpuMaxLtcs = 16;                // bound on a count read from the hardware (Tegra GPUs have one or two)
inline constexpr uint32_t kGpuMaxSlices = 8;
inline constexpr uint32_t kGpuPrivringErrorLog = 8;

// The LTS interrupt causes (NVE0Kepler.md 14.2, the same bits on GM20B and GP10B: MaxwellPascal.md 5.6).
namespace ltc_cause {
inline constexpr uint32_t kIdleErrorIq = 0x1, kIdleErrorCbc = 0x2, kIdleErrorTstg = 0x4, kIdleErrorDstg = 0x8, kEvictedCb = 0x10,
                          kIllegalCompstat = 0x20, kBlocklinearCb = 0x40, kEccSecError = 0x100, kEccDedError = 0x200, kDebug = 0x400,
                          kAtomicToZ = 0x800, kIllegalAtomic = 0x1000, kBlkactivityErr = 0x2000;
}

enum class NvTegraPrivringStation : uint8_t { Hub, Fbp, Gpc };

// One station's error words (MaxwellPascal.md 5.4: address, data, status at +0, +4, +8).
struct NvTegraPrivringError {
  uint32_t address = 0, data = 0, status = 0;
  NvTegraPrivringStation station = NvTegraPrivringStation::Hub;
  uint8_t index = 0;
};

// The GPU's L2 maintenance as instance memory needs it around CPU access (9.4): implemented by NvTegraGpuUnits.
class INvTegraGpuL2 {
 public:
  [[nodiscard]] virtual int l2_flush() = 0;
  [[nodiscard]] virtual int l2_invalidate() = 0;

 protected:
  constexpr INvTegraGpuL2() = default;
  ~INvTegraGpuL2() = default;
};

class NvTegraGpuUnits final : public INvTegraGpuL2 {
 public:
  struct Config {
    driver::IRegisterSpace* bar0 = nullptr;   // the GPU's BAR0 (MEM resource 0)
    driver::ITimeSource* time = nullptr;
    NvTegraGpuChip chip = NvTegraGpuChip::Gk20a;
    uint32_t stream_id = kGpuStreamIdNone;    // the first cell of the node's `iommus` (GP10B's L2 stream ID, 7.8)
  };

  // False for a chip other than GK20A, GM20B and GP10B (GV11B, GA10B: G8), a BAR0 shorter than the registers used, or no time source.
  [[nodiscard]] bool initialize(const Config& config);

  // mc, privring and ltc in that order. -ETIMEDOUT from privring_init, -ENODEV / -EIO from ltc_init; -EPERM before initialize.
  [[nodiscard]] int init();

  // --- mc
  // PMC_ENABLE = ~0 (GP10B also the ELPG enables), read back; every interrupt source of both leaves blocked and both leaves disarmed.
  void mc_init();
  // Adds or removes sources of a leaf in its per-source enable (GK20A, GM20B: 0x640 + 4 leaf; GP10B: EN_SET 0x160 / EN_CLEAR 0x180). -EINVAL for leaf >= 2.
  [[nodiscard]] int mc_allow(uint32_t leaf, uint32_t bits);
  [[nodiscard]] int mc_disallow(uint32_t leaf, uint32_t bits);
  // Hold off every interrupt (GK20A, GM20B: 0x140/0x144 = 0 and read back; GP10B: EN_CLEAR = ~0) and deliver them again (1, or EN_SET = the allowed sets).
  void mc_hold_off();
  void mc_arm();
  // PMC_INTR(leaf) (0x100 + 4 leaf); 0 for leaf >= 2.
  [[nodiscard]] uint32_t mc_pending(uint32_t leaf);
  uint32_t mc_allowed(uint32_t leaf) const { return leaf < kGpuMcLeaves ? allowed_[leaf] : 0; }

  // --- privring
  // The start-up of the chip, then a wait (2 s) until the ring command has completed: -ETIMEDOUT.
  [[nodiscard]] int privring_init();
  // Station errors logged, ring re-started if it is down (GK20A, GM20B), acknowledged. -ETIMEDOUT: the acknowledge did not complete in 2 s.
  [[nodiscard]] int privring_interrupt();

  // --- ltc
  // Reads the LTC and slice counts and writes the chip's init registers. -ENODEV: no LTC or no slice; -EIO: a count past kGpuMaxLtcs / kGpuMaxSlices
  // (a PRI error value such as 0xbadf....).
  [[nodiscard]] int ltc_init();
  // Every slice of every LTC whose bit is set in PMC_INTR_LTC (0x17c; GP10B 0x1c0): causes recorded and written back. Bits past the LTC count are
  // spurious (counted, nothing else read). Returns the union of the causes.
  uint32_t ltc_interrupt();
  // L2 flush (0x070010) and invalidate (0x070004): write 1, wait up to 2 s for bits 1:0 to read 0. -ETIMEDOUT, -EPERM before ltc_init.
  [[nodiscard]] int l2_flush() override;
  [[nodiscard]] int l2_invalidate() override;
  // ZBC table entries (GK20A: 0x17ea44.., GM20B, GP10B: 0x17e338..). -EINVAL: index >= 16 or a colour of other than 4 words; stencil: -ENODEV
  // before GP10B.
  [[nodiscard]] int zbc_color(uint32_t index, ArrayView<const uint32_t> color);
  [[nodiscard]] int zbc_depth(uint32_t index, uint32_t depth);
  [[nodiscard]] int zbc_stencil(uint32_t index, uint32_t stencil);

  // --- interrupts
  // Services the PRIVRING and LTC bits of a PMC_INTR value; returns the bits it handled.
  uint32_t service(uint32_t pending);

  uint32_t ltc_count() const { return ltc_count_; }
  uint32_t slices_per_ltc() const { return slices_; }
  uint32_t tag_base() const { return 0; }   // compression off: no tag RAM on these GPUs
  uint32_t ring_restarts() const { return ring_restarts_; }
  uint32_t privring_interrupts() const { return privring_interrupts_; }
  uint32_t ltc_interrupts() const { return ltc_interrupts_; }
  uint32_t ltc_spurious() const { return ltc_spurious_; }
  uint32_t ltc_causes() const { return ltc_causes_; }     // every cause seen since initialize
  // The last privring station errors, oldest first (at most kGpuPrivringErrorLog).
  uint32_t privring_error_count() const { return error_count_; }
  const NvTegraPrivringError& privring_error(uint32_t i) const { return errors_[(error_next_ + kGpuPrivringErrorLog - error_count_ + i) % kGpuPrivringErrorLog]; }

 private:
  uint32_t read(uint32_t offset) { return config_.bar0->read32(offset); }
  void write(uint32_t offset, uint32_t value) { config_.bar0->write32(offset, value); }
  void mask(uint32_t offset, uint32_t clear, uint32_t set) { write(offset, (read(offset) & ~clear) | set); }
  bool pascal() const { return config_.chip == NvTegraGpuChip::Gp10b; }
  bool gk20a() const { return config_.chip == NvTegraGpuChip::Gk20a; }
  void mc_program(uint32_t leaf);
  void privring_start();
  void log_stations(NvTegraPrivringStation station, uint32_t base, uint32_t bits, uint32_t count);
  [[nodiscard]] int l2_op(uint32_t offset);
  void ltc_slice_interrupt(uint32_t ltc, uint32_t slice);
  uint32_t service_locked(uint32_t pending);
  [[nodiscard]] int privring_interrupt_locked();
  uint32_t ltc_interrupt_locked();

  Config config_;
  bool initialized_ = false;
  bool ltc_ready_ = false;
  kernel::Mutex mutex_;
  uint32_t allowed_[kGpuMcLeaves] = {};
  bool armed_ = false;
  uint32_t ltc_count_ = 0, slices_ = 0;
  uint32_t ring_restarts_ = 0, privring_interrupts_ = 0, ltc_interrupts_ = 0, ltc_spurious_ = 0, ltc_causes_ = 0;
  NvTegraPrivringError errors_[kGpuPrivringErrorLog];
  uint32_t error_next_ = 0, error_count_ = 0;
};

}  // namespace hardware::nv_tegra
