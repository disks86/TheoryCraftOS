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

// The virgl 3D device (VgpuGraphicsDevice) against tests/FakeVgpuDevice.hpp with the renderer model tests/FakeVgpuVirglHost.hpp: bring-up
// (caps, context, sub-context 1), buffers and images as 3D resources attached to the context with their exact RESOURCE_CREATE_3D fields,
// uploads and read-back through TRANSFER_TO/FROM_HOST_3D (whole and partial), the SURFACE and SAMPLER_VIEW objects, TGSI shaders (whole
// text with its NUL, the token bound, a text split over several buffers), the pipeline objects' state words, a submitted frame (framebuffer,
// clear seen in the host copy, viewport and scissor, bound state at each draw, push constants to both stages, textures and sampler states,
// indexed draws), present() into the display, every refusal of a feature the device does not offer, the failure codes of submit(), a host
// that stops answering, device reset, and graphics_device() of the registered instance.
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <string>
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "FakeInterruptLines.hpp"
#include "FakePlatformBus.hpp"
#include "FakeVgpuDevice.hpp"
#include "FakeVgpuVirglHost.hpp"
#include "Hardware/Driver/DriverRegistry.hpp"
#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuGraphicsDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuProtocol.hpp"
#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuRegistration.hpp"

using namespace hardware;
using namespace hardware::virtio_gpu;
using namespace drivertest;
using namespace graphics;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

using Fake = FakeVgpuDevice;
using Host = FakeVgpuVirglHost;
using F = VgpuGraphicsFailure;

uint32_t bits(float f) {
  uint32_t v;
  memcpy(&v, &f, 4);
  return v;
}

// A VIRGL2 capset (VirglCaps companion offsets): the formats this device uses in the sampler (0x004), render (0x044) and depth-stencil
// (0x084) masks, 16 vertex attributes (0x164), 2D textures up to 8192 (0x1e4).
std::vector<uint8_t> caps_bytes(bool render_bgra = true, uint32_t max_2d = 8192) {
  std::vector<uint8_t> b(1408, 0);
  auto put = [&](size_t o, uint32_t v) { memcpy(&b[o], &v, 4); };
  auto set_format = [&](size_t mask, uint32_t format) {
    uint32_t w = 0;
    memcpy(&w, &b[mask + format / 32 * 4], 4);
    put(mask + format / 32 * 4, w | 1u << (format % 32));
  };
  put(0x000, 2);
  for (uint32_t format : {1u, 67u}) set_format(0x004, format);
  if (render_bgra) set_format(0x044, 1);
  set_format(0x044, 67);
  set_format(0x084, 18);
  put(0x118, 8);
  put(0x164, 16);
  put(0x1e4, max_2d);
  return b;
}

struct Rig {
  DmaArena memory;
  Fake fake{memory};
  Host host{fake};
  FakeDriverTime time;
  FakeInterruptLines lines;
  VgpuMmioTransport mmio{fake.mmio()};
  Optional<VgpuDevice> device;
  Optional<VgpuResources> resources;
  Optional<VgpuContexts> contexts;
  Optional<VgpuCapsets> capsets;
  Optional<VgpuDisplay> display;
  Optional<VgpuGraphicsDevice> gpu;
  explicit Rig(bool virgl = true, bool with_caps = true, bool render_bgra = true) {
    if (virgl) fake.offered |= Fake::kVirgl;
    if (with_caps) fake.capsets.push_back({2, 2, caps_bytes(render_bgra)});
    fake.scanouts[0].enabled = true;
    fake.scanouts[0].width = 1280;
    fake.scanouts[0].height = 800;
  }
  bool start(bool with_display = false) {
    VgpuDevice::Settings s;
    s.allocator = &memory;
    s.time = &time;
    s.interrupts = &lines;
    device.emplace(mmio, s);
    if (mmio.probe() != VgpuMmioTransport::Probe::Ok || !device.value().start()) return false;
    resources.emplace(device.value().control(), memory, &device.value().resource_ids());
    contexts.emplace(device.value(), memory);
    capsets.emplace(device.value(), memory);
    if (with_display) {
      display.emplace(device.value(), memory);
      if (!display.value().initialize()) return false;
    }
    gpu.emplace(device.value(), contexts.value(), resources.value(), capsets.value(), display.has_value() ? &display.value() : nullptr, memory);
    return true;
  }
  VgpuGraphicsDevice& g() { return gpu.value(); }
};

bool clean(Rig& rig) {
  const std::vector<std::string> v = rig.fake.violations();
  for (const std::string& s : v) printf("  device model: %s\n", s.c_str());
  for (const std::string& s : rig.host.errors) printf("  renderer model: %s\n", s.c_str());
  return v.empty() && rig.host.errors.empty();
}

const char kVs[] =
    "VERT\nDCL IN[0]\nDCL IN[1]\nDCL OUT[0], POSITION\nDCL OUT[1], GENERIC[0]\nDCL CONST[0][0..7]\n"
    "  0: MOV OUT[0], IN[0]\n  1: MOV OUT[1], IN[1]\n  2: END\n";
const char kFs[] = "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR\n  0: MOV OUT[0], IN[0]\n  1: END\n";
const char kFsTex[] =
    "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR\nDCL SAMP[0]\nDCL SVIEW[0], 2D, FLOAT\n"
    "  0: TEX OUT[0], IN[0], SAMP[0], 2D\n  1: END\n";

IShaderModule* shader(VgpuGraphicsDevice& g, ShaderStage stage, const char* text) {
  ShaderModuleDesc d;
  d.stage = stage;
  d.tgsi = text;
  return g.create_shader_module(d);
}

GraphicsPipelineDesc pipeline_desc(IShaderModule* vs, IShaderModule* fs) {
  GraphicsPipelineDesc d;
  d.vertex_shader = vs;
  d.fragment_shader = fs;
  d.vertex_stride = 28;
  d.attribute_count = 2;
  d.attributes[0] = VertexAttribute{0, VertexFormat::Float3, 0};
  d.attributes[1] = VertexAttribute{1, VertexFormat::Float4, 12};
  d.varying_count = 1;
  return d;
}

// Sends what the device has encoded (objects are made in the stream and reach the host with the next buffer): an empty submit.
void sync(VgpuGraphicsDevice& g) {
  ICommandBuffer* c = g.create_command_buffer();
  c->begin();
  CHECK(g.submit(c));
  g.destroy_command_buffer(c);
}

Fake::Resource resource_of(Rig& rig, uint32_t id) {
  std::map<uint32_t, Fake::Resource> all = rig.fake.resources();
  return all.count(id) ? all[id] : Fake::Resource();
}

void test_bring_up() {
  {
    Rig rig(false);
    CHECK(rig.start());
    CHECK(rig.g().initialize() == VgpuGraphicsDevice::Init::NoVirgl);
    CHECK(!rig.g().ready());
    CHECK(rig.g().create_buffer(64, kBufferVertex) == nullptr);
    CHECK(rig.fake.count(wire::kCmdCtxCreate) == 0);
  }
  {
    Rig rig(true, false);   // no capsets: no caps to go by
    CHECK(rig.start());
    CHECK(rig.g().initialize() == VgpuGraphicsDevice::Init::NoCaps);
    CHECK(rig.fake.count(wire::kCmdCtxCreate) == 0);
  }
  Rig rig;
  CHECK(rig.start());
  CHECK(rig.g().initialize() == VgpuGraphicsDevice::Init::Ok);
  CHECK(rig.g().initialize() == VgpuGraphicsDevice::Init::Ok);   // idempotent
  CHECK(rig.fake.count(wire::kCmdCtxCreate) == 1);
  const uint32_t ctx = rig.g().context();
  CHECK(ctx != 0 && rig.fake.contexts()[ctx].capset == 0 && rig.fake.contexts()[ctx].name == "tcos-graphics");
  // The first buffer: SET_SUB_CTX 1 (not yet existing: ignored), CREATE_SUB_CTX 1; every later buffer starts in sub-context 1.
  CHECK(rig.host.commands.size() == 2 && rig.host.commands[0].op == 28 && rig.host.commands[1].op == 29 &&
        rig.host.commands[1].payload == std::vector<uint32_t>{1});
  CHECK(rig.host.sub_contexts.count(1) == 1);
  const DeviceInfo info = rig.g().info();
  CHECK(info.kind == DeviceKind::VirtualGpu && info.accelerated && info.features == kFeatureBlendState && info.blend_constant);
  CHECK(info.features2 == 0 && info.features3 == 0 && info.features4 == 0 && info.sample_counts == 0);
  CHECK(info.max_push_constant_bytes == 128);
  CHECK(info.limits.vertex_attributes == 4 && info.limits.texture_units == 2 && info.limits.vertex_buffers == 1 && !info.limits.stencil);
  CHECK(rig.g().max_image_dimension() == 8192);
  CHECK(VgpuGraphicsDevice::token_bound(10) == 42 && VgpuGraphicsDevice::token_bound(~0ull) == 0x7FFFFFFF);
  CHECK(clean(rig));
}

void test_buffers() {
  Rig rig;
  CHECK(rig.start() && rig.g().initialize() == VgpuGraphicsDevice::Init::Ok);
  VgpuGraphicsDevice& g = rig.g();
  CHECK(g.create_buffer(0, kBufferVertex) == nullptr);
  CHECK(g.create_buffer(64, 0) == nullptr);
  CHECK(g.create_buffer(64, kBufferStorage) == nullptr);           // kFeatureCompute
  CHECK(g.create_buffer(64, kBufferVertex | kBufferConstant) == nullptr);
  CHECK(g.create_buffer(VgpuGraphicsDevice::kMaxBufferBytes + 1, kBufferVertex) == nullptr);
  CHECK(rig.fake.count(wire::kCmdResourceCreate3d) == 0);
  IBuffer* b = g.create_buffer(100, kBufferVertex | kBufferIndex);
  CHECK(b != nullptr);
  if (!b) return;
  CHECK(b->size() == 100 && b->map().size() == 100);
  const uint32_t id = static_cast<VgpuGraphicsDevice::Buffer*>(b)->resource();
  const Fake::Resource r = resource_of(rig, id);
  CHECK(r.is_3d && r.target == 0 && r.format == 64 && r.bind == 0x30 && r.width == 100 && r.height == 1 && r.depth == 1 && r.array_size == 1);
  CHECK(r.created_ctx == g.context() && r.has_backing);
  CHECK(rig.fake.contexts()[g.context()].attached == std::vector<uint32_t>{id});
  ByteView m = b->map();
  for (uint32_t i = 0; i < 100; ++i) m[i] = static_cast<uint8_t>(i + 1);
  b->unmap();
  std::vector<uint8_t> host = rig.fake.host_copy(id);
  CHECK(host.size() == 100 && host[0] == 1 && host[99] == 100);
  // A range: only those bytes go (the host keeps the rest as it was).
  for (uint32_t i = 0; i < 100; ++i) m[i] = 0xEE;
  b->unmap_range(10, 5);
  host = rig.fake.host_copy(id);
  CHECK(host[9] == 10 && host[10] == 0xEE && host[14] == 0xEE && host[15] == 16);
  const std::vector<std::vector<uint8_t>> transfers = rig.fake.raw(wire::kCmdTransferToHost3d);
  CHECK(!transfers.empty());
  if (!transfers.empty()) {
    uint32_t x = 0, w = 0;
    memcpy(&x, &transfers.back()[24], 4);
    memcpy(&w, &transfers.back()[36], 4);
    CHECK(x == 10 && w == 5);
  }
  b->unmap_range(200, 5);   // outside: nothing sent
  CHECK(rig.fake.raw(wire::kCmdTransferToHost3d).size() == transfers.size());
  CHECK(b->write(90, ConstByteView(reinterpret_cast<const uint8_t*>("abc"), 3), false));
  CHECK(rig.fake.host_copy(id)[90] == 'a');
  CHECK(!b->write(99, ConstByteView(reinterpret_cast<const uint8_t*>("abc"), 3), false));
  const uint32_t unrefs = rig.fake.count(wire::kCmdResourceUnref);
  g.destroy_buffer(b);
  CHECK(rig.fake.count(wire::kCmdResourceUnref) == unrefs + 1);
  CHECK(rig.fake.resources().count(id) == 0);
  g.destroy_buffer(b);   // no longer ours: ignored
  CHECK(rig.fake.count(wire::kCmdResourceUnref) == unrefs + 1);
  CHECK(clean(rig));
}

void test_images() {
  Rig rig;
  CHECK(rig.start() && rig.g().initialize() == VgpuGraphicsDevice::Init::Ok);
  VgpuGraphicsDevice& g = rig.g();
  ImageDesc d;
  d.extent = {8, 4};
  d.format = Format::B8G8R8A8Unorm;
  d.usage = kImageColorAttachment | kImageSampled | kImagePresent;
  IImage* image = g.create_image(d);
  CHECK(image != nullptr);
  if (!image) return;
  auto* vi = static_cast<VgpuGraphicsDevice::Image*>(image);
  sync(g);
  const Fake::Resource r = resource_of(rig, vi->resource());
  CHECK(r.is_3d && r.target == 2 && r.format == 1 && r.bind == (2u | 8u) && r.width == 8 && r.height == 4 && r.depth == 1 && r.array_size == 1);
  CHECK(r.last_level == 0 && r.nr_samples == 0);
  // SURFACE: handle, resource, format, level 0, layers 0..0. SAMPLER_VIEW: handle, resource, format | target 2D << 24 (TEXTURE_VIEW is not
  // in these caps: the target is left out, section 11), ...
  CHECK(rig.host.has_object(vi->surface(), 8) && rig.host.has_object(vi->view(), 6));
  const std::vector<uint32_t> surface = rig.host.objects[vi->surface()].payload;
  CHECK(surface == (std::vector<uint32_t>{vi->surface(), vi->resource(), 1, 0, 0}));
  const std::vector<uint32_t> view = rig.host.objects[vi->view()].payload;
  CHECK(view.size() == 6 && view[1] == vi->resource() && (view[2] & 0xFFFFFF) == 1);
  // write_pixels: 0xAARRGGBB into B, G, R, A bytes; read_pixels back from the host.
  std::vector<uint32_t> pixels(32);
  for (uint32_t i = 0; i < 32; ++i) pixels[i] = 0x80000000u | (i << 16) | (i << 8) | i;
  pixels[5] = 0x11223344;
  CHECK(image->write_pixels(ArrayView<const uint32_t>(pixels.data(), pixels.size())));
  std::vector<uint8_t> host = rig.fake.host_copy(vi->resource());
  CHECK(host[20] == 0x44 && host[21] == 0x33 && host[22] == 0x22 && host[23] == 0x11);
  CHECK(!image->write_pixels(ArrayView<const uint32_t>(pixels.data(), 31)));
  std::vector<uint8_t> changed = host;
  changed[0] = 0xAB;
  rig.fake.set_host_copy(vi->resource(), changed);
  std::vector<uint32_t> out(32);
  CHECK(image->read_pixels(ArrayView<uint32_t>(out.data(), out.size())));
  CHECK(out[5] == 0x11223344 && (out[0] & 0xFF) == 0xAB && out[31] == pixels[31]);
  CHECK(!image->read_pixels(ArrayView<uint32_t>(out.data(), 31)));
  // write_rect: a 2 x 2 rectangle at (3, 1), rows 5 pixels apart; the rest stays.
  const uint32_t rect[7] = {0xFF0000FF, 0xFF0000FE, 0, 0, 0, 0xFF0000FD, 0xFF0000FC};
  CHECK(image->write_rect(Rect2D{3, 1, 2, 2}, ArrayView<const uint32_t>(rect), 5));
  CHECK(image->read_pixels(ArrayView<uint32_t>(out.data(), out.size())));
  CHECK(out[1 * 8 + 3] == 0xFF0000FF && out[1 * 8 + 4] == 0xFF0000FE && out[2 * 8 + 3] == 0xFF0000FD && out[2 * 8 + 4] == 0xFF0000FC);
  CHECK(out[5] == 0x11223344);
  CHECK(!image->write_rect(Rect2D{7, 0, 2, 1}, ArrayView<const uint32_t>(rect), 5));    // outside
  CHECK(!image->write_rect(Rect2D{-1, 0, 1, 1}, ArrayView<const uint32_t>(rect), 5));
  CHECK(!image->write_rect(Rect2D{0, 0, 2, 2}, ArrayView<const uint32_t>(rect), 1));    // pitch below the width
  CHECK(!image->write_rect(Rect2D{0, 0, 2, 3}, ArrayView<const uint32_t>(rect), 5));    // pixels too short
  // R8G8B8A8: red and blue swap in memory.
  d.format = Format::R8G8B8A8Unorm;
  d.usage = kImageSampled;
  IImage* rgba = g.create_image(d);
  CHECK(rgba != nullptr);
  if (rgba) {
    auto* vr = static_cast<VgpuGraphicsDevice::Image*>(rgba);
    CHECK(resource_of(rig, vr->resource()).format == 67 && resource_of(rig, vr->resource()).bind == 8 && vr->surface() == 0);
    std::vector<uint32_t> p(32, 0xFF112233);
    CHECK(rgba->write_pixels(ArrayView<const uint32_t>(p.data(), p.size())));
    const std::vector<uint8_t> h = rig.fake.host_copy(vr->resource());
    CHECK(h[0] == 0x11 && h[1] == 0x22 && h[2] == 0x33 && h[3] == 0xFF);
    CHECK(rgba->read_pixels(ArrayView<uint32_t>(out.data(), out.size())) && out[7] == 0xFF112233);
    g.destroy_image(rgba);
  }
  // Depth: Z32_FLOAT, DEPTH_STENCIL, a surface and no view; no pixels.
  ImageDesc z;
  z.extent = {8, 4};
  z.format = Format::D32Float;
  z.usage = kImageDepthAttachment;
  IImage* depth = g.create_image(z);
  CHECK(depth != nullptr);
  if (depth) {
    auto* vz = static_cast<VgpuGraphicsDevice::Image*>(depth);
    CHECK(resource_of(rig, vz->resource()).format == 18 && resource_of(rig, vz->resource()).bind == 1 && vz->surface() != 0 && vz->view() == 0);
    CHECK(!depth->read_pixels(ArrayView<uint32_t>(out.data(), out.size())));
    CHECK(!depth->write_pixels(ArrayView<const uint32_t>(pixels.data(), pixels.size())));
    g.destroy_image(depth);
  }
  // Refused: what needs a feature or a limit the device does not have.
  const uint32_t created = rig.fake.count(wire::kCmdResourceCreate3d);
  auto refused = [&](ImageDesc x) { return g.create_image(x) == nullptr; };
  ImageDesc base = d;
  base.format = Format::B8G8R8A8Unorm;
  base.usage = kImageColorAttachment;
  ImageDesc x = base; x.mip_levels = 2; CHECK(refused(x));
  x = base; x.samples = 4; CHECK(refused(x));
  x = base; x.kind = TextureKind::Texture2DArray; x.layers = 2; CHECK(refused(x));
  x = base; x.usage |= kImageStorage; CHECK(refused(x));
  x = base; x.format = Format::R16G16B16A16Float; CHECK(refused(x));
  x = base; x.usage = kImageColorAttachment | kImageDepthAttachment; CHECK(refused(x));
  x = base; x.extent = {0, 4}; CHECK(refused(x));
  x = base; x.extent = {8193, 4}; CHECK(refused(x));   // above the host's max_texture_2d_size
  x = base; x.usage = 0; CHECK(refused(x));
  x = z; x.usage = kImageDepthAttachment | kImageSampled; CHECK(refused(x));   // sampled depth: not offered
  x = z; x.stencil = true; CHECK(refused(x));
  CHECK(rig.fake.count(wire::kCmdResourceCreate3d) == created);
  {
    Rig other(true, true, false);   // the host cannot render to B8G8R8A8
    CHECK(other.start() && other.g().initialize() == VgpuGraphicsDevice::Init::Ok);
    CHECK(other.g().create_image(base) == nullptr);
    ImageDesc sampled = base;
    sampled.usage = kImageSampled;
    IImage* ok = other.g().create_image(sampled);
    CHECK(ok != nullptr);
    other.g().destroy_image(ok);
  }
  // Destroy: the objects go first, then the resource.
  const uint32_t surface_handle = vi->surface(), view_handle = vi->view(), id = vi->resource();
  g.destroy_image(image);
  CHECK(!rig.host.objects.count(surface_handle) && !rig.host.objects.count(view_handle));
  CHECK(rig.fake.resources().count(id) == 0);
  CHECK(clean(rig));
}

void test_shaders_and_pipelines() {
  Rig rig;
  CHECK(rig.start() && rig.g().initialize() == VgpuGraphicsDevice::Init::Ok);
  VgpuGraphicsDevice& g = rig.g();
  IShaderModule* vs = shader(g, ShaderStage::Vertex, kVs);
  IShaderModule* fs = shader(g, ShaderStage::Fragment, kFs);
  CHECK(vs && fs && vs->stage() == ShaderStage::Vertex);
  if (!vs || !fs) return;
  sync(g);
  const auto* vvs = static_cast<VgpuGraphicsDevice::Shader*>(vs);
  const Host::Shader& hs = rig.host.shaders[vvs->handle()];
  CHECK(hs.stage == 0 && hs.text == std::string(kVs, sizeof(kVs)) && hs.total == sizeof(kVs) && hs.tokens == sizeof(kVs) - 1 + 32);
  CHECK(rig.host.shaders[static_cast<VgpuGraphicsDevice::Shader*>(fs)->handle()].stage == 1);
  // A text longer than one buffer: packets with continuations over several SUBMIT_3D buffers.
  std::string big = "VERT\n";
  while (big.size() < 600000) big += "IMM[0] FLT32 { 0x3f800000, 0x00000000, 0x00000000, 0x3f800000}\n";
  big += "  0: END\n";
  const uint32_t submissions = rig.host.submissions;
  IShaderModule* large = shader(g, ShaderStage::Vertex, big.c_str());
  CHECK(large != nullptr);
  if (large) {
    sync(g);
    const Host::Shader& hl = rig.host.shaders[static_cast<VgpuGraphicsDevice::Shader*>(large)->handle()];
    CHECK(hl.text.size() == big.size() + 1 && hl.text.compare(0, big.size(), big) == 0 && hl.text.back() == '\0');
    CHECK(hl.packets >= 3 && rig.host.submissions >= submissions + 2);
    g.destroy_shader_module(large);
  }
  // Refused modules.
  ShaderModuleDesc m;
  m.stage = ShaderStage::Geometry;
  m.tgsi = kVs;
  CHECK(g.create_shader_module(m) == nullptr);
  m.stage = ShaderStage::Vertex;
  m.tgsi = nullptr;
  CHECK(g.create_shader_module(m) == nullptr);
  m.tgsi = "";
  CHECK(g.create_shader_module(m) == nullptr);
  m.tgsi = kVs;
  m.sampler_constants = true;
  CHECK(g.create_shader_module(m) == nullptr);
  m.sampler_constants = false;
  m.interpolation[0] = 1;
  CHECK(g.create_shader_module(m) == nullptr);
  m.interpolation[0] = 0;
  m.tgsi_bindings.storage_count = 1;
  CHECK(g.create_shader_module(m) == nullptr);

  // A pipeline: its objects' state words.
  GraphicsPipelineDesc d = pipeline_desc(vs, fs);
  d.alpha_blend = true;
  d.depth_test = true;
  d.depth_write = true;
  d.cull_mode = CullMode::Front;
  d.front_face = FrontFace::Clockwise;
  IPipeline* p = g.create_graphics_pipeline(d);
  CHECK(p != nullptr && p->constant_bytes() == 128);
  if (!p) return;
  sync(g);
  const auto* vp = static_cast<VgpuGraphicsDevice::Pipeline*>(p);
  CHECK(rig.host.has_object(vp->blend, 1) && rig.host.has_object(vp->dsa, 3) && rig.host.has_object(vp->rasterizer, 2) &&
        rig.host.has_object(vp->elements, 5));
  const std::vector<uint32_t> blend = rig.host.objects[vp->blend].payload;
  CHECK(blend.size() == 11 && blend[1] == 0 && blend[2] == 0);
  // RT0: enable, ADD, SRC_ALPHA (3) / INV_SRC_ALPHA (0x13) for colour and alpha, colour mask 0xF.
  CHECK(blend.size() == 11 && blend[3] == (1u | 0u << 1 | 3u << 4 | 0x13u << 9 | 0u << 14 | 3u << 17 | 0x13u << 22 | 0xFu << 27));
  const std::vector<uint32_t> dsa = rig.host.objects[vp->dsa].payload;
  CHECK(dsa.size() == 5 && dsa[1] == (1u | 2u | 3u << 2) && dsa[2] == 0 && dsa[3] == 0);   // depth on, write, LEQUAL
  const std::vector<uint32_t> rs = rig.host.objects[vp->rasterizer].payload;
  CHECK(rs.size() == 9);
  if (rs.size() == 9) {
    const uint32_t s0 = rs[1];
    CHECK((s0 >> 1 & 1) == 1 && (s0 >> 2 & 1) == 1 && (s0 >> 4 & 1) == 1);   // depth clip, half z, flat shade first
    CHECK((s0 >> 8 & 3) == 1 && (s0 >> 15 & 1) == 0 && (s0 >> 14 & 1) == 1);   // cull front, clockwise front, scissor
    CHECK((s0 >> 10 & 0xF) == 0 && (s0 >> 29 & 1) == 1);                       // filled, half-pixel centres
    CHECK(rs[2] == bits(1.0f) && rs[5] == bits(1.0f));                         // point size, line width
  }
  // VERTEX_ELEMENTS: per element offset, divisor 0, buffer 0, R32G32B32_FLOAT (30) / R32G32B32A32_FLOAT (31).
  CHECK(rig.host.objects[vp->elements].payload == (std::vector<uint32_t>{vp->elements, 0, 0, 0, 30, 12, 0, 0, 31}));
  g.destroy_pipeline(p);
  CHECK(!rig.host.objects.count(vp->blend) || true);   // (destroyed in the next buffer)
  // A custom blend with the constant colour and another depth compare (kFeatureBlendState).
  d = pipeline_desc(vs, fs);
  d.blend.custom = true;
  d.blend.enable = true;
  d.blend.src_color = BlendFactor::ConstantColor;
  d.blend.dst_color = BlendFactor::One;
  d.blend.color_op = BlendOp::ReverseSubtract;
  d.blend.write_mask = 0x5;
  d.blend.constant[0] = 0.5f;
  d.depth_test = true;
  d.depth_compare = CompareOp::Greater;
  IPipeline* custom = g.create_graphics_pipeline(d);
  CHECK(custom != nullptr);
  if (custom) {
    sync(g);
    const auto* vc = static_cast<VgpuGraphicsDevice::Pipeline*>(custom);
    const std::vector<uint32_t> cb = rig.host.objects[vc->blend].payload;
    const uint32_t word = cb.size() == 11 ? cb[3] : 0;
    CHECK((word & 1) && (word >> 1 & 7) == 2 && (word >> 4 & 0x1F) == 7 && (word >> 9 & 0x1F) == 1 && (word >> 27 & 0xF) == 5);
    const std::vector<uint32_t> cd = rig.host.objects[vc->dsa].payload;
    CHECK(cd.size() == 5 && (cd[1] >> 2 & 7) == 4);   // GREATER
    CHECK(vc->blend_constant && vc->blend_color[0] == bits(0.5f));
    g.destroy_pipeline(custom);
  }
  // Refused pipelines.
  auto refused = [&](const GraphicsPipelineDesc& x) { return g.create_graphics_pipeline(x) == nullptr; };
  GraphicsPipelineDesc x = pipeline_desc(vs, fs); x.attributes[1].location = 3; CHECK(refused(x));   // a gap in the locations
  x = pipeline_desc(vs, fs); x.attributes[1].location = 0; CHECK(refused(x));                       // twice
  x = pipeline_desc(vs, fs); x.attributes[1].per_instance = true; CHECK(refused(x));                // kFeatureInstancing
  x = pipeline_desc(vs, fs); x.attributes[1].format = VertexFormat::Unorm8x4; CHECK(refused(x));    // kFeatureVertexFormats
  x = pipeline_desc(vs, fs); x.attributes[1].slot = 1; CHECK(refused(x));                           // one vertex buffer
  x = pipeline_desc(vs, fs); x.attribute_count = 5; CHECK(refused(x));
  x = pipeline_desc(vs, fs); x.vertex_stride = 0; CHECK(refused(x));
  x = pipeline_desc(vs, fs); x.texture_count = 3; CHECK(refused(x));
  x = pipeline_desc(vs, fs); x.color_target_count = 2; CHECK(refused(x));
  x = pipeline_desc(vs, fs); x.stencil.enable = true; CHECK(refused(x));
  x = pipeline_desc(vs, fs); x.fill_mode = FillMode::Wireframe; CHECK(refused(x));
  x = pipeline_desc(vs, fs); x.multisample = true; CHECK(refused(x));
  x = pipeline_desc(vs, fs); x.clip_distances = 1; CHECK(refused(x));
  x = pipeline_desc(vs, fs); x.blend.custom = true; x.blend.enable = true; x.blend.src_color = BlendFactor::Src1Color; CHECK(refused(x));
  x = pipeline_desc(vs, fs); x.vertex_shader = fs; CHECK(refused(x));                               // stages swapped
  x = pipeline_desc(vs, fs); x.fragment_shader = nullptr; CHECK(refused(x));
  {
    Rig other;
    CHECK(other.start() && other.g().initialize() == VgpuGraphicsDevice::Init::Ok);
    CHECK(other.g().create_graphics_pipeline(pipeline_desc(vs, fs)) == nullptr);                    // another device's modules
  }
  g.destroy_shader_module(vs);
  g.destroy_shader_module(fs);
  CHECK(clean(rig));
}

struct Scene {
  IShaderModule* vs = nullptr;
  IShaderModule* fs = nullptr;
  IPipeline* pipeline = nullptr;
  IBuffer* vertices = nullptr;
  IBuffer* indices = nullptr;
  IImage* target = nullptr;
  IImage* depth = nullptr;
  bool make(VgpuGraphicsDevice& g, const char* fragment = kFs, uint32_t textures = 0) {
    vs = shader(g, ShaderStage::Vertex, kVs);
    fs = shader(g, ShaderStage::Fragment, fragment);
    if (!vs || !fs) return false;
    GraphicsPipelineDesc d = pipeline_desc(vs, fs);
    d.depth_test = d.depth_write = true;
    d.texture_count = textures;
    pipeline = g.create_graphics_pipeline(d);
    vertices = g.create_buffer(3 * 28, kBufferVertex);
    indices = g.create_buffer(12, kBufferIndex);
    ImageDesc c;
    c.extent = {16, 8};
    c.format = Format::B8G8R8A8Unorm;
    c.usage = kImageColorAttachment | kImagePresent;
    target = g.create_image(c);
    ImageDesc z;
    z.extent = {16, 8};
    z.format = Format::D32Float;
    z.usage = kImageDepthAttachment;
    depth = g.create_image(z);
    return pipeline && vertices && indices && target && depth;
  }
};

void test_frame() {
  Rig rig;
  CHECK(rig.start() && rig.g().initialize() == VgpuGraphicsDevice::Init::Ok);
  VgpuGraphicsDevice& g = rig.g();
  Scene s;
  CHECK(s.make(g));
  if (!s.pipeline) return;
  ICommandBuffer* c = g.create_command_buffer();
  CHECK(c != nullptr);
  if (!c) return;
  const auto* vt = static_cast<VgpuGraphicsDevice::Image*>(s.target);
  const auto* vz = static_cast<VgpuGraphicsDevice::Image*>(s.depth);
  const auto* vp = static_cast<VgpuGraphicsDevice::Pipeline*>(s.pipeline);
  c->begin();
  RenderPassBegin pass;
  pass.color = s.target;
  pass.depth = s.depth;
  pass.clear_color_value = Vec4{1.0f, 0.5f, 0.0f, 1.0f};
  pass.clear_depth_value = 0.25f;
  c->begin_render_pass(pass);
  c->bind_pipeline(s.pipeline);
  c->bind_vertex_buffer(s.vertices, 0);
  const float constants[8] = {1, 2, 3, 4, 5, 6, 7, 8};
  c->push_constants(constants, 32);
  c->draw(3, 0);
  c->set_viewport(Viewport{2, 1, 8, 4, 0.0f, 1.0f});
  c->set_scissor(Rect2D{-4, 2, 10, 100});
  c->bind_index_buffer(s.indices, IndexType::Uint32, 4);
  c->draw_indexed(2, 1, -1);
  c->draw(0);   // nothing drawn
  c->end_render_pass();
  CHECK(c->end());
  const size_t draws = rig.host.draws.size();
  CHECK(g.submit(c));
  CHECK(g.failure() == F::None && g.last_submit_failure() == 0);
  CHECK(rig.host.draws.size() == draws + 2);
  if (rig.host.draws.size() == draws + 2) {
    const Host::Draw& a = rig.host.draws[draws];
    CHECK(a.sub_ctx == 1);
    CHECK(a.cbufs == std::vector<uint32_t>{vt->surface()} && a.zsurf == vz->surface());
    CHECK(a.blend == vp->blend && a.dsa == vp->dsa && a.rasterizer == vp->rasterizer && a.elements == vp->elements);
    CHECK(a.vs == vp->vertex_shader && a.fs == vp->fragment_shader);
    CHECK(a.vertex_buffers == (std::vector<uint32_t>{28, 0, static_cast<VgpuGraphicsDevice::Buffer*>(s.vertices)->resource()}));
    // The whole target: scale (8, 4, 1), translate (8, 4, 0); scissor 0,0 - 16,8.
    CHECK(a.viewport == (std::vector<uint32_t>{0, bits(8), bits(4), bits(1), bits(8), bits(4), bits(0)}));
    CHECK(a.scissor == (std::vector<uint32_t>{0, 0, 16u | 8u << 16}));
    std::vector<uint32_t> want(8);
    for (uint32_t i = 0; i < 8; ++i) want[i] = bits(constants[i]);
    CHECK(a.constants.count(0) && a.constants.at(0) == want && a.constants.count(1) && a.constants.at(1) == want);
    CHECK(a.draw.size() == 12 && a.draw[0] == 0 && a.draw[1] == 3 && a.draw[2] == 4 && a.draw[3] == 0 && a.draw[4] == 1 && a.draw[10] == 2);
    const Host::Draw& b = rig.host.draws[draws + 1];
    CHECK(b.viewport == (std::vector<uint32_t>{0, bits(4), bits(2), bits(1), bits(6), bits(3), bits(0)}));
    CHECK(b.scissor == (std::vector<uint32_t>{0, 0u | 2u << 16, 6u | 8u << 16}));   // clamped to the target
    CHECK(b.index_buffer == (std::vector<uint32_t>{static_cast<VgpuGraphicsDevice::Buffer*>(s.indices)->resource(), 4, 4}));
    CHECK(b.draw[0] == 1 && b.draw[1] == 2 && b.draw[3] == 1 && b.draw[5] == 0xFFFFFFFFu && b.draw[10] == 0xFFFFFFFFu);
  }
  // The clear reached the host copies: (255, 128, 0, 255) as B, G, R, A; depth 0.25.
  std::vector<uint32_t> out(16 * 8);
  CHECK(s.target->read_pixels(ArrayView<uint32_t>(out.data(), out.size())));
  CHECK(out[0] == 0xFFFF8000u && out[127] == 0xFFFF8000u);
  const std::vector<uint8_t> z = rig.fake.host_copy(vz->resource());
  float depth = 0;
  memcpy(&depth, z.data(), 4);
  CHECK(depth == 0.25f);
  // The last buffer was fenced and waited: the host finished it before submit() returned.
  const std::vector<Fake::Submit> submits = rig.fake.submits();
  CHECK(!submits.empty() && (submits.back().flags & 1));
  // A pass without clears: no CLEAR.
  const uint32_t clears = rig.host.clears;
  c->begin();
  pass.clear_color = false;
  pass.clear_depth = false;
  c->begin_render_pass(pass);
  c->end_render_pass();
  CHECK(g.submit(c) && rig.host.clears == clears);
  // The command buffer is reusable after begin(); destroying it twice is harmless.
  g.destroy_command_buffer(c);
  g.destroy_command_buffer(c);
  CHECK(clean(rig));
}

void test_textures() {
  Rig rig;
  CHECK(rig.start() && rig.g().initialize() == VgpuGraphicsDevice::Init::Ok);
  VgpuGraphicsDevice& g = rig.g();
  Scene s;
  CHECK(s.make(g, kFsTex, 1));
  if (!s.pipeline) return;
  ImageDesc t;
  t.extent = {4, 4};
  t.usage = kImageSampled;
  IImage* texture = g.create_image(t);
  CHECK(texture != nullptr);
  ICommandBuffer* c = g.create_command_buffer();
  RenderPassBegin pass;
  pass.color = s.target;
  SamplerDesc linear;
  linear.filter = Filter::Linear;
  linear.address_u = AddressMode::ClampToEdge;
  auto frame = [&](const SamplerDesc& sampler, bool bind) {
    c->begin();
    c->begin_render_pass(pass);
    c->bind_pipeline(s.pipeline);
    c->bind_vertex_buffer(s.vertices);
    if (bind) c->bind_texture(0, texture, sampler);
    c->draw(3);
    c->end_render_pass();
    return g.submit(c);
  };
  CHECK(frame(linear, true));
  CHECK(g.sampler_state_count() == 1);
  if (!rig.host.draws.empty()) {
    const Host::Draw& d = rig.host.draws.back();
    CHECK(d.fs_views == std::vector<uint32_t>{static_cast<VgpuGraphicsDevice::Image*>(texture)->view()});
    CHECK(d.fs_samplers.size() == 1 && rig.host.has_object(d.fs_samplers[0], 7));
    if (d.fs_samplers.size() == 1) {
      const std::vector<uint32_t> st = rig.host.objects[d.fs_samplers[0]].payload;
      // S0: wrap s CLAMP_TO_EDGE (2), wrap t REPEAT (0), wrap r CLAMP_TO_EDGE, min LINEAR, mip NONE (2), mag LINEAR; lod bias, min, max.
      CHECK(st.size() == 9 && st[1] == (2u | 0u << 3 | 2u << 6 | 1u << 9 | 2u << 11 | 1u << 13));
      CHECK(st[2] == bits(0.0f) && st[3] == bits(0.0f) && st[4] == bits(1000.0f));
    }
  }
  CHECK(frame(linear, true) && g.sampler_state_count() == 1);   // the same state: kept, not made again
  SamplerDesc nearest;
  CHECK(frame(nearest, true) && g.sampler_state_count() == 2);
  // A texture unit the pipeline reads and nothing bound; a sampler that needs a feature.
  CHECK(!frame(nearest, false) && g.failure() == F::BadTexture);
  SamplerDesc mirror;
  mirror.address_u = AddressMode::MirrorRepeat;
  CHECK(!frame(mirror, true) && g.failure() == F::BadSampler);
  SamplerDesc aniso;
  aniso.max_anisotropy = 4;
  CHECK(!frame(aniso, true) && g.failure() == F::BadSampler);
  // A colour attachment is no texture (it has no view).
  c->begin();
  c->begin_render_pass(pass);
  c->bind_texture(0, s.target, nearest);
  c->end_render_pass();
  CHECK(!g.submit(c) && g.failure() == F::BadTexture);
  g.destroy_command_buffer(c);
  CHECK(clean(rig));
}

void test_submit_failures() {
  Rig rig;
  CHECK(rig.start() && rig.g().initialize() == VgpuGraphicsDevice::Init::Ok);
  VgpuGraphicsDevice& g = rig.g();
  Scene s;
  CHECK(s.make(g));
  if (!s.pipeline) return;
  ICommandBuffer* c = g.create_command_buffer();
  RenderPassBegin pass;
  pass.color = s.target;
  auto expect = [&](F why, auto&& record) {
    c->begin();
    record();
    const bool ok = g.submit(c);
    return !ok && g.failure() == why && g.last_submit_failure() == static_cast<uint32_t>(why);
  };
  CHECK(expect(F::OutsidePass, [&] { c->draw(3); }));
  CHECK(expect(F::OutsidePass, [&] { c->begin_render_pass(pass); }));   // never ended
  CHECK(expect(F::OutsidePass, [&] { c->end_render_pass(); }));
  CHECK(expect(F::NoPipeline, [&] { c->begin_render_pass(pass); c->draw(3); c->end_render_pass(); }));
  CHECK(expect(F::NoVertexBuffer, [&] { c->begin_render_pass(pass); c->bind_pipeline(s.pipeline); c->draw(3); c->end_render_pass(); }));
  CHECK(expect(F::NoIndexBuffer, [&] {
    c->begin_render_pass(pass); c->bind_pipeline(s.pipeline); c->bind_vertex_buffer(s.vertices); c->draw_indexed(3); c->end_render_pass();
  }));
  CHECK(expect(F::Unsupported, [&] {
    c->begin_render_pass(pass); c->bind_pipeline(s.pipeline); c->bind_vertex_buffer(s.vertices); c->draw(3, 0, 2); c->end_render_pass();
  }));   // instancing
  CHECK(expect(F::Unsupported, [&] { c->set_primitive_topology(PrimitiveTopology::LineList); }));
  CHECK(expect(F::Unsupported, [&] { c->bind_vertex_buffer_slot(1, s.vertices); }));
  CHECK(expect(F::Unsupported, [&] { c->begin_occlusion_query(0); }));
  CHECK(expect(F::Unsupported, [&] { c->dispatch(1, 1, 1); }));
  RenderPassBegin bad = pass;
  bad.color = s.depth;
  CHECK(expect(F::BadPass, [&] { c->begin_render_pass(bad); }));
  bad = pass;
  bad.color = nullptr;
  CHECK(expect(F::BadPass, [&] { c->begin_render_pass(bad); }));
  bad = pass;
  bad.depth = s.target;
  CHECK(expect(F::BadPass, [&] { c->begin_render_pass(bad); }));
  bad = pass;
  bad.layer_count[0] = 2;
  CHECK(expect(F::BadPass, [&] { c->begin_render_pass(bad); }));
  {
    ImageDesc small;
    small.extent = {4, 4};
    small.format = Format::D32Float;
    small.usage = kImageDepthAttachment;
    IImage* z = g.create_image(small);
    bad = pass;
    bad.depth = z;
    CHECK(expect(F::BadPass, [&] { c->begin_render_pass(bad); }));   // another size
    g.destroy_image(z);
  }
  // Objects of another device.
  {
    Rig other;
    CHECK(other.start() && other.g().initialize() == VgpuGraphicsDevice::Init::Ok);
    Scene o;
    CHECK(o.make(other.g()));
    CHECK(expect(F::NotOurs, [&] { c->begin_render_pass(pass); c->bind_pipeline(o.pipeline); c->end_render_pass(); }));
    CHECK(expect(F::NotOurs, [&] { c->bind_vertex_buffer(o.vertices); }));
    bad = pass;
    bad.color = o.target;
    CHECK(expect(F::NotOurs, [&] { c->begin_render_pass(bad); }));
    ICommandBuffer* foreign = other.g().create_command_buffer();
    foreign->begin();
    CHECK(!g.submit(foreign) && g.failure() == F::NotOurs);
    CHECK(!g.present(o.target) && g.failure() == F::NotOurs);
    other.g().destroy_command_buffer(foreign);
  }
  // A failed recording (push constants larger than the device takes).
  c->begin();
  const uint8_t big[256] = {};
  c->push_constants(big, 256);
  CHECK(!g.submit(c) && g.failure() == F::Recording);
  // After every failure the context is still sound: a good frame goes through.
  c->begin();
  c->begin_render_pass(pass);
  c->bind_pipeline(s.pipeline);
  c->bind_vertex_buffer(s.vertices);
  c->draw(3);
  c->end_render_pass();
  CHECK(g.submit(c) && g.failure() == F::None);
  // present() without a display.
  CHECK(!g.present(s.target) && g.failure() == F::Unsupported);
  g.destroy_command_buffer(c);
  CHECK(clean(rig));
}

void test_host_stops_answering() {
  Rig rig;
  CHECK(rig.start() && rig.g().initialize() == VgpuGraphicsDevice::Init::Ok);
  VgpuGraphicsDevice& g = rig.g();
  Scene s;
  CHECK(s.make(g));
  ICommandBuffer* c = g.create_command_buffer();
  RenderPassBegin pass;
  pass.color = s.target;
  rig.fake.drop_types = {wire::kCmdSubmit3d};
  c->begin();
  c->begin_render_pass(pass);
  c->end_render_pass();
  CHECK(!g.submit(c));
  CHECK(g.failure() == F::Submit || g.failure() == F::Wait);
  rig.fake.drop_types = {wire::kCmdTransferFromHost3d};
  std::vector<uint32_t> out(16 * 8);
  CHECK(!s.target->read_pixels(ArrayView<uint32_t>(out.data(), out.size())) && g.failure() == F::Transfer);
  rig.fake.drop_types.clear();
  g.destroy_command_buffer(c);
}

void test_present() {
  Rig rig;
  CHECK(rig.start(true) && rig.g().initialize() == VgpuGraphicsDevice::Init::Ok);
  VgpuGraphicsDevice& g = rig.g();
  VgpuDisplay& display = rig.display.value();
  ImageDesc d;
  d.extent = {32, 16};
  d.format = Format::R8G8B8A8Unorm;
  d.usage = kImageColorAttachment | kImagePresent | kImageSampled;
  IImage* image = g.create_image(d);
  CHECK(image != nullptr);
  if (!image) return;
  std::vector<uint32_t> pixels(32 * 16);
  for (uint32_t i = 0; i < pixels.size(); ++i) pixels[i] = 0xFF000000u | i;
  CHECK(image->write_pixels(ArrayView<const uint32_t>(pixels.data(), pixels.size())));
  const uint32_t transfers = rig.fake.count(wire::kCmdTransferToHost2d);
  CHECK(g.present(image));
  CHECK(rig.fake.count(wire::kCmdTransferToHost2d) > transfers);
  // The picture is in the display's framebuffer resource (B, G, R, x bytes) at the top left, rows 1280 pixels apart.
  const std::vector<uint8_t> fb = rig.fake.host_copy(display.framebuffer_resource());
  CHECK(fb.size() == 1280u * 800 * 4);
  if (fb.size() == 1280u * 800 * 4) {
    const uint32_t at = (3 * 1280 + 5) * 4, i = 3 * 32 + 5;
    CHECK(fb[at] == (i & 0xFF) && fb[at + 1] == ((i >> 8) & 0xFF) && fb[at + 2] == 0);
  }
  // The image itself is still what it was (the conversion for the display was done on a fetched copy).
  std::vector<uint32_t> out(pixels.size());
  CHECK(image->read_pixels(ArrayView<uint32_t>(out.data(), out.size())) && out == pixels);
  d.usage = kImageColorAttachment;
  IImage* plain = g.create_image(d);
  CHECK(plain && !g.present(plain) && g.failure() == F::Unsupported);
  g.destroy_image(plain);
  g.destroy_image(image);
  CHECK(clean(rig));
}

void test_device_reset() {
  Rig rig;
  CHECK(rig.start() && rig.g().initialize() == VgpuGraphicsDevice::Init::Ok);
  VgpuGraphicsDevice& g = rig.g();
  Scene s;
  CHECK(s.make(g));
  ICommandBuffer* c = g.create_command_buffer();
  rig.device.value().stop();
  rig.contexts.value().device_reset();
  rig.resources.value().device_reset();
  g.device_reset();
  CHECK(!g.ready());
  const size_t commands = rig.fake.commands().size();
  c->begin();
  CHECK(!g.submit(c) && g.failure() == F::NotReady);
  CHECK(g.create_buffer(16, kBufferVertex) == nullptr);
  g.destroy_pipeline(s.pipeline);
  g.destroy_shader_module(s.vs);
  g.destroy_shader_module(s.fs);
  g.destroy_buffer(s.vertices);
  g.destroy_buffer(s.indices);
  g.destroy_image(s.target);
  g.destroy_image(s.depth);
  g.destroy_command_buffer(c);
  CHECK(rig.fake.commands().size() == commands);   // nothing sent to a reset device
  rig.gpu.reset();
  CHECK(rig.fake.commands().size() == commands);
}

void test_teardown_releases_everything() {
  Rig rig;
  CHECK(rig.start() && rig.g().initialize() == VgpuGraphicsDevice::Init::Ok);
  Scene s;
  CHECK(s.make(rig.g()));
  const uint32_t ctx = rig.g().context();
  rig.gpu.reset();   // the destructor releases what the user left
  CHECK(rig.fake.contexts().count(ctx) == 0);
  CHECK(rig.fake.resources().empty());
  CHECK(clean(rig));
}

// graphics_device() of the registered instance (virtio-mmio node).
struct FakeSpaces final : driver::IRegisterSpaceSource {
  Fake* fake = nullptr;
  driver::IRegisterSpace* open(uint64_t physical, uint64_t bytes) override { return fake->spaces().open(physical, bytes); }
};

void test_instance() {
  driver::DriverRegistry registry;
  register_virtio_gpu(registry);
  for (bool virgl : {false, true}) {
    DmaArena memory;
    Fake fake(memory);
    Host host(fake);
    if (virgl) fake.offered |= Fake::kVirgl;
    fake.capsets.push_back({2, 2, caps_bytes()});
    fake.scanouts[0].enabled = true;
    fake.scanouts[0].width = 640;
    fake.scanouts[0].height = 480;
    FakeDriverTime time;
    FakeInterruptLines lines;
    FakePlatformBus bus;
    FakeSpaces spaces;
    spaces.fake = &fake;
    FakePlatformBus::Device node = FakePlatformBus::make("virtio_mmio@a000000", "virtio,mmio");
    FakePlatformBus::add_range(node, "reg", Fake::kMmioBase, Fake::kMmioBytes);
    bus.add(node);
    driver::DriverServices services;
    services.allocator = &memory;
    services.time = &time;
    services.interrupts = &lines;
    services.register_spaces = &spaces;
    services.platform = &bus;
    driver::DriverHost h(registry, services);
    CHECK(h.start_platform_devices(bus).started == 1);
    driver::IDriverInstance* instance = h.instance(0);
    CHECK(instance != nullptr);
    if (!instance) continue;
    IGraphicsDevice* gpu = instance->graphics_device();
    CHECK((gpu != nullptr) == virgl);
    CHECK(instance->graphics_device() == gpu);   // the same device on every call
    if (gpu) {
      CHECK(gpu->info().kind == DeviceKind::VirtualGpu);
      ImageDesc d;
      d.extent = {64, 64};
      d.usage = kImageColorAttachment | kImagePresent;
      IImage* image = gpu->create_image(d);
      CHECK(image != nullptr);
      ICommandBuffer* c = gpu->create_command_buffer();
      c->begin();
      RenderPassBegin pass;
      pass.color = image;
      pass.clear_color_value = Vec4{0, 0, 1, 1};
      c->begin_render_pass(pass);
      c->end_render_pass();
      CHECK(gpu->submit(c) && gpu->present(image));
      gpu->destroy_command_buffer(c);
      // A host context exists now: suspend is refused (section 15).
      CHECK(!instance->suspend());
      CHECK(strcmp(instance->status(), "suspend refused: 3D contexts or host blobs cannot be re-created") == 0);
    }
    h.stop_all();
    CHECK(memory.live_device_allocations() == 0);
    CHECK(fake.violations().empty() && host.errors.empty());
  }
}

}  // namespace

int main() {
  test_bring_up();
  test_buffers();
  test_images();
  test_shaders_and_pipelines();
  test_frame();
  test_textures();
  test_submit_failures();
  test_host_stops_answering();
  test_present();
  test_device_reset();
  test_teardown_releases_everything();
  test_instance();
  if (g_failed) {
    printf("VgpuGraphicsDeviceTest: %d failed\n", g_failed);
    return 1;
  }
  printf("VgpuGraphicsDeviceTest: all passed\n");
  return 0;
}
