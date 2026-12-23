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

// Texture units of R300-R500 and RS4xx-RS7xx (docs/Hardware/AMD/R300.md 11.12): the register words of one unit (TX_FILTER0/1,
// TX_FORMAT0/1/2, TX_OFFSET, TX_CHROMA_KEY, TX_BORDER_COLOR and, on R520, US_FORMAT0) from a buffer layout (AmdR300Layout), a view
// (format, output swizzle, signed components, sRGB, YUV) and a sampler; the sampler rules (nearest + GL clamp, the R500 border fix,
// the DXTC swizzle of the R400/R500 groups); API formats as a hardware format plus a swizzle; and the emission with the texture-cache
// invalidation (TX_INVALTAGS) and TX_ENABLE.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300Commands.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300Layout.hpp"

namespace hardware::amd_r300 {

namespace tex_reg {
inline constexpr uint32_t kInvalTags = 0x4100, kEnable = 0x4104;
inline constexpr uint32_t kFilter0 = 0x4400, kFilter1 = 0x4440, kFormat0 = 0x4480, kFormat1 = 0x44C0, kFormat2 = 0x4500;
inline constexpr uint32_t kOffset = 0x4540, kChromaKey = 0x4580, kBorderColor = 0x45C0, kUsFormat0 = 0x4640;
inline constexpr uint32_t kUnits = 16;
// TX_FILTER1.
inline constexpr uint32_t kDxtcSwizzle = 1u << 21, kBorderFix = 1u << 31;
// TX_FORMAT0 / TX_FORMAT2.
inline constexpr uint32_t kPitchEnable = 1u << 31, kFormatMsb = 1u << 14, kWidthBit11 = 1u << 15, kHeightBit11 = 1u << 16;
// TX_FORMAT1 signed flags.
inline constexpr uint32_t kSignedW = 1u << 5, kSignedZ = 1u << 6, kSignedY = 1u << 7, kSignedX = 1u << 8;
inline constexpr uint32_t kGamma = 1u << 21, kYuvToRgb = 1u << 22;
}  // namespace tex_reg

// TX_FILTER0 wrap codes (11.12).
enum class TexWrap : uint8_t {
  Repeat = 0, MirroredRepeat = 1, ClampToEdge = 2, MirrorOnceToEdge = 3, Clamp = 4, MirrorOnceClamp = 5, ClampToBorder = 6,
  MirrorOnceToBorder = 7,
};
enum class TexFilter : uint8_t { Nearest = 1, Linear = 2, Anisotropic = 3 };
enum class MipFilter : uint8_t { None = 0, Nearest = 1, Linear = 2 };
// Output swizzle selector: component X-W of the texel, or a constant.
enum class Swizzle : uint8_t { X = 0, Y = 1, Z = 2, W = 3, Zero = 4, One = 5 };

struct SamplerState {
  TexWrap wrap_s = TexWrap::Repeat, wrap_t = TexWrap::Repeat, wrap_r = TexWrap::Repeat;
  TexFilter mag = TexFilter::Linear, min = TexFilter::Linear;
  MipFilter mip = MipFilter::None;
  uint32_t max_anisotropy = 1;     // 1, 2, 4, 8 or 16
  int32_t lod_bias_32nds = 0;      // API bias x 32; clamped to the 10-bit field
  uint32_t max_level = 0;          // TX_FILTER0 bits 20:17: highest mip level used
  uint32_t chroma_key_mode = 0;    // 0 off, 1 force, 2 blend
  uint32_t chroma_key = 0;
  uint32_t border_argb = 0;        // ARGB8888
};

// What the shader sees of the texels.
struct TextureView {
  uint32_t format = 0x0C;          // W8Z8Y8X8
  bool second_table = false;
  Swizzle a = Swizzle::W, r = Swizzle::Z, g = Swizzle::Y, b = Swizzle::X;
  uint32_t signed_components = 0;  // tex_reg::kSignedW..kSignedX
  bool srgb = false;
  bool yuv_to_rgb = false;
  bool depth_fixup = false;        // 24-bit depth read as Y16X16 before R500: the shader must recombine the halves (11.12)
};

// API formats this driver offers, each as a hardware format plus the output swizzle (11.12, "X is the least significant component").
enum class ApiFormat : uint8_t {
  R8, A8, L8, I8, L8A8, R8G8, B5G6R5, B5G5R5A1, B4G4R4A4, B8G8R8A8, B8G8R8X8, R8G8B8A8, R8G8B8X8, B10G10R10A2, R10G10B10A2, R16,
  R16G16, R16G16B16A16, R16F, R16G16F, R16G16B16A16F, R32F, R32G32F, R32G32B32A32F, Dxt1, Dxt3, Dxt5, Rgtc1, Rgtc2, Z16, Z24S8,
  Uyvy, Yuy2, B8G8R8A8Srgb, R8G8B8A8Srgb, Dxt1Srgb, Dxt3Srgb, Dxt5Srgb, Count,
};
// The view of an API format on `chip`; false when the chip cannot sample it (RGTC1 before R500, RGTC2 before the R400 class).
[[nodiscard]] bool api_texture_view(const AmdR300Chip& chip, ApiFormat format, TextureView* out);

// Everything about the texture that is not its memory layout.
struct TextureDesc {
  TextureKind kind = TextureKind::Texture2D;
  uint32_t width = 1, height = 1, depth = 1;   // API size (FORMAT0 carries it; storage may be padded, 11.18)
  TextureView view;
  uint32_t endian_swap = 0;                    // TX_OFFSET bits 1:0
};

struct TextureRegisters {
  uint32_t filter0 = 0, filter1 = 0, format0 = 0, format1 = 0, format2 = 0, offset = 0, chroma_key = 0, border_color = 0;
  bool has_us_format0 = false;                 // R520 only
  uint32_t us_format0 = 0;
};

enum class TextureStatus : uint8_t {
  Ok,
  BadUnit,       // unit 16 or above
  BadLayout,     // the layout does not belong to the description (levels, format)
  BadFormat,     // format, swizzle or flags the chip does not have
  BadSampler,    // a code outside its field, an anisotropy that is not a power of two up to 16, max level beyond the levels
  BadAddress,    // not 32-byte aligned, or above 4 GiB
};
const char* texture_status_name(TextureStatus status);

// The register words for texture unit `unit` at GPU address `gpu_address` (level 0).
[[nodiscard]] TextureStatus encode_texture(const AmdR300Chip& chip, uint32_t unit, const TextureDesc& desc, const BufferLayout& layout,
                                           const SamplerState& sampler, uint64_t gpu_address, TextureRegisters* out);
// The wrap mode actually programmed: GL "clamp" with nearest filtering becomes clamp to edge (and its mirror-once form likewise).
TexWrap effective_wrap(TexWrap wrap, const SamplerState& sampler);
// The TX_FILTER0 anisotropy code of a ratio; false for anything but 1, 2, 4, 8, 16.
[[nodiscard]] bool anisotropy_code(uint32_t ratio, uint32_t* code);
// The 10-bit TX_FILTER1 LOD bias field of a bias in 1/32 steps, clamped to [-512, 511].
uint32_t lod_bias_field(int32_t bias_32nds);

// Emission: the unit's registers (each TX_* bank is 0x40 apart, so one packet per register), then US_FORMAT0 on R520.
void append_texture(AmdR300CommandWriter& writer, uint32_t unit, const TextureRegisters& regs);
// TX_INVALTAGS = 0 (texture cache invalidation, needed whenever a texture's contents or binding change) then TX_ENABLE.
void append_texture_enable(AmdR300CommandWriter& writer, uint32_t unit_mask);

}  // namespace hardware::amd_r300
