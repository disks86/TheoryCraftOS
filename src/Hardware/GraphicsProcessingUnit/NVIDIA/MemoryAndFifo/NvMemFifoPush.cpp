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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoPush.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoHostClasses.hpp"

namespace hardware::nv_memfifo {

namespace {

// Host method offsets (10.8; the same in every class that has them).
constexpr uint32_t kSetObject = 0x0000, kSemaphoreA = 0x0010, kNonStallInterrupt = 0x0020, kFbFlush = 0x0024, kMemOpA = 0x0028;
constexpr uint32_t kSetReference = 0x0050, kSemAddrLo = 0x005c, kDmaSemaphore = 0x0060;
constexpr uint32_t kDmaSemaphoreAcquire = 0x0068, kDmaSemaphoreRelease = 0x006c, kWfi = 0x0078, kYield = 0x0080, kClearFaulted = 0x0084;

constexpr uint32_t kClassNv10 = 0x006e, kClassNv17 = 0x176e, kClassNv50 = 0x506f, kClassG84 = 0x826f, kClassGt21x = 0x866f;
constexpr uint32_t kClassGf100 = 0x906f, kClassGp100 = 0xc06f, kClassGv100 = 0xc36f, kClassGh100 = 0xc86f, kClassGb100 = 0xc96f;

constexpr uint64_t kVa40 = uint64_t{1} << 40;

uint32_t max_method(NvMemFifoHeaderFormat format, bool legacy) {
  return (format == NvMemFifoHeaderFormat::Gf100 && !legacy) ? 0x3ffc : 0x1ffc;
}
uint32_t max_count(NvMemFifoHeaderFormat format, bool legacy) {
  return (format == NvMemFifoHeaderFormat::Gf100 && !legacy) ? 0x1fff : 0x7ff;
}

}  // namespace

NvMemFifoHeaderFormat nvmf_header_format(const NvMemFifoChip& chip) {
  if (chip.at_least(NvMemFifoGeneration::Fermi)) return NvMemFifoHeaderFormat::Gf100;
  if (chip.gpfifo) return NvMemFifoHeaderFormat::Nv50;
  return NvMemFifoHeaderFormat::Nv04;
}

// ---- Host-method argument words ----

bool nvmf_semaphored_value(const NvMemFifoChip& chip, NvMemFifoSemaphoreOp op, bool acquire_switch, bool wait_for_idle, bool four_byte,
                           uint32_t* out) {
  const uint32_t cls = chip.channel_class;
  if (cls < kClassG84 || cls > kClassGh100) [[unlikely]] return false;
  uint32_t operation = 0;
  switch (op) {
    case NvMemFifoSemaphoreOp::Acquire: operation = 1; break;
    case NvMemFifoSemaphoreOp::Release: operation = 2; break;
    case NvMemFifoSemaphoreOp::AcquireGeq: operation = 4; break;
    case NvMemFifoSemaphoreOp::AcquireAnd: operation = 8; break;
  }
  if (cls < kClassGf100) {
    // NV84's SEMAPHORED is OPERATION [2:0] only (ACQUIRE, RELEASE, ACQ_GEQ): no acquire switch, no release WFI or size control, so a
    // request for any of them cannot be honoured.
    if (operation == 8 || acquire_switch || wait_for_idle || four_byte) [[unlikely]] return false;
    *out = host::NV826F_SEMAPHORED_OPERATION.place(operation);
    return true;
  }
  const bool release = op == NvMemFifoSemaphoreOp::Release;
  if ((!release && (wait_for_idle || four_byte)) || (release && acquire_switch)) [[unlikely]] return false;
  uint32_t value = static_cast<uint32_t>(host::NV906F_SEMAPHORED_OPERATION.place(operation));
  value |= static_cast<uint32_t>(host::NV906F_SEMAPHORED_ACQUIRE_SWITCH.place(acquire_switch ? 1 : 0));
  if (release) {
    // Bit 20 RELEASE_WFI: 0 = wait for idle in this interface (EN 0, DIS 1).
    value |= static_cast<uint32_t>(host::NV906F_SEMAPHORED_RELEASE_WFI.place(wait_for_idle ? host::NV906F_SEMAPHORED_RELEASE_WFI_EN
                                                                                             : host::NV906F_SEMAPHORED_RELEASE_WFI_DIS));
    value |= static_cast<uint32_t>(host::NV906F_SEMAPHORED_RELEASE_SIZE.place(four_byte ? host::NV906F_SEMAPHORED_RELEASE_SIZE_4BYTE
                                                                                         : host::NV906F_SEMAPHORED_RELEASE_SIZE_16BYTE));
  }
  *out = value;
  return true;
}

bool nvmf_sem_execute_value(const NvMemFifoChip& chip, const NvMemFifoSemExecute& op, uint32_t* out) {
  const uint32_t cls = chip.channel_class;
  if (cls < kClassGv100) [[unlikely]] return false;
  const bool release = op.op == NvMemFifoSemExecuteOp::Release;
  const bool reduction = op.op == NvMemFifoSemExecuteOp::Reduction;
  const bool acquire = !release && !reduction;
  if (cls >= kClassGb100) {
    // Blackwell keeps only ACQUIRE / RELEASE, RELEASE_WFI and PAYLOAD_SIZE.
    if ((op.op != NvMemFifoSemExecuteOp::Acquire && !release) || op.acquire_switch_tsg || op.release_timestamp) [[unlikely]] return false;
  }
  if ((!acquire && op.acquire_switch_tsg) || (acquire && (op.release_wait_for_idle || op.release_timestamp))) [[unlikely]] return false;
  if (!reduction && (op.reduction != NvMemFifoReduction::Imin || op.reduction_unsigned)) [[unlikely]] return false;
  uint32_t value = static_cast<uint32_t>(op.op);
  value |= op.acquire_switch_tsg ? 1u << 12 : 0;
  value |= op.release_wait_for_idle ? 1u << 20 : 0;        // 1 = wait for idle in this interface
  value |= op.payload_64 ? 1u << 24 : 0;
  value |= op.release_timestamp ? 1u << 25 : 0;
  value |= static_cast<uint32_t>(op.reduction) << 27;
  value |= op.reduction_unsigned ? 1u << 31 : 0;
  *out = value;
  return true;
}

// ---- Writer ----

NvMemFifoPushWriter::NvMemFifoPushWriter(const NvMemFifoChip& chip, ArrayView<uint32_t> buffer)
    : chip_(chip), format_(nvmf_header_format(chip)), buffer_(buffer) {}

bool NvMemFifoPushWriter::fail() {
  failed_ = true;
  return false;
}

bool NvMemFifoPushWriter::reserve(uint64_t words) {
  if (failed_ || !chip_.known()) [[unlikely]] return fail();
  if (words > buffer_.size() - used_) [[unlikely]] return fail();
  return true;
}

bool NvMemFifoPushWriter::put(uint32_t word) {
  buffer_[used_++] = word;
  return true;
}

bool NvMemFifoPushWriter::method_ok(uint32_t subc, uint32_t method, uint64_t last_increment) const {
  return subc < 8 && (method & 3) == 0 && method <= max_method(format_, false) && uint64_t{method} + 4 * last_increment <= max_method(format_, false);
}

// kind: 0 increasing, 1 non-increasing, 2 increase once.
bool NvMemFifoPushWriter::split_methods(uint32_t subc, uint32_t method, ArrayView<const uint32_t> data, uint8_t kind, bool legacy) {
  if (failed_) [[unlikely]] return false;
  const uint64_t n = data.size();
  const uint32_t top = max_method(format_, legacy);
  const uint64_t last_increment = kind == 0 ? (n ? n - 1 : 0) : (kind == 2 && n > 1 ? 1 : 0);
  if (subc >= 8 || (method & 3) != 0 || method > top || uint64_t{method} + 4 * last_increment > top) [[unlikely]] return fail();
  const bool gf100_new = format_ == NvMemFifoHeaderFormat::Gf100 && !legacy;
  if (kind == 2 && !gf100_new) [[unlikely]] return fail();
  const uint64_t limit = max_count(format_, legacy);

  // NV50 non-increasing runs longer than one header take the double header (one header word, one count word). It is a non-increasing
  // form: 10.3 leaves the direction open, envytools dma-pusher.rst names it "long non-increasing methods", and an increasing run of
  // more than 2048 methods could not stay inside the 0x0000-0x1ffc method space anyway.
  if (format_ == NvMemFifoHeaderFormat::Nv50 && !legacy && kind == 1 && n > limit) {
    if (n > 0xffffff) [[unlikely]] return fail();
    if (!reserve(n + 2)) [[unlikely]] return false;
    put(nvmf_nv50_double_header(subc, method));
    put(static_cast<uint32_t>(n));
    for (const uint32_t word : data) put(word);
    return true;
  }
  const uint64_t headers = n == 0 ? 1 : (n + limit - 1) / limit;
  if (!reserve(n + headers)) [[unlikely]] return false;
  uint64_t done = 0;
  do {
    const uint64_t chunk = n - done < limit ? n - done : limit;
    const uint32_t count = static_cast<uint32_t>(chunk);
    const uint32_t m = kind == 0 ? method + static_cast<uint32_t>(4 * done) : (kind == 2 && done > 0 ? method + 4 : method);
    uint32_t header;
    if (!gf100_new) {
      header = kind == 0 ? nvmf_nv04_increasing(subc, m, count) : nvmf_nv04_non_increasing(subc, m, count);
    } else if (kind == 0) {
      header = nvmf_gf100_increasing(subc, m, count);
    } else if (kind == 2 && done == 0) {
      header = nvmf_gf100_increase_once(subc, m, count);
    } else {
      header = nvmf_gf100_non_increasing(subc, m, count);    // the rest of an increase-once run all go to method + 4
    }
    put(header);
    for (uint64_t i = 0; i < chunk; ++i) put(data[done + i]);
    done += chunk;
  } while (done < n);
  return true;
}

bool NvMemFifoPushWriter::increasing(uint32_t subc, uint32_t method, ArrayView<const uint32_t> data) {
  return split_methods(subc, method, data, 0, false);
}
bool NvMemFifoPushWriter::non_increasing(uint32_t subc, uint32_t method, ArrayView<const uint32_t> data) {
  return split_methods(subc, method, data, 1, false);
}
bool NvMemFifoPushWriter::increase_once(uint32_t subc, uint32_t method, ArrayView<const uint32_t> data) {
  return split_methods(subc, method, data, 2, false);
}
bool NvMemFifoPushWriter::legacy_increasing(uint32_t subc, uint32_t method, ArrayView<const uint32_t> data) {
  return split_methods(subc, method, data, 0, true);
}
bool NvMemFifoPushWriter::legacy_non_increasing(uint32_t subc, uint32_t method, ArrayView<const uint32_t> data) {
  return split_methods(subc, method, data, 1, true);
}

bool NvMemFifoPushWriter::immediate(uint32_t subc, uint32_t method, uint32_t value) {
  if (format_ != NvMemFifoHeaderFormat::Gf100 || value > 0x1fff || !method_ok(subc, method, 0)) [[unlikely]] return fail();
  if (!reserve(1)) [[unlikely]] return false;
  return put(nvmf_gf100_immediate(subc, method, value));
}

bool NvMemFifoPushWriter::method(uint32_t subc, uint32_t method, uint32_t value) {
  if (format_ == NvMemFifoHeaderFormat::Gf100 && value <= 0x1fff) return immediate(subc, method, value);
  const uint32_t data[1] = {value};
  return increasing(subc, method, ArrayView<const uint32_t>(data));
}

bool NvMemFifoPushWriter::nop() {
  if (!reserve(1)) [[unlikely]] return false;
  return put(kNvmfNop);
}

bool NvMemFifoPushWriter::end_segment() {
  if (format_ != NvMemFifoHeaderFormat::Gf100) [[unlikely]] return fail();
  if (!reserve(1)) [[unlikely]] return false;
  return put(kNvmfEndSegment);
}

bool NvMemFifoPushWriter::jump(uint32_t offset) {
  if (format_ != NvMemFifoHeaderFormat::Nv04 || (offset & 3) != 0 || offset > 0x1ffffffc) [[unlikely]] return fail();
  if (!reserve(1)) [[unlikely]] return false;
  return put(nvmf_nv04_jump(offset));
}

bool NvMemFifoPushWriter::jump_long(uint32_t offset) {
  if (format_ != NvMemFifoHeaderFormat::Nv04 || !chip_.at_least(NvMemFifoGeneration::Nv17) || (offset & 3) != 0) [[unlikely]] return fail();
  if (!reserve(1)) [[unlikely]] return false;
  return put(nvmf_nv04_jump_long(offset));
}

bool NvMemFifoPushWriter::call(uint32_t offset) {
  if (format_ != NvMemFifoHeaderFormat::Nv04 || chip_.chipset < 0x25 || (offset & 3) != 0) [[unlikely]] return fail();
  if (!reserve(1)) [[unlikely]] return false;
  return put(nvmf_nv04_call(offset));
}

bool NvMemFifoPushWriter::ret() {
  if (format_ != NvMemFifoHeaderFormat::Nv04 || chip_.chipset < 0x25) [[unlikely]] return fail();
  if (!reserve(1)) [[unlikely]] return false;
  return put(kNvmfReturn);
}

bool NvMemFifoPushWriter::set_subdevice_mask(uint32_t mask) {
  if (format_ == NvMemFifoHeaderFormat::Nv04 || mask > 0xfff) [[unlikely]] return fail();
  if (!reserve(1)) [[unlikely]] return false;
  return put(nvmf_subdevice_mask_set(mask));
}

bool NvMemFifoPushWriter::store_subdevice_mask(uint32_t mask) {
  if (format_ != NvMemFifoHeaderFormat::Gf100 || mask > 0xfff) [[unlikely]] return fail();
  if (!reserve(1)) [[unlikely]] return false;
  return put(nvmf_subdevice_mask_store(mask));
}

bool NvMemFifoPushWriter::use_subdevice_mask() {
  if (format_ != NvMemFifoHeaderFormat::Gf100) [[unlikely]] return fail();
  if (!reserve(1)) [[unlikely]] return false;
  return put(kNvmfSubdeviceMaskUse);
}

bool NvMemFifoPushWriter::set_object(uint32_t subc, uint32_t handle_or_class) {
  const uint32_t data[1] = {handle_or_class};
  return increasing(subc, kSetObject, ArrayView<const uint32_t>(data));
}

bool NvMemFifoPushWriter::set_reference(uint32_t subc, uint32_t value) {
  if (!class_at_least(kClassNv10)) [[unlikely]] return fail();
  return method(subc, kSetReference, value);
}

bool NvMemFifoPushWriter::non_stall_interrupt(uint32_t subc) {
  if (!class_at_least(kClassG84)) [[unlikely]] return fail();
  const uint32_t data[1] = {0};
  return increasing(subc, kNonStallInterrupt, ArrayView<const uint32_t>(data));
}

bool NvMemFifoPushWriter::fb_flush(uint32_t subc) {
  if (!class_at_least(kClassG84) || chip_.channel_class > kClassGh100) [[unlikely]] return fail();
  const uint32_t data[1] = {0};
  return increasing(subc, kFbFlush, ArrayView<const uint32_t>(data));
}

bool NvMemFifoPushWriter::yield(uint32_t subc, uint32_t value) {
  if (!class_at_least(kClassNv50) || value > 3) [[unlikely]] return fail();
  const uint32_t data[1] = {value};
  return increasing(subc, kYield, ArrayView<const uint32_t>(data));
}

bool NvMemFifoPushWriter::wait_for_idle(uint32_t subc, bool all_subcontexts) {
  if (!class_at_least(kClassGv100)) [[unlikely]] return fail();
  const uint32_t data[1] = {all_subcontexts ? 1u : 0u};
  return increasing(subc, kWfi, ArrayView<const uint32_t>(data));
}

bool NvMemFifoPushWriter::clear_faulted(uint32_t subc, uint32_t handle, bool engine_faulted) {
  if (!class_at_least(kClassGv100) || handle > 0x7fffffff) [[unlikely]] return fail();
  const uint32_t data[1] = {handle | (engine_faulted ? 0x80000000u : 0)};
  return increasing(subc, kClearFaulted, ArrayView<const uint32_t>(data));
}

bool NvMemFifoPushWriter::semaphore(uint32_t subc, uint64_t va, uint32_t payload, uint32_t semaphored) {
  if (!class_at_least(kClassG84) || chip_.channel_class > kClassGh100 || (va & 3) != 0 || va >= kVa40) [[unlikely]] return fail();
  const uint32_t data[4] = {static_cast<uint32_t>(va >> 32) & 0xff, static_cast<uint32_t>(va), payload, semaphored};
  return increasing(subc, kSemaphoreA, ArrayView<const uint32_t>(data));
}

bool NvMemFifoPushWriter::sem_execute(uint32_t subc, uint64_t va, uint64_t payload, uint32_t sem_execute_value) {
  if (!class_at_least(kClassGv100) || (va & 3) != 0) [[unlikely]] return fail();
  const uint64_t limit = class_at_least(kClassGh100) ? (uint64_t{1} << 57) : kVa40;    // SEM_ADDR_HI [24:0] from GH100, [7:0] before
  const bool payload_64 = (sem_execute_value & (1u << 24)) != 0;
  if (va >= limit || (!payload_64 && (payload >> 32) != 0)) [[unlikely]] return fail();
  const uint32_t data[5] = {static_cast<uint32_t>(va), static_cast<uint32_t>(va >> 32), static_cast<uint32_t>(payload),
                            static_cast<uint32_t>(payload >> 32), sem_execute_value};
  return increasing(subc, kSemAddrLo, ArrayView<const uint32_t>(data));
}

bool NvMemFifoPushWriter::dma_semaphore(uint32_t subc, uint32_t dma_handle, uint32_t offset, bool release, uint32_t value) {
  // 0x176e-0x826f; the offset is 12 bits before G80 and 16 bits on G80:GF100, and must be 4-byte aligned (SEMAPHORE error 1).
  if (!class_at_least(kClassNv17) || chip_.channel_class > kClassG84) [[unlikely]] return fail();
  const uint32_t offset_limit = chip_.gpfifo ? 0xffff : 0xfff;
  if ((offset & 3) != 0 || offset > offset_limit) [[unlikely]] return fail();
  const uint32_t first[2] = {dma_handle, offset};
  const uint32_t second[1] = {value};
  const uint64_t start = used_;
  if (!reserve(5)) [[unlikely]] return false;
  if (!increasing(subc, kDmaSemaphore, ArrayView<const uint32_t>(first)) ||
      !increasing(subc, release ? kDmaSemaphoreRelease : kDmaSemaphoreAcquire, ArrayView<const uint32_t>(second))) [[unlikely]] {
    used_ = start;
    return fail();
  }
  return true;
}

bool NvMemFifoPushWriter::mem_op_invalidate(uint32_t subc, const NvMemFifoMemOpInvalidate& inv) {
  const uint8_t aperture = inv.pdb_aperture;
  if (!class_at_least(kClassGt21x) || (inv.pdb_address & 0xfff) != 0 || aperture == 1 || aperture > 3) [[unlikely]] return fail();
  if (chip_.channel_class <= kClassGp100) {
    // MEM_OP_A [29:2] PDB >> 12 with TARGET [31:30]; MEM_OP_B OPERATION [31:27] = 9, PDB_ALL bit 0, GPC disable bit 1.
    if (inv.replay != 0 || inv.ack_type != 0 || inv.page_table_level != 0 || inv.sysmembar || inv.pdb_address >= kVa40) [[unlikely]] return fail();
    const uint32_t a = inv.all_pdbs ? 0
                                    : static_cast<uint32_t>(host::NV906F_MEM_OP_A_TLB_INVALIDATE_ADDR.place(inv.pdb_address >> 12) |
                                                            host::NV906F_MEM_OP_A_TLB_INVALIDATE_TARGET.place(aperture));
    const uint32_t b = static_cast<uint32_t>(host::NV906F_MEM_OP_B_OPERATION.place(host::NV906F_MEM_OP_B_OPERATION_MMU_TLB_INVALIDATE) |
                                             host::NV906F_MEM_OP_B_MMU_TLB_INVALIDATE_PDB.place(inv.all_pdbs ? 1 : 0) |
                                             host::NV906F_MEM_OP_B_MMU_TLB_INVALIDATE_GPC.place(inv.disable_gpc ? 1 : 0));
    const uint32_t data[2] = {a, b};
    return increasing(subc, kMemOpA, ArrayView<const uint32_t>(data));
  }
  if (inv.replay > 5 || inv.ack_type > 2 || inv.page_table_level > 7 || (inv.pdb_address >> 59) != 0) [[unlikely]] return fail();
  const uint64_t pdb = inv.all_pdbs ? 0 : inv.pdb_address;
  const uint32_t a = static_cast<uint32_t>(host::NVC36F_MEM_OP_A_TLB_INVALIDATE_SYSMEMBAR.place(inv.sysmembar ? 1 : 0));
  const uint32_t c = static_cast<uint32_t>(host::NVC36F_MEM_OP_C_TLB_INVALIDATE_PDB.place(inv.all_pdbs ? 1 : 0) |
                                           host::NVC36F_MEM_OP_C_TLB_INVALIDATE_GPC.place(inv.disable_gpc ? 1 : 0) |
                                           host::NVC36F_MEM_OP_C_TLB_INVALIDATE_REPLAY.place(inv.replay) |
                                           host::NVC36F_MEM_OP_C_TLB_INVALIDATE_ACK_TYPE.place(inv.ack_type) |
                                           host::NVC36F_MEM_OP_C_TLB_INVALIDATE_PAGE_TABLE_LEVEL.place(inv.page_table_level) |
                                           host::NVC36F_MEM_OP_C_TLB_INVALIDATE_PDB_APERTURE.place(inv.all_pdbs ? 0 : aperture) |
                                           host::NVC36F_MEM_OP_C_TLB_INVALIDATE_PDB_ADDR_LO.place(pdb >> 12));
  const uint32_t d = static_cast<uint32_t>(host::NVC36F_MEM_OP_D_OPERATION.place(host::NVC36F_MEM_OP_D_OPERATION_MMU_TLB_INVALIDATE) |
                                           host::NVC36F_MEM_OP_D_TLB_INVALIDATE_PDB_ADDR_HI.place(pdb >> 32));
  const uint32_t data[4] = {a, 0, c, d};
  return increasing(subc, kMemOpA, ArrayView<const uint32_t>(data));
}

bool NvMemFifoPushWriter::mem_op_membar(uint32_t subc, bool system) {
  if (!class_at_least(kClassGt21x)) [[unlikely]] return fail();
  if (chip_.channel_class <= kClassGp100) {
    if (!system) [[unlikely]] return fail();        // before Volta only SYSMEMBAR_FLUSH exists
    const uint32_t data[2] = {0, static_cast<uint32_t>(host::NV906F_MEM_OP_B_OPERATION.place(host::NV906F_MEM_OP_B_OPERATION_SYSMEMBAR_FLUSH))};
    return increasing(subc, kMemOpA, ArrayView<const uint32_t>(data));
  }
  const uint32_t c = static_cast<uint32_t>(host::NVC36F_MEM_OP_C_MEMBAR_TYPE.place(system ? host::NVC36F_MEM_OP_C_MEMBAR_TYPE_SYS_MEMBAR
                                                                                           : host::NVC36F_MEM_OP_C_MEMBAR_TYPE_MEMBAR));
  const uint32_t d = static_cast<uint32_t>(host::NVC36F_MEM_OP_D_OPERATION.place(host::NVC36F_MEM_OP_D_OPERATION_MEMBAR));
  const uint32_t data[4] = {0, 0, c, d};
  return increasing(subc, kMemOpA, ArrayView<const uint32_t>(data));
}

// ---- Reader ----

const char* nvmf_push_error_name(NvMemFifoPushError error) {
  switch (error) {
    case NvMemFifoPushError::None: return "none";
    case NvMemFifoPushError::Truncated: return "truncated";
    case NvMemFifoPushError::ReservedOpcode: return "reserved opcode";
    case NvMemFifoPushError::NotInClass: return "not in the channel class";
    case NvMemFifoPushError::BadMethod: return "method run past the last method";
  }
  return "unknown";
}

NvMemFifoPushReader::NvMemFifoPushReader(const NvMemFifoChip& chip, ArrayView<const uint32_t> words)
    : chip_(chip), format_(nvmf_header_format(chip)), words_(words) {}

bool NvMemFifoPushReader::fail(NvMemFifoPushError error) {
  error_ = error;
  error_word_ = position_;
  ended_ = true;
  return false;
}

bool NvMemFifoPushReader::take_data(uint32_t count, NvMemFifoPushCommand* out) {
  const uint64_t start = position_ + 1 + (out->double_header ? 1 : 0);
  if (start > words_.size() || words_.size() - start < count) [[unlikely]] return fail(NvMemFifoPushError::Truncated);
  out->data = words_.subview(start, count);
  if (out->kind == NvMemFifoPushKind::Increasing && count > 0) {
    const uint32_t top = max_method(format_, out->legacy);
    if (uint64_t{out->method} + 4 * (uint64_t{count} - 1) > top) [[unlikely]] return fail(NvMemFifoPushError::BadMethod);
  }
  if (out->kind == NvMemFifoPushKind::IncreaseOnce && count > 1 && out->method + 4 > max_method(format_, false)) [[unlikely]] {
    return fail(NvMemFifoPushError::BadMethod);
  }
  position_ = start + count;
  return true;
}

bool NvMemFifoPushReader::decode_nv04(uint32_t h, NvMemFifoPushCommand* out, bool legacy) {
  out->legacy = legacy;
  if (!legacy && (h & 3) != 0) {
    // Second-level opcodes in bits 1:0 (NV17+ JUMP_LONG, NV25+ CALL); 3 is not defined.
    const uint32_t op = h & 3;
    if (op == 3) [[unlikely]] return fail(NvMemFifoPushError::ReservedOpcode);
    if (op == 1 && !chip_.at_least(NvMemFifoGeneration::Nv17)) [[unlikely]] return fail(NvMemFifoPushError::NotInClass);
    if (op == 2 && chip_.chipset < 0x25) [[unlikely]] return fail(NvMemFifoPushError::NotInClass);
    out->kind = op == 1 ? NvMemFifoPushKind::JumpLong : NvMemFifoPushKind::Call;
    out->value = h & ~3u;
    ++position_;
    return true;
  }
  const uint32_t opcode = h >> 29;
  if (opcode == 1) {   // the offset fills bits 28:2, so this comes before the bits 17:16 test
    if (legacy) [[unlikely]] return fail(NvMemFifoPushError::NotInClass);    // no JUMP in a GPFIFO channel
    out->kind = NvMemFifoPushKind::Jump;
    out->value = h & 0x1ffffffc;
    out->subchannel = 0;
    out->method = 0;
    ++position_;
    return true;
  }
  if (((h >> 16) & 3) != 0) {
    if (!legacy && h == kNvmfReturn) {
      if (chip_.chipset < 0x25) [[unlikely]] return fail(NvMemFifoPushError::NotInClass);
      out->kind = NvMemFifoPushKind::Return;
      ++position_;
      return true;
    }
    return fail(NvMemFifoPushError::ReservedOpcode);       // bits 17:16 are 0 in a method header
  }
  out->subchannel = (h >> 13) & 7;
  out->method = h & 0x1ffc;
  const uint32_t count = (h >> 18) & 0x7ff;
  if (opcode != 0 && opcode != 2) [[unlikely]] return fail(NvMemFifoPushError::ReservedOpcode);
  if ((h & 3) != 0) [[unlikely]] return fail(NvMemFifoPushError::ReservedOpcode);
  out->kind = opcode == 0 ? NvMemFifoPushKind::Increasing : NvMemFifoPushKind::NonIncreasing;
  return take_data(count, out);
}

bool NvMemFifoPushReader::decode_nv50(uint32_t h, NvMemFifoPushCommand* out) {
  if ((h & 3) != 0) [[unlikely]] return fail(NvMemFifoPushError::ReservedOpcode);   // primary opcode: only 0 (use the secondary) is defined
  const uint32_t sec = h >> 29;
  const uint32_t tert = (h >> 16) & 3;
  out->subchannel = (h >> 13) & 7;
  out->method = h & 0x1ffc;
  const uint32_t count = (h >> 18) & 0x7ff;
  if (sec == 0) {
    if (tert == 0) {
      out->kind = NvMemFifoPushKind::Increasing;
      return take_data(count, out);
    }
    if (tert == 1) {
      out->kind = NvMemFifoPushKind::SetSubdeviceMask;
      out->value = (h >> 4) & 0xfff;
      out->subchannel = out->method = 0;
      ++position_;
      return true;
    }
    if (tert == 3) {
      if (position_ + 1 >= words_.size()) [[unlikely]] return fail(NvMemFifoPushError::Truncated);
      if (((h >> 18) & 0x7ff) != 0) [[unlikely]] return fail(NvMemFifoPushError::ReservedOpcode);   // the count lives in word 1
      out->kind = NvMemFifoPushKind::NonIncreasing;
      out->double_header = true;
      return take_data(words_[position_ + 1] & 0xffffff, out);
    }
    return fail(NvMemFifoPushError::ReservedOpcode);
  }
  if (sec == 2 && tert == 0) {
    out->kind = NvMemFifoPushKind::NonIncreasing;
    return take_data(count, out);
  }
  return fail(NvMemFifoPushError::ReservedOpcode);
}

bool NvMemFifoPushReader::decode_gf100(uint32_t h, NvMemFifoPushCommand* out) {
  const uint32_t sec = h >> 29;
  out->subchannel = (h >> 13) & 7;
  out->method = (h & 0xfff) << 2;
  const uint32_t count = (h >> 16) & 0x1fff;
  switch (sec) {
    case 0: {
      const uint32_t tert = (h >> 16) & 3;
      if (tert == 0) return decode_nv04(h, out, true);
      out->subchannel = out->method = 0;
      out->value = (h >> 4) & 0xfff;
      out->kind = tert == 1 ? NvMemFifoPushKind::SetSubdeviceMask
                            : (tert == 2 ? NvMemFifoPushKind::StoreSubdeviceMask : NvMemFifoPushKind::UseSubdeviceMask);
      if (tert == 3) out->value = 0;
      ++position_;
      return true;
    }
    case 1:
      out->kind = NvMemFifoPushKind::Increasing;
      return take_data(count, out);
    case 2:
      if (((h >> 16) & 3) != 0) [[unlikely]] return fail(NvMemFifoPushError::ReservedOpcode);
      return decode_nv04(h, out, true);
    case 3:
      out->kind = NvMemFifoPushKind::NonIncreasing;
      return take_data(count, out);
    case 4:
      out->kind = NvMemFifoPushKind::Immediate;
      out->value = count;
      ++position_;
      return true;
    case 5:
      out->kind = NvMemFifoPushKind::IncreaseOnce;
      return take_data(count, out);
    case 7:
      out->kind = NvMemFifoPushKind::EndSegment;
      out->subchannel = out->method = 0;
      ++position_;
      ended_ = true;         // Host decodes nothing more of this segment
      return true;
    default:
      return fail(NvMemFifoPushError::ReservedOpcode);
  }
}

bool NvMemFifoPushReader::next(NvMemFifoPushCommand* out) {
  if (ended_ || position_ >= words_.size()) return false;
  *out = NvMemFifoPushCommand{};
  out->word_index = position_;
  const uint32_t h = words_[position_];
  switch (format_) {
    case NvMemFifoHeaderFormat::Nv04: return decode_nv04(h, out, false);
    case NvMemFifoHeaderFormat::Nv50: return decode_nv50(h, out);
    case NvMemFifoHeaderFormat::Gf100: return decode_gf100(h, out);
  }
  return fail(NvMemFifoPushError::ReservedOpcode);
}

NvMemFifoPushError nvmf_check_push(const NvMemFifoChip& chip, ArrayView<const uint32_t> words, uint64_t* commands) {
  if (!chip.known()) [[unlikely]] return NvMemFifoPushError::NotInClass;
  NvMemFifoPushReader reader(chip, words);
  NvMemFifoPushCommand command;
  uint64_t count = 0;
  while (reader.next(&command)) ++count;
  if (commands) *commands = count;
  return reader.error();
}

// ---- GPFIFO entries ----

NvMemFifoGpError nvmf_encode_gp_entry(const NvMemFifoChip& chip, const NvMemFifoGpEntry& e, uint32_t* word0, uint32_t* word1) {
  if (!chip.gpfifo) [[unlikely]] return NvMemFifoGpError::NotGpfifo;
  const uint32_t cls = chip.channel_class;
  const bool fermi = chip.at_least(NvMemFifoGeneration::Fermi);
  if (e.length_words == 0) {
    // A control entry (GF100+).
    if (!fermi) [[unlikely]] return NvMemFifoGpError::BadLength;
    if (e.control_opcode > 4 || (e.control_opcode == 4 && cls < kClassGv100)) [[unlikely]] return NvMemFifoGpError::BadOpcode;
    if (e.subroutine || e.privileged || e.no_context_switch || e.disable || e.conditional_fetch || e.sync || e.address != 0) [[unlikely]] {
      return NvMemFifoGpError::NotInClass;
    }
    if (e.control_opcode == 4) {
      if (e.extended_base > 0x1ffff) [[unlikely]] return NvMemFifoGpError::BadAddress;
      *word0 = e.extended_base << 8;
    } else {
      if (e.extended_base != 0) [[unlikely]] return NvMemFifoGpError::NotInClass;
      *word0 = 0;
    }
    *word1 = e.control_opcode;
    return NvMemFifoGpError::None;
  }
  if (e.control_opcode != 0 || e.extended_base != 0) [[unlikely]] return NvMemFifoGpError::NotInClass;
  if ((e.address & 3) != 0 || e.address >= kVa40) [[unlikely]] return NvMemFifoGpError::BadAddress;
  if (uint64_t{e.length_words} * 4 > kNvmfMaxSegmentBytes) [[unlikely]] return NvMemFifoGpError::BadLength;
  if (e.address + uint64_t{e.length_words} * 4 > kVa40) [[unlikely]] return NvMemFifoGpError::BadAddress;
  if (fermi) {
    if (e.disable || (e.no_context_switch && cls != kClassGf100) || (e.privileged && cls > kClassGv100)) [[unlikely]] {
      return NvMemFifoGpError::NotInClass;
    }
  } else if (e.conditional_fetch || e.sync) [[unlikely]] {
    return NvMemFifoGpError::NotInClass;
  }
  uint32_t w0 = static_cast<uint32_t>(e.address) & ~3u;
  w0 |= fermi ? (e.conditional_fetch ? 1u : 0) : (e.disable ? 1u : 0);
  w0 |= e.no_context_switch ? 2u : 0;
  uint32_t w1 = static_cast<uint32_t>(e.address >> 32) & 0xff;
  w1 |= e.privileged ? 1u << 8 : 0;
  w1 |= e.subroutine ? 1u << 9 : 0;
  w1 |= e.length_words << 10;
  w1 |= e.sync ? 1u << 31 : 0;
  *word0 = w0;
  *word1 = w1;
  return NvMemFifoGpError::None;
}

NvMemFifoGpError nvmf_decode_gp_entry(const NvMemFifoChip& chip, uint32_t word0, uint32_t word1, NvMemFifoGpEntry* out) {
  if (!chip.gpfifo) [[unlikely]] return NvMemFifoGpError::NotGpfifo;
  const uint32_t cls = chip.channel_class;
  const bool fermi = chip.at_least(NvMemFifoGeneration::Fermi);
  NvMemFifoGpEntry e;
  e.length_words = fermi ? (word1 >> 10) & 0x1fffff : word1 >> 10;
  if (fermi && e.length_words == 0) {
    e.control_opcode = static_cast<uint8_t>(word1 & 0xff);
    if (e.control_opcode > 4 || (e.control_opcode == 4 && cls < kClassGv100)) [[unlikely]] return NvMemFifoGpError::BadOpcode;
    if (e.control_opcode == 4) e.extended_base = (word0 >> 8) & 0x1ffff;
    *out = e;
    return NvMemFifoGpError::None;
  }
  e.address = (uint64_t{word1 & 0xff} << 32) | (word0 & ~3u);
  e.privileged = cls <= kClassGv100 && (word1 & (1u << 8)) != 0;
  e.subroutine = (word1 & (1u << 9)) != 0;
  e.no_context_switch = (cls == kClassGf100 || !fermi) && (word0 & 2u) != 0;
  if (fermi) {
    e.conditional_fetch = (word0 & 1u) != 0;
    e.sync = (word1 & (1u << 31)) != 0;
  } else {
    e.disable = (word0 & 1u) != 0;
    if (e.length_words == 0 && !e.disable) [[unlikely]] return NvMemFifoGpError::BadLength;
  }
  if (uint64_t{e.length_words} * 4 > kNvmfMaxSegmentBytes) [[unlikely]] return NvMemFifoGpError::BadLength;
  if (e.address + uint64_t{e.length_words} * 4 > kVa40) [[unlikely]] return NvMemFifoGpError::BadAddress;   // GPENTRY
  *out = e;
  return NvMemFifoGpError::None;
}

}  // namespace hardware::nv_memfifo
