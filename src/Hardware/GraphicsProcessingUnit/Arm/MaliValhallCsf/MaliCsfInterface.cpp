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

#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf/MaliCsfInterface.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf/MaliCsfRegisters.hpp"

namespace hardware::mali_csf {

// --- The window.

namespace {
// The aligned word of `bytes` (4 or 8) bytes at the start of `word`, a view of the section's buffer, which is page aligned: the offset was checked to
// be a multiple of the width, so the pointer is aligned. The window's only cast.
template <class T>
T* word_pointer(ByteView word) { return reinterpret_cast<T*>(word.data()); }
}  // namespace

uint64_t MaliCsfInterfaceWindow::read(uint64_t offset, uint8_t bytes) {
  if ((bytes != 4 && bytes != 8) || (offset & (bytes - 1)) != 0) [[unlikely]]
    return bytes >= 8 ? ~uint64_t{0} : (uint64_t{1} << (8 * bytes)) - 1;   // (all-ones in the width asked for)
  const ByteView word = memory_.subview(offset, bytes);   // (outside: stops the OS)
  driver::dma_invalidate(word);
  if (bytes == 4) return __atomic_load_n(word_pointer<uint32_t>(word), __ATOMIC_ACQUIRE);
  return __atomic_load_n(word_pointer<uint64_t>(word), __ATOMIC_ACQUIRE);
}

void MaliCsfInterfaceWindow::write(uint64_t offset, uint8_t bytes, uint64_t value) {
  if ((bytes != 4 && bytes != 8) || (offset & (bytes - 1)) != 0) [[unlikely]] return;
  const ByteView word = memory_.subview(offset, bytes);
  if (bytes == 4) __atomic_store_n(word_pointer<uint32_t>(word), static_cast<uint32_t>(value), __ATOMIC_RELEASE);
  else __atomic_store_n(word_pointer<uint64_t>(word), value, __ATOMIC_RELEASE);
  driver::dma_clean(word);
}

// --- The layout.

const char* interface_error_name(InterfaceError error) {
  switch (error) {
    case InterfaceError::None: return "none";
    case InterfaceError::NoVersion: return "interface version 0 (the firmware did not boot)";
    case InterfaceError::BlockOutside: return "an interface block outside the shared section";
    case InterfaceError::BadGroupCount: return "group_num outside 3..31";
    case InterfaceError::BadStreamCount: return "stream_num outside 8..32";
    case InterfaceError::GroupMismatch: return "CSG control blocks differ";
    case InterfaceError::StreamMismatch: return "CS control blocks differ";
  }
  return "unknown interface error";
}

namespace {

// A block at MCU VA `va` with `bytes` of room inside the section [section_va, section_va + length): its offset in the window. 4-byte alignment is
// required too (every field is a 32-bit word).
bool block_offset(uint32_t va, uint32_t bytes, uint32_t section_va, uint64_t length, uint32_t* offset) {
  if (va < section_va || (va & 3) != 0) return false;
  const uint64_t at = uint64_t{va} - section_va;
  if (at > length || bytes > length - at) return false;
  *offset = static_cast<uint32_t>(at);
  return true;
}

// A control block at window offset `at` (64-bit: the strides come from the firmware) with `bytes` of room.
bool control_inside(uint64_t at, uint32_t bytes, uint64_t length) { return at <= length && bytes <= length - at; }

}  // namespace

InterfaceError parse_interface(driver::IRegisterSpace& window, uint32_t section_va, InterfaceLayout* out) {
  namespace gc = reg::glb_control;
  namespace cc = reg::csg_control;
  namespace sc = reg::cs_control;
  const uint64_t length = window.length();
  *out = InterfaceLayout{};
  if (!control_inside(0, kGlbControlBytes, length)) [[unlikely]] return InterfaceError::BlockOutside;
  InterfaceLayout& l = *out;
  l.version = window.read32(gc::kVersion);
  if (l.version == 0) [[unlikely]] return InterfaceError::NoVersion;
  l.features = window.read32(gc::kFeatures);
  l.group_num = window.read32(gc::kGroupNum);
  l.group_stride = window.read32(gc::kGroupStride);
  l.perfcnt_size = window.read32(gc::kPerfcntSize);
  l.instr_features = interface_at_least(l.version, 1, 1) ? window.read32(gc::kInstrFeatures) : 0;   // (valid from 1.1.0 on, 8.5)
  l.prfcnt_features = window.read32(gc::kPrfcntFeatures);
  if (!block_offset(window.read32(gc::kInputVa), kGlbInputBytes, section_va, length, &l.glb_input) ||
      !block_offset(window.read32(gc::kOutputVa), kGlbOutputBytes, section_va, length, &l.glb_output)) [[unlikely]]
    return InterfaceError::BlockOutside;
  if (l.group_num < kMinCsgSlots || l.group_num > kMaxCsgSlots) [[unlikely]] return InterfaceError::BadGroupCount;
  for (uint32_t i = 0; i < l.group_num; ++i) {
    const uint64_t at = reg::kCsgControlBase + uint64_t{i} * l.group_stride;
    if (!control_inside(at, kCsgControlBytes, length)) [[unlikely]] return InterfaceError::BlockOutside;
    CsgInterface& g = l.groups[i];
    g.features = window.read32(at + cc::kFeatures);
    g.suspend_size = window.read32(at + cc::kSuspendSize);
    g.protm_suspend_size = window.read32(at + cc::kProtmSuspendSize);
    g.stream_num = window.read32(at + cc::kStreamNum);
    g.stream_stride = window.read32(at + cc::kStreamStride);
    if (!block_offset(window.read32(at + cc::kInputVa), kCsgInputBytes, section_va, length, &g.input) ||
        !block_offset(window.read32(at + cc::kOutputVa), kCsgOutputBytes, section_va, length, &g.output)) [[unlikely]]
      return InterfaceError::BlockOutside;
    if (g.stream_num < kMinCsSlots || g.stream_num > kMaxCsSlots) [[unlikely]] return InterfaceError::BadStreamCount;
    const CsgInterface& first = l.groups[0];
    if (g.features != first.features || g.suspend_size != first.suspend_size || g.protm_suspend_size != first.protm_suspend_size ||
        g.stream_num != first.stream_num) [[unlikely]]
      return InterfaceError::GroupMismatch;
    for (uint32_t j = 0; j < g.stream_num; ++j) {
      const uint64_t cs = at + reg::kCsControlOffset + uint64_t{j} * g.stream_stride;
      if (!control_inside(cs, kCsControlBytes, length)) [[unlikely]] return InterfaceError::BlockOutside;
      CsInterface& s = g.streams[j];
      s.features = window.read32(cs + sc::kFeatures);
      if (!block_offset(window.read32(cs + sc::kInputVa), kCsInputBytes, section_va, length, &s.input) ||
          !block_offset(window.read32(cs + sc::kOutputVa), kCsOutputBytes, section_va, length, &s.output)) [[unlikely]]
        return InterfaceError::BlockOutside;
      if (s.features != l.groups[0].streams[0].features) [[unlikely]] return InterfaceError::StreamMismatch;
    }
  }
  return InterfaceError::None;
}

// --- Requests.

void request_toggle(driver::IRegisterSpace& window, uint32_t req, uint32_t ack, uint32_t mask) {
  const uint32_t a = window.read32(ack), r = window.read32(req);
  window.write32(req, ((a ^ mask) & mask) | (r & ~mask));
}

void request_config(driver::IRegisterSpace& window, uint32_t req, uint32_t mask, uint32_t value) {
  const uint32_t r = window.read32(req);
  window.write32(req, (r & ~mask) | (value & mask));
}

void acknowledge(driver::IRegisterSpace& window, uint32_t req, uint32_t ack, uint32_t mask) {
  const uint32_t a = window.read32(ack), r = window.read32(req);
  window.write32(req, (r & ~mask) | (a & mask));
}

uint32_t pending_bits(driver::IRegisterSpace& window, uint32_t req, uint32_t ack, uint32_t mask) {
  return (window.read32(req) ^ window.read32(ack)) & mask;
}

Status wait_ack(driver::IRegisterSpace& window, uint32_t req, uint32_t ack, uint32_t mask, driver::ITimeSource& time, uint64_t timeout_us,
                WaitHook hook) {
  const uint64_t start = time.now_us();
  for (;;) {
    hook();
    const uint32_t a = window.read32(ack);
    if (a == 0xFFFFFFFFu && window.read32(req) == 0xFFFFFFFFu) [[unlikely]] return Status::NotResponding;
    if (((a ^ window.read32(req)) & mask) == 0) return Status::Ok;
    const uint64_t waited = time.now_us() - start;
    if (waited >= timeout_us) break;
    time.delay_us(waited < kAckSpinUs ? kAckSpinPollUs : kAckPollUs);
  }
  hook();
  // (one more look after the time ran out, as poll() does: a thread preempted for the whole wait still sees an ack that came)
  if (((window.read32(ack) ^ window.read32(req)) & mask) == 0) return Status::Ok;
  return Status::Timeout;
}

}  // namespace hardware::mali_csf
