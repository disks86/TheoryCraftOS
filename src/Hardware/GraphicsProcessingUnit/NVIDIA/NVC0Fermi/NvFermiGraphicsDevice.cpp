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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiGraphicsDevice.hpp"

#if defined(NVF_GRAPHICS_DEVICE)
#include "Emulation/SoftFloat.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiClasses.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiCopy.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiPush.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiTexture.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaPreVoltaBackend.hpp"

namespace hardware::nv_fermi {

namespace g = graphics;
namespace sf = emulation::softfloat;
namespace mf = nv_memfifo;
namespace m = cls::fermi_a;
using S = NvFermiStatus;

namespace {

constexpr uint64_t kPage = 4096;
constexpr uint64_t kMiscBytes = kPage;
constexpr uint64_t kPoolBytes = kNvfTexturePoolBytes;                 // TIC at 0, TSC at kNvfTscPoolOffset (11.5 step 7)
constexpr uint32_t kPoolEntries = kNvfTscPoolOffset / kNvfTexEntryBytes;   // 2048 headers and 2048 samplers
constexpr uint32_t kSmallStream = 64;                                  // the most methods of the fixed-size streams below
constexpr uint32_t kOne = 0x3f800000u, kZero = 0, kHalf = 0x3f000000u;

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

constexpr uint64_t round_up(uint64_t value, uint64_t align) { return (value + align - 1) & ~(align - 1); }

// ---- Float bit patterns (the interface hands floats; nothing here computes with FP registers) ----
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
uint32_t f_from(uint32_t value) {
  sf::Env env;
  return static_cast<uint32_t>(sf::from_int(sf::Format::F32, value, env));
}
// A float as an integer clamped to [lo, hi], rounded down or up (NaN: lo).
int64_t f_to_int(uint32_t value, sf::Rounding mode, int64_t lo, int64_t hi) {
  sf::Env env;
  if (sf::is_nan(sf::Format::F32, value)) [[unlikely]] return lo;
  const int64_t v = static_cast<int32_t>(static_cast<uint32_t>(sf::to_integer_saturating(sf::Format::F32, value, mode, 32, false, 0, env)));
  return v < lo ? lo : v > hi ? hi : v;
}
// A float in fixed point with `fbits` fraction bits, signed, clamped (NaN: 0).
int64_t f_to_fixed(uint32_t value, uint32_t fbits, int64_t lo, int64_t hi) {
  sf::Env env;
  if (sf::is_nan(sf::Format::F32, value)) [[unlikely]] return 0;
  const int64_t v = static_cast<int32_t>(
      static_cast<uint32_t>(sf::to_integer_saturating(sf::Format::F32, value, sf::Rounding::NearestEven, 32, false, fbits, env)));
  return v < lo ? lo : v > hi ? hi : v;
}

// ---- Interface values to the unit's ----

// The interface's blend factors in its order (Zero, One, SrcColor, InvSrcColor, SrcAlpha, InvSrcAlpha, DstColor, InvDstColor, DstAlpha,
// InvDstAlpha, ...) as NvFermiBlendFactor (whose destination colour and alpha come in the other order); the dual-source ones are refused.
[[nodiscard]] bool blend_factor(g::BlendFactor f, NvFermiBlendFactor* out) {
  using F = NvFermiBlendFactor;
  static constexpr F kFactors[] = {F::Zero,          F::One,           F::SrcColor,         F::OneMinusSrcColor, F::SrcAlpha,
                                   F::OneMinusSrcAlpha, F::DstColor,   F::OneMinusDstColor, F::DstAlpha,         F::OneMinusDstAlpha,
                                   F::SrcAlphaSaturate, F::ConstantColor, F::OneMinusConstantColor, F::ConstantAlpha,
                                   F::OneMinusConstantAlpha};
  const uint32_t index = static_cast<uint32_t>(f);
  if (index >= sizeof(kFactors) / sizeof(kFactors[0])) [[unlikely]] return false;
  *out = kFactors[index];
  return true;
}
// Add, Subtract, ReverseSubtract, Min, Max: the same order on both sides.
NvFermiBlendOp blend_op(g::BlendOp op) {
  const uint32_t index = static_cast<uint32_t>(op);
  return index < kNvfBlendOps ? static_cast<NvFermiBlendOp>(index) : NvFermiBlendOp::Add;
}
// Never .. Always: the same order (Gallium's PIPE_FUNC_*) on both sides.
NvFermiCompare compare(g::CompareOp op) { return static_cast<NvFermiCompare>(static_cast<uint32_t>(op) & 7u); }

// SET_VERTEX_ATTRIBUTE_A COMPONENT_BIT_WIDTHS for one to four 32-bit floats.
[[nodiscard]] bool attribute_widths(g::VertexFormat f, uint32_t* out) {
  switch (f) {
    case g::VertexFormat::Float1: *out = m::kSetVertexAttributeA_ComponentBitWidths_R32; return true;
    case g::VertexFormat::Float2: *out = m::kSetVertexAttributeA_ComponentBitWidths_R32_G32; return true;
    case g::VertexFormat::Float3: *out = m::kSetVertexAttributeA_ComponentBitWidths_R32_G32_B32; return true;
    case g::VertexFormat::Float4: *out = m::kSetVertexAttributeA_ComponentBitWidths_R32_G32_B32_A32; return true;
    default: return false;
  }
}

[[nodiscard]] bool topology_of(g::PrimitiveTopology t, NvFermiTopology* out) {
  switch (t) {
    case g::PrimitiveTopology::TriangleList: *out = NvFermiTopology::Triangles; return true;
    case g::PrimitiveTopology::LineList: *out = NvFermiTopology::Lines; return true;
    case g::PrimitiveTopology::PointList: *out = NvFermiTopology::Points; return true;
    default: return false;
  }
}

uint8_t address_mode(g::AddressMode a) {
  switch (a) {
    case g::AddressMode::Repeat: return cls::tsc::k0_AddressU_WRAP;
    case g::AddressMode::ClampToEdge: return cls::tsc::k0_AddressU_CLAMP_TO_EDGE;
    case g::AddressMode::MirrorRepeat: return cls::tsc::k0_AddressU_MIRROR;
    case g::AddressMode::ClampToBorder: return cls::tsc::k0_AddressU_BORDER;
    case g::AddressMode::MirrorOnce: return cls::tsc::k0_AddressU_MIRROR_ONCE_CLAMP_TO_EDGE;
  }
  return cls::tsc::k0_AddressU_WRAP;
}

constexpr bool colour_format(g::Format f) { return f == g::Format::B8G8R8A8Unorm || f == g::Format::R8G8B8A8Unorm; }
// SET_COLOR_TARGET_FORMAT: B8G8R8A8 in memory is the little-endian word 0xAARRGGBB (A8R8G8B8), R8G8B8A8 is A8B8G8R8.
constexpr uint32_t target_format(g::Format f) {
  return f == g::Format::B8G8R8A8Unorm ? m::kSetColorTargetFormat_V_A8R8G8B8 : m::kSetColorTargetFormat_V_A8B8G8R8;
}
// The interface's 0xAARRGGBB pixel and the image's bytes: B8G8R8A8 keeps the word, R8G8B8A8 swaps red and blue.
constexpr uint32_t swap_red_blue(uint32_t p) { return (p & 0xff00ff00u) | ((p >> 16) & 0xffu) | ((p & 0xffu) << 16); }

void store32(ByteView bytes, uint64_t at, uint32_t value) {
  for (uint32_t k = 0; k < 4; ++k) bytes[at + k] = static_cast<uint8_t>(value >> (8 * k));
}
uint32_t load32(ConstByteView bytes, uint64_t at) {
  return uint32_t{bytes[at]} | uint32_t{bytes[at + 1]} << 8 | uint32_t{bytes[at + 2]} << 16 | uint32_t{bytes[at + 3]} << 24;
}

}  // namespace

const char* nvf_gd_failure_name(NvFermiGdFailure failure) {
  static constexpr const char* kNames[] = {"none",          "not ready",       "not recorded",  "bad pass",   "bad draw",
                                           "state refused", "texture refused", "out of memory", "gpu failed", "unsupported"};
  const uint32_t index = static_cast<uint32_t>(failure);
  return index < sizeof(kNames) / sizeof(kNames[0]) ? kNames[index] : "?";
}

bool NvFermiGdImage::read_pixels(ArrayView<uint32_t> out) { return device_.transfer_pixels(*this, out, ArrayView<const uint32_t>()); }
bool NvFermiGdImage::write_pixels(ArrayView<const uint32_t> pixels) { return device_.transfer_pixels(*this, ArrayView<uint32_t>(), pixels); }

// ---- Set-up ----

NvFermiGraphicsDevice::NvFermiGraphicsDevice(allocators::IAllocator& allocator, NvFermiDevice& device, INvFermiBar1Window& window,
                                             const NvFermiGdConfig& config)
    : allocator_(allocator), device_(device), window_(window), config_(config), queue_(allocator), words_(allocator),
      constant_words_(allocator), scratch_(allocator), buffers_(allocator), images_(allocator), modules_(allocator), pipelines_(allocator),
      recorders_(allocator) {}

bool NvFermiGraphicsDevice::init_fail(const char* step) {
  shutdown();
  status_ = step;
  return false;
}

bool NvFermiGraphicsDevice::lose(const char* message, uint32_t line) {
  lost_ = true;
  message_ = message;
  status_ = "lost";
  return fail(NvFermiGdFailure::GpuFailed, line);
}

bool NvFermiGraphicsDevice::map_cpu(uint64_t vram, uint64_t bytes, uint8_t kind, uint64_t* bar1, NvFermiMapped* mapped, ByteView* view) {
  const Optional<uint64_t> at = bar1_.allocate(bytes, kPage);
  if (!at.has_value()) [[unlikely]] return false;
  NvFermiMapping request;
  request.va = at.value();
  request.bytes = bytes;
  request.aperture = mf::NvMemFifoAperture::Vram;
  request.physical = vram;
  request.page_shift = 12;
  request.kind = kind;
  if (device_.map_bar1(request, mapped) != S::Ok) [[unlikely]] {
    (void)bar1_.release(at.value());
    return false;
  }
  const ByteView cpu = window_.bar1_view(at.value(), bytes);
  if (cpu.size() != bytes) [[unlikely]] {
    (void)device_.unmap_bar1(at.value(), bytes, *mapped);
    (void)bar1_.release(at.value());
    return false;
  }
  *bar1 = at.value();
  *view = cpu;
  return true;
}

void NvFermiGraphicsDevice::unmap_cpu(uint64_t bar1, uint64_t bytes, const NvFermiMapped& mapped) {
  (void)device_.unmap_bar1(bar1, bytes, mapped);
  (void)bar1_.release(bar1);
}

bool NvFermiGraphicsDevice::allocate_area(uint64_t bytes, uint64_t align, uint8_t kind, bool cpu, NvFermiGdArea& out) {
  if (bytes == 0 || bytes > pool_.bytes || !channel_live_) [[unlikely]] return false;
  const uint64_t a = align < kPage ? kPage : align;
  const uint64_t rounded = round_up(bytes, kPage);
  const Optional<uint64_t> vram = vram_.allocate(rounded, a);
  if (!vram.has_value()) [[unlikely]] return false;
  out.vram = vram.value();
  out.bytes = rounded;
  out.kind = kind;
  NvFermiMapping request;
  request.bytes = rounded;
  request.aperture = mf::NvMemFifoAperture::Vram;
  request.physical = out.vram;
  request.page_shift = 12;
  request.kind = kind;
  if (device_.map_channel(channel_, request, &out.gpu, &out.va) != S::Ok) [[unlikely]] {
    release_area(out);
    return false;
  }
  out.gpu_mapped = true;
  if (cpu) {
    if (!map_cpu(out.vram, rounded, kNvfKindPitch, &out.bar1, &out.bar1_map, &out.cpu)) [[unlikely]] {
      release_area(out);
      return false;
    }
    out.bar1_mapped = true;
  }
  return true;
}

void NvFermiGraphicsDevice::release_area(NvFermiGdArea& area) {
  if (area.bar1_mapped) unmap_cpu(area.bar1, area.bytes, area.bar1_map);
  if (area.gpu_mapped && channel_live_) (void)device_.unmap_channel(channel_, area.va, area.bytes, area.gpu);
  if (area.bytes != 0) (void)vram_.release(area.vram);
  area = NvFermiGdArea{};
}

bool NvFermiGraphicsDevice::initialize() {
  if (ready_ || pool_allocated_ || channel_live_) [[unlikely]] return false;
  failure_ = NvFermiGdFailure::None;
  lost_ = false;
  message_ = "";
  if (device_.tier() != NvFermiTier::Driving) [[unlikely]] return init_fail("the device does not drive");
  if (!device_.engines_up().gr) [[unlikely]] return init_fail("PGRAPH is not up (no context-switch firmware)");
  NvFermiScreenConfig screen;
  if (nvf_screen_classes(device_.chip(), &screen) != S::Ok || nvf_shader_generation(device_.chip(), &generation_) != S::Ok) [[unlikely]]
    return init_fail("no 3D class or shader generation for the chip");
  constexpr uint64_t kBlock = 128 * 1024;
  if (config_.pool_bytes < (uint64_t{8} << 20) || (config_.pool_bytes % kBlock) != 0 || config_.queue_methods < 1024 ||
      config_.queue_methods > (1u << 18) || config_.wait_us == 0 || (config_.bar1_start % kPage) != 0 ||
      config_.bar1_start < kNvfBar1Window || config_.bar1_bytes < (uint64_t{1} << 20) || (config_.bar1_bytes % kPage) != 0 ||
      config_.bar1_bytes > device_.bar1_bytes() || config_.bar1_start > device_.bar1_bytes() - config_.bar1_bytes) [[unlikely]]
    return init_fail("configuration out of range");
  NvFermiGrTopology topology;
  if (device_.gr_topology(&topology) != S::Ok || topology.tpc_total == 0) [[unlikely]] return init_fail("no PGRAPH topology");
  uint64_t local_size = 0;
  if (nvf_local_memory_size(kNvfGdLocalBytesPerThread, 0, kNvfTlsDefaultCstack, topology.tpc_total, &local_size) != S::Ok) [[unlikely]]
    return init_fail("local memory size");

  // The VRAM block and the BAR1 range.
  mf::NvMemFifoVramRequest request;
  request.bytes = config_.pool_bytes;
  request.page_bytes = kBlock;
  const Optional<mf::NvMemFifoVramBlock> block = device_.allocate_vram(request);
  if (!block.has_value()) [[unlikely]] return init_fail("no VRAM for the device");
  pool_ = block.value();
  pool_allocated_ = true;
  if (!vram_.reset(pool_.address, pool_.bytes) || !bar1_.reset(config_.bar1_start, config_.bar1_bytes)) [[unlikely]]
    return init_fail("allocator set-up");

  // The channel with its PGRAPH context (11.2), a push buffer for twice a full queue in words.
  NvFermiChannelConfig cc;
  cc.gpfifo_entries = 64;
  cc.push_bytes = static_cast<uint32_t>(round_up(uint64_t{config_.queue_methods} * 2 * 4 * 2, kPage));
  cc.graph = true;
  if (device_.create_channel(cc, &channel_) != S::Ok) [[unlikely]] return init_fail("no channel with a PGRAPH context");
  channel_live_ = true;

  // The areas of 11.5: misc (fence, runout, notifier), the code segment, the texture pool, the constants, local memory, the poly cache.
  if (!allocate_area(kMiscBytes, kPage, kNvfKindPitch, true, misc_) ||
      !allocate_area(kNvfCodeSegmentDefault, kNvfCodeSegmentAlign, kNvfKindPitch, true, code_) ||
      !allocate_area(kPoolBytes, kNvfTexturePoolAlign, kNvfKindPitch, true, pools_) ||
      !allocate_area(kNvfGdPushConstantBytes, kPage, kNvfKindPitch, false, constants_) ||
      !allocate_area(local_size, kNvfTlsAlign, kNvfKindPitch, false, local_) ||
      !allocate_area(kNvfPolyCacheBytes, kNvfPolyCacheAlign, kNvfKindPitch, false, poly_)) [[unlikely]]
    return init_fail("out of VRAM, BAR1 or address space for the channel areas");
  misc_.cpu.fill(0);
  code_.cpu.fill(0);
  pools_.cpu.fill(0);
  if (code_heap_.init(kNvfCodeSegmentDefault) != S::Ok) [[unlikely]] return init_fail("code heap");
  if (!queue_.reserve(config_.queue_methods) || !words_.reserve(uint64_t{config_.queue_methods} * 2)) [[unlikely]]
    return init_fail("out of memory for the queue");

  // The screen setup (11.5 steps 1-9), then c[1] of the vertex and pixel bind groups, run to the first fence.
  screen.notify_address = misc_.va + kNvfGdNotifyOffset;
  screen.code_address = code_.va;
  screen.runout_address = misc_.va + kNvfGdRunoutOffset;
  screen.local_address = local_.va;
  screen.local_size = local_.bytes;
  screen.poly_cache_address = poly_.va;
  screen.texture_pool_address = pools_.va;
  const uint32_t setup = nvf_screen_setup_count(screen);
  if (setup == 0) [[unlikely]] return init_fail("the screen setup was refused");
  ready_ = true;   // send() and run() need it
  const uint64_t cb = constants_.va;
  const bool sent =
      send(setup, [&](ArrayView<NvFermiPushMethod> out, uint32_t* n) { return nvf_screen_setup_methods(screen, out, n); }) &&
      send(kSmallStream, [&](ArrayView<NvFermiPushMethod> out, uint32_t* n) {
        return nvf_3d_constant_buffer_methods(kNvfGdVertexGroup, kNvfGdConstantSlot, cb, kNvfGdPushConstantBytes, out, n);
      }) &&
      send(kSmallStream, [&](ArrayView<NvFermiPushMethod> out, uint32_t* n) {
        return nvf_3d_constant_buffer_methods(kNvfGdPixelGroup, kNvfGdConstantSlot, cb, kNvfGdPushConstantBytes, out, n);
      }) &&
      run();
  if (!sent) [[unlikely]] {
    ready_ = false;
    return init_fail("the screen setup did not run");
  }
  failure_ = NvFermiGdFailure::None;
  status_ = "ready";
  return true;
}

void NvFermiGraphicsDevice::shutdown() {
  const bool was = ready_ || pool_allocated_ || channel_live_;
  ready_ = false;
  // A device that no longer drives has taken its channels and memory back with its stop: only the bookkeeping goes.
  const bool forget = device_.tier() != NvFermiTier::Driving;
  if (forget) channel_live_ = false;
  // The channel first (10.11: disabled and off the runlist, its context given back), so the GPU reads none of the memory given back below.
  if (channel_live_) (void)device_.destroy_channel(channel_);
  const bool had_channel = channel_live_;
  channel_live_ = false;
  recorders_.clear();
  modules_.clear();
  pipelines_.clear();
  // Without the channel the channel mappings went with it; the BAR1 mappings stay the device's to give back.
  const auto drop = [&](NvFermiGdArea& area) {
    if (area.bar1_mapped && !forget) unmap_cpu(area.bar1, area.bytes, area.bar1_map);
    area = NvFermiGdArea{};
  };
  {
    ObjectCursor cursor;
    for (bool more = images_.first(&cursor); more; more = images_.next(&cursor)) drop(images_.element(cursor)->area_);
    images_.clear();
  }
  {
    ObjectCursor cursor;
    for (bool more = buffers_.first(&cursor); more; more = buffers_.next(&cursor)) drop(buffers_.element(cursor)->area_);
    buffers_.clear();
  }
  NvFermiGdArea* const areas[] = {&misc_, &code_, &pools_, &constants_, &local_, &poly_};
  for (NvFermiGdArea* a : areas) drop(*a);
  (void)had_channel;
  present_valid_ = false;
  present_map_ = NvFermiMapped{};
  if (pool_allocated_ && !forget) (void)device_.release_vram(pool_.address);
  pool_allocated_ = false;
  pool_ = mf::NvMemFifoVramBlock{};
  code_heap_ = NvFermiCodeHeap{};
  queue_.clear();
  queue_.shrink_to_fit();
  words_.clear();
  words_.shrink_to_fit();
  constant_words_.clear();
  constant_words_.shrink_to_fit();
  scratch_.clear();
  scratch_.shrink_to_fit();
  sequence_ = 0;
  code_dirty_ = false;
  if (was) status_ = "shut down";
}

// ---- Submission ----

template <typename Emit>
bool NvFermiGraphicsDevice::send(uint32_t max, Emit&& emit) {
  if (!usable()) [[unlikely]] return fail(NvFermiGdFailure::NotReady);
  if (max > config_.queue_methods) [[unlikely]] {
    message_ = "a command does not fit an empty queue";
    return fail(NvFermiGdFailure::StateRefused);
  }
  // Room for `max` more and for the fence (kSmallStream): otherwise run what is queued first.
  if (queue_.count() + max + kSmallStream > config_.queue_methods && !run()) [[unlikely]] return false;
  const uint64_t mark = queue_.count();
  if (!queue_.resize(mark + max)) [[unlikely]] return fail(NvFermiGdFailure::OutOfMemory);
  uint32_t n = 0;
  const S status = emit(queue_.view().subview(mark, max), &n);
  if (status != S::Ok || n > max) [[unlikely]] {
    (void)queue_.resize(mark);
    message_ = nvf_status_name(status);
    return fail(NvFermiGdFailure::StateRefused);
  }
  (void)queue_.resize(mark + n);
  return true;
}

template <typename Emit>
bool NvFermiGraphicsDevice::send_on(uint8_t subchannel, uint32_t max, Emit&& emit) {
  if (!scratch_.resize(max)) [[unlikely]] return fail(NvFermiGdFailure::OutOfMemory);
  return send(max, [&](ArrayView<NvFermiPushMethod> out, uint32_t* n) {
    uint32_t count = 0;
    const S status = emit(scratch_.view(), &count);
    if (status != S::Ok) [[unlikely]] return status;
    for (uint32_t i = 0; i < count; ++i) out[i] = NvFermiPushMethod{scratch_[i].method, scratch_[i].value, subchannel};
    *n = count;
    return S::Ok;
  });
}

bool NvFermiGraphicsDevice::run() {
  if (!usable()) [[unlikely]] return fail(NvFermiGdFailure::NotReady);
  if (queue_.count() == 0) return true;
  // The 3D fence after everything queued (send keeps room for it).
  const uint32_t payload = sequence_ + 1;
  const uint64_t mark = queue_.count();
  uint32_t n = 0;
  if (!queue_.resize(mark + kSmallStream) ||
      nvf_3d_fence_methods(misc_.va + kNvfGdFenceOffset, payload, queue_.view().subview(mark, kSmallStream), &n) != S::Ok) [[unlikely]] {
    (void)queue_.resize(mark);
    message_ = "the fence does not fit";
    return fail(NvFermiGdFailure::StateRefused);
  }
  (void)queue_.resize(mark + n);
  const ArrayView<const NvFermiPushMethod> methods = queue_.view();
  const uint32_t words = nvf_push_pack_count(methods);
  uint32_t packed = 0;
  if (words == 0 || !words_.resize(words) || nvf_push_pack(methods, words_.view(), &packed) != S::Ok) [[unlikely]] {
    queue_.clear();
    return lose("the queue could not be packed");
  }
  queue_.clear();
  // 9.5: what the CPU wrote through BAR1 (pool entries, code, the buffers) reaches VRAM before the GPU reads it.
  if (device_.bar_flush() != S::Ok) [[unlikely]] return lose("the BAR flush did not complete");
  NvFermiSubmission submission;
  submission.kernel = ArrayView<const uint32_t>(words_.view().data(), packed);
  uint64_t fence = 0;
  if (device_.submit(channel_, submission, &fence) != S::Ok) [[unlikely]] return lose("the submission was refused");
  sequence_ = payload;
  // The host fence's release waits for idle (10.10), so the 3D fence word is written when it signals.
  if (device_.wait_fence(channel_, fence, config_.wait_us) != driver::FenceStatus::Done) [[unlikely]]
    return lose("the fence did not arrive or the channel was killed");
  if (load32(misc_.cpu, kNvfGdFenceOffset) != payload) [[unlikely]] return lose("the 3D fence was not written");
  ++fences_;
  return true;
}

// ---- Resources ----

g::DeviceInfo NvFermiGraphicsDevice::info() const {
  g::DeviceInfo info{};
  info.name = "NVIDIA Fermi";
  info.kind = g::DeviceKind::Gpu;
  info.accelerated = true;
  info.max_push_constant_bytes = kNvfGdPushConstantBytes;
  info.features = g::kFeatureBlendState | g::kFeatureInstancing | g::kFeatureLines | g::kFeatureAddressModes;
  info.limits.vertex_attributes = g::kMaxVertexAttributes;
  info.limits.varyings = kNvfGdVaryings;
  info.limits.texture_units = kNvfGdTextureUnits;
  info.limits.color_targets = 1;
  info.limits.vertex_buffers = kNvfGdVertexBuffers;
  info.blend_constant = true;
  return info;
}

g::IBuffer* NvFermiGraphicsDevice::create_buffer(uint64_t size, uint32_t usage) {
  constexpr uint32_t kOffered = g::kBufferVertex | g::kBufferIndex | g::kBufferGpuOnly;
  if (!usable() || size == 0 || (usage & ~kOffered) != 0) [[unlikely]] return nullptr;
  NvFermiGdBuffer* buffer = buffers_.emplace(size, usage);
  if (buffer == nullptr) [[unlikely]] return nullptr;
  if (!allocate_area(size, kPage, kNvfKindPitch, true, buffer->area_)) [[unlikely]] {
    message_ = "out of VRAM, BAR1 or address space for the buffer";
    (void)buffers_.erase(buffer);
    return nullptr;
  }
  buffer->area_.cpu.fill(0);
  return buffer;
}

void NvFermiGraphicsDevice::destroy_buffer(g::IBuffer* buffer) {
  NvFermiGdBuffer* b = owned(buffers_, buffer);
  if (b == nullptr) return;
  release_area(b->area_);
  (void)buffers_.erase(b);
}

void NvFermiGraphicsDevice::release_image(NvFermiGdImage& image) { release_area(image.area_); }

g::IImage* NvFermiGraphicsDevice::create_image(const g::ImageDesc& desc) {
  if (!usable()) [[unlikely]] return nullptr;
  const bool depth = desc.format == g::Format::D32Float;
  constexpr uint32_t kColourUsage = g::kImageColorAttachment | g::kImagePresent | g::kImageSampled;
  const bool usage_ok = depth ? desc.usage == g::kImageDepthAttachment
                              : (desc.usage & ~kColourUsage) == 0 && desc.usage != 0 &&
                                    ((desc.usage & g::kImagePresent) == 0 || desc.format == g::Format::B8G8R8A8Unorm);
  if ((!depth && !colour_format(desc.format)) || !usage_ok || desc.stencil || desc.mip_levels != 1 || desc.kind != g::TextureKind::Texture2D ||
      desc.layers != 1 || desc.samples != 1 || desc.centre_samples || desc.extent.width == 0 || desc.extent.height == 0 ||
      desc.extent.width > kNvfGdMaxDimension || desc.extent.height > kNvfGdMaxDimension) [[unlikely]]
    return nullptr;
  NvFermiGdImage* image = images_.emplace(*this, desc);
  if (image == nullptr) [[unlikely]] return nullptr;
  // 9.4: rows of whole GOBs, the rows rounded to whole blocks; the block height Mesa's choice for the height.
  if (nvf_bl_layout(desc.extent.width, desc.extent.height, 1, 4, 1, 1, false, &image->layout_) != S::Ok ||
      !allocate_area(image->layout_.size, kNvf3dGobBytes, depth ? kNvfKindZ32f : kNvfKindGeneric, false, image->area_)) [[unlikely]] {
    message_ = "out of VRAM or address space for the image";
    (void)images_.erase(image);
    return nullptr;
  }
  return image;
}

void NvFermiGraphicsDevice::destroy_image(g::IImage* image) {
  NvFermiGdImage* i = owned(images_, image);
  if (i == nullptr) return;
  release_image(*i);
  (void)images_.erase(i);
}

namespace {
// The interface's pixels as bytes, for the block-linear copies: the one place a pixel view becomes a byte view. Safe: uint8_t may alias any
// object, the view covers exactly the words' storage, and it lives no longer than the call it is made for.
ByteView pixel_bytes(ArrayView<uint32_t> pixels) { return ByteView(reinterpret_cast<uint8_t*>(pixels.data()), pixels.size() * 4); }
}  // namespace

bool NvFermiGraphicsDevice::transfer_pixels(NvFermiGdImage& image, ArrayView<uint32_t> out, ArrayView<const uint32_t> in) {
  failure_ = NvFermiGdFailure::None;
  const bool reading = in.empty();
  const uint32_t width = image.desc_.extent.width, height = image.desc_.extent.height;
  const uint64_t count = uint64_t{width} * height;
  if (!usable()) [[unlikely]] return fail(NvFermiGdFailure::NotReady);
  if (image.depth() || (reading ? out.size() : in.size()) != count) [[unlikely]] return fail(NvFermiGdFailure::BadPass);
  // Every submit waited for its fence: the GPU is idle. The image through BAR1 with its own kind (9.4: plain GOBs).
  uint64_t bar1 = 0;
  NvFermiMapped mapped;
  ByteView view;
  if (!map_cpu(image.area_.vram, image.area_.bytes, image.area_.kind, &bar1, &mapped, &view)) [[unlikely]] {
    message_ = "no BAR1 room for the image";
    return fail(NvFermiGdFailure::OutOfMemory);
  }
  const bool swap = image.desc_.format == g::Format::R8G8B8A8Unorm;
  bool ok = true;
  if (reading) {
    ok = nvf_bl_load(image.layout_, 0, 0, 0, NvFermiGobLayout::Plain, view, pixel_bytes(out), width * 4) == S::Ok;
    if (ok && swap) {
      for (uint32_t& p : out) p = swap_red_blue(p);
    }
  } else {
    List<uint32_t> staged(allocator_);
    ok = staged.resize(count);
    if (ok) {
      for (uint64_t i = 0; i < count; ++i) staged[i] = swap ? swap_red_blue(in[i]) : in[i];
      ok = nvf_bl_store(image.layout_, 0, 0, 0, NvFermiGobLayout::Plain, pixel_bytes(staged.view()), width * 4, view) == S::Ok;
    }
    image.gpu_written_ = true;   // the texture caches may hold the old texels
  }
  unmap_cpu(bar1, image.area_.bytes, mapped);
  if (!ok) [[unlikely]] {
    message_ = "the pixels could not be copied";
    return fail(NvFermiGdFailure::OutOfMemory);
  }
  if (!reading && device_.bar_flush() != S::Ok) [[unlikely]] return lose("the BAR flush did not complete");
  return true;
}

// ---- Present ----

bool NvFermiGraphicsDevice::set_present_surface(const NvFermiGdPresentSurface& surface) {
  if (!usable()) [[unlikely]] return false;
  const uint64_t vram = device_.vram_bytes();
  const uint64_t bytes = uint64_t{surface.pitch} * surface.height;
  if (surface.width == 0 || surface.height == 0 || surface.width > kNvfGdMaxDimension || surface.height > kNvfGdMaxDimension ||
      (surface.pitch & 63) != 0 || surface.pitch < surface.width * 4 || (surface.vram_offset & 0xff) != 0 || surface.vram_offset > vram ||
      bytes > vram - surface.vram_offset) [[unlikely]]
    return false;
  if (present_valid_ && surface == present_) return true;
  // A pitch-kind mapping of the 4 KiB pages the surface covers (they belong to the display, not to this device's block).
  const uint64_t first = surface.vram_offset & ~(kPage - 1);
  const uint64_t span = round_up(surface.vram_offset + bytes, kPage) - first;
  NvFermiMapping request;
  request.bytes = span;
  request.aperture = mf::NvMemFifoAperture::Vram;
  request.physical = first;
  request.page_shift = 12;
  request.kind = kNvfKindPitch;
  NvFermiMapped mapped;
  uint64_t va = 0;
  if (device_.map_channel(channel_, request, &mapped, &va) != S::Ok) [[unlikely]] return false;
  if (present_valid_) (void)device_.unmap_channel(channel_, present_va_, present_span_, present_map_);
  present_map_ = mapped;
  present_va_ = va;
  present_first_ = first;
  present_span_ = span;
  present_ = surface;
  present_valid_ = true;
  return true;
}

bool NvFermiGraphicsDevice::present(g::IImage* image) {
  failure_ = NvFermiGdFailure::None;
  message_ = "";
  NvFermiGdImage* i = owned(images_, image);
  if (!usable()) [[unlikely]] return fail(NvFermiGdFailure::NotReady);
  if (i == nullptr || (i->desc_.usage & g::kImagePresent) == 0 || !present_valid_) [[unlikely]] return fail(NvFermiGdFailure::BadPass);
  NvFermiM2mfCopy copy;
  copy.src.address = i->va();
  copy.src.pitch = false;
  copy.src.width_bytes = i->desc_.extent.width * 4;
  copy.src.height = i->desc_.extent.height;
  copy.src.block_height = i->block_height();
  copy.dst.address = present_va_ + (present_.vram_offset - present_first_);
  copy.dst.pitch_bytes = present_.pitch;
  const uint32_t width = i->desc_.extent.width < present_.width ? i->desc_.extent.width : present_.width;
  copy.line_bytes = width * 4;
  copy.lines = i->desc_.extent.height < present_.height ? i->desc_.extent.height : present_.height;
  return send_on(kNvfSubcM2mf, kNvfM2mfCopyMaxMethods,
                 [&](ArrayView<NvFermiMethodWrite> out, uint32_t* n) { return nvf_m2mf_copy_methods(copy, out, n); }) &&
         run();
}

// ---- Programs and pipelines ----

g::IShaderModule* NvFermiGraphicsDevice::create_shader_module(const g::ShaderModuleDesc& desc) {
  message_ = "";
  // Sampler comparison constants, rasterizer-ordered access and the GL translator's conventions are features the device does not offer:
  // refused, not ignored.
  if (!usable() || desc.tgsi == nullptr || (desc.stage != g::ShaderStage::Vertex && desc.stage != g::ShaderStage::Fragment) ||
      desc.sampler_constants || desc.rasterizer_ordered || desc.tgsi_gl) [[unlikely]] {
    message_ = "only vertex and fragment modules with TGSI text, without the GL translator's conventions";
    return nullptr;
  }
  NvFermiGdShaderModule* module = modules_.emplace(allocator_, desc.stage);
  if (module == nullptr) [[unlikely]] return nullptr;
  const nv_isa::NvIsaPreVoltaBackend backend(allocator_, generation_);
  gpu::ShaderSource source;
  source.stage = desc.stage == g::ShaderStage::Vertex ? gpu::ShaderBackendStage::Vertex : gpu::ShaderBackendStage::Fragment;
  source.text = StringView(desc.tgsi);
  const gpu::ShaderError error = backend.compile(source, gpu::ShaderOptions{}, module->binary_);
  if (error != gpu::ShaderError::None || module->binary_.code.size() <= kNvfShaderHeaderBytes) [[unlikely]] {
    message_ = error != gpu::ShaderError::None ? "the program does not compile" : "empty program";
    (void)modules_.erase(module);
    return nullptr;
  }
  return module;
}

void NvFermiGraphicsDevice::destroy_shader_module(g::IShaderModule* module) {
  if (NvFermiGdShaderModule* mod = owned(modules_, module)) (void)modules_.erase(mod);
}

void NvFermiGraphicsDevice::release_pipeline_code(NvFermiGdPipeline& pipeline) {
  if (pipeline.vertex_placed_) (void)code_heap_.release(pipeline.state_.vertex.offset);
  if (pipeline.pixel_placed_) (void)code_heap_.release(pipeline.state_.pixel.offset);
  pipeline.vertex_placed_ = pipeline.pixel_placed_ = false;
}

bool NvFermiGraphicsDevice::place_program(const gpu::ShaderBinary& binary, uint32_t binding, NvFermi3dProgram* program) {
  const S status = nvf_upload_program(code_heap_, code_.cpu, binary, binding, program);
  if (status != S::Ok) [[unlikely]] {
    message_ = status == S::NoSpace ? "the code segment is full" : "the program could not be placed";
    return false;
  }
  // The local memory was sized for kNvfGdLocalBytesPerThread per thread and the default CRS (11.5 step 5).
  if (program->local_bytes > kNvfGdLocalBytesPerThread || program->crs_bytes > kNvfTlsDefaultCstack) [[unlikely]] {
    (void)code_heap_.release(program->offset);
    message_ = "the program needs more local memory than the device set up";
    return false;
  }
  return true;
}

g::IPipeline* NvFermiGraphicsDevice::create_graphics_pipeline(const g::GraphicsPipelineDesc& d) {
  message_ = "";
  if (!usable()) [[unlikely]] return nullptr;
  const NvFermiGdShaderModule* vs = owned(modules_, d.vertex_shader);
  const NvFermiGdShaderModule* fs = owned(modules_, d.fragment_shader);
  // What the device does not offer (DeviceInfo) is refused, never ignored.
  if (vs == nullptr || fs == nullptr || vs->stage_ != g::ShaderStage::Vertex || fs->stage_ != g::ShaderStage::Fragment ||
      d.geometry_shader != nullptr || d.hull_shader != nullptr || d.domain_shader != nullptr || d.stream_output_count != 0 ||
      d.stencil.enable || d.multisample || d.alpha_to_coverage || d.independent_blend || d.color_target_count != 1 || d.clip_distances != 0 ||
      d.cull_distances != 0 || d.conservative || d.fill_mode != g::FillMode::Solid || d.logic_op_enable || d.forced_samples != 0 ||
      d.provoking_last || d.separate_back_fill || d.separate_back_stencil || !d.depth_clip || d.depth_bias_modes != 0 ||
      d.vertex_stores || d.fragment_stores || d.texture_count > kNvfGdTextureUnits || d.attribute_count > g::kMaxVertexAttributes ||
      d.varying_count > kNvfGdVaryings || d.blend.uses_dual_source()) [[unlikely]] {
    message_ = "a pipeline feature the device does not offer";
    return nullptr;
  }
  NvFermiGdPipelineState state;
  // Vertex input: every attribute inactive (reads 0, 0, 0, 1) unless the pipeline feeds it; per-instance stepping belongs to the stream.
  for (NvFermi3dVertexAttribute& a : state.attributes) {
    a.active = false;
    a.widths = m::kSetVertexAttributeA_ComponentBitWidths_R32_G32_B32_A32;
    a.type = m::kSetVertexAttributeA_NumericalType_NUM_FLOAT;
  }
  for (uint32_t a = 0; a < d.attribute_count; ++a) {
    const g::VertexAttribute& in = d.attributes[a];
    uint32_t widths = 0;
    if (in.location >= g::kMaxVertexAttributes || in.slot >= kNvfGdVertexBuffers || !attribute_widths(in.format, &widths) ||
        in.offset >= (1u << 14) || (in.per_instance && in.step_rate == 0)) [[unlikely]] {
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
    NvFermi3dVertexAttribute& out = state.attributes[in.location];
    out.active = true;
    out.stream = in.slot;
    out.offset = in.offset;
    out.widths = widths;
    out.type = m::kSetVertexAttributeA_NumericalType_NUM_FLOAT;
  }
  for (uint32_t s = 0; s < kNvfGdVertexBuffers; ++s) {
    state.strides[s] = s == 0 ? d.vertex_stride : d.slot_strides[s];
    if ((state.slots_used & (1u << s)) != 0 && state.strides[s] > 0xfff) [[unlikely]] {
      message_ = "a vertex stride above 4095 bytes";
      return nullptr;
    }
  }
  // Blending: the custom state, or the interface's source-over (alpha_blend), or none.
  g::BlendState blend = d.blend;
  if (!blend.custom) {
    blend = g::BlendState{};
    blend.enable = d.alpha_blend;
    blend.src_color = blend.src_alpha = g::BlendFactor::SrcAlpha;
    blend.dst_color = blend.dst_alpha = g::BlendFactor::InvSrcAlpha;
  }
  NvFermi3dBlend& b = state.blend;
  b.enable_mask = blend.enable ? 1u : 0u;
  if (!blend_factor(blend.src_color, &b.color_src) || !blend_factor(blend.dst_color, &b.color_dst) ||
      !blend_factor(blend.src_alpha, &b.alpha_src) || !blend_factor(blend.dst_alpha, &b.alpha_dst)) [[unlikely]] {
    message_ = "a blend factor the device does not offer";
    return nullptr;
  }
  b.color_op = blend_op(blend.color_op);
  b.alpha_op = blend_op(blend.alpha_op);
  for (uint32_t c = 0; c < 4; ++c) b.constant[c] = bits_of(blend.constant[c]);
  state.color_mask = blend.write_mask & 0xfu;   // SET_CT_WRITE: bit 0 R, 1 G, 2 B, 3 A, as the interface's mask
  state.depth_test = d.depth_test;
  state.depth_write = d.depth_write;
  state.depth_func = compare(d.depth_compare);
  // Culling: the interface's counter-clockwise (y down on screen) is the hardware's clockwise (the file comment).
  state.cull = d.cull_mode != g::CullMode::None;
  state.cull_face = d.cull_mode == g::CullMode::Front ? NvFermiCullFace::Front : NvFermiCullFace::Back;
  state.front_ccw = d.front_face != g::FrontFace::CounterClockwise;
  state.texture_count = d.texture_count;

  NvFermiGdPipeline* pipeline = pipelines_.emplace();
  if (pipeline == nullptr) [[unlikely]] return nullptr;
  if (!place_program(vs->binary_, kNvfGdVertexGroup, &state.vertex)) [[unlikely]] {
    (void)pipelines_.erase(pipeline);
    return nullptr;
  }
  pipeline->state_ = state;
  pipeline->vertex_placed_ = true;
  if (!place_program(fs->binary_, kNvfGdPixelGroup, &state.pixel)) [[unlikely]] {
    release_pipeline_code(*pipeline);
    (void)pipelines_.erase(pipeline);
    return nullptr;
  }
  pipeline->state_ = state;
  pipeline->pixel_placed_ = true;
  if (state.vertex.stage != NvFermi3dStage::Vertex || state.pixel.stage != NvFermi3dStage::Pixel) [[unlikely]] {
    message_ = "the programs are not a vertex and a pixel program";
    release_pipeline_code(*pipeline);
    (void)pipelines_.erase(pipeline);
    return nullptr;
  }
  code_dirty_ = true;
  return pipeline;
}

void NvFermiGraphicsDevice::destroy_pipeline(g::IPipeline* pipeline) {
  NvFermiGdPipeline* p = owned(pipelines_, pipeline);
  if (p == nullptr) return;
  release_pipeline_code(*p);
  (void)pipelines_.erase(p);
}

g::ICommandBuffer* NvFermiGraphicsDevice::create_command_buffer() {
  if (!usable()) [[unlikely]] return nullptr;
  return recorders_.emplace(allocator_, kNvfGdPushConstantBytes);
}

void NvFermiGraphicsDevice::destroy_command_buffer(g::ICommandBuffer* commands) {
  if (NvFermiGdCommands* r = owned(recorders_, commands)) (void)recorders_.erase(r);
}

bool NvFermiGraphicsDevice::submit(g::ICommandBuffer* commands) {
  failure_ = NvFermiGdFailure::None;
  failure_line_ = 0;
  message_ = "";
  if (!usable()) [[unlikely]] return fail(NvFermiGdFailure::NotReady);
  NvFermiGdCommands* recording = owned(recorders_, commands);
  if (recording == nullptr || !recording->end()) [[unlikely]] return fail(NvFermiGdFailure::NotRecorded);
  const bool replayed = replay(*recording);
  // Whatever was queued runs to its fence, also after a refused command (the GPU state stays consistent with what was sent).
  const bool ran = lost_ ? false : run();
  return replayed && ran;
}

// ---- Replay ----

bool NvFermiGraphicsDevice::bind_texture(uint32_t unit, NvFermiGdImage& image, const g::SamplerDesc& s, uint32_t* next_entry) {
  if (*next_entry >= kPoolEntries) {   // the pool is used up: start it again on an idle GPU
    if (!run()) [[unlikely]] return false;
    *next_entry = 0;
  }
  NvFermiTicDesc tic;
  tic.address = image.va();
  tic.width = image.desc_.extent.width;
  tic.height = image.desc_.extent.height;
  tic.tile_mode = nvf_tile_mode_word(image.layout_.level[0].tile);
  if (image.desc_.format == g::Format::B8G8R8A8Unorm) {
    // Memory B, G, R, A read as A8B8G8R8 puts blue in R: swap the sources.
    tic.swizzle[0] = cls::tic::k0_XSource_IN_B;
    tic.swizzle[2] = cls::tic::k0_XSource_IN_R;
  }
  NvFermiTscDesc tsc;
  tsc.address_u = address_mode(s.address_u);
  tsc.address_v = address_mode(s.address_v);
  tsc.address_p = address_mode(s.address_v);   // 2D: P is not used
  tsc.mag_filter = s.filter == g::Filter::Linear ? cls::tsc::k1_MagFilter_MAG_LINEAR : cls::tsc::k1_MagFilter_MAG_POINT;
  tsc.min_filter = s.filter == g::Filter::Linear ? cls::tsc::k1_MinFilter_MIN_LINEAR : cls::tsc::k1_MinFilter_MIN_POINT;
  tsc.mip_filter = s.mip_filter == g::MipFilter::None      ? cls::tsc::k1_MipFilter_MIP_NONE
                   : s.mip_filter == g::MipFilter::Nearest ? cls::tsc::k1_MipFilter_MIP_POINT
                                                           : cls::tsc::k1_MipFilter_MIP_LINEAR;
  tsc.lod_bias = static_cast<int16_t>(f_to_fixed(bits_of(s.lod_bias), 8, -0x1000, 0xfff));
  tsc.min_lod = static_cast<uint16_t>(f_to_fixed(bits_of(s.min_lod), 8, 0, 0xfff));
  tsc.max_lod = static_cast<uint16_t>(f_to_fixed(bits_of(s.max_lod), 8, 0, 0xfff));
  if (tsc.max_lod < tsc.min_lod) tsc.max_lod = tsc.min_lod;
  const uint32_t rgb = s.border == g::BorderColor::OpaqueWhite ? kOne : kZero;
  const uint32_t alpha = s.border == g::BorderColor::TransparentBlack ? kZero : kOne;
  tsc.border[0] = tsc.border[1] = tsc.border[2] = rgb;
  tsc.border[3] = alpha;
  const uint8_t border_byte = s.border == g::BorderColor::OpaqueWhite ? 0xff : 0;
  tsc.srgb_border[0] = tsc.srgb_border[1] = tsc.srgb_border[2] = border_byte;
  uint32_t tic_words[kNvfTicWords] = {}, tsc_words[kNvfTscWords] = {};
  if (nvf_tic_encode(tic, tic_words) != S::Ok || nvf_tsc_encode(tsc, tsc_words) != S::Ok) [[unlikely]]
    return fail(NvFermiGdFailure::TextureRefused);
  const uint64_t tic_at = uint64_t{*next_entry} * kNvfTexEntryBytes, tsc_at = kNvfTscPoolOffset + uint64_t{*next_entry} * kNvfTexEntryBytes;
  for (uint32_t w = 0; w < kNvfTicWords; ++w) store32(pools_.cpu, tic_at + 4 * w, tic_words[w]);
  for (uint32_t w = 0; w < kNvfTscWords; ++w) store32(pools_.cpu, tsc_at + 4 * w, tsc_words[w]);
  const uint32_t entry = *next_entry;
  ++*next_entry;
  // SM 2.x: the texture and sampler of SAMP[i] are slot i (the ShaderIsa unit), in both stages' bind groups; then the caches.
  const bool sent =
      send_on(kNvfSubc3d, 2, [&](ArrayView<NvFermiMethodWrite> out, uint32_t* n) {
        return nvf_tex_bind_methods(kNvfGdVertexGroup, unit, entry, entry, out, n);
      }) &&
      send_on(kNvfSubc3d, 2, [&](ArrayView<NvFermiMethodWrite> out, uint32_t* n) {
        return nvf_tex_bind_methods(kNvfGdPixelGroup, unit, entry, entry, out, n);
      }) &&
      send_on(kNvfSubc3d, 4, [&](ArrayView<NvFermiMethodWrite> out, uint32_t* n) { return nvf_tex_invalidate_methods(out, n); });
  if (!sent) [[unlikely]] return false;
  image.gpu_written_ = false;
  return true;
}

bool NvFermiGraphicsDevice::replay(NvFermiGdCommands& recording) {
  const g::RecordedCommands list = recording.commands();
  const ConstByteView constants = recording.constants();
  uint32_t next_entry = 0;   // TIC / TSC entries taken in this submit (the GPU is idle at its start)
  bool in_pass = false;
  NvFermiGdImage* pass_color = nullptr;
  NvFermiGdImage* pass_depth = nullptr;
  const NvFermiGdPipeline* pipeline = nullptr;
  bool pipeline_sent = false, buffers_sent = false;
  struct Bound {
    NvFermiGdBuffer* buffer = nullptr;
    uint64_t offset = 0;
  };
  Bound vertex[kNvfGdVertexBuffers];
  Bound index;
  g::IndexType index_type = g::IndexType::Uint16;
  uint32_t textures_bound = 0;
  NvFermiGdImage* texture_image[kNvfGdTextureUnits] = {};
  NvFermiTopology topology = NvFermiTopology::Triangles;
  uint32_t width = 0, height = 0;
  const uint64_t cb = constants_.va;
  const auto stream = [&](uint32_t max, auto&& fn) { return send(max, fn); };

  for (const g::RecordedCommand c : list) {
    switch (c.type) {
      case g::RecordedCommandType::BeginRenderPass: {
        if (in_pass) [[unlikely]] return fail(NvFermiGdFailure::BadPass);
        const g::RenderPassBegin& pass = c.pass;
        pass_color = owned(images_, pass.color);
        pass_depth = owned(images_, pass.depth);
        bool extras = false;
        for (const g::IImage* extra : pass.extra_colors) extras |= extra != nullptr;
        // Layers and levels other than layer 0 of level 0 need kFeature2LayeredTargets / kFeature2MipmappedLayers (not offered).
        for (uint32_t t = 0; t <= g::kMaxColorTargets; ++t) extras |= pass.first_layer[t] != 0 || pass.layer_count[t] != 1 || pass.level[t] != 0;
        if ((pass.color != nullptr && pass_color == nullptr) || (pass.depth != nullptr && pass_depth == nullptr) ||
            (pass_color == nullptr && pass_depth == nullptr) || extras || pass.color_target_count > 1 ||
            (pass_color != nullptr && (pass_color->depth() || (pass_color->desc_.usage & g::kImageColorAttachment) == 0)) ||
            (pass_depth != nullptr && !pass_depth->depth())) [[unlikely]]
          return fail(NvFermiGdFailure::BadPass);
        const g::Extent2D extent = pass_color != nullptr ? pass_color->desc_.extent : pass_depth->desc_.extent;
        if (pass_color != nullptr && pass_depth != nullptr &&
            (pass_depth->desc_.extent.width != extent.width || pass_depth->desc_.extent.height != extent.height)) [[unlikely]]
          return fail(NvFermiGdFailure::BadPass);
        for (const NvFermiGdImage* t : texture_image) {
          if (t != nullptr && (t == pass_color || t == pass_depth)) [[unlikely]] return fail(NvFermiGdFailure::BadPass);
        }
        width = extent.width;
        height = extent.height;
        NvFermi3dFramebuffer fb;
        fb.clip_width = width;
        fb.clip_height = height;
        if (pass_color != nullptr) {
          fb.color_count = 1;
          NvFermi3dColorTarget& rt = fb.color[0];
          rt.address = pass_color->va();
          rt.format = target_format(pass_color->desc_.format);
          rt.width = width;
          rt.height = height;
          rt.block_height_log2 = pass_color->block_height();
        }
        if (pass_depth != nullptr) {
          fb.depth_enable = true;
          fb.depth.address = pass_depth->va();
          fb.depth.format = m::kSetZtFormat_V_ZF32;
          fb.depth.width = width;
          fb.depth.height = height;
          fb.depth.block_height_log2 = pass_depth->block_height();
        }
        // The whole target: viewport 0 over it, the scissor of the whole target.
        NvFermi3dViewport viewport;
        const uint32_t w = f_from(width), h = f_from(height);
        viewport.scale[0] = f_mul(w, kHalf);
        viewport.scale[1] = f_mul(h, kHalf);
        viewport.scale[2] = kOne;
        viewport.offset[0] = viewport.scale[0];
        viewport.offset[1] = viewport.scale[1];
        viewport.offset[2] = kZero;
        viewport.width = width;
        viewport.height = height;
        const uint32_t fb_count = nvf_3d_framebuffer_count(fb);
        if (fb_count == 0 || !stream(fb_count, [&](ArrayView<NvFermiPushMethod> o, uint32_t* n) { return nvf_3d_framebuffer_methods(fb, o, n); }) ||
            !stream(kSmallStream, [&](ArrayView<NvFermiPushMethod> o, uint32_t* n) { return nvf_3d_viewport_methods(0, viewport, o, n); }) ||
            !stream(kSmallStream, [&](ArrayView<NvFermiPushMethod> o, uint32_t* n) {
              return nvf_3d_scissor_methods(0, true, 0, width, 0, height, o, n);
            })) [[unlikely]]
          return fb_count == 0 ? fail(NvFermiGdFailure::StateRefused) : false;
        NvFermi3dClear clear;
        if (pass.clear_color && pass_color != nullptr) {
          clear.color_mask = 0xf;
          clear.color[0] = bits_of(pass.clear_color_value.x);
          clear.color[1] = bits_of(pass.clear_color_value.y);
          clear.color[2] = bits_of(pass.clear_color_value.z);
          clear.color[3] = bits_of(pass.clear_color_value.w);
        }
        if (pass.clear_depth && pass_depth != nullptr) {
          clear.depth = true;
          clear.depth_value = bits_of(pass.clear_depth_value);
        }
        if ((clear.color_mask != 0 || clear.depth) &&
            !stream(kSmallStream, [&](ArrayView<NvFermiPushMethod> o, uint32_t* n) { return nvf_3d_clear_methods(clear, o, n); })) [[unlikely]]
          return false;
        if (pass_color != nullptr) pass_color->gpu_written_ = true;
        pipeline_sent = false;   // the depth state depends on the pass having a depth target
        in_pass = true;
        break;
      }
      case g::RecordedCommandType::EndRenderPass:
        if (!in_pass) [[unlikely]] return fail(NvFermiGdFailure::BadPass);
        in_pass = false;
        break;
      case g::RecordedCommandType::BindPipeline: {
        pipeline = owned(pipelines_, c.pipeline);
        if (pipeline == nullptr) [[unlikely]] return fail(NvFermiGdFailure::BadDraw);
        pipeline_sent = buffers_sent = false;
        break;
      }
      case g::RecordedCommandType::BindVertexBuffer: {
        if (c.unit >= kNvfGdVertexBuffers) [[unlikely]] return fail(NvFermiGdFailure::Unsupported);
        NvFermiGdBuffer* b = owned(buffers_, c.buffer);
        if (b == nullptr || c.offset >= b->size_) [[unlikely]] return fail(NvFermiGdFailure::BadDraw);
        vertex[c.unit] = Bound{b, c.offset};
        buffers_sent = false;
        break;
      }
      case g::RecordedCommandType::BindIndexBuffer: {
        NvFermiGdBuffer* b = owned(buffers_, c.buffer);
        const uint64_t size = c.index_type == g::IndexType::Uint16 ? 2 : 4;
        if (b == nullptr || c.offset >= b->size_ || (c.offset % size) != 0) [[unlikely]] return fail(NvFermiGdFailure::BadDraw);
        index = Bound{b, c.offset};
        index_type = c.index_type;
        break;
      }
      case g::RecordedCommandType::PushConstants: {
        if (c.constants_size == 0) break;
        ConstByteView bytes;
        if (!constants.try_subview(c.constants_offset, c.constants_size, &bytes) || c.constants_size > kNvfGdPushConstantBytes) [[unlikely]]
          return fail(NvFermiGdFailure::StateRefused);
        // Copied out as words (the recording's constants list also holds byte-sized parts); a last partial word is zero-padded.
        constant_words_.clear();
        for (uint64_t at = 0; at < bytes.size(); at += 4) {
          uint32_t word = 0;
          for (uint64_t k = 0; k < 4 && at + k < bytes.size(); ++k) word |= uint32_t{bytes[at + k]} << (8 * k);
          if (!constant_words_.push_back(word)) [[unlikely]] return fail(NvFermiGdFailure::OutOfMemory);
        }
        const ArrayView<const uint32_t> words = constant_words_.view();
        const uint32_t max = static_cast<uint32_t>(words.size()) + kSmallStream;
        if (!stream(max, [&](ArrayView<NvFermiPushMethod> o, uint32_t* n) {
              return nvf_3d_constant_load_methods(cb, kNvfGdPushConstantBytes, 0, words, o, n);
            })) [[unlikely]]
          return false;
        break;
      }
      case g::RecordedCommandType::BindTexture: {
        if (c.unit >= kNvfGdTextureUnits) [[unlikely]] return fail(NvFermiGdFailure::TextureRefused);
        NvFermiGdImage* image = owned(images_, c.image);
        const g::SamplerDesc& s = c.sampler;
        if (image == nullptr || image->depth() || (image->desc_.usage & g::kImageSampled) == 0 || s.stencil || s.unnormalized ||
            s.custom_border || s.reduction != g::SamplerReduction::Weighted || (s.separate_mag && s.mag_filter != s.filter) ||
            s.compare != g::CompareOp::Never || s.max_anisotropy > 1 || c.has_view) [[unlikely]]
          return fail(NvFermiGdFailure::TextureRefused);
        if (in_pass && image == pass_color) [[unlikely]] return fail(NvFermiGdFailure::BadPass);
        if (!bind_texture(c.unit, *image, s, &next_entry)) [[unlikely]] return false;
        textures_bound |= 1u << c.unit;
        texture_image[c.unit] = image;
        break;
      }
      case g::RecordedCommandType::SetViewport: {
        if (!in_pass) [[unlikely]] return fail(NvFermiGdFailure::BadPass);
        const g::Viewport& v = c.viewport;
        const uint32_t x = bits_of(v.x), y = bits_of(v.y), w = bits_of(v.width), h = bits_of(v.height);
        const uint32_t zmin = bits_of(v.min_depth), zmax = bits_of(v.max_depth);
        NvFermi3dViewport viewport;
        viewport.scale[0] = f_mul(w, kHalf);
        viewport.scale[1] = f_mul(h, kHalf);
        viewport.scale[2] = f_sub(zmax, zmin);
        viewport.offset[0] = f_add(x, viewport.scale[0]);
        viewport.offset[1] = f_add(y, viewport.scale[1]);
        viewport.offset[2] = zmin;
        // The clip rectangle: the viewport's pixels, inside the target.
        const int64_t x0 = f_to_int(x, sf::Rounding::Down, 0, width), y0 = f_to_int(y, sf::Rounding::Down, 0, height);
        const int64_t x1 = f_to_int(f_add(x, w), sf::Rounding::Up, x0, width), y1 = f_to_int(f_add(y, h), sf::Rounding::Up, y0, height);
        viewport.x = static_cast<uint32_t>(x0);
        viewport.y = static_cast<uint32_t>(y0);
        viewport.width = static_cast<uint32_t>(x1 - x0);
        viewport.height = static_cast<uint32_t>(y1 - y0);
        viewport.min_z = zmin;
        viewport.max_z = zmax;
        if (!stream(kSmallStream, [&](ArrayView<NvFermiPushMethod> o, uint32_t* n) { return nvf_3d_viewport_methods(0, viewport, o, n); }))
            [[unlikely]]
          return false;
        break;
      }
      case g::RecordedCommandType::SetScissor: {
        if (!in_pass) [[unlikely]] return fail(NvFermiGdFailure::BadPass);
        const g::Rect2D& r = c.scissor;
        const int64_t x0 = r.x < 0 ? 0 : (r.x > static_cast<int64_t>(width) ? width : r.x);
        const int64_t y0 = r.y < 0 ? 0 : (r.y > static_cast<int64_t>(height) ? height : r.y);
        const int64_t xe = int64_t{r.x} + r.width, ye = int64_t{r.y} + r.height;
        const int64_t x1 = xe < x0 ? x0 : (xe > static_cast<int64_t>(width) ? width : xe);
        const int64_t y1 = ye < y0 ? y0 : (ye > static_cast<int64_t>(height) ? height : ye);
        if (!stream(kSmallStream, [&](ArrayView<NvFermiPushMethod> o, uint32_t* n) {
              return nvf_3d_scissor_methods(0, true, static_cast<uint32_t>(x0), static_cast<uint32_t>(x1), static_cast<uint32_t>(y0),
                                            static_cast<uint32_t>(y1), o, n);
            })) [[unlikely]]
          return false;
        break;
      }
      case g::RecordedCommandType::SetTopology:
        if (!topology_of(c.topology, &topology)) [[unlikely]] return fail(NvFermiGdFailure::Unsupported);
        break;
      case g::RecordedCommandType::Draw:
      case g::RecordedCommandType::DrawIndexed: {
        const bool indexed = c.type == g::RecordedCommandType::DrawIndexed;
        if (!in_pass || pipeline == nullptr) [[unlikely]] return fail(NvFermiGdFailure::BadDraw);
        if (c.count == 0 || c.instance_count == 0) break;
        if (c.instance_count > kNvf3dMaxInstances) [[unlikely]] return fail(NvFermiGdFailure::Unsupported);
        const NvFermiGdPipelineState& ps = pipeline->state_;
        const uint32_t needed = (1u << ps.texture_count) - 1u;
        if ((textures_bound & needed) != needed) [[unlikely]] return fail(NvFermiGdFailure::TextureRefused);
        if (code_dirty_) {
          if (!stream(kSmallStream, [](ArrayView<NvFermiPushMethod> o, uint32_t* n) { return nvf_3d_invalidate_shader_methods(o, n); }))
              [[unlikely]]
            return false;
          code_dirty_ = false;
        }
        if (!pipeline_sent) {
          const bool depth = pass_depth != nullptr;
          const bool ok =
              stream(kSmallStream, [&](ArrayView<NvFermiPushMethod> o, uint32_t* n) { return nvf_3d_program_methods(ps.vertex, o, n); }) &&
              stream(kSmallStream, [&](ArrayView<NvFermiPushMethod> o, uint32_t* n) { return nvf_3d_program_methods(ps.pixel, o, n); }) &&
              stream(kSmallStream, [&](ArrayView<NvFermiPushMethod> o, uint32_t* n) { return nvf_3d_blend_methods(ps.blend, o, n); }) &&
              stream(kSmallStream, [&](ArrayView<NvFermiPushMethod> o, uint32_t* n) {
                return nvf_3d_depth_methods(ps.depth_test && depth, ps.depth_write && depth, ps.depth_func, o, n);
              }) &&
              stream(kSmallStream, [&](ArrayView<NvFermiPushMethod> o, uint32_t* n) {
                return nvf_3d_cull_methods(ps.cull, ps.front_ccw, ps.cull_face, o, n);
              }) &&
              stream(kSmallStream, [&](ArrayView<NvFermiPushMethod> o, uint32_t* n) { return nvf_3d_color_write_methods(0, ps.color_mask, o, n); }) &&
              stream(kSmallStream, [&](ArrayView<NvFermiPushMethod> o, uint32_t* n) {
                return nvf_3d_vertex_attribute_methods(ArrayView<const NvFermi3dVertexAttribute>(ps.attributes, g::kMaxVertexAttributes), o, n);
              });
          if (!ok) [[unlikely]] return false;
          pipeline_sent = true;
          buffers_sent = false;
        }
        if (!buffers_sent) {
          for (uint32_t s = 0; s < kNvfGdVertexBuffers; ++s) {
            NvFermi3dVertexStream vs;
            vs.index = s;
            vs.enable = (ps.slots_used & (1u << s)) != 0;
            if (vs.enable) {
              if (vertex[s].buffer == nullptr) [[unlikely]] return fail(NvFermiGdFailure::BadDraw);
              vs.address = vertex[s].buffer->va() + vertex[s].offset;
              vs.limit = vertex[s].buffer->va() + vertex[s].buffer->size_ - 1;
              vs.stride = ps.strides[s];
              vs.instanced = ps.per_instance[s];
              vs.divisor = ps.divisor[s];
            }
            if (!stream(kSmallStream, [&](ArrayView<NvFermiPushMethod> o, uint32_t* n) { return nvf_3d_vertex_stream_methods(vs, o, n); }))
                [[unlikely]]
              return false;
          }
          buffers_sent = true;
        }
        if (!indexed) {
          NvFermi3dDraw draw;
          draw.topology = topology;
          draw.first = c.first;
          draw.count = c.count;
          draw.instances = c.instance_count;
          draw.first_instance = c.first_instance;
          const uint32_t n_methods = nvf_3d_draw_count(draw);
          if (n_methods == 0) [[unlikely]] return fail(NvFermiGdFailure::BadDraw);
          if (!stream(n_methods, [&](ArrayView<NvFermiPushMethod> o, uint32_t* n) { return nvf_3d_draw_methods(draw, o, n); })) [[unlikely]]
            return false;
        } else {
          if (index.buffer == nullptr) [[unlikely]] return fail(NvFermiGdFailure::BadDraw);
          const uint64_t size = index_type == g::IndexType::Uint16 ? 2 : 4;
          const uint64_t available = (index.buffer->size_ - index.offset) / size;
          if (c.first > available || c.count > available - c.first) [[unlikely]] return fail(NvFermiGdFailure::BadDraw);
          NvFermi3dIndexedDraw draw;
          draw.topology = topology;
          draw.address = index.buffer->va() + index.offset;
          draw.limit = index.buffer->va() + index.buffer->size_ - 1;
          draw.size = index_type == g::IndexType::Uint16 ? NvFermiIndexSize::U16 : NvFermiIndexSize::U32;
          draw.first = c.first;
          draw.count = c.count;
          draw.vertex_offset = c.vertex_offset;
          draw.instances = c.instance_count;
          draw.first_instance = c.first_instance;
          const uint32_t n_methods = nvf_3d_indexed_draw_count(draw);
          if (n_methods == 0) [[unlikely]] return fail(NvFermiGdFailure::BadDraw);
          if (!stream(n_methods, [&](ArrayView<NvFermiPushMethod> o, uint32_t* n) { return nvf_3d_indexed_draw_methods(draw, o, n); }))
              [[unlikely]]
            return false;
        }
        if (pass_color != nullptr) pass_color->gpu_written_ = true;
        break;
      }
      default:
        // Queries, compute, stream output, resolves, copies, viewport and shading-rate arrays: features the device does not offer.
        return fail(NvFermiGdFailure::Unsupported);
    }
  }
  if (in_pass) [[unlikely]] return fail(NvFermiGdFailure::BadPass);
  return true;
}

}  // namespace hardware::nv_fermi

#endif  // NVF_GRAPHICS_DEVICE
