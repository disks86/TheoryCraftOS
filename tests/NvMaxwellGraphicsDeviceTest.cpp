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

// The 3D device (status checklist Q6) over a GM107 board whose host model runs the submission's channels and whose engine model
// (FakeNvMaxwellEngines.hpp) carries out the copy engine's LAUNCH_DMA and the 3D class's CLEAR_SURFACE: resources, the pixel round trip
// through the copy engine, clears seen by read_pixels, presentation, the method stream of a draw (programs, attributes, streams, constant
// buffers, texture headers and samplers, instancing), the texture pools running over, the failure paths (bad arguments, a channel that
// dies, memory that runs out) and the release of everything. A GP104 board with linux-firmware's files and the board's ACR falcons
// (FakeNvMaxwellAcr) runs the same device on PASCAL_B (0xc197), the Pascal copy class and the Pascal texture header (TEXHEAD_BL with
// ADDRESS_BITS48TO32), over version 2 page tables. The instance bound through DriverHost (BAR1 through the kernel's register mapper,
// FakeNvMaxwellBar1Mapper) offers the device through graphics_device() and drops it when it stops and suspends.
#include <stdio.h>
#include <string.h>
#include <memory>
#include <string>
#include <vector>
#include "FakeNvMaxwellAcr.hpp"
#include "FakeNvMaxwellBoard.hpp"
#include "FakeNvMaxwellEngines.hpp"
#include "FakeNvMaxwellFirmware.hpp"
#include "FakeNvMaxwellHost.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellDescriptors.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellGraphicsDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellInstance.hpp"

namespace hardware::nv_maxwell {
void register_nv_maxwell(driver::DriverRegistry& registry);
}

using namespace hardware;
using namespace hardware::nv_maxwell;
using hardware::driver::MemoryFirmwareSource;
using nvmtest::FakeNvMaxwellBoard;
using nvmtest::FakeNvMaxwellEngines;
using nvmtest::FakeNvMaxwellHost;
using Image = MemoryFirmwareSource::Image;

namespace {

constexpr uint16_t kGm107Device = 0x1380;
constexpr uint32_t kContextSize = 0x6000;

std::vector<uint8_t> pattern(size_t n, uint8_t seed) {
  std::vector<uint8_t> out(n);
  for (size_t i = 0; i < n; ++i) out[i] = static_cast<uint8_t>(seed + i * 5);
  return out;
}
ConstByteView view(const std::vector<uint8_t>& v) { return ConstByteView(v.data(), v.size()); }

struct NouveauFiles {
  NouveauFiles() : fc(pattern(0x400, 0x11)), fd(pattern(0x100, 0x22)), gc(pattern(0x300, 0x33)), gd(pattern(0x80, 0x44)) {
    for (uint32_t i = 0; i < 8; ++i) fd[i] = static_cast<uint8_t>(i % 4 == 1 ? 0x02 : 0);
    for (uint32_t i = 0; i < 16; ++i) gd[i] = static_cast<uint8_t>(i % 4 == 1 ? 0x03 : 0);
    images[0] = {StringView("nouveau/nv117_fuc409c"), view(fc)};
    images[1] = {StringView("nouveau/nv117_fuc409d"), view(fd)};
    images[2] = {StringView("nouveau/nv117_fuc41ac"), view(gc)};
    images[3] = {StringView("nouveau/nv117_fuc41ad"), view(gd)};
  }
  std::vector<uint8_t> fc, fd, gc, gd;
  Image images[4];
};

struct Aperture final : INvMaxwellAperture {
  ByteView map(uint64_t offset, uint64_t bytes) override {
    buffers.push_back(std::make_unique<std::vector<uint32_t>>((bytes + 3) / 4, 0));
    const ByteView v(reinterpret_cast<uint8_t*>(buffers.back()->data()), bytes);
    if (device && host && offset == device->userd_bar1()) host->vram(device->userd().address, v);
    return v;
  }
  std::vector<std::unique_ptr<std::vector<uint32_t>>> buffers;
  NvMaxwellDevice* device = nullptr;
  FakeNvMaxwellHost* host = nullptr;
};

// A display that keeps what present() showed.
struct FakeDisplay final : IGraphicsProcessingUnit {
  const char* name() const override { return "fake display"; }
  bool initialize() override { return true; }
  void shutdown() override {}
  uint32_t mode_count() const override { return 1; }
  bool mode_info(uint32_t, DisplayMode*) const override { return false; }
  uint32_t current_mode() const override { return 0; }
  bool set_mode(uint32_t) override { return false; }
  uint32_t width() const override { return kW; }
  uint32_t height() const override { return kH; }
  void put_pixel(uint32_t x, uint32_t y, uint32_t color) override {
    if (x < kW && y < kH) screen[y * kW + x] = color;
  }
  void fill_rect(uint32_t, uint32_t, uint32_t, uint32_t, uint32_t) override {}
  void copy_rect(uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t) override {}
  void clear(uint32_t) override {}
  void present() override { ++presents; }
  uint32_t glyph_width() const override { return 8; }
  uint32_t glyph_height() const override { return 16; }
  void draw_char(uint32_t, uint32_t, char, uint32_t, uint32_t) override {}
  void draw_text(uint32_t, uint32_t, const char*, uint32_t, uint32_t) override {}
  static constexpr uint32_t kW = 64, kH = 64;
  std::vector<uint32_t> screen = std::vector<uint32_t>(kW * kH, 0);
  uint32_t presents = 0;
};

struct Rig {
  // `acr_files`: a GP10x board with linux-firmware's ACR and GR files and the ACR falcons, so that PGRAPH runs on NVIDIA's firmware.
  explicit Rig(uint16_t chipset = 0x117, uint16_t device = kGm107Device, bool acr_files = false)
      : b(chipset, device), host(b), engines(host), submission(b.arena), device_id(device) {
    if (acr_files) {
      b.model_gr(kContextSize);
      acr = std::make_unique<nvmtest::FakeNvMaxwellAcr>(b);
      fw = std::make_unique<nvmfw::FirmwareSet>("gp104", true, false, true, true, true);
      fw->add_gr_lists("gp104", 0xc197);
      b.firmware = *fw->source;
    } else if (chipset == 0x117) {
      b.model_gr(kContextSize);
      b.install_vbios();
      b.firmware = MemoryFirmwareSource{ArrayView<const Image>(files.images, 4)};
    } else {
      b.model_gr();   // no ACR files: the device runs without PGRAPH
    }
    aperture.host = &host;
    kept.emplace(b.arena);
  }
  ~Rig() {
    gd.reset();
    if (d.has_value()) {
      d->stop();
      aperture.device = nullptr;
      d.reset();
    }
    submission.release();
  }
  bool start() {
    NvMaxwellDeviceConfig c;
    c.allocator = &b.arena;
    c.bar0 = &b.bar0;
    c.time = &b.time;
    c.firmware = &b.firmware;
    c.pci_device = device_id;
    c.subsystem_vendor = 0x1043;
    c.subsystem_device = 0x8517;
    c.bar1_bytes = nvmtest::kBoardBar1Bytes;
    c.bar2_bytes = nvmtest::kBoardBar2Bytes;
    c.kept = &kept.value();
    c.bar1_cpu = &aperture;
    c.submission = &submission;
    d.emplace(c);
    aperture.device = &d.value();
    if (d->start() != NvMaxwellStatus::Ok || !d->channels_attached()) return false;
    host.start_clock();
    return d->pgraph().running() || b.chipset != 0x117;
  }
  NvMaxwellGdConfig config() {
    NvMaxwellGdConfig g;
    g.allocator = &b.arena;
    g.submission = &submission;
    g.chip = d->chip();
    g.sm_count = d->pgraph().topology().sm_nr;
    g.copy_engine = 0;
    g.display = &display;
    return g;
  }
  bool make_device() {
    gd.emplace(config());
    return gd->initialize();
  }

  FakeNvMaxwellBoard b;
  std::unique_ptr<nvmtest::FakeNvMaxwellAcr> acr;
  std::unique_ptr<nvmfw::FirmwareSet> fw;
  FakeNvMaxwellHost host;
  FakeNvMaxwellEngines engines;
  NouveauFiles files;
  Optional<NvMaxwellPgraphKept> kept;
  NvMaxwellSubmission submission;
  Aperture aperture;
  Optional<NvMaxwellDevice> d;
  FakeDisplay display;
  Optional<NvMaxwellGraphicsDevice> gd;
  uint16_t device_id;
};

bool clean(Rig& r) {
  bool ok = true;
  for (const std::string& v : r.host.violations()) {
    printf("  host violation: %s\n", v.c_str());
    ok = false;
  }
  for (const std::string& e : r.engines.errors) {
    printf("  engine error: %s\n", e.c_str());
    ok = false;
  }
  return ok;
}

std::vector<FakeNvMaxwellHost::Method> methods_of(const FakeNvMaxwellHost& h, uint32_t channel) {
  std::vector<FakeNvMaxwellHost::Method> out;
  for (const auto& m : h.methods())
    if (m.channel == channel) out.push_back(m);
  return out;
}
// The data of the last write of `method` on `channel` (or `fallback` when there is none).
uint32_t last(const FakeNvMaxwellHost& h, uint32_t channel, uint32_t method, uint32_t fallback = 0xdeadbeefu) {
  uint32_t v = fallback;
  for (const auto& m : h.methods())
    if (m.channel == channel && m.method == method) v = m.data;
  return v;
}
uint32_t count_of(const FakeNvMaxwellHost& h, uint32_t channel, uint32_t method) {
  uint32_t n = 0;
  for (const auto& m : h.methods()) n += m.channel == channel && m.method == method;
  return n;
}
uint32_t fbits(float f) {
  uint32_t v;
  memcpy(&v, &f, 4);
  return v;
}
uint32_t word_at(ConstByteView v, uint64_t offset) {
  return uint32_t{v[offset]} | uint32_t{v[offset + 1]} << 8 | uint32_t{v[offset + 2]} << 16 | uint32_t{v[offset + 3]} << 24;
}
uint32_t field(const uint32_t* w, descriptors::Field f) { return (w[f.dword()] & f.put(~0u)) >> (f.first % 32); }

graphics::ImageDesc image_desc(uint32_t w, uint32_t h, graphics::Format f, uint32_t usage) {
  graphics::ImageDesc d;
  d.extent = {w, h};
  d.format = f;
  d.usage = usage;
  return d;
}

const char* const kVertex =
    "VERT\n"
    "DCL IN[0]\n"
    "DCL OUT[0], POSITION\n"
    "DCL OUT[1], GENERIC[0]\n"
    "DCL CONST[0]\n"
    "ADD OUT[0], IN[0], CONST[0]\n"
    "MOV OUT[1], IN[0]\n"
    "END\n";
const char* const kTextured =
    "FRAG\n"
    "DCL IN[0], GENERIC[0], PERSPECTIVE\n"
    "DCL OUT[0], COLOR\n"
    "DCL SAMP[0]\n"
    "DCL SVIEW[0], 2D, FLOAT\n"
    "DCL TEMP[0]\n"
    "TEX TEMP[0], IN[0], SAMP[0], 2D\n"
    "MOV OUT[0], TEMP[0]\n"
    "END\n";
const char* const kFlat =
    "FRAG\n"
    "DCL OUT[0], COLOR\n"
    "IMM[0] FLT32 { 1.0, 0.5, 0.0, 1.0 }\n"
    "MOV OUT[0], IMM[0]\n"
    "END\n";

graphics::IShaderModule* shader(NvMaxwellGraphicsDevice& gd, graphics::ShaderStage stage, const char* tgsi) {
  graphics::ShaderModuleDesc d;
  d.stage = stage;
  d.tgsi = tgsi;
  graphics::IShaderModule* m = gd.create_shader_module(d);
  if (!m) printf("  shader: %s (%s)\n", gd.last_shader_message(), gd_failure_name(gd.failure()));
  return m;
}

// --- Set-up, info, buffers --------------------------------------------------------------------------------------------------------------

void test_initialize() {
  Rig r;
  CHECK(r.start());
  CHECK(r.make_device());
  NvMaxwellGraphicsDevice& gd = r.gd.value();
  CHECK(gd.ready() && gd.graphics_channel() != 0 && gd.copy_channel() != 0 && gd.graphics_channel() != gd.copy_channel());
  const graphics::DeviceInfo info = gd.info();
  CHECK(info.accelerated && info.kind == graphics::DeviceKind::Gpu && info.blend_constant);
  CHECK((info.features & graphics::kFeatureInstancing) && (info.features & graphics::kFeatureVertexFormats) && (info.features & graphics::kFeatureLines));
  CHECK(info.limits.texture_units == kGdTextureUnits && info.limits.vertex_buffers == kGdVertexBuffers && info.limits.color_targets == 1);
  CHECK(gd.max_image_dimension() == kGdMaxDimension && gd.buffers_in_place());
  // The initial state on the graphics channel (emit_init): the code segment, local memory, the pools, the constant buffers, the
  // conventions of the interface.
  const uint32_t g = gd.graphics_channel();
  CHECK_EQ(last(r.host, g, 0x1608), static_cast<uint32_t>(gd.code_address() >> 32));
  CHECK_EQ(last(r.host, g, 0x160c), static_cast<uint32_t>(gd.code_address()));
  CHECK_EQ(last(r.host, g, 0x0794), static_cast<uint32_t>(gd.local_memory_address()));
  CHECK_EQ(last(r.host, g, 0x079c), static_cast<uint32_t>(gd.local_memory_bytes()));
  CHECK_EQ(last(r.host, g, 0x07a0), kGdLocalBytesPerWarp);
  CHECK_EQ(last(r.host, g, 0x077c), kGdLocalWindow);
  // Local memory: (2048 * 32 + 0x200) * 64 per SM aligned to 0x8000, times the SMs, aligned to 128 KiB.
  const uint64_t per_sm = ((uint64_t{kGdLocalBytesPerWarp} * 64) + 0x7fff) & ~uint64_t{0x7fff};
  const uint64_t sms = r.d->pgraph().topology().sm_nr;
  CHECK(sms != 0);
  CHECK_EQ(gd.local_memory_bytes(), (per_sm * sms + 0x1ffff) & ~uint64_t{0x1ffff});
  CHECK_EQ(last(r.host, g, 0x1578), static_cast<uint32_t>(gd.tic_address()));
  CHECK_EQ(last(r.host, g, 0x157c), kGdPoolEntries - 1);
  CHECK_EQ(last(r.host, g, 0x1560), static_cast<uint32_t>(gd.tsc_address()));
  CHECK_EQ(last(r.host, g, 0x1564), kGdPoolEntries - 1);
  CHECK_EQ(last(r.host, g, 0x2608), 2u);                       // SET_BINDLESS_TEXTURE: the handles in c[2]
  CHECK_EQ(count_of(r.host, g, 0x2410), 3u);                   // BIND_GROUP_CONSTANT_BUFFER, vertex group: slots 0, 1, 2
  CHECK_EQ(count_of(r.host, g, 0x2410 + 4 * 0x20), 3u);        // pixel group
  CHECK_EQ(last(r.host, g, 0x2410 + 4 * 0x20), 1u | (2u << 4));
  CHECK_EQ(last(r.host, g, 0x0d7c), 1u);                       // SET_VIEWPORT_Z_CLIP ZERO_TO_POSITIVE_W
  CHECK_EQ(last(r.host, g, 0x13ac) & 1, 0u);                   // SET_WINDOW_ORIGIN upper left
  CHECK_EQ(last(r.host, g, 0x2000 + 0x40 * 2), 0u);            // the tessellation and geometry slots off
  // Initialising twice is a no-op; buffers.
  CHECK(gd.initialize());
  graphics::IBuffer* buf = gd.create_buffer(100, graphics::kBufferVertex);
  CHECK(buf && buf->size() == 100 && buf->map().size() == 100);
  if (buf) {
    buf->map()[99] = 0x5a;
    buf->unmap();
    const auto* nb = static_cast<NvMaxwellGdBuffer*>(buf);
    CHECK(nb->gpu_address() != 0 && (nb->gpu_address() & 0xfff) == 0);
    gd.destroy_buffer(buf);
  }
  CHECK(gd.create_buffer(0, graphics::kBufferVertex) == nullptr);
  gd.clear_failure();
  CHECK(gd.create_buffer(64, graphics::kBufferStorage) == nullptr && gd.failure() == GdFailure::Unsupported);
  gd.destroy_buffer(nullptr);   // not one of the device's: ignored
  CHECK(clean(r));
}

// An incomplete configuration, a submission that is not attached.
void test_refused_configurations() {
  Rig r;
  NvMaxwellGdConfig c;
  c.allocator = &r.b.arena;
  c.submission = &r.submission;
  NvMaxwellGraphicsDevice before_start(c);
  CHECK(!before_start.initialize() && before_start.failure() == GdFailure::Unsupported);
  CHECK(before_start.create_buffer(16, 0) == nullptr && before_start.create_command_buffer() != nullptr);
  CHECK(r.start());
  NvMaxwellGdConfig no_sms = r.config();
  no_sms.sm_count = 0;
  NvMaxwellGraphicsDevice a(no_sms);
  CHECK(!a.initialize());
  NvMaxwellGdConfig bad_ce = r.config();
  bad_ce.copy_engine = 7;   // not a copy engine the chip has
  NvMaxwellGraphicsDevice b(bad_ce);
  CHECK(!b.initialize() && b.failure() == GdFailure::SubmitRefused && b.last_status() == NvMaxwellStatus::BadArgument);
  CHECK(!b.ready() && b.graphics_channel() == 0 && b.copy_channel() == 0);
  CHECK(clean(r));
}

// --- Pixels through the copy engine ----------------------------------------------------------------------------------------------------

void test_pixels() {
  Rig r;
  CHECK(r.start() && r.make_device());
  NvMaxwellGraphicsDevice& gd = r.gd.value();
  for (const graphics::Format f : {graphics::Format::B8G8R8A8Unorm, graphics::Format::R8G8B8A8Unorm}) {
    // 37 x 19: neither a whole number of GOBs wide (148 bytes in 192) nor high (19 rows in 24).
    graphics::IImage* image = gd.create_image(image_desc(37, 19, f, graphics::kImageColorAttachment | graphics::kImageSampled));
    CHECK(image != nullptr);
    if (!image) continue;
    const auto* ni = static_cast<NvMaxwellGdImage*>(image);
    CHECK(ni->pitch_bytes() == 192 && ni->rows() == 24 && ni->surface_bytes() == 192u * 24);
    CHECK((ni->gpu_address() & 0x1ff) == 0);
    std::vector<uint32_t> pixels(37 * 19);
    for (size_t i = 0; i < pixels.size(); ++i) pixels[i] = 0x80000000u | static_cast<uint32_t>(i * 0x010203u);
    const size_t copies = r.engines.copies.size();
    CHECK(image->write_pixels(ArrayView<const uint32_t>(pixels.data(), pixels.size())));
    CHECK(r.engines.copies.size() == copies + 1);
    if (r.engines.copies.size() == copies + 1) {
      const auto& k = r.engines.copies.back();
      CHECK(k.src_pitch && !k.dst_pitch && k.dst == ni->gpu_address() && k.line == 37 * 4 && k.lines == 19);
    }
    // The block-linear bytes (as the engine model lays them out) hold the pixel in the format's byte order.
    for (const auto& xy : {std::pair<uint32_t, uint32_t>{0, 0}, {36, 0}, {16, 7}, {17, 8}, {36, 18}}) {
      const uint32_t p = pixels[xy.second * 37 + xy.first];
      const std::vector<uint8_t> got = r.engines.read(ni->gpu_address() + FakeNvMaxwellEngines::bl_offset(192, xy.first * 4, xy.second), 4);
      CHECK(got.size() == 4);
      if (got.size() != 4) continue;
      const uint8_t red = static_cast<uint8_t>(p >> 16), blue = static_cast<uint8_t>(p);
      CHECK(got[0] == (f == graphics::Format::B8G8R8A8Unorm ? blue : red));
      CHECK(got[1] == static_cast<uint8_t>(p >> 8) && got[3] == static_cast<uint8_t>(p >> 24));
      CHECK(got[2] == (f == graphics::Format::B8G8R8A8Unorm ? red : blue));
    }
    std::vector<uint32_t> back(37 * 19, 0);
    CHECK(image->read_pixels(ArrayView<uint32_t>(back.data(), back.size())));
    CHECK(back == pixels);
    if (r.engines.copies.size() == copies + 2) {
      const auto& k = r.engines.copies.back();
      CHECK(!k.src_pitch && k.dst_pitch && k.src == ni->gpu_address());
    }
    // Wrong sizes.
    CHECK(!image->read_pixels(ArrayView<uint32_t>(back.data(), back.size() - 1)));
    CHECK(!image->write_pixels(ArrayView<const uint32_t>(pixels.data(), 5)));
    gd.destroy_image(image);
  }
  CHECK(gd.transfers() == 4);
  // A depth image takes no pixels; refused images.
  graphics::IImage* depth = gd.create_image(image_desc(16, 16, graphics::Format::D32Float, graphics::kImageDepthAttachment));
  CHECK(depth != nullptr);
  uint32_t one = 0;
  if (depth) CHECK(!depth->read_pixels(ArrayView<uint32_t>(&one, 1)) && !depth->write_pixels(ArrayView<const uint32_t>(&one, 1)));
  gd.destroy_image(depth);
  graphics::ImageDesc d = image_desc(16, 16, graphics::Format::B8G8R8A8Unorm, graphics::kImageColorAttachment);
  d.mip_levels = 2;
  CHECK(gd.create_image(d) == nullptr);
  d = image_desc(16, 16, graphics::Format::R16G16B16A16Float, graphics::kImageColorAttachment);
  CHECK(gd.create_image(d) == nullptr);
  d = image_desc(0, 16, graphics::Format::B8G8R8A8Unorm, graphics::kImageColorAttachment);
  CHECK(gd.create_image(d) == nullptr);
  d = image_desc(kGdMaxDimension + 1, 16, graphics::Format::B8G8R8A8Unorm, graphics::kImageColorAttachment);
  CHECK(gd.create_image(d) == nullptr);
  d = image_desc(16, 16, graphics::Format::D32Float, graphics::kImageDepthAttachment);
  d.stencil = true;
  CHECK(gd.create_image(d) == nullptr);
  d = image_desc(16, 16, graphics::Format::D32Float, graphics::kImageSampled);
  CHECK(gd.create_image(d) == nullptr);
  d = image_desc(16, 16, graphics::Format::B8G8R8A8Unorm, graphics::kImageColorAttachment);
  d.layers = 2;
  CHECK(gd.create_image(d) == nullptr);
  CHECK(clean(r));
}

// --- Clears and presentation -----------------------------------------------------------------------------------------------------------

void test_clear_and_present() {
  Rig r;
  CHECK(r.start() && r.make_device());
  NvMaxwellGraphicsDevice& gd = r.gd.value();
  graphics::IImage* colour = gd.create_image(image_desc(40, 20, graphics::Format::B8G8R8A8Unorm, graphics::kImageColorAttachment | graphics::kImagePresent));
  graphics::IImage* depth = gd.create_image(image_desc(40, 20, graphics::Format::D32Float, graphics::kImageDepthAttachment));
  graphics::ICommandBuffer* cb = gd.create_command_buffer();
  CHECK(colour && depth && cb);
  if (!colour || !depth || !cb) return;
  cb->begin();
  graphics::RenderPassBegin pass;
  pass.color = colour;
  pass.depth = depth;
  pass.clear_color_value = {1.0f, 0.5f, 0.0f, 1.0f};
  pass.clear_depth_value = 0.75f;
  cb->begin_render_pass(pass);
  cb->end_render_pass();
  CHECK(gd.submit(cb));
  CHECK(gd.failure() == GdFailure::None && gd.submissions() == 1);
  CHECK(r.engines.colour_clears == 1 && r.engines.depth_clears == 1);
  const uint32_t g = gd.graphics_channel();
  // The targets: colour target 0 block-linear A8R8G8B8 40 x 20; ZF32 depth of the same size; the surface clip; the default viewport.
  const auto* nc = static_cast<NvMaxwellGdImage*>(colour);
  const auto* nd = static_cast<NvMaxwellGdImage*>(depth);
  CHECK_EQ(last(r.host, g, 0x804), static_cast<uint32_t>(nc->gpu_address()));
  CHECK(last(r.host, g, 0x808) == 40 && last(r.host, g, 0x80c) == 20 && last(r.host, g, 0x810) == 0xcf && last(r.host, g, 0x814) == 0);
  CHECK_EQ(last(r.host, g, 0x121c) & 0xf, 1u);
  CHECK_EQ(last(r.host, g, 0xfe4), static_cast<uint32_t>(nd->gpu_address()));
  CHECK(last(r.host, g, 0xfe8) == 0x0a && last(r.host, g, 0x1228) == 40 && last(r.host, g, 0x122c) == 20 && last(r.host, g, 0x1538) == 1);
  CHECK(last(r.host, g, 0xff4) == (40u << 16) && last(r.host, g, 0xff8) == (20u << 16));
  CHECK(last(r.host, g, 0xa00) == fbits(20.0f) && last(r.host, g, 0xa04) == fbits(10.0f) && last(r.host, g, 0xa08) == fbits(1.0f));
  CHECK(last(r.host, g, 0xa0c) == fbits(20.0f) && last(r.host, g, 0xa10) == fbits(10.0f) && last(r.host, g, 0xa14) == fbits(0.0f));
  CHECK(last(r.host, g, 0xc00) == (40u << 16) && last(r.host, g, 0xc04) == (20u << 16));
  CHECK(last(r.host, g, 0xe04) == (40u << 16) && last(r.host, g, 0xe08) == (20u << 16));
  CHECK(last(r.host, g, 0xd80) == fbits(1.0f) && last(r.host, g, 0xd84) == fbits(0.5f) && last(r.host, g, 0xd90) == fbits(0.75f));
  CHECK_EQ(last(r.host, g, 0x19d0), 0x3du);   // Z (0), R, G, B, A (2-5) of target 0, not stencil (1)
  // The clear as read_pixels sees it: (1, 0.5, 0, 1) is 0xffff8000.
  std::vector<uint32_t> px(40 * 20, 0);
  CHECK(colour->read_pixels(ArrayView<uint32_t>(px.data(), px.size())));
  bool all = true;
  for (uint32_t p : px) all &= p == 0xffff8000u;
  CHECK(all);
  // The depth surface holds 0.75 everywhere (as the model writes it).
  const std::vector<uint8_t> z = r.engines.read(nd->gpu_address() + FakeNvMaxwellEngines::bl_offset(192, 39 * 4, 19), 4);
  CHECK(z.size() == 4 && (uint32_t{z[0]} | uint32_t{z[1]} << 8 | uint32_t{z[2]} << 16 | uint32_t{z[3]} << 24) == fbits(0.75f));
  // A pass without clears clears nothing.
  cb->begin();
  pass.clear_color = false;
  pass.clear_depth = false;
  cb->begin_render_pass(pass);
  cb->end_render_pass();
  CHECK(gd.submit(cb) && r.engines.colour_clears == 1 && r.engines.depth_clears == 1);
  // Present: the frame goes to the display.
  CHECK(gd.present(colour));
  CHECK(r.display.presents == 1 && r.display.screen[0] == 0xffff8000u && r.display.screen[19 * 64 + 39] == 0xffff8000u &&
        r.display.screen[20 * 64] == 0);
  // An image that is not for presenting, a depth image, a foreign pointer.
  graphics::IImage* plain = gd.create_image(image_desc(8, 8, graphics::Format::B8G8R8A8Unorm, graphics::kImageColorAttachment));
  CHECK(!gd.present(plain) && !gd.present(depth) && !gd.present(nullptr));
  CHECK(r.display.presents == 1);
  gd.destroy_image(plain);
  // No display: present refuses.
  NvMaxwellGdConfig c = r.config();
  c.display = nullptr;
  NvMaxwellGraphicsDevice headless(c);
  CHECK(headless.initialize());
  graphics::IImage* hi = headless.create_image(image_desc(8, 8, graphics::Format::B8G8R8A8Unorm, graphics::kImagePresent));
  CHECK(hi && !headless.present(hi));
  headless.destroy_image(hi);
  headless.release();
  gd.destroy_command_buffer(cb);
  gd.destroy_image(colour);
  gd.destroy_image(depth);
  CHECK(clean(r));
}

// --- A draw ---------------------------------------------------------------------------------------------------------------------------

void test_draw() {
  Rig r;
  CHECK(r.start() && r.make_device());
  NvMaxwellGraphicsDevice& gd = r.gd.value();
  graphics::IShaderModule* vs = shader(gd, graphics::ShaderStage::Vertex, kVertex);
  graphics::IShaderModule* fs = shader(gd, graphics::ShaderStage::Fragment, kTextured);
  CHECK(vs && fs);
  if (!vs || !fs) return;
  const auto* nvs = static_cast<NvMaxwellGdShader*>(vs);
  const auto* nfs = static_cast<NvMaxwellGdShader*>(fs);
  // Programs: the header 0x30 into a 0x80-aligned block, so the first instruction is 0x80-aligned (7); one after the other.
  CHECK((nvs->program_offset() & 0x7f) == 0x30 && (nfs->program_offset() & 0x7f) == 0x30 && nvs->program_offset() != nfs->program_offset());
  CHECK(nvs->register_count() > 0 && nfs->samplers_used() == 1 && (nvs->attributes_used() & 1));
  graphics::GraphicsPipelineDesc pd;
  pd.vertex_shader = vs;
  pd.fragment_shader = fs;
  pd.vertex_stride = 16;
  pd.attributes[0] = {0, graphics::VertexFormat::Float4, 0};
  pd.attributes[1] = {1, graphics::VertexFormat::Bgra8Unorm, 4};
  pd.attributes[1].slot = 1;
  pd.attributes[1].per_instance = true;
  pd.attributes[1].step_rate = 2;
  pd.slot_strides[1] = 4;
  pd.attribute_count = 2;
  pd.texture_count = 1;
  pd.varying_count = 1;
  pd.depth_test = true;
  pd.depth_write = true;
  pd.blend.custom = true;
  pd.blend.enable = true;
  pd.blend.src_color = graphics::BlendFactor::ConstantColor;
  pd.blend.dst_color = graphics::BlendFactor::InvSrcAlpha;
  pd.blend.color_op = graphics::BlendOp::ReverseSubtract;
  pd.blend.write_mask = 0x7;
  pd.blend.constant[2] = 0.25f;
  pd.cull_mode = graphics::CullMode::Front;
  graphics::IPipeline* pipeline = gd.create_graphics_pipeline(pd);
  CHECK(pipeline != nullptr);
  graphics::IBuffer* vb = gd.create_buffer(16 * 3, graphics::kBufferVertex);
  graphics::IBuffer* ib = gd.create_buffer(64, graphics::kBufferVertex);   // per-instance colours
  graphics::IImage* target = gd.create_image(image_desc(32, 32, graphics::Format::R8G8B8A8Unorm, graphics::kImageColorAttachment));
  graphics::IImage* texture = gd.create_image(image_desc(8, 4, graphics::Format::B8G8R8A8Unorm, graphics::kImageSampled));
  graphics::ICommandBuffer* cb = gd.create_command_buffer();
  CHECK(pipeline && vb && ib && target && texture && cb);
  if (!pipeline || !vb || !ib || !target || !texture || !cb) return;
  cb->begin();
  graphics::RenderPassBegin pass;
  pass.color = target;
  cb->begin_render_pass(pass);
  cb->bind_pipeline(pipeline);
  cb->bind_vertex_buffer(vb, 0);
  cb->bind_vertex_buffer_slot(1, ib, 8);
  const float constants[4] = {0.5f, -0.25f, 0.0f, 0.0f};
  cb->push_constants(constants, sizeof constants);
  graphics::SamplerDesc sampler;
  sampler.filter = graphics::Filter::Linear;
  sampler.address_u = graphics::AddressMode::ClampToBorder;
  sampler.address_v = graphics::AddressMode::MirrorRepeat;
  sampler.border = graphics::BorderColor::OpaqueWhite;
  cb->bind_texture(0, texture, sampler);
  graphics::Viewport vp;
  vp.x = 4;
  vp.y = 2;
  vp.width = 16;
  vp.height = 8;
  cb->set_viewport(vp);
  cb->set_scissor({-3, 1, 10, 50});
  cb->draw(3, 0, 3, 2);
  cb->end_render_pass();
  const bool ok = gd.submit(cb);
  if (!ok) printf("  submit: %s at line %u\n", gd_failure_name(gd.failure()), gd.last_submit_failure());
  CHECK(ok);
  const uint32_t g = gd.graphics_channel();
  // Programs.
  CHECK_EQ(last(r.host, g, 0x2000 + 0x40), 1u | (1u << 4));
  CHECK_EQ(last(r.host, g, 0x2004 + 0x40), nvs->program_offset());
  CHECK_EQ(last(r.host, g, 0x200c + 0x40), nvs->register_count());
  CHECK_EQ(last(r.host, g, 0x2000 + 0x40 * 5), 1u | (5u << 4));
  CHECK_EQ(last(r.host, g, 0x2004 + 0x40 * 5), nfs->program_offset());
  // Attributes: 0 Float4 from stream 0 at 0 (R32_G32_B32_A32 1, FLOAT 7); 1 BGRA8 from stream 1 at 4 (A8B8G8R8 0x2f, UNORM 2, swap);
  // the others inactive.
  CHECK_EQ(last(r.host, g, 0x1160), (1u << 21) | (7u << 27));
  CHECK_EQ(last(r.host, g, 0x1164), 1u | (4u << 7) | (0x2fu << 21) | (2u << 27) | (1u << 31));
  CHECK_EQ(last(r.host, g, 0x1168), 1u << 6);
  // Streams: 0 per vertex, stride 16; 1 per instance at rate 2, stride 4, starting at instance 2's element.
  const uint64_t vba = static_cast<NvMaxwellGdBuffer*>(vb)->gpu_address(), iba = static_cast<NvMaxwellGdBuffer*>(ib)->gpu_address();
  CHECK_EQ(last(r.host, g, 0x1c00), 16u | (1u << 12));
  CHECK_EQ(last(r.host, g, 0x1c08), static_cast<uint32_t>(vba));
  CHECK_EQ(last(r.host, g, 0x1f04), static_cast<uint32_t>(vba + 47));
  CHECK_EQ(last(r.host, g, 0x1c10), 4u | (1u << 12));
  CHECK_EQ(last(r.host, g, 0x1c18), static_cast<uint32_t>(iba + 8 + 2 * 4));
  CHECK_EQ(last(r.host, g, 0x1884), 1u);
  CHECK_EQ(last(r.host, g, 0x1c1c), 2u);
  CHECK_EQ(last(r.host, g, 0x1880), 0u);
  CHECK_EQ(last(r.host, g, 0x1c20), 0u);   // stream 2 off
  // Blend, depth, cull.
  CHECK(last(r.host, g, 0x1360) == 1 && last(r.host, g, 0x1340) == 0x800b && last(r.host, g, 0x1344) == 0xc001 && last(r.host, g, 0x1348) == 0x4303);
  CHECK(last(r.host, g, 0x1324) == fbits(0.25f) && last(r.host, g, 0x1a00) == 0x111u);
  CHECK(last(r.host, g, 0x12cc) == 1 && last(r.host, g, 0x12e8) == 1 && last(r.host, g, 0x130c) == 0x203);
  CHECK(last(r.host, g, 0x1918) == 1 && last(r.host, g, 0x1920) == 0x404 && last(r.host, g, 0x191c) == 0x900);
  // The viewport set by the command: scale (8, 4), offset (12, 6); its clip; the scissor clamped to the pass.
  CHECK(last(r.host, g, 0xa00) == fbits(8.0f) && last(r.host, g, 0xa04) == fbits(4.0f));
  CHECK(last(r.host, g, 0xa0c) == fbits(12.0f) && last(r.host, g, 0xa10) == fbits(6.0f));
  CHECK(last(r.host, g, 0xc00) == (4u | 16u << 16) && last(r.host, g, 0xc04) == (2u | 8u << 16));
  CHECK(last(r.host, g, 0xe04) == (0u | 7u << 16) && last(r.host, g, 0xe08) == (1u | 32u << 16));
  // The colour target: A8B8G8R8 for R8G8B8A8Unorm.
  CHECK_EQ(last(r.host, g, 0x810), 0xd5u);
  // The push constants: LOAD_CONSTANT_BUFFER into slot 1's buffer, at 0.
  const auto m = methods_of(r.host, g);
  bool pushed = false;
  for (size_t i = 0; i + 4 < m.size(); ++i)
    if (m[i].method == 0x2380 && m[i].data == kGdPushCbBytes && m[i + 2].data == static_cast<uint32_t>(gd.constant_address() + kGdPushCbOffset) &&
        m[i + 3].method == 0x238c && m[i + 3].data == 0 && m[i + 4].method == 0x2390 && m[i + 4].data == fbits(0.5f) &&
        i + 5 < m.size() && m[i + 5].method == 0x2390 && m[i + 5].data == fbits(-0.25f))
      pushed = true;
  CHECK(pushed);
  // The texture handle: c[2][0] = TIC 0 | TSC 0 << 20 (the first entries of this submission).
  bool handle = false;
  for (size_t i = 0; i + 4 < m.size(); ++i)
    if (m[i].method == 0x2388 && m[i].data == static_cast<uint32_t>(gd.constant_address() + kGdHandleCbOffset) && m[i + 1].method == 0x238c &&
        m[i + 1].data == 0 && m[i + 2].method == 0x2390 && m[i + 2].data == 0)
      handle = true;
  CHECK(handle);
  // The driver constants: base vertex 0, base instance 2.
  CHECK_EQ(last(r.host, g, 0x1434), 0u);
  // TIC entry 0: A8B8G8R8 unorm, X from B and Z from R (BGRA memory), block-linear, 8 x 4, 2D, normalized, its address.
  uint32_t tic[8], tsc[8];
  for (uint32_t i = 0; i < 8; ++i) {
    tic[i] = word_at(gd.tic_pool(), 4 * i);
    tsc[i] = word_at(gd.tsc_pool(), 4 * i);
  }
  namespace t = descriptors::texhead_bl;
  const uint64_t ta = static_cast<NvMaxwellGdImage*>(texture)->gpu_address();
  CHECK(field(tic, t::COMPONENTS) == t::COMPONENTS_SIZES_A8B8G8R8 && field(tic, t::R_DATA_TYPE) == t::R_DATA_TYPE_NUM_UNORM);
  CHECK(field(tic, t::X_SOURCE) == t::X_SOURCE_IN_B && field(tic, t::Z_SOURCE) == t::Z_SOURCE_IN_R && field(tic, t::W_SOURCE) == t::W_SOURCE_IN_A);
  CHECK(field(tic, t::ADDRESS_BITS31TO9) == static_cast<uint32_t>((ta & 0xffffffffu) >> 9) && field(tic, t::ADDRESS_BITS47TO32) == (ta >> 32));
  CHECK(field(tic, t::HEADER_VERSION) == t::HEADER_VERSION_SELECT_BLOCKLINEAR && field(tic, t::TEXTURE_TYPE) == t::TEXTURE_TYPE_TWO_D_NO_MIPMAP);
  CHECK(field(tic, t::WIDTH_MINUS_ONE) == 7 && field(tic, t::HEIGHT_MINUS_ONE) == 3 && field(tic, t::NORMALIZED_COORDS) == 1);
  CHECK(field(tic, t::GOBS_PER_BLOCK_WIDTH) == 0 && field(tic, t::GOBS_PER_BLOCK_HEIGHT) == 0);
  namespace s = descriptors::tsc;
  CHECK(field(tsc, s::ADDRESS_U) == s::ADDRESS_U_BORDER && field(tsc, s::ADDRESS_V) == s::ADDRESS_V_MIRROR);
  CHECK(field(tsc, s::MAG_FILTER) == s::MAG_FILTER_MAG_LINEAR && field(tsc, s::MIN_FILTER) == s::MIN_FILTER_MIN_LINEAR &&
        field(tsc, s::MIP_FILTER) == s::MIP_FILTER_MIP_NONE);
  CHECK(field(tsc, s::BORDER_COLOR_R) == fbits(1.0f) && field(tsc, s::BORDER_COLOR_A) == fbits(1.0f));
  // The draw: three instances, the first with INSTANCE_ID FIRST, then SUBSEQUENT, each SET_VERTEX_ARRAY_START 0 / DRAW_VERTEX_ARRAY 3.
  std::vector<uint32_t> begins;
  for (const auto& x : m)
    if (x.method == 0x1618) begins.push_back(x.data);
  CHECK(begins.size() == 3 && begins[0] == 4u && begins[1] == (4u | 1u << 26) && begins[2] == (4u | 1u << 26));
  CHECK(count_of(r.host, g, 0x0d78) == 3 && last(r.host, g, 0x0d78) == 3 && last(r.host, g, 0x0d74) == 0 && count_of(r.host, g, 0x1614) == 3);
  // The caches are invalidated at the start of the submission.
  CHECK(count_of(r.host, g, 0x1428) >= 1 && count_of(r.host, g, 0x1424) >= 1 && count_of(r.host, g, 0x021c) >= 1);

  // An indexed draw of lines with a base vertex.
  graphics::IBuffer* indices = gd.create_buffer(12, graphics::kBufferIndex);
  CHECK(indices != nullptr);
  cb->begin();
  cb->begin_render_pass(pass);
  cb->bind_pipeline(pipeline);
  cb->bind_vertex_buffer(vb, 0);
  cb->bind_vertex_buffer_slot(1, ib, 0);
  cb->bind_texture(0, texture, sampler);
  cb->bind_index_buffer(indices, graphics::IndexType::Uint16, 2);
  cb->set_primitive_topology(graphics::PrimitiveTopology::LineList);
  cb->draw_indexed(4, 1, 7);
  cb->end_render_pass();
  CHECK(gd.submit(cb));
  const uint64_t ia = static_cast<NvMaxwellGdBuffer*>(indices)->gpu_address();
  CHECK(last(r.host, g, 0x17cc) == static_cast<uint32_t>(ia + 2) && last(r.host, g, 0x17d4) == static_cast<uint32_t>(ia + 11) && last(r.host, g, 0x17d8) == 1);
  CHECK(last(r.host, g, 0x17dc) == 1 && last(r.host, g, 0x17e0) == 4 && last(r.host, g, 0x1434) == 7 && last(r.host, g, 0x1618) == 1);
  // An index range past the buffer (2 + (1 + 5) * 2 = 14 > 12).
  cb->begin();
  cb->begin_render_pass(pass);
  cb->bind_pipeline(pipeline);
  cb->bind_vertex_buffer(vb, 0);
  cb->bind_vertex_buffer_slot(1, ib, 0);
  cb->bind_texture(0, texture, sampler);
  cb->bind_index_buffer(indices, graphics::IndexType::Uint16, 2);
  cb->draw_indexed(5, 1);
  cb->end_render_pass();
  CHECK(!gd.submit(cb) && gd.failure() == GdFailure::BadDraw);
  gd.destroy_buffer(indices);
  gd.destroy_command_buffer(cb);
  gd.destroy_pipeline(pipeline);
  gd.destroy_shader_module(vs);
  gd.destroy_shader_module(fs);
  gd.destroy_buffer(vb);
  gd.destroy_buffer(ib);
  gd.destroy_image(target);
  gd.destroy_image(texture);
  CHECK(clean(r));
}

// Shaders and pipelines the device refuses.
void test_refused_pipelines() {
  Rig r;
  CHECK(r.start() && r.make_device());
  NvMaxwellGraphicsDevice& gd = r.gd.value();
  graphics::ShaderModuleDesc d;
  d.stage = graphics::ShaderStage::Geometry;
  d.tgsi = kVertex;
  CHECK(gd.create_shader_module(d) == nullptr && gd.failure() == GdFailure::Unsupported);
  d.stage = graphics::ShaderStage::Vertex;
  d.tgsi = nullptr;
  CHECK(gd.create_shader_module(d) == nullptr);
  d.tgsi = "VERT\nNOT_AN_OPCODE OUT[0], IN[0]\nEND\n";
  CHECK(gd.create_shader_module(d) == nullptr && gd.last_shader_message()[0] != '\0');
  graphics::IShaderModule* vs = shader(gd, graphics::ShaderStage::Vertex, kVertex);
  graphics::IShaderModule* fs = shader(gd, graphics::ShaderStage::Fragment, kFlat);
  graphics::IShaderModule* tex = shader(gd, graphics::ShaderStage::Fragment, kTextured);
  CHECK(vs && fs && tex);
  graphics::GraphicsPipelineDesc base;
  base.vertex_shader = vs;
  base.fragment_shader = fs;
  base.vertex_stride = 16;
  base.attributes[0] = {0, graphics::VertexFormat::Float4, 0};
  base.attribute_count = 1;
  graphics::IPipeline* p = gd.create_graphics_pipeline(base);
  CHECK(p != nullptr);
  gd.destroy_pipeline(p);
  auto refused = [&](graphics::GraphicsPipelineDesc pd) { return gd.create_graphics_pipeline(pd) == nullptr; };
  graphics::GraphicsPipelineDesc pd = base;
  pd.vertex_shader = fs;   // a fragment program as the vertex one
  CHECK(refused(pd));
  pd = base;
  pd.attribute_count = 0;   // the vertex program reads IN[0]
  CHECK(refused(pd));
  pd = base;
  pd.attributes[1] = {0, graphics::VertexFormat::Float2, 0};
  pd.attribute_count = 2;   // location 0 twice
  CHECK(refused(pd));
  pd = base;
  pd.attributes[0].slot = kGdVertexBuffers;
  CHECK(refused(pd));
  pd = base;
  pd.vertex_stride = 0x1000;   // above STRIDE's 12 bits
  CHECK(refused(pd));
  pd = base;
  pd.fragment_shader = tex;   // samples unit 0, texture_count 0
  CHECK(refused(pd));
  pd = base;
  pd.stencil.enable = true;
  CHECK(refused(pd));
  pd = base;
  pd.multisample = true;
  CHECK(refused(pd));
  pd = base;
  pd.fill_mode = graphics::FillMode::Wireframe;
  CHECK(refused(pd));
  pd = base;
  pd.depth_clip = false;
  CHECK(refused(pd));
  pd = base;
  pd.attributes[1] = {1, graphics::VertexFormat::Float1, 0};
  pd.attributes[1].per_instance = true;   // slot 0 both per vertex and per instance
  pd.attribute_count = 2;
  CHECK(refused(pd));
  gd.destroy_shader_module(vs);
  gd.destroy_shader_module(fs);
  gd.destroy_shader_module(tex);
  CHECK(clean(r));
}

// Command buffers the translation refuses, each leaving the device usable.
void test_refused_commands() {
  Rig r;
  CHECK(r.start() && r.make_device());
  NvMaxwellGraphicsDevice& gd = r.gd.value();
  graphics::IShaderModule* vs = shader(gd, graphics::ShaderStage::Vertex, kVertex);
  graphics::IShaderModule* fs = shader(gd, graphics::ShaderStage::Fragment, kTextured);
  graphics::GraphicsPipelineDesc pd;
  pd.vertex_shader = vs;
  pd.fragment_shader = fs;
  pd.vertex_stride = 16;
  pd.attributes[0] = {0, graphics::VertexFormat::Float4, 0};
  pd.attribute_count = 1;
  pd.texture_count = 1;
  graphics::IPipeline* pipeline = gd.create_graphics_pipeline(pd);
  graphics::IBuffer* vb = gd.create_buffer(48, graphics::kBufferVertex);
  graphics::IImage* target = gd.create_image(image_desc(16, 16, graphics::Format::B8G8R8A8Unorm, graphics::kImageColorAttachment | graphics::kImageSampled));
  graphics::IImage* other = gd.create_image(image_desc(8, 8, graphics::Format::B8G8R8A8Unorm, graphics::kImageColorAttachment));
  graphics::IImage* depth = gd.create_image(image_desc(8, 8, graphics::Format::D32Float, graphics::kImageDepthAttachment));
  graphics::IImage* texture = gd.create_image(image_desc(4, 4, graphics::Format::B8G8R8A8Unorm, graphics::kImageSampled));
  graphics::ICommandBuffer* cb = gd.create_command_buffer();
  CHECK(pipeline && vb && target && other && depth && texture && cb);
  if (!pipeline || !vb || !target || !other || !depth || !texture || !cb) return;
  graphics::RenderPassBegin pass;
  pass.color = target;
  graphics::SamplerDesc sampler;
  struct Case {
    const char* what;
    GdFailure expected;
    void (*record)(graphics::ICommandBuffer*, graphics::RenderPassBegin&, graphics::IPipeline*, graphics::IBuffer*, graphics::IImage*, graphics::IImage*,
                   graphics::IImage*, graphics::IImage*);
  };
  using B = graphics::ICommandBuffer*;
  using P = graphics::IPipeline*;
  using U = graphics::IBuffer*;
  using I = graphics::IImage*;
  using R = graphics::RenderPassBegin&;
  const Case cases[] = {
      {"draw outside a pass", GdFailure::BadDraw, [](B c, R, P p, U v, I, I, I, I) { c->bind_pipeline(p), c->bind_vertex_buffer(v), c->draw(3); }},
      {"draw without a pipeline", GdFailure::BadDraw, [](B c, R pass, P, U v, I, I, I, I) { c->begin_render_pass(pass), c->bind_vertex_buffer(v), c->draw(3), c->end_render_pass(); }},
      {"draw without a vertex buffer", GdFailure::BadDraw,
       [](B c, R pass, P p, U, I, I, I, I t) { c->begin_render_pass(pass), c->bind_pipeline(p), c->bind_texture(0, t, {}), c->draw(3), c->end_render_pass(); }},
      {"unbound texture", GdFailure::TextureRefused,
       [](B c, R pass, P p, U v, I, I, I, I) { c->begin_render_pass(pass), c->bind_pipeline(p), c->bind_vertex_buffer(v), c->draw(3), c->end_render_pass(); }},
      {"target as texture", GdFailure::BadPass,
       [](B c, R pass, P p, U v, I target, I, I, I) {
         c->begin_render_pass(pass), c->bind_pipeline(p), c->bind_vertex_buffer(v), c->bind_texture(0, target, {}), c->draw(3), c->end_render_pass();
       }},
      {"texture that is not sampled", GdFailure::TextureRefused,
       [](B c, R pass, P p, U v, I, I other, I, I) {
         c->begin_render_pass(pass), c->bind_pipeline(p), c->bind_vertex_buffer(v), c->bind_texture(0, other, {}), c->end_render_pass();
       }},
      {"pass not ended", GdFailure::BadPass, [](B c, R pass, P, U, I, I, I, I) { c->begin_render_pass(pass); }},
      {"targets of different sizes", GdFailure::BadPass,
       [](B c, R pass, P, U, I, I, I depth, I) {
         graphics::RenderPassBegin p2 = pass;
         p2.depth = depth;
         c->begin_render_pass(p2), c->end_render_pass();
       }},
      {"a depth image as colour", GdFailure::BadPass,
       [](B c, R pass, P, U, I, I, I depth, I) {
         graphics::RenderPassBegin p2 = pass;
         p2.color = depth;
         c->begin_render_pass(p2), c->end_render_pass();
       }},
      {"patches", GdFailure::Unsupported,
       [](B c, R pass, P p, U v, I, I, I, I t) {
         c->begin_render_pass(pass), c->bind_pipeline(p), c->bind_vertex_buffer(v), c->bind_texture(0, t, {});
         c->set_primitive_topology(graphics::PrimitiveTopology::PatchList), c->draw(3), c->end_render_pass();
       }},
  };
  for (const Case& k : cases) {
    cb->begin();
    k.record(cb, pass, pipeline, vb, target, other, depth, texture);
    const bool ok = gd.submit(cb);
    if (ok || gd.failure() != k.expected) printf("  %s: %s\n", k.what, ok ? "accepted" : gd_failure_name(gd.failure()));
    CHECK(!ok && gd.failure() == k.expected);
  }
  // A sampler with anisotropy 0, a comparison sampler.
  cb->begin();
  cb->begin_render_pass(pass);
  graphics::SamplerDesc bad;
  bad.max_anisotropy = 0;
  cb->bind_texture(0, texture, bad);
  cb->end_render_pass();
  CHECK(!gd.submit(cb) && gd.failure() == GdFailure::TextureRefused);
  // A foreign command buffer; one that is not one of the device's.
  CHECK(!gd.submit(nullptr) && gd.failure() == GdFailure::NotRecorded);
  // After all of that the device still draws.
  cb->begin();
  cb->begin_render_pass(pass);
  cb->bind_pipeline(pipeline);
  cb->bind_vertex_buffer(vb);
  cb->bind_texture(0, texture, sampler);
  cb->draw(3);
  cb->end_render_pass();
  CHECK(gd.submit(cb) && gd.failure() == GdFailure::None);
  gd.destroy_command_buffer(cb);
  gd.destroy_pipeline(pipeline);
  gd.destroy_shader_module(vs);
  gd.destroy_shader_module(fs);
  for (graphics::IImage* i : {target, other, depth, texture}) gd.destroy_image(i);
  gd.destroy_buffer(vb);
  CHECK(clean(r));
}

// More texture binds than the pools hold in one command buffer: the stream is run in parts and the pools start again.
void test_pool_overflow() {
  Rig r;
  CHECK(r.start() && r.make_device());
  NvMaxwellGraphicsDevice& gd = r.gd.value();
  graphics::IShaderModule* vs = shader(gd, graphics::ShaderStage::Vertex, kVertex);
  graphics::IShaderModule* fs = shader(gd, graphics::ShaderStage::Fragment, kTextured);
  graphics::GraphicsPipelineDesc pd;
  pd.vertex_shader = vs;
  pd.fragment_shader = fs;
  pd.vertex_stride = 16;
  pd.attributes[0] = {0, graphics::VertexFormat::Float4, 0};
  pd.attribute_count = 1;
  pd.texture_count = 1;
  graphics::IPipeline* pipeline = gd.create_graphics_pipeline(pd);
  graphics::IBuffer* vb = gd.create_buffer(48, graphics::kBufferVertex);
  graphics::IImage* target = gd.create_image(image_desc(16, 16, graphics::Format::B8G8R8A8Unorm, graphics::kImageColorAttachment));
  graphics::IImage* texture = gd.create_image(image_desc(4, 4, graphics::Format::B8G8R8A8Unorm, graphics::kImageSampled));
  graphics::ICommandBuffer* cb = gd.create_command_buffer();
  CHECK(pipeline && vb && target && texture && cb);
  if (!pipeline || !vb || !target || !texture || !cb) return;
  const uint64_t before = r.submission.counters().submissions;
  cb->begin();
  graphics::RenderPassBegin pass;
  pass.color = target;
  cb->begin_render_pass(pass);
  cb->bind_pipeline(pipeline);
  cb->bind_vertex_buffer(vb);
  for (uint32_t i = 0; i < kGdPoolEntries + 10; ++i) {
    graphics::SamplerDesc s;
    s.filter = i & 1 ? graphics::Filter::Linear : graphics::Filter::Nearest;
    cb->bind_texture(0, texture, s);
    cb->draw(3);
  }
  cb->end_render_pass();
  CHECK(gd.submit(cb));
  CHECK(r.submission.counters().submissions == before + 2);   // the stream ran in two parts
  CHECK(count_of(r.host, gd.graphics_channel(), 0x0d78) == kGdPoolEntries + 10);
  // The last handle written is entry 10 of the second part (entries 0-9 before it).
  CHECK_EQ(last(r.host, gd.graphics_channel(), 0x2390 + 0) & 0xfffff, 0u);
  gd.destroy_command_buffer(cb);
  gd.destroy_pipeline(pipeline);
  gd.destroy_shader_module(vs);
  gd.destroy_shader_module(fs);
  gd.destroy_image(target);
  gd.destroy_image(texture);
  gd.destroy_buffer(vb);
  CHECK(clean(r));
}

// A channel that faults: the submission fails, the channels are opened again (with their initial state), the next one works.
void test_dead_channel() {
  Rig r;
  CHECK(r.start() && r.make_device());
  NvMaxwellGraphicsDevice& gd = r.gd.value();
  graphics::IImage* colour = gd.create_image(image_desc(8, 8, graphics::Format::B8G8R8A8Unorm, graphics::kImageColorAttachment));
  graphics::ICommandBuffer* cb = gd.create_command_buffer();
  CHECK(colour && cb);
  if (!colour || !cb) return;
  graphics::RenderPassBegin pass;
  pass.color = colour;
  cb->begin();
  cb->begin_render_pass(pass);
  cb->end_render_pass();
  const uint32_t first = gd.graphics_channel();
  r.host.fault_channel = first;
  // The wait polls the virtual clock; the interrupt thread is the test's: service the fault while the device waits.
  r.b.time.at(500, [&r] { (void)r.d->service(); });
  CHECK(!gd.submit(cb) && gd.failure() == GdFailure::JobFailed);
  if (!r.submission.dead(first)) (void)r.d->service();
  CHECK(r.submission.dead(first));
  const bool again = gd.submit(cb);
  if (!again) printf("  after the fault: %s at line %u (%s)\n", gd_failure_name(gd.failure()), gd.last_submit_failure(), nvmaxwell_status_name(gd.last_status()));
  CHECK(again);
  CHECK(gd.channel_reopens() == 1 && gd.graphics_channel() != 0);
  // The new channel got the initial state again.
  CHECK_EQ(last(r.host, gd.graphics_channel(), 0x160c), static_cast<uint32_t>(gd.code_address()));
  // A hung engine: the fence does not pass in time.
  r.host.stall = true;
  CHECK(!gd.submit(cb) && gd.failure() == GdFailure::JobFailed);
  r.host.stall = false;
  gd.destroy_command_buffer(cb);
  gd.destroy_image(colour);
  CHECK(clean(r));
}

// The quirks of section 16 as the started device applies them (status P1), over the whole start and a 3D submission.
void test_quirks_in_device() {
  {
    Rig r;
    CHECK(r.start() && r.make_device());
    NvMaxwellGraphicsDevice& gd = r.gd.value();
    graphics::IImage* colour = gd.create_image(image_desc(8, 8, graphics::Format::B8G8R8A8Unorm, graphics::kImageColorAttachment));
    graphics::ICommandBuffer* cb = gd.create_command_buffer();
    CHECK(colour && cb);
    if (colour && cb) {
      cb->begin();
      graphics::RenderPassBegin pass;
      pass.color = colour;
      cb->begin_render_pass(pass);
      cb->end_render_pass();
      CHECK(gd.submit(cb));
    }
    // 0x000260 is never written; GR stays enabled through the start (the GP107/GP108 reset of PMC_ENABLE bit 12 is not GM107's);
    // GM107's helper-invocation loads: 0x419f78 bit 3 cleared by the floorsweep; the address remapper and the GP100 HSMMU copies are
    // Pascal's and not written.
    CHECK(r.b.bar0.writes_to(0x000260).empty());
    bool gr_kept = true;
    for (uint64_t v : r.b.bar0.writes_to(0x000200)) gr_kept &= (v & 0x1000) != 0;
    CHECK(gr_kept);
    CHECK(!r.b.bar0.writes_to(0x419f78).empty() && (r.b.bar0.peek(0x419f78) & 0x8) == 0);
    CHECK(r.b.bar0.writes_to(0x100c14).empty() && r.b.bar0.writes_to(0x1fac80).empty());
    gd.destroy_command_buffer(cb);
    gd.destroy_image(colour);
    CHECK(clean(r));
  }
  {
    // GP104: the remapper bit cleared, no HSMMU copies (GP100 only), 0x000260 untouched; no PGRAPH (no ACR files), so no 3D device.
    Rig r(0x134, 0x1b80);
    CHECK(r.start());
    CHECK(!r.d->pgraph().running());
    CHECK(r.b.bar0.writes_to(0x000260).empty());
    CHECK(!r.b.bar0.writes_to(0x100c14).empty() && (r.b.bar0.peek(0x100c14) & (1u << 18)) == 0);
    CHECK(r.b.bar0.writes_to(0x1fac80).empty());
    NvMaxwellGraphicsDevice gd(r.config());
    // Refused: without PGRAPH the topology has no SMs, or the submission offers no graphics channel.
    CHECK(!gd.initialize() && (gd.failure() == GdFailure::Unsupported ||
                               (gd.failure() == GdFailure::SubmitRefused && gd.last_status() == NvMaxwellStatus::Unsupported)));
    CHECK(!gd.ready() && gd.copy_channel() == 0);
    CHECK(clean(r));
  }
}

// Memory that runs out at every allocation of the device's set-up and of its first image: nothing leaks, nothing stays open.
void test_out_of_memory() {
  Rig r;
  CHECK(r.start());
  {
    // Once first: the submission's own tables grow to hold two channels and stay grown.
    NvMaxwellGraphicsDevice warm(r.config());
    CHECK(warm.initialize());
  }
  const uint64_t heap = r.b.arena.live_heap_allocations(), device = r.b.arena.live_device_allocations();
  bool done = false;
  uint32_t failed = 0;
  for (uint32_t n = 0; n < 200 && !done; ++n) {
    {
      NvMaxwellGraphicsDevice gd(r.config());
      r.b.arena.fail_after(n);
      const bool ok = gd.initialize();
      graphics::IImage* i = ok ? gd.create_image(image_desc(16, 16, graphics::Format::B8G8R8A8Unorm, graphics::kImageColorAttachment)) : nullptr;
      graphics::IShaderModule* s = i ? gd.create_shader_module([] {
        graphics::ShaderModuleDesc d;
        d.stage = graphics::ShaderStage::Vertex;
        d.tgsi = kVertex;
        return d;
      }()) : nullptr;
      r.b.arena.clear_failures();
      if (ok && i && s) done = true;
      else ++failed;
      if (!ok) CHECK(!gd.ready() && gd.graphics_channel() == 0 && gd.copy_channel() == 0);
      if (i) gd.destroy_image(i);
      if (s) gd.destroy_shader_module(s);
    }
    if (r.b.arena.live_heap_allocations() != heap || r.b.arena.live_device_allocations() != device)
      printf("  after %u: heap %llu (was %llu), device %llu (was %llu)\n", n, (unsigned long long)r.b.arena.live_heap_allocations(), (unsigned long long)heap,
             (unsigned long long)r.b.arena.live_device_allocations(), (unsigned long long)device);
    CHECK(r.b.arena.live_device_allocations() == device);
    CHECK(r.b.arena.live_heap_allocations() == heap);
  }
  CHECK(done && failed >= 5);
}

// --- Pascal -------------------------------------------------------------------------------------------------------------------------------

// GP104 (1.3: PASCAL_B 0xc197, the Pascal copy class; Descriptors.md: the Pascal TEXHEAD_BL) after the ACR boot of FECS and GPCCS.
void test_pascal() {
  Rig r(0x134, 0x1b80, true);
  const bool started = r.start();
  if (!started || !r.d->pgraph().running()) printf("  gp104: %s (%s)\n", r.d.has_value() ? r.d->status() : "-", r.d.has_value() ? r.d->gr_missing() : "-");
  CHECK(started && r.d->pgraph().running());
  if (!started || !r.d->pgraph().running()) return;
  CHECK(r.d->acr_state() == NvMaxwellAcrState::Loaded && r.acr->bootstraps.size() == 2);
  const bool made = r.make_device();
  if (!made) printf("  gp104 device: %s (%s)\n", gd_failure_name(r.gd->failure()), nvmaxwell_status_name(r.gd->last_status()));
  for (const std::string& v : r.host.violations()) printf("  host violation: %s\n", v.c_str());
  CHECK(made);
  if (!made) return;
  NvMaxwellGraphicsDevice& gd = r.gd.value();
  const uint32_t g = gd.graphics_channel(), c = gd.copy_channel();
  // The objects of 1.3 for GP104, and SET_SELECT_MAXWELL_TEXTURE_HEADERS TRUE on the 3D class (11.6).
  CHECK_EQ(r.host.object(g, 0), 0xc197u);
  CHECK_EQ(r.host.object(g, 0), r.d->chip().class_3d);
  CHECK_EQ(r.host.object(c, 4), r.d->chip().class_copy[0]);
  CHECK_EQ(r.host.object(c, 4) & 0xff, 0xb5u);
  CHECK_EQ(last(r.host, g, 0x0f10), 1u);
  CHECK(gd.max_image_dimension() != 0);
  // Pixels through the Pascal copy class, over version 2 page tables.
  graphics::IImage* texture = gd.create_image(image_desc(8, 4, graphics::Format::B8G8R8A8Unorm, graphics::kImageSampled));
  CHECK(texture != nullptr);
  if (!texture) return;
  std::vector<uint32_t> pixels(8 * 4);
  for (size_t i = 0; i < pixels.size(); ++i) pixels[i] = 0xff000000u | static_cast<uint32_t>(i * 0x030507u);
  CHECK(texture->write_pixels(ArrayView<const uint32_t>(pixels.data(), pixels.size())));
  std::vector<uint32_t> back(pixels.size(), 0);
  CHECK(texture->read_pixels(ArrayView<uint32_t>(back.data(), back.size())));
  CHECK(back == pixels);
  // A textured draw: the texture header is the Pascal form.
  graphics::IShaderModule* vs = shader(gd, graphics::ShaderStage::Vertex, kVertex);
  graphics::IShaderModule* fs = shader(gd, graphics::ShaderStage::Fragment, kTextured);
  CHECK(vs && fs);
  if (!vs || !fs) return;
  graphics::GraphicsPipelineDesc pd;
  pd.vertex_shader = vs;
  pd.fragment_shader = fs;
  pd.vertex_stride = 16;
  pd.attributes[0] = {0, graphics::VertexFormat::Float4, 0};
  pd.attribute_count = 1;
  pd.texture_count = 1;
  pd.varying_count = 1;
  graphics::IPipeline* pipeline = gd.create_graphics_pipeline(pd);
  graphics::IBuffer* vb = gd.create_buffer(16 * 3, graphics::kBufferVertex);
  graphics::IImage* target = gd.create_image(image_desc(16, 16, graphics::Format::R8G8B8A8Unorm, graphics::kImageColorAttachment));
  graphics::ICommandBuffer* cb = gd.create_command_buffer();
  CHECK(pipeline && vb && target && cb);
  if (!pipeline || !vb || !target || !cb) return;
  cb->begin();
  graphics::RenderPassBegin pass;
  pass.color = target;
  pass.clear_color = true;
  pass.clear_color_value = {1.0f, 0.5f, 0.0f, 1.0f};
  cb->begin_render_pass(pass);
  cb->bind_pipeline(pipeline);
  cb->bind_vertex_buffer(vb, 0);
  graphics::SamplerDesc sampler;
  sampler.address_u = graphics::AddressMode::ClampToEdge;
  cb->bind_texture(0, texture, sampler);
  cb->draw(3, 0, 1, 0);
  cb->end_render_pass();
  const bool ok = gd.submit(cb);
  if (!ok) printf("  submit: %s at line %u\n", gd_failure_name(gd.failure()), gd.last_submit_failure());
  CHECK(ok);   // submit() waits for the fence
  CHECK_EQ(count_of(r.host, g, 0x1618), 1u);   // BEGIN
  uint32_t tic[8];
  for (uint32_t i = 0; i < 8; ++i) tic[i] = word_at(gd.tic_pool(), 4 * i);
  namespace t = descriptors::texhead_bl_pascal;
  const uint64_t ta = static_cast<NvMaxwellGdImage*>(texture)->gpu_address();
  CHECK(field(tic, t::COMPONENTS) == t::COMPONENTS_SIZES_A8B8G8R8 && field(tic, t::R_DATA_TYPE) == t::R_DATA_TYPE_NUM_UNORM);
  CHECK(field(tic, t::X_SOURCE) == t::X_SOURCE_IN_B && field(tic, t::Z_SOURCE) == t::Z_SOURCE_IN_R && field(tic, t::W_SOURCE) == t::W_SOURCE_IN_A);
  CHECK(field(tic, t::ADDRESS_BITS31TO9) == static_cast<uint32_t>((ta & 0xffffffffu) >> 9));
  CHECK(field(tic, t::ADDRESS_BITS48TO32) == static_cast<uint32_t>(ta >> 32));
  CHECK(field(tic, t::HEADER_VERSION) == t::HEADER_VERSION_SELECT_BLOCKLINEAR && field(tic, t::TEXTURE_TYPE) == t::TEXTURE_TYPE_TWO_D_NO_MIPMAP);
  CHECK(field(tic, t::WIDTH_MINUS_ONE) == 7 && field(tic, t::HEIGHT_MINUS_ONE) == 3 && field(tic, t::NORMALIZED_COORDS) == 1);
  // The clear reached the engine model through PASCAL_B's CLEAR_SURFACE: (1, 0.5, 0, 1) reads 0xffff8000.
  CHECK_EQ(r.engines.colour_clears, 1u);
  std::vector<uint32_t> cleared(16 * 16, 0);
  CHECK(target->read_pixels(ArrayView<uint32_t>(cleared.data(), cleared.size())));
  CHECK_EQ(cleared[0], 0xffff8000u);
  gd.destroy_command_buffer(cb);
  gd.destroy_pipeline(pipeline);
  gd.destroy_shader_module(vs);
  gd.destroy_shader_module(fs);
  gd.destroy_buffer(vb);
  gd.destroy_image(target);
  gd.destroy_image(texture);
  CHECK(clean(r));
  for (const std::string& v : r.acr->violations()) printf("  acr violation: %s\n", v.c_str());
  CHECK(r.acr->violations().empty());
}

// --- Through the driver host ------------------------------------------------------------------------------------------------------------

// Contract 3.14: the GM107 board bound through DriverHost with nouveau's files and a VBIOS image. BAR1 reaches the CPU through the register
// mapper (no options of the test), so USERD and the runlists the host model reads are what the instance's device wrote through BAR1. The
// instance makes the 3D device at the first graphics_device() call, hands the same one out again, and drops it on suspend; after resume
// the device is made again over the channels the submission kept.
void test_instance() {
  FakeNvMaxwellBoard b(0x117, kGm107Device);
  FakeNvMaxwellHost host(b);
  FakeNvMaxwellEngines engines(host);
  NouveauFiles files;
  b.model_gr(kContextSize);
  b.install_vbios(true);   // with BIT 'I', so that the forced devinit of the resume (7.2 step 3) has scripts to run
  b.firmware = MemoryFirmwareSource{ArrayView<const Image>(files.images, 4)};
  nvmtest::FakeNvMaxwellBar1Mapper bar1(b, host);
  hardware::driver::DriverServices services = b.services();
  services.registers = &bar1;
  host.start_clock();
  {
    driver::DriverRegistry registry;
    register_nv_maxwell(registry);
    driver::DriverHost dh(registry, services);
    driver::IDriverInstance* instance = dh.bind_pci(b.pci.info());
    CHECK(instance != nullptr);
    if (!instance) return;
    if (std::string(instance->status()).rfind("running", 0) != 0) printf("  instance: %s\n", instance->status());
    // USERD's window was mapped through the register mapper and found in VRAM through BAR1's page tables.
    CHECK(bar1.maps >= 1);
    graphics::IGraphicsDevice* gd = instance->graphics_device();
    CHECK(gd != nullptr);
    if (!gd) {
      for (const std::string& v : host.violations()) printf("  host violation: %s\n", v.c_str());
      return;
    }
    CHECK(instance->graphics_device() == gd);   // made once
    const graphics::DeviceInfo info = gd->info();
    CHECK(info.accelerated && info.kind == graphics::DeviceKind::Gpu);
    // A pixel round trip through the copy engine and a clear through the 3D class, on the channels the instance's submission owns.
    graphics::IImage* image = gd->create_image(image_desc(16, 8, graphics::Format::B8G8R8A8Unorm, graphics::kImageColorAttachment | graphics::kImageSampled));
    CHECK(image != nullptr);
    if (image) {
      std::vector<uint32_t> pixels(16 * 8);
      for (size_t i = 0; i < pixels.size(); ++i) pixels[i] = 0xff000000u | static_cast<uint32_t>(i * 0x010305u);
      CHECK(image->write_pixels(ArrayView<const uint32_t>(pixels.data(), pixels.size())));
      std::vector<uint32_t> back(pixels.size(), 0);
      CHECK(image->read_pixels(ArrayView<uint32_t>(back.data(), back.size())));
      CHECK(back == pixels);
      graphics::ICommandBuffer* cb = gd->create_command_buffer();
      CHECK(cb != nullptr);
      if (cb) {
        cb->begin();
        graphics::RenderPassBegin pass;
        pass.color = image;
        pass.clear_color_value = {0.0f, 0.0f, 1.0f, 1.0f};
        cb->begin_render_pass(pass);
        cb->end_render_pass();
        CHECK(gd->submit(cb));
        CHECK(image->read_pixels(ArrayView<uint32_t>(back.data(), back.size())));
        CHECK_EQ(back[0], 0xff0000ffu);
        gd->destroy_command_buffer(cb);
      }
      gd->destroy_image(image);
    }
    CHECK(engines.copies.size() >= 3 && engines.colour_clears == 1);
    // 15: suspend drops the device; resume runs the init scripts again and makes another device over the kept channels.
    CHECK(instance->suspend());
    CHECK(instance->graphics_device() == nullptr);
    const bool resumed = instance->resume();
    if (!resumed) printf("  resume: %s\n", instance->status());
    CHECK(resumed);
    if (resumed) {
      graphics::IGraphicsDevice* again = instance->graphics_device();
      CHECK(again != nullptr);
      if (again) {
        graphics::IImage* other = again->create_image(image_desc(8, 8, graphics::Format::R8G8B8A8Unorm, graphics::kImageColorAttachment));
        CHECK(other != nullptr);
        if (other) {
          std::vector<uint32_t> px(64, 0x12345678u), rb(64, 0);
          CHECK(other->write_pixels(ArrayView<const uint32_t>(px.data(), px.size())));
          CHECK(other->read_pixels(ArrayView<uint32_t>(rb.data(), rb.size())));
          CHECK(rb == px);
          again->destroy_image(other);
        }
      }
    }
    dh.stop_all();
  }
  for (const std::string& v : host.violations()) printf("  host violation: %s\n", v.c_str());
  CHECK(host.violations().empty());
  for (const std::string& e : engines.errors) printf("  engine error: %s\n", e.c_str());
  CHECK(engines.errors.empty());
}

}  // namespace

int main(int argc, char** argv) {
  // A test name as the argument runs that test alone.
  const struct {
    const char* name;
    void (*run)();
  } tests[] = {{"initialize", test_initialize}, {"configurations", test_refused_configurations}, {"pixels", test_pixels},
               {"clear", test_clear_and_present}, {"draw", test_draw}, {"pipelines", test_refused_pipelines},
               {"commands", test_refused_commands}, {"pools", test_pool_overflow}, {"dead", test_dead_channel},
               {"memory", test_out_of_memory}, {"quirks", test_quirks_in_device}, {"pascal", test_pascal},
               {"instance", test_instance}};
  for (const auto& t : tests)
    if (argc < 2 || std::string(argv[1]) == t.name) t.run();
  return nvmaxtest::report("NvMaxwellGraphicsDeviceTest");
}
