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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen3/IntelGen3Device.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen3/IntelGen3Blit.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen3/IntelGen3Registers.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen3/IntelGen3Setup.hpp"

namespace hardware::intel_gen3 {

namespace {

constexpr uint64_t kPage = 4096;
constexpr uint32_t kBindChunk = 64;   // pages bound per GTT call (each call ends in one read-back and chipset flush)

}  // namespace

bool device_parts_complete(const DeviceParts& p) {
  if (!p.mmio || !p.gtt_table || !p.bridge || !p.device_config || !p.allocator || !p.time || !p.windows) return false;
  if (p.chip.gen != 2 && p.chip.gen != 3) return false;
  if (p.chip.is(ChipClass::I85x) && !p.bridge_function1) return false;
  return true;
}

const char* device_step_name(DeviceStep step) {
  switch (step) {
    case DeviceStep::None: return "none";
    case DeviceStep::Memory: return "stolen memory and GTT size";
    case DeviceStep::Mchbar: return "MCHBAR window";
    case DeviceStep::FlushPage: return "chipset flush page";
    case DeviceStep::Gtt: return "GTT and scratch page";
    case DeviceStep::GttEnable: return "GTT enable";
    case DeviceStep::Fences: return "fence registers";
    case DeviceStep::ClockGating: return "clock gating";
    case DeviceStep::Allocation: return "status page and ring";
    case DeviceStep::RingStart: return "ring start";
    case DeviceStep::FirstRequest: return "first request";
    case DeviceStep::Resume: return "resume";
  }
  return "?";
}

IntelGen3Device::IntelGen3Device(const DeviceParts& parts)
    : parts_(parts),
      chip_(parts.chip),
      mchbar_(chip_, *parts.bridge),
      flush_(chip_, *parts.mmio, *parts.time),
      gtt_(chip_, *parts.mmio, *parts.gtt_table, parts.gtt_table_offset, flush_),
      interrupts_(chip_, *parts.mmio, parts.display_interrupts),
      fences_(chip_, *parts.mmio, *this),
      engine_(chip_, *parts.mmio, *parts.time) {}

void IntelGen3Device::find_firmware_range() {
  // 7 steps 4 and 5: the entries the firmware populated (valid, pointing into stolen memory, where its framebuffer lives) are kept as they
  // are. They are found before the table is touched.
  keep_first_ = keep_count_ = 0;
  if (layout_.stolen_field_bytes == 0 || layout_.local_memory) return;
  const uint64_t base = layout_.stolen_base, end = layout_.stolen_base + layout_.stolen_field_bytes;
  uint64_t first = layout_.total_entries, last = 0;
  for (uint64_t i = 0; i < layout_.total_entries; ++i) {
    const uint32_t entry = parts_.gtt_table->read32(parts_.gtt_table_offset + i * 4);
    if (entry == 0xFFFFFFFFu || !gtt_valid(entry)) continue;
    const uint64_t address = gtt_decode(chip_, entry);
    if (address < base || address >= end) continue;
    first = i < first ? i : first;
    last = i > last ? i : last;
  }
  if (first > last) return;
  keep_first_ = first;
  keep_count_ = last - first + 1;
}

Status IntelGen3Device::reserve_range(uint64_t start, uint64_t end) {
  const uint64_t mappable = layout_.mappable_bytes();
  if (start < kPage) start = kPage;   // page 0 is reserved on its own
  if (start >= end) return Status::Ok;
  if (start < mappable) {
    const uint64_t top = end < mappable ? end : mappable;
    if (!mappable_space_.reserve(start, top - start)) [[unlikely]] return Status::Invalid;
  }
  if (end > mappable) {
    const uint64_t bottom = start > mappable ? start : mappable;
    if (!upper_space_.reserve(bottom, end - bottom)) [[unlikely]] return Status::Invalid;
  }
  return Status::Ok;
}

Status IntelGen3Device::initialize() {
  Status s = Status::Ok;
  {
    kernel::ScopedMutex lock(submit_mutex_);
    failed_ = DeviceStep::None;
    if (load(running_) || hardware_started_) [[unlikely]] return Status::BadArgument;
    s = initialize_locked();
    if (s != Status::Ok) [[unlikely]] {
      shutdown_locked();
      return s;
    }
    store(running_, true);
  }
  // 17.
  s = first_request();
  if (s != Status::Ok) [[unlikely]] {
    shutdown();
    failed_ = DeviceStep::FirstRequest;
  }
  return s;
}

Status IntelGen3Device::initialize_locked() {
  // 4, 5 (sizes): stolen memory and the GTT.
  MemorySources sources;
  sources.bridge = parts_.bridge;
  sources.bridge_function1 = parts_.bridge_function1;
  sources.device = parts_.device_config;
  sources.mmio = parts_.mmio;
  sources.aperture_bytes = parts_.aperture_bytes;
  sources.vtd_active = parts_.vtd_active;
  failed_ = DeviceStep::Memory;
  Status s = probe_memory(chip_, sources, &layout_);
  if (s != Status::Ok) [[unlikely]] return s;
  if (parts_.gtt_table_offset > parts_.gtt_table->length() || layout_.gtt_table_bytes() > parts_.gtt_table->length() - parts_.gtt_table_offset)
      [[unlikely]] {
    return Status::Invalid;
  }
  // 3. The MCHBAR window, for the swizzle detection of step 8 (Gen3 only: Gen2 does not swizzle). Without it the swizzle is unknown and
  // tiled objects' pages stay pinned (9.5).
  failed_ = DeviceStep::Mchbar;
  if (chip_.gen3()) {
    s = mchbar_.enable(parts_.bus_space);
    if (s == Status::Dead) [[unlikely]] return s;
    mchbar_on_ = s == Status::Ok;
  }
  // 7 (first, because the entry writes of step 5 already end in the chipset flush, which on Gen3 writes the flush page).
  failed_ = DeviceStep::FlushPage;
  uint64_t page = 0;
  s = flush_.setup(*parts_.bridge, parts_.bus_space, &page);
  if (s != Status::Ok) [[unlikely]] return s;
  flush_ready_ = true;
  if (chip_.gen3()) {
    driver::IRegisterSpace* window = parts_.windows->map(page, kPage);
    if (!window) [[unlikely]] return Status::Unsupported;
    flush_.attach(*window);
  }
  // 5. The scratch page and every entry the firmware did not populate.
  failed_ = DeviceStep::Gtt;
  find_firmware_range();
  s = gtt_.initialize(*parts_.allocator, layout_, keep_first_, keep_count_);
  if (s != Status::Ok) [[unlikely]] return s;
  gtt_ready_ = true;
  // 6.
  failed_ = DeviceStep::GttEnable;
  s = gtt_.enable(*parts_.bridge, layout_.pgtbl_ctl);
  if (s != Status::Ok) [[unlikely]] return s;
  // 8.
  swizzle_ = chip_.gen2() ? SwizzleModes{} : mchbar_on_ ? detect_swizzle(chip_, *parts_.mmio) : SwizzleModes{Swizzle::Unknown, Swizzle::Unknown};
  // 15.3 (read only; Unsupported on Gen2).
  if (chip_.gen3()) (void)read_render_clocks(chip_, *parts_.bridge, &clocks_);
  // The GGTT address space: page 0 and the firmware's framebuffer are never handed out.
  failed_ = DeviceStep::Gtt;
  const uint64_t mappable = layout_.mappable_bytes(), total = layout_.address_space();
  if (mappable < 16 * kPage || !mappable_space_.reset(0, mappable) || !mappable_space_.reserve(0, kPage)) [[unlikely]] return Status::Invalid;
  if (total > mappable && !upper_space_.reset(mappable, total - mappable)) [[unlikely]] return Status::Invalid;
  s = reserve_range(keep_first_ * kPage, (keep_first_ + keep_count_) * kPage);
  if (s != Status::Ok) [[unlikely]] return s;
  spaces_ready_ = true;
  // 14 (the allocations), then 9 to 13, 15 and 16.
  failed_ = DeviceStep::Allocation;
  s = allocate_buffers();
  if (s != Status::Ok) [[unlikely]] return s;
  s = engine_.init(ring_.view().cast<uint32_t>(), ring_ggtt_, status_.view(), chip_.physical_status_page() ? status_.bus() : status_ggtt_,
                   tlb_ggtt_);
  if (s != Status::Ok) [[unlikely]] return s;
  engine_.set_chipset_flush(&flush_);
  hardware_started_ = true;
  s = restart_hardware(false);
  if (s != Status::Ok) [[unlikely]] return s;
  failed_ = DeviceStep::None;
  return Status::Ok;
}

Status IntelGen3Device::restart_hardware(bool resume) {
  // 9: every fence to 0 (on resume the ones in use are rewritten from the software copy afterwards).
  Status s = clear_fences(chip_, *parts_.mmio);
  if (s != Status::Ok) [[unlikely]] {
    failed_ = DeviceStep::Fences;
    return s;
  }
  if (resume) {
    s = fences_.restore();
    if (s != Status::Ok) [[unlikely]] {
      failed_ = DeviceStep::Fences;
      return s;
    }
  }
  interrupts_.disable_and_clear();             // 10
  (void)clear_error_state(chip_, *parts_.mmio);   // 11 (bits that stay set are masked in EMR by it)
  idle_unused_rings(chip_, *parts_.mmio);       // 12
  s = apply_clock_gating(chip_, *parts_.mmio);  // 13
  if (s != Status::Ok) [[unlikely]] {
    failed_ = DeviceStep::ClockGating;
    return s;
  }
  hang_check_.reset();
  s = engine_.start(false);                     // 15
  if (s != Status::Ok) [[unlikely]] {
    failed_ = DeviceStep::RingStart;
    return s;
  }
  interrupts_.enable();                         // 16: the handler is the fast routine of the instance (or the wait loops' poll())
  return Status::Ok;
}

Status IntelGen3Device::allocate_bound(driver::DmaBuffer& buffer, uint64_t bytes, bool mappable, uint64_t* ggtt) {
  *ggtt = 0;
  const driver::DmaZone zone = chip_.dma_address_bits() > 32 ? driver::DmaZone::Anywhere : driver::DmaZone::Below4G;   // 7 step 2
  if (!buffer.allocate(*parts_.allocator, bytes, kPage, zone)) [[unlikely]] return Status::OutOfMemory;
  buffer.clean();
  const Optional<uint64_t> address = allocate_ggtt(buffer.size(), kPage, mappable);
  if (!address.has_value()) [[unlikely]] {
    buffer.release();
    return Status::NoSpace;
  }
  const Status bound = bind_buffer(buffer, address.value());
  if (bound != Status::Ok) [[unlikely]] {
    release_ggtt(address.value());
    buffer.release();
    return bound == Status::BadArgument ? Status::OutOfMemory : bound;   // BadArgument: memory the chip cannot reach
  }
  *ggtt = address.value();
  return Status::Ok;
}

void IntelGen3Device::release_bound(driver::DmaBuffer& buffer, uint64_t* ggtt) {
  if (*ggtt != 0) {
    (void)gtt_.clear(*ggtt / kPage, buffer.size() / kPage);   // the GPU is stopped: no command uses the entries
    release_ggtt(*ggtt);
    *ggtt = 0;
  }
  buffer.release();
}

Status IntelGen3Device::allocate_buffers() {
  // 14: the status page (a DMA page below 4 GiB addressed physically on Gen2/915/945, a GGTT page on G33/Pineview), the 16 KiB ring, the
  // 256 KiB TLB scratch area on i830/845G, and the kernel's own batch page (mappable: 9.3, batches are treated as fenced).
  if (chip_.physical_status_page()) {
    if (!status_.allocate(*parts_.allocator, kPage, kPage, driver::DmaZone::Below4G)) [[unlikely]] return Status::OutOfMemory;
    status_.clean();
  } else {
    const Status s = allocate_bound(status_, kPage, false, &status_ggtt_);
    if (s != Status::Ok) [[unlikely]] return s;
  }
  Status s = allocate_bound(ring_, kRingBytes, false, &ring_ggtt_);
  if (s != Status::Ok) [[unlikely]] return s;
  if (chip_.tlb_workaround()) {
    s = allocate_bound(tlb_scratch_, kTlbScratchBytes, true, &tlb_ggtt_);
    if (s != Status::Ok) [[unlikely]] return s;
  }
  return allocate_bound(batch_, kPage, true, &batch_ggtt_);
}

Status IntelGen3Device::first_request() {
  intel_mem::IntelMemCommandWriter w(batch_.view().cast<uint32_t>());
  Status s = emit_batch_end(w);
  if (s != Status::Ok) [[unlikely]] return s;
  BatchSubmit batch;
  batch.address = batch_ggtt_;
  batch.bytes = static_cast<uint32_t>(w.count() * 4);
  batch.privilege = BatchPrivilege::Kernel;
  uint32_t seqno = 0;
  s = submit(batch, &seqno, kFirstRequestTimeoutUs);
  if (s != Status::Ok) [[unlikely]] return s;
  return wait(seqno, kFirstRequestTimeoutUs);
}

void IntelGen3Device::shutdown() {
  kernel::ScopedMutex lock(submit_mutex_);
  shutdown_locked();
}

void IntelGen3Device::shutdown_locked() {
  if (hardware_started_) {
    (void)engine_.stop();
    interrupts_.disable_and_clear();
    // The ring registers are cleared so that the streamer no longer reads the pages given back below (10.2 start step 1).
    parts_.mmio->write32(reg::kRingCtl, 0);
    (void)parts_.mmio->read32(reg::kRingCtl);
    parts_.mmio->write32(reg::kRingHead, 0);
    parts_.mmio->write32(reg::kRingTail, 0);
  }
  hardware_started_ = false;
  store(running_, false);
  store(suspended_, false);
  if (gtt_ready_) {
    release_bound(batch_, &batch_ggtt_);
    release_bound(tlb_scratch_, &tlb_ggtt_);
    release_bound(ring_, &ring_ggtt_);
    release_bound(status_, &status_ggtt_);
    gtt_.release();   // the remaining entries point at the scratch page or the firmware's framebuffer
  }
  batch_.release();
  tlb_scratch_.release();
  ring_.release();
  status_.release();
  spaces_ready_ = false;
  gtt_ready_ = false;
  if (flush_ready_) flush_.release(*parts_.bridge);
  flush_ready_ = false;
  if (mchbar_on_) mchbar_.disable();
  mchbar_on_ = false;
}

Optional<uint64_t> IntelGen3Device::allocate_ggtt(uint64_t bytes, uint64_t alignment, bool mappable) {
  if (!spaces_ready_ || bytes == 0 || (bytes & (kPage - 1)) != 0) [[unlikely]] return {};
  if (alignment < kPage) alignment = kPage;
  if (!mappable && layout_.address_space() > layout_.mappable_bytes()) {
    const Optional<uint64_t> high = upper_space_.allocate(bytes, alignment);
    if (high.has_value()) return high;
  }
  return mappable_space_.allocate(bytes, alignment);
}

void IntelGen3Device::release_ggtt(uint64_t address) {
  if (address < layout_.mappable_bytes()) {
    (void)mappable_space_.release(address);
  } else {
    (void)upper_space_.release(address);
  }
}

Status IntelGen3Device::bind_buffer(const driver::DmaBuffer& buffer, uint64_t ggtt) {
  if ((ggtt & (kPage - 1)) != 0 || buffer.size() == 0 || (buffer.size() & (kPage - 1)) != 0) [[unlikely]] return Status::BadArgument;
  const uint64_t first = ggtt / kPage, count = buffer.size() / kPage;
  if (first > gtt_.entries() || count > gtt_.entries() - first) [[unlikely]] return Status::BadArgument;
  uint64_t pages[kBindChunk];
  for (uint64_t done = 0; done < count;) {
    const uint64_t n = count - done < kBindChunk ? count - done : kBindChunk;
    for (uint64_t i = 0; i < n; ++i) pages[i] = buffer.bus() + (done + i) * kPage;
    const Status s = gtt_.bind(first + done, ArrayView<const uint64_t>(pages, n), GttCache::Cached);
    if (s != Status::Ok) [[unlikely]] return s;
    done += n;
  }
  return Status::Ok;
}

bool IntelGen3Device::reserve_ggtt(uint64_t address, uint64_t bytes) {
  if (!spaces_ready_ || bytes == 0 || ((address | bytes) & (kPage - 1)) != 0 || bytes > layout_.address_space() ||
      address > layout_.address_space() - bytes) [[unlikely]]
    return false;
  const uint64_t mappable = layout_.mappable_bytes();
  if (address < mappable) return address + bytes <= mappable && mappable_space_.reserve(address, bytes);
  return upper_space_.reserve(address, bytes);
}

Status IntelGen3Device::unbind(uint64_t ggtt, uint64_t bytes) {
  if (((ggtt | bytes) & (kPage - 1)) != 0 || bytes == 0) [[unlikely]] return Status::BadArgument;
  const uint64_t first = ggtt / kPage, count = bytes / kPage;
  if (first > gtt_.entries() || count > gtt_.entries() - first) [[unlikely]] return Status::BadArgument;
  return gtt_.clear(first, count);
}

bool IntelGen3Device::poll() {
  kernel::ScopedMutex lock(poll_mutex_);
  if (!load(running_) || load(suspended_)) return false;
  const InterruptReport report = interrupts_.handle(this);
  if ((report.eir & reg::kErrInstruction) != 0) [[unlikely]] store(error_pending_, true);   // 14.2: the streamer stopped
  return report.ours;
}

Status IntelGen3Device::submit(const BatchSubmit& batch, uint32_t* seqno, uint64_t timeout_us) {
  *seqno = 0;
  kernel::ScopedMutex lock(submit_mutex_);
  if (load(lost_)) [[unlikely]] return Status::Dead;
  if (!hardware_started_ || load(suspended_)) [[unlikely]] return Status::NotReady;
  Status s = engine_.submit(batch, seqno);
  if (s == Status::NoSpace) {
    s = engine_.wait_for_space(engine_.request_dwords(batch), timeout_us);
    if (s == Status::Dead) [[unlikely]] store(lost_, true);
    if (s != Status::Ok) [[unlikely]] return s;
    s = engine_.submit(batch, seqno);
  }
  // A failure past the argument checks (a failed chipset flush, an all-ones device) leaves the engine refusing requests: the device is lost.
  if (s != Status::Ok && s != Status::BadArgument && s != Status::NoSpace) [[unlikely]] store(lost_, true);
  return s;
}

bool IntelGen3Device::was_abandoned(uint32_t seqno) const {
  const uint32_t n = guilty_count_ < kGuiltyRemembered ? guilty_count_ : kGuiltyRemembered;
  for (uint32_t i = 0; i < n; ++i)
    if (guilty_[i] == seqno) return true;
  return false;
}

Status IntelGen3Device::recover_locked() {
  // 14.3, 15.2: record which request is guilty (the first that has not completed), reset, restart past it.
  const uint32_t guilty = engine_.completed() + 1;
  ErrorState state;
  capture_error_state(chip_, *parts_.mmio, engine_, &state);
  ResetParts p;
  p.chip = &chip_;
  p.mmio = parts_.mmio;
  p.bridge = parts_.bridge;
  p.device_config = parts_.device_config;
  p.time = parts_.time;
  p.engine = &engine_;
  p.interrupts = &interrupts_;
  p.gtt = &gtt_;
  p.fences = &fences_;
  p.display = parts_.display_reset;
  p.saved_pgtbl_ctl = layout_.pgtbl_ctl;
  const Status s = reset_and_recover(p);
  hang_check_.reset();
  store(error_pending_, false);
  ++recoveries_;
  if (static_cast<int32_t>(engine_.last_submitted() - guilty) >= 0) guilty_[guilty_count_++ % kGuiltyRemembered] = guilty;
  if (s != Status::Ok) [[unlikely]] store(lost_, true);
  return s;
}

Status IntelGen3Device::wait(uint32_t seqno, uint64_t timeout_us) {
  driver::ITimeSource& time = *parts_.time;
  const uint64_t start = time.now_us();
  interrupts_.add_waiter();   // 14.1 step 4: the user interrupt unmasked while somebody waits
  Status result = Status::Timeout;
  for (;;) {
    (void)poll();
    {
      kernel::ScopedMutex lock(submit_mutex_);
      if (was_abandoned(seqno)) {
        result = Status::Invalid;
        break;
      }
      if (engine_.passed(seqno)) {
        result = Status::Ok;
        break;
      }
      if (load(lost_) || !hardware_started_) [[unlikely]] {
        result = Status::Dead;
        break;
      }
      if (!load(suspended_)) {
        const bool outstanding = !engine_.passed(engine_.last_submitted());
        const bool hung = hang_check_.sample(time.now_us(), outstanding, engine_.completed(), parts_.mmio->read32(reg::kActhd),
                                             parts_.mmio->read32(reg::kRingHead));
        if (hung || load(error_pending_)) [[unlikely]] (void)recover_locked();
      }
    }
    if (time.now_us() - start >= timeout_us) break;
    time.delay_us(kWaitPollUs);
  }
  interrupts_.remove_waiter();
  return result;
}

Status IntelGen3Device::suspend(uint64_t drain_timeout_us) {
  // 15.4: drain, stop, mask.
  uint32_t last = 0;
  {
    kernel::ScopedMutex lock(submit_mutex_);
    if (!hardware_started_ || load(suspended_)) [[unlikely]] return Status::NotReady;
    last = engine_.last_submitted();
  }
  if (!load(lost_)) {
    const Status drained = wait(last, drain_timeout_us);
    if (drained == Status::Timeout) [[unlikely]] return Status::Timeout;
  }
  kernel::ScopedMutex lock(submit_mutex_);
  (void)engine_.stop();
  interrupts_.disable_and_clear();
  store(suspended_, true);
  return Status::Ok;
}

Status IntelGen3Device::resume() {
  kernel::ScopedMutex lock(submit_mutex_);
  if (!hardware_started_ || !load(suspended_)) [[unlikely]] return Status::NotReady;
  // 7 resume subset: 6 (GTT enable) with every entry rewritten, then 9 to 16 with the fences in use rewritten.
  Status s = gtt_.enable(*parts_.bridge, layout_.pgtbl_ctl);
  if (s == Status::Ok) s = gtt_.restore();
  if (s == Status::Ok) s = restart_hardware(true);
  if (s != Status::Ok) [[unlikely]] {
    failed_ = DeviceStep::Resume;
    store(lost_, true);
    return s;
  }
  store(suspended_, false);
  store(lost_, false);
  return Status::Ok;
}

}  // namespace hardware::intel_gen3
