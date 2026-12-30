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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerGraphicsDevice.hpp"

#if defined(NVK_GRAPHICS_DEVICE)
#include "Emulation/SoftFloat.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerShaders.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaPreVoltaBackend.hpp"

namespace hardware::nv_kepler {

namespace g = graphics;
namespace sf = emulation::softfloat;
namespace mf = nv_memfifo;
namespace m = mthd::a097;
namespace th = texhead;
using S = NvKeplerStatus;

namespace {

constexpr uint64_t kPage = 4096;
constexpr uint32_t kFenceReserve = 16;            // words kept free at the end of a push segment for the fence (SET_REPORT_SEMAPHORE_A-D)
constexpr uint32_t kGraphicsFence = 0x00;         // the lanes' fence words in the misc area
constexpr uint32_t kCopyFence = 0x10;
constexpr uint32_t kCopyProbeSource = 0x40;       // initialize()'s first copy: four bytes from here ...
constexpr uint32_t kCopyProbeTarget = 0x80;       // ... to here
constexpr uint32_t kCopyProbeValue = 0x4b455043u; // "CPEK"
constexpr uint64_t kTscPool = uint64_t{kNvKeplerGdPoolEntries} * kNvKeplerTicBytes;   // the TSC pool follows the TIC pool
constexpr uint64_t kHandleBuffer = kNvKeplerGdPushConstantBytes;                       // c[2] follows c[1] in the constants area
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

// ---- Interface values to method values ----

// SET_BLEND_* coefficients (the OGL forms, NVE0Kepler.Methods3D.md) in the interface's order; the dual-source ones are refused.
[[nodiscard]] bool blend_factor(g::BlendFactor f, uint32_t* out) {
  static constexpr uint32_t kFactors[] = {
      m::kSetBlendColorSourceCoeff_V_OglZero,          m::kSetBlendColorSourceCoeff_V_OglOne,
      m::kSetBlendColorSourceCoeff_V_OglSrcColor,      m::kSetBlendColorSourceCoeff_V_OglOneMinusSrcColor,
      m::kSetBlendColorSourceCoeff_V_OglSrcAlpha,      m::kSetBlendColorSourceCoeff_V_OglOneMinusSrcAlpha,
      m::kSetBlendColorSourceCoeff_V_OglDstColor,      m::kSetBlendColorSourceCoeff_V_OglOneMinusDstColor,
      m::kSetBlendColorSourceCoeff_V_OglDstAlpha,      m::kSetBlendColorSourceCoeff_V_OglOneMinusDstAlpha,
      m::kSetBlendColorSourceCoeff_V_OglSrcAlphaSaturate, m::kSetBlendColorSourceCoeff_V_OglConstantColor,
      m::kSetBlendColorSourceCoeff_V_OglOneMinusConstantColor, m::kSetBlendColorSourceCoeff_V_OglConstantAlpha,
      m::kSetBlendColorSourceCoeff_V_OglOneMinusConstantAlpha};
  const uint32_t index = static_cast<uint32_t>(f);
  if (index >= sizeof(kFactors) / sizeof(kFactors[0])) [[unlikely]] return false;
  *out = kFactors[index];
  return true;
}
// The blend equations (OGL_FUNC_ADD, SUBTRACT, REVERSE_SUBTRACT, MIN, MAX).
uint32_t blend_equation(g::BlendOp op) {
  static constexpr uint32_t kOps[] = {0x8006, 0x800a, 0x800b, 0x8007, 0x8008};
  const uint32_t index = static_cast<uint32_t>(op);
  return index < 5 ? kOps[index] : 0x8006;
}
// SET_DEPTH_FUNC OGL_NEVER 0x200 .. OGL_ALWAYS 0x207 in the interface's order.
constexpr uint32_t depth_func(g::CompareOp op) { return m::kSetDepthFunc_V_OglNever | (static_cast<uint32_t>(op) & 7u); }

// SET_VERTEX_ATTRIBUTE_A COMPONENT_BIT_WIDTHS for one to four 32-bit floats.
[[nodiscard]] bool attribute_widths(g::VertexFormat f, uint32_t* out) {
  switch (f) {
    case g::VertexFormat::Float1: *out = m::kSetVertexAttributeA_ComponentBitWidths_R32; return true;
    case g::VertexFormat::Float2: *out = m::kSetVertexAttributeA_ComponentBitWidths_R32G32; return true;
    case g::VertexFormat::Float3: *out = m::kSetVertexAttributeA_ComponentBitWidths_R32G32B32; return true;
    case g::VertexFormat::Float4: *out = m::kSetVertexAttributeA_ComponentBitWidths_R32G32B32A32; return true;
    default: return false;
  }
}

// BEGIN OP of a topology the device offers.
[[nodiscard]] bool primitive(g::PrimitiveTopology t, uint32_t* out) {
  switch (t) {
    case g::PrimitiveTopology::TriangleList: *out = 4; return true;   // TRIANGLES
    case g::PrimitiveTopology::LineList: *out = 1; return true;       // LINES
    case g::PrimitiveTopology::PointList: *out = 0; return true;      // POINTS
    default: return false;
  }
}

uint32_t address_mode(g::AddressMode a) {
  switch (a) {
    case g::AddressMode::Repeat: return th::kTexsamp0_AddressU_Wrap;
    case g::AddressMode::ClampToEdge: return th::kTexsamp0_AddressU_ClampToEdge;
    case g::AddressMode::MirrorRepeat: return th::kTexsamp0_AddressU_Mirror;
    case g::AddressMode::ClampToBorder: return th::kTexsamp0_AddressU_Border;
    case g::AddressMode::MirrorOnce: return th::kTexsamp0_AddressU_MirrorOnceClampToEdge;
  }
  return th::kTexsamp0_AddressU_Wrap;
}

constexpr bool colour_format(g::Format f) { return f == g::Format::B8G8R8A8Unorm || f == g::Format::R8G8B8A8Unorm; }
// SET_COLOR_TARGET_FORMAT: B8G8R8A8 in memory is the little-endian word 0xAARRGGBB (A8R8G8B8), R8G8B8A8 is A8B8G8R8.
constexpr uint32_t target_format(g::Format f) {
  return f == g::Format::B8G8R8A8Unorm ? m::kSetColorTargetFormat_V_A8r8g8b8 : m::kSetColorTargetFormat_V_A8b8g8r8;
}
// The interface's 0xAARRGGBB pixel and the image's bytes: B8G8R8A8 keeps the word, R8G8B8A8 swaps red and blue.
constexpr uint32_t swap_red_blue(uint32_t p) { return (p & 0xff00ff00u) | ((p >> 16) & 0xffu) | ((p & 0xffu) << 16); }

uint32_t load32(ConstByteView bytes, uint64_t at) {
  return uint32_t{bytes[at]} | uint32_t{bytes[at + 1]} << 8 | uint32_t{bytes[at + 2]} << 16 | uint32_t{bytes[at + 3]} << 24;
}
void store32(ByteView bytes, uint64_t at, uint32_t value) {
  for (uint32_t k = 0; k < 4; ++k) bytes[at + k] = static_cast<uint8_t>(value >> (8 * k));
}

// 9.8: the block height (log2 GOBs) for a surface of `rows` rows: the smallest block that covers them, at most 16 GOBs (128 rows).
uint32_t block_height_for(uint32_t rows) {
  uint32_t h = 0;
  while (h < 4 && (8u << h) < rows) ++h;
  return h;
}

// A copy-engine side of an image (block linear, 9.8).
NvKeplerCeSurface image_surface(const NvKeplerGdImage& image, uint32_t first_row) {
  NvKeplerCeSurface s;
  s.address = image.va();
  s.layout = NvKeplerCeLayout::BlockLinear;
  s.block_height_log2 = static_cast<uint8_t>(image.block_height());
  s.width = image.extent().width * 4;
  s.height = image.extent().height;
  s.origin_y = static_cast<uint16_t>(first_row);
  return s;
}

}  // namespace

const char* nvk_gd_failure_name(NvKeplerGdFailure failure) {
  static constexpr const char* kNames[] = {"none",          "not ready",       "not recorded",  "bad pass",   "bad draw",
                                           "state refused", "texture refused", "out of memory", "gpu failed", "unsupported"};
  const uint32_t index = static_cast<uint32_t>(failure);
  return index < sizeof(kNames) / sizeof(kNames[0]) ? kNames[index] : "?";
}

bool NvKeplerGdImage::read_pixels(ArrayView<uint32_t> out) { return device_.transfer_pixels(*this, out, ArrayView<const uint32_t>()); }
bool NvKeplerGdImage::write_pixels(ArrayView<const uint32_t> pixels) { return device_.transfer_pixels(*this, ArrayView<uint32_t>(), pixels); }

// ---- Set-up ----

NvKeplerGraphicsDevice::NvKeplerGraphicsDevice(allocators::IAllocator& allocator, NvKeplerDevice& device, driver::ITimeSource& time,
                                               kernel::Mutex* lock, const NvKeplerGdConfig& config)
    : allocator_(allocator), device_(device), time_(time), lock_(lock), config_(config), gr_(allocator), ce_(allocator),
      constant_words_(allocator), buffers_(allocator), images_(allocator), modules_(allocator), pipelines_(allocator), recorders_(allocator) {}

bool NvKeplerGraphicsDevice::init_fail(const char* step) {
  shutdown();
  status_ = step;
  return false;
}

bool NvKeplerGraphicsDevice::lose(const char* message, uint32_t line) {
  lost_ = true;
  message_ = message;
  status_ = "lost";
  return fail(NvKeplerGdFailure::GpuFailed, line);
}

bool NvKeplerGraphicsDevice::allocate_area(uint64_t bytes, uint64_t align, uint8_t kind, bool cpu, NvKeplerGdArea& out) {
  if (bytes == 0 || bytes > (uint64_t{1} << 36) || vm_ == nullptr) [[unlikely]] return false;
  const uint64_t a = align < kPage ? kPage : align;
  const uint64_t rounded = round_up(bytes, a);
  const Optional<uint64_t> vram = vram_.allocate(rounded, a);
  if (!vram.has_value()) [[unlikely]] return false;
  out.vram = vram.value();
  out.bytes = rounded;
  out.kind = kind;
  NvKeplerMapRequest request;
  request.bytes = rounded;
  request.aperture = mf::NvMemFifoAperture::Vram;
  request.physical = out.vram;
  request.kind = kind;
  if (vm_->map(request, &out.map) != S::Ok) [[unlikely]] {
    release_area(out);
    return false;
  }
  if (cpu) {
    NvKeplerInstmem* instmem = device_.instmem();
    const Optional<uint64_t> bar1 = instmem != nullptr ? instmem->bar1_map(out.vram, rounded, kNvKeplerKindPitch) : Optional<uint64_t>();
    if (!bar1.has_value()) [[unlikely]] {
      release_area(out);
      return false;
    }
    out.bar1 = bar1.value();
    out.bar1_mapped = true;
    const Optional<ByteView> view = instmem->bar1_view(out.bar1, rounded);
    if (!view.has_value()) [[unlikely]] {
      release_area(out);
      return false;
    }
    out.cpu = view.value();
  }
  return true;
}

void NvKeplerGraphicsDevice::release_area(NvKeplerGdArea& area) {
  if (!forget_) {
    if (area.bar1_mapped && device_.instmem() != nullptr) (void)device_.instmem()->bar1_unmap(area.bar1);
    if (area.map.valid() && vm_ != nullptr) (void)vm_->unmap(&area.map);
  }
  if (area.bytes != 0) (void)vram_.release(area.vram);
  area.saved.release();
  area = NvKeplerGdArea{};
}

bool NvKeplerGraphicsDevice::create_lane(Lane& lane, NvKeplerEngineKind kind, uint32_t fence_offset) {
  NvKeplerFifoManager* fifo = device_.fifo();
  const Optional<uint32_t> runlist = fifo->engine_runlist(kind);
  if (!runlist.has_value()) [[unlikely]] return false;
  lane.channel = UniquePointer<NvKeplerChannel>::make(allocator_, *fifo, *vm_);
  if (!lane.channel) [[unlikely]] return false;
  NvKeplerChannelConfig cc;
  cc.runlist = runlist.value();
  cc.gpfifo_entries = 128;
  cc.push_bytes = static_cast<uint32_t>(round_up(uint64_t{config_.push_words} * 4, kPage));
  if (lane.channel->create(cc) != S::Ok) [[unlikely]] {
    lane.channel.reset();
    return false;
  }
  if (!lane.words.resize(config_.push_words)) [[unlikely]] return false;
  lane.words.view().fill(0);
  lane.push.emplace(fifo->instmem().memfifo(), lane.words.view().first(config_.push_words - kFenceReserve));
  lane.fence_offset = fence_offset;
  lane.sequence = 0;
  return true;
}

bool NvKeplerGraphicsDevice::initialize() {
  const OwnerCall owner(owner_call_);
  if (ready_ || vm_ != nullptr) [[unlikely]] return false;
  failure_ = NvKeplerGdFailure::None;
  lost_ = suspended_ = forget_ = false;
  if (!device_.running() || device_.suspended() || device_.instmem() == nullptr || device_.fifo() == nullptr) [[unlikely]]
    return init_fail("the device does not run");
  if (!device_.graphics_contexts() || device_.gr() == nullptr) [[unlikely]] return init_fail("PGRAPH has no context firmware");
  const NvKeplerChip& chip = device_.chip();
  if (chip.classes.threed == 0 || nvk_shader_generation(chip, &generation_) != S::Ok) [[unlikely]]
    return init_fail("no 3D class or shader generation for the chip");
  if (config_.push_words < 1024 || config_.push_words > (1u << 18) || config_.code_bytes < kPage || (config_.code_bytes % kPage) != 0 ||
      config_.code_bytes > (64u << 20) || config_.staging_bytes < kNvKeplerGdMaxDimension * 4 || (config_.staging_bytes % kPage) != 0 ||
      config_.staging_bytes > (64u << 20) || config_.wait_us == 0) [[unlikely]]
    return init_fail("configuration out of range");

  // The VRAM range: the owner's, or the first heap above the display's scanout area up to the tag RAM (whose top holds the instance heap).
  const mf::NvMemFifoVram& vram = device_.vram();
  const uint64_t big = uint64_t{1} << (device_.instmem()->config().big_page_64k ? 16 : 17);
  uint64_t start = config_.vram_start, bytes = config_.vram_bytes;
  if (bytes == 0) {
    start = vram.heap_count != 0 ? vram.heaps[0].start : 0;
    if (NvKeplerDisplay* display = device_.display()) {
      const uint64_t end = display->scanout_vram() + display->scanout_bytes();
      start = end > start ? end : start;
    }
    start = round_up(start, big);
    const uint64_t limit = device_.tag_ram();
    bytes = limit > start ? (limit - start) & ~(big - 1) : 0;
  }
  const uint64_t reserved_low = device_.tag_ram();
  const uint64_t reserved_high = device_.instance_heap() + device_.instance_heap_bytes();
  if (bytes < (uint64_t{8} << 20) || (start & (big - 1)) != 0 || start > vram.size || bytes > vram.size - start ||
      (start < reserved_high && reserved_low < start + bytes)) [[unlikely]]
    return init_fail("no VRAM range for the device");
  vram_start_ = start;
  vram_end_ = start + (bytes & ~(big - 1));
  if (!vram_.reset(vram_start_, vram_end_ - vram_start_) || !code_heap_.reset(0, config_.code_bytes)) [[unlikely]]
    return init_fail("allocator set-up");

  // The VM and the two channels (10.1), the 3D channel's GR context (11.2-11.5).
  vm_ = UniquePointer<NvKeplerVm>::make(allocator_, allocator_, *device_.instmem(), &device_.tags());
  if (!vm_ || vm_->initialize() != S::Ok) [[unlikely]] return init_fail("no channel VM");
  if (!create_lane(gr_, NvKeplerEngineKind::Gr, kGraphicsFence)) [[unlikely]] return init_fail("no 3D channel");
  bool copy = false;
  static constexpr NvKeplerEngineKind kCopyEngines[] = {NvKeplerEngineKind::Ce0, NvKeplerEngineKind::Ce1, NvKeplerEngineKind::Ce2};
  for (const NvKeplerEngineKind kind : kCopyEngines) {
    if (!copy && device_.fifo()->engine_runlist(kind).has_value()) copy = create_lane(ce_, kind, kCopyFence);
  }
  if (!copy) [[unlikely]] return init_fail("no copy channel");
  context_ = UniquePointer<NvKeplerGrContext>::make(allocator_, *device_.gr(), *gr_.channel, *vm_);
  if (!context_ || context_->create() != S::Ok) [[unlikely]] return init_fail("no GR context");

  // The areas (11.9: scratch for 64 warps per SM, the 256 KiB VAB area; the TIC/TSC pools of 11.4).
  sm_count_ = device_.topology().tpc_total;
  uint32_t per_warp = 0;
  uint64_t scratch_bytes = 0;
  if (!nvk_3d_local_memory(kNvKeplerGdLocalBytesPerThread, sm_count_, &per_warp, &scratch_bytes)) [[unlikely]]
    return init_fail("scratch sizes");
  if (!allocate_area(kPage, kPage, kNvKeplerKindPitch, true, misc_) ||
      !allocate_area(config_.code_bytes, kPage, kNvKeplerKindPitch, true, code_) ||
      !allocate_area(kTscPool * 2, kPage, kNvKeplerKindPitch, true, pools_) ||
      !allocate_area(kHandleBuffer + kNvKeplerGdHandleBufferBytes, kPage, kNvKeplerKindPitch, false, constants_) ||
      !allocate_area(config_.staging_bytes, kPage, kNvKeplerKindPitch, true, staging_) ||
      !allocate_area(scratch_bytes, kPage, kNvKeplerKindPitch, false, scratch_) ||
      !allocate_area(kNvKepler3dVabBytes, kPage, kNvKeplerKindPitch, false, vab_)) [[unlikely]]
    return init_fail("out of VRAM or address space for the channel areas");
  misc_.cpu.fill(0);
  code_.cpu.fill(0);
  pools_.cpu.fill(0);
  store32(misc_.cpu, kCopyProbeSource, kCopyProbeValue);

  // The 3D class and the initial state (11.9), c[1] and c[2] of both bindings; the copy class with a first copy.
  ready_ = true;   // send() and the runs need it
  NvKepler3dSetup setup;
  setup.code_address = code_.va();
  setup.local_address = scratch_.va();
  setup.local_bytes = scratch_.bytes;
  setup.local_per_warp = per_warp;
  setup.tic_address = pools_.va();
  setup.tic_entries = kNvKeplerGdPoolEntries;
  setup.tsc_address = pools_.va() + kTscPool;
  setup.tsc_entries = kNvKeplerGdPoolEntries;
  setup.bindless_slot = kNvKeplerGdHandleSlot;
  setup.vab_address = vab_.va();
  const uint64_t cb = constants_.va();
  const bool sent =
      send(gr_, [&](mf::NvMemFifoPushWriter& p) { return nvk_3d_bind(p, chip); }) &&
      send(gr_, [&](mf::NvMemFifoPushWriter& p) { return nvk_3d_init(p, setup); }) &&
      send(gr_, [&](mf::NvMemFifoPushWriter& p) {
        const uint32_t groups[2] = {kNvKeplerGdVertexGroup, kNvKeplerGdPixelGroup};
        for (const uint32_t group : groups) {
          const S a = nvk_3d_bind_constants(p, group, kNvKeplerGdConstantSlot, cb, kNvKeplerGdPushConstantBytes);
          if (a != S::Ok) return a;
          const S b = nvk_3d_bind_constants(p, group, kNvKeplerGdHandleSlot, cb + kHandleBuffer, kNvKeplerGdHandleBufferBytes);
          if (b != S::Ok) return b;
        }
        return S::Ok;
      }) &&
      run_graphics() && send(ce_, [&](mf::NvMemFifoPushWriter& p) { return nvk_ce_bind(p, kNvKeplerCopySubchannel); }) &&
      copy_linear(misc_.va() + kCopyProbeSource, misc_.va() + kCopyProbeTarget, 4) &&
      load32(misc_.cpu, kCopyProbeTarget) == kCopyProbeValue;
  if (!sent) [[unlikely]] {
    ready_ = false;
    return init_fail("the initial state did not run");
  }
  failure_ = NvKeplerGdFailure::None;
  status_ = "ready";
  return true;
}

void NvKeplerGraphicsDevice::shutdown() {
  const OwnerCall owner(owner_call_);
  const bool was = ready_ || vm_ != nullptr;
  ready_ = false;
  NvKeplerFifoManager* fifo = device_.fifo();
  forget_ = fifo == nullptr || fifo->suspended() || !device_.running();
  // The channels first (10.1: disable, preempt, off the runlist, unbind), so the GPU reads none of the memory given back below; then the
  // context, which may only go once its channel is gone. On a suspended FIFO they cannot be destroyed: they stay with the FIFO.
  // A channel whose preempt hangs is recovered by the device (its engines reset) before it is destroyed again.
  if (!forget_) {
    if (gr_.channel && device_.retire_channel(*gr_.channel) != S::Ok) [[unlikely]] ++retire_failures_;
    if (ce_.channel && device_.retire_channel(*ce_.channel) != S::Ok) [[unlikely]] ++retire_failures_;
    if (context_) (void)context_->destroy();
  }
  context_.reset();
  gr_.channel.reset();
  ce_.channel.reset();
  recorders_.clear();
  modules_.clear();
  {
    ObjectCursor cursor;
    for (bool more = pipelines_.first(&cursor); more; more = pipelines_.next(&cursor)) release_pipeline_code(*pipelines_.element(cursor));
    pipelines_.clear();
  }
  {
    ObjectCursor cursor;
    for (bool more = images_.first(&cursor); more; more = images_.next(&cursor)) release_image(*images_.element(cursor));
    images_.clear();
  }
  {
    ObjectCursor cursor;
    for (bool more = buffers_.first(&cursor); more; more = buffers_.next(&cursor)) release_area(buffers_.element(cursor)->area_);
    buffers_.clear();
  }
  if (present_map_.valid() && !forget_ && vm_ != nullptr) (void)vm_->unmap(&present_map_);
  present_map_ = NvKeplerMapping{};
  present_valid_ = false;
  NvKeplerGdArea* const areas[] = {&misc_, &code_, &pools_, &constants_, &staging_, &scratch_, &vab_};
  for (NvKeplerGdArea* a : areas) release_area(*a);
  gr_.push.reset();
  ce_.push.reset();
  gr_.words.clear();
  ce_.words.clear();
  gr_.words.shrink_to_fit();
  ce_.words.shrink_to_fit();
  constant_words_.clear();
  constant_words_.shrink_to_fit();
  if (vm_) {
    vm_->shutdown();
    vm_.reset();
  }
  suspended_ = false;
  forget_ = false;
  if (was) status_ = "shut down";
}

// ---- Submission ----

template <typename Emit>
bool NvKeplerGraphicsDevice::send(Lane& lane, Emit&& emit) {
  if (!ready_ || lost_ || !lane.push.has_value()) [[unlikely]] return fail(NvKeplerGdFailure::NotReady);
  mf::NvMemFifoPushWriter& push = lane.push.value();
  for (uint32_t attempt = 0; attempt < 2; ++attempt) {
    const uint64_t mark = push.size();
    const S status = emit(push);
    if (status == S::Ok) return true;
    (void)push.rewind(mark);
    if (status != S::OutOfMemory) [[unlikely]] {
      message_ = nv_kepler_status_name(status);
      return fail(NvKeplerGdFailure::StateRefused);
    }
    // Full: run what is queued and try once more on the empty segment (the copy lane runs each copy as it is made, so only the 3D
    // lane ever has something queued).
    if (attempt != 0 || mark == 0 || &lane != &gr_) [[unlikely]] break;
    if (!run_graphics()) [[unlikely]] return false;
  }
  message_ = "a command does not fit an empty push segment";
  return fail(NvKeplerGdFailure::StateRefused);
}

bool NvKeplerGraphicsDevice::submit_and_wait(Lane& lane, ArrayView<const uint32_t> words) {
  const uint32_t sequence = lane.sequence + 1;
  NvKeplerFifoManager* fifo = device_.fifo();
  {
    // The submission itself under the owner's lock (it may wait for room in the ring, 10.6).
    Guard guard(guard_lock());
    if (fifo == nullptr || !fifo->ready() || fifo->suspended() || !lane.channel || !lane.channel->live()) [[unlikely]]
      return lose("the FIFO does not run");
    if (fifo->faulted(lane.channel->id())) [[unlikely]] return lose("the channel was recovered");
    if (lane.channel->submit(words) != S::Ok) [[unlikely]] return lose("the submission was refused");
  }
  lane.sequence = sequence;
  const uint64_t deadline = time_.now_us() + config_.wait_us;
  for (;;) {
    if (load32(misc_.cpu, lane.fence_offset) == sequence) break;
    bool faulted = false;
    {
      Guard guard(guard_lock());
      faulted = fifo->faulted(lane.channel->id());
    }
    if (faulted) [[unlikely]] return lose("the channel was recovered");
    if (time_.now_us() > deadline) [[unlikely]] return lose("the fence did not arrive");
    time_.delay_us(10);
  }
  ++fences_;
  return true;
}

bool NvKeplerGraphicsDevice::run_graphics() {
  if (!ready_ || lost_ || !gr_.push.has_value()) [[unlikely]] return fail(NvKeplerGdFailure::NotReady);
  mf::NvMemFifoPushWriter& push = gr_.push.value();
  const uint64_t used = push.size();
  if (used == 0) return true;
  // The fence after everything queued, in the words kept free for it.
  ArrayView<uint32_t> all = gr_.words.view();
  ArrayView<uint32_t> tail;
  if (!all.try_subview(used, kFenceReserve, &tail)) [[unlikely]] return fail(NvKeplerGdFailure::StateRefused);
  mf::NvMemFifoPushWriter fence(device_.fifo()->instmem().memfifo(), tail);
  if (nvk_3d_fence(fence, misc_.va() + gr_.fence_offset, gr_.sequence + 1) != S::Ok) [[unlikely]] {
    message_ = "the fence does not fit";
    return fail(NvKeplerGdFailure::StateRefused);
  }
  const ArrayView<const uint32_t> words(all.data(), used + fence.size());
  push.reset();
  return submit_and_wait(gr_, words);
}

bool NvKeplerGraphicsDevice::run_copy(NvKeplerCeCopy copy) {
  if (!ready_ || lost_ || !ce_.push.has_value()) [[unlikely]] return fail(NvKeplerGdFailure::NotReady);
  copy.flush = true;
  copy.semaphore.kind = NvKeplerCeSemaphoreKind::OneWord;
  copy.semaphore.address = misc_.va() + ce_.fence_offset;
  copy.semaphore.payload = ce_.sequence + 1;
  copy.semaphore.reduction = false;
  mf::NvMemFifoPushWriter& push = ce_.push.value();
  const uint64_t mark = push.size();
  const S status = nvk_ce_copy(push, kNvKeplerCopySubchannel, copy);
  if (status != S::Ok) [[unlikely]] {
    (void)push.rewind(mark);
    message_ = nv_kepler_status_name(status);
    return fail(NvKeplerGdFailure::StateRefused);
  }
  ArrayView<uint32_t> all = ce_.words.view();
  const ArrayView<const uint32_t> words(all.data(), push.size());
  push.reset();
  ++copies_;
  return submit_and_wait(ce_, words);
}

bool NvKeplerGraphicsDevice::copy_linear(uint64_t src_va, uint64_t dst_va, uint64_t bytes) {
  // One line per launch (LINE_LENGTH_IN is 32 bits; the callers stay far below).
  if (bytes == 0 || bytes > 0xffffffffu) [[unlikely]] return fail(NvKeplerGdFailure::StateRefused);
  NvKeplerCeCopy copy;
  copy.src.address = src_va;
  copy.dst.address = dst_va;
  copy.line_bytes = static_cast<uint32_t>(bytes);
  copy.lines = 1;
  return run_copy(copy);
}

bool NvKeplerGraphicsDevice::copy_rows(NvKeplerGdImage& image, uint32_t first_row, uint32_t rows, bool to_image) {
  const uint32_t line = image.desc_.extent.width * 4;
  NvKeplerCeSurface tiled = image_surface(image, first_row);
  NvKeplerCeSurface linear;
  linear.address = staging_.va();
  linear.pitch = line;
  NvKeplerCeCopy copy;
  copy.src = to_image ? linear : tiled;
  copy.dst = to_image ? tiled : linear;
  copy.line_bytes = line;
  copy.lines = rows;
  return run_copy(copy);
}

// ---- Resources ----

g::DeviceInfo NvKeplerGraphicsDevice::info() const {
  g::DeviceInfo info{};
  info.name = "NVIDIA Kepler";
  info.kind = g::DeviceKind::Gpu;
  info.accelerated = true;
  info.max_push_constant_bytes = kNvKeplerGdPushConstantBytes;
  info.features = g::kFeatureBlendState | g::kFeatureInstancing | g::kFeatureLines | g::kFeatureAddressModes;
  info.limits.vertex_attributes = g::kMaxVertexAttributes;
  info.limits.varyings = kNvKeplerGdVaryings;
  info.limits.texture_units = kNvKeplerGdTextureUnits;
  info.limits.color_targets = 1;
  info.limits.vertex_buffers = kNvKeplerGdVertexBuffers;
  info.blend_constant = true;
  return info;
}

g::IBuffer* NvKeplerGraphicsDevice::create_buffer(uint64_t size, uint32_t usage) {
  constexpr uint32_t kOffered = g::kBufferVertex | g::kBufferIndex | g::kBufferGpuOnly;
  if (!usable() || size == 0 || (usage & ~kOffered) != 0) [[unlikely]] return nullptr;
  NvKeplerGdBuffer* buffer = buffers_.emplace(size, usage);
  if (buffer == nullptr) [[unlikely]] return nullptr;
  bool made = false;
  {
    Guard guard(guard_lock());
    made = allocate_area(size, kPage, kNvKeplerKindPitch, true, buffer->area_);
  }
  if (!made) [[unlikely]] {
    message_ = "out of VRAM, BAR1 or address space for the buffer";
    (void)buffers_.erase(buffer);
    return nullptr;
  }
  return buffer;
}

void NvKeplerGraphicsDevice::destroy_buffer(g::IBuffer* buffer) {
  NvKeplerGdBuffer* b = owned(buffers_, buffer);
  if (b == nullptr) return;
  {
    Guard guard(guard_lock());
    release_area(b->area_);
  }
  (void)buffers_.erase(b);
}

void NvKeplerGraphicsDevice::release_image(NvKeplerGdImage& image) { release_area(image.area_); }

g::IImage* NvKeplerGraphicsDevice::create_image(const g::ImageDesc& desc) {
  if (!usable()) [[unlikely]] return nullptr;
  const bool depth = desc.format == g::Format::D32Float;
  constexpr uint32_t kColourUsage = g::kImageColorAttachment | g::kImagePresent | g::kImageSampled;
  const bool usage_ok = depth ? desc.usage == g::kImageDepthAttachment
                              : (desc.usage & ~kColourUsage) == 0 && desc.usage != 0 &&
                                    ((desc.usage & g::kImagePresent) == 0 || desc.format == g::Format::B8G8R8A8Unorm);
  if ((!depth && !colour_format(desc.format)) || !usage_ok || desc.stencil || desc.mip_levels != 1 || desc.kind != g::TextureKind::Texture2D ||
      desc.layers != 1 || desc.samples != 1 || desc.centre_samples || desc.extent.width == 0 || desc.extent.height == 0 ||
      desc.extent.width > kNvKeplerGdMaxDimension || desc.extent.height > kNvKeplerGdMaxDimension) [[unlikely]]
    return nullptr;
  NvKeplerGdImage* image = images_.emplace(*this, desc);
  if (image == nullptr) [[unlikely]] return nullptr;
  // 9.8: rows of whole GOBs (64 bytes), the rows rounded to whole blocks of 2^h GOBs (8 rows each).
  image->block_height_ = block_height_for(desc.extent.height);
  image->row_bytes_ = static_cast<uint32_t>(round_up(uint64_t{desc.extent.width} * 4, 64));
  const uint64_t rows = round_up(desc.extent.height, uint64_t{8} << image->block_height_);
  const uint64_t big = uint64_t{1} << vm_->big_shift();
  bool made = false;
  {
    Guard guard(guard_lock());
    made = allocate_area(uint64_t{image->row_bytes_} * rows, big, depth ? kNvKeplerKindZ32f : kNvKeplerKindGeneric, false, image->area_);
  }
  if (!made) [[unlikely]] {
    message_ = "out of VRAM or address space for the image";
    (void)images_.erase(image);
    return nullptr;
  }
  return image;
}

void NvKeplerGraphicsDevice::destroy_image(g::IImage* image) {
  NvKeplerGdImage* i = owned(images_, image);
  if (i == nullptr) return;
  {
    Guard guard(guard_lock());
    release_image(*i);
  }
  (void)images_.erase(i);
}

bool NvKeplerGraphicsDevice::transfer_pixels(NvKeplerGdImage& image, ArrayView<uint32_t> out, ArrayView<const uint32_t> in) {
  failure_ = NvKeplerGdFailure::None;
  const bool reading = in.empty();
  const uint32_t width = image.desc_.extent.width, height = image.desc_.extent.height;
  const uint64_t count = uint64_t{width} * height;
  if (!usable()) [[unlikely]] return fail(NvKeplerGdFailure::NotReady);
  if (image.depth() || (reading ? out.size() : in.size()) != count) [[unlikely]] return fail(NvKeplerGdFailure::BadPass);
  const bool swap = image.desc_.format == g::Format::R8G8B8A8Unorm;
  const uint64_t line = uint64_t{width} * 4;
  const uint32_t rows_per_copy = static_cast<uint32_t>(staging_.bytes / line);
  for (uint32_t row = 0; row < height; row += rows_per_copy) {
    const uint32_t rows = height - row < rows_per_copy ? height - row : rows_per_copy;
    const uint64_t first = uint64_t{row} * width;
    if (reading) {
      if (!copy_rows(image, row, rows, false)) [[unlikely]] return false;
      uint64_t at = 0;
      for (uint64_t i = 0; i < uint64_t{rows} * width; ++i, at += 4) {
        const uint32_t word = load32(staging_.cpu, at);
        out[first + i] = swap ? swap_red_blue(word) : word;
      }
    } else {
      uint64_t at = 0;
      for (uint64_t i = 0; i < uint64_t{rows} * width; ++i, at += 4) {
        const uint32_t pixel = in[first + i];
        store32(staging_.cpu, at, swap ? swap_red_blue(pixel) : pixel);
      }
      if (!copy_rows(image, row, rows, true)) [[unlikely]] return false;
      image.gpu_written_ = true;   // the texture data cache may hold the old texels
    }
  }
  return true;
}

// ---- Suspend and resume (15.8) ----

bool NvKeplerGraphicsDevice::save_area(NvKeplerGdArea& area) {
  if (!area.saved.allocate(allocator_, area.bytes, kPage, driver::DmaZone::Anywhere)) [[unlikely]] return fail(NvKeplerGdFailure::OutOfMemory);
  ByteView saved = area.saved.view();
  if (!area.cpu.empty()) return saved.first(area.bytes).copy_from(ConstByteView(area.cpu.data(), area.bytes));
  for (uint64_t at = 0; at < area.bytes; at += staging_.bytes) {
    const uint64_t chunk = area.bytes - at < staging_.bytes ? area.bytes - at : staging_.bytes;
    if (!copy_linear(area.va() + at, staging_.va(), chunk)) [[unlikely]] return false;
    if (!saved.subview(at, chunk).copy_from(ConstByteView(staging_.cpu.data(), chunk))) [[unlikely]] return false;
  }
  return true;
}

bool NvKeplerGraphicsDevice::restore_area(NvKeplerGdArea& area) {
  if (!area.saved.valid()) return true;
  const ConstByteView saved(area.saved.view().data(), area.bytes);
  if (!area.cpu.empty()) {
    if (!area.cpu.first(area.bytes).copy_from(saved)) [[unlikely]] return false;
  } else {
    for (uint64_t at = 0; at < area.bytes; at += staging_.bytes) {
      const uint64_t chunk = area.bytes - at < staging_.bytes ? area.bytes - at : staging_.bytes;
      if (!staging_.cpu.first(chunk).copy_from(saved.subview(at, chunk))) [[unlikely]] return false;
      if (!copy_linear(staging_.va(), area.va() + at, chunk)) [[unlikely]] return false;
    }
  }
  area.saved.release();
  return true;
}

bool NvKeplerGraphicsDevice::suspend() {
  const OwnerCall owner(owner_call_);
  failure_ = NvKeplerGdFailure::None;
  if (!ready_ || lost_ || suspended_) [[unlikely]] return fail(NvKeplerGdFailure::NotReady);
  // Every submit waited for its fence, so the GPU is idle: the areas are copied out as they are (the misc area last, after the copies
  // above have moved its fence words).
  bool ok = true;
  {
    ObjectCursor cursor;
    for (bool more = images_.first(&cursor); more && ok; more = images_.next(&cursor)) ok = save_area(images_.element(cursor)->area_);
  }
  {
    ObjectCursor cursor;
    for (bool more = buffers_.first(&cursor); more && ok; more = buffers_.next(&cursor)) ok = save_area(buffers_.element(cursor)->area_);
  }
  NvKeplerGdArea* const areas[] = {&code_, &pools_, &constants_, &misc_};
  for (NvKeplerGdArea* a : areas) ok = ok && save_area(*a);
  if (!ok) [[unlikely]] {
    lost_ = true;
    status_ = "lost";
    if (message_[0] == 0) message_ = "the contents could not be saved";
    return false;
  }
  suspended_ = true;
  status_ = "suspended";
  return true;
}

bool NvKeplerGraphicsDevice::resume() {
  const OwnerCall owner(owner_call_);
  failure_ = NvKeplerGdFailure::None;
  if (!ready_ || lost_ || !suspended_) [[unlikely]] return fail(NvKeplerGdFailure::NotReady);
  if (!device_.running() || device_.suspended()) [[unlikely]] return lose("the device does not run");
  suspended_ = false;
  // The misc area first (the CPU writes it: the copy fence word is back before the next copy waits for it), then the rest.
  bool ok = restore_area(misc_);
  NvKeplerGdArea* const areas[] = {&code_, &pools_, &constants_};
  for (NvKeplerGdArea* a : areas) ok = ok && restore_area(*a);
  {
    ObjectCursor cursor;
    for (bool more = buffers_.first(&cursor); more && ok; more = buffers_.next(&cursor)) ok = restore_area(buffers_.element(cursor)->area_);
  }
  {
    ObjectCursor cursor;
    for (bool more = images_.first(&cursor); more && ok; more = images_.next(&cursor)) {
      NvKeplerGdImage& image = *images_.element(cursor);
      ok = restore_area(image.area_);
      image.gpu_written_ = true;
    }
  }
  if (!ok) [[unlikely]] {
    lost_ = true;
    status_ = "lost";
    if (message_[0] == 0) message_ = "the contents could not be restored";
    return false;
  }
  // The caches start empty after the power cut, but new code was written: invalidate before the next draw.
  code_dirty_ = true;
  status_ = "ready";
  return true;
}

// ---- Present ----

bool NvKeplerGraphicsDevice::set_present_surface(const NvKeplerGdPresentSurface& surface) {
  const OwnerCall owner(owner_call_);
  if (!usable() || vm_ == nullptr) [[unlikely]] return false;
  const uint64_t vram = device_.vram().size;
  const uint64_t bytes = uint64_t{surface.pitch} * surface.height;
  if (surface.width == 0 || surface.height == 0 || surface.width > kNvKeplerGdMaxDimension || surface.height > kNvKeplerGdMaxDimension ||
      (surface.pitch & 63) != 0 || surface.pitch < surface.width * 4 || (surface.vram_offset & 0xff) != 0 || surface.vram_offset > vram ||
      bytes > vram - surface.vram_offset) [[unlikely]]
    return false;
  if (present_valid_ && surface == present_) return true;
  // A pitch-kind mapping of the 4 KiB pages the surface covers (they belong to the display, not to this device's range).
  const uint64_t first = surface.vram_offset & ~(kPage - 1);
  const uint64_t span = round_up(surface.vram_offset + bytes, kPage) - first;
  NvKeplerMapRequest request;
  request.bytes = span;
  request.aperture = mf::NvMemFifoAperture::Vram;
  request.physical = first;
  request.page_shift = 12;
  request.kind = kNvKeplerKindPitch;
  NvKeplerMapping mapping;
  if (vm_->map(request, &mapping) != S::Ok) [[unlikely]] return false;
  if (present_map_.valid()) (void)vm_->unmap(&present_map_);
  present_map_ = mapping;
  present_first_ = first;
  present_ = surface;
  present_valid_ = true;
  return true;
}

bool NvKeplerGraphicsDevice::present(g::IImage* image) {
  failure_ = NvKeplerGdFailure::None;
  message_ = "";
  NvKeplerGdImage* i = owned(images_, image);
  if (!usable()) [[unlikely]] return fail(NvKeplerGdFailure::NotReady);
  if (i == nullptr || (i->desc_.usage & g::kImagePresent) == 0 || !present_valid_) [[unlikely]] return fail(NvKeplerGdFailure::BadPass);
  NvKeplerCeCopy copy;
  copy.src = image_surface(*i, 0);
  copy.dst.address = present_map_.va + (present_.vram_offset - present_first_);
  copy.dst.pitch = present_.pitch;
  const uint32_t width = i->desc_.extent.width < present_.width ? i->desc_.extent.width : present_.width;
  const uint32_t height = i->desc_.extent.height < present_.height ? i->desc_.extent.height : present_.height;
  copy.line_bytes = width * 4;
  copy.lines = height;
  return run_copy(copy);
}

// ---- Programs and pipelines ----

g::IShaderModule* NvKeplerGraphicsDevice::create_shader_module(const g::ShaderModuleDesc& desc) {
  message_ = "";
  // Sampler comparison constants, rasterizer-ordered access and the GL translator's conventions are features the device does not offer:
  // refused, not ignored.
  if (!usable() || desc.tgsi == nullptr || (desc.stage != g::ShaderStage::Vertex && desc.stage != g::ShaderStage::Fragment) ||
      desc.sampler_constants || desc.rasterizer_ordered || desc.tgsi_gl) [[unlikely]] {
    message_ = "only vertex and fragment modules with TGSI text, without the GL translator's conventions";
    return nullptr;
  }
  NvKeplerGdShaderModule* module = modules_.emplace(allocator_, desc.stage);
  if (module == nullptr) [[unlikely]] return nullptr;
  const nv_isa::NvIsaPreVoltaBackend backend(allocator_, generation_);
  gpu::ShaderSource source;
  source.stage = desc.stage == g::ShaderStage::Vertex ? gpu::ShaderBackendStage::Vertex : gpu::ShaderBackendStage::Fragment;
  source.text = StringView(desc.tgsi);
  const gpu::ShaderError error = backend.compile(source, gpu::ShaderOptions{}, module->binary_);
  if (error != gpu::ShaderError::None || module->binary_.code.size() <= kNvKepler3dHeaderBytes) [[unlikely]] {
    message_ = error != gpu::ShaderError::None ? "the program does not compile" : "empty program";
    (void)modules_.erase(module);
    return nullptr;
  }
  return module;
}

void NvKeplerGraphicsDevice::destroy_shader_module(g::IShaderModule* module) {
  if (NvKeplerGdShaderModule* m = owned(modules_, module)) (void)modules_.erase(m);
}

void NvKeplerGraphicsDevice::release_pipeline_code(NvKeplerGdPipeline& pipeline) {
  if (pipeline.vertex_placed_) (void)code_heap_.release(pipeline.vertex_at_);
  if (pipeline.pixel_placed_) (void)code_heap_.release(pipeline.pixel_at_);
  pipeline.vertex_placed_ = pipeline.pixel_placed_ = false;
}

bool NvKeplerGraphicsDevice::place_program(const gpu::ShaderBinary& binary, uint32_t binding, NvKepler3dProgram* program, uint64_t* at) {
  // An allocation of the code plus one 0x80 block, so that the header fits at 0x30 of a block inside it (11.9).
  const uint64_t bytes = binary.code.size();
  const Optional<uint64_t> start = code_heap_.allocate(round_up(bytes + kNvKepler3dProgramAlignment, kNvKepler3dProgramAlignment),
                                                        kNvKepler3dProgramAlignment);
  if (!start.has_value()) [[unlikely]] {
    message_ = "the program heap is full";
    return false;
  }
  *at = start.value();
  NvKeplerProgramPlace place;
  uint32_t local = 0;
  ByteView target;
  if (nvk_place_3d_program(generation_, start.value(), bytes, &place) != S::Ok ||
      nvk_3d_program_of(binary, static_cast<uint32_t>(place.header_offset), binding, program, &local) != S::Ok ||
      local > kNvKeplerGdLocalBytesPerThread || !code_.cpu.try_subview(place.header_offset, bytes, &target) ||
      !target.copy_from(binary.code.view())) [[unlikely]] {
    (void)code_heap_.release(start.value());
    message_ = local > kNvKeplerGdLocalBytesPerThread ? "the program needs more local memory than the scratch area has"
                                                       : "the program could not be placed";
    return false;
  }
  return true;
}

g::IPipeline* NvKeplerGraphicsDevice::create_graphics_pipeline(const g::GraphicsPipelineDesc& d) {
  message_ = "";
  if (!usable()) [[unlikely]] return nullptr;
  const NvKeplerGdShaderModule* vs = owned(modules_, d.vertex_shader);
  const NvKeplerGdShaderModule* fs = owned(modules_, d.fragment_shader);
  // What the device does not offer (DeviceInfo) is refused, never ignored.
  if (vs == nullptr || fs == nullptr || vs->stage_ != g::ShaderStage::Vertex || fs->stage_ != g::ShaderStage::Fragment ||
      d.geometry_shader != nullptr || d.hull_shader != nullptr || d.domain_shader != nullptr || d.stream_output_count != 0 ||
      d.stencil.enable || d.multisample || d.alpha_to_coverage || d.independent_blend || d.color_target_count != 1 || d.clip_distances != 0 ||
      d.cull_distances != 0 || d.conservative || d.fill_mode != g::FillMode::Solid || d.logic_op_enable || d.forced_samples != 0 ||
      d.provoking_last || d.separate_back_fill || d.separate_back_stencil || !d.depth_clip || d.depth_bias_modes != 0 ||
      d.vertex_stores || d.fragment_stores || d.texture_count > kNvKeplerGdTextureUnits || d.attribute_count > g::kMaxVertexAttributes ||
      d.varying_count > kNvKeplerGdVaryings || d.blend.uses_dual_source()) [[unlikely]] {
    message_ = "a pipeline feature the device does not offer";
    return nullptr;
  }
  NvKeplerGdPipelineState state;
  // Vertex input: every attribute slot inactive (reads 0, 0, 0, 1) unless the pipeline feeds it; per-instance stepping belongs to the
  // stream.
  for (uint32_t a = 0; a < g::kMaxVertexAttributes; ++a) {
    state.attributes[a].index = a;
    state.attributes[a].active = false;
    state.attributes[a].widths = m::kSetVertexAttributeA_ComponentBitWidths_R32G32B32A32;
    state.attributes[a].type = m::kSetVertexAttributeA_NumericalType_NumFloat;
  }
  for (uint32_t a = 0; a < d.attribute_count; ++a) {
    const g::VertexAttribute& in = d.attributes[a];
    uint32_t widths = 0;
    if (in.location >= g::kMaxVertexAttributes || in.slot >= kNvKeplerGdVertexBuffers || !attribute_widths(in.format, &widths) ||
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
    NvKepler3dVertexAttribute& out = state.attributes[in.location];
    out.active = true;
    out.stream = in.slot;
    out.offset = in.offset;
    out.widths = widths;
    out.type = m::kSetVertexAttributeA_NumericalType_NumFloat;
  }
  for (uint32_t s = 0; s < kNvKeplerGdVertexBuffers; ++s) state.strides[s] = s == 0 ? d.vertex_stride : d.slot_strides[s];
  for (uint32_t s = 0; s < kNvKeplerGdVertexBuffers; ++s) {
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
  NvKepler3dBlendTarget& bt = state.blend.target[0];
  bt.enable = blend.enable;
  if (!blend_factor(blend.src_color, &bt.color_src) || !blend_factor(blend.dst_color, &bt.color_dst) ||
      !blend_factor(blend.src_alpha, &bt.alpha_src) || !blend_factor(blend.dst_alpha, &bt.alpha_dst)) [[unlikely]] {
    message_ = "a blend factor the device does not offer";
    return nullptr;
  }
  bt.color_op = blend_equation(blend.color_op);
  bt.alpha_op = blend_equation(blend.alpha_op);
  state.blend.targets = 1;
  for (uint32_t c = 0; c < 4; ++c) state.blend.constant[c] = bits_of(blend.constant[c]);
  state.color_mask = blend.write_mask & 0xfu;   // SET_CT_WRITE: bit 0 R, 1 G, 2 B, 3 A, as the interface's mask
  state.depth_test = d.depth_test;
  state.depth_write = d.depth_write;
  state.depth_func = depth_func(d.depth_compare);
  // Culling. The interface judges winding on screen (+Y down); with the window origin at the upper left the rasterizer sees the y axis
  // flipped relative to its lower-left convention, so the interface's counter-clockwise is the hardware's clockwise (status file H3).
  state.cull = d.cull_mode != g::CullMode::None;
  state.cull_face = d.cull_mode == g::CullMode::Front ? m::kOglSetCullFace_V_Front : m::kOglSetCullFace_V_Back;
  state.front_face = d.front_face == g::FrontFace::CounterClockwise ? m::kOglSetFrontFace_V_Cw : m::kOglSetFrontFace_V_Ccw;
  state.texture_count = d.texture_count;

  NvKeplerGdPipeline* pipeline = pipelines_.emplace();
  if (pipeline == nullptr) [[unlikely]] return nullptr;
  if (!place_program(vs->binary_, kNvKeplerGdVertexGroup, &state.vertex, &pipeline->vertex_at_)) [[unlikely]] {
    (void)pipelines_.erase(pipeline);
    return nullptr;
  }
  pipeline->vertex_placed_ = true;
  if (!place_program(fs->binary_, kNvKeplerGdPixelGroup, &state.pixel, &pipeline->pixel_at_)) [[unlikely]] {
    release_pipeline_code(*pipeline);
    (void)pipelines_.erase(pipeline);
    return nullptr;
  }
  pipeline->pixel_placed_ = true;
  if (state.vertex.stage != NvKepler3dStage::Vertex || state.pixel.stage != NvKepler3dStage::Pixel) [[unlikely]] {
    message_ = "the programs are not a vertex and a pixel program";
    release_pipeline_code(*pipeline);
    (void)pipelines_.erase(pipeline);
    return nullptr;
  }
  code_dirty_ = true;
  pipeline->state_ = state;
  return pipeline;
}

void NvKeplerGraphicsDevice::destroy_pipeline(g::IPipeline* pipeline) {
  NvKeplerGdPipeline* p = owned(pipelines_, pipeline);
  if (p == nullptr) return;
  release_pipeline_code(*p);
  (void)pipelines_.erase(p);
}

g::ICommandBuffer* NvKeplerGraphicsDevice::create_command_buffer() {
  if (!usable()) [[unlikely]] return nullptr;
  return recorders_.emplace(allocator_, kNvKeplerGdPushConstantBytes);
}

void NvKeplerGraphicsDevice::destroy_command_buffer(g::ICommandBuffer* commands) {
  if (NvKeplerGdCommands* r = owned(recorders_, commands)) (void)recorders_.erase(r);
}

bool NvKeplerGraphicsDevice::submit(g::ICommandBuffer* commands) {
  failure_ = NvKeplerGdFailure::None;
  failure_line_ = 0;
  message_ = "";
  if (!usable()) [[unlikely]] return fail(NvKeplerGdFailure::NotReady);
  NvKeplerGdCommands* recording = owned(recorders_, commands);
  if (recording == nullptr || !recording->end()) [[unlikely]] return fail(NvKeplerGdFailure::NotRecorded);
  const bool replayed = replay(*recording);
  // Whatever was queued runs to its fence, also after a refused command (the GPU state stays consistent with what was sent).
  const bool ran = lost_ ? false : run_graphics();
  return replayed && ran;
}

// ---- Replay ----

bool NvKeplerGraphicsDevice::replay(NvKeplerGdCommands& recording) {
  const g::RecordedCommands list = recording.commands();
  const ConstByteView constants = recording.constants();
  uint32_t next_entry = 0;   // TIC / TSC entries taken in this submit (the GPU is idle at its start)
  bool in_pass = false;
  NvKeplerGdImage* pass_color = nullptr;
  NvKeplerGdImage* pass_depth = nullptr;
  const NvKeplerGdPipeline* pipeline = nullptr;
  bool pipeline_sent = false, buffers_sent = false;
  struct Bound {
    NvKeplerGdBuffer* buffer = nullptr;
    uint64_t offset = 0;
  };
  Bound vertex[kNvKeplerGdVertexBuffers];
  Bound index;
  g::IndexType index_type = g::IndexType::Uint16;
  uint32_t textures_bound = 0;
  NvKeplerGdImage* texture_image[kNvKeplerGdTextureUnits] = {};
  uint32_t topology = 4;
  uint32_t width = 0, height = 0;
  const uint64_t cb = constants_.va();

  for (const g::RecordedCommand c : list) {
    switch (c.type) {
      case g::RecordedCommandType::BeginRenderPass: {
        if (in_pass) [[unlikely]] return fail(NvKeplerGdFailure::BadPass);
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
          return fail(NvKeplerGdFailure::BadPass);
        const g::Extent2D extent = pass_color != nullptr ? pass_color->desc_.extent : pass_depth->desc_.extent;
        if (pass_color != nullptr && pass_depth != nullptr &&
            (pass_depth->desc_.extent.width != extent.width || pass_depth->desc_.extent.height != extent.height)) [[unlikely]]
          return fail(NvKeplerGdFailure::BadPass);
        for (const NvKeplerGdImage* t : texture_image) {
          if (t != nullptr && (t == pass_color || t == pass_depth)) [[unlikely]] return fail(NvKeplerGdFailure::BadPass);
        }
        width = extent.width;
        height = extent.height;
        NvKepler3dFramebuffer fb;
        fb.width = width;
        fb.height = height;
        if (pass_color != nullptr) {
          fb.color_count = 1;
          NvKepler3dColorTarget& rt = fb.color[0];
          rt.address = pass_color->va();
          rt.format = target_format(pass_color->desc_.format);
          rt.width = width;
          rt.height = height;
          rt.block_height = pass_color->block_height_;
        }
        if (pass_depth != nullptr) {
          fb.has_depth = true;
          fb.depth.address = pass_depth->va();
          fb.depth.format = m::kSetZtFormat_V_Zf32;
          fb.depth.width = width;
          fb.depth.height = height;
          fb.depth.block_height = pass_depth->block_height_;
        }
        // The whole target: viewport 0 over it, the scissor off.
        NvKepler3dViewport viewport;
        const uint32_t w = f_from(width), h = f_from(height);
        viewport.scale[0] = f_mul(w, kHalf);
        viewport.scale[1] = f_mul(h, kHalf);
        viewport.scale[2] = kOne;
        viewport.offset[0] = viewport.scale[0];
        viewport.offset[1] = viewport.scale[1];
        viewport.offset[2] = kZero;
        viewport.width = width;
        viewport.height = height;
        if (!send(gr_, [&](mf::NvMemFifoPushWriter& p) { return nvk_3d_framebuffer(p, fb); }) ||
            !send(gr_, [&](mf::NvMemFifoPushWriter& p) { return nvk_3d_viewport(p, 0, viewport); }) ||
            !send(gr_, [&](mf::NvMemFifoPushWriter& p) { return nvk_3d_scissor(p, 0, false, 0, width, 0, height); })) [[unlikely]]
          return false;
        NvKepler3dClear clear;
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
        if ((clear.color_mask != 0 || clear.depth) && !send(gr_, [&](mf::NvMemFifoPushWriter& p) { return nvk_3d_clear(p, clear); }))
            [[unlikely]]
          return false;
        if (pass_color != nullptr) pass_color->gpu_written_ = true;
        pipeline_sent = false;   // the depth state depends on the pass having a depth target
        in_pass = true;
        break;
      }
      case g::RecordedCommandType::EndRenderPass:
        if (!in_pass) [[unlikely]] return fail(NvKeplerGdFailure::BadPass);
        in_pass = false;
        break;
      case g::RecordedCommandType::BindPipeline: {
        pipeline = owned(pipelines_, c.pipeline);
        if (pipeline == nullptr) [[unlikely]] return fail(NvKeplerGdFailure::BadDraw);
        pipeline_sent = buffers_sent = false;
        break;
      }
      case g::RecordedCommandType::BindVertexBuffer: {
        if (c.unit >= kNvKeplerGdVertexBuffers) [[unlikely]] return fail(NvKeplerGdFailure::Unsupported);
        NvKeplerGdBuffer* b = owned(buffers_, c.buffer);
        if (b == nullptr || c.offset >= b->size_) [[unlikely]] return fail(NvKeplerGdFailure::BadDraw);
        vertex[c.unit] = Bound{b, c.offset};
        buffers_sent = false;
        break;
      }
      case g::RecordedCommandType::BindIndexBuffer: {
        NvKeplerGdBuffer* b = owned(buffers_, c.buffer);
        const uint64_t size = c.index_type == g::IndexType::Uint16 ? 2 : 4;
        if (b == nullptr || c.offset >= b->size_ || (c.offset % size) != 0) [[unlikely]] return fail(NvKeplerGdFailure::BadDraw);
        index = Bound{b, c.offset};
        index_type = c.index_type;
        break;
      }
      case g::RecordedCommandType::PushConstants: {
        if (c.constants_size == 0) break;
        ConstByteView bytes;
        if (!constants.try_subview(c.constants_offset, c.constants_size, &bytes) || c.constants_size > kNvKeplerGdPushConstantBytes) [[unlikely]]
          return fail(NvKeplerGdFailure::StateRefused);
        // Copied out as words (the recording's constants list also holds byte-sized parts); a last partial word is zero-padded.
        constant_words_.clear();
        for (uint64_t at = 0; at < bytes.size(); at += 4) {
          uint32_t word = 0;
          for (uint64_t k = 0; k < 4 && at + k < bytes.size(); ++k) word |= uint32_t{bytes[at + k]} << (8 * k);
          if (!constant_words_.push_back(word)) [[unlikely]] return fail(NvKeplerGdFailure::OutOfMemory);
        }
        const ArrayView<const uint32_t> words = constant_words_.view();
        if (!send(gr_, [&](mf::NvMemFifoPushWriter& p) { return nvk_3d_load_constants(p, cb, kNvKeplerGdPushConstantBytes, 0, words); }))
            [[unlikely]]
          return false;
        break;
      }
      case g::RecordedCommandType::BindTexture: {
        if (c.unit >= kNvKeplerGdTextureUnits) [[unlikely]] return fail(NvKeplerGdFailure::TextureRefused);
        NvKeplerGdImage* image = owned(images_, c.image);
        const g::SamplerDesc& s = c.sampler;
        if (image == nullptr || image->depth() || (image->desc_.usage & g::kImageSampled) == 0 || s.stencil || s.unnormalized || s.custom_border ||
            s.reduction != g::SamplerReduction::Weighted || (s.separate_mag && s.mag_filter != s.filter) || s.compare != g::CompareOp::Never ||
            s.max_anisotropy > 1) [[unlikely]]
          return fail(NvKeplerGdFailure::TextureRefused);
        if (in_pass && image == pass_color) [[unlikely]] return fail(NvKeplerGdFailure::BadPass);
        if (next_entry >= kNvKeplerGdPoolEntries) [[unlikely]] {   // the pools are used up: start them again on an idle GPU
          if (!run_graphics()) [[unlikely]] return false;
          next_entry = 0;
        }
        NvKeplerTextureView view;
        view.address = image->va();
        view.components = th::kTexhead0_ComponentSizes_A8b8g8r8;
        if (image->desc_.format == g::Format::B8G8R8A8Unorm) {
          // Memory B, G, R, A read as A8B8G8R8 puts blue in R: swap the sources.
          view.source[0] = th::kTexhead0_XSource_InB;
          view.source[2] = th::kTexhead0_XSource_InR;
        }
        view.width = image->desc_.extent.width;
        view.height = image->desc_.extent.height;
        view.block_height = image->block_height_;
        NvKeplerSamplerState sampler;
        sampler.address[0] = address_mode(s.address_u);
        sampler.address[1] = address_mode(s.address_v);
        sampler.address[2] = address_mode(s.address_v);   // 2D: P is not used
        sampler.mag_filter = sampler.min_filter = s.filter == g::Filter::Linear ? 2 : 1;
        sampler.mip_filter = s.mip_filter == g::MipFilter::None ? 1 : s.mip_filter == g::MipFilter::Nearest ? 2 : 3;
        sampler.lod_bias = static_cast<int32_t>(f_to_fixed(bits_of(s.lod_bias), 8, -4096, 4095));
        sampler.min_lod = static_cast<uint32_t>(f_to_fixed(bits_of(s.min_lod), 8, 0, 0xfff));
        sampler.max_lod = static_cast<uint32_t>(f_to_fixed(bits_of(s.max_lod), 8, 0, 0xfff));
        if (sampler.max_lod < sampler.min_lod) sampler.max_lod = sampler.min_lod;
        const uint32_t rgb = s.border == g::BorderColor::OpaqueWhite ? kOne : kZero;
        const uint32_t alpha = s.border == g::BorderColor::TransparentBlack ? kZero : kOne;
        sampler.border[0] = sampler.border[1] = sampler.border[2] = rgb;
        sampler.border[3] = alpha;
        NvKeplerTicEntry tic;
        NvKeplerTscEntry tsc;
        uint32_t handle = 0;
        if (nvk_tic_entry(view, &tic) != S::Ok || nvk_tsc_entry(sampler, &tsc) != S::Ok || !nvk_texture_handle(next_entry, next_entry, &handle))
            [[unlikely]]
          return fail(NvKeplerGdFailure::TextureRefused);
        const uint64_t tic_at = uint64_t{next_entry} * kNvKeplerTicBytes, tsc_at = kTscPool + uint64_t{next_entry} * kNvKeplerTscBytes;
        for (uint32_t w = 0; w < kNvKeplerTicWords; ++w) store32(pools_.cpu, tic_at + 4 * w, tic.words[w]);
        for (uint32_t w = 0; w < kNvKeplerTscWords; ++w) store32(pools_.cpu, tsc_at + 4 * w, tsc.words[w]);
        ++next_entry;
        const bool written = image->gpu_written_;
        const uint32_t handle_word[1] = {handle};
        if (!send(gr_, [&](mf::NvMemFifoPushWriter& p) { return nvk_3d_invalidate_textures(p, written); }) ||
            !send(gr_, [&](mf::NvMemFifoPushWriter& p) {
              return nvk_3d_load_constants(p, cb + kHandleBuffer, kNvKeplerGdHandleBufferBytes, c.unit * 4, ArrayView<const uint32_t>(handle_word, 1));
            })) [[unlikely]]
          return false;
        image->gpu_written_ = false;
        textures_bound |= 1u << c.unit;
        texture_image[c.unit] = image;
        break;
      }
      case g::RecordedCommandType::SetViewport: {
        if (!in_pass) [[unlikely]] return fail(NvKeplerGdFailure::BadPass);
        const g::Viewport& v = c.viewport;
        const uint32_t x = bits_of(v.x), y = bits_of(v.y), w = bits_of(v.width), h = bits_of(v.height);
        const uint32_t zmin = bits_of(v.min_depth), zmax = bits_of(v.max_depth);
        NvKepler3dViewport viewport;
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
        if (!send(gr_, [&](mf::NvMemFifoPushWriter& p) { return nvk_3d_viewport(p, 0, viewport); })) [[unlikely]] return false;
        break;
      }
      case g::RecordedCommandType::SetScissor: {
        if (!in_pass) [[unlikely]] return fail(NvKeplerGdFailure::BadPass);
        const g::Rect2D& r = c.scissor;
        const int64_t x0 = r.x < 0 ? 0 : (r.x > static_cast<int64_t>(width) ? width : r.x);
        const int64_t y0 = r.y < 0 ? 0 : (r.y > static_cast<int64_t>(height) ? height : r.y);
        const int64_t xe = int64_t{r.x} + r.width, ye = int64_t{r.y} + r.height;
        const int64_t x1 = xe < x0 ? x0 : (xe > static_cast<int64_t>(width) ? width : xe);
        const int64_t y1 = ye < y0 ? y0 : (ye > static_cast<int64_t>(height) ? height : ye);
        if (!send(gr_, [&](mf::NvMemFifoPushWriter& p) {
              return nvk_3d_scissor(p, 0, true, static_cast<uint32_t>(x0), static_cast<uint32_t>(x1), static_cast<uint32_t>(y0), static_cast<uint32_t>(y1));
            })) [[unlikely]]
          return false;
        break;
      }
      case g::RecordedCommandType::SetTopology:
        if (!primitive(c.topology, &topology)) [[unlikely]] return fail(NvKeplerGdFailure::Unsupported);
        break;
      case g::RecordedCommandType::Draw:
      case g::RecordedCommandType::DrawIndexed: {
        const bool indexed = c.type == g::RecordedCommandType::DrawIndexed;
        if (!in_pass || pipeline == nullptr) [[unlikely]] return fail(NvKeplerGdFailure::BadDraw);
        if (c.count == 0 || c.instance_count == 0) break;
        const NvKeplerGdPipelineState& ps = pipeline->state_;
        const uint32_t needed = (1u << ps.texture_count) - 1u;
        if ((textures_bound & needed) != needed) [[unlikely]] return fail(NvKeplerGdFailure::TextureRefused);
        if (code_dirty_) {
          if (!send(gr_, [](mf::NvMemFifoPushWriter& p) { return nvk_3d_invalidate_shaders(p); })) [[unlikely]] return false;
          code_dirty_ = false;
        }
        if (!pipeline_sent) {
          const bool depth = pass_depth != nullptr;
          const bool ok =
              send(gr_, [&](mf::NvMemFifoPushWriter& p) { return nvk_3d_program(p, ps.vertex); }) &&
              send(gr_, [&](mf::NvMemFifoPushWriter& p) { return nvk_3d_program(p, ps.pixel); }) &&
              send(gr_, [&](mf::NvMemFifoPushWriter& p) { return nvk_3d_blend(p, ps.blend); }) &&
              send(gr_, [&](mf::NvMemFifoPushWriter& p) { return nvk_3d_depth(p, ps.depth_test && depth, ps.depth_write && depth, ps.depth_func); }) &&
              send(gr_, [&](mf::NvMemFifoPushWriter& p) { return nvk_3d_cull(p, ps.cull, ps.front_face, ps.cull_face); }) &&
              send(gr_, [&](mf::NvMemFifoPushWriter& p) { return nvk_3d_color_write(p, 0, ps.color_mask); }) &&
              send(gr_, [&](mf::NvMemFifoPushWriter& p) {
                return nvk_3d_vertex_attributes(p, ArrayView<const NvKepler3dVertexAttribute>(ps.attributes, g::kMaxVertexAttributes));
              });
          if (!ok) [[unlikely]] return false;
          pipeline_sent = true;
          buffers_sent = false;
        }
        if (!buffers_sent) {
          for (uint32_t s = 0; s < kNvKeplerGdVertexBuffers; ++s) {
            NvKepler3dVertexStream stream;
            stream.index = s;
            stream.enable = (ps.slots_used & (1u << s)) != 0;
            if (stream.enable) {
              if (vertex[s].buffer == nullptr) [[unlikely]] return fail(NvKeplerGdFailure::BadDraw);
              stream.address = vertex[s].buffer->va() + vertex[s].offset;
              stream.limit = vertex[s].buffer->va() + vertex[s].buffer->size_ - 1;
              stream.stride = ps.strides[s];
              stream.per_instance = ps.per_instance[s];
              stream.divisor = ps.divisor[s];
            }
            if (!send(gr_, [&](mf::NvMemFifoPushWriter& p) { return nvk_3d_vertex_stream(p, stream); })) [[unlikely]] return false;
          }
          buffers_sent = true;
        }
        if (!indexed) {
          NvKepler3dDraw draw;
          draw.topology = topology;
          draw.first = c.first;
          draw.count = c.count;
          draw.instances = c.instance_count;
          draw.first_instance = c.first_instance;
          if (!send(gr_, [&](mf::NvMemFifoPushWriter& p) { return nvk_3d_draw(p, draw); })) [[unlikely]] return false;
        } else {
          if (index.buffer == nullptr) [[unlikely]] return fail(NvKeplerGdFailure::BadDraw);
          const uint64_t size = index_type == g::IndexType::Uint16 ? 2 : 4;
          const uint64_t available = (index.buffer->size_ - index.offset) / size;
          if (c.first > available || c.count > available - c.first) [[unlikely]] return fail(NvKeplerGdFailure::BadDraw);
          NvKepler3dIndexedDraw draw;
          draw.topology = topology;
          draw.address = index.buffer->va() + index.offset;
          draw.limit = index.buffer->va() + index.buffer->size_ - 1;
          draw.size = index_type == g::IndexType::Uint16 ? NvKepler3dIndexSize::U16 : NvKepler3dIndexSize::U32;
          draw.first = c.first;
          draw.count = c.count;
          draw.base_vertex = c.vertex_offset;
          draw.instances = c.instance_count;
          draw.first_instance = c.first_instance;
          if (!send(gr_, [&](mf::NvMemFifoPushWriter& p) { return nvk_3d_draw_indexed(p, draw); })) [[unlikely]] return false;
        }
        if (pass_color != nullptr) pass_color->gpu_written_ = true;
        break;
      }
      default:
        // Queries, compute, stream output, resolves, copies, viewport and shading-rate arrays: features the device does not offer.
        return fail(NvKeplerGdFailure::Unsupported);
    }
  }
  if (in_pass) [[unlikely]] return fail(NvKeplerGdFailure::BadPass);
  return true;
}

}  // namespace hardware::nv_kepler

#endif  // NVK_GRAPHICS_DEVICE
