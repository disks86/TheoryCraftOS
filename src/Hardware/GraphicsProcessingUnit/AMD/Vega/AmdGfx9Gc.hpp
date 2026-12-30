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

// The graphics core (GC 9.x) register layer of docs/Hardware/AMD/Vega.md sections 6 and 7.5-7.8, 15.6:
//   - SOC15 addressing of the GC, SDMA, MMHUB, ATHUB, SMUIO and PWR registers from the chip's bases (4.2);
//   - the GRBM_GFX_INDEX and GRBM_GFX_CNTL selections of 6.1 as scoped objects that hold the selection lock and restore broadcast / 0;
//   - the RLC path of 6.2 for a virtual function (through AmdgpuCore's RLCG), plain MMIO on bare metal;
//   - RLC safe mode with nesting (6.3), the GPU clock counter (6.4), golden-table application (6.5);
//   - constants init (7.5 step 3), RB and CU discovery (7.5, 11.8), SH_MEM and GDS per VMID, the SQ configuration;
//   - CP graphics / MEC halt and start (7.6), RLC stop and start (7.7 steps 2, 3, 9, 10), the clear-state buffer address (7.7 step 4);
//   - the graphics soft reset (15.6) and the GFXOFF exit poll (15.5).
//
// Locking: one kernel::Mutex for GRBM_GFX_INDEX, one for GRBM_GFX_CNTL, one for the safe-mode count and one for the GPU clock capture. A
// selection holds its lock for its whole lifetime and may be held across waits; take the index selection before the queue selection when
// both are needed.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreSriov.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9Chip.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9Golden.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9Registers.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_gfx9 {

inline constexpr uint32_t kBroadcast = 0xFFFFFFFFu;          // "all" for an SE, SH or instance index (6.1)
inline constexpr uint32_t kGrbmGfxIndexBroadcast = 0xE0000000u;
inline constexpr uint64_t kUsualTimeoutUs = 100'000;          // the "usual timeout" of 6.3 / 7.7 (100 ms)
inline constexpr uint64_t kCpSettleUs = 50;                  // 7.6, 7.7 step 10, 15.6
inline constexpr uint32_t kAldebaranXnackMec = 98;           // 15.4 SQ config: MEC firmware version
inline constexpr uint32_t kRlcDebugBuild = 0x108, kRlcDebugTimerInterval = 0x9C4, kRlcDebugIdleGap = 0x100;   // 16, debug RLC microcode

enum class GcStatus : uint8_t {
  kOk,
  kTimeout,
  kRlcRefused,      // the RLCG path reported an error (6.2)
  kBadRegister,     // a segment the block does not have
  kBadArgument,
};

// What GFXOFF control the caller (the SMU owner) provides for the clock capture of 6.4. Both calls nest.
class IGfxoffControl {
 public:
  virtual void disallow_gfxoff() = 0;
  virtual void allow_gfxoff() = 0;

 protected:
  constexpr IGfxoffControl() = default;
  ~IGfxoffControl() = default;
};

// GRBM_GFX_INDEX value of 6.1.
constexpr uint32_t grbm_gfx_index_value(uint32_t se, uint32_t sh, uint32_t instance) {
  using namespace reg::gc;
  uint32_t value = 0;
  value |= instance == kBroadcast ? kGrbmGfxIndex_InstanceBroadcastWrites.place(1) : kGrbmGfxIndex_InstanceIndex.place(instance);
  value |= sh == kBroadcast ? kGrbmGfxIndex_ShBroadcastWrites.place(1) : kGrbmGfxIndex_ShIndex.place(sh);
  value |= se == kBroadcast ? kGrbmGfxIndex_SeBroadcastWrites.place(1) : kGrbmGfxIndex_SeIndex.place(se);
  return value;
}
// GRBM_GFX_CNTL value of 6.1 (ME 0 graphics, 1 MEC1, 2 MEC2).
constexpr uint32_t grbm_gfx_cntl_value(uint32_t me, uint32_t pipe, uint32_t queue, uint32_t vmid) {
  using namespace reg::gc;
  return kGrbmGfxCntl_Meid.place(me) | kGrbmGfxCntl_Pipeid.place(pipe) | kGrbmGfxCntl_Queueid.place(queue) | kGrbmGfxCntl_Vmid.place(vmid);
}

// 7.5 step 3.2 / 11.8 results.
struct GcConfig {
  uint32_t shader_engines = 0;    // max_shader_engines
  uint32_t sh_per_se = 0;
  uint32_t cu_per_sh = 0;         // max CUs per SH (16 maximum)
  uint32_t rb_per_se = 0;         // max backends per SE
};
struct CuInfo {
  uint32_t bitmap[4][4] = {};     // [se mod 4][sh + (se / 4)] as 11.8 says for Arcturus
  uint32_t active_cus = 0;
  uint32_t ao_cu_mask = 0;        // SE 0-1, SH 0-1 at bit se * 16 + sh * 8
  uint32_t always_on_lb_mask = 0; // the RLC_LB_ALWAYS_ACTIVE_CU_MASK candidates (15.3): see always_on_count
};

// 14.4: the CP interrupt sources the kernel enables (client GRBM_CP 0x14).
enum class CpInterrupt : uint8_t {
  kEndOfPipe,               // source 181, TIME_STAMP_INT_ENABLE
  kBadOpcode,               // 183, OPCODE_ERROR_INT_ENABLE
  kPrivilegedRegister,      // 184, PRIV_REG_INT_ENABLE
  kPrivilegedInstruction,   // 185, PRIV_INSTR_INT_ENABLE (graphics ring register only)
  kEccError,                // 197, CP_ECC_ERROR_INT_ENABLE
};
inline constexpr uint32_t kCpInterruptGraphics = 0xFFFFFFFFu;   // `pipe` value naming CP_INT_CNTL_RING0 instead of a MEC1 pipe

class AmdGfx9Gc {
 public:
  // `rlcg` is the RLC path for a virtual function (6.2); null on bare metal.
  AmdGfx9Gc(amd_core::AmdCoreMmio& mmio, Chip chip, const Bases& bases, amd_core::AmdCoreRlcg* rlcg = nullptr)
      : mmio_(mmio), chip_(chip), bases_(bases), rlcg_(rlcg) {}
  AmdGfx9Gc(const AmdGfx9Gc&) = delete;
  AmdGfx9Gc& operator=(const AmdGfx9Gc&) = delete;

  Chip chip() const { return chip_; }
  bool virtual_function() const { return rlcg_ != nullptr; }
  const Bases& bases() const { return bases_; }
  driver::ITimeSource& time() const { return mmio_.time(); }
  amd_core::AmdCoreMmio& mmio() const { return mmio_; }

  // Word (dword) addresses of GC registers, and of a register of another block. False for a segment the block does not have.
  [[nodiscard]] bool gc_word(reg::Reg r, uint32_t* word) const;
  [[nodiscard]] bool golden_word(const golden::Entry& entry, uint32_t* word) const;
  [[nodiscard]] bool smuio_word(reg::Reg r, uint32_t* word) const;
  [[nodiscard]] bool pwr_word(reg::Reg r, uint32_t* word) const;

  uint32_t read(reg::Reg r);
  void write(reg::Reg r, uint32_t value);
  uint32_t update(reg::Reg r, uint32_t mask, uint32_t value);
  // A write that a VF must send through the RLC (6.2); plain MMIO on bare metal.
  [[nodiscard]] GcStatus write_rlc(reg::Reg r, uint32_t value);
  [[nodiscard]] GcStatus update_rlc(reg::Reg r, uint32_t mask, uint32_t value);

  // 6.1: a scoped GRBM_GFX_INDEX selection. Restores broadcast (0xE0000000) when destroyed.
  class IndexSelection {
   public:
    IndexSelection(AmdGfx9Gc& gc, uint32_t se, uint32_t sh, uint32_t instance);
    ~IndexSelection();
    IndexSelection(const IndexSelection&) = delete;
    IndexSelection& operator=(const IndexSelection&) = delete;
    // Moves the selection while holding the lock.
    void select(uint32_t se, uint32_t sh, uint32_t instance);

   private:
    AmdGfx9Gc& gc_;
  };
  // 6.1: a scoped GRBM_GFX_CNTL selection. Restores 0 when destroyed.
  class QueueSelection {
   public:
    QueueSelection(AmdGfx9Gc& gc, uint32_t me, uint32_t pipe, uint32_t queue, uint32_t vmid);
    ~QueueSelection();
    QueueSelection(const QueueSelection&) = delete;
    QueueSelection& operator=(const QueueSelection&) = delete;
    void select(uint32_t me, uint32_t pipe, uint32_t queue, uint32_t vmid);

   private:
    AmdGfx9Gc& gc_;
  };

  // 6.3: RLC safe mode. Nested calls count; only the outermost sends the messages. enter() fails (and does not count) on a timeout.
  [[nodiscard]] GcStatus enter_safe_mode();
  void exit_safe_mode();
  uint32_t safe_mode_depth() const { return safe_mode_depth_; }

  // 6.4: the 64-bit GPU clock counter. `gfxoff` may be null when GFXOFF is not in use.
  uint64_t gpu_clock_counter(IGfxoffControl* gfxoff);

  // 6.5: applies one golden table. Entries of a block or SDMA engine the chip does not have are skipped and counted in `skipped`.
  [[nodiscard]] GcStatus apply_golden(ArrayView<const golden::Entry> table, uint32_t* skipped = nullptr);
  // Applies every table of golden_order() for the step (by companion name).
  [[nodiscard]] GcStatus apply_golden_step(GoldenStep step, uint32_t die_id);

  // 5.3: the GB_ADDR_CONFIG the driver uses (reads the register on the chips that need it).
  uint32_t read_gb_addr_config();

  // 7.5 step 3.1 (GRBM_CNTL.READ_TIMEOUT = 0xFF; skipped on an Aldebaran VF).
  [[nodiscard]] GcStatus init_grbm_read_timeout();
  // 7.5 step 3.2: the active RB mask, (s * sh_per_se + h) * rb_per_sh bits.
  uint32_t read_active_rb_mask(const GcConfig& config);
  // 11.8: CU discovery with a user disable mask per SE/SH (`disable_masks[se * sh_per_se + sh]`, may be empty).
  CuInfo read_cu_info(const GcConfig& config, ArrayView<const uint32_t> disable_masks);
  // 7.5 steps 3.5-3.8: SH_MEM per VMID and GDS clears.
  [[nodiscard]] GcStatus init_vmid_apertures(bool retry_disable);
  // 7.5 step 3.9 / 15.4: the SQ configuration (SQ_CONFIG barrier wait on GC 9.4.1; SQ_CONFIG1 XNACK check on GC 9.4.2 with MEC >= 98).
  void init_sq_config(bool compiler_inserts_barrier_wait, uint32_t mec_version);
  // 7.5 step 4: TCP hash configuration from the DF settings (GC 9.4.1, 9.4.2).
  void init_tcp_hash(bool hash_64k, bool hash_2m, bool hash_1g);

  // 7.6.
  // A refused or timed-out RLC-path write (on a VF) is returned; the 50 us wait is made in every case.
  [[nodiscard]] GcStatus cp_gfx_enable(bool enable);
  [[nodiscard]] GcStatus cp_compute_enable(bool enable);
  // 7.7 step 2: stop the RLC, the GUI-idle interrupts off, wait for the serdes. A serdes timeout is returned (the caller logs it).
  [[nodiscard]] GcStatus rlc_stop(const GcConfig& config);
  // 7.7 step 10.
  void rlc_start(bool discrete);
  // 16 (debug RLC microcode): when RLC_GPM_GENERAL_6 reads 0x108 (a debug RLC build), writes the values it expects,
  // RLC_GPM_TIMER_INT_3 = 0x9C4 (a 100 us timer) and RLC_GPM_GENERAL_12 = 0x100 (the idle wptr / rptr gap), and returns true; any
  // other build is left alone (false). Called after rlc_start only when the bring-up asks for it (the document's debug build option).
  bool program_rlc_debug_build();
  void gui_idle_interrupts(bool enable);
  // 7.7 step 4.
  [[nodiscard]] GcStatus program_csb(uint64_t address, uint32_t bytes);

  // 14.4: one enable bit in CP_INT_CNTL_RING0 (`pipe` = kCpInterruptGraphics) or CP_ME1_PIPEp_INT_CNTL (MEC1 pipe 0-3; the KFD owns
  // the others). kBadArgument for a pipe above 3, for the privileged-instruction source on a MEC pipe, and for the graphics register on a
  // chip without a graphics pipe.
  [[nodiscard]] GcStatus set_cp_interrupt(CpInterrupt source, uint32_t pipe, bool enable);
  // 7.5 step 8: the privileged-register, privileged-instruction and bad-opcode interrupts of the graphics ring (nothing to do, kOk, on
  // the compute-only chips).
  [[nodiscard]] GcStatus enable_cp_fault_interrupts(bool enable);

  // 15.6 graphics soft reset: the reset bits the status registers ask for (0 when idle).
  uint32_t soft_reset_bits();
  // Carries out the soft reset (stop the RLC, halt the CP, pulse the bits). Returns the bits that were pulsed.
  uint32_t soft_reset(const GcConfig& config);
  void rlc_soft_reset();

  // 15.5: wait until GFXOFF has been left (PWR_GFXOFF_STATUS == 2). Raven family: 1 ms polls, no timeout in the reference driver (this
  // implementation stops after `raven_limit_ms` and reports it); Renoir family: 500 ms.
  [[nodiscard]] GcStatus wait_gfxoff_exit(uint32_t raven_limit_ms = 1000);

  // Polls a GC register every `interval_us` until (value & mask) == expected; false after `timeout_us` (or for a missing segment).
  [[nodiscard]] bool poll(reg::Reg r, uint32_t mask, uint32_t expected, uint64_t timeout_us, uint64_t interval_us);

 private:
  [[nodiscard]] bool block_word(ArrayView<const uint32_t> bases, reg::Reg r, uint32_t* word) const;
  void write_grbm_gfx_index(uint32_t value);
  void write_grbm_gfx_cntl(uint32_t value);

  amd_core::AmdCoreMmio& mmio_;
  Chip chip_;
  Bases bases_;
  amd_core::AmdCoreRlcg* rlcg_;
  kernel::Mutex index_mutex_;
  kernel::Mutex cntl_mutex_;
  kernel::Mutex safe_mode_mutex_;
  kernel::Mutex clock_mutex_;
  uint32_t safe_mode_depth_ = 0;
};

}  // namespace hardware::amd_gfx9
