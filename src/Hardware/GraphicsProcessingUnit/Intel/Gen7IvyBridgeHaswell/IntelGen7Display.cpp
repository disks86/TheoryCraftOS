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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Display.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyPlane.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyPlatform.hpp"

namespace hardware::intel_gen7 {

namespace dlm = intel_display_legacy;
using intel_mem::CacheLevel;
using intel_mem::MemStatus;

namespace {
constexpr uint64_t kPage = 4096;
constexpr uint32_t kBytesPerPixel = 4;   // XRGB8888, the format DisplayLegacy's framebuffer uses
}  // namespace

bool scanout_allowed(const Gen7Variant& variant, CacheLevel cache, ScanoutTiling tiling, uint64_t pitch) {
  return (cache == scanout_cache_level(variant)) & (tiling != ScanoutTiling::Y) & (pitch != 0) &
         ((pitch & (kScanoutPitchAlignment - 1)) == 0);
}

uint64_t scanout_pitch(uint32_t width) {
  return (uint64_t{width} * kBytesPerPixel + kScanoutPitchAlignment - 1) & ~(kScanoutPitchAlignment - 1);
}

dlm::Platform display_platform(const Gen7Variant& variant) {
  if (variant.byt()) return dlm::Platform::Valleyview;
  return variant.hsw() ? dlm::Platform::Haswell : dlm::Platform::IvyBridge;
}

const char* gen7_display_error_name(Gen7DisplayError error) {
  switch (error) {
    case Gen7DisplayError::None: return "none";
    case Gen7DisplayError::BadConfig: return "bad configuration";
    case Gen7DisplayError::NoOutputs: return "no display outputs";
    case Gen7DisplayError::NotIdentified: return "display not identified";
    case Gen7DisplayError::NoPch: return "no PCH";
    case Gen7DisplayError::SharedSideband: return "sideband not shared";
    case Gen7DisplayError::OutOfMemory: return "out of memory";
    case Gen7DisplayError::Device: return "display device";
    case Gen7DisplayError::Gt: return "GT";
    case Gen7DisplayError::WrongState: return "wrong state";
  }
  return "unknown";
}

// ---------------------------------------------------------------- life cycle

void IntelGen7Display::return_tree() {
  const MemStatus st = config_.gt->release_tree();
  if (st != MemStatus::Ok) [[unlikely]] gt_status_ = st;
}

Gen7DisplayError IntelGen7Display::fail(Gen7DisplayError error) {
  error_ = error;
  if (attached_) config_.gt->detach();
  attached_ = false;
  running_ = false;
  const bool had_device = static_cast<bool>(device_);
  device_ = UniquePointer<dlm::IntelDisplayLegacyDisplayDevice>();
  release_scanout();
  // A device that ran its bring-up may have written DEIER = 0 (its interrupts uninstalled): the GT turns its master on again.
  if (had_device) return_tree();
  return error;
}

Gen7DisplayError IntelGen7Display::device_failed() {
  device_error_ = device_->last_error();
  error_ = Gen7DisplayError::Device;
  return error_;
}

void IntelGen7Display::release_scanout() {
  if (bound_) config_.gt->release_scanout(scanout_);
  bound_ = false;
  write_combining_ = false;
  scanout_ = Gen7GgttObject{};
}

Gen7DisplayError IntelGen7Display::start() {
  if (running_) [[unlikely]] return Gen7DisplayError::WrongState;   // the running display stays as it is
  device_error_ = dlm::LegacyDisplayError::None;
  gt_status_ = MemStatus::Ok;
  if (!config_.allocator || !config_.registers || !config_.time || !config_.pci || !config_.gt || config_.max_width == 0 ||
      config_.max_height == 0) [[unlikely]] {
    error_ = Gen7DisplayError::BadConfig;
    return error_;
  }
  // Section 1: the Quanta board has no outputs to drive.
  if (config_.variant.no_display) [[unlikely]] return fail(Gen7DisplayError::NoOutputs);
  // DisplayLegacy 1.2 and 1.4: the display of this device ID, and the PCH behind it.
  const Optional<dlm::Chip> chip = dlm::identify(0x8086, config_.variant.device_id);
  if (!chip.has_value() || chip.value().platform != display_platform(config_.variant)) [[unlikely]]
    return fail(Gen7DisplayError::NotIdentified);
  if (config_.variant.byt() && !config_.shared_sideband) [[unlikely]] return fail(Gen7DisplayError::SharedSideband);
  chip_ = chip.value();
  if (!config_.variant.byt()) {
    chip_.pch = dlm::detect_pch(*config_.pci, chip_);
    if (chip_.pch == dlm::Pch::None) [[unlikely]] return fail(Gen7DisplayError::NoPch);
  }

  dlm::DisplayDeviceConfig dc;
  dc.allocator = config_.allocator;
  dc.registers = config_.registers;
  dc.time = config_.time;
  dc.chip = chip_;
  dc.host = this;
  dc.vbt = config_.vbt;
  dc.pci = config_.pci;
  dc.device = config_.device;
  dc.gt = config_.gt->gt_interrupts();
  dc.vtd = config_.vtd;
  dc.name = config_.name;
  if (dc.gt == nullptr) [[unlikely]] return fail(Gen7DisplayError::BadConfig);
  device_ = UniquePointer<dlm::IntelDisplayLegacyDisplayDevice>::make(*config_.allocator, dc);
  if (!device_) [[unlikely]] return fail(Gen7DisplayError::OutOfMemory);
  if (!device_->initialize()) [[unlikely]] {
    device_error_ = device_->last_error();
    return fail(Gen7DisplayError::Device);
  }
  // The device installed its interrupts (DEIER with the master on, or VLV_IER and VLV_MASTER_IER): its handler takes the tree.
  const MemStatus st = config_.gt->attach(*this);
  if (st != MemStatus::Ok) [[unlikely]] {
    gt_status_ = st;
    device_->shutdown();   // its interrupts uninstalled: fail() gives the tree back to the GT
    return fail(Gen7DisplayError::Gt);
  }
  attached_ = true;
  running_ = true;
  error_ = Gen7DisplayError::None;
  return error_;
}

void IntelGen7Display::stop() {
  if (attached_ && config_.gt) config_.gt->detach();   // waits for a handler call in progress
  attached_ = false;
  if (running_ && device_) {
    device_->shutdown();   // uninstalls the display interrupts: DEIER = 0
    return_tree();
  }
  running_ = false;
  suspended_ = false;
  __atomic_store_n(&service_requested_, false, __ATOMIC_RELEASE);
}

Gen7DisplayError IntelGen7Display::suspend() {
  if (!running_ || suspended_) [[unlikely]] return Gen7DisplayError::WrongState;
  if (attached_) config_.gt->detach();
  attached_ = false;
  suspended_ = true;
  const dlm::DisplayStatus status = device_->suspend();
  return_tree();   // the GT's own suspend follows with its tree
  if (status != dlm::DisplayStatus::Ok) [[unlikely]] return device_failed();
  return Gen7DisplayError::None;
}

Gen7DisplayError IntelGen7Display::resume() {
  if (!running_ || !suspended_) [[unlikely]] return Gen7DisplayError::WrongState;
  suspended_ = false;
  const dlm::DisplayStatus status = device_->resume();
  if (status != dlm::DisplayStatus::Ok) [[unlikely]] {
    return_tree();   // the device may have stopped half-way with DEIER = 0
    return device_failed();
  }
  const MemStatus st = config_.gt->attach(*this);
  if (st != MemStatus::Ok) [[unlikely]] {
    gt_status_ = st;
    return_tree();   // the display keeps its picture; its sets are cleared and the GT keeps its interrupts
    error_ = Gen7DisplayError::Gt;
    return error_;
  }
  attached_ = true;
  return Gen7DisplayError::None;
}

Gen7DisplayError IntelGen7Display::after_gt_reset() {
  if (!running_) [[unlikely]] return Gen7DisplayError::WrongState;
  if (device_->recover_after_reset(dlm::DisplayReset::Gt) != dlm::DisplayStatus::Ok) [[unlikely]] return device_failed();
  return Gen7DisplayError::None;
}

// ---------------------------------------------------------------- interrupt

bool IntelGen7Display::display_interrupt() {
  // The GT's thread half, with its display mutex held: device_ is set before attach and cleared only after detach.
  if (!device_) [[unlikely]] return false;
  const bool ours = device_->handle_interrupt();
  if (ours) __atomic_store_n(&service_requested_, true, __ATOMIC_RELEASE);
  return ours;
}

bool IntelGen7Display::service() {
  if (!running_) return false;
  return device_->service();
}

// ---------------------------------------------------------------- scan-out memory

bool IntelGen7Display::scanout(dlm::ScanoutMemory* out) {
  if (!bound_) {
    const uint64_t pitch = scanout_pitch(config_.max_width);
    // Sections 9 and 12: the chip's scan-out level, linear, a pitch of a multiple of 64 bytes.
    if (!scanout_allowed(config_.variant, scanout_cache_level(config_.variant), ScanoutTiling::Linear, pitch)) [[unlikely]] return false;
    if (pitch > (uint64_t{UINT32_MAX} - (kPage - 1)) / config_.max_height) [[unlikely]] return false;
    const uint64_t bytes = (pitch * config_.max_height + kPage - 1) & ~(kPage - 1);
    const uint32_t alignment = dlm::primary_surface_alignment(chip_.platform, dlm::Tiling::Linear, false, config_.vtd);
    const uint64_t align = alignment > kPage ? alignment : kPage;
    Gen7GgttObject object;
    uint64_t bus = 0;
    if (config_.gt->allocate_scanout(static_cast<uint32_t>(bytes), align, &object, &bus) != MemStatus::Ok) [[unlikely]] return false;
    // The plane's surface register holds a 32-bit GGTT address at the plane's alignment.
    if ((object.ggtt & (align - 1)) != 0 || object.cpu.size() < bytes) [[unlikely]] {
      config_.gt->release_scanout(object);
      return false;
    }
    scanout_ = object;
    bound_ = true;
    write_combining_ = config_.mapper != nullptr && config_.mapper->combine_writes(bus, object.cpu.size());
  }
  out->cpu = scanout_.cpu;
  out->ggtt = scanout_.ggtt;
  return true;
}

}  // namespace hardware::intel_gen7
