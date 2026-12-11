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

// Surface commands (MS-RDPBCGR 2.2.9.2), the fast-path update FASTPATH_UPDATETYPE_SURFCMDS: Set Surface Bits and Stream Surface Bits (a
// TS_BITMAP_DATA_EX for a destination rectangle) and Frame Marker. The client offers them in the Surface Commands capability and its codecs in
// the Bitmap Codecs capability, under codec IDs it chooses: NSCodec (MS-RDPNSC, Rdp/RdpNsc.hpp) as 1 and RemoteFX (MS-RDPRFX,
// Rdp/RdpRfx.hpp) as 3; codec 0 is an uncompressed picture. As in Windows' and FreeRDP's clients, the uncompressed and NSCodec pictures of a
// surface command are bottom-up (their first row is the bottom one); RemoteFX tiles are placed by their indices from the top left.
// Frame markers are taken but not acknowledged: the Frame Acknowledge capability is not offered, so the server waits for no acknowledgement.
#pragma once
#include "Network/RemoteDesktop/RemoteSession.hpp"
#include "Network/RemoteDesktop/Rdp/RdpRfx.hpp"
#include "Utility/ByteBuffer.hpp"

namespace network::remote::rdp {

class SurfaceCommands {
 public:
  explicit SurfaceCommands(allocators::IAllocator& allocator);

  static constexpr uint8_t kCodecNone = 0, kCodecNsc = 1, kCodecRfx = 3;
  // cmdFlags of the Surface Commands capability: SURFCMDS_SET_SURFACE_BITS | SURFCMDS_FRAME_MARKER | SURFCMDS_STREAM_SURFACE_BITS.
  static constexpr uint32_t kCommandFlags = 0x02 | 0x10 | 0x40;
  // The body of the Bitmap Codecs capability set (TS_BITMAPCODECS_CAPABILITYSET after its header): NSCodec and RemoteFX.
  [[nodiscard]] static bool write_bitmap_codecs(ByteBuffer* out);

  enum class Status : uint8_t { Ok, Corrupt, OutOfMemory };
  // The surface commands of one update, drawn into `framebuffer` (its mutex is taken while drawing). `palette`: for an 8-bit picture.
  [[nodiscard]] Status handle(ConstByteView commands, RemoteFramebuffer& framebuffer, const uint32_t* palette);
  // The frame markers seen (for the tests): the last frame begun and ended.
  uint32_t last_frame_begun() const { return frame_begun_; }
  uint32_t last_frame_ended() const { return frame_ended_; }
  // A new connection or activation: RemoteFX's header messages come again.
  void reset() { rfx_.reset(); }

 private:
  Status bits(ConstByteView command, RemoteFramebuffer& framebuffer, const uint32_t* palette, uint64_t* used);

  allocators::IAllocator& allocator_;
  RfxDecoder rfx_;
  List<uint8_t> nsc_scratch_;
  List<uint32_t> picture_;
  uint32_t frame_begun_ = 0, frame_ended_ = 0;
};

}  // namespace network::remote::rdp
