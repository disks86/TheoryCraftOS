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

// The SMU (MP1) mailboxes of docs/Hardware/AMD/FirmwarePspSmu.md sections 6.5 to 6.8:
//   - SwsmuMailbox: the swsmu message mailbox of MP1 11 and later, with the per-chip message map, the hung state, RAS priority and the SR-IOV
//     VF filter, plus the table transfers of 6.8;
//   - LegacyMailbox: the powerplay SMU 9/10/11 mailbox and the SMU 7 / SMU 8 mailboxes (6.7);
//   - send_debug_message(): the fire-and-forget debug mailbox (6.6);
//   - pmfw_running(): the MP1 firmware flags check (5.2).
// Every class reaches the hardware through an IRegisterSpace whose offsets resolve_mailbox() computed once.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwIdentify.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwSwsmuMaps.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_fw {

enum class SmuStatus : uint8_t {
  Ok,
  Timeout,           // the response register stayed 0
  Failed,            // 0xFF (swsmu), or a failure code of the older mailboxes: I/O error
  NotSupported,      // 0xFE, or a message this chip's map does not have
  InvalidArgument,   // 0xFD: valid command, prerequisites not met; or too many arguments
  Busy,              // 0xFC: busy with other commands, retry in 10 us
  Hung,              // undefined response; the mailbox refuses messages until firmware_reloaded()
  DeviceGone,        // SMU 7: 0xFFFF
  Dropped,           // SR-IOV VF: a message not allowed on a VF is not sent (6.5); RAS fatal: a non-priority message is not sent
};
const char* smu_status_name(SmuStatus status);

// The decoding of 6.5 step 6. 0 is Timeout; 0xFB (debug end), 0xFFFFFFFF and every other value are Hung.
SmuStatus decode_swsmu_response(uint32_t response);

// A mailbox with byte offsets in the register BAR.
struct ResolvedMailbox {
  uint64_t message = 0, response = 0;
  uint64_t arguments[4] = {};
  uint8_t argument_count = 0;
};
// From a layout of smu_traits(): segment-relative layouts through the MP1 segment bases of `device`, absolute ones (SMU 7/8) as MMIO dwords.
[[nodiscard]] bool resolve_mailbox(IAmdFwDevice& device, const MailboxLayout& layout, ResolvedMailbox* out);

// The default per-message poll count of swsmu (6.1): 2 000 000 polls of 1 us.
inline constexpr uint64_t kSwsmuPolls = 2'000'000;
// The powerplay managers (SMU 7/8/9/10): 1 000 000 polls of 1 us.
inline constexpr uint64_t kPowerplayPolls = 1'000'000;

class SwsmuMailbox {
 public:
  SwsmuMailbox(driver::IRegisterSpace& registers, driver::ITimeSource& time, const ResolvedMailbox& mailbox, const swsmu::BackendMap& map,
               uint64_t polls = kSwsmuPolls);
  SwsmuMailbox(const SwsmuMailbox&) = delete;
  SwsmuMailbox& operator=(const SwsmuMailbox&) = delete;

  // Running as an SR-IOV virtual function: messages without the VF flag are dropped.
  void set_virtual_function(bool vf) { vf_ = vf; }
  // A fatal RAS error was seen (13.0.6 class): from now on only RAS-priority messages are sent.
  void set_ras_fatal(bool fatal) { ras_fatal_ = fatal; }
  // The firmware was (re)loaded: the next message skips the pre-poll and a hung state is cleared.
  void firmware_reloaded();
  bool hung() const { return hung_; }

  struct Options {
    bool async = false;           // do not wait for the response (mode-2 reset)
    uint32_t* outputs = nullptr;  // on success, the argument registers read back
    uint8_t output_count = 0;     // how many of them (at most the mailbox's argument count)
  };
  // Sends message `message` of this chip's map with `arguments` (at most the mailbox's argument count; unused registers get 0).
  [[nodiscard]] SmuStatus send(swsmu::Message message, ArrayView<const uint32_t> arguments, const Options& options);
  [[nodiscard]] SmuStatus send(swsmu::Message message, uint32_t argument = 0, uint32_t* output = nullptr);

  // 6.8: the driver table address (SetDriverDramAddrHigh then Low; on a back end with only SetDriverDramAddr that message with the low and
  // high halves in arguments 0 and 1), and the transfers through that buffer. `table` is this chip's table;
  // `sub` the high 16 bits of the argument (0, or the workload bit of the activity monitor table).
  [[nodiscard]] SmuStatus set_driver_table(uint64_t gpu_address);
  [[nodiscard]] SmuStatus set_tool_table(uint64_t gpu_address);
  [[nodiscard]] SmuStatus table_to_smu(IAmdFwDevice& device, ByteView driver_table, swsmu::Table table, uint16_t sub, ConstByteView source);
  [[nodiscard]] SmuStatus table_from_smu(IAmdFwDevice& device, ConstByteView driver_table, swsmu::Table table, uint16_t sub, ByteView destination);

  const swsmu::BackendMap& map() const { return map_; }

 private:
  [[nodiscard]] SmuStatus send_locked(swsmu::Message message, ArrayView<const uint32_t> arguments, const Options& options);
  [[nodiscard]] bool wait_response(uint32_t* response);
  [[nodiscard]] SmuStatus table_argument(swsmu::Table table, uint16_t sub, uint32_t* out) const;
  [[nodiscard]] SmuStatus set_address(swsmu::Message high_message, swsmu::Message low_message, swsmu::Message single, uint64_t gpu_address);

  driver::IRegisterSpace& registers_;
  driver::ITimeSource& time_;
  ResolvedMailbox mailbox_;
  const swsmu::BackendMap& map_;
  uint64_t polls_;
  kernel::Mutex mutex_;
  bool initial_ = true;   // the first message after a load: no pre-poll
  bool hung_ = false;
  bool vf_ = false;
  bool ras_fatal_ = false;
};

// The older mailboxes of 6.7.
enum class LegacyKind : uint8_t {
  Powerplay,   // SMU 9/10/11 powerplay: response = 0, then the argument, then the message; any response but 1 fails (as Vega 20 does)
  Smu7,        // SMU 7 (CI, VI dGPU): the argument, then response = 0, then the message; 0xFE not supported, 0xFFFF device gone
  Smu8,        // SMU 8 (Carrizo, Stoney): the order of SMU 7
  Smu7Fusion,  // Kaveri, Kabini, Mullins (15.3.3): the argument, then the message, no wait and no response clear first; 1 OK, every other
               // value (0xFF, 0xFE and the ones the old driver let pass) a failure; query results come from SMC_SYSCON_MSG_ARG_0 (kv_query)
};

class LegacyMailbox {
 public:
  LegacyMailbox(driver::IRegisterSpace& registers, driver::ITimeSource& time, const ResolvedMailbox& mailbox, LegacyKind kind,
                uint64_t polls = kPowerplayPolls);
  LegacyMailbox(const LegacyMailbox&) = delete;
  LegacyMailbox& operator=(const LegacyMailbox&) = delete;

  // `message` is a PPSMC number (FirmwarePspSmu.SmuMessages.md). `has_argument` false: SMU 7/8 leave the argument register alone.
  [[nodiscard]] SmuStatus send(uint16_t message, uint32_t argument, bool has_argument, uint32_t* result = nullptr);
  [[nodiscard]] SmuStatus send(uint16_t message, uint32_t* result = nullptr) { return send(message, 0, false, result); }

  static SmuStatus decode(LegacyKind kind, uint32_t response);

 private:
  [[nodiscard]] bool wait_response(uint32_t* response);

  driver::IRegisterSpace& registers_;
  driver::ITimeSource& time_;
  ResolvedMailbox mailbox_;
  LegacyKind kind_;
  uint64_t polls_;
  kernel::Mutex mutex_;
};

// 6.6: parameter, message, response = 0; no response is awaited. `debug` is SmuTraits::debug resolved.
void send_debug_message(driver::IRegisterSpace& registers, const ResolvedMailbox& debug, uint32_t message, uint32_t parameter);
// Mode-1 reset through the debug mailbox (13.0.0, 13.0.10, 14.0.2/3): message 2.
inline constexpr uint32_t kDebugMessageMode1Reset = 2;

// 5.2: MP1 FIRMWARE_FLAGS bit 0 (INTERRUPTS_ENABLED) through SMN. False when the traits name no flags register.
[[nodiscard]] bool pmfw_running(IAmdFwDevice& device, const SmuTraits& traits);

}  // namespace hardware::amd_fw
