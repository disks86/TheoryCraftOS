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

// The register-level graphics-core steps of GFX10.3 that run before the command processor (docs/Hardware/AMD/Navi2x.md sections 6, 6.1,
// 7.3 to 7.5, 7.8 and 7.9):
//   - the GRBM_GFX_INDEX instance selection and the GRBM_GFX_CNTL queue / VMID selection, as scoped objects under one lock each, that put
//     the broadcast value (0xE0000000) or 0 back when they end (6, Navi1x.md 6.3 and 6.4);
//   - RLC safe mode (6, Navi1x.md 6.5);
//   - the golden registers (7.4);
//   - the GRBM CAM of the remapped user-mode registers, with the "already programmed" probe on the discrete chips (6.1);
//   - the constants: GRBM_CNTL, the GB_ADDR_CONFIG decode, the shader-array, render-backend, WGP and L2-channel maps, DB_RING_CONTROL, the
//     per-VMID shader-memory apertures, the debugger trap and the GDS clears (7.5);
//   - the Navi 21 binner workaround (7.8) and the power brake (7.9).
//
// Registers are reached through amd_core::AmdCoreMmio (dword indices; beyond the mapped BAR through PCIE_INDEX2 / PCIE_DATA2). The
// addresses are those of AmdNavi2xRegisters.hpp: the GC bases of every chip with a base header (4.2). A chip whose discovered GC bases
// differ (GC 10.3.6, 10.3.7) passes them to the constructor and every GC register is moved by the difference.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreDiscovery.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xChip.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xRegisters.hpp"
#include "Kernel/Sync.hpp"

namespace hardware::amd_navi2x {

enum class GfxStatus : uint8_t {
  kOk,
  kSafeModeTimeout,   // RLC_SAFE_MODE.CMD never read 0 within 100 ms
  kDeviceLost,        // a register read all-ones where that cannot be a value (the device fell off the bus)
  kBadTopology,       // GB_ADDR_CONFIG or the discovery input describe more engines / arrays than the hardware has
  kNotSupported,      // the chip has no such step (for example the binner workaround on another chip)
  kTimeout,           // a status the step waits for never came (100 ms)
  kBadArgument,       // an address or size the hardware cannot take
};
const char* gfx_status_name(GfxStatus status);

inline constexpr uint32_t kGrbmBroadcast = 0xE0000000u;   // SE, SA and instance broadcast
inline constexpr uint32_t kSafeModePolls = 100000;        // 1 us steps, 100 ms (also the RLC and CP waits of 7.6, 7.7)
inline constexpr uint32_t kRlcPgCntlSmuHandshakeDisable = 1u << 23;   // 7.6: bit 23 of RLC_PG_CNTL
inline constexpr uint32_t kMaxShaderEngines = 4;          // GB_ADDR_CONFIG.NUM_SHADER_ENGINES is 2 bits (log2)
inline constexpr uint32_t kMaxArraysPerSe = 2;            // GFX10.3: SA_DISABLE [15:8] has 8 bits for 4 SE x 2 SA
inline constexpr uint32_t kMaxArrays = kMaxShaderEngines * kMaxArraysPerSe;

// The GC segment bases of one chip (dword indices). Default: those of every chip with a base header (4.2).
struct GcBases {
  uint32_t segment[3] = {0x1260, 0xA000, 0x1C000};
};

// The decoded GB_ADDR_CONFIG and the harvest maps of 7.5.
struct GfxTopology {
  uint32_t gb_addr_config = 0;
  uint32_t pipes = 0;                  // 1 << NUM_PIPES
  uint32_t compressed_frags = 0;       // 1 << MAX_COMPRESSED_FRAGS
  uint32_t gb_rb_per_se = 0;           // 1 << NUM_RB_PER_SE (as decoded; see shader_engines)
  uint32_t gb_shader_engines = 0;      // 1 << NUM_SHADER_ENGINES (as decoded)
  uint32_t pipe_interleave_bytes = 0;  // 1 << (8 + PIPE_INTERLEAVE_SIZE)
  uint32_t packers = 0;                // 1 << NUM_PKRS
  // The counts the maps are built over come from the discovery table's GC record: a real Navi 21 reads GB_ADDR_CONFIG 0x00000444 (1.1),
  // whose NUM_SHADER_ENGINES and NUM_RB_PER_SE decode to 1 although the chip has 4 SE with 4 RB each.
  uint32_t shader_engines = 0;
  uint32_t arrays_per_se = 0;
  uint32_t rb_per_se = 0;
  uint32_t active_sa_mask = 0;         // bit SE * arrays_per_se + SA
  uint32_t active_rb_mask = 0;         // gathered per SA, (rb_per_se / arrays_per_se) bits each, in SE / SA order
  uint32_t active_rbs = 0;
  uint32_t active_wgp[kMaxArrays] = {};   // per SA (index as active_sa_mask): bitmap of active WGPs
  uint32_t active_cus = 0;             // two CUs per active WGP
  uint32_t disabled_tcc_mask = 0;      // bits 0-15 TCC_DISABLE, 16-23 HI_TCC_DISABLE
  bool any_se_fully_disabled = false;  // 7.8
  // Scan-converter constants of 7.5 step 2 (the same on every GFX10.3 chip).
  static constexpr uint32_t kScPrimFifoFrontend = 0x20, kScPrimFifoBackend = 0x100, kScHizTileFifo = 0, kScEarlyzTileFifo = 0x4C0;
  static constexpr uint32_t kHardwareContexts = 8;
};

// What the discovery table's GC record contributes to 7.5.
struct GfxTopologyInput {
  uint32_t shader_engines = 0;     // gc_num_se
  uint32_t arrays_per_se = 0;      // gc_num_sa_per_se
  uint32_t rb_per_se = 0;          // gc_num_rb_per_se
  uint32_t wgps_per_sa = 0;        // the WGP bitmap width per SA (CUs per SA / 2)
  static GfxTopologyInput from_discovery(const amd_core::GcInfo& gc) {
    return GfxTopologyInput{gc.num_se, gc.num_sa_per_se, gc.num_rb_per_se, gc.max_cu_per_sa / 2};
  }
};

class AmdNavi2xGfx {
 public:
  AmdNavi2xGfx(amd_core::AmdCoreMmio& mmio, const ChipInfo& chip, GcBases bases = {}) : mmio_(mmio), chip_(chip), bases_(bases) {}
  AmdNavi2xGfx(const AmdNavi2xGfx&) = delete;
  AmdNavi2xGfx& operator=(const AmdNavi2xGfx&) = delete;

  const ChipInfo& chip() const { return chip_; }
  amd_core::AmdCoreMmio& mmio() { return mmio_; }

  // The dword index of a GC register with this chip's bases.
  uint32_t word(const reg::Reg& r) const;
  uint32_t read(const reg::Reg& r) { return mmio_.read(word(r)); }
  void write(const reg::Reg& r, uint32_t value) { mmio_.write(word(r), value); }
  uint32_t update(const reg::Reg& r, uint32_t mask, uint32_t value) { return mmio_.update(word(r), mask, value); }

  // GRBM_GFX_INDEX value for (se, sa, instance); kAll selects the broadcast bit of that coordinate.
  static constexpr uint32_t kAll = 0xFFFFFFFFu;
  static uint32_t grbm_index_value(uint32_t se, uint32_t sa, uint32_t instance);
  // GRBM_GFX_CNTL value for (me, pipe, queue, vmid).
  static uint32_t grbm_cntl_value(uint32_t me, uint32_t pipe, uint32_t queue, uint32_t vmid);

  // Holds the GRBM_GFX_INDEX lock for its lifetime and writes 0xE0000000 back when it ends.
  class IndexSelection {
   public:
    IndexSelection(AmdNavi2xGfx& gfx, uint32_t se, uint32_t sa, uint32_t instance = kAll);
    ~IndexSelection();
    void select(uint32_t se, uint32_t sa, uint32_t instance = kAll);
    IndexSelection(const IndexSelection&) = delete;
    IndexSelection& operator=(const IndexSelection&) = delete;

   private:
    AmdNavi2xGfx& gfx_;
  };
  // Holds the GRBM_GFX_CNTL lock for its lifetime and writes 0 back when it ends.
  class CntlSelection {
   public:
    CntlSelection(AmdNavi2xGfx& gfx, uint32_t me, uint32_t pipe, uint32_t queue, uint32_t vmid);
    ~CntlSelection();
    void select(uint32_t me, uint32_t pipe, uint32_t queue, uint32_t vmid);
    CntlSelection(const CntlSelection&) = delete;
    CntlSelection& operator=(const CntlSelection&) = delete;

   private:
    AmdNavi2xGfx& gfx_;
  };

  // RLC safe mode (Navi1x.md 6.5). `gating_enabled`: whether any clock- or power-gating feature is on. Enter is skipped (and reported as
  // entered, so exit is skipped too) when the RLC is not running or nothing is gated. Holds the safe-mode lock from enter to exit.
  class SafeMode {
   public:
    SafeMode(AmdNavi2xGfx& gfx, bool gating_enabled);
    ~SafeMode();
    // kOk, or kSafeModeTimeout (the exit is still written by the destructor so the RLC is never left waiting) or kDeviceLost.
    GfxStatus status() const { return status_; }
    bool engaged() const { return engaged_; }
    SafeMode(const SafeMode&) = delete;
    SafeMode& operator=(const SafeMode&) = delete;

   private:
    AmdNavi2xGfx& gfx_;
    GfxStatus status_ = GfxStatus::kOk;
    bool engaged_ = false;
  };

  // 7.4: the chip's golden table(s). Not on a virtual function (the caller does not call it there). `gating_enabled` as for SafeMode:
  // the entries the GFX10 rule writes inside safe mode get it.
  [[nodiscard]] GfxStatus apply_golden(bool gating_enabled);
  // One table: the rule of 7.4, exposed for the tests and for re-application on resume.
  [[nodiscard]] GfxStatus apply_golden_entries(const GoldenEntry* entries, uint32_t count, bool gating_enabled);

  // 6.1. Returns kOk with *programmed telling whether the pairs were written. Skips APUs and virtual functions (writes nothing).
  [[nodiscard]] GfxStatus program_cam(bool virtual_function, bool* programmed);

  // 7.5. Decodes and fills `out`; writes GRBM_CNTL, DB_RING_CONTROL, the SH_MEM registers per VMID, the trap configuration and the GDS
  // clears.
  [[nodiscard]] GfxStatus program_constants(const GfxTopologyInput& input, GfxTopology* out);
  // The read-only half of 7.5 (decode and maps), used by program_constants and by the INFO path.
  [[nodiscard]] GfxStatus read_topology(const GfxTopologyInput& input, GfxTopology* out);

  // 7.8: Navi 21 only (kNotSupported otherwise); sets FORCE_PBB_WORKLOAD_MODE_TO_ZERO if any SE is fully disabled.
  [[nodiscard]] GfxStatus binner_workaround(const GfxTopology& topology, bool* applied);
  // 7.9: every GC 10.3 chip, not on a virtual function (the caller does not call it there).
  void enable_power_brake();

  // --- 7.6 RLC (primitive operations of Navi1x.md 7.6 at the GFX10.3 locations).
  void rlc_stop();
  void rlc_reset();                      // GRBM_SOFT_RESET.SOFT_RESET_RLC set, 50 us, clear, 50 us
  void rlc_start(bool gfxoff_used);      // bit 23 of RLC_PG_CNTL when GFXOFF is not used, RLC_ENABLE_F32, 50 us
  // RLC_CSIB_ADDR_HI, _LO (bits 1:0 clear), _LENGTH in bytes. False (nothing written) for an address above 48 bits or a zero length.
  [[nodiscard]] bool rlc_program_csb(uint64_t gpu_address, uint32_t bytes);
  void rlc_set_spm_vmid();               // RLC_SPM_MC_CNTL.RLC_SPM_VMID = 0xF
  void rlc_enable_srm();                 // RLC_SRM_CNTL |= AUTO_INCR_ADDR | SRM_ENABLE
  // Polls (1 us, 100 ms) until CP_STAT = 0 and BOOTLOAD_COMPLETE = 1.
  [[nodiscard]] GfxStatus rlc_wait_autoload();
  // The PSP-loaded bring-up: wait for the autoload, the CSB pointer, the SPM VMID, the save/restore machine; then, when GFXOFF is not used,
  // the RLC-SMU handshake disable (bit 23 of RLC_PG_CNTL).
  [[nodiscard]] GfxStatus rlc_resume_psp(uint64_t csb_gpu_address, uint32_t csb_bytes, bool gfxoff_used);

  // --- 7.7 command processor.
  // Graphics: ME/PFP/CE halt bits all set or all clear; after a release, polls CP_STAT = 0 (1 us, 100 ms).
  [[nodiscard]] GfxStatus halt_graphics(bool halt);
  // Compute: CP_MEC_CNTL = MEC_ME1_HALT | MEC_ME2_HALT or 0, then 50 us.
  void halt_compute(bool halt);
  // RLC_CP_SCHEDULERS byte 0 = ME << 5 | pipe << 3 | queue, then with bit 7. False (nothing written) when out of range.
  [[nodiscard]] bool select_kiq(uint32_t me, uint32_t pipe, uint32_t queue);
  // CP_MAX_CONTEXT = 7 and CP_DEVICE_ID = 1, written before the clear state is sent on ring 0.
  void prepare_clear_state();

  // The values 7.5 writes.
  static constexpr uint32_t kShMemConfig = 0x0000C00C;
  static constexpr uint32_t kShMemBasesGraphics = 0x20001000;
  static constexpr uint32_t kShMemBasesCompute = 0x60006000;
  static constexpr uint32_t kTrapVmidSelCompute = 0xFF00;
  static constexpr uint32_t kPowerBrakeStep = 0x00F9C801;
  static constexpr uint32_t kThrottleCtrl = 0x0000A024;
  static constexpr uint32_t kDidtSqThrottleCtrl = 0x1A;

 private:
  friend class IndexSelection;
  friend class CntlSelection;
  friend class SafeMode;

  amd_core::AmdCoreMmio& mmio_;
  const ChipInfo& chip_;
  GcBases bases_;
  kernel::Mutex index_lock_;
  kernel::Mutex cntl_lock_;
  kernel::Mutex safe_mode_lock_;
};

}  // namespace hardware::amd_navi2x
