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

#include "Hardware/Iommu/IommuUnit.hpp"
#include "Utility/AllocatedView.hpp"

namespace hardware {

namespace {
constexpr uint32_t kAttempts = kDmaRemappingAttempts;
constexpr uint32_t kCommandBits = 8, kFaultBits = 7;            // the queues: a page each
constexpr uint32_t kCommandWords = 2, kFaultWords = 4;
constexpr uint64_t kQueueAlignment = 4096;
constexpr uint64_t kMostPageCommands = 64;                      // beyond that, the whole domain is cheaper

// Registers (chapter 6 of the specification).
constexpr uint64_t kCapabilities = 0x00, kFeatures = 0x08, kDirectory = 0x10, kCommandQueue = 0x18, kCommandHead = 0x20, kCommandTail = 0x24, kFaultQueue = 0x28,
                   kFaultHead = 0x30, kFaultTail = 0x34, kCommandControl = 0x48, kFaultControl = 0x4C, kPageRequestControl = 0x50;
constexpr uint32_t kBigEndian = 1u << 0, kNarrowGuests = 1u << 2;
constexpr uint32_t kQueueOn = 1u << 0, kQueueRuns = 1u << 16, kQueueBusy = 1u << 17;
constexpr uint32_t kQueueMarks = 0xF00;                         // what went wrong, cleared by writing ones
constexpr uint32_t kCommandErrors = 0x700, kMemoryFault = 1u << 8, kFaultOverflow = 1u << 9;
constexpr uint32_t kDirectoryBusy = 1u << 4, kDirectoryMode = 0xF, kPassEverything = 1;

// Commands (chapter 4.1).
constexpr uint64_t kForgetFirst = 1, kForgetSecond = 1 | 1u << 7, kForgetOneAddress = 1u << 10, kForgetOneSpace = uint64_t{1} << 32, kForgetOneMachine = uint64_t{1} << 33;
constexpr uint32_t kSpaceShift = 12, kMachineShift = 44;
constexpr uint64_t kFence = 2 | 1u << 12 | 1u << 13;            // with reads and writes of devices that are under way
constexpr uint64_t kForgetDirectory = 3;

// Fault records (4.2): the kinds of requests that were writes; causes below this one are refused translations.
constexpr uint32_t kWriteUntranslated = 3, kWriteTranslated = 7, kFirstOtherCause = 256;

uint64_t address_of(ArrayView<uint64_t> memory) { return reinterpret_cast<uint64_t>(memory.data()); }   // (memory is identity mapped)
uint64_t page_field(uint64_t address) { return (address >> 12) << 10; }
}  // namespace

RiscvIommuUnit::Capabilities RiscvIommuUnit::capabilities(const MmioRegion& registers) {
  const uint64_t c = registers.read64(kCapabilities);
  Capabilities out;
  out.usable = ((c >> 4) & 0xF) == 1;
  out.first39 = (c >> 9) & 1;
  out.first48 = (c >> 10) & 1;
  out.second39 = (c >> 17) & 1;
  out.second48 = (c >> 18) & 1;
  out.long_contexts = (c >> 22) & 1;
  out.physical_bits = (c >> 32) & 0x3F;
  return out;
}

bool RiscvIommuUnit::fail() {
  broken_ = true;
  return false;
}

bool RiscvIommuUnit::switch_queue(uint64_t control, bool on) {
  if (!registers_.wait32(control, kQueueBusy, 0, kAttempts)) [[unlikely]] return fail();
  registers_.write32(control, kQueueMarks | (on ? kQueueOn : 0));
  return registers_.wait32(control, kQueueBusy | kQueueRuns, on ? kQueueRuns : 0, kAttempts) || fail();
}

bool RiscvIommuUnit::start(uint64_t, allocators::IAllocator& allocator) {
  allocator_ = &allocator;
  commands_ = allocate_view<uint64_t>(allocator, uint64_t{kCommandWords} << kCommandBits, kQueueAlignment);
  faults_ = allocate_view<uint64_t>(allocator, uint64_t{kFaultWords} << kFaultBits, kQueueAlignment);
  if (commands_.empty() || faults_.empty()) [[unlikely]] return false;
  commands_.fill(0);
  faults_.fill(0);

  // Requests pass, and the queues of the firmware are off: only then may the rest be written.
  if (turn_off_dma_remapping(DmaRemappingUnit::Kind::RiscV, registers_) == DmaRemappingOutcome::Stuck) [[unlikely]] return fail();
  constexpr uint64_t kQueues[] = {kCommandControl, kFaultControl, kPageRequestControl};
  for (const uint64_t control : kQueues)
    if ((registers_.read32(control) & (kQueueOn | kQueueRuns | kQueueBusy)) && !switch_queue(control, false)) [[unlikely]] return false;
  const uint32_t features = registers_.read32(kFeatures);
  if (features & (kBigEndian | kNarrowGuests)) {
    registers_.write32(kFeatures, features & ~(kBigEndian | kNarrowGuests));
    if (registers_.read32(kFeatures) & (kBigEndian | kNarrowGuests)) [[unlikely]] {
      unsupported_ = true;                                      // (its tables are big-endian for good)
      return false;
    }
  }
  iommu_barrier();
  registers_.write64(kCommandQueue, page_field(address_of(commands_)) | (kCommandBits - 1));
  registers_.write32(kCommandTail, 0);
  tail_ = 0;
  registers_.write64(kFaultQueue, page_field(address_of(faults_)) | (kFaultBits - 1));
  registers_.write32(kFaultHead, 0);
  if (!switch_queue(kCommandControl, true) || !switch_queue(kFaultControl, true)) [[unlikely]] return false;
  command(kForgetDirectory, 0);
  flush_all_pages();
  return wait() && use_directory();
}

// A unit may support any of the directory's shapes; one it does not know leaves another mode in the register.
bool RiscvIommuUnit::use_directory() {
  constexpr uint32_t kShapes[] = {2, 3, 1};
  for (const uint32_t levels : kShapes) {
    const uint64_t root = directory_.root(levels);
    if (root == 0) continue;
    const uint32_t mode = levels + 1;
    registers_.write64(kDirectory, page_field(root) | mode);
    if (!registers_.wait32(kDirectory, kDirectoryBusy, 0, kAttempts)) [[unlikely]] return fail();
    if ((registers_.read32(kDirectory) & kDirectoryMode) == mode) {
      command(kForgetDirectory, 0);
      flush_all_pages();
      return wait();
    }
    registers_.write64(kDirectory, kPassEverything);
    if (!registers_.wait32(kDirectory, kDirectoryBusy | kDirectoryMode, kPassEverything, kAttempts)) [[unlikely]] return fail();
  }
  unsupported_ = true;
  return false;
}

void RiscvIommuUnit::stop() {
  if (!allocator_) return;
  // (A unit that does not let go keeps its memory: it might still write there.)
  if (turn_off_dma_remapping(DmaRemappingUnit::Kind::RiscV, registers_) == DmaRemappingOutcome::Stuck) [[unlikely]] return;
  if (!switch_queue(kCommandControl, false) || !switch_queue(kFaultControl, false)) [[unlikely]] return;
  release_view(*allocator_, commands_);
  release_view(*allocator_, faults_);
  allocator_ = nullptr;
}

// (There is always room: the queue is empty when a round of commands starts, and a round is shorter than the queue.)
void RiscvIommuUnit::command(uint64_t low, uint64_t high) {
  const ArrayView<uint64_t> slot = commands_.subview(uint64_t{tail_} * kCommandWords, kCommandWords);
  slot[0] = low;
  slot[1] = high;
  tail_ = (tail_ + 1) & ((1u << kCommandBits) - 1);
}

// The unit goes past a fence when everything before it has taken effect, for requests under way too.
bool RiscvIommuUnit::wait() {
  if (broken_) [[unlikely]] return false;
  command(kFence, 0);
  iommu_barrier();
  registers_.write32(kCommandTail, tail_);
  for (uint32_t i = 0; registers_.read32(kCommandHead) != tail_; ++i) {
    if (i == kAttempts || (registers_.read32(kCommandControl) & kCommandErrors)) [[unlikely]] return fail();
  }
  iommu_barrier();
  return true;
}

void RiscvIommuUnit::flush_all_pages() { command(second_stage() ? kForgetSecond : kForgetFirst, 0); }

bool RiscvIommuUnit::flush_requester(uint32_t) {
  if (broken_) [[unlikely]] return false;
  // (All devices: the command for one of them leaves the upper levels of the directory, and the device's leaf may be a new one.)
  command(kForgetDirectory, 0);
  flush_all_pages();
  return wait();
}

bool RiscvIommuUnit::flush_pages(uint16_t domain, uint64_t base, uint64_t bytes) {
  if (broken_) [[unlikely]] return false;
  const uint64_t what = second_stage() ? kForgetSecond | kForgetOneMachine | uint64_t{domain} << kMachineShift
                                       : kForgetFirst | kForgetOneSpace | uint64_t{domain} << kSpaceShift;
  const uint64_t pages = (bytes + 4095) / 4096;
  if (pages > kMostPageCommands) {
    command(what, 0);
    return wait();
  }
  for (uint64_t page = 0; page < pages; ++page) command(what | kForgetOneAddress, page_field(base + page * 4096));
  return wait();
}

bool RiscvIommuUnit::next_fault(IommuFault* fault, bool* lost) {
  if (!allocator_ || faults_.empty()) return false;
  const uint32_t state = registers_.read32(kFaultControl);
  if (state & (kFaultOverflow | kMemoryFault)) [[unlikely]] {
    *lost = true;
    registers_.write32(kFaultControl, kQueueOn | (state & kQueueMarks));
  }
  const uint32_t head = registers_.read32(kFaultHead);
  if (registers_.read32(kFaultTail) == head) return false;
  iommu_barrier();
  const ArrayView<uint64_t> record = faults_.subview(uint64_t{head & ((1u << kFaultBits) - 1)} * kFaultWords, kFaultWords);
  const uint64_t what = __atomic_load_n(&record[0], __ATOMIC_ACQUIRE);
  const uint32_t kind = (what >> 34) & 0x3F;
  *fault = IommuFault{};
  fault->stream = static_cast<uint32_t>(what >> 40);
  fault->reason = what & 0xFFF;
  fault->request = fault->reason < kFirstOtherCause;
  fault->write = kind == kWriteUntranslated || kind == kWriteTranslated;
  fault->address = __atomic_load_n(&record[2], __ATOMIC_RELAXED);
  registers_.write32(kFaultHead, (head + 1) & ((1u << kFaultBits) - 1));
  return true;
}

}  // namespace hardware
