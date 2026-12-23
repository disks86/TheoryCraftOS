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

// The FSP boot of GH100, GB10x and GB20x (docs/Hardware/Nvidia/GspRm.md sections 7.3, 8.7.2, 8.8, 15.3; Falcon.md 13.4):
//
//   - the FSP secure-boot wait (NV_THERM_I2CS_SCRATCH == 0xff),
//   - the EMEM transport of channel 0 (one message of at most 1 KiB in each direction, every message at EMEM offset 0),
//   - MCTP/NVDM framing and the response check,
//   - the COT message (NVDM_PAYLOAD_COT, 860 bytes) and the PRC configuration-knob read,
//   - GSP_FMC_BOOT_PARAMS (80 bytes),
//   - the wait for the GSP lockdown release with the FMC's mailbox protocol (7.3 step 6).
//
// NvGspFspBoot keeps the DMA copies the FMC reads (the FMC image and the boot parameters) from the cold boot to the resume, which sends the
// COT message again with the suspend/resume metadata (15.3). FSP is untrusted for the host's memory safety: a reply is bounded by the
// 1 KiB channel and every field is checked before use.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspFalcon.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspFirmware.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspWpr.hpp"

namespace hardware::nv_gsp {

enum class NvGspFspStatus : uint8_t {
  Ok,
  SecureBootTimeout,  // NV_THERM_I2CS_SCRATCH did not read 0xff
  QueueBusy,          // FSP did not take the previous message
  NoReply,            // no message from FSP within 2 s
  BadMessage,         // the host's message is empty, not a multiple of 4 or larger than the channel
  BadReply,           // the reply breaks the framing (size, SOM/EOM, type, vendor, NVDM type, command type)
  FspError,           // the response's errorCode is non-zero (`code`)
  LockdownTimeout,    // the GSP lockdown was not released within 30 s
  FmcError,           // GSP mailbox0 holds an FMC error code (`code`)
  DeviceDead,         // a register read all-ones
  BadArgument,        // an input that cannot be encoded (a section larger than its COT field)
  OutOfMemory,
  NotFspChip,         // the chip boots through the booter
};
[[nodiscard]] const char* nv_gsp_fsp_status_name(NvGspFspStatus status);

struct NvGspFspResult {
  NvGspFspStatus status = NvGspFspStatus::Ok;
  uint32_t code = 0;
  bool ok() const { return status == NvGspFspStatus::Ok; }
};

// --- 8.8.2 framing
inline constexpr uint32_t kMctpSom = 1u << 31;
inline constexpr uint32_t kMctpEom = 1u << 30;
inline constexpr uint32_t kMctpTypeVendorPci = 0x7e;
inline constexpr uint32_t kNvdmVendorNvidia = 0x10de;
inline constexpr uint8_t kNvdmTypePrc = 0x13;
inline constexpr uint8_t kNvdmTypeCot = 0x14;
inline constexpr uint8_t kNvdmTypeResponse = 0x15;
inline constexpr uint32_t kFspHeaderBytes = 8;           // MCTP + NVDM
inline constexpr uint32_t kFspResponseBytes = 12;        // taskId, commandNvdmType, errorCode
inline constexpr uint32_t kFspChannelBytes = 1024;       // EMEM channel 0

[[nodiscard]] constexpr uint32_t nv_gsp_mctp_header() { return kMctpSom | kMctpEom; }
[[nodiscard]] constexpr uint32_t nv_gsp_nvdm_header(uint8_t nvdm_type) {
  return kMctpTypeVendorPci | (kNvdmVendorNvidia << 8) | (uint32_t{nvdm_type} << 24);
}
// Checks a received message as a response to a command of `nvdm_type` (8.8.2). On Ok, `extra` is what follows the 12-byte response header.
[[nodiscard]] NvGspFspResult nv_gsp_check_fsp_response(ConstByteView message, uint8_t nvdm_type, ConstByteView* extra);

// --- 8.8.3 the COT message
inline constexpr uint32_t kCotPayloadBytes = 860;
inline constexpr uint32_t kCotHashBytes = 48;
inline constexpr uint32_t kCotKeyBytes = 384;
inline constexpr uint32_t kCotSignatureBytes = 384;
inline constexpr uint64_t kCotFrtsVidmemBytes = 1ull << 20;

struct NvGspCotParams {
  uint16_t version = 0;                     // 1 GH100, 2 GB10x and GB20x (the FMC's COT version)
  uint64_t fmc_address = 0;                 // DMA address of the FMC image section
  uint64_t frts_vidmem_offset = 0;          // from the end of VRAM; 0 on resume
  uint32_t frts_vidmem_size = 0;            // 1 MiB; 0 on resume
  ConstByteView hash, public_key, signature;
  uint64_t boot_params_address = 0;         // GSP_FMC_BOOT_PARAMS
};
// Fills the 860-byte payload. False when the hash is not 48 bytes or the key or signature exceeds 384.
[[nodiscard]] bool nv_gsp_fill_cot_payload(const NvGspCotParams& params, ByteView out);

// --- 8.7.2 GSP_FMC_BOOT_PARAMS
inline constexpr uint32_t kGspDmaTargetLocalFb = 0;
inline constexpr uint32_t kGspDmaTargetCoherentSystem = 1;
inline constexpr uint32_t kGspDmaTargetNoncoherentSystem = 2;

struct NvGspFmcBootParams {
  uint32_t regkeys = 0;                          // 0 without confidential computing or NVLink encryption
  uint32_t rm_desc_target = kGspDmaTargetCoherentSystem;
  uint32_t rm_desc_size = 256;                   // GspFwWprMeta, or GspFwSRMeta on resume
  uint64_t rm_desc_address = 0;
  uint32_t boot_args_target = kGspDmaTargetNoncoherentSystem;
  uint64_t boot_args_address = 0;                // the libos argument page
};
// Fills the 80 bytes (carve-out 0, bIsGspRmBoot 1, SPDM parameters 0).
void nv_gsp_fill_fmc_boot_params(const NvGspFmcBootParams& params, ByteView out);

// --- 8.8.1 the transport, 8.8 messages, 7.3 steps 1 and 6

class NvGspFsp {
 public:
  static constexpr uint64_t kSecureBootTimeoutUs = 5'000'000;   // 6: 4000 x 1-2 ms or 5 s
  static constexpr uint64_t kQueueIdleTimeoutUs = 2'000'000;    // Falcon.md 13.4: about 1000 polls of 1 to 2 ms
  static constexpr uint64_t kReplyTimeoutUs = 2'000'000;        // 6
  static constexpr uint64_t kLockdownTimeoutUs = 30'000'000;    // 6: 30 s (nova)
  static constexpr uint64_t kPollUs = 1'000;

  NvGspFsp(driver::IRegisterSpace& bar0, driver::ITimeSource& time, const NvGspChip& chip) : bar0_(bar0), time_(time), chip_(chip) {}

  // 7.3 step 1: NV_THERM_I2CS_SCRATCH (0x0200bc GH100 and GB10x, 0xad00bc GB20x) reads 0xff.
  [[nodiscard]] NvGspFspResult wait_secure_boot();
  // One message to FSP (8.8.1 send). `message` is a multiple of 4, 4 to 1024 bytes.
  [[nodiscard]] NvGspFspResult send(ConstByteView message);
  // One message from FSP into `buffer` (8.8.1 receive); `size` receives its length.
  [[nodiscard]] NvGspFspResult receive(ByteView buffer, uint32_t* size);
  // Frames `payload` as an NVDM message of `nvdm_type`, sends it, receives the response and checks it. On Ok, `extra` (may be empty)
  // receives up to its size of what follows the response header and `extra_size` its length.
  [[nodiscard]] NvGspFspResult command(uint8_t nvdm_type, ConstByteView payload, ByteView extra, uint32_t* extra_size);
  // The PRC knob read (8.8.3): sub-message 0x0c, `flags` bit 1 for the value active this boot, `object_id` (0x29 vGPU mode).
  [[nodiscard]] NvGspFspResult read_prc_knob(uint8_t object_id, uint8_t flags, uint16_t* value);
  // Sends the COT message and checks the reply (7.3 step 5).
  [[nodiscard]] NvGspFspResult send_cot(const NvGspCotParams& params);

 private:
  driver::IRegisterSpace& bar0_;
  driver::ITimeSource& time_;
  const NvGspChip& chip_;
};

inline constexpr uint8_t kPrcReadSubMessage = 0x0c;
inline constexpr uint8_t kPrcFlagActiveBoot = 1u << 1;
inline constexpr uint8_t kPrcObjectVgpuMode = 0x29;

// 7.3 step 6: polls until GSP HWCFG2 is readable (neither 0 nor 0xbadf41xx); then, while mailbox0 is non-zero and MAILBOX1:MAILBOX0 still
// equals `boot_params_address`, keeps polling; a different non-zero mailbox0 is an FMC error; mailbox0 0 waits for HWCFG2 bit 13 to clear.
[[nodiscard]] NvGspFspResult nv_gsp_wait_lockdown_release(NvGspFalcon& gsp, driver::ITimeSource& time, uint64_t boot_params_address,
                                                          uint64_t timeout_us = NvGspFsp::kLockdownTimeoutUs);

// The DMA memory of the FSP boot, kept until the driver unloads.
class NvGspFspBoot {
 public:
  NvGspFspBoot() = default;

  // 7.3 steps 1, 2 (the DMA copy of the FMC image), 4, 5 and 6: `wpr_meta_address` is the sizes-only GspFwWprMeta (8.5.3), `layout` its
  // layout (for frtsVidmemOffset), `libos_address` the libos argument page. GSP-RM is then started with nv_gsp_start_rm (7.3 step 7).
  [[nodiscard]] NvGspFspResult boot(const NvGspChip& chip, const NvGspFmcImage& fmc, const NvGspWprLayout& layout, uint64_t wpr_meta_address,
                                    uint64_t libos_address, NvGspFalcon& gsp, driver::IRegisterSpace& bar0, driver::ITimeSource& time,
                                    allocators::IAllocator& allocator);
  // 15.3: the kept boot parameters with the S/R metadata (`sr_meta_target`: 2 when it is uncached, as NVIDIA's driver allocates it), the
  // COT message again with the FRTS fields 0, and the lockdown wait.
  [[nodiscard]] NvGspFspResult resume(const NvGspChip& chip, const NvGspFmcImage& fmc, uint64_t sr_meta_address, uint32_t sr_meta_target,
                                      NvGspFalcon& gsp, driver::IRegisterSpace& bar0, driver::ITimeSource& time);
  void release() {
    image_.release();
    params_.release();
  }
  uint64_t fmc_address() const { return image_.bus(); }
  uint64_t boot_params_address() const { return params_.bus(); }
  ConstByteView boot_params() const { return params_.view().first(80); }

 private:
  [[nodiscard]] NvGspFspResult exchange(const NvGspChip& chip, const NvGspFmcImage& fmc, uint64_t frts_offset, uint32_t frts_size, NvGspFalcon& gsp,
                          driver::IRegisterSpace& bar0, driver::ITimeSource& time);

  driver::DmaBuffer image_;    // the FMC "image" section
  driver::DmaBuffer params_;   // GSP_FMC_BOOT_PARAMS
  NvGspFmcBootParams boot_params_;
};

}  // namespace hardware::nv_gsp
