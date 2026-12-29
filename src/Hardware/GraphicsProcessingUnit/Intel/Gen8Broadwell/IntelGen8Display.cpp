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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Display.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyPlane.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyPlatform.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyRegisterMap.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Gt.hpp"

namespace hardware::intel_gen8 {

namespace dlm = intel_display_legacy;
using intel_mem::CacheLevel;
using intel_mem::MemStatus;

namespace {

constexpr uint64_t kPage = 4096;
constexpr uint32_t kBytesPerPixel = 4;            // XRGB8888, the format DisplayLegacy's framebuffer uses (and the widest Gen8 plane format)
constexpr uint32_t kAllOnes = 0xFFFFFFFFu;
constexpr uint32_t kPlaneEnable = 1u << 31;       // DSPCNTR
constexpr uint32_t kPlaneTiled = 1u << 10;        // DSPCNTR: X tiling
constexpr uint32_t kStrideMask = 0x0003FFC0u;     // DSPSTRIDE: bytes, a multiple of 64
constexpr uint32_t kSurfaceMask = 0xFFFFF000u;    // DSPSURF: the 4 KiB aligned GGTT address
constexpr uint32_t kXTileRows = 8;                // an X tile is 512 bytes x 8 rows

uint64_t page_round_up(uint64_t v) { return (v + kPage - 1) & ~(kPage - 1); }

}  // namespace

bool scanout_allowed(CacheLevel cache, ScanoutTiling tiling, uint64_t pitch) {
  return (cache == CacheLevel::DisplayWriteThrough) & (tiling != ScanoutTiling::Y) & (pitch != 0) &
         ((pitch & (kScanoutPitchAlignment - 1)) == 0);
}

uint64_t scanout_pitch(uint32_t width) {
  return (uint64_t{width} * kBytesPerPixel + kScanoutPitchAlignment - 1) & ~(kScanoutPitchAlignment - 1);
}

Gen8FirmwareScanout gen8_read_firmware_scanout(driver::IRegisterSpace& registers, const dlm::Chip& chip, uint64_t address_space) {
  Gen8FirmwareScanout out;
  const bool cherryview = chip.platform == dlm::Platform::Cherryview;
  if (!cherryview && chip.platform != dlm::Platform::Broadwell) [[unlikely]] return out;
  const dlm::RegisterMap map(chip);
  uint64_t low = ~uint64_t{0}, high = 0;
  for (uint8_t pipe = 0; pipe < map.pipes(); ++pipe) {
    const uint32_t control = registers.read32(map.address(dlm::reg::kDspcntr, pipe));
    if (control == kAllOnes || (control & kPlaneEnable) == 0) continue;
    const uint32_t stride = registers.read32(map.address(dlm::reg::kDspstride, pipe)) & kStrideMask;
    const uint32_t surface = registers.read32(map.address(dlm::reg::kDspsurf, pipe)) & kSurfaceMask;
    const uint32_t source = registers.read32(map.address(dlm::reg::kPipesrc, pipe));
    if (stride == 0 || source == kAllOnes) continue;
    const bool tiled = (control & kPlaneTiled) != 0;
    uint64_t rows = (source & 0xFFFu) + 1u;
    uint64_t start_bytes = 0;
    // Where the picture starts inside the surface: DSPOFFSET (Haswell/Broadwell, y << 16 | x for both layouts); DSPTILEOFF (y, x) or
    // the DSPLINOFF byte offset on Cherryview.
    uint32_t xy = 0;
    if (!cherryview) {
      xy = registers.read32(map.address(dlm::reg::kDspoffset, pipe));
    } else if (tiled) {
      xy = registers.read32(map.address(dlm::reg::kDsptileoff, pipe));
    } else {
      start_bytes = registers.read32(map.address(dlm::reg::kDsplinoff, pipe));
    }
    if (xy == kAllOnes) continue;
    const uint32_t y = (xy >> 16) & 0xFFFu, x = xy & 0xFFFu;
    if (tiled) {
      rows = (rows + y + kXTileRows - 1) & ~uint64_t{kXTileRows - 1};   // whole X tiles, x inside the tile row
    } else if (!cherryview) {
      start_bytes = uint64_t{y} * stride + uint64_t{x} * kBytesPerPixel;
    }
    const uint64_t bytes = page_round_up(start_bytes + rows * stride + (tiled ? uint64_t{x} * kBytesPerPixel : 0));
    if (surface >= address_space || bytes > address_space - surface) [[unlikely]] continue;
    low = surface < low ? surface : low;
    high = surface + bytes > high ? surface + bytes : high;
    out.planes |= 1u << pipe;
  }
  if (out.planes == 0) return out;
  out.found = true;
  out.ggtt = low;
  out.bytes = high - low;
  return out;
}

const char* gen8_display_error_name(Gen8DisplayError error) {
  switch (error) {
    case Gen8DisplayError::None: return "none";
    case Gen8DisplayError::BadConfig: return "bad configuration";
    case Gen8DisplayError::NotGen8: return "not a Broadwell or Cherryview display";
    case Gen8DisplayError::NoPch: return "no PCH";
    case Gen8DisplayError::OutOfMemory: return "out of memory";
    case Gen8DisplayError::Gt: return "GT interrupt hand-over";
    case Gen8DisplayError::Device: return "display device";
    case Gen8DisplayError::WrongState: return "wrong state";
  }
  return "unknown";
}

// --- The GT link

MemStatus IntelGen8DisplayGtLink::bind_scanout(uint64_t physical, uint64_t bytes, const intel_mem::GgttPlacement& placement, uint64_t* address) {
  if (!gt_.running()) [[unlikely]] return MemStatus::NotReady;
  intel_mem::IntelMemGgtt& ggtt = gt_.ggtt();
  uint64_t at = 0;
  MemStatus s = ggtt.allocate(bytes, placement, &at);
  if (s != MemStatus::Ok) [[unlikely]] return s;
  s = ggtt.bind_contiguous(at, physical, bytes, placement.cache);
  if (s != MemStatus::Ok) [[unlikely]] {
    (void)ggtt.release(at);
    return s;
  }
  *address = at;
  return MemStatus::Ok;
}

// A GT that stopped (a failed resume) has given its scratch page back: its GGTT is not written any more.
MemStatus IntelGen8DisplayGtLink::unbind_scanout(uint64_t address) {
  if (!gt_.running()) [[unlikely]] return MemStatus::NotReady;
  return gt_.ggtt().release(address);
}

dlm::IGtInterrupts& IntelGen8DisplayGtLink::gt_interrupts() { return gt_.interrupts(); }

MemStatus IntelGen8DisplayGtLink::set_standalone_interrupts(bool standalone) { return gt_.set_standalone_interrupts(standalone); }

// --- The display

Optional<dlm::Chip> IntelGen8Display::identify_chip() const {
  const Optional<dlm::Chip> chip = dlm::identify(kIntelVendor, config_.device_id);
  if (!chip.has_value()) [[unlikely]] return chip;
  const dlm::Platform p = chip.value().platform;
  if (p != dlm::Platform::Broadwell && p != dlm::Platform::Cherryview) [[unlikely]] return Optional<dlm::Chip>{};
  return chip;
}

Gen8FirmwareScanout IntelGen8Display::firmware_scanout() {
  if (!config_.registers) [[unlikely]] return Gen8FirmwareScanout{};
  const Optional<dlm::Chip> chip = identify_chip();
  if (!chip.has_value()) [[unlikely]] return Gen8FirmwareScanout{};
  // The planes' surface registers hold 32-bit GGTT addresses: the range the firmware can have used is the low 4 GiB.
  return gen8_read_firmware_scanout(*config_.registers, chip.value(), uint64_t{1} << 32);
}

void IntelGen8Display::give_back_master() {
  if (gt_ != nullptr && gt_->set_standalone_interrupts(true) != MemStatus::Ok) [[unlikely]] {
    // The device stopped answering: the GT's own waits poll (service(true)), so it keeps working as far as the device lets it.
    error_ = Gen8DisplayError::Gt;
  }
}

Gen8DisplayError IntelGen8Display::fail(Gen8DisplayError error) {
  error_ = error;
  running_ = false;
  device_ = UniquePointer<dlm::IntelDisplayLegacyDisplayDevice>();   // a failed initialize() uninstalled its interrupts itself
  release_scanout();
  give_back_master();
  if (error_ == Gen8DisplayError::Gt && error != Gen8DisplayError::Gt) error_ = error;   // the first cause is the one reported
  return error;
}

void IntelGen8Display::release_scanout() {
  if (bound_ && gt_ != nullptr) (void)gt_->unbind_scanout(scanout_ggtt_);
  bound_ = false;
  scanout_ggtt_ = 0;
  write_combining_ = false;
  scanout_.release();
}

bool IntelGen8Display::start(IntelGen8Gt& gt) {
  if (running_) [[unlikely]] return false;
  link_.emplace(gt);
  return start_on(link_.value()) == Gen8DisplayError::None;
}

Gen8DisplayError IntelGen8Display::start_on(IIntelGen8DisplayGt& gt) {
  if (running_) [[unlikely]] return Gen8DisplayError::WrongState;   // the running display stays as it is
  device_error_ = dlm::LegacyDisplayError::None;
  if (!config_.allocator || !config_.registers || !config_.time || !config_.pci || config_.max_width == 0 || config_.max_height == 0)
      [[unlikely]] {
    error_ = Gen8DisplayError::BadConfig;
    return error_;
  }
  gt_ = &gt;
  // DisplayLegacy 1.2 and 1.4: the display of this device ID, and on Broadwell the PCH behind it.
  const Optional<dlm::Chip> chip = identify_chip();
  if (!chip.has_value()) [[unlikely]] return fail(Gen8DisplayError::NotGen8);
  chip_ = chip.value();
  if (chip_.platform == dlm::Platform::Broadwell) {
    chip_.pch = dlm::detect_pch(*config_.pci, chip_);
    if (chip_.pch == dlm::Pch::None) [[unlikely]] return fail(Gen8DisplayError::NoPch);
  }
  // 14.4: from here the display handler owns the master register (0 until the device's install sets it).
  if (gt.set_standalone_interrupts(false) != MemStatus::Ok) [[unlikely]] return fail(Gen8DisplayError::Gt);

  dlm::DisplayDeviceConfig dc;
  dc.allocator = config_.allocator;
  dc.registers = config_.registers;
  dc.time = config_.time;
  dc.chip = chip_;
  dc.host = this;
  dc.pci = config_.pci;
  dc.device = config_.device;
  dc.gt = &gt.gt_interrupts();
  dc.vtd = config_.vtd;
  dc.name = config_.name;
  device_ = UniquePointer<dlm::IntelDisplayLegacyDisplayDevice>::make(*config_.allocator, dc);
  if (!device_) [[unlikely]] return fail(Gen8DisplayError::OutOfMemory);
  if (!device_->initialize()) [[unlikely]] {
    device_error_ = device_->last_error();
    return fail(Gen8DisplayError::Device);
  }
  running_ = true;
  error_ = Gen8DisplayError::None;
  return error_;
}

void IntelGen8Display::stop() {
  if (running_ && device_) device_->shutdown();   // uninstalls the display interrupts: GEN8_MASTER_IRQ = 0
  if (running_) give_back_master();
  running_ = false;
  __atomic_store_n(&service_requested_, false, __ATOMIC_RELEASE);
}

Gen8DisplayError IntelGen8Display::suspend_display() {
  if (!running_) [[unlikely]] return Gen8DisplayError::WrongState;
  if (device_->suspend() != dlm::DisplayStatus::Ok) [[unlikely]] {
    device_error_ = device_->last_error();
    error_ = Gen8DisplayError::Device;
    return error_;
  }
  return Gen8DisplayError::None;
}

Gen8DisplayError IntelGen8Display::resume_display() {
  if (!running_) [[unlikely]] return Gen8DisplayError::WrongState;
  if (device_->resume() != dlm::DisplayStatus::Ok) [[unlikely]] {
    device_error_ = device_->last_error();
    error_ = Gen8DisplayError::Device;
    return error_;
  }
  return Gen8DisplayError::None;
}

bool IntelGen8Display::handle_interrupt() {
  // Fast routine: no lock, no wait. device_ is set before running_ and cleared only when the instance has detached its line.
  if (!running_ || !device_) [[unlikely]] return false;
  const bool ours = device_->handle_interrupt();
  if (ours) __atomic_store_n(&service_requested_, true, __ATOMIC_RELEASE);
  return ours;
}

bool IntelGen8Display::service() {
  if (!running_) return false;
  return device_->service();
}

bool IntelGen8Display::scanout(dlm::ScanoutMemory* out) {
  if (!bound_) {
    if (gt_ == nullptr) [[unlikely]] return false;
    const uint64_t pitch = scanout_pitch(config_.max_width);
    // Section 12: the display/write-through level, linear, a pitch of a multiple of 64 bytes.
    if (!scanout_allowed(CacheLevel::DisplayWriteThrough, ScanoutTiling::Linear, pitch)) [[unlikely]] return false;
    if (pitch > ~uint64_t{0} / config_.max_height) [[unlikely]] return false;
    const uint64_t bytes = page_round_up(pitch * config_.max_height);
    const uint32_t alignment = dlm::primary_surface_alignment(chip_.platform, dlm::Tiling::Linear, false, config_.vtd);
    const uint64_t align = alignment > kPage ? alignment : kPage;
    if (!scanout_.allocate(*config_.allocator, bytes, kPage, driver::DmaZone::Anywhere)) [[unlikely]] return false;
    intel_mem::GgttPlacement placement;
    placement.mappable = true;
    placement.cache = CacheLevel::DisplayWriteThrough;
    placement.alignment = align;
    uint64_t address = 0;
    if (gt_->bind_scanout(scanout_.bus(), scanout_.size(), placement, &address) != MemStatus::Ok) [[unlikely]] {
      scanout_.release();
      return false;
    }
    // The plane's surface register holds a 32-bit GGTT address at the plane's alignment.
    if (address > 0xFFFFFFFFull - scanout_.size() || (address & (align - 1)) != 0) [[unlikely]] {
      (void)gt_->unbind_scanout(address);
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

UniquePointer<IIntelGen8DisplayPart> gen8_make_display(const Gen8DisplayContext& context) {
  if (!context.allocator) [[unlikely]] return UniquePointer<IIntelGen8DisplayPart>();
  Gen8DisplayConfig config;
  config.allocator = context.allocator;
  config.registers = context.registers;
  config.time = context.time;
  config.pci = context.pci;
  config.device = context.device;
  config.device_id = context.device_id;
  config.mapper = context.mapper;
  config.vtd = context.vtd;
  return UniquePointer<IIntelGen8DisplayPart>::make_as<IntelGen8Display>(*context.allocator, config);
}

}  // namespace hardware::intel_gen8
