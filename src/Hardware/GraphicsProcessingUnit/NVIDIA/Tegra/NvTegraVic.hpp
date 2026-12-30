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

// VIC composition (docs/Hardware/Nvidia/Tegra.VideoEngines.md 2.1-2.3, the VIC class CEB6 table and section 4): one job fills the output's target
// rectangle with a background colour, then draws up to vic_max_layers() input surfaces into it (each from a source rectangle to a destination
// rectangle, scaled by the engine when the sizes differ), optionally mirrored horizontally and vertically, as the configuration structure of the
// engine's version (VIC 3.0 Tegra124/132, 4.0 Tegra210, 4.1 Tegra186, 4.2 Tegra194/234, 5.x Tegra264) describes it.
//
//   NvTegraVic vic;  vic.start(config);                             // config: the VIC engine of host1x (NvTegraNvdecLink::Config, class 0x5d)
//   NvTegraVicSession session(vic);  session.open();               // the engine powered, a channel and a syncpoint taken
//   UniquePointer<NvTegraVicImage> in = session.create_image(NvTegraVicFormat::A8R8G8B8, NvTegraVicLayout::Pitch, 0, 640, 480);
//   NvTegraVicLayer layer{in.get(), {0, 0, 640, 480}, {0, 0, 1280, 720}};
//   NvTegraVicJob job;  job.output = out.get();  job.target = {0, 0, 1280, 720};  job.layers = ArrayView<const NvTegraVicLayer>(&layer, 1);
//   session.compose(job);                                         // the configuration, the methods, the job, the wait
//
// What is offered is what the document's programs show: pitch-linear and block-linear (16Bx2) surfaces of the single-plane formats (A8, L8, R8 and
// the eight 32-bit RGB orders), opaque layers in slot order, RGB layers on RGB outputs and 8-bit layers on an output of the same format. The colour
// matrices (YUV to RGB) and alpha blending are not offered: the document gives their fields, not their meaning (status file, "VIC composition").
// VIC 5.x takes only clears (layers: Unsupported): the document gives no input-surface methods for it.
//
// Concurrency: as NvTegraNvdecSession (the link's mutex serializes the engine); a session is used by one thread at a time.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraNvdec.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraSoc.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"
#include "Utility/SharedPointer.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::nv_tegra {

enum class NvTegraVicVersion : uint8_t { Vic30, Vic40, Vic41, Vic42, Vic5 };
// 2.2: Tegra124/132 3.0, Tegra210 4.0, Tegra186 4.1, Tegra194 4.2, Tegra234 the 4.1/4.2 layout (4.2 here), Tegra264 5.x; empty for a SoC without VIC.
[[nodiscard]] Optional<NvTegraVicVersion> vic_version(NvTegraSoc soc);
const char* vic_version_name(NvTegraVicVersion version);   // "4.1"
// Bytes of the structure SET_CONFIG_STRUCT_OFFSET names (ConfigStruct, or CompositorConfigStruct on 5.x).
uint32_t vic_config_bytes(NvTegraVicVersion version);
// Input slots a job may use: 1 on 3.0 and 4.0 (the sources define only slot 0's surface methods), 8 on 4.1 and 4.2, 0 on 5.x.
uint32_t vic_max_layers(NvTegraVicVersion version);

enum class NvTegraVicFormat : uint8_t { A8, L8, R8, A8B8G8R8, A8R8G8B8, B8G8R8A8, R8G8B8A8, X8B8G8R8, X8R8G8B8, B8G8R8X8, R8G8B8X8 };
inline constexpr uint32_t kVicFormatCount = 11;
uint32_t vic_format_code(NvTegraVicFormat format);    // the PIXELFORMAT value (T_A8R8G8B8 32)
uint32_t vic_format_bytes(NvTegraVicFormat format);   // 1 or 4
bool vic_format_rgb(NvTegraVicFormat format);         // a 32-bit RGB order

enum class NvTegraVicLayout : uint8_t { Pitch, BlockLinear };   // BLK_KIND 0 and 1 (GENERIC_16Bx2, BlkHeight = log2 of the block height in GOBs)
inline constexpr uint32_t kVicMaxSize = 16384;                  // the 14-bit size fields hold size - 1
inline constexpr uint32_t kVicStrideAlignment = 256;            // pixels per row are rounded to this (as libdrm's VIC images)
inline constexpr uint32_t kVicMaxBlockHeightLog2 = 5;

// The memory shape of an image: rows of `stride` pixels (`pitch` bytes, a multiple of 256: the methods take address >> 8), `rows` rows (the height,
// rounded to the block height of 8 << h rows for block linear: a GOB is 64 bytes x 8 rows), `bytes` in all.
struct NvTegraVicShape {
  uint32_t stride = 0, pitch = 0, rows = 0;
  uint64_t bytes = 0;
};
// Empty for a size of 0 or above kVicMaxSize, or a block height above kVicMaxBlockHeightLog2.
[[nodiscard]] Optional<NvTegraVicShape> vic_shape(NvTegraVicFormat format, NvTegraVicLayout layout, uint32_t block_height_log2, uint32_t width,
                                                  uint32_t height);

// An image the engine reads or writes: its description and its buffer (of at least shape.bytes).
struct NvTegraVicImage {
  NvTegraVicFormat format = NvTegraVicFormat::A8R8G8B8;
  NvTegraVicLayout layout = NvTegraVicLayout::Pitch;
  uint32_t block_height_log2 = 0;
  uint32_t width = 0, height = 0;
  NvTegraVicShape shape;
  UniquePointer<NvTegraBuffer> buffer;
};

struct NvTegraVicRect {
  uint32_t x = 0, y = 0, width = 0, height = 0;
};
struct NvTegraVicLayer {
  const NvTegraVicImage* image = nullptr;
  NvTegraVicRect source;   // inside the image
  NvTegraVicRect dest;     // inside the output
};
struct NvTegraVicJob {
  const NvTegraVicImage* output = nullptr;
  NvTegraVicRect target;                    // what the job writes (inside the output)
  uint16_t background[4] = {0, 0, 0, 0};    // A, R, G, B as 0.16 fixed point; given to the engine at the width of its fields
  bool flip_x = false, flip_y = false;      // the output mirrored
  ArrayView<const NvTegraVicLayer> layers;  // slot 0 first
};

enum class NvTegraVicCheck : uint8_t { Ok, NoOutput, BadImage, BadTarget, TooManyLayers, BadLayer, BadRect, FormatMix, LayersUnsupported };
const char* vic_check_name(NvTegraVicCheck check);
// Whether `job` can be given to the engine of `version`: images described consistently (a buffer of at least their shape), rectangles non-empty and
// inside their images, at most vic_max_layers() layers, each layer's format drawable on the output's.
[[nodiscard]] NvTegraVicCheck vic_check(NvTegraVicVersion version, const NvTegraVicJob& job);

// The configuration structure of a checked job (zeroed first). False when `out` is smaller than vic_config_bytes() or a value does not fit.
[[nodiscard]] bool vic_build_config(NvTegraVicVersion version, const NvTegraVicJob& job, ByteView out);

// The methods of a job (2.3 steps 1-3, 6, 7; EXECUTE and, on 5.x, SET_STATUS_OFFSET are added by the session): addresses are the engine's (256-byte
// aligned, below 1 << 40). The count written; 0 when `out` is too small or an address cannot be sent.
inline constexpr uint32_t kVicMaxMethods = 4 + 8;
[[nodiscard]] uint32_t vic_methods(NvTegraVicVersion version, uint64_t config, uint64_t output, ArrayView<const uint64_t> inputs,
                                   ArrayView<NvTegraNvdecMethod> out);

// Method offsets of VIC 3.0 and 4.x (2.3; the CEB6 table is VIC 5.x's).
namespace vic_method {
inline constexpr uint32_t kSetApplicationId = 0x200, kExecute = 0x300;
inline constexpr uint32_t kVic30ControlParams = 0x700, kVic30ConfigStruct = 0x720, kVic30Palette = 0x724, kVic30Hist = 0x728, kVic30OutputLuma = 0x730;
inline constexpr uint32_t kVic4PictureIndex = 0x700, kVic4ControlParams = 0x704, kVic4ConfigStruct = 0x708, kVic4FilterStruct = 0x70c,
                          kVic4Hist = 0x714, kVic4OutputLuma = 0x720;
inline constexpr uint32_t kSlot0Luma = 0x400;   // VIC 3.0 and 4.0: slot 0 surface 0 (+4 chroma U, +8 chroma V)
// VIC 4.1 and later: surface f (0-7) of slot s, plane p (0 luma, 1 chroma U, 2 chroma V).
constexpr uint32_t vic41_surface(uint32_t slot, uint32_t surface, uint32_t plane) { return 0x1200 + 0x60 * slot + 0xc * surface + 4 * plane; }
}  // namespace vic_method

// The VIC engine of a host1x instance.
class NvTegraVic {
 public:
  NvTegraVic() = default;
  ~NvTegraVic() { shutdown(); }
  NvTegraVic(const NvTegraVic&) = delete;
  NvTegraVic& operator=(const NvTegraVic&) = delete;

  // False (nothing kept) when the configuration lacks host1x, its SoC, the allocator or the VIC class, the SoC has no VIC, or memory ran out. The
  // configuration's setup size and status method are set here.
  [[nodiscard]] bool start(const NvTegraNvdecLink::Config& config);
  void shutdown();   // every session's hardware given back (waiting for a job in flight)
  bool running() const { return link_ && link_->alive(); }
  NvTegraVicVersion version() const { return version_; }
  uint32_t sessions() const { return link_ ? link_->sessions() : 0; }

 private:
  friend class NvTegraVicSession;
  SharedPointer<NvTegraNvdecLink> link_;
  NvTegraVicVersion version_ = NvTegraVicVersion::Vic40;
};

class NvTegraVicSession {
 public:
  enum class Error : uint8_t {
    None,
    Closed,        // the engine was shut down, or open() was not called / failed
    Invalid,       // the job failed vic_check() (check() says why)
    Unsupported,   // a layer on VIC 5.x, or formats the engine cannot be told to convert
    TooMany,
    Power,
    NoChannel,
    NoSyncpoint,
    OutOfMemory,
    BadAddress,
    Submit,
    Timeout,
    Engine,        // VIC 5.x reported an error in vic_status_s (engine_error() holds it)
  };

  explicit NvTegraVicSession(NvTegraVic& vic) : session_(vic.link_), version_(vic.version_) {}
  NvTegraVicSession(const NvTegraVicSession&) = delete;
  NvTegraVicSession& operator=(const NvTegraVicSession&) = delete;

  [[nodiscard]] Error open();
  void close() { session_.close(); }
  bool is_open() { return session_.is_open(); }
  NvTegraVicVersion version() const { return version_; }

  // An image in memory the engine sees (zeroed); null when the description has no shape, the session is closed or memory ran out.
  [[nodiscard]] UniquePointer<NvTegraVicImage> create_image(NvTegraVicFormat format, NvTegraVicLayout layout, uint32_t block_height_log2, uint32_t width,
                                                            uint32_t height);
  // One job: checked, the configuration written, the methods sent with EXECUTE, waited for. The CPU's writes to the images are cleaned first and the
  // output is invalidated afterwards, so its pixels can be read from its buffer's view.
  [[nodiscard]] Error compose(const NvTegraVicJob& job);

  NvTegraVicCheck check() const { return check_; }
  uint32_t engine_error() const { return engine_error_; }
  uint64_t jobs() const { return session_.jobs(); }
  const NvTegraNvdecSession& session() const { return session_; }

 private:
  NvTegraNvdecSession session_;
  NvTegraVicVersion version_;
  NvTegraVicCheck check_ = NvTegraVicCheck::Ok;
  uint32_t engine_error_ = 0;
};

const char* vic_session_error_name(NvTegraVicSession::Error error);

}  // namespace hardware::nv_tegra
