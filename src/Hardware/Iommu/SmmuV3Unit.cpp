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
constexpr uint32_t kMostCommandBits = 8, kMostEventBits = 7;    // a page each
constexpr uint32_t kCommandWords = 2, kEventWords = 4;
constexpr uint64_t kQueueAlignment = 4096;
constexpr uint64_t kMostPageCommands = 64;                      // beyond that, the whole domain is cheaper

// Registers (chapter 6.3).
constexpr uint64_t kId0 = 0x00, kId1 = 0x04, kId5 = 0x14, kControl0 = 0x20, kControl0Done = 0x24, kControl1 = 0x28, kControl2 = 0x2C, kInterrupts = 0x50,
                   kInterruptsDone = 0x54, kErrors = 0x60, kErrorsSeen = 0x64, kTable = 0x80, kTableShape = 0x88, kCommandQueue = 0x90, kCommandTail = 0x98,
                   kCommandHead = 0x9C, kEventQueue = 0xA0;
constexpr uint64_t kEventTail = 0xA8, kEventHead = 0xAC;        // from event_registers()
constexpr uint32_t kTranslate = 1u << 0, kEventsOn = 1u << 2, kCommandsOn = 1u << 3, kCheckTranslated = 1u << 4, kAllControls = 0x1F;
constexpr uint32_t kCached = 3u << 10 | 1u << 8 | 1u << 6 | 3u << 4 | 1u << 2 | 1u << 0;   // tables and queues: inner shareable, write-back
constexpr uint32_t kNoteUnknownStreams = 1u << 1, kPrivateTranslations = 1u << 2;
constexpr uint64_t kAllocateHint = uint64_t{1} << 62;
constexpr uint32_t kShapeTwoLevels = 1u << 16;
constexpr uint32_t kErrorCommand = 1u << 0, kErrorEvents = 1u << 2, kErrorServiceFailure = 1u << 8, kKnownErrors = 0x1FD;
constexpr uint32_t kOverflow = 1u << 31;

// Commands (chapter 4).
constexpr uint64_t kForgetStream = 0x03, kForgetAllStreams = 0x04, kForgetSpace = 0x11, kForgetSpacePage = 0x12, kForgetHypervisor = 0x20, kForgetMachine = 0x28,
                   kForgetMachinePage = 0x2A, kForgetEverything = 0x30, kResume = 0x44, kSync = 0x46;
constexpr uint64_t kEveryStream = 31, kResumeAbort = uint64_t{2} << 12;

// Events (7.3): the refused translations.
constexpr uint8_t kFirstRefusal = 0x10, kLastRefusal = 0x13;

uint64_t address_of(ArrayView<uint64_t> memory) { return reinterpret_cast<uint64_t>(memory.data()); }   // (memory is identity mapped)
uint32_t smaller(uint32_t a, uint32_t b) { return a < b ? a : b; }
}  // namespace

SmmuV3Unit::Capabilities SmmuV3Unit::capabilities(const DmaRemappingUnit& unit, const MmioRegion& registers) {
  const uint32_t id0 = registers.read32(kId0), id1 = registers.read32(kId1), id5 = registers.read32(kId5);
  constexpr uint8_t kPhysicalBits[8] = {32, 36, 40, 42, 44, 48, 48, 48};   // (52 bits need larger pages or entries than are used here)
  Capabilities out;
  const bool tables64 = (id0 >> 3) & 1, big_endian_only = ((id0 >> 21) & 3) == 3, fixed = (id1 >> 29) & 3, small_pages = (id5 >> 4) & 1;
  out.stage1 = (id0 >> 1) & 1;
  out.stage2 = id0 & 1;
  out.usable = tables64 && !big_endian_only && !fixed && small_pages && (out.stage1 || out.stage2);
  out.coherent = ((id0 >> 4) & 1) || (unit.flags & DmaRemappingUnit::kCoherentWalks);
  out.two_levels = ((id0 >> 27) & 3) == 1;
  out.id_bits = static_cast<uint8_t>(smaller(id1 & 0x3F, 32));
  out.physical_bits = kPhysicalBits[id5 & 7];
  const uint32_t stalls = (id0 >> 24) & 3;
  out.stalls = stalls == 0 ? IommuStreamFormat::Stalls::Optional : stalls == 2 ? IommuStreamFormat::Stalls::Always : IommuStreamFormat::Stalls::Never;
  return out;
}

bool SmmuV3Unit::fail() {
  broken_ = true;
  return false;
}

bool SmmuV3Unit::set_control(uint32_t value) {
  iommu_barrier();
  registers_.write32(kControl0, value);
  return registers_.wait32(kControl0Done, kAllControls, value, kAttempts) || fail();
}

bool SmmuV3Unit::start(uint64_t stream_table, allocators::IAllocator& allocator) {
  allocator_ = &allocator;
  const bool coherent = streams_.format().pages.coherent;
  const uint32_t id0 = registers_.read32(kId0), id1 = registers_.read32(kId1);
  command_bits_ = smaller((id1 >> 21) & 31, kMostCommandBits);
  event_bits_ = smaller((id1 >> 16) & 31, kMostEventBits);
  if (command_bits_ < 1) [[unlikely]] return false;             // (no room for a command and the wait behind it)
  commands_ = allocate_view<uint64_t>(allocator, uint64_t{kCommandWords} << command_bits_, kQueueAlignment);
  events_ = allocate_view<uint64_t>(allocator, uint64_t{kEventWords} << event_bits_, kQueueAlignment);
  if (commands_.empty() || events_.empty()) [[unlikely]] return false;
  commands_.fill(0);
  events_.fill(0);
  iommu_publish(commands_.data(), commands_.size() * 8, coherent);
  iommu_publish(events_.data(), events_.size() * 8, coherent);

  // Off, with requests passing, and the queues of the firmware off as well: only then may the rest be written.
  if (turn_off_dma_remapping(DmaRemappingUnit::Kind::SmmuV3, registers_) == DmaRemappingOutcome::Stuck) [[unlikely]] return fail();
  if (!set_control(0)) [[unlikely]] return false;
  registers_.write32(kInterrupts, 0);
  if (!registers_.wait32(kInterruptsDone, 7, 0, kAttempts)) [[unlikely]] return fail();
  registers_.write32(kControl1, coherent ? kCached : 0);
  registers_.write32(kControl2, kNoteUnknownStreams | kPrivateTranslations);
  registers_.write32(kErrorsSeen, registers_.read32(kErrors));  // (an error stands while the two differ)
  registers_.write64(kTable, stream_table | kAllocateHint);
  const uint32_t bits = streams_.id_bits();
  registers_.write32(kTableShape, streams_.two_levels() ? kShapeTwoLevels | IommuStreamTable::kArmLeafBits << 6 | bits : bits);

  registers_.write64(kCommandQueue, address_of(commands_) | kAllocateHint | command_bits_);
  registers_.write32(kCommandTail, 0);
  registers_.write32(kCommandHead, 0);
  tail_ = head_ = 0;
  if (!set_control(kCommandsOn)) [[unlikely]] return false;
  command(kForgetAllStreams, kEveryStream);
  if (!wait()) [[unlikely]] return false;
  if ((id0 >> 9) & 1) {
    command(kForgetHypervisor, 0);
    if (!wait()) [[unlikely]] return false;
  }
  command(kForgetEverything, 0);
  if (!wait()) [[unlikely]] return false;

  registers_.write64(kEventQueue, address_of(events_) | kAllocateHint | event_bits_);
  registers_.write32(event_registers() + kEventTail, 0);
  registers_.write32(event_registers() + kEventHead, 0);
  // A device that says its address is translated already would be believed without the check.
  const uint32_t control = kCommandsOn | kEventsOn | ((id0 >> 10) & 1 ? kCheckTranslated : 0);
  return set_control(control) && set_control(control | kTranslate);
}

void SmmuV3Unit::stop() {
  if (!allocator_) return;
  // (A unit that does not let go keeps its memory: it might still write there.)
  if (turn_off_dma_remapping(DmaRemappingUnit::Kind::SmmuV3, registers_) == DmaRemappingOutcome::Stuck || !set_control(0)) [[unlikely]] return;
  release_view(*allocator_, commands_);
  release_view(*allocator_, events_);
  allocator_ = nullptr;
}

// (There is always room: the queue is empty when a round of commands starts, and a round is shorter than the queue.)
void SmmuV3Unit::command(uint64_t low, uint64_t high) {
  const uint32_t index = tail_ & ((1u << command_bits_) - 1);
  const ArrayView<uint64_t> slot = commands_.subview(uint64_t{index} * kCommandWords, kCommandWords);
  slot[0] = low;
  slot[1] = high;
  iommu_publish(slot.data(), kCommandWords * 8, streams_.format().pages.coherent);
  tail_ = (tail_ + 1) & ((2u << command_bits_) - 1);
}

// The unit is done with a "sync" when everything before it has taken effect, for requests under way too.
bool SmmuV3Unit::wait() {
  if (broken_) [[unlikely]] return false;
  command(kSync, 0);
  registers_.write32(kCommandTail, tail_);
  const uint32_t mask = (2u << command_bits_) - 1;
  for (uint32_t i = 0; (registers_.read32(kCommandHead) & mask) != tail_; ++i) {
    if (i == kAttempts || ((registers_.read32(kErrors) ^ registers_.read32(kErrorsSeen)) & (kErrorCommand | kErrorServiceFailure))) [[unlikely]] return fail();
  }
  iommu_barrier();
  return true;
}

bool SmmuV3Unit::flush_requester(uint32_t stream) {
  if (broken_) [[unlikely]] return false;
  command(kForgetStream | uint64_t{stream} << 32, 0);           // (with the first level: the stream's leaf may be a new one)
  return wait();
}

bool SmmuV3Unit::flush_pages(uint16_t domain, uint64_t base, uint64_t bytes) {
  if (broken_) [[unlikely]] return false;
  const bool stage1 = streams_.format().pages.entries == IommuPageFormat::Entries::ArmStage1;
  const uint64_t tag = stage1 ? uint64_t{domain} << 48 : uint64_t{domain} << 32;
  const uint64_t pages = (bytes + 4095) / 4096, room = (uint64_t{1} << command_bits_) - 1;
  if (pages > kMostPageCommands || pages > room) {
    command((stage1 ? kForgetSpace : kForgetMachine) | tag, 0);
    return wait();
  }
  for (uint64_t page = 0; page < pages; ++page) command((stage1 ? kForgetSpacePage : kForgetMachinePage) | tag, base + page * 4096);
  return wait();
}

bool SmmuV3Unit::next_fault(IommuFault* fault, bool* lost) {
  if (!allocator_ || events_.empty()) return false;
  const uint32_t errors = (registers_.read32(kErrors) ^ registers_.read32(kErrorsSeen)) & kKnownErrors;
  if (errors && !broken_) [[unlikely]] {
    // Said once each. After a command error, or a failure of the whole unit, nothing it does can be relied on.
    if (errors & (kErrorCommand | kErrorServiceFailure)) (void)fail();
    if (errors & kErrorEvents) *lost = true;
    registers_.write32(kErrorsSeen, registers_.read32(kErrorsSeen) ^ errors);
    *fault = IommuFault{};
    fault->request = false;
    fault->pci = false;
    fault->reason = static_cast<uint16_t>(kGlobalError + __builtin_ctz(errors));
    return true;
  }
  const uint32_t tail = registers_.read32(event_registers() + kEventTail), mask = (2u << event_bits_) - 1;
  if ((tail ^ head_) & kOverflow) [[unlikely]] {
    *lost = true;
    head_ ^= kOverflow;                                        // (writing the bit back as it is says that it was seen)
    registers_.write32(event_registers() + kEventHead, head_);
  }
  if (((tail ^ head_) & mask) == 0) return false;
  iommu_barrier();
  const ArrayView<uint64_t> entry = events_.subview(uint64_t{head_ & (mask >> 1)} * kEventWords, kEventWords);
  iommu_publish(entry.data(), kEventWords * 8, streams_.format().pages.coherent);   // (drops what the CPU's cache has of it)
  const uint64_t w0 = __atomic_load_n(&entry[0], __ATOMIC_ACQUIRE), w1 = __atomic_load_n(&entry[1], __ATOMIC_RELAXED), w2 = __atomic_load_n(&entry[2], __ATOMIC_RELAXED);
  *fault = IommuFault{};
  fault->stream = static_cast<uint32_t>(w0 >> 32);
  fault->reason = static_cast<uint8_t>(w0);
  fault->request = fault->reason >= kFirstRefusal && fault->reason <= kLastRefusal;
  fault->write = fault->request && !((w1 >> 35) & 1);
  fault->address = fault->request ? w2 : 0;
  head_ = (head_ & kOverflow) | ((head_ + 1) & mask);
  registers_.write32(event_registers() + kEventHead, head_);
  if (fault->request && ((w1 >> 31) & 1) && !broken_) {        // a unit that holds every refused request until it is told: an error for the device
    command(kResume | kResumeAbort | uint64_t{fault->stream} << 32, w1 & 0xFFFF);
    (void)wait();
  }
  return true;
}

}  // namespace hardware
