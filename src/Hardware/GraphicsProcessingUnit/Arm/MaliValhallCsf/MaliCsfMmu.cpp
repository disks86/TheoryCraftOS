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

#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf/MaliCsfMmu.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf/MaliCsfRegisters.hpp"

namespace hardware::mali_csf {

namespace a = reg::as;
namespace i = reg::irq;

// --- The page format.

driver::PageTableShape MaliCsfPageFormat::shape(uint32_t va_bits) {
  driver::PageTableShape shape;
  const uint32_t start = lpae_start_level(va_bits);
  shape.levels = static_cast<uint8_t>(4 - start);
  // (the levels below the root take 9 bits each; the root what is left above them, 1..9 bits)
  shape.index_bits[0] = static_cast<uint8_t>(va_bits - 12 - 9 * (shape.levels - 1));
  for (uint32_t level = 1; level < shape.levels; ++level) shape.index_bits[level] = 9;
  shape.page_shift = 12;
  shape.entry_bytes = 8;
  return shape;
}

// --- MaliCsfMmu.

void MaliCsfMmu::write_mask() { gpu_.write32(i::kMmuIrqMask, __atomic_load_n(&irq_mask_, __ATOMIC_ACQUIRE)); }

void MaliCsfMmu::enable_interrupts() {
  kernel::ScopedMutex guard(mutex_);
  gpu_.write32(i::kMmuIrqClear, as_present_);
  __atomic_store_n(&irq_mask_, as_present_, __ATOMIC_RELEASE);
  write_mask();
}

void MaliCsfMmu::mask_interrupts() {
  kernel::ScopedMutex guard(mutex_);
  __atomic_store_n(&irq_mask_, 0u, __ATOMIC_RELEASE);
  write_mask();
}

Status MaliCsfMmu::send_locked(uint32_t as, uint32_t command) {
  const uint32_t status = as_offset(as, a::kAsStatus);
  auto idle = [&] { return (gpu_.read32(status) & 1) == 0; };
  if (!driver::IRegisterSpace::poll(time_, kAsTimeoutUs, kAsPollUs, idle)) [[unlikely]] {
    request_reset();
    return Status::MmuStuck;
  }
  gpu_.write32(as_offset(as, a::kAsCommand), command);
  if (!driver::IRegisterSpace::poll(time_, kAsTimeoutUs, kAsPollUs, idle)) [[unlikely]] {
    request_reset();
    return Status::MmuStuck;
  }
  return Status::Ok;
}

Status MaliCsfMmu::send_command(uint32_t as, uint32_t command) {
  if (as >= kMaxAs || (as_present_ >> as & 1u) == 0) [[unlikely]] return Status::InvalidArgument;
  kernel::ScopedMutex guard(mutex_);
  return send_locked(as, command);
}

Status MaliCsfMmu::enable(uint32_t as, MaliCsfVm& vm) {
  if (as >= kMaxAs || (as_present_ >> as & 1u) == 0) [[unlikely]] return Status::InvalidArgument;
  // (lock order: the VM's mutex, then the MMU's)
  kernel::ScopedMutex vm_guard(vm.mutex_);
  if (!vm.builder_ready_ || (as == 0) != vm.mcu_) [[unlikely]] return Status::InvalidArgument;   // AS0 is the MCU's (9.2)
  kernel::ScopedMutex guard(mutex_);
  const int32_t current = __atomic_load_n(&vm.as_, __ATOMIC_ACQUIRE);
  if ((active_[as] != nullptr && active_[as] != &vm) || (current >= 0 && current != static_cast<int32_t>(as))) [[unlikely]] return Status::Busy;
  const uint32_t bit = 1u << as;
  if (faulty_ & bit) {
    gpu_.write32(i::kMmuIrqClear, bit);
    __atomic_fetch_and(&faulty_, ~bit, __ATOMIC_ACQ_REL);
  }
  __atomic_fetch_or(&irq_mask_, bit, __ATOMIC_ACQ_REL);
  write_mask();
  gpu_.write64_split(as_offset(as, a::kAsTranstab), vm.builder_.root());
  gpu_.write64_split(as_offset(as, a::kAsMemattr), as_memattr(coherent_));
  gpu_.write64_split(as_offset(as, a::kAsTranscfg), as_transcfg(vm.va_bits_, coherent_));
  const Status s = send_locked(as, kAsUpdate);
  if (s != Status::Ok) [[unlikely]] {
    __atomic_fetch_and(&irq_mask_, ~bit, __ATOMIC_ACQ_REL);
    write_mask();
    return s;
  }
  active_[as] = &vm;
  __atomic_store_n(&vm.fault_, false, __ATOMIC_RELEASE);
  __atomic_store_n(&vm.mmu_, this, __ATOMIC_RELEASE);
  __atomic_store_n(&vm.as_, static_cast<int32_t>(as), __ATOMIC_RELEASE);
  return Status::Ok;
}

Status MaliCsfMmu::disable_locked(uint32_t as) {
  const uint32_t bit = 1u << as;
  __atomic_fetch_and(&irq_mask_, ~bit, __ATOMIC_ACQ_REL);
  write_mask();
  Status result = Status::Ok;
  if (locked_[as]) {
    result = send_locked(as, kAsUnlock);
    locked_[as] = false;
  }
  gpu_.write64_split(as_offset(as, a::kAsTranstab), 0);
  gpu_.write64_split(as_offset(as, a::kAsMemattr), 0);
  gpu_.write64_split(as_offset(as, a::kAsTranscfg), kTranscfgUnmapped);
  const Status update = send_locked(as, kAsUpdate);
  if (result == Status::Ok) result = update;
  // (after the UPDATE: no walk may refill the caches with the VM's data before its memory is freed)
  const Status flush = control_.flush_caches(kFlushCleanInvalidate, kFlushCleanInvalidate, kFlushNone);
  if (flush != Status::Ok) [[unlikely]] {
    request_reset();
    if (result == Status::Ok) result = Status::MmuStuck;
  }
  if (MaliCsfVm* vm = active_[as]) {
    __atomic_store_n(&vm->as_, -1, __ATOMIC_RELEASE);
    __atomic_store_n(&vm->mmu_, static_cast<MaliCsfMmu*>(nullptr), __ATOMIC_RELEASE);
  }
  active_[as] = nullptr;
  return result;
}

Status MaliCsfMmu::disable(uint32_t as) {
  if (as >= kMaxAs || (as_present_ >> as & 1u) == 0) [[unlikely]] return Status::InvalidArgument;
  kernel::ScopedMutex guard(mutex_);
  return disable_locked(as);
}

Status MaliCsfMmu::lock_locked(uint32_t as, uint64_t start, uint64_t end) {
  if (locked_[as]) {
    start = start < lock_start_[as] ? start : lock_start_[as];
    end = end > lock_end_[as] ? end : lock_end_[as];
  }
  gpu_.write64_split(as_offset(as, a::kAsLockaddr), lock_region(start, end));
  const Status s = send_locked(as, kAsLock);
  if (s != Status::Ok) [[unlikely]] return s;
  locked_[as] = true;
  lock_start_[as] = start;
  lock_end_[as] = end;
  return Status::Ok;
}

Status MaliCsfMmu::lock(uint32_t as, uint64_t start, uint64_t end) {
  if (as >= kMaxAs || (as_present_ >> as & 1u) == 0 || end <= start) [[unlikely]] return Status::InvalidArgument;
  kernel::ScopedMutex guard(mutex_);
  return lock_locked(as, start, end);
}

Status MaliCsfMmu::unlock(uint32_t as) {
  if (as >= kMaxAs || (as_present_ >> as & 1u) == 0) [[unlikely]] return Status::InvalidArgument;
  kernel::ScopedMutex guard(mutex_);
  const Status s = send_locked(as, kAsUnlock);
  locked_[as] = false;
  return s;
}

Status MaliCsfMmu::flush_and_unlock_locked(uint32_t as) {
  if (gpu2019_3901_) {
    // (16, GPU2019_3901: the LOCK is held already; flush the LSC through GPU_CMD, let the shader cores finish powering, then FLUSH_PT instead of
    // the L2 flush and UNLOCK, so that a shader core powering down cannot drop the LSC flush of the pages just unmapped)
    const Status lsc = control_.flush_caches(kFlushNone, kFlushCleanInvalidate, kFlushNone);
    const bool idle = driver::IRegisterSpace::poll(time_, kShaderTransTimeoutUs, kShaderTransPollUs,
                                                   [&] { return gpu_.read64_split(reg::gpu::kShaderPwrtrans) == 0; });
    if (!idle) [[unlikely]] __atomic_fetch_add(&shader_trans_timeouts_, 1u, __ATOMIC_ACQ_REL);
    const Status flushed = send_locked(as, kAsFlushPt);
    locked_[as] = false;
    if (lsc != Status::Ok || flushed != Status::Ok) [[unlikely]] {
      request_reset();
      return Status::MmuStuck;
    }
    return Status::Ok;
  }
  const Status flush = control_.flush_caches(kFlushCleanInvalidate, kFlushCleanInvalidate, kFlushNone);
  const Status unlocked = send_locked(as, kAsUnlock);
  locked_[as] = false;
  if (flush != Status::Ok || unlocked != Status::Ok) [[unlikely]] {
    request_reset();
    return Status::MmuStuck;
  }
  return Status::Ok;
}

Status MaliCsfMmu::flush_and_unlock(uint32_t as) {
  if (as >= kMaxAs || (as_present_ >> as & 1u) == 0) [[unlikely]] return Status::InvalidArgument;
  kernel::ScopedMutex guard(mutex_);
  return flush_and_unlock_locked(as);
}

Status MaliCsfMmu::lock_for(const MaliCsfVm& vm, uint32_t as, uint64_t start, uint64_t end, bool* locked) {
  kernel::ScopedMutex guard(mutex_);
  *locked = false;
  if (as >= kMaxAs || active_[as] != &vm) return Status::Ok;   // (disabled meanwhile: the tables are loaded by the next UPDATE)
  const Status s = lock_locked(as, start, end);
  if (s != Status::Ok) [[unlikely]] return s;
  *locked = true;
  return Status::Ok;
}

Status MaliCsfMmu::finish_for(const MaliCsfVm& vm, uint32_t as) {
  kernel::ScopedMutex guard(mutex_);
  // (a disable() between the lock and here has sent the UNLOCK and the flush itself)
  if (active_[as] != &vm || !locked_[as]) return Status::Ok;
  return flush_and_unlock_locked(as);
}

uint32_t MaliCsfMmu::handle_faults(uint32_t status, ArrayView<MmuFault> out) {
  kernel::ScopedMutex guard(mutex_);
  uint32_t pending = status & 0xFFFFu & as_present_;
  uint32_t count = 0;
  while (pending) {
    const uint32_t as = static_cast<uint32_t>(__builtin_ctz(pending));
    pending &= pending - 1;
    const uint32_t bit = 1u << as;
    const uint32_t fault_status = gpu_.read32(as_offset(as, a::kAsFaultstatus));
    const uint64_t address = gpu_.read64_split(as_offset(as, a::kAsFaultaddress));
    if (count < out.size()) out[count] = decode_mmu_fault(as, fault_status, address);
    ++count;
    __atomic_fetch_or(&faulty_, bit, __ATOMIC_ACQ_REL);
    gpu_.write32(i::kMmuIrqClear, bit);
    if (MaliCsfVm* vm = active_[as]) __atomic_store_n(&vm->fault_, true, __ATOMIC_RELEASE);
    if (as == 0) [[unlikely]] {
      // A fault in the MCU's own VM is a firmware bug (16): the reset takes everything down; the other bits wait for it.
      request_reset();
      break;
    }
    (void)disable_locked(as);   // (a failure has requested the reset itself)
  }
  return count;
}

void MaliCsfMmu::forget_all() {
  kernel::ScopedMutex guard(mutex_);
  for (uint32_t as = 0; as < kMaxAs; ++as) {
    if (MaliCsfVm* vm = active_[as]) {
      __atomic_store_n(&vm->as_, -1, __ATOMIC_RELEASE);
      __atomic_store_n(&vm->mmu_, static_cast<MaliCsfMmu*>(nullptr), __ATOMIC_RELEASE);
    }
    active_[as] = nullptr;
    locked_[as] = false;
  }
  __atomic_store_n(&faulty_, 0u, __ATOMIC_RELEASE);
  __atomic_store_n(&irq_mask_, 0u, __ATOMIC_RELEASE);
}

// --- The VA layout.

bool user_va_layout(uint32_t va_bits, uint64_t requested, uint64_t cpu_task_size, UserVaLayout* out) {
  if (va_bits < 32 || va_bits > kMaxVaBits) [[unlikely]] return false;   // (a user VM needs room for 256 MiB of kernel range above 4 GiB at most)
  const uint64_t full = uint64_t{1} << va_bits;
  const uint64_t cap = full - kUserVaReserve;
  uint64_t user;
  if (requested != 0) {
    if (requested > cap || (requested & (kPageBytes - 1)) != 0) [[unlikely]] return false;
    user = requested;
  } else if (cpu_task_size != 0 && cpu_task_size < full) {
    user = cpu_task_size & ~(kPageBytes - 1);
  } else if (full > (uint64_t{1} << 32)) {
    user = full / 2;
  } else {
    user = cap;
  }
  user = user < cap ? user : cap;
  const uint64_t room = full - user;   // >= 256 MiB
  const uint64_t kernel = uint64_t{1} << (63 - __builtin_clzll(room));
  out->full = full;
  out->user = user;
  out->kernel_start = full - kernel;
  return true;
}

// --- MaliCsfVm.

Status MaliCsfVm::initialize(uint32_t va_bits, bool mcu) {
  if (va_bits < kMinVaBits || va_bits > kMaxVaBits || builder_ready_) [[unlikely]] return Status::InvalidArgument;
  format_.configure(va_bits, coherent_);
  if (!builder_.initialize(MaliCsfPageFormat::shape(va_bits))) [[unlikely]] return Status::OutOfMemory;
  va_bits_ = va_bits;
  mcu_ = mcu;
  builder_ready_ = true;
  return Status::Ok;
}

Status MaliCsfVm::initialize_mcu(uint32_t va_bits) {
  if (va_bits < 32) [[unlikely]] return Status::InvalidArgument;   // (the MCU VM is 4 GiB)
  kernel::ScopedMutex guard(mutex_);
  if (!auto_ranges_.reset(kMcuAutoVaStart, kMcuAutoVaEnd - kMcuAutoVaStart)) [[unlikely]] return Status::InvalidArgument;
  const Status s = initialize(va_bits, true);
  if (s != Status::Ok) [[unlikely]] return s;
  layout_ = UserVaLayout{kMcuVmBytes, 0, kMcuAutoVaStart};
  auto_start_ = kMcuAutoVaStart;
  auto_end_ = kMcuAutoVaEnd;
  limit_ = kMcuVmBytes;
  return Status::Ok;
}

Status MaliCsfVm::initialize_user(uint32_t va_bits, uint64_t requested_user_va, uint64_t cpu_task_size) {
  UserVaLayout layout;
  if (!user_va_layout(va_bits, requested_user_va, cpu_task_size, &layout)) [[unlikely]] return Status::InvalidArgument;
  kernel::ScopedMutex guard(mutex_);
  if (!auto_ranges_.reset(layout.kernel_start, layout.full - layout.kernel_start)) [[unlikely]] return Status::InvalidArgument;
  const Status s = initialize(va_bits, false);
  if (s != Status::Ok) [[unlikely]] return s;
  layout_ = layout;
  auto_start_ = layout.kernel_start;
  auto_end_ = layout.full;
  limit_ = layout.full;
  return Status::Ok;
}

uint64_t MaliCsfVm::root() const {
  kernel::ScopedMutex guard(mutex_);
  return builder_.root();
}

Status MaliCsfVm::update_region(uint64_t va, uint64_t bytes, bool mapping, uint64_t physical, uint64_t flags) {
  MaliCsfMmu* mmu = __atomic_load_n(&mmu_, __ATOMIC_ACQUIRE);
  const int32_t as = __atomic_load_n(&as_, __ATOMIC_ACQUIRE);
  bool locked = false;
  if (mmu != nullptr && as >= 0) {
    const Status s = mmu->lock_for(*this, static_cast<uint32_t>(as), va, va + bytes, &locked);
    if (s != Status::Ok) [[unlikely]] {
      // The reset is requested. A map changes nothing. An unmap still takes the entries out, so that the AS the reset enables again cannot
      // reach memory its owner frees once the reset is done (until then the owner keeps it: the TLB may hold the old entries).
      if (!mapping) (void)builder_.unmap(va, bytes);
      return s;
    }
  }
  Status result = Status::Ok;
  if (mapping) {
    const bool blocks = ((va | physical | bytes) & (kBlockBytes - 1)) == 0;
    const driver::PageTableBuilder::Result r = blocks ? builder_.map(va, physical, bytes, flags, format_.block_level()) : builder_.map(va, physical, bytes, flags);
    if (r == driver::PageTableBuilder::Result::OutOfMemory) [[unlikely]] result = Status::OutOfMemory;
    else if (r != driver::PageTableBuilder::Result::Done) [[unlikely]] result = Status::InvalidArgument;
  } else if (!builder_.unmap(va, bytes)) [[unlikely]] {
    result = Status::InvalidArgument;
  }
  if (locked) {
    const Status s = mmu->finish_for(*this, static_cast<uint32_t>(as));
    if (s != Status::Ok) [[unlikely]] return s;
  }
  return result;
}

Status MaliCsfVm::map(uint64_t va, uint64_t physical, uint64_t bytes, uint64_t flags) {
  if (bytes == 0 || ((va | physical | bytes) & (kPageBytes - 1)) != 0) [[unlikely]] return Status::InvalidArgument;
  kernel::ScopedMutex guard(mutex_);
  if (!builder_ready_ || va >= limit_ || bytes > limit_ - va) [[unlikely]] return Status::InvalidArgument;
  Status s = update_region(va, bytes, true, physical, flags);
  if (s == Status::InvalidArgument || s == Status::OutOfMemory) [[unlikely]] return s;
  if (!builder_.translate(va)) [[unlikely]] return s;   // (MmuStuck before the tables were touched: the LOCK failed)
  // A fixed VA in the auto-VA range is kept out of it for good (the firmware's sections in the MCU VM, 8.3). It is free there unless it lies in a
  // hole a partial unmap left in an auto-VA allocation: then the mapping is taken out again.
  if (va < auto_end_ && va + bytes > auto_start_) {
    const uint64_t start = va > auto_start_ ? va : auto_start_;
    const uint64_t end = va + bytes < auto_end_ ? va + bytes : auto_end_;
    if (!auto_ranges_.reserve(start, end - start)) [[unlikely]] {
      const Status undo = update_region(va, bytes, false, 0, 0);
      return undo == Status::MmuStuck ? undo : Status::InvalidArgument;
    }
  }
  return s;
}

Status MaliCsfVm::map_auto(uint64_t physical, uint64_t bytes, uint64_t flags, uint64_t* va) {
  if (bytes == 0 || ((physical | bytes) & (kPageBytes - 1)) != 0) [[unlikely]] return Status::InvalidArgument;
  kernel::ScopedMutex guard(mutex_);
  if (!builder_ready_) [[unlikely]] return Status::InvalidArgument;
  const Optional<uint64_t> at = auto_ranges_.allocate(bytes, kernel_va_alignment(bytes));
  if (!at) [[unlikely]] return Status::OutOfMemory;
  const Status s = update_region(*at, bytes, true, physical, flags);
  // (MmuStuck before the tables were touched, when the LOCK failed: nothing is mapped, so no VA is handed out)
  if ((s != Status::Ok && s != Status::MmuStuck) || (s == Status::MmuStuck && !builder_.translate(*at))) [[unlikely]] {
    (void)auto_ranges_.release(*at);
    return s;
  }
  *va = *at;
  return s;
}

Status MaliCsfVm::unmap(uint64_t va, uint64_t bytes) {
  if (bytes == 0 || ((va | bytes) & (kPageBytes - 1)) != 0) [[unlikely]] return Status::InvalidArgument;
  kernel::ScopedMutex guard(mutex_);
  if (!builder_ready_ || va >= limit_ || bytes > limit_ - va) [[unlikely]] return Status::InvalidArgument;
  const Status s = update_region(va, bytes, false, 0, 0);
  if (s == Status::InvalidArgument) [[unlikely]] return s;
  const Optional<RangeAllocator<kMaxRanges>::Range> range = auto_ranges_.allocation_containing(va);
  if (range && range->start == va && range->bytes == bytes) (void)auto_ranges_.release(va);
  return s;
}

Optional<uint64_t> MaliCsfVm::translate(uint64_t va) const {
  kernel::ScopedMutex guard(mutex_);
  return builder_.translate(va);
}

bool MaliCsfVm::entry_for(uint64_t va, uint64_t* entry, uint32_t* level) const {
  kernel::ScopedMutex guard(mutex_);
  return builder_.entry_for(va, entry, level);
}

uint32_t MaliCsfVm::table_count() const {
  kernel::ScopedMutex guard(mutex_);
  return builder_.table_count();
}

uint32_t MaliCsfVm::auto_range_count() const {
  kernel::ScopedMutex guard(mutex_);
  return auto_ranges_.allocation_count();
}

}  // namespace hardware::mali_csf
