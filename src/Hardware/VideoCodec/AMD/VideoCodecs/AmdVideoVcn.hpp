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

// VCN power and bring-up of the AMD video unit (docs/Hardware/AMD/VideoCodecs.md sections 7.6, 9.2, 15.1, 15.2, 15.4 and
// VideoCodecs.Sequences.md section 4.1):
//
// - static power gating of the VCN tiles: the UVD_PGFSM tables of VCN 1.0, 2.0, 3.0 and 4.0 and the UVD_IPX_DLDO islands of VCN 4.0.5,
//   5.0.0 and 5.3 (vcn_ungate_tiles / vcn_gate_tiles), and the JPEG island ONO1 of JPEG 4.0.5, 5.0.0 and 5.3 (jpeg_dldo_power). VCN 2.5,
//   2.6, 4.0.3, 5.0.1 and 5.0.2 have no tile-power register (the SMU powers them) and are refused. VCN 4.0's SMU message (PowerUpVcn) is
//   the family unit's, sent before vcn_ungate_tiles.
// - software clock gating of VCN 1.0 and 2.0 (set_clock_gating);
// - the VCN 1.0 / 2.0 start without DPG (7.6) and the stop (15.4) over IRegisterSpace and ITimeSource. VCN 1.0's JPEG ring (step 21) is
//   started by the JPEG part of the unit after this start returns.
//
// Order of use (7.1): the family unit powers the block through the SMU, allocates the VCPU buffer (vcn_layout), copies the firmware to
// offset 0 (driver load) and binds fw_shared (VCN 2.0: FwShared::initialize before start), then calls start(). The worst case of a start is
// about 10.2 s (ten boot attempts of 100 polls 10 ms apart); every SOC15-style poll (power, stop) runs up to 100 000 reads 1 us apart.
//
// Not thread-safe: one AmdVideoVcn per instance, driven by one thread at a time (the family unit's per-instance lock).
#pragma once
#include <stdint.h>
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoDpg.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoEngine.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoMemory.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoShared.hpp"

namespace hardware::amd_video {

// The driver's generic register poll (SOC15_WAIT_ON_RREG): up to 100 000 reads 1 us apart, the count restarting whenever the value read
// changes. The restart is bounded here at 1 000 000 reads in all, so that a register that never settles cannot hold the caller forever.
// All-ones is no answer (a powered-off or removed device).
inline constexpr uint32_t kSoc15WaitReads = 100'000, kSoc15WaitCap = 1'000'000;
[[nodiscard]] bool wait_soc15(AmdVideoRegisters& regs, driver::ITimeSource& time, reg::Reg r, uint32_t mask, uint32_t want);

// --- Static power gating (15.2, Sequences 4.1)

enum class VcnTilePower : uint8_t {
  None,       // no tile-power register: the SMU's (VCN 2.5, 2.6, 4.0.3, 5.0.1, 5.0.2)
  Pgfsm10,    // VCN 1.0
  Pgfsm20,    // VCN 2.0
  Pgfsm30,    // VCN 3.0 and 3.1
  Pgfsm40,    // VCN 4.0, 4.0.2, 4.0.4
  Dldo405,    // VCN 4.0.5, 4.0.6: UVD_IPX_DLDO at 0x0064 / 0x0065
  Dldo50,     // VCN 5.0.0 and 5.3: UVD_IPX_DLDO at 0x0000 / 0x0001
};
VcnTilePower vcn_tile_power(VcnModel model);

// The UVD_PGFSM_CONFIG value and the UVD_PGFSM_STATUS wait of one PGFSM direction (15.2): written as one register value (fields the table
// does not list, J among them, are 0), then the status polled under `mask` for `want`.
struct PgfsmStep {
  uint32_t config = 0, mask = 0, want = 0;
};
// `power_gating`: AMD_PG_SUPPORT_VCN. `instance` matters for VCN 4.0 without power gating only (instance 1 waits for 0x2200800).
[[nodiscard]] bool pgfsm_ungate_step(VcnTilePower power, bool power_gating, uint32_t instance, PgfsmStep* out);
[[nodiscard]] bool pgfsm_gate_step(VcnTilePower power, PgfsmStep* out);

// Ungate: the tiles up (PGFSM in one write, the DLDO islands one at a time), then UVD_POWER_STATUS &= ~0x103 and, with power gating
// supported, |= state 2 | UVD_PG_EN. PowerTimeout when a status poll runs out (the tiles are then in an unknown state; the caller gates
// them again or resets the GPU). BadConfig for a version without tile-power registers.
[[nodiscard]] EngineStatus vcn_ungate_tiles(AmdVideoRegisters& regs, driver::ITimeSource& time, VcnModel model, bool power_gating,
                                            uint32_t instance);
// Gate (power gating supported only; Ok and nothing written without it): UVD_POWER_STATUS state = 1 (tiles off), then every listed tile
// off and its status polled.
[[nodiscard]] EngineStatus vcn_gate_tiles(AmdVideoRegisters& regs, driver::ITimeSource& time, VcnModel model, bool power_gating);
// The JPEG island ONO1 of JPEG 4.0.5, 5.0.0 and 5.3 (5.3 through its own UVD_IPX_DLDO_CONFIG_ONO1): on = 1 and status bit 2 == 0, off = 2
// and status bit 2 == 1. BadConfig for any other JPEG version.
[[nodiscard]] EngineStatus jpeg_dldo_power(AmdVideoRegisters& regs, driver::ITimeSource& time, JpegModel model, bool on);

// --- VCN 1.0 / 2.0 without DPG

struct AmdVideoVcnConfig {
  VcnModel model = VcnModel::None;   // Vcn10 or Vcn20
  bool power_gating = true;          // AMD_PG_SUPPORT_VCN (static power gating at start and stop)
  bool mgcg = false;                 // AMD_CG_SUPPORT_VCN_MGCG: dynamic clock mode in UVD_CGC_CTRL / JPEG_CGC_CTRL
  uint64_t vcpu_buffer = 0;          // MC address of the VCPU buffer (vcn_layout; fw_shared is its `shared` window on VCN 2.0)
  VcnLayout layout;
  bool psp_load = false;             // the PSP loaded the firmware: window 0 at psp_tmr, offset 0
  uint64_t psp_tmr = 0;
  const FwShared* shared = nullptr;  // VCN 2.0: the CPU view of fw_shared (multi-queue handshake); unused on 1.0
  uint32_t gb_addr_config = 0;       // GB_ADDR_CONFIG
  uint64_t ring = 0;                 // decode ring: 256-byte aligned, size a power of two (ring_order())
  uint32_t ring_bytes = 0;
  struct EncodeRing {
    uint64_t address = 0;            // 64-byte aligned
    uint32_t bytes = 0;              // a non-zero multiple of 64 bytes
    uint32_t wptr = 0;               // the ring's write pointer in dwords (RPTR and WPTR start there)
  } encode[2];
  // DPG start (start_dpg): the indirect SRAM buffer, its CPU view and MC address. An empty view writes through the LMA window instead.
  ArrayView<uint32_t> dpg_sram;
  uint64_t dpg_sram_address = 0;     // dword aligned
  uint32_t instance = 0;             // VCN instance (PSP ucode id VCN0_RAM / VCN1_RAM)
};

// Records of the VCN 2.0 DPG start (7.7 steps 3 to 12): the SRAM buffer must hold at least this many (offset, value) pairs.
inline constexpr uint32_t kVcn20DpgRecords = 33;

class AmdVideoVcn {
 public:
  AmdVideoVcn(AmdVideoRegisters& regs, driver::ITimeSource& time) : regs_(regs), time_(time) {}

  // Checks a configuration without touching the engine: model, layout, ring sizes and alignment, fw_shared for VCN 2.0.
  [[nodiscard]] EngineStatus check(const AmdVideoVcnConfig& config) const;
  // 7.6 steps 1 to 20. On a boot timeout the VCPU is left in reset with its clock off, the busy mark cleared, the tiles gated again.
  [[nodiscard]] EngineStatus start(const AmdVideoVcnConfig& config);
  // 9.2: the three cache windows, NC0 (VCN 2.0) and the address configuration (VCN 1.0: the UDEC, MIF and JPEG address registers; VCN 2.0:
  // UVD_GFX10_ADDR_CONFIG).
  [[nodiscard]] EngineStatus mc_resume(const AmdVideoVcnConfig& config);
  // 15.4. Without DPG: VCN 2.0 refuses with Busy, writing nothing more, when the engine never goes idle or its memory interface never
  // drains; VCN 1.0 goes on regardless (as its driver does) and reports register faults only. After start_dpg: the DPG stop (stop_dpg).
  [[nodiscard]] EngineStatus stop(const AmdVideoVcnConfig& config);
  // Software clock gating of VCN 1.0 / 2.0: gate = false is the start's "clock gating off", true the stop's "clock gating on".
  [[nodiscard]] EngineStatus set_clock_gating(VcnModel model, bool mgcg, bool gate);

  // --- VCN 2.0 with dynamic power gating (7.7, 15.3, 15.4)

  // Checks a DPG configuration: check() plus VCN 2.0 only, and with an SRAM buffer: room for kVcn20DpgRecords, a dword-aligned non-zero
  // MC address and a PSP.
  [[nodiscard]] EngineStatus check_dpg(const AmdVideoVcnConfig& config, const AmdVideoPsp* psp) const;
  // 7.7 steps 1 to 14: the tiles gated and UVD_POWER_STATUS PG_MODE | PG_EN, the engine registers through the LMA window or recorded and
  // loaded by `psp`, then the decode ring under STALL_DPG_POWER_UP and the fw_shared ring-reset handshake. The encode rings are left to
  // pause_dpg (15). LoadFailed when the PSP refuses the SRAM image and RegisterFault when a DPG write cannot be made: PG_MODE is cleared again
  // and the tiles stay gated, nothing runs.
  [[nodiscard]] EngineStatus start_dpg(const AmdVideoVcnConfig& config, AmdVideoPsp* psp);
  // 15.3: pause = true before firmware-based (encode) work: wait for UVD_POWER_STATUS 1, request the pause and wait for its
  // acknowledgement, re-program both encode rings at read = write = 0 and the decode write pointer from UVD_SCRATCH2 under the stall and
  // the ring-reset handshakes, then wait for UVD_POWER_STATUS 2. pause = false withdraws the request. Nothing is written when the state
  // is already the one asked for. PowerTimeout when a wait runs out (a refused request is withdrawn again); BadConfig outside DPG.
  [[nodiscard]] EngineStatus pause_dpg(const AmdVideoVcnConfig& config, bool pause);
  // The decode ring's write pointer: in DPG UVD_SCRATCH2 = wptr | 0x80000000 first (the firmware restores the pointer from it after a
  // power cycle), then UVD_RBC_RB_WPTR = wptr; without DPG only UVD_RBC_RB_WPTR. VCN 1.0 / 2.0 only.
  [[nodiscard]] EngineStatus set_decode_wptr(VcnModel model, uint32_t wptr);
  bool dpg_active() const { return dpg_active_; }
  bool dpg_paused() const { return dpg_paused_; }
  // Bytes of SRAM records the last indirect start handed to the PSP (0 after an LMA start).
  uint32_t dpg_sram_bytes() const { return sram_bytes_; }

 private:
  void clock_gating(VcnModel model, bool mgcg, bool gate);
  void program_windows(const AmdVideoVcnConfig& config);
  void program_windows_dpg(const AmdVideoVcnConfig& config, DpgWriter& w);
  [[nodiscard]] bool boot_vcpu(VcnModel model);
  void abandon(const AmdVideoVcnConfig& config);
  [[nodiscard]] EngineStatus stop_dpg(const AmdVideoVcnConfig& config);
  [[nodiscard]] EngineStatus finish();

  AmdVideoRegisters& regs_;
  driver::ITimeSource& time_;
  bool dpg_active_ = false, dpg_paused_ = false;
  uint32_t sram_bytes_ = 0;
};

// Register values of the sequences, named after the document.
inline constexpr uint32_t kVcnStatusIdle = 2, kVcnStatusBusy = 4;          // UVD_STATUS__IDLE, UVD_STATUS__UVD_BUSY
inline constexpr uint32_t kVcnPowerStatusMask = 0x103;                      // UVD_POWER_STATUS state and UVD_PG_EN
inline constexpr uint32_t kVcn10RegXxMask = 0x10, kVcn10IbRegCheck = 0x3;   // VCN 1.0 mailbox-range IB register writes

}  // namespace hardware::amd_video
