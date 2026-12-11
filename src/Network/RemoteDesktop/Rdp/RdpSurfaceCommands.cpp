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

#include "Network/RemoteDesktop/Rdp/RdpSurfaceCommands.hpp"
#include "Kernel/Sync.hpp"
#include "Network/RemoteDesktop/Rdp/RdpCodecs.hpp"
#include "Network/RemoteDesktop/Rdp/RdpNsc.hpp"
#include "Utility/ByteStream.hpp"

namespace network::remote::rdp {

namespace {
constexpr uint16_t kCmdSetSurfaceBits = 0x0001, kCmdFrameMarker = 0x0004, kCmdStreamSurfaceBits = 0x0006;
constexpr uint8_t kExHeaderPresent = 0x01;
constexpr uint32_t kMaxSide = 8192;
// CODEC_GUID_NSCODEC {CA8D1BB9-000F-154F-589F-AE2D1A87E2D6} and CODEC_GUID_REMOTEFX {76772F12-BD72-4463-AFB3-B73C9C6F7886}, as sent.
constexpr uint8_t kNscGuid[16] = {0xB9, 0x1B, 0x8D, 0xCA, 0x0F, 0x00, 0x4F, 0x15, 0x58, 0x9F, 0xAE, 0x2D, 0x1A, 0x87, 0xE2, 0xD6};
constexpr uint8_t kRfxGuid[16] = {0x12, 0x2F, 0x77, 0x76, 0x72, 0xBD, 0x63, 0x44, 0xAF, 0xB3, 0xB7, 0x3C, 0x9C, 0x6F, 0x78, 0x86};
}  // namespace

SurfaceCommands::SurfaceCommands(allocators::IAllocator& allocator) : allocator_(allocator), rfx_(allocator), nsc_scratch_(allocator), picture_(allocator) {}

bool SurfaceCommands::write_bitmap_codecs(ByteBuffer* b) {
  bool ok = b->put8(2);   // bitmapCodecCount
  // NSCodec: TS_NSCODEC_CAPABILITYSET (fAllowDynamicFidelity, fAllowSubsampling, colorLossLevel).
  ok = ok && b->append(ConstByteView(kNscGuid, 16)) && b->put8(kCodecNsc) && b->put16(3) && b->put8(1) && b->put8(1) && b->put8(3);
  // RemoteFX: TS_RFX_CLNT_CAPS_CONTAINER with TS_RFX_CAPS, one TS_RFX_CAPSET and its two TS_RFX_ICAPs (RLGR1 and RLGR3; flags 0: the server
  // may use video mode, and image mode is taken too).
  ok = ok && b->append(ConstByteView(kRfxGuid, 16)) && b->put8(kCodecRfx) && b->put16(49);
  ok = ok && b->put32(49) && b->put32(1) /* CARDP_CAPS_CAPTURE_NON_CAC */ && b->put32(37);
  ok = ok && b->put16(0xCBC0) && b->put32(8) && b->put16(1);
  ok = ok && b->put16(0xCBC1) && b->put32(29) && b->put8(1) && b->put16(0xCFC0) && b->put16(2) && b->put16(8);
  static constexpr uint8_t kEntropies[] = {0x01 /* RLGR1 */, 0x04 /* RLGR3 */};
  for (uint8_t entropy : kEntropies)
    ok = ok && b->put16(0x0100) && b->put16(64) && b->put8(0) && b->put8(1) /* CLW_COL_CONV_ICT */ && b->put8(1) /* CLW_XFORM_DWT_53_A */ && b->put8(entropy);
  return ok;
}

SurfaceCommands::Status SurfaceCommands::handle(ConstByteView commands, RemoteFramebuffer& framebuffer, const uint32_t* palette) {
  ByteReader r(commands);
  while (!r.at_end()) {
    const uint16_t type = r.le16();
    if (!r.ok()) [[unlikely]] return Status::Corrupt;
    if (type == kCmdFrameMarker) {
      const uint16_t action = r.le16();
      const uint32_t id = r.le32();
      if (!r.ok() || action > 1) [[unlikely]] return Status::Corrupt;
      (action == 0 ? frame_begun_ : frame_ended_) = id;   // SURFACECMD_FRAMEACTION_BEGIN 0, _END 1
      continue;
    }
    if (type != kCmdSetSurfaceBits && type != kCmdStreamSurfaceBits) [[unlikely]] return Status::Corrupt;
    uint64_t used = 0;
    const Status s = bits(r.rest(), framebuffer, palette, &used);
    if (s != Status::Ok) [[unlikely]] return s;
    (void)r.skip(used);
  }
  return Status::Ok;
}

SurfaceCommands::Status SurfaceCommands::bits(ConstByteView command, RemoteFramebuffer& fb, const uint32_t* palette, uint64_t* used) {
  ByteReader r(command);
  const uint16_t left = r.le16(), top = r.le16(), right = r.le16(), bottom = r.le16();
  const uint8_t bpp = r.u8(), flags = r.u8();
  r.u8();
  const uint8_t codec = r.u8();
  const uint16_t width = r.le16(), height = r.le16();
  const uint32_t length = r.le32();
  if (flags & kExHeaderPresent) (void)r.skip(24);   // TS_COMPRESSED_BITMAP_HEADER_EX: a time stamp
  const ConstByteView data = r.take(length);
  if (!r.ok()) [[unlikely]] return Status::Corrupt;
  *used = command.size() - r.remaining();
  if (right < left || bottom < top || width > kMaxSide || height > kMaxSide) [[unlikely]] return Status::Corrupt;
  const uint32_t w = right - left < width ? right - left : width, h = bottom - top < height ? bottom - top : height;

  if (codec == kCodecRfx) {
    kernel::ScopedMutex lock(fb.mutex());
    graphics::Surface surface = fb.surface();
    RfxDecoder::Target target{surface.pixels, surface.width, surface.height};
    RfxDecoder::Rect drawn;
    const RfxDecoder::Rect clip{left, top, int32_t{left} + static_cast<int32_t>(w), int32_t{top} + static_cast<int32_t>(h)};
    switch (rfx_.decode(data, target, left, top, clip, &drawn)) {
      case RfxDecoder::Status::Ok: break;
      case RfxDecoder::Status::OutOfMemory: return Status::OutOfMemory;
      default: return Status::Corrupt;
    }
    if (drawn.left < drawn.right && drawn.top < drawn.bottom)
      fb.damage(drawn.left, drawn.top, static_cast<uint32_t>(drawn.right - drawn.left), static_cast<uint32_t>(drawn.bottom - drawn.top));
    return Status::Ok;
  }
  if (codec != kCodecNone && codec != kCodecNsc) [[unlikely]] return Status::Corrupt;   // (a codec that was not offered)
  if (width == 0 || height == 0) return Status::Ok;
  picture_.clear();
  if (!picture_.resize(uint64_t{width} * height)) [[unlikely]] return Status::OutOfMemory;
  if (codec == kCodecNsc) {
    if (bpp != 32 && bpp != 24) [[unlikely]] return Status::Corrupt;
    switch (nsc_decode(data, width, height, nsc_scratch_, picture_.view())) {
      case NscStatus::Ok: break;
      case NscStatus::OutOfMemory: return Status::OutOfMemory;
      default: return Status::Corrupt;
    }
  } else {
    // Uncompressed rows are not padded here: decode_uncompressed (rows padded to 4 bytes, bottom-up) fits when the row is a multiple of 4.
    const uint32_t bytes = bpp == 15 ? 2u : bpp / 8u;
    if (bytes == 0 || (uint64_t{width} * bytes) % 4 != 0) [[unlikely]] return Status::Corrupt;
    if (!decode_uncompressed(data, width, height, bpp, palette, picture_.view())) [[unlikely]] return Status::Corrupt;
  }
  kernel::ScopedMutex lock(fb.mutex());
  if (codec == kCodecNone) {
    (void)fb.put(left, top, w, h, picture_.view(), width);   // (decode_uncompressed made it top-down)
    return Status::Ok;
  }
  for (uint32_t y = 0; y < h; ++y)   // (NSCodec's first row is the bottom one)
    (void)fb.put(left, static_cast<int32_t>(top + y), w, 1, picture_.view().subview(uint64_t{height - 1 - y} * width, width), width);
  return Status::Ok;
}

}  // namespace network::remote::rdp
