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
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaCursor.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaCommandStream.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaCommands.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaEnums.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaRegisters.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/ByteStream.hpp"

namespace hardware::vmw_svga {

namespace {
static_assert(layout::SVGAGBCursorHeader::kBytes == VmwSvgaCursor::kHeaderBytes && layout::SVGAGBCursorHeader::sizeInBytes == 28 &&
              layout::SVGAGBAlphaCursorHeader::kBytes == 16);
static_assert(layout::SVGAFifoCmdDefineAlphaCursor::kBytes == 20 && layout::SVGAFifoCmdDefineCursor::kBytes == 28);
constexpr uint32_t kAlphaCommandBytes = 4 + layout::SVGAFifoCmdDefineAlphaCursor::kBytes;   // 24 (12.5)
constexpr uint32_t kMaskCommandBytes = 4 + layout::SVGAFifoCmdDefineCursor::kBytes;
constexpr uint32_t kOpaqueAlpha = 0x80;

bool hotspot_ok(uint32_t width, uint32_t height, uint32_t hot_x, uint32_t hot_y) { return hot_x < width && hot_y < height; }
}  // namespace

const char* cursor_status_name(CursorStatus status) {
  switch (status) {
    case CursorStatus::Ok: return "ok";
    case CursorStatus::NotStarted: return "cursor not started";
    case CursorStatus::Unsupported: return "no hardware cursor";
    case CursorStatus::BadImage: return "cursor image invalid";
    case CursorStatus::TooLarge: return "cursor image too large";
    case CursorStatus::NoMemory: return "out of memory";
    case CursorStatus::MobFailed: return "cursor MOB failed";
    case CursorStatus::SinkFailed: return "command could not be written";
  }
  return "?";
}

uint64_t cursor_mask_bytes(uint32_t width, uint32_t height, uint32_t depth) {
  const uint64_t words_per_line = (uint64_t{width} * depth + 31) / 32;
  return uint64_t{height} * words_per_line * 4;
}

uint32_t premultiply_argb(uint32_t pixel) {
  const uint32_t a = pixel >> 24;
  // (c * a + 127) / 255 rounded, for each channel: exact for a = 0 and 255.
  auto scale = [a](uint32_t c) { return (c * a + 127) / 255; };
  return a << 24 | scale(pixel >> 16 & 0xFF) << 16 | scale(pixel >> 8 & 0xFF) << 8 | scale(pixel & 0xFF);
}

CursorStatus VmwSvgaCursor::start(const VmwSvgaDeviceInfo& info) {
  kernel::ScopedMutex guard(mutex_);
  started_ = false;
  image_path_ = CursorImagePath::None;
  max_dimension_ = 0;
  max_mob_bytes_ = 0;
  if (mobs_ != nullptr && info.mobs_usable && info.has2(reg::kCap2CursorMob)) {
    max_dimension_ = registers_.read(reg::kRegCursorMaxDimension);
    const uint32_t byte_limit = registers_.read(reg::kRegCursorMaxByteSize);
    max_mob_bytes_ = info.mob_max_bytes;
    if (byte_limit != 0 && byte_limit < max_mob_bytes_) max_mob_bytes_ = byte_limit;
    if (max_dimension_ != 0 && max_mob_bytes_ > kHeaderBytes) image_path_ = CursorImagePath::CursorMob;
  }
  if (image_path_ == CursorImagePath::None && info.has(reg::kCapAlphaCursor)) {
    image_path_ = CursorImagePath::AlphaCommand;
    max_dimension_ = reg::kMaxCursorCmdDimension;
  }
  if (image_path_ == CursorImagePath::None && info.has(reg::kCapCursor)) {
    image_path_ = CursorImagePath::MaskCommand;
    max_dimension_ = reg::kMaxCursorCmdDimension;
  }
  if (info.has2(reg::kCap2ExtraRegs)) position_path_ = CursorPositionPath::Cursor4;
  else if (fifo_ != nullptr && fifo_->has(reg::kFifoCapCursorBypass3) && fifo_->has_register(reg::kFifoCursorCount))
    position_path_ = CursorPositionPath::FifoBypass3;
  else position_path_ = CursorPositionPath::Registers;
  shown_ = nullptr;
  for (VmwSvgaMob*& m : cache_) m = nullptr;
  started_ = true;
  return image_path_ == CursorImagePath::None ? CursorStatus::Unsupported : CursorStatus::Ok;
}

void VmwSvgaCursor::release_mobs_locked(bool send) {
  if (send && mobs_ != nullptr) {
    // The cursor is hidden by then; no source says how to take a cursor MOB back from SVGA_REG_CURSOR_MOBID (Svga.md 19), so the MOB is destroyed
    // as it is, after the hide.
    if (shown_ != nullptr) (void)mobs_->destroy(shown_);
    for (VmwSvgaMob* m : cache_)
      if (m != nullptr) (void)mobs_->destroy(m);
  }
  shown_ = nullptr;
  for (VmwSvgaMob*& m : cache_) m = nullptr;
}

void VmwSvgaCursor::stop() {
  kernel::ScopedMutex guard(mutex_);
  if (!started_) return;
  started_ = false;
  // Hidden first, through the position path in use.
  switch (position_path_) {
    case CursorPositionPath::Cursor4: {
      VmwSvgaRegisterFile::Locked locked(registers_);
      locked.write(reg::kRegCursor4On, reg::kCursorOnHide);
      locked.write(reg::kRegCursor4Submit, 1);
      break;
    }
    case CursorPositionPath::FifoBypass3: (void)fifo_->set_cursor(reg::kCursorOnHide, 0, 0); break;
    case CursorPositionPath::Registers: registers_.write(reg::kRegCursorOn, reg::kCursorOnHide); break;
  }
  release_mobs_locked(true);
}

void VmwSvgaCursor::forget() {
  kernel::ScopedMutex guard(mutex_);
  started_ = false;
  release_mobs_locked(false);
}

uint32_t VmwSvgaCursor::current_mob() const {
  kernel::ScopedMutex guard(mutex_);
  return shown_ != nullptr ? shown_->id : def::kInvalidId;
}

uint32_t VmwSvgaCursor::cached_mobs() const {
  kernel::ScopedMutex guard(mutex_);
  uint32_t n = 0;
  for (VmwSvgaMob* m : cache_) n += m != nullptr ? 1 : 0;
  return n;
}

CursorStatus VmwSvgaCursor::define(ArrayView<const uint32_t> pixels, uint32_t width, uint32_t height, uint32_t hot_x, uint32_t hot_y) {
  kernel::ScopedMutex guard(mutex_);
  if (!started_) [[unlikely]] return CursorStatus::NotStarted;
  if (width == 0 || height == 0 || !hotspot_ok(width, height, hot_x, hot_y) || pixels.size() < uint64_t{width} * height) [[unlikely]]
    return CursorStatus::BadImage;
  if (width > max_dimension_ || height > max_dimension_) [[unlikely]] return CursorStatus::TooLarge;
  switch (image_path_) {
    case CursorImagePath::CursorMob: return define_mob_locked(pixels, width, height, hot_x, hot_y);
    case CursorImagePath::AlphaCommand: return define_alpha_locked(pixels, width, height, hot_x, hot_y);
    case CursorImagePath::MaskCommand: return define_masks_locked(pixels, width, height, hot_x, hot_y);
    case CursorImagePath::None: break;
  }
  return CursorStatus::Unsupported;
}

CursorStatus VmwSvgaCursor::define_mob_locked(ArrayView<const uint32_t> pixels, uint32_t width, uint32_t height, uint32_t hot_x, uint32_t hot_y) {
  const uint64_t image_bytes = uint64_t{width} * height * 4;   // below 2^34 (dimensions checked against a 32-bit register)
  const uint64_t bytes = kHeaderBytes + image_bytes;
  if (bytes > max_mob_bytes_ || image_bytes > UINT32_MAX) [[unlikely]] return CursorStatus::TooLarge;
  // A cached MOB large enough, else a new one (its definition fenced before first use).
  VmwSvgaMob* mob = nullptr;
  uint32_t slot = kCachedMobs;
  for (uint32_t i = 0; i < kCachedMobs; ++i) {
    if (cache_[i] != nullptr && cache_[i]->view().size() >= bytes) {
      mob = cache_[i];
      slot = i;
      break;
    }
  }
  if (mob == nullptr) {
    const MobLifeStatus created = mobs_->create(bytes, &mob);
    if (created == MobLifeStatus::NoMemory) [[unlikely]] return CursorStatus::NoMemory;
    if (created != MobLifeStatus::Ok) [[unlikely]] return CursorStatus::MobFailed;
    uint64_t fence = 0;
    if (fences_.emit(&fence) != FenceEmitStatus::Ok || fences_.wait(fence) != driver::FenceStatus::Done) [[unlikely]] {
      (void)mobs_->destroy(mob);
      return CursorStatus::MobFailed;
    }
  } else {
    cache_[slot] = nullptr;
  }
  ByteView memory = mob->view();
  memory.first(bytes).fill(0);
  ByteWriter out(memory.first(bytes));
  out.le32(def::kAlphaCursor);
  out.le32(hot_x);
  out.le32(hot_y);
  out.le32(width);
  out.le32(height);
  for (uint32_t i = 0; i < 2; ++i) out.le32(0);   // the rest of the 24-byte header union
  out.le32(static_cast<uint32_t>(image_bytes));
  for (uint64_t i = 0; i < uint64_t{width} * height; ++i) out.le32(premultiply_argb(pixels[i]));
  if (!out.ok()) [[unlikely]] {
    (void)mobs_->destroy(mob);
    return CursorStatus::NoMemory;
  }
  driver::dma_clean(memory.first(bytes));
  registers_.write(reg::kRegCursorMobid, mob->id);
  // The MOB shown before goes to the cache (or, with the cache full, is destroyed).
  if (shown_ != nullptr) {
    bool kept = false;
    for (VmwSvgaMob*& m : cache_) {
      if (m == nullptr) {
        m = shown_;
        kept = true;
        break;
      }
    }
    if (!kept) (void)mobs_->destroy(shown_);
  }
  shown_ = mob;
  return CursorStatus::Ok;
}

CursorStatus VmwSvgaCursor::define_alpha_locked(ArrayView<const uint32_t> pixels, uint32_t width, uint32_t height, uint32_t hot_x, uint32_t hot_y) {
  const uint64_t image_bytes = uint64_t{width} * height * 4;
  if (image_bytes > reg::kMaxCursorCmdBytes) [[unlikely]] return CursorStatus::TooLarge;
  const uint64_t total = kAlphaCommandBytes + image_bytes;
  if (in_command_buffers_ && total > kMaxCommandInBufferBytes) [[unlikely]] return CursorStatus::TooLarge;
  ByteBuffer command(allocator_);
  if (!command.put_zeros(total)) [[unlikely]] return CursorStatus::NoMemory;
  ByteWriter out(command.writable_view());
  out.le32(cmd::kDefineAlphaCursor);
  out.le32(0);   // id must be 0
  out.le32(hot_x);
  out.le32(hot_y);
  out.le32(width);
  out.le32(height);
  for (uint64_t i = 0; i < uint64_t{width} * height; ++i) out.le32(premultiply_argb(pixels[i]));
  if (!out.ok()) [[unlikely]] return CursorStatus::NoMemory;
  if (!sink_.submit_commands(command.view())) [[unlikely]] return CursorStatus::SinkFailed;
  return CursorStatus::Ok;
}

CursorStatus VmwSvgaCursor::define_masks_locked(ArrayView<const uint32_t> pixels, uint32_t width, uint32_t height, uint32_t hot_x, uint32_t hot_y) {
  const uint32_t xor_depth = registers_.read(reg::kRegBitsPerPixel) == 32 ? 32 : 1;
  const uint64_t and_bytes = cursor_mask_bytes(width, height, 1), xor_bytes = cursor_mask_bytes(width, height, xor_depth);
  const uint64_t total = kMaskCommandBytes + and_bytes + xor_bytes;
  if (total > kMaxCommandInBufferBytes) [[unlikely]] return CursorStatus::TooLarge;   // one command at most 32 KiB on every path (the FIFO is smaller)
  ByteBuffer command(allocator_);
  if (!command.put_zeros(total)) [[unlikely]] return CursorStatus::NoMemory;
  ByteView all = command.writable_view();
  ByteWriter head(all.first(kMaskCommandBytes));
  head.le32(cmd::kDefineCursor);
  head.le32(0);
  head.le32(hot_x);
  head.le32(hot_y);
  head.le32(width);
  head.le32(height);
  head.le32(1);
  head.le32(xor_depth);
  if (!head.ok()) [[unlikely]] return CursorStatus::NoMemory;
  ByteView and_mask = all.subview(kMaskCommandBytes, and_bytes);
  ByteView xor_mask = all.subview(kMaskCommandBytes + and_bytes, xor_bytes);
  const uint64_t and_line = and_bytes / height, xor_line = xor_bytes / height;
  for (uint32_t y = 0; y < height; ++y) {
    for (uint32_t x = 0; x < width; ++x) {
      const uint32_t p = pixels[uint64_t{y} * width + x];
      const bool opaque = (p >> 24) >= kOpaqueAlpha;
      if (!opaque) and_mask[y * and_line + x / 8] |= static_cast<uint8_t>(0x80u >> (x % 8));
      if (!opaque) continue;
      if (xor_depth == 32) {
        ByteWriter px(xor_mask.subview(y * xor_line + uint64_t{x} * 4, 4));
        px.le32(p & 0x00FFFFFFu);
      } else {
        // A 1-bit XOR mask: set for a light pixel (the mean of the channels at or above half).
        const uint32_t sum = (p >> 16 & 0xFF) + (p >> 8 & 0xFF) + (p & 0xFF);
        if (sum >= 3 * 128) xor_mask[y * xor_line + x / 8] |= static_cast<uint8_t>(0x80u >> (x % 8));
      }
    }
  }
  if (!sink_.submit_commands(command.view())) [[unlikely]] return CursorStatus::SinkFailed;
  return CursorStatus::Ok;
}

CursorStatus VmwSvgaCursor::move(int32_t x, int32_t y, bool visible) {
  kernel::ScopedMutex guard(mutex_);
  if (!started_) [[unlikely]] return CursorStatus::NotStarted;
  const uint32_t on = visible ? reg::kCursorOnShow : reg::kCursorOnHide;
  const uint32_t ux = static_cast<uint32_t>(x), uy = static_cast<uint32_t>(y);
  switch (position_path_) {
    case CursorPositionPath::Cursor4: {
      VmwSvgaRegisterFile::Locked locked(registers_);
      locked.write(reg::kRegCursor4X, ux);
      locked.write(reg::kRegCursor4Y, uy);
      locked.write(reg::kRegCursor4ScreenId, def::kInvalidId);
      locked.write(reg::kRegCursor4On, on);
      locked.write(reg::kRegCursor4Submit, 1);
      return CursorStatus::Ok;
    }
    case CursorPositionPath::FifoBypass3:
      if (!fifo_->set_cursor(on, ux, uy)) [[unlikely]] return CursorStatus::SinkFailed;
      return CursorStatus::Ok;
    case CursorPositionPath::Registers: {
      VmwSvgaRegisterFile::Locked locked(registers_);
      locked.write(reg::kRegCursorX, ux);
      locked.write(reg::kRegCursorY, uy);
      locked.write(reg::kRegCursorOn, on);
      return CursorStatus::Ok;
    }
  }
  return CursorStatus::Unsupported;
}

}  // namespace hardware::vmw_svga
