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
// The hardware cursor of a VMware SVGA device (Svga.md 12.5).
//
// Image, by the first path the device has:
//   1. Cursor MOB (MOBs usable and SVGA_CAP2_CURSOR_MOB): a MOB holding SVGAGBCursorHeader {type SVGA_ALPHA_CURSOR, {hotspotX, hotspotY, width,
//      height}, sizeInBytes = width * height * 4} and the pixels, then SVGA_REG_CURSOR_MOBID = its id. Width and height within
//      SVGA_REG_CURSOR_MAX_DIMENSION, the MOB within SVGA_REG_MOB_MAX_SIZE (and within SVGA_REG_CURSOR_MAX_BYTE_SIZE when that reads non-zero: Linux does
//      not read it, the unit honours it). A new MOB's definition is fenced before its first use. Up to kCachedMobs MOBs are kept for re-use, as Linux
//      does; the one the device shows is never written.
//   2. SVGA_CMD_DEFINE_ALPHA_CURSOR (SVGA_CAP_ALPHA_CURSOR) {id 0, hotspot, size} + the pixels: at most 1024 per side, 40 KiB of pixels, and the whole
//      command within SVGA_CB_MAX_COMMAND_SIZE (32 KiB) when commands go through command buffers.
//   3. SVGA_CMD_DEFINE_CURSOR (SVGA_CAP_CURSOR) {id 0, hotspot, size, andMaskDepth 1, xorMaskDepth} + AND mask + XOR mask, each scanline padded to 32
//      bits. The XOR mask has the current BITS_PER_PIXEL when that is 32, else 1 bit. A pixel with alpha >= 128 is opaque (AND 0, XOR its colour),
//      any other transparent (AND 1, XOR 0): the unit's mapping of an alpha image onto the two masks. Bits of a 1-bit mask are taken most significant
//      first within each byte (the usual order; no source states it, Svga.md 19).
//   Pixels come in as 0xAARRGGBB with straight alpha and are sent premultiplied (svga_interface.txt, "Cursor"; the same for the cursor MOB, for which
//   no source says otherwise). In memory each is B, G, R, A.
//
// Position (move()), by the first path the device has; each sequence under one hold of the lock the device's group reads need:
//   1. SVGA_CAP2_EXTRA_REGS: CURSOR4_X, CURSOR4_Y, CURSOR4_SCREEN_ID = SVGA3D_INVALID_ID (global coordinates), CURSOR4_ON, CURSOR4_SUBMIT = 1.
//   2. SVGA_FIFO_CAP_CURSOR_BYPASS_3: FIFO CURSOR_ON, CURSOR_X, CURSOR_Y, then CURSOR_COUNT incremented.
//   3. SVGA_REG_CURSOR_X, SVGA_REG_CURSOR_Y, SVGA_REG_CURSOR_ON.
// The coordinates are the hotspot's place in the virtual desktop (screen root included): the registers take the hotspot location.
//
// Thread-safe: one lock; lock order: this lock, the MOB manager's, the fences', the sink's, the FIFO's, the register file's.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaFences.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaFifo.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaIdentify.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaMobs.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaRegisterFile.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::vmw_svga {

enum class CursorImagePath : uint8_t { None, CursorMob, AlphaCommand, MaskCommand };
enum class CursorPositionPath : uint8_t { Cursor4, FifoBypass3, Registers };

enum class CursorStatus : uint8_t {
  Ok,
  NotStarted,
  Unsupported,   // the device has no cursor image path
  BadImage,      // a zero size, a short pixel view, a hotspot outside the image
  TooLarge,      // above the path's limits
  NoMemory,
  MobFailed,     // the cursor MOB could not be created or its definition did not pass
  SinkFailed,
};
const char* cursor_status_name(CursorStatus status);

// The variable part of DEFINE_CURSOR: bytes of one mask of `depth` bits per pixel.
uint64_t cursor_mask_bytes(uint32_t width, uint32_t height, uint32_t depth);
// 0xAARRGGBB with straight alpha to premultiplied.
uint32_t premultiply_argb(uint32_t pixel);

class VmwSvgaCursor {
 public:
  static constexpr uint32_t kCachedMobs = 3;
  static constexpr uint32_t kHeaderBytes = 32;   // SVGAGBCursorHeader

  // `fifo` (SVGA II), `mobs` (guest-backed devices) may be null. `in_command_buffers`: commands go through command buffers (the 32 KiB rule).
  VmwSvgaCursor(allocators::IAllocator& allocator, VmwSvgaRegisterFile& registers, VmwSvgaFifo* fifo, IVmwSvgaCommandSink& sink,
                VmwSvgaFences& fences, VmwSvgaMobs* mobs, bool in_command_buffers)
      : allocator_(allocator), registers_(registers), fifo_(fifo), sink_(sink), fences_(fences), mobs_(mobs), in_command_buffers_(in_command_buffers) {}
  ~VmwSvgaCursor() = default;
  VmwSvgaCursor(const VmwSvgaCursor&) = delete;
  VmwSvgaCursor& operator=(const VmwSvgaCursor&) = delete;

  [[nodiscard]] CursorStatus start(const VmwSvgaDeviceInfo& info);
  // Hides the cursor and destroys the cursor MOBs (shutdown, suspend). The MOBs' memory goes when their fences pass.
  void stop();
  // The device was reset: nothing is sent, the MOBs are left to the MOB manager's release_all().
  void forget();

  // `pixels`: width * height of 0xAARRGGBB, row by row.
  [[nodiscard]] CursorStatus define(ArrayView<const uint32_t> pixels, uint32_t width, uint32_t height, uint32_t hot_x, uint32_t hot_y);
  [[nodiscard]] CursorStatus move(int32_t x, int32_t y, bool visible);

  CursorImagePath image_path() const { return image_path_; }
  CursorPositionPath position_path() const { return position_path_; }
  uint32_t max_dimension() const { return max_dimension_; }
  uint32_t current_mob() const;
  uint32_t cached_mobs() const;

 private:
  [[nodiscard]] CursorStatus define_mob_locked(ArrayView<const uint32_t> pixels, uint32_t width, uint32_t height, uint32_t hot_x, uint32_t hot_y);
  [[nodiscard]] CursorStatus define_alpha_locked(ArrayView<const uint32_t> pixels, uint32_t width, uint32_t height, uint32_t hot_x, uint32_t hot_y);
  [[nodiscard]] CursorStatus define_masks_locked(ArrayView<const uint32_t> pixels, uint32_t width, uint32_t height, uint32_t hot_x, uint32_t hot_y);
  void release_mobs_locked(bool send);

  allocators::IAllocator& allocator_;
  VmwSvgaRegisterFile& registers_;
  VmwSvgaFifo* fifo_;
  IVmwSvgaCommandSink& sink_;
  VmwSvgaFences& fences_;
  VmwSvgaMobs* mobs_;
  bool in_command_buffers_;
  mutable kernel::Mutex mutex_;
  CursorImagePath image_path_ = CursorImagePath::None;
  CursorPositionPath position_path_ = CursorPositionPath::Registers;
  uint32_t max_dimension_ = 0;
  uint32_t max_mob_bytes_ = 0;      // min(MOB_MAX_SIZE, CURSOR_MAX_BYTE_SIZE if non-zero)
  VmwSvgaMob* shown_ = nullptr;     // the MOB the device shows
  VmwSvgaMob* cache_[kCachedMobs] = {};
  bool started_ = false;
};

}  // namespace hardware::vmw_svga
