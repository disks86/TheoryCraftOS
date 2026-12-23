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

#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcPfMigration.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcAbi.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcMessage.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcRegisters.hpp"

namespace hardware::intel_uc {

const char* uc_migration_status_name(UcMigrationStatus status) {
  switch (status) {
    case UcMigrationStatus::Ok: return "ok";
    case UcMigrationStatus::BadVf: return "bad VF";
    case UcMigrationStatus::NotSupported: return "not supported";
    case UcMigrationStatus::WrongState: return "wrong state";
    case UcMigrationStatus::Control: return "control";
    case UcMigrationStatus::Transport: return "transport";
    case UcMigrationStatus::Rejected: return "rejected";
    case UcMigrationStatus::NoData: return "no data";
    case UcMigrationStatus::ProtocolError: return "protocol error";
    case UcMigrationStatus::TooSmall: return "too small";
    case UcMigrationStatus::TooLarge: return "too large";
    case UcMigrationStatus::OutOfMemory: return "out of memory";
    case UcMigrationStatus::Owner: return "owner";
    case UcMigrationStatus::Timeout: return "timeout";
  }
  return "?";
}

UcPfMigration::UcPfMigration(const UcPfMigrationResources& resources, IUcPfMigrationOwner& owner, const UcPlatform& platform, const UcVersion& guc)
    : ct_(*resources.ct), ggtt_(*resources.ggtt), floor_(resources.ggtt_floor), top_(resources.ggtt_top), time_(*resources.time),
      gt_(*resources.gt), control_(*resources.control), owner_(owner), platform_(platform), guc_(guc) {}

UcMigrationStatus UcPfMigration::send(uint32_t opcode, uint32_t vfid, uint64_t ggtt, uint32_t dwords, uint32_t* used) {
  const uint32_t message[] = {hxg_request(HxgType::Request, abi::kActionPf2gucSaveRestoreVf, opcode), vfid, static_cast<uint32_t>(ggtt),
                              static_cast<uint32_t>(ggtt >> 32), dwords & kSaveRestoreMaxDwords};
  UcCtReply reply;
  const UcCtStatus status = ct_.send_blocking(ArrayView<const uint32_t>(message, 5), ArrayView<uint32_t>(), &reply);
  failure_.ct = status;
  if (status != UcCtStatus::Ok) [[unlikely]] {
    failure_.error = reply.error;
    failure_.hint = reply.hint;
    return status == UcCtStatus::Failure ? UcMigrationStatus::Rejected : UcMigrationStatus::Transport;
  }
  *used = reply.data0;
  return UcMigrationStatus::Ok;
}

UcMigrationStatus UcPfMigration::guc_state_size(uint32_t vfid, uint32_t* dwords) {
  if (!valid(vfid)) [[unlikely]] return UcMigrationStatus::BadVf;
  if (!supported()) [[unlikely]] return UcMigrationStatus::NotSupported;
  uint32_t size = 0;
  const UcMigrationStatus status = send(kSaveRestoreOpcodeSave, vfid, 0, 0, &size);
  if (status != UcMigrationStatus::Ok) [[unlikely]] return status;
  if (size == 0) [[unlikely]] return UcMigrationStatus::NoData;
  *dwords = size;
  return UcMigrationStatus::Ok;
}

UcMigrationStatus UcPfMigration::save_guc_state(uint32_t vfid, ArrayView<uint32_t> out, uint32_t* used) {
  if (!valid(vfid)) [[unlikely]] return UcMigrationStatus::BadVf;
  if (!supported()) [[unlikely]] return UcMigrationStatus::NotSupported;
  if (out.empty()) [[unlikely]] return UcMigrationStatus::TooSmall;
  if (out.size() > kSaveRestoreMaxDwords) [[unlikely]] return UcMigrationStatus::TooLarge;
  const uint32_t dwords = static_cast<uint32_t>(out.size());
  UcGgttAllocation buffer;
  if (!buffer.allocate(ggtt_, uint64_t{dwords} * 4, UcMemoryPlace::System, floor_, top_)) [[unlikely]] return UcMigrationStatus::OutOfMemory;
  const UcSharedDwords words(buffer.cpu().first(uint64_t{dwords} * 4));
  if (!words.valid()) [[unlikely]] return UcMigrationStatus::OutOfMemory;
  words.fill(0, dwords, 0);   // the firmware expects a zeroed buffer
  buffer.cpu_wrote(words.bytes());
  uint32_t taken = 0;
  const UcMigrationStatus status = send(kSaveRestoreOpcodeSave, vfid, buffer.ggtt(), dwords, &taken);
  if (status != UcMigrationStatus::Ok) [[unlikely]] return status;
  if (taken == 0) [[unlikely]] return UcMigrationStatus::NoData;
  if (taken > dwords) [[unlikely]] return UcMigrationStatus::ProtocolError;
  buffer.device_wrote(words.subview(0, taken).bytes());
  UcSharedDwords::consume_fence();
  for (uint32_t i = 0; i < taken; ++i) out[i] = words.load(i);
  *used = taken;
  return UcMigrationStatus::Ok;
}

UcMigrationStatus UcPfMigration::restore_guc_state(uint32_t vfid, ArrayView<const uint32_t> state, uint32_t* used) {
  if (!valid(vfid)) [[unlikely]] return UcMigrationStatus::BadVf;
  if (!supported()) [[unlikely]] return UcMigrationStatus::NotSupported;
  if (state.empty()) [[unlikely]] return UcMigrationStatus::NoData;
  if (state.size() > kSaveRestoreMaxDwords) [[unlikely]] return UcMigrationStatus::TooLarge;
  const uint32_t dwords = static_cast<uint32_t>(state.size());
  UcGgttAllocation buffer;
  if (!buffer.allocate(ggtt_, uint64_t{dwords} * 4, UcMemoryPlace::System, floor_, top_)) [[unlikely]] return UcMigrationStatus::OutOfMemory;
  const UcSharedDwords words(buffer.cpu().first(uint64_t{dwords} * 4));
  if (!words.valid()) [[unlikely]] return UcMigrationStatus::OutOfMemory;
  for (uint32_t i = 0; i < dwords; ++i) words.store(i, state[i]);
  UcSharedDwords::publish_fence();
  buffer.cpu_wrote(words.bytes());
  uint32_t taken = 0;
  const UcMigrationStatus status = send(kSaveRestoreOpcodeRestore, vfid, buffer.ggtt(), dwords, &taken);
  if (status != UcMigrationStatus::Ok) [[unlikely]] return status;
  if (taken == 0) [[unlikely]] return UcMigrationStatus::NoData;
  if (taken > dwords) [[unlikely]] return UcMigrationStatus::ProtocolError;
  if (used) *used = taken;
  return UcMigrationStatus::Ok;
}

uint32_t UcPfMigration::register_offset(uint32_t vfid, uint32_t index) const {
  const uint32_t window = vfid * uc_vf_register_stride(platform_);
  return (platform_.media_gt ? reg::kMedVfSwFlag(index) : reg::kVfSwFlag(index)) + window;
}

void UcPfMigration::save_registers(uint32_t vfid, UcVfMigrationRegisters* out) {
  if (!valid(vfid)) [[unlikely]] return;
  for (uint32_t i = 0; i < kVfMigrationRegisters; ++i) out->sw_flag[i] = gt_.read32(register_offset(vfid, i));
}

void UcPfMigration::restore_registers(uint32_t vfid, const UcVfMigrationRegisters& in) {
  if (!valid(vfid)) [[unlikely]] return;
  for (uint32_t i = 0; i < kVfMigrationRegisters; ++i) gt_.write32(register_offset(vfid, i), in.sw_flag[i]);
}

UcMigrationStatus UcPfMigration::copy_memory(uint32_t vfid, bool restore, uint64_t bytes, uint64_t deadline_us) {
  for (uint64_t offset = 0; offset < bytes;) {
    const uint64_t left = bytes - offset;
    const uint64_t chunk = left < kVfMigrationChunkBytes ? left : kVfMigrationChunkBytes;
    failure_.chunk_offset = offset;
    const uint64_t started = time_.now_us();
    if (!owner_.copy_lmem(vfid, restore, offset, chunk)) [[unlikely]] return UcMigrationStatus::Owner;
    const uint64_t now = time_.now_us();
    if (now - started > kVfMigrationChunkTimeoutUs || now > deadline_us) [[unlikely]] return UcMigrationStatus::Timeout;
    offset += chunk;
  }
  return UcMigrationStatus::Ok;
}

UcMigrationStatus UcPfMigration::save(uint32_t vfid, uint64_t lmem_bytes, ArrayView<uint32_t> guc_state, uint32_t* guc_used,
                                      UcVfMigrationRegisters* registers) {
  failure_ = UcMigrationFailure();
  if (!valid(vfid)) [[unlikely]] return UcMigrationStatus::BadVf;
  if (!supported()) [[unlikely]] return UcMigrationStatus::NotSupported;
  if (control_.state(vfid) != UcVfState::Paused) [[unlikely]] return UcMigrationStatus::WrongState;
  // 1. GuC state: its size first, then the state itself.
  uint32_t size = 0;
  UcMigrationStatus status = guc_state_size(vfid, &size);
  if (status != UcMigrationStatus::Ok) [[unlikely]] return status;
  if (guc_state.size() < size) [[unlikely]] return UcMigrationStatus::TooSmall;
  status = save_guc_state(vfid, guc_state.first(size), guc_used);
  if (status != UcMigrationStatus::Ok) [[unlikely]] return status;
  // 2. GGTT entries, 3. registers, 4. local memory.
  if (!owner_.save_ggtt(vfid)) [[unlikely]] return UcMigrationStatus::Owner;
  save_registers(vfid, registers);
  return copy_memory(vfid, false, lmem_bytes, UINT64_MAX);
}

UcMigrationStatus UcPfMigration::restore(uint32_t vfid, uint64_t lmem_bytes, ArrayView<const uint32_t> guc_state,
                                         const UcVfMigrationRegisters& registers) {
  failure_ = UcMigrationFailure();
  if (!valid(vfid)) [[unlikely]] return UcMigrationStatus::BadVf;
  if (!supported()) [[unlikely]] return UcMigrationStatus::NotSupported;
  if (guc_state.empty()) [[unlikely]] return UcMigrationStatus::NoData;
  // 1. Pause (the GuC answers "pause done").
  const UcVfControlStatus paused = control_.pause(vfid);
  failure_.control = paused;
  if (paused != UcVfControlStatus::Ok) [[unlikely]] return paused == UcVfControlStatus::WrongState ? UcMigrationStatus::WrongState : UcMigrationStatus::Control;
  // 2. GGTT entries, registers and memory, then the GuC state: the whole step within 20 s. On failure the VF stays paused (an FLR
  // returns it to a clean state).
  const uint64_t deadline = time_.now_us() + kVfRestoreTimeoutUs;
  if (!owner_.restore_ggtt(vfid)) [[unlikely]] return UcMigrationStatus::Owner;
  restore_registers(vfid, registers);
  UcMigrationStatus status = copy_memory(vfid, true, lmem_bytes, deadline);
  if (status != UcMigrationStatus::Ok) [[unlikely]] return status;
  status = restore_guc_state(vfid, guc_state, nullptr);
  if (status != UcMigrationStatus::Ok) [[unlikely]] return status;
  if (time_.now_us() > deadline) [[unlikely]] return UcMigrationStatus::Timeout;
  // 3. Resume: the GuC holds the VF's submissions until its RESFIX_DONE.
  const UcVfControlStatus resumed = control_.resume(vfid);
  failure_.control = resumed;
  if (resumed != UcVfControlStatus::Ok) [[unlikely]] return UcMigrationStatus::Control;
  return UcMigrationStatus::Ok;
}

}  // namespace hardware::intel_uc
