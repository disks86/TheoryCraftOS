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

// The NNC commands inside passthrough transactions (docs/Hardware/Qualcomm/CloudAi100.md 10.3, 10.3.1, 10.3.2, 11.2; layouts in
// CloudAi100.Nnc.md, generated into QcomAicNnc.hpp): what a runtime sends to the QSM to query the card, load constants and network ELFs,
// activate and deactivate networks on DBCs, move activations between states, and manage resource groups.
//
// Two layers:
// - nnc_command::encode_* / decode_*: pure functions over views. Each encoder builds one command in the layout of the companion (every field,
//   zero padding, the length a multiple of 8 as a passthrough needs); each decoder takes an untrusted answer and refuses one of the wrong type
//   or shorter than its layout. Strings are copied up to their first NUL and always NUL-terminated.
// - QcomAicCommands: one client of QcomAicManage that sends the commands with the transactions that go with them (the DMA transfer under the
//   command's tag, the activate or deactivate transaction for the DBC) and follows long-running commands (10.3.1): a WORK_IN_PROGRESS answer
//   is followed by PROGRESS_CHECK messages every `progress_interval_us` until the real answer comes or `progress_limit_us` has passed (then the
//   call is abandoned with Timeout). NNC status SS_UNDER_SSR on ACTIVATE or DEACTIVATE is TryAgain (10.3.2); any other nonzero NNC status
//   is DeviceError with the code in last_nnc_status().
//
// Threads: one QcomAicCommands is used by one thread at a time (it keeps the last NNC status); several objects over one QcomAicManage may run
// at once.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/NeuralProcessingUnit/Qualcomm/CloudAi100/QcomAicManage.hpp"
#include "Hardware/NeuralProcessingUnit/Qualcomm/CloudAi100/QcomAicNnc.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/StringView.hpp"

namespace hardware::qcom_aic {

enum class CommandStatus : uint8_t {
  Ok,
  NoDevice,      // not ONLINE, or the activate answer named a DBC of 16 or more
  NoMemory,
  BadArgument,   // a name that does not fit, an empty transfer, a descriptor too large for one message, more than 8 state entries
  TryAgain,      // SS_UNDER_SSR on activate/deactivate (10.3.2), or the control channel busy
  DeviceError,   // the NNC status was nonzero (last_nnc_status()), or the device refused the activate/deactivate transaction
  BadResponse,   // no answer of the expected type, an answer shorter than its layout, a virtual channel above 15
  Timeout,       // the control request, or a long-running command past progress_limit_us
  Pipe,          // an answer failed its CRC
  NoClient,
  TooLarge,      // the message does not fit the control protocol's limits
};
const char* command_status_name(CommandStatus status);

// The DMA tags of 10.3.2 (tag 200 is reserved for metadata).
inline constexpr uint32_t kElfTag = 100;
inline constexpr uint32_t kConstantsTag = 300;
inline constexpr uint32_t kNameBytes = 64;   // NNC_MAX_STRING_LENGTH, the terminating NUL included
inline constexpr uint32_t kMaxStateCommands = static_cast<uint32_t>(nnc::kNncActivationCmdTypeMaxCommands);

struct NncVersion {
  uint8_t major = 0, minor = 0, patch = 0, build = 0;
};
// host_api_resource_info_t (DDR in KiB).
struct NncResourceInfo {
  uint32_t dram_total = 0, dram_free = 0, fragmentation = 0;
  uint8_t vc_total = 0, vc_free = 0, nsp_total = 0, nsp_free = 0;
  uint32_t mcid_total = 0, mcid_free = 0, semaphore_total = 0, semaphore_free = 0;
  uint8_t physical_channels = 0, physical_channels_reserved = 0;
};
// host_api_performance_info_t.
struct NncPerformanceInfo {
  uint32_t nsp_hz = 0, ddr_hz = 0, compute_hz = 0, memory_hz = 0, system_hz = 0;
  uint64_t peak_compute = 0, dram_bandwidth = 0;
};
// host_api_info_data_t (the STATUS answer, 10.3).
struct NncDeviceInfo {
  uint8_t format_version = 0;
  NncVersion firmware;
  char qc_image[nnc::HostApiInfoDevDataT::kFwQCImageVersionStringBytes + 1] = {};
  char oem_image[nnc::HostApiInfoDevDataT::kFwOEMImageVersionStringBytes + 1] = {};
  char image_variant[nnc::HostApiInfoDevDataT::kFwImageVariantStringBytes + 1] = {};
  uint32_t hw_version = 0;
  char serial[nnc::HostApiInfoDevDataT::kSerialBytes + 1] = {};
  char board_serial[nnc::HostApiInfoDevDataT::kBoardSerialBytes + 1] = {};
  uint32_t compiler_version = 0;
  NncResourceInfo resources;
  NncPerformanceInfo performance;
  uint32_t loaded_constants = 0, constants_in_use = 0;
  uint8_t loaded_networks = 0, active_networks = 0;
  uint16_t metadata_major = 0, metadata_minor = 0, nnc_major = 0, nnc_minor = 0;
  char sbl_image[nnc::HostApiInfoDevDataT::kSblImageNameBytes + 1] = {};
  bool need_reset_to_retire_pages = false;
  uint32_t pvs_image_version = 0;
  uint64_t nsp_power_gate_mask = 0, qts_time_offset_us = 0;
  uint32_t retired_pages = 0;
  uint8_t sku = 0, complex_id = 0;
  NncVersion nsp_firmware;
  char nsp_qc[nnc::HostApiInfoNspStaticData::kQcBytes + 1] = {};
  char nsp_oem[nnc::HostApiInfoNspStaticData::kOemBytes + 1] = {};
  char nsp_variant[nnc::HostApiInfoNspStaticData::kVariantBytes + 1] = {};
};

struct NncLoadElf {
  uint32_t process_id = 0;
  StringView network_name;
  uint32_t metadata_crc = 0;            // the QPC's metadata.crc record (11.6)
  uint32_t metadata_flatbuffer_crc = 0; // 0 as Mesa sends it (11.2)
};
struct NncActivate {
  uint32_t process_id = 0, constants_id = 0, elf_id = 0;
  int32_t reservation_type = nnc::kNncReservationNone;
  int32_t resource_reservation = -1;
  int32_t vc_reservation = static_cast<int32_t>(nnc::kNncVcReservationIdDefault);
  int32_t initial_state = nnc::kNncActivationStateCmdReady;
  uint32_t dma_type = 0;                // 0 shared
  bool datapath_switching = false;
  bool setup_vc = true;                 // opt_vc_setup: an activate transaction follows and assigns a DBC
  uint32_t queue_size = 512;            // elements of each DBC queue (the QAic runtime's 2^9; Mesa uses 0x4000)
  uint32_t vc_options = 0;
};
struct NncActivation {
  uint32_t activation_id = 0, virtual_channel = 0;
  bool dbc_assigned = false;            // the activate transaction installed DBC `dbc_id` for this client
  uint32_t dbc_id = 0;
  uint64_t static_ddr_base = 0, dynamic_ddr_base = 0, mcid_base = 0, mcid_base_dma_cmd = 0;
  uint32_t dma_type = 0, pc_mask = 0;
  uint64_t nsp_polling_address = 0;
  uint32_t nsp_polling_info_bytes = 0, nsp_polling_data = 0;
  uint64_t doorbell_address = 0;
  uint8_t doorbell_length = 0;
  bool doorbell_valid = false;
  uint32_t nsp_mask = 0;
};
struct NncStateCommand {
  uint32_t activation_id = 0;
  int32_t state = nnc::kNncActivationStateCmdReady;   // STANDBY 0, READY 1, DEACTIVATE 2
};
struct NncResourceGroup {
  uint32_t process_id = 0;
  int32_t source_group = -1;   // the device
  uint32_t nsps = 0, mcids = 0, semaphores = 0, vcs = 0;
  uint64_t static_shared_ddr = 0, dynamic_shared_ddr = 0, l2_region = 0, memory = 0;
  uint16_t networks = 0;
};

namespace nnc_command {
// Each encoder replaces `out` with the command. False: out of memory, or an argument that breaks the layout (a name of 64 bytes or more).
[[nodiscard]] bool encode_status(uint8_t info_type, ByteBuffer& out);
[[nodiscard]] bool encode_delayed_status(uint16_t delay_seconds, ByteBuffer& out);
[[nodiscard]] bool encode_load_constants(uint32_t process_id, uint32_t tag, uint32_t crc, uint64_t bytes, StringView name, ByteBuffer& out);
[[nodiscard]] bool encode_load_constants_ex(uint32_t process_id, StringView name, ConstByteView descriptor, ByteBuffer& out);
[[nodiscard]] bool encode_load_constants_payload(uint32_t process_id, uint32_t tag, uint32_t constants_id, uint64_t bytes, uint64_t offset,
                                                 ByteBuffer& out);
[[nodiscard]] bool encode_load_elf(const NncLoadElf& request, uint32_t tag, uint64_t bytes, ByteBuffer& out);
[[nodiscard]] bool encode_activate(const NncActivate& request, ByteBuffer& out);
[[nodiscard]] bool encode_deactivate(uint32_t activation_id, bool teardown_vc, ByteBuffer& out);
[[nodiscard]] bool encode_unload_elf(uint32_t elf_id, ByteBuffer& out);
[[nodiscard]] bool encode_unload_constants(uint32_t constants_id, ByteBuffer& out);
[[nodiscard]] bool encode_activation_state(ArrayView<const NncStateCommand> commands, ByteBuffer& out);
[[nodiscard]] bool encode_resource_info(uint32_t process_id, int32_t group, ByteBuffer& out);
[[nodiscard]] bool encode_performance_info(ByteBuffer& out);
[[nodiscard]] bool encode_create_resource_group(const NncResourceGroup& request, ByteBuffer& out);
[[nodiscard]] bool encode_release_resource_group(int32_t group, ByteBuffer& out);
[[nodiscard]] bool encode_progress_check(uint32_t transaction_id, ByteBuffer& out);

// The command type of an answer (its first word), false when shorter than 4 bytes.
[[nodiscard]] bool answer_type(ConstByteView answer, uint32_t* type);
// WORK_IN_PROGRESS_RESP (63).
[[nodiscard]] bool decode_work_in_progress(ConstByteView answer, uint32_t* transaction_id);
// Each: false if `answer` is not of the response type or shorter than its layout. `status` is the NNC status code.
[[nodiscard]] bool decode_status(ConstByteView answer, int32_t* status, NncDeviceInfo* out);
[[nodiscard]] bool decode_load_constants(ConstByteView answer, int32_t* status, uint32_t* constants_id);   // types 1, 15 and 16 answer with 2
[[nodiscard]] bool decode_load_elf(ConstByteView answer, int32_t* status, uint32_t* elf_id);
[[nodiscard]] bool decode_activate(ConstByteView answer, int32_t* status, NncActivation* out);
// The answers that carry only {type, status}: DEACTIVATE (12), UNLOAD_ELF (8), UNLOAD_CONSTANTS (6), ACTIVATE_STATE_CMD (37),
// RELEASE_RESOURCE_GROUP (31).
[[nodiscard]] bool decode_plain(ConstByteView answer, uint32_t type, int32_t* status);
[[nodiscard]] bool decode_resource_info(ConstByteView answer, int32_t* status, int32_t* group, NncResourceInfo* out);
[[nodiscard]] bool decode_performance_info(ConstByteView answer, int32_t* status, NncPerformanceInfo* out);
[[nodiscard]] bool decode_create_resource_group(ConstByteView answer, int32_t* status, int32_t* group);
}  // namespace nnc_command

class QcomAicCommands {
 public:
  static constexpr uint64_t kProgressIntervalUs = 1'000'000;   // 10.3.1: the host's choice; no source gives one
  static constexpr uint64_t kProgressLimitUs = 600'000'000;    // ten minutes of WORK_IN_PROGRESS before the call is given up

  QcomAicCommands(QcomAicManage& manage, driver::ITimeSource& time, allocators::IAllocator& allocator, uint32_t handle,
                  uint64_t progress_interval_us = kProgressIntervalUs, uint64_t progress_limit_us = kProgressLimitUs);
  QcomAicCommands(const QcomAicCommands&) = delete;
  QcomAicCommands& operator=(const QcomAicCommands&) = delete;

  [[nodiscard]] CommandStatus status(uint8_t info_type, NncDeviceInfo* out);
  // DELAYED_STATUS_REQ (62): the test command that makes the firmware answer STATUS through the long-running flow after `seconds`.
  [[nodiscard]] CommandStatus delayed_status(uint16_t seconds, NncDeviceInfo* out);
  [[nodiscard]] CommandStatus load_constants(uint32_t process_id, StringView name, uint32_t crc, ConstByteView data, uint32_t* constants_id);
  [[nodiscard]] CommandStatus load_constants_ex(uint32_t process_id, StringView name, ConstByteView descriptor, uint32_t* constants_id);
  [[nodiscard]] CommandStatus load_constants_payload(uint32_t process_id, uint32_t constants_id, uint64_t offset, ConstByteView data);
  [[nodiscard]] CommandStatus load_elf(const NncLoadElf& request, ConstByteView elf, uint32_t* elf_id);
  [[nodiscard]] CommandStatus activate(const NncActivate& request, NncActivation* out);
  // With `dbc_id` < 16 the deactivate transaction for that DBC follows (opt_vc_teardown 1); with kNoDbc none.
  static constexpr uint32_t kNoDbc = 0xFFFFFFFFu;
  [[nodiscard]] CommandStatus deactivate(uint32_t activation_id, uint32_t dbc_id);
  [[nodiscard]] CommandStatus unload_elf(uint32_t elf_id);
  [[nodiscard]] CommandStatus unload_constants(uint32_t constants_id);
  [[nodiscard]] CommandStatus activation_state(ArrayView<const NncStateCommand> commands);
  [[nodiscard]] CommandStatus resource_info(uint32_t process_id, int32_t group, NncResourceInfo* out);
  [[nodiscard]] CommandStatus performance_info(NncPerformanceInfo* out);
  [[nodiscard]] CommandStatus create_resource_group(const NncResourceGroup& request, int32_t* group);
  [[nodiscard]] CommandStatus release_resource_group(int32_t group);

  int32_t last_nnc_status() const { return last_nnc_status_; }
  uint32_t progress_checks() const { return progress_checks_; }
  uint32_t handle() const { return handle_; }

 private:
  struct Answer {
    bool vc_answered = false;   // an ACTIVATE_FROM_DEV came back
    uint32_t vc_status = 0, vc_dbc = 0;
  };
  // Sends `transactions` (the command first), follows WORK_IN_PROGRESS, and leaves the command's answer in `answer` (copied out).
  [[nodiscard]] CommandStatus exchange(ArrayView<const ManageTransaction> transactions, ByteBuffer& answer, Answer* extra);
  // The passthrough answer and an ACTIVATE_FROM_DEV in a response in the user layout.
  [[nodiscard]] static bool split(ConstByteView response, ConstByteView* passthrough, Answer* extra);
  CommandStatus finish(int32_t nnc_status, bool ssr_is_try_again);
  static CommandStatus from_manage(ManageStatus status);
  [[nodiscard]] CommandStatus one(const ByteBuffer& command, ByteBuffer& answer);
  [[nodiscard]] CommandStatus with_data(const ByteBuffer& command, uint32_t tag, ConstByteView data, ByteBuffer& answer);

  QcomAicManage& manage_;
  driver::ITimeSource& time_;
  allocators::IAllocator& allocator_;
  const uint32_t handle_;
  const uint64_t progress_interval_us_, progress_limit_us_;
  int32_t last_nnc_status_ = 0;
  uint32_t progress_checks_ = 0;
};

}  // namespace hardware::qcom_aic
