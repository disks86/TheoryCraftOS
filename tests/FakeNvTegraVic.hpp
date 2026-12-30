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

// Host tests only: a stand-in for the VIC firmware's compositor behind the host1x model (tests/FakeNvTegraHost1x.hpp, its engine_method hook), written
// from docs/Hardware/Nvidia/Tegra.VideoEngines.md 2.1-2.3 and the structures of section 4 (through the generated NvTegraVicTables.hpp, whose offsets
// NvTegraVicTest checks against literal values of the document; the field reader here is its own).
//
// It collects METHOD_OFFSET (0x10) / METHOD_DATA (0x11) pairs per channel, and on EXECUTE (0x300) with AWAKEN (bit 8) it runs the job of its version:
// - checks SET_APPLICATION_ID (1, or 0 on 5.x), SET_CONTROL_PARAMS ((structure bytes / 16) << 16, or 0 on 5.x), and that the configuration, the
//   output and every enabled slot's surface (named by its method) lie in live DMA memory large enough for their description;
// - reads the output description and the target, fills the target with the background colour (the fields' widths scaled to 8 bits), then draws each
//   enabled slot in slot order: every destination pixel inside the target takes the source pixel nearest to its position (the real engine filters;
//   the model does not), converted between the 32-bit RGB orders by component name (the name lists the components from bit 31 down of a 32-bit
//   little-endian word; X is written as 0xff); then mirrors the target for OutputFlipX/Y;
// - checks the fixed values the unit's programs use (CurrentFieldEnable, opaque alpha, the soft clamp, the unused chroma sizes 16383, cache width
//   64Bx4; on 3.0 the fetch control, the identity matrix and the opaque blending; on 5.x OutGInputU16);
// - block-linear surfaces: the description and the buffer size are checked, the pixels are not touched (the document does not give the GOB's inner
//   layout);
// - on 5.x fills vic_status_s (error_status from the switch below).
#pragma once
#include <stdint.h>
#include <string.h>
#include <map>
#include <string>
#include <vector>
#include "DmaArena.hpp"
#include "FakeNvTegraHost1x.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraVicTables.hpp"

namespace drivertest {

class FakeNvTegraVic {
 public:
  static constexpr uint32_t kClass = 0x5D;
  enum class Version : uint8_t { V30, V40, V41, V42, V5 };

  FakeNvTegraVic(FakeNvTegraHost1x& host1x, DmaArena& arena, Version version) : arena_(arena), version_(version) {
    host1x.engine_method = [this](uint32_t ch, uint32_t cls, uint32_t offset, uint32_t value) { method(ch, cls, offset, value); };
  }

  uint32_t error_status = 0;   // VIC 5.x: written into vic_status_s.error_status
  std::vector<std::string> violations;
  uint32_t executes = 0;
  std::map<uint32_t, uint32_t> last_methods;
  std::vector<uint8_t> last_config;   // the configuration of the last job, as the engine read it
  uint32_t slots_drawn = 0;           // enabled slots of the last job

 private:
  using Field = hardware::nv_tegra::NvTegraVideoField;
  struct Channel {
    uint32_t pending = ~0u;
    std::map<uint32_t, uint32_t> methods;
  };
  struct Surface {
    uint32_t format = 0, kind = 0, block = 0, width = 0, height = 0, stride = 0, bpp = 0;
    uint8_t* memory = nullptr;
  };

  void violation(const std::string& what) { violations.push_back("job " + std::to_string(executes) + ": " + what); }

  static uint32_t get(const uint8_t* s, uint32_t base, const Field& f) {
    const uint32_t offset = base + f.offset;
    if (f.width == 0) {
      uint32_t v = 0;
      for (uint32_t i = 0; i < f.bytes && i < 4; ++i) v |= uint32_t(s[offset + i]) << (8 * i);
      return v;
    }
    uint64_t word = 0;
    for (uint32_t i = 0; i < 8; ++i) word |= uint64_t(s[offset + i]) << (8 * i);   // (configurations are read with 8 bytes of slack)
    return uint32_t((word >> f.shift) & ((uint64_t{1} << f.width) - 1));
  }

  static uint32_t bytes_of(uint32_t format) {
    if (format == 0 || format == 1 || format == 4) return 1;
    if (format >= 31 && format <= 38) return 4;
    return 0;
  }

  // The components of a pixel as A, R, G, B (8 bits each) and back.
  static void unpack(uint32_t format, const uint8_t* p, uint8_t argb[4]) {
    if (bytes_of(format) == 1) {
      argb[0] = argb[1] = argb[2] = argb[3] = p[0];
      return;
    }
    const uint32_t w = uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24;
    // Shifts of A, R, G, B in the word, by the name (bit 31 down).
    int s[4];
    shifts(format, s);
    for (int i = 0; i < 4; ++i) argb[i] = s[i] < 0 ? 0xff : uint8_t(w >> s[i]);
  }
  static void pack(uint32_t format, const uint8_t argb[4], uint8_t* p) {
    if (bytes_of(format) == 1) {
      p[0] = format == 0 ? argb[0] : argb[1];   // A8 keeps alpha, L8 and R8 the first colour component (an 8-bit layer onto its own format)
      return;
    }
    int s[4];
    shifts(format, s);
    uint32_t w = 0;
    int x = -1;
    for (int i = 0; i < 4; ++i) {
      if (s[i] >= 0) w |= uint32_t(argb[i]) << s[i];
    }
    // X: the one byte no component names.
    bool used[4] = {false, false, false, false};
    for (int i = 0; i < 4; ++i) if (s[i] >= 0) used[s[i] / 8] = true;
    for (int b = 0; b < 4; ++b) if (!used[b]) x = b;
    if (x >= 0) w |= 0xffu << (8 * x);
    for (int i = 0; i < 4; ++i) p[i] = uint8_t(w >> (8 * i));
  }
  static void shifts(uint32_t format, int s[4]) {
    // A8B8G8R8 31, A8R8G8B8 32, B8G8R8A8 33, R8G8B8A8 34, X8B8G8R8 35, X8R8G8B8 36, B8G8R8X8 37, R8G8B8X8 38 (A, R, G, B)
    static const int kTable[8][4] = {{24, 0, 8, 16}, {24, 16, 8, 0}, {0, 8, 16, 24}, {0, 24, 16, 8},
                                     {-1, 0, 8, 16}, {-1, 16, 8, 0}, {-1, 8, 16, 24}, {-1, 24, 16, 8}};
    for (int i = 0; i < 4; ++i) s[i] = kTable[format - 31][i];
  }

  uint8_t* buffer(uint32_t ch, uint32_t method, uint64_t bytes, const std::string& what) {
    Channel& c = channels_[ch];
    auto it = c.methods.find(method);
    if (it == c.methods.end()) {
      violation("no " + what);
      return nullptr;
    }
    const uint64_t address = uint64_t{it->second} << 8;
    if (!arena_.device_range_ok(address, bytes)) {
      violation(what + " outside device memory");
      return nullptr;
    }
    return reinterpret_cast<uint8_t*>(address);
  }

  void method(uint32_t ch, uint32_t cls, uint32_t offset, uint32_t value) {
    if (cls != kClass) return;
    Channel& c = channels_[ch];
    if (offset == 0x10) {
      c.pending = value << 2;
    } else if (offset == 0x11) {
      if (c.pending == ~0u) {
        violation("METHOD_DATA without METHOD_OFFSET");
        return;
      }
      c.methods[c.pending] = value;
      if (c.pending == 0x300) {
        if (!(value & (1u << 8))) violation("EXECUTE without AWAKEN");
        ++executes;
        last_methods = c.methods;
        execute(ch);
        c.methods.clear();
      }
    }
  }

  uint32_t config_bytes() const {
    switch (version_) {
      case Version::V30: return 9152;
      case Version::V40: return 1552;
      case Version::V41:
      case Version::V42: return 2960;
      case Version::V5: return 5376;
    }
    return 0;
  }

  bool surface_ok(Surface& s, const std::string& what, uint32_t ch, uint32_t method, uint32_t luma_height) {
    s.bpp = bytes_of(s.format);
    if (s.bpp == 0) {
      violation(what + " pixel format " + std::to_string(s.format));
      return false;
    }
    if (s.stride < s.width || (s.stride * s.bpp) % 256 != 0) violation(what + " stride " + std::to_string(s.stride));
    if (luma_height + 1 != s.height) violation(what + " luma height");
    if (s.kind > 1 || (s.kind == 0 && s.block != 0) || s.block > 5) violation(what + " block kind");
    const uint64_t rows = s.kind == 1 ? (s.height + (8u << s.block) - 1) / (8u << s.block) * (8u << s.block) : s.height;
    s.memory = buffer(ch, method, uint64_t{s.stride} * s.bpp * rows, what);
    return s.memory != nullptr;
  }

  void execute(uint32_t ch) {
    Channel& c = channels_[ch];
    const bool v5 = version_ == Version::V5, v30 = version_ == Version::V30;
    if (c.methods[0x200] != (v5 ? 0u : 1u)) violation("SET_APPLICATION_ID " + std::to_string(c.methods[0x200]));
    const uint32_t control = c.methods[v30 ? 0x700 : 0x704];
    if (control != (v5 ? 0u : (config_bytes() / 16) << 16)) violation("SET_CONTROL_PARAMS " + std::to_string(control));
    const uint8_t* cfg = buffer(ch, v30 ? 0x720 : 0x708, config_bytes(), "configuration");
    if (!cfg) return;
    last_config.assign(cfg, cfg + config_bytes());
    std::vector<uint8_t> s(last_config);
    s.resize(s.size() + 8, 0);
    slots_drawn = 0;
    switch (version_) {
      case Version::V30: run30(ch, s.data()); break;
      case Version::V40: run4<0>(ch, s.data()); break;
      case Version::V41: run4<1>(ch, s.data()); break;
      case Version::V42: run4<2>(ch, s.data()); break;
      case Version::V5: run5(ch, s.data()); break;
    }
  }

  struct Rect {
    uint32_t l = 0, r = 0, t = 0, b = 0;
  };

  // The target filled, the slots drawn in order, the target mirrored.
  void compose(Surface& out, const Rect& target, const uint8_t background[4], bool flip_x, bool flip_y, const std::vector<std::pair<Surface, std::pair<Rect, Rect>>>& slots) {
    if (target.r < target.l || target.b < target.t || target.r >= out.width || target.b >= out.height) {
      violation("target rectangle");
      return;
    }
    if (out.kind != 0) return;   // block linear: not modelled
    const uint32_t pitch = out.stride * out.bpp;
    for (uint32_t y = target.t; y <= target.b; ++y)
      for (uint32_t x = target.l; x <= target.r; ++x) pack(out.format, background, out.memory + uint64_t{y} * pitch + x * out.bpp);
    for (const auto& slot : slots) {
      const Surface& in = slot.first;
      const Rect& src = slot.second.first;
      const Rect& dst = slot.second.second;
      if (src.r < src.l || src.b < src.t || src.r >= in.width || src.b >= in.height || dst.r < dst.l || dst.b < dst.t || dst.r >= out.width ||
          dst.b >= out.height) {
        violation("slot rectangle");
        continue;
      }
      if (in.kind != 0) continue;
      const uint32_t sw = src.r - src.l + 1, sh = src.b - src.t + 1, dw = dst.r - dst.l + 1, dh = dst.b - dst.t + 1;
      for (uint32_t y = dst.t; y <= dst.b; ++y) {
        if (y < target.t || y > target.b) continue;
        const uint32_t sy = src.t + uint32_t((uint64_t{y - dst.t} * sh) / dh);
        for (uint32_t x = dst.l; x <= dst.r; ++x) {
          if (x < target.l || x > target.r) continue;
          const uint32_t sx = src.l + uint32_t((uint64_t{x - dst.l} * sw) / dw);
          uint8_t argb[4];
          unpack(in.format, in.memory + uint64_t{sy} * in.stride * in.bpp + sx * in.bpp, argb);
          pack(out.format, argb, out.memory + uint64_t{y} * pitch + x * out.bpp);
        }
      }
    }
    if (flip_x) {
      for (uint32_t y = target.t; y <= target.b; ++y)
        for (uint32_t a = target.l, b = target.r; a < b; ++a, --b)
          for (uint32_t i = 0; i < out.bpp; ++i) std::swap(out.memory[uint64_t{y} * pitch + a * out.bpp + i], out.memory[uint64_t{y} * pitch + b * out.bpp + i]);
    }
    if (flip_y) {
      for (uint32_t a = target.t, b = target.b; a < b; ++a, --b)
        for (uint32_t x = target.l * out.bpp; x < (target.r + 1) * out.bpp; ++x) std::swap(out.memory[uint64_t{a} * pitch + x], out.memory[uint64_t{b} * pitch + x]);
    }
  }

  template <int V>
  void run4(uint32_t ch, const uint8_t* s) {
    using namespace hardware::nv_tegra;
    // (the three versions share field names; widths differ)
#define NV_FAKE_VIC4(L)                                                                                                                          \
  namespace O = L::OutputConfig;                                                                                                                 \
  namespace OS = L::OutputSurfaceConfig;                                                                                                         \
  namespace SC = L::SlotConfig;                                                                                                                  \
  namespace SS = L::SlotSurfaceConfig;                                                                                                           \
  const uint32_t oc = L::ConfigStruct::outputConfig.offset, os = L::ConfigStruct::outputSurfaceConfig.offset;                                     \
  Surface out;                                                                                                                                   \
  out.format = get(s, os, OS::OutPixelFormat);                                                                                                   \
  out.kind = get(s, os, OS::OutBlkKind);                                                                                                         \
  out.block = get(s, os, OS::OutBlkHeight);                                                                                                      \
  out.width = get(s, os, OS::OutSurfaceWidth) + 1;                                                                                               \
  out.height = get(s, os, OS::OutSurfaceHeight) + 1;                                                                                             \
  out.stride = get(s, os, OS::OutLumaWidth) + 1;                                                                                                 \
  if (get(s, os, OS::OutChromaWidth) != 16383 || get(s, os, OS::OutChromaHeight) != 16383) violation("output chroma sizes");                    \
  if (!surface_ok(out, "output", ch, 0x720, get(s, os, OS::OutLumaHeight))) return;                                                             \
  const uint32_t alpha_bits = O::BackgroundAlpha.width, colour_bits = O::BackgroundR.width;                                                       \
  const uint8_t background[4] = {uint8_t(get(s, oc, O::BackgroundAlpha) >> (alpha_bits - 8)), uint8_t(get(s, oc, O::BackgroundR) >> (colour_bits - 8)), \
                                 uint8_t(get(s, oc, O::BackgroundG) >> (colour_bits - 8)), uint8_t(get(s, oc, O::BackgroundB) >> (colour_bits - 8))}; \
  Rect target{get(s, oc, O::TargetRectLeft), get(s, oc, O::TargetRectRight), get(s, oc, O::TargetRectTop), get(s, oc, O::TargetRectBottom)};      \
  std::vector<std::pair<Surface, std::pair<Rect, Rect>>> slots;                                                                                  \
  const uint32_t count = L::ConfigStruct::slotStructCount;                                                                                       \
  for (uint32_t i = 0; i < count; ++i) {                                                                                                         \
    const uint32_t base = L::ConfigStruct::slotStruct.offset + i * L::ConfigStruct::slotStructStride, sb = base + L::SlotStruct::slotSurfaceConfig.offset; \
    if (!get(s, base, SC::SlotEnable)) continue;                                                                                                 \
    if (V == 0 && i > 0) violation("slot above 0 on VIC 4.0");                                                                                   \
    if (!get(s, base, SC::CurrentFieldEnable)) violation("slot without CurrentFieldEnable");                                                    \
    if (get(s, base, SC::PlanarAlpha) != (1u << SC::PlanarAlpha.width) - 1 || !get(s, base, SC::ConstantAlpha)) violation("slot not opaque");     \
    if (get(s, base, SC::SoftClampHigh) != 1023) violation("slot soft clamp");                                                                   \
    Surface in;                                                                                                                                  \
    in.format = get(s, sb, SS::SlotPixelFormat);                                                                                                 \
    in.kind = get(s, sb, SS::SlotBlkKind);                                                                                                       \
    in.block = get(s, sb, SS::SlotBlkHeight);                                                                                                    \
    in.width = get(s, sb, SS::SlotSurfaceWidth) + 1;                                                                                             \
    in.height = get(s, sb, SS::SlotSurfaceHeight) + 1;                                                                                           \
    in.stride = get(s, sb, SS::SlotLumaWidth) + 1;                                                                                               \
    if (get(s, sb, SS::SlotCacheWidth) != 2) violation("slot cache width");                                                                       \
    if (get(s, sb, SS::SlotChromaWidth) != 16383 || get(s, sb, SS::SlotChromaHeight) != 16383) violation("slot chroma sizes");                    \
    if (!surface_ok(in, "slot " + std::to_string(i), ch, V == 0 ? 0x400 : 0x1200 + 0x60 * i, get(s, sb, SS::SlotLumaHeight))) continue;         \
    const uint32_t sl = get(s, base, SC::SourceRectLeft), sr = get(s, base, SC::SourceRectRight), st = get(s, base, SC::SourceRectTop),           \
                   sbm = get(s, base, SC::SourceRectBottom);                                                                                     \
    if (((sl | sr | st | sbm) & 0xffff) != 0) violation("source rectangle not whole pixels");                                                     \
    Rect src{sl >> 16, sr >> 16, st >> 16, sbm >> 16};                                                                                           \
    Rect dst{get(s, base, SC::DestRectLeft), get(s, base, SC::DestRectRight), get(s, base, SC::DestRectTop), get(s, base, SC::DestRectBottom)};   \
    slots.push_back({in, {src, dst}});                                                                                                           \
    ++slots_drawn;                                                                                                                               \
  }                                                                                                                                              \
  compose(out, target, background, get(s, oc, O::OutputFlipX) != 0, get(s, oc, O::OutputFlipY) != 0, slots);
    if constexpr (V == 0) {
      NV_FAKE_VIC4(vic40_layout)
    } else if constexpr (V == 1) {
      NV_FAKE_VIC4(vic41_layout)
    } else {
      NV_FAKE_VIC4(vic42_layout)
    }
#undef NV_FAKE_VIC4
  }

  void run30(uint32_t ch, const uint8_t* s) {
    using namespace hardware::nv_tegra;
    namespace L = vic30_layout;
    namespace C = L::ConfigStruct;
    namespace B = L::Blending0Struct;
    const uint32_t blend = C::blending0Struct.offset, list = C::surfaceList0Struct.offset, fetch = C::fetchControl0Struct.offset;
    Surface out;
    out.format = get(s, blend, B::PixelFormat);
    out.kind = get(s, blend, B::BlkKind);
    out.block = get(s, blend, B::BlkHeight);
    out.width = get(s, blend, B::SurfaceWidth) + 1;
    out.height = get(s, blend, B::SurfaceHeight) + 1;
    out.stride = get(s, blend, B::LumaWidth) + 1;
    if (get(s, blend, B::ChromaWidth) != 16383 || get(s, blend, B::ChromaHeight) != 16383) violation("output chroma sizes");
    if (!surface_ok(out, "output", ch, 0x730, get(s, blend, B::LumaHeight))) return;
    const uint8_t background[4] = {uint8_t(get(s, blend, B::BackgroundAlpha) >> 2), uint8_t(get(s, blend, B::BackgroundR) >> 2),
                                   uint8_t(get(s, blend, B::BackgroundG) >> 2), uint8_t(get(s, blend, B::BackgroundB) >> 2)};
    Rect target{get(s, blend, B::TargetRectLeft), get(s, blend, B::TargetRectRight), get(s, blend, B::TargetRectTop), get(s, blend, B::TargetRectBottom)};
    const Rect list_target{get(s, list, L::SurfaceList0Struct::TargetRectLeft), get(s, list, L::SurfaceList0Struct::TargetRectRight),
                           get(s, list, L::SurfaceList0Struct::TargetRectTop), get(s, list, L::SurfaceList0Struct::TargetRectBottom)};
    const Rect fetch_target{get(s, fetch, L::FetchControl0Struct::TargetRectLeft), get(s, fetch, L::FetchControl0Struct::TargetRectRight),
                            get(s, fetch, L::FetchControl0Struct::TargetRectTop), get(s, fetch, L::FetchControl0Struct::TargetRectBottom)};
    if (memcmp(&list_target, &target, sizeof(Rect)) != 0 || memcmp(&fetch_target, &target, sizeof(Rect)) != 0) violation("the three targets differ");
    std::vector<std::pair<Surface, std::pair<Rect, Rect>>> slots;
    namespace S = L::SurfaceListSurfaceStruct;
    const uint32_t surface = C::surfaceListSurfaceStruct.offset;
    if (get(s, surface, S::Enable)) {
      if (get(s, fetch, L::FetchControl0Struct::Enable0) != 1 || get(s, fetch, L::FetchControl0Struct::Iir0) != 0x300) violation("fetch control");
      if (get(s, C::colorConversionMatrixStruct.offset, L::ColorConversionMatrixStruct::c00) != 1023 ||
          get(s, C::colorConversionMatrixStruct.offset, L::ColorConversionMatrixStruct::c11) != 1023 ||
          get(s, C::colorConversionMatrixStruct.offset, L::ColorConversionMatrixStruct::c22) != 1023 ||
          get(s, C::colorConversionClampStruct.offset, L::ColorConversionClampStruct::high) != 1023)
        violation("colour conversion not the identity");
      if (get(s, C::colorConversionLumaAlphaStruct.offset, L::ColorConversionLumaAlphaStruct::PlanarAlpha) != 1023) violation("slot not opaque");
      namespace BS = L::BlendingSurfaceStruct;
      const uint32_t bs = C::blendingSurfaceStruct.offset;
      if (get(s, bs, BS::AlphaK1) != 1023 || get(s, bs, BS::SrcFactCMatchSelect) != 0 || get(s, bs, BS::SrcFactAMatchSelect) != 0 ||
          get(s, bs, BS::DstFactCMatchSelect) != 4 || get(s, bs, BS::DstFactAMatchSelect) != 1)
        violation("blending not opaque");
      Surface in;
      in.format = get(s, surface, S::PixelFormat);
      if (get(s, C::surfaceCache0Struct.offset, L::SurfaceCache0Struct::PixelFormat0) != in.format) violation("surface cache format");
      in.kind = get(s, surface, S::BlkKind);
      in.block = get(s, surface, S::BlkHeight);
      in.width = get(s, surface, S::SurfaceWidth) + 1;
      in.height = get(s, surface, S::SurfaceHeight) + 1;
      in.stride = get(s, surface, S::LumaWidth) + 1;
      if (get(s, surface, S::CacheWidth) != 2) violation("slot cache width");
      if (get(s, surface, S::ChromaWidth) != 16383 || get(s, surface, S::ChromaHeight) != 16383) violation("slot chroma sizes");
      if (surface_ok(in, "slot 0", ch, 0x400, get(s, surface, S::LumaHeight))) {
        const uint32_t sl = get(s, surface, S::SourceRectLeft), sr = get(s, surface, S::SourceRectRight), st = get(s, surface, S::SourceRectTop),
                       sbm = get(s, surface, S::SourceRectBottom);
        if (((sl | sr | st | sbm) & 0xffff) != 0) violation("source rectangle not whole pixels");
        Rect src{sl >> 16, sr >> 16, st >> 16, sbm >> 16};
        Rect dst{get(s, surface, S::DestRectLeft), get(s, surface, S::DestRectRight), get(s, surface, S::DestRectTop), get(s, surface, S::DestRectBottom)};
        slots.push_back({in, {src, dst}});
        ++slots_drawn;
      }
    }
    compose(out, target, background, get(s, blend, B::OutputFlipX) != 0, get(s, blend, B::OutputFlipY) != 0, slots);
  }

  void run5(uint32_t ch, const uint8_t* s) {
    using namespace hardware::nv_tegra;
    namespace O = vic5_layout::OutConfig;
    const uint32_t base = vic5_layout::CompositorConfigStruct::outConfig.offset;
    if (!get(s, base, O::OutGInputU16)) violation("OutGInputU16 clear");
    for (uint32_t i = 0; i < 8; ++i) {
      const uint32_t slot = vic5_layout::CompositorConfigStruct::slotConfig.offset + i * vic5_layout::SlotConfig::kSize;
      if (get(s, slot, vic5_layout::SlotConfig::SlotEnable)) violation("a slot enabled on 5.x");
    }
    Surface out;
    out.format = get(s, base, O::OutPixelFormat);
    out.kind = get(s, base, O::OutBlkKind);
    out.block = get(s, base, O::OutBlkHeight);
    out.width = get(s, base, O::OutImgWidth) + 1;
    out.height = get(s, base, O::OutImgHeight) + 1;
    out.stride = get(s, base, O::OutLumaSfcWPad) + 1;
    if (get(s, base, O::OutChromaSfcWPad) != 16383 || get(s, base, O::OutChromaSfcHPad) != 16383) violation("output chroma sizes");
    uint8_t* status = buffer(ch, 0x738, 12, "status");
    if (!surface_ok(out, "output", ch, 0x720, get(s, base, O::OutLumaSfcHPad))) return;
    const uint8_t background[4] = {uint8_t(get(s, base, O::BackgroundA) >> 8), uint8_t(get(s, base, O::BackgroundR) >> 8),
                                   uint8_t(get(s, base, O::BackgroundG) >> 8), uint8_t(get(s, base, O::BackgroundB) >> 8)};
    Rect target{get(s, base, O::TargetRectLeft), get(s, base, O::TargetRectRight), get(s, base, O::TargetRectTop), get(s, base, O::TargetRectBottom)};
    compose(out, target, background, get(s, base, O::OutFlipX) != 0, get(s, base, O::OutFlipY) != 0, {});
    if (status) {
      const uint32_t words[3] = {1000, error_status, 0};
      for (uint32_t i = 0; i < 12; ++i) status[i] = uint8_t(words[i / 4] >> (8 * (i % 4)));
    }
  }

  DmaArena& arena_;
  Version version_;
  std::map<uint32_t, Channel> channels_;
};

}  // namespace drivertest
