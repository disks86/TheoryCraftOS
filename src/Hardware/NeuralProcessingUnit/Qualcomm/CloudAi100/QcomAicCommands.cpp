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

#include "Hardware/NeuralProcessingUnit/Qualcomm/CloudAi100/QcomAicCommands.hpp"
#include "Utility/ByteStream.hpp"

namespace hardware::qcom_aic {

const char* command_status_name(CommandStatus status) {
  switch (status) {
    case CommandStatus::Ok: return "ok";
    case CommandStatus::NoDevice: return "no device";
    case CommandStatus::NoMemory: return "out of memory";
    case CommandStatus::BadArgument: return "bad argument";
    case CommandStatus::TryAgain: return "try again";
    case CommandStatus::DeviceError: return "refused by the firmware";
    case CommandStatus::BadResponse: return "unexpected answer";
    case CommandStatus::Timeout: return "timed out";
    case CommandStatus::Pipe: return "bad CRC";
    case CommandStatus::NoClient: return "no such client";
    case CommandStatus::TooLarge: return "too large";
  }
  return "?";
}

namespace nnc_command {
namespace {

using namespace nnc;

constexpr uint32_t u(int32_t v) { return static_cast<uint32_t>(v); }

// A command buffer of `bytes` zeroed bytes (`bytes` already a multiple of 8).
[[nodiscard]] bool begin(ByteBuffer& out, uint64_t bytes, int32_t type) {
  out.clear();
  if (!out.put_zeros(bytes)) [[unlikely]] return false;
  ByteView v = out.writable_view();
  const uint32_t t = u(type);
  for (uint32_t i = 0; i < 4; ++i) v[i] = static_cast<uint8_t>(t >> (8 * i));
  return true;
}
void store(ByteBuffer& out, uint32_t at, uint64_t value, uint32_t bytes) {
  ByteView field = out.writable_view().subview(at, bytes);   // offsets come from the generated layouts, inside the buffer begin() sized
  for (uint32_t i = 0; i < bytes; ++i) field[i] = static_cast<uint8_t>(value >> (8 * i));
}
// A NUL-terminated name in a char[64] field; false if it does not fit with its NUL or holds a NUL itself.
[[nodiscard]] bool store_name(ByteBuffer& out, uint32_t at, StringView name) {
  if (name.size() >= kNameBytes) [[unlikely]] return false;
  for (char c : name)
    if (c == '\0') [[unlikely]] return false;
  out.writable_view().subview(at, name.size()).copy_from(name.bytes());
  return true;
}
uint64_t load(ConstByteView in, uint32_t at, uint32_t bytes) {
  ConstByteView field = in.subview(at, bytes);   // callers checked the answer's length against the layout
  uint64_t v = 0;
  for (uint32_t i = bytes; i-- > 0;) v = (v << 8) | field[i];
  return v;
}
int32_t load_status(ConstByteView in, uint32_t at) { return static_cast<int32_t>(static_cast<uint32_t>(load(in, at, 4))); }
template <uint64_t N>
void load_text(ConstByteView in, uint32_t at, uint32_t bytes, char (&out)[N]) {
  static_assert(N > 0);
  const uint64_t room = N - 1 < bytes ? N - 1 : bytes;
  ConstByteView field = in.subview(at, room);
  uint64_t i = 0;
  for (; i < room && field[i] != 0; ++i) out[i] = static_cast<char>(field[i]);
  for (; i < N; ++i) out[i] = '\0';
}
[[nodiscard]] bool typed(ConstByteView answer, int32_t type, uint32_t bytes) {
  uint32_t t = 0;
  return answer.size() >= bytes && answer_type(answer, &t) && t == u(type);
}
NncVersion version_at(ConstByteView in, uint32_t at) {
  return NncVersion{static_cast<uint8_t>(load(in, at, 1)), static_cast<uint8_t>(load(in, at + 1, 1)), static_cast<uint8_t>(load(in, at + 2, 1)),
                    static_cast<uint8_t>(load(in, at + 3, 1))};
}
NncResourceInfo resources_at(ConstByteView in, uint32_t at) {
  using R = HostApiResourceInfoT;
  NncResourceInfo r;
  r.dram_total = static_cast<uint32_t>(load(in, at + R::kDramTotal, 4));
  r.dram_free = static_cast<uint32_t>(load(in, at + R::kDramFree, 4));
  r.fragmentation = static_cast<uint32_t>(load(in, at + R::kFragmentationStatus, 4));
  r.vc_total = static_cast<uint8_t>(load(in, at + R::kVcTotal, 1));
  r.vc_free = static_cast<uint8_t>(load(in, at + R::kVcFree, 1));
  r.nsp_total = static_cast<uint8_t>(load(in, at + R::kNspTotal, 1));
  r.nsp_free = static_cast<uint8_t>(load(in, at + R::kNspFree, 1));
  r.mcid_total = static_cast<uint32_t>(load(in, at + R::kMcidTotal, 4));
  r.mcid_free = static_cast<uint32_t>(load(in, at + R::kMcidFree, 4));
  r.semaphore_total = static_cast<uint32_t>(load(in, at + R::kSemTotal, 4));
  r.semaphore_free = static_cast<uint32_t>(load(in, at + R::kSemFree, 4));
  r.physical_channels = static_cast<uint8_t>(load(in, at + R::kPcTotal, 1));
  r.physical_channels_reserved = static_cast<uint8_t>(load(in, at + R::kPcReserved, 1));
  return r;
}
NncPerformanceInfo performance_at(ConstByteView in, uint32_t at) {
  using P = HostApiPerformanceInfoT;
  NncPerformanceInfo p;
  p.nsp_hz = static_cast<uint32_t>(load(in, at + P::kNspFrequencyHz, 4));
  p.ddr_hz = static_cast<uint32_t>(load(in, at + P::kDdrFrequencyHz, 4));
  p.compute_hz = static_cast<uint32_t>(load(in, at + P::kCompFrequencyHz, 4));
  p.memory_hz = static_cast<uint32_t>(load(in, at + P::kMemFrequencyHz, 4));
  p.system_hz = static_cast<uint32_t>(load(in, at + P::kSysFrequencyHz, 4));
  p.peak_compute = load(in, at + P::kPeakCompute, 8);
  p.dram_bandwidth = load(in, at + P::kDramBw, 8);
  return p;
}
constexpr uint64_t round8(uint64_t n) { return (n + 7) & ~uint64_t{7}; }

}  // namespace

bool encode_status(uint8_t info_type, ByteBuffer& out) {
  if (!begin(out, NncCmdStatusRequest::kStructBytes, kNncCommandTypeStatusReq)) [[unlikely]] return false;
  store(out, NncCmdStatusRequest::kInfoType, info_type, 1);
  return true;
}

bool encode_delayed_status(uint16_t delay_seconds, ByteBuffer& out) {
  if (!begin(out, NncCmdDelayedStatusRequest::kStructBytes, kNncCommandTypeDelayedStatusReq)) [[unlikely]] return false;
  store(out, NncCmdDelayedStatusRequest::kDelayTimeSec, delay_seconds, 2);
  return true;
}

bool encode_load_constants(uint32_t process_id, uint32_t tag, uint32_t crc, uint64_t bytes, StringView name, ByteBuffer& out) {
  using R = NncCmdLoadConstantsRequest;
  if (!begin(out, R::kStructBytes, kNncCommandTypeLoadConstantsReq)) [[unlikely]] return false;
  store(out, R::kProcessId, process_id, 4);
  store(out, R::kTag, tag, 4);
  store(out, R::kConstantsCrc, crc, 4);
  store(out, R::kDataLength, bytes, 8);
  return store_name(out, R::kConstantsName, name);
}

bool encode_load_constants_ex(uint32_t process_id, StringView name, ConstByteView descriptor, ByteBuffer& out) {
  using R = NncCmdLoadConstantsExRequest;
  // The descriptor follows the fixed part inline (11.2 step 1), padded with zeros to the 8-byte multiple a passthrough needs.
  if (descriptor.size() > UINT32_MAX - R::kDescriptor - 8) [[unlikely]] return false;
  if (!begin(out, round8(R::kDescriptor + descriptor.size()), kNncCommandTypeLoadConstantsExReq)) [[unlikely]] return false;
  store(out, R::kProcessId, process_id, 4);
  store(out, R::kDescriptorLen, descriptor.size(), 4);
  if (!descriptor.empty()) out.writable_view().subview(R::kDescriptor, descriptor.size()).copy_from(descriptor);
  return store_name(out, R::kConstantsName, name);
}

bool encode_load_constants_payload(uint32_t process_id, uint32_t tag, uint32_t constants_id, uint64_t bytes, uint64_t offset, ByteBuffer& out) {
  using R = NncCmdLoadConstantsPayloadRequest;
  if (!begin(out, R::kStructBytes, kNncCommandTypeLoadConstantsPayloadReq)) [[unlikely]] return false;
  store(out, R::kProcessId, process_id, 4);
  store(out, R::kTag, tag, 4);
  store(out, R::kConstantsId, constants_id, 4);
  store(out, R::kDataLength, bytes, 8);
  store(out, R::kOffset, offset, 8);
  return true;
}

bool encode_load_elf(const NncLoadElf& request, uint32_t tag, uint64_t bytes, ByteBuffer& out) {
  using R = NncCmdLoadElfRequest;
  if (!begin(out, R::kStructBytes, kNncCommandTypeLoadElfReq)) [[unlikely]] return false;
  store(out, R::kTag, tag, 4);
  store(out, R::kProcessId, request.process_id, 4);
  store(out, R::kMetadataCrc, request.metadata_crc, 4);
  store(out, R::kDataLength, bytes, 8);
  store(out, R::kMetadataFlatbufferCrc, request.metadata_flatbuffer_crc, 4);
  return store_name(out, R::kNetworkName, request.network_name);
}

bool encode_activate(const NncActivate& request, ByteBuffer& out) {
  using R = NncCmdActivateRequest;
  if (!begin(out, R::kStructBytes, kNncCommandTypeActivateReq)) [[unlikely]] return false;
  store(out, R::kProcessId, request.process_id, 4);
  store(out, R::kConstantsId, request.constants_id, 4);
  store(out, R::kElfId, request.elf_id, 4);
  store(out, R::kReservationType, u(request.reservation_type), 4);
  store(out, R::kResourceResId, u(request.resource_reservation), 4);
  store(out, R::kOptVcSetup, request.setup_vc ? 1 : 0, 4);
  store(out, R::kVcResId, u(request.vc_reservation), 4);
  store(out, R::kInitialActivationState, u(request.initial_state), 4);
  store(out, R::kDmaType, request.dma_type, 4);
  store(out, R::kOptSupportDatapathSwitching, request.datapath_switching ? 1 : 0, 1);
  return true;
}

bool encode_deactivate(uint32_t activation_id, bool teardown_vc, ByteBuffer& out) {
  using R = NncCmdDeactivateRequest;
  if (!begin(out, R::kStructBytes, kNncCommandTypeDeactivateReq)) [[unlikely]] return false;
  store(out, R::kActivationId, activation_id, 4);
  store(out, R::kOptVcTeardown, teardown_vc ? 1 : 0, 4);
  return true;
}

bool encode_unload_elf(uint32_t elf_id, ByteBuffer& out) {
  if (!begin(out, NncCmdUnloadElfRequest::kStructBytes, kNncCommandTypeUnloadElfReq)) [[unlikely]] return false;
  store(out, NncCmdUnloadElfRequest::kElfId, elf_id, 4);
  return true;
}

bool encode_unload_constants(uint32_t constants_id, ByteBuffer& out) {
  if (!begin(out, NncCmdUnloadConstantsRequest::kStructBytes, kNncCommandTypeUnloadConstantsReq)) [[unlikely]] return false;
  store(out, NncCmdUnloadConstantsRequest::kConstantsId, constants_id, 4);
  return true;
}

bool encode_activation_state(ArrayView<const NncStateCommand> commands, ByteBuffer& out) {
  using R = NncActivationStateCmdRequest;
  if (commands.empty() || commands.size() > kMaxStateCommands) [[unlikely]] return false;
  for (const NncStateCommand& c : commands)
    if (uint32_t(c.state) > uint32_t(kNncActivationStateCmdDeactivate)) [[unlikely]] return false;   // STANDBY, READY or DEACTIVATE (10.3.2)
  if (!begin(out, R::kStructBytes, kNncCommandTypeActivateStateCmdReq)) [[unlikely]] return false;
  store(out, R::kNumCmds, commands.size(), 4);
  uint32_t at = R::kAcCmd;
  for (const NncStateCommand& c : commands) {
    store(out, at + NncActivationStateCmd::kAcid, c.activation_id, 4);
    store(out, at + NncActivationStateCmd::kCmd, u(c.state), 4);
    at += NncActivationStateCmd::kStructBytes;
  }
  return true;
}

bool encode_resource_info(uint32_t process_id, int32_t group, ByteBuffer& out) {
  if (!begin(out, NncCmdResourceInfoRequest::kStructBytes, kNncCommandTypeResourceInfoReq)) [[unlikely]] return false;
  store(out, NncCmdResourceInfoRequest::kProcessId, process_id, 4);
  store(out, NncCmdResourceInfoRequest::kResGrpId, u(group), 4);
  return true;
}

bool encode_performance_info(ByteBuffer& out) {
  return begin(out, NncCmdPerformanceInfoRequest::kStructBytes, kNncCommandTypePerformanceInfoReq);
}

bool encode_create_resource_group(const NncResourceGroup& r, ByteBuffer& out) {
  using R = NncCmdCreateResourceGroupRequest;
  if (!begin(out, R::kStructBytes, kNncCommandTypeCreateResourceGroupReq)) [[unlikely]] return false;
  store(out, R::kProcessId, r.process_id, 4);
  store(out, R::kSourceGrpId, u(r.source_group), 4);
  store(out, R::kNumNsp, r.nsps, 4);
  store(out, R::kNumMcid, r.mcids, 4);
  store(out, R::kNumSem, r.semaphores, 4);
  store(out, R::kNumVc, r.vcs, 4);
  store(out, R::kStaticShddrSize, r.static_shared_ddr, 8);
  store(out, R::kDynamicShddrSize, r.dynamic_shared_ddr, 8);
  store(out, R::kL2regionSize, r.l2_region, 8);
  store(out, R::kMemSize, r.memory, 8);
  store(out, R::kNumNetworks, r.networks, 2);
  return true;
}

bool encode_release_resource_group(int32_t group, ByteBuffer& out) {
  if (!begin(out, NncCmdReleaseResourceGroupRequest::kStructBytes, kNncCommandTypeReleaseResourceGroupReq)) [[unlikely]] return false;
  store(out, NncCmdReleaseResourceGroupRequest::kResGrpId, u(group), 4);
  return true;
}

bool encode_progress_check(uint32_t transaction_id, ByteBuffer& out) {
  if (!begin(out, NncCmdProgressCheckRequest::kStructBytes, kNncCommandTypeProgressCheckReq)) [[unlikely]] return false;
  store(out, NncCmdProgressCheckRequest::kTransactionId, transaction_id, 4);
  return true;
}

bool answer_type(ConstByteView answer, uint32_t* type) {
  if (answer.size() < 4) [[unlikely]] return false;
  *type = static_cast<uint32_t>(load(answer, 0, 4));
  return true;
}

bool decode_work_in_progress(ConstByteView answer, uint32_t* transaction_id) {
  if (!typed(answer, kNncCommandTypeWorkInProgressResp, NncCmdWorkInProgressResponse::kStructBytes)) return false;
  *transaction_id = static_cast<uint32_t>(load(answer, NncCmdWorkInProgressResponse::kTransactionId, 4));
  return true;
}

bool decode_status(ConstByteView a, int32_t* status, NncDeviceInfo* out) {
  using S = NncCmdStatusQueryResponse;
  using D = HostApiInfoDevDataT;
  using N = HostApiInfoNspStaticData;
  if (!typed(a, kNncCommandTypeStatusResp, S::kStructBytes)) [[unlikely]] return false;
  *status = load_status(a, S::kStatusCode);
  const uint32_t info = S::kInfo;
  const uint32_t dev = info + HostApiInfoDataT::kDevData;
  const uint32_t nsp = info + HostApiInfoDataT::kNspData + HostApiInfoNspDataT::kNspFwVersion;
  NncDeviceInfo& o = *out;
  o = NncDeviceInfo{};
  o.format_version = static_cast<uint8_t>(load(a, info + HostApiInfoDataT::kHeader + HostApiInfoDataHeader::kFormatVersion, 1));
  o.firmware = version_at(a, dev + D::kFwVersionMajor);
  load_text(a, dev + D::kFwQCImageVersionString, D::kFwQCImageVersionStringBytes, o.qc_image);
  load_text(a, dev + D::kFwOEMImageVersionString, D::kFwOEMImageVersionStringBytes, o.oem_image);
  load_text(a, dev + D::kFwImageVariantString, D::kFwImageVariantStringBytes, o.image_variant);
  o.hw_version = static_cast<uint32_t>(load(a, dev + D::kHwVersion, 4));
  load_text(a, dev + D::kSerial, D::kSerialBytes, o.serial);
  load_text(a, dev + D::kBoardSerial, D::kBoardSerialBytes, o.board_serial);
  o.compiler_version = static_cast<uint32_t>(load(a, dev + D::kCompilerVersion, 4));
  o.resources = resources_at(a, dev + D::kResourceInfo);
  o.performance = performance_at(a, dev + D::kPerfInfo);
  o.loaded_constants = static_cast<uint32_t>(load(a, dev + D::kNumLoadedConsts, 4));
  o.constants_in_use = static_cast<uint32_t>(load(a, dev + D::kNumConstsInUse, 4));
  o.loaded_networks = static_cast<uint8_t>(load(a, dev + D::kNumLoadedNWs, 1));
  o.active_networks = static_cast<uint8_t>(load(a, dev + D::kNumActiveNWs, 1));
  o.metadata_major = static_cast<uint16_t>(load(a, dev + D::kMetaVerMaj, 2));
  o.metadata_minor = static_cast<uint16_t>(load(a, dev + D::kMetaVerMin, 2));
  o.nnc_major = static_cast<uint16_t>(load(a, dev + D::kNncCommandProtocolMajorVersion, 2));
  o.nnc_minor = static_cast<uint16_t>(load(a, dev + D::kNncCommandProtocolMinorVersion, 2));
  load_text(a, dev + D::kSblImageName, D::kSblImageNameBytes, o.sbl_image);
  o.need_reset_to_retire_pages = load(a, dev + D::kNeedResetToRetirePages, 1) != 0;
  o.pvs_image_version = static_cast<uint32_t>(load(a, dev + D::kPvsImageVersion, 4));
  o.nsp_power_gate_mask = load(a, dev + D::kNspPgmask, 8);
  o.qts_time_offset_us = load(a, dev + D::kQtsTimeOffsetUsecs, 8);
  o.retired_pages = static_cast<uint32_t>(load(a, dev + D::kNumRetiredPages, 4));
  o.sku = static_cast<uint8_t>(load(a, dev + D::kSkuType, 1));
  o.complex_id = static_cast<uint8_t>(load(a, dev + D::kComplexId, 1));
  o.nsp_firmware = version_at(a, nsp + N::kMajor);
  load_text(a, nsp + N::kQc, N::kQcBytes, o.nsp_qc);
  load_text(a, nsp + N::kOem, N::kOemBytes, o.nsp_oem);
  load_text(a, nsp + N::kVariant, N::kVariantBytes, o.nsp_variant);
  return true;
}

bool decode_load_constants(ConstByteView a, int32_t* status, uint32_t* constants_id) {
  using R = NncCmdLoadConstantsResponse;
  if (!typed(a, kNncCommandTypeLoadConstantsResp, R::kStructBytes)) [[unlikely]] return false;
  *status = load_status(a, R::kStatusCode);
  *constants_id = static_cast<uint32_t>(load(a, R::kConstantsId, 4));
  return true;
}

bool decode_load_elf(ConstByteView a, int32_t* status, uint32_t* elf_id) {
  using R = NncCmdLoadElfResponse;
  if (!typed(a, kNncCommandTypeLoadElfResp, R::kStructBytes)) [[unlikely]] return false;
  *status = load_status(a, R::kStatusCode);
  *elf_id = static_cast<uint32_t>(load(a, R::kElfId, 4));
  return true;
}

bool decode_activate(ConstByteView a, int32_t* status, NncActivation* out) {
  using R = NncCmdActivateResponse;
  if (!typed(a, kNncCommandTypeActivateResp, R::kStructBytes)) [[unlikely]] return false;
  *status = load_status(a, R::kStatusCode);
  NncActivation& o = *out;
  o = NncActivation{};
  o.activation_id = static_cast<uint32_t>(load(a, R::kActivationId, 4));
  o.virtual_channel = static_cast<uint32_t>(load(a, R::kVirtualChannelId, 4));
  o.static_ddr_base = load(a, R::kStaticDdrBase, 8);
  o.dynamic_ddr_base = load(a, R::kDynamicDdrBase, 8);
  o.mcid_base = load(a, R::kMcidBase, 8);
  o.mcid_base_dma_cmd = load(a, R::kMcidBaseDmaCmd, 8);
  o.dma_type = static_cast<uint32_t>(load(a, R::kDmaType, 4));
  o.pc_mask = static_cast<uint32_t>(load(a, R::kPcMask, 4));
  o.nsp_polling_address = load(a, R::kCmdNspBasePollingAddr, 8);
  o.nsp_polling_info_bytes = static_cast<uint32_t>(load(a, R::kCmdNspPollingInfoSize, 4));
  o.nsp_polling_data = static_cast<uint32_t>(load(a, R::kCmdNspPollingData, 4));
  o.doorbell_address = load(a, R::kCmdDoorbellAddr, 8);
  o.doorbell_length = static_cast<uint8_t>(load(a, R::kCmdDoorbellLength, 1));
  o.doorbell_valid = load(a, R::kCmdDoorbellValid, 1) != 0;
  o.nsp_mask = static_cast<uint32_t>(load(a, R::kNspMask, 4));
  return true;
}

bool decode_plain(ConstByteView a, uint32_t type, int32_t* status) {
  // DEACTIVATE, UNLOAD_*, ACTIVATE_STATE_CMD and RELEASE_RESOURCE_GROUP answers all are {type u32, status_code} (8 bytes).
  static_assert(NncCmdDeactivateResponse::kStatusCode == 4 && NncCmdUnloadElfResponse::kStatusCode == 4 &&
                NncCmdUnloadConstantsResponse::kStatusCode == 4 && NncActivationStateCmdResponse::kStatusCode == 4 &&
                NncCmdReleaseResourceGroupResponse::kStatusCode == 4);
  if (!typed(a, static_cast<int32_t>(type), NncCmdDeactivateResponse::kStructBytes)) [[unlikely]] return false;
  *status = load_status(a, NncCmdDeactivateResponse::kStatusCode);
  return true;
}

bool decode_resource_info(ConstByteView a, int32_t* status, int32_t* group, NncResourceInfo* out) {
  using R = NncCmdResourceInfoResponse;
  if (!typed(a, kNncCommandTypeResourceInfoResp, R::kStructBytes)) [[unlikely]] return false;
  *status = load_status(a, R::kStatusCode);
  *group = load_status(a, R::kResGrpId);
  *out = resources_at(a, R::kResourceInfo);
  return true;
}

bool decode_performance_info(ConstByteView a, int32_t* status, NncPerformanceInfo* out) {
  using R = NncCmdPerformanceInfoResponse;
  if (!typed(a, kNncCommandTypePerformanceInfoResp, R::kStructBytes)) [[unlikely]] return false;
  *status = load_status(a, R::kStatusCode);
  *out = performance_at(a, R::kPerformanceInfo);
  return true;
}

bool decode_create_resource_group(ConstByteView a, int32_t* status, int32_t* group) {
  using R = NncCmdCreateResourceGroupResponse;
  if (!typed(a, kNncCommandTypeCreateResourceGroupResp, R::kStructBytes)) [[unlikely]] return false;
  *status = load_status(a, R::kStatusCode);
  *group = load_status(a, R::kResGrpId);
  return true;
}

}  // namespace nnc_command

// --------------------------------------------------------------------------------------------------------------------------------------------------

QcomAicCommands::QcomAicCommands(QcomAicManage& manage, driver::ITimeSource& time, allocators::IAllocator& allocator, uint32_t handle,
                                 uint64_t progress_interval_us, uint64_t progress_limit_us)
    : manage_(manage),
      time_(time),
      allocator_(allocator),
      handle_(handle),
      progress_interval_us_(progress_interval_us),
      progress_limit_us_(progress_limit_us) {}

namespace {
// A name for a char[64] field: shorter than 64 bytes and without a NUL of its own.
bool name_ok(StringView name) {
  if (name.size() >= kNameBytes) [[unlikely]] return false;
  for (char c : name)
    if (c == '\0') [[unlikely]] return false;
  return true;
}
}  // namespace

CommandStatus QcomAicCommands::from_manage(ManageStatus status) {
  switch (status) {
    case ManageStatus::Ok: return CommandStatus::Ok;
    case ManageStatus::NoDevice: return CommandStatus::NoDevice;
    case ManageStatus::NoMemory: return CommandStatus::NoMemory;
    case ManageStatus::BadMessage: return CommandStatus::BadArgument;
    case ManageStatus::NoClient: return CommandStatus::NoClient;
    case ManageStatus::NoPermission: return CommandStatus::BadArgument;   // a deactivate of a DBC this client does not own
    case ManageStatus::Cancelled: return CommandStatus::DeviceError;
    case ManageStatus::TooLarge:
    case ManageStatus::NoSpace: return CommandStatus::TooLarge;
    case ManageStatus::Timeout: return CommandStatus::Timeout;
    case ManageStatus::Pipe: return CommandStatus::Pipe;
    case ManageStatus::BadResponse: return CommandStatus::BadResponse;
    case ManageStatus::TryAgain: return CommandStatus::TryAgain;
    case ManageStatus::TooManyClients: return CommandStatus::NoMemory;
    case ManageStatus::InvalidPartition: return CommandStatus::BadArgument;
  }
  return CommandStatus::BadResponse;
}

bool QcomAicCommands::split(ConstByteView response, ConstByteView* passthrough, Answer* extra) {
  // Response transactions in the user layout (17): {type u32, len u32, body}, back to back.
  bool found = false;
  ByteReader in(response);
  while (in.remaining() >= control::kTransactionHeaderBytes) {
    const uint64_t at = in.position();
    const uint32_t type = in.le32(), length = in.le32();
    ConstByteView whole;
    if (length < control::kTransactionHeaderBytes || !response.try_subview(at, length, &whole) || !in.seek(at + length)) [[unlikely]] return false;
    if (type == static_cast<uint32_t>(reg::Transaction::PassthroughFromDev)) {
      if (found) [[unlikely]] return false;   // one command per message: one answer
      *passthrough = whole.subview(control::kTransactionHeaderBytes);
      found = true;
    } else if (type == static_cast<uint32_t>(reg::Transaction::ActivateFromDev) && whole.size() >= 16) {
      ByteReader a(whole.subview(control::kTransactionHeaderBytes));
      extra->vc_status = a.le32();
      extra->vc_dbc = a.le32();
      extra->vc_answered = true;
    }
  }
  return found && in.at_end();
}

CommandStatus QcomAicCommands::exchange(ArrayView<const ManageTransaction> transactions, ByteBuffer& answer, Answer* extra) {
  answer.clear();
  *extra = Answer{};
  ByteBuffer response(allocator_);
  uint32_t count = 0;
  ManageStatus sent = manage_.manage(handle_, transactions, response, &count);
  if (sent != ManageStatus::Ok && sent != ManageStatus::Cancelled) [[unlikely]] return from_manage(sent);
  ConstByteView command;
  if (!split(response.view(), &command, extra)) [[unlikely]] return CommandStatus::BadResponse;

  // 10.3.1: WORK_IN_PROGRESS, then PROGRESS_CHECK every interval until the real answer (it arrives in answer to one of the checks: G-LRC).
  uint32_t id = 0;
  if (nnc_command::decode_work_in_progress(command, &id)) {
    const uint64_t start = time_.now_us();
    for (;;) {
      if (time_.now_us() - start >= progress_limit_us_) [[unlikely]] {
        manage_.abandon(handle_, id);
        return CommandStatus::Timeout;
      }
      time_.delay_us(progress_interval_us_);
      ++progress_checks_;
      sent = manage_.progress(handle_, id, response, &count);
      if (sent == ManageStatus::TryAgain) continue;   // the control channel was busy: check again after the next interval
      if (sent != ManageStatus::Ok && sent != ManageStatus::Cancelled) [[unlikely]] {
        manage_.abandon(handle_, id);
        return from_manage(sent);
      }
      Answer next{};
      if (!split(response.view(), &command, &next)) [[unlikely]] {
        manage_.abandon(handle_, id);
        return CommandStatus::BadResponse;
      }
      if (next.vc_answered) *extra = next;
      if (!nnc_command::decode_work_in_progress(command, &id)) break;
    }
  }
  if (!answer.append(command)) [[unlikely]] return CommandStatus::NoMemory;
  // A Cancelled from MANAGE (the activate or deactivate transaction refused) is reported after the command's own status: see finish().
  return sent == ManageStatus::Cancelled ? CommandStatus::DeviceError : CommandStatus::Ok;
}

CommandStatus QcomAicCommands::finish(int32_t nnc_status, bool ssr_is_try_again) {
  last_nnc_status_ = nnc_status;
  if (nnc_status == nnc::kNncStatusSuccess) return CommandStatus::Ok;
  // 10.3.2: an NSP in subsystem restart; the runtime retries ACTIVATE and DEACTIVATE later.
  if (ssr_is_try_again && nnc_status == nnc::kNncStatusSsUnderSsrError) return CommandStatus::TryAgain;
  return CommandStatus::DeviceError;
}

CommandStatus QcomAicCommands::one(const ByteBuffer& command, ByteBuffer& answer) {
  const ManageTransaction t[] = {ManageTransaction::passthrough(command.view())};
  Answer extra;
  return exchange(ArrayView<const ManageTransaction>(t, 1), answer, &extra);
}

CommandStatus QcomAicCommands::with_data(const ByteBuffer& command, uint32_t tag, ConstByteView data, ByteBuffer& answer) {
  // The command, then the DMA transfer under the same tag (11.2 steps 2 and 3).
  const ManageTransaction t[] = {ManageTransaction::passthrough(command.view()), ManageTransaction::dma(tag, data)};
  Answer extra;
  return exchange(ArrayView<const ManageTransaction>(t, 2), answer, &extra);
}

CommandStatus QcomAicCommands::status(uint8_t info_type, NncDeviceInfo* out) {
  ByteBuffer command(allocator_), answer(allocator_);
  if (!nnc_command::encode_status(info_type, command)) [[unlikely]] return CommandStatus::NoMemory;
  const CommandStatus s = one(command, answer);
  if (s != CommandStatus::Ok) [[unlikely]] return s;
  int32_t code = 0;
  if (!nnc_command::decode_status(answer.view(), &code, out)) [[unlikely]] return CommandStatus::BadResponse;
  return finish(code, false);
}

CommandStatus QcomAicCommands::delayed_status(uint16_t seconds, NncDeviceInfo* out) {
  ByteBuffer command(allocator_), answer(allocator_);
  if (!nnc_command::encode_delayed_status(seconds, command)) [[unlikely]] return CommandStatus::NoMemory;
  const CommandStatus s = one(command, answer);
  if (s != CommandStatus::Ok) [[unlikely]] return s;
  int32_t code = 0;
  if (!nnc_command::decode_status(answer.view(), &code, out)) [[unlikely]] return CommandStatus::BadResponse;
  return finish(code, false);
}

CommandStatus QcomAicCommands::load_constants(uint32_t process_id, StringView name, uint32_t crc, ConstByteView data, uint32_t* constants_id) {
  if (data.empty()) [[unlikely]] return CommandStatus::BadArgument;
  ByteBuffer command(allocator_), answer(allocator_);
  if (!name_ok(name)) [[unlikely]] return CommandStatus::BadArgument;
  if (!nnc_command::encode_load_constants(process_id, kConstantsTag, crc, data.size(), name, command)) [[unlikely]] return CommandStatus::NoMemory;
  const CommandStatus s = with_data(command, kConstantsTag, data, answer);
  if (s != CommandStatus::Ok) [[unlikely]] return s;
  int32_t code = 0;
  if (!nnc_command::decode_load_constants(answer.view(), &code, constants_id)) [[unlikely]] return CommandStatus::BadResponse;
  return finish(code, false);
}

CommandStatus QcomAicCommands::load_constants_ex(uint32_t process_id, StringView name, ConstByteView descriptor, uint32_t* constants_id) {
  // The descriptor is inline: it must fit one MANAGE message with the passthrough header (17: 4096 bytes).
  if (descriptor.size() > control::kUserMaxBytes - control::kTransactionHeaderBytes - nnc::NncCmdLoadConstantsExRequest::kDescriptor) [[unlikely]]
    return CommandStatus::BadArgument;
  ByteBuffer command(allocator_), answer(allocator_);
  if (!name_ok(name)) [[unlikely]] return CommandStatus::BadArgument;
  if (!nnc_command::encode_load_constants_ex(process_id, name, descriptor, command)) [[unlikely]] return CommandStatus::NoMemory;
  const CommandStatus s = one(command, answer);
  if (s != CommandStatus::Ok) [[unlikely]] return s;
  int32_t code = 0;
  if (!nnc_command::decode_load_constants(answer.view(), &code, constants_id)) [[unlikely]] return CommandStatus::BadResponse;
  return finish(code, false);
}

CommandStatus QcomAicCommands::load_constants_payload(uint32_t process_id, uint32_t constants_id, uint64_t offset, ConstByteView data) {
  if (data.empty()) [[unlikely]] return CommandStatus::BadArgument;
  ByteBuffer command(allocator_), answer(allocator_);
  if (!nnc_command::encode_load_constants_payload(process_id, kConstantsTag, constants_id, data.size(), offset, command)) [[unlikely]]
    return CommandStatus::NoMemory;
  const CommandStatus s = with_data(command, kConstantsTag, data, answer);
  if (s != CommandStatus::Ok) [[unlikely]] return s;
  int32_t code = 0;
  uint32_t id = 0;
  if (!nnc_command::decode_load_constants(answer.view(), &code, &id)) [[unlikely]] return CommandStatus::BadResponse;
  return finish(code, false);
}

CommandStatus QcomAicCommands::load_elf(const NncLoadElf& request, ConstByteView elf, uint32_t* elf_id) {
  if (elf.empty() || !name_ok(request.network_name)) [[unlikely]] return CommandStatus::BadArgument;
  ByteBuffer command(allocator_), answer(allocator_);
  if (!nnc_command::encode_load_elf(request, kElfTag, elf.size(), command)) [[unlikely]] return CommandStatus::NoMemory;
  const CommandStatus s = with_data(command, kElfTag, elf, answer);
  if (s != CommandStatus::Ok) [[unlikely]] return s;
  int32_t code = 0;
  if (!nnc_command::decode_load_elf(answer.view(), &code, elf_id)) [[unlikely]] return CommandStatus::BadResponse;
  return finish(code, false);
}

CommandStatus QcomAicCommands::activate(const NncActivate& request, NncActivation* out) {
  if (request.setup_vc && request.queue_size == 0) [[unlikely]] return CommandStatus::BadArgument;
  if (uint32_t(request.initial_state) > uint32_t(nnc::kNncActivationStateCmdDeactivate)) [[unlikely]] return CommandStatus::BadArgument;
  ByteBuffer command(allocator_), answer(allocator_);
  if (!nnc_command::encode_activate(request, command)) [[unlikely]] return CommandStatus::NoMemory;
  // 11.2 step 4: with opt_vc_setup the activate transaction follows and assigns a DBC.
  const ManageTransaction t[] = {ManageTransaction::passthrough(command.view()), ManageTransaction::activate(request.queue_size, request.vc_options)};
  Answer extra;
  const CommandStatus s = exchange(ArrayView<const ManageTransaction>(t, request.setup_vc ? 2 : 1), answer, &extra);
  if (s != CommandStatus::Ok && !(s == CommandStatus::DeviceError && !answer.view().empty())) [[unlikely]] return s;
  int32_t code = 0;
  if (!nnc_command::decode_activate(answer.view(), &code, out)) [[unlikely]] return CommandStatus::BadResponse;
  out->dbc_assigned = s == CommandStatus::Ok && extra.vc_answered && extra.vc_status == 0 && extra.vc_dbc < control::kMaxDbc;
  out->dbc_id = extra.vc_dbc;
  const CommandStatus nnc_result = finish(code, true);
  if (nnc_result != CommandStatus::Ok) return nnc_result;
  if (s != CommandStatus::Ok) [[unlikely]] return s;   // the command succeeded but the DBC transaction was refused
  // 11.2: the runtime rejects a virtual channel above 15.
  if (out->virtual_channel >= control::kMaxDbc) [[unlikely]] return CommandStatus::BadResponse;
  if (request.setup_vc && !out->dbc_assigned) [[unlikely]] return CommandStatus::BadResponse;
  return CommandStatus::Ok;
}

CommandStatus QcomAicCommands::deactivate(uint32_t activation_id, uint32_t dbc_id) {
  const bool teardown = dbc_id != kNoDbc;
  if (teardown && dbc_id >= control::kMaxDbc) [[unlikely]] return CommandStatus::BadArgument;
  ByteBuffer command(allocator_), answer(allocator_);
  if (!nnc_command::encode_deactivate(activation_id, teardown, command)) [[unlikely]] return CommandStatus::NoMemory;
  // 11.2 step 5: with opt_vc_teardown the deactivate transaction for the DBC follows.
  const ManageTransaction t[] = {ManageTransaction::passthrough(command.view()), ManageTransaction::deactivate(teardown ? dbc_id : 0)};
  Answer extra;
  const CommandStatus s = exchange(ArrayView<const ManageTransaction>(t, teardown ? 2 : 1), answer, &extra);
  if (s != CommandStatus::Ok && !(s == CommandStatus::DeviceError && !answer.view().empty())) [[unlikely]] return s;
  int32_t code = 0;
  if (!nnc_command::decode_plain(answer.view(), static_cast<uint32_t>(nnc::kNncCommandTypeDeactivateResp), &code)) [[unlikely]]
    return CommandStatus::BadResponse;
  const CommandStatus nnc_result = finish(code, true);
  // The firmware refused the command, so no DEACTIVATE_FROM_DEV will come for the DBC the deactivate transaction disabled: it is the client's
  // again (a retry after TryAgain sends the same pair).
  if (teardown && code != nnc::kNncStatusSuccess) manage_.reclaim(handle_, dbc_id);
  return nnc_result != CommandStatus::Ok ? nnc_result : s;
}

CommandStatus QcomAicCommands::unload_elf(uint32_t elf_id) {
  ByteBuffer command(allocator_), answer(allocator_);
  if (!nnc_command::encode_unload_elf(elf_id, command)) [[unlikely]] return CommandStatus::NoMemory;
  const CommandStatus s = one(command, answer);
  if (s != CommandStatus::Ok) [[unlikely]] return s;
  int32_t code = 0;
  if (!nnc_command::decode_plain(answer.view(), static_cast<uint32_t>(nnc::kNncCommandTypeUnloadElfResp), &code)) [[unlikely]]
    return CommandStatus::BadResponse;
  return finish(code, false);
}

CommandStatus QcomAicCommands::unload_constants(uint32_t constants_id) {
  ByteBuffer command(allocator_), answer(allocator_);
  if (!nnc_command::encode_unload_constants(constants_id, command)) [[unlikely]] return CommandStatus::NoMemory;
  const CommandStatus s = one(command, answer);
  if (s != CommandStatus::Ok) [[unlikely]] return s;
  int32_t code = 0;
  if (!nnc_command::decode_plain(answer.view(), static_cast<uint32_t>(nnc::kNncCommandTypeUnloadConstantsResp), &code)) [[unlikely]]
    return CommandStatus::BadResponse;
  return finish(code, false);
}

CommandStatus QcomAicCommands::activation_state(ArrayView<const NncStateCommand> commands) {
  ByteBuffer command(allocator_), answer(allocator_);
  if (commands.empty() || commands.size() > kMaxStateCommands) [[unlikely]] return CommandStatus::BadArgument;
  for (const NncStateCommand& c : commands)
    if (uint32_t(c.state) > uint32_t(nnc::kNncActivationStateCmdDeactivate)) [[unlikely]] return CommandStatus::BadArgument;
  if (!nnc_command::encode_activation_state(commands, command)) [[unlikely]] return CommandStatus::NoMemory;
  const CommandStatus s = one(command, answer);
  if (s != CommandStatus::Ok) [[unlikely]] return s;
  int32_t code = 0;
  if (!nnc_command::decode_plain(answer.view(), static_cast<uint32_t>(nnc::kNncCommandTypeActivateStateCmdResp), &code)) [[unlikely]]
    return CommandStatus::BadResponse;
  return finish(code, true);   // a state change is an activation or deactivation of the networks named
}

CommandStatus QcomAicCommands::resource_info(uint32_t process_id, int32_t group, NncResourceInfo* out) {
  ByteBuffer command(allocator_), answer(allocator_);
  if (!nnc_command::encode_resource_info(process_id, group, command)) [[unlikely]] return CommandStatus::NoMemory;
  const CommandStatus s = one(command, answer);
  if (s != CommandStatus::Ok) [[unlikely]] return s;
  int32_t code = 0, answered = 0;
  if (!nnc_command::decode_resource_info(answer.view(), &code, &answered, out)) [[unlikely]] return CommandStatus::BadResponse;
  const CommandStatus result = finish(code, false);
  if (result == CommandStatus::Ok && answered != group) [[unlikely]] return CommandStatus::BadResponse;   // the answer is about another group
  return result;
}

CommandStatus QcomAicCommands::performance_info(NncPerformanceInfo* out) {
  ByteBuffer command(allocator_), answer(allocator_);
  if (!nnc_command::encode_performance_info(command)) [[unlikely]] return CommandStatus::NoMemory;
  const CommandStatus s = one(command, answer);
  if (s != CommandStatus::Ok) [[unlikely]] return s;
  int32_t code = 0;
  if (!nnc_command::decode_performance_info(answer.view(), &code, out)) [[unlikely]] return CommandStatus::BadResponse;
  return finish(code, false);
}

CommandStatus QcomAicCommands::create_resource_group(const NncResourceGroup& request, int32_t* group) {
  ByteBuffer command(allocator_), answer(allocator_);
  if (!nnc_command::encode_create_resource_group(request, command)) [[unlikely]] return CommandStatus::NoMemory;
  const CommandStatus s = one(command, answer);
  if (s != CommandStatus::Ok) [[unlikely]] return s;
  int32_t code = 0;
  if (!nnc_command::decode_create_resource_group(answer.view(), &code, group)) [[unlikely]] return CommandStatus::BadResponse;
  return finish(code, false);
}

CommandStatus QcomAicCommands::release_resource_group(int32_t group) {
  ByteBuffer command(allocator_), answer(allocator_);
  if (!nnc_command::encode_release_resource_group(group, command)) [[unlikely]] return CommandStatus::NoMemory;
  const CommandStatus s = one(command, answer);
  if (s != CommandStatus::Ok) [[unlikely]] return s;
  int32_t code = 0;
  if (!nnc_command::decode_plain(answer.view(), static_cast<uint32_t>(nnc::kNncCommandTypeReleaseResourceGroupResp), &code)) [[unlikely]]
    return CommandStatus::BadResponse;
  return finish(code, false);
}

}  // namespace hardware::qcom_aic
