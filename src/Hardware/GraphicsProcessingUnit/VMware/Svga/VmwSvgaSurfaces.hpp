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

// Surfaces of a VMware SVGA device (Svga.md 9.5, 11.1).
//
// Guest-backed (VmwSvgaGbSurfaces): the define variant follows Linux's choice (11.1): DEFINE_GB_SURFACE when arraySize is 0, else _V2 (SM 4.0), _V3
// (SM 4.1: 64-bit flags, sample pattern, quality level) or _V4 (SM 5: buffer stride). Refused as Linux refuses them: arraySize > 0 without SM 4.0, above
// 512 (2048 with SM 5); upper flag bits, multisampling, a pattern or a quality level without SM 4.1; a buffer stride without SM 5. One departure: Linux
// sends V1 for arraySize 0 even when the request carries what only V3/V4 can say, which drops it; the unit refuses such a request (BadFlags) rather
// than define a different surface than was asked for. Bits from 41 up are refused (Svga.Enums.md: their meaning is not known), and SCREENTARGET with
// any flag of the 2021 header's SCREENTARGET_DISALLOWED_MASK. The backing is a MOB of surface_backing_bytes() bound with BIND_GB_SURFACE; after the
// CPU wrote it, UPDATE_GB_SURFACE / UPDATE_GB_IMAGE; before the CPU reads it, READBACK_GB_SURFACE / _IMAGE / _IMAGE_PARTIAL and a fence; to drop the
// backing, READBACK or INVALIDATE_GB_SURFACE then BIND {sid, SVGA3D_INVALID_ID}; then DESTROY_GB_SURFACE, then the MOB.
//
// Host-backed (VmwSvgaHostSurfaces, legacy 3D): SURFACE_DEFINE, or _V2 when a multisample count or an autogen filter is given, with one SVGA3dSize per
// mip of each face (six faces with the same mip count for a cube map, else face 0 only); SURFACE_DMA {guest image, host image, transfer} + copy boxes +
// the suffix {12, maximumOffset, flags (DISCARD bit 0, UNSYNCHRONIZED bit 1)}; SURFACE_DESTROY. The guest buffer of a DMA stays the caller's until
// the fence the call returns has passed.
//
// Surface ids: below the entries of the surface OTable (32768) for guest-backed surfaces; below 4096 for host-backed ones (no source gives a limit,
// Svga.md 11.1 calls them small integers). A DMA box must lie inside its mip image (in pixels): the device's handling of one outside is not described. Thread-safe: one lock around the bookkeeping and the commands of one call; lock order: this lock, the MOB
// manager's, the fences', the sink's.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaCommandStream.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaEnums.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaFences.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaIdPool.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaIdentify.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaMobs.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaSurfaceLayout.hpp"
#include "Kernel/Sync.hpp"
#include "ObjectContainer/Hive.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::vmw_svga {

enum class SurfaceOpStatus : uint8_t {
  Ok,
  NotStarted,     // start() did not run, or the device has no such surfaces
  Unsupported,    // a feature the device's shader model does not have
  BadFlags,       // flags the unit does not send (bits 41 and up, a SCREENTARGET combination the header forbids, V3/V4 features with arraySize 0)
  BadSize,        // the layout refuses the description (format, sizes, mips, an image outside the surface)
  TooLarge,       // an array too long, a backing above what a MOB can hold
  NoId,
  NoMemory,
  NotLive,        // not a live surface of this manager
  NotBound,       // an update or readback of a surface whose backing is not bound
  SinkFailed,
  FenceFailed,
};
const char* surface_op_status_name(SurfaceOpStatus status);

enum class GbSurfaceVariant : uint8_t { V1, V2, V3, V4 };

struct GbSurfaceParams {
  SurfaceDescription desc;          // format, 64-bit flags, size, mips, arraySize, multisampleCount
  uint32_t multisample_pattern = 0; // SVGA3dMSPattern
  uint32_t quality_level = 0;       // SVGA3dMSQualityLevel
  uint32_t buffer_byte_stride = 0;
  uint32_t autogen_filter = 0;      // SVGA3dTextureFilter
};

// Bits the 2021 header forbids together with SVGA3D_SURFACE_SCREENTARGET (Svga.Enums.md, "Surface flags").
inline constexpr uint64_t kScreenTargetDisallowed =
    uint64_t{def::kSurfaceCubemap} | def::kSurfaceAutogenmipmaps | def::kSurfaceVolume | def::kSurface1d | def::kSurfaceBindVertexBuffer |
    def::kSurfaceBindIndexBuffer | def::kSurfaceBindConstantBuffer | def::kSurfaceBindDepthStencil | def::kSurfaceBindStreamOutput |
    def::kSurfaceInactive | def::kSurfaceStagingUpload | def::kSurfaceStagingDownload | def::kSurfaceHintIndirectUpdate | def::kSurfaceTransferFromBuffer |
    def::kSurfaceTransferToBuffer | def::kSurfaceReserved1 | def::kSurfaceMultisample | def::kSurfaceBindUaview | def::kSurfaceBindRawViews |
    def::kSurfaceBufferStructured | def::kSurfaceDrawindirectArgs | def::kSurfaceResourceClamp;
inline constexpr uint64_t kSurfaceUnknownBits = ~((uint64_t{1} << 41) - 1);   // bits 41 and up

// The variant 11.1 picks, or why none fits.
[[nodiscard]] SurfaceOpStatus choose_gb_surface_variant(ShaderModel model, const GbSurfaceParams& params, GbSurfaceVariant& out);
// The commands, written whole or not at all.
bool write_define_gb_surface(VmwSvgaCommandWriter& writer, GbSurfaceVariant variant, uint32_t sid, const GbSurfaceParams& params);
bool write_bind_gb_surface(VmwSvgaCommandWriter& writer, uint32_t sid, uint32_t mob_id);   // def::kInvalidId unbinds
bool write_gb_surface_command(VmwSvgaCommandWriter& writer, uint32_t id, uint32_t sid);    // UPDATE / READBACK / INVALIDATE / DESTROY _GB_SURFACE
struct SurfaceBox {
  uint32_t x = 0, y = 0, z = 0, w = 0, h = 0, d = 0;
};
bool write_update_gb_image(VmwSvgaCommandWriter& writer, uint32_t sid, uint32_t face, uint32_t mip, const SurfaceBox& box);
bool write_gb_image_command(VmwSvgaCommandWriter& writer, uint32_t id, uint32_t sid, uint32_t face, uint32_t mip);   // READBACK / INVALIDATE _GB_IMAGE
bool write_readback_gb_image_partial(VmwSvgaCommandWriter& writer, uint32_t sid, uint32_t face, uint32_t mip, const SurfaceBox& box, bool invert);

struct VmwSvgaGbSurface {
  uint32_t sid = 0;
  GbSurfaceParams params;
  GbSurfaceVariant variant = GbSurfaceVariant::V1;
  VmwSvgaMob* backing = nullptr;
  uint64_t backing_bytes = 0;
  bool bound = false;
  // The CPU view of the backing (the surface's serialized layout, Svga.md 9.5).
  ByteView view() const { return backing != nullptr ? backing->view().first(backing_bytes) : ByteView(); }
};

class VmwSvgaGbSurfaces {
 public:
  static constexpr uint32_t kMaxSurfaces = 32768;

  VmwSvgaGbSurfaces(allocators::IAllocator& allocator, IVmwSvgaCommandSink& sink, VmwSvgaFences& fences, VmwSvgaMobs& mobs)
      : sink_(sink), fences_(fences), mobs_(mobs), surfaces_(allocator) {}
  VmwSvgaGbSurfaces(const VmwSvgaGbSurfaces&) = delete;
  VmwSvgaGbSurfaces& operator=(const VmwSvgaGbSurfaces&) = delete;

  // After the OTables are set up (the id limit is the surface table's entries).
  [[nodiscard]] SurfaceOpStatus start(const VmwSvgaDeviceInfo& info);
  void forget_all();   // (the device was reset; nothing is sent)

  // Define, a zeroed backing MOB, bind.
  [[nodiscard]] SurfaceOpStatus create(const GbSurfaceParams& params, VmwSvgaGbSurface** out);
  // The CPU wrote the backing: clean it and tell the device (UPDATE_GB_SURFACE), or one image (UPDATE_GB_IMAGE with `box`).
  [[nodiscard]] SurfaceOpStatus upload(VmwSvgaGbSurface* surface);
  [[nodiscard]] SurfaceOpStatus upload_image(VmwSvgaGbSurface* surface, uint32_t layer, uint32_t mip, const SurfaceBox& box);
  // The device's contents into the backing (READBACK_GB_SURFACE / _IMAGE / _IMAGE_PARTIAL), waited for; the view then holds them.
  [[nodiscard]] SurfaceOpStatus readback(VmwSvgaGbSurface* surface);
  [[nodiscard]] SurfaceOpStatus readback_image(VmwSvgaGbSurface* surface, uint32_t layer, uint32_t mip);
  [[nodiscard]] SurfaceOpStatus readback_image_partial(VmwSvgaGbSurface* surface, uint32_t layer, uint32_t mip, const SurfaceBox& box, bool invert);
  // INVALIDATE_GB_SURFACE: the contents are no longer needed.
  [[nodiscard]] SurfaceOpStatus invalidate(VmwSvgaGbSurface* surface);
  // Step 4: READBACK (keep) or INVALIDATE, then BIND {sid, INVALID}. The MOB stays with the surface for rebind().
  [[nodiscard]] SurfaceOpStatus unbind(VmwSvgaGbSurface* surface, bool keep_contents);
  // BIND again; with `update` the device loads the backing (after unbind(.., true) it holds the read-back contents).
  [[nodiscard]] SurfaceOpStatus rebind(VmwSvgaGbSurface* surface, bool update);
  // Unbind (if bound), DESTROY_GB_SURFACE, then the MOB (freed after its fence).
  [[nodiscard]] SurfaceOpStatus destroy(VmwSvgaGbSurface* surface);

  uint32_t live() const;

 private:
  [[nodiscard]] SurfaceOpStatus send_locked(ConstByteView commands);
  [[nodiscard]] SurfaceOpStatus wait_locked();
  [[nodiscard]] SurfaceOpStatus image_check(const VmwSvgaGbSurface& surface, uint32_t layer, uint32_t mip, const SurfaceBox* box, uint64_t* offset,
                                            uint64_t* bytes) const;
  bool live_locked(const VmwSvgaGbSurface* surface) const { return surface != nullptr && surfaces_.contains(surface); }

  IVmwSvgaCommandSink& sink_;
  VmwSvgaFences& fences_;
  VmwSvgaMobs& mobs_;
  mutable kernel::Mutex mutex_;
  Hive<VmwSvgaGbSurface> surfaces_;
  VmwSvgaIdPool<kMaxSurfaces> ids_;
  ShaderModel model_ = ShaderModel::None;
  bool started_ = false;
};

// ---- host-backed surfaces ----

struct HostSurfaceParams {
  uint32_t format = 0;
  uint32_t flags = 0;               // 32-bit SVGA3dSurface1Flags
  uint32_t width = 0, height = 0, depth = 1;
  uint32_t mip_levels = 1;          // per face
  uint32_t multisample_count = 0;   // non-zero (or an autogen filter): SURFACE_DEFINE_V2
  uint32_t autogen_filter = 0;
};
// SVGA3dGuestImage: {SVGAGuestPtr {gmrId, offset}, pitch} (pitch 0: tightly packed).
struct GuestImage {
  uint32_t gmr_id = 0;
  uint32_t offset = 0;
  uint32_t pitch = 0;
};
struct DmaBox {
  uint32_t x = 0, y = 0, z = 0, w = 0, h = 0, d = 0;   // on the host surface
  uint32_t src_x = 0, src_y = 0, src_z = 0;            // on the guest image
};
inline constexpr uint32_t kSurfaceDmaDiscard = 1;          // SVGA3dSurfaceDMAFlags bit 0
inline constexpr uint32_t kSurfaceDmaUnsynchronized = 2;   // bit 1
inline constexpr uint32_t kSurfaceDmaUnlimited = 0xFFFFFFFFu;

// SURFACE_DEFINE(_V2) with its size list. False if the description is malformed (no mips, more than SVGA3D_MAX_SURFACE_FACES faces of sizes...).
bool write_define_host_surface(VmwSvgaCommandWriter& writer, uint32_t sid, const HostSurfaceParams& params);
bool write_surface_dma(VmwSvgaCommandWriter& writer, const GuestImage& guest, uint32_t sid, uint32_t face, uint32_t mip, uint32_t transfer,
                       ArrayView<const DmaBox> boxes, uint32_t maximum_offset, uint32_t flags);
bool write_destroy_host_surface(VmwSvgaCommandWriter& writer, uint32_t sid);

class VmwSvgaHostSurfaces {
 public:
  static constexpr uint32_t kMaxSurfaces = 4096;   // (no source gives the device's limit; 11.1 calls the ids small integers)
  static constexpr uint32_t kMaxBoxes = 64;   // per DMA command (one command stays far below 32 KiB)

  VmwSvgaHostSurfaces(IVmwSvgaCommandSink& sink, VmwSvgaFences& fences) : sink_(sink), fences_(fences) {}
  VmwSvgaHostSurfaces(const VmwSvgaHostSurfaces&) = delete;
  VmwSvgaHostSurfaces& operator=(const VmwSvgaHostSurfaces&) = delete;

  // NotStarted without SVGA_CAP_3D.
  [[nodiscard]] SurfaceOpStatus start(const VmwSvgaDeviceInfo& info);
  [[nodiscard]] SurfaceOpStatus define(const HostSurfaceParams& params, uint32_t* sid);
  // SURFACE_DMA guest -> host (WRITE_HOST_VRAM) or host -> guest (READ_HOST_VRAM). `fence`: the guest buffer is free once it passed. A download is
  // waited for when `fence` is null.
  [[nodiscard]] SurfaceOpStatus upload(uint32_t sid, uint32_t face, uint32_t mip, const GuestImage& guest, ArrayView<const DmaBox> boxes,
                                       uint32_t maximum_offset, uint32_t flags, uint64_t* fence);
  [[nodiscard]] SurfaceOpStatus download(uint32_t sid, uint32_t face, uint32_t mip, const GuestImage& guest, ArrayView<const DmaBox> boxes,
                                         uint32_t maximum_offset, uint64_t* fence);
  [[nodiscard]] SurfaceOpStatus destroy(uint32_t sid);
  uint32_t live() const;

 private:
  struct Record {
    uint32_t width = 0, height = 0, depth = 0;   // mip 0, pixels
    uint8_t faces = 0;                           // 1 or 6
    uint8_t mips = 0;                            // per face, at most 32
  };
  [[nodiscard]] SurfaceOpStatus dma(uint32_t sid, uint32_t face, uint32_t mip, const GuestImage& guest, ArrayView<const DmaBox> boxes,
                                    uint32_t maximum_offset, uint32_t flags, uint32_t transfer, uint64_t* fence);
  IVmwSvgaCommandSink& sink_;
  VmwSvgaFences& fences_;
  mutable kernel::Mutex mutex_;
  VmwSvgaIdPool<kMaxSurfaces> ids_;
  Record records_[kMaxSurfaces] = {};
  bool started_ = false;
};

}  // namespace hardware::vmw_svga
