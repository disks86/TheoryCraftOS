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

#include "Kernel/Dxgkrnl/D3d9Decoded.hpp"
#include <utility>
#include <new>
#include "Math/FloatMath.hpp"
#include "Utility/AllocatedView.hpp"
#include "Utility/ByteStream.hpp"
#include "Utility/Move.hpp"

namespace dxgk {
namespace {
// `v` shifted right by `count` (below 32): arithmetically (ibfe) or logically (ubfe).
inline uint32_t shift_right(bool arithmetic, uint32_t v, uint32_t count) { return arithmetic ? static_cast<uint32_t>(static_cast<int32_t>(v) >> count) : v >> count; }
}  // namespace

namespace {


struct Q {
  float f[4];
};

float fabs_(float x) { return x < 0 ? -x : x; }
float floor_(float x) {
  if (!(x == x) || x > 1e9f || x < -1e9f) return x;
  const float r = static_cast<float>(static_cast<int64_t>(x));
  return r > x ? r - 1.0f : r;
}
float sqrt_(float x) { return static_cast<float>(fmath::sqrt(x)); }
float rcp_(float x) { return 1.0f / x; }   // (a zero gives infinity, as in Direct3D)
float sat_(float x) { return x > 0 ? (x < 1 ? x : 1.0f) : 0.0f; }
uint32_t bits_of(float f) { return __builtin_bit_cast(uint32_t, f); }
float from_bits(uint32_t u) { return __builtin_bit_cast(float, u); }
// A comparison's result: 1.0 / 0.0, or all ones / zero for a program made from DXBC.
float truth(bool t, bool mask) { return mask ? from_bits(t ? 0xFFFFFFFFu : 0u) : (t ? 1.0f : 0.0f); }
int32_t float_to_int(float x) {
  if (!(x == x)) return 0;
  if (x >= 2147483648.0f) return 2147483647;
  if (x <= -2147483648.0f) return -2147483647 - 1;
  return static_cast<int32_t>(x);
}
uint32_t float_to_uint(float x) {
  if (!(x == x) || x <= 0) return 0;
  if (x >= 4294967296.0f) return 0xFFFFFFFFu;
  return static_cast<uint32_t>(x);
}

}  // namespace


// The temporaries of a run. Not set by the constructor: a run clears as many as its program uses (execute from the first instruction).
struct Temps {
  Q q[kMaxTemps];
  Temps() {}
  Q& operator[](uint32_t i) { return q[i]; }
  const Q& operator[](uint32_t i) const { return q[i]; }
};

struct D3d9Program::State {
  Temps r;
  Q a0;
  Q pos;
  Q var[graphics::kMaxVaryings] = {};          // (outputs the shader does not write are zero, not what the stack held)
  Q color[graphics::kMaxColorTargets] = {};
  const graphics::Vec4* attributes = nullptr;
  const graphics::Vec4* varyings = nullptr;
  const uint8_t* constants = nullptr;
  const graphics::ITextureSet* textures = nullptr;
  const graphics::ComputeContext* compute = nullptr;
  bool no_stores = false;              // a run for a neighbour's sake (a helper pixel): nothing is written
  const ByteView* storage = nullptr;   // the storage buffers: a compute shader's, or those a draw's shaders can read (kMaxStorageBuffers views)
  const graphics::IStorageImages* images = nullptr;   // the storage images (compute and pixel shaders)
  Q layer = {{0, 0, 0, 0}};             // a geometry shader's SV_RenderTargetArrayIndex output (the integer in x)
  Q viewport = {{0, 0, 0, 0}};          // ... and its SV_ViewportArrayIndex (of a vertex or domain shader too)
  Q shading_rate = {{0, 0, 0, 0}};      // ... and a vertex or geometry shader's SV_ShadingRate (the integer in x)
  Q point_size = {{0, 0, 0, 0}};        // ... and the point size of a vertex, geometry or domain shader (x)
  Q distance_reg[2] = {};               // ... and the output registers that hold clip or cull distances and nothing else (D3d9Program::distance_registers_)
  const graphics::GeometryInputData* geometry_in = nullptr;
  const graphics::HullInputData* hull_in = nullptr;        // a hull shader's input control points
  const graphics::HullOutputData* patch_in = nullptr;      // a domain shader's patch (control points and constants)
  Q patch_out[graphics::kMaxPatchRegisters] = {};          // a hull shader's patch constant registers
  graphics::GeometryOutputData* geometry_out = nullptr;
  bool geometry_cut[graphics::kMaxGeometryStreams] = {};   // a cut came after the last emit to the stream
  uint32_t stream_vertices[graphics::kMaxGeometryStreams] = {};   // vertices emitted to each stream
  Q sys[kSysValueCount] = {};
  Q coverage_out = {{0, 0, 0, 0}};   // a pixel shader's SV_Coverage output (oMask: the integer in x), and whether it wrote it
  bool coverage_written = false;
  Q depth_out = {{0, 0, 0, 0}};      // a pixel shader's SV_Depth output (the scalar depth in x)
  float eval_dx = 0, eval_dy = 0;    // (a run for a neighbour of the quad: where its pixel is from the one whose context it has, for the evaluations of inputs)
  bool killed = false;
  bool at_barrier = false;     // the run stopped at a barrier ...
  uint64_t barrier_pc = 0;     // ... and goes on from this instruction
  // Derivatives: the pixel's context (its quad) and, in a run made for the derivative of another pixel's value, the instruction whose source it hands back.
  const graphics::FragmentContext* fragment = nullptr;
  uint32_t derivative_depth = 0;
  uint64_t capture_at = ~uint64_t{0};
  Q captured = {{0, 0, 0, 0}};
  // Wave operations (see WaveRunner below): the lane's number in its wave and the wave's size, and whether it is a helper (a pixel shader's uncovered or discarded pixel: not active
  // for the wave operations, there for the quad's). In a run of the lanes of a wave together (wave_mode) a lane stops before each wave operation, derivative and loop end (wave_stop,
  // at wave_pc, with the operation's sources in wave_in) and goes on from there (wave_resume) with the result in wave_out - or, for a derivative, the values of its quad in quad[].
  bool wave_mode = false, wave_stop = false, wave_resume = false, wave_helper = false, wave_done = false;
  uint32_t wave_lane = 0, wave_size = graphics::kWaveLanesOther;
  uint64_t wave_pc = 0, wave_start = 0;
  uint32_t wave_steps = 0;
  Q wave_in[2] = {}, wave_out = {};
  Q quad[4] = {};
  uint8_t quad_have = 0;
};

D3d9Program::D3d9Program(allocators::IAllocator& allocator) : allocator_(allocator), code_(allocator), defs_(allocator), bools_(allocator) {}
D3d9Program::~D3d9Program() {}

// --- Compiling ----------------------------------------------------------------------------------------------------------------------------------------------------------

namespace {

struct OpInfo {
  uint16_t op;
  uint8_t dst, src;   // how many (src: the least; Shader Model 2+ streams say how many there really are)
};
constexpr OpInfo kOps[] = {
    {kNop, 0, 0}, {kMov, 1, 1}, {kAdd, 1, 2}, {kSub, 1, 2}, {kMad, 1, 3}, {kMul, 1, 2}, {kRcp, 1, 1}, {kRsq, 1, 1}, {kDp3, 1, 2}, {kDp4, 1, 2}, {kMin, 1, 2}, {kMax, 1, 2},
    {kSlt, 1, 2}, {kSge, 1, 2}, {kExp, 1, 1}, {kLog, 1, 1}, {kLit, 1, 1}, {kDst, 1, 2}, {kLrp, 1, 3}, {kFrc, 1, 1}, {kM4x4, 1, 2}, {kM4x3, 1, 2}, {kM3x4, 1, 2}, {kM3x3, 1, 2},
    {kM3x2, 1, 2}, {kPow, 1, 2}, {kCrs, 1, 2}, {kSgn, 1, 1}, {kAbs, 1, 1}, {kNrm, 1, 1}, {kSinCos, 1, 1}, {kIf, 0, 1}, {kIfc, 0, 2}, {kElse, 0, 0}, {kEndIf, 0, 0},
    {kMova, 1, 1}, {kTexKill, 1, 0}, {kTexLd, 1, 2}, {kCmp, 1, 3}, {kDp2Add, 1, 3},
};

const OpInfo* find_op(uint16_t op) {
  for (const OpInfo& i : kOps)
    if (i.op == op) return &i;
  return nullptr;
}

uint8_t reg_type(uint32_t token) { return static_cast<uint8_t>(((token >> 28) & 7) | ((token >> 8) & 0x18)); }

// What a pixel shader's input, or a vertex shader's output, with this meaning is called between the stages: one of the four varyings (see D3d9Shader.hpp).
int8_t semantic_slot(uint32_t usage, uint32_t index) {
  if (usage == kUsageColor && index < 2) return static_cast<int8_t>(index);
  if (usage == kUsageTexCoord && index < 2) return static_cast<int8_t>(2 + index);
  return kSlotNone;
}

}  // namespace

uint32_t D3d9Program::layer_out(const float* layer, const float* viewport) const {
  (void)viewport;
  return __builtin_bit_cast(uint32_t, layer[layer_component_ & 3]);
}
uint32_t D3d9Program::viewport_out(const float* layer, const float* viewport) const {
  return __builtin_bit_cast(uint32_t, (viewport_shares_layer_ ? layer : viewport)[viewport_component_ & 3]);
}

uint32_t D3d9Program::required_features2() const {
  const bool images = image_mask_.any();
  uint32_t needed = images ? graphics::kFeature2StorageImages : 0u;
  if (images && stage_ != graphics::ShaderStage::Compute) needed |= graphics::kFeature2StorageImagesInDraws;
  if (images && stage_ != graphics::ShaderStage::Compute && stage_ != graphics::ShaderStage::Fragment) needed |= graphics::kFeature2StorageImagesAllStages;
  for (ImageDim d : image_dim_)
    if (d == ImageDim::Buffer) needed |= graphics::kFeature2TexelBuffers;
  if (writes_layer_) needed |= graphics::kFeature2LayeredTargets;
  if (writes_viewport_) needed |= graphics::kFeature2Viewports;
  if (layer_before_geometry_) needed |= graphics::kFeature2LayerFromAnyStage;
  if (uses_feedback_) needed |= graphics::kFeature2TileResidency;   // (residency feedback and lookup clamps: Direct3D tiled resources tier 2)
  return needed | extra_features2_;
}

void D3d9Program::distances_out(const State& s, float* out) const {
  const uint32_t n = uint32_t{clip_out_} + cull_out_;
  for (uint32_t k = 0; k < graphics::kMaxClipDistances; ++k) out[k] = 0.0f;
  for (uint32_t k = 0; k < n && k < graphics::kMaxClipDistances; ++k) {
    const DistanceComponent& d = distance_out_[k];
    const int8_t slot = distance_out_slot_[k];
    const Q& reg = slot >= 0 ? s.var[slot < static_cast<int8_t>(graphics::kMaxVaryings) ? slot : 0] : s.distance_reg[d.reg == distance_registers_[0] ? 0 : 1];
    out[d.index & 7] = reg.f[d.component & 3];
  }
}

void D3d9Program::distances_in(uint32_t reg, const float* distances, float* value) const {
  for (uint32_t k = 0; k < distance_in_count_ && k < graphics::kMaxClipDistances; ++k) {
    const DistanceComponent& d = distance_in_[k];
    if (d.reg == reg) value[d.component & 3] = distances ? distances[d.index & 7] : 0.0f;
  }
}

void D3d9Program::distances_in_fragment(uint32_t reg, const graphics::FragmentContext& context, float* value) const {
  // (perspective-correct, as the varyings: the barycentrics are the weights of the primitive's vertices, whose distances are the last stage's)
  const float* const* v = context.vertex_distances;
  const float b[3] = {context.barycentrics.x, context.barycentrics.y, context.barycentrics.z};
  for (uint32_t k = 0; k < distance_in_count_ && k < graphics::kMaxClipDistances; ++k) {
    const DistanceComponent& d = distance_in_[k];
    if (d.reg != reg) continue;
    float sum = 0.0f;
    for (uint32_t n = 0; n < 3; ++n)
      if (v[n]) sum += b[n] * v[n][d.index & 7];
    value[d.component & 3] = sum;
  }
}

uint32_t D3d9Program::required_features() const {
  uint32_t kinds = (uses_fragment_stores_ ? graphics::kFeatureFragmentStores : 0u) | (uses_vertex_stores_ ? graphics::kFeatureVertexStores : 0u) | (uses_geometry_stores_ ? graphics::kFeatureGeometryStores : 0u) | (uses_tessellation_stores_ ? graphics::kFeatureTessellationStores : 0u);
  for (graphics::TextureKind k : texture_kind_)
    if (k != graphics::TextureKind::Texture2D) kinds |= graphics::kFeatureTextureKinds;
  if (stage_ == graphics::ShaderStage::Compute) kinds |= graphics::kFeatureCompute;
  if (stage_ == graphics::ShaderStage::Geometry) kinds |= graphics::kFeatureGeometryShaders;
  if (stage_ == graphics::ShaderStage::Hull || stage_ == graphics::ShaderStage::Domain) kinds |= graphics::kFeatureTessellation;
  return kinds | (uses_system_values_ ? graphics::kFeatureSystemInputs : 0u) | (uses_texel_access_ ? graphics::kFeatureTexelAccess : 0u) |
         (color_outputs_ > 1 ? graphics::kFeatureMultipleTargets : 0u) | (uses_graphics_storage_ ? graphics::kFeatureStorageInDraws : 0u) |
         (clip_out_ | cull_out_ | distance_in_count_ ? graphics::kFeatureClipDistances : 0u);   // (clip or cull distances written or read)
}

bool d3d9_op_writes_register(uint16_t op) {
  const OpInfo* info = find_op(op);
  return info && info->dst != 0;
}

int d3d9_op_parameter_tokens(uint16_t op) {
  if (op == kDcl) return 2;
  if (op == kDef) return 5;
  const OpInfo* info = find_op(op);
  return info ? info->dst + info->src : -1;
}

NtStatus D3d9Program::compile(allocators::IAllocator& allocator, ConstByteView bytes, UniquePointer<D3d9Program>* out) {
  using Instr = Instruction;
  if (bytes.size() < 8 || bytes.size() % 4 || bytes.size() / 4 > kMaxTokens) [[unlikely]] return status::kInvalidParameter;
  UniquePointer<D3d9Program> program = UniquePointer<D3d9Program>::make(allocator, allocator);
  if (!program) [[unlikely]] return status::kNoMemory;
  ByteReader in(bytes);
  const uint32_t version = in.le32();
  const uint32_t kind = version >> 16;
  if (kind != 0xFFFE && kind != 0xFFFF) [[unlikely]] return status::kInvalidParameter;
  const bool vertex = kind == 0xFFFE;
  if (!vertex && ((version >> 8) & 0xFF) == 1) return compile_ps1(allocator, bytes, out);
  program->stage_ = vertex ? graphics::ShaderStage::Vertex : graphics::ShaderStage::Fragment;
  const uint32_t major = (version >> 8) & 0xFF, minor = version & 0xFF;
  program->major_ = major;
  program->minor_ = minor;
  if (vertex ? !((major == 1 && minor == 1) || major == 2 || major == 3) : !(major == 2 || major == 3)) [[unlikely]] return status::kNotSupported;

  // Shader Model 3 declares the meaning of its inputs / outputs; the older ones have fixed registers.
  int8_t decl_slot[kMaxOutputs];
  for (int8_t& s : decl_slot) s = kSlotNone;
  List<uint32_t> open_ifs(allocator);   // instruction indices of the if / else being open
  bool ended = false;

  auto read_src = [&](ByteReader& p, Instr::Src* s) -> NtStatus {
    const uint32_t t = p.le32();
    if (!p.ok()) [[unlikely]] return status::kInvalidParameter;
    s->type = reg_type(t);
    s->number = static_cast<uint16_t>(t & 0x7FF);
    for (uint32_t i = 0; i < 4; ++i) s->swizzle[i] = static_cast<uint8_t>((t >> (16 + 2 * i)) & 3);
    s->modifier = static_cast<uint8_t>((t >> 24) & 0xF);
    if (s->modifier == kModDz || s->modifier == kModDw || s->modifier == kModNot || s->modifier > kModNot) [[unlikely]] return status::kNotSupported;
    s->relative = ((t >> 13) & 1) != 0;
    if (s->relative) {
      if (!vertex || s->type != kConst) [[unlikely]] return status::kNotSupported;
      if (major >= 2) {
        const uint32_t a = p.le32();
        if (!p.ok() || reg_type(a) != kAddrTex || (a & 0x7FF) != 0) [[unlikely]] return status::kNotSupported;
        s->relative_component = static_cast<uint8_t>((a >> 16) & 3);
      }
    }
    switch (s->type) {
      case kTemp: return s->number < kMaxD3d9Temps ? status::kSuccess : status::kInvalidParameter;
      case kConst: return status::kSuccess;   // (checked against the defs at the end)
      case kInput:
        if (s->number >= kMaxInputs) [[unlikely]] return status::kInvalidParameter;
        if (vertex) {
          if (s->number >= graphics::kMaxVertexAttributes) [[unlikely]] return status::kNotSupported;
          s->slot = static_cast<int8_t>(s->number);
        } else if (major >= 3) {
          s->slot = decl_slot[s->number];
          if (s->slot < 0) [[unlikely]] return status::kNotSupported;
        } else {
          if (s->number >= 2) [[unlikely]] return status::kNotSupported;
          s->slot = static_cast<int8_t>(s->number);
        }
        return status::kSuccess;
      case kAddrTex:
        if (vertex) return s->number == 0 ? status::kSuccess : status::kInvalidParameter;
        if (major >= 3 || s->number >= 2) [[unlikely]] return status::kNotSupported;
        s->slot = static_cast<int8_t>(2 + s->number);
        return status::kSuccess;
      case kSampler: return s->number < graphics::kMaxTextureUnits ? status::kSuccess : status::kNotSupported;
      case kConstBool: return status::kSuccess;
      default: return status::kNotSupported;
    }
  };

  auto read_dst = [&](ByteReader& p, Instr::Dst* d) -> NtStatus {
    const uint32_t t = p.le32();
    if (!p.ok()) [[unlikely]] return status::kInvalidParameter;
    d->type = reg_type(t);
    d->number = static_cast<uint16_t>(t & 0x7FF);
    if ((t >> 13) & 1) [[unlikely]] return status::kNotSupported;   // relative addressing of an output
    d->mask = static_cast<uint8_t>((t >> 16) & 0xF);
    const uint32_t mod = (t >> 20) & 0xF;   // (1 saturate; partial precision and centroid change nothing here)
    d->saturate = (mod & 1) != 0;
    int32_t shift = static_cast<int32_t>((t >> 24) & 0xF);
    if (shift >= 8) shift -= 16;
    d->shift = static_cast<int8_t>(shift);
    switch (d->type) {
      case kTemp: return d->number < kMaxD3d9Temps ? status::kSuccess : status::kInvalidParameter;
      case kAddrTex:
        if (vertex && d->number == 0) return status::kSuccess;
        return status::kNotSupported;
      case kRastOut:
        // (oPos, oFog - not taken - and oPts, the point size: kFeature3PointSize)
        if (!vertex || (d->number != 0 && d->number != 2)) [[unlikely]] return status::kNotSupported;
        d->slot = d->number == 2 ? kSlotPointSize : kSlotPosition;
        if (d->number == 2) program->writes_point_size_ = true, program->extra_features3_ |= graphics::kFeature3PointSize;
        return status::kSuccess;
      case kAttrOut:
        if (!vertex || major >= 3 || d->number >= 2) [[unlikely]] return status::kNotSupported;
        d->slot = static_cast<int8_t>(d->number);
        return status::kSuccess;
      case kTexCrdOut:   // (Shader Model 3: the generic output register)
        if (!vertex || d->number >= kMaxOutputs) [[unlikely]] return status::kNotSupported;
        if (major >= 3) {
          d->slot = decl_slot[d->number];
          if (d->slot == kSlotPointSize) program->writes_point_size_ = true, program->extra_features3_ |= graphics::kFeature3PointSize;
          return d->slot == kSlotNone ? status::kNotSupported : status::kSuccess;
        }
        if (d->number >= 2) [[unlikely]] return status::kNotSupported;
        d->slot = static_cast<int8_t>(2 + d->number);
        return status::kSuccess;
      case kColorOut:
        if (vertex || d->number != 0) [[unlikely]] return status::kNotSupported;
        d->slot = 0;
        return status::kSuccess;
      case kDepthOut:
        if (vertex || d->number != 0 || d->mask != 0xF) [[unlikely]] return status::kNotSupported;   // (oDepth: scalar, no explicit write mask)
        d->slot = 0;
        program->writes_depth_ = true;
        return status::kSuccess;
      default: return status::kNotSupported;
    }
  };

  while (!in.at_end() && !ended) {
    const uint32_t token = in.le32();
    if (!in.ok()) [[unlikely]] return status::kInvalidParameter;
    const uint16_t op = static_cast<uint16_t>(token & 0xFFFF);
    if (token == 0x0000FFFF) {
      ended = true;
      break;
    }
    if (op == kComment) {
      if (!in.skip(uint64_t{(token >> 16) & 0x7FFF} * 4)) [[unlikely]] return status::kInvalidParameter;
      continue;
    }
    if (op == kDcl) {
      const uint32_t usage_token = in.le32();
      const uint32_t reg = in.le32();
      if (!in.ok()) [[unlikely]] return status::kInvalidParameter;
      const uint8_t type = reg_type(reg);
      const uint16_t number = static_cast<uint16_t>(reg & 0x7FF);
      const uint32_t usage = usage_token & 0x1F, index = (usage_token >> 16) & 0xF;
      if (type == kSampler) {
        if (number >= graphics::kMaxTextureUnits || ((usage_token >> 27) & 0xF) != 2) [[unlikely]] return status::kNotSupported;   // 2D only
      } else if (major >= 3 && ((vertex && type == kTexCrdOut) || (!vertex && type == kInput))) {
        if (number >= kMaxOutputs) [[unlikely]] return status::kInvalidParameter;
        if (vertex && usage == kUsagePosition && index == 0) decl_slot[number] = kSlotPosition;
        else if (vertex && usage == kUsagePointSize && index == 0) decl_slot[number] = kSlotPointSize;   // (the point size: kFeature3PointSize)
        else decl_slot[number] = semantic_slot(usage, index);
        if (decl_slot[number] == kSlotNone) [[unlikely]] return status::kNotSupported;
      }
      continue;
    }
    if (op == kDef) {
      const uint32_t reg = in.le32();
      float v[4];
      for (float& f : v) f = __builtin_bit_cast(float, in.le32());
      if (!in.ok() || reg_type(reg) != kConst) [[unlikely]] return status::kNotSupported;
      if (program->defs_.count() >= 256 || !program->defs_.push_back({static_cast<uint16_t>(reg & 0x7FF), {v[0], v[1], v[2], v[3]}})) [[unlikely]] return status::kNoMemory;
      continue;
    }
    if (op == kDefB) {
      const uint32_t reg = in.le32(), value = in.le32();
      if (!in.ok() || reg_type(reg) != kConstBool) [[unlikely]] return status::kNotSupported;
      if (!program->bools_.push_back({static_cast<uint16_t>(reg & 0x7FF), (value & 1) != 0})) [[unlikely]] return status::kNoMemory;
      continue;
    }
    const OpInfo* info = find_op(op);
    if (!info) [[unlikely]] return status::kNotSupported;
    uint32_t params = info->dst + info->src;
    if (major >= 2) {
      params = (token >> 24) & 0xF;
      if (params < info->dst + info->src || params > 5u) [[unlikely]] return status::kInvalidParameter;
    }
    if (program->code_.count() >= kMaxInstructions) [[unlikely]] return status::kInvalidParameter;
    ByteReader p(in.rest());
    Instr ins;
    ins.op = op;
    ins.control = static_cast<uint8_t>((token >> 16) & 0xFF);
    NtStatus s = status::kSuccess;
    if (info->dst) {
      if (op == kTexKill) {
        // texkill names a register to test, written like a destination.
        const uint32_t t = p.le32();
        if (!p.ok()) [[unlikely]] return status::kInvalidParameter;
        ins.src[0].type = reg_type(t);
        ins.src[0].number = static_cast<uint16_t>(t & 0x7FF);
        if (vertex || (ins.src[0].type != kTemp && ins.src[0].type != kAddrTex) || ins.src[0].number >= kMaxD3d9Temps) [[unlikely]] return status::kNotSupported;
        if (ins.src[0].type == kAddrTex) {
          if (major >= 3 || ins.src[0].number >= 2) [[unlikely]] return status::kNotSupported;
          ins.src[0].slot = static_cast<int8_t>(2 + ins.src[0].number);
        }
        ins.src_count = 1;
      } else {
        s = read_dst(p, &ins.dst);
        if (s != status::kSuccess) [[unlikely]] return s;
      }
    }
    // The sources: the ones the instruction uses are decoded; extra ones (sincos has two more in Shader Model 2) are read and dropped.
    uint32_t remaining_src = params - info->dst;
    if (major < 2) remaining_src = info->src;
    if (op == kTexKill) remaining_src = 0;
    uint32_t read = 0;
    for (uint32_t i = 0; i < remaining_src; ++i) {
      // (a relatively addressed source is followed by the token of its address register, which the length counts too)
      if (major >= 2 && p.position() >= uint64_t{params} * 4) break;
      Instr::Src tmp;
      s = read_src(p, &tmp);
      if (s != status::kSuccess) [[unlikely]] return s;
      if (i < 3) ins.src[i] = tmp;
      ++read;
    }
    if (read < (op == kTexKill ? 0u : info->src)) [[unlikely]] return status::kInvalidParameter;
    if (op != kTexKill) ins.src_count = static_cast<uint8_t>(read < 3 ? read : 3);
    // Whatever the length said must be all there was (the reader is a copy: advance the real one).
    const uint64_t used = p.position();
    if (!p.ok() || !in.skip(used)) [[unlikely]] return status::kInvalidParameter;
    if (major >= 2 && used != uint64_t{params} * 4) [[unlikely]] return status::kInvalidParameter;

    if (op == kTexLd) {
      if (vertex || ins.src[1].type != kSampler) [[unlikely]] return status::kNotSupported;
      program->uses_textures_ = true;
    }
    if (op == kIf) {
      if (ins.src[0].type != kConstBool) [[unlikely]] return status::kNotSupported;
    }
    const uint32_t index = static_cast<uint32_t>(program->code_.count());
    if (op == kIf || op == kIfc) {
      if (open_ifs.count() >= 24 || !open_ifs.push_back(index)) [[unlikely]] return status::kInvalidParameter;
    } else if (op == kElse) {
      if (!open_ifs.count()) [[unlikely]] return status::kInvalidParameter;
      Instr& open = program->code_[open_ifs[open_ifs.count() - 1]];
      if (open.op == kElse) [[unlikely]] return status::kInvalidParameter;
      open.target = index + 1;   // a failed condition continues after the else
      open_ifs.remove_at(open_ifs.count() - 1);
      open_ifs.push_back(index);
    } else if (op == kEndIf) {
      if (!open_ifs.count()) [[unlikely]] return status::kInvalidParameter;
      Instr& open = program->code_[open_ifs[open_ifs.count() - 1]];
      open.target = index + 1;
      open_ifs.remove_at(open_ifs.count() - 1);
    }
    if (!program->code_.push_back(ins)) [[unlikely]] return status::kNoMemory;
  }
  if (!ended || open_ifs.count()) [[unlikely]] return status::kInvalidParameter;

  // Constants the program reads without a relative address must exist: a push constant register or one it defines.
  for (uint64_t i = 0; i < program->code_.count(); ++i) {
    const Instr& ins = program->code_[i];
    const uint32_t reach = ins.op == kM4x4 || ins.op == kM4x3 ? 4 : ins.op == kM3x4 || ins.op == kM3x3 ? 3 : ins.op == kM3x2 ? 2 : 1;
    for (uint32_t k = 0; k < ins.src_count; ++k) {
      const Instr::Src& s = ins.src[k];
      if (s.type != kConst || s.relative) continue;
      const uint32_t n = (k == 1 && reach > 1) ? reach : 1;
      for (uint32_t j = 0; j < n; ++j) {
        const uint32_t reg = s.number + j;
        bool defined = reg < kPushConstantRegisters;
        for (const Def& d : program->defs_.view())
          if (d.number == reg) defined = true;
        if (!defined) [[unlikely]] return status::kNotSupported;
      }
    }
    if (ins.op == kIf) {
      bool defined = false;
      for (const DefBool& b : program->bools_.view())
        if (b.number == ins.src[0].number) defined = true;
      if (!defined) [[unlikely]] return status::kNotSupported;
    }
  }
  if (vertex) {
    // A vertex shader that never writes the position draws nothing useful.
    bool writes_position = false;
    for (const Instr& ins : program->code_.view())
      if (ins.dst.slot == kSlotPosition) writes_position = true;
    if (!writes_position) [[unlikely]] return status::kInvalidParameter;
  }
  program->count_temps();
  *out = util::move(program);
  return status::kSuccess;
}

// --- Running --------------------------------------------------------------------------------------------------------------------------------------------------------------

namespace {

Q splat(float v) { return {{v, v, v, v}}; }

float apply_modifier(uint8_t m, float x) {
  switch (m) {
    case kModNeg: return -x;
    case kModBias: return x - 0.5f;
    case kModBiasNeg: return -(x - 0.5f);
    case kModSign: return 2.0f * (x - 0.5f);
    case kModSignNeg: return -2.0f * (x - 0.5f);
    case kModComp: return 1.0f - x;
    case kModX2: return 2.0f * x;
    case kModX2Neg: return -2.0f * x;
    case kModAbs: return fabs_(x);
    case kModAbsNeg: return -fabs_(x);
    default: return x;
  }
}

}  // namespace

void D3d9Program::count_temps() {
  uint32_t n = 0;
  for (const Instruction& ins : code_.view()) {
    if (ins.dst.type == kTemp && ins.dst.number + 1u > n) n = ins.dst.number + 1u;
    for (uint32_t k = 0; k < ins.src_count && k < 4; ++k) {
      if (ins.src[k].type == kTemp && ins.src[k].number + 1u > n) n = ins.src[k].number + 1u;
      if (ins.src[k].relative && ins.src[k].relative_temp >= 0 && static_cast<uint32_t>(ins.src[k].relative_temp) + 1u > n) n = static_cast<uint32_t>(ins.src[k].relative_temp) + 1u;
    }
  }
  temp_count_ = n < kMaxTemps ? n : kMaxTemps;
}

void D3d9Program::execute(State& s, uint64_t begin, uint64_t end) const {
  using Instr = Instruction;
  if (begin == 0)
    for (uint32_t i = 0; i < temp_count_; ++i) s.r[i] = Q{{0, 0, 0, 0}};
  auto push_constant = [&](uint32_t index) {
    Q q = {{0, 0, 0, 0}};
    if (index < constant_registers_ && s.constants) __builtin_memcpy(q.f, s.constants + index * 16, 16);
    return q;
  };
  auto constant = [&](uint32_t index) {
    for (const Def& d : defs_.view())
      if (d.number == index) return Q{{d.value[0], d.value[1], d.value[2], d.value[3]}};
    return push_constant(index);
  };
  bool int_mode = false;   // the instruction being run works on integers: negate and abs of its sources are integer ones
  bool double_mode = false;   // ... or on doubles: they act on the pair, through its high word
  auto fetch = [&](const Instr::Src& src, uint32_t offset) {
    Q v = {{0, 0, 0, 0}};
    switch (src.type) {
      case kTemp: v = s.r[src.number]; break;
      case kSysValue: if (src.number < kSysValueCount) v = s.sys[src.number]; break;
      case kPatchIn:
        if (s.patch_in && src.number < graphics::kMaxPatchRegisters) v = {{s.patch_in->patch[src.number].x, s.patch_in->patch[src.number].y, s.patch_in->patch[src.number].z, s.patch_in->patch[src.number].w}};
        break;
      case kInput:
        if (s.hull_in || s.patch_in) {
          // a hull shader's input control point, or a domain shader's (the hull shader's output) one; the control point being made when the index is vOutputControlPointID
          uint32_t cp = src.vertex;
          if (src.vertex_from_id) cp = bits_of(s.sys[kSysOutputControlPointId].f[0]);
          if (cp < graphics::kMaxPatchControlPoints) {
            graphics::Vec4 a = {0, 0, 0, 0};
            if (s.hull_in) {
              if (src.slot == kSlotPosition) a = s.hull_in->position[cp];
              else if (src.slot >= 0 && src.slot < static_cast<int8_t>(graphics::kMaxVaryings)) a = s.hull_in->varying[cp][src.slot];
            } else {
              if (src.slot == kSlotPosition) a = s.patch_in->control_point[cp].position;
              else if (src.slot >= 0 && src.slot < static_cast<int8_t>(graphics::kMaxVaryings)) a = s.patch_in->control_point[cp].varying[src.slot];
            }
            v = {{a.x, a.y, a.z, a.w}};
            if (distance_in_count_) distances_in(src.number, s.hull_in ? s.hull_in->distance[cp] : s.patch_in->control_point[cp].distance, v.f);   // (its clip and cull distances)
          }
          break;
        }
        if (s.geometry_in) {
          // (a geometry shader: the position or a varying of one vertex of the primitive)
          if (src.vertex < graphics::kMaxGeometryInputVertices && src.slot == kSlotPosition) v = {{s.geometry_in->position[src.vertex].x, s.geometry_in->position[src.vertex].y, s.geometry_in->position[src.vertex].z, s.geometry_in->position[src.vertex].w}};
          else if (src.vertex < graphics::kMaxGeometryInputVertices && src.slot >= 0 && src.slot < static_cast<int8_t>(graphics::kMaxVaryings)) {
            const graphics::Vec4 a = s.geometry_in->varying[src.vertex][src.slot];
            v = {{a.x, a.y, a.z, a.w}};
          }
          if (distance_in_count_ && src.vertex < graphics::kMaxGeometryInputVertices) distances_in(src.number, s.geometry_in->distance[src.vertex], v.f);
          break;
        }
        if (src.at_vertex) {   // (a pixel shader's input at one vertex of the primitive: GetAttributeAtVertex)
          const graphics::Vec4* at = s.fragment && src.vertex < 3 ? s.fragment->vertex_varyings[src.vertex] : nullptr;
          if (src.slot >= 0 && src.slot < static_cast<int8_t>(graphics::kMaxVaryings)) {
            const graphics::Vec4 a = at ? at[src.slot] : s.varyings[src.slot];
            v = {{a.x, a.y, a.z, a.w}};
          }
          if (distance_in_count_) distances_in(src.number, s.fragment && src.vertex < 3 ? s.fragment->vertex_distances[src.vertex] : nullptr, v.f);
          break;
        }
        if (src.slot >= 0) {
          const graphics::Vec4 a = s.attributes ? s.attributes[src.slot] : s.varyings[src.slot];
          v = {{a.x, a.y, a.z, a.w}};
        }
        if (distance_in_count_ && !s.attributes) {   // (a pixel shader's SV_ClipDistance / SV_CullDistance: interpolated)
          if (s.fragment) distances_in_fragment(src.number, *s.fragment, v.f);
          else distances_in(src.number, nullptr, v.f);
        }
        break;
      case kAddrTex:
        if (src.slot >= 0) {
          const graphics::Vec4 a = s.varyings[src.slot];
          v = {{a.x, a.y, a.z, a.w}};
        } else {
          v = s.a0;
        }
        break;
      case kConst: {
        int64_t index = int64_t{src.number} + offset;
        bool in_range = true;
        if (src.relative) {
          if (src.relative_temp >= 0) index += __builtin_bit_cast(int32_t, s.r[src.relative_temp].f[src.relative_component]);   // (an integer register)
          else index += static_cast<int64_t>(floor_(s.a0.f[src.relative_component]));
          in_range = !src.relative_limit || (index >= 0 && index < src.relative_limit);   // (past the end of a constant buffer: zero)
        }
        v = (index < 0 || !in_range) ? Q{{0, 0, 0, 0}} : constant(static_cast<uint32_t>(index > 0x7FFF ? 0x7FFF : index));
        break;
      }
      case kBoundConst: {
        // (a bound constant buffer: the storage slot of the stage's cb<n>; past what is bound, past the declared size, or with nothing bound, zero - Direct3D's rule)
        int64_t index = int64_t{src.number} + offset;
        if (src.relative) {
          if (src.relative_temp >= 0) index += __builtin_bit_cast(int32_t, s.r[src.relative_temp].f[src.relative_component]);
          else index += static_cast<int64_t>(floor_(s.a0.f[src.relative_component]));
        }
        ConstByteView element;
        if (index >= 0 && index < src.relative_limit && s.storage && src.buffer < graphics::kMaxStorageBuffers &&
            ConstByteView(s.storage[src.buffer]).try_subview(static_cast<uint64_t>(index) * 16, 16, &element)) {
          ByteReader in(element);
          for (float& c : v.f) c = from_bits(in.le32());
        }
        break;
      }
      default: break;
    }
    Q r = {{v.f[src.swizzle[0]], v.f[src.swizzle[1]], v.f[src.swizzle[2]], v.f[src.swizzle[3]]}};
    if (src.modifier != kModNone && double_mode) {
      for (uint32_t pair = 0; pair < 2; ++pair) {
        uint32_t high = bits_of(r.f[2 * pair + 1]);
        if (src.modifier == kModAbs || src.modifier == kModAbsNeg) high &= 0x7FFFFFFFu;
        if (src.modifier == kModNeg || src.modifier == kModAbsNeg) high ^= 0x80000000u;
        r.f[2 * pair + 1] = from_bits(high);
      }
    } else if (src.modifier != kModNone) {
      for (float& c : r.f) {
        if (int_mode && (src.modifier == kModNeg || src.modifier == kModAbs || src.modifier == kModAbsNeg)) {
          int32_t x = __builtin_bit_cast(int32_t, c);
          if (src.modifier != kModNeg && x < 0) x = static_cast<int32_t>(0u - static_cast<uint32_t>(x));
          if (src.modifier != kModAbs) x = static_cast<int32_t>(0u - static_cast<uint32_t>(x));
          c = __builtin_bit_cast(float, x);
        } else {
          c = apply_modifier(src.modifier, c);
        }
      }
    }
    return r;
  };
  auto store = [&](const Instr::Dst& d, Q v) {
    if (d.shift) {
      const float scale = d.shift > 0 ? static_cast<float>(1u << d.shift) : 1.0f / static_cast<float>(1u << -d.shift);
      for (float& c : v.f) c *= scale;
    }
    if (d.saturate)
      for (float& c : v.f) c = sat_(c);
    Q* target = nullptr;
    switch (d.type) {
      case kTemp: target = &s.r[d.number]; break;
      case kAddrTex: target = &s.a0; break;
      case kPatchOut: target = d.number < graphics::kMaxPatchRegisters ? &s.patch_out[d.number] : nullptr; break;
      case kRastOut:
        target = d.slot == kSlotLayer ? &s.layer : d.slot == kSlotViewport ? &s.viewport : d.slot == kSlotShadingRate ? &s.shading_rate : d.slot == kSlotPointSize ? &s.point_size
                 : d.slot == kSlotDistance ? &s.distance_reg[d.number == distance_registers_[0] ? 0 : 1] : &s.pos;
        break;
      case kAttrOut:
      case kTexCrdOut: target = d.slot == kSlotPosition ? &s.pos : d.slot == kSlotPointSize ? &s.point_size : d.slot >= 0 ? &s.var[d.slot] : nullptr; break;
      case kColorOut: target = d.slot >= 0 && d.slot < static_cast<int8_t>(graphics::kMaxColorTargets) ? &s.color[d.slot] : nullptr; break;
      case kCoverageOut: target = &s.coverage_out, s.coverage_written = true; break;
      case kDepthOut: target = &s.depth_out; break;
      default: break;
    }
    if (!target) return;
    for (uint32_t i = 0; i < 4; ++i)
      if (d.mask & (1u << i)) target->f[i] = v.f[i];
  };
  auto dot = [](const Q& a, const Q& b, uint32_t n) {
    float sum = 0;
    for (uint32_t i = 0; i < n; ++i) sum += a.f[i] * b.f[i];
    return sum;
  };
  auto compare = [](uint8_t mode, float a, float b) {
    switch (mode) {
      case 1: return a > b;
      case 2: return a == b;
      case 3: return a >= b;
      case 4: return a < b;
      case 5: return a != b;
      default: return a <= b;
    }
  };

  // The difference along an axis of the value `a` of the instruction at `at`, over the pair of the quad (see kDdx): the other pixel's value is found by running the shader up to `at` on its
  // varyings (a pixel run for this, which hands back what the instruction read: s.capture_at). Zero without a quad.
  auto quad_difference = [&](const Q& a, uint64_t at, bool y_axis, bool coarse) {
    Q zero = {{0, 0, 0, 0}};
    if (s.wave_mode) {
      // (the lanes of the wave are run together: the quad's values at this instruction are in quad[], those of the lanes that are here; a pair without both is zero)
      const uint32_t own = s.wave_lane & 3;
      uint32_t c0, c1;
      if (!y_axis) c0 = coarse ? 0 : (own & 2), c1 = c0 + 1;
      else c0 = coarse ? 0 : (own & 1), c1 = c0 + 2;
      if (!(s.quad_have >> c0 & 1) || !(s.quad_have >> c1 & 1)) return zero;
      Q r = zero;
      for (int i = 0; i < 4; ++i) r.f[i] = s.quad[c1].f[i] - s.quad[c0].f[i];
      return r;
    }
    const graphics::FragmentContext* f = s.fragment;
    if (!f || !f->quad_fn || s.derivative_depth >= 2) return zero;
    const uint32_t own = f->quad_corner & 3;
    uint32_t corner[2];
    if (!y_axis) corner[0] = coarse ? 0 : (own & 2), corner[1] = corner[0] + 1;
    else corner[0] = coarse ? 0 : (own & 1), corner[1] = corner[0] + 2;
    Q value[2];
    for (uint32_t k = 0; k < 2; ++k) {
      if (corner[k] == own) {
        value[k] = a;
        continue;
      }
      graphics::Vec4 varyings[graphics::kMaxVaryings] = {}, position = {};
      f->quad_fn(f->quad_user, corner[k], varyings, &position);
      State other = {};
      other.varyings = varyings;
      other.constants = s.constants;
      other.textures = s.textures;
      other.storage = s.storage;
      other.no_stores = true;
      for (uint32_t n = 0; n < kSysValueCount; ++n) other.sys[n] = s.sys[n];
      other.sys[kSysPosition] = {{position.x, position.y, position.z, position.w}};
      other.eval_dx = s.eval_dx + position.x - s.sys[kSysPosition].f[0], other.eval_dy = s.eval_dy + position.y - s.sys[kSysPosition].f[1];
      if (f->quad_bary_fn) {   // (the corner's barycentrics)
        graphics::Vec4 bary[2] = {};
        f->quad_bary_fn(f->quad_user, corner[k], bary);
        other.sys[kSysBarycentrics] = {{bary[0].x, bary[0].y, bary[0].z, 0.0f}};
        other.sys[kSysBarycentricsLinear] = {{bary[1].x, bary[1].y, bary[1].z, 0.0f}};
      }
      other.fragment = f;
      other.derivative_depth = s.derivative_depth + 1;
      other.capture_at = at;
      execute(other, 0, at + 1);
      value[k] = other.captured;
    }
    Q r = {{0, 0, 0, 0}};
    for (int i = 0; i < 4; ++i) r.f[i] = value[1].f[i] - value[0].f[i];
    return r;
  };

  const uint64_t count = code_.count() < end ? code_.count() : end;
  uint32_t steps = 0;   // (a loop that never ends stops the program, not the machine)
  uint32_t& counted = s.wave_mode ? s.wave_steps : steps;   // (a lane of a wave counts over all its runs: the program's steps, as one run of it would)
  for (uint64_t pc = begin; pc < count;) {
    if (++counted > kMaxSteps) return;
    const Instr& ins = code_[pc++];
    int_mode = ins.op >= kIntegerFirst && ins.op <= kIntegerLast;
    double_mode = ins.op >= kDoubleFirst && ins.op <= kDoubleLast;
    Q a = {{0, 0, 0, 0}}, b = a, c = a, r = a;
    if (ins.src_count > 0 && ins.op != kM4x4 && ins.op != kM4x3 && ins.op != kM3x4 && ins.op != kM3x3 && ins.op != kM3x2) a = fetch(ins.src[0], 0);
    const bool wave_op = ins.op >= kWaveFirst && ins.op <= kWaveLast;
    if (s.wave_mode && (wave_op || ins.op == kLoopEnd || ins.op == kDdx || ins.op == kDdy || ins.op == kDdxCoarse || ins.op == kDdyCoarse || ins.op == kTexBias || ins.op == kTexQueryLod)) {
      // (the lanes of a wave run together: the lane stops here until the others that come here are here too - see WaveRunner)
      if (s.wave_resume && s.wave_pc == pc - 1) {
        s.wave_resume = false;
      } else {
        s.wave_in[0] = a;
        s.wave_in[1] = ins.src_count > 1 && wave_op ? fetch(ins.src[1], 0) : Q{{0, 0, 0, 0}};
        s.wave_stop = true;
        s.wave_pc = pc - 1;
        return;
      }
    }
    if (wave_op) {
      // (a run of one lane - a stage whose wave has the one invocation active, or a run for a neighbour's sake -: the wave is this lane)
      if (!s.wave_mode) {
        s.wave_in[0] = a;
        s.wave_in[1] = ins.src_count > 1 ? fetch(ins.src[1], 0) : Q{{0, 0, 0, 0}};
        State* one = &s;
        wave_compute(ins, ArrayView<State* const>(&one, 1));
      }
      store(ins.dst, s.wave_out);
      continue;
    }
    // (a lookup with residency feedback or a clamp: the feedback covers the lookup's own texel reads - begun here, or for sample_b, whose level needs the neighbours' coordinates
    // first and so runs their programs, once those are in - and ends after it. Not in a neighbour's run: it only wants a coordinate)
    // (a load of a storage buffer or image with a status reports its own: kBufLoad, kImgLoad)
    const bool own_feedback = ins.op == kBufLoad || ins.op == kImgLoad;
    const bool feedback = ins.feedback && !own_feedback && s.textures && s.derivative_depth == 0 && s.capture_at == ~uint64_t{0};
    const float feedback_clamp = ins.has_clamp ? fetch(ins.clamp, 0).f[0] : -1e30f;
    if (feedback && ins.op != kTexBias && ins.op != kTexQueryLod) s.textures->begin_feedback(feedback_clamp);
    switch (ins.op) {
      case kNop: case kElse: case kEndIf: break;
      case kIf: {
        bool value = false;
        for (const DefBool& d : bools_.view())
          if (d.number == ins.src[0].number) value = d.value;
        if (!value) pc = ins.target;
        break;
      }
      case kIfc: {
        b = fetch(ins.src[1], 0);
        if (!compare(ins.control & 7, a.f[0], b.f[0])) pc = ins.target;
        break;
      }
      case kBreakNz: case kContinueNz:
        if (bits_of(a.f[0]) != 0) pc = ins.target;
        break;
      case kBreakZ: case kContinueZ:
        if (bits_of(a.f[0]) == 0) pc = ins.target;
        break;
      case kBreak0: case kContinue0: case kLoopEnd:
        pc = ins.target;
        break;
      case kIfNz:
        if (bits_of(a.f[0]) == 0) pc = ins.target;
        break;
      case kIfZ:
        if (bits_of(a.f[0]) != 0) pc = ins.target;
        break;
      case kDiscardNz:
      case kDiscardZ:
        if ((bits_of(a.f[0]) != 0) == (ins.op == kDiscardNz) && s.capture_at == ~uint64_t{0}) {   // (a pixel run for a derivative goes on: a helper invocation)
          s.killed = true;
          if (s.wave_mode) {
            // (a lane of a wave that is run together goes on as a helper: its quad's derivatives and quad operations still see it, the wave operations no longer do)
            s.wave_helper = true;
            s.no_stores = true;
            s.sys[kSysHelperLane].f[0] = from_bits(0xFFFFFFFFu);
            break;
          }
          return;
        }
        break;
      case kRetEarly: return;
      case kDdx: case kDdy: case kDdxCoarse: case kDdyCoarse: {
        if (s.capture_at == pc - 1) {
          s.captured = a;
          return;
        }
        r = quad_difference(a, pc - 1, ins.op == kDdy || ins.op == kDdyCoarse, ins.op == kDdxCoarse || ins.op == kDdyCoarse);
        store(ins.dst, r);
        break;
      }
      default: break;
    }
    switch (ins.op) {
      case kMov: store(ins.dst, a); break;
      case kMova: for (float& x : a.f) x = floor_(x + 0.5f); store(ins.dst, a); break;
      case kAdd: b = fetch(ins.src[1], 0); for (int i = 0; i < 4; ++i) r.f[i] = a.f[i] + b.f[i]; store(ins.dst, r); break;
      case kSub: b = fetch(ins.src[1], 0); for (int i = 0; i < 4; ++i) r.f[i] = a.f[i] - b.f[i]; store(ins.dst, r); break;
      case kMul: b = fetch(ins.src[1], 0); for (int i = 0; i < 4; ++i) r.f[i] = a.f[i] * b.f[i]; store(ins.dst, r); break;
      case kMad: b = fetch(ins.src[1], 0); c = fetch(ins.src[2], 0); for (int i = 0; i < 4; ++i) r.f[i] = a.f[i] * b.f[i] + c.f[i]; store(ins.dst, r); break;
      case kLrp: b = fetch(ins.src[1], 0); c = fetch(ins.src[2], 0); for (int i = 0; i < 4; ++i) r.f[i] = c.f[i] + a.f[i] * (b.f[i] - c.f[i]); store(ins.dst, r); break;
      case kMin: b = fetch(ins.src[1], 0); for (int i = 0; i < 4; ++i) r.f[i] = a.f[i] < b.f[i] ? a.f[i] : b.f[i]; store(ins.dst, r); break;
      case kMax: b = fetch(ins.src[1], 0); for (int i = 0; i < 4; ++i) r.f[i] = a.f[i] > b.f[i] ? a.f[i] : b.f[i]; store(ins.dst, r); break;
      case kSlt: b = fetch(ins.src[1], 0); for (int i = 0; i < 4; ++i) r.f[i] = truth(a.f[i] < b.f[i], ins.mask_result); store(ins.dst, r); break;
      case kSge: b = fetch(ins.src[1], 0); for (int i = 0; i < 4; ++i) r.f[i] = truth(a.f[i] >= b.f[i], ins.mask_result); store(ins.dst, r); break;
      case kCmp: b = fetch(ins.src[1], 0); c = fetch(ins.src[2], 0); for (int i = 0; i < 4; ++i) r.f[i] = a.f[i] >= 0 ? b.f[i] : c.f[i]; store(ins.dst, r); break;
      case kRcp: store(ins.dst, splat(rcp_(a.f[0]))); break;
      case kRsq:
        for (int i = 0; i < 4; ++i) {
          const float x = ins.vector ? a.f[i] : a.f[0];
          r.f[i] = x == 0 ? rcp_(0.0f) : 1.0f / sqrt_(fabs_(x));
        }
        store(ins.dst, r);
        break;
      case kDp3: b = fetch(ins.src[1], 0); store(ins.dst, splat(dot(a, b, 3))); break;
      case kDp4: b = fetch(ins.src[1], 0); store(ins.dst, splat(dot(a, b, 4))); break;
      case kGsEmit: {
        graphics::GeometryOutputData* out = s.geometry_out;
        if (!out || out->count >= geometry_max_vertices_ || out->count >= graphics::kMaxGeometryVertices) break;   // (past the maximum: dropped)
        graphics::ShaderIo& v = out->vertex[out->count];
        v.position = {s.pos.f[0], -s.pos.f[1], s.pos.f[2], s.pos.f[3]};
        for (uint32_t i = 0; i < graphics::kMaxVaryings; ++i) v.varying[i] = {s.var[i].f[0], s.var[i].f[1], s.var[i].f[2], s.var[i].f[3]};
        v.layer = layer_out(s.layer.f, s.viewport.f);
        v.viewport = viewport_out(s.layer.f, s.viewport.f);
        v.shading_rate = bits_of(s.shading_rate.f[0]);
        v.point_size = s.point_size.f[0];
        distances_out(s, v.distance);
        const uint32_t stream = ins.control < graphics::kMaxGeometryStreams ? ins.control : 0;
        out->restart[out->count] = s.geometry_cut[stream];
        out->stream[out->count] = static_cast<uint8_t>(stream);
        s.geometry_cut[stream] = false;
        ++s.stream_vertices[stream];
        ++out->count;
        break;
      }
      case kBarrier:
        s.at_barrier = true;
        s.barrier_pc = pc;
        return;
      case kGsCut:
        if (s.geometry_out && ins.control < graphics::kMaxGeometryStreams && s.stream_vertices[ins.control]) s.geometry_cut[ins.control] = true;
        break;
      case kBufLoad: case kBufStore: case kBufAtomic: case kBufImmAtomic: {
        if (ins.uav >= graphics::kMaxStorageBuffers + graphics::kMaxSharedMemories || (ins.uav < graphics::kMaxStorageBuffers ? !s.storage : !s.compute)) break;
        const ByteView buffer = ins.uav < graphics::kMaxStorageBuffers ? s.storage[ins.uav] : s.compute->shared[ins.uav - graphics::kMaxStorageBuffers];
        // The byte address: a raw buffer's is the address; a structured one's the structure number times the stride plus the offset (an atomic gives both in one register).
        uint64_t address = bits_of(a.f[0]);
        if (ins.stride) {
          const uint32_t offset = ins.op == kBufLoad || ins.op == kBufStore ? bits_of(fetch(ins.src[1], 0).f[0]) : bits_of(a.f[1]);
          address = address * ins.stride + offset;
        }
        auto word_at = [&](uint64_t at, uint32_t* out) {
          ConstByteView part;
          if (!ConstByteView(buffer.data(), buffer.size()).try_subview(at, 4, &part)) return false;
          *out = ByteReader(part).le32();
          return true;
        };
        auto put_word = [&](uint64_t at, uint32_t value) {
          ByteView part;
          if (s.no_stores || s.capture_at != ~uint64_t{0}) return;
          if (!buffer.try_subview(at, 4, &part)) return;   // (a write outside the buffer is dropped)
          ByteWriter(part).le32(value);
        };
        if (ins.op == kBufLoad) {
          Q words = {{0, 0, 0, 0}};
          for (uint32_t k = 0; k < 4; ++k) {
            uint32_t w = 0;
            if (word_at(address + 4ull * k, &w)) words.f[k] = from_bits(w);   // (outside the buffer: zero)
          }
          for (uint32_t k = 0; k < 4; ++k) r.f[k] = words.f[ins.tex_swizzle[k] & 3];
          store(ins.dst, r);
          if (ins.feedback && ins.status.mask) {
            // (ld_raw_s / ld_structured_s: whether the words the destination takes lie in mapped tiles of a tiled buffer; group-shared memory always is)
            uint32_t words_read = 0;
            for (uint32_t k = 0; k < 4; ++k)
              if ((ins.dst.mask >> k & 1) && (ins.tex_swizzle[k] & 3) + 1u > words_read) words_read = (ins.tex_swizzle[k] & 3) + 1u;
            const bool mapped = ins.uav >= graphics::kMaxStorageBuffers || !s.images || s.images->buffer_mapped(ins.uav, address, 4ull * words_read);
            store(ins.status, splat(from_bits(mapped ? 1u : 0u)));
          }
        } else if (ins.op == kBufStore) {
          const Q value = fetch(ins.src[2], 0);
          uint32_t written = 0;
          for (uint32_t k = 0; k < 4; ++k)
            if (ins.dst.mask & (1u << k)) put_word(address + 4ull * written++, bits_of(value.f[k]));   // (the words packed one after the other)
        } else {
          const uint32_t operand = bits_of(fetch(ins.src[1], 0).f[0]);
          uint32_t old = 0;
          if (!word_at(address, &old)) break;
          uint32_t updated = old;
          switch (ins.control) {
            case kAtomicAdd: updated = old + operand; break;
            case kAtomicAnd: updated = old & operand; break;
            case kAtomicOr: updated = old | operand; break;
            case kAtomicXor: updated = old ^ operand; break;
            case kAtomicIMax: updated = static_cast<int32_t>(operand) > static_cast<int32_t>(old) ? operand : old; break;
            case kAtomicIMin: updated = static_cast<int32_t>(operand) < static_cast<int32_t>(old) ? operand : old; break;
            case kAtomicUMax: updated = operand > old ? operand : old; break;
            case kAtomicUMin: updated = operand < old ? operand : old; break;
            case kAtomicCompareExchange: updated = old == bits_of(fetch(ins.src[2], 0).f[0]) ? operand : old; break;
            default: updated = operand; break;
          }
          put_word(address, updated);
          if (ins.op == kBufImmAtomic) store(ins.dst, splat(from_bits(old)));
        }
        break;
      }
      case kBufCounter: {
        // imm_atomic_alloc: the count before, and one more; imm_atomic_consume: one less, and the count after (a run that writes nothing sees the count as it is)
        uint32_t count = 0;
        ByteView word;
        const bool bound = s.storage && ins.uav < graphics::kMaxStorageBuffers && s.storage[ins.uav].try_subview(0, 4, &word);
        if (bound) count = ByteReader(ConstByteView(word.data(), word.size())).le32();
        const uint32_t updated = ins.control == 0 ? count + 1 : count - 1;
        if (bound && !s.no_stores && s.capture_at == ~uint64_t{0}) ByteWriter(word).le32(updated);
        store(ins.dst, splat(from_bits(ins.control == 0 ? count : updated)));
        break;
      }
      case kBufInfo: {
        // bufinfo: the bytes of a raw buffer, the structures of a structured one, the elements of a typed view (0 for nothing bound)
        uint32_t n = 0;
        if (ins.control == 0 && s.storage && ins.uav < graphics::kMaxStorageBuffers) {
          const uint64_t bytes = s.storage[ins.uav].size();
          n = static_cast<uint32_t>(ins.stride ? bytes / ins.stride : bytes);
        } else if (ins.control == 1 && s.images) {
          uint32_t w = 0, h = 0, layers = 0;
          if (s.images->size(ins.uav, &w, &h, &layers)) n = w;
        }
        store(ins.dst, splat(from_bits(n)));
        break;
      }
      case kImgLoad: case kImgStore: case kImgAtomic: case kImgImmAtomic: case kImgSize: {
        // Storage images: the shader's coordinate as the device's (x, y, layer): a one-dimensional image is a two-dimensional one a texel high, its array's layer in the second component.
        const uint32_t slot = ins.uav;
        const ImageDim dim = image_dim(slot);
        uint32_t x = bits_of(a.f[0]), y = 0, z = 0;   // (a typed view of a buffer: x, the element)
        if (dim == ImageDim::Texture1DArray) z = bits_of(a.f[1]);
        else if (dim == ImageDim::Texture2D) y = bits_of(a.f[1]);
        else if (dim == ImageDim::Texture2DArray || dim == ImageDim::Texture3D) y = bits_of(a.f[1]), z = bits_of(a.f[2]);
        const bool writes = !s.no_stores && s.capture_at == ~uint64_t{0};   // (a helper pixel's run, or one for a derivative, writes nothing)
        if (ins.op == kImgSize) {
          // resinfo: the width, then the height (a 1D array: its layers), then the layers of an array or the depth of a volume; the levels (the view's one)
          uint32_t w = 0, h = 0, layers = 0;
          float v[4] = {0, 0, 0, 0};
          if (s.images && s.images->size(slot, &w, &h, &layers)) {
            uint32_t n[4] = {w, 0, 0, 1};
            if (dim == ImageDim::Texture1DArray) n[1] = layers;
            else if (dim != ImageDim::Texture1D) n[1] = h;
            if (dim == ImageDim::Texture2DArray || dim == ImageDim::Texture3D) n[2] = layers;
            for (uint32_t k = 0; k < 4; ++k)
              v[k] = ins.control == 2 ? from_bits(n[k]) : ins.control == 1 && k < 3 ? (n[k] ? 1.0f / static_cast<float>(n[k]) : 0.0f) : static_cast<float>(n[k]);
          }
          store(ins.dst, {{v[ins.tex_swizzle[0] & 3], v[ins.tex_swizzle[1] & 3], v[ins.tex_swizzle[2] & 3], v[ins.tex_swizzle[3] & 3]}});
          break;
        }
        if (ins.op == kImgLoad) {
          const graphics::Vec4 t = s.images ? s.images->load(slot, x, y, z) : graphics::Vec4{0, 0, 0, 0};
          const float texel[4] = {t.x, t.y, t.z, t.w};
          store(ins.dst, {{texel[ins.tex_swizzle[0] & 3], texel[ins.tex_swizzle[1] & 3], texel[ins.tex_swizzle[2] & 3], texel[ins.tex_swizzle[3] & 3]}});
          if (ins.feedback && ins.status.mask) store(ins.status, splat(from_bits(!s.images || s.images->texel_mapped(slot, x, y, z) ? 1u : 0u)));   // (ld_uav_typed_s)
          break;
        }
        if (ins.op == kImgStore) {
          if (!s.images || !writes) break;
          const Q value = fetch(ins.src[1], 0);
          s.images->store(slot, x, y, z, {value.f[0], value.f[1], value.f[2], value.f[3]});
          break;
        }
        uint32_t old = 0;
        if (s.images) {
          const uint32_t operand = bits_of(fetch(ins.src[1], 0).f[0]), compare = ins.src_count > 2 ? bits_of(fetch(ins.src[2], 0).f[0]) : 0;
          if (writes) {
            if (ins.control > kAtomicCompareExchange || !s.images->atomic(slot, x, y, z, static_cast<graphics::ImageAtomic>(ins.control), operand, compare, &old)) old = 0;
          } else {
            old = bits_of(s.images->load(slot, x, y, z).x);   // (what is there, unchanged)
          }
        }
        if (ins.op == kImgImmAtomic) store(ins.dst, splat(from_bits(old)));
        break;
      }
      case kDp2Add: b = fetch(ins.src[1], 0); c = fetch(ins.src[2], 0); store(ins.dst, splat(dot(a, b, 2) + c.f[0])); break;
      case kExp:
        for (int i = 0; i < 4; ++i) r.f[i] = static_cast<float>(fmath::exp(static_cast<double>(ins.vector ? a.f[i] : a.f[0]) * 0.6931471805599453));
        store(ins.dst, r);
        break;
      case kLog:
        for (int i = 0; i < 4; ++i) {
          const float x = fabs_(ins.vector ? a.f[i] : a.f[0]);
          r.f[i] = x == 0 ? -rcp_(0.0f) : static_cast<float>(fmath::ln(x) * 1.4426950408889634);
        }
        store(ins.dst, r);
        break;
      case kDiv: b = fetch(ins.src[1], 0); for (int i = 0; i < 4; ++i) r.f[i] = a.f[i] / b.f[i]; store(ins.dst, r); break;
      case kSqrt: for (int i = 0; i < 4; ++i) r.f[i] = a.f[i] < 0 ? __builtin_nanf("") : sqrt_(a.f[i]); store(ins.dst, r); break;
      case kSeq: b = fetch(ins.src[1], 0); for (int i = 0; i < 4; ++i) r.f[i] = truth(a.f[i] == b.f[i], ins.mask_result); store(ins.dst, r); break;
      case kSne: b = fetch(ins.src[1], 0); for (int i = 0; i < 4; ++i) r.f[i] = truth(a.f[i] != b.f[i], ins.mask_result); store(ins.dst, r); break;
      case kDp2: b = fetch(ins.src[1], 0); store(ins.dst, splat(dot(a, b, 2))); break;
      case kFloor: for (int i = 0; i < 4; ++i) r.f[i] = floor_(a.f[i]); store(ins.dst, r); break;
      case kCeil: for (int i = 0; i < 4; ++i) r.f[i] = -floor_(-a.f[i]); store(ins.dst, r); break;
      case kTrunc: for (int i = 0; i < 4; ++i) r.f[i] = a.f[i] < 0 ? -floor_(-a.f[i]) : floor_(a.f[i]); store(ins.dst, r); break;
      case kRoundNe:
        for (int i = 0; i < 4; ++i) {
          const float f = floor_(a.f[i]), d = a.f[i] - f;
          r.f[i] = d < 0.5f ? f : d > 0.5f ? f + 1.0f : (floor_(f * 0.5f) * 2.0f == f ? f : f + 1.0f);
        }
        store(ins.dst, r);
        break;
      case kSin: for (int i = 0; i < 4; ++i) r.f[i] = static_cast<float>(fmath::sin(a.f[i])); store(ins.dst, r); break;
      case kCos: for (int i = 0; i < 4; ++i) r.f[i] = static_cast<float>(fmath::cos(a.f[i])); store(ins.dst, r); break;
      case kSelect: b = fetch(ins.src[1], 0); c = fetch(ins.src[2], 0); for (int i = 0; i < 4; ++i) r.f[i] = bits_of(a.f[i]) != 0 ? b.f[i] : c.f[i]; store(ins.dst, r); break;
      case kFrc: for (int i = 0; i < 4; ++i) r.f[i] = a.f[i] - floor_(a.f[i]); store(ins.dst, r); break;
      case kAbs: for (int i = 0; i < 4; ++i) r.f[i] = fabs_(a.f[i]); store(ins.dst, r); break;
      case kSgn: for (int i = 0; i < 4; ++i) r.f[i] = a.f[i] > 0 ? 1.0f : a.f[i] < 0 ? -1.0f : 0.0f; store(ins.dst, r); break;
      case kPow: {
        b = fetch(ins.src[1], 0);
        const float base = fabs_(a.f[0]);
        store(ins.dst, splat(b.f[0] == 0 ? 1.0f : base == 0 ? 0.0f : static_cast<float>(fmath::pow(base, b.f[0]))));
        break;
      }
      case kCrs: {
        b = fetch(ins.src[1], 0);
        r.f[0] = a.f[1] * b.f[2] - a.f[2] * b.f[1];
        r.f[1] = a.f[2] * b.f[0] - a.f[0] * b.f[2];
        r.f[2] = a.f[0] * b.f[1] - a.f[1] * b.f[0];
        store(ins.dst, r);
        break;
      }
      case kNrm: {
        const float len2 = dot(a, a, 3);
        const float scale = len2 == 0 ? 0.0f : 1.0f / sqrt_(len2);
        for (int i = 0; i < 4; ++i) r.f[i] = a.f[i] * scale;
        store(ins.dst, r);
        break;
      }
      case kSinCos:
        r.f[0] = static_cast<float>(fmath::cos(a.f[0]));
        r.f[1] = static_cast<float>(fmath::sin(a.f[0]));
        store(ins.dst, r);
        break;
      case kLit: {
        const float w = a.f[3] < -127.9961f ? -127.9961f : a.f[3] > 127.9961f ? 127.9961f : a.f[3];
        r = {{1.0f, a.f[0] > 0 ? a.f[0] : 0.0f, 0.0f, 1.0f}};
        if (a.f[0] > 0 && a.f[1] > 0) r.f[2] = static_cast<float>(fmath::pow(a.f[1], w));
        store(ins.dst, r);
        break;
      }
      case kDst: b = fetch(ins.src[1], 0); store(ins.dst, Q{{1.0f, a.f[1] * b.f[1], a.f[2], b.f[3]}}); break;
      case kM4x4: case kM4x3: case kM3x4: case kM3x3: case kM3x2: {
        const uint32_t rows = ins.op == kM4x4 || ins.op == kM3x4 ? 4 : ins.op == kM4x3 || ins.op == kM3x3 ? 3 : 2;
        const uint32_t width = ins.op == kM4x4 || ins.op == kM4x3 ? 4 : 3;
        a = fetch(ins.src[0], 0);
        for (uint32_t i = 0; i < rows; ++i) r.f[i] = dot(a, fetch(ins.src[1], i), width);
        store(ins.dst, r);
        break;
      }
      case kIAdd: case kINeg: case kIMul: case kIMad: case kIMin: case kIMax: case kUMin: case kUMax: case kUMul: case kUMad: case kUDiv: case kURem: case kIShl: case kIShr: case kUShr:
      case kAnd: case kOr: case kXor: case kNot: case kFtoI: case kFtoU: case kItoF: case kUtoF: case kIEq: case kINe: case kILt: case kIGe: case kULt: case kUGe: case kUMulHi: case kIMulHi:
      case kCountBits: case kFirstBitHi: case kFirstBitLo: case kFirstBitSHi: case kUBfe: case kIBfe: case kBfi: case kBfrev: {
        if (ins.src_count > 1) b = fetch(ins.src[1], 0);
        if (ins.src_count > 2) c = fetch(ins.src[2], 0);
        const Q e = ins.src_count > 3 ? fetch(ins.src[3], 0) : Q{{0, 0, 0, 0}};
        for (int i = 0; i < 4; ++i) {
          const uint32_t x = bits_of(a.f[i]), y = bits_of(b.f[i]), z = bits_of(c.f[i]), base = bits_of(e.f[i]);
          const int32_t sx = static_cast<int32_t>(x), sy = static_cast<int32_t>(y);
          uint32_t out = 0;
          switch (ins.op) {
            case kIAdd: out = x + y; break;
            case kINeg: out = 0u - x; break;
            case kIMul: case kUMul: out = x * y; break;
            case kUMulHi: out = static_cast<uint32_t>((uint64_t{x} * uint64_t{y}) >> 32); break;
            case kIMulHi: out = static_cast<uint32_t>(static_cast<uint64_t>((static_cast<int64_t>(sx) * static_cast<int64_t>(sy))) >> 32); break;
            case kIMad: case kUMad: out = x * y + z; break;
            case kIMin: out = static_cast<uint32_t>(sx < sy ? sx : sy); break;
            case kIMax: out = static_cast<uint32_t>(sx > sy ? sx : sy); break;
            case kUMin: out = x < y ? x : y; break;
            case kUMax: out = x > y ? x : y; break;
            case kUDiv: out = y ? x / y : 0xFFFFFFFFu; break;
            case kURem: out = y ? x % y : 0xFFFFFFFFu; break;
            case kIShl: out = x << (y & 31); break;
            case kIShr: out = static_cast<uint32_t>(sx >> (y & 31)); break;   // (arithmetic)
            case kUShr: out = x >> (y & 31); break;
            case kAnd: out = x & y; break;
            case kOr: out = x | y; break;
            case kXor: out = x ^ y; break;
            case kNot: out = ~x; break;
            case kFtoI: out = static_cast<uint32_t>(float_to_int(a.f[i])); break;
            case kFtoU: out = float_to_uint(a.f[i]); break;
            case kItoF: r.f[i] = static_cast<float>(sx); continue;
            case kUtoF: r.f[i] = static_cast<float>(x); continue;
            case kIEq: out = x == y ? 0xFFFFFFFFu : 0; break;
            case kINe: out = x != y ? 0xFFFFFFFFu : 0; break;
            case kILt: out = sx < sy ? 0xFFFFFFFFu : 0; break;
            case kIGe: out = sx >= sy ? 0xFFFFFFFFu : 0; break;
            case kULt: out = x < y ? 0xFFFFFFFFu : 0; break;
            case kUGe: out = x >= y ? 0xFFFFFFFFu : 0; break;
            case kCountBits: out = static_cast<uint32_t>(__builtin_popcount(x)); break;
            case kFirstBitHi: out = x ? static_cast<uint32_t>(__builtin_clz(x)) : 0xFFFFFFFFu; break;   // (counted from the top bit)
            case kFirstBitLo: out = x ? static_cast<uint32_t>(__builtin_ctz(x)) : 0xFFFFFFFFu; break;
            case kFirstBitSHi: {   // (the first bit other than the sign, from the top: of a negative number the first 0)
              const uint32_t v = sx < 0 ? ~x : x;
              out = v ? static_cast<uint32_t>(__builtin_clz(v)) : 0xFFFFFFFFu;
              break;
            }
            case kUBfe: case kIBfe: {   // (x the width, y the offset, z the value)
              const uint32_t width = x & 31, offset = y & 31;
              const bool arithmetic = ins.op == kIBfe;
              if (width == 0) out = 0;
              else if (width + offset < 32) out = shift_right(arithmetic, z << (32 - width - offset), 32 - width);
              else out = shift_right(arithmetic, z, offset);
              break;
            }
            case kBfi: {   // (x the width, y the offset, z the insert, base the base)
              const uint32_t width = x & 31, offset = y & 31, mask = (width ? (0xFFFFFFFFu >> (32 - width)) : 0u) << offset;
              out = ((z << offset) & mask) | (base & ~mask);
              break;
            }
            case kBfrev: {
              uint32_t v = x;
              v = ((v >> 1) & 0x55555555u) | ((v & 0x55555555u) << 1);
              v = ((v >> 2) & 0x33333333u) | ((v & 0x33333333u) << 2);
              v = ((v >> 4) & 0x0F0F0F0Fu) | ((v & 0x0F0F0F0Fu) << 4);
              v = ((v >> 8) & 0x00FF00FFu) | ((v & 0x00FF00FFu) << 8);
              out = (v >> 16) | (v << 16);
              break;
            }
            default: break;
          }
          r.f[i] = from_bits(out);
        }
        store(ins.dst, r);
        break;
      }
      case kTexLd: {
        b = {{0, 0, 0, 0}};
        const uint32_t unit = ins.src[1].number;
        float u = a.f[0], v = a.f[1];
        if (ins.control & 1) {   // project
          const float inv = a.f[3] == 0 ? 0.0f : 1.0f / a.f[3];
          u *= inv, v *= inv;
        }
        if (s.textures) {
          const graphics::TextureKind kind = unit < graphics::kMaxTextureUnits ? texture_kind_[unit] : graphics::TextureKind::Texture2D;
          const graphics::Vec4 t = kind == graphics::TextureKind::Texture2D ? s.textures->sample(unit, u, v)
                                   : kind == graphics::TextureKind::TextureCubeArray ? s.textures->sample_cube_array(unit, a.f[0], a.f[1], a.f[2], a.f[3])   // (a direction and the cube)
                                                                                     : s.textures->sample_volume(unit, u, v, ins.control & 1 ? a.f[2] * (a.f[3] == 0 ? 0.0f : 1.0f / a.f[3]) : a.f[2]);
          const float texel[4] = {t.x, t.y, t.z, t.w};
          b = {{texel[ins.tex_swizzle[0]], texel[ins.tex_swizzle[1]], texel[ins.tex_swizzle[2]], texel[ins.tex_swizzle[3]]}};
        }
        store(ins.dst, b);
        break;
      }
      case kTexFetchMs: {
        b = {{0, 0, 0, 0}};
        const uint32_t unit = ins.src[1].number;
        if (s.textures) {
          const Q sample = fetch(ins.src[2], 0);
          // (a Texture2DMSArray's layer in the third component of the address)
          const bool array = unit < graphics::kMaxTextureUnits && texture_kind_[unit] == graphics::TextureKind::Texture2DMSArray;
          const graphics::Vec4 t = s.textures->fetch_sample(unit, __builtin_bit_cast(int32_t, a.f[0]), __builtin_bit_cast(int32_t, a.f[1]), array ? bits_of(a.f[2]) : 0u, bits_of(sample.f[0]));
          const float texel[4] = {t.x, t.y, t.z, t.w};
          b = {{texel[ins.tex_swizzle[0]], texel[ins.tex_swizzle[1]], texel[ins.tex_swizzle[2]], texel[ins.tex_swizzle[3]]}};
        }
        store(ins.dst, b);
        break;
      }
      case kTexSamples: {
        // sampleinfo: (count, 0, 0, 0) of the texture bound to the unit or of the rasterizer, swizzled as the operand says
        const uint32_t count = ins.control == 1 ? (s.fragment ? s.fragment->sample_count : 1u) : s.textures ? s.textures->sample_count(ins.src[0].number) : 0u;
        const float values[4] = {ins.vector ? from_bits(count) : static_cast<float>(count), 0.0f, 0.0f, 0.0f};
        store(ins.dst, Q{{values[ins.tex_swizzle[0] & 3], values[ins.tex_swizzle[1] & 3], values[ins.tex_swizzle[2] & 3], values[ins.tex_swizzle[3] & 3]}});
        break;
      }
      case kSamplePos: {
        // samplepos: where sample `index` is in the pixel, in pixels from its centre - of the texture's pattern (the standard one, or the centre), or of the pass's (its own positions, when set) -, 0 past the count
        const uint32_t index = bits_of(a.f[0]);
        uint32_t count = 0;
        const graphics::SamplePosition* positions = nullptr;
        if (ins.control == 1) {
          if (s.fragment) count = s.fragment->sample_count, positions = s.fragment->sample_positions;
        } else if (s.textures) {
          count = s.textures->sample_count(ins.src[1].number);
          positions = s.textures->sample_positions(ins.src[1].number);   // (the standard pattern, or the centre of an image made with it)
        }
        float values[4] = {0, 0, 0, 0};
        if (positions && index < count) values[0] = static_cast<float>(positions[index].x) * (1.0f / 16.0f), values[1] = static_cast<float>(positions[index].y) * (1.0f / 16.0f);
        store(ins.dst, Q{{values[ins.tex_swizzle[0] & 3], values[ins.tex_swizzle[1] & 3], values[ins.tex_swizzle[2] & 3], values[ins.tex_swizzle[3] & 3]}});
        break;
      }
      case kEvalSample: case kEvalCentroid: case kEvalSnapped: {
        // An input at another point of the pixel: at a sample, the centroid of the covered samples, or an offset from the centre (sixteenths of a pixel, four bits each way)
        Q v = a;
        const graphics::FragmentContext* f = s.fragment;
        if (f && f->evaluate) {
          float x = f->centre_x + s.eval_dx, y = f->centre_y + s.eval_dy;
          if (ins.op == kEvalSample) {
            const uint32_t index = bits_of(fetch(ins.src[1], 0).f[0]);
            if (f->sample_positions && index < f->sample_count) x += static_cast<float>(f->sample_positions[index].x) * (1.0f / 16.0f), y += static_cast<float>(f->sample_positions[index].y) * (1.0f / 16.0f);
          } else if (ins.op == kEvalCentroid) {
            x += f->centroid_x, y += f->centroid_y;
          } else {
            const Q offset = fetch(ins.src[1], 0);
            auto four_bits = [](uint32_t v) { return static_cast<float>(static_cast<int32_t>((v & 0xF) ^ 0x8) - 8) * (1.0f / 16.0f); };   // (the low four bits, signed)
            x += four_bits(bits_of(offset.f[0])), y += four_bits(bits_of(offset.f[1]));
          }
          graphics::Vec4 at[graphics::kMaxVaryings] = {};
          f->evaluate(f->evaluate_user, x, y, at);
          const graphics::Vec4* own = s.varyings;
          s.varyings = at;
          v = fetch(ins.src[0], 0);
          s.varyings = own;
        }
        store(ins.dst, v);
        break;
      }
      case kTexFetch: case kTexLod: case kTexSize: {
        b = {{0, 0, 0, 0}};
        const uint32_t unit = ins.src[1].number;
        if (s.textures) {
          graphics::Vec4 t = {0, 0, 0, 0};
          const graphics::TextureKind kind = unit < graphics::kMaxTextureUnits ? texture_kind_[unit] : graphics::TextureKind::Texture2D;
          const bool flat = kind == graphics::TextureKind::Texture2D;
          if (ins.op == kTexFetch) {
            t = flat ? s.textures->fetch(unit, __builtin_bit_cast(int32_t, a.f[0]), __builtin_bit_cast(int32_t, a.f[1]), bits_of(a.f[3]))
                     : s.textures->fetch_volume(unit, __builtin_bit_cast(int32_t, a.f[0]), __builtin_bit_cast(int32_t, a.f[1]), __builtin_bit_cast(int32_t, a.f[2]), bits_of(a.f[3]));
          } else if (ins.op == kTexLod) {
            const Q lod = fetch(ins.src[2], 0);
            t = flat ? s.textures->sample_lod(unit, a.f[0], a.f[1], lod.f[0])
                : kind == graphics::TextureKind::TextureCubeArray ? s.textures->sample_lod_cube_array(unit, a.f[0], a.f[1], a.f[2], a.f[3], lod.f[0])
                                                                   : s.textures->sample_lod_volume(unit, a.f[0], a.f[1], a.f[2], lod.f[0]);
          } else {
            uint32_t w = 0, h = 0, d = 1, levels = 0;
            if (s.textures->size_volume(unit, bits_of(a.f[0]), &w, &h, &d, &levels) && bits_of(a.f[0]) < levels) {
              if (kind == graphics::TextureKind::TextureCube || kind == graphics::TextureKind::Texture2DMS || flat) d = 0;   // (what resinfo leaves in the third component for the kinds with no depth)
              const uint32_t mode = ins.control;
              t = mode == 2 ? graphics::Vec4{from_bits(w), from_bits(h), from_bits(d), from_bits(levels)}
                            : mode == 1 ? graphics::Vec4{1.0f / static_cast<float>(w), 1.0f / static_cast<float>(h), d ? 1.0f / static_cast<float>(d) : 0.0f, 1.0f / static_cast<float>(levels)}
                                        : graphics::Vec4{static_cast<float>(w), static_cast<float>(h), static_cast<float>(d), static_cast<float>(levels)};
            }
          }
          const float texel[4] = {t.x, t.y, t.z, t.w};
          b = {{texel[ins.tex_swizzle[0]], texel[ins.tex_swizzle[1]], texel[ins.tex_swizzle[2]], texel[ins.tex_swizzle[3]]}};
        }
        store(ins.dst, b);
        break;
      }
      case kF32ToF16: for (int i = 0; i < 4; ++i) r.f[i] = from_bits(graphics::float_to_half(a.f[i])); store(ins.dst, r); break;
      case kF16ToF32: for (int i = 0; i < 4; ++i) r.f[i] = graphics::half_to_float(static_cast<uint16_t>(bits_of(a.f[i]) & 0xFFFFu)); store(ins.dst, r); break;
      case kDAdd: case kDMul: case kDDiv: case kDFma: case kDRcp: case kDMin: case kDMax: case kDMov: case kDMovc: {
        // doubles: the pairs the destination has in its mask (x y and / or z w)
        if (ins.src_count > 1) b = fetch(ins.src[1], 0);
        if (ins.src_count > 2) c = fetch(ins.src[2], 0);
        auto pair_of = [](const Q& q, uint32_t k) { return __builtin_bit_cast(double, uint64_t{bits_of(q.f[2 * k])} | uint64_t{bits_of(q.f[2 * k + 1])} << 32); };
        for (uint32_t k = 0; k < 2; ++k) {
          if ((ins.dst.mask >> (2 * k) & 3) != 3) continue;
          double x = pair_of(a, k), y = ins.src_count > 1 ? pair_of(b, k) : 0.0, z = ins.src_count > 2 ? pair_of(c, k) : 0.0, v = 0.0;
          switch (ins.op) {
            case kDAdd: v = x + y; break;
            case kDMul: v = x * y; break;
            case kDDiv: v = x / y; break;
            case kDFma: v = x * y + z; break;
            case kDRcp: v = 1.0 / x; break;
            case kDMin: v = (x != x) ? y : (y != y) ? x : (x < y ? x : y); break;
            case kDMax: v = (x != x) ? y : (y != y) ? x : (x > y ? x : y); break;
            case kDMov: v = x; break;
            default: v = (bits_of(a.f[2 * k]) | bits_of(a.f[2 * k + 1])) != 0 ? y : z; break;   // dmovc: the condition is the pair's own bits, taken from the first source
          }
          const uint64_t bits = __builtin_bit_cast(uint64_t, v);
          r.f[2 * k] = from_bits(static_cast<uint32_t>(bits)), r.f[2 * k + 1] = from_bits(static_cast<uint32_t>(bits >> 32));
        }
        store(ins.dst, r);
        break;
      }
      case kDEq: case kDGe: case kDLt: case kDNe: case kDToF: case kDToI: case kDToU: {
        // the result is a 32-bit value in component k for the double of the operand's pair k
        b = ins.src_count > 1 ? fetch(ins.src[1], 0) : b;
        auto pair_of = [](const Q& q, uint32_t k) { return __builtin_bit_cast(double, uint64_t{bits_of(q.f[2 * k])} | uint64_t{bits_of(q.f[2 * k + 1])} << 32); };
        for (uint32_t k = 0; k < 2; ++k) {
          if (!(ins.dst.mask >> k & 1)) continue;
          const double x = pair_of(a, k), y = ins.src_count > 1 ? pair_of(b, k) : 0.0;
          switch (ins.op) {
            case kDEq: r.f[k] = from_bits(x == y ? 0xFFFFFFFFu : 0u); break;
            case kDGe: r.f[k] = from_bits(x >= y ? 0xFFFFFFFFu : 0u); break;
            case kDLt: r.f[k] = from_bits(x < y ? 0xFFFFFFFFu : 0u); break;
            case kDNe: r.f[k] = from_bits(x != y ? 0xFFFFFFFFu : 0u); break;
            case kDToF: r.f[k] = static_cast<float>(x); break;
            case kDToI: r.f[k] = from_bits(x != x ? 0u : x >= 2147483647.0 ? 0x7FFFFFFFu : x <= -2147483648.0 ? 0x80000000u : static_cast<uint32_t>(static_cast<int32_t>(x))); break;
            default: r.f[k] = from_bits(x != x || x <= 0.0 ? 0u : x >= 4294967295.0 ? 0xFFFFFFFFu : static_cast<uint32_t>(x)); break;
          }
        }
        store(ins.dst, r);
        break;
      }
      case kFToD: case kIToD: case kUToD: {
        // the pair k of the destination from the source's component k
        for (uint32_t k = 0; k < 2; ++k) {
          if ((ins.dst.mask >> (2 * k) & 3) != 3) continue;
          const double v = ins.op == kFToD ? static_cast<double>(a.f[k]) : ins.op == kIToD ? static_cast<double>(__builtin_bit_cast(int32_t, a.f[k])) : static_cast<double>(bits_of(a.f[k]));
          const uint64_t bits = __builtin_bit_cast(uint64_t, v);
          r.f[2 * k] = from_bits(static_cast<uint32_t>(bits)), r.f[2 * k + 1] = from_bits(static_cast<uint32_t>(bits >> 32));
        }
        store(ins.dst, r);
        break;
      }
      case kTexCompare: {
        // sample_c / sample_c_lz: the sampler's comparison of the reference with the texels around the coordinate, filtered (ITextureSet::sample_compare); control 1: level zero
        b = {{0, 0, 0, 0}};
        const uint32_t unit = ins.src[1].number;
        if (s.textures && unit < graphics::kMaxTextureUnits) {
          // (an offset moves the point by whole texels of the base level: the textures compared - depth buffers - have that one)
          float u = a.f[0], v = a.f[1];
          uint32_t w = 0, h = 0, levels = 0;
          if ((ins.texel_offset[0] || ins.texel_offset[1]) && s.textures->size(unit, 0, &w, &h, &levels) && w && h)
            u += static_cast<float>(ins.texel_offset[0]) / static_cast<float>(w), v += static_cast<float>(ins.texel_offset[1]) / static_cast<float>(h);
          const float value = s.textures->sample_compare(unit, u, v, a.f[2], fetch(ins.src[2], 0).f[0], (ins.control & 1) != 0);
          b = {{value, value, value, value}};
        }
        store(ins.dst, b);
        break;
      }
      case kTexGather: {
        // The four texels of the bilinear footprint of (u, v), component `control` of each: x (i0, j0 + 1), y (i1, j0 + 1), z (i1, j0), w (i0, j0). Each is looked up by a filtered sample at
        // the middle of its texel, so that the sampler's address mode (wrap, clamp, mirror) does what it does for any other lookup.
        b = {{0, 0, 0, 0}};
        const uint32_t unit = ins.src[1].number;
        uint32_t w = 0, h = 0, depth = 1, levels = 0;
        const graphics::TextureKind kind = unit < graphics::kMaxTextureUnits ? texture_kind_[unit] : graphics::TextureKind::Texture2D;
        if (s.textures && unit < graphics::kMaxTextureUnits && s.textures->size_volume(unit, 0, &w, &h, &depth, &levels) && w && h) {
          const float fw = static_cast<float>(w), fh = static_cast<float>(h);
          // (a cube: the direction picks a face and a place on it; the taps are looked up by the directions of their texel middles, kept on the face)
          int face = 0;
          float u = a.f[0], v = a.f[1];
          // (the face, and the place on it in 0..1, a direction names)
          auto project = [](float d0, float d1, float d2, int* f, float* pu, float* pv) {
            const float ax = d0 < 0 ? -d0 : d0, ay = d1 < 0 ? -d1 : d1, az = d2 < 0 ? -d2 : d2;
            float major, sc, tc;
            if (ax >= ay && ax >= az) *f = d0 < 0, major = ax, sc = d0 < 0 ? d2 : -d2, tc = -d1;
            else if (ay >= az) *f = 2 + (d1 < 0), major = ay, sc = d0, tc = d1 < 0 ? -d2 : d2;
            else *f = 4 + (d2 < 0), major = az, sc = d2 < 0 ? -d0 : d0, tc = -d1;
            if (major == 0) major = 1;
            *pu = 0.5f * (sc / major + 1.0f), *pv = 0.5f * (tc / major + 1.0f);
          };
          // (the direction of the point (sn, tn) of a face's plane, each in -1 .. 1 on the face and beyond it outside)
          auto direction = [](int f, float sn, float tn, float* d) {
            switch (f) {
              case 0: d[0] = 1, d[1] = -tn, d[2] = -sn; break;
              case 1: d[0] = -1, d[1] = -tn, d[2] = sn; break;
              case 2: d[0] = sn, d[1] = 1, d[2] = tn; break;
              case 3: d[0] = sn, d[1] = -1, d[2] = -tn; break;
              case 4: d[0] = sn, d[1] = -tn, d[2] = 1; break;
              default: d[0] = -sn, d[1] = -tn, d[2] = -1; break;
            }
          };
          const bool cube = kind == graphics::TextureKind::TextureCube || kind == graphics::TextureKind::TextureCubeArray;   // (a cube array's cube: the coordinate's w)
          if (cube) project(a.f[0], a.f[1], a.f[2], &face, &u, &v);
          // (an offset moves the footprint by whole texels: a register's x and y as integers, or the instruction's own)
          float offset_x = static_cast<float>(ins.texel_offset[0]), offset_y = static_cast<float>(ins.texel_offset[1]);
          uint32_t next = 2;
          if (ins.control & 8) {
            const Q o = fetch(ins.src[next++], 0);
            offset_x = static_cast<float>(__builtin_bit_cast(int32_t, o.f[0])), offset_y = static_cast<float>(__builtin_bit_cast(int32_t, o.f[1]));
          }
          const bool compare = (ins.control & 4) != 0;
          const float reference = compare ? fetch(ins.src[next], 0).f[0] : 0.0f;
          const float x = floor_(u * fw - 0.5f) + offset_x, y = floor_(v * fh - 0.5f) + offset_y;
          const float xs[4] = {x, x + 1, x + 1, x}, ys[4] = {y + 1, y + 1, y, y};
          for (uint32_t k = 0; k < 4; ++k) {
            float tx = xs[k], ty = ys[k];
            graphics::Vec4 t;
            if (cube) {
              // (a tap off the face is on the neighbour that the extended plane leads to: the texel that direction names there, as on the hardware)
              int tap_face = face;
              float d[3];
              if (tx < 0 || tx > fw - 1 || ty < 0 || ty > fh - 1) {
                direction(face, 2.0f * (tx + 0.5f) / fw - 1.0f, 2.0f * (ty + 0.5f) / fh - 1.0f, d);
                float pu, pv;
                project(d[0], d[1], d[2], &tap_face, &pu, &pv);
                tx = floor_(pu * fw), ty = floor_(pv * fh);
              }
              tx = tx < 0 ? 0 : tx > fw - 1 ? fw - 1 : tx, ty = ty < 0 ? 0 : ty > fh - 1 ? fh - 1 : ty;
              direction(tap_face, 2.0f * (tx + 0.5f) / fw - 1.0f, 2.0f * (ty + 0.5f) / fh - 1.0f, d);
              t = kind == graphics::TextureKind::TextureCubeArray ? s.textures->sample_lod_cube_array(unit, d[0], d[1], d[2], a.f[3], 0.0f) : s.textures->sample_lod_volume(unit, d[0], d[1], d[2], 0.0f);
            } else if (kind == graphics::TextureKind::Texture2DArray) {
              t = s.textures->sample_lod_volume(unit, (tx + 0.5f) / fw, (ty + 0.5f) / fh, a.f[2], 0.0f);
            } else {
              t = s.textures->sample_lod(unit, (tx + 0.5f) / fw, (ty + 0.5f) / fh, 0.0f);
            }
            const float texel[4] = {t.x, t.y, t.z, t.w};
            b.f[k] = compare ? (graphics::compare_holds(s.textures->compare_op(unit), reference, t.x) ? 1.0f : 0.0f) : texel[ins.control & 3];
          }
        }
        store(ins.dst, b);
        break;
      }
      case kTexGrad: case kTexBias: case kTexQueryLod: {
        // sample_d (the gradients are given) and sample_b (they are the quad's differences of the coordinate): the level is log2 of the longer of the two gradients in texels, plus the bias
        b = {{0, 0, 0, 0}};
        const uint32_t unit = ins.src[1].number;
        uint32_t w = 0, h = 0, levels = 0;
        if (s.textures && unit < graphics::kMaxTextureUnits && s.textures->size(unit, 0, &w, &h, &levels) && w && h) {
          Q gx, gy;
          float bias = 0.0f;
          if (ins.op == kTexGrad) {
            gx = fetch(ins.src[2], 0), gy = fetch(ins.src[3], 0);
          } else {
            if (s.capture_at == pc - 1) {
              s.captured = a;
              return;
            }
            gx = quad_difference(a, pc - 1, false, false), gy = quad_difference(a, pc - 1, true, false);
            if (ins.op == kTexBias) bias = fetch(ins.src[2], 0).f[0];
            if (feedback) s.textures->begin_feedback(feedback_clamp);
          }
          const float fw = static_cast<float>(w), fh = static_cast<float>(h);
          const float lx = sqrt_(gx.f[0] * gx.f[0] * fw * fw + gx.f[1] * gx.f[1] * fh * fh), ly = sqrt_(gy.f[0] * gy.f[0] * fw * fw + gy.f[1] * gy.f[1] * fh * fh);
          const float rho = lx > ly ? lx : ly;
          const float lod = (rho > 0.0f ? static_cast<float>(fmath::ln(rho) * 1.4426950408889634) : -126.0f) + bias;
          graphics::Vec4 t;
          if (ins.op == kTexQueryLod) {
            const float top = static_cast<float>(levels - 1);
            t = {lod < 0.0f ? 0.0f : lod > top ? top : lod, lod, 0.0f, 0.0f};
          } else {
            t = s.textures->sample_lod(unit, a.f[0], a.f[1], lod);
          }
          const float texel[4] = {t.x, t.y, t.z, t.w};
          b = {{texel[ins.tex_swizzle[0]], texel[ins.tex_swizzle[1]], texel[ins.tex_swizzle[2]], texel[ins.tex_swizzle[3]]}};
        }
        store(ins.dst, b);
        break;
      }
      case kTexKill: {
        const Q t = fetch(ins.src[0], 0);
        if (t.f[0] < 0 || t.f[1] < 0 || t.f[2] < 0) {
          s.killed = true;
          return;
        }
        break;
      }
      default: break;
    }
    if (feedback) {
      // (sample_b of a texture of no size never began: end_feedback then reports what an empty lookup read - nothing unmapped)
      const bool mapped = s.textures->end_feedback();
      if (ins.status.mask) store(ins.status, splat(from_bits(mapped ? 1u : 0u)));
    } else if (ins.feedback && ins.status.mask && !own_feedback) {
      store(ins.status, splat(from_bits(1u)));   // (no textures, or a neighbour's run: nothing was read)
    }
    if (ins.op == kElse) pc = ins.target;   // reached by running through the true branch: leave the construct
  }
}

// --- Waves (WaveRunner) ------------------------------------------------------------------------------------------------------------------------------------------
//
// Shader Model 6's wave operations read the other lanes of the shader's wave. The interpreter runs one invocation at a time, so a program with them runs the lanes of a wave together:
// each lane runs until it stops before a wave operation, a derivative or a loop's end (or ends, or reaches a barrier), and then the stopped lane with the lowest instruction goes on,
// together with every lane stopped at the same instruction (for a wave operation: at the same site - the DXIL instruction it came from). The program's flow control is structured
// (if / else / endif and loops whose back edge is their end), so the lowest stopped instruction is the next one a SIMD machine that runs the wave in step, with a mask of the lanes
// that take each branch, would come to; and the lanes that leave a loop wait after it for those still in it, as a reconverging machine's do. A lane that ends, or returns early, is
// inactive from then on. The lanes at the instruction are the ones it reads: the active lanes are those of them that are not helpers (a pixel shader's uncovered and discarded
// pixels), and the quad operations and derivatives read the helpers too.
//
// The waves: a pixel shader's is the 2 x 2 quad of the pixel (lane = corner: x & 1 | (y & 1) << 1; each covered pixel runs the whole quad, its own lane writing, the others with no
// stores), a compute shader's 32 threads of its group in SV_GroupIndex order (lane = index % 32), every other stage's a wave of kWaveLanesOther lanes with the one invocation active
// (lane 0). The results do not depend on the order the lanes are run in or on the machine: every reduction is taken in lane order.

namespace {

bool lane_condition(const Q& q) { return bits_of(q.f[0]) != 0; }
float mask_of(bool t) { return from_bits(t ? 0xFFFFFFFFu : 0u); }
uint64_t pair_of(const Q& q, uint32_t k) { return uint64_t{bits_of(q.f[2 * k])} | uint64_t{bits_of(q.f[2 * k + 1])} << 32; }
void set_pair(Q* q, uint32_t k, uint64_t v) {
  q->f[2 * k] = from_bits(static_cast<uint32_t>(v));
  q->f[2 * k + 1] = from_bits(static_cast<uint32_t>(v >> 32));
}
// (a minimum or maximum of floats as HLSL's: a NaN operand gives the other)
float float_pick(float a, float b, bool max) {
  if (a != a) return b;
  if (b != b) return a;
  return max ? (a > b ? a : b) : (a < b ? a : b);
}
double double_pick(double a, double b, bool max) {
  if (a != a) return b;
  if (b != b) return a;
  return max ? (a > b ? a : b) : (a < b ? a : b);
}
// The identity of a reduction, and one step of it, on a 32-bit component's bits and on a 64-bit pair's.
uint32_t identity32(uint8_t type, uint8_t op) {
  switch (op) {
    case kWaveSum: case kWaveOr: case kWaveXor: return 0;
    case kWaveProduct: return type == kWaveF32 ? bits_of(1.0f) : 1u;
    case kWaveAnd: return 0xFFFFFFFFu;
    case kWaveMin: return type == kWaveF32 ? 0x7F800000u : type == kWaveI32 ? 0x7FFFFFFFu : 0xFFFFFFFFu;
    default: return type == kWaveF32 ? 0xFF800000u : type == kWaveI32 ? 0x80000000u : 0u;   // (max)
  }
}
uint32_t step32(uint8_t type, uint8_t op, uint32_t acc, uint32_t v) {
  const float fa = from_bits(acc), fv = from_bits(v);
  const int32_t ia = static_cast<int32_t>(acc), iv = static_cast<int32_t>(v);
  switch (op) {
    case kWaveSum: return type == kWaveF32 ? bits_of(fa + fv) : acc + v;
    case kWaveProduct: return type == kWaveF32 ? bits_of(fa * fv) : acc * v;
    case kWaveMin: return type == kWaveF32 ? bits_of(float_pick(fa, fv, false)) : type == kWaveI32 ? static_cast<uint32_t>(ia < iv ? ia : iv) : (acc < v ? acc : v);
    case kWaveMax: return type == kWaveF32 ? bits_of(float_pick(fa, fv, true)) : type == kWaveI32 ? static_cast<uint32_t>(ia > iv ? ia : iv) : (acc > v ? acc : v);
    case kWaveAnd: return acc & v;
    case kWaveOr: return acc | v;
    default: return acc ^ v;
  }
}
uint64_t identity64(uint8_t type, uint8_t op) {
  switch (op) {
    case kWaveSum: case kWaveOr: case kWaveXor: return 0;
    case kWaveProduct: return type == kWaveF64 ? __builtin_bit_cast(uint64_t, 1.0) : 1u;
    case kWaveAnd: return ~uint64_t{0};
    case kWaveMin: return type == kWaveF64 ? 0x7FF0000000000000ull : type == kWaveI64 ? 0x7FFFFFFFFFFFFFFFull : ~uint64_t{0};
    default: return type == kWaveF64 ? 0xFFF0000000000000ull : type == kWaveI64 ? 0x8000000000000000ull : 0u;
  }
}
uint64_t step64(uint8_t type, uint8_t op, uint64_t acc, uint64_t v) {
  const double da = __builtin_bit_cast(double, acc), dv = __builtin_bit_cast(double, v);
  const int64_t ia = static_cast<int64_t>(acc), iv = static_cast<int64_t>(v);
  switch (op) {
    case kWaveSum: return type == kWaveF64 ? __builtin_bit_cast(uint64_t, da + dv) : acc + v;
    case kWaveProduct: return type == kWaveF64 ? __builtin_bit_cast(uint64_t, da * dv) : acc * v;
    case kWaveMin: return type == kWaveF64 ? __builtin_bit_cast(uint64_t, double_pick(da, dv, false)) : type == kWaveI64 ? static_cast<uint64_t>(ia < iv ? ia : iv) : (acc < v ? acc : v);
    case kWaveMax: return type == kWaveF64 ? __builtin_bit_cast(uint64_t, double_pick(da, dv, true)) : type == kWaveI64 ? static_cast<uint64_t>(ia > iv ? ia : iv) : (acc > v ? acc : v);
    case kWaveAnd: return acc & v;
    case kWaveOr: return acc | v;
    default: return acc ^ v;
  }
}
// Whether two lanes' values are equal: floats as floats (a NaN equals nothing; -0 equals 0), integers by their bits.
bool equal32(uint8_t type, uint32_t a, uint32_t b) { return type == kWaveF32 ? from_bits(a) == from_bits(b) : a == b; }
bool equal64(uint8_t type, uint64_t a, uint64_t b) { return type == kWaveF64 ? __builtin_bit_cast(double, a) == __builtin_bit_cast(double, b) : a == b; }

constexpr uint32_t kMaxWaveLanes = 128;   // (a lane mask is four words)

}  // namespace

void D3d9Program::wave_compute(const Instruction& ins, ArrayView<State* const> group) {
  const uint8_t type = ins.control & 0xF, op = ins.control >> 4;
  const bool wide = type == kWaveF64 || type == kWaveI64 || type == kWaveU64;
  // The active lanes: those of the group that are not helpers.
  uint32_t active[4] = {};
  const State* first_active = nullptr;
  for (const State* l : group) {
    if (l->wave_helper || l->wave_lane >= kMaxWaveLanes) continue;
    active[l->wave_lane / 32] |= 1u << (l->wave_lane % 32);
    if (!first_active || l->wave_lane < first_active->wave_lane) first_active = l;
  }
  auto lane_at = [&](uint32_t lane) -> const State* {   // (a lane of the group: one at this instruction, helper or not)
    for (const State* l : group)
      if (l->wave_lane == lane) return l;
    return nullptr;
  };
  auto is_active = [&](uint32_t lane) { return lane < kMaxWaveLanes && (active[lane / 32] >> (lane % 32) & 1) != 0; };
  // A reduction over the active lanes `take` says, in lane order, of component c (32-bit) or pair c (64-bit) of source 0: in x (a pair: x y).
  auto reduce = [&](auto take, uint32_t c) {
    Q r = {{0, 0, 0, 0}};
    if (wide) {
      uint64_t acc = identity64(type, op);
      for (uint32_t lane = 0; lane < kMaxWaveLanes; ++lane)
        if (is_active(lane) && take(lane)) acc = step64(type, op, acc, pair_of(lane_at(lane)->wave_in[0], c));
      set_pair(&r, 0, acc);
      return r;
    }
    uint32_t acc = identity32(type, op);
    for (uint32_t lane = 0; lane < kMaxWaveLanes; ++lane)
      if (is_active(lane) && take(lane)) acc = step32(type, op, acc, bits_of(lane_at(lane)->wave_in[0].f[c]));
    r.f[0] = from_bits(acc);
    return r;
  };
  // Each component (or pair) of the result made by `per` from that component (pair) of the sources.
  auto per_component = [&](auto per) {
    Q r = {{0, 0, 0, 0}};
    if (wide) {
      for (uint32_t k = 0; k < 2; ++k) set_pair(&r, k, pair_of(per(k), 0));
    } else {
      for (uint32_t c = 0; c < 4; ++c) r.f[c] = per(c).f[0];
    }
    return r;
  };
  auto count = [&](auto take) {
    uint32_t n = 0;
    for (const State* l : group)
      if (is_active(l->wave_lane) && !l->wave_helper && lane_condition(l->wave_in[0]) && take(*l)) ++n;
    return n;
  };
  auto in_mask = [](const Q& mask, uint32_t lane) { return lane < kMaxWaveLanes && (bits_of(mask.f[lane / 32]) >> (lane % 32) & 1) != 0; };
  for (State* s : group) {
    const uint32_t me = s->wave_lane;
    Q r = {{0, 0, 0, 0}};
    switch (ins.op) {
      case kWaveIsFirstLane: r = splat(mask_of(first_active && first_active->wave_lane == me)); break;
      case kWaveLaneIndex: r = splat(from_bits(me)); break;
      case kWaveLaneCount: r = splat(from_bits(s->wave_size)); break;
      case kWaveAnyTrue: case kWaveAllTrue: {
        bool any = false, all = true;
        for (const State* l : group) {
          if (l->wave_helper) continue;
          if (lane_condition(l->wave_in[0])) any = true;
          else all = false;
        }
        r = splat(mask_of(ins.op == kWaveAnyTrue ? any : all));
        break;
      }
      case kWaveBallot: case kWaveMatch: {
        uint32_t bits[4] = {};
        for (const State* l : group) {
          if (!is_active(l->wave_lane)) continue;
          bool take;
          if (ins.op == kWaveBallot) take = lane_condition(l->wave_in[0]);
          else take = wide ? pair_of(l->wave_in[0], 0) == pair_of(s->wave_in[0], 0) : bits_of(l->wave_in[0].f[0]) == bits_of(s->wave_in[0].f[0]);   // (match: by the bits)
          if (take) bits[l->wave_lane / 32] |= 1u << (l->wave_lane % 32);
        }
        for (uint32_t k = 0; k < 4; ++k) r.f[k] = from_bits(bits[k]);
        break;
      }
      case kWaveAllEqual: {
        // (one word per component - per pair of a 64-bit value, in both of its components)
        for (uint32_t c = 0; c < (wide ? 2u : 4u); ++c) {
          bool same = true;
          for (const State* l : group) {
            if (!is_active(l->wave_lane) || !first_active) continue;
            if (wide ? !equal64(type, pair_of(l->wave_in[0], c), pair_of(first_active->wave_in[0], c)) : !equal32(type, bits_of(l->wave_in[0].f[c]), bits_of(first_active->wave_in[0].f[c]))) same = false;
          }
          if (wide) r.f[2 * c] = r.f[2 * c + 1] = mask_of(same);
          else r.f[c] = mask_of(same);
        }
        break;
      }
      case kWaveReadLaneAt: case kWaveReadFirst: case kQuadReadLaneAt: case kQuadReadAcross: {
        const State* from = nullptr;
        if (ins.op == kWaveReadFirst) from = first_active;
        else if (ins.op == kWaveReadLaneAt) from = lane_at(bits_of(s->wave_in[1].f[0]));
        else if (ins.op == kQuadReadLaneAt) from = lane_at((me & ~3u) | (bits_of(s->wave_in[1].f[0]) & 3u));
        else from = lane_at(me ^ op);
        if (from) r = from->wave_in[0];   // (a lane that is not here: zero)
        break;
      }
      case kWaveActive: r = per_component([&](uint32_t c) { return reduce([](uint32_t) { return true; }, c); }); break;
      case kWavePrefix: r = per_component([&](uint32_t c) { return reduce([&](uint32_t lane) { return lane < me; }, c); }); break;
      case kWaveMultiPrefix: r = per_component([&](uint32_t c) { return reduce([&](uint32_t lane) { return lane < me && in_mask(s->wave_in[1], lane); }, c); }); break;
      case kWaveCountBits: r = splat(from_bits(count([](const State&) { return true; }))); break;
      case kWavePrefixCountBits: r = splat(from_bits(count([&](const State& l) { return l.wave_lane < me; }))); break;
      case kWaveMultiPrefixCountBits: r = splat(from_bits(count([&](const State& l) { return l.wave_lane < me && in_mask(s->wave_in[1], l.wave_lane); }))); break;
      case kQuadAny: case kQuadAll: {
        bool any = false, all = true;
        for (const State* l : group) {
          if ((l->wave_lane >> 2) != (me >> 2)) continue;
          if (lane_condition(l->wave_in[0])) any = true;
          else all = false;
        }
        r = splat(mask_of(ins.op == kQuadAny ? any : all));
        break;
      }
      default: break;
    }
    s->wave_out = r;
  }
}

void D3d9Program::run_wave(ArrayView<State* const> lanes) const {
  const uint64_t end = code_.count();
  auto run = [&](State& s, uint64_t from) {
    s.wave_stop = false;
    s.at_barrier = false;
    execute(s, from, end);
    if (!s.wave_stop && !s.at_barrier) s.wave_done = true;
  };
  for (State* s : lanes) {
    s->wave_mode = true;
    s->wave_resume = false;
    s->wave_done = false;
    s->wave_steps = 0;
    run(*s, s->wave_start);
  }
  // (a program that never ends stops after as many rounds as one run may take steps, as a lane's run does)
  for (uint32_t round = 0; round < kMaxSteps; ++round) {
    // The lowest stopped lane outside the copies of return blocks; when every stopped lane is in one, the one earliest in its copy: a lane in a copy runs nothing but the copy
    // until it ends, so the others never meet it before, and the copies of one block are the same instructions (Instruction::tail).
    const State* lowest = nullptr;
    for (const State* s : lanes)
      if (s->wave_stop && !code_[s->wave_pc].tail && (!lowest || s->wave_pc < lowest->wave_pc)) lowest = s;
    const bool in_tail = !lowest;
    if (in_tail)
      for (const State* s : lanes)
        if (s->wave_stop && (!lowest || code_[s->wave_pc].tail_at < code_[lowest->wave_pc].tail_at)) lowest = s;
    if (!lowest) return;
    const Instruction& at = code_[lowest->wave_pc];
    const bool wave_op = at.op >= kWaveFirst && at.op <= kWaveLast;
    // The group: the lanes stopped at the instruction (in a copy: at that instruction of any copy of the block).
    State* group_memory[kMaxWaveLanes];
    uint32_t n = 0;
    for (State* s : lanes) {
      if (!s->wave_stop || n == kMaxWaveLanes) continue;
      const Instruction& other = code_[s->wave_pc];
      if (in_tail ? (other.tail == at.tail && other.tail_at == at.tail_at) : s->wave_pc == lowest->wave_pc) group_memory[n++] = s;
    }
    const ArrayView<State* const> group(group_memory, n);
    if (wave_op) {
      wave_compute(at, group);
    } else if (at.op != kLoopEnd) {
      // (a derivative, or a lookup whose level comes from them: the values of the lanes of each quad that are here)
      for (State* s : group) {
        s->quad_have = 0;
        for (const State* l : group)
          if ((l->wave_lane >> 2) == (s->wave_lane >> 2)) {
            s->quad[l->wave_lane & 3] = l->wave_in[0];
            s->quad_have = static_cast<uint8_t>(s->quad_have | (1u << (l->wave_lane & 3)));
          }
      }
    }
    for (State* s : group) {
      s->wave_resume = true;
      run(*s, s->wave_pc);
    }
  }
  for (State* s : lanes) s->wave_stop = false, s->wave_done = true;
}

void D3d9Program::run_vertex(const graphics::Vec4* attributes, const uint8_t* constants, graphics::ShaderIo* out) const { run_vertex_ex(attributes, constants, graphics::VertexContext(), out); }

void D3d9Program::run_vertex_ex(const graphics::Vec4* attributes, const uint8_t* constants, const graphics::VertexContext& context, graphics::ShaderIo* out) const {
  State s = {};
  s.attributes = attributes;
  s.constants = constants;
  s.sys[kSysVertexId].f[0] = from_bits(context.vertex_id);
  s.sys[kSysInstanceId].f[0] = from_bits(context.instance_id);
  s.sys[kSysViewId].f[0] = from_bits(context.view_id);
  s.storage = context.storage;
  s.images = context.images;
  s.textures = context.textures;
  execute(s);
  out->position = {s.pos.f[0], -s.pos.f[1], s.pos.f[2], s.pos.f[3]};   // (Direct3D's +Y up to the device's +Y down)
  for (uint32_t i = 0; i < graphics::kMaxVaryings; ++i) out->varying[i] = {s.var[i].f[0], s.var[i].f[1], s.var[i].f[2], s.var[i].f[3]};
  out->layer = layer_out(s.layer.f, s.viewport.f);         // (SV_RenderTargetArrayIndex and SV_ViewportArrayIndex of a vertex shader: 0 when it writes neither)
  out->viewport = viewport_out(s.layer.f, s.viewport.f);
  out->shading_rate = bits_of(s.shading_rate.f[0]);
  out->point_size = s.point_size.f[0];
  distances_out(s, out->distance);
}

bool D3d9Program::run_fragment(const graphics::Vec4* varyings, const uint8_t* constants, const graphics::ITextureSet* textures, graphics::Vec4* color) const {
  return run_fragment_ex(varyings, graphics::FragmentContext(), constants, textures, color);
}

bool D3d9Program::run_fragment_ex(const graphics::Vec4* varyings, const graphics::FragmentContext& context, const uint8_t* constants, const graphics::ITextureSet* textures,
                                  graphics::Vec4* color) const {
  if (uses_wave_) return run_fragment_wave(varyings, context, constants, textures, color);
  State s = {};
  s.varyings = varyings;
  s.constants = constants;
  s.textures = textures;
  s.sys[kSysPosition] = {{context.position.x, context.position.y, context.position.z, context.position.w}};
  s.sys[kSysFrontFacing].f[0] = from_bits(context.front_facing ? 0xFFFFFFFFu : 0u);
  s.sys[kSysPrimitiveId].f[0] = from_bits(context.primitive_id);
  s.sys[kSysViewId].f[0] = from_bits(context.view_id);
  s.sys[kSysShadingRate].f[0] = from_bits(context.shading_rate);
  s.sys[kSysHelperLane].f[0] = from_bits(context.helper ? 0xFFFFFFFFu : 0u);
  s.sys[kSysBarycentrics] = {{context.barycentrics.x, context.barycentrics.y, context.barycentrics.z, 0.0f}};
  s.sys[kSysBarycentricsLinear] = {{context.barycentrics_linear.x, context.barycentrics_linear.y, context.barycentrics_linear.z, 0.0f}};
  s.sys[kSysSampleIndex].f[0] = from_bits(context.sample_index);
  s.sys[kSysCoverage].f[0] = from_bits(context.coverage);
  s.sys[kSysInnerCoverage].f[0] = from_bits(context.inner_coverage ? 1u : 0u);
  s.sys[kSysPointCoord] = {{context.point_x, context.point_y, 0.0f, 0.0f}};
  s.fragment = &context;
  s.storage = context.storage;
  s.images = context.images;
  s.no_stores = context.helper;
  execute(s);
  if (s.killed) return false;
  if (s.coverage_written && context.coverage_out && !context.helper) *context.coverage_out = bits_of(s.coverage_out.f[0]);
  if (writes_depth_ && context.depth_out && !context.helper) *context.depth_out = s.depth_out.f[0];
  for (uint32_t n = 0; n < color_outputs_; ++n) color[n] = {s.color[n].f[0], s.color[n].f[1], s.color[n].f[2], s.color[n].f[3]};
  return true;
}

// A pixel shader with wave operations: the four lanes of the pixel's quad run together (WaveRunner), the pixel's own writing, the others - at their corners' centres, extended
// out of the primitive - writing nothing; the corners the primitive does not cover are helpers. Without the quad (points, lines) the pixel is the one lane of its wave.
bool D3d9Program::run_fragment_wave(const graphics::Vec4* varyings, const graphics::FragmentContext& context, const uint8_t* constants, const graphics::ITextureSet* textures,
                                    graphics::Vec4* color) const {
  constexpr uint32_t kLanes = graphics::kWaveLanesPixel;
  struct Memory {
    State lane[kLanes];
    graphics::Vec4 varyings[kLanes][graphics::kMaxVaryings];
  };
  ArrayView<Memory> memory = allocate_view<Memory>(allocator_, 1);
  if (memory.empty()) [[unlikely]] return false;
  Memory& m = *new (memory.data()) Memory();
  const uint32_t own = context.quad_corner & 3;
  State* lanes[kLanes];
  uint32_t count = 0;
  for (uint32_t k = 0; k < kLanes; ++k) {
    if (k != own && !context.quad_fn) continue;
    State& s = m.lane[k];
    graphics::Vec4 position = context.position, bary = context.barycentrics, bary_linear = context.barycentrics_linear;
    const graphics::Vec4* in = varyings;
    bool helper = context.quad_covered_fn ? !context.quad_covered_fn(context.quad_user, k) : k != own;
    if (k == own && !context.quad_covered_fn) helper = false;
    if (k != own) {
      context.quad_fn(context.quad_user, k, m.varyings[k], &position);
      if (context.quad_bary_fn) {
        graphics::Vec4 b[2] = {};
        context.quad_bary_fn(context.quad_user, k, b);
        bary = b[0], bary_linear = b[1];
      }
      in = m.varyings[k];
    }
    s.varyings = in;
    s.constants = constants;
    s.textures = textures;
    s.sys[kSysPosition] = {{position.x, position.y, position.z, position.w}};
    s.sys[kSysFrontFacing].f[0] = from_bits(context.front_facing ? 0xFFFFFFFFu : 0u);
    s.sys[kSysPrimitiveId].f[0] = from_bits(context.primitive_id);
    s.sys[kSysViewId].f[0] = from_bits(context.view_id);
    s.sys[kSysShadingRate].f[0] = from_bits(context.shading_rate);
    s.sys[kSysPointCoord] = {{context.point_x, context.point_y, 0.0f, 0.0f}};   // (a point's lanes: its own place - points have no quad, their derivatives are zero)
    s.sys[kSysHelperLane].f[0] = from_bits((helper || (k == own && context.helper)) ? 0xFFFFFFFFu : 0u);
    s.sys[kSysBarycentrics] = {{bary.x, bary.y, bary.z, 0.0f}};
    s.sys[kSysBarycentricsLinear] = {{bary_linear.x, bary_linear.y, bary_linear.z, 0.0f}};
    s.fragment = &context;
    s.storage = context.storage;
    s.images = context.images;
    s.no_stores = k == own ? context.helper : true;
    s.wave_lane = k;
    s.wave_size = kLanes;
    s.wave_helper = helper;
    s.wave_start = 0;
    lanes[count++] = &s;
  }
  run_wave(ArrayView<State* const>(lanes, count));
  const State& s = m.lane[own];
  const bool kept = !s.killed;
  if (kept) {
    if (writes_depth_ && context.depth_out && !context.helper) *context.depth_out = s.depth_out.f[0];
    for (uint32_t n = 0; n < color_outputs_; ++n) color[n] = {s.color[n].f[0], s.color[n].f[1], s.color[n].f[2], s.color[n].f[3]};
  }
  m.~Memory();
  release_view(allocator_, memory);
  return kept;
}

void D3d9Program::run_hull(const graphics::HullInputData& input, const uint8_t* constants, graphics::HullOutputData* output) const {
  if (stage_ != graphics::ShaderStage::Hull || !output) return;
  State s;
  s.constants = constants;
  // (the vertex shader's positions come with Y down; the hull and domain shaders work in Direct3D's clip space, with Y up: turned over on the way in, here, and on the way out of the domain shader)
  graphics::HullInputData upright = input;
  for (uint32_t k = 0; k < upright.control_points && k < graphics::kMaxPatchControlPoints; ++k) upright.position[k].y = -upright.position[k].y;
  s.hull_in = &upright;
  s.sys[kSysViewId].f[0] = from_bits(input.view_id);
  s.storage = input.storage;
  s.images = input.images;
  s.textures = input.textures;
  // The control point phase once for each output control point, then the fork and join phases (which make the patch constants).
  for (uint32_t cp = 0; cp < tess_output_points_ && cp < graphics::kMaxPatchControlPoints; ++cp) {
    s.sys[kSysOutputControlPointId].f[0] = from_bits(cp);
    s.pos = {{0, 0, 0, 0}};
    for (Q& v : s.var) v = {{0, 0, 0, 0}};
    graphics::ShaderIo& out = output->control_point[cp];
    if (hs_pass_through_) {      // (no control point phase: the input control point as it came, in the hull shader's space)
      out.position = upright.position[cp];
      for (uint32_t i = 0; i < graphics::kMaxVaryings; ++i) out.varying[i] = upright.varying[cp][i];
      for (uint32_t i = 0; i < graphics::kMaxClipDistances; ++i) out.distance[i] = upright.distance[cp][i];
      continue;
    }
    s.distance_reg[0] = s.distance_reg[1] = {{0, 0, 0, 0}};
    execute(s, hs_cp_begin_, hs_cp_end_);
    out.position = {s.pos.f[0], s.pos.f[1], s.pos.f[2], s.pos.f[3]};
    for (uint32_t i = 0; i < graphics::kMaxVaryings; ++i) out.varying[i] = {s.var[i].f[0], s.var[i].f[1], s.var[i].f[2], s.var[i].f[3]};
    distances_out(s, out.distance);
  }
  if (hs_fork_end_ > hs_fork_begin_) execute(s, hs_fork_begin_, hs_fork_end_);
  if (hs_join_end_ > hs_join_begin_) execute(s, hs_join_begin_, hs_join_end_);
  for (uint32_t i = 0; i < graphics::kMaxPatchRegisters; ++i) output->patch[i] = {s.patch_out[i].f[0], s.patch_out[i].f[1], s.patch_out[i].f[2], s.patch_out[i].f[3]};
  for (uint32_t k = 0; k < 4; ++k) output->outer[k] = outer_factor_reg_[k] >= 0 ? s.patch_out[outer_factor_reg_[k]].f[0] : 0.0f;   // (a factor not written culls the patch)
  for (uint32_t k = 0; k < 2; ++k) output->inner[k] = inner_factor_reg_[k] >= 0 ? s.patch_out[inner_factor_reg_[k]].f[0] : 1.0f;      // (an inside factor not written is 1)
}

void D3d9Program::run_domain(const graphics::HullOutputData& patch, float u, float v, float w, const uint8_t* constants, graphics::ShaderIo* out) const {
  if (stage_ != graphics::ShaderStage::Domain || !out) return;
  State s;
  s.constants = constants;
  s.patch_in = &patch;
  s.storage = patch.storage;
  s.images = patch.images;
  s.textures = patch.textures;
  s.sys[kSysDomainLocation] = {{u, v, w, 0.0f}};
  s.sys[kSysViewId].f[0] = from_bits(patch.view_id);
  execute(s);
  out->position = {s.pos.f[0], -s.pos.f[1], s.pos.f[2], s.pos.f[3]};
  for (uint32_t i = 0; i < graphics::kMaxVaryings; ++i) out->varying[i] = {s.var[i].f[0], s.var[i].f[1], s.var[i].f[2], s.var[i].f[3]};
  out->layer = layer_out(s.layer.f, s.viewport.f);
  out->viewport = viewport_out(s.layer.f, s.viewport.f);
  out->point_size = s.point_size.f[0];
  distances_out(s, out->distance);
}

void D3d9Program::run_geometry(const graphics::GeometryInputData& input, const uint8_t* constants, graphics::GeometryOutputData* output) const {
  if (stage_ != graphics::ShaderStage::Geometry || !output) return;
  State s;
  s.constants = constants;
  // The vertex shader's positions come with Y the way the devices want it (down); the shader works in Direct3D's clip space (up), so they are turned over on the way in and out.
  graphics::GeometryInputData upright = input;
  for (graphics::Vec4& p : upright.position) p.y = -p.y;
  s.geometry_in = &upright;
  s.storage = input.storage;
  s.images = input.images;
  s.textures = input.textures;
  s.sys[kSysGsInstanceId].f[0] = from_bits(input.instance_id);
  s.sys[kSysViewId].f[0] = from_bits(input.view_id);
  s.sys[kSysPrimitiveId].f[0] = from_bits(input.primitive_id);
  s.geometry_out = output;
  output->count = 0;
  execute(s);
}

void D3d9Program::run_compute(const graphics::ComputeContext& context, const uint8_t* constants) const {
  if (stage_ != graphics::ShaderStage::Compute) return;
  State s;
  s.constants = constants;
  s.compute = &context;
  s.storage = context.buffers;
  s.textures = context.textures;
  s.images = context.images;
  for (uint32_t k = 0; k < 3; ++k) {
    s.sys[kSysDispatchThreadId].f[k] = from_bits(context.dispatch_id[k]);
    s.sys[kSysGroupId].f[k] = from_bits(context.group_id[k]);
    s.sys[kSysGroupThreadId].f[k] = from_bits(context.thread_id[k]);
  }
  s.sys[kSysGroupIndex].f[0] = from_bits(context.group_index);
  execute(s);
}

// A group of threads that share memory or wait for each other at barriers: every thread has its own registers and runs up to its next barrier (or its end); when all have stopped, they
// all go on. Threads that have finished do not wait for the others. With wave operations the threads of each wave of the group (32 in SV_GroupIndex order) run together (run_wave):
// a program that has no barriers and no shared memory a wave at a time, one that has them a wave after the other up to the barrier.
void D3d9Program::run_compute_group(const graphics::ComputeContext& context, const uint8_t* constants) const {
  if (stage_ != graphics::ShaderStage::Compute) return;
  const uint32_t threads = thread_group_[0] * thread_group_[1] * thread_group_[2];
  if (threads == 0 || threads > graphics::kMaxThreadsPerGroup || (keeps_group() && threads > graphics::kMaxBarrierThreads)) return;
  constexpr uint32_t kWave = graphics::kWaveLanesCompute;
  // The threads whose registers are kept at once: the group's, or (waves only) one wave's.
  const uint32_t kept = keeps_group() ? threads : (threads < kWave ? threads : kWave);
  // The memory: the registers of the threads, where each is to go on, which are done, and the group-shared memories.
  State* states = static_cast<State*>(allocator_.allocate(sizeof(State) * kept));
  ArrayView<uint64_t> resume = allocate_view<uint64_t>(allocator_, kept);
  ArrayView<uint8_t> done = allocate_view<uint8_t>(allocator_, kept);
  ArrayView<uint8_t> shared_memory[graphics::kMaxSharedMemories];
  graphics::ComputeContext group = context;
  bool ok = states && !resume.empty() && !done.empty();
  for (uint32_t k = 0; k < graphics::kMaxSharedMemories && ok; ++k) {
    if (!shared_bytes_[k]) continue;
    shared_memory[k] = allocate_view<uint8_t>(allocator_, shared_bytes_[k]);
    ok = !shared_memory[k].empty();
    if (ok) {
      shared_memory[k].fill(0);
      group.shared[k] = ByteView(shared_memory[k].data(), shared_memory[k].size());
    }
  }
  uint32_t constructed = 0;
  // (the registers of thread i of the group in states[slot])
  auto start_thread = [&](uint32_t slot, uint32_t i) {
    State* s = &states[slot];
    if (slot < constructed) s->~State();
    new (s) State();
    if (slot >= constructed) constructed = slot + 1;
    s->constants = constants;
    s->compute = &group;
    s->storage = group.buffers;
    s->textures = group.textures;
    s->images = group.images;
    const uint32_t tx = i % thread_group_[0], ty = (i / thread_group_[0]) % thread_group_[1], tz = i / (thread_group_[0] * thread_group_[1]);
    const uint32_t id[3] = {tx, ty, tz};
    for (uint32_t k = 0; k < 3; ++k) {
      s->sys[kSysDispatchThreadId].f[k] = from_bits(context.group_id[k] * thread_group_[k] + id[k]);
      s->sys[kSysGroupId].f[k] = from_bits(context.group_id[k]);
      s->sys[kSysGroupThreadId].f[k] = from_bits(id[k]);
    }
    s->sys[kSysGroupIndex].f[0] = from_bits(i);
    s->wave_lane = i % kWave;
    s->wave_size = kWave;
    resume[slot] = 0;
    done[slot] = 0;
  };
  if (ok && uses_wave_ && !keeps_group()) {
    // (waves that never wait for each other: one at a time)
    for (uint32_t first = 0; first < threads; first += kWave) {
      const uint32_t n = threads - first < kWave ? threads - first : kWave;
      State* lanes[kWave];
      for (uint32_t k = 0; k < n; ++k) {
        start_thread(k, first + k);
        lanes[k] = &states[k];
      }
      run_wave(ArrayView<State* const>(lanes, n));
    }
  } else if (ok) {
    for (uint32_t i = 0; i < threads; ++i) start_thread(i, i);
    uint32_t remaining = threads;
    for (uint32_t phase = 0; remaining && phase < 100000; ++phase) {
      if (uses_wave_) {
        // (each wave runs together to the barrier, or its end)
        for (uint32_t first = 0; first < threads; first += kWave) {
          const uint32_t n = threads - first < kWave ? threads - first : kWave;
          State* lanes[kWave];
          uint32_t live = 0;
          for (uint32_t k = 0; k < n; ++k) {
            if (done[first + k]) continue;
            states[first + k].wave_start = resume[first + k];
            lanes[live++] = &states[first + k];
          }
          if (!live) continue;
          run_wave(ArrayView<State* const>(lanes, live));
          for (uint32_t k = 0; k < n; ++k) {
            const uint32_t i = first + k;
            if (done[i]) continue;
            if (states[i].at_barrier) {
              resume[i] = states[i].barrier_pc;
            } else {
              done[i] = 1;
              --remaining;
            }
          }
        }
        continue;
      }
      for (uint32_t i = 0; i < threads; ++i) {
        if (done[i]) continue;
        State& s = states[i];
        s.at_barrier = false;
        execute(s, resume[i], code_.count());
        if (s.at_barrier) {
          resume[i] = s.barrier_pc;
        } else {
          done[i] = 1;
          --remaining;
        }
      }
    }
  }
  for (uint32_t i = 0; i < constructed; ++i) states[i].~State();
  if (states) allocator_.deallocate(states);
  release_view(allocator_, resume);
  release_view(allocator_, done);
  for (ArrayView<uint8_t>& m : shared_memory) release_view(allocator_, m);
}

// --- Trampolines -----------------------------------------------------------------------------------------------------------------------------------------------------

namespace {

constexpr uint32_t kSlots = 128;   // (the programs of a stage that are alive at once, over all processes, on a device that runs them through the interpreter)
const D3d9Program* g_vertex[kSlots];
const D3d9Program* g_fragment[kSlots];
const D3d9Program* g_textured[kSlots];
const D3d9Program* g_vertex_ex[kSlots];
const D3d9Program* g_fragment_ex[kSlots];
const D3d9Program* g_compute[kSlots];
const D3d9Program* g_geometry[kSlots];
const D3d9Program* g_hull[kSlots];
const D3d9Program* g_domain[kSlots];

template <uint32_t N>
void vertex_trampoline(const graphics::Vec4* attributes, const uint8_t* constants, graphics::ShaderIo* out) {
  g_vertex[N]->run_vertex(attributes, constants, out);
}
template <uint32_t N>
bool fragment_trampoline(const graphics::Vec4* varyings, const uint8_t* constants, graphics::Vec4* color) {
  return g_fragment[N]->run_fragment(varyings, constants, nullptr, color);
}
template <uint32_t N>
bool textured_trampoline(const graphics::Vec4* varyings, const uint8_t* constants, const graphics::ITextureSet& textures, graphics::Vec4* color) {
  return g_textured[N]->run_fragment(varyings, constants, &textures, color);
}

template <uint32_t N>
void vertex_ex_trampoline(const graphics::Vec4* attributes, const uint8_t* constants, const graphics::VertexContext& context, graphics::ShaderIo* out) {
  g_vertex_ex[N]->run_vertex_ex(attributes, constants, context, out);
}
template <uint32_t N>
bool fragment_ex_trampoline(const graphics::Vec4* varyings, const graphics::FragmentContext& context, const uint8_t* constants, const graphics::ITextureSet& textures, graphics::Vec4* color) {
  return g_fragment_ex[N]->run_fragment_ex(varyings, context, constants, &textures, color);
}

template <uint32_t N>
void compute_trampoline(const graphics::ComputeContext& context, const uint8_t* constants) {
  g_compute[N]->run_compute(context, constants);
}

template <uint32_t N>
void compute_group_trampoline(const graphics::ComputeContext& context, const uint8_t* constants) {
  g_compute[N]->run_compute_group(context, constants);
}

template <uint32_t N>
void geometry_trampoline(const graphics::GeometryInputData& input, const uint8_t* constants, graphics::GeometryOutputData* output) {
  g_geometry[N]->run_geometry(input, constants, output);
}

template <uint32_t N>
void hull_trampoline(const graphics::HullInputData& input, const uint8_t* constants, graphics::HullOutputData* output) {
  g_hull[N]->run_hull(input, constants, output);
}
template <uint32_t N>
void domain_trampoline(const graphics::HullOutputData& patch, float u, float v, float w, const uint8_t* constants, graphics::ShaderIo* out) {
  g_domain[N]->run_domain(patch, u, v, w, constants, out);
}

template <uint32_t... I>
struct Trampolines {
  static constexpr graphics::HullShaderFn hull[sizeof...(I)] = {&hull_trampoline<I>...};
  static constexpr graphics::DomainShaderFn domain[sizeof...(I)] = {&domain_trampoline<I>...};
  static constexpr graphics::GeometryShaderFn geometry[sizeof...(I)] = {&geometry_trampoline<I>...};
  static constexpr graphics::ComputeShaderFn compute[sizeof...(I)] = {&compute_trampoline<I>...};
  static constexpr graphics::ComputeShaderFn compute_group[sizeof...(I)] = {&compute_group_trampoline<I>...};
  static constexpr graphics::VertexShaderFnEx vertex_ex[sizeof...(I)] = {&vertex_ex_trampoline<I>...};
  static constexpr graphics::FragmentShaderFnEx fragment_ex[sizeof...(I)] = {&fragment_ex_trampoline<I>...};
  static constexpr graphics::VertexShaderFn vertex[sizeof...(I)] = {&vertex_trampoline<I>...};
  static constexpr graphics::FragmentShaderFn fragment[sizeof...(I)] = {&fragment_trampoline<I>...};
  static constexpr graphics::TexturedFragmentShaderFn textured[sizeof...(I)] = {&textured_trampoline<I>...};
};
template <uint32_t... I>
constexpr Trampolines<I...> make_trampolines(std::integer_sequence<uint32_t, I...>) {
  return {};
}
constexpr auto kTrampolines = make_trampolines(std::make_integer_sequence<uint32_t, kSlots>());

}  // namespace

NtStatus D3d9Binding::bind(UniquePointer<D3d9Program> program, graphics::ShaderModuleDesc* desc) {
  release();
  if (!program) [[unlikely]] return status::kInvalidParameter;
  if (program->stage() == graphics::ShaderStage::Hull || program->stage() == graphics::ShaderStage::Domain) {
    const bool is_hull = program->stage() == graphics::ShaderStage::Hull;
    const D3d9Program** table = is_hull ? g_hull : g_domain;
    uint32_t slot = 0;
    while (slot < kSlots && table[slot]) ++slot;
    if (slot == kSlots) return status::kInsufficientResources;
    table[slot] = program.get();
    slot_ = static_cast<int32_t>(slot);
    kind_ = is_hull ? 5 : 6;
    desc->stage = program->stage();
    if (is_hull) desc->hull_function = decltype(kTrampolines)::hull[slot];
    else desc->domain_function = decltype(kTrampolines)::domain[slot];
    desc->tess_input_points = program->tess_input_points();
    desc->tess_output_points = program->tess_output_points();
    desc->tess_domain = program->tess_domain();
    desc->tess_partitioning = program->tess_partitioning();
    desc->tess_output = program->tess_output();
    program_ = util::move(program);
    return status::kSuccess;
  }
  if (program->stage() == graphics::ShaderStage::Geometry) {
    uint32_t slot = 0;
    while (slot < kSlots && g_geometry[slot]) ++slot;
    if (slot == kSlots) return status::kInsufficientResources;
    g_geometry[slot] = program.get();
    slot_ = static_cast<int32_t>(slot);
    kind_ = 4;
    desc->stage = graphics::ShaderStage::Geometry;
    desc->geometry_function = decltype(kTrampolines)::geometry[slot];
    desc->geometry_input = program->geometry_input();
    desc->geometry_output = program->geometry_output();
    desc->geometry_max_vertices = program->geometry_max_vertices();
    desc->geometry_instances = program->geometry_instances();
    desc->geometry_streams = program->geometry_streams();
    program_ = util::move(program);
    return status::kSuccess;
  }
  if (program->stage() == graphics::ShaderStage::Compute) {
    uint32_t slot = 0;
    while (slot < kSlots && g_compute[slot]) ++slot;
    if (slot == kSlots) return status::kInsufficientResources;
    g_compute[slot] = program.get();
    slot_ = static_cast<int32_t>(slot);
    kind_ = 3;
    desc->stage = graphics::ShaderStage::Compute;
    if (program->needs_group()) {
      desc->compute_group_function = decltype(kTrampolines)::compute_group[slot];
      desc->shared_memory_bytes = program->shared_total_bytes();
    } else {
      desc->compute_function = decltype(kTrampolines)::compute[slot];
    }
    for (uint32_t k = 0; k < 3; ++k) desc->thread_group[k] = program->thread_group(k);
    program_ = util::move(program);
    return status::kSuccess;
  }
  const D3d9Program** table = program->stage() == graphics::ShaderStage::Vertex ? g_vertex : program->uses_textures() ? g_textured : g_fragment;
  uint32_t slot = 0;
  while (slot < kSlots && table[slot]) ++slot;
  if (slot == kSlots) return status::kInsufficientResources;
  table[slot] = program.get();
  slot_ = static_cast<int32_t>(slot);
  kind_ = program->stage() == graphics::ShaderStage::Vertex ? 0 : program->uses_textures() ? 2 : 1;
  desc->stage = program->stage();
  if (program->stage() == graphics::ShaderStage::Fragment) {
    // (how its inputs are interpolated, whether it runs for each sample and writes SV_Coverage: graphics::ShaderModuleDesc)
    for (uint32_t i = 0; i < graphics::kMaxVaryings; ++i) desc->interpolation[i] = program->interpolation(i);
    desc->position_location = program->position_location();
    desc->sample_shading = program->sample_shading();
    desc->writes_coverage = program->writes_coverage();
    desc->writes_depth = program->writes_depth();
  }
  if (kind_ == 0) desc->vertex_function = decltype(kTrampolines)::vertex[slot];
  else if (kind_ == 1) desc->fragment_function = decltype(kTrampolines)::fragment[slot];
  else desc->textured_fragment_function = decltype(kTrampolines)::textured[slot];
  if (program->uses_system_values() || program->required_features() || program->bound_constant_buffers()) {   // (bound constant buffers: read through the context's storage views)
    // (a second function for the devices that pass system values and answer texel access)
    const D3d9Program** table_ex = kind_ == 0 ? g_vertex_ex : g_fragment_ex;
    uint32_t slot_ex = 0;
    while (slot_ex < kSlots && table_ex[slot_ex]) ++slot_ex;
    // (none left: the program cannot be bound - without this function it would run with every system value 0, the position and the face among them. Whoever
    // asked frees programs and asks again, as when the first table is full)
    if (slot_ex == kSlots) [[unlikely]] {
      table[slot] = nullptr;
      slot_ = -1;
      desc->vertex_function = nullptr;      // (the slot is another program's from now on: nothing may still call through it)
      desc->fragment_function = nullptr;
      desc->textured_fragment_function = nullptr;
      return status::kInsufficientResources;
    }
    table_ex[slot_ex] = program.get();
    slot_ex_ = static_cast<int32_t>(slot_ex);
    if (kind_ == 0) desc->vertex_function_ex = decltype(kTrampolines)::vertex_ex[slot_ex];
    else desc->fragment_function_ex = decltype(kTrampolines)::fragment_ex[slot_ex];
  }
  program_ = util::move(program);
  return status::kSuccess;
}

void D3d9Binding::release() {
  if (slot_ >= 0) {
    const D3d9Program** table = kind_ == 0 ? g_vertex : kind_ == 1 ? g_fragment : kind_ == 3 ? g_compute : kind_ == 4 ? g_geometry : kind_ == 5 ? g_hull : kind_ == 6 ? g_domain : g_textured;
    table[slot_] = nullptr;
    slot_ = -1;
  }
  if (slot_ex_ >= 0) {
    (kind_ == 0 ? g_vertex_ex : g_fragment_ex)[slot_ex_] = nullptr;
    slot_ex_ = -1;
  }
  program_.reset();
}

}  // namespace dxgk
