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

#pragma once
#include <stdint.h>
#include "Hardware/Clock/IClock.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Soc21/AmdCarveOut.hpp"
#include "Hardware/VideoCodec/AMD/AmdVcn1.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware {

// The Platform Security Processor of a SOC21 APU (MP0 13.0.x and 14.0.0/1/4: Phoenix, Hawk Point, Strix Point, Strix Halo, Krackan), as the
// amdgpu driver's psp_v13_0.c and amdgpu_psp.c drive it. On these chips the firmware has already started the PSP's trusted OS; the driver gives it
// a command ring (the GPCOM or "KM" ring) in video memory, the table of contents of the graphics firmware (LOAD_TOC, which says how large the
// trusted memory region must be), that region (SETUP_TMR), and then every microcode image of the graphics, DMA and media engines (LOAD_IP_FW),
// which the PSP checks and copies into the region. AUTOLOAD_RLC then has the RLC start the graphics engine from there.
//
// Every command is a 1 KiB buffer in video memory that a 64-byte ring frame points at; the PSP answers by writing the frame's fence value and a
// status into the buffer. All waits have deadlines; nothing here spins forever.
enum class AmdPspError : uint8_t {
  None,
  NotReady,     // the trusted OS never said it takes commands (C2PMSG_64 bit 31)
  RingRefused,  // the ring was not accepted (a status in C2PMSG_64's low bits, or no answer)
  NoMemory,     // no room in the carve-out
  Timeout,      // a command's fence was never written
  Status,       // the PSP answered with a non-zero status (last_status())
  BadFirmware,  // an image is empty or larger than the PSP's buffer
  BadState,     // called in the wrong order
};
const char* amd_psp_error_name(AmdPspError error);

// What the PSP calls each microcode image (psp_gfx_if.h, enum psp_gfx_fw_type): the SOC21 ones this driver loads.
enum class AmdPspFirmwareType : uint32_t {
  CpMe = 1,
  CpPfp = 2,
  CpMec = 4,
  RlcV = 7,
  RlcG = 8,
  Vcn = 13,
  RlcRestoreListGpmMem = 20,
  RlcRestoreListSrmMem = 21,
  RlcRestoreListSrmCntl = 22,
  Toc = 24,
  RlcP = 25,
  RlcIram = 26,
  CpMes = 33,
  MesStack = 34,
  RlcDramBoot = 48,
  Vcn0Ram = 49,
  Dmub = 51,
  ImuI = 68,
  ImuD = 69,
  SdmaTh0 = 71,
  SdmaTh1 = 72,
  CpMesKiq = 81,
  MesKiqStack = 82,
  Vpe = 102,
};

class AmdPsp13 {
 public:
  // C2PMSG registers (mp_13_0_x / mp_14_0_x offsets, MP0 segment 0), in dwords from MP0's first base.
  static constexpr uint32_t kC2pmsg64 = 0x0080, kC2pmsg67 = 0x0083, kC2pmsg69 = 0x0085, kC2pmsg70 = 0x0086, kC2pmsg71 = 0x0087, kC2pmsg81 = 0x0091;
  static constexpr uint32_t kResponseFlag = 0x80000000u, kStatusMask = 0x0000FFFFu;
  static constexpr uint32_t kInitGpcomRing = 0x00020000u, kDestroyRings = 0x00030000u;
  // Command buffer layout (psp_gfx_cmd_resp): header, the command at +28, the response at +864.
  static constexpr uint32_t kCmdBytes = 1024, kCmdId = 8, kCmdBody = 28, kResponse = 864, kResponseStatus = 864, kResponseFwAddrLo = 872,
                            kResponseFwAddrHi = 876, kResponseTmrSize = 880;
  static constexpr uint32_t kFrameBytes = 64, kRingBytes = 0x1000;
  static constexpr uint64_t kFirmwareBufferBytes = 1u << 20;   // PSP_1_MEG: the buffer images are copied into for the PSP to read
  static constexpr uint32_t kCmdLoadIpFw = 6, kCmdSetupTmr = 5, kCmdLoadToc = 0x20, kCmdAutoloadRlc = 0x21;

  // `mp0` is the first base address (in dwords) of MP0 in the register BAR. The carve-out and the clock must outlive the PSP.
  AmdPsp13(IVcnRegisters& registers, uint64_t mp0, AmdCarveOut& memory, const IClock* clock) : regs_(registers), mp0_(mp0), memory_(memory), clock_(clock) {}

  // The trusted OS runs (C2PMSG_81, its version, is not 0).
  bool trusted_os_alive();
  uint32_t trusted_os_version() { return reg(kC2pmsg81); }
  // Allocates the ring, command, fence and firmware buffers and creates the ring.
  [[nodiscard]] AmdPspError start();
  // LOAD_TOC: gives the PSP the graphics firmware's table of contents; *tmr_bytes is the size of trusted memory it asks for.
  [[nodiscard]] AmdPspError load_toc(ConstByteView toc, uint32_t* tmr_bytes);
  // Allocates `bytes` of trusted memory, naturally aligned (as the hardware engineers ask amdgpu to: the start a multiple of the size, at
  // least 1 MiB), and hands it over with SETUP_TMR.
  [[nodiscard]] AmdPspError setup_tmr(uint32_t bytes);
  // LOAD_IP_FW: one image, copied into the firmware buffer first.
  [[nodiscard]] AmdPspError load_firmware(AmdPspFirmwareType type, ConstByteView image);
  // AUTOLOAD_RLC: every graphics image is in; the RLC starts the engine from the trusted memory.
  [[nodiscard]] AmdPspError autoload_rlc();
  // DESTROY_RINGS: before the system lets go of the GPU (the PSP must not keep writing into memory that is given back).
  void stop();

  uint32_t last_status() const { return last_status_; }
  uint32_t last_command() const { return last_command_; }
  const AmdCarveOut::Block& tmr() const { return tmr_; }
  bool running() const { return running_; }

 private:
  uint32_t reg(uint32_t offset) { return regs_.read(static_cast<uint32_t>(mp0_ + offset)); }
  void set_reg(uint32_t offset, uint32_t value) { regs_.write(static_cast<uint32_t>(mp0_ + offset), value); }
  // Waits until (register & mask) == value, for at most `us` microseconds.
  bool wait_register(uint32_t offset, uint32_t mask, uint32_t value, uint64_t us);
  void delay(uint64_t us);
  // Writes the command (its id and body are already in the command buffer), rings it, waits for its fence; the status is in last_status_.
  [[nodiscard]] AmdPspError submit(uint32_t command);
  void prepare(uint32_t command);   // clears the command buffer and writes the header

  IVcnRegisters& regs_;
  uint64_t mp0_;
  AmdCarveOut& memory_;
  const IClock* clock_;
  AmdCarveOut::Block ring_, command_, fence_, firmware_, tmr_;
  uint32_t fence_value_ = 0;
  uint32_t last_status_ = 0, last_command_ = 0;
  bool running_ = false;
};

}  // namespace hardware
