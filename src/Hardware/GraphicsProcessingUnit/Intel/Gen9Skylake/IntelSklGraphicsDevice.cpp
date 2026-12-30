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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklGraphicsDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuShaderBackend.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklBlit.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklFormat.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklPacketBuilder.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklStructures.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemCommandTables.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/StringView.hpp"

namespace hardware::intel_skl {

namespace g = graphics;
namespace st = intel_eu::shader_target;
namespace pc = intel_mem::cmd;
using intel_mem::MemStatus;
using packet::Field;

namespace {

constexpr uint64_t kCodeAlign = 64;          // kernel start pointers: bits 63:6
constexpr uint32_t kMocs = 0x04;             // the "cached" MOCS entry (index 2 << 1, 9.4), as the render context setup uses
constexpr uint32_t kSurfaceStateDwords = state::RenderSurfaceState::kDwords;
constexpr uint32_t kBindingTableEntries = intel_eu::kShaderTextureBindingBase + kGdTextureUnits;   // 8 targets, 16 textures
constexpr uint64_t kPage = 4096;

constexpr const char kClearVertexProgram[] = "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nMOV OUT[0], IN[0]\nEND\n";
constexpr const char kClearFragmentProgram[] =
    "FRAG\nPROPERTY FS_COLOR0_WRITES_ALL_CBUFS 1\nDCL OUT[0], COLOR\nDCL CONST[0]\nMOV OUT[0], CONST[0]\nEND\n";

template <typename T, typename Base>
T* owned(const Hive<T>& hive, const Base* object) {
  if (!object) return nullptr;
  ObjectCursor cursor;
  for (bool more = hive.first(&cursor); more; more = hive.next(&cursor)) {
    T* element = hive.element(cursor);
    if (static_cast<const Base*>(element) == object) return element;
  }
  return nullptr;
}

constexpr uint64_t align_up(uint64_t value, uint64_t align) { return (value + align - 1) & ~(align - 1); }
uint32_t float_bits(float f) { return __builtin_bit_cast(uint32_t, f); }
float clamp_float(float v, float lo, float hi) {
  v = v > lo ? v : lo;   // (a NaN takes lo)
  return v < hi ? v : hi;
}

// A field `dwords` further into a packet: a member of a structure embedded in it (3DSTATE_CONSTANT_BODY, VERTEX_BUFFER_STATE, ...).
constexpr Field shifted(Field f, uint32_t dwords) { return Field{static_cast<uint8_t>(f.dword + dwords), f.shift, f.bits}; }

// Fields written into a state structure in memory, the first failure kept.
class StateWriter {
 public:
  explicit StateWriter(ArrayView<uint32_t> view) : view_(view) {}
  void set(Field f, uint64_t value) { ok_ = ok_ && packet_set(view_, f, value); }
  void address(Field f, uint64_t address) {
    const uint64_t low = (uint64_t{1} << f.shift) - 1;
    if ((address & low) != 0) [[unlikely]] {
      ok_ = false;
      return;
    }
    set(f, address >> f.shift);
  }
  bool ok() const { return ok_; }

 private:
  ArrayView<uint32_t> view_;
  bool ok_ = true;
};

Optional<uint32_t> colour_format(g::Format format) {
  if (format == g::Format::B8G8R8A8Unorm) return Optional<uint32_t>(uint32_t{format::kB8g8r8a8Unorm});
  if (format == g::Format::R8G8B8A8Unorm) return Optional<uint32_t>(uint32_t{format::kR8g8b8a8Unorm});
  return Optional<uint32_t>();
}

// CompareOp (Gallium's order) to 3D_Compare_Function.
uint32_t compare_of(g::CompareOp op) {
  namespace c = enums::CompareFunction3d;
  constexpr uint32_t kTable[8] = {c::kNever, c::kLess, c::kEqual, c::kLequal, c::kGreater, c::kNotequal, c::kGequal, c::kAlways};
  const uint32_t i = static_cast<uint32_t>(op);
  return i < 8 ? kTable[i] : c::kAlways;
}

// BlendFactor (the interface's order) to 3D_Color_Buffer_Blend_Factor.
uint32_t blend_factor_of(g::BlendFactor f) {
  namespace b = enums::ColorBufferBlendFactor3d;
  constexpr uint32_t kTable[g::kBlendFactorCount] = {b::kZero,         b::kOne,           b::kSrcColor,      b::kInvSrcColor, b::kSrcAlpha,
                                                     b::kInvSrcAlpha,  b::kDstColor,      b::kInvDstColor,   b::kDstAlpha,    b::kInvDstAlpha,
                                                     b::kSrcAlphaSaturate, b::kConstColor, b::kInvConstColor, b::kConstAlpha, b::kInvConstAlpha,
                                                     b::kSrc1Color,    b::kInvSrc1Color,  b::kSrc1Alpha,     b::kInvSrc1Alpha};
  const uint32_t i = static_cast<uint32_t>(f);
  return i < g::kBlendFactorCount ? kTable[i] : b::kOne;
}

uint32_t blend_op_of(g::BlendOp op) {
  namespace b = enums::ColorBufferBlendFunction3d;
  constexpr uint32_t kTable[5] = {b::kAdd, b::kSubtract, b::kReverseSubtract, b::kMin, b::kMax};
  const uint32_t i = static_cast<uint32_t>(op);
  return i < 5 ? kTable[i] : b::kAdd;
}

uint32_t address_of(g::AddressMode mode) {
  namespace t = enums::TextureCoordinateMode;
  constexpr uint32_t kTable[5] = {t::kWrap, t::kClamp, t::kMirror, t::kClampBorder, t::kMirrorOnce};
  const uint32_t i = static_cast<uint32_t>(mode);
  return i < 5 ? kTable[i] : t::kWrap;
}

SklGdBlendTarget opaque_target(uint8_t write_mask) {
  SklGdBlendTarget t;
  t.write_mask = write_mask;
  return t;
}

// The blend target of one BlendState (`legacy`: the pipeline's alpha_blend, source over destination, when the state is not custom).
SklGdBlendTarget blend_target_of(const g::BlendState& b, bool legacy) {
  namespace f = enums::ColorBufferBlendFactor3d;
  SklGdBlendTarget t;
  if (!b.custom) {
    if (!legacy) return t;
    t.enable = true;
    t.src_color = f::kSrcAlpha;
    t.dst_color = f::kInvSrcAlpha;
    t.src_alpha = f::kOne;
    t.dst_alpha = f::kInvSrcAlpha;
    return t;
  }
  t.write_mask = b.write_mask & 0xF;
  if (!b.enable) return t;
  t.enable = true;
  t.src_color = blend_factor_of(b.src_color);
  t.dst_color = blend_factor_of(b.dst_color);
  t.src_alpha = blend_factor_of(b.src_alpha);
  t.dst_alpha = blend_factor_of(b.dst_alpha);
  t.color_op = blend_op_of(b.color_op);
  t.alpha_op = blend_op_of(b.alpha_op);
  return t;
}

bool append_text(ByteBuffer& out, const char* text) { return out.append(StringView(text).bytes()); }

// 0xAARRGGBB and the memory word of a colour format: B8G8R8A8 is that word already, R8G8B8A8 has red and blue exchanged (its own inverse).
uint32_t swap_red_blue(uint32_t v) { return (v & 0xFF00FF00u) | ((v >> 16) & 0xFFu) | ((v & 0xFFu) << 16); }

// --- vertex formats --------------------------------------------------------------------------------------------------------------------

// The companion's name of a format: channels R, G, B, A of `bits` each (as many as `components`), then the type suffix.
class FormatName {
 public:
  void add(char c) {
    if (length_ + 1 < sizeof(text_)) text_[length_++] = c;
  }
  void add(const char* s) {
    for (; *s; ++s) add(*s);
  }
  void channels(uint32_t components, const char* bits) {
    constexpr char kNames[4] = {'R', 'G', 'B', 'A'};
    for (uint32_t c = 0; c < components && c < 4; ++c) {
      add(kNames[c]);
      add(bits);
    }
  }
  StringView view() const { return StringView(text_, length_); }

 private:
  char text_[32] = {};
  uint32_t length_ = 0;
};

const format::FormatInfo* format_by_name(StringView name) {
  for (const format::FormatInfo& info : format::kFormats) {
    if (StringView(info.name) == name) return &info;
  }
  return nullptr;
}

}  // namespace

const char* skl_gd_failure_name(SklGdFailure failure) {
  constexpr const char* kNames[] = {"none",        "not ready",      "not recorded",   "bad pass", "bad draw",       "state refused",
                                    "texture refused", "shader refused", "too large", "out of memory", "submit refused", "job failed",
                                    "unsupported", "no display"};
  const uint32_t i = static_cast<uint32_t>(failure);
  return i < sizeof(kNames) / sizeof(kNames[0]) ? kNames[i] : "?";
}

bool skl_vertex_format(g::VertexFormat format, SklVertexFormat* out) {
  if (static_cast<uint32_t>(format) >= g::kVertexFormatCount) [[unlikely]] return false;
  FormatName name;
  SklVertexFormat f;
  f.components = g::vertex_format_components(format);
  f.integer = g::vertex_format_is_integer(format);
  switch (format) {
    case g::VertexFormat::Bgra8Unorm: name.add("B8G8R8A8_UNORM"); break;
    case g::VertexFormat::Bgrx8Unorm:
      // B, G, R and a byte that is not read: the 4-component form with the fourth component stored as 1.0 (VERTEX_ELEMENT_STATE
      // component control).
      name.add("B8G8R8A8_UNORM");
      f.components = 3;
      break;
    case g::VertexFormat::Rgb10A2Unorm: name.add("R10G10B10A2_UNORM"); break;
    case g::VertexFormat::Rgb10A2Uint: name.add("R10G10B10A2_UINT"); break;
    case g::VertexFormat::Rg11B10Float:
      name.add("R11G11B10_FLOAT");
      f.components = 3;
      break;
    default: {
      const g::VertexType type = g::vertex_format_type(format);
      const char* bits = "32";
      const char* suffix = "_FLOAT";
      switch (type) {
        case g::VertexType::Float: break;
        case g::VertexType::Unorm8: bits = "8", suffix = "_UNORM"; break;
        case g::VertexType::Snorm8: bits = "8", suffix = "_SNORM"; break;
        case g::VertexType::Uint8: bits = "8", suffix = "_UINT"; break;
        case g::VertexType::Sint8: bits = "8", suffix = "_SINT"; break;
        case g::VertexType::Unorm16: bits = "16", suffix = "_UNORM"; break;
        case g::VertexType::Snorm16: bits = "16", suffix = "_SNORM"; break;
        case g::VertexType::Uint16: bits = "16", suffix = "_UINT"; break;
        case g::VertexType::Sint16: bits = "16", suffix = "_SINT"; break;
        case g::VertexType::Half: bits = "16"; break;
        case g::VertexType::Uint32: suffix = "_UINT"; break;
        case g::VertexType::Sint32: suffix = "_SINT"; break;
      }
      name.channels(f.components, bits);
      name.add(suffix);
      break;
    }
  }
  const format::FormatInfo* info = format_by_name(name.view());
  if (!info && f.components == 3 && !g::vertex_format_packed(format)) {
    // A three-component form the VF has no format for: the four-component one with the fourth component stored by component control
    // (the fourth element of the attribute is fetched, inside the vertex, and not used).
    FormatName wide;
    const g::VertexType type = g::vertex_format_type(format);
    const char* bits = type == g::VertexType::Unorm8 || type == g::VertexType::Snorm8 || type == g::VertexType::Uint8 || type == g::VertexType::Sint8 ? "8" : "16";
    wide.channels(4, bits);
    const char* suffix = type == g::VertexType::Half ? "_FLOAT"
                         : (type == g::VertexType::Unorm8 || type == g::VertexType::Unorm16) ? "_UNORM"
                         : (type == g::VertexType::Snorm8 || type == g::VertexType::Snorm16) ? "_SNORM"
                         : (type == g::VertexType::Uint8 || type == g::VertexType::Uint16) ? "_UINT"
                                                                                               : "_SINT";
    wide.add(suffix);
    info = format_by_name(wide.view());
  }
  if (!info || (info->caps & format::kVertexBuffer) == 0) [[unlikely]] return false;
  f.format = info->value;
  *out = f;
  return true;
}

// ---------------------------------------------------------------- images

bool SklGdImage::read_pixels(ArrayView<uint32_t> out) {
  const uint64_t count = uint64_t{desc_.extent.width} * desc_.extent.height;
  if (depth() || !memory_.valid() || out.size() != count) [[unlikely]] return false;
  memory_.invalidate();
  const ArrayView<const uint32_t> words = memory_.dwords();
  const bool swap = desc_.format == g::Format::R8G8B8A8Unorm;
  const uint64_t stride = layout_.row_pitch / 4;
  for (uint32_t y = 0; y < desc_.extent.height; ++y) {
    const ArrayView<const uint32_t> row = words.subview(y * stride, desc_.extent.width);
    ArrayView<uint32_t> to = out.subview(uint64_t{y} * desc_.extent.width, desc_.extent.width);
    for (uint64_t x = 0; x < row.size(); ++x) {
      const uint32_t v = __atomic_load_n(&row[x], __ATOMIC_RELAXED);
      to[x] = swap ? swap_red_blue(v) : v;
    }
  }
  return true;
}

bool SklGdImage::write_rect(const g::Rect2D& area, ArrayView<const uint32_t> pixels, uint32_t pitch) {
  if (depth() || !memory_.valid() || area.x < 0 || area.y < 0 || pitch < area.width) [[unlikely]] return false;
  const uint64_t x0 = static_cast<uint32_t>(area.x), y0 = static_cast<uint32_t>(area.y);
  if (x0 > desc_.extent.width || area.width > desc_.extent.width - x0 || y0 > desc_.extent.height || area.height > desc_.extent.height - y0) [[unlikely]] {
    return false;
  }
  if (area.height != 0 && (uint64_t{area.height} - 1) * pitch + area.width > pixels.size()) [[unlikely]] return false;
  const ArrayView<uint32_t> words = memory_.dwords();
  const bool swap = desc_.format == g::Format::R8G8B8A8Unorm;
  const uint64_t stride = layout_.row_pitch / 4;
  for (uint32_t y = 0; y < area.height; ++y) {
    const ArrayView<const uint32_t> from = pixels.subview(uint64_t{y} * pitch, area.width);
    ArrayView<uint32_t> row = words.subview((y0 + y) * stride + x0, area.width);
    for (uint64_t x = 0; x < from.size(); ++x) row[x] = swap ? swap_red_blue(from[x]) : from[x];
  }
  memory_.clean();
  return true;
}

bool SklGdImage::write_pixels(ArrayView<const uint32_t> pixels) {
  if (pixels.size() != uint64_t{desc_.extent.width} * desc_.extent.height) [[unlikely]] return false;
  return write_rect(g::Rect2D{0, 0, desc_.extent.width, desc_.extent.height}, pixels, desc_.extent.width);
}

bool SklGdImage::copies_from(const g::IImage& source) const {
  // Two colour images of this device of one format: the blitter copies them (copy_image).
  if (!owner_.owns_image(&source) || depth()) return false;
  return source.format() == desc_.format;
}

// ---------------------------------------------------------------- device

struct IntelSklGraphicsDevice::DrawState {
  const SklGdPipeline* pipeline = nullptr;
  SklGdBuffer* vertex[kGdVertexBuffers] = {};
  uint64_t vertex_offset[kGdVertexBuffers] = {};
  SklGdBuffer* index = nullptr;
  uint64_t index_offset = 0;
  g::IndexType index_type = g::IndexType::Uint16;
  ConstByteView constants;
  SklGdImage* texture[kGdTextureUnits] = {};
  g::SamplerDesc sampler[kGdTextureUnits];
  bool has_viewport = false, has_scissor = false;
  g::Viewport viewport;
  g::Rect2D scissor;
  g::PrimitiveTopology topology = g::PrimitiveTopology::TriangleList;
  // The clear's own vertices (absolute), used instead of `vertex` when set.
  uint64_t fixed_vertex_address = 0;
  uint32_t fixed_vertex_bytes = 0;
};

struct IntelSklGraphicsDevice::Job {
  intel_mem::IntelMemCommandWriter w;
  uint64_t surface_used = 0, dynamic_used = 0;
  SklGdImage* colour[kGdColourTargets] = {};
  uint32_t colour_count = 0;
  SklGdImage* depth = nullptr;
  uint32_t width = 0, height = 0;
  uint32_t null_surface = 0;
  uint32_t target_surface[kGdColourTargets] = {};
  uint64_t scratch = 0;          // the post-sync scratch qword the PIPE_CONTROL rules write
  uint32_t urb_rows = 0;         // the VS URB entry size last programmed (0: none yet)
  VfCacheTracker vf;
  uint32_t draws = 0;
};

IntelSklGraphicsDevice::IntelSklGraphicsDevice(allocators::IAllocator& allocator, IntelSklGt& gt, const gpu::IShaderBackend& backend)
    : allocator_(allocator), gt_(gt), backend_(backend), limits_(limits_of(gt.identity())), commands_(uint16_t{900}), buffers_(allocator),
      images_(allocator), modules_(allocator), pipelines_(allocator), recorders_(allocator) {}

IntelSklGraphicsDevice::~IntelSklGraphicsDevice() { shutdown(); }

bool IntelSklGraphicsDevice::fail(SklGdFailure failure, uint32_t line) {
  if (failure_ == SklGdFailure::None) {
    failure_ = failure;
    failure_line_ = line;
  }
  return false;
}

void IntelSklGraphicsDevice::release_memory() {
  // The contexts first (each waits for its last request to leave the engine), then what their batches used.
  render_ = UniquePointer<IntelSklClientContext>();
  blit_ = UniquePointer<IntelSklClientContext>();
  recorders_.clear();
  pipelines_.clear();
  modules_.clear();
  images_.clear();
  buffers_.clear();
  clear_vs_ = nullptr;
  for (SklGdShaderModule*& m : clear_fs_) m = nullptr;
  job_.release();
  code_.release();
  scratch_ = UniquePointer<IntelSklClientBuffer>();
  code_used_ = 0;
  scratch_per_thread_ = 0;
}

void IntelSklGraphicsDevice::shutdown() {
  kernel::ScopedMutex lock(lock_);
  ready_ = false;
  release_memory();
}

void IntelSklGraphicsDevice::suspend() {
  kernel::ScopedMutex lock(lock_);   // (a submit in progress ends first)
  __atomic_store_n(&suspended_, true, __ATOMIC_RELEASE);
}

void IntelSklGraphicsDevice::resume() {
  kernel::ScopedMutex lock(lock_);
  __atomic_store_n(&suspended_, false, __ATOMIC_RELEASE);
}

bool IntelSklGraphicsDevice::initialize() {
  begin_call();
  if (ready_) return true;
  if (!gt_.accepting()) [[unlikely]] return fail(SklGdFailure::NotReady);
  bool ok = job_.allocate(gt_, kGdJobBytes) == MemStatus::Ok && code_.allocate(gt_, kGdCodeBytes) == MemStatus::Ok;
  if (!ok) [[unlikely]] (void)fail(SklGdFailure::OutOfMemory);
  if (ok) {
    render_ = UniquePointer<IntelSklClientContext>::make(allocator_, gt_, Engine::Rcs0);
    blit_ = UniquePointer<IntelSklClientContext>::make(allocator_, gt_, Engine::Bcs0);
    ok = render_ && blit_;
    if (!ok) [[unlikely]] (void)fail(SklGdFailure::OutOfMemory);
  }
  if (ok) {
    ok = render_->create() == MemStatus::Ok && blit_->create() == MemStatus::Ok;
    if (!ok) [[unlikely]] (void)fail(SklGdFailure::NotReady);
  }
  if (ok) {
    clear_vs_ = modules_.emplace(allocator_, g::ShaderStage::Vertex);
    ok = clear_vs_ && append_text(clear_vs_->text, kClearVertexProgram) &&
         compile_into(*clear_vs_, g::ShaderStage::Vertex, clear_vs_->text.view(), 1);
    if (!ok) [[unlikely]] (void)fail(SklGdFailure::OutOfMemory);
  }
  if (ok) ok = clear_fragment(1) != nullptr;
  if (!ok) [[unlikely]] {
    const SklGdFailure why = failure_;
    const uint32_t line = failure_line_;
    release_memory();
    failure_ = why;
    failure_line_ = line;
    return false;
  }
  // kFeatureVertexFormats only when every format of the interface has a VF format.
  vertex_formats_ = true;
  for (uint32_t f = 0; f < g::kVertexFormatCount; ++f) {
    SklVertexFormat vf;
    vertex_formats_ = vertex_formats_ && skl_vertex_format(static_cast<g::VertexFormat>(f), &vf);
  }
  ready_ = true;
  return true;
}

g::DeviceInfo IntelSklGraphicsDevice::info() const {
  g::DeviceInfo d;
  d.name = "Intel Gen9";
  d.kind = g::DeviceKind::Gpu;
  d.accelerated = true;
  d.max_push_constant_bytes = kGdPushConstantBytes;
  d.features = g::kFeatureBlendState | g::kFeatureInstancing | g::kFeatureLines | g::kFeatureMultipleTargets | g::kFeatureIndependentBlend |
               g::kFeatureAddressModes | (vertex_formats_ ? g::kFeatureVertexFormats : 0u);
  d.blend_constant = true;
  d.limits.vertex_attributes = kGdVertexAttributes;
  d.limits.varyings = kGdVaryings;
  d.limits.texture_units = kGdTextureUnits;
  d.limits.color_targets = kGdColourTargets;
  d.limits.vertex_buffers = kGdVertexBuffers;
  return d;
}

bool IntelSklGraphicsDevice::owns_image(const g::IImage* image) const { return owned(images_, image) != nullptr; }

uint64_t IntelSklGraphicsDevice::code_offset(const g::IShaderModule* module) const {
  const SklGdShaderModule* m = owned(modules_, module);
  return m ? m->program.code_offset : ~uint64_t{0};
}

g::IBuffer* IntelSklGraphicsDevice::create_buffer(uint64_t size, uint32_t usage) {
  begin_call();
  if (!usable()) [[unlikely]] {
    (void)fail(SklGdFailure::NotReady);
    return nullptr;
  }
  // Storage, stream output and bound constant buffers belong to features this device does not offer.
  constexpr uint32_t kTaken = g::kBufferVertex | g::kBufferIndex;
  if (size == 0 || (usage & ~kTaken) != 0) [[unlikely]] {
    (void)fail(SklGdFailure::Unsupported);
    return nullptr;
  }
  SklGdBuffer* b = buffers_.emplace(size, usage);
  if (!b) [[unlikely]] {
    (void)fail(SklGdFailure::OutOfMemory);
    return nullptr;
  }
  if (b->memory().allocate(gt_, size) != MemStatus::Ok) [[unlikely]] {
    (void)buffers_.erase(b);
    (void)fail(SklGdFailure::OutOfMemory);
    return nullptr;
  }
  return b;
}

void IntelSklGraphicsDevice::destroy_buffer(g::IBuffer* buffer) {
  SklGdBuffer* b = owned(buffers_, buffer);
  if (b) (void)buffers_.erase(b);
}

g::IImage* IntelSklGraphicsDevice::create_image(const g::ImageDesc& desc) {
  begin_call();
  if (!usable()) [[unlikely]] {
    (void)fail(SklGdFailure::NotReady);
    return nullptr;
  }
  const bool depth = desc.format == g::Format::D32Float;
  const Optional<uint32_t> colour = colour_format(desc.format);
  constexpr uint32_t kColourUsage = g::kImageColorAttachment | g::kImagePresent | g::kImageSampled;
  const bool usage_ok = depth ? desc.usage == g::kImageDepthAttachment : (desc.usage & ~kColourUsage) == 0 && desc.usage != 0;
  if ((!depth && !colour.has_value()) || !usage_ok || desc.stencil || desc.mip_levels != 1 || desc.kind != g::TextureKind::Texture2D ||
      desc.layers != 1 || desc.samples != 1 || desc.centre_samples || desc.extent.width == 0 || desc.extent.height == 0 ||
      desc.extent.width > kGdMaxDimension || desc.extent.height > kGdMaxDimension) [[unlikely]] {
    (void)fail(SklGdFailure::Unsupported);
    return nullptr;
  }
  // 11.2: colour images linear (the CPU reads and writes them in place, the display and the blitter take them), 64-byte rows; the
  // depth buffer Y-tiled (a depth surface may not be linear).
  const uint32_t surface = depth ? uint32_t{format::kR32Float} : colour.value();
  const format::FormatInfo* info = find_format(surface);
  SurfaceDesc sd;
  sd.dim = SurfaceDim::D2;
  sd.tiling = depth ? Tiling::Y : Tiling::Linear;
  sd.usage = depth ? SurfaceUsage::Depth : SurfaceUsage::Color;
  sd.element = info ? element_of(*info) : ElementLayout{};
  sd.width = desc.extent.width;
  sd.height = desc.extent.height;
  sd.scanout = !depth;
  SurfaceLayout layout;
  if (!info || compute_surface_layout(sd, &layout) != MemStatus::Ok) [[unlikely]] {
    (void)fail(SklGdFailure::Unsupported);
    return nullptr;
  }
  SklGdImage* image = images_.emplace(*this, desc);
  if (!image) [[unlikely]] {
    (void)fail(SklGdFailure::OutOfMemory);
    return nullptr;
  }
  image->set_layout(layout, surface);
  if (image->memory().allocate(gt_, layout.allocation_bytes) != MemStatus::Ok) [[unlikely]] {
    (void)images_.erase(image);
    (void)fail(SklGdFailure::OutOfMemory);
    return nullptr;
  }
  return image;
}

void IntelSklGraphicsDevice::destroy_image(g::IImage* image) {
  SklGdImage* i = owned(images_, image);
  if (i) (void)images_.erase(i);
}

// Code goes into the instruction heap one kernel after another, aligned as the back end asks (at least 64 bytes), with its prefetch
// padding inside the heap after it. The space is taken back when no module and no pipeline of the caller's is left.
bool IntelSklGraphicsDevice::compile_into(SklGdShaderModule& module, g::ShaderStage stage, ConstByteView text, uint32_t colour_targets) {
  shader_message_ = "";
  gpu::ShaderSource source;
  source.stage = stage == g::ShaderStage::Fragment ? gpu::ShaderBackendStage::Fragment : gpu::ShaderBackendStage::Vertex;
  source.text = StringView(text);
  gpu::ShaderOptions options;
  options.color_targets = colour_targets;
  gpu::ShaderBinary binary(allocator_);
  const gpu::ShaderError error = backend_.compile(source, options, binary);
  if (error != gpu::ShaderError::None) [[unlikely]] {
    shader_message_ = binary.message;
    return fail(error == gpu::ShaderError::OutOfMemory ? SklGdFailure::OutOfMemory : SklGdFailure::ShaderRefused);
  }
  const uint32_t* t = binary.metadata.target;
  // The 3DSTATE_VS / 3DSTATE_PS this device writes: SIMD8 kernels, the pushed constants at the dispatch start register and the URB or
  // setup data right after them.
  if (t[st::kDispatchSimd] != 8 || t[st::kInputStart] != t[st::kConstantStart] + t[st::kConstantRegisters]) [[unlikely]] {
    shader_message_ = "the kernel's payload is not the SIMD8 layout this device programs";
    return fail(SklGdFailure::ShaderRefused);
  }
  const uint64_t align = binary.metadata.code_alignment > kCodeAlign ? binary.metadata.code_alignment : kCodeAlign;
  const uint64_t bytes = binary.code.size();
  const uint64_t padding = t[st::kPrefetchPadding];
  const uint64_t start = align_up(code_used_, align);
  if (bytes == 0 || start > kGdCodeBytes || bytes > kGdCodeBytes - start || padding > kGdCodeBytes - start - bytes) [[unlikely]] {
    shader_message_ = "the instruction heap is full";
    return fail(SklGdFailure::TooLarge);
  }
  ByteView place = code_.view().subview(start, bytes + padding);
  if (!place.first(bytes).copy_from(binary.code.view())) [[unlikely]] return fail(SklGdFailure::OutOfMemory);
  place.subview(bytes, padding).fill(0);
  code_.clean();
  module.program.metadata = binary.metadata;
  module.program.code_offset = start;
  module.program.code_bytes = static_cast<uint32_t>(bytes);
  module.program.colour_targets = colour_targets;
  code_used_ = start + bytes;
  return true;
}

SklGdShaderModule* IntelSklGraphicsDevice::clear_fragment(uint32_t targets) {
  if (targets == 0 || targets > kGdColourTargets) [[unlikely]] return nullptr;
  SklGdShaderModule*& fs = clear_fs_[targets - 1];
  if (fs) return fs;
  fs = modules_.emplace(allocator_, g::ShaderStage::Fragment);
  if (!fs || !append_text(fs->text, kClearFragmentProgram) || !compile_into(*fs, g::ShaderStage::Fragment, fs->text.view(), targets)) [[unlikely]] {
    if (fs) (void)modules_.erase(fs);
    fs = nullptr;
    (void)fail(SklGdFailure::OutOfMemory);
    return nullptr;
  }
  return fs;
}

g::IShaderModule* IntelSklGraphicsDevice::create_shader_module(const g::ShaderModuleDesc& desc) {
  begin_call();
  if (!usable()) [[unlikely]] {
    (void)fail(SklGdFailure::NotReady);
    return nullptr;
  }
  // DriverArchitecture.md 4.4: vertex and fragment programs of TGSI text through the EU back end. It compiles no compute, geometry or
  // tessellation stage (status file R6), and the device runs no CPU functions.
  if ((desc.stage != g::ShaderStage::Vertex && desc.stage != g::ShaderStage::Fragment) || !desc.tgsi || desc.writes_point_size ||
      desc.writes_coverage || desc.sample_shading || desc.rasterizer_ordered) [[unlikely]] {
    shader_message_ = "only TGSI vertex and fragment programs";
    (void)fail(SklGdFailure::Unsupported);
    return nullptr;
  }
  SklGdShaderModule* module = modules_.emplace(allocator_, desc.stage);
  if (!module) [[unlikely]] {
    (void)fail(SklGdFailure::OutOfMemory);
    return nullptr;
  }
  if (!append_text(module->text, desc.tgsi)) [[unlikely]] {
    (void)modules_.erase(module);
    (void)fail(SklGdFailure::OutOfMemory);
    return nullptr;
  }
  if (!compile_into(*module, desc.stage, module->text.view(), 1)) [[unlikely]] {
    (void)modules_.erase(module);
    return nullptr;
  }
  return module;
}

void IntelSklGraphicsDevice::destroy_shader_module(g::IShaderModule* module) {
  SklGdShaderModule* m = owned(modules_, module);
  if (!m || m == clear_vs_) return;   // (the device's own programs stay)
  for (SklGdShaderModule* p : clear_fs_)
    if (p == m) return;
  (void)modules_.erase(m);
  // Only the device's programs left: the heap after them is free again.
  uint32_t own = clear_vs_ ? 1 : 0;
  for (SklGdShaderModule* p : clear_fs_) own += p != nullptr;
  if (pipelines_.count() == 0 && modules_.count() == own) {
    uint64_t end = 0;
    ObjectCursor cursor;
    for (bool more = modules_.first(&cursor); more; more = modules_.next(&cursor)) {
      const SklGdProgram& p = modules_.element(cursor)->program;
      end = p.code_offset + p.code_bytes > end ? p.code_offset + p.code_bytes : end;
    }
    code_used_ = end;
  }
}

bool IntelSklGraphicsDevice::ensure_scratch(uint32_t per_thread_bytes) {
  if (per_thread_bytes <= scratch_per_thread_) return true;
  // Gen8Broadwell.md 11.6: the buffer holds the per-thread size for every thread a stage may run; scratch is indexed by thread ID, and
  // the IDs of a subslice run to its compute thread count (EUs x threads per EU, 1.3), so every ID of every subslice gets its space.
  const uint64_t threads = uint64_t{limits_.max_cs_threads} * limits_.design_slices * limits_.design_subslices;
  // The larger buffer first, then the old one goes: on failure the pipelines made so far keep theirs. (No batch is in flight here:
  // submit() waits for each.)
  UniquePointer<IntelSklClientBuffer> memory = UniquePointer<IntelSklClientBuffer>::make(allocator_);
  if (!memory || memory->allocate(gt_, threads * per_thread_bytes) != MemStatus::Ok) [[unlikely]] return fail(SklGdFailure::OutOfMemory);
  scratch_ = static_cast<UniquePointer<IntelSklClientBuffer>&&>(memory);
  scratch_per_thread_ = per_thread_bytes;
  return true;
}

g::IPipeline* IntelSklGraphicsDevice::create_graphics_pipeline(const g::GraphicsPipelineDesc& d) {
  begin_call();
  if (!usable()) [[unlikely]] {
    (void)fail(SklGdFailure::NotReady);
    return nullptr;
  }
  const SklGdShaderModule* vs = owned(modules_, d.vertex_shader);
  const SklGdShaderModule* fs = owned(modules_, d.fragment_shader);
  if (!vs || vs->stage() != g::ShaderStage::Vertex || (d.fragment_shader && (!fs || fs->stage() != g::ShaderStage::Fragment))) [[unlikely]] {
    (void)fail(SklGdFailure::StateRefused);
    return nullptr;
  }
  // What the device does not offer (DeviceInfo): refused rather than ignored where it would draw something else.
  bool dual = d.blend.custom && d.blend.uses_dual_source();
  if (d.independent_blend)
    for (const g::BlendState& b : d.target_blend) dual = dual || (b.custom && b.uses_dual_source());
  const bool unsupported = d.geometry_shader || d.hull_shader || d.domain_shader || d.stream_output_count != 0 || d.multisample ||
                           d.alpha_to_coverage || d.stencil.enable || d.clip_distances != 0 || d.cull_distances != 0 || d.conservative ||
                           d.vertex_stores || d.fragment_stores || d.geometry_stores || d.tessellation_stores || dual || d.depth_bias_modes != 0;
  if (unsupported || d.color_target_count == 0 || d.color_target_count > kGdColourTargets || d.texture_count > kGdTextureUnits ||
      d.attribute_count > g::kMaxVertexAttributes || d.varying_count > kGdVaryings) [[unlikely]] {
    (void)fail(SklGdFailure::Unsupported);
    return nullptr;
  }
  // The fragment program: the module's, compiled again for this pipeline's target count when it differs; no module: the clear program
  // of the target count with every write masked (nothing reaches the targets, the depth test still runs).
  SklGdProgram fs_program;
  if (fs) {
    if (fs->program.colour_targets == d.color_target_count) {
      fs_program = fs->program;
    } else {
      SklGdShaderModule again(allocator_, g::ShaderStage::Fragment);
      if (!compile_into(again, g::ShaderStage::Fragment, fs->text.view(), d.color_target_count)) [[unlikely]] return nullptr;
      fs_program = again.program;
    }
  } else {
    const SklGdShaderModule* none = clear_fragment(d.color_target_count);
    if (!none) [[unlikely]] return nullptr;
    fs_program = none->program;
  }
  SklGdPipeline* p = pipelines_.emplace();
  if (!p) [[unlikely]] {
    (void)fail(SklGdFailure::OutOfMemory);
    return nullptr;
  }
  auto refuse = [&](SklGdFailure why, const char* message) -> g::IPipeline* {
    (void)pipelines_.erase(p);
    shader_message_ = message;
    (void)fail(why);
    return nullptr;
  };
  p->vs = vs->program;
  p->fs = fs_program;
  const gpu::ShaderMetadata& vm = p->vs.metadata;
  const gpu::ShaderMetadata& fm = p->fs.metadata;
  namespace vc = enums::VertexComponentControl3d;
  // --- Vertex elements: element k is the k-th vertex input that is not a system value (IntelEuShaderBackend.hpp), fed by the attribute at
  // that input's location; the VertexID / InstanceID element last.
  uint32_t k = 0;
  for (uint32_t i = 0; i < vm.input_count && i < gpu::ShaderMetadata::kMaxInputs; ++i) {
    const gcn::TgsiSemantic sem = vm.inputs[i].semantic;
    if (sem == gcn::TgsiSemantic::VertexId || sem == gcn::TgsiSemantic::Instance) continue;
    if (k >= kGdMaxElements) [[unlikely]] return refuse(SklGdFailure::Unsupported, "more vertex elements than 3DSTATE_VERTEX_ELEMENTS holds");
    SklGdElement& e = p->elements[k++];
    const g::VertexAttribute* a = nullptr;
    for (uint32_t j = 0; j < d.attribute_count; ++j)
      if (d.attributes[j].location == i) a = &d.attributes[j];
    if (!a) {
      if ((vm.attributes_used >> i) & 1u) [[unlikely]] return refuse(SklGdFailure::StateRefused, "the vertex program reads an input no attribute feeds");
      e.valid = false;
      e.components[0] = e.components[1] = e.components[2] = vc::kStore0;
      e.components[3] = vc::kStore1Fp;
      continue;
    }
    SklVertexFormat f;
    if (a->slot >= kGdVertexBuffers || !skl_vertex_format(a->format, &f) || a->offset > 2047) [[unlikely]] {
      return refuse(SklGdFailure::Unsupported, "a vertex attribute the VF cannot read");
    }
    if (!g::vertex_format_packed(a->format) && a->format > g::VertexFormat::Float4 && !vertex_formats_) [[unlikely]] {
      return refuse(SklGdFailure::Unsupported, "a vertex format the device does not offer");
    }
    const uint32_t stride = a->slot == 0 ? d.vertex_stride : d.slot_strides[a->slot];
    if (stride > 2048) [[unlikely]] return refuse(SklGdFailure::Unsupported, "a vertex stride above 2048 bytes");
    e.valid = true;
    e.format = f.format;
    e.offset = a->offset;
    for (uint32_t c = 0; c < 4; ++c) e.components[c] = c < f.components ? vc::kStoreSrc : c < 3 ? vc::kStore0 : f.integer ? vc::kStore1Int : vc::kStore1Fp;
    p->slot_stride[a->slot] = stride;
    if (a->per_instance && a->step_rate == 0) {
      // Every instance reads the draw's first instance's element: a buffer of pitch 0 at that element (kSklGdFixedBufferBase + slot).
      e.buffer = kSklGdFixedBufferBase + a->slot;
      p->fixed_slots |= 1u << a->slot;
    } else {
      e.buffer = a->slot;
      e.per_instance = a->per_instance;
      e.step_rate = a->per_instance ? a->step_rate : 1;
      p->slots_used |= 1u << a->slot;
    }
  }
  if (vm.target[st::kSgvElement] != st::kNone) {
    if (k >= kGdMaxElements + 1) [[unlikely]] return refuse(SklGdFailure::Unsupported, "more vertex elements than 3DSTATE_VERTEX_ELEMENTS holds");
    SklGdElement& e = p->elements[k];
    e.valid = false;
    for (uint32_t& c : e.components) c = vc::kStore0;
    p->sgv_element = k++;
    p->vertex_id = vm.target[st::kVertexIdComponent] != st::kNone;
    p->instance_id = vm.target[st::kInstanceIdComponent] != st::kNone;
    p->vertex_id_component = p->vertex_id ? vm.target[st::kVertexIdComponent] : 0;
    p->instance_id_component = p->instance_id ? vm.target[st::kInstanceIdComponent] : 0;
  }
  if (k != vm.target[st::kVertexElements]) [[unlikely]] return refuse(SklGdFailure::ShaderRefused, "the vertex elements do not match the kernel's payload");
  if (k == 0) [[unlikely]] return refuse(SklGdFailure::Unsupported, "a vertex program without inputs (the VF delivers at least one element)");
  p->element_count = k;
  // --- The fragment inputs: setup input n is the n-th interpolated input, read from the VUE slot of the vertex output of its semantic.
  p->vue_slots = vm.target[st::kVueSlots];
  p->sbe_count = fm.target[st::kSetupInputs];
  if (p->sbe_count > kGdVaryings) [[unlikely]] return refuse(SklGdFailure::Unsupported, "more than 16 interpolated fragment inputs");
  for (uint32_t i = 0; i < fm.input_count && i < gpu::ShaderMetadata::kMaxInputs; ++i) {
    const gpu::ShaderLink& in = fm.inputs[i];
    if (in.location == gpu::ShaderLink::kNoLocation) continue;
    if (in.location >= p->sbe_count) [[unlikely]] return refuse(SklGdFailure::ShaderRefused, "a fragment input outside the setup data");
    SklGdSbeInput& s = p->sbe[in.location];
    s.flat = in.flat;
    s.vue_slot = -1;
    for (uint32_t o = 0; o < vm.output_count && o < gpu::ShaderMetadata::kMaxOutputs; ++o) {
      const gpu::ShaderLink& out = vm.outputs[o];
      if (out.location != gpu::ShaderLink::kNoLocation && out.semantic == in.semantic && out.semantic_index == in.semantic_index) {
        s.vue_slot = out.location;
      }
    }
  }
  // --- Rasteriser, depth, blending.
  using R = packet::State3dRaster;
  p->cull = d.cull_mode == g::CullMode::Back ? R::kCullModeBack : d.cull_mode == g::CullMode::Front ? R::kCullModeFront : R::kCullModeNone;
  p->front_ccw = d.front_face == g::FrontFace::CounterClockwise;
  p->depth_clip = d.depth_clip;
  p->depth_test = d.depth_test;
  p->depth_write = d.depth_test && d.depth_write;
  p->depth_compare = compare_of(d.depth_compare);
  const bool masked = !fs;
  for (uint32_t t = 0; t < kGdColourTargets; ++t) {
    const g::BlendState& b = t > 0 && d.independent_blend ? d.target_blend[t - 1] : d.blend;
    p->blend[t] = blend_target_of(b, t > 0 && d.independent_blend ? false : d.alpha_blend);
    if (masked) p->blend[t].write_mask = 0;
    p->independent_alpha = p->independent_alpha || (p->blend[t].enable && (p->blend[t].src_alpha != p->blend[t].src_color ||
                                                                           p->blend[t].dst_alpha != p->blend[t].dst_color ||
                                                                           p->blend[t].alpha_op != p->blend[t].color_op));
  }
  for (uint32_t c = 0; c < 4; ++c) p->blend_constant[c] = d.blend.constant[c];
  // --- Textures, constants and scratch.
  p->texture_count = d.texture_count;
  const uint32_t units = d.texture_count >= 32 ? ~0u : (1u << d.texture_count) - 1;
  if (fs && (fm.samplers_used & ~units) != 0) [[unlikely]] return refuse(SklGdFailure::StateRefused, "the fragment program samples a unit the pipeline does not bind");
  if (vm.samplers_used != 0) [[unlikely]] return refuse(SklGdFailure::Unsupported, "texture lookups in the vertex program");
  const uint32_t rows = vm.constant_rows > fm.constant_rows ? vm.constant_rows : fm.constant_rows;
  p->constant_bytes_ = rows * 16 < kGdPushConstantBytes ? rows * 16 : kGdPushConstantBytes;
  const uint32_t scratch = vm.target[st::kScratchBytes] > fm.target[st::kScratchBytes] ? vm.target[st::kScratchBytes] : fm.target[st::kScratchBytes];
  if (scratch != 0) {
    // Gen8Broadwell.md 11.6: 1 KiB << n, n from 0 to 11.
    uint32_t per_thread = 1024;
    while (per_thread < scratch && per_thread < (2u << 20)) per_thread <<= 1;
    if (per_thread < scratch) [[unlikely]] return refuse(SklGdFailure::TooLarge, "more scratch space than a thread can have");
    if (!ensure_scratch(per_thread)) [[unlikely]] return refuse(failure_ == SklGdFailure::None ? SklGdFailure::OutOfMemory : failure_, "no scratch space");
    p->scratch_bytes = per_thread;
  }
  return p;
}

void IntelSklGraphicsDevice::destroy_pipeline(g::IPipeline* pipeline) {
  SklGdPipeline* p = owned(pipelines_, pipeline);
  if (p) (void)pipelines_.erase(p);
}

g::ICommandBuffer* IntelSklGraphicsDevice::create_command_buffer() {
  begin_call();
  if (!ready_) [[unlikely]] {
    (void)fail(SklGdFailure::NotReady);
    return nullptr;
  }
  SklGdCommands* c = recorders_.emplace(allocator_, kGdPushConstantBytes);
  if (!c) [[unlikely]] (void)fail(SklGdFailure::OutOfMemory);
  return c;
}

void IntelSklGraphicsDevice::destroy_command_buffer(g::ICommandBuffer* commands) {
  SklGdCommands* c = owned(recorders_, commands);
  if (c) (void)recorders_.erase(c);
}

bool IntelSklGraphicsDevice::present(g::IImage* image) {
  begin_call();
  kernel::ScopedMutex lock(lock_);
  SklGdImage* i = owned(images_, image);
  IGraphicsProcessingUnit* display = display_source_ ? display_source_(display_context_) : nullptr;
  if (!ready_ || suspended()) [[unlikely]] return fail(SklGdFailure::NotReady);
  if (!i || !display || (i->usage() & g::kImagePresent) == 0 || i->depth()) [[unlikely]] return fail(SklGdFailure::NoDisplay);
  const g::Extent2D e = i->extent();
  List<uint32_t> pixels(allocator_);
  if (!pixels.resize(uint64_t{e.width} * e.height)) [[unlikely]] return fail(SklGdFailure::OutOfMemory);
  if (!i->read_pixels(pixels.view())) [[unlikely]] return fail(SklGdFailure::NoDisplay);
  display->blit(0, 0, e.width, e.height, pixels.view().data(), e.width);
  display->present();
  return true;
}

// ---------------------------------------------------------------- jobs

bool IntelSklGraphicsDevice::dynamic_alloc(Job& job, uint64_t bytes, uint64_t align, ArrayView<uint32_t>* view, uint32_t* offset) {
  const uint64_t start = align_up(job.dynamic_used, align);
  if (start > kGdDynamicBytes || bytes > kGdDynamicBytes - start) [[unlikely]] return fail(SklGdFailure::TooLarge);
  ByteView bytes_view = job_.view().subview(kGdDynamicOffset + start, bytes);
  bytes_view.fill(0);
  *view = bytes_view.cast<uint32_t>();
  *offset = static_cast<uint32_t>(start);
  job.dynamic_used = start + bytes;
  return true;
}

bool IntelSklGraphicsDevice::surface_alloc(Job& job, uint64_t bytes, uint64_t align, ArrayView<uint32_t>* view, uint32_t* offset) {
  const uint64_t start = align_up(job.surface_used, align);
  if (start > kGdSurfaceBytes || bytes > kGdSurfaceBytes - start) [[unlikely]] return fail(SklGdFailure::TooLarge);
  ByteView bytes_view = job_.view().subview(start, bytes);
  bytes_view.fill(0);
  *view = bytes_view.cast<uint32_t>();
  *offset = static_cast<uint32_t>(start);
  job.surface_used = start + bytes;
  return true;
}

namespace {

// RENDER_SURFACE_STATE of a 2D, single-level, single-sample surface.
struct SurfaceInfo {
  uint64_t address = 0;
  uint32_t format = 0;
  uint32_t width = 0, height = 0, pitch = 0;
  Tiling tiling = Tiling::Linear;
  uint8_t halign_code = 1, valign_code = 1;
};
bool build_surface_state(const SurfaceInfo& s, ArrayView<uint32_t> view) {
  using S = state::RenderSurfaceState;
  namespace c = enums::ShaderChannelSelect;
  StateWriter w(view);
  w.set(S::kSurfaceType, S::kSurfaceTypeSurftype2d);
  w.set(S::kSurfaceFormat, s.format);
  w.set(S::kTileMode, s.tiling == Tiling::Y ? S::kTileModeYmajor : S::kTileModeLinear);
  w.set(S::kSurfaceHorizontalAlignment, s.halign_code ? s.halign_code : 1);
  w.set(S::kSurfaceVerticalAlignment, s.valign_code ? s.valign_code : 1);
  w.set(S::kMocs, kMocs);
  w.set(S::kWidth, s.width - 1);
  w.set(S::kHeight, s.height - 1);
  w.set(S::kSurfacePitch, s.pitch - 1);
  w.set(S::kMipTailStartLod, kNoMipTail);
  w.set(S::kShaderChannelSelectRed, c::kRed);
  w.set(S::kShaderChannelSelectGreen, c::kGreen);
  w.set(S::kShaderChannelSelectBlue, c::kBlue);
  w.set(S::kShaderChannelSelectAlpha, c::kAlpha);
  w.address(S::kSurfaceBaseAddress, s.address);
  return w.ok() && s.width != 0 && s.height != 0 && s.pitch != 0;
}
bool build_null_surface(ArrayView<uint32_t> view) {
  using S = state::RenderSurfaceState;
  StateWriter w(view);
  w.set(S::kSurfaceType, S::kSurfaceTypeSurftypeNull);
  w.set(S::kSurfaceFormat, format::kB8g8r8a8Unorm);
  w.set(S::kMocs, kMocs);
  return w.ok();
}
bool binding_entry(uint32_t surface_offset, uint32_t* out) {
  uint32_t word[1] = {0};
  StateWriter w(ArrayView<uint32_t>(word, 1));
  w.address(state::BindingTableState::kSurfaceStatePointer, surface_offset);
  *out = word[0];
  return w.ok();
}

}  // namespace

bool IntelSklGraphicsDevice::begin_job(Job& job, const g::RenderPassBegin& pass) {
  // The targets: colour targets 0 .. n-1 without gaps (the first present image sets the size), then the depth image.
  bool gap = false;
  for (uint32_t i = 0; i < kGdColourTargets; ++i) {
    g::IImage* given = i == 0 ? pass.color : pass.extra_colors[i - 1];
    if (!given) {
      gap = true;
      continue;
    }
    SklGdImage* image = owned(images_, given);
    if (gap || !image || image->depth() || (image->usage() & g::kImageColorAttachment) == 0) [[unlikely]] return fail(SklGdFailure::BadPass);
    job.colour[job.colour_count++] = image;
  }
  if (pass.depth) {
    job.depth = owned(images_, pass.depth);
    if (!job.depth || !job.depth->depth()) [[unlikely]] return fail(SklGdFailure::BadPass);
  }
  if (job.colour_count == 0 && !job.depth) [[unlikely]] return fail(SklGdFailure::BadPass);
  const g::Extent2D size = job.colour_count ? job.colour[0]->extent() : job.depth->extent();
  job.width = size.width;
  job.height = size.height;
  for (uint32_t i = 0; i < job.colour_count; ++i)
    if (job.colour[i]->extent().width != size.width || job.colour[i]->extent().height != size.height) [[unlikely]] return fail(SklGdFailure::BadPass);
  if (job.depth && (job.depth->extent().width != size.width || job.depth->extent().height != size.height)) [[unlikely]] return fail(SklGdFailure::BadPass);
  for (uint32_t i = 0; i <= kGdColourTargets; ++i)
    if (pass.first_layer[i] != 0 || pass.layer_count[i] != 1 || pass.level[i] != 0) [[unlikely]] return fail(SklGdFailure::Unsupported);
  if (pass.depth && pass.clear_stencil && job.depth->usage() == 0) [[unlikely]] return fail(SklGdFailure::BadPass);

  job.w = intel_mem::IntelMemCommandWriter(job_.dwords().subview(kGdBatchOffset / 4, kGdBatchBytes / 4));
  ArrayView<uint32_t> scratch;
  uint32_t scratch_offset = 0;
  if (!dynamic_alloc(job, 8, 8, &scratch, &scratch_offset)) [[unlikely]] return false;
  job.scratch = job_.address() + kGdDynamicOffset + scratch_offset;
  // 11.4: the render context setup (steps 1 to 7) with the device's heaps; constant buffer 0 addresses absolute (step 4).
  RenderSetup setup;
  setup.surface_state_base = job_.address();
  setup.dynamic_state_base = job_.address() + kGdDynamicOffset;
  setup.instruction_base = code_.address();
  setup.mocs = kMocs;
  setup.scratch_address = job.scratch;
  setup.drawing_width = job.width;
  setup.drawing_height = job.height;
  setup.l3 = default_l3_config(limits_);
  setup.push.kib[kPushVs] = static_cast<uint8_t>(limits_.push_constant_kib / 2);
  setup.push.kib[kPushPs] = static_cast<uint8_t>(limits_.push_constant_kib - limits_.push_constant_kib / 2);
  intel_mem::IntelMemCommandWriter& w = job.w;
  if (emit_render_context_setup(commands_, w, gt_.identity(), limits_, setup) != MemStatus::Ok) [[unlikely]] return fail(SklGdFailure::StateRefused);
  // What the CPU wrote since the last batch (vertex data, textures, constants): the VF cache (11.6, with its PIPE_CONTROL rules) and the
  // texture, constant and state caches invalidated.
  PipeControlContext pcc;
  pcc.scratch = job.scratch;
  if (emit_vf_invalidate(commands_, w, job.scratch, false) != MemStatus::Ok ||
      emit_pipe_control_checked(commands_, w, pcc, pc::kPipeControlTextureCacheInvalidate | pc::kPipeControlConstCacheInvalidate |
                                                       pc::kPipeControlStateCacheInvalidate | pc::kPipeControlCsStall) != MemStatus::Ok) [[unlikely]] {
    return fail(SklGdFailure::TooLarge);
  }
  job.vf.invalidated();
  PacketBuilder b(w);
  // One sample at the pixel centre, every sample enabled.
  if (b.begin<packet::State3dMultisample>()) b.set(packet::State3dMultisample::kPixelLocation, packet::State3dMultisample::kPixelLocationCenter);
  if (b.begin<packet::State3dSampleMask>()) b.set(packet::State3dSampleMask::kSampleMask, 1);
  // Stages this device never uses: disabled (zeroed packets: every enable bit clear).
  b.zero<packet::State3dHs>();
  b.zero<packet::State3dTe>();
  b.zero<packet::State3dDs>();
  b.zero<packet::State3dGs>();
  b.zero<packet::State3dStreamout>();
  b.zero<packet::State3dVf>();   // no cut index
  // Gen8 11.5: the depth, HiZ and stencil packets and 3DSTATE_CLEAR_PARAMS together. No HiZ, no stencil; a pass without a depth image
  // gets the null depth surface.
  if (b.begin<packet::State3dDepthBuffer>()) {
    using D = packet::State3dDepthBuffer;
    b.set(D::kSurfaceFormat, D::kSurfaceFormatD32Float);
    if (job.depth) {
      b.set(D::kSurfaceType, D::kSurfaceTypeSurftype2d);
      b.set(D::kDepthWriteEnable, 1);
      b.set(D::kSurfacePitch, job.depth->pitch() - 1);
      b.set_address(D::kSurfaceBaseAddress, job.depth->address());
      b.set(D::kWidth, job.width - 1);
      b.set(D::kHeight, job.height - 1);
      b.set(D::kMocs, kMocs);
      b.set(D::kMipTailStartLod, kNoMipTail);
    } else {
      b.set(D::kSurfaceType, D::kSurfaceTypeSurftypeNull);
    }
  }
  b.zero<packet::State3dHierDepthBuffer>();
  b.zero<packet::State3dStencilBuffer>();
  b.zero<packet::State3dClearParams>();
  if (!b.ok()) [[unlikely]] return fail(b.status() == MemStatus::NoSpace ? SklGdFailure::TooLarge : SklGdFailure::StateRefused);
  // The surface states of the targets (they stay for every draw of the pass) and the null surface.
  ArrayView<uint32_t> view;
  if (!surface_alloc(job, kSurfaceStateDwords * 4, 64, &view, &job.null_surface)) [[unlikely]] return false;
  if (!build_null_surface(view)) [[unlikely]] return fail(SklGdFailure::StateRefused);
  for (uint32_t i = 0; i < kGdColourTargets; ++i) {
    job.target_surface[i] = job.null_surface;
    if (i >= job.colour_count) continue;
    SurfaceInfo s;
    s.address = job.colour[i]->address();
    s.format = job.colour[i]->surface_format();
    s.width = job.width;
    s.height = job.height;
    s.pitch = job.colour[i]->pitch();
    s.halign_code = job.colour[i]->layout().halign_code;
    s.valign_code = job.colour[i]->layout().valign_code;
    if (!surface_alloc(job, kSurfaceStateDwords * 4, 64, &view, &job.target_surface[i])) [[unlikely]] return false;
    if (!build_surface_state(s, view)) [[unlikely]] return fail(SklGdFailure::StateRefused);
  }
  return true;
}

// The clear as a draw: one triangle that covers the targets (clip-space (-1,-1), (3,-1), (-1,3) at the clear depth), the fragment program
// that writes CONST[0] to every target, colour writes masked off when the colour is not cleared, the depth written with the test Always
// when it is.
bool IntelSklGraphicsDevice::clear_targets(Job& job, const g::RenderPassBegin& pass) {
  const bool colour = pass.clear_color && job.colour_count > 0;
  const bool depth = pass.clear_depth && job.depth;
  if (!colour && !depth) return true;
  const uint32_t targets = job.colour_count ? job.colour_count : 1;
  const SklGdShaderModule* fs = clear_fragment(targets);
  if (!fs) [[unlikely]] return false;
  UniquePointer<SklGdPipeline> holder = UniquePointer<SklGdPipeline>::make(allocator_);
  if (!holder) [[unlikely]] return fail(SklGdFailure::OutOfMemory);
  SklGdPipeline& p = *holder;
  p.vs = clear_vs_->program;
  p.fs = fs->program;
  namespace vc = enums::VertexComponentControl3d;
  p.elements[0].valid = true;
  p.elements[0].format = format::kR32g32b32a32Float;
  for (uint32_t& c : p.elements[0].components) c = vc::kStoreSrc;
  p.element_count = 1;
  p.slot_stride[0] = 16;
  p.slots_used = 1;
  p.vue_slots = p.vs.metadata.target[st::kVueSlots];
  p.cull = packet::State3dRaster::kCullModeNone;
  p.depth_clip = false;
  p.depth_test = depth;
  p.depth_write = depth;
  p.depth_compare = enums::CompareFunction3d::kAlways;
  for (SklGdBlendTarget& t : p.blend) t = opaque_target(colour ? 0xF : 0);
  ArrayView<uint32_t> vertices;
  uint32_t vertex_offset = 0;
  if (!dynamic_alloc(job, 3 * 16, 64, &vertices, &vertex_offset)) [[unlikely]] return false;
  const float z = clamp_float(pass.clear_depth_value, 0.0f, 1.0f);
  const float corners[3][2] = {{-1.0f, -1.0f}, {3.0f, -1.0f}, {-1.0f, 3.0f}};
  for (uint32_t v = 0; v < 3; ++v) {
    vertices[v * 4 + 0] = float_bits(corners[v][0]);
    vertices[v * 4 + 1] = float_bits(corners[v][1]);
    vertices[v * 4 + 2] = float_bits(z);
    vertices[v * 4 + 3] = float_bits(1.0f);
  }
  const float rgba[4] = {pass.clear_color_value.x, pass.clear_color_value.y, pass.clear_color_value.z, pass.clear_color_value.w};
  DrawState s;
  s.constants = floats_as_bytes(ArrayView<const float>(rgba, 4));
  s.fixed_vertex_address = job_.address() + kGdDynamicOffset + vertex_offset;
  s.fixed_vertex_bytes = 3 * 16;
  s.viewport = g::Viewport{0, 0, static_cast<float>(job.width), static_cast<float>(job.height), 0, 1};
  s.has_viewport = true;
  return write_draw(job, s, p, nullptr);
}

// 3DSTATE_VS to 3DSTATE_PS_BLEND of a pipeline.
bool IntelSklGraphicsDevice::write_stages(Job& job, const SklGdPipeline& p) {
  const uint32_t* vt = p.vs.metadata.target;
  const uint32_t* ft = p.fs.metadata.target;
  uint32_t scratch_code = 0;
  for (uint32_t bytes = 1024; bytes < p.scratch_bytes; bytes <<= 1) ++scratch_code;
  PacketBuilder b(job.w);
  if (b.begin<packet::State3dVs>()) {
    using V = packet::State3dVs;
    b.set_address(V::kKernelStartPointer, p.vs.code_offset);
    if (p.scratch_bytes && vt[st::kScratchBytes]) {
      b.set(V::kPerThreadScratchSpace, scratch_code);
      b.set_address(V::kScratchSpaceBasePointer, scratch_->address());
    }
    b.set(V::kVertexUrbEntryReadLength, (p.element_count + 1) / 2);
    b.set(V::kDispatchGrfStartRegisterForUrbData, vt[st::kConstantStart]);
    b.set(V::kEnable, 1);
    b.set(V::kSimd8DispatchEnable, 1);
    b.set(V::kStatisticsEnable, 1);
    b.set(V::kMaximumNumberOfThreads, limits_.max_vs_threads - 1);   // Gen8 11.5: the platform maximum - 1
    b.set(V::kVertexUrbEntryOutputLength, (p.vue_slots + 1) / 2);
  }
  const bool linear_bary = (ft[st::kBarycentricModes] & 0x38u) != 0;
  if (b.begin<packet::State3dClip>()) {
    using C = packet::State3dClip;
    b.set(C::kStatisticsEnable, 1);
    b.set(C::kClipEnable, 1);
    b.set(C::kApiMode, C::kApiModeApimodeD3d);   // clip-space z from 0 to w
    b.set(C::kGuardbandClipTestEnable, 1);
    b.set(C::kViewportXyClipTestEnable, 1);
    b.set(C::kClipMode, C::kClipModeClipmodeNormal);
    b.set(C::kNonPerspectiveBarycentricEnable, linear_bary ? 1 : 0);
    b.set(C::kForceZeroRtaIndexEnable, 1);
    b.set(C::kMinimumPointWidth, 1);        // u8.3: 0.125
    b.set(C::kMaximumPointWidth, 0x7FF);    // 255.875
  }
  if (b.begin<packet::State3dSf>()) {
    using S = packet::State3dSf;
    b.set(S::kViewportTransformEnable, 1);
    b.set(S::kStatisticsEnable, 1);
    b.set(S::kLineWidth, 1u << 7);          // u11.7: one pixel
    b.set(S::kPointWidth, 1u << 3);         // u8.3: one pixel
    b.set(S::kPointWidthSource, S::kPointWidthSourceState);
  }
  if (b.begin<packet::State3dRaster>()) {
    using R = packet::State3dRaster;
    b.set(R::kCullMode, p.cull);
    b.set(R::kFrontWinding, p.front_ccw ? R::kFrontWindingCounterClockwise : R::kFrontWindingClockwise);
    b.set(R::kScissorRectangleEnable, 1);
    b.set(R::kApiMode, R::kApiModeDx100);
    b.set(R::kViewportZNearClipTestEnable, p.depth_clip ? 1 : 0);
    b.set(R::kViewportZFarClipTestEnable, p.depth_clip ? 1 : 0);
  }
  // Setup: attribute n of the fragment program from VUE slot 2 + read offset 2 + source attribute (the header and the position are
  // the first 256 bits); flat inputs take the provoking (first) vertex.
  const uint32_t read_length = p.vue_slots > 2 ? (p.vue_slots - 2 + 1) / 2 : 1;
  if (b.begin<packet::State3dSbe>()) {
    using S = packet::State3dSbe;
    b.set(S::kAttributeSwizzleEnable, 1);
    b.set(S::kNumberOfSfOutputAttributes, p.sbe_count);
    b.set(S::kForceVertexUrbEntryReadOffset, 1);
    b.set(S::kForceVertexUrbEntryReadLength, 1);
    b.set(S::kVertexUrbEntryReadOffset, 1);
    b.set(S::kVertexUrbEntryReadLength, read_length);
    uint32_t flat = 0;
    for (uint32_t i = 0; i < p.sbe_count; ++i) {
      flat |= p.sbe[i].flat ? 1u << i : 0u;
      b.set_member(S::kGroup0, i, S::kG0AttributeActiveComponentFormat, S::kG0AttributeActiveComponentFormatXyzw);
    }
    b.set(S::kConstantInterpolationEnable, flat);
  }
  if (b.begin<packet::State3dSbeSwiz>()) {
    using S = packet::State3dSbeSwiz;
    using A = state::SfOutputAttributeDetail;
    for (uint32_t i = 0; i < p.sbe_count; ++i) {
      uint32_t detail[1] = {0};
      StateWriter a(ArrayView<uint32_t>(detail, 1));
      if (p.sbe[i].vue_slot >= 2) {
        a.set(A::kSourceAttribute, static_cast<uint32_t>(p.sbe[i].vue_slot) - 2);
      } else {
        // No vertex output feeds the input: (0, 0, 0, 0) from the constant source.
        a.set(A::kConstantSource, A::kConstantSourceConst0000);
        a.set(A::kComponentOverrideX, 1);
        a.set(A::kComponentOverrideY, 1);
        a.set(A::kComponentOverrideZ, 1);
        a.set(A::kComponentOverrideW, 1);
      }
      if (!a.ok()) [[unlikely]] return fail(SklGdFailure::StateRefused);
      b.set_member(S::kGroup0, i, S::kG0Attribute, detail[0]);
    }
  }
  if (b.begin<packet::State3dWm>()) {
    using W = packet::State3dWm;
    b.set(W::kStatisticsEnable, 1);
    b.set(W::kBarycentricInterpolationMode, ft[st::kBarycentricModes]);
    b.set(W::kEarlyDepthStencilControl, W::kEarlyDepthStencilControlEdscNormal);
  }
  const bool writes_rt = ft[st::kRenderTargetMask] != 0;
  if (b.begin<packet::State3dPs>()) {
    using P = packet::State3dPs;
    b.set_address(P::kKernelStartPointer0, p.fs.code_offset);
    b.set(P::kBindingTableEntryCount, intel_eu::kShaderTextureBindingBase + p.texture_count);
    const uint32_t sampler_groups = (p.texture_count + 3) / 4;
    b.set(P::kSamplerCount, sampler_groups < 4 ? sampler_groups : 4);
    if (p.scratch_bytes && ft[st::kScratchBytes]) {
      b.set(P::kPerThreadScratchSpace, scratch_code);
      b.set_address(P::kScratchSpaceBasePointer, scratch_->address());
    }
    b.set(P::kN8PixelDispatchEnable, 1);
    b.set(P::kPushConstantEnable, ft[st::kConstantRegisters] != 0 ? 1 : 0);
    b.set(P::kMaximumNumberOfThreadsPerPsd, limits_.max_ps_threads_per_psd - 2);   // Gen8 11.5: 64 - 2
    b.set(P::kDispatchGrfStartRegisterForConstantSetupData0, ft[st::kConstantStart]);
  }
  if (b.begin<packet::State3dPsExtra>()) {
    using X = packet::State3dPsExtra;
    b.set(X::kPixelShaderValid, 1);
    b.set(X::kAttributeEnable, p.sbe_count != 0 ? 1 : 0);
    b.set(X::kPixelShaderKillsPixel, ft[st::kKills] != 0 ? 1 : 0);
    b.set(X::kPixelShaderComputedDepthMode, ft[st::kComputedDepth] != 0 ? X::kPixelShaderComputedDepthModePscdepthOn : X::kPixelShaderComputedDepthModePscdepthOff);
    b.set(X::kPixelShaderUsesSourceDepth, ft[st::kSourceDepth] != 0 ? 1 : 0);
    b.set(X::kPixelShaderUsesSourceW, ft[st::kSourceW] != 0 ? 1 : 0);
  }
  if (b.begin<packet::State3dPsBlend>()) {
    using B = packet::State3dPsBlend;
    const SklGdBlendTarget& t = p.blend[0];
    bool writeable = false;
    for (uint32_t i = 0; i < job.colour_count; ++i) writeable = writeable || p.blend[i].write_mask != 0;
    b.set(B::kHasWriteableRt, writeable && writes_rt ? 1 : 0);
    b.set(B::kColorBufferBlendEnable, t.enable ? 1 : 0);
    b.set(B::kSourceBlendFactor, t.src_color);
    b.set(B::kDestinationBlendFactor, t.dst_color);
    b.set(B::kSourceAlphaBlendFactor, t.src_alpha);
    b.set(B::kDestinationAlphaBlendFactor, t.dst_alpha);
    b.set(B::kIndependentAlphaBlendEnable, p.independent_alpha ? 1 : 0);
  }
  if (!b.ok()) [[unlikely]] return fail(b.status() == MemStatus::NoSpace ? SklGdFailure::TooLarge : SklGdFailure::StateRefused);
  return true;
}

// The binding table (targets 0 to 7, null surfaces past the pass's; then the textures) and the samplers with their border colours.
bool IntelSklGraphicsDevice::write_textures(Job& job, const DrawState& s, const SklGdPipeline& p, uint32_t* table_offset, uint32_t* sampler_offset) {
  ArrayView<uint32_t> table;
  if (!surface_alloc(job, uint64_t{kBindingTableEntries} * 4, 32, &table, table_offset)) [[unlikely]] return false;
  for (uint32_t i = 0; i < kGdColourTargets; ++i)
    if (!binding_entry(job.target_surface[i], &table[i])) [[unlikely]] return fail(SklGdFailure::StateRefused);
  uint32_t null_entry = 0;
  if (!binding_entry(job.null_surface, &null_entry)) [[unlikely]] return fail(SklGdFailure::StateRefused);
  for (uint32_t i = 0; i < kGdTextureUnits; ++i) table[intel_eu::kShaderTextureBindingBase + i] = null_entry;
  *sampler_offset = 0;
  if (p.texture_count == 0) return true;
  ArrayView<uint32_t> samplers;
  if (!dynamic_alloc(job, uint64_t{p.texture_count} * state::SamplerState::kDwords * 4, 32, &samplers, sampler_offset)) [[unlikely]] return false;
  for (uint32_t u = 0; u < p.texture_count; ++u) {
    const SklGdImage* image = s.texture[u];
    if (!image || image->depth() || (image->usage() & g::kImageSampled) == 0) [[unlikely]] return fail(SklGdFailure::TextureRefused);
    SurfaceInfo surface;
    surface.address = image->address();
    surface.format = image->surface_format();
    surface.width = image->extent().width;
    surface.height = image->extent().height;
    surface.pitch = image->pitch();
    surface.halign_code = image->layout().halign_code;
    surface.valign_code = image->layout().valign_code;
    ArrayView<uint32_t> view;
    uint32_t state_offset = 0;
    if (!surface_alloc(job, kSurfaceStateDwords * 4, 64, &view, &state_offset)) [[unlikely]] return false;
    if (!build_surface_state(surface, view) || !binding_entry(state_offset, &table[intel_eu::kShaderTextureBindingBase + u])) [[unlikely]] {
      return fail(SklGdFailure::TextureRefused);
    }
    // Gen8 11.5: the border colour as four floats, 64-byte aligned in dynamic state.
    ArrayView<uint32_t> border;
    uint32_t border_offset = 0;
    if (!dynamic_alloc(job, state::SamplerBorderColorState::kDwords * 4, 64, &border, &border_offset)) [[unlikely]] return false;
    const g::SamplerDesc& sd = s.sampler[u];
    const g::Vec4 bc = g::sampler_border_value(sd);
    StateWriter bw(border);
    bw.set(state::SamplerBorderColorState::kBorderColorFloatRed, float_bits(bc.x));
    bw.set(state::SamplerBorderColorState::kBorderColorFloatGreen, float_bits(bc.y));
    bw.set(state::SamplerBorderColorState::kBorderColorFloatBlue, float_bits(bc.z));
    bw.set(state::SamplerBorderColorState::kBorderColorFloatAlpha, float_bits(bc.w));
    using S = state::SamplerState;
    StateWriter sw(samplers.subview(uint64_t{u} * S::kDwords, S::kDwords));
    const bool linear = sd.filter == g::Filter::Linear;
    sw.set(S::kMinModeFilter, linear ? S::kMinModeFilterLinear : S::kMinModeFilterNearest);
    sw.set(S::kMagModeFilter, linear ? S::kMagModeFilterLinear : S::kMagModeFilterNearest);
    sw.set(S::kMipModeFilter, S::kMipModeFilterNone);   // one level
    sw.set(S::kTcxAddressControlMode, address_of(sd.address_u));
    sw.set(S::kTcyAddressControlMode, address_of(sd.address_v));
    sw.set(S::kTczAddressControlMode, enums::TextureCoordinateMode::kClamp);
    sw.address(S::kBorderColorPointer, border_offset);
    if (!bw.ok() || !sw.ok()) [[unlikely]] return fail(SklGdFailure::TextureRefused);
  }
  return true;
}

// Every packet of a draw, from the URB to 3DPRIMITIVE (`draw` null: the clear's three vertices).
bool IntelSklGraphicsDevice::write_draw(Job& job, const DrawState& s, const SklGdPipeline& p, const g::RecordedCommand* draw) {
  intel_mem::IntelMemCommandWriter& w = job.w;
  const uint32_t* vt = p.vs.metadata.target;
  const uint32_t* ft = p.fs.metadata.target;
  auto ok = [&](MemStatus status) { return status == MemStatus::Ok ? true : fail(status == MemStatus::NoSpace ? SklGdFailure::TooLarge : SklGdFailure::StateRefused); };
  // The draw itself first: its checks decide whether anything is written.
  uint32_t topology = enums::PrimTopoType3d::kTrilist, count = 3, first = 0, instances = 1, first_instance = 0;
  int32_t base_vertex = 0;
  bool indexed = false;
  uint64_t index_address = 0;
  uint32_t index_size = 0;
  if (draw) {
    indexed = draw->type == g::RecordedCommand::Type::DrawIndexed;
    if (draw->count == 0 || draw->instance_count == 0) return true;   // (nothing to draw)
    switch (s.topology) {
      case g::PrimitiveTopology::TriangleList: topology = enums::PrimTopoType3d::kTrilist; break;
      case g::PrimitiveTopology::LineList: topology = enums::PrimTopoType3d::kLinelist; break;
      case g::PrimitiveTopology::PointList: topology = enums::PrimTopoType3d::kPointlist; break;
      default: return fail(SklGdFailure::Unsupported);
    }
    count = draw->count;
    first = draw->first;
    base_vertex = draw->vertex_offset;
    instances = draw->instance_count;
    first_instance = draw->first_instance;
    if (indexed) {
      if (!s.index || s.index_offset >= s.index->size()) [[unlikely]] return fail(SklGdFailure::BadDraw);
      const uint64_t unit = s.index_type == g::IndexType::Uint32 ? 4 : 2;
      const uint64_t available = (s.index->size() - s.index_offset) / unit;
      if (s.index_offset % unit != 0 || draw->first > available || draw->count > available - draw->first) [[unlikely]] return fail(SklGdFailure::BadDraw);
      index_address = s.index->address() + s.index_offset;
      const uint64_t bytes = s.index->size() - s.index_offset;
      index_size = bytes > 0xFFFFFFFFu ? 0xFFFFFFFFu : static_cast<uint32_t>(bytes);
    }
  }
  // The scissor: an empty one draws nothing.
  int64_t sx0 = 0, sy0 = 0, sx1 = job.width, sy1 = job.height;
  if (s.has_scissor) {
    sx0 = s.scissor.x > 0 ? s.scissor.x : 0;
    sy0 = s.scissor.y > 0 ? s.scissor.y : 0;
    sx1 = int64_t{s.scissor.x} + s.scissor.width;
    sy1 = int64_t{s.scissor.y} + s.scissor.height;
    sx1 = sx1 < job.width ? sx1 : job.width;
    sy1 = sy1 < job.height ? sy1 : job.height;
  }
  if (sx1 <= sx0 || sy1 <= sy0) return true;
  // Vertex buffers: the pipeline's slots at their strides; step-rate-0 attributes through a pitch-0 buffer at the first instance's element.
  struct Vb {
    uint32_t index, pitch;
    uint64_t address, size;
  };
  Vb buffers[2 * kGdVertexBuffers];
  uint32_t buffer_count = 0;
  for (uint32_t slot = 0; slot < kGdVertexBuffers; ++slot) {
    const bool strided = ((p.slots_used >> slot) & 1u) != 0, fixed = ((p.fixed_slots >> slot) & 1u) != 0;
    if (!strided && !fixed) continue;
    uint64_t address = 0, size = 0;
    if (s.fixed_vertex_address) {
      address = s.fixed_vertex_address;
      size = s.fixed_vertex_bytes;
    } else {
      const SklGdBuffer* vb = s.vertex[slot];
      if (!vb || s.vertex_offset[slot] >= vb->size()) [[unlikely]] return fail(SklGdFailure::BadDraw);
      address = vb->address() + s.vertex_offset[slot];
      size = vb->size() - s.vertex_offset[slot];
    }
    if (strided) buffers[buffer_count++] = Vb{slot, p.slot_stride[slot], address, size};
    if (fixed) {
      const uint64_t skip = uint64_t{first_instance} * p.slot_stride[slot];
      if (skip >= size) [[unlikely]] return fail(SklGdFailure::BadDraw);
      buffers[buffer_count++] = Vb{kSklGdFixedBufferBase + slot, 0, address + skip, size - skip};
    }
  }
  // URB: the VS entry holds the fetched elements and then the VUE (11.1); programmed again only when its size changes.
  const uint32_t entry_vectors = p.element_count > p.vue_slots ? p.element_count : p.vue_slots;
  const uint32_t rows = (entry_vectors + 3) / 4;
  if (rows != job.urb_rows) {
    UrbRequest request;
    request.entry_rows[kUrbVs] = rows ? rows : 1;
    UrbAllocation allocation;
    if (job.urb_rows != 0 && !ok(emit_pipe_control_checked(commands_, w, PipeControlContext{Pipeline::ThreeD, false, job.scratch, false},
                                                           pc::kPipeControlCsStall))) [[unlikely]] {
      return false;
    }
    if (!ok(allocate_urb(limits_, urb_size_kib(limits_, default_l3_config(limits_)), request, &allocation)) || !ok(emit_urb(w, allocation))) [[unlikely]] {
      return false;
    }
    job.urb_rows = rows;
  }
  if (!write_stages(job, p)) [[unlikely]] return false;
  // Viewport and scissor (the whole target when none was set). Clip space has +y down (the interface's), z from 0 to 1.
  const g::Viewport& v = s.has_viewport ? s.viewport : g::Viewport{0, 0, static_cast<float>(job.width), static_cast<float>(job.height), 0, 1};
  ArrayView<uint32_t> sf_clip, cc, scissor;
  uint32_t sf_clip_offset = 0, cc_offset = 0, scissor_offset = 0;
  if (!dynamic_alloc(job, state::SfClipViewport::kDwords * 4, 64, &sf_clip, &sf_clip_offset) ||
      !dynamic_alloc(job, state::CcViewport::kDwords * 4, 32, &cc, &cc_offset) ||
      !dynamic_alloc(job, state::ScissorRect::kDwords * 4, 32, &scissor, &scissor_offset)) [[unlikely]] {
    return false;
  }
  {
    using V = state::SfClipViewport;
    const float hw = v.width * 0.5f, hh = v.height * 0.5f;
    const float min_d = clamp_float(v.min_depth, 0.0f, 1.0f), max_d = clamp_float(v.max_depth, 0.0f, 1.0f);
    // The guard band: what the rasteriser can take (a 16K square around the viewport centre), in NDC units of this viewport.
    const float gx = hw > 0 ? 16384.0f / hw : 1.0f, gy = hh > 0 ? 16384.0f / hh : 1.0f;
    StateWriter vw(sf_clip);
    vw.set(V::kViewportMatrixElementM00, float_bits(hw));
    vw.set(V::kViewportMatrixElementM11, float_bits(hh));
    vw.set(V::kViewportMatrixElementM22, float_bits(max_d - min_d));
    vw.set(V::kViewportMatrixElementM30, float_bits(v.x + hw));
    vw.set(V::kViewportMatrixElementM31, float_bits(v.y + hh));
    vw.set(V::kViewportMatrixElementM32, float_bits(min_d));
    vw.set(V::kXMinClipGuardband, float_bits(-gx));
    vw.set(V::kXMaxClipGuardband, float_bits(gx));
    vw.set(V::kYMinClipGuardband, float_bits(-gy));
    vw.set(V::kYMaxClipGuardband, float_bits(gy));
    // The viewport's extent on the target (Gen8 11.1: in place of changing the drawing rectangle), inclusive.
    const float x0 = clamp_float(v.x, 0.0f, static_cast<float>(job.width)), y0 = clamp_float(v.y, 0.0f, static_cast<float>(job.height));
    const float x1 = clamp_float(v.x + v.width, 0.0f, static_cast<float>(job.width)), y1 = clamp_float(v.y + v.height, 0.0f, static_cast<float>(job.height));
    vw.set(V::kXMinViewport, float_bits(x0));
    vw.set(V::kXMaxViewport, float_bits(x1 - 1.0f > x0 ? x1 - 1.0f : x0));
    vw.set(V::kYMinViewport, float_bits(y0));
    vw.set(V::kYMaxViewport, float_bits(y1 - 1.0f > y0 ? y1 - 1.0f : y0));
    StateWriter cw(cc);
    cw.set(state::CcViewport::kMinimumDepth, float_bits(min_d < max_d ? min_d : max_d));
    cw.set(state::CcViewport::kMaximumDepth, float_bits(min_d < max_d ? max_d : min_d));
    StateWriter sw(scissor);
    sw.set(state::ScissorRect::kScissorRectangleXMin, static_cast<uint64_t>(sx0));
    sw.set(state::ScissorRect::kScissorRectangleYMin, static_cast<uint64_t>(sy0));
    sw.set(state::ScissorRect::kScissorRectangleXMax, static_cast<uint64_t>(sx1 - 1));
    sw.set(state::ScissorRect::kScissorRectangleYMax, static_cast<uint64_t>(sy1 - 1));
    if (!vw.ok() || !cw.ok() || !sw.ok()) [[unlikely]] return fail(SklGdFailure::StateRefused);
  }
  // Blending (BLEND_STATE with an entry per target, COLOR_CALC_STATE with the constant colour).
  const uint32_t targets = job.colour_count ? job.colour_count : 1;
  ArrayView<uint32_t> blend, calc;
  uint32_t blend_offset = 0, calc_offset = 0;
  if (!dynamic_alloc(job, (state::BlendState::kDwords + uint64_t{targets} * state::BlendStateEntry::kDwords) * 4, 64, &blend, &blend_offset) ||
      !dynamic_alloc(job, state::ColorCalcState::kDwords * 4, 64, &calc, &calc_offset)) [[unlikely]] {
    return false;
  }
  {
    StateWriter bw(blend);
    bw.set(state::BlendState::kIndependentAlphaBlendEnable, p.independent_alpha ? 1 : 0);
    using E = state::BlendStateEntry;
    for (uint32_t t = 0; t < targets; ++t) {
      const uint32_t at = state::BlendState::kDwords + t * E::kDwords;
      const SklGdBlendTarget& bt = p.blend[t];
      bw.set(shifted(E::kColorBufferBlendEnable, at), bt.enable ? 1 : 0);
      bw.set(shifted(E::kSourceBlendFactor, at), bt.src_color);
      bw.set(shifted(E::kDestinationBlendFactor, at), bt.dst_color);
      bw.set(shifted(E::kColorBlendFunction, at), bt.color_op);
      bw.set(shifted(E::kSourceAlphaBlendFactor, at), bt.src_alpha);
      bw.set(shifted(E::kDestinationAlphaBlendFactor, at), bt.dst_alpha);
      bw.set(shifted(E::kAlphaBlendFunction, at), bt.alpha_op);
      bw.set(shifted(E::kWriteDisableRed, at), (bt.write_mask & 1u) ? 0 : 1);
      bw.set(shifted(E::kWriteDisableGreen, at), (bt.write_mask & 2u) ? 0 : 1);
      bw.set(shifted(E::kWriteDisableBlue, at), (bt.write_mask & 4u) ? 0 : 1);
      bw.set(shifted(E::kWriteDisableAlpha, at), (bt.write_mask & 8u) ? 0 : 1);
      bw.set(shifted(E::kPreBlendColorClampEnable, at), 1);
      bw.set(shifted(E::kPostBlendColorClampEnable, at), 1);
    }
    StateWriter cw(calc);
    cw.set(state::ColorCalcState::kBlendConstantColorRed, float_bits(p.blend_constant[0]));
    cw.set(state::ColorCalcState::kBlendConstantColorGreen, float_bits(p.blend_constant[1]));
    cw.set(state::ColorCalcState::kBlendConstantColorBlue, float_bits(p.blend_constant[2]));
    cw.set(state::ColorCalcState::kBlendConstantColorAlpha, float_bits(p.blend_constant[3]));
    if (!bw.ok() || !cw.ok()) [[unlikely]] return fail(SklGdFailure::StateRefused);
  }
  // Push constants: one block both stages read from its start (absolute addresses, 11.4 step 4), zero past what was pushed.
  const uint32_t vs_registers = vt[st::kConstantRegisters], ps_registers = ft[st::kConstantRegisters];
  const uint32_t registers = vs_registers > ps_registers ? vs_registers : ps_registers;
  uint64_t constant_address = 0;
  if (registers != 0) {
    ArrayView<uint32_t> block;
    uint32_t block_offset = 0;
    if (!dynamic_alloc(job, uint64_t{registers} * 32, 64, &block, &block_offset)) [[unlikely]] return false;
    ByteView bytes = words_as_writable_bytes(block);
    const uint64_t n = s.constants.size() < bytes.size() ? s.constants.size() : bytes.size();
    if (!bytes.first(n).copy_from(s.constants.first(n))) [[unlikely]] return fail(SklGdFailure::StateRefused);
    constant_address = job_.address() + kGdDynamicOffset + block_offset;
  }
  uint32_t table_offset = 0, sampler_offset = 0;
  if (!write_textures(job, s, p, &table_offset, &sampler_offset)) [[unlikely]] return false;
  PacketBuilder b(w);
  if (b.begin<packet::State3dViewportStatePointersSfClip>()) b.set_address(packet::State3dViewportStatePointersSfClip::kSfClipViewportPointer, sf_clip_offset);
  if (b.begin<packet::State3dViewportStatePointersCc>()) b.set_address(packet::State3dViewportStatePointersCc::kCcViewportPointer, cc_offset);
  if (b.begin<packet::State3dScissorStatePointers>()) b.set_address(packet::State3dScissorStatePointers::kScissorRectPointer, scissor_offset);
  if (b.begin<packet::State3dBlendStatePointers>()) {
    b.set_address(packet::State3dBlendStatePointers::kBlendStatePointer, blend_offset);
    b.set(packet::State3dBlendStatePointers::kBlendStatePointerValid, 1);
  }
  if (b.begin<packet::State3dCcStatePointers>()) {
    b.set_address(packet::State3dCcStatePointers::kColorCalcStatePointer, calc_offset);
    b.set(packet::State3dCcStatePointers::kColorCalcStatePointerValid, 1);
  }
  if (b.begin<packet::State3dWmDepthStencil>()) {
    using D = packet::State3dWmDepthStencil;
    const bool depth = job.depth != nullptr;
    b.set(D::kDepthTestEnable, depth && p.depth_test ? 1 : 0);
    b.set(D::kDepthBufferWriteEnable, depth && p.depth_write ? 1 : 0);
    b.set(D::kDepthTestFunction, p.depth_compare);
  }
  // 11.6: constants are latched by the binding table pointers that follow them.
  using CB = state::State3dConstantBody;
  packet::Field length0{}, buffer0{};
  if (!group_field(CB::kGroup0, 0, CB::kG0ReadLength, &length0) || !group_field(CB::kGroup1, 0, CB::kG1Buffer, &buffer0)) [[unlikely]] {
    return fail(SklGdFailure::StateRefused);
  }
  if (b.begin<packet::State3dConstantVs>() && vs_registers != 0) {
    b.set(shifted(length0, 1), vs_registers);
    b.set_address(shifted(buffer0, 1), constant_address);
  }
  if (b.ok()) b.raw(emit_binding_table_pointers(w, kPushVs, table_offset));
  if (b.begin<packet::State3dConstantPs>() && ps_registers != 0) {
    b.set(shifted(length0, 1), ps_registers);
    b.set_address(shifted(buffer0, 1), constant_address);
  }
  if (b.ok()) b.raw(emit_binding_table_pointers(w, kPushPs, table_offset));
  if (p.texture_count != 0 && b.begin<packet::State3dSamplerStatePointersPs>()) {
    b.set_address(packet::State3dSamplerStatePointersPs::kPointerToPsSamplerState, sampler_offset);
  }
  if (!b.ok()) [[unlikely]] return fail(b.status() == MemStatus::NoSpace ? SklGdFailure::TooLarge : SklGdFailure::StateRefused);
  // 11.6: the VF cache key. A binding whose range would span more than 4 GiB with what the slot drew since the last invalidation first
  // invalidates the cache.
  bool invalidate = false;
  for (uint32_t i = 0; i < buffer_count; ++i) invalidate = job.vf.bind(buffers[i].index, buffers[i].address, buffers[i].size) || invalidate;
  if (indexed) invalidate = job.vf.bind(kVfIndexSlot, index_address, index_size) || invalidate;
  if (job.vf.bad_slot()) [[unlikely]] return fail(SklGdFailure::StateRefused);
  if (invalidate) {
    if (!ok(emit_vf_invalidate(commands_, w, job.scratch, false))) [[unlikely]] return false;
    job.vf.invalidated();
    for (uint32_t i = 0; i < buffer_count; ++i) (void)job.vf.bind(buffers[i].index, buffers[i].address, buffers[i].size);
    if (indexed) (void)job.vf.bind(kVfIndexSlot, index_address, index_size);
  }
  // Vertex fetch.
  if (buffer_count != 0 && b.begin<packet::State3dVertexBuffers>(1 + buffer_count * state::VertexBufferState::kDwords)) {
    using VB = state::VertexBufferState;
    for (uint32_t i = 0; i < buffer_count; ++i) {
      const uint32_t at = 1 + i * VB::kDwords;
      b.set(shifted(VB::kVertexBufferIndex, at), buffers[i].index);
      b.set(shifted(VB::kBufferPitch, at), buffers[i].pitch);
      b.set(shifted(VB::kAddressModifyEnable, at), 1);   // (Gen8 11.5: must be set)
      b.set(shifted(VB::kMocs, at), kMocs);
      b.set(shifted(VB::kBufferStartingAddress, at), buffers[i].address);
      b.set(shifted(VB::kBufferSize, at), buffers[i].size > 0xFFFFFFFFu ? 0xFFFFFFFFu : buffers[i].size);
    }
  }
  if (b.begin<packet::State3dVertexElements>(1 + p.element_count * state::VertexElementState::kDwords)) {
    using VE = state::VertexElementState;
    for (uint32_t k = 0; k < p.element_count; ++k) {
      const SklGdElement& e = p.elements[k];
      const uint32_t at = 1 + k * VE::kDwords;
      b.set(shifted(VE::kVertexBufferIndex, at), e.buffer);
      b.set(shifted(VE::kValid, at), e.valid ? 1 : 0);
      b.set(shifted(VE::kSourceElementFormat, at), e.valid ? e.format : uint32_t{format::kR32g32b32a32Float});
      b.set(shifted(VE::kSourceElementOffset, at), e.offset);
      b.set(shifted(VE::kComponent0Control, at), e.components[0]);
      b.set(shifted(VE::kComponent1Control, at), e.components[1]);
      b.set(shifted(VE::kComponent2Control, at), e.components[2]);
      b.set(shifted(VE::kComponent3Control, at), e.components[3]);
    }
  }
  for (uint32_t k = 0; k < p.element_count; ++k) {
    if (!b.begin<packet::State3dVfInstancing>()) break;
    b.set(packet::State3dVfInstancing::kVertexElementIndex, k);
    b.set(packet::State3dVfInstancing::kInstancingEnable, p.elements[k].per_instance ? 1 : 0);
    b.set(packet::State3dVfInstancing::kInstanceDataStepRate, p.elements[k].per_instance ? p.elements[k].step_rate : 0);
  }
  if (b.begin<packet::State3dVfSgvs>() && p.sgv_element != kSklGdNoSgv) {
    using S = packet::State3dVfSgvs;
    b.set(S::kVertexidEnable, p.vertex_id ? 1 : 0);
    b.set(S::kVertexidComponentNumber, p.vertex_id_component);
    b.set(S::kVertexidElementOffset, p.sgv_element);
    b.set(S::kInstanceidEnable, p.instance_id ? 1 : 0);
    b.set(S::kInstanceidComponentNumber, p.instance_id_component);
    b.set(S::kInstanceidElementOffset, p.sgv_element);
  }
  if (b.begin<packet::State3dVfTopology>()) b.set(packet::State3dVfTopology::kPrimitiveTopologyType, topology);
  if (indexed && b.begin<packet::State3dIndexBuffer>()) {
    using I = packet::State3dIndexBuffer;
    b.set(I::kMocs, kMocs);
    b.set(I::kIndexFormat, s.index_type == g::IndexType::Uint32 ? I::kIndexFormatDword : I::kIndexFormatWord);
    b.set(I::kBufferStartingAddress, index_address);
    b.set(I::kBufferSize, index_size);
  }
  if (b.begin<packet::Primitive3d>()) {
    using P = packet::Primitive3d;
    b.set(P::kPrimitiveTopologyType, topology);
    b.set(P::kVertexAccessType, indexed ? 1 : 0);
    b.set(P::kVertexCountPerInstance, count);
    b.set(P::kStartVertexLocation, first);
    b.set(P::kInstanceCount, instances);
    b.set(P::kStartInstanceLocation, first_instance);
    b.set(P::kBaseVertexLocation, static_cast<uint32_t>(base_vertex));
  }
  if (!b.ok()) [[unlikely]] return fail(b.status() == MemStatus::NoSpace ? SklGdFailure::TooLarge : SklGdFailure::StateRefused);
  uint64_t slots = 0;
  for (uint32_t i = 0; i < buffer_count; ++i) slots |= uint64_t{1} << buffers[i].index;
  if (indexed) slots |= uint64_t{1} << kVfIndexSlot;
  job.vf.drawn(slots);
  ++job.draws;
  return true;
}

bool IntelSklGraphicsDevice::run_batch(IntelSklClientContext& context, uint64_t dwords) {
  last_batch_dwords_ = dwords;
  job_.clean();
  uint32_t sequence = 0;
  if (context.submit(job_.address() + kGdBatchOffset, &sequence) != MemStatus::Ok) [[unlikely]] return fail(SklGdFailure::SubmitRefused);
  if (context.wait(sequence, kGdWaitUs) != MemStatus::Ok) [[unlikely]] return fail(SklGdFailure::JobFailed);
  return true;
}

bool IntelSklGraphicsDevice::end_job(Job& job) {
  // The targets and the depth buffer written out (Gen8 11.4: render target and depth flushes with a CS stall), then the end.
  PipeControlContext pcc;
  pcc.scratch = job.scratch;
  if (emit_pipe_control_checked(commands_, job.w, pcc, pc::kPipeControlRenderTargetCacheFlush | pc::kPipeControlDepthCacheFlush |
                                                       pc::kPipeControlDcFlushEnable | pc::kPipeControlCsStall) != MemStatus::Ok ||
      !job.w.emit(pc::kMiBatchBufferEnd) || !job.w.pad_to(2)) [[unlikely]] {
    return fail(SklGdFailure::TooLarge);
  }
  last_draws_ = job.draws;
  if (!run_batch(*render_, job.w.count())) [[unlikely]] return false;
  ++batches_;
  for (uint32_t i = 0; i < job.colour_count; ++i) job.colour[i]->memory().invalidate();
  return true;
}

// A copy between two colour images of one format (J10: XY_SRC_COPY_BLT, linear to linear, 32 bits per pixel, any start pixel) on BCS0.
// The images are in LLC-coherent memory, not snooped memory (the blitter's cacheable flag).
bool IntelSklGraphicsDevice::copy_image(const g::RecordedCommand& c) {
  SklGdImage* dst = owned(images_, c.image);
  SklGdImage* src = owned(images_, c.image2);
  if (!dst || !src || dst == src || !dst->copies_from(*src)) [[unlikely]] return fail(SklGdFailure::BadDraw);
  if (c.unit != 0 || c.offset != 0) [[unlikely]] return fail(SklGdFailure::Unsupported);   // (one level, one layer)
  const g::Rect2D& r = c.scissor;
  const uint64_t dx = c.count, dy = c.first;
  if (r.width == 0 || r.height == 0) return true;   // (nothing to copy)
  if (r.x < 0 || r.y < 0) [[unlikely]] return fail(SklGdFailure::BadDraw);
  const g::Extent2D se = src->extent(), de = dst->extent();
  const uint64_t sx = static_cast<uint32_t>(r.x), sy = static_cast<uint32_t>(r.y);
  if (sx + r.width > se.width || sy + r.height > se.height || dx + r.width > de.width || dy + r.height > de.height) [[unlikely]] {
    return fail(SklGdFailure::BadDraw);
  }
  intel_mem::IntelMemCommandWriter w(job_.dwords().subview(kGdBatchOffset / 4, kGdBatchBytes / 4));
  IntelSklBlitter blitter(gt_.identity());
  BltSurface from, to;
  from.address = src->address();
  from.pitch = static_cast<int32_t>(src->pitch());
  from.bytes_per_pixel = 4;
  to.address = dst->address();
  to.pitch = static_cast<int32_t>(dst->pitch());
  to.bytes_per_pixel = 4;
  const BltRect rect{static_cast<int32_t>(dx), static_cast<int32_t>(dy), static_cast<int32_t>(dx + r.width), static_cast<int32_t>(dy + r.height)};
  if (blitter.copy(w, from, static_cast<int32_t>(sx), static_cast<int32_t>(sy), to, rect) != MemStatus::Ok ||
      blitter.finish(w) != MemStatus::Ok) [[unlikely]] {
    return fail(SklGdFailure::StateRefused);
  }
  if (!w.emit(pc::kMiBatchBufferEnd) || !w.pad_to(2)) [[unlikely]] return fail(SklGdFailure::TooLarge);
  src->memory().clean();
  if (!run_batch(*blit_, w.count())) [[unlikely]] return false;
  ++blits_;
  dst->memory().invalidate();
  return true;
}

bool IntelSklGraphicsDevice::submit(g::ICommandBuffer* commands) {
  begin_call();
  kernel::ScopedMutex lock(lock_);
  return submit_locked(commands);
}

bool IntelSklGraphicsDevice::submit_locked(g::ICommandBuffer* commands) {
  SklGdCommands* recording = owned(recorders_, commands);
  if (!usable()) [[unlikely]] return fail(SklGdFailure::NotReady);
  if (!recording || !recording->end()) [[unlikely]] return fail(SklGdFailure::NotRecorded);
  UniquePointer<DrawState> state = UniquePointer<DrawState>::make(allocator_);
  if (!state) [[unlikely]] return fail(SklGdFailure::OutOfMemory);
  DrawState& s = *state;
  UniquePointer<Job> job;
  for (const g::RecordedCommand c : recording->commands()) {
    switch (c.type) {
      case g::RecordedCommand::Type::BeginRenderPass:
        if (job) [[unlikely]] return fail(SklGdFailure::BadPass);
        job = UniquePointer<Job>::make(allocator_);
        if (!job) [[unlikely]] return fail(SklGdFailure::OutOfMemory);
        if (!begin_job(*job, c.pass) || !clear_targets(*job, c.pass)) [[unlikely]] return false;
        break;
      case g::RecordedCommand::Type::EndRenderPass:
        if (!job) [[unlikely]] return fail(SklGdFailure::BadPass);
        if (!end_job(*job)) [[unlikely]] return false;
        job = UniquePointer<Job>();
        s.has_viewport = s.has_scissor = false;
        break;
      case g::RecordedCommand::Type::BindPipeline: s.pipeline = owned(pipelines_, c.pipeline); break;
      case g::RecordedCommand::Type::BindVertexBuffer:
        if (c.unit >= kGdVertexBuffers) [[unlikely]] return fail(SklGdFailure::BadDraw);
        s.vertex[c.unit] = owned(buffers_, c.buffer);
        s.vertex_offset[c.unit] = c.offset;
        break;
      case g::RecordedCommand::Type::BindIndexBuffer:
        s.index = owned(buffers_, c.buffer);
        s.index_offset = c.offset;
        s.index_type = c.index_type;
        break;
      case g::RecordedCommand::Type::PushConstants: s.constants = recording->constants().subview(c.constants_offset, c.constants_size); break;
      case g::RecordedCommand::Type::BindTexture:
        if (c.unit >= kGdTextureUnits) [[unlikely]] return fail(SklGdFailure::TextureRefused);
        s.texture[c.unit] = owned(images_, c.image);
        s.sampler[c.unit] = c.sampler;
        if (c.has_view) {
          const g::TextureView& v = c.texture_view;
          if (v.kind != g::TextureKind::Texture2D || v.base_level != 0 || v.level_count > 1 || v.first_layer != 0 || v.layer_count > 1) [[unlikely]] {
            return fail(SklGdFailure::Unsupported);   // (images of one level and one layer)
          }
        }
        break;
      case g::RecordedCommand::Type::SetViewport:
        s.viewport = c.viewport;
        s.has_viewport = true;
        break;
      case g::RecordedCommand::Type::SetScissor:
        s.scissor = c.scissor;
        s.has_scissor = true;
        break;
      case g::RecordedCommand::Type::SetViewportAt:
        if (c.unit != 0 || c.count != 1) [[unlikely]] return fail(SklGdFailure::Unsupported);
        s.viewport = c.viewport;
        s.has_viewport = true;
        break;
      case g::RecordedCommand::Type::SetScissorAt:
        if (c.unit != 0 || c.count != 1) [[unlikely]] return fail(SklGdFailure::Unsupported);
        s.scissor = c.scissor;
        s.has_scissor = true;
        break;
      case g::RecordedCommand::Type::SetTopology: s.topology = c.topology; break;
      case g::RecordedCommand::Type::Draw:
      case g::RecordedCommand::Type::DrawIndexed:
        if (!job || !s.pipeline) [[unlikely]] return fail(SklGdFailure::BadDraw);
        if (!write_draw(*job, s, *s.pipeline, &c)) [[unlikely]] return false;
        break;
      case g::RecordedCommand::Type::CopyImage:
        if (job) [[unlikely]] return fail(SklGdFailure::BadPass);   // (outside a render pass)
        if (!copy_image(c)) [[unlikely]] return false;
        break;
      default: return fail(SklGdFailure::Unsupported);
    }
  }
  if (job) [[unlikely]] return fail(SklGdFailure::BadPass);   // (a pass that was never ended)
  return true;
}

}  // namespace hardware::intel_skl
