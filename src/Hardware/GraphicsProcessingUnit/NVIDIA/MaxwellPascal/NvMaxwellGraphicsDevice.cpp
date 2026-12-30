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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellGraphicsDevice.hpp"

#if defined(NV_MAXWELL_GRAPHICS_DEVICE)

#include <initializer_list>
#include "Emulation/SoftFloat.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellDescriptors.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellMethods.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaIr.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaPlacement.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaShaderInfo.hpp"

namespace hardware::nv_maxwell {

namespace {

// Every 3D method used here exists with the same offset and fields in MAXWELL_A, MAXWELL_B, PASCAL_A and PASCAL_B (Methods3D.md: MAXWELL_A
// lacks 28 of MAXWELL_B's methods, none of them used; the Pascal changes touch no field used), so the MAXWELL_A names serve every class.
namespace m3 = methods::maxwell_a;
namespace ce = methods::maxwell_dma_copy_a;
namespace sf = emulation::softfloat;

constexpr uint32_t kSubc3d = kSubcThreeD;
constexpr uint32_t kSubcCe = kSubcCopy;
constexpr uint32_t k4K = 4096;
constexpr uint32_t kVertexGroup = 0, kPixelGroup = 4;   // SET_PIPELINE_BINDING / BIND_GROUP_CONSTANT_BUFFER groups
constexpr uint32_t kVertexPipe = 1, kPixelPipe = 5;     // SET_PIPELINE_SHADER(j) slots of the VERTEX and PIXEL types
constexpr uint32_t kCbDriver = 0, kCbPush = nv_isa::kTgsiConstantBuffer, kCbHandles = nv_isa::kTgsiTextureHandleBuffer;

// GF100 method headers (NVE0Kepler.md 10.8): increasing (1) and non-increasing (3).
constexpr uint32_t header(uint32_t op, uint32_t subc, uint32_t method, uint32_t count) {
  return (op << 29) | (count << 16) | (subc << 13) | (method >> 2);
}
constexpr uint32_t kMaxHeaderCount = 0x1fff;

uint32_t bits(float f) { return __builtin_bit_cast(uint32_t, f); }
uint32_t f_mul(uint32_t a, uint32_t b) {
  sf::Env env;
  return static_cast<uint32_t>(sf::mul(sf::Format::F32, a, b, env));
}
uint32_t f_add(uint32_t a, uint32_t b) {
  sf::Env env;
  return static_cast<uint32_t>(sf::add(sf::Format::F32, a, b, env));
}
uint32_t f_sub(uint32_t a, uint32_t b) {
  sf::Env env;
  return static_cast<uint32_t>(sf::sub(sf::Format::F32, a, b, env));
}
// A float rounded down to an integer, clamped to [0, limit] (NaN: 0).
uint32_t f_floor_clamped(uint32_t a, uint32_t limit) {
  sf::Env env;
  env.mode = sf::Rounding::Down;
  if (sf::is_nan(sf::Format::F32, a)) return 0;
  const int64_t v = sf::to_int(sf::Format::F32, a, 64, false, env);
  return v < 0 ? 0 : v > int64_t{limit} ? limit : static_cast<uint32_t>(v);
}
uint32_t f_from_uint(uint32_t v) {
  sf::Env env;
  return static_cast<uint32_t>(sf::from_int(sf::Format::F32, int64_t{v}, env));
}
float from_bits(uint32_t v) { return __builtin_bit_cast(float, v); }
constexpr uint32_t kHalf = 0x3f000000u;   // 0.5
constexpr uint32_t kSignBit = 0x80000000u;

// A descriptor (TIC / TSC): fields by their whole-structure bit positions.
struct Descriptor {
  uint32_t w[8] = {};
  void put(descriptors::Field f, uint32_t v) { w[f.dword()] |= f.put(v); }
};

uint32_t round_up(uint32_t v, uint32_t a) { return (v + a - 1) & ~(a - 1); }

}  // namespace

const char* gd_failure_name(GdFailure failure) {
  switch (failure) {
    case GdFailure::None: return "none";
    case GdFailure::NotRecorded: return "command buffer not recorded";
    case GdFailure::BadPass: return "bad render pass";
    case GdFailure::BadDraw: return "bad draw";
    case GdFailure::TextureRefused: return "texture refused";
    case GdFailure::OutOfMemory: return "out of memory";
    case GdFailure::SubmitRefused: return "submission refused";
    case GdFailure::JobFailed: return "job failed";
    case GdFailure::Unsupported: return "unsupported";
  }
  return "?";
}

// --- What a submission's translation keeps --------------------------------------------------------------------------------------------

struct NvMaxwellGraphicsDevice::PassState {
  bool in_pass = false;
  bool pass_seen = false;
  graphics::Extent2D extent;
  const NvMaxwellGdImage* targets[2] = {nullptr, nullptr};   // colour, depth
  const NvMaxwellGdPipeline* pipeline = nullptr;
  graphics::PrimitiveTopology topology = graphics::PrimitiveTopology::TriangleList;
  struct Vertex {
    const NvMaxwellGdBuffer* buffer = nullptr;
    uint64_t offset = 0;
  } vertex[kGdVertexBuffers];
  const NvMaxwellGdBuffer* index = nullptr;
  uint64_t index_offset = 0;
  graphics::IndexType index_type = graphics::IndexType::Uint16;
  struct Texture {
    const NvMaxwellGdImage* image = nullptr;
    graphics::SamplerDesc sampler;
  } textures[kGdTextureUnits];
  uint32_t descriptors = 0;      // TIC / TSC entries taken in the current stream
};

// --- Construction ----------------------------------------------------------------------------------------------------------------------

NvMaxwellGraphicsDevice::NvMaxwellGraphicsDevice(const NvMaxwellGdConfig& config)
    : allocator_(*config.allocator), submission_(config.submission), chip_(config.chip), sm_count_(config.sm_count),
      copy_engine_(config.copy_engine), display_(config.display), stream_(*config.allocator), scratch_(*config.allocator),
      buffers_(*config.allocator), images_(*config.allocator), shaders_(*config.allocator), pipelines_(*config.allocator),
      recorders_(*config.allocator) {
  pascal_ = chip_.chipset >= 0x130;
  max_dimension_ = chip_.class_3d == methods::pascal_b::kClass ? kGdMaxDimensionPascalB : kGdMaxDimension;
}

bool NvMaxwellGraphicsDevice::allocate_mapped(driver::DmaBuffer& memory, uint64_t bytes, uint8_t kind, uint64_t* va) {
  if (bytes == 0 || bytes > (uint64_t{1} << 32)) [[unlikely]] return fail(GdFailure::OutOfMemory);
  const uint64_t rounded = (bytes + k4K - 1) & ~uint64_t{k4K - 1};
  if (!memory.allocate(allocator_, rounded, k4K)) [[unlikely]] return fail(GdFailure::OutOfMemory);
  const NvMaxwellStatus s = submission_->map(memory.bus(), memory.size(), false, va, kind);
  if (s != NvMaxwellStatus::Ok) [[unlikely]] {
    last_status_ = s;
    memory.release();
    return fail(s == NvMaxwellStatus::OutOfMemory ? GdFailure::OutOfMemory : GdFailure::SubmitRefused);
  }
  return true;
}

void NvMaxwellGraphicsDevice::free_mapped(driver::DmaBuffer& memory, uint64_t va) {
  if (memory.valid() && va) (void)submission_->unmap(va);
  memory.release();
}

bool NvMaxwellGraphicsDevice::initialize() {
  if (ready_) return true;
  if (!submission_ || !submission_->attached() || chip_.class_3d == 0 || chip_.class_copy[0] == 0 || sm_count_ == 0) [[unlikely]]
    return fail(GdFailure::Unsupported);
  if (!nv_isa::generation_for_chipset(chip_.chipset, &generation_)) [[unlikely]] return fail(GdFailure::Unsupported);
  backend_.emplace(allocator_, generation_);
  // Local memory: per warp, times the warps of an SM aligned to 0x8000, times the SMs, aligned to 128 KiB (NVC0Fermi.md 11.5 step 5).
  const uint64_t per_sm = round_up(kGdLocalBytesPerWarp * kGdWarpsPerSm, 0x8000);
  const uint64_t local = (per_sm * sm_count_ + 0x1ffff) & ~uint64_t{0x1ffff};
  bool ok = allocate_mapped(code_, kGdCodeBytes, kGdKindPitch, &code_va_) &&
            allocate_mapped(pools_, 2 * kGdPoolEntries * kGdDescriptorBytes, kGdKindPitch, &pools_va_) &&
            allocate_mapped(constants_, kGdConstantBytes, kGdKindPitch, &constants_va_) && allocate_mapped(local_, local, kGdKindPitch, &local_va_);
  if (ok && !code_ranges_.reset(0, kGdCodeBytes - kGdCodeTail)) [[unlikely]] ok = fail(GdFailure::OutOfMemory);
  if (ok) {
    tic_va_ = pools_va_;
    tsc_va_ = pools_va_ + kGdPoolEntries * kGdDescriptorBytes;
    ok = open_channels();
  }
  if (!ok) [[unlikely]] {
    release();
    return false;
  }
  ready_ = true;
  return true;
}

void NvMaxwellGraphicsDevice::release() {
  close_channels();
  for (NvMaxwellGdBuffer& b : buffers_) free_mapped(b.memory_, b.va_);
  for (NvMaxwellGdImage& i : images_) free_mapped(i.memory_, i.va_);
  buffers_.clear();
  images_.clear();
  shaders_.clear();
  pipelines_.clear();
  recorders_.clear();
  free_mapped(staging_, staging_va_);
  free_mapped(local_, local_va_);
  free_mapped(constants_, constants_va_);
  free_mapped(pools_, pools_va_);
  free_mapped(code_, code_va_);
  staging_va_ = local_va_ = constants_va_ = pools_va_ = code_va_ = tic_va_ = tsc_va_ = 0;
  backend_.reset();
  ready_ = false;
}

// --- Channels --------------------------------------------------------------------------------------------------------------------------

bool NvMaxwellGraphicsDevice::open_channels() {
  NvMaxwellStatus s = submission_->open(NvMaxwellQueue::Graphics, 0, &gr_channel_);
  if (s != NvMaxwellStatus::Ok) [[unlikely]] {
    last_status_ = s;
    gr_channel_ = 0;
    return fail(GdFailure::SubmitRefused);
  }
  s = submission_->open(NvMaxwellQueue::Copy, copy_engine_, &copy_channel_);
  if (s != NvMaxwellStatus::Ok) [[unlikely]] {
    last_status_ = s;
    copy_channel_ = 0;
    close_channels();
    return fail(GdFailure::SubmitRefused);
  }
  scratch_.clear();
  lost_ = false;
  emit_init(scratch_);
  if (lost_) [[unlikely]] {
    close_channels();
    return fail(GdFailure::OutOfMemory);
  }
  if (!run(gr_channel_, scratch_.view())) [[unlikely]] {
    close_channels();
    return false;
  }
  return true;
}

void NvMaxwellGraphicsDevice::close_channels() {
  if (gr_channel_) (void)submission_->close(gr_channel_);
  if (copy_channel_) (void)submission_->close(copy_channel_);
  gr_channel_ = copy_channel_ = 0;
}

bool NvMaxwellGraphicsDevice::ensure_channels() {
  const bool gr_dead = gr_channel_ == 0 || submission_->dead(gr_channel_);
  const bool ce_dead = copy_channel_ == 0 || submission_->dead(copy_channel_);
  if (!gr_dead && !ce_dead) return true;
  // A channel the recovery of 14.3 marked dead takes no more work: open both again (the graphics one with its initial state).
  close_channels();
  ++reopens_;
  return open_channels();
}

bool NvMaxwellGraphicsDevice::run(uint32_t channel, ArrayView<const uint32_t> words) {
  if (words.size() == 0) return true;
  uint64_t fence = 0;
  const NvMaxwellStatus s = submission_->submit(channel, words, &fence);
  if (s != NvMaxwellStatus::Ok) [[unlikely]] {
    last_status_ = s;
    return fail(GdFailure::SubmitRefused);
  }
  if (submission_->wait(channel, fence, kGdWaitUs) != driver::FenceStatus::Done) [[unlikely]] return fail(GdFailure::JobFailed);
  return true;
}

void NvMaxwellGraphicsDevice::emit_init(List<uint32_t>& w) {
  auto put = [this, &w](uint32_t offset, std::initializer_list<uint32_t> data) {
    word(w, header(1, kSubc3d, offset, static_cast<uint32_t>(data.size())));
    for (uint32_t d : data) word(w, d);
  };
  // The code segment (11.6, NVC0Fermi.md 11.5): program offsets are relative to it.
  put(m3::SET_PROGRAM_REGION_A::kOffset, {static_cast<uint32_t>(code_va_ >> 32), static_cast<uint32_t>(code_va_)});
  // Local memory (ShaderIsa.md 9): the backing buffer, its size, the default per-warp size and the window.
  put(m3::SET_SHADER_LOCAL_MEMORY_A::kOffset, {static_cast<uint32_t>(local_va_ >> 32), static_cast<uint32_t>(local_va_),
                                               static_cast<uint32_t>(local_.size() >> 32), static_cast<uint32_t>(local_.size()),
                                               kGdLocalBytesPerWarp});
  put(m3::SET_SHADER_LOCAL_MEMORY_WINDOW::kOffset, {kGdLocalWindow});
  // The TIC and TSC pools (Descriptors.md) with the handle's two indices independent (SET_SAMPLER_BINDING INDEPENDENTLY).
  put(m3::SET_TEX_HEADER_POOL_A::kOffset, {static_cast<uint32_t>(tic_va_ >> 32), static_cast<uint32_t>(tic_va_), kGdPoolEntries - 1});
  put(m3::SET_TEX_SAMPLER_POOL_A::kOffset, {static_cast<uint32_t>(tsc_va_ >> 32), static_cast<uint32_t>(tsc_va_), kGdPoolEntries - 1});
  put(m3::SET_SAMPLER_BINDING::kOffset, {m3::SET_SAMPLER_BINDING::V_INDEPENDENTLY});
  put(m3::SET_BINDLESS_TEXTURE::kOffset, {kCbHandles});
  // The three constant buffers, each bound to the vertex and the pixel group.
  const uint32_t cbs[3][3] = {{kCbDriver, kGdDriverCbOffset, kGdDriverCbBytes}, {kCbPush, kGdPushCbOffset, kGdPushCbBytes},
                              {kCbHandles, kGdHandleCbOffset, kGdHandleCbBytes}};
  for (const auto& cb : cbs) {
    const uint64_t va = constants_va_ + cb[1];
    put(m3::SET_CONSTANT_BUFFER_SELECTOR_A::kOffset, {cb[2], static_cast<uint32_t>(va >> 32), static_cast<uint32_t>(va)});
    const uint32_t bind = m3::BIND_GROUP_CONSTANT_BUFFER::VALID.put(1) | m3::BIND_GROUP_CONSTANT_BUFFER::SHADER_SLOT.put(cb[0]);
    put(m3::BIND_GROUP_CONSTANT_BUFFER::offset(kVertexGroup), {bind});
    put(m3::BIND_GROUP_CONSTANT_BUFFER::offset(kPixelGroup), {bind});
  }
  // Only the vertex and pixel programs run; the other pipeline slots off.
  for (uint32_t j : {0u, 2u, 3u, 4u}) put(m3::SET_PIPELINE_SHADER::offset(j), {0});
  put(m3::SET_PIPELINE_BINDING::offset(kVertexPipe), {kVertexGroup});
  put(m3::SET_PIPELINE_BINDING::offset(kPixelPipe), {kPixelGroup});
  // The interface's conventions: upper-left origin without a flip, clip-space depth 0..1, the viewport transform on, every primitive
  // clipped against the frustum.
  put(m3::SET_WINDOW_ORIGIN::kOffset, {m3::SET_WINDOW_ORIGIN::MODE.put(m3::SET_WINDOW_ORIGIN::MODE_UPPER_LEFT)});
  put(m3::SET_VIEWPORT_Z_CLIP::kOffset, {m3::SET_VIEWPORT_Z_CLIP::RANGE_ZERO_TO_POSITIVE_W});
  put(m3::SET_VIEWPORT_CLIP_CONTROL::kOffset,
      {m3::SET_VIEWPORT_CLIP_CONTROL::MIN_Z_ZERO_MAX_Z_ONE.put(1) |
       m3::SET_VIEWPORT_CLIP_CONTROL::GEOMETRY_CLIP.put(m3::SET_VIEWPORT_CLIP_CONTROL::GEOMETRY_CLIP_FRUSTUM_XYZ_CLIP)});
  put(m3::SET_VIEWPORT_SCALE_OFFSET::kOffset, {1});
  put(m3::SET_SCISSOR_ENABLE::offset(0), {1});
  put(m3::SET_RASTER_ENABLE::kOffset, {1});
  put(m3::SET_ZCULL::kOffset, {0});
  put(m3::SET_STENCIL_TEST::kOffset, {0});
  put(m3::SET_BLEND_STATE_PER_TARGET::kOffset, {0});
  put(m3::SET_BLEND_SEPARATE_FOR_ALPHA::kOffset, {1});
  put(m3::SET_CLEAR_SURFACE_CONTROL::kOffset, {0});
  put(m3::SET_PROVOKING_VERTEX::kOffset, {m3::SET_PROVOKING_VERTEX::V_FIRST});
}

// --- The stream ------------------------------------------------------------------------------------------------------------------------

void NvMaxwellGraphicsDevice::method(uint32_t subchannel, uint32_t offset, uint32_t data) {
  word(stream_, header(1, subchannel, offset, 1));
  word(stream_, data);
}

void NvMaxwellGraphicsDevice::methods(uint32_t subchannel, uint32_t offset, ArrayView<const uint32_t> data) {
  word(stream_, header(1, subchannel, offset, static_cast<uint32_t>(data.size())));
  for (uint32_t d : data) word(stream_, d);
}

// An inline constant-buffer update (LOAD_CONSTANT_BUFFER): ordered with the draws around it, so one buffer serves every draw.
void NvMaxwellGraphicsDevice::constant_upload(uint32_t cb_offset, uint32_t cb_bytes, uint32_t at, ArrayView<const uint32_t> data) {
  const uint64_t va = constants_va_ + cb_offset;
  const uint32_t select[4] = {cb_bytes, static_cast<uint32_t>(va >> 32), static_cast<uint32_t>(va), at};
  methods(kSubc3d, m3::SET_CONSTANT_BUFFER_SELECTOR_A::kOffset, ArrayView<const uint32_t>(select, 4));
  uint32_t done = 0;
  while (done < data.size()) {
    const uint32_t n = data.size() - done < kMaxHeaderCount ? static_cast<uint32_t>(data.size() - done) : kMaxHeaderCount;
    word(stream_, header(3, kSubc3d, m3::LOAD_CONSTANT_BUFFER::offset(0), n));
    for (uint32_t i = 0; i < n; ++i) word(stream_, data[done + i]);
    done += n;
  }
}

bool NvMaxwellGraphicsDevice::reserve(uint32_t words) {
  if (stream_.count() + words <= kGdStreamWords) return true;
  return flush_stream();
}

bool NvMaxwellGraphicsDevice::flush_stream() {
  if (stream_.count() == 0) return true;
  if (lost_) [[unlikely]] {
    stream_.clear();
    lost_ = false;
    return fail(GdFailure::OutOfMemory);
  }
  const bool ok = run(gr_channel_, stream_.view());
  stream_.clear();
  return ok;
}

// --- Resources -------------------------------------------------------------------------------------------------------------------------

graphics::DeviceInfo NvMaxwellGraphicsDevice::info() const {
  graphics::DeviceInfo i{};
  i.name = chip_.name[0] ? chip_.name : "NVIDIA Maxwell/Pascal";
  i.kind = graphics::DeviceKind::Gpu;
  i.accelerated = true;
  i.max_push_constant_bytes = kGdPushConstantBytes;
  i.features = graphics::kFeatureBlendState | graphics::kFeatureInstancing | graphics::kFeatureLines | graphics::kFeatureVertexFormats |
               graphics::kFeatureAddressModes;
  i.features2 = graphics::kFeature2SeparateFilters | graphics::kFeature2SamplerState;
  i.blend_constant = true;
  i.limits.vertex_attributes = kGdVertexAttributes;
  i.limits.varyings = kGdVaryings;
  i.limits.texture_units = kGdTextureUnits;
  i.limits.color_targets = 1;
  i.limits.vertex_buffers = kGdVertexBuffers;
  return i;
}

graphics::IBuffer* NvMaxwellGraphicsDevice::create_buffer(uint64_t size, uint32_t usage) {
  constexpr uint32_t kTaken = graphics::kBufferVertex | graphics::kBufferIndex | graphics::kBufferGpuOnly;
  if (!ready_ || size == 0 || (usage & ~kTaken) != 0) [[unlikely]] {
    fail(usage & ~kTaken ? GdFailure::Unsupported : GdFailure::OutOfMemory);
    return nullptr;
  }
  NvMaxwellGdBuffer* b = buffers_.emplace();
  if (!b) [[unlikely]] {
    fail(GdFailure::OutOfMemory);
    return nullptr;
  }
  if (!allocate_mapped(b->memory_, size, kGdKindPitch, &b->va_)) [[unlikely]] {
    buffers_.erase(b);
    return nullptr;
  }
  b->size_ = size;
  b->usage_ = usage;
  return b;
}

void NvMaxwellGraphicsDevice::destroy_buffer(graphics::IBuffer* buffer) {
  for (NvMaxwellGdBuffer& b : buffers_)
    if (&b == buffer) {
      free_mapped(b.memory_, b.va_);
      buffers_.erase(&b);
      return;
    }
}

graphics::IImage* NvMaxwellGraphicsDevice::create_image(const graphics::ImageDesc& desc) {
  using graphics::Format;
  const bool colour = desc.format == Format::B8G8R8A8Unorm || desc.format == Format::R8G8B8A8Unorm;
  const bool depth = desc.format == Format::D32Float;
  constexpr uint32_t kColourUsage = graphics::kImageColorAttachment | graphics::kImagePresent | graphics::kImageSampled;
  const bool usage_ok = colour ? (desc.usage & ~kColourUsage) == 0 && desc.usage != 0 : desc.usage == graphics::kImageDepthAttachment;
  if (!ready_ || !(colour || depth) || !usage_ok || desc.stencil || desc.mip_levels != 1 || desc.kind != graphics::TextureKind::Texture2D || desc.layers != 1 ||
      desc.samples != 1 || desc.centre_samples) [[unlikely]] {
    fail(GdFailure::Unsupported);
    return nullptr;
  }
  if (desc.extent.width == 0 || desc.extent.height == 0 || desc.extent.width > max_dimension_ || desc.extent.height > max_dimension_)
      [[unlikely]] {
    fail(GdFailure::Unsupported);
    return nullptr;
  }
  NvMaxwellGdImage* i = images_.emplace();
  if (!i) [[unlikely]] {
    fail(GdFailure::OutOfMemory);
    return nullptr;
  }
  i->device_ = this;
  i->extent_ = desc.extent;
  i->format_ = desc.format;
  i->usage_ = desc.usage;
  // One-GOB blocks: the surface is rows of GOBs, each row as wide as the image rounded up to whole GOBs.
  i->pitch_ = round_up(desc.extent.width * 4, kGdGobBytesWide);
  i->rows_ = round_up(desc.extent.height, kGdGobRows);
  if (!allocate_mapped(i->memory_, i->surface_bytes(), depth ? kGdKindZf32 : kGdKindGeneric16Bx2, &i->va_)) [[unlikely]] {
    images_.erase(i);
    return nullptr;
  }
  return i;
}

void NvMaxwellGraphicsDevice::destroy_image(graphics::IImage* image) {
  for (NvMaxwellGdImage& i : images_)
    if (&i == image) {
      free_mapped(i.memory_, i.va_);
      images_.erase(&i);
      return;
    }
}

// --- Pixel transfers -------------------------------------------------------------------------------------------------------------------

bool NvMaxwellGraphicsDevice::ensure_staging(uint64_t bytes) {
  if (staging_.valid() && staging_.size() >= bytes) return true;
  free_mapped(staging_, staging_va_);
  staging_va_ = 0;
  return allocate_mapped(staging_, bytes, kGdKindPitch, &staging_va_);
}

bool NvMaxwellGraphicsDevice::transfer(NvMaxwellGdImage& image, bool to_image) {
  if (!ready_ || !ensure_channels()) [[unlikely]] return false;
  const uint32_t line = image.extent_.width * 4;
  const uint64_t pitch_bytes = uint64_t{line} * image.extent_.height;
  if (!ensure_staging(pitch_bytes)) [[unlikely]] return false;
  if (to_image) staging_.clean();
  const uint64_t src = to_image ? staging_va_ : image.va_;
  const uint64_t dst = to_image ? image.va_ : staging_va_;
  const uint32_t block = ce::SET_DST_BLOCK_SIZE::WIDTH.put(ce::SET_DST_BLOCK_SIZE::WIDTH_ONE_GOB) |
                         ce::SET_DST_BLOCK_SIZE::HEIGHT.put(ce::SET_DST_BLOCK_SIZE::HEIGHT_ONE_GOB) |
                         ce::SET_DST_BLOCK_SIZE::DEPTH.put(ce::SET_DST_BLOCK_SIZE::DEPTH_ONE_GOB) |
                         ce::SET_DST_BLOCK_SIZE::GOB_HEIGHT.put(ce::SET_DST_BLOCK_SIZE::GOB_HEIGHT_GOB_HEIGHT_FERMI_8);
  // The block-linear side: its row of GOBs in bytes, its rows, one slice, layer 0, origin 0 (widths and x in bytes: status file).
  const uint32_t surface[6] = {block, image.pitch_, image.extent_.height, 1, 0, 0};
  scratch_.clear();
  lost_ = false;
  auto put = [this](uint32_t offset, ArrayView<const uint32_t> data) {
    word(scratch_, header(1, kSubcCe, offset, static_cast<uint32_t>(data.size())));
    for (uint32_t d : data) word(scratch_, d);
  };
  const uint32_t offsets[8] = {static_cast<uint32_t>(src >> 32), static_cast<uint32_t>(src), static_cast<uint32_t>(dst >> 32), static_cast<uint32_t>(dst),
                               to_image ? line : image.pitch_, to_image ? image.pitch_ : line, line, image.extent_.height};
  put(ce::OFFSET_IN_UPPER::kOffset, ArrayView<const uint32_t>(offsets, 8));
  put(to_image ? ce::SET_DST_BLOCK_SIZE::kOffset : ce::SET_SRC_BLOCK_SIZE::kOffset, ArrayView<const uint32_t>(surface, 6));
  const uint32_t launch = ce::LAUNCH_DMA::DATA_TRANSFER_TYPE.put(ce::LAUNCH_DMA::DATA_TRANSFER_TYPE_NON_PIPELINED) |
                          ce::LAUNCH_DMA::FLUSH_ENABLE.put(1) |
                          ce::LAUNCH_DMA::SRC_MEMORY_LAYOUT.put(to_image ? ce::LAUNCH_DMA::SRC_MEMORY_LAYOUT_PITCH : ce::LAUNCH_DMA::SRC_MEMORY_LAYOUT_BLOCKLINEAR) |
                          ce::LAUNCH_DMA::DST_MEMORY_LAYOUT.put(to_image ? ce::LAUNCH_DMA::DST_MEMORY_LAYOUT_BLOCKLINEAR : ce::LAUNCH_DMA::DST_MEMORY_LAYOUT_PITCH) |
                          ce::LAUNCH_DMA::MULTI_LINE_ENABLE.put(1);
  put(ce::LAUNCH_DMA::kOffset, ArrayView<const uint32_t>(&launch, 1));
  if (lost_) [[unlikely]] {
    lost_ = false;
    return fail(GdFailure::OutOfMemory);
  }
  if (!run(copy_channel_, scratch_.view())) [[unlikely]] return false;
  if (!to_image) staging_.invalidate();
  ++transfers_;
  return true;
}

bool NvMaxwellGdImage::write_pixels(ArrayView<const uint32_t> pixels) {
  if (depth() || pixels.size() != uint64_t{extent_.width} * extent_.height) [[unlikely]] return false;
  NvMaxwellGraphicsDevice& d = *device_;
  if (!d.ready_ || !d.ensure_staging(pixels.size() * 4)) [[unlikely]] return false;
  ByteView staging = d.staging_.view();
  const bool swap = format_ == graphics::Format::R8G8B8A8Unorm;
  for (uint64_t i = 0; i < pixels.size(); ++i) {
    const uint32_t p = pixels[i];
    // 0xAARRGGBB is B8G8R8A8 in memory; R8G8B8A8 has red and blue exchanged.
    const uint32_t v = swap ? (p & 0xff00ff00u) | ((p >> 16) & 0xffu) | ((p & 0xffu) << 16) : p;
    staging[4 * i] = static_cast<uint8_t>(v);
    staging[4 * i + 1] = static_cast<uint8_t>(v >> 8);
    staging[4 * i + 2] = static_cast<uint8_t>(v >> 16);
    staging[4 * i + 3] = static_cast<uint8_t>(v >> 24);
  }
  return d.transfer(*this, true);
}

bool NvMaxwellGdImage::read_pixels(ArrayView<uint32_t> out) {
  if (depth() || out.size() != uint64_t{extent_.width} * extent_.height) [[unlikely]] return false;
  NvMaxwellGraphicsDevice& d = *device_;
  if (!d.transfer(*this, false)) [[unlikely]] return false;
  ConstByteView staging(d.staging_.view());
  const bool swap = format_ == graphics::Format::R8G8B8A8Unorm;
  for (uint64_t i = 0; i < out.size(); ++i) {
    const uint32_t v = uint32_t{staging[4 * i]} | uint32_t{staging[4 * i + 1]} << 8 | uint32_t{staging[4 * i + 2]} << 16 |
                       uint32_t{staging[4 * i + 3]} << 24;
    out[i] = swap ? (v & 0xff00ff00u) | ((v >> 16) & 0xffu) | ((v & 0xffu) << 16) : v;
  }
  return true;
}

bool NvMaxwellGraphicsDevice::present(graphics::IImage* image) {
  NvMaxwellGdImage* target = nullptr;
  for (NvMaxwellGdImage& i : images_)
    if (&i == image) target = &i;
  if (!display_ || !target || !(target->usage_ & graphics::kImagePresent)) [[unlikely]] return fail(GdFailure::Unsupported);
  const graphics::Extent2D e = target->extent_;
  List<uint32_t> pixels(allocator_);
  if (!pixels.resize(uint64_t{e.width} * e.height)) [[unlikely]] return fail(GdFailure::OutOfMemory);
  if (!target->read_pixels(pixels.view())) [[unlikely]] return false;
  // The display engine scans out its own surface (DisplayEvo); the frame is copied into it.
  display_->blit(0, 0, e.width, e.height, pixels.view().data(), e.width);
  display_->present();
  return true;
}

// --- Shaders and pipelines -------------------------------------------------------------------------------------------------------------

graphics::IShaderModule* NvMaxwellGraphicsDevice::create_shader_module(const graphics::ShaderModuleDesc& desc) {
  shader_message_ = "";
  const bool vertex = desc.stage == graphics::ShaderStage::Vertex;
  if (!ready_ || !(vertex || desc.stage == graphics::ShaderStage::Fragment) || !desc.tgsi) [[unlikely]] {
    shader_message_ = "the device takes vertex and fragment programs in TGSI";
    fail(GdFailure::Unsupported);
    return nullptr;
  }
  gpu::ShaderSource source;
  source.stage = vertex ? gpu::ShaderBackendStage::Vertex : gpu::ShaderBackendStage::Fragment;
  source.text = StringView(desc.tgsi);
  gpu::ShaderOptions options;
  gpu::ShaderBinary binary(allocator_);
  const gpu::ShaderError e = backend_->compile(source, options, binary);
  if (e != gpu::ShaderError::None) [[unlikely]] {
    shader_message_ = binary.message;
    fail(e == gpu::ShaderError::OutOfMemory ? GdFailure::OutOfMemory : GdFailure::Unsupported);
    return nullptr;
  }
  nv_isa::ShaderInfo shader_info;
  if (!nv_isa::unpack_shader_info(ArrayView<const uint32_t>(binary.metadata.target, nv_isa::target::kWords), &shader_info)) [[unlikely]] {
    shader_message_ = "the compiler's shader info does not unpack";
    fail(GdFailure::Unsupported);
    return nullptr;
  }
  if (shader_info.local_memory_bytes > kGdLocalBytesPerThread) [[unlikely]] {
    shader_message_ = "the program needs more local memory than the device's window holds per thread";
    fail(GdFailure::Unsupported);
    return nullptr;
  }
  // The program as place_program puts it: the first instruction 0x80-aligned, the header 0x30 before it (7).
  const nv_isa::ShaderStage stage = vertex ? nv_isa::ShaderStage::Vertex : nv_isa::ShaderStage::Fragment;
  const uint64_t bytes = binary.code.size();
  const Optional<uint64_t> at = code_ranges_.allocate(bytes + 0x100, 0x80);
  if (!at.has_value()) [[unlikely]] {
    fail(GdFailure::OutOfMemory);
    return nullptr;
  }
  nv_isa::ProgramLayout layout;
  uint64_t program = 0;
  ByteView range;
  if (!nv_isa::place_program(generation_, stage, at.value(), bytes - shader_info.header_bytes, &layout) ||
      !nv_isa::class_shader_address(generation_, 0, layout.header_offset, &program) || layout.header_offset + bytes > at.value() + bytes + 0x100 ||
      !code_.view().try_subview(layout.header_offset, bytes, &range) || !range.copy_from(ConstByteView(binary.code.view()))) [[unlikely]] {
    (void)code_ranges_.release(at.value());
    fail(GdFailure::OutOfMemory);
    return nullptr;
  }
  NvMaxwellGdShader* s = shaders_.emplace();
  if (!s) [[unlikely]] {
    (void)code_ranges_.release(at.value());
    fail(GdFailure::OutOfMemory);
    return nullptr;
  }
  code_.clean();
  s->stage_ = desc.stage;
  s->allocation_ = at.value();
  s->program_offset_ = static_cast<uint32_t>(program);
  s->registers_ = shader_info.gpr_count;
  s->samplers_ = binary.metadata.samplers_used;
  s->attributes_ = binary.metadata.attributes_used;
  s->constant_rows_ = binary.metadata.constant_rows;
  return s;
}

void NvMaxwellGraphicsDevice::destroy_shader_module(graphics::IShaderModule* module) {
  for (NvMaxwellGdShader& s : shaders_)
    if (&s == module) {
      (void)code_ranges_.release(s.allocation_);
      shaders_.erase(&s);
      return;
    }
}

namespace {

uint32_t blend_factor(graphics::BlendFactor f) {
  using F = graphics::BlendFactor;
  using C = m3::SET_BLEND_COLOR_SOURCE_COEFF;
  switch (f) {
    case F::Zero: return C::V_OGL_ZERO;
    case F::One: return C::V_OGL_ONE;
    case F::SrcColor: return C::V_OGL_SRC_COLOR;
    case F::InvSrcColor: return C::V_OGL_ONE_MINUS_SRC_COLOR;
    case F::SrcAlpha: return C::V_OGL_SRC_ALPHA;
    case F::InvSrcAlpha: return C::V_OGL_ONE_MINUS_SRC_ALPHA;
    case F::DstColor: return C::V_OGL_DST_COLOR;
    case F::InvDstColor: return C::V_OGL_ONE_MINUS_DST_COLOR;
    case F::DstAlpha: return C::V_OGL_DST_ALPHA;
    case F::InvDstAlpha: return C::V_OGL_ONE_MINUS_DST_ALPHA;
    case F::SrcAlphaSaturate: return C::V_OGL_SRC_ALPHA_SATURATE;
    case F::ConstantColor: return C::V_OGL_CONSTANT_COLOR;
    case F::InvConstantColor: return C::V_OGL_ONE_MINUS_CONSTANT_COLOR;
    case F::ConstantAlpha: return C::V_OGL_CONSTANT_ALPHA;
    case F::InvConstantAlpha: return C::V_OGL_ONE_MINUS_CONSTANT_ALPHA;
    default: return 0;   // the dual-source factors (kFeature2DualSourceBlend is not offered)
  }
}

uint32_t blend_op(graphics::BlendOp op) {
  using O = m3::SET_BLEND_COLOR_OP;
  switch (op) {
    case graphics::BlendOp::Add: return O::V_OGL_FUNC_ADD;
    case graphics::BlendOp::Subtract: return O::V_OGL_FUNC_SUBTRACT;
    case graphics::BlendOp::ReverseSubtract: return O::V_OGL_FUNC_REVERSE_SUBTRACT;
    case graphics::BlendOp::Min: return O::V_OGL_MIN;
    case graphics::BlendOp::Max: return O::V_OGL_MAX;
  }
  return O::V_OGL_FUNC_ADD;
}

uint32_t depth_func(graphics::CompareOp op) {
  using D = m3::SET_DEPTH_FUNC;
  constexpr uint32_t kTable[8] = {D::V_OGL_NEVER, D::V_OGL_LESS, D::V_OGL_EQUAL, D::V_OGL_LEQUAL,
                                  D::V_OGL_GREATER, D::V_OGL_NOTEQUAL, D::V_OGL_GEQUAL, D::V_OGL_ALWAYS};
  const uint32_t i = static_cast<uint32_t>(op);
  return i < 8 ? kTable[i] : D::V_OGL_LEQUAL;
}

// SET_VERTEX_ATTRIBUTE_A's COMPONENT_BIT_WIDTHS, NUMERICAL_TYPE and SWAP_R_AND_B of a vertex format; false for none.
bool vertex_attribute_format(graphics::VertexFormat f, uint32_t* out) {
  using A = m3::SET_VERTEX_ATTRIBUTE_A;
  using graphics::VertexFormat;
  using graphics::VertexType;
  uint32_t widths = 0, type = 0;
  bool swap = false;
  switch (f) {
    case VertexFormat::Bgra8Unorm: widths = A::COMPONENT_BIT_WIDTHS_A8B8G8R8, type = A::NUMERICAL_TYPE_NUM_UNORM, swap = true; break;
    case VertexFormat::Bgrx8Unorm: widths = A::COMPONENT_BIT_WIDTHS_X8B8G8R8, type = A::NUMERICAL_TYPE_NUM_UNORM, swap = true; break;
    case VertexFormat::Rgb10A2Unorm: widths = A::COMPONENT_BIT_WIDTHS_A2B10G10R10, type = A::NUMERICAL_TYPE_NUM_UNORM; break;
    case VertexFormat::Rgb10A2Uint: widths = A::COMPONENT_BIT_WIDTHS_A2B10G10R10, type = A::NUMERICAL_TYPE_NUM_UINT; break;
    case VertexFormat::Rg11B10Float: widths = A::COMPONENT_BIT_WIDTHS_B10G11R11, type = A::NUMERICAL_TYPE_NUM_FLOAT; break;
    default: {
      if (graphics::vertex_format_packed(f)) return false;
      const uint32_t n = graphics::vertex_format_components(f);
      constexpr uint32_t k32[4] = {A::COMPONENT_BIT_WIDTHS_R32, A::COMPONENT_BIT_WIDTHS_R32_G32, A::COMPONENT_BIT_WIDTHS_R32_G32_B32,
                                   A::COMPONENT_BIT_WIDTHS_R32_G32_B32_A32};
      constexpr uint32_t k16[4] = {A::COMPONENT_BIT_WIDTHS_R16, A::COMPONENT_BIT_WIDTHS_R16_G16, A::COMPONENT_BIT_WIDTHS_R16_G16_B16,
                                   A::COMPONENT_BIT_WIDTHS_R16_G16_B16_A16};
      constexpr uint32_t k8[4] = {A::COMPONENT_BIT_WIDTHS_R8, A::COMPONENT_BIT_WIDTHS_R8_G8, A::COMPONENT_BIT_WIDTHS_R8_G8_B8,
                                  A::COMPONENT_BIT_WIDTHS_A8B8G8R8};
      const VertexType t = graphics::vertex_format_type(f);
      const uint32_t size = graphics::vertex_type_bytes(t);
      widths = size == 4 ? k32[n - 1] : size == 2 ? k16[n - 1] : k8[n - 1];
      switch (t) {
        case VertexType::Float: case VertexType::Half: type = A::NUMERICAL_TYPE_NUM_FLOAT; break;
        case VertexType::Unorm8: case VertexType::Unorm16: type = A::NUMERICAL_TYPE_NUM_UNORM; break;
        case VertexType::Snorm8: case VertexType::Snorm16: type = A::NUMERICAL_TYPE_NUM_SNORM; break;
        case VertexType::Uint8: case VertexType::Uint16: case VertexType::Uint32: type = A::NUMERICAL_TYPE_NUM_UINT; break;
        case VertexType::Sint8: case VertexType::Sint16: case VertexType::Sint32: type = A::NUMERICAL_TYPE_NUM_SINT; break;
      }
    }
  }
  *out = A::COMPONENT_BIT_WIDTHS.put(widths) | A::NUMERICAL_TYPE.put(type) | A::SWAP_R_AND_B.put(swap ? 1 : 0);
  return true;
}

}  // namespace

graphics::IPipeline* NvMaxwellGraphicsDevice::create_graphics_pipeline(const graphics::GraphicsPipelineDesc& desc) {
  const NvMaxwellGdShader* vs = nullptr;
  const NvMaxwellGdShader* fs = nullptr;
  for (const NvMaxwellGdShader& s : shaders_) {
    if (&s == desc.vertex_shader && s.stage_ == graphics::ShaderStage::Vertex) vs = &s;
    if (&s == desc.fragment_shader && s.stage_ == graphics::ShaderStage::Fragment) fs = &s;
  }
  // What the device does not offer: other stages, stream output, stencil, MRT, multisampling, the rasterizer-state features.
  const bool unsupported = desc.geometry_shader || desc.hull_shader || desc.domain_shader || desc.stream_output_count || desc.stencil.enable ||
                           desc.color_target_count != 1 || desc.multisample || desc.alpha_to_coverage || desc.independent_blend ||
                           desc.clip_distances || desc.cull_distances || desc.conservative || desc.fill_mode != graphics::FillMode::Solid ||
                           desc.logic_op_enable || desc.forced_samples || desc.points.enable || desc.vertex_stores || desc.fragment_stores ||
                           desc.blend.uses_dual_source() || desc.depth_bias.enabled() || desc.depth_bias_slope != 0 || desc.depth_bias_units != 0 ||
                           desc.depth_bias_modes || desc.provoking_last || desc.tessellation_stores || desc.geometry_stores || !desc.depth_clip ||
                           desc.separate_back_stencil || desc.separate_back_fill || desc.line_mode != graphics::LineMode::Aliased ||
                           desc.rasterized_stream != 0 || desc.varying_count > kGdVaryings;
  if (!ready_ || !vs || !fs || unsupported || desc.attribute_count > kGdVertexAttributes || desc.texture_count > kGdTextureUnits) [[unlikely]] {
    fail(GdFailure::Unsupported);
    return nullptr;
  }
  NvMaxwellGdPipeline* p = pipelines_.emplace();
  if (!p) [[unlikely]] {
    fail(GdFailure::OutOfMemory);
    return nullptr;
  }
  p->vertex_ = vs;
  p->fragment_ = fs;
  p->texture_count_ = desc.texture_count;
  const uint32_t rows = vs->constant_rows_ > fs->constant_rows_ ? vs->constant_rows_ : fs->constant_rows_;
  p->constant_bytes_ = rows * 16 > kGdPushConstantBytes ? kGdPushConstantBytes : rows * 16;
  uint32_t attribute_words[kGdVertexAttributes];
  for (uint32_t& w : attribute_words) w = m3::SET_VERTEX_ATTRIBUTE_A::SOURCE.put(m3::SET_VERTEX_ATTRIBUTE_A::SOURCE_INACTIVE);
  uint32_t located = 0, per_vertex = 0;
  bool ok = true;
  for (uint32_t i = 0; i < desc.attribute_count; ++i) {
    const graphics::VertexAttribute& a = desc.attributes[i];
    uint32_t format = 0;
    if (a.location >= kGdVertexAttributes || a.slot >= kGdVertexBuffers || a.offset > m3::SET_VERTEX_ATTRIBUTE_A::OFFSET.mask() >> 7 ||
        (located >> a.location & 1) || !vertex_attribute_format(a.format, &format)) [[unlikely]] {
      ok = false;
      break;
    }
    located |= 1u << a.location;
    attribute_words[a.location] = format | m3::SET_VERTEX_ATTRIBUTE_A::STREAM.put(a.slot) | m3::SET_VERTEX_ATTRIBUTE_A::OFFSET.put(a.offset);
    p->slots_used_ |= 1u << a.slot;
    if (a.per_instance) {
      // A stream steps with the vertex or with the instance, for all of its attributes alike, at one rate.
      if ((per_vertex >> a.slot & 1) || ((p->slot_instanced_ >> a.slot & 1) && p->step_rates_[a.slot] != a.step_rate)) [[unlikely]] ok = false;
      p->slot_instanced_ |= 1u << a.slot;
      p->step_rates_[a.slot] = a.step_rate;
    } else {
      if (p->slot_instanced_ >> a.slot & 1) [[unlikely]] ok = false;
      per_vertex |= 1u << a.slot;
    }
  }
  for (uint32_t slot = 0; slot < kGdVertexBuffers; ++slot) {
    const uint32_t stride = slot == 0 ? desc.vertex_stride : desc.slot_strides[slot];
    if ((p->slots_used_ >> slot & 1) && stride > m3::SET_VERTEX_STREAM_A_FORMAT::STRIDE.mask()) [[unlikely]] ok = false;
    p->strides_[slot] = stride;
  }
  // Every input the vertex program fetches has an attribute; the fragment program samples no unit past texture_count.
  if ((vs->attributes_ & ~located) != 0 || (fs->samplers_ >> desc.texture_count) != 0) [[unlikely]] ok = false;
  if (!ok) [[unlikely]] {
    pipelines_.erase(p);
    fail(GdFailure::Unsupported);
    return nullptr;
  }
  auto set = [p](uint32_t offset, uint32_t data) {
    p->state_[2 * p->state_count_] = offset;
    p->state_[2 * p->state_count_ + 1] = data;
    ++p->state_count_;
  };
  // The programs (SET_PIPELINE_SHADER / PROGRAM / REGISTER_COUNT).
  set(m3::SET_PIPELINE_SHADER::offset(kVertexPipe), m3::SET_PIPELINE_SHADER::ENABLE.put(1) | m3::SET_PIPELINE_SHADER::TYPE.put(m3::SET_PIPELINE_SHADER::TYPE_VERTEX));
  set(m3::SET_PIPELINE_PROGRAM::offset(kVertexPipe), vs->program_offset_);
  set(m3::SET_PIPELINE_REGISTER_COUNT::offset(kVertexPipe), vs->registers_);
  set(m3::SET_PIPELINE_SHADER::offset(kPixelPipe), m3::SET_PIPELINE_SHADER::ENABLE.put(1) | m3::SET_PIPELINE_SHADER::TYPE.put(m3::SET_PIPELINE_SHADER::TYPE_PIXEL));
  set(m3::SET_PIPELINE_PROGRAM::offset(kPixelPipe), fs->program_offset_);
  set(m3::SET_PIPELINE_REGISTER_COUNT::offset(kPixelPipe), fs->registers_);
  for (uint32_t i = 0; i < kGdVertexAttributes; ++i) set(m3::SET_VERTEX_ATTRIBUTE_A::offset(i), attribute_words[i]);
  // Streams: stride and enable; per-instance streams with their step rate (0: every instance reads the first element, as a divisor that
  // no instance count reaches).
  for (uint32_t slot = 0; slot < kGdVertexBuffers; ++slot) {
    const bool used = p->slots_used_ >> slot & 1, instanced = p->slot_instanced_ >> slot & 1;
    set(m3::SET_VERTEX_STREAM_A_FORMAT::offset(slot),
        m3::SET_VERTEX_STREAM_A_FORMAT::STRIDE.put(p->strides_[slot]) | m3::SET_VERTEX_STREAM_A_FORMAT::ENABLE.put(used ? 1 : 0));
    set(m3::SET_VERTEX_STREAM_INSTANCE_A::offset(slot), instanced ? 1 : 0);
    set(m3::SET_VERTEX_STREAM_A_FREQUENCY::offset(slot), instanced ? (p->step_rates_[slot] ? p->step_rates_[slot] : 0xffffffffu) : 0);
  }
  // Blend: the custom state (kFeatureBlendState), else the base source-over when alpha_blend, else off.
  const graphics::BlendState& b = desc.blend;
  const bool custom = b.custom;
  const bool enable = custom ? b.enable : desc.alpha_blend;
  using graphics::BlendFactor;
  set(m3::SET_BLEND::offset(0), enable ? 1 : 0);
  set(m3::SET_BLEND_COLOR_OP::kOffset, blend_op(custom ? b.color_op : graphics::BlendOp::Add));
  set(m3::SET_BLEND_COLOR_SOURCE_COEFF::kOffset, blend_factor(custom ? b.src_color : BlendFactor::SrcAlpha));
  set(m3::SET_BLEND_COLOR_DEST_COEFF::kOffset, blend_factor(custom ? b.dst_color : BlendFactor::InvSrcAlpha));
  set(m3::SET_BLEND_ALPHA_OP::kOffset, blend_op(custom ? b.alpha_op : graphics::BlendOp::Add));
  set(m3::SET_BLEND_ALPHA_SOURCE_COEFF::kOffset, blend_factor(custom ? b.src_alpha : BlendFactor::One));
  set(m3::SET_BLEND_ALPHA_DEST_COEFF::kOffset, blend_factor(custom ? b.dst_alpha : BlendFactor::InvSrcAlpha));
  set(m3::SET_BLEND_CONST_RED::kOffset, bits(b.constant[0]));
  set(m3::SET_BLEND_CONST_GREEN::kOffset, bits(b.constant[1]));
  set(m3::SET_BLEND_CONST_BLUE::kOffset, bits(b.constant[2]));
  set(m3::SET_BLEND_CONST_ALPHA::kOffset, bits(b.constant[3]));
  const uint8_t mask = custom ? b.write_mask : 0xf;
  set(m3::SET_CT_WRITE::offset(0), m3::SET_CT_WRITE::R_ENABLE.put(mask & 1) | m3::SET_CT_WRITE::G_ENABLE.put(mask >> 1 & 1) |
                                       m3::SET_CT_WRITE::B_ENABLE.put(mask >> 2 & 1) | m3::SET_CT_WRITE::A_ENABLE.put(mask >> 3 & 1));
  // Depth.
  set(m3::SET_DEPTH_TEST::kOffset, desc.depth_test ? 1 : 0);
  set(m3::SET_DEPTH_WRITE::kOffset, desc.depth_write ? 1 : 0);
  set(m3::SET_DEPTH_FUNC::kOffset, depth_func(desc.depth_compare));
  // Culling; counter-clockwise on screen is CW for the hardware with the upper-left origin.
  set(m3::OGL_SET_CULL::kOffset, desc.cull_mode != graphics::CullMode::None ? 1 : 0);
  set(m3::OGL_SET_CULL_FACE::kOffset, desc.cull_mode == graphics::CullMode::Front ? m3::OGL_SET_CULL_FACE::V_FRONT : m3::OGL_SET_CULL_FACE::V_BACK);
  set(m3::OGL_SET_FRONT_FACE::kOffset,
      desc.front_face == graphics::FrontFace::CounterClockwise ? m3::OGL_SET_FRONT_FACE::V_CW : m3::OGL_SET_FRONT_FACE::V_CCW);
  return p;
}

void NvMaxwellGraphicsDevice::destroy_pipeline(graphics::IPipeline* pipeline) {
  for (NvMaxwellGdPipeline& p : pipelines_)
    if (&p == pipeline) {
      pipelines_.erase(&p);
      return;
    }
}

graphics::ICommandBuffer* NvMaxwellGraphicsDevice::create_command_buffer() {
  NvMaxwellGdCommands* c = recorders_.emplace(allocator_, kGdPushConstantBytes);
  if (!c) [[unlikely]] fail(GdFailure::OutOfMemory);
  return c;
}

void NvMaxwellGraphicsDevice::destroy_command_buffer(graphics::ICommandBuffer* commands) {
  for (NvMaxwellGdCommands& c : recorders_)
    if (&c == commands) {
      recorders_.erase(&c);
      return;
    }
}

// --- Translation -----------------------------------------------------------------------------------------------------------------------

bool NvMaxwellGraphicsDevice::begin_pass(PassState& s, const graphics::RenderPassBegin& pass) {
  const NvMaxwellGdImage* colour = nullptr;
  const NvMaxwellGdImage* depth = nullptr;
  for (const NvMaxwellGdImage& i : images_) {
    if (&i == pass.color && !i.depth() && (i.usage_ & graphics::kImageColorAttachment)) colour = &i;
    if (&i == pass.depth && i.depth()) depth = &i;
  }
  // One colour target, layer 0 and level 0 of every target (no kFeatureMultipleTargets, kFeature2LayeredTargets, kFeature2MipmappedLayers).
  bool extra = pass.color_target_count > 1;
  for (graphics::IImage* e : pass.extra_colors) extra |= e != nullptr;
  for (uint32_t n = 0; n <= graphics::kMaxColorTargets; ++n) extra |= pass.first_layer[n] != 0 || pass.layer_count[n] != 1 || pass.level[n] != 0;
  if (s.in_pass || (pass.color && !colour) || (pass.depth && !depth) || (!colour && !depth) || extra) [[unlikely]] return fail(GdFailure::BadPass);
  const graphics::Extent2D e = colour ? colour->extent_ : depth->extent_;
  if (colour && depth && (depth->extent_.width != e.width || depth->extent_.height != e.height)) [[unlikely]] return fail(GdFailure::BadPass);
  if (!reserve(160)) [[unlikely]] return false;
  s.in_pass = s.pass_seen = true;
  s.extent = e;
  s.targets[0] = colour;
  s.targets[1] = depth;
  const uint32_t clip[2] = {e.width << 16, e.height << 16};
  methods(kSubc3d, m3::SET_SURFACE_CLIP_HORIZONTAL::kOffset, ArrayView<const uint32_t>(clip, 2));
  if (colour) {
    const uint32_t format = colour->format_ == graphics::Format::B8G8R8A8Unorm ? m3::SET_COLOR_TARGET_FORMAT::V_A8R8G8B8 : m3::SET_COLOR_TARGET_FORMAT::V_A8B8G8R8;
    const uint32_t memory = m3::SET_COLOR_TARGET_MEMORY::BLOCK_WIDTH.put(m3::SET_COLOR_TARGET_MEMORY::BLOCK_WIDTH_ONE_GOB) |
                            m3::SET_COLOR_TARGET_MEMORY::BLOCK_HEIGHT.put(m3::SET_COLOR_TARGET_MEMORY::BLOCK_HEIGHT_ONE_GOB) |
                            m3::SET_COLOR_TARGET_MEMORY::BLOCK_DEPTH.put(m3::SET_COLOR_TARGET_MEMORY::BLOCK_DEPTH_ONE_GOB) |
                            m3::SET_COLOR_TARGET_MEMORY::LAYOUT.put(m3::SET_COLOR_TARGET_MEMORY::LAYOUT_BLOCKLINEAR);
    const uint32_t target[9] = {static_cast<uint32_t>(colour->va_ >> 32), static_cast<uint32_t>(colour->va_), e.width, e.height, format, memory, 1,
                                static_cast<uint32_t>(colour->surface_bytes() >> 2), 0};
    methods(kSubc3d, m3::SET_COLOR_TARGET_A::offset(0), ArrayView<const uint32_t>(target, 9));
  }
  method(kSubc3d, m3::SET_CT_SELECT::kOffset, m3::SET_CT_SELECT::TARGET_COUNT.put(colour ? 1 : 0) | m3::SET_CT_SELECT::TARGET0.put(0));
  if (depth) {
    const uint32_t zt[5] = {static_cast<uint32_t>(depth->va_ >> 32), static_cast<uint32_t>(depth->va_), m3::SET_ZT_FORMAT::V_ZF32,
                            m3::SET_ZT_BLOCK_SIZE::HEIGHT.put(m3::SET_ZT_BLOCK_SIZE::HEIGHT_ONE_GOB), static_cast<uint32_t>(depth->surface_bytes() >> 2)};
    methods(kSubc3d, m3::SET_ZT_A::kOffset, ArrayView<const uint32_t>(zt, 5));
    const uint32_t size[3] = {e.width, e.height, m3::SET_ZT_SIZE_C::THIRD_DIMENSION.put(1) | m3::SET_ZT_SIZE_C::CONTROL.put(m3::SET_ZT_SIZE_C::CONTROL_ARRAY_SIZE_IS_ONE)};
    methods(kSubc3d, m3::SET_ZT_SIZE_A::kOffset, ArrayView<const uint32_t>(size, 3));
  }
  method(kSubc3d, m3::SET_ZT_SELECT::kOffset, depth ? 1 : 0);
  // The default viewport and scissor: the whole pass.
  graphics::Viewport v;
  v.width = from_bits(f_from_uint(e.width));
  v.height = from_bits(f_from_uint(e.height));
  if (!set_viewport(s, v)) [[unlikely]] return false;
  graphics::Rect2D r;
  r.width = e.width;
  r.height = e.height;
  if (!set_scissor(s, r)) [[unlikely]] return false;
  // The clears of the pass, over the whole surface (SET_CLEAR_SURFACE_CONTROL 0: no rectangle, scissor or viewport limits).
  uint32_t clear = 0;
  if (colour && pass.clear_color) {
    const uint32_t value[4] = {bits(pass.clear_color_value.x), bits(pass.clear_color_value.y), bits(pass.clear_color_value.z), bits(pass.clear_color_value.w)};
    methods(kSubc3d, m3::SET_COLOR_CLEAR_VALUE::offset(0), ArrayView<const uint32_t>(value, 4));
    clear |= m3::CLEAR_SURFACE::R_ENABLE.put(1) | m3::CLEAR_SURFACE::G_ENABLE.put(1) | m3::CLEAR_SURFACE::B_ENABLE.put(1) | m3::CLEAR_SURFACE::A_ENABLE.put(1);
  }
  if (depth && pass.clear_depth) {
    method(kSubc3d, m3::SET_Z_CLEAR_VALUE::kOffset, bits(pass.clear_depth_value));
    clear |= m3::CLEAR_SURFACE::Z_ENABLE.put(1);
  }
  if (clear) method(kSubc3d, m3::CLEAR_SURFACE::kOffset, clear | m3::CLEAR_SURFACE::MRT_SELECT.put(0));
  return true;
}

bool NvMaxwellGraphicsDevice::set_viewport(PassState& s, const graphics::Viewport& v) {
  if (!s.in_pass) [[unlikely]] return fail(GdFailure::BadDraw);
  if (!reserve(16)) [[unlikely]] return false;
  // x' = x + w/2 + (w/2) x_ndc, y' = y + h/2 + (h/2) y_ndc (+Y down), z' = min + (max - min) z_ndc.
  const uint32_t hw = f_mul(bits(v.width), kHalf), hh = f_mul(bits(v.height), kHalf);
  const uint32_t vp[6] = {hw, hh, f_sub(bits(v.max_depth), bits(v.min_depth)), f_add(bits(v.x), hw), f_add(bits(v.y), hh), bits(v.min_depth)};
  methods(kSubc3d, m3::SET_VIEWPORT_SCALE_X::offset(0), ArrayView<const uint32_t>(vp, 6));
  const uint32_t x0 = f_floor_clamped(bits(v.x), 0xffff), y0 = f_floor_clamped(bits(v.y), 0xffff);
  const uint32_t w = f_floor_clamped(bits(v.width), 0xffff - x0), h = f_floor_clamped(bits(v.height), 0xffff - y0);
  const uint32_t clip[4] = {x0 | w << 16, y0 | h << 16, bits(v.min_depth), bits(v.max_depth)};
  methods(kSubc3d, m3::SET_VIEWPORT_CLIP_HORIZONTAL::offset(0), ArrayView<const uint32_t>(clip, 4));
  return true;
}

bool NvMaxwellGraphicsDevice::set_scissor(PassState& s, const graphics::Rect2D& r) {
  if (!s.in_pass) [[unlikely]] return fail(GdFailure::BadDraw);
  if (!reserve(4)) [[unlikely]] return false;
  // Clamped to the pass; XMAX / YMAX exclusive.
  const int64_t x0 = r.x < 0 ? 0 : r.x, y0 = r.y < 0 ? 0 : r.y;
  const int64_t x1 = int64_t{r.x} + r.width, y1 = int64_t{r.y} + r.height;
  const auto clamp = [](int64_t v, uint32_t limit) { return static_cast<uint32_t>(v < 0 ? 0 : v > limit ? limit : v); };
  const uint32_t xmin = clamp(x0, s.extent.width), ymin = clamp(y0, s.extent.height);
  const uint32_t xmax = clamp(x1, s.extent.width), ymax = clamp(y1, s.extent.height);
  const uint32_t sc[2] = {xmin | (xmax > xmin ? xmax : xmin) << 16, ymin | (ymax > ymin ? ymax : ymin) << 16};
  methods(kSubc3d, m3::SET_SCISSOR_HORIZONTAL::offset(0), ArrayView<const uint32_t>(sc, 2));
  return true;
}

bool NvMaxwellGraphicsDevice::bind_pipeline(PassState& s, const graphics::IPipeline* pipeline) {
  const NvMaxwellGdPipeline* p = nullptr;
  for (const NvMaxwellGdPipeline& q : pipelines_)
    if (&q == pipeline) p = &q;
  if (!p) [[unlikely]] return fail(GdFailure::BadDraw);
  if (!reserve(2 * p->state_count_)) [[unlikely]] return false;
  for (uint32_t i = 0; i < p->state_count_; ++i) method(kSubc3d, p->state_[2 * i], p->state_[2 * i + 1]);
  s.pipeline = p;
  return true;
}

bool NvMaxwellGraphicsDevice::push_constants(PassState&, ConstByteView bytes) {
  if (bytes.size() > kGdPushConstantBytes) [[unlikely]] return fail(GdFailure::Unsupported);
  if (bytes.size() == 0) return true;
  const uint32_t n = static_cast<uint32_t>((bytes.size() + 3) / 4);
  if (!reserve(8 + n)) [[unlikely]] return false;
  const uint64_t va = constants_va_ + kGdPushCbOffset;
  const uint32_t select[4] = {kGdPushCbBytes, static_cast<uint32_t>(va >> 32), static_cast<uint32_t>(va), 0};
  methods(kSubc3d, m3::SET_CONSTANT_BUFFER_SELECTOR_A::kOffset, ArrayView<const uint32_t>(select, 4));
  // n is at most 1024, below a header's count limit: one non-increasing LOAD_CONSTANT_BUFFER, the words little-endian, the last one
  // zero-padded.
  word(stream_, header(3, kSubc3d, m3::LOAD_CONSTANT_BUFFER::offset(0), n));
  for (uint32_t i = 0; i < n; ++i) {
    uint32_t v = 0;
    for (uint32_t b = 0; b < 4 && 4 * i + b < bytes.size(); ++b) v |= uint32_t{bytes[4 * i + b]} << (8 * b);
    word(stream_, v);
  }
  return true;
}

bool NvMaxwellGraphicsDevice::bind_texture(PassState& s, const graphics::RecordedCommand& c) {
  const NvMaxwellGdImage* image = nullptr;
  for (const NvMaxwellGdImage& i : images_)
    if (&i == c.image && (i.usage_ & graphics::kImageSampled)) image = &i;
  const graphics::SamplerDesc& sd = c.sampler;
  const bool view_ok = !c.has_view || (c.texture_view.kind == graphics::TextureKind::Texture2D && c.texture_view.base_level == 0 &&
                                       c.texture_view.level_count <= 1 && c.texture_view.first_layer == 0 && c.texture_view.layer_count <= 1);
  if (c.unit >= kGdTextureUnits || !image || !view_ok || sd.compare != graphics::CompareOp::Never || sd.stencil ||
      sd.reduction != graphics::SamplerReduction::Weighted || sd.unnormalized || sd.max_anisotropy == 0 || sd.max_anisotropy > graphics::kMaxAnisotropy)
      [[unlikely]] return fail(GdFailure::TextureRefused);
  // One level: the LOD only chooses between the magnification and the minification filter. The TSC's bias and clamp encodings are not
  // documented (status file), so a sampler whose bias or minimum LOD could change that choice is refused when the two filters differ.
  const graphics::Filter min_filter = sd.max_anisotropy > 1 ? graphics::Filter::Linear : sd.filter;
  const bool lod_moved = (bits(sd.lod_bias) & ~kSignBit) != 0 || ((bits(sd.min_lod) & kSignBit) == 0 && bits(sd.min_lod) != 0);
  if (graphics::magnification_filter(sd) != min_filter && lod_moved) [[unlikely]] return fail(GdFailure::TextureRefused);
  return write_texture(s, c.unit, image, sd);
}

bool NvMaxwellGraphicsDevice::write_texture(PassState& s, uint32_t unit, const NvMaxwellGdImage* image, const graphics::SamplerDesc& sd) {
  if (s.descriptors >= kGdPoolEntries) {
    // The pools are full for this stream: run what was built (its draws read their entries), then fill the pools again from the start
    // with the other units that are bound.
    if (!flush_stream()) [[unlikely]] return false;
    s.descriptors = 0;
    s.textures[unit] = {};
    for (uint32_t u = 0; u < kGdTextureUnits; ++u) {
      if (!s.textures[u].image || u == unit) continue;
      const PassState::Texture bound = s.textures[u];
      if (!write_texture(s, u, bound.image, bound.sampler)) [[unlikely]] return false;
    }
  }
  if (!reserve(16)) [[unlikely]] return false;
  const uint32_t index = s.descriptors++;
  // The texture header (TEXHEAD_BL, Descriptors.md): A8B8G8R8 unorm, the swizzle of the format, one-GOB blocks, 2D without levels, the
  // border from the sampler, normalized coordinates.
  Descriptor tic;
  const bool bgra = image->format_ == graphics::Format::B8G8R8A8Unorm;
  if (pascal_) {
    namespace t = descriptors::texhead_bl_pascal;
    tic.put(t::COMPONENTS, t::COMPONENTS_SIZES_A8B8G8R8);
    for (descriptors::Field f : {t::R_DATA_TYPE, t::G_DATA_TYPE, t::B_DATA_TYPE, t::A_DATA_TYPE}) tic.put(f, t::R_DATA_TYPE_NUM_UNORM);
    tic.put(t::X_SOURCE, bgra ? t::X_SOURCE_IN_B : t::X_SOURCE_IN_R);
    tic.put(t::Y_SOURCE, t::Y_SOURCE_IN_G);
    tic.put(t::Z_SOURCE, bgra ? t::Z_SOURCE_IN_R : t::Z_SOURCE_IN_B);
    tic.put(t::W_SOURCE, t::W_SOURCE_IN_A);
    tic.put(t::ADDRESS_BITS31TO9, static_cast<uint32_t>(image->va_ >> 9));
    tic.put(t::ADDRESS_BITS48TO32, static_cast<uint32_t>(image->va_ >> 32));
    tic.put(t::HEADER_VERSION, t::HEADER_VERSION_SELECT_BLOCKLINEAR);
    tic.put(t::WIDTH_MINUS_ONE, image->extent_.width - 1);
    tic.put(t::TEXTURE_TYPE, t::TEXTURE_TYPE_TWO_D_NO_MIPMAP);
    tic.put(t::BORDER_SIZE, t::BORDER_SIZE_BORDER_SAMPLER_COLOR);
    tic.put(t::HEIGHT_MINUS_ONE, image->extent_.height - 1);
    tic.put(t::NORMALIZED_COORDS, 1);
  } else {
    namespace t = descriptors::texhead_bl;
    tic.put(t::COMPONENTS, t::COMPONENTS_SIZES_A8B8G8R8);
    for (descriptors::Field f : {t::R_DATA_TYPE, t::G_DATA_TYPE, t::B_DATA_TYPE, t::A_DATA_TYPE}) tic.put(f, t::R_DATA_TYPE_NUM_UNORM);
    tic.put(t::X_SOURCE, bgra ? t::X_SOURCE_IN_B : t::X_SOURCE_IN_R);
    tic.put(t::Y_SOURCE, t::Y_SOURCE_IN_G);
    tic.put(t::Z_SOURCE, bgra ? t::Z_SOURCE_IN_R : t::Z_SOURCE_IN_B);
    tic.put(t::W_SOURCE, t::W_SOURCE_IN_A);
    tic.put(t::ADDRESS_BITS31TO9, static_cast<uint32_t>(image->va_ >> 9));
    tic.put(t::ADDRESS_BITS47TO32, static_cast<uint32_t>(image->va_ >> 32));
    tic.put(t::HEADER_VERSION, t::HEADER_VERSION_SELECT_BLOCKLINEAR);
    tic.put(t::WIDTH_MINUS_ONE, image->extent_.width - 1);
    tic.put(t::TEXTURE_TYPE, t::TEXTURE_TYPE_TWO_D_NO_MIPMAP);
    tic.put(t::BORDER_SIZE, t::BORDER_SIZE_BORDER_SAMPLER_COLOR);
    tic.put(t::HEIGHT_MINUS_ONE, image->extent_.height - 1);
    tic.put(t::NORMALIZED_COORDS, 1);
  }
  // The sampler (TSC): address modes, filters (no mip levels to filter between), anisotropy, the border colour as binary32.
  Descriptor tsc;
  {
    namespace t = descriptors::tsc;
    const auto address = [](graphics::AddressMode m) {
      switch (m) {
        case graphics::AddressMode::Repeat: return t::ADDRESS_U_WRAP;
        case graphics::AddressMode::ClampToEdge: return t::ADDRESS_U_CLAMP_TO_EDGE;
        case graphics::AddressMode::MirrorRepeat: return t::ADDRESS_U_MIRROR;
        case graphics::AddressMode::ClampToBorder: return t::ADDRESS_U_BORDER;
        case graphics::AddressMode::MirrorOnce: return t::ADDRESS_U_MIRROR_ONCE_CLAMP_TO_EDGE;
      }
      return t::ADDRESS_U_WRAP;
    };
    tsc.put(t::ADDRESS_U, address(sd.address_u));
    tsc.put(t::ADDRESS_V, address(sd.address_v));
    tsc.put(t::ADDRESS_P, t::ADDRESS_P_CLAMP_TO_EDGE);
    constexpr uint32_t kAniso[17] = {0, 0, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 7, 7};   // 1, 2, 4, 6, 8, 10, 12, 16 to 1 (rounded down)
    const bool aniso = sd.max_anisotropy > 1;
    tsc.put(t::MAX_ANISOTROPY, kAniso[sd.max_anisotropy]);
    const graphics::Filter mag = graphics::magnification_filter(sd);
    tsc.put(t::MAG_FILTER, mag == graphics::Filter::Linear ? t::MAG_FILTER_MAG_LINEAR : t::MAG_FILTER_MAG_POINT);
    tsc.put(t::MIN_FILTER, aniso ? t::MIN_FILTER_MIN_ANISO : sd.filter == graphics::Filter::Linear ? t::MIN_FILTER_MIN_LINEAR : t::MIN_FILTER_MIN_POINT);
    tsc.put(t::MIP_FILTER, t::MIP_FILTER_MIP_NONE);
    const graphics::Vec4 border = graphics::sampler_border_value(sd);
    tsc.put(t::BORDER_COLOR_R, bits(border.x));
    tsc.put(t::BORDER_COLOR_G, bits(border.y));
    tsc.put(t::BORDER_COLOR_B, bits(border.z));
    tsc.put(t::BORDER_COLOR_A, bits(border.w));
  }
  ByteView tic_slot, tsc_slot;
  if (!pools_.view().try_subview(uint64_t{index} * kGdDescriptorBytes, kGdDescriptorBytes, &tic_slot) ||
      !pools_.view().try_subview((uint64_t{kGdPoolEntries} + index) * kGdDescriptorBytes, kGdDescriptorBytes, &tsc_slot)) [[unlikely]]
    return fail(GdFailure::OutOfMemory);
  for (uint32_t i = 0; i < 8; ++i)
    for (uint32_t b = 0; b < 4; ++b) {
      tic_slot[4 * i + b] = static_cast<uint8_t>(tic.w[i] >> (8 * b));
      tsc_slot[4 * i + b] = static_cast<uint8_t>(tsc.w[i] >> (8 * b));
    }
  pools_.clean();
  // The handle of SAMP[unit]: the header index in bits 19:0, the sampler index in 31:20.
  const uint32_t handle = index | index << 20;
  constant_upload(kGdHandleCbOffset, kGdHandleCbBytes, 4 * unit, ArrayView<const uint32_t>(&handle, 1));
  s.textures[unit].image = image;
  s.textures[unit].sampler = sd;
  return true;
}

bool NvMaxwellGraphicsDevice::draw(PassState& s, const graphics::RecordedCommand& c, bool indexed) {
  const NvMaxwellGdPipeline* p = s.pipeline;
  if (!s.in_pass || !p) [[unlikely]] return fail(GdFailure::BadDraw);
  if (c.count == 0 || c.instance_count == 0) return true;
  for (uint32_t u = 0; u < p->texture_count_; ++u) {
    const NvMaxwellGdImage* t = s.textures[u].image;
    if (!t) [[unlikely]] return fail(GdFailure::TextureRefused);
    if (t == s.targets[0]) [[unlikely]] return fail(GdFailure::BadPass);   // a target is not also a texture of its pass
  }
  uint32_t op = m3::BEGIN::OP_TRIANGLES;
  switch (s.topology) {
    case graphics::PrimitiveTopology::TriangleList: op = m3::BEGIN::OP_TRIANGLES; break;
    case graphics::PrimitiveTopology::LineList: op = m3::BEGIN::OP_LINES; break;
    case graphics::PrimitiveTopology::PointList: op = m3::BEGIN::OP_POINTS; break;
    default: return fail(GdFailure::Unsupported);   // patches and adjacency need stages the device does not offer
  }
  uint32_t index_size = 0;
  if (indexed) {
    if (!s.index) [[unlikely]] return fail(GdFailure::BadDraw);
    index_size = s.index_type == graphics::IndexType::Uint16 ? 2 : 4;
    const uint64_t end = (uint64_t{c.first} + c.count) * index_size;
    if (s.index_offset > s.index->size_ || end > s.index->size_ - s.index_offset || (s.index_offset & (index_size - 1)) != 0) [[unlikely]]
      return fail(GdFailure::BadDraw);
  }
  if (!reserve(96)) [[unlikely]] return false;
  // The vertex streams the pipeline reads: address (per-instance streams start at the first instance's element) and limit.
  for (uint32_t slot = 0; slot < kGdVertexBuffers; ++slot) {
    if (!(p->slots_used_ >> slot & 1)) continue;
    const PassState::Vertex& v = s.vertex[slot];
    if (!v.buffer || v.offset >= v.buffer->size_) [[unlikely]] return fail(GdFailure::BadDraw);
    uint64_t start = v.buffer->va_ + v.offset;
    if (p->slot_instanced_ >> slot & 1) {
      const uint64_t skip = uint64_t{c.first_instance} * p->strides_[slot];
      if (skip >= v.buffer->size_ - v.offset) [[unlikely]] return fail(GdFailure::BadDraw);
      start += skip;
    }
    const uint64_t limit = v.buffer->va_ + v.buffer->size_ - 1;
    const uint32_t location[2] = {static_cast<uint32_t>(start >> 32), static_cast<uint32_t>(start)};
    methods(kSubc3d, m3::SET_VERTEX_STREAM_A_LOCATION_A::offset(slot), ArrayView<const uint32_t>(location, 2));
    const uint32_t lim[2] = {static_cast<uint32_t>(limit >> 32), static_cast<uint32_t>(limit)};
    methods(kSubc3d, m3::SET_VERTEX_STREAM_LIMIT_A_A::offset(slot), ArrayView<const uint32_t>(lim, 2));
  }
  // The driver constants a program may read (NvIsaConstantBuffers.hpp: base vertex, base instance), and the base vertex of an indexed draw.
  const uint32_t base[2] = {indexed ? static_cast<uint32_t>(c.vertex_offset) : c.first, c.first_instance};
  constant_upload(kGdDriverCbOffset, kGdDriverCbBytes, 0, ArrayView<const uint32_t>(base, 2));
  method(kSubc3d, m3::SET_GLOBAL_BASE_VERTEX_INDEX::kOffset, indexed ? static_cast<uint32_t>(c.vertex_offset) : 0);
  if (indexed) {
    const uint64_t address = s.index->va_ + s.index_offset;
    const uint64_t limit = s.index->va_ + s.index->size_ - 1;
    const uint32_t ib[5] = {static_cast<uint32_t>(address >> 32), static_cast<uint32_t>(address), static_cast<uint32_t>(limit >> 32), static_cast<uint32_t>(limit),
                            index_size == 2 ? m3::SET_INDEX_BUFFER_E::INDEX_SIZE_TWO_BYTES : m3::SET_INDEX_BUFFER_E::INDEX_SIZE_FOUR_BYTES};
    methods(kSubc3d, m3::SET_INDEX_BUFFER_A::kOffset, ArrayView<const uint32_t>(ib, 5));
  }
  for (uint32_t i = 0; i < c.instance_count; ++i) {
    if (!reserve(8)) [[unlikely]] return false;
    method(kSubc3d, m3::BEGIN::kOffset,
           m3::BEGIN::OP.put(op) | m3::BEGIN::INSTANCE_ID.put(i == 0 ? m3::BEGIN::INSTANCE_ID_FIRST : m3::BEGIN::INSTANCE_ID_SUBSEQUENT));
    if (indexed) {
      method(kSubc3d, m3::SET_INDEX_BUFFER_F::kOffset, c.first);
      method(kSubc3d, m3::DRAW_INDEX_BUFFER::kOffset, c.count);
    } else {
      const uint32_t array[2] = {c.first, c.count};
      methods(kSubc3d, m3::SET_VERTEX_ARRAY_START::kOffset, ArrayView<const uint32_t>(array, 2));
    }
    method(kSubc3d, m3::END::kOffset, 0);
  }
  return true;
}

bool NvMaxwellGraphicsDevice::submit(graphics::ICommandBuffer* commands) {
  failure_ = GdFailure::None;
  failure_line_ = 0;
  NvMaxwellGdCommands* recorder = nullptr;
  for (NvMaxwellGdCommands& c : recorders_)
    if (&c == commands) recorder = &c;
  if (!ready_ || !recorder || !recorder->end()) [[unlikely]] return fail(GdFailure::NotRecorded);
  if (!ensure_channels()) [[unlikely]] return false;
  stream_.clear();
  lost_ = false;
  // What the CPU wrote since the last stream (programs, descriptors, textures by the copy engine) is read fresh.
  method(kSubc3d, m3::INVALIDATE_SHADER_CACHES::kOffset,
         m3::INVALIDATE_SHADER_CACHES::INSTRUCTION.put(1) | m3::INVALIDATE_SHADER_CACHES::DATA.put(1) | m3::INVALIDATE_SHADER_CACHES::CONSTANT.put(1));
  method(kSubc3d, m3::INVALIDATE_TEXTURE_HEADER_CACHE_NO_WFI::kOffset, 0);
  method(kSubc3d, m3::INVALIDATE_SAMPLER_CACHE_NO_WFI::kOffset, 0);
  method(kSubc3d, m3::INVALIDATE_TEXTURE_DATA_CACHE_NO_WFI::kOffset, 0);
  PassState s;
  bool ok = true;
  for (const graphics::RecordedCommand c : recorder->commands()) {
    using T = graphics::RecordedCommandType;
    switch (c.type) {
      case T::BeginRenderPass: ok = begin_pass(s, c.pass); break;
      case T::EndRenderPass:
        ok = s.in_pass || fail(GdFailure::BadPass);
        s.in_pass = false;
        break;
      case T::BindPipeline: ok = bind_pipeline(s, c.pipeline); break;
      case T::BindVertexBuffer: {
        const NvMaxwellGdBuffer* b = nullptr;
        for (const NvMaxwellGdBuffer& q : buffers_)
          if (&q == c.buffer) b = &q;
        if (c.unit >= kGdVertexBuffers || (c.buffer && !b)) [[unlikely]] ok = fail(GdFailure::BadDraw);
        else s.vertex[c.unit] = {b, c.offset};
        break;
      }
      case T::BindIndexBuffer: {
        const NvMaxwellGdBuffer* b = nullptr;
        for (const NvMaxwellGdBuffer& q : buffers_)
          if (&q == c.buffer) b = &q;
        if (!b) [[unlikely]] ok = fail(GdFailure::BadDraw);
        s.index = b;
        s.index_offset = c.offset;
        s.index_type = c.index_type;
        break;
      }
      case T::PushConstants: {
        ConstByteView bytes;
        ok = recorder->constants().try_subview(c.constants_offset, c.constants_size, &bytes) ? push_constants(s, bytes) : fail(GdFailure::NotRecorded);
        break;
      }
      case T::BindTexture: ok = bind_texture(s, c); break;
      case T::SetViewport: ok = set_viewport(s, c.viewport); break;
      case T::SetScissor: ok = set_scissor(s, c.scissor); break;
      case T::SetViewportAt: ok = c.count == 1 && c.unit == 0 ? set_viewport(s, c.viewport) : fail(GdFailure::Unsupported); break;
      case T::SetScissorAt: ok = c.count == 1 && c.unit == 0 ? set_scissor(s, c.scissor) : fail(GdFailure::Unsupported); break;
      case T::SetTopology: s.topology = c.topology; break;
      case T::Draw: ok = draw(s, c, false); break;
      case T::DrawIndexed: ok = draw(s, c, true); break;
      default: ok = fail(GdFailure::Unsupported); break;   // compute, queries, resolves, copies, stream output, the optional raster state
    }
    if (!ok) break;
  }
  if (ok && s.in_pass) ok = fail(GdFailure::BadPass);
  if (lost_) [[unlikely]] ok = fail(GdFailure::OutOfMemory);
  if (!ok) {
    stream_.clear();
    lost_ = false;
    return false;
  }
  if (!flush_stream()) [[unlikely]] return false;
  ++submissions_;
  return true;
}

}  // namespace hardware::nv_maxwell

#endif  // NV_MAXWELL_GRAPHICS_DEVICE
