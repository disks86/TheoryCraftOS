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

#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemRing.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemUncore.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemWellHold.hpp"

namespace hardware::intel_mem {

namespace {

constexpr uint64_t k4G = uint64_t{1} << 32;
constexpr uint32_t kPage = 4096;
constexpr uint32_t masked_set(uint32_t bits) { return (bits << 16) | bits; }
constexpr uint32_t masked_clear(uint32_t bits) { return bits << 16; }

}  // namespace

// ---------------------------------------------------------------- IntelMemRing

MemStatus IntelMemRing::init(ArrayView<uint32_t> memory, uint64_t ggtt, const IntelMemDevice& device, bool clean_writes) {
  const uint64_t bytes = memory.size_bytes();
  if (bytes < kMinSize || bytes > kMaxSize || (bytes % kPage) != 0) [[unlikely]] return MemStatus::BadArgument;
  if ((ggtt % kPage) != 0 || ggtt >= k4G || ggtt + bytes > k4G) [[unlikely]] return MemStatus::BadArgument;
  memory_ = memory;
  ggtt_ = ggtt;
  size_ = static_cast<uint32_t>(bytes);
  const bool i830 = device.platform == Platform::I830 || device.platform == Platform::I845G;
  usable_end_ = i830 ? size_ - kI830Unused : size_;
  head_ = tail_ = 0;
  reserved_ = reserved_at_ = 0;
  clean_ = clean_writes;
  return MemStatus::Ok;
}

MemStatus IntelMemRing::set_head(uint32_t head) {
  if (head >= size_ || (head & 3) != 0) [[unlikely]] return MemStatus::BadArgument;
  head_ = head;
  return MemStatus::Ok;
}

MemStatus IntelMemRing::reset(uint32_t offset) {
  if (offset >= size_ || (offset & 7) != 0) [[unlikely]] return MemStatus::BadArgument;
  head_ = tail_ = offset;
  reserved_ = 0;
  return MemStatus::Ok;
}

uint32_t IntelMemRing::space() const {
  // (HEAD - TAIL - 64) mod size; HEAD == TAIL is an empty ring. The 64-byte gap is never given out, so a distance below it does not occur.
  const uint32_t distance = (head_ + size_ - tail_) % size_;
  if (distance == 0) return size_ - kReserve;
  return distance > kReserve ? distance - kReserve : 0;
}

MemStatus IntelMemRing::begin(uint32_t dwords, IntelMemCommandWriter* writer) {
  *writer = IntelMemCommandWriter();
  if (size_ == 0) [[unlikely]] return MemStatus::NotReady;
  if (reserved_ != 0) [[unlikely]] return MemStatus::BadArgument;   // one reservation at a time
  if (dwords == 0 || dwords > usable_end_ / 4) [[unlikely]] return MemStatus::BadArgument;
  const uint32_t bytes = ((dwords + 1u) & ~1u) * 4u;   // 8-byte multiples
  if (bytes > usable_end_ - kReserve) [[unlikely]] return MemStatus::BadArgument;
  const bool wrap = tail_ + bytes > usable_end_;
  const uint32_t fill = wrap ? size_ - tail_ : 0;
  if (space() < fill + bytes) return MemStatus::NoSpace;   // normal: the caller retires work and retries
  if (wrap) {
    ArrayView<uint32_t> rest = memory_.subview(tail_ / 4, fill / 4);
    rest.fill(cmd::kMiNoop);
    if (clean_) driver::dma_clean(words_as_bytes(ArrayView<const uint32_t>(rest)));
    tail_ = 0;
  }
  reserved_ = bytes;
  reserved_at_ = tail_;
  *writer = IntelMemCommandWriter(memory_.subview(tail_ / 4, bytes / 4));
  return MemStatus::Ok;
}

MemStatus IntelMemRing::commit(IntelMemCommandWriter& writer) {
  if (reserved_ == 0) [[unlikely]] return MemStatus::BadArgument;
  ArrayView<uint32_t> area = memory_.subview(reserved_at_ / 4, reserved_ / 4);
  if (!writer.ok() || writer.space().data() != area.data() || writer.space().size() != area.size()) [[unlikely]] {
    abandon();
    return MemStatus::BadArgument;
  }
  area.subview(writer.count()).fill(cmd::kMiNoop);
  if (clean_) driver::dma_clean(words_as_bytes(ArrayView<const uint32_t>(area)));
  tail_ = (reserved_at_ + reserved_) % size_;
  reserved_ = 0;
  return MemStatus::Ok;
}

void IntelMemRing::abandon() {
  if (reserved_ == 0) return;
  memory_.subview(reserved_at_ / 4, reserved_ / 4).fill(cmd::kMiNoop);
  reserved_ = 0;
}

// ---------------------------------------------------------------- IntelMemRingEngine

IntelMemRingEngine::IntelMemRingEngine(IntelMemUncore& uncore) : uncore_(uncore) {}

MemStatus IntelMemRingEngine::base_of(EngineClass engine_class, uint32_t instance, uint32_t* base) const {
  return engine_base(uncore_.device(), engine_class, instance, base) ? MemStatus::Ok : MemStatus::Unsupported;
}

bool IntelMemRingEngine::status_page_register(EngineClass engine_class, uint32_t instance, uint32_t* offset) const {
  const IntelMemDevice& d = uncore_.device();
  uint32_t base = 0;
  if (!engine_base(d, engine_class, instance, &base)) [[unlikely]] return false;
  if (has_physical_status_page(d)) {
    if (engine_class != EngineClass::Render) [[unlikely]] return false;
    *offset = reg::kHwsPga;
    return true;
  }
  const uint32_t v = d.graphics_version;
  if (v == 700 || v == 750) {
    switch (engine_class) {
      case EngineClass::Render: *offset = reg::kRenderHwsPgaGen7; return true;
      case EngineClass::Video: *offset = reg::kBsdHwsPgaGen7; return true;
      case EngineClass::Copy: *offset = reg::kBltHwsPgaGen7; return true;
      case EngineClass::VideoEnhance: *offset = reg::kVeboxHwsPgaGen7; return true;
      default: return false;
    }
  }
  if (v == 600 && engine_class != EngineClass::Render) {
    *offset = base + reg::kRingHwsPgaGen6Engine;
    return true;
  }
  *offset = base + reg::kRingHwsPgaEngine;
  return true;
}

bool IntelMemRingEngine::physical_status_page_value(uint64_t bus, uint32_t* value) const {
  if ((bus % kPage) != 0) [[unlikely]] return false;
  if (uncore_.device().graphics_version < 400) {
    if (bus >= k4G) [[unlikely]] return false;
    *value = static_cast<uint32_t>(bus);
    return true;
  }
  if (bus >= (uint64_t{1} << 36)) [[unlikely]] return false;
  *value = static_cast<uint32_t>(bus & 0xFFFFF000u) | static_cast<uint32_t>((bus >> 28) & 0xF0u);
  return true;
}

MemStatus IntelMemRingEngine::start(const RingStart& s) {
  const IntelMemDevice& d = uncore_.device();
  const uint32_t v = d.graphics_version;
  idle_timeout_ = false;
  uint32_t base = 0;
  if (MemStatus st = base_of(s.engine_class, s.instance, &base); st != MemStatus::Ok) [[unlikely]] return st;
  if (s.ring_size < IntelMemRing::kMinSize || s.ring_size > IntelMemRing::kMaxSize || (s.ring_size % kPage) != 0) [[unlikely]] return MemStatus::BadArgument;
  if ((s.ring_ggtt % kPage) != 0 || s.ring_ggtt >= k4G) [[unlikely]] return MemStatus::BadArgument;
  if (s.head >= s.ring_size || (s.head & 7) != 0 || s.tail >= s.ring_size || (s.tail & 7) != 0) [[unlikely]] return MemStatus::BadArgument;
  if (s.load_directory && v != 600 && v != 700 && v != 750) [[unlikely]] return MemStatus::Unsupported;
  // Step 2's register and value, decided before anything is written.
  uint32_t page_register = 0, page_value = 0;
  if (!status_page_register(s.engine_class, s.instance, &page_register)) [[unlikely]] return MemStatus::Unsupported;
  if (has_physical_status_page(d)) {
    if (!physical_status_page_value(s.status_page, &page_value)) [[unlikely]] return MemStatus::BadArgument;
  } else {
    if ((s.status_page % kPage) != 0 || s.status_page >= k4G) [[unlikely]] return MemStatus::BadArgument;
    page_value = static_cast<uint32_t>(s.status_page);
  }

  IntelMemWellHold hold(uncore_.forcewake());
  if (MemStatus st = hold.status(); st != MemStatus::Ok) [[unlikely]] return st;
  bool wells_ok = true;
  auto wr = [&](uint32_t offset, uint32_t value) { wells_ok = uncore_.write32(offset, value) && wells_ok; };
  auto rd = [&](uint32_t offset) {
    uint32_t value = 0xFFFFFFFFu;
    wells_ok = uncore_.read32(offset, &value) && wells_ok;
    return value;
  };
  driver::ITimeSource& time = uncore_.time();

  // 1. Stop the ring and empty it.
  if (v >= 300) {
    wr(base + reg::kRingMiModeEngine, masked_set(kStopRing));
    uint32_t mode = 0;
    const bool idle = driver::IRegisterSpace::poll(time, kIdleTimeoutUs, kPollUs, [&] {
      mode = rd(base + reg::kRingMiModeEngine);
      return (mode & kModeIdle) != 0;
    });
    if (mode == 0xFFFFFFFFu) [[unlikely]] return MemStatus::Dead;
    idle_timeout_ = !idle;
  }
  const uint32_t old_head = rd(base + reg::kRingHeadEngine);
  if (old_head == 0xFFFFFFFFu) [[unlikely]] return MemStatus::Dead;
  wr(base + reg::kRingTailEngine, old_head & IntelMemRing::kHeadMask);
  wr(base + reg::kRingCtlEngine, 0);
  wr(base + reg::kRingHeadEngine, 0);
  wr(base + reg::kRingTailEngine, 0);
  if ((rd(base + reg::kRingHeadEngine) & IntelMemRing::kHeadMask) != 0) [[unlikely]] return MemStatus::Timeout;

  // 2. Status page.
  wr(page_register, page_value);
  wr(base + reg::kRingHwstamEngine, 0xFFFFFFFFu);

  // 3. Gen 6 and 7: flush the command streamer's TLB.
  if (v >= 600 && v < 800) {
    wr(base + reg::kRingInstpmEngine, masked_set((1u << 9) | (1u << 5)));
    if (!driver::IRegisterSpace::poll(time, kInstpmTimeoutUs, kPollUs, [&] { return (rd(base + reg::kRingInstpmEngine) & (1u << 5)) == 0; })) [[unlikely]]
      return MemStatus::Timeout;
  }

  // 4. The ring.
  wr(base + reg::kRingStartEngine, static_cast<uint32_t>(s.ring_ggtt));

  // 5. Gen 6 and 7: the page directory.
  if (s.load_directory) {
    wr(base + reg::kRingPpDirDclvEngine, 0xFFFFFFFFu);
    wr(base + reg::kRingPpDirBaseEngine, s.directory_base);
  }

  // 6. HEAD, repeated until it sticks; TAIL to the same offset.
  bool head_set = false;
  const uint64_t head_deadline = time.now_us() + kHeadTimeoutUs;
  for (;;) {
    wr(base + reg::kRingHeadEngine, s.head);
    if ((rd(base + reg::kRingHeadEngine) & IntelMemRing::kHeadMask) == s.head) {
      head_set = true;
      break;
    }
    if (time.now_us() >= head_deadline) break;
    time.delay_us(kPollUs);
  }
  if (!head_set) [[unlikely]] return MemStatus::Timeout;
  wr(base + reg::kRingTailEngine, s.head);

  // 7. Size and valid; wait for the engine to take them.
  const uint32_t control = (s.ring_size - kPage) | 1u;
  wr(base + reg::kRingCtlEngine, control);
  const bool valid = driver::IRegisterSpace::poll(time, kStartTimeoutUs, kPollUs, [&] {
    return (rd(base + reg::kRingCtlEngine) & 1u) != 0 && rd(base + reg::kRingStartEngine) == static_cast<uint32_t>(s.ring_ggtt);
  });
  if (!valid) [[unlikely]] return MemStatus::Timeout;

  // 8. Gen 3 and later: let it run.
  if (v >= 300) wr(base + reg::kRingMiModeEngine, masked_clear(kStopRing));
  if (!wells_ok) [[unlikely]] return MemStatus::NoWake;

  // 9. Start what is already queued.
  if (s.tail != s.head) return write_tail(s.engine_class, s.instance, s.tail);
  return MemStatus::Ok;
}

MemStatus IntelMemRingEngine::write_tail(EngineClass engine_class, uint32_t instance, uint32_t tail) {
  uint32_t base = 0;
  if (MemStatus st = base_of(engine_class, instance, &base); st != MemStatus::Ok) [[unlikely]] return st;
  if ((tail & 7) != 0 || tail > IntelMemRing::kTailMask) [[unlikely]] return MemStatus::BadArgument;
  const bool bsd_handshake = uncore_.device().graphics_version == 600 && engine_class == EngineClass::Video && instance == 0;
  if (!bsd_handshake) return uncore_.write32(base + reg::kRingTailEngine, tail) ? MemStatus::Ok : MemStatus::NoWake;

  // Sandy Bridge video decode (10.1): keep the engine from sleeping while the tail is written.
  IntelMemWellHold hold(uncore_.forcewake());
  if (MemStatus st = hold.status(); st != MemStatus::Ok) [[unlikely]] return st;
  const uint32_t psmi = base + reg::kRingPsmiCtlEngine;
  if (!uncore_.write32(psmi, masked_set(kPsmiSleepMessageDisable))) [[unlikely]] return MemStatus::NoWake;
  uncore_.bar0().write(uncore_.bar_offset(reg::kGen6BsdRncid), 8, 0);
  uint32_t value = 0;
  const bool awake = driver::IRegisterSpace::poll(uncore_.time(), kBsdWakeTimeoutUs, kPollUs, [&] {
    value = uncore_.raw_read32(psmi);
    return (value & kPsmiSleepIndicator) == 0;
  });
  if (value == 0xFFFFFFFFu) [[unlikely]] return MemStatus::Dead;
  bool ok = uncore_.write32(base + reg::kRingTailEngine, tail);
  uint32_t readback = 0;
  ok = uncore_.read32(base + reg::kRingTailEngine, &readback) && ok;   // posting read
  ok = uncore_.write32(psmi, masked_clear(kPsmiSleepMessageDisable)) && ok;
  if (!ok) [[unlikely]] return MemStatus::NoWake;
  return awake ? MemStatus::Ok : MemStatus::Timeout;
}

MemStatus IntelMemRingEngine::reset_semaphores(EngineClass engine_class, uint32_t instance) {
  const uint32_t v = uncore_.device().graphics_version;
  if (v != 600 && v != 700 && v != 750) [[unlikely]] return MemStatus::Unsupported;
  uint32_t base = 0;
  if (MemStatus st = base_of(engine_class, instance, &base); st != MemStatus::Ok) [[unlikely]] return st;
  bool ok = uncore_.write32(base + reg::kRingSync0Engine, 0);
  ok = uncore_.write32(base + reg::kRingSync1Engine, 0) && ok;
  ok = uncore_.write32(base + reg::kRingSync2Engine, 0) && ok;
  return ok ? MemStatus::Ok : MemStatus::NoWake;
}

MemStatus IntelMemRingEngine::waiting_on_semaphore(EngineClass engine_class, uint32_t instance, bool* waiting) {
  uint32_t base = 0;
  if (MemStatus st = base_of(engine_class, instance, &base); st != MemStatus::Ok) [[unlikely]] return st;
  uint32_t control = 0;
  if (!uncore_.read32(base + reg::kRingCtlEngine, &control)) [[unlikely]] return MemStatus::NoWake;
  if (control == 0xFFFFFFFFu) [[unlikely]] return MemStatus::Dead;
  *waiting = (control & kRingWaitSemaphore) != 0;
  return MemStatus::Ok;
}

MemStatus IntelMemRingEngine::legacy_context_size(uint32_t* bytes) {
  const IntelMemDevice& d = uncore_.device();
  const uint32_t v = d.graphics_version;
  if (v < 400 || v >= 800) [[unlikely]] return MemStatus::Unsupported;
  uint32_t value = 0;
  if (v != 750) {
    if (!uncore_.read32(v == 700 ? reg::kGen7CxtSize : reg::kCxtSize, &value)) [[unlikely]] return MemStatus::NoWake;
    if (value == 0xFFFFFFFFu) [[unlikely]] return MemStatus::Dead;
  }
  const uint32_t size = legacy_context_size_from(d, value);
  if (size == 0) [[unlikely]] return MemStatus::Invalid;
  *bytes = size;
  return MemStatus::Ok;
}

uint32_t legacy_context_size_from(const IntelMemDevice& device, uint32_t value) {
  const uint32_t v = device.graphics_version;
  uint64_t units = 0;   // 64-byte units
  if (v >= 400 && v < 600) {
    units = uint64_t{value} + 1;
  } else if (v == 600) {
    units = ((value >> 18) & 0x3F) + ((value >> 6) & 0x3F) + (value & 0x3F);
  } else if (v == 700) {
    units = ((value >> 9) & 0x7F) + (value & 0x3F);
  } else if (v == 750) {
    return 17 * kPage;
  } else {
    return 0;
  }
  const uint64_t bytes = (units * 64 + kPage - 1) & ~uint64_t{kPage - 1};
  if (bytes == 0 || bytes > (uint64_t{1} << 30)) [[unlikely]] return 0;   // an all-but-impossible register value: not a size
  return static_cast<uint32_t>(bytes);
}

// ---------------------------------------------------------------- ring-mode requests

uint32_t ring_request_dwords(const IntelMemDevice& device, const RingRequest& r) {
  const uint64_t n = r.flush_before.size() + IntelMemCommands::batch_buffer_start_dwords(device.graphics_version) + r.flush_after.size() +
                     r.signals.size() + 3 + 1;
  return static_cast<uint32_t>((n + 1) & ~uint64_t{1});
}

MemStatus emit_ring_request(const IntelMemDevice& device, const RingRequest& r, IntelMemCommandWriter& w) {
  const IntelMemCommands mi(device);
  if (!w.room(ring_request_dwords(device, r))) [[unlikely]] return MemStatus::NoSpace;
  if (!w.emit(r.flush_before)) [[unlikely]] return MemStatus::NoSpace;
  if (MemStatus st = mi.batch_buffer_start(w, r.batch, r.mode); st != MemStatus::Ok) [[unlikely]] return st;
  if (!w.emit(r.flush_after) || !w.emit(r.signals)) [[unlikely]] return MemStatus::NoSpace;
  if (MemStatus st = mi.store_dword_index(w, r.sequence_offset, r.sequence); st != MemStatus::Ok) [[unlikely]] return st;
  if (MemStatus st = mi.user_interrupt(w); st != MemStatus::Ok) [[unlikely]] return st;
  return w.pad_to(2) ? MemStatus::Ok : MemStatus::NoSpace;
}

// ---------------------------------------------------------------- legacy hardware contexts

uint32_t legacy_context_switch_dwords(const IntelMemDevice& device, const LegacyContextSwitch& sw) {
  const uint32_t v = device.graphics_version;
  uint64_t n = sw.flush.size();
  if (sw.reload_directory) n += 3 + 3 + 3 + 3 + sw.invalidate.size();   // LRI, LRI, SRM (3 dwords before gen 8), LRI
  const bool haswell_psmi = v == 750 && !sw.other_engines.empty();
  if (v == 700 || v == 750 || v == 500) n += 1;
  if (haswell_psmi) n += 1 + 2 * sw.other_engines.size();
  n += 1 + 2 + 1;
  if (haswell_psmi) n += 1 + 2 * sw.other_engines.size() + 3;
  if (v == 700 || v == 750 || v == 500) n += 1;
  return static_cast<uint32_t>(n);
}

MemStatus emit_legacy_context_switch(const IntelMemDevice& device, const LegacyContextSwitch& sw, IntelMemCommandWriter& w) {
  const uint32_t v = device.graphics_version;
  if (v < 400 || v >= 800) [[unlikely]] return MemStatus::Unsupported;
  if (sw.reload_directory && v != 600 && v != 700 && v != 750) [[unlikely]] return MemStatus::Unsupported;
  const bool haswell_psmi = v == 750 && !sw.other_engines.empty();
  if ((sw.reload_directory || haswell_psmi) && (sw.scratch == 0 || (sw.scratch & 3) != 0 || sw.scratch >= k4G)) [[unlikely]] return MemStatus::BadArgument;
  if (sw.other_engines.size() > cmd::kMiLoadRegisterImmMaxRegs) [[unlikely]] return MemStatus::BadArgument;
  if ((sw.image % kPage) != 0 || sw.image >= k4G) [[unlikely]] return MemStatus::BadArgument;
  if (!w.room(legacy_context_switch_dwords(device, sw))) [[unlikely]] return MemStatus::NoSpace;
  const IntelMemCommands mi(device);
  constexpr uint32_t kRender = 0x2000;
  MemStatus st = MemStatus::Ok;
  auto step = [&](MemStatus s) {
    if (st == MemStatus::Ok) st = s;
  };

  // 1. Flush the render state.
  step(w.emit(sw.flush) ? MemStatus::Ok : MemStatus::NoSpace);
  // 2. Reload the aliasing PPGTT's directory.
  if (sw.reload_directory) {
    step(mi.load_register_imm(w, kRender + reg::kRingPpDirDclvEngine, 0xFFFFFFFFu));
    step(mi.load_register_imm(w, kRender + reg::kRingPpDirBaseEngine, sw.directory_base));
    step(mi.store_register_mem(w, kRender + reg::kRingPpDirBaseEngine, sw.scratch));
    step(mi.load_register_imm(w, kRender + reg::kRingInstpmEngine, masked_set(1u << 9)));
    step(w.emit(sw.invalidate) ? MemStatus::Ok : MemStatus::NoSpace);
  }
  // 3. Arbitration off (gen 7), the other engines kept awake (Haswell), or suspend flush (gen 5).
  if (v == 700 || v == 750) step(mi.arb_on_off(w, false));
  if (v == 500) step(mi.suspend_flush(w, true));
  if (haswell_psmi) {
    RegisterWrite writes[cmd::kMiLoadRegisterImmMaxRegs];
    uint32_t n = 0;
    for (uint32_t base : sw.other_engines) writes[n++] = {base + reg::kRingPsmiCtlEngine, masked_set(1u)};
    step(mi.load_register_imm(w, ArrayView<const RegisterWrite>(writes, n)));
  }
  // 4. The switch.
  uint32_t flags = 0;
  flags |= sw.restore_inhibit ? IntelMemCommands::kSetContextRestoreInhibit : 0u;
  flags |= sw.force_restore ? IntelMemCommands::kSetContextForceRestore : 0u;
  flags |= sw.restore_extended ? IntelMemCommands::kSetContextRestoreExtended : 0u;
  flags |= sw.save_extended ? IntelMemCommands::kSetContextSaveExtended : 0u;
  step(mi.noop(w));
  step(mi.set_context(w, sw.image, flags));
  step(mi.noop(w));
  // 5. Undo step 3.
  if (haswell_psmi) {
    RegisterWrite writes[cmd::kMiLoadRegisterImmMaxRegs];
    uint32_t n = 0;
    for (uint32_t base : sw.other_engines) writes[n++] = {base + reg::kRingPsmiCtlEngine, masked_clear(1u)};
    step(mi.load_register_imm(w, ArrayView<const RegisterWrite>(writes, n)));
    step(mi.store_register_mem(w, writes[n - 1].offset, sw.scratch));
  }
  if (v == 700 || v == 750) step(mi.arb_on_off(w, true));
  if (v == 500) step(mi.suspend_flush(w, false));
  return st;
}

// ---------------------------------------------------------------- inter-engine semaphores

namespace {

constexpr SemaphoreEngine R = SemaphoreEngine::Render, V = SemaphoreEngine::Video, B = SemaphoreEngine::Blitter, E = SemaphoreEngine::VideoEnhance;
// Which engine writes RING_SYNC_0, 1, 2 of each waiter (10.2.1, first table), indexed by the waiter.
constexpr SemaphoreEngine kMailboxWriter[kSemaphoreEngines][3] = {{V, B, E}, {B, R, E}, {R, V, E}, {B, R, V}};
// The register select 0, 1, 2 of each waiter (second table).
constexpr SemaphoreEngine kSelect[kSemaphoreEngines][3] = {{V, E, B}, {B, E, R}, {R, E, V}, {B, V, R}};

}  // namespace

uint32_t IntelMemSemaphores::base_of(SemaphoreEngine engine) {
  constexpr uint32_t kBases[kSemaphoreEngines] = {0x2000, 0x12000, 0x22000, 0x1A000};
  return kBases[static_cast<uint32_t>(engine) & 3];
}

bool IntelMemSemaphores::present(SemaphoreEngine engine) const {
  const uint32_t v = device_.graphics_version;
  if (v != 600 && v != 700 && v != 750) return false;
  if (engine == SemaphoreEngine::VideoEnhance) return v == 750;
  return static_cast<uint32_t>(engine) < kSemaphoreEngines;
}

bool IntelMemSemaphores::mailbox(SemaphoreEngine waiter, SemaphoreEngine signaller, uint32_t* offset) const {
  if (waiter == signaller || !present(waiter) || !present(signaller)) [[unlikely]] return false;
  const uint32_t w = static_cast<uint32_t>(waiter);
  for (uint32_t n = 0; n < 3; ++n) {
    if (kMailboxWriter[w][n] == signaller) {
      *offset = base_of(waiter) + reg::kRingSync0Engine + 4 * n;
      return true;
    }
  }
  return false;
}

bool IntelMemSemaphores::select(SemaphoreEngine waiter, SemaphoreEngine signaller, uint32_t* value) const {
  if (waiter == signaller || !present(waiter) || !present(signaller)) [[unlikely]] return false;
  const uint32_t w = static_cast<uint32_t>(waiter);
  for (uint32_t n = 0; n < 3; ++n) {
    if (kSelect[w][n] == signaller) {
      *value = n;
      return true;
    }
  }
  return false;
}

uint32_t IntelMemSemaphores::signal_dwords(SemaphoreEngine signaller) const {
  uint32_t n = 0;
  for (uint32_t e = 0; e < kSemaphoreEngines; ++e) {
    const SemaphoreEngine other = static_cast<SemaphoreEngine>(e);
    n += (other != signaller && present(other)) ? 3u : 0u;
  }
  return n;
}

MemStatus IntelMemSemaphores::emit_signals(SemaphoreEngine signaller, uint32_t sequence, IntelMemCommandWriter& w) const {
  if (!present(signaller)) [[unlikely]] return MemStatus::Unsupported;
  if (!w.room(signal_dwords(signaller))) [[unlikely]] return MemStatus::NoSpace;
  const IntelMemCommands mi(device_);
  for (uint32_t e = 0; e < kSemaphoreEngines; ++e) {
    const SemaphoreEngine waiter = static_cast<SemaphoreEngine>(e);
    if (waiter == signaller || !present(waiter)) continue;
    uint32_t offset = 0;
    if (!mailbox(waiter, signaller, &offset)) [[unlikely]] return MemStatus::Invalid;
    if (MemStatus st = mi.load_register_imm(w, offset, sequence); st != MemStatus::Ok) [[unlikely]] return st;
  }
  return MemStatus::Ok;
}

MemStatus IntelMemSemaphores::emit_wait(SemaphoreEngine waiter, SemaphoreEngine signaller, uint32_t sequence, bool wrapped, IntelMemCommandWriter& w) const {
  uint32_t sel = 0;
  if (!select(waiter, signaller, &sel)) [[unlikely]] return MemStatus::Unsupported;
  const IntelMemCommands mi(device_);
  if (!w.room(kWaitDwords)) [[unlikely]] return MemStatus::NoSpace;
  if (wrapped) return mi.noop(w, 4);
  if (MemStatus st = mi.semaphore_mbox(w, sel, sequence - 1); st != MemStatus::Ok) [[unlikely]] return st;
  return mi.noop(w);
}

}  // namespace hardware::intel_mem
