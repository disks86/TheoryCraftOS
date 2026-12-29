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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6Display.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyPlane.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyPlatform.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6Gt.hpp"

namespace hardware::intel_gen6 {

namespace dlm = intel_display_legacy;
using intel_mem::CacheLevel;
using intel_mem::MemStatus;

namespace {
constexpr uint64_t kPage = 4096;
constexpr uint32_t kBytesPerPixel = 4;   // XRGB8888, the format DisplayLegacy's framebuffer uses
}  // namespace

bool scanout_allowed(CacheLevel cache, ScanoutTiling tiling, uint64_t pitch) {
  return (cache == CacheLevel::Uncached) & (tiling != ScanoutTiling::Y) & (pitch != 0) & ((pitch & (kScanoutPitchAlignment - 1)) == 0);
}

uint64_t scanout_pitch(uint32_t width) {
  return (uint64_t{width} * kBytesPerPixel + kScanoutPitchAlignment - 1) & ~(kScanoutPitchAlignment - 1);
}

const char* gen6_display_error_name(Gen6DisplayError error) {
  switch (error) {
    case Gen6DisplayError::None: return "none";
    case Gen6DisplayError::BadConfig: return "bad configuration";
    case Gen6DisplayError::NotSandyBridge: return "not a Sandy Bridge display";
    case Gen6DisplayError::NoPch: return "no PCH";
    case Gen6DisplayError::OutOfMemory: return "out of memory";
    case Gen6DisplayError::Device: return "display device";
    case Gen6DisplayError::WrongState: return "wrong state";
  }
  return "unknown";
}

// --- The GT link

MemStatus IntelGen6DisplayGtLink::bind_scanout(uint64_t physical, uint64_t bytes, const intel_mem::GgttPlacement& placement, uint64_t* address) {
  return gt_.bind_contiguous(physical, bytes, placement.cache, placement, address);
}

MemStatus IntelGen6DisplayGtLink::unbind_scanout(uint64_t address, uint64_t bytes) { return gt_.unbind(address, bytes); }

void IntelGen6DisplayGtLink::attach_display(IIntelGen6DisplayInterrupt* display) { gt_.interrupts().attach_display(display); }

MemStatus IntelGen6DisplayGtLink::set_master(bool on) { return gt_.interrupts().set_master(on); }

// --- The display

Gen6DisplayError IntelGen6Display::fail(Gen6DisplayError error) {
  error_ = error;
  if (attached_) config_.gt->attach_display(nullptr);
  attached_ = false;
  running_ = false;
  device_ = UniquePointer<dlm::IntelDisplayLegacyDisplayDevice>();
  release_scanout();
  if (config_.gt) master_on();
  return error;
}

void IntelGen6Display::master_on() { (void)config_.gt->set_master(true); }

void IntelGen6Display::release_scanout() {
  if (bound_) (void)config_.gt->unbind_scanout(scanout_ggtt_, scanout_.size());
  bound_ = false;
  scanout_ggtt_ = 0;
  write_combining_ = false;
  scanout_.release();
}

Gen6DisplayError IntelGen6Display::start() {
  if (running_) [[unlikely]] return Gen6DisplayError::WrongState;   // the running display stays as it is
  device_error_ = dlm::LegacyDisplayError::None;
  if (!config_.allocator || !config_.registers || !config_.time || !config_.pci || !config_.gt || config_.max_width == 0 ||
      config_.max_height == 0) [[unlikely]] {
    error_ = Gen6DisplayError::BadConfig;
    return error_;
  }
  // DisplayLegacy 1.2 and 1.4: the display of this device ID, and the PCH behind it.
  const Optional<dlm::Chip> chip = dlm::identify(0x8086, config_.device_id);
  if (!chip.has_value() || chip.value().platform != dlm::Platform::SandyBridge) [[unlikely]] return fail(Gen6DisplayError::NotSandyBridge);
  chip_ = chip.value();
  chip_.pch = dlm::detect_pch(*config_.pci, chip_);
  if (chip_.pch == dlm::Pch::None) [[unlikely]] return fail(Gen6DisplayError::NoPch);

  dlm::DisplayDeviceConfig dc;
  dc.allocator = config_.allocator;
  dc.registers = config_.registers;
  dc.time = config_.time;
  dc.chip = chip_;
  dc.host = this;
  dc.pci = config_.pci;
  dc.device = config_.device;
  dc.gt = nullptr;   // the GT bank is the GT fast routine's (see the header)
  dc.vtd = config_.vtd;
  dc.name = config_.name;
  device_ = UniquePointer<dlm::IntelDisplayLegacyDisplayDevice>::make(*config_.allocator, dc);
  if (!device_) [[unlikely]] return fail(Gen6DisplayError::OutOfMemory);
  if (!device_->initialize()) [[unlikely]] {
    device_error_ = device_->last_error();
    return fail(Gen6DisplayError::Device);
  }
  config_.gt->attach_display(this);
  attached_ = true;
  // The device's interrupt installation wrote DEIER with the master on; make sure of it (a failed step may have left it off).
  master_on();
  running_ = true;
  error_ = Gen6DisplayError::None;
  return error_;
}

void IntelGen6Display::stop() {
  if (attached_ && config_.gt) config_.gt->attach_display(nullptr);
  attached_ = false;
  if (running_ && device_) {
    device_->shutdown();   // uninstalls the display interrupts: DEIER = 0
    master_on();
  }
  running_ = false;
  __atomic_store_n(&service_requested_, false, __ATOMIC_RELEASE);
}

Gen6DisplayError IntelGen6Display::suspend() {
  if (!running_) [[unlikely]] return Gen6DisplayError::WrongState;
  config_.gt->attach_display(nullptr);
  attached_ = false;
  const dlm::DisplayStatus status = device_->suspend();
  master_on();   // the GT's own suspend follows and turns it off itself
  if (status != dlm::DisplayStatus::Ok) [[unlikely]] {
    device_error_ = device_->last_error();
    error_ = Gen6DisplayError::Device;
    return error_;
  }
  return Gen6DisplayError::None;
}

Gen6DisplayError IntelGen6Display::resume() {
  if (!running_) [[unlikely]] return Gen6DisplayError::WrongState;
  const dlm::DisplayStatus status = device_->resume();
  config_.gt->attach_display(this);
  attached_ = true;
  master_on();
  if (status != dlm::DisplayStatus::Ok) [[unlikely]] {
    device_error_ = device_->last_error();
    error_ = Gen6DisplayError::Device;
    return error_;
  }
  return Gen6DisplayError::None;
}

Gen6DisplayError IntelGen6Display::after_gt_reset() {
  if (!running_) [[unlikely]] return Gen6DisplayError::WrongState;
  if (device_->recover_after_reset(dlm::DisplayReset::Gt) != dlm::DisplayStatus::Ok) [[unlikely]] {
    device_error_ = device_->last_error();
    error_ = Gen6DisplayError::Device;
    return error_;
  }
  master_on();
  return Gen6DisplayError::None;
}

bool IntelGen6Display::display_interrupt() {
  // Fast routine: no lock, no wait. device_ is set before attach and cleared only after detach.
  if (!device_) [[unlikely]] return false;
  const bool ours = device_->handle_interrupt();
  if (ours) __atomic_store_n(&service_requested_, true, __ATOMIC_RELEASE);
  return ours;
}

bool IntelGen6Display::service() {
  if (!running_) return false;
  return device_->service();
}

bool IntelGen6Display::scanout(dlm::ScanoutMemory* out) {
  if (!bound_) {
    const uint64_t pitch = scanout_pitch(config_.max_width);
    // Section 12: uncached, linear, a pitch of a multiple of 64 bytes.
    if (!scanout_allowed(CacheLevel::Uncached, ScanoutTiling::Linear, pitch)) [[unlikely]] return false;
    if (pitch > ~uint64_t{0} / config_.max_height) [[unlikely]] return false;
    const uint64_t bytes = (pitch * config_.max_height + kPage - 1) & ~(kPage - 1);
    const uint32_t alignment = dlm::primary_surface_alignment(chip_.platform, dlm::Tiling::Linear, false, config_.vtd);
    const uint64_t align = alignment > kPage ? alignment : kPage;
    if (!scanout_.allocate(*config_.allocator, bytes, kPage, driver::DmaZone::Anywhere)) [[unlikely]] return false;
    intel_mem::GgttPlacement placement;
    placement.mappable = true;
    placement.cache = CacheLevel::Uncached;
    placement.alignment = align;
    uint64_t address = 0;
    if (config_.gt->bind_scanout(scanout_.bus(), scanout_.size(), placement, &address) != MemStatus::Ok) [[unlikely]] {
      scanout_.release();
      return false;
    }
    // The plane's surface register holds a 32-bit GGTT address at the plane's alignment.
    if (address > 0xFFFFFFFFull - scanout_.size() || (address & (align - 1)) != 0) [[unlikely]] {
      (void)config_.gt->unbind_scanout(address, scanout_.size());
      scanout_.release();
      return false;
    }
    bound_ = true;
    scanout_ggtt_ = address;
    scanout_.clean();   // the zeroed picture (allocate() cleared it) reaches memory before the plane fetches it
    write_combining_ = config_.mapper != nullptr && config_.mapper->combine_writes(scanout_.bus(), scanout_.size());
  }
  out->cpu = scanout_.view();
  out->ggtt = static_cast<uint32_t>(scanout_ggtt_);
  return true;
}

}  // namespace hardware::intel_gen6
