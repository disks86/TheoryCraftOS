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

// Bring-up of the UVD engines of SI, CIK and VI (docs/Hardware/AMD/VideoCodecs.md sections 7.2, 7.3, 8.2, 9.1, 9.2): the memory windows
// (mc_resume), the UVD 3.1 key validation, start and stop of UVD 3.1/4.2 and UVD 5.0/6.x (with the UVD 6 encode rings), the clock mode
// of UVD 3.1/4.2 (set_dcm), UVD 4.2 power gating and soft reset, and the semaphore set-up the decode ring carries after start.
//
// Order of use (7.1): the family unit powers the block and sets VCLK/DCLK (uvd_boot_clocks() when DPM is off), allocates the VCPU buffer
// (uvd_layout), copies the firmware to offset 0 and the decode ring, then calls hw_init(). Every wait goes through the ITimeSource; the
// worst case of a start is about 10.2 s (ten boot attempts of 100 polls 10 ms apart), which the caller must allow for.
//
// Not thread-safe: one AmdVideoUvd per engine, driven by one thread at a time (the family unit's engine lock).
#pragma once
#include <stdint.h>
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoEngine.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoMemory.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoPackets.hpp"

namespace hardware::amd_video {

// VCLK and DCLK in 10 kHz units that hw_init sets with DPM off (7.2): UVD 3.1 53300/40000, UVD 4.2 10000/10000. Zero for the others.
struct UvdBootClocks {
  uint32_t vclk = 0, dclk = 0;
};
UvdBootClocks uvd_boot_clocks(UvdModel model);

struct AmdVideoUvdConfig {
  UvdModel model = UvdModel::None;   // Uvd31, Uvd42, Uvd50 or Uvd60
  uint64_t vcpu_buffer = 0;          // MC address of the VCPU buffer
  UvdLayout layout;                  // uvd_layout(model, ucode, sessions, vcpu_buffer)
  uint32_t gb_addr_config = 0;       // GB_ADDR_CONFIG, copied to the three UDEC registers
  uint64_t ring = 0;                 // decode ring: MC address (64-byte aligned) and size (power of two, ring_order())
  uint32_t ring_bytes = 0;
  uint32_t key_select = 0;           // UVD 3.1: uvd31_key_select() of the copied image
  // UVD 6 with UVD-ENC (Polaris, firmware >= 1.130.16, uvd_features().encode): 2 encode rings; 0 otherwise.
  uint32_t encode_rings = 0;
  struct EncodeRing {
    uint64_t address = 0;            // 64-byte aligned
    uint32_t bytes = 0;              // a multiple of 16 bytes
    uint32_t wptr = 0;               // the ring's write pointer in dwords (RPTR and WPTR start there)
  } encode[2];
};

class AmdVideoUvd {
 public:
  AmdVideoUvd(AmdVideoRegisters& regs, AmdVideoPlatform& platform, driver::ITimeSource& time) : regs_(regs), platform_(platform), time_(time) {}

  // Checks a configuration without touching the engine: model, layout, ring and encode rings, the UVD 3.1/4.2 40-bit and segment rules.
  [[nodiscard]] EngineStatus check(const AmdVideoUvdConfig& config) const;

  // hw_init's engine part: UVD 3.1 runs mc_resume and the key validation first unless UVD_FW_START is already non-zero (re-programming the
  // windows of a validated firmware breaks the key check, quirk 1), then start().
  [[nodiscard]] EngineStatus hw_init(const AmdVideoUvdConfig& config);
  // The windows (9.2): UVD 3.1/4.2 absolute OFFSETn/SIZEn, UVD_LMI_ADDR_EXT and UVD_LMI_EXT40_ADDR for the VCPU's upper address bits; UVD
  // 5.0/6.x the 64-bit BAR and relative windows; then the UDEC address configuration and (UVD 6) UVD_GP_SCRATCH4 = sessions.
  [[nodiscard]] EngineStatus mc_resume(const AmdVideoUvdConfig& config);
  // UVD 3.1 (8.2): UVD_FW_START = key select, DONE within 10 x 10 ms, PASS required, BUSY clear within 10 x 10 ms.
  [[nodiscard]] EngineStatus validate_key(uint32_t key_select);
  // 7.2 / 7.3. On a boot timeout the VCPU is put back into reset with its clock off.
  [[nodiscard]] EngineStatus start(const AmdVideoUvdConfig& config);
  // 7.2 / 7.3 stop. UVD 3.1/4.2 polls whose budget runs out are not errors (as the document says); the result reports register faults only.
  [[nodiscard]] EngineStatus stop(UvdModel model);
  // UVD 3.1/4.2 clock mode (7.2 step 2): software (the start's choice) or hardware (restored by the stop).
  [[nodiscard]] EngineStatus set_dcm(UvdModel model, bool software);
  // UVD 4.2 power gating without DPM (7.2): nothing when the SMC already reports the wanted state; otherwise the PGFSM request and its
  // 20 ms (gate) or 30 ms (ungate) wait.
  [[nodiscard]] EngineStatus set_power_gating(UvdModel model, bool gate);
  // UVD 4.2 soft reset (7.2): stop, SRBM_SOFT_RESET.SOFT_RESET_UVD = 1, 5 ms, start.
  [[nodiscard]] EngineStatus soft_reset(const AmdVideoUvdConfig& config);

 private:
  [[nodiscard]] EngineStatus start_31_42(const AmdVideoUvdConfig& config);
  [[nodiscard]] EngineStatus start_50_60(const AmdVideoUvdConfig& config);
  [[nodiscard]] bool boot_vcpu(reg::Reg status, reg::Reg soft_reset, uint32_t vcpu_reset_bit);
  void abandon(UvdModel model);
  [[nodiscard]] EngineStatus finish();

  AmdVideoRegisters& regs_;
  AmdVideoPlatform& platform_;
  driver::ITimeSource& time_;
};

// The semaphore set-up hw_init writes through the decode ring after start (7.2): SEMA_WAIT_FAULT, SEMA_WAIT_INCOMPLETE and
// SEMA_SIGNAL_INCOMPLETE timeout controls = 0xFFFFF, SEMA_TIMEOUT_STATUS = 8, SEMA_CNTL = 3, as PACKET0 pairs (10 dwords). UVD 3.1 to 6.x.
[[nodiscard]] bool uvd_init_ring_packets(DwordWriter& w, UvdModel model);

// Register values of the sequences, named after the document.
inline constexpr uint32_t kUvdRbcIdle = 0x11010101u;             // UVD_RBC_RB_CNTL that forces the RBC idle (3.1 to 7.0)
inline constexpr uint32_t kUvd31LmiCtrl = 0x00203108u;           // UVD 3.1/4.2 UVD_LMI_CTRL
inline constexpr uint32_t kUvdMpcMuxA0 = 0x040C2040u, kUvdMpcMux = 0x88u;
inline constexpr uint32_t kUvdCgcGateModeBits = 0x7FFFF800u;     // UVD_CGC_CTRL per-block gate-mode bits
inline constexpr uint32_t kUvdCtxCgcCtrl2 = 0xC1, kUvdCtxLmiCacheCtrl = 0x9B;
inline constexpr uint32_t kUvdUnnamed3D49 = 0x3D49;              // no name in any header (quirk 21): bit 2 cleared by the stop
inline constexpr uint32_t kUvdPgfsmGate = 0x5FF, kUvdPgfsmUngate = 0x6FF;   // FSM_ADDR | POWER_DOWN / POWER_UP | P1_SELECT

}  // namespace hardware::amd_video
