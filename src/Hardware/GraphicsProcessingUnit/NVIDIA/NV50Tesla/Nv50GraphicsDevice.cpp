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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV50Tesla/Nv50GraphicsDevice.hpp"

#if defined(NV50_GRAPHICS_DEVICE)
#include "Emulation/SoftFloat.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoObjects.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV50Tesla/Nv50Tiling.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaNv50Backend.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaNv50Program.hpp"

namespace hardware::nv_nv50 {

namespace d3 = mthd_d3;
namespace g = graphics;
namespace sf = emulation::softfloat;
namespace mf = nv_memfifo;
namespace tw = nv_isa::target;
using S = Nv50GfxStatus;

namespace {

constexpr uint64_t kPage = 4096;
constexpr uint64_t kBigPage = 65536;
constexpr uint32_t kFenceCommandOffset = 256;   // the fence's own command words in the misc area, after the report
constexpr uint32_t kFenceCommandWords = 32;
constexpr uint32_t kUniformSlot = kNv50CbSlotVp;   // c[1] of both stages (the backend's constant buffer, NvIsaIr kTgsiConstantBuffer)
constexpr uint32_t kConstantIndex = 1;
constexpr uint32_t kFragmentStage = 2;             // BIND_TIC / BIND_TSC stage of the fragment program
constexpr uint8_t kKindColor = 0x70, kKindZ32 = 0x40, kKindPitch = 0x00;   // 9.5: BLOCKLINEAR, Z32 MS1, PITCH

template <typename T, typename Base>
T* owned(const Hive<T>& hive, const Base* object) {
  if (object == nullptr) return nullptr;
  ObjectCursor cursor;
  for (bool more = hive.first(&cursor); more; more = hive.next(&cursor)) {
    T* element = hive.element(cursor);
    if (static_cast<const Base*>(element) == object) return element;
  }
  return nullptr;
}

// ---- Float bit patterns (the interface hands floats; nothing here computes with FP registers: the AArch64 kernel has none) ----
uint32_t bits_of(const float& value) { return __builtin_bit_cast(uint32_t, value); }
uint32_t f_add(uint32_t a, uint32_t b) {
  sf::Env env;
  return static_cast<uint32_t>(sf::add(sf::Format::F32, a, b, env));
}
uint32_t f_sub(uint32_t a, uint32_t b) {
  sf::Env env;
  return static_cast<uint32_t>(sf::sub(sf::Format::F32, a, b, env));
}
uint32_t f_mul(uint32_t a, uint32_t b) {
  sf::Env env;
  return static_cast<uint32_t>(sf::mul(sf::Format::F32, a, b, env));
}
constexpr uint32_t kHalf = 0x3f000000u;
// A float as an integer clamped to [lo, hi], rounded down or up (NaN: lo).
int64_t f_to_int(uint32_t value, sf::Rounding mode, int64_t lo, int64_t hi) {
  sf::Env env;
  if (sf::is_nan(sf::Format::F32, value)) [[unlikely]] return lo;
  const int64_t v = static_cast<int64_t>(sf::to_integer_saturating(sf::Format::F32, value, mode, 32, false, 0, env) & 0xffffffffu);
  const int64_t signed_v = static_cast<int32_t>(static_cast<uint32_t>(v));
  return signed_v < lo ? lo : signed_v > hi ? hi : signed_v;
}
// A float in fixed point with `fbits` fraction bits, signed, clamped.
int64_t f_to_fixed(uint32_t value, uint32_t fbits, int64_t lo, int64_t hi) {
  sf::Env env;
  if (sf::is_nan(sf::Format::F32, value)) [[unlikely]] return 0;
  const uint32_t raw = static_cast<uint32_t>(sf::to_integer_saturating(sf::Format::F32, value, sf::Rounding::NearestEven, 32, false, fbits, env));
  const int64_t v = static_cast<int32_t>(raw);
  return v < lo ? lo : v > hi ? hi : v;
}

// ---- Interface values to method values ----

// 11.5 / Formats companion: the blend factors in the interface's order (the dual-source ones last, refused here).
[[nodiscard]] bool blend_factor(g::BlendFactor f, uint32_t* out) {
  static constexpr uint32_t kFactors[] = {
      fmt::BLEND_FACTOR_ZERO,           fmt::BLEND_FACTOR_ONE,           fmt::BLEND_FACTOR_SRC_COLOR,
      fmt::BLEND_FACTOR_ONE_MINUS_SRC_COLOR, fmt::BLEND_FACTOR_SRC_ALPHA, fmt::BLEND_FACTOR_ONE_MINUS_SRC_ALPHA,
      fmt::BLEND_FACTOR_DST_COLOR,      fmt::BLEND_FACTOR_ONE_MINUS_DST_COLOR, fmt::BLEND_FACTOR_DST_ALPHA,
      fmt::BLEND_FACTOR_ONE_MINUS_DST_ALPHA, fmt::BLEND_FACTOR_SRC_ALPHA_SATURATE, fmt::BLEND_FACTOR_CONSTANT_COLOR,
      fmt::BLEND_FACTOR_ONE_MINUS_CONSTANT_COLOR, fmt::BLEND_FACTOR_CONSTANT_ALPHA, fmt::BLEND_FACTOR_ONE_MINUS_CONSTANT_ALPHA};
  const uint32_t index = static_cast<uint32_t>(f);
  if (index >= sizeof(kFactors) / sizeof(kFactors[0])) [[unlikely]] return false;
  *out = kFactors[index];
  return true;
}
// BLEND_EQUATION values (the GL enums the method takes): FUNC_ADD, FUNC_SUBTRACT, FUNC_REVERSE_SUBTRACT, MIN, MAX.
uint32_t blend_equation(g::BlendOp op) {
  static constexpr uint32_t kOps[] = {0x8006, 0x800a, 0x800b, 0x8007, 0x8008};
  const uint32_t index = static_cast<uint32_t>(op);
  return index < 5 ? kOps[index] : 0x8006;
}
// DEPTH_TEST_FUNC: NEVER 0x200 .. ALWAYS 0x207 in the interface's order (Methods companion).
constexpr uint32_t depth_func(g::CompareOp op) { return 0x200u | (static_cast<uint32_t>(op) & 7u); }

// VERTEX_ARRAY_ATTRIB FORMAT for one to four 32-bit components (Methods companion).
[[nodiscard]] bool attrib_format(g::VertexFormat f, uint32_t* out) {
  switch (f) {
    case g::VertexFormat::Float1: *out = d3::VERTEX_ARRAY_ATTRIB_FORMAT_V32; return true;
    case g::VertexFormat::Float2: *out = d3::VERTEX_ARRAY_ATTRIB_FORMAT_V32_32; return true;
    case g::VertexFormat::Float3: *out = d3::VERTEX_ARRAY_ATTRIB_FORMAT_V32_32_32; return true;
    case g::VertexFormat::Float4: *out = d3::VERTEX_ARRAY_ATTRIB_FORMAT_V32_32_32_32; return true;
    default: return false;
  }
}

// VERTEX_BEGIN_GL PRIMITIVE of a topology the device offers.
[[nodiscard]] bool primitive(g::PrimitiveTopology t, uint32_t* out) {
  switch (t) {
    case g::PrimitiveTopology::TriangleList: *out = 4; return true;   // TRIANGLES
    case g::PrimitiveTopology::LineList: *out = 1; return true;       // LINES
    case g::PrimitiveTopology::PointList: *out = 0; return true;      // POINTS
    default: return false;
  }
}

uint32_t wrap_mode(g::AddressMode m) {
  switch (m) {
    case g::AddressMode::Repeat: return fmt::TSC_WRAP_WRAP;
    case g::AddressMode::ClampToEdge: return fmt::TSC_WRAP_CLAMP_TO_EDGE;
    case g::AddressMode::MirrorRepeat: return fmt::TSC_WRAP_MIRROR;
    case g::AddressMode::ClampToBorder: return fmt::TSC_WRAP_BORDER;
    case g::AddressMode::MirrorOnce: return fmt::TSC_WRAP_MIRROR_ONCE_CLAMP_TO_EDGE;
  }
  return fmt::TSC_WRAP_WRAP;
}

constexpr bool colour_format(g::Format f) { return f == g::Format::B8G8R8A8Unorm || f == g::Format::R8G8B8A8Unorm; }
constexpr uint32_t surface_format(g::Format f) {
  return f == g::Format::B8G8R8A8Unorm ? fmt::SURFACE_FORMAT_BGRA8_UNORM : fmt::SURFACE_FORMAT_RGBA8_UNORM;
}

// The interface's 0xAARRGGBB pixel and the image's bytes: B8G8R8A8 keeps them as they are (memory B, G, R, A is the little-endian word
// 0xAARRGGBB), R8G8B8A8 swaps red and blue.
constexpr uint32_t swap_red_blue(uint32_t p) { return (p & 0xff00ff00u) | ((p >> 16) & 0xffu) | ((p & 0xffu) << 16); }

// The one place memory is seen as 32-bit words: the IB ring, the pushbuffers and the code buffer are DMA blocks (page aligned; programs
// are placed 0x40-aligned, the fence words at +256) that outlive every view made of them; the GPU reads them as little-endian words, as
// every CPU this kernel runs on stores them.
ArrayView<uint32_t> word_view(ByteView bytes) { return ArrayView<uint32_t>(reinterpret_cast<uint32_t*>(bytes.data()), bytes.size() / 4); }

uint32_t load32(ConstByteView bytes, uint64_t at) {
  return uint32_t{bytes[at]} | uint32_t{bytes[at + 1]} << 8 | uint32_t{bytes[at + 2]} << 16 | uint32_t{bytes[at + 3]} << 24;
}
void store32(ByteView bytes, uint64_t at, uint32_t value) {
  for (uint32_t k = 0; k < 4; ++k) bytes[at + k] = static_cast<uint8_t>(value >> (8 * k));
}

}  // namespace

const char* nv50_gd_failure_name(Nv50GdFailure failure) {
  static constexpr const char* kNames[] = {"none",          "not ready",      "not recorded",  "bad pass",    "bad draw",
                                           "state refused", "texture refused", "out of memory", "gpu failed", "unsupported"};
  const uint32_t index = static_cast<uint32_t>(failure);
  return index < sizeof(kNames) / sizeof(kNames[0]) ? kNames[index] : "?";
}

void Nv50GdBuffer::unmap_range(uint64_t offset, uint64_t size, bool others_unused) {
  (void)others_unused;
  ByteView range;
  if (memory_.dma.view().try_subview(offset, size, &range)) driver::dma_clean(range);
  else memory_.dma.clean();
}

bool Nv50GdImage::read_pixels(ArrayView<uint32_t> out) { return device_.transfer_pixels(*this, out, ArrayView<const uint32_t>()); }
bool Nv50GdImage::write_pixels(ArrayView<const uint32_t> pixels) { return device_.transfer_pixels(*this, ArrayView<uint32_t>(), pixels); }

// ---- Set-up ----

Nv50GraphicsDevice::Nv50GraphicsDevice(allocators::IAllocator& allocator, Nv50Device& device, driver::ITimeSource& time, const Nv50GdConfig& config)
    : allocator_(allocator), device_(device), time_(time), config_(config), constant_words_(allocator), buffers_(allocator), images_(allocator), modules_(allocator),
      pipelines_(allocator), recorders_(allocator) {}

bool Nv50GraphicsDevice::init_fail(const char* step) {
  status_ = step;
  shutdown();
  status_ = step;
  return false;
}

bool Nv50GraphicsDevice::map_sysmem(uint64_t bytes, Nv50GdSysmem& out) {
  if (bytes == 0 || bytes > (uint64_t{1} << 36)) [[unlikely]] return false;
  const uint64_t rounded = (bytes + kPage - 1) & ~(kPage - 1);
  if (!out.dma.allocate(allocator_, rounded, kPage, driver::DmaZone::Anywhere)) [[unlikely]] return false;
  // The bus address must fit the 40 bits of a PTE (9.2).
  if (out.dma.bus() >= (uint64_t{1} << 40) - rounded) [[unlikely]] {
    out.dma.release();
    return false;
  }
  const Optional<uint64_t> va = va_.allocate(rounded, kBigPage);
  if (!va.has_value()) [[unlikely]] {
    out.dma.release();
    return false;
  }
  mf::NvMemFifoMapRequest request;
  request.va = va.value();
  request.bytes = rounded;
  request.aperture = mf::NvMemFifoAperture::SystemCoherent;
  request.physical = out.dma.bus();
  request.page_shift = 12;
  if (device_.map(channel_, request) != Nv50FifoStatus::Ok) [[unlikely]] {
    (void)va_.release(va.value());
    out.dma.release();
    return false;
  }
  out.va = va.value();
  out.bytes = rounded;
  return true;
}

void Nv50GraphicsDevice::unmap_sysmem(Nv50GdSysmem& memory) {
  if (memory.va != 0 && channel_open_) {
    (void)device_.unmap(channel_, memory.va, memory.bytes);
    (void)va_.release(memory.va);
  }
  memory.va = memory.bytes = 0;
  memory.dma.release();
}

bool Nv50GraphicsDevice::map_vram(uint64_t bytes, uint8_t kind, Nv50GdVram& out) {
  if (bytes == 0 || bytes > (uint64_t{1} << 36)) [[unlikely]] return false;
  const uint64_t rounded = (bytes + kBigPage - 1) & ~(kBigPage - 1);
  const Optional<uint64_t> offset = vram_.allocate(rounded, kBigPage);
  if (!offset.has_value()) [[unlikely]] return false;
  const Optional<uint64_t> va = big_va_.allocate(rounded, kBigPage);
  if (!va.has_value()) [[unlikely]] {
    (void)vram_.release(offset.value());
    return false;
  }
  mf::NvMemFifoMapRequest request;
  request.va = va.value();
  request.bytes = rounded;
  request.aperture = mf::NvMemFifoAperture::Vram;
  request.physical = offset.value();
  request.page_shift = 16;
  request.kind = kind;
  if (device_.map(channel_, request) != Nv50FifoStatus::Ok) [[unlikely]] {
    (void)big_va_.release(va.value());
    (void)vram_.release(offset.value());
    return false;
  }
  out.offset = offset.value();
  out.bytes = rounded;
  out.va = va.value();
  return true;
}

void Nv50GraphicsDevice::unmap_vram(Nv50GdVram& memory) {
  if (memory.va != 0 && channel_open_) {
    (void)device_.unmap(channel_, memory.va, memory.bytes);
    (void)big_va_.release(memory.va);
    (void)vram_.release(memory.offset);
  }
  memory = Nv50GdVram{};
}

bool Nv50GraphicsDevice::initialize() {
  if (ready_ || channel_open_) [[unlikely]] return false;
  failure_ = Nv50GdFailure::None;
  lost_ = false;
  if (!device_.running() || device_.suspended()) [[unlikely]] return init_fail("the device does not run");
  const Nv50Chip& chip = device_.chip();
  classes_ = nv50_gfx_classes(chip);
  if (classes_.three_d == 0 || !nv_isa::generation_for_chipset(chip.chipset, &generation_)) [[unlikely]]
    return init_fail("no 3D class or shader generation for the chip");
  if (config_.push_words < 1024 || config_.push_words > (1u << 22) || config_.ib_entries < 8 || config_.ib_entries > (1u << 16) ||
      (config_.ib_entries & (config_.ib_entries - 1)) != 0 || config_.wait_us == 0) [[unlikely]]
    return init_fail("configuration out of range");

  // VRAM for images: the owner's range, or the first heap below the instance heap (which sits at its top).
  const mf::NvMemFifoVram& vram = device_.fb().vram;
  const uint64_t heap_start = vram.heap_count != 0 ? vram.heaps[0].start : 0;
  const uint64_t instance = device_.instmem() != nullptr ? device_.instmem()->config().heap_address : 0;
  uint64_t start = config_.vram_start, bytes = config_.vram_bytes;
  if (bytes == 0) {
    start = (heap_start + kBigPage - 1) & ~(kBigPage - 1);
    bytes = instance > start ? instance - start : 0;
  }
  if (bytes < kBigPage || (start & (kBigPage - 1)) != 0 || start > vram.size || bytes > vram.size - start ||
      (instance < start + bytes && start < instance + (device_.instmem() ? device_.instmem()->config().heap_bytes : 0))) [[unlikely]]
    return init_fail("no VRAM range for images");
  if (!vram_.reset(start, bytes & ~(kBigPage - 1)) || !va_.reset(kNv50GdVaBase, kNv50GdVaBytes / 2) || !big_va_.reset(kNv50GdBigVaBase, kNv50GdVaBytes / 2) ||
      !vp_code_.reset(0, kNv50CodeSegmentBytes) || !fp_code_.reset(0, kNv50CodeSegmentBytes)) [[unlikely]]
    return init_fail("allocator set-up");

  // 10.3: the channel (its PGRAPH context comes with it), the VM ctxdma and the three objects.
  if (device_.open_channel(&channel_) != Nv50FifoStatus::Ok) [[unlikely]] return init_fail("no channel");
  channel_open_ = true;
  mf::NvMemFifoDmaObject vm_dma = mf::nvmf_dma_object_defaults(device_.memfifo(), mf::NvMemFifoDmaTarget::Vm, 0, kNv50ChannelVmBytes - 1);
  if (device_.create_dma_object(channel_, kNv50GdHandleVm, vm_dma) != Nv50FifoStatus::Ok ||
      device_.create_object(channel_, kNv50GdHandleM2mf, classes_.m2mf) != Nv50FifoStatus::Ok ||
      device_.create_object(channel_, kNv50GdHandle2d, classes_.two_d) != Nv50FifoStatus::Ok ||
      device_.create_object(channel_, kNv50GdHandle3d, classes_.three_d) != Nv50FifoStatus::Ok) [[unlikely]]
    return init_fail("objects");

  // The channel's memory (7.5 steps 5-9, 11.6).
  Nv50ScratchSizes scratch;
  if (!nv50_scratch_sizes(device_.identity().graph_units, kNv50GdTemporaries, &scratch)) [[unlikely]] return init_fail("scratch sizes");
  if (!map_sysmem(uint64_t{config_.ib_entries} * 8, ib_) || !map_sysmem(uint64_t{config_.push_words} * 4, push_) ||
      !map_sysmem(kPage, misc_) || !map_sysmem(kNv50CodeBufferBytes, code_) || !map_sysmem(kNv50UniformBufferBytes, uniforms_) ||
      !map_sysmem(kNv50TextureTablesBytes, textures_) || !map_sysmem(scratch.tls_bytes, tls_) || !map_sysmem(scratch.stack_bytes, stack_))
      [[unlikely]]
    return init_fail("out of memory for the channel areas");

  ByteView ib_bytes = ib_.dma.view();
  ByteView push_bytes = push_.dma.view();
  ring_ = UniquePointer<Nv50IbRing>::make(allocator_, word_view(ib_bytes.first(uint64_t{config_.ib_entries} * 8)));
  pushbuffer_ = UniquePointer<Nv50PushBuffer>::make(allocator_, word_view(push_bytes.first(uint64_t{config_.push_words} * 4)));
  if (!ring_ || !pushbuffer_) [[unlikely]] return init_fail("out of memory");
  writer_ = UniquePointer<Nv50IbWriter>::make(allocator_, *pushbuffer_, push_.va, *ring_);
  if (!writer_ || !writer_->valid()) [[unlikely]] return init_fail("IB writer");

  if (device_.start_channel(channel_, ib_.va, config_.ib_entries) != Nv50FifoStatus::Ok) [[unlikely]] return init_fail("channel start");

  Nv50InitialState state;
  state.classes = classes_;
  state.objects = {kNv50GdHandleM2mf, kNv50GdHandle2d, kNv50GdHandle3d, 0, kNv50GdHandleVm, kNv50GdHandleVm};
  state.memory.code = code_.va;
  state.memory.tls = tls_.va;
  state.memory.tls_bytes = scratch.tls_bytes;
  state.memory.local_size_log = scratch.local_size_log;
  state.memory.stack = stack_.va;
  state.memory.uniforms = uniforms_.va;
  state.memory.textures = textures_.va;
  state.memory.fence = misc_.va;
  state.compression_tags = false;
  ready_ = true;   // send() and run_and_wait() need it
  const bool sent = send([&](Nv50PushBuffer& p) { return nv50_emit_initial_state(p, state); }) &&
                    send([&](Nv50PushBuffer& p) { return nv50_emit_program_cb(p, Nv50Stage::Vertex, kConstantIndex, kUniformSlot, true); }) &&
                    send([&](Nv50PushBuffer& p) { return nv50_emit_program_cb(p, Nv50Stage::Fragment, kConstantIndex, kUniformSlot, true); }) &&
                    send([&](Nv50PushBuffer& p) { return p.single(kNv50Subc3d, d3::SCREEN_Y_CONTROL, 0) ? S::Ok : S::Overflow; }) &&
                    run_and_wait();
  if (!sent) [[unlikely]] {
    ready_ = false;
    return init_fail("the initial state did not run");
  }
  status_ = "ready";
  return true;
}

void Nv50GraphicsDevice::shutdown() {
  const bool was = ready_ || channel_open_;
  ready_ = false;
  if (channel_open_) {
    // Closing the channel stops it first (10.3) and takes its VM with it, so the GPU reads none of the memory freed below, even after a
    // lost fence; nothing is unmapped one by one.
    (void)device_.close_channel(channel_);
    channel_open_ = false;
  }
  recorders_.clear();
  modules_.clear();
  {
    ObjectCursor cursor;
    for (bool more = pipelines_.first(&cursor); more; more = pipelines_.next(&cursor)) release_pipeline_code(*pipelines_.element(cursor));
    pipelines_.clear();
  }
  {
    ObjectCursor cursor;
    for (bool more = images_.first(&cursor); more; more = images_.next(&cursor)) release_image_memory(*images_.element(cursor));
    images_.clear();
  }
  {
    ObjectCursor cursor;
    for (bool more = buffers_.first(&cursor); more; more = buffers_.next(&cursor)) unmap_sysmem(buffers_.element(cursor)->memory_);
    buffers_.clear();
  }
  present_memory_ = Nv50GdVram{};
  present_valid_ = false;
  writer_ = UniquePointer<Nv50IbWriter>();
  pushbuffer_ = UniquePointer<Nv50PushBuffer>();
  ring_ = UniquePointer<Nv50IbRing>();
  Nv50GdSysmem* const areas[] = {&ib_, &push_, &misc_, &code_, &uniforms_, &textures_, &tls_, &stack_};
  for (Nv50GdSysmem* m : areas) {
    m->va = m->bytes = 0;
    m->dma.release();
  }
  if (was) status_ = "shut down";
}

// ---- Submission ----

template <typename Emit>
bool Nv50GraphicsDevice::send(Emit&& emit) {
  if (!ready_ || lost_) [[unlikely]] return fail(Nv50GdFailure::NotReady);
  for (uint32_t attempt = 0; attempt < 2; ++attempt) {
    const S status = emit(*pushbuffer_);
    if (status == S::Ok) {
      // Keep room in the ring for the flush and the fence.
      if (ring_->free_entries() < writer_->entries_to_flush() + 2) return run_and_wait();
      return true;
    }
    if (status != S::Overflow) [[unlikely]] {
      message_ = nv50_gfx_status_name(status);
      return fail(Nv50GdFailure::StateRefused);
    }
    pushbuffer_->truncate(pushbuffer_->size());   // clears the overflow mark; the call wrote nothing
    if (attempt == 0 && !run_and_wait()) [[unlikely]] return false;
  }
  message_ = "a command does not fit an empty pushbuffer";
  return fail(Nv50GdFailure::StateRefused);
}

bool Nv50GraphicsDevice::run_and_wait() {
  if (!ready_ || lost_) [[unlikely]] return fail(Nv50GdFailure::NotReady);
  if (!writer_->flush()) [[unlikely]] {
    lost_ = true;
    message_ = "the IB ring is full";
    return fail(Nv50GdFailure::GpuFailed);
  }
  // The fence: its own few words in the misc area, one more main entry (11.8, 11.9 step 7).
  ByteView misc = misc_.dma.view();
  Nv50PushBuffer fence(word_view(misc.subview(kFenceCommandOffset, kFenceCommandWords * 4)));
  const uint32_t sequence = sequence_ + 1;
  if (nv50_emit_fence(fence, misc_.va, sequence) != S::Ok) [[unlikely]] return fail(Nv50GdFailure::StateRefused);
  driver::dma_clean(misc);
  Nv50IbEntry entry;
  entry.address = misc_.va + kFenceCommandOffset;
  entry.words = fence.size();
  if (!ring_->push(entry)) [[unlikely]] {
    lost_ = true;
    message_ = "the IB ring is full";
    return fail(Nv50GdFailure::GpuFailed);
  }
  driver::dma_clean(push_.dma.view());
  const uint32_t put = ring_->publish();
  sequence_ = sequence;
  if (device_.kick(channel_, put) != Nv50FifoStatus::Ok) [[unlikely]] {
    lost_ = true;
    return fail(Nv50GdFailure::GpuFailed);
  }
  const uint64_t deadline = time_.now_us() + config_.wait_us;
  const ConstByteView report = misc_.dma.view().first(4);
  for (;;) {
    driver::dma_invalidate(report);
    if (load32(report, 0) == sequence) break;
    if (device_.channel_faulted(channel_) || time_.now_us() > deadline) [[unlikely]] {
      lost_ = true;
      message_ = device_.channel_faulted(channel_) ? "the channel faulted" : "the fence did not arrive";
      return fail(Nv50GdFailure::GpuFailed);
    }
    time_.delay_us(10);
  }
  ++fences_;
  uint32_t get = 0;
  if (device_.ib_get(channel_, &get) == Nv50FifoStatus::Ok) (void)ring_->update_get(get);
  writer_->restart();
  return true;
}

// ---- Resources ----

g::DeviceInfo Nv50GraphicsDevice::info() const {
  g::DeviceInfo info{};
  info.name = "NVIDIA NV50 (Tesla)";
  info.kind = g::DeviceKind::Gpu;
  info.accelerated = true;
  info.max_push_constant_bytes = kNv50GdPushConstantBytes;
  info.features = g::kFeatureBlendState | g::kFeatureInstancing | g::kFeatureLines | g::kFeatureAddressModes;
  info.limits.vertex_attributes = g::kMaxVertexAttributes;
  info.limits.varyings = kNv50GdVaryings;
  info.limits.texture_units = kNv50GdTextureUnits;
  info.limits.color_targets = 1;
  info.limits.vertex_buffers = kNv50GdVertexBuffers;
  info.blend_constant = true;
  return info;
}

g::IBuffer* Nv50GraphicsDevice::create_buffer(uint64_t size, uint32_t usage) {
  constexpr uint32_t kOffered = g::kBufferVertex | g::kBufferIndex | g::kBufferGpuOnly;
  if (!ready_ || size == 0 || (usage & ~kOffered) != 0) [[unlikely]] return nullptr;
  Nv50GdBuffer* buffer = buffers_.emplace(size, usage);
  if (buffer == nullptr) [[unlikely]] return nullptr;
  if (!map_sysmem(size, buffer->memory_)) [[unlikely]] {
    (void)buffers_.erase(buffer);
    return nullptr;
  }
  return buffer;
}

void Nv50GraphicsDevice::destroy_buffer(g::IBuffer* buffer) {
  Nv50GdBuffer* b = owned(buffers_, buffer);
  if (b == nullptr) return;
  unmap_sysmem(b->memory_);
  (void)buffers_.erase(b);
}

void Nv50GraphicsDevice::release_image_memory(Nv50GdImage& image) {
  unmap_vram(image.memory_);
  image.saved_.release();
}

g::IImage* Nv50GraphicsDevice::create_image(const g::ImageDesc& desc) {
  if (!ready_ || lost_) [[unlikely]] return nullptr;
  const bool depth = desc.format == g::Format::D32Float;
  constexpr uint32_t kColourUsage = g::kImageColorAttachment | g::kImagePresent | g::kImageSampled;
  const bool usage_ok = depth ? desc.usage == g::kImageDepthAttachment
                              : (desc.usage & ~kColourUsage) == 0 && desc.usage != 0 &&
                                    ((desc.usage & g::kImagePresent) == 0 || desc.format == g::Format::B8G8R8A8Unorm);
  if ((!depth && !colour_format(desc.format)) || !usage_ok || desc.stencil || desc.mip_levels != 1 || desc.kind != g::TextureKind::Texture2D ||
      desc.layers != 1 || desc.samples != 1 || desc.centre_samples || desc.extent.width == 0 || desc.extent.height == 0 ||
      desc.extent.width > kNv50GdMaxDimension || desc.extent.height > kNv50GdMaxDimension) [[unlikely]]
    return nullptr;
  Nv50GdImage* image = images_.emplace(*this, desc);
  if (image == nullptr) [[unlikely]] return nullptr;
  // 9.6: a block-linear level, the pitch aligned to 64 bytes, Mesa's tile height for the level's rows.
  Nv50Level level;
  uint64_t bytes = 0;
  if (!nv50_align_pitch(desc.extent.width * 4, &level.pitch)) [[unlikely]] {
    (void)images_.erase(image);
    return nullptr;
  }
  level.rows = desc.extent.height;
  level.tile_mode = nv50_choose_tile_mode(desc.extent.height, 1, false);
  if (!nv50_level_bytes(level, &bytes)) [[unlikely]] {
    (void)images_.erase(image);
    return nullptr;
  }
  image->pitch_ = level.pitch;
  image->tile_mode_ = level.tile_mode;
  image->kind_ = depth ? kKindZ32 : kKindColor;
  if (!map_vram(bytes, image->kind_, image->memory_)) [[unlikely]] {
    message_ = "out of VRAM or channel address space for the image";
    (void)images_.erase(image);
    return nullptr;
  }
  return image;
}

void Nv50GraphicsDevice::destroy_image(g::IImage* image) {
  Nv50GdImage* i = owned(images_, image);
  if (i == nullptr) return;
  release_image_memory(*i);
  (void)images_.erase(i);
}

bool Nv50GraphicsDevice::copy_image(Nv50GdImage& image, Nv50GdSysmem& staging, bool to_image) {
  Nv50M2mfSide tiled;
  tiled.address = image.memory_.va;
  tiled.linear = false;
  tiled.tile_mode = image.tile_mode_;
  tiled.row_bytes = image.pitch_;
  tiled.height = image.desc_.extent.height;
  Nv50M2mfSide linear;
  linear.address = staging.va;
  linear.pitch = image.desc_.extent.width * 4;
  Nv50M2mfCopy copy;
  copy.src = to_image ? linear : tiled;
  copy.dst = to_image ? tiled : linear;
  copy.line_bytes = image.desc_.extent.width * 4;
  copy.lines = image.desc_.extent.height;
  uint32_t data_error = 0;
  return send([&](Nv50PushBuffer& p) { return nv50_emit_m2mf_copy(p, copy, &data_error); }) && run_and_wait();
}

bool Nv50GraphicsDevice::copy_linear(uint64_t src, uint64_t dst, uint64_t bytes) {
  return send([&](Nv50PushBuffer& p) { return nv50_emit_m2mf_linear(p, src, dst, bytes); }) && run_and_wait();
}

bool Nv50GraphicsDevice::transfer_pixels(Nv50GdImage& image, ArrayView<uint32_t> out, ArrayView<const uint32_t> in) {
  const bool reading = in.empty();
  const uint64_t count = uint64_t{image.desc_.extent.width} * image.desc_.extent.height;
  if (!ready_ || lost_ || image.depth() || (reading ? out.size() : in.size()) != count) [[unlikely]] return false;
  if (!reading && (image.desc_.usage & g::kImageSampled) == 0 && (image.desc_.usage & g::kImageColorAttachment) == 0) [[unlikely]] return false;
  Nv50GdSysmem staging;
  if (!map_sysmem(count * 4, staging)) [[unlikely]] return false;
  ByteView bytes = staging.dma.view();
  const bool swap = image.desc_.format == g::Format::R8G8B8A8Unorm;
  bool ok = true;
  if (reading) {
    ok = copy_image(image, staging, false);
    if (ok) {
      staging.dma.invalidate();
      uint64_t at = 0;
      for (uint32_t& pixel : out) {
        const uint32_t word = load32(bytes, at);
        pixel = swap ? swap_red_blue(word) : word;
        at += 4;
      }
    }
  } else {
    uint64_t at = 0;
    for (const uint32_t pixel : in) {
      store32(bytes, at, swap ? swap_red_blue(pixel) : pixel);
      at += 4;
    }
    staging.dma.clean();
    ok = copy_image(image, staging, true);
    image.gpu_written_ = true;   // the texture cache may hold the old texels
  }
  unmap_sysmem(staging);
  return ok;
}

bool Nv50GraphicsDevice::suspend() {
  if (!ready_ || lost_) [[unlikely]] return false;
  ObjectCursor cursor;
  for (bool more = images_.first(&cursor); more; more = images_.next(&cursor)) {
    Nv50GdImage& image = *images_.element(cursor);
    Nv50GdSysmem staging;
    if (!map_sysmem(image.memory_.bytes, staging)) [[unlikely]] return fail(Nv50GdFailure::OutOfMemory);
    const bool copied = copy_linear(image.memory_.va, staging.va, image.memory_.bytes);
    if (copied) {
      staging.dma.invalidate();
      image.saved_ = static_cast<driver::DmaBuffer&&>(staging.dma);
    }
    unmap_sysmem(staging);
    if (!copied) [[unlikely]] return false;
  }
  return true;
}

bool Nv50GraphicsDevice::resume() {
  if (!ready_ || lost_ || !device_.running()) [[unlikely]] return fail(Nv50GdFailure::NotReady);
  ObjectCursor cursor;
  for (bool more = images_.first(&cursor); more; more = images_.next(&cursor)) {
    Nv50GdImage& image = *images_.element(cursor);
    if (!image.saved_.valid()) continue;
    Nv50GdSysmem staging;
    if (!map_sysmem(image.memory_.bytes, staging)) [[unlikely]] return fail(Nv50GdFailure::OutOfMemory);
    const bool filled = staging.dma.view().copy_from(image.saved_.view().first(image.memory_.bytes));
    staging.dma.clean();
    const bool copied = filled && copy_linear(staging.va, image.memory_.va, image.memory_.bytes);
    unmap_sysmem(staging);
    if (!copied) [[unlikely]] return false;
    image.saved_.release();
    image.gpu_written_ = true;
  }
  return true;
}

bool Nv50GraphicsDevice::set_present_surface(const Nv50GdPresentSurface& surface) {
  if (!ready_ || lost_) [[unlikely]] return false;
  const uint64_t vram = device_.fb().vram.size;
  const uint64_t bytes = uint64_t{surface.pitch} * surface.height;
  if (surface.width == 0 || surface.height == 0 || surface.width > kNv50GdMaxDimension || surface.height > kNv50GdMaxDimension ||
      (surface.pitch & 63) != 0 || surface.pitch < surface.width * 4 || (surface.vram_offset & 0xff) != 0 || surface.vram_offset > vram ||
      bytes > vram - surface.vram_offset) [[unlikely]]
    return false;
  // A pitch-kind mapping of the pages the surface covers (they are the display's, not from the image allocator).
  const uint64_t first = surface.vram_offset & ~(kPage - 1);
  const uint64_t span = ((surface.vram_offset + bytes + kPage - 1) & ~(kPage - 1)) - first;
  const Optional<uint64_t> va = va_.allocate(span, kBigPage);
  if (!va.has_value()) [[unlikely]] return false;
  mf::NvMemFifoMapRequest request;
  request.va = va.value();
  request.bytes = span;
  request.aperture = mf::NvMemFifoAperture::Vram;
  request.physical = first;
  request.page_shift = 12;
  request.kind = kKindPitch;
  if (device_.map(channel_, request) != Nv50FifoStatus::Ok) [[unlikely]] {
    (void)va_.release(va.value());
    return false;
  }
  if (present_valid_ && present_memory_.va != 0) {
    (void)device_.unmap(channel_, present_memory_.va, present_memory_.bytes);
    (void)va_.release(present_memory_.va);
  }
  present_memory_ = Nv50GdVram{first, span, va.value()};
  present_ = surface;
  present_valid_ = true;
  return true;
}

bool Nv50GraphicsDevice::present(g::IImage* image) {
  failure_ = Nv50GdFailure::None;
  Nv50GdImage* i = owned(images_, image);
  if (!ready_ || lost_) [[unlikely]] return fail(Nv50GdFailure::NotReady);
  if (i == nullptr || (i->desc_.usage & g::kImagePresent) == 0 || !present_valid_) [[unlikely]] return fail(Nv50GdFailure::BadPass);
  Nv50Surface2d src;
  src.address = i->memory_.va;
  src.format = fmt::SURFACE_FORMAT_BGRA8_UNORM;
  src.linear = false;
  src.tile_mode = i->tile_mode_;
  src.width = i->desc_.extent.width;
  src.height = i->desc_.extent.height;
  Nv50Surface2d dst;
  dst.address = present_memory_.va + (present_.vram_offset - present_memory_.offset);
  dst.format = fmt::SURFACE_FORMAT_BGRA8_UNORM;
  dst.pitch = present_.pitch;
  dst.width = present_.width;
  dst.height = present_.height;
  Nv50Blit blit;
  blit.dst_w = blit.src_w = src.width < dst.width ? src.width : dst.width;
  blit.dst_h = blit.src_h = src.height < dst.height ? src.height : dst.height;
  return send([&](Nv50PushBuffer& p) { return nv50_emit_2d_surface(p, false, src); }) &&
         send([&](Nv50PushBuffer& p) { return nv50_emit_2d_surface(p, true, dst); }) &&
         send([&](Nv50PushBuffer& p) { return nv50_emit_2d_blit(p, blit); }) && run_and_wait();
}

g::IShaderModule* Nv50GraphicsDevice::create_shader_module(const g::ShaderModuleDesc& desc) {
  message_ = "";
  // Sampler comparison constants, rasterizer-ordered access and the GL translator's conventions (provoking last vertex, DDY up) are
  // features the device does not offer: refused, not ignored.
  if (!ready_ || desc.tgsi == nullptr || (desc.stage != g::ShaderStage::Vertex && desc.stage != g::ShaderStage::Fragment) ||
      desc.sampler_constants || desc.rasterizer_ordered || desc.tgsi_gl) [[unlikely]] {
    message_ = "only vertex and fragment modules with TGSI text, without the GL translator's conventions";
    return nullptr;
  }
  Nv50GdShaderModule* module = modules_.emplace(allocator_, desc.stage);
  if (module == nullptr) [[unlikely]] return nullptr;
  nv_isa::NvIsaNv50Backend backend(allocator_, generation_);
  gpu::ShaderSource source;
  source.stage = desc.stage == g::ShaderStage::Vertex ? gpu::ShaderBackendStage::Vertex : gpu::ShaderBackendStage::Fragment;
  source.text = StringView(desc.tgsi);
  const gpu::ShaderError error = backend.compile(source, gpu::ShaderOptions{}, module->binary_);
  if (error != gpu::ShaderError::None || module->binary_.code.size() == 0 || (module->binary_.code.size() & 3) != 0) [[unlikely]] {
    message_ = error != gpu::ShaderError::None ? module->binary_.message : "empty program";
    (void)modules_.erase(module);
    return nullptr;
  }
  return module;
}

void Nv50GraphicsDevice::destroy_shader_module(g::IShaderModule* module) {
  if (Nv50GdShaderModule* m = owned(modules_, module)) (void)modules_.erase(m);
}

void Nv50GraphicsDevice::release_pipeline_code(Nv50GdPipeline& pipeline) {
  if (pipeline.vp_bytes_ != 0) (void)vp_code_.release(pipeline.vp_offset_);
  if (pipeline.fp_bytes_ != 0) (void)fp_code_.release(pipeline.fp_offset_);
  pipeline.vp_bytes_ = pipeline.fp_bytes_ = 0;
}

g::IPipeline* Nv50GraphicsDevice::create_graphics_pipeline(const g::GraphicsPipelineDesc& d) {
  message_ = "";
  if (!ready_ || lost_) [[unlikely]] return nullptr;
  const Nv50GdShaderModule* vs = owned(modules_, d.vertex_shader);
  const Nv50GdShaderModule* fs = owned(modules_, d.fragment_shader);
  // What the device does not offer (DeviceInfo) is refused, never ignored.
  if (vs == nullptr || fs == nullptr || vs->stage_ != g::ShaderStage::Vertex || fs->stage_ != g::ShaderStage::Fragment ||
      d.geometry_shader != nullptr || d.hull_shader != nullptr || d.domain_shader != nullptr || d.stream_output_count != 0 ||
      d.stencil.enable || d.multisample || d.alpha_to_coverage || d.independent_blend || d.color_target_count != 1 || d.clip_distances != 0 ||
      d.cull_distances != 0 || d.conservative || d.fill_mode != g::FillMode::Solid || d.logic_op_enable || d.forced_samples != 0 ||
      d.provoking_last || d.separate_back_fill || d.separate_back_stencil || !d.depth_clip || d.depth_bias_modes != 0 ||
      d.vertex_stores || d.fragment_stores || d.texture_count > kNv50GdTextureUnits || d.attribute_count > g::kMaxVertexAttributes ||
      d.varying_count > kNv50GdVaryings || d.blend.uses_dual_source()) [[unlikely]] {
    message_ = "a pipeline feature the device does not offer";
    return nullptr;
  }
  Nv50GdPipelineState state;
  // Vertex input (11.4): each attribute's buffer, offset and format; per-instance stepping belongs to the buffer.
  for (uint32_t a = 0; a < d.attribute_count; ++a) {
    const g::VertexAttribute& in = d.attributes[a];
    uint32_t format = 0;
    if (in.location >= g::kMaxVertexAttributes || in.slot >= kNv50GdVertexBuffers || !attrib_format(in.format, &format) ||
        (in.per_instance && in.step_rate == 0)) [[unlikely]] {
      message_ = "a vertex attribute the device cannot fetch";
      return nullptr;
    }
    const uint32_t bit = 1u << in.slot;
    const uint32_t divisor = in.per_instance ? in.step_rate : 0;
    if ((state.slots_used & bit) != 0 && (state.per_instance[in.slot] != in.per_instance || state.divisor[in.slot] != divisor)) [[unlikely]] {
      message_ = "attributes of one vertex buffer step differently";
      return nullptr;
    }
    state.slots_used |= bit;
    state.per_instance[in.slot] = in.per_instance;
    state.divisor[in.slot] = divisor;
    Nv50VertexAttrib& out = state.attribs[state.attrib_count++];
    out.index = in.location;
    out.buffer = in.slot;
    out.offset = in.offset;
    out.format = format;
    out.type = d3::VERTEX_ARRAY_ATTRIB_TYPE_FLOAT;
  }
  for (uint32_t s = 0; s < kNv50GdVertexBuffers; ++s) state.strides[s] = s == 0 ? d.vertex_stride : d.slot_strides[s];
  for (uint32_t s = 0; s < kNv50GdVertexBuffers; ++s) {
    if ((state.slots_used & (1u << s)) != 0 && state.strides[s] > 0xfff) [[unlikely]] {
      message_ = "a vertex stride above 4095 bytes";
      return nullptr;
    }
  }
  // Blending (11.5): the custom state, or the interface's source-over (alpha_blend), or none.
  g::BlendState blend = d.blend;
  if (!blend.custom) {
    blend = g::BlendState{};
    blend.enable = d.alpha_blend;
    blend.src_color = blend.src_alpha = g::BlendFactor::SrcAlpha;
    blend.dst_color = blend.dst_alpha = g::BlendFactor::InvSrcAlpha;
  }
  state.blend.enable_mask = blend.enable ? 1u : 0u;
  if (!blend_factor(blend.src_color, &state.blend.src_rgb) || !blend_factor(blend.dst_color, &state.blend.dst_rgb) ||
      !blend_factor(blend.src_alpha, &state.blend.src_alpha) || !blend_factor(blend.dst_alpha, &state.blend.dst_alpha)) [[unlikely]] {
    message_ = "a blend factor the device does not offer";
    return nullptr;
  }
  state.blend.equation_rgb = blend_equation(blend.color_op);
  state.blend.equation_alpha = blend_equation(blend.alpha_op);
  for (uint32_t c = 0; c < 4; ++c) state.blend.color[c] = bits_of(blend.constant[c]);
  // COLOR_MASK(0): one 4-bit field per channel, 1 = written (status file: the value is Mesa's).
  state.color_mask = ((blend.write_mask & 1u) ? 0x1u : 0u) | ((blend.write_mask & 2u) ? 0x10u : 0u) | ((blend.write_mask & 4u) ? 0x100u : 0u) |
                     ((blend.write_mask & 8u) ? 0x1000u : 0u);
  state.depth_test = d.depth_test;
  state.depth_write = d.depth_write;
  state.depth_func = depth_func(d.depth_compare);
  // Culling. The interface judges winding on screen (+Y down); the rasterizer judges it in window coordinates whose y grows with the memory
  // row (SCREEN_Y_CONTROL = 0), the mirror image: the interface's counter-clockwise is the hardware's clockwise (status file G4).
  state.cull = d.cull_mode != g::CullMode::None;
  state.cull_face = d.cull_mode == g::CullMode::Front ? d3::CULL_FACE_FRONT : d3::CULL_FACE_BACK;
  state.front_face = d.front_face == g::FrontFace::CounterClockwise ? d3::FRONT_FACE_CW : d3::FRONT_FACE_CCW;
  state.texture_count = d.texture_count;

  // The programs: placed, linked, relocated and written into the code buffer.
  const gpu::ShaderBinary& vb = vs->binary_;
  const gpu::ShaderBinary& fb = fs->binary_;
  if (vb.metadata.input_count != 0) {
    // Every input the vertex program reads needs an attribute.
    const uint32_t enabled[2] = {vb.metadata.target[tw::kNv50AttrEnable0], vb.metadata.target[tw::kNv50AttrEnable1]};
    for (uint32_t i = 0; i < g::kMaxVertexAttributes; ++i) {
      if (((enabled[i / 8] >> (4 * (i % 8))) & 0xfu) == 0) continue;
      bool found = false;
      for (uint32_t a = 0; a < state.attrib_count; ++a) found |= state.attribs[a].index == i;
      if (!found) [[unlikely]] {
        message_ = "the vertex program reads an input no attribute feeds";
        return nullptr;
      }
    }
  }
  Nv50GdPipeline* pipeline = pipelines_.emplace();
  if (pipeline == nullptr) [[unlikely]] return nullptr;
  const uint32_t vp_bytes = static_cast<uint32_t>(vb.code.size()), fp_bytes = static_cast<uint32_t>(fb.code.size());
  const Optional<uint64_t> vp_at = vp_code_.allocate((vp_bytes + 0x3fu) & ~0x3fu, 0x40);
  const Optional<uint64_t> fp_at = fp_code_.allocate((fp_bytes + 0x3fu) & ~0x3fu, 0x40);
  if (vp_at.has_value()) pipeline->vp_offset_ = static_cast<uint32_t>(vp_at.value()), pipeline->vp_bytes_ = vp_bytes;
  if (fp_at.has_value()) pipeline->fp_offset_ = static_cast<uint32_t>(fp_at.value()), pipeline->fp_bytes_ = fp_bytes;
  if (!vp_at.has_value() || !fp_at.has_value()) [[unlikely]] {
    message_ = "the code segment is full";
    release_pipeline_code(*pipeline);
    (void)pipelines_.erase(pipeline);
    return nullptr;
  }
  Nv50LinkOptions options;
  options.vp_offset = pipeline->vp_offset_;
  options.fp_offset = pipeline->fp_offset_;
  const S linked = nv50_link_programs(vb.metadata, fb.metadata, options, &state.linked);
  if (linked != S::Ok) [[unlikely]] {
    message_ = nv50_gfx_status_name(linked);
    release_pipeline_code(*pipeline);
    (void)pipelines_.erase(pipeline);
    return nullptr;
  }
  // Each program into its segment (7.5 step 6: VP at +0, FP at +1 MiB), relocated to its place there.
  bool placed = true;
  for (uint32_t stage = 0; stage < 2 && placed; ++stage) {
    const gpu::ShaderBinary& binary = stage == 0 ? vb : fb;
    const bool relocate = stage == 0 ? state.linked.relocate_vp : state.linked.relocate_fp;
    const uint32_t offset = stage == 0 ? pipeline->vp_offset_ : pipeline->fp_offset_;
    const uint64_t segment = (nv50_code_segment(code_.va, stage == 0 ? Nv50Stage::Vertex : Nv50Stage::Fragment) - code_.va) + offset;
    ByteView target;
    if (!code_.dma.view().try_subview(segment, binary.code.size(), &target) || !target.copy_from(binary.code.view())) [[unlikely]] {
      placed = false;
      break;
    }
    if (relocate) {
      placed = nv_isa::nv50_relocate(word_view(target), offset);
    }
  }
  if (!placed) [[unlikely]] {
    message_ = "the program could not be placed";
    release_pipeline_code(*pipeline);
    (void)pipelines_.erase(pipeline);
    return nullptr;
  }
  driver::dma_clean(code_.dma.view());
  code_dirty_ = true;
  pipeline->state_ = state;
  return pipeline;
}

void Nv50GraphicsDevice::destroy_pipeline(g::IPipeline* pipeline) {
  Nv50GdPipeline* p = owned(pipelines_, pipeline);
  if (p == nullptr) return;
  release_pipeline_code(*p);
  (void)pipelines_.erase(p);
}

g::ICommandBuffer* Nv50GraphicsDevice::create_command_buffer() {
  if (!ready_) [[unlikely]] return nullptr;
  return recorders_.emplace(allocator_, kNv50GdPushConstantBytes);
}

void Nv50GraphicsDevice::destroy_command_buffer(g::ICommandBuffer* commands) {
  if (Nv50GdCommands* r = owned(recorders_, commands)) (void)recorders_.erase(r);
}

bool Nv50GraphicsDevice::submit(g::ICommandBuffer* commands) {
  failure_ = Nv50GdFailure::None;
  failure_line_ = 0;
  message_ = "";
  if (!ready_ || lost_) [[unlikely]] return fail(Nv50GdFailure::NotReady);
  Nv50GdCommands* recording = owned(recorders_, commands);
  if (recording == nullptr || !recording->end()) [[unlikely]] return fail(Nv50GdFailure::NotRecorded);
  const bool replayed = replay(*recording);
  // Whatever was queued runs to its fence, also after a refused command (the GPU state stays consistent with what was sent).
  const bool ran = (!replayed && (lost_ || writer_->entries_to_flush() == 0)) || run_and_wait();
  return replayed && ran;
}

// ---- Replay ----

bool Nv50GraphicsDevice::replay(Nv50GdCommands& recording) {
  const graphics::RecordedCommands list = recording.commands();
  const ConstByteView constants = recording.constants();
  if (code_dirty_) {
    if (!send([](Nv50PushBuffer& p) { return p.single(kNv50Subc3d, d3::CODE_CB_FLUSH, 0) ? S::Ok : S::Overflow; })) [[unlikely]] return false;
    code_dirty_ = false;
  }
  uint32_t next_entry = 0;   // TIC / TSC entries taken in this submit
  bool in_pass = false;
  Nv50GdImage* pass_color = nullptr;
  Nv50GdImage* pass_depth = nullptr;
  const Nv50GdPipeline* pipeline = nullptr;
  bool pipeline_sent = false, buffers_sent = false;
  struct Bound {
    Nv50GdBuffer* buffer = nullptr;
    uint64_t offset = 0;
  };
  Bound vertex[kNv50GdVertexBuffers];
  Bound index;
  g::IndexType index_type = g::IndexType::Uint16;
  uint32_t textures_bound = 0;
  Nv50GdImage* texture_image[kNv50GdTextureUnits] = {};
  uint32_t topology = 4;
  uint32_t width = 0, height = 0;

  for (const graphics::RecordedCommand c : list) {
    switch (c.type) {
      case graphics::RecordedCommandType::BeginRenderPass: {
        if (in_pass) [[unlikely]] return fail(Nv50GdFailure::BadPass);
        const g::RenderPassBegin& pass = c.pass;
        pass_color = owned(images_, pass.color);
        pass_depth = owned(images_, pass.depth);
        bool extras = false;
        for (const g::IImage* extra : pass.extra_colors) extras |= extra != nullptr;
        // Layers and levels other than layer 0 of level 0 need kFeature2LayeredTargets / kFeature2MipmappedLayers, which the device does not offer.
        for (uint32_t t = 0; t <= g::kMaxColorTargets; ++t) extras |= pass.first_layer[t] != 0 || pass.layer_count[t] != 1 || pass.level[t] != 0;
        if ((pass.color != nullptr && pass_color == nullptr) || (pass.depth != nullptr && pass_depth == nullptr) ||
            (pass_color == nullptr && pass_depth == nullptr) || extras || pass.color_target_count > 1 ||
            (pass_color != nullptr && (pass_color->depth() || (pass_color->desc_.usage & g::kImageColorAttachment) == 0)) ||
            (pass_depth != nullptr && !pass_depth->depth())) [[unlikely]]
          return fail(Nv50GdFailure::BadPass);
        const g::Extent2D extent = pass_color != nullptr ? pass_color->desc_.extent : pass_depth->desc_.extent;
        if (pass_color != nullptr && pass_depth != nullptr &&
            (pass_depth->desc_.extent.width != extent.width || pass_depth->desc_.extent.height != extent.height)) [[unlikely]]
          return fail(Nv50GdFailure::BadPass);
        for (const Nv50GdImage* t : texture_image) {
          if (t != nullptr && (t == pass_color || t == pass_depth)) [[unlikely]] return fail(Nv50GdFailure::BadPass);
        }
        width = extent.width;
        height = extent.height;
        Nv50Framebuffer fb;
        fb.width = width;
        fb.height = height;
        if (pass_color != nullptr) {
          fb.color_count = 1;
          Nv50ColorTarget& rt = fb.color[0];
          rt.address = pass_color->memory_.va;
          rt.format = surface_format(pass_color->desc_.format);
          rt.tile_mode = pass_color->tile_mode_;
          rt.width = width;
          rt.height = height;
        }
        if (pass_depth != nullptr) {
          fb.has_depth = true;
          fb.depth.address = pass_depth->memory_.va;
          fb.depth.format = fmt::ZETA_FORMAT_Z32_FLOAT;
          fb.depth.tile_mode = pass_depth->tile_mode_;
          fb.depth.width = width;
          fb.depth.height = height;
        }
        uint32_t data_error = 0;
        // The whole target: the clear rectangle is the viewport (CLEAR_FLAGS of 7.5), the scissor is off.
        Nv50Viewport viewport;
        viewport.width = width;
        viewport.height = height;
        sf::Env env;
        const uint32_t w = static_cast<uint32_t>(sf::from_int(sf::Format::F32, width, env)), h = static_cast<uint32_t>(sf::from_int(sf::Format::F32, height, env));
        viewport.scale[0] = f_mul(w, kHalf);
        viewport.scale[1] = f_mul(h, kHalf);
        viewport.scale[2] = kNv50FloatOne;
        viewport.translate[0] = viewport.scale[0];
        viewport.translate[1] = viewport.scale[1];
        viewport.translate[2] = kNv50FloatZero;
        if (!send([&](Nv50PushBuffer& p) { return nv50_emit_framebuffer(p, fb, &data_error); }) ||
            !send([&](Nv50PushBuffer& p) { return nv50_emit_viewport(p, viewport); }) ||
            !send([&](Nv50PushBuffer& p) { return nv50_emit_scissor(p, 0, false, 0, width, 0, height); })) [[unlikely]]
          return false;
        Nv50Clear clear;
        if (pass.clear_color && pass_color != nullptr) {
          clear.buffers |= kNv50ClearColor;
          clear.color[0] = bits_of(pass.clear_color_value.x);
          clear.color[1] = bits_of(pass.clear_color_value.y);
          clear.color[2] = bits_of(pass.clear_color_value.z);
          clear.color[3] = bits_of(pass.clear_color_value.w);
        }
        if (pass.clear_depth && pass_depth != nullptr) {
          clear.buffers |= kNv50ClearDepth;
          clear.depth = bits_of(pass.clear_depth_value);
        }
        if (clear.buffers != 0) {
          // The clear writes every channel: COLOR_MASK on for it, the pipeline's mask is sent again with the pipeline.
          if (!send([&](Nv50PushBuffer& p) { return p.single(kNv50Subc3d, d3::COLOR_MASK, 0x1111) ? S::Ok : S::Overflow; }) ||
              !send([&](Nv50PushBuffer& p) { return nv50_emit_clear(p, clear); })) [[unlikely]]
            return false;
          pipeline_sent = false;
        }
        if (pass_color != nullptr) pass_color->gpu_written_ = true;
        in_pass = true;
        break;
      }
      case graphics::RecordedCommandType::EndRenderPass:
        if (!in_pass) [[unlikely]] return fail(Nv50GdFailure::BadPass);
        in_pass = false;
        break;
      case graphics::RecordedCommandType::BindPipeline: {
        pipeline = owned(pipelines_, c.pipeline);
        if (pipeline == nullptr) [[unlikely]] return fail(Nv50GdFailure::BadDraw);
        pipeline_sent = buffers_sent = false;
        break;
      }
      case graphics::RecordedCommandType::BindVertexBuffer: {
        if (c.unit >= kNv50GdVertexBuffers) [[unlikely]] return fail(Nv50GdFailure::Unsupported);
        Nv50GdBuffer* b = owned(buffers_, c.buffer);
        if (b == nullptr || c.offset >= b->size_) [[unlikely]] return fail(Nv50GdFailure::BadDraw);
        vertex[c.unit] = Bound{b, c.offset};
        buffers_sent = false;
        break;
      }
      case graphics::RecordedCommandType::BindIndexBuffer: {
        Nv50GdBuffer* b = owned(buffers_, c.buffer);
        const uint64_t size = c.index_type == g::IndexType::Uint16 ? 2 : 4;
        if (b == nullptr || c.offset >= b->size_ || (c.offset % size) != 0) [[unlikely]] return fail(Nv50GdFailure::BadDraw);
        index = Bound{b, c.offset};
        index_type = c.index_type;
        break;
      }
      case graphics::RecordedCommandType::PushConstants: {
        if (c.constants_size == 0) break;
        ConstByteView bytes;
        if (!constants.try_subview(c.constants_offset, c.constants_size, &bytes) || c.constants_size > kNv50GdPushConstantBytes) [[unlikely]]
          return fail(Nv50GdFailure::StateRefused);
        // Copied out as words: the recording's constants list also holds byte-sized parts, so a block need not be word aligned there.
        constant_words_.clear();
        for (uint64_t at = 0; at + 4 <= bytes.size(); at += 4) {
          if (!constant_words_.push_back(load32(bytes, at))) [[unlikely]] return fail(Nv50GdFailure::OutOfMemory);
        }
        const ArrayView<const uint32_t> words = constant_words_.view();
        if (!send([&](Nv50PushBuffer& p) { return nv50_emit_cb_data(p, false, kUniformSlot, 0, words); }))
            [[unlikely]]
          return false;
        break;
      }
      case graphics::RecordedCommandType::BindTexture: {
        if (c.unit >= kNv50GdTextureUnits) [[unlikely]] return fail(Nv50GdFailure::TextureRefused);
        Nv50GdImage* image = owned(images_, c.image);
        const g::SamplerDesc& s = c.sampler;
        if (image == nullptr || image->depth() || (image->desc_.usage & g::kImageSampled) == 0 || s.stencil || s.unnormalized || s.custom_border ||
            s.reduction != g::SamplerReduction::Weighted || (s.separate_mag && s.mag_filter != s.filter) || s.compare != g::CompareOp::Never ||
            s.max_anisotropy > 1) [[unlikely]]
          return fail(Nv50GdFailure::TextureRefused);
        if (in_pass && image == pass_color) [[unlikely]] return fail(Nv50GdFailure::BadPass);
        if (next_entry >= 512) [[unlikely]] {   // BIND_TSC reaches the first 512 TSC entries: start the tables again on an idle GPU
          if (!run_and_wait()) [[unlikely]] return false;
          next_entry = 0;
        }
        Nv50TextureView view;
        view.kind = Nv50TextureKind::Tiled;
        view.address = image->memory_.va;
        view.components = fmt::TIC_0_COMPONENTS_SIZES_A8B8G8R8;
        if (image->desc_.format == g::Format::B8G8R8A8Unorm) {
          view.swizzle[0] = fmt::TIC_SOURCE_B;
          view.swizzle[2] = fmt::TIC_SOURCE_R;
        }
        view.tile_mode = image->tile_mode_;
        view.width = image->desc_.extent.width;
        view.height = image->desc_.extent.height;
        Nv50SamplerState sampler;
        sampler.wrap_u = wrap_mode(s.address_u);
        sampler.wrap_v = wrap_mode(s.address_v);
        sampler.mag_filter = sampler.min_filter = s.filter == g::Filter::Linear ? 2 : 1;
        sampler.mip_filter = s.mip_filter == g::MipFilter::None ? 1 : s.mip_filter == g::MipFilter::Nearest ? 2 : 3;
        sampler.lod_bias = static_cast<int32_t>(f_to_fixed(bits_of(s.lod_bias), 8, -4096, 4095));
        sampler.min_lod = static_cast<uint32_t>(f_to_fixed(bits_of(s.min_lod), 8, 0, 0xfff));
        sampler.max_lod = static_cast<uint32_t>(f_to_fixed(bits_of(s.max_lod), 8, 0, 0xfff));
        if (sampler.max_lod < sampler.min_lod) sampler.max_lod = sampler.min_lod;
        // The border colours of BorderColor (border_color_value) as float bits.
        const uint32_t rgb = s.border == g::BorderColor::OpaqueWhite ? kNv50FloatOne : kNv50FloatZero;
        const uint32_t alpha = s.border == g::BorderColor::TransparentBlack ? kNv50FloatZero : kNv50FloatOne;
        sampler.border[0] = sampler.border[1] = sampler.border[2] = rgb;
        sampler.border[3] = alpha;
        uint32_t tic[8], tsc[8];
        if (nv50_tic_entry(classes_, view, tic) != S::Ok || nv50_tsc_entry(sampler, tsc) != S::Ok) [[unlikely]]
          return fail(Nv50GdFailure::TextureRefused);
        // 7.5 step 9: TIC entries at +0 (32 bytes each), TSC 64 KiB later.
        ByteView table = textures_.dma.view();
        const uint64_t tic_at = uint64_t{next_entry} * 32, tsc_at = 0x10000 + uint64_t{next_entry} * 32;
        for (uint32_t w = 0; w < 8; ++w) {
          store32(table, tic_at + 4 * w, tic[w]);
          store32(table, tsc_at + 4 * w, tsc[w]);
        }
        ByteView entries;
        if (table.try_subview(tic_at, 32, &entries)) driver::dma_clean(entries);
        if (table.try_subview(tsc_at, 32, &entries)) driver::dma_clean(entries);
        const uint32_t entry = next_entry++;
        const bool written = image->gpu_written_;
        if (!send([&](Nv50PushBuffer& p) { return nv50_emit_texture_flush(p, false, static_cast<int32_t>(entry), static_cast<int32_t>(entry), written); }) ||
            !send([&](Nv50PushBuffer& p) { return nv50_emit_bind_texture(p, false, kFragmentStage, c.unit, entry, true); }) ||
            !send([&](Nv50PushBuffer& p) { return nv50_emit_bind_sampler(p, false, kFragmentStage, c.unit, entry, true); })) [[unlikely]]
          return false;
        image->gpu_written_ = false;
        textures_bound |= 1u << c.unit;
        texture_image[c.unit] = image;
        break;
      }
      case graphics::RecordedCommandType::SetViewport: {
        if (!in_pass) [[unlikely]] return fail(Nv50GdFailure::BadPass);
        const g::Viewport& v = c.viewport;
        const uint32_t x = bits_of(v.x), y = bits_of(v.y), w = bits_of(v.width), h = bits_of(v.height);
        const uint32_t zmin = bits_of(v.min_depth), zmax = bits_of(v.max_depth);
        Nv50Viewport viewport;
        viewport.scale[0] = f_mul(w, kHalf);
        viewport.scale[1] = f_mul(h, kHalf);
        viewport.scale[2] = f_sub(zmax, zmin);
        viewport.translate[0] = f_add(x, viewport.scale[0]);
        viewport.translate[1] = f_add(y, viewport.scale[1]);
        viewport.translate[2] = zmin;
        // The clip rectangle of VIEWPORT_HORIZ / VERT: the viewport's pixels, inside the target.
        const int64_t x0 = f_to_int(x, sf::Rounding::Down, 0, width), y0 = f_to_int(y, sf::Rounding::Down, 0, height);
        const int64_t x1 = f_to_int(f_add(x, w), sf::Rounding::Up, x0, width), y1 = f_to_int(f_add(y, h), sf::Rounding::Up, y0, height);
        viewport.x = static_cast<uint32_t>(x0);
        viewport.y = static_cast<uint32_t>(y0);
        viewport.width = static_cast<uint32_t>(x1 - x0);
        viewport.height = static_cast<uint32_t>(y1 - y0);
        viewport.depth_near = zmin;
        viewport.depth_far = zmax;
        if (!send([&](Nv50PushBuffer& p) { return nv50_emit_viewport(p, viewport); })) [[unlikely]] return false;
        break;
      }
      case graphics::RecordedCommandType::SetScissor: {
        if (!in_pass) [[unlikely]] return fail(Nv50GdFailure::BadPass);
        const g::Rect2D& r = c.scissor;
        const int64_t x0 = r.x < 0 ? 0 : (r.x > static_cast<int64_t>(width) ? width : r.x);
        const int64_t y0 = r.y < 0 ? 0 : (r.y > static_cast<int64_t>(height) ? height : r.y);
        const int64_t xe = int64_t{r.x} + r.width, ye = int64_t{r.y} + r.height;
        const int64_t x1 = xe < x0 ? x0 : (xe > static_cast<int64_t>(width) ? width : xe);
        const int64_t y1 = ye < y0 ? y0 : (ye > static_cast<int64_t>(height) ? height : ye);
        if (!send([&](Nv50PushBuffer& p) {
              return nv50_emit_scissor(p, 0, true, static_cast<uint32_t>(x0), static_cast<uint32_t>(x1), static_cast<uint32_t>(y0), static_cast<uint32_t>(y1));
            })) [[unlikely]]
          return false;
        break;
      }
      case graphics::RecordedCommandType::SetTopology:
        if (!primitive(c.topology, &topology)) [[unlikely]] return fail(Nv50GdFailure::Unsupported);
        break;
      case graphics::RecordedCommandType::Draw:
      case graphics::RecordedCommandType::DrawIndexed: {
        const bool indexed = c.type == graphics::RecordedCommandType::DrawIndexed;
        if (!in_pass || pipeline == nullptr) [[unlikely]] return fail(Nv50GdFailure::BadDraw);
        if (c.count == 0 || c.instance_count == 0) break;
        const Nv50GdPipelineState& ps = pipeline->state_;
        if ((textures_bound & ((1u << ps.texture_count) - 1u)) != ((1u << ps.texture_count) - 1u)) [[unlikely]]
          return fail(Nv50GdFailure::TextureRefused);
        if (!pipeline_sent) {
          const bool ok =
              send([&](Nv50PushBuffer& p) { return nv50_emit_linked_programs(p, classes_, ps.linked); }) &&
              send([&](Nv50PushBuffer& p) { return nv50_emit_blend(p, ps.blend); }) &&
              send([&](Nv50PushBuffer& p) { return nv50_emit_depth(p, ps.depth_test && pass_depth != nullptr, ps.depth_write && pass_depth != nullptr, ps.depth_func); }) &&
              send([&](Nv50PushBuffer& p) {
                const uint32_t cull[3] = {ps.cull ? 1u : 0u, ps.front_face, ps.cull_face};
                return p.increasing(kNv50Subc3d, d3::CULL_FACE_ENABLE, ArrayView<const uint32_t>(cull, 3)) ? S::Ok : S::Overflow;
              }) &&
              send([&](Nv50PushBuffer& p) { return p.single(kNv50Subc3d, d3::COLOR_MASK, ps.color_mask) ? S::Ok : S::Overflow; }) &&
              (ps.attrib_count == 0 ||
               send([&](Nv50PushBuffer& p) { return nv50_emit_vertex_attribs(p, ArrayView<const Nv50VertexAttrib>(ps.attribs, ps.attrib_count)); }));
          if (!ok) [[unlikely]] return false;
          pipeline_sent = true;
          buffers_sent = false;
        }
        if (!buffers_sent) {
          for (uint32_t s = 0; s < kNv50GdVertexBuffers; ++s) {
            Nv50VertexBuffer vb;
            vb.slot = s;
            vb.enable = (ps.slots_used & (1u << s)) != 0;
            if (vb.enable) {
              if (vertex[s].buffer == nullptr) [[unlikely]] return fail(Nv50GdFailure::BadDraw);
              vb.address = vertex[s].buffer->memory_.va + vertex[s].offset;
              vb.size = vertex[s].buffer->size_ - vertex[s].offset;
              vb.stride = ps.strides[s];
              vb.per_instance = ps.per_instance[s];
              vb.divisor = ps.divisor[s];
            }
            if (!send([&](Nv50PushBuffer& p) { return nv50_emit_vertex_buffer(p, vb); })) [[unlikely]] return false;
          }
          if (!send([](Nv50PushBuffer& p) { return nv50_emit_vertex_flush(p); })) [[unlikely]] return false;
          buffers_sent = true;
        }
        if (!indexed) {
          Nv50Draw draw;
          draw.primitive = topology;
          draw.first = c.first;
          draw.count = c.count;
          draw.instances = c.instance_count;
          draw.first_instance = c.first_instance;
          if (!send([&](Nv50PushBuffer& p) { return nv50_emit_draw(p, draw); })) [[unlikely]] return false;
        } else {
          if (index.buffer == nullptr) [[unlikely]] return fail(Nv50GdFailure::BadDraw);
          const uint64_t size = index_type == g::IndexType::Uint16 ? 2 : 4;
          const uint64_t available = (index.buffer->size_ - index.offset) / size;
          if (c.first > available || c.count > available - c.first) [[unlikely]] return fail(Nv50GdFailure::BadDraw);
          Nv50IndexBufferDraw draw;
          draw.primitive = topology;
          draw.address = index.buffer->memory_.va + index.offset;
          draw.size = index_type == g::IndexType::Uint16 ? Nv50IndexSize::U16 : Nv50IndexSize::U32;
          draw.first = c.first;
          draw.count = c.count;
          draw.base_vertex = c.vertex_offset;
          draw.instances = c.instance_count;
          draw.first_instance = c.first_instance;
          // The draw writes both the pushbuffer and the ring: it goes through the writer.
          if (!send([&](Nv50PushBuffer&) { return nv50_emit_draw_index_buffer(*writer_, draw); })) [[unlikely]] return false;
        }
        break;
      }
      default:
        // Queries, compute, stream output, resolves, copies, viewport and shading-rate arrays: features the device does not offer.
        return fail(Nv50GdFailure::Unsupported);
    }
  }
  if (in_pass) [[unlikely]] return fail(Nv50GdFailure::BadPass);
  return true;
}

}  // namespace hardware::nv_nv50

#endif  // NV50_GRAPHICS_DEVICE
