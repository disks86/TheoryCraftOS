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

// The FSP message queue of GH100 and later (docs/Hardware/Nvidia/Falcon.md 13.4, framing of GspRm.md 8.8): the boot wait on
// THERM_I2CS_SCRATCH, one EMEM channel (1 KiB) with a command queue and a message queue that are not circular (every message starts at EMEM
// offset 0), and the MCTP / NVDM framing with the FSP_RESPONSE check. The host never loads code into FSP. What the messages carry (the COT
// payload, the PRC knobs) is the GSP boot's (GspRm.md 8.8.3).
//
// One kernel::Mutex makes a command and its response one exchange: FSP takes one message at a time in each direction.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Falcon/NvFalcon.hpp"
#include "Kernel/Sync.hpp"

namespace hardware::nv_falcon {

inline constexpr uint32_t kFspQueueBytes = 1024;                // EMEM channel 0 (GspRm.md 8.8.1), nova's limit
inline constexpr uint64_t kFspBootTimeoutUs = 4'000'000;        // about 4 s
inline constexpr uint64_t kFspQueueTimeoutUs = 2'000'000;       // about 1000 polls of 1 to 2 ms; nova 2 s
inline constexpr uint64_t kFspPollUs = 1'000;
inline constexpr uint32_t kFspBootComplete = 0xff;
// Queue registers, offsets from the FSP base (Falcon.Registers.md: 0x8f2c00 + 8i, 0x8f2c04 + 8i, 0x8f2c80, 0x8f2c84).
inline constexpr uint32_t kFspQueueHead = 0xc00, kFspQueueTail = 0xc04, kFspMsgqHead = 0xc80, kFspMsgqTail = 0xc84;

// The FSP boot status register: THERM_I2CS_SCRATCH, 0x0200bc on GH100 and GB10x, 0x00ad00bc on GB20x. 0 for a chip without FSP.
uint32_t nv_falcon_fsp_boot_register(const NvFalconChip& chip);
// Polls it until FSP reports its boot complete (0xff). FirmwareError when it still reads 0 (boot failed) at the end, Timeout for any other
// value, Unsupported on chips without FSP, DeviceLost / PrivBlocked for such reads.
[[nodiscard]] NvFalconStatus nv_falcon_fsp_wait_boot(driver::IRegisterSpace& bar0, driver::ITimeSource& time, const NvFalconChip& chip);

// MCTP transport header (single packet: SOM bit 31, EOM bit 30, everything else 0) and NVDM header (type 0x7e vendor-defined PCI, vendor
// 0x10de in bits 23:8, the NVDM type in bits 31:24).
inline constexpr uint32_t kMctpSom = 1u << 31, kMctpEom = 1u << 30;
inline constexpr uint32_t kMctpMessageTypeVendorPci = 0x7e, kNvidiaVendorId = 0x10de;
inline constexpr uint8_t kNvdmPrc = 0x13, kNvdmCot = 0x14, kNvdmResponse = 0x15;
constexpr uint32_t nv_falcon_mctp_header() { return kMctpSom | kMctpEom; }
constexpr uint32_t nv_falcon_nvdm_header(uint8_t type) { return kMctpMessageTypeVendorPci | (kNvidiaVendorId << 8) | (uint32_t{type} << 24); }

struct NvFalconFspResponse {
  uint32_t task_id = 0, command_type = 0, error = 0;
};

class NvFalconFsp {
 public:
  explicit NvFalconFsp(NvFalcon& fsp) : fsp_(fsp) {}
  NvFalconFsp(const NvFalconFsp&) = delete;
  NvFalconFsp& operator=(const NvFalconFsp&) = delete;

  // One packet (a whole multiple of 4 bytes, at most 1 KiB): wait for the command queue to be empty, write EMEM from offset 0 with
  // auto-increment, then QUEUE_TAIL = size - 4 and QUEUE_HEAD = 0.
  [[nodiscard]] NvFalconStatus send(ConstByteView packet);
  // One message into `out`: wait for MSGQ_HEAD != MSGQ_TAIL, size = tail - head + 4 (a multiple of 4, at most 1 KiB and at most
  // out.size(): Protocol otherwise, after which the queue is released anyway), read EMEM from offset 0, then MSGQ_TAIL = 0, MSGQ_HEAD = 0.
  [[nodiscard]] NvFalconStatus receive(ByteView out, uint32_t* bytes);

  // A command of NVDM `type` with `payload` (a multiple of 4 bytes, at most 1 KiB - 8), framed with the two headers, and its response:
  // the reply must be a single packet with the vendor-defined PCI type, NVIDIA's vendor ID and NVDM type 0x15, at least 12 payload bytes
  // {task ID, command type, error}; FirmwareError when it names another command or an error. Payload bytes after those 12 go to `extra`
  // (`extra_bytes` of them; Protocol when `extra` is too small).
  [[nodiscard]] NvFalconStatus command(uint8_t type, ConstByteView payload, NvFalconFspResponse* response, ByteView extra = {},
                                       uint32_t* extra_bytes = nullptr);

 private:
  [[nodiscard]] NvFalconStatus send_locked(ConstByteView packet);
  [[nodiscard]] NvFalconStatus receive_locked(ByteView out, uint32_t* bytes);

  NvFalcon& fsp_;
  kernel::Mutex mutex_;
  uint8_t buffer_[kFspQueueBytes] = {};   // (mutex_) the framed command, then the reply
};

}  // namespace hardware::nv_falcon
