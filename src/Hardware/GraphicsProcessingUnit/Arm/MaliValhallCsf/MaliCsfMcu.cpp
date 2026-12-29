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

#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf/MaliCsfMcu.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf/MaliCsfRegisters.hpp"
#include "Utility/CacheLine.hpp"

namespace hardware::mali_csf {

namespace gi = reg::glb_input;
namespace go = reg::glb_output;
namespace gr = reg::glb_req;

namespace {
inline constexpr uint32_t kStateHalt = 1u << gr::kStateShift;
inline constexpr uint32_t kCfgEvents = gr::kCfgAllocEn | gr::kCfgPoweroffTimer | gr::kCfgProgressTimer;
inline constexpr uint32_t kDebugRun = 1u << 23, kDebugRunModeMask = 0xFFu << 24, kDebugRunModeCoreDump = 1u << 24;
inline constexpr uint32_t kTraceSlotBytes = static_cast<uint32_t>(kCacheLineBytes);   // one line per buffer: producer and consumer never share one
inline constexpr uint32_t kMaxTracePages = 1024;
static_assert(MaliCsfMcu::kMaxTraceBuffers * kTraceSlotBytes <= kPageBytes);
}  // namespace

uint32_t MaliCsfMcu::mcu_status() { return gpu_.read32(reg::mcu::kMcuStatus); }

Status MaliCsfMcu::ring_doorbell(uint32_t doorbell) {
  if (doorbell >= config_.doorbells) [[unlikely]] return Status::InvalidArgument;
  // (the interface words were written before: the window's writes and the MMIO write below are both ordered by their barriers)
  gpu_.write32(reg::kDoorbellBase + reg::kDoorbellStride * doorbell, 1);
  return Status::Ok;
}

// --- Boot.

Status MaliCsfMcu::start_mcu() {
  // 8.4 step 1. After a halt and power-off (or a reset) the AS0 registers may be gone while the MMU still counts the VM as active there: the
  // AS is disabled and programmed again rather than trusted.
  if (vm_.active_as() == 0) {
    const Status s = mmu_.disable(0);
    if (s != Status::Ok) [[unlikely]] return s;
  }
  Status s = mmu_.enable(0, vm_);
  if (s != Status::Ok) [[unlikely]] return s;
  gpu_.write32(reg::irq::kJobIrqClear, 0xFFFFFFFFu);   // step 2
  gpu_.write32(reg::irq::kJobIrqMask, 0xFFFFFFFFu);
  __atomic_store_n(&global_noted_, false, __ATOMIC_RELEASE);
  gpu_.write32(reg::mcu::kMcuControl, kMcuAuto);       // step 3
  // Step 4: JOB IRQ bit 31 and MCU_STATUS ENABLED (tyr's rule, the safer one); FATAL ends the wait at once. The poll looks once more after the
  // second ran out (the "check once more" of the document).
  bool dead = false, fatal = false;
  const bool up = driver::IRegisterSpace::poll(time_, kBootTimeoutUs, kBootPollUs, [&] {
    hook_();
    const uint32_t status = mcu_status();
    const uint32_t raw = gpu_.read32(reg::irq::kJobIrqRawstat);
    boot_mcu_status_ = status;
    dead = status == 0xFFFFFFFFu && raw == 0xFFFFFFFFu;
    fatal = status == kMcuStatusFatal;
    const bool interrupt = (raw & kJobIrqGlobal) != 0 || __atomic_load_n(&global_noted_, __ATOMIC_ACQUIRE);
    return dead || fatal || (interrupt && status == kMcuStatusEnabled);
  });
  if (dead) [[unlikely]] return Status::NotResponding;
  if (fatal) [[unlikely]] return Status::FirmwareFatal;
  if (!up) [[unlikely]] return Status::Timeout;
  gpu_.write32(reg::irq::kJobIrqClear, kJobIrqGlobal);
  __atomic_store_n(&global_noted_, false, __ATOMIC_RELEASE);
  return Status::Ok;
}

Status MaliCsfMcu::global_init() {
  driver::IRegisterSpace& w = *window_;
  const uint32_t req = glb_input(gi::kReq), ack = glb_output(go::kAck);
  w.write64_split(glb_input(gi::kCoreEnMask), config_.core_en_mask);
  w.write32(glb_input(gi::kPoweroffTimer), firmware_timer(kPoweroffTimerUs, config_.system_timer_hz, config_.core_clock_hz));
  w.write32(glb_input(gi::kIdleTimer), firmware_timer(kIdleTimerUs, config_.system_timer_hz, config_.core_clock_hz));
  w.write32(glb_input(gi::kProgressTimer), kProgressTimer);
  // panthor's mask (8.4 step 6), plus FATAL from kbase's (8.6), so that a fatal error raises the global interrupt instead of waiting for the
  // watchdog.
  uint32_t irq_mask = gr::kCfgAllocEn | gr::kPing | gr::kCfgProgressTimer | gr::kCfgPoweroffTimer | gr::kIdleEnable | gr::kIdle | gr::kFatal;
  if (layout_.state_field()) irq_mask |= gr::kStateMask;
  w.write32(glb_input(gi::kAckIrqMask), irq_mask);
  request_config(w, req, gr::kIdleEnable | gr::kCounterEnable, gr::kIdleEnable | gr::kCounterEnable);
  request_toggle(w, req, ack, kCfgEvents);
  Status s = ring_doorbell(0);   // step 7
  if (s != Status::Ok) [[unlikely]] return s;
  // (panthor leaves these acks to the first PING; waiting for them here, with the 100 ms of 6, proves the interface at once)
  return wait_ack(w, req, ack, kCfgEvents | gr::kIdleEnable | gr::kCounterEnable, time_, kAckTimeoutUs, hook_);
}

void MaliCsfMcu::arm_watchdog() {
  watchdog_armed_ = true;
  last_ping_us_ = time_.now_us();
}

Status MaliCsfMcu::fail_boot(Status status) {
  booted_ = false;
  (void)stop();
  if (vm_.active_as() == 0) (void)mmu_.disable(0);
  return status;
}

Status MaliCsfMcu::boot() {
  if (!firmware_.loaded()) [[unlikely]] return Status::InvalidArgument;
  if (booted_) [[unlikely]] return Status::Busy;
  if (window_ == nullptr) {
    own_window_ = MaliCsfInterfaceWindow(firmware_.shared_view());
    window_ = &own_window_;
  }
  if (window_->length() == 0) [[unlikely]] return Status::InvalidArgument;
  halted_cleanly_ = false;
  Status s = start_mcu();
  if (s != Status::Ok) [[unlikely]] return fail_boot(s);
  if (!layout_known_) {
    // 8.4 step 5, only at the first boot (the layout is reused after a reset).
    interface_error_ = parse_interface(*window_, kSharedSectionVa, &layout_);
    if (interface_error_ != InterfaceError::None) [[unlikely]] return fail_boot(Status::BadFirmware);
    layout_known_ = true;
  }
  s = global_init();
  if (s != Status::Ok) [[unlikely]] return fail_boot(s);
  booted_ = true;
  arm_watchdog();
  return Status::Ok;
}

// --- Watchdog.

Status MaliCsfMcu::ping() {
  if (!booted_) [[unlikely]] return Status::InvalidArgument;
  driver::IRegisterSpace& w = *window_;
  const uint32_t req = glb_input(gi::kReq), ack = glb_output(go::kAck);
  request_toggle(w, req, ack, gr::kPing);
  Status s = ring_doorbell(0);
  if (s == Status::Ok) s = wait_ack(w, req, ack, gr::kPing, time_, kAckTimeoutUs, hook_);
  if (s != Status::Ok) [[unlikely]] {
    watchdog_armed_ = false;   // (15.3: the caller resets; the watchdog stays off until the next boot)
    return s;
  }
  arm_watchdog();
  return Status::Ok;
}

// --- Halt, stop, restart.

Status MaliCsfMcu::halt() {
  stop_watchdog();
  halted_cleanly_ = false;
  if (!booted_ || window_ == nullptr) [[unlikely]] return Status::InvalidArgument;
  driver::IRegisterSpace& w = *window_;
  const bool state = layout_.state_field();
  if (state) request_config(w, glb_input(gi::kReq), gr::kStateMask, kStateHalt);
  else request_config(w, glb_input(gi::kReq), gr::kHalt, gr::kHalt);
  Status s = ring_doorbell(0);
  if (s != Status::Ok) [[unlikely]] return s;
  const bool halted = driver::IRegisterSpace::poll(time_, kHaltTimeoutUs, kHaltPollUs, [&] {
    hook_();
    if (mcu_status() != kMcuStatusHalt) return false;
    return !state || (w.read32(glb_output(go::kAck)) & gr::kStateMask) == kStateHalt;
  });
  if (!halted) [[unlikely]] return Status::Timeout;
  halted_cleanly_ = true;
  return Status::Ok;
}

Status MaliCsfMcu::stop() {
  stop_watchdog();
  booted_ = false;
  gpu_.write32(reg::irq::kJobIrqMask, 0);
  gpu_.write32(reg::mcu::kMcuControl, kMcuDisable);
  if (!gpu_.poll32(reg::mcu::kMcuStatus, 0xFFFFFFFFu, kMcuStatusDisabled, time_, kStopTimeoutUs, kStopPollUs)) [[unlikely]] {
    ++stop_timeouts_;   // (8.7: only logged; the caller goes on with its reset or power-off)
    return Status::Timeout;
  }
  return Status::Ok;
}

Status MaliCsfMcu::restart_fast() {
  // 8.7: AS0 again, STATE = ACTIVE (older interfaces: HALT cleared) in the halted firmware's memory, then 8.4 steps 2..4 and 6..8.
  driver::IRegisterSpace& w = *window_;
  if (layout_.state_field()) request_config(w, glb_input(gi::kReq), gr::kStateMask, 0);
  else request_config(w, glb_input(gi::kReq), gr::kHalt, 0);
  Status s = start_mcu();
  if (s == Status::Ok) s = global_init();
  return s;
}

Status MaliCsfMcu::restart_slow() {
  // 8.7: AS0, every section reloaded from the file (8.3 step 4), then 8.4 steps 2..4 and 6..8 with the layout of the first boot.
  if (vm_.active_as() == 0) {
    // (the reload rewrites memory the MCU's AS maps: no walk may hold stale lines of it)
    const Status s = mmu_.disable(0);
    if (s != Status::Ok) [[unlikely]] return s;
  }
  Status s = firmware_.reload();
  if (s != Status::Ok) [[unlikely]] return s;
  s = start_mcu();
  if (s == Status::Ok) s = global_init();
  return s;
}

Status MaliCsfMcu::restart(bool allow_fast, bool* fast) {
  *fast = false;
  if (booted_ || !layout_known_ || window_ == nullptr) [[unlikely]] return Status::InvalidArgument;   // (stop() first; boot() for the first start)
  const bool clean = halted_cleanly_;
  halted_cleanly_ = false;
  if (allow_fast && clean) {
    if (restart_fast() == Status::Ok) {
      ++fast_restarts_;
      *fast = true;
      booted_ = true;
      arm_watchdog();
      return Status::Ok;
    }
    (void)stop();   // (the fast one failed: fall back to the slow one, 8.7)
  }
  const Status s = restart_slow();
  if (s != Status::Ok) [[unlikely]] return fail_boot(s);
  ++slow_restarts_;
  booted_ = true;
  arm_watchdog();
  return Status::Ok;
}

Status MaliCsfMcu::halt_and_power_off(MaliCsfPowerOps& power, PowerStep between) {
  Status result = halt();
  const bool clean = result == Status::Ok;
  auto keep = [&result](Status s) {
    if (result == Status::Ok) result = s;
  };
  const bool after_l2 = power.mcu_disable_after_l2_off();   // TITANHW_2922 (7.6, 16)
  if (!after_l2) keep(stop());
  if (between.routine) keep(between.routine(between.context));
  // 15.2 step 5: a clean halt powers the L2 off; otherwise the GPU is soft reset.
  keep(clean ? power.l2_power_off() : power.soft_reset());
  if (after_l2) keep(stop());
  halted_cleanly_ = clean;   // (stop() keeps it; restated for the order above)
  return result;
}

// --- Fatal errors.

bool MaliCsfMcu::check_fatal(McuFatal* out) {
  McuFatal f;
  f.mcu_status = mcu_status();
  if (layout_known_ && window_ != nullptr) {
    driver::IRegisterSpace& w = *window_;
    f.glb_fatal = (w.read32(glb_output(go::kAck)) & gr::kFatal) != 0;
    f.halt_status = w.read32(glb_output(go::kHaltStatus));
    f.fatal_info = w.read64_split(glb_output(go::kFatalInfo));
  }
  f.fatal = f.mcu_status == kMcuStatusFatal || f.glb_fatal || f.halt_status != 0;
  *out = f;
  return f.fatal;
}

// --- Configuration, trace buffers, core dump.

Status MaliCsfMcu::apply_update(bool update, bool* needs_restart) {
  *needs_restart = false;
  if (!booted_) return Status::Ok;   // (the firmware reads the variables at boot)
  if (!update) {
    *needs_restart = true;   // (read only at boot: kbase reloads the firmware; the caller decides when)
    return Status::Ok;
  }
  driver::IRegisterSpace& w = *window_;
  const uint32_t req = glb_input(gi::kReq), ack = glb_output(go::kAck);
  request_toggle(w, req, ack, gr::kFwcfgUpdate);
  const Status s = ring_doorbell(0);
  if (s != Status::Ok) [[unlikely]] return s;
  return wait_ack(w, req, ack, gr::kFwcfgUpdate, time_, kAckTimeoutUs, hook_);
}

Status MaliCsfMcu::set_config(StringView name, uint32_t value, bool* needs_restart) {
  *needs_restart = false;
  const FirmwareConfig* entry = firmware_.image().config(name);
  if (entry == nullptr) [[unlikely]] return Status::NotFound;
  if (value < entry->min || value > entry->max) [[unlikely]] return Status::InvalidArgument;
  const Status s = firmware_.set_override(entry->address, value);
  if (s != Status::Ok) [[unlikely]] return s;
  return apply_update(entry->update, needs_restart);
}

Status MaliCsfMcu::read_config(StringView name, uint32_t* value) const {
  const FirmwareConfig* entry = firmware_.image().config(name);
  if (entry == nullptr) [[unlikely]] return Status::NotFound;
  if (!firmware_.read_word(entry->address, value)) [[unlikely]] return Status::BadFirmware;
  return Status::Ok;
}

MaliCsfMcu::Trace* MaliCsfMcu::find_trace(StringView name) {
  const FirmwareImage& image = firmware_.image();
  for (Trace& t : traces_)
    if (t.used && image.traces[t.entry].name.equals(name)) return &t;
  return nullptr;
}

Status MaliCsfMcu::setup_trace_buffer(StringView name, uint32_t pages, ArrayView<const uint32_t> enable) {
  if (booted_) [[unlikely]] return Status::Busy;
  const FirmwareImage& image = firmware_.image();
  const FirmwareTraceBuffer* entry = image.trace_buffer(name);
  if (entry == nullptr) [[unlikely]] return Status::NotFound;
  if (find_trace(name) != nullptr) [[unlikely]] return Status::Busy;
  if (pages == 0 || pages > kMaxTracePages || (!enable.empty() && enable.size() != entry->enable_words())) [[unlikely]] return Status::InvalidArgument;
  // The buffer's slot: the first unused one (its index is also its line in the extract and insert pages).
  uint32_t slot = kMaxTraceBuffers;
  for (uint32_t i = 0; i < kMaxTraceBuffers; ++i)
    if (!traces_[i].used && !traces_[i].stale) {
      slot = i;
      break;
    }
  if (slot == kMaxTraceBuffers) [[unlikely]] return Status::OutOfMemory;
  Status s = Status::Ok;
  // The extract and insert pages, shared by every buffer, at the first setup.
  // (pages kept after an unmap that found the MMU stuck are valid but unmapped: they are mapped again here, their old entries are gone)
  if (!extract_page_.valid() || !insert_page_.valid() || extract_va_ == 0 || insert_va_ == 0) {
    if ((!extract_page_.valid() && !extract_page_.allocate(allocator_, kPageBytes)) ||
        (!insert_page_.valid() && !insert_page_.allocate(allocator_, kPageBytes))) [[unlikely]] {
      release_trace_pages();
      return Status::OutOfMemory;
    }
    // (both start at offset 0 for every buffer: the firmware reads them before writing anything)
    extract_page_.view().fill(0);
    insert_page_.view().fill(0);
    driver::dma_clean(extract_page_.view());
    driver::dma_clean(insert_page_.view());
    if (extract_va_ == 0) s = vm_.map_auto(extract_page_, kMapNoExec | kMapUncached, &extract_va_);
    if (s == Status::Ok && insert_va_ == 0) s = vm_.map_auto(insert_page_, kMapNoExec | kMapUncached, &insert_va_);
    if (s != Status::Ok) [[unlikely]] {
      release_trace_pages();
      return s;
    }
    trace_pages_kept_ = false;
  }
  Trace& t = traces_[slot];
  t.entry = static_cast<uint32_t>(entry - image.traces);
  t.slot = slot;
  const uint32_t bytes = pages * static_cast<uint32_t>(kPageBytes);
  if (!t.data.allocate(allocator_, bytes)) [[unlikely]] {
    t = Trace{};
    return Status::OutOfMemory;
  }
  t.data.view().fill(0);
  driver::dma_clean(t.data.view());
  s = vm_.map_auto(t.data, kMapNoExec | kMapUncached, &t.data_va);
  if (s != Status::Ok) [[unlikely]] {
    // (MmuStuck after the tables were written: it is mapped, so it goes through the unmap below and is kept)
    if (t.data_va == 0) {
      t.data.release();
      t = Trace{};
      return s;
    }
  }
  t.used = true;
  const uint32_t offset = slot * kTraceSlotBytes;
  if (s == Status::Ok) s = firmware_.set_override(entry->size_address, bytes);
  if (s == Status::Ok) s = firmware_.set_override(entry->insert_address, static_cast<uint32_t>(insert_va_) + offset);
  if (s == Status::Ok) s = firmware_.set_override(entry->extract_address, static_cast<uint32_t>(extract_va_) + offset);
  if (s == Status::Ok) s = firmware_.set_override(entry->data_address, static_cast<uint32_t>(t.data_va));
  for (uint32_t i = 0; s == Status::Ok && i < enable.size(); ++i) s = firmware_.set_override(entry->enable_address + 4 * i, enable[i]);
  if (s != Status::Ok) [[unlikely]] {
    // (a variable outside every loaded section: the image points somewhere it does not load. The words already written stay overrides of
    // memory the firmware owns; the buffer itself is given back.) An unmap that finds the MMU stuck (9.4) leaves stale TLB entries: the buffer is kept (its slot stays taken) until shutdown().
    if (vm_.unmap(t.data_va, t.data.size()) == Status::MmuStuck) [[unlikely]] {
      t.used = false;
      t.stale = true;
      t.data_va = 0;
    } else {
      t.data.release();
      t = Trace{};
    }
    return s == Status::InvalidArgument ? Status::BadFirmware : s;
  }
  return Status::Ok;
}

Status MaliCsfMcu::set_trace_enable(StringView name, ArrayView<const uint32_t> enable, bool* needs_restart) {
  *needs_restart = false;
  const FirmwareTraceBuffer* entry = firmware_.image().trace_buffer(name);
  if (entry == nullptr) [[unlikely]] return Status::NotFound;
  if (enable.size() != entry->enable_words()) [[unlikely]] return Status::InvalidArgument;
  for (uint32_t i = 0; i < enable.size(); ++i) {
    const Status s = firmware_.set_override(entry->enable_address + 4 * i, enable[i]);
    if (s != Status::Ok) [[unlikely]] return s == Status::InvalidArgument ? Status::BadFirmware : s;
  }
  return apply_update(entry->update, needs_restart);
}

Status MaliCsfMcu::read_trace(StringView name, ByteView out, uint32_t* bytes) {
  *bytes = 0;
  Trace* t = find_trace(name);
  if (t == nullptr) [[unlikely]] return Status::NotFound;
  MaliCsfInterfaceWindow inserts(insert_page_.view()), extracts(extract_page_.view());
  const uint32_t at = t->slot * kTraceSlotBytes;
  const uint32_t insert = inserts.read32(at), extract = extracts.read32(at);
  const uint32_t size = static_cast<uint32_t>(t->data.size());
  if (insert >= size || extract >= size) [[unlikely]] return Status::BadFirmware;
  const uint32_t available = insert >= extract ? insert - extract : size - extract + insert;
  const uint32_t count = available < out.size() ? available : static_cast<uint32_t>(out.size());
  if (count == 0) return Status::Ok;
  const ConstByteView data = t->data.view();
  driver::dma_invalidate(data);
  const uint32_t first = count < size - extract ? count : size - extract;
  (void)out.first(first).copy_from(data.subview(extract, first));
  if (count > first) (void)out.subview(first, count - first).copy_from(data.first(count - first));
  const uint32_t next = extract + count;
  extracts.write32(at, next >= size ? next - size : next);
  *bytes = count;
  return Status::Ok;
}

Status MaliCsfMcu::core_dump(McuCoreDump* out) {
  const FirmwareImage& image = firmware_.image();
  if (!image.has_core_dump) [[unlikely]] return Status::NotFound;
  if ((image.core_dump_version & 0xFFFF) != 0x0001) [[unlikely]] return Status::Unsupported;   // (kbase accepts 0.1 only)
  if (!booted_) [[unlikely]] return Status::InvalidArgument;
  driver::IRegisterSpace& w = *window_;
  const uint32_t req = glb_input(gi::kDebugReq), ack = glb_output(go::kDebugAck);
  request_config(w, req, kDebugRunModeMask, kDebugRunModeCoreDump);
  request_toggle(w, req, ack, kDebugRun);
  Status s = ring_doorbell(0);
  if (s == Status::Ok) s = wait_ack(w, req, ack, kDebugRun, time_, kAckTimeoutUs, hook_);
  if (s != Status::Ok) [[unlikely]] return s;
  McuCoreDump dump;
  if (!firmware_.read_word(image.core_dump_address, &dump.status)) [[unlikely]] return Status::BadFirmware;
  for (uint32_t i = 0; i < 16; ++i)
    if (!firmware_.read_word(image.core_dump_address + 4 * (i + 1), &dump.registers[i])) [[unlikely]] return Status::BadFirmware;
  *out = dump;
  if ((dump.status & 1u) == 0) [[unlikely]] return Status::BadFirmware;
  return Status::Ok;
}

void MaliCsfMcu::release_trace_pages() {
  // A page whose unmap found the MMU stuck (9.4) is kept (unmapped: its entries are gone, its TLB entries may not be) until shutdown(); a later
  // setup maps it again.
  bool stuck = false;
  if (extract_va_) stuck |= vm_.unmap(extract_va_, extract_page_.size()) == Status::MmuStuck;
  if (insert_va_) stuck |= vm_.unmap(insert_va_, insert_page_.size()) == Status::MmuStuck;
  extract_va_ = insert_va_ = 0;
  if (stuck && vm_.active_as() >= 0) [[unlikely]] {
    trace_pages_kept_ = true;
    return;
  }
  extract_page_.release();
  insert_page_.release();
}

Status MaliCsfMcu::shutdown() {
  if (vm_.active_as() >= 0) [[unlikely]] return Status::Busy;
  // (the MCU's AS is off: no TLB entry is left, so the stale buffers and pages go too)
  for (Trace& t : traces_) {
    if (!t.used && !t.stale) continue;
    if (t.data_va) (void)vm_.unmap(t.data_va, t.data.size());
    t.data.release();
    t = Trace{};
  }
  release_trace_pages();
  trace_pages_kept_ = false;
  return Status::Ok;
}

}  // namespace hardware::mali_csf
