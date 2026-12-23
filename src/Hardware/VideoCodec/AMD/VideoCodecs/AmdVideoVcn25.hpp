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

// Bring-up of VCN 2.5 / 2.6 (Arcturus, Aldebaran) and VCN 3.0 / 3.1 (Navi 2x, Van Gogh, Yellow Carp ...), one instance at a time
// (docs/Hardware/AMD/VideoCodecs.md sections 7.6 to 7.8, 9.2, 15.1 to 15.4):
//
// - the start without DPG: the VCPU released through UVD_RB_ARB_CTRL.VCPU_DIS and UVD_VCPU_CNTL.BLK_RST (no VCPU soft reset), ten boot
//   attempts of 100 polls 10 ms apart with BLK_RST pulses between them, the decode ring and the encode rings inside the fw_shared
//   ring-reset handshakes;
// - the DPG start: the engine registers through the LMA window or recorded for the PSP, then the decode ring under STALL_DPG_POWER_UP;
// - the DPG pause (the encode rings at 0, on 3.0 the decode pointers restored from fw_shared `rb`) and the stops.
//
// Per generation:
//   VCN 2.5 / 2.6  tile power is the SMU's (no PGFSM writes); UVD_POWER_STATUS state 0 at start and all ones at stop ("anti-hang");
//                  UVD_GFX8_ADDR_CONFIG (written twice without DPG); no LMI soft resets; 2.6 enables RAS poison in every DPG start;
//                  the unpause waits for state 1; the DPG stop does not unpause.
//   VCN 3.0 / 3.1  the PGFSM of 15.2 (vcn_ungate_tiles / vcn_gate_tiles); UVD_GFX10_ADDR_CONFIG; the LMI soft resets cleared at start
//                  and set at stop; the decode write pointer mirrored in fw_shared `rb`; 3.0.33 has no encode ring.
// The facts beyond the document (resolved from the reference driver) are listed in the status file.
//
// Not thread-safe: one AmdVideoVcn25 per instance, driven by one thread at a time (the family unit's per-instance lock).
#pragma once
#include <stdint.h>
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoDpg.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoEngine.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoMemory.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoShared.hpp"

namespace hardware::amd_video {

struct Vcn25Regs;   // the registers of one generation (AmdVideoVcn25.cpp)

struct AmdVideoVcn25Config {
  IpVersion version;                 // 2.5.0, 2.6.0, 3.0.x or 3.1.x
  uint32_t instance = 0;             // the VCN instance: tile-power wait (3.0) and PSP ucode id VCN0_RAM / VCN1_RAM
  bool power_gating = true;          // AMD_PG_SUPPORT_VCN: the PGFSM at start and stop (3.0 / 3.1)
  bool mgcg = false;                 // AMD_CG_SUPPORT_VCN_MGCG: dynamic clock mode in UVD_CGC_CTRL
  uint64_t vcpu_buffer = 0;          // MC address of the VCPU buffer (vcn_layout; fw_shared is its `shared` window)
  VcnLayout layout;
  bool psp_load = false;             // the PSP loaded the firmware: window 0 at psp_tmr, offset 0
  uint64_t psp_tmr = 0;
  const FwShared* shared = nullptr;  // the CPU view of fw_shared (Vcn1To3 kind), initialised by the family unit
  uint32_t gb_addr_config = 0;       // GB_ADDR_CONFIG
  uint64_t ring = 0;                 // decode ring: 256-byte aligned, size a power of two (ring_order())
  uint32_t ring_bytes = 0;
  struct EncodeRing {
    uint64_t address = 0;            // 64-byte aligned
    uint32_t bytes = 0;              // a non-zero multiple of 64 bytes
    uint32_t wptr = 0;               // the ring's write pointer in dwords (RPTR and WPTR start there without DPG)
  } encode[2];                       // unused on 3.0.33, which has no encode ring
  // DPG start: the indirect SRAM buffer, its CPU view and MC address. An empty view writes through the LMA window instead.
  ArrayView<uint32_t> dpg_sram;
  uint64_t dpg_sram_address = 0;     // dword aligned
};

// Records of the largest DPG start of these generations (2.6 with RAS: clock gating 4, VCPU_CNTL, MASTINT, LMI_CTRL, MPC 4, windows 17,
// the IB register check 2, LMI_CTRL2, RAS 3, RB_ARB_CTRL, VCPU_CNTL, MASTINT): the SRAM buffer must hold at least this many pairs.
inline constexpr uint32_t kVcn25DpgRecords = 37;
// The DPG records a start of `version` makes (2.5: 34, 2.6: 37 with RAS poison, 3.0 / 3.1: 35); 0 for a version this class does not drive.
uint32_t vcn25_dpg_records(IpVersion version);

class AmdVideoVcn25 {
 public:
  AmdVideoVcn25(AmdVideoRegisters& regs, driver::ITimeSource& time) : regs_(regs), time_(time) {}

  // Checks a configuration without touching the engine: version, layout, rings (the encode rings only where the version has them),
  // fw_shared kind.
  [[nodiscard]] EngineStatus check(const AmdVideoVcn25Config& config) const;
  // check() plus, with an SRAM buffer: room for the version's records, a dword-aligned non-zero address, a PSP, instance 0 or 1.
  [[nodiscard]] EngineStatus check_dpg(const AmdVideoVcn25Config& config, const AmdVideoPsp* psp) const;

  // Start without DPG. PowerTimeout when the tiles (3.0) or the clock gates never release; on a boot timeout the VCPU is left blocked
  // (VCPU_DIS, BLK_RST, clock off), UVD_STATUS 0 and on 3.0 the tiles gated again (BootTimeout).
  [[nodiscard]] EngineStatus start(const AmdVideoVcn25Config& config);
  // DPG start. LoadFailed when the PSP refuses the SRAM image and RegisterFault when a DPG write cannot be made: UVD_PG_MODE is cleared
  // again and nothing runs.
  [[nodiscard]] EngineStatus start_dpg(const AmdVideoVcn25Config& config, AmdVideoPsp* psp);
  // 15.3. Nothing is written when the state is already the one asked for. PowerTimeout when a wait runs out (a request that is not
  // acknowledged is withdrawn again; one whose final power-up never comes stays paused); BadConfig outside DPG.
  [[nodiscard]] EngineStatus pause_dpg(const AmdVideoVcn25Config& config, bool pause);
  // 15.4. Without DPG: idle, memory interface drained, UMC stalled and drained (a wait that runs out refuses with Busy and writes nothing
  // more), VCPU_DIS, BLK_RST, clock off, on 3.0 the LMI_UMC and LMI soft resets, UVD_STATUS 0, clock gating on, then 2.5 the anti-hang
  // state, 3.0 the tiles gated. After start_dpg the DPG stop (3.0 unpauses first), refusing with Busy when the engine is never gated or a
  // ring never drains.
  [[nodiscard]] EngineStatus stop(const AmdVideoVcn25Config& config);
  // The decode ring's write pointer: on 3.0 in DPG first fw_shared rb.wptr and UVD_SCRATCH2 (the firmware restores the pointer from them
  // after a power cycle), then UVD_RBC_RB_WPTR. 2.5 writes UVD_RBC_RB_WPTR only.
  [[nodiscard]] EngineStatus set_decode_wptr(const AmdVideoVcn25Config& config, uint32_t wptr);

  bool dpg_active() const { return dpg_active_; }
  bool dpg_paused() const { return dpg_paused_; }
  uint32_t dpg_sram_bytes() const { return sram_bytes_; }

 private:
  [[nodiscard]] EngineStatus finish();
  [[nodiscard]] bool clock_gating_off(const Vcn25Regs& r, bool mgcg);
  void clock_gating_on(const Vcn25Regs& r, bool mgcg);
  void program_windows(const Vcn25Regs& r, const AmdVideoVcn25Config& c);
  void program_windows_dpg(const Vcn25Regs& r, const AmdVideoVcn25Config& c, DpgWriter& w);
  [[nodiscard]] bool boot_vcpu(const Vcn25Regs& r);
  void encode_rings(const Vcn25Regs& r, const AmdVideoVcn25Config& c, bool at_zero);
  [[nodiscard]] EngineStatus stop_dpg(const Vcn25Regs& r, const AmdVideoVcn25Config& c);

  AmdVideoRegisters& regs_;
  driver::ITimeSource& time_;
  bool dpg_active_ = false, dpg_paused_ = false;
  uint32_t sram_bytes_ = 0;
};

}  // namespace hardware::amd_video
