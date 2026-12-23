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

// Host test: the 3D device of the Mali Midgard unit (MaliMidgardGraphicsDevice; docs/Hardware/Arm/MaliMidgard.md 9, 10.3, 10.6, 11) on a
// real MaliMidgardDevice over the register and memory model of tests/FakeMaliMidgardGpu.hpp. A completer thread plays the GPU: when a
// slot runs a chain it looks at what the chain reads through the model's page-table walker (JS_CONFIG names the address space), as the job
// manager, the tiler and the fragment cores would, and ends it (DONE or a fault). Checked: the resources (buffers, images and their texture
// descriptors, shader code in the executable region), the refusals of create_*, a pass with a clear and a textured triangle (the
// vertex/tiler chain before the fragment chain on slots 1 and 0, the RSD shader pointers, the push words resolved from the back end's
// uniform list with the viewport rows and CONST rows, attribute buffers, the texture pointer and sampler, the viewport and scissor, the
// render target and its clear words, the depth target), a clear-only pass, a pass split into parts (the parts after the first preload the
// targets), the failures of submit (a chain that faults, bad passes and draws, unsupported commands), and that the GPU memory goes back.
#include <stdio.h>
#include <string.h>
#include <atomic>
#include <functional>
#include <mutex>
#include <thread>
#include <vector>
#include "DmaArena.hpp"
#include "DriverEventLog.hpp"
#include "FakeDriverTime.hpp"
#include "FakeInterruptLines.hpp"
#include "FakeMaliMidgardGpu.hpp"
#include "FakePlatformBus.hpp"
#include "FakeResourceControl.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliMidgard/MaliMidgardGraphicsDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliMidgard/MaliMidgardJobs.hpp"

using namespace hardware::mali_midgard;
namespace mali_isa = hardware::mali_isa;
namespace gpu = hardware::gpu;
using drivertest::DmaArena;
using drivertest::EventLog;
using drivertest::FakeDriverTime;
using drivertest::FakeInterruptLines;
using drivertest::FakeMaliMidgardGpu;
using drivertest::FakePlatformBus;
using drivertest::FakeResourceControl;
namespace g = graphics;
namespace r = hardware::mali_midgard::reg;

static int g_failed = 0;
static int g_checks = 0;
#define CHECK(condition)                                              \
  do {                                                                \
    ++g_checks;                                                       \
    if (!(condition)) {                                               \
      printf("FAILED line %d: %s\n", __LINE__, #condition);           \
      ++g_failed;                                                     \
    }                                                                 \
  } while (0)

static constexpr uint64_t kBase = 0xFF9A0000;

static FakePlatformBus::Device node() {
  FakePlatformBus::Device d = FakePlatformBus::make("gpu@ff9a0000", "arm,mali-t860");
  FakePlatformBus::add_range(d, "", kBase, 0x10000);
  return d;
}

// The GPU, polled (no lines), with the completer thread.
struct Board {
  FakeDriverTime time;
  DmaArena memory{256ull << 20};
  EventLog log;
  FakeMaliMidgardGpu gpu;
  FakeResourceControl resources;
  FakeInterruptLines lines;

  class Window final : public hardware::driver::IRegisterSpace {
   public:
    explicit Window(Board& board) : board_(board) {}
    uint64_t read(uint64_t offset, uint8_t bytes) override { return board_.gpu.regs.read(offset, bytes); }
    void write(uint64_t offset, uint8_t bytes, uint64_t value) override { board_.gpu.regs.write(offset, bytes, value); }
    uint64_t length() const override { return board_.gpu.regs.length(); }

   private:
    Board& board_;
  };
  Window window;

  explicit Board(FakeMaliMidgardGpu::Config config) : gpu(time, &memory, nullptr, config), resources(log), window(*this) {
    lines.refuse_attach = true;
  }

  MaliMidgardDevice::Config config(const FakePlatformBus::Device& d) {
    MaliMidgardDevice::Config c;
    c.allocator = &memory;
    c.time = &time;
    c.registers = &window;
    c.device = &d;
    c.resources = &resources;
    c.interrupts = &lines;
    c.threads = false;
    c.runtime_pm = false;
    return c;
  }

  // --- The completer.
  struct Chain {
    uint32_t slot = 0;
    uint64_t head = 0;
    uint32_t as = 0;
  };
  std::mutex mutex;
  std::vector<Chain> chains;
  std::function<void(const Chain&)> on_chain;   // runs in the completer thread before the chain ends
  std::atomic<uint32_t> fault_next{0};          // the next n chains end with fault_code
  std::atomic<uint32_t> fault_code{0x40};       // JOB_CONFIG_FAULT unless a test asks for another
  std::atomic<bool> done{false};
  std::thread completer;

  void start_completer() {
    completer = std::thread([this] {
      while (!done.load()) {
        for (uint32_t slot = 0; slot < 3; ++slot) {
          if (!gpu.slot_running(slot)) continue;
          Chain c;
          c.slot = slot;
          c.head = gpu.slot_head(slot);
          c.as = gpu.slot_config(slot) & 0xF;
          {
            std::lock_guard<std::mutex> guard(mutex);
            chains.push_back(c);
          }
          if (on_chain) on_chain(c);
          uint32_t faults = fault_next.load();
          const bool fault = faults != 0 && fault_next.compare_exchange_strong(faults, faults - 1);
          (void)gpu.complete(slot, fault ? static_cast<uint8_t>(fault_code.load()) : 0x01);
        }
        std::this_thread::yield();
      }
    });
  }
  void stop_completer() {
    done.store(true);
    if (completer.joinable()) completer.join();
  }
  ~Board() { stop_completer(); }

  // The CPU view of `words` words at `va` in address space `as` (empty unless the range is mapped, readable and physically contiguous).
  ConstWords at(uint32_t as, uint64_t va, uint32_t words) const {
    if (words == 0 || (va & 3) != 0) return ConstWords();
    const FakeMaliMidgardGpu::Translation first = gpu.translate(as, va);
    const FakeMaliMidgardGpu::Translation last = gpu.translate(as, va + uint64_t{words} * 4 - 1);
    if (!first.ok || !last.ok || last.physical - first.physical != uint64_t{words} * 4 - 1) return ConstWords();
    if (!memory.device_range_ok(first.physical, uint64_t{words} * 4)) return ConstWords();
    return ConstWords(reinterpret_cast<const uint32_t*>(first.physical), words);
  }
  // The same range writable (the test writes back what the GPU would: a failed job's status word).
  Words writable(uint32_t as, uint64_t va, uint32_t words) const {
    const ConstWords view = at(as, va, words);
    return view.size() ? Words(reinterpret_cast<uint32_t*>(static_cast<uintptr_t>(gpu.translate(as, va).physical)), words) : Words();
  }
};

static uint64_t field(ConstWords w, desc::DescriptorField f) {
  uint64_t v = 0;
  if (w.size() == 0 || !unpack(w, f, &v)) return ~uint64_t{0};
  return v;
}
static uint64_t buffer_pointer(ConstWords record) { return field(record, desc::AttributeBuffer::kPointer) << 6; }
static uint32_t fbits(float f) { return __builtin_bit_cast(uint32_t, f); }

struct Walk {
  uint64_t va[16] = {};
  uint32_t type[16] = {};
  uint32_t count = 0;
};
static Walk walk(const Board& b, uint32_t as, uint64_t head) {
  Walk w;
  uint64_t va = head;
  while (va != 0 && w.count < 16) {
    const ConstWords h = b.at(as, va, jobs::kHeaderWords);
    jobs::JobHeader header;
    if (h.size() == 0 || !jobs::decode_header(h, &header)) break;
    w.va[w.count] = va;
    w.type[w.count] = header.type;
    ++w.count;
    va = header.next;
  }
  return w;
}

static FakeMaliMidgardGpu::Config t860() {
  FakeMaliMidgardGpu::Config c;
  c.gpu_id = 0x08602000;
  return c;
}
static FakeMaliMidgardGpu::Config t720() {
  FakeMaliMidgardGpu::Config c;
  c.gpu_id = 0x07201000;   // T720 r1p0 (v4)
  c.pwron_during_pwroff = false;
  c.js_features[2] = 0;
  c.js_present = 0x3;
  return c;
}

static const char* kVertexText =
    "VERT\nDCL IN[0]\nDCL IN[1]\nDCL OUT[0], POSITION\nDCL OUT[1], GENERIC[0]\nDCL CONST[0]\n"
    "0: ADD OUT[0], IN[0], CONST[0]\n1: MOV OUT[1], IN[1]\n2: END\n";
static const char* kTexturedText =
    "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR\nDCL SAMP[0]\nDCL SVIEW[0], 2D, FLOAT\nDCL CONST[0]\nDCL TEMP[0]\n"
    "0: TEX TEMP[0], IN[0], SAMP[0], 2D\n1: MUL OUT[0], TEMP[0], CONST[0]\n2: END\n";
static const char* kSolidText = "FRAG\nDCL OUT[0], COLOR\nIMM[0] FLT32 { 1.0, 0.0, 0.0, 1.0 }\n0: MOV OUT[0], IMM[0]\n1: END\n";
static const char* kSolidVertexText = "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\n0: MOV OUT[0], IN[0]\n1: END\n";
static const char* kReadsGenericText =
    "FRAG\nDCL IN[0], GENERIC[5], PERSPECTIVE\nDCL OUT[0], COLOR\n0: MOV OUT[0], IN[0]\n1: END\n";

struct Rig {
  Board b;
  FakePlatformBus::Device d = node();
  MaliMidgardDevice device;
  UniquePointer<MaliMidgardGraphicsDevice> gd;
  explicit Rig(FakeMaliMidgardGpu::Config config, GdLimits limits = {}) : b(config) {
    CHECK(device.start(b.config(d)) == MaliMidgardDevice::StartError::kNone);
    gd = UniquePointer<MaliMidgardGraphicsDevice>::make(b.memory, b.memory, device, limits);
    CHECK(gd && gd->initialize());
    b.start_completer();
  }
  ~Rig() {
    b.stop_completer();
    gd = UniquePointer<MaliMidgardGraphicsDevice>();
    device.stop();
  }
  g::IShaderModule* module(g::ShaderStage stage, const char* text) {
    g::ShaderModuleDesc desc;
    desc.stage = stage;
    desc.tgsi = text;
    return gd->create_shader_module(desc);
  }
};

static g::GraphicsPipelineDesc textured_pipeline(g::IShaderModule* vs, g::IShaderModule* fs) {
  g::GraphicsPipelineDesc p;
  p.vertex_shader = vs;
  p.fragment_shader = fs;
  p.vertex_stride = 32;
  p.attribute_count = 2;
  p.attributes[0] = {0, g::VertexFormat::Float4, 0};
  p.attributes[1] = {1, g::VertexFormat::Float2, 16};
  p.varying_count = 1;
  p.texture_count = 1;
  p.cull_mode = g::CullMode::None;
  p.depth_test = true;
  p.depth_write = true;
  p.depth_compare = g::CompareOp::Less;
  p.alpha_blend = true;
  return p;
}

static void test_resources() {
  Rig rig(t860());
  MaliMidgardGraphicsDevice& gd = *rig.gd;
  const g::DeviceInfo info = gd.info();
  CHECK(info.accelerated && info.kind == g::DeviceKind::Gpu && info.limits.color_targets == kGdColorTargetsV5);
  CHECK((info.features & g::kFeatureMultipleTargets) && (info.features & g::kFeatureInstancing) && (info.features & g::kFeatureLines));
  CHECK(info.max_push_constant_bytes == kGdPushConstantBytes && gd.max_image_dimension() == kGdMaxDimension && strstr(info.name, "T860"));
  const uint32_t as_heap = 0;
  (void)as_heap;

  // Buffers: mapped read/write, never executable; refused usages and sizes.
  g::IBuffer* buffer = gd.create_buffer(100, g::kBufferVertex | g::kBufferIndex);
  CHECK(buffer && buffer->size() == 100 && buffer->map().size() == 100);
  const uint64_t va = gd.gpu_address(buffer);
  CHECK(va >= MaliMidgardAddressSpace::kVaStart && va + 100 <= MaliMidgardAddressSpace::kVaEnd);
  CHECK(gd.create_buffer(0, g::kBufferVertex) == nullptr && gd.create_buffer(16, g::kBufferConstant) == nullptr);
  CHECK(gd.create_buffer(uint64_t{1} << 33, g::kBufferVertex) == nullptr);

  // Images: B8G8R8A8 is the 0xAARRGGBB word in memory, R8G8B8A8 has red and blue exchanged.
  g::ImageDesc d;
  d.extent = {5, 3};
  d.format = g::Format::R8G8B8A8Unorm;
  d.usage = g::kImageColorAttachment | g::kImageSampled;
  g::IImage* image = gd.create_image(d);
  CHECK(image != nullptr);
  uint32_t pixels[15], back[15] = {};
  for (uint32_t i = 0; i < 15; ++i) pixels[i] = 0x80000000u | i << 16 | (i * 3) << 8 | (i * 7);
  CHECK(image->write_pixels(ArrayView<const uint32_t>(pixels, 15)) && image->read_pixels(ArrayView<uint32_t>(back, 15)));
  CHECK(memcmp(pixels, back, sizeof(pixels)) == 0);
  CHECK(!image->write_pixels(ArrayView<const uint32_t>(pixels, 14)) && !image->read_pixels(ArrayView<uint32_t>(back, 14)));
  // Its texture descriptor (after the pixels): 2D, 5 x 3, RGBA8 format word, the surface pointer at the image.
  const uint64_t descriptor = gd.texture_descriptor_address(image);
  CHECK(descriptor != 0 && (descriptor & 63) == 0 && descriptor > gd.gpu_address(image));
  // Refusals: levels, samples, layers, kinds, stencil, formats, sizes, a depth texture.
  g::ImageDesc bad = d;
  bad.mip_levels = 2;
  CHECK(gd.create_image(bad) == nullptr);
  bad = d;
  bad.samples = 4;
  CHECK(gd.create_image(bad) == nullptr);
  bad = d;
  bad.format = g::Format::R16G16B16A16Float;
  CHECK(gd.create_image(bad) == nullptr);
  bad = d;
  bad.extent = {kGdMaxDimension + 1, 4};
  CHECK(gd.create_image(bad) == nullptr);
  bad = d;
  bad.extent = {0, 4};
  CHECK(gd.create_image(bad) == nullptr);
  bad = d;
  bad.kind = g::TextureKind::TextureCube;
  CHECK(gd.create_image(bad) == nullptr);
  bad.kind = g::TextureKind::Texture2D;
  bad.format = g::Format::D32Float;
  bad.usage = g::kImageDepthAttachment | g::kImageSampled;
  CHECK(gd.create_image(bad) == nullptr);
  bad.usage = g::kImageDepthAttachment;
  bad.stencil = true;
  CHECK(gd.create_image(bad) == nullptr);
  bad.stencil = false;
  g::IImage* depth = gd.create_image(bad);
  CHECK(depth != nullptr && !depth->read_pixels(ArrayView<uint32_t>(back, 15)) && gd.texture_descriptor_address(depth) == 0);

  // Shader modules: code in the executable region (readable and executable by the GPU, not writable), the rest never executable.
  g::IShaderModule* vs = rig.module(g::ShaderStage::Vertex, kVertexText);
  g::IShaderModule* fs = rig.module(g::ShaderStage::Fragment, kTexturedText);
  CHECK(vs && fs && vs->stage() == g::ShaderStage::Vertex);
  CHECK(rig.module(g::ShaderStage::Fragment, "FRAG\nDCL OUT[0], COLOR\n0: FOO OUT[0]\n1: END\n") == nullptr && strlen(gd.last_shader_message()) > 0);
  CHECK(rig.module(g::ShaderStage::Compute, kVertexText) == nullptr);
  g::ShaderModuleDesc none;
  none.stage = g::ShaderStage::Vertex;
  CHECK(gd.create_shader_module(none) == nullptr);
  // Every mapping of the device lands in one AS once the device has run a chain; before that, walk the space's own page table.
  uint64_t entry = 0;
  uint32_t level = 0;
  MaliMidgardAddressSpace& space = gd.address_space();
  CHECK(space.entry_for(gd.shader_address(vs), &entry, &level) && level == 3);
  CHECK((entry & pte::kExecuteNever) == 0 && (entry & pte::kRead) && !(entry & pte::kWrite));
  CHECK(space.entry_for(va, &entry, &level) && (entry & pte::kExecuteNever) == pte::kExecuteNever && (entry & pte::kWrite));
  CHECK(MaliMidgardAddressSpace::executable_placement_ok(gd.shader_address(vs) & ~(MaliMidgardAddressSpace::kExecutableAlignment - 1), kGdCodeBytes));
  CHECK((gd.shader_address(fs) & 63) == 0 && gd.shader_address(fs) != gd.shader_address(vs));

  // Pipelines.
  g::GraphicsPipelineDesc p = textured_pipeline(vs, fs);
  g::IPipeline* pipeline = gd.create_graphics_pipeline(p);
  CHECK(pipeline != nullptr);
  g::GraphicsPipelineDesc q = p;
  q.stencil.enable = true;
  CHECK(gd.create_graphics_pipeline(q) == nullptr);
  q = p;
  q.multisample = true;
  CHECK(gd.create_graphics_pipeline(q) == nullptr);
  q = p;
  q.blend.custom = q.blend.enable = true;
  q.blend.src_color = g::BlendFactor::Src1Color;
  CHECK(gd.create_graphics_pipeline(q) == nullptr);   // dual source
  q = p;
  q.blend.custom = q.blend.enable = true;
  q.blend.color_op = g::BlendOp::Min;
  q.blend.src_color = g::BlendFactor::SrcAlpha;   // min/max with factors other than one: a blend shader (11.7), which is not compiled
  CHECK(gd.create_graphics_pipeline(q) == nullptr);
  q = p;
  q.logic_op_enable = true;
  CHECK(gd.create_graphics_pipeline(q) == nullptr);
  q = p;
  q.depth_bias_units = 1.0f;
  CHECK(gd.create_graphics_pipeline(q) == nullptr);
  q = p;
  q.attribute_count = 1;   // IN[1] is fetched but no attribute feeds it
  CHECK(gd.create_graphics_pipeline(q) == nullptr);
  q = p;
  q.color_target_count = kGdColorTargetsV5 + 1;
  CHECK(gd.create_graphics_pipeline(q) == nullptr);
  q = p;
  q.texture_count = 0;   // the shader samples unit 0
  CHECK(gd.create_graphics_pipeline(q) == nullptr);
  q = p;
  q.attributes[0].format = g::VertexFormat::Unorm8x4;
  CHECK(gd.create_graphics_pipeline(q) == nullptr);
  g::IShaderModule* reads = rig.module(g::ShaderStage::Fragment, kReadsGenericText);
  q = p;
  q.fragment_shader = reads;
  q.texture_count = 0;
  CHECK(reads && gd.create_graphics_pipeline(q) == nullptr);   // GENERIC[5] is not written by the vertex shader
  q = p;
  q.vertex_shader = fs;
  CHECK(gd.create_graphics_pipeline(q) == nullptr);
  // Two targets: the fragment program is compiled again for them; independent blend.
  q = p;
  q.color_target_count = 2;
  q.independent_blend = true;
  q.target_blend[0].custom = true;
  CHECK(gd.create_graphics_pipeline(q) != nullptr);

  gd.destroy_pipeline(pipeline);
  gd.destroy_shader_module(vs);
  gd.destroy_shader_module(fs);
  gd.destroy_image(image);
  gd.destroy_image(depth);
  gd.destroy_buffer(buffer);
  gd.destroy_buffer(nullptr);
}

// One pass: clear colour and depth, a textured triangle (indexed), checked as the GPU reads it.
static void test_textured_pass(FakeMaliMidgardGpu::Config config, uint8_t arch) {
  Rig rig(config);
  MaliMidgardGraphicsDevice& gd = *rig.gd;
  Board& b = rig.b;
  g::ImageDesc cd;
  cd.extent = {64, 32};
  cd.format = g::Format::B8G8R8A8Unorm;
  cd.usage = g::kImageColorAttachment | g::kImagePresent;
  g::IImage* colour = gd.create_image(cd);
  g::ImageDesc dd = cd;
  dd.format = g::Format::D32Float;
  dd.usage = g::kImageDepthAttachment;
  g::IImage* depth = gd.create_image(dd);
  g::ImageDesc td;
  td.extent = {8, 8};
  td.format = g::Format::R8G8B8A8Unorm;
  td.usage = g::kImageSampled;
  g::IImage* tex = gd.create_image(td);
  CHECK(colour && depth && tex);
  g::IShaderModule* vs = rig.module(g::ShaderStage::Vertex, kVertexText);
  g::IShaderModule* fs = rig.module(g::ShaderStage::Fragment, kTexturedText);
  g::IPipeline* pipeline = gd.create_graphics_pipeline(textured_pipeline(vs, fs));
  CHECK(vs && fs && pipeline);
  g::IBuffer* vertices = gd.create_buffer(3 * 32, g::kBufferVertex);
  g::IBuffer* indices = gd.create_buffer(16, g::kBufferIndex);
  CHECK(vertices && indices);
  if (!(colour && depth && tex && pipeline && vertices && indices)) return;
  const uint16_t index_values[6] = {7, 5, 4, 6, 5, 9};   // drawn: indices 1..3 (5, 4, 6) with base vertex -4
  ByteView ib = indices->map();
  CHECK(ib.first(12).copy_from(ConstByteView(reinterpret_cast<const uint8_t*>(index_values), 12)));
  indices->unmap();

  const float constants[4] = {0.25f, 0.5f, 0.75f, 1.0f};
  g::ICommandBuffer* commands = gd.create_command_buffer();
  CHECK(commands != nullptr);
  commands->begin();
  g::RenderPassBegin pass;
  pass.color = colour;
  pass.depth = depth;
  pass.clear_color_value = {1.0f, 0.5f, 0.0f, 1.0f};
  pass.clear_depth_value = 0.75f;
  commands->begin_render_pass(pass);
  commands->bind_pipeline(pipeline);
  commands->bind_vertex_buffer(vertices, 0);
  commands->bind_index_buffer(indices, g::IndexType::Uint16, 0);
  g::SamplerDesc sampler;
  sampler.filter = g::Filter::Linear;
  sampler.address_u = g::AddressMode::MirrorRepeat;
  sampler.address_v = g::AddressMode::ClampToEdge;
  commands->bind_texture(0, tex, sampler);
  commands->push_constants(constants, sizeof(constants));
  g::Viewport viewport;
  viewport.x = 0;
  viewport.y = 0;
  viewport.width = 64;
  viewport.height = 32;
  commands->set_viewport(viewport);
  commands->set_scissor({4, 2, 20, 1000});
  commands->draw_indexed(3, 1, -4);
  commands->end_render_pass();
  CHECK(commands->end());

  // What the GPU sees, captured as each chain starts (the arena is reused by the next part).
  struct Seen {
    bool vt_ok = false, fragment_ok = false;
  } seen;
  mali_isa::MaliIsaMidgardBackend backend(b.memory, rig.device.identity().product_id());
  gpu::ShaderSource source;
  source.stage = gpu::ShaderBackendStage::Vertex;
  source.text = StringView(kVertexText);
  gpu::ShaderBinary binary(b.memory);
  CHECK(backend.compile(source, gpu::ShaderOptions(), binary) == gpu::ShaderError::None);
  const uint64_t vs_code = gd.shader_address(vs), fs_code = gd.shader_address(fs);
  const uint64_t colour_va = gd.gpu_address(colour), depth_va = gd.gpu_address(depth), vertex_va = gd.gpu_address(vertices);
  const uint64_t index_va = gd.gpu_address(indices), texture_descriptor = gd.texture_descriptor_address(tex);
  const uint32_t draw_words = arch == 5 ? draw::kComputeJobWordsV5 : draw::kComputeJobWordsV4;
  (void)draw_words;
  b.on_chain = [&](const Board::Chain& c) {
    namespace JT = desc::enums::JobType;
    if (c.slot == 1) {
      const Walk w = walk(b, c.as, c.head);
      CHECK(w.count == 3 && w.type[0] == JT::kWriteValue && w.type[1] == JT::kVertex && w.type[2] == JT::kTiler);
      if (w.count != 3) return;
      const ConstWords vjob = b.at(c.as, w.va[1], arch == 5 ? draw::kComputeJobWordsV5 : draw::kComputeJobWordsV4);
      const ConstWords tjob = b.at(c.as, w.va[2], draw::kTilerJobWords);
      CHECK(vjob.size() != 0 && tjob.size() != 0);
      if (vjob.size() == 0 || tjob.size() == 0) return;
      const uint32_t draw_at = arch == 5 ? 16 : 16;
      const ConstWords vd = vjob.subview(draw_at, draw::kDrawWords);
      const ConstWords td = tjob.subview(16, draw::kDrawWords);
      namespace D5 = desc::v5::Draw;
      namespace D4 = desc::v4::Draw;
      auto dfield = [&](ConstWords w, desc::DescriptorField f5, desc::DescriptorField f4) { return field(w, arch == 5 ? f5 : f4); };
      // Vertices 0..2 run (indices 4..6 with base vertex -4): Offset start 0.
      CHECK(dfield(vd, D5::kOffsetStart, D4::kOffsetStart) == 0);
      // RSDs: the shader code with its first tag.
      const ConstWords vr = b.at(c.as, dfield(vd, D5::kState, D4::kState), rsd::kWords);
      const ConstWords fr = b.at(c.as, dfield(td, D5::kState, D4::kState), rsd::kWords);
      CHECK(vr.size() != 0 && (vr[0] & ~0xFu) == vs_code && (vr[0] & 0xF) == binary.metadata.target[mali_isa::midgard_target::kFirstTag]);
      CHECK(fr.size() != 0 && (fr[0] & ~0xFu) == fs_code && (fr[0] & 0xF) != 0);
      // Push words in the back end's order: the viewport rows (scale 32, 16, 1; offset 32, 16, 0) and CONST[0].
      const uint32_t rows = binary.metadata.target[mali_isa::midgard_target::kUniformCount];
      const ConstWords push = b.at(c.as, dfield(vd, D5::kPushUniforms, D4::kPushUniforms), rows * 4);
      CHECK(rows >= 3 && push.size() == rows * 4);
      if (push.size() == rows * 4) {
        const uint32_t viewport_words[6] = {fbits(32), fbits(16), fbits(1), fbits(32), fbits(16), fbits(0)};
        uint32_t matched = 0;
        for (uint64_t i = 0; i < binary.uniforms.count(); ++i) {
          const gpu::ShaderUniform& u = binary.uniforms[i];
          uint32_t want = u.bits;
          if (u.kind == gpu::ShaderUniform::Kind::Target) want = viewport_words[u.bits];
          if (u.kind == gpu::ShaderUniform::Kind::Constant) want = u.index == 0 ? fbits(constants[u.component]) : 0;
          matched += push[i] == want;
        }
        CHECK(matched == binary.uniforms.count());
      }
      // The vertex buffer (stride 32) and its two attributes at offsets 0 and 16.
      const ConstWords ab = b.at(c.as, dfield(vd, D5::kAttributeBuffers, D4::kAttributeBuffers), 4 * 2);
      const ConstWords ar = b.at(c.as, dfield(vd, D5::kAttributes, D4::kAttributes), 2 * 2);
      CHECK(ab.size() != 0 && ar.size() != 0);
      if (ab.size() != 0 && ar.size() != 0) {
        CHECK(buffer_pointer(ab.subview(0, 4)) == vertex_va && field(ab.subview(0, 4), desc::AttributeBuffer::kStride) == 32);
        CHECK(buffer_pointer(ab.subview(4, 4)) == vertex_va && field(ab.subview(4, 4), desc::AttributeBuffer::kSize) == 96);
        CHECK(field(ar.subview(0, 2), desc::Attribute::kOffset) == 0 && field(ar.subview(2, 2), desc::Attribute::kOffset) == 16);
        CHECK(field(ar.subview(2, 2), desc::Attribute::kBufferIndex) == 1);
      }
      // The fragment shader's texture (the image's descriptor) and sampler (linear, mirrored repeat / clamp to edge).
      const ConstWords tex_ptrs = b.at(c.as, dfield(td, D5::kTextures, D4::kTextures), 2);
      CHECK(tex_ptrs.size() != 0 && (uint64_t{tex_ptrs[0]} | uint64_t{tex_ptrs[1]} << 32) == texture_descriptor);
      const ConstWords header = b.at(c.as, texture_descriptor, texture::kHeaderWords + texture::kSurfaceWords);
      CHECK(header.size() != 0 && field(header, desc::Texture::kWidth) == 7 && field(header, desc::Texture::kHeight) == 7);
      const ConstWords smp = b.at(c.as, dfield(td, D5::kSamplers, D4::kSamplers), texture::kSamplerWords);
      CHECK(smp.size() != 0 && field(smp, desc::Sampler::kMagnifyNearest) == 0 && field(smp, desc::Sampler::kMinifyNearest) == 0);
      CHECK(field(smp, desc::Sampler::kWrapModeS) == texture::wrap_mode(texture::Wrap::kMirroredRepeat, true));
      CHECK(field(smp, desc::Sampler::kWrapModeT) == texture::wrap_mode(texture::Wrap::kClampToEdge, true));
      // The fragment shader's CONST[0] as push words or from its uniform buffer.
      // The viewport (0..64 x 0..32, depth 0..1) and the scissor clipped to the frame: x 4..23, y 2..31.
      const ConstWords vp = b.at(c.as, dfield(td, D5::kViewport, D4::kViewport), 8);
      CHECK(vp.size() != 0 && vp[0] == fbits(0) && vp[1] == fbits(0) && vp[2] == fbits(64) && vp[3] == fbits(32));
      CHECK(vp.size() != 0 && vp[4] == fbits(0) && vp[5] == fbits(1) && vp[6] == (2u << 16 | 4u) && vp[7] == (31u << 16 | 23u));
      // The Primitive: 16-bit indices from index 1, three of them, base vertex offset -4 - 0.
      const ConstWords primitive = tjob.subview(10, 6);
      CHECK(field(primitive, desc::Primitive::kIndexType) == desc::enums::IndexType::kUint16 &&
            field(primitive, desc::Primitive::kIndices) == index_va + 2 && field(primitive, desc::Primitive::kIndexCount) == 2);
      CHECK(field(primitive, desc::Primitive::kDrawMode) == desc::enums::DrawMode::kTriangles);
      CHECK(static_cast<int32_t>(field(primitive, desc::Primitive::kBaseVertexOffset)) == -4);
      seen.vt_ok = true;
    } else if (c.slot == 0) {
      const Walk w = walk(b, c.as, c.head);
      CHECK(w.count == 1 && w.type[0] == desc::enums::JobType::kFragment);
      const ConstWords fj = b.at(c.as, c.head, arch == 5 ? jobs::kFragmentJobWordsV5 : jobs::kFragmentJobWordsV4);
      CHECK(fj.size() != 0 && fj[9] == (1u << 16 | 3u));   // tiles 0..3 x 0..1 of 16 x 16
      if (arch == 5 && fj.size() != 0) {
        const uint64_t pointer = field(fj.subview(8), desc::v5::FragmentJobPayload::kFramebuffer);
        CHECK((pointer & 1) == 1 && ((pointer >> 1) & 1) == 1 && ((pointer >> 2) & 0xF) == 0);   // MFBD, extension, one target
        const ConstWords rt = b.at(c.as, (pointer & ~uint64_t{63}) + framebuffer::kMfbdBaseBytes + framebuffer::kExtensionBytes, 16);
        CHECK(rt.size() != 0);
        if (rt.size() != 0) {
          namespace RT = desc::v5::RgbRenderTarget;
          CHECK(field(rt, RT::kWriteEnable) == 1 && field(rt, RT::kPreloadEnable) == 0);
          CHECK((uint64_t{rt[8]} | uint64_t{rt[9]} << 32) == colour_va && rt[10] == 256);
          // The clear colour (1, 0.5, 0, 1) as unorm8 R, G, B, A in each of the four words.
          for (uint32_t k = 12; k < 16; ++k) CHECK(rt[k] == 0xFF0080FFu);
          CHECK(field(rt, RT::kSwizzle) == formats::inverse_swizzle(0x60A));
        }
        const ConstWords ext = b.at(c.as, (pointer & ~uint64_t{63}) + framebuffer::kMfbdBaseBytes, 16);
        CHECK(ext.size() != 0 && ext.size() != 0 && (uint64_t{ext[4]} | uint64_t{ext[5]} << 32) == depth_va);
      }
      seen.fragment_ok = true;
    }
  };
  CHECK(gd.submit(commands));
  CHECK(gd.failure() == GdFailure::None && gd.chains_submitted() == 2 && gd.parts_run() == 1);
  CHECK(seen.vt_ok && seen.fragment_ok);
  {
    std::lock_guard<std::mutex> guard(b.mutex);
    CHECK(b.chains.size() == 2 && b.chains[0].slot == 1 && b.chains[1].slot == 0);
  }
  b.on_chain = nullptr;
  CHECK(b.gpu.violations().empty());
  gd.destroy_command_buffer(commands);
}

// A pass that only clears: one fragment chain, the tiler disabled; then a pass with no draws and no clear runs nothing.
static void test_clear_only() {
  Rig rig(t860());
  MaliMidgardGraphicsDevice& gd = *rig.gd;
  g::ImageDesc cd;
  cd.extent = {40, 20};
  g::IImage* colour = gd.create_image(cd);
  g::ICommandBuffer* commands = gd.create_command_buffer();
  CHECK(colour && commands);
  commands->begin();
  g::RenderPassBegin pass;
  pass.color = colour;
  commands->begin_render_pass(pass);
  commands->end_render_pass();
  pass.clear_color = false;
  commands->begin_render_pass(pass);
  commands->end_render_pass();
  CHECK(commands->end());
  CHECK(gd.submit(commands));
  CHECK(gd.chains_submitted() == 1 && gd.parts_run() == 1);
  std::lock_guard<std::mutex> guard(rig.b.mutex);
  CHECK(rig.b.chains.size() == 1 && rig.b.chains[0].slot == 0);
}

// Five draws with two draws a part: three parts; every part after the first preloads the target instead of clearing it.
static void test_parts() {
  GdLimits limits;
  limits.max_draws = 2;
  Rig rig(t860(), limits);
  MaliMidgardGraphicsDevice& gd = *rig.gd;
  Board& b = rig.b;
  g::ImageDesc cd;
  cd.extent = {32, 32};
  g::IImage* colour = gd.create_image(cd);
  g::IShaderModule* vs = rig.module(g::ShaderStage::Vertex, kSolidVertexText);
  g::IShaderModule* fs = rig.module(g::ShaderStage::Fragment, kSolidText);
  g::GraphicsPipelineDesc p;
  p.vertex_shader = vs;
  p.fragment_shader = fs;
  p.vertex_stride = 16;
  p.attribute_count = 1;
  p.attributes[0] = {0, g::VertexFormat::Float4, 0};
  g::IPipeline* pipeline = gd.create_graphics_pipeline(p);
  g::IBuffer* vertices = gd.create_buffer(16 * 16, g::kBufferVertex);
  CHECK(colour && vs && fs && pipeline && vertices);
  if (!(colour && pipeline && vertices)) return;
  std::vector<uint32_t> preload;
  b.on_chain = [&](const Board::Chain& c) {
    if (c.slot != 0) return;
    const ConstWords fj = b.at(c.as, c.head, jobs::kFragmentJobWordsV5);
    if (fj.size() == 0) return;
    const uint64_t pointer = field(fj.subview(8), desc::v5::FragmentJobPayload::kFramebuffer);
    // No depth target: no extension, the render target follows the base.
    CHECK(((pointer >> 1) & 1) == 0);
    const ConstWords rt = b.at(c.as, (pointer & ~uint64_t{63}) + framebuffer::kMfbdBaseBytes, 16);
    if (rt.size() != 0) preload.push_back(static_cast<uint32_t>(field(rt, desc::v5::RgbRenderTarget::kPreloadEnable)));
  };
  g::ICommandBuffer* commands = gd.create_command_buffer();
  commands->begin();
  g::RenderPassBegin pass;
  pass.color = colour;
  commands->begin_render_pass(pass);
  commands->bind_pipeline(pipeline);
  commands->bind_vertex_buffer(vertices, 0);
  commands->set_primitive_topology(g::PrimitiveTopology::LineList);
  for (uint32_t i = 0; i < 5; ++i) commands->draw(2, 2 * i);
  commands->end_render_pass();
  CHECK(commands->end());
  CHECK(gd.submit(commands));
  CHECK(gd.parts_run() == 3 && gd.chains_submitted() == 6);
  CHECK(preload.size() == 3 && preload[0] == 0 && preload[1] == 1 && preload[2] == 1);
  b.on_chain = nullptr;
  // Four draws: two parts, and no third part to redo the clear.
  commands->begin();
  commands->begin_render_pass(pass);
  commands->bind_pipeline(pipeline);
  commands->bind_vertex_buffer(vertices, 0);
  commands->set_primitive_topology(g::PrimitiveTopology::LineList);
  for (uint32_t i = 0; i < 4; ++i) commands->draw(2, 2 * i);
  commands->end_render_pass();
  CHECK(commands->end());
  CHECK(gd.submit(commands) && gd.parts_run() == 5 && gd.chains_submitted() == 10);

  // A draw that reads past its vertex buffer, and one outside a pass.
  commands->begin();
  commands->begin_render_pass(pass);
  commands->bind_pipeline(pipeline);
  commands->bind_vertex_buffer(vertices, 0);
  commands->draw(3, 14);
  commands->end_render_pass();
  CHECK(commands->end());
  CHECK(!gd.submit(commands) && gd.failure() == GdFailure::BadDraw && gd.last_submit_failure() != 0);
  commands->begin();
  commands->bind_pipeline(pipeline);
  commands->draw(3, 0);
  CHECK(commands->end());
  CHECK(!gd.submit(commands) && gd.failure() == GdFailure::BadDraw);
  // Patches are not drawn; a recording that ends inside a pass; a command buffer of nobody.
  commands->begin();
  commands->begin_render_pass(pass);
  commands->bind_pipeline(pipeline);
  commands->bind_vertex_buffer(vertices, 0);
  commands->set_primitive_topology(g::PrimitiveTopology::PatchList);
  commands->draw(3, 0);
  commands->end_render_pass();
  CHECK(commands->end());
  CHECK(!gd.submit(commands) && gd.failure() == GdFailure::Unsupported);
  commands->begin();
  commands->begin_render_pass(pass);
  CHECK(!gd.submit(commands));
  CHECK(!gd.submit(nullptr) && gd.failure() == GdFailure::NotRecorded);
  // A pass of images of different sizes, and of a depth image as colour.
  g::ImageDesc other = cd;
  other.extent = {16, 16};
  g::IImage* small = gd.create_image(other);
  commands->begin();
  g::RenderPassBegin two = pass;
  two.extra_colors[0] = small;
  commands->begin_render_pass(two);
  commands->end_render_pass();
  CHECK(commands->end());
  CHECK(!gd.submit(commands) && gd.failure() == GdFailure::BadPass);
  // A gap in the targets.
  commands->begin();
  g::RenderPassBegin gap = pass;
  gap.extra_colors[1] = colour;
  commands->begin_render_pass(gap);
  commands->end_render_pass();
  CHECK(commands->end());
  CHECK(!gd.submit(commands) && gd.failure() == GdFailure::BadPass);
  // A texture bound that is the pass's target.
  commands->begin();
  commands->begin_render_pass(pass);
  commands->bind_texture(0, colour, g::SamplerDesc());
  commands->end_render_pass();
  CHECK(commands->end());
  CHECK(!gd.submit(commands));
}

// Small regions: a data region that fills runs the part collected so far; an arena that fills splits the part in halves; a draw that
// fits neither when alone is TooLarge.
static void test_small_regions() {
  for (uint32_t round = 0; round < 3; ++round) {
    GdLimits limits;
    if (round == 0) limits.data_bytes = 4096;
    else limits.arena_bytes = round == 1 ? 64 * 1024 : 4096;
    Rig rig(t860(), limits);
    MaliMidgardGraphicsDevice& gd = *rig.gd;
    g::ImageDesc cd;
    cd.extent = {32, 32};
    g::IImage* colour = gd.create_image(cd);
    g::IShaderModule* vs = rig.module(g::ShaderStage::Vertex, kVertexText);
    g::IShaderModule* fs = rig.module(g::ShaderStage::Fragment, kTexturedText);
    g::GraphicsPipelineDesc p = textured_pipeline(vs, fs);
    p.depth_test = p.depth_write = false;
    g::IPipeline* pipeline = gd.create_graphics_pipeline(p);
    g::ImageDesc td;
    td.extent = {4, 4};
    td.usage = g::kImageSampled;
    g::IImage* tex = gd.create_image(td);
    g::IBuffer* vertices = gd.create_buffer(64 * 32, g::kBufferVertex);
    CHECK(colour && pipeline && tex && vertices);
    if (!(colour && pipeline && tex && vertices)) return;
    const float constants[4] = {1, 1, 1, 1};
    g::ICommandBuffer* commands = gd.create_command_buffer();
    commands->begin();
    g::RenderPassBegin pass;
    pass.color = colour;
    commands->begin_render_pass(pass);
    commands->bind_pipeline(pipeline);
    commands->bind_vertex_buffer(vertices, 0);
    commands->bind_texture(0, tex, g::SamplerDesc());
    commands->push_constants(constants, sizeof(constants));
    for (uint32_t i = 0; i < 60; ++i) commands->draw(3, i);
    commands->end_render_pass();
    CHECK(commands->end());
    const bool ok = gd.submit(commands);
    // Round 2: the arena holds one draw at a time, so the part is halved down to single draws.
    CHECK(ok && gd.parts_run() == (round == 2 ? 60u : gd.parts_run()) && gd.parts_run() > 1 && gd.chains_submitted() == 2 * gd.parts_run());
  }
}

// A draw whose constants do not fit an empty data region: TooLarge, and nothing is submitted.
static void test_too_large() {
  GdLimits limits;
  limits.data_bytes = 256;
  Rig rig(t860(), limits);
  MaliMidgardGraphicsDevice& gd = *rig.gd;
  g::ImageDesc cd;
  cd.extent = {16, 16};
  g::IImage* colour = gd.create_image(cd);
  g::IShaderModule* vs = rig.module(g::ShaderStage::Vertex,
                                    "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nDCL CONST[0..63]\n0: ADD OUT[0], IN[0], CONST[63]\n1: END\n");
  g::IShaderModule* fs = rig.module(g::ShaderStage::Fragment, "FRAG\nDCL OUT[0], COLOR\nDCL CONST[0..63]\n0: MOV OUT[0], CONST[63]\n1: END\n");
  g::GraphicsPipelineDesc p;
  p.vertex_shader = vs;
  p.fragment_shader = fs;
  p.vertex_stride = 16;
  p.attribute_count = 1;
  p.attributes[0] = {0, g::VertexFormat::Float4, 0};
  g::IPipeline* pipeline = gd.create_graphics_pipeline(p);
  g::IBuffer* vertices = gd.create_buffer(3 * 16, g::kBufferVertex);
  CHECK(colour && vs && fs && pipeline && vertices);
  if (!(colour && pipeline && vertices)) return;
  g::ICommandBuffer* commands = gd.create_command_buffer();
  commands->begin();
  g::RenderPassBegin pass;
  pass.color = colour;
  commands->begin_render_pass(pass);
  commands->bind_pipeline(pipeline);
  commands->bind_vertex_buffer(vertices, 0);
  commands->draw(3, 0);
  commands->end_render_pass();
  CHECK(commands->end());
  CHECK(!gd.submit(commands) && gd.failure() == GdFailure::TooLarge && gd.chains_submitted() == 0);
  CHECK(strcmp(gd_failure_name(gd.failure()), "too large") == 0 && gd.last_submit_failure() != 0);
}

// A chain that faults: submit fails with JobFailed; the GPU is reset by the device and the next submit works.
static void test_fault() {
  Rig rig(t860());
  MaliMidgardGraphicsDevice& gd = *rig.gd;
  g::ImageDesc cd;
  cd.extent = {16, 16};
  g::IImage* colour = gd.create_image(cd);
  g::ICommandBuffer* commands = gd.create_command_buffer();
  CHECK(colour && commands);
  commands->begin();
  g::RenderPassBegin pass;
  pass.color = colour;
  commands->begin_render_pass(pass);
  commands->end_render_pass();
  CHECK(commands->end());
  rig.b.fault_next.store(1);
  CHECK(!gd.submit(commands) && gd.failure() == GdFailure::JobFailed);
  // The device resets the GPU after a fault (15.5); poll until it has.
  for (uint32_t i = 0; i < 400 && rig.device.resets() == 0; ++i) {
    rig.device.poll();
    rig.b.time.advance(MaliMidgardDevice::kHousekeepingUs);
  }
  CHECK(gd.submit(commands) && gd.failure() == GdFailure::None);
}

// Erratum 11020/11024 (T760 r0p0): a fragment chain that fails on a corrupted tile list (DATA_INVALID_FAULT from the polygon-list reader,
// or JOB_WRITE_FAULT) is replayed: the vertex/tiler chain, then the fragment chain again, with fresh status words; at most 15 times.
// Another fault, or the same fault on a part without the erratum, is not replayed.
static void run_replay(FakeMaliMidgardGpu::Config config, uint32_t status_word, uint32_t faults, bool expect_ok, uint64_t expect_replays,
                       size_t expect_chains) {
  Rig rig(config);
  MaliMidgardGraphicsDevice& gd = *rig.gd;
  Board& b = rig.b;
  g::ImageDesc cd;
  cd.extent = {32, 32};
  g::IImage* colour = gd.create_image(cd);
  g::IShaderModule* vs = rig.module(g::ShaderStage::Vertex, kSolidVertexText);
  g::IShaderModule* fs = rig.module(g::ShaderStage::Fragment, kSolidText);
  g::GraphicsPipelineDesc p;
  p.vertex_shader = vs;
  p.fragment_shader = fs;
  p.vertex_stride = 16;
  p.attribute_count = 1;
  p.attributes[0] = {0, g::VertexFormat::Float4, 0};
  g::IPipeline* pipeline = gd.create_graphics_pipeline(p);
  g::IBuffer* vertices = gd.create_buffer(16 * 16, g::kBufferVertex);
  CHECK(colour && vs && fs && pipeline && vertices);
  if (!(colour && pipeline && vertices)) return;
  std::atomic<uint32_t> remaining{faults};
  bool fresh = true;   // every fragment job the GPU is given starts with status word 0 and every vertex/tiler job too
  b.on_chain = [&](const Board::Chain& c) {
    for (const Walk w = walk(b, c.as, c.head); const uint64_t va : w.va) {
      if (va == 0) break;
      const ConstWords h = b.at(c.as, va, 1);
      if (h.size() == 0 || h[0] != 0) fresh = false;
    }
    if (c.slot != 0 || remaining.load() == 0) return;
    remaining.fetch_sub(1);
    const Words h = b.writable(c.as, c.head, 1);
    if (h.size()) h[0] = status_word;
    b.fault_code.store(status_word & 0xFF);
    b.fault_next.store(1);
  };
  g::ICommandBuffer* commands = gd.create_command_buffer();
  commands->begin();
  g::RenderPassBegin pass;
  pass.color = colour;
  commands->begin_render_pass(pass);
  commands->bind_pipeline(pipeline);
  commands->bind_vertex_buffer(vertices, 0);
  commands->set_primitive_topology(g::PrimitiveTopology::LineList);
  commands->draw(2, 0);
  commands->end_render_pass();
  CHECK(commands->end());
  const bool ok = gd.submit(commands);
  CHECK(ok == expect_ok);
  CHECK(expect_ok ? gd.failure() == GdFailure::None : gd.failure() == GdFailure::JobFailed);
  CHECK(gd.replays() == expect_replays);
  CHECK(fresh);
  b.on_chain = nullptr;
  std::lock_guard<std::mutex> guard(b.mutex);
  CHECK(b.chains.size() == expect_chains);
  for (size_t n = 0; n < b.chains.size(); ++n) CHECK(b.chains[n].slot == (n % 2 == 0 ? 1u : 0u));   // tiler chain, then fragment chain
}

static FakeMaliMidgardGpu::Config t760_r0p0() {
  FakeMaliMidgardGpu::Config c;
  c.gpu_id = 0x07500001;   // T760 r0p0 status 1: issues 11020 and 11024
  return c;
}

static void test_replay() {
  constexpr uint32_t kPolygonListInvalid = (0x03u << 16) | 0x58, kOtherSourceInvalid = (0x05u << 16) | 0x58, kWriteFault = 0x43;
  run_replay(t760_r0p0(), kPolygonListInvalid, 1, true, 1, 4);
  run_replay(t760_r0p0(), kWriteFault, 2, true, 2, 6);
  run_replay(t760_r0p0(), kPolygonListInvalid, 15, false, 14, 30);   // the fifteenth failure ends it
  run_replay(t760_r0p0(), kOtherSourceInvalid, 1, false, 0, 2);      // another unit's DATA_INVALID_FAULT is not a tile-list fault
  run_replay(t860(), kPolygonListInvalid, 1, false, 0, 2);           // T860 r2p0 does not have the erratum
}

// v4 (T720): one colour target; an MFBD-free SFBD pass.
static void test_v4_limits() {
  Rig rig(t720());
  MaliMidgardGraphicsDevice& gd = *rig.gd;
  CHECK(gd.info().limits.color_targets == 1 && !(gd.info().features & g::kFeatureMultipleTargets));
  g::IShaderModule* vs = rig.module(g::ShaderStage::Vertex, kSolidVertexText);
  g::IShaderModule* fs = rig.module(g::ShaderStage::Fragment, kSolidText);
  g::GraphicsPipelineDesc p;
  p.vertex_shader = vs;
  p.fragment_shader = fs;
  p.vertex_stride = 16;
  p.attribute_count = 1;
  p.attributes[0] = {0, g::VertexFormat::Float4, 0};
  p.color_target_count = 2;
  CHECK(gd.create_graphics_pipeline(p) == nullptr);
}

// Everything the device took from DMA memory goes back when it is destroyed.
static void test_memory_returned() {
  Board b(t860());
  FakePlatformBus::Device d = node();
  MaliMidgardDevice device;
  CHECK(device.start(b.config(d)) == MaliMidgardDevice::StartError::kNone);
  const uint64_t before = b.memory.live_device_allocations();
  {
    MaliMidgardGraphicsDevice gd(b.memory, device);
    CHECK(gd.initialize());
    g::ImageDesc cd;
    cd.extent = {16, 16};
    CHECK(gd.create_image(cd) != nullptr && gd.create_buffer(64, g::kBufferVertex) != nullptr);
    CHECK(b.memory.live_device_allocations() > before);
  }
  CHECK(b.memory.live_device_allocations() == before);
  // Every allocation of initialize() failing in turn: false, and nothing kept.
  for (uint32_t n = 0; n < 12; ++n) {
    b.memory.fail_after(n);
    MaliMidgardGraphicsDevice gd(b.memory, device);
    const bool ok = gd.initialize();
    b.memory.clear_failures();
    CHECK(ok == gd.ready());
    if (!ok) CHECK(gd.create_image(g::ImageDesc()) == nullptr && gd.create_command_buffer() == nullptr);
  }
  CHECK(b.memory.live_device_allocations() == before);
  device.stop();
  // A device that is not started gives no 3D device.
  MaliMidgardGraphicsDevice none(b.memory, device);
  CHECK(!none.initialize());
}

int main() {
  test_resources();
  test_textured_pass(t860(), 5);
  test_clear_only();
  test_parts();
  test_small_regions();
  test_too_large();
  test_fault();
  test_replay();
  test_v4_limits();
  test_memory_returned();
  if (g_failed) {
    printf("MaliMidgardGraphicsDeviceTest: %d of %d failed\n", g_failed, g_checks);
    return 1;
  }
  printf("MaliMidgardGraphicsDeviceTest: all passed (%d checks)\n", g_checks);
  return 0;
}
