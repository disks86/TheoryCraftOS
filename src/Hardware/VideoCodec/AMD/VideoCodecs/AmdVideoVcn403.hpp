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

// Bring-up of the multi-AID VCN generations VCN 4.0.3 (Aqua Vanjaram, MI300) and VCN 5.0.1 / 5.0.2 (docs/Hardware/AMD/VideoCodecs.md
// sections 4.1, 4.2, 7.7, 7.8, 15.3, 15.4 and VideoCodecs.Sequences.md sections 5.1 and 5.2), one instance at a time:
//
// - the DPG start of Sequences 5.1: the AID marker record (0xDEADBEEF), the engine registers through the LMA window or recorded for the PSP
//   (ucode id VCN0_RAM for every instance: the marker tells the PSP which AID the records belong to), the pause, and the unified ring
//   inside the fw_shared `sq` ring-reset handshake;
// - the DPG pause of Sequences 5.2 (4.0.3 waits for UVD_POWER_STATUS == 1 first, 5.0.x do not; unpause never waits);
// - the start without DPG (the VCN 4 form of 7.8 with the 5.1 differences and the per-version boot poll delay) and the stops of 15.4;
// - every DPG write and every register a ring names is normalized to the AID (offset & 0x1FFFF) unless RRMT is enabled (AmdVideoDpg.hpp).
//
// Per generation:
//   VCN 4.0.3  UVD_PG_EN with PG_MODE, DPG clock gating, MPC set-up, UVD_GFX8_ADDR_CONFIG and UVD_GFX10_ADDR_CONFIG, RAS when supported,
//              the ring enable bit RB_EN, the doorbell in hardware init (program_doorbell), 10 ms between boot polls.
//   VCN 5.0.1  none of these; RB1_EN; the read pointer copied into the write pointer; the doorbell after the ring; 100 ms boot polls.
//   VCN 5.0.2  as 5.0.1 but the marker carries the physical instance, the write pointer is only read back, 1000 ms boot polls.
// Tile power is the SMU's on all three (PowerUpVcn / PowerDownVcn, the family unit's). The NBIO doorbell range of the instance and the
// SMU reset of Sequences 5.3 belong to the family unit too. SR-IOV starts through the MMSCH builder (AmdVideoMmsch).
//
// Not thread-safe: one AmdVideoVcn403 per instance, driven by one thread at a time (the family unit's per-instance lock).
#pragma once
#include <stdint.h>
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoDpg.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoEngine.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoMemory.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoShared.hpp"

namespace hardware::amd_video {

struct Vcn403Regs;   // the registers of one generation (AmdVideoVcn403.cpp)

struct AmdVideoVcn403Config {
  IpVersion version;                 // 4.0.3, 5.0.1 or 5.0.2
  uint32_t aid = 0;                  // the instance's AID (marker value on 4.0.3 and 5.0.1)
  uint32_t physical_instance = 0;    // the instance's physical number (marker value on 5.0.2)
  bool rrmt = false;                 // VCN_RRMT_CNTL bit 8 as vcn_rrmt_enabled read it from instance 0 (off: offsets normalized)
  bool mgcg = false;                 // AMD_CG_SUPPORT_VCN_MGCG: 4.0.3 dynamic clock mode; no software clock gating without DPG
  bool ras = false;                  // 4.0.3: RAS poison reporting supported (the DPG start enables it)
  uint64_t vcpu_buffer = 0;          // MC address of the VCPU buffer (vcn_layout; fw_shared is its `shared` window)
  VcnLayout layout;
  bool psp_load = true;              // the PSP loaded the (shared) firmware: window 0 at psp_tmr, offset 0
  uint64_t psp_tmr = 0;
  const FwShared* shared = nullptr;  // the CPU view of fw_shared (Vcn4 kind on 4.0.3, Vcn5 on 5.0.x), initialised by the family unit
  uint32_t gb_addr_config = 0;       // GB_ADDR_CONFIG
  uint64_t ring = 0;                 // the unified ring: 64-byte aligned
  uint32_t ring_bytes = 0;           // a non-zero multiple of 64 bytes
  uint32_t doorbell = 0;             // the ring's AID-local doorbell index (4.2: 9 x instance on 4.0.3, 11 x instance on 5.0.x, + base)
  // DPG start: the indirect SRAM buffer, its CPU view and MC address. An empty view writes through the LMA window instead.
  ArrayView<uint32_t> dpg_sram;
  uint64_t dpg_sram_address = 0;     // dword aligned
};

// Records a 4.0.3 DPG start makes (marker, clock gating, MPC, windows, both address configurations, RAS): the SRAM buffer must hold at least
// this many (offset, value) pairs.
inline constexpr uint32_t kVcn403DpgRecords = 36;
// The marker record that opens every SRAM image of these generations (Sequences 5.1 step 2).
inline constexpr uint32_t kDpgAidMarker = 0xDEADBEEF;
// Microseconds between two polls of the boot loop without DPG (Sequences 5.1): 10 ms, 100 ms, 1000 ms; 0 for any other version.
uint32_t vcn403_boot_poll_us(VcnModel model);

class AmdVideoVcn403 {
 public:
  AmdVideoVcn403(AmdVideoRegisters& regs, driver::ITimeSource& time) : regs_(regs), time_(time) {}

  // Checks a configuration without touching the engine: version, layout, fw_shared kind, ring, doorbell.
  [[nodiscard]] EngineStatus check(const AmdVideoVcn403Config& config) const;
  // check() plus, with an SRAM buffer: room for kVcn403DpgRecords, a dword-aligned non-zero address, a PSP, and PSP-loaded firmware (the
  // image leaves the firmware window to the PSP).
  [[nodiscard]] EngineStatus check_dpg(const AmdVideoVcn403Config& config, const AmdVideoPsp* psp) const;

  // 4.0.3 hardware init (Sequences 5.1 step 21): VCN_RB1_DB_CTRL = doorbell << OFFSET | EN, read back. BadConfig on 5.0.x, whose starts
  // write it themselves.
  [[nodiscard]] EngineStatus program_doorbell(const AmdVideoVcn403Config& config);
  // Start without DPG. On a boot timeout the VCPU is left blocked (VCPU_DIS, BLK_RST, clock off) and the busy mark cleared (BootTimeout).
  [[nodiscard]] EngineStatus start(const AmdVideoVcn403Config& config);
  // Sequences 5.1. LoadFailed when the PSP refuses the SRAM image and RegisterFault when a DPG write cannot be made: UVD_PG_MODE is cleared
  // again and nothing runs. PowerTimeout when the pause of step 15 is not acknowledged: the firmware runs, the ring is not started, and
  // the caller stops the instance (stop() takes the DPG path).
  [[nodiscard]] EngineStatus start_dpg(const AmdVideoVcn403Config& config, AmdVideoPsp* psp);
  // Sequences 5.2. Nothing is written when the state is already the one asked for. PowerTimeout when a wait runs out (a request that is
  // not acknowledged is withdrawn again); BadConfig outside DPG.
  [[nodiscard]] EngineStatus pause_dpg(const AmdVideoVcn403Config& config, bool pause);
  // 15.4 (VCN 4 form): fw_shared sq |= DPG_HOLD_OFF; after start_dpg the DPG stop (unpause, UVD_POWER_STATUS == 1, the ring drained,
  // PG_MODE cleared), otherwise idle, memory interface drained, UMC stalled and drained, VCPU_DIS, BLK_RST, clock off, LMI_UMC and LMI soft
  // reset, UVD_STATUS = 0, 4.0.3 clock gating on (without MGCG). A wait that runs out refuses the stop with Busy and writes nothing more.
  [[nodiscard]] EngineStatus stop(const AmdVideoVcn403Config& config);

  bool dpg_active() const { return dpg_active_; }
  bool dpg_paused() const { return dpg_paused_; }
  uint32_t ring_wptr() const { return ring_wptr_; }
  uint32_t dpg_sram_bytes() const { return sram_bytes_; }

 private:
  [[nodiscard]] EngineStatus finish();
  [[nodiscard]] bool clock_gating_off(const Vcn403Regs& r);
  void clock_gating_on(const Vcn403Regs& r);
  void program_windows(const Vcn403Regs& r, const AmdVideoVcn403Config& c);
  void program_windows_dpg(const Vcn403Regs& r, const AmdVideoVcn403Config& c, DpgWriter& w);
  [[nodiscard]] bool boot_vcpu(const Vcn403Regs& r);
  void start_ring(const Vcn403Regs& r, const AmdVideoVcn403Config& c);
  [[nodiscard]] EngineStatus request_pause(const Vcn403Regs& r);
  [[nodiscard]] EngineStatus stop_dpg(const Vcn403Regs& r, const AmdVideoVcn403Config& c);

  AmdVideoRegisters& regs_;
  driver::ITimeSource& time_;
  bool dpg_active_ = false, dpg_paused_ = false;
  uint32_t ring_wptr_ = 0, sram_bytes_ = 0;
};

}  // namespace hardware::amd_video
