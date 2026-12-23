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

#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf/MaliCsfRing.hpp"
#include "Utility/ByteStream.hpp"

namespace hardware::mali_csf {

namespace {

bool opcode_of(const char* name, uint32_t arch, uint8_t* out) {
  const int value = cs::cs_opcode(name, arch);
  if (value < 0) [[unlikely]] return false;
  *out = static_cast<uint8_t>(value);
  return true;
}

bool field_of(const char* instruction, const char* field, uint32_t arch, cs::Placement* out) {
  *out = cs::cs_field(instruction, field, arch);
  return out->valid();
}

}  // namespace

bool RingEncoding::resolve(uint32_t arch_major) {
  arch = 0;
  if (arch_major < 10 || arch_major > 14) [[unlikely]] return false;
  const struct {
    const char* name;
    uint8_t* out;
  } opcodes[] = {
      {"NOP", &op_nop}, {"MOVE48", &op_move48}, {"MOVE32", &op_move32}, {"WAIT", &op_wait}, {"CALL", &op_call}, {"FLUSH_CACHE2", &op_flush},
      {"STORE_STATE", &op_store_state}, {"ERROR_BARRIER", &op_error_barrier}, {"SYNC_ADD64", &op_sync_add64},
  };
  const struct {
    const char* instruction;
    const char* field;
    cs::Placement* out;
  } fields[] = {
      {"MOVE48", "Destination", &move48_dst}, {"MOVE48", "Immediate", &move48_imm}, {"MOVE32", "Destination", &move32_dst},
      {"MOVE32", "Immediate", &move32_imm}, {"WAIT", "Wait Mask", &wait_mask}, {"CALL", "Address", &call_address}, {"CALL", "Length", &call_length},
      {"FLUSH_CACHE2", "L2 Flush Mode", &flush_l2}, {"FLUSH_CACHE2", "LSC Flush Mode", &flush_lsc}, {"FLUSH_CACHE2", "Other Flush Mode", &flush_other},
      {"FLUSH_CACHE2", "Wait Mask", &flush_wait}, {"FLUSH_CACHE2", "Latest Flush ID", &flush_id}, {"FLUSH_CACHE2", "Signal slot", &flush_signal},
      {"STORE_STATE", "Offset", &store_offset}, {"STORE_STATE", "Wait Mask", &store_wait}, {"STORE_STATE", "State", &store_state},
      {"STORE_STATE", "Address", &store_address}, {"STORE_STATE", "Signal slot", &store_signal}, {"SYNC_ADD64", "Error Propagate", &sync_propagate},
      {"SYNC_ADD64", "Scope", &sync_scope}, {"SYNC_ADD64", "Wait Mask", &sync_wait}, {"SYNC_ADD64", "Data", &sync_data},
      {"SYNC_ADD64", "Address", &sync_address}, {"SYNC_ADD64", "Signal slot", &sync_signal}, {"NOP", "Opcode", &opcode},
  };
  for (const auto& o : opcodes)
    if (!opcode_of(o.name, arch_major, o.out)) [[unlikely]] return false;
  for (const auto& f : fields)
    if (!field_of(f.instruction, f.field, arch_major, f.out)) [[unlikely]] return false;
  scoreboards = arch_major == 10 ? 8 : 16;
  arch = arch_major;
  return true;
}

Status check_submit(const JobDescription& job) {
  if ((job.stream_addr & 63) != 0 || (job.stream_size & 7) != 0 || (job.stream_addr == 0) != (job.stream_size == 0)) [[unlikely]] return Status::InvalidArgument;
  if ((job.latest_flush & 0x7F00'0000u) != 0 || (job.stream_addr >> 48) != 0) [[unlikely]] return Status::InvalidArgument;
  return Status::Ok;
}

Status build_job_sequence(const RingEncoding& e, const JobDescription& job, JobSequence* out) {
  out->count_ = 0;
  if (!e.ready()) [[unlikely]] return Status::Unsupported;
  const Status checked = check_submit(job);
  if (checked != Status::Ok) [[unlikely]] return checked;
  if (job.stream_size == 0) [[unlikely]] return Status::InvalidArgument;   // (an empty submit has no sequence: nothing goes to the ring)
  if (job.cs_reg_count < 8 || job.cs_reg_count > 256 || (job.cs_reg_count & 1) != 0) [[unlikely]] return Status::InvalidArgument;
  if ((job.sync_address >> 48) != 0 || (job.profile & ~(kProfileCycles | kProfileTimestamp)) != 0) [[unlikely]] return Status::InvalidArgument;
  if (job.profile != 0 && ((job.profile_slot & 7) != 0 || job.profile_slot > (uint64_t{1} << 48) - 32)) [[unlikely]] return Status::InvalidArgument;
  const uint32_t x = job.cs_reg_count - kUnpreservedRegisters;
  uint64_t* w = out->words_;
  uint32_t n = 0;
  // Profiling pairs (10.8): MOVE48 the slot address into r(X) / r(X+2), then STORE_STATE through it.
  auto profile = [&](uint64_t cycles_offset, uint64_t timestamp_offset) {
    if (job.profile & kProfileCycles) {
      w[n++] = e.move48(x, job.profile_slot + cycles_offset);
      w[n++] = e.store_state_word(x, kStateCycleCount);
    }
    if (job.profile & kProfileTimestamp) {
      w[n++] = e.move48(x + 2, job.profile_slot + timestamp_offset);
      w[n++] = e.store_state_word(x + 2, kStateTimestamp);
    }
  };
  w[n++] = e.move32(x + 2, job.latest_flush);                                                                         // 1
  w[n++] = e.flush_cache2(kCsFlushCleanInvalidate, kCsFlushCleanInvalidate, kCsFlushInvalidateOther, x + 2, 0, 0);   // 2
  profile(0, 16);
  w[n++] = e.move48(x, job.stream_addr);                                                                              // 3
  w[n++] = e.move32(x + 2, job.stream_size);                                                                          // 4
  w[n++] = e.wait(1);                                                                                                 // 5: the flush (slot 0)
  w[n++] = e.call(x, x + 2);                                                                                          // 6
  profile(8, 24);
  w[n++] = e.move48(x, job.sync_address);                                                                             // 7
  w[n++] = e.move48(x + 2, 1);                                                                                        // 8
  w[n++] = e.wait((1u << e.scoreboards) - 1);                                                                         // 9
  w[n++] = e.sync_add64(kSyncScopeSystem, true, x + 2, x, 0, 0);                                                      // 10: seqno += 1
  w[n++] = e.error_barrier();                                                                                         // 11
  while (n & 7) w[n++] = e.nop();
  out->count_ = n;
  return Status::Ok;
}

Status write_ring(ByteView ring, uint64_t insert, uint64_t extract, ArrayView<const uint64_t> words, uint64_t* new_insert) {
  const uint64_t size = ring.size();
  if (size < 64 || (size & (size - 1)) != 0 || (insert & 7) != 0 || insert < extract) [[unlikely]] return Status::InvalidArgument;
  if (words.size() > size / 8) [[unlikely]] return Status::InvalidArgument;
  const uint64_t bytes = words.size() * 8;
  if (insert - extract > size - bytes) return Status::Busy;   // (no room yet: normal back-pressure, not an error)
  uint64_t at = insert & (size - 1);
  for (uint64_t word : words) {
    // (each 8-byte word lies whole inside the ring: `at` is 8-aligned and the size a multiple of 8)
    ByteWriter writer(ring.subview(at, 8));
    writer.le64(word);
    at = (at + 8) & (size - 1);
  }
  *new_insert = insert + bytes;
  return Status::Ok;
}

bool read_sync_object(ConstByteView memory, bool wide, SyncObject* out) {
  if (memory.size() < (wide ? kSyncObject64Bytes : kSyncObject32Bytes)) [[unlikely]] return false;
  ByteReader r(memory);
  if (wide) {
    out->seqno = r.le64();
    out->status = r.le32();
  } else {
    out->seqno = r.le32();
    out->status = r.le32();
  }
  return r.ok();
}

bool fail_sync_object(ByteView memory, bool wide, uint64_t last_seqno) {
  if (memory.size() < (wide ? kSyncObject64Bytes : kSyncObject32Bytes)) [[unlikely]] return false;
  ByteWriter w(memory);
  if (wide) w.le64(last_seqno);
  else w.le32(static_cast<uint32_t>(last_seqno));
  w.le32(kSyncStatusFailed);
  return w.ok();
}

}  // namespace hardware::mali_csf
