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

// The direct CP and RLC microcode load of GC 9 (docs/Hardware/AMD/FirmwarePspSmu.md sections 5.6 and 8.7), used when neither the PSP nor
// the SMU loads the graphics microcode (load type Direct, section 7.1):
//   - RLC stop / load / start / reset;
//   - the gfx CP (PFP, CE, ME) halt and load;
//   - the MEC halt, the instruction-cache base and the ME1 jump table (MEC2 runs the same image);
//   - the un-halt that is all that PSP loading leaves to the driver;
//   - RLC safe mode.
// The GUI-idle interrupt, the SERDES idle wait and the power-gating set-up of the RLC stop/resume belong to the GC family unit (their
// registers are in docs/Hardware/AMD/Vega.md, not in this document) and come through IGc9RlcHooks. Registers come from the generated
// AmdFwRegisters.hpp (namespace gc9), segment bases from IAmdFwDevice (Ip::Gc).
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwHeader.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwRegisters.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_fw {

enum class Gc9Status : uint8_t {
  Ok,
  Timeout,          // the SERDES masters did not go idle, or the RLC did not take the safe-mode command
  BadFirmware,      // a header that does not parse, a payload that is not whole dwords, a jump table outside the payload
  NoMemory,         // the MEC instruction-cache buffer could not be allocated
  NoRegisters,      // the device has no GC segment base for a register of 5.6
  HookFailed,       // IGc9RlcHooks::init_power_gating reported a failure
};
const char* gc9_status_name(Gc9Status status);

class IGc9RlcHooks {
 public:
  // CP_INT_CNTL_RING0 GUI-idle (and context busy/empty) interrupt enable, as the GC family programs it.
  virtual void set_gui_idle_interrupt(bool enable) = 0;
  // Waits for the RLC SERDES CU and non-CU masters to go idle. False: they did not.
  [[nodiscard]] virtual bool wait_serdes_idle() = 0;
  // The RLC power-gating set-up of the resume (8.7 "set up power gating"). False: it failed.
  [[nodiscard]] virtual bool init_power_gating() = 0;

 protected:
  constexpr IGc9RlcHooks() = default;
  ~IGc9RlcHooks() = default;
};

// The bits of 5.6 (and GRBM_SOFT_RESET.SOFT_RESET_RLC, bit 2, from docs/Hardware/AMD/Vega.md's register table).
namespace gc9bits {
inline constexpr uint32_t kSoftResetRlc = 1u << 2;
inline constexpr uint32_t kRlcEnableF32 = 1u << 0;
// CP_MEC_CNTL: MEC_INVALIDATE_ICACHE 4, ME1 pipe 0-3 reset 16-19, ME2 pipe 0-1 reset 20-21, ME2_HALT 28, ME1_HALT 30.
inline constexpr uint32_t kMecHaltAll = (1u << 4) | (0xFu << 16) | (0x3u << 20) | (1u << 28) | (1u << 30);
// CP_ME_CNTL: CE/PFP/ME_INVALIDATE_ICACHE 4/6/8, CE pipe resets 16-17, PFP 18-19, ME 20-21, CE_HALT 24, PFP_HALT 26, ME_HALT 28.
inline constexpr uint32_t kMeHaltAll = (1u << 4) | (1u << 6) | (1u << 8) | (0x3Fu << 16) | (1u << 24) | (1u << 26) | (1u << 28);
// CP_CPC_IC_BASE_CNTL: VMID 3:0, CACHE_POLICY 24.
inline constexpr uint32_t kIcBaseVmidMask = 0xF, kIcBaseCachePolicy = 1u << 24;
// RLC_SAFE_MODE: CMD 0, MESSAGE 4:1, RESPONSE 11:8.
inline constexpr uint32_t kSafeModeCmd = 1u << 0, kSafeModeMessageShift = 1;
inline constexpr uint32_t kRlcUcodeStart = 0x2000;   // RLC_GPM_UCODE_ADDR before the payload
}  // namespace gc9bits

class AmdFwGc9Load {
 public:
  // `apu`: the RLC start of a dGPU also enables the GUI-idle interrupt. `polls` bounds the safe-mode wait (usec_timeout of 6.1).
  AmdFwGc9Load(IAmdFwDevice& device, driver::ITimeSource& time, IGc9RlcHooks& hooks, bool apu, uint64_t polls = 100'000);
  ~AmdFwGc9Load();
  AmdFwGc9Load(const AmdFwGc9Load&) = delete;
  AmdFwGc9Load& operator=(const AmdFwGc9Load&) = delete;

  // --- RLC (8.7)
  // RLC_ENABLE_F32 = 0, GUI-idle interrupt off, wait for the SERDES masters.
  [[nodiscard]] Gc9Status rlc_stop();
  // RLC_ENABLE_F32 = 1, 50 us; dGPU: GUI-idle interrupt on, 50 us.
  [[nodiscard]] Gc9Status rlc_start();
  // GRBM_SOFT_RESET.SOFT_RESET_RLC = 1, 50 us, = 0, 50 us.
  [[nodiscard]] Gc9Status rlc_reset();
  // RLC_GPM_UCODE_ADDR = 0x2000, the payload dwords to RLC_GPM_UCODE_DATA, ADDR = the firmware version.
  [[nodiscard]] Gc9Status rlc_load(ConstByteView rlc_file);
  // The resume: stop, clear RLC_CGCG_CGLS_CTRL, power gating, then (direct load) the microcode, then start.
  [[nodiscard]] Gc9Status rlc_resume(ConstByteView rlc_file, bool direct_load);

  // --- gfx CP
  [[nodiscard]] Gc9Status cp_gfx_halt(bool halt);
  // Halt, then PFP, CE and ME: ADDR = 0, the payload dwords, ADDR = the version (ME through CP_ME_RAM_WADDR / DATA).
  [[nodiscard]] Gc9Status cp_gfx_load(ConstByteView pfp_file, ConstByteView ce_file, ConstByteView me_file);

  // --- MEC
  [[nodiscard]] Gc9Status cp_compute_halt(bool halt);
  // Halt; the MEC payload into a GPU buffer (4 KiB aligned, kept until the next load or destruction); CP_CPC_IC_BASE_CNTL VMID 0,
  // CACHE_POLICY 0; IC_BASE_LO/HI = the buffer address; the ME1 jump table (jt_size dwords at jt_offset of the payload), ADDR = version.
  [[nodiscard]] Gc9Status cp_compute_load(ConstByteView mec_file);
  const GpuBuffer& mec_image() const { return mec_image_; }

  // Under PSP loading: the engines are only un-halted (CP_ME_CNTL and CP_MEC_CNTL halt, reset and invalidate bits cleared).
  [[nodiscard]] Gc9Status unhalt();

  // --- RLC safe mode: only when the RLC runs and the chip supports CGCG, MGCG or 3D-CGCG (`clock_gating`).
  [[nodiscard]] Gc9Status enter_safe_mode(bool clock_gating);
  [[nodiscard]] Gc9Status exit_safe_mode();
  bool in_safe_mode() const { return in_safe_mode_; }

  static constexpr uint64_t kSettleUs = 50;

 private:
  [[nodiscard]] bool reg(gc9::GcRegister r, uint64_t* offset) const;
  [[nodiscard]] Gc9Status write(gc9::GcRegister r, uint32_t value);
  [[nodiscard]] Gc9Status read(gc9::GcRegister r, uint32_t* value);
  [[nodiscard]] Gc9Status port_load(gc9::GcRegister addr, gc9::GcRegister data, uint32_t start, ConstByteView dwords, uint32_t version);

  IAmdFwDevice& device_;
  driver::ITimeSource& time_;
  IGc9RlcHooks& hooks_;
  bool apu_;
  uint64_t polls_;
  bool in_safe_mode_ = false;
  GpuBuffer mec_image_;
};

}  // namespace hardware::amd_fw
