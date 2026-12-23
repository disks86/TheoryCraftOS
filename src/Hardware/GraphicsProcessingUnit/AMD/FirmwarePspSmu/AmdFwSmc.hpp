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

// The SMC of the SMU 7 generation (docs/Hardware/AMD/FirmwarePspSmu.md sections 5.3, 6.9, 7.4 and 15.3.3):
//   - AmdFwSmc: the SMC indirect space behind an index/data register pair: SMC registers, SMC RAM as big-endian byte strings with unaligned
//     heads and tails merged by read-modify-write, the raw firmware upload with auto-increment;
//   - smu7_probe() / smu7_start(): the VI dGPU start of 7.4 (already running, non-protected and protected mode), and the firmware header;
//   - the Kaveri / Kabini / Mullins access (15.3.3): the same indirect space through SMC_IND_INDEX_0 / _DATA_0, and the query result in
//     SMC_SYSCON_MSG_ARG_0.
// The index/data pair is one shared resource: every access takes the instance's mutex.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwIdentify.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwSmu.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_fw {

enum class SmcStatus : uint8_t {
  Ok,
  Misaligned,     // an address that must be dword aligned is not
  OutOfRange,     // the access reaches the RAM limit
  BadImage,       // an image that is empty, not a multiple of 4, or larger than the upload area
  Timeout,        // a poll ran out
  StartFailed,    // protected mode: SMU_STATUS.SMU_PASS was 0 after SMU_DONE
};
const char* smc_status_name(SmcStatus status);

// Where the index/data pair is (MMIO dwords) and which bit of the access-control register is the auto-increment.
struct SmcAccessLayout {
  uint32_t index = 0, data = 0, access_cntl = 0;
  uint32_t auto_increment = 0;   // the bit
  uint32_t ram_limit = 0;        // table accesses stop here (bytes)
  bool unaligned_ram = false;    // Kaveri: unaligned starts handled by read-modify-write; SMU 7 dGPU: the start must be aligned
};
// SMU 7 dGPU (5.3): SMC_IND_INDEX_11 / _DATA_11, SMC_IND_ACCESS_CNTL.AUTO_INCREMENT_IND_11, table limit 0x40000.
SmcAccessLayout smu7_access_layout();
// Kaveri / Kabini / Mullins (15.3.3): SMC_IND_INDEX_0 / _DATA_0, SMC_IND_ACCESS_CNTL (0x90) bit 0, RAM end 0x40000.
SmcAccessLayout kv_access_layout();

inline constexpr uint32_t kSmcFirmwareStart = 0x20000;        // the image and its header (5.3)
inline constexpr uint32_t kSmcUploadLimit = 0x20000;          // bytes of image (5.3, 7.4 step 3.3)
inline constexpr uint32_t kSmcTableLimit = 0x40000;           // table accesses
inline constexpr uint32_t kSmcRunningPc = 0x20100;            // SMC_PC_C at or above: the firmware runs (7.4 step 1)
inline constexpr uint32_t kSmcTestArgument = 0x20000;         // the Test message's argument (7.4 step 4.3)
inline constexpr uint32_t kKvSysconMsgArg0 = 0x80000068;      // SMC_SYSCON_MSG_ARG_0: the result of a query message (15.3.3)

class AmdFwSmc {
 public:
  AmdFwSmc(driver::IRegisterSpace& registers, const SmcAccessLayout& layout) : registers_(registers), layout_(layout) {}
  AmdFwSmc(const AmdFwSmc&) = delete;
  AmdFwSmc& operator=(const AmdFwSmc&) = delete;

  // An SMC-space register (0x80000000 system, 0xC0000000 RCU and thermal, 0xE0000000 SMU, or an SMC RAM word): index, then data.
  uint32_t read(uint32_t address);
  void write(uint32_t address, uint32_t value);
  void update(uint32_t address, uint32_t mask, uint32_t value);

  // SMC RAM, big-endian (6.9): `bytes` at `address`, b0..b3 forming (b0 << 24) | ... | b3. Partial dwords keep the bytes around them.
  [[nodiscard]] SmcStatus copy_to_smc(uint32_t address, ConstByteView bytes, uint32_t limit);
  [[nodiscard]] SmcStatus copy_from_smc(uint32_t address, ByteView bytes, uint32_t limit);
  // One aligned big-endian dword of SMC RAM (a table field).
  [[nodiscard]] SmcStatus read_dword(uint32_t address, uint32_t* value, uint32_t limit);
  [[nodiscard]] SmcStatus write_dword(uint32_t address, uint32_t value, uint32_t limit);

  // 7.4 step 3.3: index = 0x20000, auto-increment on, every image dword as stored in the file (little-endian load), auto-increment off.
  [[nodiscard]] SmcStatus upload_firmware(ConstByteView image);

  const SmcAccessLayout& layout() const { return layout_; }

 private:
  void set_index(uint32_t address);
  [[nodiscard]] SmcStatus check(uint32_t address, uint64_t bytes, uint32_t limit, bool aligned) const;
  uint32_t read_locked(uint32_t address);
  void write_locked(uint32_t address, uint32_t value);

  driver::IRegisterSpace& registers_;
  SmcAccessLayout layout_;
  kernel::Mutex mutex_;
};

// --- SMU 7 start (7.4)

struct Smu7State {
  bool running = false;          // ck_disable = 0 and SMC_PC_C >= 0x20100: nothing to upload
  bool protected_mode = false;   // SMU_FIRMWARE.SMU_MODE
  bool hard_key = false;         // SMU_FIRMWARE.SMU_SEL: `_smc.bin` when set, `_smc_sk.bin` when clear
};
// Steps 1 and 2: whether the SMC runs, and which mode and key it is in (the caller then picks the image with smu_file_name()).
Smu7State smu7_probe(AmdFwSmc& smc);

struct Smu7StartResult {
  SmuStatus test_message = SmuStatus::Ok;   // the Test message's mailbox status (protected mode; the verdict is SMU_PASS)
};
// Steps 3 or 4 for `state` (nothing when it runs): `image` is the SMC payload (parse_smc()). Polls of 1 us, kPowerplayPolls of them.
[[nodiscard]] SmcStatus smu7_start(AmdFwSmc& smc, LegacyMailbox& mailbox, driver::ITimeSource& time, const Smu7State& state, ConstByteView image,
                                   Smu7StartResult* result = nullptr);

// The SMU 7 firmware header at SMC 0x20000 (7.4): big-endian dwords.
struct Smu7FirmwareHeader {
  uint32_t version = 0, header_size = 0, flags = 0, entry_point = 0, code_size = 0, image_size = 0;
  uint32_t soft_registers = 0, dpm_table = 0, fan_table = 0;
};
[[nodiscard]] SmcStatus smu7_read_header(AmdFwSmc& smc, Smu7FirmwareHeader* out);
// Where the UcodeLoadStatus soft register is: soft-register base + 0x68 (Topaz, SMU71_SoftRegisters) or + 0x6C (Tonga, Fiji, Polaris, VegaM).
// False for a chip that is not an SMU 7.1 dGPU.
[[nodiscard]] bool smu7_ucode_load_status_offset(Chip chip, uint32_t* offset);

// --- Kaveri, Kabini, Mullins (15.3.3)

// A query message (SCLKDPM_GetEnabledMask): sent through `mailbox` (LegacyKind::Smu7Fusion), the result read from SMC_SYSCON_MSG_ARG_0.
[[nodiscard]] SmuStatus kv_query(LegacyMailbox& mailbox, AmdFwSmc& smc, uint16_t message, uint32_t* result);
// Temperature (15.3.3): SMC register 0xC0300E0C / 8 - 49, in degrees C.
int32_t kv_temperature(AmdFwSmc& smc);

}  // namespace hardware::amd_fw
