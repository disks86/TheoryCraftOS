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

// Host test of VIC composition (Tegra.VideoEngines.md 2.1-2.3, the CEB6 table, section 4): the generated VIC tables against offsets typed from the
// document; image shapes; every refusal of the job check; configuration words read back at literal offsets on each version; the method lists; then
// jobs through host1x (tests/FakeNvTegraHost1x.hpp) run by the compositor stand-in of tests/FakeNvTegraVic.hpp on Tegra124 (3.0), Tegra210 (4.0),
// Tegra186 (4.1), Tegra194 and Tegra234 (4.2) and Tegra264 (5.x): clears, copies, scaled blits, format conversion, flips, several layers in slot
// order, block-linear descriptions, each compared with a CPU composition of the same job. Then every failure: engine power, no channel, no syncpoint,
// too many sessions, memory running out at every allocation, a hung engine, an engine error status, the engine shut down under a session.
//
// Run: scripts/driver-unit-check.sh src/Hardware/GraphicsProcessingUnit/NVIDIA/Tegra --test NvTegraVicTest
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <string>
#include <vector>
#include "FakeNvTegraHost1x.hpp"
#include "FakeNvTegraVic.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraVic.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraVicTables.hpp"

using namespace hardware;
using namespace hardware::nv_tegra;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

class CountingEngine final : public INvTegraEngine {
 public:
  int get() override {
    ++gets;
    if (fail) return -5;
    ++users;
    return 0;
  }
  void put() override { --users; }
  int gets = 0, users = 0;
  bool fail = false;
};

FakeNvTegraVic::Version fake_version(NvTegraSoc soc) {
  switch (soc) {
    case NvTegraSoc::Tegra124:
    case NvTegraSoc::Tegra132: return FakeNvTegraVic::Version::V30;
    case NvTegraSoc::Tegra210: return FakeNvTegraVic::Version::V40;
    case NvTegraSoc::Tegra186: return FakeNvTegraVic::Version::V41;
    case NvTegraSoc::Tegra264: return FakeNvTegraVic::Version::V5;
    default: return FakeNvTegraVic::Version::V42;
  }
}

struct Rig {
  FakeNvTegraBoard board;
  FakeNvTegraVic model;
  NvTegraHost1x host1x;
  CountingEngine power;
  NvTegraVic vic;
  bool started = false;

  explicit Rig(NvTegraSoc soc) : board(soc), model(board.host1x, board.arena, fake_version(soc)) {
    started = host1x.start(board.config(false)) == NvTegraHost1x::StartError::None && vic.start(config());
  }
  NvTegraNvdecLink::Config config() {
    NvTegraNvdecLink::Config c;
    c.host1x = &host1x;
    c.client.host1x_class = host1x_class::kVic;
    c.client.classes[0] = host1x_class::kVic;
    c.client.engine = &power;
    c.allocator = &board.arena;
    c.job_timeout_us = 50'000;
    return c;
  }
};

void expect_clean_at(Rig& rig, int line) {
  bool bad = false;
  for (const std::string& v : rig.model.violations) {
    printf("FAILED line %d: VIC model: %s\n", line, v.c_str());
    bad = true;
  }
  for (const std::string& v : rig.board.host1x.violations()) {
    printf("FAILED line %d: host1x model: %s\n", line, v.c_str());
    bad = true;
  }
  if (bad) ++g_failed;
  rig.model.violations.clear();
  rig.board.host1x.clear_violations();
}
#define expect_clean(rig) expect_clean_at((rig), __LINE__)

uint64_t le64(const std::vector<uint8_t>& s, uint32_t offset) {
  uint64_t v = 0;
  for (uint32_t i = 0; i < 8; ++i) v |= uint64_t(s[offset + i]) << (8 * i);
  return v;
}
uint32_t bits(const std::vector<uint8_t>& s, uint32_t word, uint32_t hi, uint32_t lo) {
  return uint32_t((le64(s, word) >> lo) & ((uint64_t{1} << (hi - lo + 1)) - 1));
}

// --- a CPU composition of a job (the model's rules, written again here over the job instead of the configuration)

struct Pixels {
  uint32_t width = 0, height = 0, bpp = 0, pitch = 0;
  NvTegraVicFormat format = NvTegraVicFormat::A8R8G8B8;
  std::vector<uint8_t> bytes;
};

Pixels pixels_of(const NvTegraVicImage& image) {
  Pixels p;
  p.width = image.width;
  p.height = image.height;
  p.bpp = vic_format_bytes(image.format);
  p.pitch = image.shape.pitch;
  p.format = image.format;
  const ConstByteView v = static_cast<const NvTegraBuffer&>(*image.buffer).view();
  p.bytes.assign(v.data(), v.data() + image.shape.bytes);
  return p;
}

// A, R, G, B shifts per format (bit 31 down of a little-endian word), -1 for X.
void shifts(NvTegraVicFormat f, int s[4]) {
  static const int kTable[8][4] = {{24, 0, 8, 16}, {24, 16, 8, 0}, {0, 8, 16, 24}, {0, 24, 16, 8},
                                   {-1, 0, 8, 16}, {-1, 16, 8, 0}, {-1, 8, 16, 24}, {-1, 24, 16, 8}};
  const int i = int(f) - int(NvTegraVicFormat::A8B8G8R8);
  for (int k = 0; k < 4; ++k) s[k] = kTable[i][k];
}
void put_argb(Pixels& p, uint32_t x, uint32_t y, const uint8_t argb[4]) {
  uint8_t* at = p.bytes.data() + uint64_t{y} * p.pitch + x * p.bpp;
  if (p.bpp == 1) {
    at[0] = p.format == NvTegraVicFormat::A8 ? argb[0] : argb[1];
    return;
  }
  int s[4];
  shifts(p.format, s);
  uint32_t w = 0;
  bool used[4] = {};
  for (int i = 0; i < 4; ++i)
    if (s[i] >= 0) {
      w |= uint32_t(argb[i]) << s[i];
      used[s[i] / 8] = true;
    }
  for (int b = 0; b < 4; ++b)
    if (!used[b]) w |= 0xffu << (8 * b);
  for (int i = 0; i < 4; ++i) at[i] = uint8_t(w >> (8 * i));
}
void get_argb(const Pixels& p, uint32_t x, uint32_t y, uint8_t argb[4]) {
  const uint8_t* at = p.bytes.data() + uint64_t{y} * p.pitch + x * p.bpp;
  if (p.bpp == 1) {
    argb[0] = argb[1] = argb[2] = argb[3] = at[0];
    return;
  }
  const uint32_t w = uint32_t(at[0]) | uint32_t(at[1]) << 8 | uint32_t(at[2]) << 16 | uint32_t(at[3]) << 24;
  int s[4];
  shifts(p.format, s);
  for (int i = 0; i < 4; ++i) argb[i] = s[i] < 0 ? 0xff : uint8_t(w >> s[i]);
}

// The background at the version's field widths, back to 8 bits.
uint8_t background8(NvTegraVicVersion v, uint16_t value, bool alpha) {
  if (v == NvTegraVicVersion::Vic5) return uint8_t(value >> 8);
  const uint32_t width = alpha && (v == NvTegraVicVersion::Vic41 || v == NvTegraVicVersion::Vic42) ? 8 : 10;
  return uint8_t((uint32_t(value) >> (16 - width)) >> (width - 8));
}

Pixels expected(NvTegraVicVersion v, const NvTegraVicJob& job, const Pixels& before, const std::vector<Pixels>& inputs) {
  Pixels out = before;
  const NvTegraVicRect& t = job.target;
  const uint8_t bg[4] = {background8(v, job.background[0], true), background8(v, job.background[1], false), background8(v, job.background[2], false),
                         background8(v, job.background[3], false)};
  for (uint32_t y = t.y; y < t.y + t.height; ++y)
    for (uint32_t x = t.x; x < t.x + t.width; ++x) put_argb(out, x, y, bg);
  for (size_t i = 0; i < job.layers.size(); ++i) {
    const NvTegraVicLayer& l = job.layers[i];
    for (uint32_t y = l.dest.y; y < l.dest.y + l.dest.height; ++y) {
      if (y < t.y || y >= t.y + t.height) continue;
      const uint32_t sy = l.source.y + uint32_t(uint64_t{y - l.dest.y} * l.source.height / l.dest.height);
      for (uint32_t x = l.dest.x; x < l.dest.x + l.dest.width; ++x) {
        if (x < t.x || x >= t.x + t.width) continue;
        const uint32_t sx = l.source.x + uint32_t(uint64_t{x - l.dest.x} * l.source.width / l.dest.width);
        uint8_t argb[4];
        get_argb(inputs[i], sx, sy, argb);
        put_argb(out, x, y, argb);
      }
    }
  }
  Pixels flipped = out;
  for (uint32_t y = t.y; y < t.y + t.height; ++y)
    for (uint32_t x = t.x; x < t.x + t.width; ++x) {
      const uint32_t fx = job.flip_x ? t.x + t.width - 1 - (x - t.x) : x, fy = job.flip_y ? t.y + t.height - 1 - (y - t.y) : y;
      memcpy(flipped.bytes.data() + uint64_t{fy} * out.pitch + fx * out.bpp, out.bytes.data() + uint64_t{y} * out.pitch + x * out.bpp, out.bpp);
    }
  return flipped;
}

void fill_pattern(NvTegraVicImage& image, uint32_t seed) {
  ByteView v = image.buffer->view();
  uint32_t x = seed * 2654435761u + 1;
  for (uint64_t i = 0; i < image.shape.bytes; ++i) {
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    v[i] = uint8_t(x);
  }
}

// --- tables

void test_tables() {
  // Offsets typed from Tegra.VideoEngines.md section 3 (CEB6) and section 4.
  CHECK(vic5_method::kSetApplicationId == 0x200 && vic5_method::kExecute == 0x300 && vic5_method::kSetControlParams == 0x704);
  CHECK(vic5_method::kSetConfigStructOffset == 0x708 && vic5_method::kSetFilterStructOffset == 0x70c && vic5_method::kSetOutputSurfaceLumaOffset == 0x720);
  CHECK(vic5_method::kSetOutputSurfaceChromaUOffset == 0x724 && vic5_method::kSetStatusOffset == 0x738 && vic5_method::kPmTriggerEnd == 0x1114);
  CHECK(vic5_field::kExecuteAwakenShift == 8 && vic5_field::kExecuteAwakenEnable == 1);
  namespace PF = vic5_enum::PIXELFORMAT;
  CHECK(PF::kT_L8 == 1 && PF::kT_R8 == 4 && PF::kT_A8R8G8B8 == 32 && PF::kT_R8G8B8A8 == 34 && PF::kT_Y8___U8V8_N420 == 67 && PF::kT_A8B8G8R8 == 31);
  CHECK(vic5_enum::BLK_KIND::kBLK_KIND_BLOCK_LINEAR_TEGRA == 1 && vic5_enum::BLEND_DSTFACTC::kBLEND_DSTFACTC_NEG_K1_TIMES_SRC == 4);
  // VIC 3.0
  CHECK(vic30_layout::ConfigStruct::kSize == 9152 && vic30_layout::ConfigStruct::blending0Struct.offset == 0x290 &&
        vic30_layout::ConfigStruct::fetchControl0Struct.offset == 0x300 && vic30_layout::ConfigStruct::surfaceListSurfaceStruct.offset == 0x60);
  namespace B30 = vic30_layout::Blending0Struct;
  CHECK(B30::BackgroundR.offset == 0x003 && B30::BackgroundR.shift == 0 && B30::BackgroundR.width == 10);   // 0x000 bits 33:24
  CHECK(B30::BackgroundG.offset == 0x004 && B30::BackgroundG.shift == 2 && B30::BackgroundG.width == 10);   // 0x004 bits 11:2
  CHECK(B30::OutputFlipY.offset == 0x01d && B30::OutputFlipY.shift == 1 && B30::OutputFlipY.width == 1);    // 0x01c bit 9
  namespace S30 = vic30_layout::SurfaceListSurfaceStruct;
  CHECK(S30::kSize == 48 && S30::ChromaWidth.offset == 0x00b && S30::ChromaWidth.shift == 6 && S30::ChromaWidth.width == 14);   // 0x008 43:30
  CHECK(vic30_layout::FetchControl0Struct::Iir0.offset == 0x030 && vic30_layout::FetchControl0Struct::Iir0.shift == 7);
  // VIC 4.0
  namespace C40 = vic40_layout::ConfigStruct;
  CHECK(C40::kSize == 1552 && C40::outputConfig.offset == 0x10 && C40::outputSurfaceConfig.offset == 0x20 && C40::slotStruct.offset == 0x90);
  CHECK(C40::slotStructStride == 176 && C40::slotStructCount == 8 && vic40_layout::SlotStruct::slotSurfaceConfig.offset == 0x40);
  CHECK(vic40_layout::SlotConfig::SourceRectLeft.offset == 0x20 && vic40_layout::SlotConfig::SourceRectLeft.width == 30);
  CHECK(vic40_layout::SlotConfig::DestRectRight.offset == 0x32 && vic40_layout::SlotConfig::DestRectRight.shift == 0);   // 0x030 bits 29:16
  CHECK(vic40_layout::SlotConfig::PlanarAlpha.offset == 0x14 && vic40_layout::SlotConfig::PlanarAlpha.width == 10);
  CHECK(vic40_layout::OutputConfig::BackgroundG.offset == 0x003 && vic40_layout::OutputConfig::BackgroundG.shift == 2);  // 0x000 bits 35:26
  // VIC 4.1 / 4.2
  CHECK(vic41_layout::ConfigStruct::kSize == 2960 && vic41_layout::ConfigStruct::slotStructCount == 16 && vic42_layout::ConfigStruct::kSize == 2960);
  CHECK(vic41_layout::SlotConfig::PlanarAlpha.offset == 0x14 && vic41_layout::SlotConfig::PlanarAlpha.shift == 2 &&
        vic41_layout::SlotConfig::PlanarAlpha.width == 8);   // 0x014 bits 9:2
  CHECK(vic41_layout::OutputConfig::BackgroundAlpha.offset == 0x001 && vic41_layout::OutputConfig::BackgroundAlpha.width == 8);   // 15:8
  CHECK(vic42_layout::SlotConfig::B16ScalerEnable.offset == 0x38 && vic41_layout::FilterStruct::kSize == 8320);
  // VIC 5.x
  CHECK(vic5_layout::CompositorConfigStruct::kSize == 5376 && vic5_layout::CompositorConfigStruct::slotConfig.offset == 0x200 &&
        vic5_layout::CompositorConfigStruct::tnrConfig.offset == 0x1200);
  CHECK(vic5_layout::OutConfig::OutGInputU16.offset == 0 && vic5_layout::OutConfig::OutGInputU16.shift == 7);
  CHECK(vic5_layout::OutConfig::OutPixelFormat.offset == 4 && vic5_layout::OutConfig::OutPixelFormat.width == 10);
  CHECK(vic5_layout::OutConfig::TargetRectLeft.offset == 8 && vic5_layout::OutConfig::OutImgWidth.offset == 16 &&
        vic5_layout::OutConfig::OutChromaSfcHPad.offset == 26 && vic5_layout::OutConfig::BackgroundA.offset == 32 && vic5_layout::OutConfig::BackgroundB.offset == 38);
  CHECK(vic5_layout::vic_status_s::error_status.offset == 4 && vic5_layout::SlotConfig::kSize == 512);
}

void test_versions_and_shapes() {
  CHECK(vic_version(NvTegraSoc::Tegra124) && *vic_version(NvTegraSoc::Tegra124) == NvTegraVicVersion::Vic30);
  CHECK(*vic_version(NvTegraSoc::Tegra132) == NvTegraVicVersion::Vic30 && *vic_version(NvTegraSoc::Tegra210) == NvTegraVicVersion::Vic40);
  CHECK(*vic_version(NvTegraSoc::Tegra186) == NvTegraVicVersion::Vic41 && *vic_version(NvTegraSoc::Tegra194) == NvTegraVicVersion::Vic42);
  CHECK(*vic_version(NvTegraSoc::Tegra234) == NvTegraVicVersion::Vic42 && *vic_version(NvTegraSoc::Tegra264) == NvTegraVicVersion::Vic5);
  CHECK(!vic_version(NvTegraSoc::Tegra20) && !vic_version(NvTegraSoc::Tegra30) && !vic_version(NvTegraSoc::Tegra114));
  CHECK(vic_config_bytes(NvTegraVicVersion::Vic30) == 9152 && vic_config_bytes(NvTegraVicVersion::Vic5) == 5376);
  CHECK(vic_max_layers(NvTegraVicVersion::Vic40) == 1 && vic_max_layers(NvTegraVicVersion::Vic42) == 8 && vic_max_layers(NvTegraVicVersion::Vic5) == 0);
  CHECK(!strcmp(vic_version_name(NvTegraVicVersion::Vic41), "4.1"));
  CHECK(vic_format_code(NvTegraVicFormat::R8G8B8A8) == 34 && vic_format_bytes(NvTegraVicFormat::L8) == 1 && vic_format_rgb(NvTegraVicFormat::X8R8G8B8));
  CHECK(!vic_format_rgb(NvTegraVicFormat::R8) && vic_format_code(static_cast<NvTegraVicFormat>(200)) == 0);

  Optional<NvTegraVicShape> s = vic_shape(NvTegraVicFormat::A8R8G8B8, NvTegraVicLayout::Pitch, 0, 100, 30);
  CHECK(s && s->stride == 256 && s->pitch == 1024 && s->rows == 30 && s->bytes == 30720);
  s = vic_shape(NvTegraVicFormat::L8, NvTegraVicLayout::Pitch, 0, 257, 1);
  CHECK(s && s->stride == 512 && s->pitch == 512 && s->bytes == 512);
  s = vic_shape(NvTegraVicFormat::A8R8G8B8, NvTegraVicLayout::BlockLinear, 2, 64, 33);   // blocks of 32 rows
  CHECK(s && s->rows == 64 && s->bytes == 64ull * 1024);
  s = vic_shape(NvTegraVicFormat::A8R8G8B8, NvTegraVicLayout::Pitch, 0, 16384, 16384);
  CHECK(s && s->stride == 16384);
  CHECK(!vic_shape(NvTegraVicFormat::A8R8G8B8, NvTegraVicLayout::Pitch, 0, 0, 1));
  CHECK(!vic_shape(NvTegraVicFormat::A8R8G8B8, NvTegraVicLayout::Pitch, 0, 1, 0));
  CHECK(!vic_shape(NvTegraVicFormat::A8R8G8B8, NvTegraVicLayout::Pitch, 0, 16385, 1));
  CHECK(!vic_shape(NvTegraVicFormat::A8R8G8B8, NvTegraVicLayout::Pitch, 0, 1, 16385));
  CHECK(!vic_shape(NvTegraVicFormat::A8R8G8B8, NvTegraVicLayout::Pitch, 1, 1, 1));       // a block height for pitch
  CHECK(!vic_shape(NvTegraVicFormat::A8R8G8B8, NvTegraVicLayout::BlockLinear, 6, 1, 1));
  CHECK(!vic_shape(static_cast<NvTegraVicFormat>(99), NvTegraVicLayout::Pitch, 0, 1, 1));
}

// An image in heap memory (for the checks and configuration builders that never reach the engine).
struct HostImage {
  NvTegraVicImage image;
  HostImage(DmaArena& arena, NvTegraVicFormat f, uint32_t w, uint32_t h, NvTegraVicLayout layout = NvTegraVicLayout::Pitch, uint32_t block = 0) {
    image.format = f;
    image.layout = layout;
    image.block_height_log2 = block;
    image.width = w;
    image.height = h;
    image.shape = *vic_shape(f, layout, block, w, h);
    image.buffer = UniquePointer<NvTegraBuffer>::make(arena);
    if (!image.buffer->create(arena, image.shape.bytes, driver::DmaZone::Anywhere, 0)) image.buffer.reset();
  }
};

void test_check() {
  DmaArena arena;
  HostImage out(arena, NvTegraVicFormat::A8R8G8B8, 64, 32), in(arena, NvTegraVicFormat::R8G8B8A8, 16, 16), l8(arena, NvTegraVicFormat::L8, 16, 16);
  NvTegraVicLayer layer{&in.image, {0, 0, 16, 16}, {0, 0, 64, 32}};
  NvTegraVicJob job;
  CHECK(vic_check(NvTegraVicVersion::Vic40, job) == NvTegraVicCheck::NoOutput);
  job.output = &out.image;
  job.target = {0, 0, 64, 32};
  job.layers = ArrayView<const NvTegraVicLayer>(&layer, 1);
  CHECK(vic_check(NvTegraVicVersion::Vic40, job) == NvTegraVicCheck::Ok);
  CHECK(!strcmp(vic_check_name(NvTegraVicCheck::FormatMix), "layer format"));
  // The target: empty, past the right or bottom edge, wrapping.
  job.target = {0, 0, 0, 32};
  CHECK(vic_check(NvTegraVicVersion::Vic40, job) == NvTegraVicCheck::BadTarget);
  job.target = {1, 0, 64, 32};
  CHECK(vic_check(NvTegraVicVersion::Vic40, job) == NvTegraVicCheck::BadTarget);
  job.target = {0, 0xffffffffu, 64, 2};
  CHECK(vic_check(NvTegraVicVersion::Vic40, job) == NvTegraVicCheck::BadTarget);
  job.target = {0, 0, 64, 32};
  // A layer's rectangles.
  layer.source = {8, 8, 9, 8};
  CHECK(vic_check(NvTegraVicVersion::Vic40, job) == NvTegraVicCheck::BadRect);
  layer.source = {0, 0, 16, 16};
  layer.dest = {60, 0, 5, 32};
  CHECK(vic_check(NvTegraVicVersion::Vic40, job) == NvTegraVicCheck::BadRect);
  layer.dest = {0, 0, 64, 32};
  // Formats: 8-bit onto RGB, RGB onto 8-bit, 8-bit onto another 8-bit format.
  layer.image = &l8.image;
  layer.source = {0, 0, 16, 16};
  CHECK(vic_check(NvTegraVicVersion::Vic41, job) == NvTegraVicCheck::FormatMix);
  HostImage out_r8(arena, NvTegraVicFormat::R8, 64, 32);
  job.output = &out_r8.image;
  CHECK(vic_check(NvTegraVicVersion::Vic41, job) == NvTegraVicCheck::FormatMix);
  HostImage out_l8(arena, NvTegraVicFormat::L8, 64, 32);
  job.output = &out_l8.image;
  CHECK(vic_check(NvTegraVicVersion::Vic41, job) == NvTegraVicCheck::Ok);
  layer.image = &in.image;
  CHECK(vic_check(NvTegraVicVersion::Vic41, job) == NvTegraVicCheck::FormatMix);
  job.output = &out.image;
  // Layers: too many for 4.0, any on 5.x, a null image.
  NvTegraVicLayer two[2] = {layer, layer};
  job.layers = ArrayView<const NvTegraVicLayer>(two, 2);
  CHECK(vic_check(NvTegraVicVersion::Vic40, job) == NvTegraVicCheck::TooManyLayers);
  CHECK(vic_check(NvTegraVicVersion::Vic30, job) == NvTegraVicCheck::TooManyLayers);
  CHECK(vic_check(NvTegraVicVersion::Vic41, job) == NvTegraVicCheck::Ok);
  CHECK(vic_check(NvTegraVicVersion::Vic5, job) == NvTegraVicCheck::LayersUnsupported);
  NvTegraVicLayer nine[9];
  for (NvTegraVicLayer& l : nine) l = layer;
  job.layers = ArrayView<const NvTegraVicLayer>(nine, 9);
  CHECK(vic_check(NvTegraVicVersion::Vic42, job) == NvTegraVicCheck::TooManyLayers);
  two[1].image = nullptr;
  job.layers = ArrayView<const NvTegraVicLayer>(two, 2);
  CHECK(vic_check(NvTegraVicVersion::Vic42, job) == NvTegraVicCheck::BadLayer);
  job.layers = ArrayView<const NvTegraVicLayer>();
  // Image descriptions that do not match their memory.
  NvTegraVicImage& o = out.image;
  o.shape.stride = 128;   // narrower than the width needs
  CHECK(vic_check(NvTegraVicVersion::Vic40, job) == NvTegraVicCheck::BadImage);
  o.shape.stride = 512;   // wider is fine when the pitch and the buffer follow
  o.shape.pitch = 2048;
  o.shape.bytes = 2048 * 32;
  CHECK(vic_check(NvTegraVicVersion::Vic40, job) == NvTegraVicCheck::BadImage);   // the buffer is smaller
  o.shape = *vic_shape(o.format, o.layout, 0, 64, 32);
  o.shape.pitch = 1000;
  CHECK(vic_check(NvTegraVicVersion::Vic40, job) == NvTegraVicCheck::BadImage);
  o.shape = *vic_shape(o.format, o.layout, 0, 64, 32);
  o.shape.rows = 31;
  CHECK(vic_check(NvTegraVicVersion::Vic40, job) == NvTegraVicCheck::BadImage);
  o.shape = *vic_shape(o.format, o.layout, 0, 64, 32);
  o.width = 0;
  CHECK(vic_check(NvTegraVicVersion::Vic40, job) == NvTegraVicCheck::BadImage);
  o.width = 64;
  o.format = static_cast<NvTegraVicFormat>(77);
  CHECK(vic_check(NvTegraVicVersion::Vic40, job) == NvTegraVicCheck::BadImage);
  o.format = NvTegraVicFormat::A8R8G8B8;
  UniquePointer<NvTegraBuffer> kept = util::move(o.buffer);
  CHECK(vic_check(NvTegraVicVersion::Vic40, job) == NvTegraVicCheck::BadImage);
  o.buffer = util::move(kept);
  CHECK(vic_check(NvTegraVicVersion::Vic40, job) == NvTegraVicCheck::Ok);
  // The builder refuses what the check refuses, and a small structure.
  std::vector<uint8_t> cfg(9152);
  CHECK(vic_build_config(NvTegraVicVersion::Vic40, job, ByteView(cfg.data(), cfg.size())));
  CHECK(!vic_build_config(NvTegraVicVersion::Vic40, job, ByteView(cfg.data(), 1551)));
  CHECK(!vic_build_config(NvTegraVicVersion::Vic30, job, ByteView(cfg.data(), 9151)));
  job.target = {0, 0, 65, 32};
  CHECK(!vic_build_config(NvTegraVicVersion::Vic40, job, ByteView(cfg.data(), cfg.size())));
}

// Configuration words at the document's offsets.
void test_config_words() {
  DmaArena arena;
  HostImage out(arena, NvTegraVicFormat::A8R8G8B8, 300, 200), in(arena, NvTegraVicFormat::A8B8G8R8, 40, 30);
  NvTegraVicLayer layers[2] = {{&in.image, {2, 3, 30, 20}, {10, 20, 100, 50}}, {&in.image, {0, 0, 40, 30}, {200, 100, 80, 60}}};
  NvTegraVicJob job;
  job.output = &out.image;
  job.target = {5, 6, 290, 190};
  job.background[0] = 0xffff;
  job.background[1] = 0x8000;
  job.background[2] = 0x4000;
  job.background[3] = 0x0040;
  job.flip_y = true;
  job.layers = ArrayView<const NvTegraVicLayer>(layers, 1);
  std::vector<uint8_t> c(9152 + 8);
  ByteView view(c.data(), 9152);
  // VIC 4.0: outputConfig at 0x10, outputSurfaceConfig at 0x20, slot 0 at 0x90 (slotSurfaceConfig at 0x90 + 0x40).
  CHECK(vic_build_config(NvTegraVicVersion::Vic40, job, view));
  CHECK(bits(c, 0x10, 15, 6) == 1023 && bits(c, 0x10, 25, 16) == 512 && bits(c, 0x10, 35, 26) == 256 && bits(c, 0x14, 13, 4) == 1);
  CHECK(bits(c, 0x14, 16, 16) == 0 && bits(c, 0x14, 17, 17) == 1);                       // OutputFlipX, OutputFlipY
  CHECK(bits(c, 0x18, 13, 0) == 5 && bits(c, 0x18, 29, 16) == 294 && bits(c, 0x1c, 13, 0) == 6 && bits(c, 0x1c, 29, 16) == 195);
  CHECK(bits(c, 0x20, 6, 0) == 32 && bits(c, 0x20, 14, 11) == 0 && bits(c, 0x24, 13, 0) == 299 && bits(c, 0x24, 27, 14) == 199);
  CHECK(bits(c, 0x28, 13, 0) == 511 && bits(c, 0x28, 27, 14) == 199 && bits(c, 0x2c, 13, 0) == 16383 && bits(c, 0x2c, 27, 14) == 16383);
  CHECK(bits(c, 0x90, 0, 0) == 1 && bits(c, 0x90, 8, 8) == 1 && bits(c, 0x90 + 0x14, 9, 0) == 1023 && bits(c, 0x90 + 0x14, 10, 10) == 1);
  CHECK(bits(c, 0x90 + 0x10, 19, 10) == 1023);                                             // SoftClampHigh
  CHECK(bits(c, 0x90 + 0x20, 29, 0) == (2u << 16) && bits(c, 0x90 + 0x24, 29, 0) == (31u << 16) && bits(c, 0x90 + 0x28, 29, 0) == (3u << 16) &&
        bits(c, 0x90 + 0x2c, 29, 0) == (22u << 16));
  CHECK(bits(c, 0x90 + 0x30, 13, 0) == 10 && bits(c, 0x90 + 0x30, 29, 16) == 109 && bits(c, 0x90 + 0x34, 13, 0) == 20 && bits(c, 0x90 + 0x34, 29, 16) == 69);
  CHECK(bits(c, 0xd0, 6, 0) == 31 && bits(c, 0xd0, 21, 19) == 2 && bits(c, 0xd4, 13, 0) == 39 && bits(c, 0xd4, 27, 14) == 29 && bits(c, 0xd8, 13, 0) == 255);
  CHECK(bits(c, 0x90 + 176, 0, 0) == 0);                                                    // slot 1 off
  // VIC 4.1: 8-bit alpha (BackgroundAlpha 15:8, PlanarAlpha 9:2), two slots.
  job.layers = ArrayView<const NvTegraVicLayer>(layers, 2);
  CHECK(vic_build_config(NvTegraVicVersion::Vic41, job, view));
  CHECK(bits(c, 0x10, 15, 8) == 255 && bits(c, 0x10, 7, 6) == 0 && bits(c, 0x10, 25, 16) == 512);
  CHECK(bits(c, 0x90 + 0x14, 9, 2) == 255 && bits(c, 0x90 + 176, 0, 0) == 1 && bits(c, 0x90 + 176 + 0x30, 13, 0) == 200 && bits(c, 0x90 + 2 * 176, 0, 0) == 0);
  // VIC 3.0: blending0Struct at 0x290, fetchControl0Struct at 0x300, surface 0 at 0x60.
  job.layers = ArrayView<const NvTegraVicLayer>(layers, 1);
  job.flip_x = true;
  CHECK(vic_build_config(NvTegraVicVersion::Vic30, job, view));
  CHECK(bits(c, 0x290, 6, 0) == 32 && bits(c, 0x290, 23, 14) == 1023 && bits(c, 0x290, 33, 24) == 512 && bits(c, 0x294, 11, 2) == 256);
  CHECK(bits(c, 0x290 + 0x1c, 8, 8) == 1 && bits(c, 0x290 + 0x1c, 9, 9) == 1 && bits(c, 0x290 + 0x18, 13, 0) == 299 && bits(c, 0x290 + 0x08, 13, 0) == 511);
  CHECK(bits(c, 0x300 + 0x08, 7, 0) == 1 && bits(c, 0x300 + 0x30, 17, 7) == 0x300 && bits(c, 0x300, 29, 16) == 294);
  CHECK(bits(c, 0x10 + 0x08, 13, 0) == 5 && bits(c, 0x10 + 0x0c, 29, 16) == 195);           // surfaceList0Struct's target
  CHECK(bits(c, 0x60, 0, 0) == 1 && bits(c, 0x60, 11, 5) == 31 && bits(c, 0x64, 15, 2) == 39 && bits(c, 0x60 + 0x0c, 30, 28) == 2);
  CHECK(bits(c, 0x60 + 0x20, 29, 0) == (2u << 16) && bits(c, 0x60 + 0x18, 28, 15) == 109 && bits(c, 0x60 + 0x1c, 26, 13) == 69);
  CHECK(bits(c, 0x150 + 0x08, 29, 20) == 1023 && bits(c, 0x1a0, 19, 0) == 1023 && bits(c, 0x1a0 + 0x08, 39, 20) == 1023 && bits(c, 0x240, 25, 16) == 1023);
  CHECK(bits(c, 0x2b0, 9, 0) == 1023 && bits(c, 0x2b4, 6, 4) == 4 && bits(c, 0x2b4, 14, 12) == 1 && bits(c, 0x004, 6, 0) == 31);
  // VIC 5.x: OutConfig only.
  job.layers = ArrayView<const NvTegraVicLayer>();
  CHECK(vic_build_config(NvTegraVicVersion::Vic5, job, view));
  CHECK(bits(c, 0, 7, 7) == 1 && bits(c, 0, 0, 0) == 1 && bits(c, 0, 1, 1) == 1 && bits(c, 4, 9, 0) == 32);
  CHECK(bits(c, 8, 15, 0) == 5 && bits(c, 10, 15, 0) == 294 && bits(c, 12, 15, 0) == 6 && bits(c, 14, 15, 0) == 195);
  CHECK(bits(c, 16, 15, 0) == 299 && bits(c, 18, 15, 0) == 199 && bits(c, 20, 15, 0) == 511 && bits(c, 22, 15, 0) == 199 && bits(c, 24, 15, 0) == 16383);
  CHECK(bits(c, 32, 15, 0) == 0xffff && bits(c, 34, 15, 0) == 0x8000 && bits(c, 36, 15, 0) == 0x4000 && bits(c, 38, 15, 0) == 0x40);
  // Block linear: BlkKind 1 and the block height.
  HostImage bl(arena, NvTegraVicFormat::A8R8G8B8, 300, 200, NvTegraVicLayout::BlockLinear, 4);
  job.output = &bl.image;
  job.flip_x = job.flip_y = false;
  CHECK(vic_build_config(NvTegraVicVersion::Vic42, job, view));
  CHECK(bits(c, 0x20, 14, 11) == 1 && bits(c, 0x20, 18, 15) == 4);
}

void test_methods() {
  NvTegraNvdecMethod m[kVicMaxMethods];
  const uint64_t inputs[3] = {0x30000, 0x40000, 0x50000};
  uint32_t n = vic_methods(NvTegraVicVersion::Vic40, 0x10000, 0x20000, ArrayView<const uint64_t>(inputs, 1), ArrayView<NvTegraNvdecMethod>(m, kVicMaxMethods));
  CHECK(n == 5 && m[0].method == 0x200 && m[0].value == 1 && m[1].method == 0x704 && m[1].value == (1552u / 16) << 16 && m[2].method == 0x708 &&
        m[2].value == 0x100 && m[3].method == 0x720 && m[3].value == 0x200 && m[4].method == 0x400 && m[4].value == 0x300);
  n = vic_methods(NvTegraVicVersion::Vic30, 0x10000, 0x20000, ArrayView<const uint64_t>(inputs, 1), ArrayView<NvTegraNvdecMethod>(m, kVicMaxMethods));
  CHECK(n == 5 && m[1].method == 0x700 && m[1].value == (9152u / 16) << 16 && m[2].method == 0x720 && m[3].method == 0x730 && m[4].method == 0x400);
  n = vic_methods(NvTegraVicVersion::Vic41, 0x10000, 0x20000, ArrayView<const uint64_t>(inputs, 3), ArrayView<NvTegraNvdecMethod>(m, kVicMaxMethods));
  CHECK(n == 7 && m[1].value == (2960u / 16) << 16 && m[4].method == 0x1200 && m[5].method == 0x1260 && m[6].method == 0x12c0 && m[6].value == 0x500);
  CHECK(vic_method::vic41_surface(7, 7, 2) == 0x1200 + 0x2a0 + 0x54 + 8);
  n = vic_methods(NvTegraVicVersion::Vic5, 0x10000, 0x20000, ArrayView<const uint64_t>(), ArrayView<NvTegraNvdecMethod>(m, kVicMaxMethods));
  CHECK(n == 4 && m[0].value == 0 && m[1].method == 0x704 && m[1].value == 0 && m[2].method == 0x708 && m[3].method == 0x720);
  // Refusals: unaligned or too high an address, too many inputs, no room.
  CHECK(vic_methods(NvTegraVicVersion::Vic40, 0x10080, 0x20000, ArrayView<const uint64_t>(), ArrayView<NvTegraNvdecMethod>(m, kVicMaxMethods)) == 0);
  CHECK(vic_methods(NvTegraVicVersion::Vic40, 0x10000, 1ull << 40, ArrayView<const uint64_t>(), ArrayView<NvTegraNvdecMethod>(m, kVicMaxMethods)) == 0);
  const uint64_t odd = 0x30001;
  CHECK(vic_methods(NvTegraVicVersion::Vic40, 0x10000, 0x20000, ArrayView<const uint64_t>(&odd, 1), ArrayView<NvTegraNvdecMethod>(m, kVicMaxMethods)) == 0);
  CHECK(vic_methods(NvTegraVicVersion::Vic40, 0x10000, 0x20000, ArrayView<const uint64_t>(inputs, 2), ArrayView<NvTegraNvdecMethod>(m, kVicMaxMethods)) == 0);
  CHECK(vic_methods(NvTegraVicVersion::Vic5, 0x10000, 0x20000, ArrayView<const uint64_t>(inputs, 1), ArrayView<NvTegraNvdecMethod>(m, kVicMaxMethods)) == 0);
  CHECK(vic_methods(NvTegraVicVersion::Vic40, 0x10000, 0x20000, ArrayView<const uint64_t>(), ArrayView<NvTegraNvdecMethod>(m, 3)) == 0);
}

// --- jobs through host1x

bool same(const Pixels& a, const NvTegraVicImage& b) {
  const Pixels p = pixels_of(b);
  return a.bytes == p.bytes;
}

void run_and_compare(Rig& rig, NvTegraVicSession& session, const NvTegraVicJob& job, const std::vector<const NvTegraVicImage*>& inputs, int line) {
  const Pixels before = pixels_of(*job.output);
  std::vector<Pixels> in;
  for (const NvTegraVicImage* i : inputs) in.push_back(pixels_of(*i));
  const NvTegraVicSession::Error e = session.compose(job);
  if (e != NvTegraVicSession::Error::None) {
    printf("FAILED line %d: compose: %s (%s)\n", line, vic_session_error_name(e), vic_check_name(session.check()));
    ++g_failed;
    return;
  }
  const Pixels want = expected(session.version(), job, before, in);
  if (!same(want, *job.output)) {
    printf("FAILED line %d: the output is not the CPU composition\n", line);
    ++g_failed;
  }
  expect_clean_at(rig, line);
}

void compose_on(NvTegraSoc soc) {
  Rig rig(soc);
  CHECK(rig.started);
  if (!rig.started) return;
  NvTegraVicSession session(rig.vic);
  CHECK(session.open() == NvTegraVicSession::Error::None && rig.power.users == 1);
  const NvTegraVicVersion v = session.version();
  UniquePointer<NvTegraVicImage> out = session.create_image(NvTegraVicFormat::A8R8G8B8, NvTegraVicLayout::Pitch, 0, 200, 150);
  UniquePointer<NvTegraVicImage> in = session.create_image(NvTegraVicFormat::R8G8B8A8, NvTegraVicLayout::Pitch, 0, 64, 48);
  UniquePointer<NvTegraVicImage> in2 = session.create_image(NvTegraVicFormat::B8G8R8X8, NvTegraVicLayout::Pitch, 0, 300, 20);
  CHECK(out.get() && in.get() && in2.get());
  if (!out || !in || !in2) return;
  fill_pattern(*out, 1);
  fill_pattern(*in, 2);
  fill_pattern(*in2, 3);
  // A clear of part of the output.
  NvTegraVicJob job;
  job.output = out.get();
  job.target = {10, 20, 100, 50};
  job.background[0] = 0xffff;
  job.background[1] = 0x1234;
  job.background[2] = 0xab00;
  job.background[3] = 0x7f80;
  run_and_compare(rig, session, job, {}, __LINE__);
  CHECK(rig.model.executes == 1 && rig.model.slots_drawn == 0 && session.jobs() == 1);
  job.flip_x = true;
  job.target = {0, 0, 200, 150};
  run_and_compare(rig, session, job, {}, __LINE__);
  if (v == NvTegraVicVersion::Vic5) {
    // No layers on 5.x; the status was read.
    NvTegraVicLayer layer{in.get(), {0, 0, 64, 48}, {0, 0, 200, 150}};
    job.layers = ArrayView<const NvTegraVicLayer>(&layer, 1);
    CHECK(session.compose(job) == NvTegraVicSession::Error::Unsupported && session.check() == NvTegraVicCheck::LayersUnsupported);
    CHECK(rig.model.executes == 2 && session.engine_error() == 0);
    return;
  }
  // A scaled blit with a format conversion, flipped vertically, into a target smaller than the layer.
  NvTegraVicLayer layer{in.get(), {4, 2, 50, 40}, {0, 0, 200, 150}};
  job.layers = ArrayView<const NvTegraVicLayer>(&layer, 1);
  job.flip_x = false;
  job.flip_y = true;
  job.target = {0, 10, 180, 130};
  run_and_compare(rig, session, job, {in.get()}, __LINE__);
  CHECK(rig.model.slots_drawn == 1);
  // A copy of the same size, no flips, shrinking.
  layer = NvTegraVicLayer{in.get(), {0, 0, 64, 48}, {20, 30, 64, 48}};
  job.flip_y = false;
  job.target = {0, 0, 200, 150};
  run_and_compare(rig, session, job, {in.get()}, __LINE__);
  layer = NvTegraVicLayer{in.get(), {0, 0, 64, 48}, {1, 1, 13, 7}};
  run_and_compare(rig, session, job, {in.get()}, __LINE__);
  if (v == NvTegraVicVersion::Vic41 || v == NvTegraVicVersion::Vic42) {
    // Several layers, overlapping: slot order, later on top; all eight slots.
    NvTegraVicLayer layers[8];
    for (uint32_t i = 0; i < 8; ++i) layers[i] = NvTegraVicLayer{i % 2 ? in2.get() : in.get(), {0, 0, i % 2 ? 300u : 64u, i % 2 ? 20u : 48u},
                                                                 {i * 15, i * 10, 60 + i * 5, 40}};
    job.layers = ArrayView<const NvTegraVicLayer>(layers, 8);
    job.flip_x = true;
    std::vector<const NvTegraVicImage*> inputs;
    for (const NvTegraVicLayer& l : layers) inputs.push_back(l.image);
    run_and_compare(rig, session, job, inputs, __LINE__);
    CHECK(rig.model.slots_drawn == 8);
    CHECK(rig.model.last_methods.count(0x1200 + 0x60 * 7) == 1);
    job.layers = ArrayView<const NvTegraVicLayer>(&layer, 1);   // (the array goes out of scope)
    job.flip_x = false;
  }
  // 8-bit onto its own format.
  UniquePointer<NvTegraVicImage> l8 = session.create_image(NvTegraVicFormat::L8, NvTegraVicLayout::Pitch, 0, 33, 17);
  UniquePointer<NvTegraVicImage> l8_out = session.create_image(NvTegraVicFormat::L8, NvTegraVicLayout::Pitch, 0, 70, 40);
  CHECK(l8.get() && l8_out.get());
  if (l8 && l8_out) {
    fill_pattern(*l8, 4);
    NvTegraVicLayer layer8{l8.get(), {0, 0, 33, 17}, {3, 4, 66, 34}};
    NvTegraVicJob j8;
    j8.output = l8_out.get();
    j8.target = {0, 0, 70, 40};
    j8.background[1] = 0x4400;
    j8.layers = ArrayView<const NvTegraVicLayer>(&layer8, 1);
    run_and_compare(rig, session, j8, {l8.get()}, __LINE__);
  }
  // Block linear: described (the model checks the description and the buffer size; the pixels are not modelled).
  UniquePointer<NvTegraVicImage> bl = session.create_image(NvTegraVicFormat::A8R8G8B8, NvTegraVicLayout::BlockLinear, 3, 100, 70);
  CHECK(bl.get() && bl->shape.rows == 128);
  if (bl) {
    NvTegraVicLayer from_bl{bl.get(), {0, 0, 100, 70}, {0, 0, 200, 150}};
    NvTegraVicJob jb;
    jb.output = out.get();
    jb.target = {0, 0, 200, 150};
    jb.layers = ArrayView<const NvTegraVicLayer>(&from_bl, 1);
    CHECK(session.compose(jb) == NvTegraVicSession::Error::None);
    expect_clean(rig);
  }
  // Refusals that never reach the engine.
  const uint32_t executes = rig.model.executes;
  NvTegraVicJob bad = job;
  bad.target = {0, 0, 201, 150};
  CHECK(session.compose(bad) == NvTegraVicSession::Error::Invalid && session.check() == NvTegraVicCheck::BadTarget);
  NvTegraVicLayer mix{l8.get(), {0, 0, 33, 17}, {0, 0, 10, 10}};
  bad.target = {0, 0, 200, 150};
  bad.layers = ArrayView<const NvTegraVicLayer>(&mix, 1);
  CHECK(session.compose(bad) == NvTegraVicSession::Error::Unsupported && session.check() == NvTegraVicCheck::FormatMix);
  CHECK(rig.model.executes == executes);
  session.close();
  CHECK(rig.power.users == 0 && session.compose(job) == NvTegraVicSession::Error::Closed);
}

void test_compose() {
  compose_on(NvTegraSoc::Tegra124);
  compose_on(NvTegraSoc::Tegra210);
  compose_on(NvTegraSoc::Tegra186);
  compose_on(NvTegraSoc::Tegra194);
  compose_on(NvTegraSoc::Tegra234);
  compose_on(NvTegraSoc::Tegra264);
}

// --- failures

void test_start_refusals() {
  Rig rig(NvTegraSoc::Tegra210);
  CHECK(rig.started && rig.vic.running() && rig.vic.version() == NvTegraVicVersion::Vic40);
  NvTegraVic other;
  NvTegraNvdecLink::Config c = rig.config();
  c.client.host1x_class = host1x_class::kNvDec;
  CHECK(!other.start(c) && !other.running());
  c = rig.config();
  c.allocator = nullptr;
  CHECK(!other.start(c));
  c = rig.config();
  c.host1x = nullptr;
  CHECK(!other.start(c));
  c = rig.config();
  c.client.shared_domain = true;   // no shared domain given
  CHECK(!other.start(c));
  Rig old(NvTegraSoc::Tegra30);   // no VIC on Tegra30
  CHECK(!old.started && !old.vic.running());
  // A session of an engine that never started.
  NvTegraVicSession none(other);
  CHECK(none.open() == NvTegraVicSession::Error::Closed && !none.create_image(NvTegraVicFormat::L8, NvTegraVicLayout::Pitch, 0, 1, 1));
}

void test_power_channels_sessions() {
  Rig rig(NvTegraSoc::Tegra186);
  rig.power.fail = true;
  NvTegraVicSession a(rig.vic);
  CHECK(a.open() == NvTegraVicSession::Error::Power && rig.power.users == 0 && rig.vic.sessions() == 0);
  rig.power.fail = false;
  // No channel: every channel taken.
  std::vector<NvTegraChannel*> taken;
  while (NvTegraChannel* ch = rig.host1x.acquire_channel()) taken.push_back(ch);
  CHECK(a.open() == NvTegraVicSession::Error::NoChannel && rig.power.users == 0);
  for (NvTegraChannel* ch : taken) rig.host1x.release_channel(ch);
  // No syncpoint: every syncpoint taken.
  std::vector<uint32_t> ids;
  while (Optional<uint32_t> id = rig.host1x.allocate_syncpoint()) ids.push_back(*id);
  CHECK(a.open() == NvTegraVicSession::Error::NoSyncpoint && rig.power.users == 0);
  for (uint32_t id : ids) rig.host1x.free_syncpoint(id);
  // At most eight sessions.
  std::vector<UniquePointer<NvTegraVicSession>> sessions;
  for (int i = 0; i < 8; ++i) {
    sessions.push_back(UniquePointer<NvTegraVicSession>::make(rig.board.arena, rig.vic));
    CHECK(sessions.back()->open() == NvTegraVicSession::Error::None);
  }
  CHECK(a.open() == NvTegraVicSession::Error::TooMany && rig.vic.sessions() == 8);
  sessions.pop_back();
  CHECK(a.open() == NvTegraVicSession::Error::None && rig.vic.sessions() == 8);
  CHECK(!strcmp(vic_session_error_name(NvTegraVicSession::Error::TooMany), "too many sessions"));
}

void test_out_of_memory() {
  Rig rig(NvTegraSoc::Tegra194);
  const uint64_t before = rig.board.arena.live_device_allocations();
  bool opened = false;
  for (uint32_t n = 0; n < 20 && !opened; ++n) {
    NvTegraVicSession s(rig.vic);
    rig.board.arena.fail_after(n);
    const NvTegraVicSession::Error e = s.open();
    rig.board.arena.clear_failures();
    opened = e == NvTegraVicSession::Error::None;
    if (!opened && e != NvTegraVicSession::Error::OutOfMemory && e != NvTegraVicSession::Error::NoChannel) {
      printf("FAILED line %d: open at failure %u: %s\n", __LINE__, n, vic_session_error_name(e));
      ++g_failed;
    }
    if (!opened) CHECK(rig.power.users == 0 && rig.vic.sessions() == 0 &&
                       rig.board.arena.live_device_allocations() == before);
  }
  CHECK(opened && rig.power.users == 0 && rig.board.arena.live_device_allocations() == before);
  NvTegraVicSession s(rig.vic);
  CHECK(s.open() == NvTegraVicSession::Error::None);
  const uint64_t open_allocations = rig.board.arena.live_device_allocations();
  for (uint32_t n = 0; n < 3; ++n) {
    rig.board.arena.fail_after(n);
    UniquePointer<NvTegraVicImage> image = s.create_image(NvTegraVicFormat::A8R8G8B8, NvTegraVicLayout::Pitch, 0, 64, 64);
    rig.board.arena.clear_failures();
    if (!image) CHECK(rig.board.arena.live_device_allocations() == open_allocations);
  }
  UniquePointer<NvTegraVicImage> image = s.create_image(NvTegraVicFormat::A8R8G8B8, NvTegraVicLayout::Pitch, 0, 64, 64);
  CHECK(image.get() != nullptr);
  CHECK(!s.create_image(NvTegraVicFormat::A8R8G8B8, NvTegraVicLayout::Pitch, 0, 0, 64));
  image.reset();
  s.close();
  CHECK(rig.board.arena.live_device_allocations() == before && rig.power.users == 0);
}

void test_hang_error_shutdown() {
  {
    Rig rig(NvTegraSoc::Tegra210);
    NvTegraVicSession s(rig.vic);
    CHECK(s.open() == NvTegraVicSession::Error::None);
    UniquePointer<NvTegraVicImage> out = s.create_image(NvTegraVicFormat::A8R8G8B8, NvTegraVicLayout::Pitch, 0, 32, 32);
    if (!out) return;
    NvTegraVicJob job;
    job.output = out.get();
    job.target = {0, 0, 32, 32};
    job.background[1] = 0xffff;
    rig.board.host1x.hang(FakeNvTegraVic::kClass);
    CHECK(s.compose(job) == NvTegraVicSession::Error::Timeout);
    rig.board.host1x.hang(FakeNvTegraVic::kClass, false);
    rig.model.violations.clear();
    rig.board.host1x.clear_violations();
    run_and_compare(rig, s, job, {}, __LINE__);   // the session goes on with a new syncpoint
  }
  {
    Rig rig(NvTegraSoc::Tegra264);
    NvTegraVicSession s(rig.vic);
    CHECK(s.open() == NvTegraVicSession::Error::None);
    UniquePointer<NvTegraVicImage> out = s.create_image(NvTegraVicFormat::X8R8G8B8, NvTegraVicLayout::Pitch, 0, 32, 32);
    if (!out) return;
    NvTegraVicJob job;
    job.output = out.get();
    job.target = {0, 0, 32, 32};
    rig.model.error_status = 0x1234;
    CHECK(s.compose(job) == NvTegraVicSession::Error::Engine && s.engine_error() == 0x1234);
    rig.model.error_status = 0;
    CHECK(s.compose(job) == NvTegraVicSession::Error::None && s.engine_error() == 0);
    CHECK(rig.model.last_methods.count(0x738) == 1);
    expect_clean(rig);
  }
  {
    // The engine shut down under a session: it refuses, its hardware is back, its images can still be freed.
    Rig rig(NvTegraSoc::Tegra186);
    NvTegraVicSession s(rig.vic);
    CHECK(s.open() == NvTegraVicSession::Error::None);
    UniquePointer<NvTegraVicImage> out = s.create_image(NvTegraVicFormat::A8R8G8B8, NvTegraVicLayout::Pitch, 0, 32, 32);
    if (!out) return;
    NvTegraVicJob job;
    job.output = out.get();
    job.target = {0, 0, 32, 32};
    CHECK(s.compose(job) == NvTegraVicSession::Error::None);
    rig.vic.shutdown();
    CHECK(!rig.vic.running() && rig.power.users == 0 && !s.is_open());
    CHECK(s.compose(job) == NvTegraVicSession::Error::Closed && s.open() == NvTegraVicSession::Error::Closed);
    CHECK(!s.create_image(NvTegraVicFormat::A8R8G8B8, NvTegraVicLayout::Pitch, 0, 8, 8));
    out.reset();
    CHECK(rig.vic.start(rig.config()));
    NvTegraVicSession again(rig.vic);
    CHECK(again.open() == NvTegraVicSession::Error::None);
    expect_clean(rig);
  }
}

}  // namespace

int main() {
  test_tables();
  test_versions_and_shapes();
  test_check();
  test_config_words();
  test_methods();
  test_compose();
  test_start_refusals();
  test_power_channels_sessions();
  test_out_of_memory();
  test_hang_error_shutdown();
  if (g_failed) {
    printf("NvTegraVicTest: %d FAILED\n", g_failed);
    return 1;
  }
  printf("NvTegraVicTest: all passed\n");
  return 0;
}
