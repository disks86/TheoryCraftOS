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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4Engine.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4Registers.hpp"

namespace hardware::intel_gen4 {

namespace {
constexpr uint32_t kPage = 4096;
constexpr uint64_t k64G = uint64_t{1} << 36;
constexpr uint32_t kAllOnes = 0xFFFFFFFFu;
}  // namespace

IntelGen4Engine::IntelGen4Engine(IntelGen4Mmio& mmio, Group group, Engine engine) : mmio_(mmio), group_(group), engine_(engine) {
  present_ = engine_base(group, engine, &base_);
}

MemStatus IntelGen4Engine::fail(uint8_t step, MemStatus status) {
  diagnosis_.failed_step = step;
  diagnosis_.ctl = mmio_.read32(base_ + reg::kRingCtl);
  diagnosis_.head = mmio_.read32(base_ + reg::kRingHead);
  diagnosis_.tail = mmio_.read32(base_ + reg::kRingTail);
  diagnosis_.start = mmio_.read32(base_ + reg::kRingStart);
  return status;
}

MemStatus IntelGen4Engine::clear_once(bool* cleared) {
  const uint32_t tail = mmio_.read32(base_ + reg::kRingTail);
  if (tail == kAllOnes) [[unlikely]] return MemStatus::Dead;
  mmio_.write32(base_ + reg::kRingHead, tail & reg::kTailMask);
  mmio_.posting_read(base_ + reg::kRingHead);
  mmio_.write32(base_ + reg::kRingCtl, 0);
  mmio_.posting_read(base_ + reg::kRingCtl);
  mmio_.write32(base_ + reg::kRingHead, 0);
  mmio_.write32(base_ + reg::kRingTail, 0);
  const uint32_t head = mmio_.read32(base_ + reg::kRingHead);
  if (head == kAllOnes) [[unlikely]] return MemStatus::Dead;
  *cleared = (head & reg::kHeadMask) == 0;
  return MemStatus::Ok;
}

MemStatus IntelGen4Engine::clear(bool reset_path) {
  if (!present_) [[unlikely]] return MemStatus::Unsupported;
  bool cleared = false;
  if (MemStatus st = clear_once(&cleared); st != MemStatus::Ok) [[unlikely]] return fail(1, st);
  if (cleared) return MemStatus::Ok;
  if (!reset_path) [[unlikely]] return fail(1, MemStatus::Timeout);
  driver::ITimeSource& time = mmio_.time();
  const uint64_t deadline = time.now_us() + kClearRetryUs;
  while (time.now_us() < deadline) {
    time.delay_us(kPollUs);
    if (MemStatus st = clear_once(&cleared); st != MemStatus::Ok) [[unlikely]] return fail(1, st);
    if (cleared) return MemStatus::Ok;
  }
  return fail(1, MemStatus::Timeout);
}

MemStatus IntelGen4Engine::start(const EngineStart& s) {
  diagnosis_ = {};
  if (!present_) [[unlikely]] return MemStatus::Unsupported;
  const uint32_t pages = s.ring_bytes / kPage;
  if (s.ring_bytes < kPage || s.ring_bytes > (2u << 20) || (s.ring_bytes % kPage) != 0 || (pages & (pages - 1)) != 0) [[unlikely]]
    return MemStatus::BadArgument;
  if (s.ring_ggtt == 0 || (s.ring_ggtt % kPage) != 0) [[unlikely]] return MemStatus::BadArgument;
  if (s.head >= s.ring_bytes || (s.head & 7u) != 0 || s.tail >= s.ring_bytes || (s.tail & 7u) != 0) [[unlikely]] return MemStatus::BadArgument;
  if ((s.status_page % kPage) != 0 || s.status_page == 0) [[unlikely]] return MemStatus::BadArgument;
  const bool physical = is_gen4(group_);
  uint32_t page_value = 0;
  if (physical) {
    if (s.status_page >= k64G) [[unlikely]] return MemStatus::BadArgument;
    page_value = static_cast<uint32_t>(s.status_page) | static_cast<uint32_t>((s.status_page >> 28) & 0xF0u);
  } else {
    if (s.status_page > 0xFFFFF000u) [[unlikely]] return MemStatus::BadArgument;
    page_value = static_cast<uint32_t>(s.status_page);
  }

  // 1.
  if (MemStatus st = clear(s.reset_path); st != MemStatus::Ok) [[unlikely]] return st;
  // 2.
  if (physical) {
    mmio_.write32(reg::kRenderHwsPga, page_value);
  } else {
    mmio_.write32(base_ + reg::kRingHwsPga, page_value);
    if (mmio_.read32(base_ + reg::kRingHwsPga) == kAllOnes) [[unlikely]] return fail(2, MemStatus::Dead);
  }
  // 3.
  if (engine_ == Engine::Render) mmio_.write32(reg::kRenderHwstam, kRenderHwstam);
  // 4.
  mmio_.posting_read(base_ + reg::kRingHead);
  // 5.
  mmio_.write32(base_ + reg::kRingStart, s.ring_ggtt);
  // 6.
  driver::ITimeSource& time = mmio_.time();
  bool head_set = false;
  const uint64_t head_deadline = time.now_us() + kHeadRetryUs;
  for (;;) {
    mmio_.write32(base_ + reg::kRingHead, s.head);
    const uint32_t head = mmio_.read32(base_ + reg::kRingHead);
    if (head == kAllOnes) [[unlikely]] return fail(6, MemStatus::Dead);
    if ((head & reg::kHeadMask) == s.head) {
      head_set = true;
      break;
    }
    if (time.now_us() >= head_deadline) break;
    time.delay_us(kPollUs);
  }
  if (!head_set) [[unlikely]] return fail(6, MemStatus::Timeout);
  // 7.
  mmio_.write32(base_ + reg::kRingTail, s.head);
  const uint32_t head_now = mmio_.read32(base_ + reg::kRingHead) & reg::kHeadMask;
  const uint32_t tail_now = mmio_.read32(base_ + reg::kRingTail) & reg::kTailMask;
  if (head_now != tail_now) [[unlikely]] return fail(7, MemStatus::Invalid);
  // 8.
  mmio_.write32(base_ + reg::kRingCtl, (s.ring_bytes - kPage) | reg::kCtlValid);
  uint32_t ctl = 0;
  const bool valid = driver::IRegisterSpace::poll(time, kValidTimeoutUs, kPollUs, [&] {
    ctl = mmio_.read32(base_ + reg::kRingCtl);
    return ctl != kAllOnes && (ctl & reg::kCtlValid) != 0;
  });
  if (ctl == kAllOnes) [[unlikely]] return fail(8, MemStatus::Dead);
  if (!valid) [[unlikely]] return fail(8, MemStatus::Timeout);
  // 9.
  mmio_.masked_clear(base_ + reg::kRingMiMode, reg::kMiModeStopRing);
  mmio_.posting_read(base_ + reg::kRingMiMode);
  // 10.
  if (s.tail != s.head) return write_tail(s.tail);
  return MemStatus::Ok;
}

MemStatus IntelGen4Engine::stop(bool reset_path, bool* idle_timeout) {
  if (!present_) [[unlikely]] return MemStatus::Unsupported;
  if (idle_timeout) *idle_timeout = false;
  mmio_.masked_set(base_ + reg::kRingMiMode, reg::kMiModeStopRing);
  driver::ITimeSource& time = mmio_.time();
  uint32_t mode = 0;
  auto idle = [&] {
    mode = mmio_.read32(base_ + reg::kRingMiMode);
    return mode == kAllOnes || (mode & reg::kMiModeIdle) != 0;
  };
  bool done = driver::IRegisterSpace::poll(time, kIdleBusyUs, kPollUs, idle);
  if (!done) done = driver::IRegisterSpace::poll(time, kIdleSleepUs, kIdleBusyUs, idle);
  if (mode == kAllOnes) [[unlikely]] return MemStatus::Dead;
  mmio_.posting_read(base_ + reg::kRingMiMode);   // so that outstanding GPU writes land
  if (!done) {
    // Not an error on an empty ring (the idle bit sometimes stays clear there); a hung ring never idles: go on.
    const uint32_t head = mmio_.read32(base_ + reg::kRingHead) & reg::kHeadMask;
    const uint32_t tail = mmio_.read32(base_ + reg::kRingTail) & reg::kTailMask;
    if (head != tail && idle_timeout) *idle_timeout = true;
  }
  return clear(reset_path);
}

MemStatus IntelGen4Engine::write_tail(uint32_t tail) {
  if (!present_) [[unlikely]] return MemStatus::Unsupported;
  if ((tail & 7u) != 0 || (tail & ~reg::kTailMask) != 0) [[unlikely]] return MemStatus::BadArgument;
  mmio_.write32(base_ + reg::kRingTail, tail);
  return MemStatus::Ok;
}

MemStatus IntelGen4Engine::release_ring_wait(bool* released) {
  *released = false;
  if (!present_) [[unlikely]] return MemStatus::Unsupported;
  const uint32_t ctl = mmio_.read32(base_ + reg::kRingCtl);
  if (ctl == kAllOnes) [[unlikely]] return MemStatus::Dead;
  if ((ctl & reg::kCtlRingWait) == 0) return MemStatus::Ok;
  // The value read back, bit 11 = 1, every other field unchanged: a write of 1 clears the bit and ends the wait (10.6).
  mmio_.write32(base_ + reg::kRingCtl, ctl);
  *released = true;
  return MemStatus::Ok;
}

HangCapture IntelGen4Engine::capture() {
  HangCapture c;
  c.ipeir = mmio_.read32(reg::kIpeirI965);
  c.ipehr = mmio_.read32(reg::kIpehrI965);
  c.instdone = mmio_.read32(reg::kInstdoneI965);
  c.instdone1 = mmio_.read32(reg::kInstdone1);
  c.instps = mmio_.read32(base_ + reg::kRingInstps);
  c.acthd = mmio_.read32(base_ + reg::kRingActhd);
  c.bbaddr = mmio_.read32(base_ + reg::kRingBbAddr);
  c.eir = mmio_.read32(reg::kEir);
  c.pgtbl_er = mmio_.read32(reg::kPgtblEr);
  c.head = mmio_.read32(base_ + reg::kRingHead);
  c.tail = mmio_.read32(base_ + reg::kRingTail);
  c.ctl = mmio_.read32(base_ + reg::kRingCtl);
  return c;
}

}  // namespace hardware::intel_gen4
