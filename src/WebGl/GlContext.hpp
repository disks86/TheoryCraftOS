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

// A software OpenGL ES 2.0 / 3.0 context, the machinery behind WebGLRenderingContext and WebGL2RenderingContext. It keeps the GL object tables and state
// machine, compiles shaders with the shader interpreter, and draws with the rasterizer; the default framebuffer is a pixel buffer that the browser copies
// into the <canvas> (present()). Calls take GL enums and numbers exactly as GL does; the script bindings (DomBindingsGl.cpp) decode JavaScript arguments.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "ObjectContainer/Dictionary.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/String.hpp"
#include "Utility/UniquePointer.hpp"
#include "WebGl/Accelerator.hpp"
#include "WebGl/Raster.hpp"
#include "WebGl/Shader.hpp"
#include "WebGl/TgsiTranslator.hpp"

namespace opengl { class GlApi; class FeedbackSink; }

namespace webgl {

// --- Formats and images ------------------------------------------------------------------------------------------------------------------------------------

enum class Store : uint8_t { U8x4, F32x4, I32x4, U32x4, Depth, DepthStencil };

struct FormatInfo {
  uint32_t internal;
  Store store;
  uint32_t base;      // RED, RG, RGB, RGBA, LUMINANCE, ALPHA, LUMINANCE_ALPHA, DEPTH_COMPONENT, DEPTH_STENCIL
  bool srgb;
  bool color_renderable;
  bool filterable;
  bool is_float;      // float component type (for readback type)
  bool is_signed;     // snorm
};

const FormatInfo* find_format(uint32_t internal);
uint32_t texel_bytes(Store s);

// The time of the textures (GlContext::hw_texture's kept answers, Texture::hw_resolved): a number that goes up whenever something happened that may change
// which device texture a texture is sampled as, how, or what is in it - an image's device copy made, given back, drawn into for the first time or brought
// back; a draw on the CPU; and, from a caller that follows its commands (GlContext::set_texture_changes_followed), every command but the ones known to
// leave textures and samplers alone. One number for every context: more than a context needs, never less.
void hw_textures_changed();
uint64_t hw_textures_time();

// The 3D hardware's copy of an image (GlAccel.cpp): a device image (IAccelerator::create_image) that accelerated draws render into or sample. Either the copy is
// the image's pixels as they were at Image::version() `synced`, or it is `ahead`: the device drew into it since, and the CPU's pixels are older (GlContext::
// hw_sync_image brings them back before anything on the CPU uses them). A depth image's copy cannot be read back: what a device clear left in it is remembered
// (`cleared`) so the CPU can do the same clear.
struct AccelImage {
  AccelImage() = default;
  AccelImage(const AccelImage&) = delete;
  AccelImage& operator=(const AccelImage&) = delete;
  ~AccelImage() {
    hw_textures_changed();
    set_ahead(false);
    if (owner && handle) owner->destroy_texture(handle);
  }
  void set_ahead(bool now) {
    if (now == ahead) return;
    hw_textures_changed();
    ahead = now;
    if (ahead_count) *ahead_count += now ? 1 : -1;
  }
  IAccelerator* owner = nullptr;
  uint32_t handle = 0;
  AccelFormat format = AccelFormat::Rgba8;
  uint32_t w = 0, h = 0, levels = 1;
  // (a texture's sampled copy - GlContext::hw_sampled_texture -: its layers, kind and blocks)
  uint32_t layers = 1;
  AccelKind kind = AccelKind::Plain;
  AccelBlocks blocks = AccelBlocks::None;
  uint32_t samples = 1;          // (a device image: samples a pixel, as created by create_image_samples)
  uint64_t synced = 0;           // the Image::version() the copy holds (0: none - the copy is out of date unless ahead)
  bool ahead = false;            // (set_ahead: the share group counts the images that are ahead, GlObjects::hw_ahead)
  int32_t* ahead_count = nullptr;
  bool cleared = false;          // a depth copy: device clears (of the depth to cleared_value, of the stencil to stencil_cleared) are all that happened to it since it was last in step with the CPU's
  float cleared_value = 1;
  bool depth_cleared = false;
  int32_t stencil_cleared = -1;   // (-1: the stencil was not cleared)
  // A depth copy the CPU wanted while it was ahead with more than a clear in it: the CPU went on with its older depth (at this version), the device keeps its own
  // unless the CPU writes the image after that (0: no such time).
  uint64_t cpu_seen = 0;
};

struct CompressedFormat;   // (GlCompressed.hpp)

// What the images of a share group hold (their pixels and compressed blocks, as stored) and how many of them are lazy (Image::lazy). GlObjects owns it; each
// image's share follows it (ImageShare).
struct ImageBudget {
  uint64_t bytes = 0;
  int32_t lazy = 0;
};
// An image's part of an ImageBudget: moves with the image and gives its bytes back when it goes.
class ImageShare {
 public:
  ImageShare() = default;
  ImageShare(const ImageShare&) = delete;
  ImageShare& operator=(const ImageShare&) = delete;
  ImageShare(ImageShare&& o) : budget_(o.budget_), bytes_(o.bytes_), lazy_(o.lazy_) { o.budget_ = nullptr, o.bytes_ = 0, o.lazy_ = false; }
  ImageShare& operator=(ImageShare&& o) {
    if (this != &o) {
      set(0, false);
      budget_ = o.budget_, bytes_ = o.bytes_, lazy_ = o.lazy_;
      o.budget_ = nullptr, o.bytes_ = 0, o.lazy_ = false;
    }
    return *this;
  }
  ~ImageShare() { set(0, false); }
  void attach(ImageBudget* budget) {
    const uint64_t n = bytes_;
    const bool l = lazy_;
    set(0, false);
    budget_ = budget;
    set(n, l);
  }
  void set(uint64_t bytes, bool lazy) {
    if (budget_) {
      budget_->bytes = budget_->bytes - bytes_ + bytes;
      budget_->lazy += (lazy ? 1 : 0) - (lazy_ ? 1 : 0);
    }
    bytes_ = bytes;
    lazy_ = lazy;
  }
  bool lazy() const { return lazy_; }
  uint64_t bytes() const { return bytes_; }

 private:
  ImageBudget* budget_ = nullptr;
  uint64_t bytes_ = 0;
  bool lazy_ = false;
};

struct Image {
  explicit Image(allocators::IAllocator& a) : px(a), blocks(a) {}
  uint32_t w = 0, h = 0, d = 1;   // (for a multisampled image these are the stored samples: ss x ss of them per pixel)
  uint32_t compressed = 0;        // the compressed format it was uploaded in (it is stored decoded), or 0
  uint32_t ss = 1;                // 2 for a 4-sample image, which is kept as a 2x supersampled image and averaged when resolved
  uint32_t samples = 1;           // samples a pixel: 1, or 4 (the 2 x 2 grid of `ss`)
  uint32_t requested_internal = 0;   // desktop GL: the internal format as the program gave it (reads back through glGetTexLevelParameter)
  const FormatInfo* info = nullptr;
  ByteBuffer px;
  bool defined() const { return info != nullptr && w > 0 && h > 0; }
  // (every write of the pixels goes through texel(), write_texel() or allocate(), or calls touched(): the version then changes)
  uint8_t* texel(uint32_t x, uint32_t y, uint32_t z) {
    changed_ = true;
    return px.writable_view().data() + ((uint64_t{z} * h + y) * w + x) * texel_bytes(info->store);
  }
  void touched() { changed_ = true; }
  // A number that is new whenever the pixels changed since it was last asked for (never 0, never one another image had).
  uint64_t version();
  UniquePointer<AccelImage> hw;   // the 3D hardware's copy (GlAccel.cpp), or none
  const uint8_t* texel(uint32_t x, uint32_t y, uint32_t z) const { return px.view().data() + ((uint64_t{z} * h + y) * w + x) * texel_bytes(info->store); }
  bool allocate(const FormatInfo* fi, uint32_t width, uint32_t height, uint32_t depth);
  bool allocate_ms(const FormatInfo* fi, uint32_t width, uint32_t height, uint32_t depth, uint32_t sample_count);

  // A block-compressed image (`compressed` names its format) keeps the blocks it came in: `blocks` (rows of blocks top to bottom - GL's order, the first row of
  // texels first - slice after slice), in `codec`'s format. They are the image while it is lazy (px not decoded: a CPU use decodes first, through
  // GlContext::hw_sync_image; the device takes the blocks as they are), and still are after decode() while the pixels have not changed since (blocks_current).
  ByteBuffer blocks;
  const CompressedFormat* codec = nullptr;
  bool lazy() const { return share_.lazy(); }
  // Stores `data` as the image's blocks: a lazy image of `fi` (the decoded format) w x h x d. False if memory ran out (the image is then undefined).
  bool set_blocks(const FormatInfo* fi, const CompressedFormat* cf, uint32_t width, uint32_t height, uint32_t depth, ConstByteView data);
  // Replaces the blocks of a w x h x d box at (x, y, z) (block-aligned; `data` its blocks): the image is lazy afterwards (its decoded pixels, if any, go). False
  // if the box is not inside the blocks.
  bool replace_blocks(uint32_t x, uint32_t y, uint32_t z, uint32_t width, uint32_t height, uint32_t depth, ConstByteView data);
  // Decodes the blocks into px (a lazy image): false if memory ran out or the blocks are damaged, the image then keeps its blocks and stays lazy.
  bool decode();
  // Whether the blocks are still what the image holds (it is lazy, or decoded and not written since).
  bool blocks_current();
  // GlContext::hw_blocks_of's reading of RGB DXT1 blocks (whether any texel is one the device would show transparent), at the version() it was made for:
  // every block is read for it, once and not at every draw.
  uint64_t hw_bc1_version = 0;
  bool hw_bc1_opaque = false;
  // The share group's count of image bytes this image's px and blocks are in (set where the image is made; see ImageBudget).
  void set_budget(ImageBudget* budget) { share_.attach(budget); }
  uint64_t stored_bytes() const { return share_.bytes(); }
  // No storage: an undefined image (a 0 x 0 upload, a storage that failed).
  void release();

 private:
  void account(bool lazy) { share_.set(px.size() + blocks.size(), lazy); }
  uint64_t version_ = 0;
  uint64_t blocks_version_ = 0;   // (the version the pixels had when decoded from the blocks: 0, none)
  bool changed_ = true;
  ImageShare share_;
};

struct Color4 {
  float f[4] = {0, 0, 0, 0};
};

void read_texel(const Image& img, uint32_t x, uint32_t y, uint32_t z, uint32_t out[4]);   // raw 32-bit lanes (floats for float stores)
void write_texel(Image& img, uint32_t x, uint32_t y, uint32_t z, const uint32_t v[4]);

constexpr uint32_t kMaxLevels = 14;
constexpr uint32_t kMaxTextureSize = 4096;
constexpr uint32_t kMaxAttribs = 16;          // what a program may use by number (GL_MAX_VERTEX_ATTRIBS)
constexpr uint32_t kMaxAttribSlots = 32;      // what a vertex array holds: past kMaxAttribs are the fixed-function arrays of desktop GL (glNormalPointer ...)
constexpr uint32_t kMaxTextureUnits = 16;
constexpr uint32_t kMaxDrawBuffers = 8;
constexpr uint32_t kMaxUniformBindings = 24;
constexpr uint64_t kMaxTotalBytes = 512ull << 20;
constexpr uint32_t kMaxStorageBindings = 16, kMaxAtomicBindings = 8;

// Where a sampler finds the images of a texture: get(ctx, face, level), the kind of texture (a GL target: 0x0DE1, 0x8513 cube, 0x806F 3D, 0x8C1A 2D array) and the
// level range. A cube whose six faces are the layers of one image (WebGPU) sets faces_in_layers.
struct SampleSource {
  const Image* (*get)(const void* ctx, uint32_t face, int32_t level) = nullptr;
  const void* ctx = nullptr;
  uint32_t target = 0x0DE1;
  int32_t base_level = 0, max_level = 1000;
  bool faces_in_layers = false;
  uint32_t layer_offset = 0;   // the first layer of a view of a layered image
};

// --- Objects ---------------------------------------------------------------------------------------------------------------------------------------------

// A new number for a buffer's contents (Buffer::stamp): never given twice, in any context.
uint64_t next_buffer_stamp();

struct Buffer {
  explicit Buffer(allocators::IAllocator& a) : store_(a), stamp(next_buffer_stamp()) {}
  ~Buffer() { release_hw(); }
  Buffer(const Buffer&) = delete;
  Buffer& operator=(const Buffer&) = delete;
  // The bytes to read. Every change of them goes through writable(), which gives the contents a new stamp: two reads under one stamp saw the same bytes (what the
  // kept vertex data of a draw is known by, GlContext::HwVertexEntry). A view from writable() is written at once, not kept past the call that asked for it.
  const ByteBuffer& data = store_;
  ByteBuffer& writable() {
    stamp = next_buffer_stamp();
    return store_;
  }
  uint64_t stamp;
  // The device allocation of the buffer (GlContext::hw_buffer), when the accelerator keeps one.
  IAccelerator* hw_owner = nullptr;
  uint32_t hw_handle = 0, hw_flags = 0;
  uint64_t hw_stamp = 0, hw_size = 0;
  void release_hw() {
    if (hw_owner && hw_handle) hw_owner->destroy_buffer(hw_handle);
    hw_owner = nullptr;
    hw_handle = hw_flags = 0;
    hw_stamp = hw_size = 0;
  }

 private:
  ByteBuffer store_;

 public:
  uint32_t usage = 0x88E4;
  bool ever_bound = false;
  bool immutable = false;      // glBufferStorage
  uint32_t storage_flags = 0;
};

struct Texture {
  explicit Texture(allocators::IAllocator& a) : images(a) {}
  uint32_t target = 0;   // 0: not bound yet
  List<UniquePointer<Image>> images;   // [face * kMaxLevels + level]
  uint32_t min_filter = 0x2702, mag_filter = 0x2601;
  uint32_t wrap_s = 0x2901, wrap_t = 0x2901, wrap_r = 0x2901;
  uint32_t compare_mode = 0, compare_func = 0x0203;
  int32_t base_level = 0, max_level = 1000;
  float min_lod = -1000, max_lod = 1000;
  bool immutable = false;
  uint32_t immutable_levels = 0;
  float border_color[4] = {0, 0, 0, 0};
  uint32_t buffer = 0;      // GL_TEXTURE_BUFFER: the buffer that holds its texels
  uint32_t buffer_format = 0;
  uint64_t buffer_offset = 0, buffer_size = 0;
  bool generate_mipmap_auto = false;      // GL_GENERATE_MIPMAP
  float lod_bias = 0;
  uint32_t depth_mode = 0x1909;           // GL_DEPTH_TEXTURE_MODE: GL_LUMINANCE
  uint32_t swizzle[4] = {0x1903, 0x1904, 0x1905, 0x1906};
  bool stencil_mode = false;              // GL_DEPTH_STENCIL_TEXTURE_MODE is GL_STENCIL_INDEX
  float anisotropy = 1;                   // GL_TEXTURE_MAX_ANISOTROPY
  // The 3D hardware's copy of its mipmap levels (sampled with a mipmapped filter, or a compressed or layered texture; GlAccel.cpp): which level each of its levels is,
  // at which Image::version() of each face and level ([face * kMaxLevels + level]).
  UniquePointer<AccelImage> hw_mips;
  int32_t hw_mip_base = 0;
  uint64_t hw_mip_versions[6 * kMaxLevels] = {};
  // ... and of a 3D, cube or array texture's base level (hw_layered_texture): the versions of its image (of each face of a cube)
  UniquePointer<AccelImage> hw_layers;
  uint8_t hw_layer_kind = 0;
  uint64_t hw_layer_versions[6] = {};
  // What GlContext::hw_texture answered for it, while nothing that could change the answer has happened (hw_textures_time): by the accelerator, how the
  // program's sampler reads it and the sampler object of the unit. Two, for a texture read two ways (a shadow map, compared and not).
  struct HwResolved {
    uint64_t time = 0;      // (0: none)
    const void* accelerator = nullptr;
    uint32_t sampler_object = 0;
    uint8_t dim = 0;
    bool shadow = false, fetch = false, with_params = false;
    uint32_t handle = 0;
    AccelSampler sampler;
    float params[16] = {};
  };
  HwResolved hw_resolved[2];
  uint8_t hw_resolved_next = 0;
};

struct SamplerObj {
  uint32_t min_filter = 0x2702, mag_filter = 0x2601, wrap_s = 0x2901, wrap_t = 0x2901, wrap_r = 0x2901, compare_mode = 0, compare_func = 0x0203;
  float min_lod = -1000, max_lod = 1000;
  float border[4] = {0, 0, 0, 0};
  float lod_bias = 0;
  float anisotropy = 1;      // GL_TEXTURE_MAX_ANISOTROPY (1 .. kMaxAnisotropy)
};
constexpr float kMaxAnisotropy = 16;

// Samples a texture. (GpuSampler.cpp; the WebGPU device uses it too; GlSamplerHost.cpp holds the GL context's sampler.)
void sample_images(const SampleSource& src, const SamplerObj& sampler, const shader::SampleRequest& rq, uint32_t out[4]);

struct Renderbuffer {
  explicit Renderbuffer(allocators::IAllocator& a) : image(a) {}
  Image image;
  uint32_t internal = 0x8058;
  uint32_t samples = 0;
};

struct Attachment {
  uint8_t kind = 0;   // 0 none, 1 texture, 2 renderbuffer
  uint32_t id = 0;
  uint32_t face_target = 0x0DE1;
  int32_t level = 0, layer = 0;
  bool layered = false;   // glFramebufferTexture of a 3D, array or cube texture: every layer, the geometry stage's gl_Layer picks one per primitive
};

struct Framebuffer {
  Attachment color[kMaxDrawBuffers];
  Attachment depth, stencil;
  uint32_t draw_buffers[kMaxDrawBuffers] = {0x8CE0, 0, 0, 0, 0, 0, 0, 0};
  uint32_t read_buffer = 0x8CE0;
};

struct ShaderObj {
  explicit ShaderObj(allocators::IAllocator& a) : source(a), log(a) {}
  uint32_t type = 0;
  String source, log;
  bool compiled = false;
  bool deleted = false;
  UniquePointer<shader::Module> module;
};

struct UniformLeaf {
  explicit UniformLeaf(allocators::IAllocator& a) : name(a) {}
  String name;               // as getActiveUniform reports it ("a", "b[0]", "s.x")
  uint32_t gl_type = 0;
  uint32_t size = 1;         // array length
  shader::Type type;         // the element type
  int32_t vs_slot = -1, fs_slot = -1;   // shared slots in each stage's storage
  int32_t extra_slot[3] = {-1, -1, -1};  // ... and in the geometry, tessellation control and evaluation stages' (ProgramObj::extra)
  uint32_t elem_slots = 1;
  uint32_t location = 0;     // of the first element
  bool in_block = false;
};

struct VaryingLink {
  uint32_t vs_slot, fs_slot, count;   // private slots
  bool flat;
  uint32_t var_offset;                // position in the interpolated varyings array
  bool clamp = false;                 // a compatibility colour (gl_FrontColor ...): clamped to [0, 1] per vertex while GL_CLAMP_VERTEX_COLOR is on
};
// A vertex's value of a varying as the rasterizer takes it (NaN clamps to 0).
inline float clamp_varying(const VaryingLink& l, bool clamping, float v) {
  if (!l.clamp || !clamping) return v;
  return v >= 1.0f ? 1.0f : (v > 0.0f ? v : 0.0f);
}

struct AttribInfo {
  explicit AttribInfo(allocators::IAllocator& a) : name(a) {}
  String name;
  uint32_t gl_type = 0;
  uint32_t size = 1;
  int32_t location = -1;
  uint32_t slot = 0;
  shader::Type type;
};

// How one stage's outputs become the next one's inputs, between the vertex, tessellation and geometry stages (GlStages.cpp, host tests' reference). Per vertex, an output of a stage that runs once per
// vertex (vertex, evaluation) goes to element i of the next stage's input array for the primitive's vertex i; the control stage's per-vertex arrays go element by element; per-patch
// values once.
struct StageCopy {
  uint32_t src = 0, dst = 0;            // slots of the first element (src: in the producer's record, or its shared region for the control stage)
  uint32_t count = 0;                   // slots per element
  uint32_t src_stride = 0, dst_stride = 0;
  uint32_t elements = 1;                // control -> evaluation, per vertex: how many elements
  bool per_vertex = false;              // dst is a per-vertex array (index by the vertex)
};

// A geometry or tessellation stage of a program: its module, the shared storage (uniforms; for the control stage the patch's outputs too), the machines, and what feeds it.
struct ExtraStage {
  explicit ExtraStage(allocators::IAllocator& a) : shared(a), machines(a), inputs(a), record(a), initial(a), output_slots(a) {}
  UniquePointer<shader::Module> module;
  List<uint32_t> shared;
  List<UniquePointer<shader::Machine>> machines;   // one; the control stage one per output vertex (they run side by side to each barrier())
  List<StageCopy> inputs;                          // from the stage before
  List<StageCopy> record;                          // a stage that runs per vertex (evaluation): its outputs the next stage reads, gathered (src: its private slot, dst: record slot)
  uint32_t record_slots = 0;
  List<uint32_t> initial;                          // the private region as its initializers leave it
  struct Range { uint32_t slot, count; };
  List<Range> output_slots;                        // control stage: its outputs in the shared region, cleared for each patch
};
enum : uint32_t { kStageGeometry = 0, kStageTessControl = 1, kStageTessEval = 2 };

// What transform feedback captures of each vertex (ProgramObj::tf_plan): `count` slots from `src` of the last pre-raster stage's private region, written at byte `offset`
// of the vertex's ProgramObj::tf_stride[binding] bytes in binding `binding`, for the vertices of stream `stream`. (The bytes no piece covers, gl_SkipComponentsN or the
// gaps between xfb_offsets, are left as they are.)
struct TfPiece {
  uint32_t src = 0, count = 0, binding = 0, offset = 0, stream = 0;
};
constexpr uint32_t kMaxTfComponents = 128;      // per vertex, every binding together (GL_MAX_TRANSFORM_FEEDBACK_INTERLEAVED_COMPONENTS)
constexpr uint32_t kMaxTfSeparateComponents = 64;

struct ProgramObj {
  explicit ProgramObj(allocators::IAllocator& a)
      : log(a), shaders(a), uniforms(a), attribs(a), links(a), vs_shared(a), fs_shared(a), bound_attribs(a), bound_outputs(a), block_bindings(a), tf_varyings(a), tf_plan(a), tf_resources(a), outputs(a), locs(a), vs_record(a), hw_const_runs(a), hw_constants(a) {}
  String log;
  // The attached shaders, in the order attached. WebGL allows one per stage; desktop GL any number, linked together (shader::parse_glsl_units).
  struct Attached { uint32_t id; uint32_t type; };
  List<Attached> shaders;
  bool has_stage(uint32_t type) const { for (const Attached& s : shaders) if (s.type == type) return true; return false; }
  uint32_t first_of(uint32_t type) const { for (const Attached& s : shaders) if (s.type == type) return s.id; return 0; }
  bool has_shader(uint32_t id) const { for (const Attached& s : shaders) if (s.id == id) return true; return false; }
  bool linked = false, deleted = false;
  UniquePointer<shader::Module> vsm, fsm;
  List<UniquePointer<UniformLeaf>> uniforms;
  List<UniquePointer<AttribInfo>> attribs;
  List<VaryingLink> links;
  List<uint32_t> vs_shared, fs_shared;
  struct Bound { String name; int32_t loc; int32_t index; explicit Bound(allocators::IAllocator& a) : name(a), loc(0), index(0) {} };
  List<UniquePointer<Bound>> bound_attribs;
  List<UniquePointer<Bound>> bound_outputs;      // glBindFragDataLocation: fragment outputs by name, used at the next link
  List<int32_t> block_bindings;        // per block of vs/fs (by index in the merged list)
  List<UniquePointer<String>> tf_varyings;
  uint32_t tf_mode = 0x8C8C;
  // The linked capture (link_transform_feedback): the pieces, the slots of a vertex's record (the pieces one after another), each binding's bytes per vertex, the
  // primitive the last stage puts out (0 points, 1 lines, 4 triangles), and of each varying its type and number of elements (glGetTransformFeedbackVarying).
  List<TfPiece> tf_plan;
  uint32_t tf_record_slots = 0;
  uint32_t tf_stride[4] = {0, 0, 0, 0};
  uint32_t tf_primitive = 4;
  // The GL_TRANSFORM_FEEDBACK_VARYING resources: the glTransformFeedbackVaryings names (gl_NextBuffer and gl_SkipComponentsN too, with type GL_NONE) or, when the shader
  // has xfb layouts, the outputs they capture. binding is the buffer binding (-1 for gl_NextBuffer), offset the byte offset in its vertex (-1 for gl_NextBuffer).
  struct TfResource {
    explicit TfResource(allocators::IAllocator& a) : name(a) {}
    String name;
    uint32_t gl_type = 0, size = 0;
    int32_t offset = -1, binding = -1;
  };
  List<UniquePointer<TfResource>> tf_resources;
  uint32_t nvar = 0;
  struct Output { int32_t location; uint32_t slot; shader::Type type; uint8_t index; };
  List<Output> outputs;                // fragment outputs
  bool frag_writes_all = false;       // gl_FragColor broadcasts to every draw buffer (legacy)
  bool validate_ok = true;
  uint32_t loc_count = 0;
  struct Loc { uint32_t leaf, element; };
  List<Loc> locs;
  UniquePointer<shader::Machine> vmach, fmach;   // made when first drawn with
  // The geometry, tessellation control and evaluation stages (kStage*), when the program has them; and the vertex stage's outputs the first of them reads, gathered per vertex.
  UniquePointer<ExtraStage> extra[3];
  List<StageCopy> vs_record;
  uint32_t vs_record_slots = 0;
  // Clip distances: what the last pre-raster stage writes (gl_ClipDistance, or a compatibility gl_ClipVertex the planes are applied to), as varyings clip_varying ... + 7.
  int32_t clip_varying = -1;
  int32_t clip_distance_slot = -1, clip_vertex_slot = -1;      // in the last stage's private region
  uint32_t clip_count = 0;
  // A vertex's clip distances into its varyings (from the last stage's private region).
  void fill_clip_distances(const uint32_t* privates, uint32_t private_slots, const float planes[8][4], float* varyings) const {
    if (clip_varying < 0) return;
    for (uint32_t i = 0; i < 8; ++i) {
      float d = 0;
      if (clip_distance_slot >= 0 && i < clip_count && static_cast<uint32_t>(clip_distance_slot) + i < private_slots) {
        d = __builtin_bit_cast(float, privates[static_cast<uint32_t>(clip_distance_slot) + i]);
      } else if (clip_vertex_slot >= 0 && static_cast<uint32_t>(clip_vertex_slot) + 4 <= private_slots) {
        for (uint32_t k = 0; k < 4; ++k) d += planes[i][k] * __builtin_bit_cast(float, privates[static_cast<uint32_t>(clip_vertex_slot) + k]);
      }
      varyings[static_cast<uint32_t>(clip_varying) + i] = d;
    }
  }
  // Two-sided colour (compatibility): the back colours the last stage writes (tcos_BackColor, tcos_BackSecondaryColor), carried as varyings `back` ... past nvar (not
  // interpolated), and the front ones' varyings `front` the fragment stage reads, which they replace in a back-facing triangle's vertices.
  struct BackColor { uint32_t src, front, back; bool clamp; };
  BackColor back_colors[2] = {};
  uint32_t back_count = 0;
  void fill_back_colors(const uint32_t* privates, uint32_t private_slots, bool clamping, float* varyings) const {
    for (uint32_t i = 0; i < back_count && i < 2; ++i)
      for (uint32_t k = 0; k < 4; ++k) {
        const uint32_t s = back_colors[i].src + k;
        float v = s < private_slots ? __builtin_bit_cast(float, privates[s]) : 0.0f;
        if (clamping && back_colors[i].clamp) v = v >= 1.0f ? 1.0f : (v > 0.0f ? v : 0.0f);
        varyings[back_colors[i].back + k] = v;
      }
  }
  // A vertex of a back-facing triangle: its back colours in place of the front ones.
  void use_back_colors(float* varyings) const {
    for (uint32_t i = 0; i < back_count && i < 2; ++i)
      for (uint32_t k = 0; k < 4; ++k) varyings[back_colors[i].front + k] = varyings[back_colors[i].back + k];
  }
  bool has_extra() const { return extra[0] || extra[1] || extra[2]; }
  // The stages by number: 0 vertex, 1 fragment, 2 + kStage* the others (null when absent).
  const shader::Module* stage_module(int s) const { return s == 0 ? vsm.get() : (s == 1 ? fsm.get() : (extra[s - 2] ? extra[s - 2]->module.get() : nullptr)); }
  uint32_t* stage_shared(int s) { return s == 0 ? vs_shared.view().data() : (s == 1 ? fs_shared.view().data() : (extra[s - 2] ? extra[s - 2]->shared.view().data() : nullptr)); }
  // The uniform blocks, one per name across the stages, numbered in stage order: f(index, stage module, block) for each, until it returns false.
  template <class F>
  void for_each_block(F&& f) const {
    uint32_t idx = 0;
    for (int s = 0; s < 5; ++s) {
      const shader::Module* m = stage_module(s);
      if (!m) continue;
      for (uint64_t b = 0; b < m->blocks.count(); ++b) {
        bool seen = false;
        for (int t = 0; t < s && !seen; ++t) {
          const shader::Module* o = stage_module(t);
          if (o) for (uint64_t k = 0; k < o->blocks.count(); ++k) seen = seen || o->blocks[k]->name.view().equals(m->blocks[b]->name.view());
        }
        if (seen) continue;
        if (!f(idx, *m, b)) return;
        ++idx;
      }
    }
  }
  // The stage whose vertices are rasterized: geometry, else evaluation, else vertex.
  const shader::Module& last_module() const { return extra[kStageGeometry] ? *extra[kStageGeometry]->module : (extra[kStageTessEval] ? *extra[kStageTessEval]->module : *vsm); }
  // Hardware acceleration (GlAccel.cpp): the TGSI translation and the accelerator's compiled program, made when the program is first drawn with.
  UniquePointer<TgsiProgram> tgsi;
  IAccelerator* accel = nullptr;
  uint32_t accel_program = 0;
  bool accel_tried = false;
  const char* accel_why = nullptr;   // why the shaders cannot run on the accelerator (a static string), when they cannot
  uint32_t accel_patch_vertices = 0; // with tessellation: the GL_PATCH_VERTICES the translation was made for (another one translates again)
  bool accel_clip = false;           // the translation puts out clip distances (made again with them when clip planes are first enabled for the program)
  bool accel_alpha = false;          // the translation was made with the alpha test on
  uint32_t accel_alpha_func = 0x0207;
  int32_t accel_alpha_row = -1;
  bool accel_stipple = false;        // the translation was made with the polygon stipple on
  bool accel_two_side = false;       // the translation was made with two-sided colour on
  bool accel_clamp_vertex = true;    // the translation was made with compatibility colours clamped (GL_CLAMP_VERTEX_COLOR)
  uint32_t accel_prim_id_divisor = 1; // the translation of fragment gl_PrimitiveID was made with this DesktopState::primitive_id_divisor
  // The CONST rows of a device draw (GlContext::hw_draw_inner), kept from draw to draw: the same lanes are written each time, the others stay zero. Most of a
  // program's constants are floats taken as they are from a stage's uniform words, in rows and words that follow each other (a matrix, an array, the uniforms
  // in the order they were declared): each such stretch is one copy (`single` < 0: `words` words from `slot` of the stage's words to byte `at` of the rows).
  // The others are written one at a time (`single`: which of TgsiProgram::constants). In the order of the constants, as they were written before.
  struct HwConstRun {
    uint8_t stage = 0;
    uint32_t slot = 0, at = 0, words = 0;
    int32_t single = -1;
  };
  List<HwConstRun> hw_const_runs;
  ByteBuffer hw_constants;
  bool hw_const_planned = false;      // (for `tgsi`: made at the first draw with it)
  ~ProgramObj() { release_accel(); }
  void release_accel() {
    if (accel && accel_program) accel->destroy_program(accel_program);
    accel = nullptr;
    accel_program = 0;
    accel_tried = false;
    accel_patch_vertices = 0;
    accel_clip = false;
    accel_alpha = false;
    accel_alpha_func = 0x0207;
    accel_alpha_row = -1;
    accel_stipple = false;
    accel_two_side = false;
    accel_clamp_vertex = true;
    accel_prim_id_divisor = 1;
    tgsi.reset();
  }
};

struct VertexAttrib {
  bool enabled = false;
  uint32_t buffer = 0;
  uint32_t size = 4, type = 0x1406;
  bool normalized = false, integer = false;
  uint32_t stride = 0;
  uint64_t offset = 0;
  uint32_t divisor = 0;
  float cur_f[4] = {0, 0, 0, 1};
  int32_t cur_i[4] = {0, 0, 0, 1};
  bool cur_is_int = false;
  uint64_t client = 0;     // desktop GL: the address in the program of an array that is not in a buffer (`buffer` is then where the draw copied it)
  bool from_client = false;
  bool bgra = false;       // size GL_BGRA: the first and third components swap
};

struct Vao {
  VertexAttrib attribs[kMaxAttribSlots];
  uint32_t element_buffer = 0;
};

struct QueryObj {
  uint32_t target = 0;
  uint64_t result = 0;     // (the CPU's samples, or the result of a query that did not run on the device)
  uint64_t start = 0;      // timestamp of GL_TIME_ELAPSED's begin, in nanoseconds
  bool active = false, ended = false;
  uint32_t fence = 0;      // the dxgk sync object (IAccelerator::create_fence) the query's context signals when the query ends
  IAccelerator* fence_owner = nullptr;
  uint32_t accel_query = 0;      // the device's occlusion query (IAccelerator::begin_query), when it runs there
  IAccelerator* accel_query_owner = nullptr;
  bool deleted = false;          // deleted while active or used for conditional rendering: freed when neither
};

struct TransformFeedbackObj {
  uint32_t buffers[4] = {0, 0, 0, 0};
  uint64_t offsets[4] = {0, 0, 0, 0};
  uint64_t sizes[4] = {0, 0, 0, 0};
  uint64_t positions[4] = {0, 0, 0, 0};   // (while not bound: the bytes captured into each binding so far)
  bool active = false, paused = false;
  uint32_t primitive = 4;                  // glBeginTransformFeedback's mode
  uint64_t vertices[4] = {0, 0, 0, 0};     // captured on each stream since the last begin (glDrawTransformFeedbackStream draws them)
};

struct TextureUnit {
  uint32_t tex2d = 0, cube = 0, tex3d = 0, array = 0;
  uint32_t tex1d = 0, rect = 0, array1d = 0, cube_array = 0, buffer = 0, ms2d = 0, ms2d_array = 0;   // (targets desktop GL adds)
  uint32_t sampler = 0;
};

struct BufferBinding {
  uint32_t buffer = 0;
  uint64_t offset = 0, size = 0;
};

// The objects contexts of a share group have in common (wglShareLists, the share argument of wglCreateContextAttribsARB). Vertex arrays, framebuffers, queries and transform
// feedback objects stay per context, as GL says.
struct GlObjects {
  explicit GlObjects(allocators::IAllocator& a) : buffers(a), textures(a), rbos(a), shaders(a), programs(a), samplers(a) {}
  // the images of these textures and renderbuffers whose 3D hardware copy is newer than their pixels (AccelImage::ahead; first: it outlives them)
  int32_t hw_ahead = 0;
  // what their images and the buffers hold, and how many images are lazy (Image::lazy; first too: it outlives them)
  ImageBudget budget;
  List<UniquePointer<Buffer>> buffers;
  List<UniquePointer<Texture>> textures;
  List<UniquePointer<Renderbuffer>> rbos;
  List<UniquePointer<ShaderObj>> shaders;
  List<UniquePointer<ProgramObj>> programs;
  List<UniquePointer<SamplerObj>> samplers;
};

// What desktop OpenGL adds to the per-fragment and primitive stages (src/OpenGl sets it; WebGL leaves it at the defaults, for which every test below is a single branch not taken).
struct DesktopState {
  bool active = false;                 // this is a desktop context: primitive restart is optional, more draw modes
  bool primitive_restart = false;
  bool primitive_restart_fixed = false;
  uint32_t restart_index = 0;
  int32_t base_vertex = 0;
  uint32_t base_instance = 0;
  // glPatchParameteri / glPatchParameterfv: the vertices of a patch, and the levels the evaluation stage uses without a control stage.
  uint32_t patch_vertices = 3;
  float patch_outer[4] = {1, 1, 1, 1}, patch_inner[2] = {1, 1};
  uint32_t polygon_mode_front = 0x1B02, polygon_mode_back = 0x1B02;   // GL_FILL
  int32_t edge_flag_attrib = -1;       // the attribute holding the edge flag (only read when a polygon mode is not GL_FILL)
  bool offset_line = false, offset_point = false;
  bool flat_shade = false;             // glShadeModel(GL_FLAT): the colours of the varying range below are flat
  uint32_t flat_first = 0, flat_count = 0;
  bool first_vertex_convention = false;
  bool alpha_test = false;
  uint32_t alpha_func = 0x0207;
  float alpha_ref = 0;
  bool logic_op = false;
  uint32_t logic_mode = 0x1503;        // GL_COPY
  bool line_stipple = false;
  uint32_t stipple_factor = 1;
  uint16_t stipple_pattern = 0xFFFF;
  bool polygon_stipple = false;
  uint32_t polygon_pattern[32] = {};
  bool depth_clamp = false;
  bool multisample = true;
  bool point_sprite = false;
  bool point_size_from_program = false;
  float point_size = 1;
  float point_min = 0, point_max = 64;
  float point_atten[3] = {1, 0, 0};
  uint32_t point_origin = 0x8CA2;      // GL_POINT_SPRITE_COORD_ORIGIN: GL_UPPER_LEFT or GL_LOWER_LEFT (0x8CA1)
  bool draw_front_and_back = false;    // the default framebuffer: GL_FRONT_AND_BACK
  Image* front_also = nullptr;         // where the second copy goes
  uint32_t clip_mask = 0;              // glEnable(GL_CLIP_PLANEi) / GL_CLIP_DISTANCEi
  int32_t clip_varying = -1;           // the first of the program's clip distances among the varyings (one scalar per set bit, lowest first)
  bool clip_indexed = false;           // a program's: the distance of plane i is varying clip_varying + i (not packed by set bit)
  float clip_planes[8][4] = {};        // the planes in eye space (glClipPlane), for a program's gl_ClipVertex
  bool two_side_color = false;         // a program's back colours (ProgramObj::back_colors) replace the front ones of back-facing triangles
  bool clamp_vertex_color = true;      // glClampColor(GL_CLAMP_VERTEX_COLOR): the colours a program's last pre-raster stage writes are clamped (VaryingLink::clamp)
  uint8_t color_mask[kMaxDrawBuffers] = {15, 15, 15, 15, 15, 15, 15, 15};
  bool per_buffer_masks = false;
  // one blend state per draw buffer (glBlendFunci, glEnablei(GL_BLEND, i)) when per_buffer_blend is set
  bool per_buffer_blend = false;
  struct BufferBlend { bool enabled = false; uint32_t eq_rgb = 0x8006, eq_a = 0x8006, sr = 1, dr = 0, sa = 1, da = 0; } blend[kMaxDrawBuffers];
  // Where the vertices go instead of the rasterizer: feedback and selection modes (glRenderMode).
  gpu::IPrimitiveSink* primitive_sink = nullptr;
  uint32_t primitive_id_divisor = 1;   // gl_PrimitiveID without a geometry stage counts this many of the engine's primitives as one (quads: 2; polygons: 0, all one)
  ConstByteView triangle_edges;        // polygons cut into triangles: one byte per triangle, bits 0..2 say which edges are real ones
  uint32_t ff_1d_mask = 0, ff_rect_mask = 0;   // texture units whose sampler2D reaches the unit's 1D (rectangle) texture: fixed-function programs
};

// The bytes of one texel of a buffer texture internal format (0: not one a buffer texture takes).
uint32_t buffer_texel_bytes(uint32_t internal_format);

// --- The context ---------------------------------------------------------------------------------------------------------------------------------------

class GlContext final : public shader::ITextureHost {
 public:
  struct Attributes {
    bool alpha = true, depth = true, stencil = false, antialias = true, premultiplied = true, preserve = false;
  };

  // `shared`: the objects to use, which outlive this context (null: its own).
  GlContext(allocators::IAllocator& a, bool es3, uint32_t width, uint32_t height, const Attributes& attrs, GlObjects* shared = nullptr);
  ~GlContext();
  GlContext(const GlContext&) = delete;
  // True while the default framebuffer is drawn by the 3D hardware (for tests and the browser's status).
  bool hardware_drawing() const { return hw_valid_ && hw_target_ != 0; }
  // How the draws of the default framebuffer went: on the 3D hardware or on the CPU, and why the last one the hardware did not take was refused (a static string).
  struct HardwareStats {
    uint64_t gpu_draws = 0, cpu_draws = 0;
    uint64_t vertex_sends = 0;       // (device draws whose vertex data was sent to the device with the draw: the others drew from the device's copy)
    uint64_t vertex_dynamic = 0;     // (draws laid out without being looked for or kept: their vertices are new each time)
    uint64_t vertex_hashes = 0;      // (draws whose index and vertex bytes were read to know them: a buffer written since the draw before)
    uint64_t gpu_clears = 0;   // clears of framebuffer objects done on the device (the default framebuffer's are not counted)
    // device draws whose vertex data was laid out for them, and those that took the data an earlier draw of the same vertices left (hw_vertex_cache_)
    uint64_t vertex_layouts = 0, vertex_reuses = 0;
    const char* last_refusal = nullptr;
    // the reasons draws went to the CPU, and how many each (the first kReasons distinct ones)
    static constexpr uint32_t kReasons = 16;
    struct Reason { const char* why = nullptr; uint64_t count = 0; } reasons[kReasons];
    void refused(const char* why) {
      ++cpu_draws;
      last_refusal = why;
      note(why);
    }
    void note(const char* why) {      // (a reason counted without a draw: something the CPU had to do for the hardware's draws)
      for (Reason& r : reasons) {
        if (r.why == why || !r.why) {
          r.why = why;
          ++r.count;
          return;
        }
      }
    }
  };
  // The caller calls hw_textures_changed() for every command it runs that may change a texture, a sampler object or an image (anything but draws, uniforms,
  // bindings and fixed state): hw_texture's answers are then kept between such commands. Without it (a caller that calls the context's functions as they
  // come) every draw works them out.
  void set_texture_changes_followed(bool followed) { hw_textures_followed_ = followed; }
  // The accelerator of the transport's dxgk context this GL context was bound to (null until bound; then webgl::accelerator() is used).
  void set_accelerator(IAccelerator* acc);
  IAccelerator* hw_accelerator() const { return bound_accel_ ? bound_accel_ : accelerator(); }
  IAccelerator* bound_accelerator() const { return bound_accel_; }
  // A GlSurface's named default-framebuffer allocations (IAccelerator::create_surface): the context draws into its target instead of one of its own.
  void set_default_surface_target(IAccelerator* owner, uint32_t target);
  const HardwareStats& hardware_stats() const { return hw_stats_; }
  void reset_hardware_stats() { hw_stats_ = HardwareStats(); }
  // The 3D hardware's copies of images that are newer than the CPU's pixels come back (GlAccel.cpp): one texture's, or all of the share group's. Whatever reads or
  // writes a texture's pixels on the CPU calls one of these first.
  // (they also decode lazy compressed images - Image::lazy - which a CPU use needs as pixels)
  void hw_sync_texture(Texture& t);
  bool hw_shadow_array(const TgsiSampler& ts, uint32_t unit, uint32_t* handle, AccelSampler* sampler, float params[16], const char** why);
  void hw_sync_images();
  // What the share group's images and buffers may hold together (default kMaxTotalBytes, a WebGL page's share; a desktop GL context gets the machine's).
  void set_memory_budget(uint64_t bytes) { max_total_bytes_ = bytes; }
  uint64_t memory_budget() const { return max_total_bytes_; }
  // The largest width and height of an image (GL_MAX_TEXTURE_SIZE): kMaxTextureSize unless set (at most 1 << (kMaxLevels - 1), what the levels hold).
  void set_max_texture_size(uint32_t size) { max_texture_size_ = size > (1u << (kMaxLevels - 1)) ? (1u << (kMaxLevels - 1)) : size; }
  uint32_t max_texture_size() const { return max_texture_size_; }
  // Whether `add` more bytes fit when `release` of the ones held now go (GL_OUT_OF_MEMORY otherwise).
  bool budget_allows(uint64_t add, uint64_t release) const {
    const uint64_t held = objects_->budget.bytes, kept = held > release ? held - release : 0;
    return add <= max_total_bytes_ && kept <= max_total_bytes_ - add;
  }
  GlContext& operator=(const GlContext&) = delete;

  bool valid() const { return valid_; }
  bool es3() const { return es3_; }
  uint32_t width() const { return width_; }
  uint32_t height() const { return height_; }
  const Attributes& attributes() const { return attrs_; }
  void resize(uint32_t w, uint32_t h);
  // The drawing buffer starts over at its size, as a freshly made one (transparent black, or opaque black without alpha; depth 1, stencil 0); the rest of
  // the state (viewport, scissor, clear values, objects) stays. What transferToImageBitmap() leaves behind (WebGL, HTML OffscreenCanvas).
  // `shown` false: the clear after the buffer was composited with preserveDrawingBuffer false (WebGL 2.2). What is shown stays as it was until something
  // is drawn: present() gives nothing until then, and then the whole buffer.
  void reset_drawing_buffer(bool shown = true);
  // Desktop GL: the default framebuffer lives in a window surface shared by the contexts drawing to it (src/OpenGl/GlSurface.hpp). `read` is the colour buffer reads take; null
  // `color` = there is no default framebuffer (an incomplete one).
  // (`swapped`: the colour image is the other buffer of a window after a swap - its contents are undefined, so the picture the 3D hardware has, the frame
  // just shown, stays the default framebuffer's: nothing is sent to the device for a frame that does not start with a clear)
  void set_default_images(Image* color, Image* read, Image* depth, uint32_t width, uint32_t height, bool swapped = false);
  // Desktop GL (wglShareLists): from now on the context uses these objects. Names of the old ones bound in the context must be dropped by the caller first.
  void set_objects(GlObjects* objects) { objects_ = objects ? objects : &own_objects_; }
  DesktopState desktop;
  bool lost() const { return lost_; }
  bool antialiased() const { return dcolor_->ss > 1; }
  void lose() { lost_ = true; }
  void restore();
  uint64_t version() const { return version_; }

  // Copies the pixels drawn since the last call into `dst` (rows top-down, 0xAARRGGBB, straight alpha) and says which rectangle changed.
  bool present(uint32_t* dst, uint32_t pitch_pixels, gpu::TouchBox* changed, bool force_all);

  // --- errors
  uint32_t get_error();
  void set_error(uint32_t e) { if (!error_) error_ = e; }

  // --- objects
  uint32_t create_buffer();
  uint32_t create_texture();
  uint32_t create_framebuffer();
  uint32_t create_renderbuffer();
  uint32_t create_shader(uint32_t type);
  uint32_t create_program();
  uint32_t create_vao();
  uint32_t create_sampler();
  uint32_t create_query();
  uint32_t create_transform_feedback();
  void delete_object(uint32_t kind, uint32_t id);   // kind: 'b' buffer, 't' texture, 'f' framebuffer, 'r' renderbuffer, 's' shader, 'p' program, 'v' vao, 'a' sampler, 'q' query, 'x' tf
  bool is_object(uint32_t kind, uint32_t id) const;

  // --- buffers
  void bind_buffer(uint32_t target, uint32_t id);
  void bind_buffer_range(uint32_t target, uint32_t index, uint32_t id, uint64_t offset, uint64_t size);
  void buffer_data(uint32_t target, ConstByteView data, uint64_t size, uint32_t usage);
  bool buffer_resize(Buffer& b, uint64_t size);   // (the share group's memory budget: replaces the buffer's bytes)
  void buffer_sub_data(uint32_t target, uint64_t offset, ConstByteView data);
  bool get_buffer_sub_data(uint32_t target, uint64_t offset, ByteView out);
  void copy_buffer_sub_data(uint32_t read_target, uint32_t write_target, uint64_t ro, uint64_t wo, uint64_t size);
  uint32_t bound_buffer(uint32_t target) const;
  // The bytes of the buffer bound to PIXEL_UNPACK_BUFFER from `offset` on / of PIXEL_PACK_BUFFER (false if none is bound or the offset is past its end).
  bool pixel_unpack_view(uint64_t offset, ConstByteView* out);
  bool pixel_pack_view(uint64_t offset, ByteView* out);
  uint64_t buffer_size(uint32_t id) const;
  uint32_t buffer_usage(uint32_t id) const;

  // --- textures
  void active_texture(uint32_t unit);
  void bind_texture(uint32_t target, uint32_t id);
  void tex_buffer(uint32_t internal_format, uint32_t buffer);
  void bind_sampler(uint32_t unit, uint32_t id);
  struct Unpack {
    uint32_t alignment = 4, row_length = 0, image_height = 0, skip_pixels = 0, skip_rows = 0, skip_images = 0;
    bool flip_y = false, premultiply = false;
  };
  Unpack unpack;
  struct Pack {
    uint32_t alignment = 4, row_length = 0, skip_pixels = 0, skip_rows = 0;
  };
  Pack pack;
  // `data` empty with `has_data` false allocates zeros.
  void tex_image(uint32_t target, int32_t level, uint32_t internal, uint32_t w, uint32_t h, uint32_t d, int32_t border, uint32_t format, uint32_t type, ConstByteView data,
                 bool has_data, bool three_d);
  void tex_sub_image(uint32_t target, int32_t level, int32_t xo, int32_t yo, int32_t zo, uint32_t w, uint32_t h, uint32_t d, uint32_t format, uint32_t type, ConstByteView data,
                     bool three_d);
  // `data` holds the blocks (see GlCompressed.hpp). The size and offsets must be whole blocks unless they reach the edge of the level.
  void compressed_tex_image(uint32_t target, int32_t level, uint32_t internal, uint32_t w, uint32_t h, uint32_t d, int32_t border, ConstByteView data, bool three_d);
  void compressed_tex_sub_image(uint32_t target, int32_t level, int32_t xo, int32_t yo, int32_t zo, uint32_t w, uint32_t h, uint32_t d, uint32_t format, ConstByteView data, bool three_d);
  void tex_storage(uint32_t target, uint32_t levels, uint32_t internal, uint32_t w, uint32_t h, uint32_t d);
  void tex_storage_multisample(uint32_t target, uint32_t samples, uint32_t internal, uint32_t w, uint32_t h, uint32_t d);
  void copy_tex_image_2d(uint32_t target, int32_t level, uint32_t internal, int32_t x, int32_t y, uint32_t w, uint32_t h, int32_t border);
  void copy_tex_sub_image(uint32_t target, int32_t level, int32_t xo, int32_t yo, int32_t zo, int32_t x, int32_t y, uint32_t w, uint32_t h);
  void tex_parameter(uint32_t target, uint32_t pname, double value);
  bool get_tex_parameter(uint32_t target, uint32_t pname, double* out);
  void generate_mipmap(uint32_t target);
  void sampler_parameter(uint32_t sampler, uint32_t pname, double value);
  bool texture_level_info(uint32_t target, int32_t level, uint32_t* w, uint32_t* h, uint32_t* d, uint32_t* internal);

  // --- renderbuffers and framebuffers
  void bind_renderbuffer(uint32_t id);
  void renderbuffer_storage(uint32_t internal, uint32_t w, uint32_t h, uint32_t samples);
  bool get_renderbuffer_parameter(uint32_t pname, double* out);
  void bind_framebuffer(uint32_t target, uint32_t id);
  void framebuffer_texture(uint32_t target, uint32_t attachment, uint32_t textarget, uint32_t tex, int32_t level, int32_t layer);
  void framebuffer_renderbuffer(uint32_t target, uint32_t attachment, uint32_t rb);
  uint32_t check_framebuffer_status(uint32_t target);
  bool get_framebuffer_attachment_parameter(uint32_t target, uint32_t attachment, uint32_t pname, double* out);
  void draw_buffers(ArrayView<const uint32_t> bufs);
  void read_buffer(uint32_t src);
  void invalidate_framebuffer(uint32_t target, ArrayView<const uint32_t> attachments);
  uint32_t bound_framebuffer(uint32_t target) const { return target == 0x8CA8 ? read_fb_ : draw_fb_; }
  uint32_t bound_renderbuffer() const { return rb_bound_; }

  // --- state
  void enable(uint32_t cap, bool on);
  bool is_enabled(uint32_t cap) const;
  void viewport(int32_t x, int32_t y, int32_t w, int32_t h);
  void scissor(int32_t x, int32_t y, int32_t w, int32_t h);
  void depth_range(float n, float f);
  void blend_color(float r, float g, float b, float a);
  void blend_equation_separate(uint32_t rgb, uint32_t a);
  void blend_func_separate(uint32_t sr, uint32_t dr, uint32_t sa, uint32_t da);
  void color_mask(bool r, bool g, bool b, bool a);
  void depth_mask(bool m);
  void depth_func(uint32_t f);
  void stencil_func_separate(uint32_t face, uint32_t func, int32_t ref, uint32_t mask);
  void stencil_op_separate(uint32_t face, uint32_t sfail, uint32_t dpfail, uint32_t dppass);
  void stencil_mask_separate(uint32_t face, uint32_t mask);
  // (state read back, for desktop GL's glGet and attribute stacks)
  uint32_t get_depth_func() const { return dfunc_; }
  bool get_depth_mask() const { return dmask_; }
  void cull_face(uint32_t m) { cull_mode_ = m; }
  void front_face(uint32_t m) { front_face_ = m; }
  void polygon_offset(float factor, float units) { po_factor_ = factor; po_units_ = units; }
  void line_width(float w) { if (!(w > 0)) { set_error(0x501); return; } line_width_ = w; }
  void clear_color(float r, float g, float b, float a) { clear_color_[0] = r; clear_color_[1] = g; clear_color_[2] = b; clear_color_[3] = a; }
  void clear_depth(float d) { clear_depth_ = d; }
  void clear_stencil(int32_t s) { clear_stencil_ = s; }
  void sample_coverage(float v, bool invert) { sc_value_ = v; sc_invert_ = invert; }
  void hint(uint32_t, uint32_t) {}
  void pixel_store(uint32_t pname, double value);
  void use_program(uint32_t id);
  uint32_t current_program() const { return program_; }
  void bind_vao(uint32_t id);
  uint32_t current_vao() const { return vao_id_; }
  const float* clear_color_values() const { return clear_color_; }

  // --- shaders and programs
  void shader_source(uint32_t id, StringView src);
  void compile_shader(uint32_t id);
  bool shader_status(uint32_t id, uint32_t pname, double* out);
  StringView shader_log(uint32_t id);
  StringView shader_src(uint32_t id);
  void attach_shader(uint32_t program, uint32_t shader);
  void detach_shader(uint32_t program, uint32_t shader);
  void link_program(uint32_t id);
  void validate_program(uint32_t id);
  bool program_status(uint32_t id, uint32_t pname, double* out);
  StringView program_log(uint32_t id);
  void bind_attrib_location(uint32_t program, uint32_t index, StringView name);
  // glBindFragDataLocation (desktop GL 3.0): the colour number a fragment output without layout(location) gets at the next link.
  void bind_frag_data_location(uint32_t program, uint32_t color, StringView name, uint32_t index = 0);
  int32_t get_attrib_location(uint32_t program, StringView name);
  uint32_t attached_shaders(uint32_t program, uint32_t* out, uint32_t max);
  void release_if_unattached(uint32_t shader);
  void free_program(uint32_t id);
  const ProgramObj* program(uint32_t id) const;
  const UniformLeaf* active_uniform(uint32_t program, uint32_t index);
  const AttribInfo* active_attrib(uint32_t program, uint32_t index);
  int32_t get_uniform_location(uint32_t program, StringView name);
  // base_kind: 'f', 'i' or 'u'; lanes are the raw 32-bit values of `count` elements of cols x rows components (column-major)
  void uniform(int32_t location, uint32_t base_kind, uint32_t cols, uint32_t rows, uint32_t count, const uint32_t* lanes);
  bool get_uniform(uint32_t program, int32_t location, double* out, uint32_t* count);
  uint32_t get_uniform_block_index(uint32_t program, StringView name);
  void uniform_block_binding(uint32_t program, uint32_t block, uint32_t binding);
  int32_t get_frag_data_location(uint32_t program, StringView name);
  int32_t get_frag_data_index(uint32_t program, StringView name);
  void framebuffer_texture_layered(uint32_t target, uint32_t attachment, uint32_t tex, int32_t level);
  uint32_t uniform_block_count(uint32_t program) const;
  bool uniform_block_info(uint32_t program, uint32_t block, uint32_t pname, double* out);
  StringView uniform_block_name(uint32_t program, uint32_t block);
  void transform_feedback_varyings(uint32_t program, ArrayView<const StringView> names, uint32_t mode);
  void begin_transform_feedback(uint32_t mode);
  void end_transform_feedback();
  void pause_transform_feedback();
  void resume_transform_feedback();
  // glBindTransformFeedback: the bindings and positions of the object bound before are kept in it, the new one's become the context's.
  void bind_transform_feedback(uint32_t id);
  // glGetTransformFeedbackVarying of a linked program; false (and the error set) if there is no such one.
  bool transform_feedback_varying(uint32_t program, uint32_t index, String* name, uint32_t* size, uint32_t* gl_type);
  // glDrawTransformFeedback: the vertices object `id` (0 the default one) captured between its last begin and end; false (and the error set) if it has none to give.
  bool transform_feedback_vertices(uint32_t id, uint32_t stream, uint64_t* vertices);

  // The transform feedback and primitive queries of one draw (GlProgram.cpp). The stage that ends vertex processing hands over each vertex of a primitive (vertex(), or
  // record() with what gather() made of it earlier), then calls primitive(): the primitive is counted (GL_PRIMITIVES_GENERATED) and, while feedback is on, written
  // whole, or not at all when a buffer has no room left for it (and then not counted as written).
  class TfRecorder {
   public:
    TfRecorder(GlContext& gl, const ProgramObj& p);
    // False if out of memory.
    bool ok() const { return ok_; }
    bool capturing() const { return capturing_; }
    uint32_t record_slots() const { return p_.tf_record_slots; }
    void gather(ArrayView<const uint32_t> privates, ArrayView<uint32_t> record) const;
    void vertex(ArrayView<const uint32_t> privates);
    void record(ArrayView<const uint32_t> record);
    // A primitive of stream `stream` (only stream 0 is rasterized; the others are points of the geometry stage).
    void primitive(uint32_t stream = 0);

   private:
    GlContext& gl_;
    const ProgramObj& p_;
    bool capturing_ = false, ok_ = true;
    uint32_t pending_ = 0;      // vertices of the primitive so far
    List<uint32_t> records_;    // their records (3 * record_slots())
  };

  // --- vertex arrays
  void enable_vertex_attrib(uint32_t index, bool on);
  void vertex_attrib_pointer(uint32_t index, int32_t size, uint32_t type, bool normalized, uint32_t stride, uint64_t offset, bool integer);
  void vertex_attrib_divisor(uint32_t index, uint32_t divisor);
  void vertex_attrib_value(uint32_t index, const float* v, const int32_t* iv);
  const VertexAttrib* attrib(uint32_t index) const;

  // --- drawing
  void clear(uint32_t mask);
  void clear_buffer(uint32_t buffer, int32_t drawbuffer, const uint32_t value[4], uint32_t kind);   // kind 0 fv, 1 iv, 2 uiv
  void clear_buffer_fi(int32_t drawbuffer, float depth, int32_t stencil);
  void draw_arrays(uint32_t mode, int32_t first, int32_t count, int32_t instances);
  void draw_elements(uint32_t mode, int32_t count, uint32_t type, uint64_t offset, int32_t instances);
  void draw_range_elements(uint32_t mode, uint32_t start, uint32_t end, int32_t count, uint32_t type, uint64_t offset);
  void read_pixels(int32_t x, int32_t y, uint32_t w, uint32_t h, uint32_t format, uint32_t type, ByteView out);
  void blit_framebuffer(int32_t sx0, int32_t sy0, int32_t sx1, int32_t sy1, int32_t dx0, int32_t dy0, int32_t dx1, int32_t dy1, uint32_t mask, uint32_t filter);
  void finish() {}

  // --- queries and sync
  // `index`: the vertex stream of a primitive query (glBeginQueryIndexed); 0 for the others.
  void begin_query(uint32_t target, uint32_t id, uint32_t index = 0);
  void end_query(uint32_t target, uint32_t index = 0);
  void query_counter(uint32_t id, uint32_t target);
  bool query_result(uint32_t id, uint32_t pname, uint64_t* out);
  uint32_t current_query(uint32_t target, uint32_t index = 0) const;
  // Conditional rendering (GL 3.0): rendering commands between begin and end are discarded when the occlusion query's result is 0 or false.
  void begin_conditional_render(uint32_t id, uint32_t mode);
  void end_conditional_render();
  bool conditional_render_active() const { return conditional_query_ != 0; }

  // --- misc queries
  bool get_integer(uint32_t pname, double* out, uint32_t* count);   // numeric parameters (arrays up to 4)
  const FormatInfo* internalformat(uint32_t i) const { return find_format(i); }
  bool get_vertex_attrib(uint32_t index, uint32_t pname, double* out, uint32_t* count);
  bool sample_range(uint32_t kind, double* out);
  uint32_t max_samples() const { return 4; }
  uint32_t framebuffer_samples(uint32_t id);

  // ITextureHost
  void sample(const shader::SampleRequest& rq, uint32_t out[4]) override;

  // Allocation helpers for the bindings
  allocators::IAllocator& allocator() { return a_; }

 private:
  friend struct DrawJob;
  friend class opengl::GlApi;   // the desktop layer works on the same objects
  friend class opengl::FeedbackSink;
  friend struct FragmentPipeline;

  Buffer* buffer_at(uint32_t id) { return id && id <= objects_->buffers.count() ? objects_->buffers[id - 1].get() : nullptr; }
  const Buffer* buffer_at(uint32_t id) const { return id && id <= objects_->buffers.count() ? objects_->buffers[id - 1].get() : nullptr; }
  Texture* texture_at(uint32_t id) { return id && id <= objects_->textures.count() ? objects_->textures[id - 1].get() : nullptr; }
  const Texture* texture_at(uint32_t id) const { return id && id <= objects_->textures.count() ? objects_->textures[id - 1].get() : nullptr; }
  Framebuffer* fb_at(uint32_t id) { return id && id <= fbos_.count() ? fbos_[id - 1].get() : nullptr; }
  Renderbuffer* rb_at(uint32_t id) { return id && id <= objects_->rbos.count() ? objects_->rbos[id - 1].get() : nullptr; }
  ShaderObj* shader_at(uint32_t id) { return id && id <= objects_->shaders.count() ? objects_->shaders[id - 1].get() : nullptr; }
  ProgramObj* program_at(uint32_t id) { return id && id <= objects_->programs.count() ? objects_->programs[id - 1].get() : nullptr; }
  Vao* vao_at(uint32_t id) { return id == 0 ? &default_vao_ : (id <= vaos_.count() ? vaos_[id - 1].get() : nullptr); }
  Vao* current_vao_ptr() { return vao_at(vao_id_); }
  SamplerObj* sampler_at(uint32_t id) { return id && id <= objects_->samplers.count() ? objects_->samplers[id - 1].get() : nullptr; }
  QueryObj* query_at(uint32_t id) { return id && id <= queries_.count() ? queries_[id - 1].get() : nullptr; }
  void release_query(uint32_t id);
  // Whether the active conditional rendering discards the next rendering command (evaluates the query's result on the CPU if not known yet).
  bool conditional_discard();

  Image* texture_image(Texture* t, uint32_t target, int32_t level);   // the image for a (face) target and level, or null
  Image* make_texture_image(Texture* t, uint32_t target, int32_t level);
  Texture* bound_texture_for(uint32_t target, uint32_t* face, bool pixels = true);   // (pixels: what the caller does reads or writes them - see hw_sync_texture)
  uint32_t* bound_texture_slot(uint32_t target);
  static uint32_t face_index(uint32_t target);
  bool texture_complete(const Texture& t, const SamplerObj& s, bool* is_cube) const;
  void sample_texture(const Texture& t, const SamplerObj& s, const shader::SampleRequest& rq, uint32_t out[4]) const;
  void sample_buffer(const Texture& t, const shader::SampleRequest& rq, uint32_t out[4]) const;
  void depth_texture_mode(const Texture& t, const shader::SampleRequest& rq, uint32_t out[4]) const;

  // render targets
  struct Target {
    Image* color[kMaxDrawBuffers] = {};
    uint32_t color_count = 0;
    Image* depth = nullptr;        // Depth or DepthStencil image
    Image* stencil = nullptr;      // DepthStencil image (same as depth when packed)
    uint32_t w = 0, h = 0;
    uint32_t ss = 1;
    uint32_t layer[kMaxDrawBuffers] = {};
    uint32_t depth_layer = 0;
    bool is_default = false;
    bool ok = false;
    // layered attachments: the framebuffer's fewest layers, and the one the images above are of
    bool layered = false;
    uint32_t layers = 1, current_layer = 0, fb = 0;
  };
  bool resolve_image(const Attachment& at, Image** img, uint32_t* layer, uint32_t select = 0);
  static uint32_t attachment_layers(const Attachment& at, const Image& im);
  // (`sync`: the 3D hardware's copies of the images that are newer come back first - see hw_sync_image; false for a target that may be drawn on the device)
  void resolve_target(uint32_t fb, bool draw, Target* t, uint32_t select_layer = 0, bool sync = true);
  bool framebuffer_complete(uint32_t fb, uint32_t* status);

  void link_failed(ProgramObj* p, StringView why);
  bool link_collect_uniforms(ProgramObj* p);
  void flatten_uniform(ProgramObj* p, const shader::Module& m, int stage, const shader::Global& g, const shader::Type& t, StringView name, uint32_t slot);
  bool link_extra_stages(ProgramObj* p);
  bool link_stage_inputs(ProgramObj* p, const shader::Module& producer, bool producer_is_control, ExtraStage& consumer, List<StageCopy>* record, uint32_t* record_slots, const char* name);
  void setup_program_storage(ProgramObj* p);
  void load_uniform_blocks(ProgramObj* p);
  uint32_t uniform_gl_type(const shader::Type& t) const;

  struct VertexOut;
  bool run_draw(uint32_t mode, int32_t first, int32_t count, uint32_t index_type, uint64_t index_offset, int32_t instances, bool indexed);

 public:
  // The least and the greatest of `count` indices of `type` (GL_UNSIGNED_BYTE, _SHORT or _INT) at `offset` of a buffer, those that are `restart` left out when
  // `restarts`; `any` false when there is none (or they do not lie in the buffer). Every indexed draw asks, twice (the client arrays' range, the bounds of the
  // vertex buffers): the answer is kept by the buffer's stamp, so the indices of a draw that comes again are not read again.
  struct IndexRange {
    uint32_t lowest = 0xFFFFFFFFu, highest = 0;
    bool any = false;
  };
  IndexRange index_range(const Buffer& buffer, uint64_t offset, uint32_t count, uint32_t type, bool restarts, uint32_t restart);
  // (the same of the buffer object `name`; none when there is no such buffer)
  IndexRange index_range_of(uint32_t name, uint64_t offset, uint32_t count, uint32_t type, bool restarts, uint32_t restart) {
    const Buffer* b = buffer_at(name);
    return b ? index_range(*b, offset, count, type, restarts, restart) : IndexRange();
  }
  // (how many of those were answered by reading the indices)
  uint64_t index_scans() const { return index_scans_; }

 private:
  struct IndexRangeEntry {
    uint64_t stamp = 0, offset = 0;      // (stamp 0: no entry - no buffer has it)
    uint32_t count = 0, type = 0, restart = 0;
    bool restarts = false;
    uint32_t used = 0;      // (index_range_clock_ when it last answered)
    IndexRange range;
  };
  // A table addressed by a hash of the question, two places for each: a new answer takes the place of the one of the two asked for longer ago. Large
  // enough for the draws of a frame several times over - a scene of a thousand draws asked 1024 places for more ranges than they held, and every
  // question that lost its place read its indices again. Made when the first question comes (a context that draws no indices has none).
  static constexpr uint32_t kIndexRanges = 8192;
  uint64_t index_scans_ = 0;
  // run_draw's way through the geometry and tessellation stages (and adjacency primitives without them); the lambdas are run_draw's (GlDraw.cpp).
  template <class RunVertex, class ShadeVertex, class EmitTriangle, class EmitLine, class Pipe>
  bool draw_through_stages(ProgramObj& p, uint32_t mode, int32_t count, int32_t instances, int32_t first, const uint8_t* idx, uint32_t index_type, bool indexed, bool restart_ok,
                           uint32_t restart_val, RunVertex& run_vertex, ShadeVertex& shade_vertex, EmitTriangle& emit_triangle, EmitLine& emit_line, gpu::RasterState& rs, Pipe& pipe,
                           TfRecorder& tf);
  bool link_transform_feedback(ProgramObj* p, const shader::Module& last);
  TransformFeedbackObj* current_tf() { return tf_bound_ ? tfs_[tf_bound_ - 1].get() : &default_tf_; }
  uint32_t fetch_index(const uint8_t* idx, uint32_t type, uint32_t i) const;
  void mark_dirty(int32_t x, int32_t y);
  Image* default_color() { return dcolor_; }

  allocators::IAllocator& a_;
  List<IndexRangeEntry> index_ranges_{a_};      // (after a_, which it is made with)
  uint32_t index_range_clock_ = 0;
  bool es3_;
  bool valid_ = false;
  bool lost_ = false;
  Attributes attrs_;
  uint32_t width_, height_;
  uint32_t error_ = 0;
  uint64_t version_ = 1;
  // (the share group's images and buffers together - objects_->budget.bytes - may hold this much; a desktop context's is set to the machine's: set_memory_budget)
  uint64_t max_total_bytes_ = kMaxTotalBytes;
  uint32_t max_texture_size_ = kMaxTextureSize;   // (a desktop context's: set_max_texture_size)

  GlObjects own_objects_;
  GlObjects* objects_;      // own_objects_, or those of a share group (set_objects)
  List<UniquePointer<Framebuffer>> fbos_;
  List<UniquePointer<Vao>> vaos_;
  List<UniquePointer<QueryObj>> queries_;
  List<UniquePointer<TransformFeedbackObj>> tfs_;
  Vao default_vao_;
  TransformFeedbackObj default_tf_;

  Image own_color_, own_depth_;
  Image* dcolor_ = nullptr;
  Image* dread_ = nullptr;
  Image* ddepth_ = nullptr;
  gpu::TouchBox dirty_;
  bool all_dirty_ = true;
  bool whole_pending_ = false;   // (reset_drawing_buffer(false): the next present() that has something to give gives all of it)

  // bindings
  uint32_t array_buffer_ = 0, copy_read_ = 0, copy_write_ = 0, pixel_pack_ = 0, pixel_unpack_ = 0, tf_buffer_ = 0, uniform_buffer_ = 0;
  BufferBinding ubo_bindings_[kMaxUniformBindings];
  BufferBinding tf_bindings_[4];
  BufferBinding ssbo_bindings_[kMaxStorageBindings];
  BufferBinding atomic_bindings_[kMaxAtomicBindings];
  TextureUnit units_[kMaxTextureUnits];
  uint32_t active_unit_ = 0;
  uint32_t extra_buffers_[6] = {};      // the buffer targets only desktop GL has
  static int32_t extra_buffer_slot(uint32_t target);
  uint32_t rb_bound_ = 0, read_fb_ = 0, draw_fb_ = 0;
  uint32_t program_ = 0, vao_id_ = 0, tf_bound_ = 0;
  uint32_t query_active_[4] = {0, 0, 0, 0};
  uint32_t prim_queries_[2][4] = {};      // the GL_PRIMITIVES_GENERATED [0] and GL_TRANSFORM_FEEDBACK_PRIMITIVES_WRITTEN [1] query of each vertex stream
  uint32_t conditional_query_ = 0;        // the query object of the active conditional rendering (0: none)
  uint32_t conditional_mode_ = 0;
  IAccelerator* conditional_accel_ = nullptr;   // the accelerator whose stream is predicated
  bool conditional_on_device_ = false;    // draws and clears are predicated on the device (Dxgkrnl evaluates the result)
  bool conditional_known_ = false, conditional_pass_ = true;   // the result, once evaluated on the CPU

  // state
  bool blend_ = false, cull_ = false, depth_test_ = false, stencil_test_ = false, scissor_test_ = false, offset_fill_ = false, dither_ = true, rasterizer_discard_ = false;
  bool alpha_to_coverage_ = false, sample_coverage_en_ = false;
  int32_t vp_[4] = {0, 0, 0, 0}, sc_[4] = {0, 0, 0, 0};
  float depth_n_ = 0, depth_f_ = 1;
  float blend_color_[4] = {0, 0, 0, 0};
  uint32_t blend_eq_rgb_ = 0x8006, blend_eq_a_ = 0x8006;
  uint32_t blend_sr_ = 1, blend_dr_ = 0, blend_sa_ = 1, blend_da_ = 0;
  bool cmask_[4] = {true, true, true, true};
  bool dmask_ = true;
  uint32_t dfunc_ = 0x0201;
  uint32_t sfunc_[2] = {0x0207, 0x0207};
  int32_t sref_[2] = {0, 0};
  uint32_t smask_[2] = {0xFFFFFFFFu, 0xFFFFFFFFu};
  uint32_t sfail_[2] = {0x1E00, 0x1E00}, sdpfail_[2] = {0x1E00, 0x1E00}, sdppass_[2] = {0x1E00, 0x1E00};
  uint32_t swmask_[2] = {0xFFFFFFFFu, 0xFFFFFFFFu};
  uint32_t cull_mode_ = 0x0405, front_face_ = 0x0901;
  float po_factor_ = 0, po_units_ = 0, line_width_ = 1;
  float clear_color_[4] = {0, 0, 0, 0};
  float clear_depth_ = 1;
  int32_t clear_stencil_ = 0;
  float sc_value_ = 1;
  bool sc_invert_ = false;

  SamplerObj default_sampler_;
  bool default_draw_back_ = true, default_read_back_ = true;
  uint64_t tf_pos_[4] = {0, 0, 0, 0};   // bytes captured so far into each transform feedback binding
  bool tf_capturing() const { return tf_active_; }
  bool tf_active_ = false;

  // --- 3D hardware (GlAccel.cpp). Only the default framebuffer is drawn by the accelerator; hw_target_ holds its picture on the device.
  // hw_valid_: the device picture is right, so the next accelerated draw may build on it. hw_ahead_: it is also newer than def_color_, which hw_sync() then updates.
  // Anything on the CPU that writes def_color_ goes through hw_cpu_write() first (read the device picture back, then the device picture is out of date).
  IAccelerator* bound_accel_ = nullptr;      // (the transport's bound view of the accelerator, when there is one)
  IAccelerator* hw_owner_ = nullptr;
  IAccelerator* hw_surface_owner_ = nullptr;   // (the surface's target, borrowed: hw_drop does not destroy it)
  uint32_t hw_target_ = 0, hw_surface_target_ = 0;
  bool hw_valid_ = false;
  bool hw_ahead_ = false;
  // hw_depth_stale_: the device has the colour (written up from def_color_ by hw_upload()) but not the depth, which only a clear of the depth on the device brings back;
  // until then a draw with the depth test is the CPU's.
  bool hw_depth_stale_ = false;
  // hw_depth_ahead_: the device drew depth into its target since def_depth_ was last in step with it (AccelLimits::depth_transfer: hw_cpu_write reads it back)
  bool hw_depth_ahead_ = false;
  bool hw_upload(IAccelerator* acc);
  uint32_t hw_w_ = 0, hw_h_ = 0;    // the size of hw_target_
  HardwareStats hw_stats_;
  // The vertex data of device draws, kept: a draw of the same vertices - the same arrays, indices and bytes in the buffers it reads, which is what most
  // draws of a scene are, frame after frame - takes it as it was laid out before (hw_draw_inner). An entry is known by a hash of everything that shapes the
  // layout (`state`) and two of the index and vertex bytes the draw reads (`data`); the least lately used go when the bytes kept pass kHwVertexCacheBytes.
  // Reading those bytes for every draw costs more than the draw: an entry is first looked for by the stamps of the buffers read (`stamps`, Buffer::stamp - the
  // same stamps, the same bytes), and the bytes are hashed only when a buffer was written since (the same contents sent again find their entry by `data`).
  struct HwVertexEntry {
    explicit HwVertexEntry(allocators::IAllocator& a) : bytes(a) {}
    uint64_t state = 0, data[2] = {0, 0};
    uint64_t stamps[2] = {0, 0};      // (the layout and the buffers' stamps of the draw that last took it; `stamped` when there are any)
    bool stamped = false;
    // (the device's copy of `bytes`, IAccelerator::keep_vertices of hw_vertex_owner_: asked for when the entry is first taken again; `device_asked` once)
    uint32_t device = 0;
    bool device_asked = false;
    uint64_t vertices = 0;      // (the draw's vertices: the device's count)
    uint8_t topology = 0;
    uint64_t used = 0;          // (hw_vertex_clock_ when it was last taken)
    ByteBuffer bytes;
  };
  static constexpr uint64_t kHwVertexCacheBytes = 192ull * 1024 * 1024, kHwVertexEntryBytes = 32ull * 1024 * 1024;
  static constexpr uint64_t kHwVertexEntries = 4096;
  List<UniquePointer<HwVertexEntry>> hw_vertex_cache_{a_};
  uint64_t hw_vertex_bytes_ = 0, hw_vertex_clock_ = 0;
  // (the entries by `stamps[0]` and by `state ^ data[0]`; an entry another took the place of is in the list alone, and goes when its turn comes)
  Dictionary<uint64_t, HwVertexEntry*> hw_vertex_by_stamps_{a_}, hw_vertex_by_data_{a_};
  HwVertexEntry* hw_vertex_find_stamped(const uint64_t stamps[2]);
  HwVertexEntry* hw_vertex_find(uint64_t state, const uint64_t data[2]);
  void hw_vertex_stamp(HwVertexEntry& e, const uint64_t stamps[2]);
  void hw_vertex_forget(HwVertexEntry& e);
  IAccelerator* hw_vertex_owner_ = nullptr;      // (the accelerator the entries' device copies are of)
  // Draws whose vertices are new each time (a buffer the program fills every frame: particles, text, skinned or animated meshes): keeping them only pushes
  // the entries of the others out, and reading their bytes to look for an entry finds none. Such draws are known here by the buffers they read (`key`: the counts
  // differ from frame to frame); after kHwDynamicMisses draws in a row from the same buffers whose bytes had no entry, the next are laid out without being looked for or kept, and every
  // kHwDynamicRetry-th such draw is looked for again - should its buffers have stopped changing, it is kept as any other from then on.
  struct HwDynamicDraw {
    uint64_t key = 0;
    uint8_t misses = 0, skipped = 0;
  };
  static constexpr uint32_t kHwDynamicDraws = 256, kHwDynamicMisses = 4, kHwDynamicRetry = 64;
  HwDynamicDraw hw_dynamic_[kHwDynamicDraws];
  void hw_vertex_release();
  void hw_vertex_keep(uint64_t state, const uint64_t data[2], const uint64_t* stamps, uint64_t vertices, uint8_t topology, ConstByteView bytes);
  static constexpr uint32_t kMaxLoggedPrograms = 4;
  uint32_t hw_logged_ = 0;   // (programs whose refusal went to accelerator_log())
  AccelTextureCache hw_textures_;   // the device copies of the textures the accelerated draws sampled, by GL name
  // (`why`: on false, what about the texture the device cannot take, for the draw statistics)
  bool hw_texture(const TgsiSampler& sampler_info, uint32_t unit, uint32_t* handle, AccelSampler* sampler, float params[16], const char** why);
  // (hw_texture, or what it answered before for the same texture read the same way: Texture::hw_resolved)
  bool hw_plan_constants(ProgramObj& p);
  bool hw_texture_kept(const TgsiSampler& sampler_info, uint32_t unit, uint32_t* handle, AccelSampler* sampler, float params[16], const char** why);
  bool hw_texel_buffer(const TgsiSampler& sampler_info, uint32_t unit, AccelTexelBuffer* out, AccelSampler* sampler, float params[16], const char** why);
  bool hw_textures_followed_ = false;      // (set_texture_changes_followed)
  bool hw_texture_unkept_ = false;         // (hw_texture's answer is a texture of hw_textures_, which another lookup there may replace: not kept)
  void hw_forget_texture(uint32_t name);
  void hw_drop();
  // (a new drawing buffer of this size: the buffers made again, cleared as a fresh one is)
  void fresh_drawing_buffer(uint32_t w, uint32_t h);
  void hw_retarget(uint32_t w, uint32_t h, bool swapped);
  void hw_sync();
  void hw_resident_image(Image& im);
  bool hw_buffer(Buffer& b, IAccelerator& acc, uint32_t flags, uint32_t* out);
  void hw_release_buffers();
  // (`why`: what the CPU is about to write the default framebuffer for - noted when the picture has to be sent to the device again because of it, hw_upload)
  void hw_cpu_write(const char* why = "a write of the default framebuffer on the CPU");
  const char* hw_stale_why_ = nullptr;
  bool hw_write_depth(IAccelerator* acc);
  bool hw_read_depth();
  bool hw_write_stencil(IAccelerator* acc);
  bool hw_read_stencil();
  bool hw_stencil_stale_ = false;
  // A whole-buffer clear done on the device alone (see clear()); the CPU's depth and stencil clears it leaves for later.
  bool hw_fast_clear(uint32_t mask);
  void hw_apply_pending_clears();
  bool hw_pending_depth_ = false, hw_pending_stencil_ = false, hw_clearing_cpu_ = false;
  float hw_pending_depth_value_ = 1;
  int32_t hw_pending_stencil_value_ = 0;
  uint32_t hw_pending_stencil_mask_ = 0xFF;
  void hw_after_clear(uint32_t mask, bool whole);
  bool hw_target(IAccelerator* acc);
  bool hw_program(ProgramObj& p, IAccelerator& acc, bool stipple);
  bool hw_draw(ProgramObj& p, const Target& target, uint32_t mode, int32_t first, int32_t count, uint32_t index_type, const uint8_t* idx, bool indexed, int32_t instances);
  bool hw_draw_inner(ProgramObj& p, const Target& target, uint32_t mode, int32_t first, int32_t count, uint32_t index_type, const uint8_t* idx, bool indexed, int32_t instances,
                     const char** why);
  // Framebuffer objects and textures on the 3D hardware: each image's device copy (Image::hw).
  bool hw_format(const Image& im, AccelFormat* format, const char** why) const;
  AccelImage* hw_image(Image& im, AccelFormat format, const char** why);
  bool hw_current(Image& im, AccelImage& copy);
  void hw_sync_image(Image& im);
  void hw_sync_target(const Target& t);
  // Before a draw on the CPU: the images it may read or write - its framebuffer's and those of every texture bound to a unit.
#ifdef TCOS_TEST_GL_CPU_REFERENCE
  void hw_sync_for_cpu_draw(const Target& target);
#endif
  bool hw_fbo_clear(uint32_t mask, const Target& t);
  static bool hw_fbo_colors(const Target& t, uint32_t* count, const char** why);
  bool hw_mip_texture(Texture& t, const SamplerObj& so, uint32_t* handle, AccelSampler* sampler, const char** why);
  bool hw_layered_texture(const TgsiSampler& ts, uint32_t unit, uint32_t* handle, AccelSampler* sampler, const char** why);
  // The sampler state of `so` (filters, wraps, border colour, anisotropy) as the device's: false (*why) where the device has no such state. *mipmapped: a filter between levels.
  bool hw_sampler_state(const SamplerObj& so, AccelSampler* sampler, bool* mipmapped, const char** why);
  // The sampler unit `u` reads `t` with: its sampler object's state, else the texture's own (with its border colour and anisotropy).
  SamplerObj unit_sampler(const TextureUnit& u, const Texture& t) const;
  // The texture's levels (all of them for a mipmapped filter, else its base) and faces or layers as one device texture (AccelLimits::texture_levels), each image
  // written up when its version changed - a compressed one's blocks as they are where the device takes them. `dim`: the sampler's (shader::kDim*).
  bool hw_sampled_texture(Texture& t, uint8_t dim, bool mipmapped, uint32_t* handle, const char** why);
  // The device's block format of a compressed image (None: decoded texels go up instead - a format the device has not, or a DXT1 image without alpha that has
  // transparent texels, which GL reads as opaque black and the device as transparent).
  AccelBlocks hw_blocks_of(Image& im) const;
  // A texture of `kind` that reads (0, 0, 0, 1) everywhere: what GL samples from an incomplete texture.
  bool hw_incomplete_texture(AccelKind kind, uint32_t* handle, const char** why);
  uint32_t hw_incomplete_[4] = {};   // (by AccelKind)
  IAccelerator* hw_incomplete_owner_ = nullptr;
};

// Vertex fetch shared by the software and accelerated draws (GlDraw.cpp): the four float lanes (as bit patterns, missing ones 0, 0, 0, 1) of the attribute element at
// `element`, its size in bytes, and an index of a given GL type read from `p`.
void read_vertex_attrib(const VertexAttrib& at, const uint8_t* element, uint32_t out[4]);
void read_vertex_attrib_int(const VertexAttrib& at, const uint8_t* element, uint32_t out[4]);   // (an integer shader input: the lanes are integers)
uint32_t vertex_attrib_element_bytes(const VertexAttrib& at);
uint32_t read_index_value(const uint8_t* p, uint32_t type);

}  // namespace webgl
