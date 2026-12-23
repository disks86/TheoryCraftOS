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

// The PSP (MP0) of docs/Hardware/AMD/FirmwarePspSmu.md sections 6.2 to 6.4 and 7.2 steps 3, 5, 7, 9 and 10: the bootloader stages, the KM
// ring (bare metal and SR-IOV VF), the v3.1 IH reroute, and command submission with its fence, plus the builders of the ring commands the
// load sequence sends (LOAD_TOC, SETUP_TMR/VMR, LOAD_IP_FW, AUTOLOAD_RLC, DESTROY_TMR/VMR).
//
// AmdFwPsp owns the four buffers of section 4 (private 1 MiB, ring, fence, command) and gives them back in its destructor. Ring commands are
// serialized by a mutex; the bootloader runs before the ring exists, from the single init path.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwEnums.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwHeader.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwIdentify.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_fw {

enum class PspStatus : uint8_t {
  Ok,
  Timeout,         // a register or the fence did not reach the awaited value
  NoMemory,        // a buffer allocation failed
  BadImage,        // an image of 0 bytes or above 1 MiB
  NotSupported,    // the variant has no such service, or a register it needs is not in this layout
  NoRing,          // a ring command before ring_create()
  RingRejected,    // the sOS answered a ring create/destroy with a non-zero status in bits 15:0
  CommandFailed,   // the command's response status is non-zero (see PspResponse::status)
  BadArgument,     // a body larger than the command buffer leaves room for
};
const char* psp_status_name(PspStatus status);

// Byte offsets of the PSP registers of one layout.
struct PspRegisters {
  uint64_t at[kPspRegCount] = {};
  bool present[kPspRegCount] = {};
  bool has(PspReg r) const { return present[static_cast<uint32_t>(r)]; }
  uint64_t operator[](PspReg r) const { return at[static_cast<uint32_t>(r)]; }
};
[[nodiscard]] bool resolve_psp_registers(IAmdFwDevice& device, IpVersion mp0, bool sriov, PspRegisters* out);

// The 96-byte response at offset 864 of the command buffer.
struct PspResponse {
  uint32_t status = 0;
  uint32_t session_id = 0;
  uint64_t firmware_address = 0;
  uint32_t tmr_size = 0;
  uint32_t specific[8] = {};   // the command-specific response at +64 (BOOT_CFG: the configuration in [0]; 0x50/0x51: address, size)
};

// Section 6.4 layout constants.
inline constexpr uint32_t kPspRingBytes = 0x1000;
inline constexpr uint32_t kPspFrameBytes = 64;
inline constexpr uint32_t kPspCommandBytes = 1024;
inline constexpr uint32_t kPspCommandBodyOffset = 28;
inline constexpr uint32_t kPspResponseOffset = 864;
inline constexpr uint32_t kPspKmRingType = 2;
// Section 6.1 polling budgets.
inline constexpr uint64_t kPspBasicWaitPolls = 100'000;   // x 1 us
inline constexpr uint32_t kPspFencePolls = 20'000;
inline constexpr uint64_t kPspFenceIntervalUs = 150;      // the low end of 150 to 300 us
inline constexpr uint64_t kPspSettleUs = 20'000;          // the 20 ms waits

// IH reroute ids and values (6.3, v3.1).
inline constexpr uint32_t kIhRerouteVmcId = 3, kIhRerouteVmcValue = 0x0015244B;
inline constexpr uint32_t kIhRerouteUmcId = 4, kIhRerouteUmcValue = 0x0011216B;

// SETUP_TMR flags (7.2 step 9).
inline constexpr uint32_t kTmrFlagSriov = 1u << 0, kTmrFlagVirtPhyAddr = 1u << 1;

class AmdFwPsp {
 public:
  AmdFwPsp(IAmdFwDevice& device, driver::ITimeSource& time) : device_(device), time_(time) {}
  ~AmdFwPsp();
  AmdFwPsp(const AmdFwPsp&) = delete;
  AmdFwPsp& operator=(const AmdFwPsp&) = delete;

  // The variant, the register layout and the four buffers. `vram_private`: the private buffer goes to VRAM (SR-IOV, XGMI-connected parts).
  [[nodiscard]] PspStatus init(IpVersion mp0, bool sriov, bool vram_private = false);
  const PspTraits& traits() const { return traits_; }
  const PspRegisters& regs() const { return regs_; }

  // --- Bootloader (6.2)
  // The sOS already runs (C2PMSG_81 non-zero): the bootloader stages are skipped.
  bool sos_alive();
  // Every stage of this variant whose image the container has, in the order of 7.2 step 3. Skipped entirely when the sOS runs.
  [[nodiscard]] PspStatus run_bootloader(const PspContainer& container);
  // One stage: the image through the private buffer, the command, the waits. The sOS stage also waits for the sOS to start.
  [[nodiscard]] PspStatus load_stage(BootStage stage, ConstByteView image);
  // The sOS version (C2PMSG_58, v13 and later), read when the sOS stage finished.
  uint32_t sos_version() const { return sos_version_; }
  // The SPL stage was sent with the KDB image after the PSP refused the SPL image (v13 / v13.0.4 fallback, 7.2 step 3).
  bool spl_fell_back_to_kdb() const { return spl_fell_back_; }
  // v11, S3/S4 of a dGPU in reset: instead of the bootloader stages, wait until the trusted OS has settled: read C2PMSG_81, wait 1 ms, read
  // again; two equal reads end the wait. Up to 20 tries, then Timeout.
  [[nodiscard]] PspStatus wait_tos_unload();

  // --- KM ring (6.3)
  [[nodiscard]] PspStatus ih_reroute();   // v3.1 bare metal, before every ring create (ring_create() calls it)
  [[nodiscard]] PspStatus ring_create();
  [[nodiscard]] PspStatus ring_stop();    // SR-IOV: DESTROY_GPCOM_RING; bare metal: DESTROY_RINGS
  [[nodiscard]] PspStatus ring_destroy();
  // v13 SR-IOV register programming without a ring: GBR_IH_SET with id and value.
  [[nodiscard]] PspStatus program_register(uint32_t id, uint32_t value);

  // --- Commands (6.4)
  [[nodiscard]] PspStatus submit(PspCommand command, ConstByteView body, PspResponse* response = nullptr);
  // `response` (optional) receives the PSP's answer also when the call returns CommandFailed, so a caller can read the status.
  [[nodiscard]] PspStatus load_toc(ConstByteView toc, uint32_t* tmr_size, PspResponse* response = nullptr);
  [[nodiscard]] PspStatus setup_tmr(const GpuBuffer& tmr, uint64_t size, bool boot_time, PspResponse* response = nullptr);
  [[nodiscard]] PspStatus destroy_tmr(PspResponse* response = nullptr);
  [[nodiscard]] PspStatus load_ip_fw(uint64_t gpu_address, uint32_t size, uint32_t fw_type, PspResponse* response = nullptr);
  [[nodiscard]] PspStatus autoload_rlc(PspResponse* response = nullptr);
  // The RLC register list (`_rl.bin`, 7.2 step 12): the image through the private buffer, then LOAD_IP_FW with type REG_LIST (67).
  [[nodiscard]] PspStatus load_reg_list(ConstByteView image, PspResponse* response = nullptr);
  // Firmware reservation query (7.2 step 6): FB_FW_RESERV_ADDR (0x50) or FB_FW_RESERV_EXT_ADDR (0x51). The response carries the address
  // (high dword at +64, low at +68) and the size (+72). A PSP that does not know the command (status PSP_ERR_UNKNOWN_COMMAND) reports 0 / 0.
  [[nodiscard]] PspStatus fw_reservation(PspCommand command, uint64_t* address, uint32_t* size);

  // --- Trusted applications (8.9). The TA image goes through the private buffer; `shared` is the TA's 16 KiB shared buffer (empty for the ASD).
  // The session is written on Ok and also on CommandFailed (the PSP answered with a non-zero status, a warning on bare metal, 6.4).
  [[nodiscard]] PspStatus load_ta(ConstByteView image, const GpuBuffer& shared, bool asd, uint32_t* session, PspResponse* response = nullptr);
  [[nodiscard]] PspStatus invoke_ta(uint32_t session, uint32_t ta_command, PspResponse* response = nullptr);
  [[nodiscard]] PspStatus unload_ta(uint32_t session, PspResponse* response = nullptr);
  // BOOT_CFG (0x22): sub-command Set / Get / Invalidate with the feature bits (GECC = 1). Get returns the configuration in `*config`.
  [[nodiscard]] PspStatus boot_config(PspBootConfigCommand sub, uint32_t features, uint32_t* config = nullptr);

  // --- Other services (8.12)
  // Mode-1 reset through the PSP (v3.1, v11, v12): sOS ready, MODE1_RST, 500 ms, then the variant's C2PMSG_33 wait. NotSupported elsewhere.
  [[nodiscard]] PspStatus mode1_reset();
  // 13.0.10 after a fatal error: C2PMSG_67 += 0x10, then 1000 ms. NotSupported on other versions.
  [[nodiscard]] PspStatus fatal_error_quirk();
  // The SMU reload check of 8.12: MP1 FIRMWARE_FLAGS bit 0 (INTERRUPTS_ENABLED) over SMN, at 0x03B00000 | 0x3010028 on v3.1 and
  // 0x03B00000 | 0x3010024 on v11 / v12. False: no such check on this variant. Section 16: only v3.1 skips the SMU image when it reads set.
  [[nodiscard]] bool smu_firmware_running(bool* running);
  // 13.0.6 (8.12, 16): the auxiliary sOS is needed when MP1_PUB_SCRATCH0 (SMN 0x3B10090, the PMFW version) is below 0x557300 (85.115.0).
  // False on every other version. The answer goes to PspContainerOptions::aux_required_v2 before the container is parsed.
  bool aux_sos_required();
  // 13.0.2 / 13.0.6 / 13.0.14: the sOS must be reloaded when the container's sOS version differs from C2PMSG_58. False on other versions.
  bool sos_reload_needed(uint32_t container_sos_version);
  // USB-C PD firmware (v11 11.0.0/11.0.7 dGPU, v13, v14, v15.0.3): the image in a 1 MiB-aligned GPU buffer of the caller. Up to 240 s.
  [[nodiscard]] PspStatus usbc_pd_load(const GpuBuffer& image);
  [[nodiscard]] PspStatus usbc_pd_version(uint32_t* version);
  // Memory training command (8.11; v11, v13, v14, v15.0.3, the variants of the 6.2 table that offer the service): C2PMSG_36 = VRAM offset
  // of the training data >> 20 (`data_offset` must be 1 MiB aligned), C2PMSG_35 = DRAM long or short train, then bit 31 of C2PMSG_35.
  // The ready wait before the command and the completion wait after it share one budget of 3 s. Bits 15:0 non-zero: CommandFailed.
  [[nodiscard]] PspStatus memory_training_command(uint64_t data_offset, bool long_train);
  // SPI ROM (IFWI) update and dump (13.0.0/7/10/12/15, 14.0.2/3). `image` is a GPU buffer of the caller holding the image (update) or
  // receiving it (dump); it must stay alive until the call returns.
  [[nodiscard]] PspStatus spi_rom_update(const GpuBuffer& image);
  [[nodiscard]] PspStatus spi_rom_dump(const GpuBuffer& image);

  // --- PSP-to-host interrupt (14.3, MP0 15.0.8)
  [[nodiscard]] PspStatus interrupt_enable();
  [[nodiscard]] PspStatus interrupt_disable();
  [[nodiscard]] PspStatus interrupt_ack();

  bool ring_ready() const { return ring_created_; }
  uint32_t fence_value() const { return fence_value_; }
  // The buffers, for a test that plays the PSP.
  const GpuBuffer& ring_buffer() const { return ring_; }
  const GpuBuffer& private_buffer() const { return private_; }

 private:
  [[nodiscard]] bool wait(PspReg reg, uint32_t mask, uint32_t expected, uint64_t polls = kPspBasicWaitPolls);
  [[nodiscard]] bool wait_bootloader_ready();
  [[nodiscard]] PspStatus wait_ring_status(PspReg reg);
  [[nodiscard]] PspStatus copy_to_private(ConstByteView image);
  [[nodiscard]] PspStatus spi_command(uint32_t command, bool long_wait);
  [[nodiscard]] PspStatus spi_address(uint64_t address, uint32_t low_command, uint32_t high_command);
  void write_wptr(uint32_t wptr);
  uint32_t read_fence() const;
  void release_buffers();

  IAmdFwDevice& device_;
  driver::ITimeSource& time_;
  PspTraits traits_;
  PspRegisters regs_;
  IpVersion mp0_;
  bool sriov_ = false;
  bool initialized_ = false;
  GpuBuffer private_, ring_, fence_, command_;
  kernel::Mutex mutex_;
  bool ring_created_ = false;
  uint32_t wptr_ = 0;   // dwords
  uint32_t fence_value_ = 0;
  uint32_t sos_version_ = 0;
  bool spl_fell_back_ = false;
};

// The PSP 15.0.8 interrupt events (14.3): category bits 31:24 (1 command, 2 notification), command ID bits 7:0.
enum class PspEvent : uint32_t { UalConfigUpdate = 0x01000001, UalPause = 0x01000002, UalResume = 0x01000003 };
struct PspEventDecoded {
  uint8_t category = 0;
  uint8_t command = 0;
  bool known = false;   // one of the three UAL commands
};
PspEventDecoded decode_psp_event(uint32_t source_data);

// 8.12: the SPI ROM and USB-C PD constants.
inline constexpr uint32_t kSpiUpdateAddressLow = 2, kSpiUpdateAddressHigh = 3, kSpiUpdateFlash = 4;
inline constexpr uint32_t kSpiDumpAddressLow = 0xF, kSpiDumpAddressHigh = 0x10, kSpiDumpFlash = 0x11;
inline constexpr uint64_t kSpiLongWaitUs = 60'000'000, kSpiPollUs = 1000;
inline constexpr uint32_t kUsbcPdLoadCommand = 0x480u << 16, kUsbcPdVersionCommand = 0x2000000;
inline constexpr uint64_t kUsbcPdWaitUs = 240'000'000, kUsbcPdPollUs = 1'000'000;
// Memory training (8.11): the whole command, both waits, at most 3 s.
inline constexpr uint64_t kMemoryTrainingWaitUs = 3'000'000, kMemoryTrainingPollUs = 1000;
inline constexpr uint64_t kMode1WaitUs = 500'000, kFatalQuirkWaitUs = 1'000'000;
inline constexpr uint32_t kTosUnloadTries = 20;
inline constexpr uint64_t kTosUnloadIntervalUs = 1000;   // "1 to 2 ms": the low end
inline constexpr uint32_t kSos15_0_3Alive = 0xAAAA;     // MP0 15.0.3 sign of life in PCRU0 C2PMSG_35
inline constexpr uint32_t kTaSharedBytes = 16 * 1024;
inline constexpr uint32_t kPspErrUnknownCommand = 0x100;   // PSP_ERR_UNKNOWN_COMMAND (psp_gfx_if.h; status file)
inline constexpr uint32_t kSmuReloadFlagsV31 = 0x3010028, kSmuReloadFlagsV11 = 0x3010024;
inline constexpr uint32_t kMp1PubScratch0Smn = 0x3B10090, kAuxSosPmfwVersion = 0x557300;

}  // namespace hardware::amd_fw
