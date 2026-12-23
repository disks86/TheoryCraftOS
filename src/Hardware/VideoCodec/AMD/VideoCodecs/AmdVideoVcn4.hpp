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

// Bring-up of the unified-queue VCN generations VCN 4.0 (4.0.0, 4.0.2, 4.0.4), 4.0.5 / 4.0.6, 5.0.0 and 5.3 (docs/Hardware/AMD/VideoCodecs.md
// sections 7.6 to 7.8, 9.2, 15.1 to 15.4 and VideoCodecs.Sequences.md section 4): the start without DPG with the BLK_RST boot, the DPG start
// through the LMA window or the indirect SRAM image, the unified ring with its doorbell and the fw_shared `sq` ring-reset handshake, the
// stop and the DPG stop, and the DPG pause request/acknowledge of VCN 4+.
//
// Per generation:
//   VCN 4.0      PGFSM tiles (15.2), software clock gating unless MGCG, MPC set-up, RAS poison reporting in the DPG start when enabled.
//   VCN 4.0.5    as 4.0 with the IPX DLDO islands (Sequences 4.1); no RAS in the DPG start; its DPG stop does not unpause and waits for
//                UVD_POWER_STATUS == 1 before clearing UVD_PG_MODE.
//   VCN 5.0.0/5.3 DLDO islands; no clock gating and no MPC set-up in either start, no clock gating in the stop; the VCN 5 fw_shared; its
//                DPG stop unpauses first; 5.3 with PSP-loaded firmware asks the PSP for SET_MMHUB_ECO_SEC_LEVEL before either start.
// The SMU's PowerUpVcn / PowerDownVcn messages and the VCN DPM clock request belong to the family unit (before start, after stop).
// SR-IOV (the ring through fw_shared rb_setup and the MMSCH) is not this class's: a virtual function uses the MMSCH builder.
//
// Not thread-safe: one AmdVideoVcn4 per instance, driven by one thread at a time (the family unit's per-instance lock).
#pragma once
#include <stdint.h>
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoDpg.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoEngine.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoMemory.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoShared.hpp"

namespace hardware::amd_video {

struct Vcn4Regs;   // the registers of one generation (AmdVideoVcn4.cpp)

struct AmdVideoVcn4Config {
  IpVersion version;                 // 4.0.0 / 4.0.2 / 4.0.4, 4.0.5 / 4.0.6, 5.0.0, 5.3.0
  uint32_t instance = 0;             // VCN instance (PGFSM ungate of 4.0 instance 1; PSP ucode id VCN0_RAM / VCN1_RAM)
  bool power_gating = true;          // AMD_PG_SUPPORT_VCN
  bool mgcg = false;                 // AMD_CG_SUPPORT_VCN_MGCG: VCN 4.0 / 4.0.5 then leave the software clock gating alone
  bool ras = false;                  // VCN 4.0: RAS poison reporting is supported (the DPG start enables it)
  uint64_t vcpu_buffer = 0;          // MC address of the VCPU buffer (vcn_layout; fw_shared is its `shared` window)
  VcnLayout layout;
  bool psp_load = false;             // the PSP loaded the firmware: window 0 at psp_tmr, offset 0
  uint64_t psp_tmr = 0;
  const FwShared* shared = nullptr;  // the CPU view of fw_shared (Vcn4 kind on 4.0.x, Vcn5 on 5.x), initialised by the family unit
  uint32_t gb_addr_config = 0;       // GB_ADDR_CONFIG
  uint64_t ring = 0;                 // the unified ring: 64-byte aligned
  uint32_t ring_bytes = 0;           // a non-zero multiple of 64 bytes
  uint32_t doorbell = 0;             // the ring's doorbell index (4.2), VCN_RB1_DB_CTRL.OFFSET (26 bits)
  // DPG start: the indirect SRAM buffer, its CPU view and MC address. An empty view writes through the LMA window instead.
  ArrayView<uint32_t> dpg_sram;
  uint64_t dpg_sram_address = 0;     // dword aligned
};

// Records a VCN 4.0 DPG start makes (the most of the three generations: clock gating, MPC, windows, RAS): the SRAM buffer must hold at
// least this many (offset, value) pairs.
inline constexpr uint32_t kVcn4DpgRecords = 36;

class AmdVideoVcn4 {
 public:
  AmdVideoVcn4(AmdVideoRegisters& regs, driver::ITimeSource& time) : regs_(regs), time_(time) {}

  // Checks a configuration without touching the engine: version, layout, fw_shared kind, ring, doorbell; a 5.3 with PSP load needs `psp`.
  [[nodiscard]] EngineStatus check(const AmdVideoVcn4Config& config, const AmdVideoPsp* psp) const;
  // Checks a DPG configuration: check() plus, with an SRAM buffer, room for kVcn4DpgRecords, a dword-aligned non-zero address, a PSP and
  // an instance of 0 or 1.
  [[nodiscard]] EngineStatus check_dpg(const AmdVideoVcn4Config& config, const AmdVideoPsp* psp) const;

  // Start without DPG (7.6 with the 7.8 differences). On a boot timeout the VCPU is left blocked (VCPU_DIS, BLK_RST, clock off), the busy
  // mark cleared and the tiles gated again. LoadFailed when the 5.3 PSP security-level command is refused (nothing written).
  [[nodiscard]] EngineStatus start(const AmdVideoVcn4Config& config, AmdVideoPsp* psp);
  // DPG start (7.7 with the VCN 4.0 differences, Sequences 4.2). LoadFailed when the PSP refuses the SRAM image and RegisterFault when a DPG
  // write cannot be made: UVD_PG_MODE is cleared again and the ring is not started.
  [[nodiscard]] EngineStatus start_dpg(const AmdVideoVcn4Config& config, AmdVideoPsp* psp);
  // 15.4: fw_shared sq |= DPG_HOLD_OFF, then the DPG stop after start_dpg, otherwise idle, memory interface drained, UMC stalled and
  // drained, VCPU_DIS, BLK_RST, clock off, LMI_UMC and LMI soft reset, UVD_STATUS = 0, clock gating on (4.0, 4.0.5 without MGCG), tiles
  // gated. A wait that runs out refuses the stop with Busy and writes nothing more (the caller resets the GPU).
  [[nodiscard]] EngineStatus stop(const AmdVideoVcn4Config& config);
  // DPG pause around firmware-based work (15.3, VCN 4+ form): pause = true waits for UVD_POWER_STATUS == 1, requests the pause, waits for
  // the acknowledgement and (4.0, 4.0.5) for the power-up (state 2); pause = false withdraws the request without a wait. Nothing is
  // written when the state is already the one asked for. PowerTimeout when a wait runs out (a refused request is withdrawn again; a
  // missing power-up leaves the pause standing, unpause undoes it); BadConfig outside DPG.
  [[nodiscard]] EngineStatus pause_dpg(const AmdVideoVcn4Config& config, bool pause);

  bool dpg_active() const { return dpg_active_; }
  bool dpg_paused() const { return dpg_paused_; }
  // The unified ring's write pointer as the start read it back (dwords).
  uint32_t ring_wptr() const { return ring_wptr_; }
  // Bytes of SRAM records the last indirect start handed to the PSP (0 after an LMA start).
  uint32_t dpg_sram_bytes() const { return sram_bytes_; }

 private:
  [[nodiscard]] EngineStatus finish();
  [[nodiscard]] bool clock_gating_off(const Vcn4Regs& r);
  void clock_gating_on(const Vcn4Regs& r);
  void program_windows(const Vcn4Regs& r, const AmdVideoVcn4Config& c);
  void program_windows_dpg(const Vcn4Regs& r, const AmdVideoVcn4Config& c, DpgWriter& w);
  [[nodiscard]] bool boot_vcpu(const Vcn4Regs& r);
  void abandon(const Vcn4Regs& r, const AmdVideoVcn4Config& c);
  void start_ring(const Vcn4Regs& r, const AmdVideoVcn4Config& c, bool doorbell_first);
  [[nodiscard]] EngineStatus stop_dpg(const Vcn4Regs& r, const AmdVideoVcn4Config& c);
  [[nodiscard]] EngineStatus security_level(const AmdVideoVcn4Config& c, AmdVideoPsp* psp);

  AmdVideoRegisters& regs_;
  driver::ITimeSource& time_;
  bool dpg_active_ = false, dpg_paused_ = false;
  uint32_t ring_wptr_ = 0, sram_bytes_ = 0;
};

}  // namespace hardware::amd_video
