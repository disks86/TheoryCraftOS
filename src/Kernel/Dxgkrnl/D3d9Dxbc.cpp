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

// DXBC (the container the Direct3D 10 and 11 runtimes hand a driver: Shader Model 4.0 / 4.1 / 5.0 / 5.1 vertex and pixel shaders) decoded into the instruction form D3d9Program runs, so
// that the interpreter and the TGSI emitter take these shaders too.
//
// The container is checked (magic, size, every chunk inside it); the checksum is not (a driver trusts the runtime to have made it). The SHDR / SHEX chunk is the program, the ISGN /
// OSGN chunks (ISG1 / OSG1 too) say what the input and output registers mean. Mapping, as for Direct3D 9: a vertex shader's input register vN is vertex attribute location N; its
// outputs go to the varyings by semantic (COLOR0 / COLOR1 to 0 / 1, TEXCOORDn to 2 + n, up to graphics::kMaxVaryings), SV_Position is the position; a pixel shader reads the same by its input
// semantics and writes o0..o3 (SV_Target0..3) and its SV_Depth output (D3d9Program::writes_depth). cb0[0..7] are the push constants. Literals become constants of the program. Resource t0 / t1 with a 2D texture are texture units 0 / 1.
//
// Taken: the float arithmetic, dot products, comparisons (as 1.0 / 0.0), movc, rounding, sin / cos / sqrt / rsq / exp / log / div, sample, if_z / if_nz / else / endif,
// discard_z / discard_nz, saturate, negate / abs source modifiers, swizzles and write masks. Refused (kNotSupported): integer and bitwise instructions, loops and switches, calls,
// ld / sample_l / sample_b / sample_c / sample_d, derivatives, resinfo, relative addressing, constant buffers other than cb0, indexable temps, geometry / hull / domain / compute
// shaders, SV_Position, vertex or instance id as an input.
#include "Kernel/Dxgkrnl/D3d9Decoded.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/ByteStream.hpp"
#include "Utility/Move.hpp"

namespace dxgk {

// The line of this file where the last Direct3D 10/11/12 shader was refused (dxbc_refused_line: the adapter's trace of refused shaders names it).
namespace {
uint32_t g_dxbc_refused_line = 0;
NtStatus dxbc_refused(uint32_t line) {
  __atomic_store_n(&g_dxbc_refused_line, line, __ATOMIC_RELAXED);
  return status::kNotSupported;
}
}  // namespace
uint32_t dxbc_refused_line() { return __atomic_load_n(&g_dxbc_refused_line, __ATOMIC_RELAXED); }

namespace {

constexpr uint32_t kRegisters = 32;   // input and output registers v0 .. v31, o0 .. o31 (what Shader Model 4 and 5 have)
constexpr uint32_t kMagic = 0x43425844, kShdr = 0x52444853, kShex = 0x58454853, kIsgn = 0x4E475349, kIsg1 = 0x31475349, kOsgn = 0x4E47534F, kOsg1 = 0x3147534F, kOsg5 = 0x3547534F;

constexpr uint32_t kUavRasterizerOrdered = 1u << 17;   // (a dcl_uav_* token's D3D11_SB_RASTERIZER_ORDERED_ACCESS)

enum DxbcOp : uint32_t {
  kAdd4 = 0, kBreak4 = 2, kBreakc4 = 3, kContinue4 = 7, kContinuec4 = 8, kEndloop4 = 22, kLoop4 = 48, kCall4 = 4, kCallc4 = 5, kDiscard4 = 13, kDiv4 = 14, kDp2_4 = 15, kDp3_4 = 16, kDp4_4 = 17, kElse4 = 18, kEndif4 = 21, kEq4 = 24, kExp4 = 25, kFrc4 = 26,
  kGe4 = 29, kIf4 = 31, kLog4 = 47, kLt4 = 49, kMad4 = 50, kMin4 = 51, kMax4 = 52, kCustomData4 = 53, kMov4 = 54, kMovc4 = 55, kMul4 = 56, kNe4 = 57, kNop4 = 58, kRet4 = 62,
  kRoundNe4 = 64, kRoundNi4 = 65, kRoundPi4 = 66, kRoundZ4 = 67, kRsq4 = 68, kSample4 = 69, kSqrt4 = 75, kSincos4 = 77,
  kDclResource4 = 88, kDclConstantBuffer4 = 89, kDclSampler4 = 90, kDclInput4 = 95, kDclInputSgv4 = 96, kDclInputSiv4 = 97, kDclInputPs4 = 98, kDclInputPsSgv4 = 99, kDclInputPsSiv4 = 100,
  kHsDecls4 = 113, kHsControlPointPhase4 = 114, kHsForkPhase4 = 115, kHsJoinPhase4 = 116, kDclInputControlPointCount4 = 147, kDclOutputControlPointCount4 = 148, kDclTessDomain4 = 149,
  kDclTessPartitioning4 = 150, kDclTessOutputPrimitive4 = 151, kDclHsMaxTessFactor4 = 152, kDclHsForkInstances4 = 153, kDclHsJoinInstances4 = 154,
  kEmit4 = 19, kCut4 = 9, kDclOutputTopology4 = 92, kDclInputPrimitive4 = 93, kDclMaxOutputVertices4 = 94, kDclGsInstanceCount4 = 206, kDclThreadGroup4 = 155, kDclResourceRaw4 = 161, kDclResourceStructured4 = 162, kDclUavRaw4 = 157, kDclUavStructured4 = 158, kLdRaw4 = 165, kStoreRaw4 = 166, kLdStructured4 = 167, kStoreStructured4 = 168, kSync4 = 190, kDclTgsmRaw4 = 159, kDclTgsmStructured4 = 160, kDclUavTyped4 = 156, kLdUavTyped4 = 163, kStoreUavTyped4 = 164,
  kDclOutput4 = 101, kDclOutputSgv4 = 102, kDclOutputSiv4 = 103, kDclTemps4 = 104, kDclIndexableTemp4 = 105, kDclGlobalFlags4 = 106,
};
// The texture a dcl_resource declares (D3D10_SB_RESOURCE_DIMENSION: 2 texture1d, 3 texture2d, 5 texture3d, 6 texturecube, 7 texture1darray, 8 texture2darray, 10 texturecubearray); the others
// are not taken. A one-dimensional texture is a two-dimensional one a texel high (and an array of them an array of those): the accesses to it are rewritten (one_d_fix).
bool resource_kind(uint32_t dimension, graphics::TextureKind* kind) {
  switch (dimension) {
    case 2: *kind = graphics::TextureKind::Texture2D; return true;
    case 7: *kind = graphics::TextureKind::Texture2DArray; return true;
    case 3: *kind = graphics::TextureKind::Texture2D; return true;
    case 4: *kind = graphics::TextureKind::Texture2DMS; return true;   // (dcl_resource_texture2dms: the sample count is in the token)
    case 5: *kind = graphics::TextureKind::Texture3D; return true;
    case 6: *kind = graphics::TextureKind::TextureCube; return true;
    case 8: *kind = graphics::TextureKind::Texture2DArray; return true;
    case 9: *kind = graphics::TextureKind::Texture2DMSArray; return true;   // (dcl_resource_texture2dmsarray: the sample count in the token too)
    case 10: *kind = graphics::TextureKind::TextureCubeArray; return true;
    default: return false;
  }
}

// What a device needs for a texture unit of a multisampled kind (graphics::DeviceFeature3).
constexpr uint32_t multisample_features(graphics::TextureKind kind) {
  return graphics::kFeature3MultisampleLoads | (kind == graphics::TextureKind::Texture2DMSArray ? graphics::kFeature3MultisampleArrays : 0u);
}

enum OperandType : uint32_t { kOpOutputControlPointId = 22, kOpForkInstanceId = 23, kOpJoinInstanceId = 24, kOpInputControlPoint = 25, kOpInputPatchConstant = 27, kOpDomainPoint = 28, kOpUav = 30, kOpThreadId = 32, kOpThreadGroupId = 33, kOpThreadIdInGroup = 34, kOpThreadIdFlat = 36, kOpGsInstanceId = 37, kOpInputPrimitiveId = 11, kOpTgsm = 31, kOpTemp = 0, kOpInput = 1, kOpOutput = 2, kOpImmediate = 4, kOpSampler = 6, kOpResource = 7, kOpConstantBuffer = 8, kOpImmediateConstantBuffer = 9, kOpNull = 13,
                             // (operand types no DXBC shader has, which the DXIL translator writes for what Shader Model 6.1+ added: dx.op.viewID, and SV_Barycentrics - a system value with no
                             // register - perspective-correct and noperspective; select_1 of a component)
                             kOpViewIdPrivate = 0xF0, kOpBarycentricsPrivate = 0xF1, kOpBarycentricsLinearPrivate = 0xF2, kOpHelperLanePrivate = 0xF3 /* IsHelperLane */, kOpSampleIndexPrivate = 0xF4 /* SV_SampleIndex */,
                             // (a pixel shader's multisampling: the rasterizer of samplepos / sampleinfo, oMask, vCoverage, vInnerCoverage)
                             kOpRasterizer = 14, kOpOutputCoverage = 15, kOpInputCoverage = 35, kOpInnerCoverage = 42 };

// Where a program made from DXBC keeps what it has no register for: its literals, and the immediate constant buffer (declared in the program) as constants of its own.
constexpr uint16_t kLiteralBase = 0x4000, kImmediateBufferBase = 0x6000;
// Opcodes no DXBC shader has, which the DXIL translator writes for Shader Model 6's wave operations: kDxbcWaveFirst + (the IR op - kWaveFirst), control (bits 11 - 18) the IR's control,
// then the destination, the sources and a 32-bit immediate, the site (see kWaveFirst in D3d9Decoded.hpp).
constexpr uint32_t kDxbcWaveFirst = 0x700, kDxbcWaveLast = kDxbcWaveFirst + (kWaveLast - kWaveFirst);
// ... and around each copy of a block that ends the program (a return block it puts in each branch that leaves): kDxbcTailBegin, a 32-bit immediate (the block's number), then the
// copy's instructions, then kDxbcTailEnd. Neither is an instruction: they set Instruction::tail of those between.
constexpr uint32_t kDxbcTailBegin = 0x7F0, kDxbcTailEnd = 0x7F1;
// How many sources each takes (after the destination, before the site).
constexpr uint8_t kWaveSources[kWaveLast - kWaveFirst + 1] = {0, 0, 0, 1, 1, 1, 1, 2, 1, 1, 1, 1, 1, 2, 1, 1, 2, 2, 1, 1};
constexpr uint32_t kMaxImmediateBuffer = 512, kMaxConstantBuffers = 14;
static_assert(kMaxConstantBuffers == graphics::kMaxBoundConstantBuffers, "a bound_mask bit for each constant buffer slot");

struct Operand {
  uint32_t type = 0;
  uint32_t index[3] = {0, 0, 0};
  uint32_t dims = 0;
  uint32_t components = 0;   // 0 none, 1 one, 2 four
  uint8_t mask = 0xF;
  uint8_t swizzle[4] = {0, 1, 2, 3};
  uint8_t modifier = 0;   // 0 none, 1 negate, 2 abs, 3 negated abs
  float imm[4] = {0, 0, 0, 0};
  bool relative = false;   // the last index adds the integer in a temporary's component (cb0[r1.x + 3], icb[r2.y])
  uint16_t relative_temp = 0;
  uint8_t relative_component = 0;
  bool vertex_from_id = false;   // a control point operand indexed by vOutputControlPointID
  bool vertex_relative = false;  // a geometry, hull or domain shader's input whose vertex (control point) is a temporary's component plus index[0]: v[r1.x + 1][2]
  uint16_t vertex_temp = 0;
  uint8_t vertex_component = 0;
};

struct SigElement {
  char name[32] = {};   // (SV_RenderTargetArrayIndex is 25)
  uint32_t index = 0;
  uint32_t reg = 0;
  uint32_t stream = 0;   // (OSG5: the output stream the element belongs to)
  uint8_t mask = 0;      // (the components of the register it is in)
  uint32_t system_value = 0;   // (D3D_NAME; the private ones of DxgTypes.hpp, kDxbcNamePointSize ...)
};

bool names_equal(const char* a, const char* b) {
  for (;; ++a, ++b) {
    char x = *a, y = *b;
    if (x >= 'a' && x <= 'z') x = static_cast<char>(x - 32);
    if (y >= 'a' && y <= 'z') y = static_cast<char>(y - 32);
    if (x != y) return false;
    if (!x) return true;
  }
}

// Reads a signature chunk into `out` (at most kRegisters elements); false when it is malformed.
bool read_signature(ConstByteView chunk, uint32_t element_size, SigElement* out, uint32_t* count, bool has_stream = false) {
  ByteReader in(chunk);
  const uint32_t n = in.le32();
  in.le32();   // (the key)
  if (!in.ok() || n > kRegisters) return false;
  for (uint32_t i = 0; i < n; ++i) {
    ConstByteView entry = in.take(element_size);
    if (!in.ok()) [[unlikely]] return false;
    ByteReader e(entry);
    const uint32_t stream = has_stream ? e.le32() : 0;
    const uint32_t name_at = e.le32(), index = e.le32();
    const uint32_t system_value = e.le32();
    e.le32();
    const uint32_t reg = e.le32(), masks = e.le32();
    if (!e.ok() || name_at >= chunk.size()) [[unlikely]] return false;
    SigElement& s = out[i];
    uint32_t k = 0;
    for (; k < 31; ++k) {
      uint8_t c = 0;
      if (!chunk.try_get(name_at + k, &c)) [[unlikely]] return false;
      if (c == 0) break;
      s.name[k] = static_cast<char>(c);
    }
    s.name[k] = 0;
    s.index = index;
    s.reg = reg;
    s.stream = stream;
    s.mask = static_cast<uint8_t>(masks & 0xF);
    s.system_value = system_value;
  }
  *count = n;
  return true;
}

// Where a signature element goes between the stages (see the top of this file); kSlotNone when it goes nowhere this device has.
int8_t signature_slot(const SigElement& s, bool output_of_vertex) {
  if (names_equal(s.name, "COLOR") && s.index < 2) return static_cast<int8_t>(s.index);
  if (names_equal(s.name, "TEXCOORD") && s.index < graphics::kMaxVaryings - 2) return static_cast<int8_t>(2 + s.index);
  if (output_of_vertex && (names_equal(s.name, "SV_POSITION") || names_equal(s.name, "POSITION")) && s.index == 0) return kSlotPosition;
  return kSlotNone;
}

// A register can hold several signature elements: the compiler packs varyings that fit together, such as TEXCOORD1 in o4.xy and TEXCOORD2 in o4.zw (ANGLE's shaders
// for Chrome's video quads do). The register goes between the stages as one varying, so both stages must pick the same one whatever order they list the elements in: the
// lowest slot of its elements (each semantic is in one register, so no other register has it). Only when none of them is a varying (the position, a system value) does the
// first element say where the register goes.
void merge_slot(int8_t* at, int8_t slot) {
  if (*at == kSlotNone) *at = slot;
  else if (slot >= 0 && (*at < 0 || slot < *at)) *at = slot;
}

// The clip and cull distances a signature has (SV_ClipDistance - D3D_NAME_CLIP_DISTANCE, 2 - and SV_CullDistance - D3D_NAME_CULL_DISTANCE, 3 -, of stream 0), packed as
// graphics::kMaxClipDistances says: the clip distances first, then the cull distances, each kind in the order of the semantic index and, within an element, of the components of its
// mask. (Both stages of a link see the same elements - Direct3D links the registers -, so both pack them the same.) kInvalidParameter for more than eight in all or in more than two
// registers (D3D11_CLIP_OR_CULL_DISTANCE_COUNT / _ELEMENT_COUNT).
struct DistancePacking {
  struct Entry {
    uint8_t reg, component;
  };
  Entry entry[graphics::kMaxClipDistances] = {};
  uint32_t clip = 0, cull = 0;
  uint8_t registers[2] = {0xFF, 0xFF};
};
bool is_clip_element(const SigElement& e) { return e.system_value == 2 || names_equal(e.name, "SV_CLIPDISTANCE"); }
bool is_cull_element(const SigElement& e) { return e.system_value == 3 || names_equal(e.name, "SV_CULLDISTANCE"); }
NtStatus pack_distances(const SigElement* elements, uint32_t count, DistancePacking* out) {
  uint32_t n = 0;
  for (uint32_t kind = 0; kind < 2; ++kind) {
    // (the elements of this kind by semantic index: a few at most, so a selection of the next lowest index each time)
    uint32_t last = 0;
    bool first = true;
    for (;;) {
      const SigElement* next = nullptr;
      for (uint32_t i = 0; i < count; ++i) {
        const SigElement& e = elements[i];
        if (e.stream != 0 || !(kind == 0 ? is_clip_element(e) : is_cull_element(e))) continue;
        if (!first && e.index <= last) continue;
        if (!next || e.index < next->index) next = &e;
      }
      if (!next) break;
      first = false, last = next->index;
      if (next->reg >= kRegisters || next->mask == 0) [[unlikely]] return status::kInvalidParameter;
      for (uint8_t c = 0; c < 4; ++c) {
        if (!(next->mask >> c & 1)) continue;
        if (n >= graphics::kMaxClipDistances) [[unlikely]] return status::kInvalidParameter;
        out->entry[n++] = {static_cast<uint8_t>(next->reg), c};
        (kind == 0 ? out->clip : out->cull) += 1;
      }
      const uint8_t reg = static_cast<uint8_t>(next->reg);
      if (out->registers[0] != reg && out->registers[1] != reg) {
        if (out->registers[0] == 0xFF) out->registers[0] = reg;
        else if (out->registers[1] == 0xFF) out->registers[1] = reg;
        else [[unlikely]] return status::kInvalidParameter;
      }
    }
  }
  return status::kSuccess;
}

// The words of the DXBC operand at word `at` of `w` (no further than `end`); 0 when it does not fit there or is not one.
uint32_t dxbc_operand_words(ArrayView<const uint32_t> w, uint32_t at, uint32_t end, uint32_t depth = 0) {
  if (end > w.size() || at >= end || depth > 4) return 0;
  const uint32_t t = w[at];
  uint32_t p = at + 1;
  for (uint32_t ext = t; ext >> 31;) {
    if (p >= end) return 0;
    ext = w[p++];
  }
  const uint32_t type = (t >> 12) & 0xFF, dims = (t >> 20) & 3, components = t & 3;
  if (dims > 3 || components == 3) return 0;
  for (uint32_t d = 0; d < dims; ++d) {
    const uint32_t rep = (t >> (22 + 3 * d)) & 7;
    if (rep == 0 || rep == 3) {
      if (p >= end) return 0;
      ++p;
    } else if (rep == 1 || rep == 4) {
      if (end - p < 2) return 0;
      p += 2;
    } else if (rep != 2) {
      return 0;
    }
    if (rep >= 2) {
      const uint32_t sub = dxbc_operand_words(w, p, end, depth + 1);
      if (!sub) return 0;
      p += sub;
    }
  }
  if (type == 4 || type == 5) {   // (immediates: their values)
    const uint32_t values = (components == 2 ? 4u : components == 1 ? 1u : 0u) * (type == 5 ? 2u : 1u);
    if (end - p < values) return 0;
    p += values;
  }
  return p - at;
}

// --- Subroutines and switches -------------------------------------------------------------------------------------------------------------------------------------
//
// A pass over the program's words before they are compiled: it gives back the same program with no subroutines, switches or conditional returns, made of the flow control
// the instruction form has (if, loop, break, continue), so that every stage and every device (the interpreter, TGSI for virgl) runs them alike.
//   - `call l#` is the subroutine inlined (its body, from `label l#` to the next label or the end); `callc_z / callc_nz c, l#` is that inside `if_z / if_nz c`. Direct3D
//     has no recursion: a call deeper than kMaxCallDepth (32, Direct3D's subroutine nesting limit) can only be one, and is refused (kInvalidParameter).
//   - A subroutine that returns before its end is wrapped in a loop that runs once, its returns breaks out of it; from inside a loop or a switch of its own the return sets
//     the flag (rF.x) first, and each such loop and switch breaks on out when it ends with the flag set. The flag is cleared after the wrapper.
//   - `retc_z / retc_nz c` of the main program is `if_z / if_nz c`, `ret`, `endif` (a return inside an if ends the program there).
//   - A switch whose cases each end in a break at their top level (or a return or continue), with no other break of the switch, is a chain of if / else on the selector
//     (copied first into a temporary of the switch, rS.x); the default case is the last else. Any other (a break inside an if of a case, breakc, a case that falls into the
//     next) is a loop that runs once around one `if` per case, taken when the selector matched that case or one before it (falling through), or when no case matches for
//     the default; its breaks are the loop's. A `continue` of a loop outside such a switch sets rF.y and breaks; after the switch it is continued (or broken on to the next
//     such switch out).
// The temporaries added: rF (F the number of temporaries the program declares) and one rS for each level of switches inside switches; every dcl_temps is made that many larger.
// A program with none of these instructions is left as it is. A label of a function body (an interface's: fcall) is not this pass's: kNotSupported (d3d11.dll specialises
// such shaders first).
class Flattener {
 public:
  explicit Flattener(allocators::IAllocator& allocator, bool hull) : allocator_(allocator), w_(allocator), at_(allocator), labels_(allocator), out_(allocator), temps_at_(allocator), stack_(allocator), hull_(hull) {}

  static constexpr uint32_t kMaxCallDepth = 32;
  static constexpr uint64_t kMaxWords = 1u << 20;

  // `words`: the program after its version and length. *changed false: there was nothing to do (out() is empty).
  NtStatus run(ConstByteView words, bool* changed) {
    *changed = false;
    if (words.size() % 4) [[unlikely]] return status::kInvalidParameter;
    ByteReader r(words);
    if (!w_.reserve(words.size() / 4)) [[unlikely]] return status::kNoMemory;
    while (!r.at_end()) {
      const uint32_t v = r.le32();
      if (!r.ok() || !w_.push_back(v)) [[unlikely]] return status::kNoMemory;
    }
    bool needed = false;
    for (uint64_t at = 0; at < w_.count();) {
      const uint32_t token = w_[at], op = token & 0x7FF;
      uint64_t length = (token >> 24) & 0x7F;
      if (op == kCustomData) {
        if (w_.count() - at < 2) [[unlikely]] return status::kInvalidParameter;
        length = w_[at + 1];
      }
      if (length == 0 || length > w_.count() - at) [[unlikely]] return status::kInvalidParameter;
      if (!at_.push_back(static_cast<uint32_t>(at))) [[unlikely]] return status::kNoMemory;
      if (op == kCall || op == kCallc || op == kLabel || op == kRetc || op == kSwitch) needed = true;
      if (op == kDclTemps) {
        if (length != 2) [[unlikely]] return status::kInvalidParameter;
        if (w_[at + 1] > declared_) declared_ = w_[at + 1];
      }
      at += length;
    }
    if (!needed) return status::kSuccess;
    if (declared_ > kMaxTemps) [[unlikely]] return dxbc_refused(__LINE__);
    // The subroutines: each from after its label to the next label (or the end); the main program up to the first.
    main_end_ = static_cast<uint32_t>(at_.count());
    for (uint32_t i = 0; i < at_.count(); ++i) {
      if (op(i) != kLabel) continue;
      if (length(i) != 3) [[unlikely]] return status::kInvalidParameter;
      const uint32_t operand = w_[at_[i] + 1];
      if (((operand >> 12) & 0xFF) == kTypeFunctionBody) [[unlikely]] return dxbc_refused(__LINE__);   // (an interface's function body: the shader is not specialised)
      if (operand != kLabelOperand) [[unlikely]] return status::kInvalidParameter;
      const uint32_t number = w_[at_[i] + 2];
      for (const Label& l : labels_.view())
        if (l.number == number) [[unlikely]] return status::kInvalidParameter;
      if (labels_.count()) labels_[labels_.count() - 1].end = i;
      else main_end_ = i;
      if (!labels_.push_back({number, i + 1, static_cast<uint32_t>(at_.count())})) [[unlikely]] return status::kNoMemory;
    }
    NtStatus s = emit_range(0, main_end_, false, 0);
    if (s != status::kSuccess) return s;
    if (stack_.count() != 0) [[unlikely]] return status::kInvalidParameter;   // (a construct left open)
    // The temporaries the pass added.
    if (extra_temps_) {
      const uint64_t total = uint64_t{declared_} + extra_temps_;
      if (total > kMaxTemps - 3) [[unlikely]] return dxbc_refused(__LINE__);   // (the compiler keeps the last three for itself)
      for (uint32_t at : temps_at_.view()) out_[at] = static_cast<uint32_t>(total);
      if (!temps_at_.count() && (!out_.insert(0, kDclTemps | 2u << 24) || !out_.insert(1, static_cast<uint32_t>(total)))) [[unlikely]] return status::kNoMemory;
    }
    *changed = true;
    return status::kSuccess;
  }
  const List<uint32_t>& out() const { return out_; }

 private:
  enum : uint32_t {
    kBreak = 2, kBreakc = 3, kCall = 4, kCallc = 5, kCase = 6, kContinue = 7, kContinuec = 8, kDefault = 10, kElse = 18, kEndif = 21, kEndloop = 22, kEndswitch = 23, kIf = 31, kIeq = 32,
    kLabel = 44, kLoop = 48, kCustomData = 53, kMov = 54, kOr = 60, kRet = 62, kRetc = 63, kSwitch = 76, kDclTemps = 104,
  };
  static constexpr uint32_t kTypeFunctionBody = 17, kLabelOperand = 0x0010A000u, kNonZero = 1u << 18;
  enum class Kind : uint8_t { If, Loop, SwitchLoop, SwitchIf, Subroutine };
  struct Construct {
    Kind kind;
    bool ret_inside = false;    // (a return of the subroutine set the flag inside it: it breaks on when it ends)
    bool cont_inside = false;   // (a SwitchLoop a continue left: continued after it)
    bool flag_set = false;      // (a Subroutine whose return set the flag)
  };
  struct Label {
    uint32_t number, first, end;
  };
  struct Group {
    uint32_t labels, body, end;   // (its case / default instructions from `labels` to `body`, its code to `end`)
    bool has_default;
  };

  uint32_t op(uint32_t i) const { return w_[at_[i]] & 0x7FF; }
  uint32_t length(uint32_t i) const {
    const uint32_t token = w_[at_[i]];
    return (token & 0x7FF) == kCustomData ? w_[at_[i] + 1] : (token >> 24) & 0x7F;
  }
  bool nonzero(uint32_t i) const { return (w_[at_[i]] & kNonZero) != 0; }
  // The word of instruction i's first operand (after its extended opcode tokens), or ~0 when it has none.
  uint32_t first_operand(uint32_t i) const {
    const uint32_t end = at_[i] + length(i);
    uint32_t k = at_[i] + 1;
    for (uint32_t ext = w_[at_[i]]; (ext >> 31) && k < end;) ext = w_[k++];
    return k < end ? k : ~0u;
  }
  // The words of the operand at word `k` (no further than `end`); 0 when it does not fit.
  uint32_t operand_words(uint32_t k, uint32_t end) const { return dxbc_operand_words(w_.view(), k, end); }

  bool put(uint32_t v) {
    if (out_.count() >= kMaxWords) [[unlikely]] return false;
    return out_.push_back(v);
  }
  NtStatus copy(uint32_t i) {
    const uint32_t n = length(i);
    for (uint32_t k = 0; k < n; ++k)
      if (!put(w_[at_[i] + k])) [[unlikely]] return dxbc_refused(__LINE__);
    return status::kSuccess;
  }
  NtStatus emit0(uint32_t opcode) { return put(opcode | 1u << 24) ? status::kSuccess : status::kNotSupported; }
  static uint32_t dst(uint32_t c) { return 0x00100002u | (1u << c) << 4; }   // rN.c as a destination
  static uint32_t src(uint32_t c) { return 0x0010000Au | c << 4; }          // rN.c (select_1)
  // if / breakc / continuec (z or nz) on rT.c
  NtStatus emit_test(uint32_t opcode, bool nz, uint32_t temp, uint32_t c) {
    return put(opcode | (nz ? kNonZero : 0) | 3u << 24) && put(src(c)) && put(temp) ? status::kSuccess : status::kNotSupported;
  }
  // if_z / if_nz with the condition operand of instruction i (its first: callc, retc)
  NtStatus emit_if_of(uint32_t i) {
    const uint32_t k = first_operand(i);
    if (k == ~0u) [[unlikely]] return status::kInvalidParameter;
    const uint32_t n = operand_words(k, at_[i] + length(i));
    if (!n) [[unlikely]] return status::kInvalidParameter;
    if (!put(kIf | (w_[at_[i]] & kNonZero) | (1u + n) << 24)) [[unlikely]] return dxbc_refused(__LINE__);
    for (uint32_t m = 0; m < n; ++m)
      if (!put(w_[k + m])) [[unlikely]] return dxbc_refused(__LINE__);
    return status::kSuccess;
  }
  // mov rT.c, l(v)
  NtStatus emit_set(uint32_t temp, uint32_t c, uint32_t v) {
    return put(kMov | 5u << 24) && put(dst(c)) && put(temp) && put(0x00004001u) && put(v) ? status::kSuccess : status::kNotSupported;
  }
  // ieq rT.c, rA.a, l(v)
  NtStatus emit_ieq(uint32_t temp, uint32_t c, uint32_t a_temp, uint32_t a, uint32_t v) {
    return put(kIeq | 7u << 24) && put(dst(c)) && put(temp) && put(src(a)) && put(a_temp) && put(0x00004001u) && put(v) ? status::kSuccess : status::kNotSupported;
  }
  // or rT.c, rT.a, rT.b
  NtStatus emit_or(uint32_t temp, uint32_t c, uint32_t a, uint32_t b) {
    return put(kOr | 7u << 24) && put(dst(c)) && put(temp) && put(src(a)) && put(temp) && put(src(b)) && put(temp) ? status::kSuccess : status::kNotSupported;
  }
  uint32_t flag_temp() {
    if (!extra_temps_) extra_temps_ = 1;
    return declared_;
  }

  // The innermost construct of the stack that is not an If (and not a SwitchIf when `skip_switch_if`): its index, or -1.
  int64_t innermost(bool skip_switch_if) const {
    for (uint64_t k = stack_.count(); k > 0; --k) {
      const Kind kind = stack_[k - 1].kind;
      if (kind == Kind::If || (skip_switch_if && kind == Kind::SwitchIf)) continue;
      return static_cast<int64_t>(k - 1);
    }
    return -1;
  }
  bool push(Kind kind) {
    Construct c;
    c.kind = kind;
    return stack_.push_back(c);
  }
  bool pop(Kind kind, Construct* popped) {
    if (!stack_.count() || stack_[stack_.count() - 1].kind != kind) return false;
    *popped = stack_[stack_.count() - 1];
    return stack_.remove_at(stack_.count() - 1);
  }

  // A return of the subroutine being written: out of its wrapper (through the flag from inside its loops and switches).
  NtStatus emit_return() {
    int64_t sub = -1;
    for (uint64_t k = stack_.count(); k > 0; --k)
      if (stack_[k - 1].kind == Kind::Subroutine) {
        sub = static_cast<int64_t>(k - 1);
        break;
      }
    if (sub < 0) [[unlikely]] return status::kInvalidParameter;
    bool through = false;
    for (uint64_t k = static_cast<uint64_t>(sub) + 1; k < stack_.count(); ++k)
      if (stack_[k].kind == Kind::Loop || stack_[k].kind == Kind::SwitchLoop) through = stack_[k].ret_inside = true;
    if (through) {
      stack_[static_cast<uint64_t>(sub)].flag_set = true;
      const NtStatus s = emit_set(flag_temp(), 0, ~0u);
      if (s != status::kSuccess) [[unlikely]] return s;
    }
    return emit0(kBreak);
  }

  // After the endloop of a loop or of a switch's loop: on out for a return inside it, on to the loop of a continue inside it.
  NtStatus after_loop(const Construct& c) {
    NtStatus s = status::kSuccess;
    if (c.ret_inside && (s = emit_test(kBreakc, true, flag_temp(), 0)) != status::kSuccess) return s;
    if (c.kind != Kind::SwitchLoop || !c.cont_inside) return s;
    const int64_t next = innermost(true);
    if (next < 0 || stack_[static_cast<uint64_t>(next)].kind == Kind::Subroutine) [[unlikely]] return status::kInvalidParameter;   // (a continue outside any loop)
    if (stack_[static_cast<uint64_t>(next)].kind == Kind::SwitchLoop) {
      stack_[static_cast<uint64_t>(next)].cont_inside = true;
      return emit_test(kBreakc, true, flag_temp(), 1);
    }
    if ((s = emit_test(kIf, true, flag_temp(), 1)) != status::kSuccess || (s = emit_set(flag_temp(), 1, 0)) != status::kSuccess || (s = emit0(kContinue)) != status::kSuccess) return s;
    return emit0(kEndif);
  }

  const Label* label_of_call(uint32_t i) const {
    uint32_t k = first_operand(i);
    if (k == ~0u) return nullptr;
    const uint32_t end = at_[i] + length(i);
    if (op(i) == kCallc) {
      const uint32_t n = operand_words(k, end);
      if (!n) return nullptr;
      k += n;
    }
    if (k + 2 != end || w_[k] != kLabelOperand) return nullptr;
    for (const Label& l : labels_.view())
      if (l.number == w_[k + 1]) return &l;
    return nullptr;
  }

  NtStatus emit_subroutine(const Label& l, uint32_t depth) {
    bool wrap = false;
    for (uint32_t i = l.first; i < l.end; ++i)
      if ((op(i) == kRet && i + 1 != l.end) || op(i) == kRetc) wrap = true;
    NtStatus s = status::kSuccess;
    if (wrap) {
      if ((s = emit_set(flag_temp(), 0, 0)) != status::kSuccess || (s = emit0(kLoop)) != status::kSuccess) return s;
      if (!push(Kind::Subroutine)) [[unlikely]] return status::kNoMemory;
    }
    const uint64_t open = stack_.count();
    if ((s = emit_range(l.first, l.end, true, depth)) != status::kSuccess) return s;
    if (stack_.count() != open) [[unlikely]] return status::kInvalidParameter;
    if (wrap) {
      Construct c;
      if ((s = emit0(kBreak)) != status::kSuccess || (s = emit0(kEndloop)) != status::kSuccess) return s;
      if (!pop(Kind::Subroutine, &c)) [[unlikely]] return status::kInvalidParameter;
      if (c.flag_set && (s = emit_set(flag_temp(), 0, 0)) != status::kSuccess) return s;
    }
    return s;
  }

  // The switch at instruction i (to its endswitch, *close).
  NtStatus emit_switch(uint32_t i, uint32_t end, uint32_t depth, bool in_sub, uint32_t* close) {
    // its endswitch, and its cases (the labels at its own level)
    uint32_t nest = 0, j = i + 1;
    for (; j < end; ++j) {
      if (op(j) == kSwitch) ++nest;
      else if (op(j) == kEndswitch && nest-- == 0) break;
    }
    if (j >= end) [[unlikely]] return status::kInvalidParameter;
    *close = j;
    List<Group> groups(allocator_);
    nest = 0;
    for (uint32_t k = i + 1; k < j; ++k) {
      const uint32_t o = op(k);
      if (o == kSwitch) ++nest;
      else if (o == kEndswitch) --nest;
      if (nest || (o != kCase && o != kDefault)) continue;
      if (groups.count() && groups[groups.count() - 1].body == k) {   // (labels one after the other: one case)
        Group& g = groups[groups.count() - 1];
        g.body = g.end = k + 1;
        g.has_default = g.has_default || o == kDefault;
        continue;
      }
      if (groups.count()) groups[groups.count() - 1].end = k;
      if (!groups.push_back({k, k + 1, k + 1, o == kDefault})) [[unlikely]] return status::kNoMemory;
    }
    if (groups.count()) groups[groups.count() - 1].end = j;
    if (!groups.count() || groups[0].labels != i + 1) [[unlikely]] return status::kInvalidParameter;   // (code before the first case)
    uint32_t defaults = 0;
    for (const Group& g : groups.view()) {
      for (uint32_t k = g.labels; k < g.body; ++k) {
        if (op(k) == kDefault) {
          ++defaults;
          continue;
        }
        const uint32_t operand = first_operand(k);
        if (length(k) != 3 || operand == ~0u || w_[operand] != 0x00004001u) [[unlikely]] return status::kInvalidParameter;   // (case l(value))
      }
    }
    if (defaults > 1) [[unlikely]] return status::kInvalidParameter;
    // Can it be a chain of ifs: every break of the switch at the top level of a case and its last instruction, no case falling into the next?
    bool chain = true;
    for (uint64_t gi = 0; gi < groups.count() && chain; ++gi) {
      const Group& g = groups[gi];
      uint32_t loops = 0, ifs = 0;
      for (uint32_t k = g.body; k < g.end && chain; ++k) {
        const uint32_t o = op(k);
        if (o == kLoop || o == kSwitch) ++loops;
        else if (o == kEndloop || o == kEndswitch) --loops;
        else if (o == kIf) ++ifs;
        else if (o == kEndif) --ifs;
        else if (loops == 0 && (o == kBreakc || (o == kBreak && (ifs != 0 || k + 1 != g.end)))) chain = false;
      }
      const uint32_t last = g.end > g.body ? op(g.end - 1) : kBreak;
      if (gi + 1 < groups.count() && last != kBreak && last != kRet && last != kContinue) chain = false;   // (it falls into the next case)
    }
    const uint32_t temp_number = declared_ + 1 + switch_depth_;
    if (++switch_depth_ + 1 > extra_temps_) extra_temps_ = switch_depth_ + 1;
    (void)flag_temp();
    NtStatus s = status::kSuccess;
    // rS.x = the selector
    {
      const uint32_t k = first_operand(i);
      if (k == ~0u) [[unlikely]] return status::kInvalidParameter;
      const uint32_t n = operand_words(k, at_[i] + length(i));
      if (!n || !put(kMov | (3u + n) << 24) || !put(dst(0)) || !put(temp_number)) [[unlikely]] return status::kInvalidParameter;
      for (uint32_t m = 0; m < n; ++m)
        if (!put(w_[k + m])) [[unlikely]] return dxbc_refused(__LINE__);
    }
    // rS.y |= (the selector is one of the group's values); with `none` (the default's group) also when it is none of the switch's (rS.w)
    auto match = [&](const Group& g, bool accumulate) -> NtStatus {
      NtStatus r = status::kSuccess;
      bool first = !accumulate;
      for (uint32_t k = g.labels; k < g.body; ++k) {
        if (op(k) == kDefault) {
          if (chain) continue;   // (the chain's default is its last else)
          r = emit_ieq(temp_number, first ? 1 : 2, temp_number, 3, 0);
        } else {
          r = emit_ieq(temp_number, first ? 1 : 2, temp_number, 0, w_[first_operand(k) + 1]);
        }
        if (r != status::kSuccess) [[unlikely]] return r;
        if (!first && (r = emit_or(temp_number, 1, 1, 2)) != status::kSuccess) return r;
        first = false;
      }
      return r;
    };
    auto body = [&](const Group& g) -> NtStatus {
      const uint64_t open = stack_.count();
      const NtStatus r = emit_range(g.body, g.end, in_sub, depth);
      if (r == status::kSuccess && stack_.count() != open) [[unlikely]] return status::kInvalidParameter;
      return r;
    };
    if (chain) {
      if (!push(Kind::SwitchIf)) [[unlikely]] return status::kNoMemory;
      uint32_t opened = 0;
      const Group* fallback = nullptr;
      for (const Group& g : groups.view()) {
        if (g.has_default) {
          fallback = &g;
          continue;
        }
        if (opened && (s = emit0(kElse)) != status::kSuccess) return s;
        if ((s = match(g, false)) != status::kSuccess || (s = emit_test(kIf, true, temp_number, 1)) != status::kSuccess || (s = body(g)) != status::kSuccess) return s;
        ++opened;
      }
      if (fallback) {
        if (opened && (s = emit0(kElse)) != status::kSuccess) return s;
        if ((s = body(*fallback)) != status::kSuccess) return s;
      }
      for (uint32_t k = 0; k < opened; ++k)
        if ((s = emit0(kEndif)) != status::kSuccess) return s;
      Construct c;
      if (!pop(Kind::SwitchIf, &c)) [[unlikely]] return status::kInvalidParameter;
    } else {
      if ((s = emit_set(flag_temp(), 1, 0)) != status::kSuccess) return s;
      if (defaults) {
        // rS.w: the selector is one of the cases
        bool first = true;
        for (const Group& g : groups.view())
          for (uint32_t k = g.labels; k < g.body; ++k) {
            if (op(k) == kDefault) continue;
            if ((s = emit_ieq(temp_number, first ? 3 : 2, temp_number, 0, w_[first_operand(k) + 1])) != status::kSuccess) return s;
            if (!first && (s = emit_or(temp_number, 3, 3, 2)) != status::kSuccess) return s;
            first = false;
          }
        if (first && (s = emit_set(temp_number, 3, 0)) != status::kSuccess) return s;
      }
      if ((s = emit_set(temp_number, 1, 0)) != status::kSuccess || (s = emit0(kLoop)) != status::kSuccess) return s;
      if (!push(Kind::SwitchLoop)) [[unlikely]] return status::kNoMemory;
      for (const Group& g : groups.view()) {
        if ((s = match(g, true)) != status::kSuccess || (s = emit_test(kIf, true, temp_number, 1)) != status::kSuccess) return s;
        if (!push(Kind::If)) [[unlikely]] return status::kNoMemory;
        if ((s = body(g)) != status::kSuccess) return s;
        Construct c;
        if (!pop(Kind::If, &c)) [[unlikely]] return status::kInvalidParameter;
        if ((s = emit0(kEndif)) != status::kSuccess) return s;
      }
      Construct c;
      if ((s = emit0(kBreak)) != status::kSuccess || (s = emit0(kEndloop)) != status::kSuccess) return s;
      if (!pop(Kind::SwitchLoop, &c)) [[unlikely]] return status::kInvalidParameter;
      if ((s = after_loop(c)) != status::kSuccess) return s;
    }
    --switch_depth_;
    return status::kSuccess;
  }

  NtStatus emit_range(uint32_t first, uint32_t end, bool in_sub, uint32_t depth) {
    NtStatus s = status::kSuccess;
    for (uint32_t i = first; i < end; ++i) {
      const uint32_t o = op(i);
      Construct c;
      switch (o) {
        case kLabel: case kCase: case kDefault: case kEndswitch: return status::kInvalidParameter;   // (outside the switch they belong to)
        case kCall: case kCallc: {
          const Label* l = label_of_call(i);
          if (!l) [[unlikely]] return status::kInvalidParameter;
          if (depth + 1 > kMaxCallDepth) [[unlikely]] return status::kInvalidParameter;   // (recursion: Direct3D has none)
          if (o == kCallc && (s = emit_if_of(i)) != status::kSuccess) return s;
          if (o == kCallc && !push(Kind::If)) [[unlikely]] return status::kNoMemory;
          const Label copy_of = *l;   // (labels_ does not change, but the reference is not kept across the recursion)
          if ((s = emit_subroutine(copy_of, depth + 1)) != status::kSuccess) return s;
          if (o == kCallc) {
            if (!pop(Kind::If, &c)) [[unlikely]] return status::kInvalidParameter;
            if ((s = emit0(kEndif)) != status::kSuccess) return s;
          }
          break;
        }
        case kRet:
          if (!in_sub) s = copy(i);
          else if (i + 1 != end) s = emit_return();   // (the last instruction of a subroutine: its end)
          break;
        case kRetc:
          if (!in_sub && hull_) [[unlikely]] return dxbc_refused(__LINE__);   // (a hull shader's ret ends its phase)
          if ((s = emit_if_of(i)) != status::kSuccess) return s;
          if (!push(Kind::If)) [[unlikely]] return status::kNoMemory;
          s = in_sub ? emit_return() : emit0(kRet);
          if (s != status::kSuccess) [[unlikely]] return s;
          if (!pop(Kind::If, &c)) [[unlikely]] return status::kInvalidParameter;
          s = emit0(kEndif);
          break;
        case kSwitch: {
          uint32_t close = 0;
          if ((s = emit_switch(i, end, depth, in_sub, &close)) != status::kSuccess) return s;
          i = close;
          break;
        }
        case kLoop:
          if (!push(Kind::Loop)) [[unlikely]] return status::kNoMemory;
          s = copy(i);
          break;
        case kEndloop:
          if (!pop(Kind::Loop, &c)) [[unlikely]] return status::kInvalidParameter;
          if ((s = copy(i)) == status::kSuccess) s = after_loop(c);
          break;
        case kIf:
          if (!push(Kind::If)) [[unlikely]] return status::kNoMemory;
          s = copy(i);
          break;
        case kEndif:
          if (!pop(Kind::If, &c)) [[unlikely]] return status::kInvalidParameter;
          s = copy(i);
          break;
        case kBreak: {
          const int64_t k = innermost(false);
          if (k < 0 || stack_[static_cast<uint64_t>(k)].kind == Kind::Subroutine) {
            if (k < 0 && !in_sub) s = copy(i);   // (the compiler's own check: a break outside a loop)
            else return status::kInvalidParameter;
          } else if (stack_[static_cast<uint64_t>(k)].kind != Kind::SwitchIf) {
            s = copy(i);   // (the case's last instruction: the chain ends there)
          }
          break;
        }
        case kContinue: case kContinuec: {
          const int64_t k = innermost(true);
          if (k >= 0 && stack_[static_cast<uint64_t>(k)].kind == Kind::SwitchLoop) {
            // (a continue of the loop around the switch: rF.y, out of the switch's loop, continued after it)
            stack_[static_cast<uint64_t>(k)].cont_inside = true;
            if (o == kContinuec && (s = emit_if_of(i)) != status::kSuccess) return s;
            if ((s = emit_set(flag_temp(), 1, ~0u)) != status::kSuccess || (s = emit0(kBreak)) != status::kSuccess) return s;
            if (o == kContinuec) s = emit0(kEndif);
          } else {
            s = copy(i);
          }
          break;
        }
        case kDclTemps:
          if ((s = copy(i)) == status::kSuccess && !temps_at_.push_back(static_cast<uint32_t>(out_.count() - 1))) [[unlikely]] return status::kNoMemory;
          break;
        default:
          s = copy(i);
          break;
      }
      if (s != status::kSuccess) [[unlikely]] return s;
    }
    return status::kSuccess;
  }

  allocators::IAllocator& allocator_;
  List<uint32_t> w_;        // the program's words
  List<uint32_t> at_;       // where each instruction begins
  List<Label> labels_;
  List<uint32_t> out_;
  List<uint32_t> temps_at_;   // (the counts of dcl_temps in out_)
  List<Construct> stack_;
  uint32_t main_end_ = 0, declared_ = 0, extra_temps_ = 0, switch_depth_ = 0;
  bool hull_ = false;
};

}  // namespace

NtStatus D3d9Program::compile_dxbc(allocators::IAllocator& allocator, ConstByteView bytes, UniquePointer<D3d9Program>* out, uint32_t constant_base, uint32_t bound_mask) {
  if (constant_base > kMaxConstantRegisters || (bound_mask >> graphics::kMaxBoundConstantBuffers) != 0) [[unlikely]] return status::kInvalidParameter;
  using Instr = Instruction;
  // A DXIL container (a DXIL part among the chunks) is translated to the tokens of the same shader first.
  if (bytes.size() >= 32 && bytes.size() <= (1u << 20)) {
    ByteReader h(bytes);
    if (h.le32() == kMagic) {
      h.skip(16);
      h.le32();
      h.le32();
      const uint32_t n = h.le32();
      for (uint32_t i = 0; h.ok() && i < n && i < 32; ++i) {
        const uint32_t offset = h.le32();
        ConstByteView tag;
        uint32_t fourcc = 0;
        if (h.ok() && offset <= bytes.size() && bytes.size() - offset >= 4 && bytes.try_subview(offset, 4, &tag)) {
          ByteReader t(tag);
          fourcc = t.le32();
        }
        if (fourcc == 0x4C495844) return compile_dxil(allocator, bytes, out, constant_base, bound_mask);   // 'DXIL'
      }
    }
  }
  if (bytes.size() < 32 || bytes.size() > kMaxDxbcBytes) [[unlikely]] return status::kInvalidParameter;
  ByteReader head(bytes);
  if (head.le32() != kMagic) [[unlikely]] return status::kInvalidParameter;
  head.skip(16);
  const uint32_t one = head.le32(), total = head.le32(), chunk_count = head.le32();
  if (!head.ok() || one != 1 || total > bytes.size() || total < 32 || chunk_count == 0 || chunk_count > 32) [[unlikely]] return status::kInvalidParameter;
  ConstByteView shader, isgn, osgn;
  uint32_t isgn_size = 24, osgn_size = 24;
  bool osgn_streams = false;
  for (uint32_t i = 0; i < chunk_count; ++i) {
    const uint32_t offset = head.le32();
    if (!head.ok() || offset > total || total - offset < 8) [[unlikely]] return status::kInvalidParameter;
    ByteReader c(bytes.subview(offset, total - offset));
    const uint32_t fourcc = c.le32(), size = c.le32();
    if (!c.ok() || size > c.remaining()) [[unlikely]] return status::kInvalidParameter;
    const ConstByteView data = c.take(size);
    if (fourcc == kShdr || fourcc == kShex) shader = data;
    else if (fourcc == kIsgn || fourcc == kIsg1) isgn = data, isgn_size = fourcc == kIsg1 ? 32 : 24;
    else if (fourcc == kOsgn || fourcc == kOsg1 || fourcc == kOsg5) osgn = data, osgn_size = fourcc == kOsg1 ? 32 : fourcc == kOsg5 ? 28 : 24, osgn_streams = fourcc == kOsg5;
  }
  if (shader.size() < 8 || shader.size() % 4) [[unlikely]] return status::kInvalidParameter;

  ByteReader head_words(shader);
  const uint32_t version = head_words.le32(), length = head_words.le32();
  const uint32_t program_type = version >> 16, major = (version >> 4) & 0xF, minor = version & 0xF;
  if (length != shader.size() / 4) [[unlikely]] return status::kInvalidParameter;
  // Subroutines, switches and conditional returns made into the flow control below (Flattener); the program read is then the one it made.
  ByteBuffer flattened(allocator);
  {
    Flattener flattener(allocator, program_type == 3);
    bool changed = false;
    const NtStatus st = flattener.run(shader.subview(8, shader.size() - 8), &changed);
    if (st != status::kSuccess) return st;
    if (changed) {
      const List<uint32_t>& words = flattener.out();
      if (!flattened.put32(version) || !flattened.put32(static_cast<uint32_t>(words.count() + 2))) [[unlikely]] return status::kNoMemory;
      for (uint32_t w : words.view())
        if (!flattened.put32(w)) [[unlikely]] return status::kNoMemory;
      shader = flattened.view();
    }
  }
  ByteReader in(shader);
  in.skip(8);
  if (program_type != 0 && program_type != 1 && program_type != 2 && program_type != 3 && program_type != 4 && program_type != 5) [[unlikely]] return dxbc_refused(__LINE__);   // pixel, vertex, geometry, hull, domain and compute shaders
  if (program_type == 5 && major != 5) [[unlikely]] return dxbc_refused(__LINE__);
  if (!((major == 4 && minor <= 1) || (major == 5 && minor <= 1))) [[unlikely]] return dxbc_refused(__LINE__);
  const bool v51 = major == 5 && minor == 1;   // (constant buffers, textures and samplers are ranges with a space: cb[ID][index][element], t[ID][index])
  const bool major_at_least_41 = major == 5 || (major == 4 && minor >= 1);   // (samplepos, sampleinfo, the eval_* of 5.0: of 4.1 and later)
  int32_t cb_register[8], texture_register[8], sampler_register[8];   // by range ID: the register the range starts at, or -1
  for (int32_t& r : cb_register) r = -1;
  for (int32_t& r : texture_register) r = -1;
  for (int32_t& r : sampler_register) r = -1;
  uint32_t cb_size[kMaxConstantBuffers] = {};    // by slot (b#): the size declared, in vec4s; 0: not declared
  uint32_t immediate_buffer_size = 0;            // vec4s of the declared immediate constant buffer
  // The register of cb<slot>[0] in the program's constant block: the declared buffers one after the other in slot order (those of bound_mask are buffers of their own, not in it).
  auto cb_base = [&](uint32_t slot) {
    uint32_t base = constant_base;
    for (uint32_t k = 0; k < slot; ++k) base += (bound_mask >> k & 1) ? 0u : cb_size[k];
    return base;
  };
  auto cb_limit = [&](uint32_t slot) { return (bound_mask >> slot & 1) ? kMaxBoundConstantRegisters : kMaxConstantRegisters; };
  const bool vertex = program_type == 1, pixel = program_type == 0;
  const bool compute = program_type == 5;
  const bool geometry = program_type == 2, hull = program_type == 3, domain = program_type == 4;
  const bool patch_stage = hull || domain;
  int phase = 0;   // a hull shader: 0 declarations, 1 control point, 2 fork, 3 join
  uint32_t input_points = 0, output_points = 0;
  bool control_point_phase = false;   // a hull shader: it has a control point phase (without one the control points pass through: hs_pass_through_)
  bool tess_domain_declared = false, tess_output_declared = false;
  uint32_t factors_domain = 0;   // which domain the tessellation factors a hull shader writes are for (0: none yet)
  bool geometry_input_declared = false, geometry_output_declared = false;
  uint32_t declared_input_vertices = 0;   // (the vertex count of a geometry shader's dcl_input v[N][register], 0 before one)
  uint32_t geometry_vertices = 0;   // the vertices of an input primitive
  bool thread_group_declared = false;

  UniquePointer<D3d9Program> program = UniquePointer<D3d9Program>::make(allocator, allocator);
  if (!program) [[unlikely]] return status::kNoMemory;
  program->stage_ = vertex ? graphics::ShaderStage::Vertex : compute ? graphics::ShaderStage::Compute : geometry ? graphics::ShaderStage::Geometry : hull ? graphics::ShaderStage::Hull : domain ? graphics::ShaderStage::Domain : graphics::ShaderStage::Fragment;
  program->major_ = major;
  program->minor_ = minor;

  // What the input and output registers are.
  int8_t in_slot[kRegisters], out_slot[kRegisters];
  int8_t in_sys[kRegisters];   // an input register that is a system value (SysValue), or -1
  for (int8_t& s : in_sys) s = -1;
  for (int8_t& s : in_slot) s = kSlotNone;
  for (int8_t& s : out_slot) s = kSlotNone;
  int8_t stream_slot[graphics::kMaxGeometryStreams][kRegisters];   // (a geometry shader's output registers by the stream they belong to: the registers are shared, the meanings are not)
  for (auto& row : stream_slot)
    for (int8_t& s : row) s = kSlotNone;
  uint32_t streams_declared = 0;
  SigElement elements[kRegisters];
  uint32_t count = 0;
  if (!isgn.empty()) {
    if (!read_signature(isgn, isgn_size, elements, &count)) [[unlikely]] return status::kInvalidParameter;
    for (uint32_t i = 0; i < count; ++i)
      if (elements[i].reg < kRegisters) merge_slot(&in_slot[elements[i].reg], signature_slot(elements[i], geometry || patch_stage));   // (a geometry, hull or domain shader's inputs include the position)
    if (!vertex && !compute) {
      // (clip and cull distances read by a pixel shader - interpolated - or of the input vertices of a geometry, hull or domain shader: the components of their registers are taken from
      // the distances; a register with nothing else is read for them alone)
      DistancePacking packing;
      const NtStatus packed = pack_distances(elements, count, &packing);
      if (packed != status::kSuccess) [[unlikely]] return packed;
      for (uint32_t k = 0; k < packing.clip + packing.cull; ++k) {
        const uint8_t reg = packing.entry[k].reg;
        if (in_slot[reg] == kSlotNone) in_slot[reg] = kSlotDistance;
        else if (in_slot[reg] < 0 && in_slot[reg] != kSlotDistance) [[unlikely]] return dxbc_refused(__LINE__);   // (in the position's register)
        program->distance_in_[k] = {reg, packing.entry[k].component, static_cast<uint8_t>(k)};
      }
      program->distance_in_count_ = static_cast<uint8_t>(packing.clip + packing.cull);
      if (packing.cull) program->extra_features4_ |= graphics::kFeature4CullDistances;
    }
  }
  if (vertex || geometry || patch_stage) {
    if (vertex)
      for (uint32_t i = 0; i < graphics::kMaxVertexAttributes; ++i) in_slot[i] = static_cast<int8_t>(i);   // (vN is attribute location N)
    if (osgn.empty() || !read_signature(osgn, osgn_size, elements, &count, osgn_streams)) [[unlikely]] return status::kInvalidParameter;
    int8_t first_stream[kRegisters];
    for (int8_t& s : first_stream) s = -1;
    int32_t layer_register = -1, viewport_register = -1;
    for (uint32_t i = 0; i < count; ++i) {
      if (elements[i].reg >= kRegisters || elements[i].stream >= graphics::kMaxGeometryStreams) continue;
      // (SV_RenderTargetArrayIndex: the layer of the targets the primitive goes to, which a geometry shader writes - or a vertex or domain shader -; SV_ViewportArrayIndex its viewport)
      const bool layer = names_equal(elements[i].name, "SV_RENDERTARGETARRAYINDEX") && elements[i].index == 0;
      const bool viewport = names_equal(elements[i].name, "SV_VIEWPORTARRAYINDEX") && elements[i].index == 0;
      const bool rate = names_equal(elements[i].name, "SV_SHADINGRATE") && elements[i].index == 0;   // (SV_ShadingRate: the primitive's shading rate, of a vertex or geometry shader)
      const bool point_size = elements[i].system_value == kDxbcNamePointSize;   // (the point's size: the private system value of DxgTypes.hpp)
      merge_slot(&stream_slot[elements[i].stream][elements[i].reg],
                 layer ? kSlotLayer : viewport ? kSlotViewport : rate ? kSlotShadingRate : point_size ? kSlotPointSize : signature_slot(elements[i], true));
      // (the component each is in: the compiler packs the two integers into one register, o3.x and o3.y, when it can - that register is then the layer's, and the viewport is read
      // from its component of it)
      const uint8_t component = elements[i].mask & 1 ? 0 : elements[i].mask & 2 ? 1 : elements[i].mask & 4 ? 2 : elements[i].mask & 8 ? 3 : 0;
      if (layer) layer_register = static_cast<int32_t>(elements[i].reg), program->layer_component_ = component;
      if (viewport) viewport_register = static_cast<int32_t>(elements[i].reg), program->viewport_component_ = component;
      if (first_stream[elements[i].reg] < 0) first_stream[elements[i].reg] = static_cast<int8_t>(elements[i].stream);
    }
    if (layer_register >= 0 && layer_register == viewport_register) {
      program->viewport_shares_layer_ = true;
      for (auto& slots : stream_slot) slots[layer_register] = kSlotLayer;
    }
    {
      // The clip and cull distances it writes (stream 0's): a register that holds nothing else is a kRastOut register of its own (State::distance_reg), the others are varyings whose
      // components the distances are taken from as well.
      DistancePacking packing;
      const NtStatus packed = pack_distances(elements, count, &packing);
      if (packed != status::kSuccess) [[unlikely]] return packed;
      for (uint32_t k = 0; k < packing.clip + packing.cull; ++k) {
        const uint8_t reg = packing.entry[k].reg;
        const int8_t slot = stream_slot[0][reg];
        if (slot == kSlotNone || slot == kSlotDistance) {
          for (auto& slots : stream_slot) slots[reg] = kSlotDistance;
        } else if (slot < 0) [[unlikely]] {
          return dxbc_refused(__LINE__);   // (in the register of the position, the layer, the point size ...)
        }
        program->distance_out_[k] = {reg, packing.entry[k].component, static_cast<uint8_t>(k)};
      }
      program->clip_out_ = static_cast<uint8_t>(packing.clip), program->cull_out_ = static_cast<uint8_t>(packing.cull);
      program->distance_registers_[0] = 0xFF, program->distance_registers_[1] = 0xFF;
      uint32_t own = 0;
      for (const uint8_t reg : packing.registers)
        if (reg != 0xFF && stream_slot[0][reg] == kSlotDistance) program->distance_registers_[own++] = reg;
      if (packing.cull) program->extra_features4_ |= graphics::kFeature4CullDistances;
    }
    for (uint32_t r = 0; r < kRegisters; ++r)   // (a register of several streams: the first stream's until the instructions say which)
      if (first_stream[r] >= 0) out_slot[r] = stream_slot[first_stream[r]][r];
  } else if (pixel && !osgn.empty()) {
    if (!read_signature(osgn, osgn_size, elements, &count, osgn_streams)) [[unlikely]] return status::kInvalidParameter;
    int32_t depth_register = -1;
    for (uint32_t i = 0; i < count; ++i) {
      if (elements[i].reg >= kRegisters) continue;
      const bool depth = elements[i].system_value == 65 || names_equal(elements[i].name, "SV_DEPTH");
      if (!depth) continue;
      if (depth_register >= 0 && depth_register != static_cast<int32_t>(elements[i].reg)) [[unlikely]] return status::kInvalidParameter;
      depth_register = static_cast<int32_t>(elements[i].reg);
      out_slot[elements[i].reg] = kSlotDepth;
      program->writes_depth_ = true;
    }
  } else {
    out_slot[0] = 0;
  }

  // The temporaries' components a hull shader moved vOutputControlPointID into (mov rN.c, vOutputControlPointID) in the run of instructions without flow control being read,
  // not written since: an input indexed by one is the control point being made (as vicp[vOutputControlPointID]).
  struct CpIdMark {
    uint32_t temp;
    uint8_t component;
  };
  CpIdMark cp_id_marks[8];
  uint32_t cp_id_mark_count = 0;
  auto cp_id_marked = [&](uint32_t temp, uint8_t component) {
    for (uint32_t k = 0; k < cp_id_mark_count; ++k)
      if (cp_id_marks[k].temp == temp && cp_id_marks[k].component == component) return true;
    return false;
  };

  // --- operands
  auto read_operand = [&](ByteReader& p, Operand* o) -> NtStatus {
    const uint32_t t = p.le32();
    if (!p.ok()) [[unlikely]] return status::kInvalidParameter;
    o->components = t & 3;
    const uint32_t selection = (t >> 2) & 3, bits = (t >> 4) & 0xFF;
    o->type = (t >> 12) & 0xFF;
    o->dims = (t >> 20) & 3;
    if (o->components == 3) [[unlikely]] return dxbc_refused(__LINE__);   // N components
    if (o->components == 2) {
      if (selection == 0) o->mask = static_cast<uint8_t>(bits & 0xF);
      else if (selection == 1)
        for (uint32_t i = 0; i < 4; ++i) o->swizzle[i] = static_cast<uint8_t>((bits >> (2 * i)) & 3);
      else
        for (uint32_t i = 0; i < 4; ++i) o->swizzle[i] = static_cast<uint8_t>(bits & 3);
    } else {
      for (uint8_t& s : o->swizzle) s = 0;
    }
    if (t >> 31) {
      const uint32_t e = p.le32();
      if (!p.ok() || (e >> 31)) [[unlikely]] return dxbc_refused(__LINE__);
      if ((e & 0x3F) == 1) o->modifier = static_cast<uint8_t>((e >> 6) & 0xF);
      if (o->modifier > 3) [[unlikely]] return dxbc_refused(__LINE__);
    }
    if (o->dims > 3) [[unlikely]] return status::kInvalidParameter;
    for (uint32_t i = 0; i < o->dims; ++i) {
      const uint32_t representation = (t >> (22 + 3 * i)) & 7;
      if (representation == 0) {
        o->index[i] = p.le32();
      } else if ((representation == 2 || representation == 3) && i + 1 == o->dims && (o->type == kOpConstantBuffer || o->type == kOpImmediateConstantBuffer)) {
        // The last index is relative: an immediate (representation 3), then the operand that gives the rest - a temporary's component, as fxc writes it.
        o->index[i] = representation == 3 ? p.le32() : 0;
        const uint32_t sub = p.le32();
        if (!p.ok() || ((sub >> 12) & 0xFF) != kOpTemp || ((sub >> 20) & 3) != 1 || ((sub >> 22) & 7) != 0 || (sub >> 31)) [[unlikely]] return dxbc_refused(__LINE__);
        o->relative = true;
        o->relative_component = static_cast<uint8_t>(((sub >> 2) & 3) == 2 ? (sub >> 4) & 3 : (sub >> 4) & 3);   // (select_1, or the first of a swizzle)
        const uint32_t temp = p.le32();
        if (!p.ok() || temp >= kMaxTemps) [[unlikely]] return dxbc_refused(__LINE__);
        o->relative_temp = static_cast<uint16_t>(temp);
      } else if ((representation == 2 || representation == 3) && i == 0 && o->dims == 2 && (patch_stage || geometry) && (o->type == kOpInput || o->type == kOpInputControlPoint)) {
        // vicp[vOutputControlPointID][register]: the control point being made - or vicp[rN.c + 0][register] with rN.c holding vOutputControlPointID (moved there in the same
        // straight run of instructions, not written since: what the compiler makes of it in a subroutine). Any other temporary's component (plus the immediate) picks the vertex
        // or control point at run time: v[r0.x + 1][2] of a geometry shader's loop over its vertices (vertex_relative: emit chooses among them)
        const uint32_t offset = representation == 3 ? p.le32() : 0;
        const uint32_t sub = p.le32();
        if (!p.ok() || (sub >> 31)) [[unlikely]] return dxbc_refused(__LINE__);
        if (((sub >> 12) & 0xFF) == kOpTemp && ((sub >> 20) & 3) == 1 && ((sub >> 22) & 7) == 0 && (sub & 3) == 2) {
          const uint32_t temp = p.le32();
          const uint8_t component = static_cast<uint8_t>(((sub >> 2) & 3) == 0 ? 0 : (sub >> 4) & 3);
          if (!p.ok() || temp >= kMaxTemps) [[unlikely]] return dxbc_refused(__LINE__);
          if (patch_stage && offset == 0 && cp_id_marked(temp, component)) {
            o->vertex_from_id = true;
            o->index[0] = 0;
          } else {
            o->vertex_relative = true;
            o->vertex_temp = static_cast<uint16_t>(temp), o->vertex_component = component;
            o->index[0] = offset;
          }
        } else if (((sub >> 12) & 0xFF) == kOpOutputControlPointId && ((sub >> 20) & 3) == 0 && offset == 0 && patch_stage) {
          o->vertex_from_id = true;
          o->index[0] = 0;
        } else {
          return dxbc_refused(__LINE__);
        }
      } else {
        return dxbc_refused(__LINE__);   // 64-bit indices, relative anywhere else
      }
    }
    if (o->type == kOpImmediate) {
      if (o->components == 1) {
        const float v = __builtin_bit_cast(float, p.le32());
        for (float& f : o->imm) f = v;
      } else if (o->components == 2) {
        for (float& f : o->imm) f = __builtin_bit_cast(float, p.le32());
      } else {
        return status::kInvalidParameter;
      }
    }
    return p.ok() ? status::kSuccess : status::kInvalidParameter;
  };

  auto literal = [&](const float v[4], uint16_t* number) -> NtStatus {
    for (const Def& d : program->defs_.view()) {
      if (d.number < kLiteralBase || d.number >= kImmediateBufferBase) continue;
      bool same = true;
      for (uint32_t k = 0; k < 4; ++k) same = same && __builtin_bit_cast(uint32_t, d.value[k]) == __builtin_bit_cast(uint32_t, v[k]);
      if (same) {
        *number = d.number;
        return status::kSuccess;
      }
    }
    uint32_t literals = 0;
    for (const Def& d : program->defs_.view())
      if (d.number >= kLiteralBase && d.number < kImmediateBufferBase) ++literals;
    if (literals >= 256) [[unlikely]] return dxbc_refused(__LINE__);
    *number = static_cast<uint16_t>(kLiteralBase + literals);
    return program->defs_.push_back({*number, {v[0], v[1], v[2], v[3]}}) ? status::kSuccess : status::kNoMemory;
  };

  auto to_src = [&](const Operand& o, Instr::Src* s) -> NtStatus {
    for (uint32_t i = 0; i < 4; ++i) s->swizzle[i] = o.swizzle[i];
    s->modifier = o.modifier == 1 ? kModNeg : o.modifier == 2 ? kModAbs : o.modifier == 3 ? kModAbsNeg : kModNone;
    switch (o.type) {
      case kOpTemp:
        if (o.dims != 1 || o.index[0] >= kMaxTemps) [[unlikely]] return dxbc_refused(__LINE__);
        s->type = kTemp, s->number = static_cast<uint16_t>(o.index[0]);
        return status::kSuccess;
      case kOpViewIdPrivate:   // (SV_ViewID: any graphics stage; a device without view instancing draws every draw as view 0, as Direct3D 12 lets a driver without it do)
        if (compute || o.dims != 0) [[unlikely]] return dxbc_refused(__LINE__);
        s->type = kSysValue, s->number = kSysViewId;
        program->uses_system_values_ = true;
        return status::kSuccess;
      case kOpSampleIndexPrivate:   // (SV_SampleIndex of a pixel shader from the DXIL translator, which has no input register for it: the shader runs for each sample)
        if (!pixel || o.dims != 0) [[unlikely]] return dxbc_refused(__LINE__);
        s->type = kSysValue, s->number = kSysSampleIndex;
        program->uses_system_values_ = true;
        program->sample_shading_ = true;
        program->extra_features3_ |= graphics::kFeature3SampleShading;
        return status::kSuccess;
      case kOpInputCoverage: case kOpInnerCoverage:   // (vCoverage, vInnerCoverage: a pixel shader's)
        if (!pixel || o.dims != 0) [[unlikely]] return dxbc_refused(__LINE__);
        s->type = kSysValue, s->number = o.type == kOpInputCoverage ? kSysCoverage : kSysInnerCoverage;
        program->uses_system_values_ = true;
        program->extra_features3_ |= o.type == kOpInputCoverage ? graphics::kFeature3Coverage : graphics::kFeature3InnerCoverage;
        return status::kSuccess;
      case kOpHelperLanePrivate:   // (IsHelperLane: a pixel shader's)
        if (vertex || geometry || patch_stage || compute || o.dims != 0) [[unlikely]] return dxbc_refused(__LINE__);
        s->type = kSysValue, s->number = kSysHelperLane;
        program->uses_system_values_ = true;
        return status::kSuccess;
      case kOpBarycentricsPrivate: case kOpBarycentricsLinearPrivate:   // (SV_Barycentrics: a pixel shader's)
        if (vertex || geometry || patch_stage || compute || o.dims != 0) [[unlikely]] return dxbc_refused(__LINE__);
        s->type = kSysValue, s->number = o.type == kOpBarycentricsPrivate ? kSysBarycentrics : kSysBarycentricsLinear;
        program->uses_system_values_ = true;
        program->extra_features2_ |= graphics::kFeature2Barycentrics;
        return status::kSuccess;
      case kOpInputControlPoint:
      case kOpInput: {
        if (!vertex && !geometry && !patch_stage && !compute && o.type == kOpInput && o.dims == 2) {
          // v[vertex][register] of a pixel shader: the input as vertex 0, 1 or 2 of the primitive made it (GetAttributeAtVertex, from the DXIL translator)
          if (o.index[0] >= 3 || o.index[1] >= kRegisters || (in_slot[o.index[1]] < 0 && in_slot[o.index[1]] != kSlotDistance)) [[unlikely]] return dxbc_refused(__LINE__);
          s->type = kInput, s->number = static_cast<uint16_t>(o.index[1]), s->slot = in_slot[o.index[1]], s->vertex = static_cast<uint8_t>(o.index[0]);
          s->at_vertex = true;
          program->uses_system_values_ = true;
          program->extra_features2_ |= graphics::kFeature2Barycentrics;
          return status::kSuccess;
        }
        if (geometry || patch_stage) {
          // v[vertex][register]: the vertex immediate, or for a hull shader's control point phase the control point being made
          const uint32_t limit = geometry ? geometry_vertices : input_points;
          if (o.dims != 2 || (!o.vertex_from_id && !o.vertex_relative && o.index[0] >= limit) || o.index[1] >= kRegisters || in_slot[o.index[1]] == kSlotNone) [[unlikely]] return dxbc_refused(__LINE__);
          if (o.vertex_from_id && !(hull && phase == 1)) [[unlikely]] return dxbc_refused(__LINE__);
          if (o.vertex_relative && (limit == 0 || limit > graphics::kMaxPatchControlPoints || o.index[0] >= 256)) [[unlikely]] return dxbc_refused(__LINE__);
          s->type = kInput, s->number = static_cast<uint16_t>(o.index[1]), s->slot = in_slot[o.index[1]], s->vertex = static_cast<uint8_t>(o.index[0]);
          s->vertex_from_id = o.vertex_from_id;
          if (o.vertex_relative) s->vertex_temp = static_cast<int16_t>(o.vertex_temp), s->vertex_component = o.vertex_component;
          return status::kSuccess;
        }
        if (o.dims == 1 && o.index[0] < kRegisters && in_sys[o.index[0]] >= 0) {
          s->type = kSysValue, s->number = static_cast<uint16_t>(in_sys[o.index[0]]);
          program->uses_system_values_ = true;
          return status::kSuccess;
        }
        if (o.dims != 1 || o.index[0] >= kRegisters || (in_slot[o.index[0]] < 0 && in_slot[o.index[0]] != kSlotDistance)) [[unlikely]] return dxbc_refused(__LINE__);
        s->type = kInput, s->number = static_cast<uint16_t>(o.index[0]), s->slot = in_slot[o.index[0]];
        return status::kSuccess;
      }
      case kOpInputPatchConstant:
        if (!domain || o.dims != 1 || o.index[0] >= graphics::kMaxPatchRegisters) [[unlikely]] return dxbc_refused(__LINE__);
        s->type = kPatchIn, s->number = static_cast<uint16_t>(o.index[0]);
        return status::kSuccess;
      case kOpOutputControlPointId:
        if (!hull || phase != 1) [[unlikely]] return dxbc_refused(__LINE__);
        s->type = kSysValue, s->number = kSysOutputControlPointId;
        return status::kSuccess;
      case kOpGsInstanceId:
        if (!geometry) [[unlikely]] return dxbc_refused(__LINE__);
        s->type = kSysValue, s->number = kSysGsInstanceId;
        return status::kSuccess;
      case kOpInputPrimitiveId:   // (a geometry shader's vPrim: the primitive's number in the draw)
        if (!geometry) [[unlikely]] return dxbc_refused(__LINE__);
        s->type = kSysValue, s->number = kSysPrimitiveId;
        program->uses_system_values_ = true;
        return status::kSuccess;
      case kOpDomainPoint:
        if (!domain) [[unlikely]] return dxbc_refused(__LINE__);
        s->type = kSysValue, s->number = kSysDomainLocation;
        return status::kSuccess;
      case kOpThreadId: case kOpThreadGroupId: case kOpThreadIdInGroup: case kOpThreadIdFlat:
        if (!compute) [[unlikely]] return dxbc_refused(__LINE__);
        s->type = kSysValue;
        s->number = o.type == kOpThreadId ? kSysDispatchThreadId : o.type == kOpThreadGroupId ? kSysGroupId : o.type == kOpThreadIdInGroup ? kSysGroupThreadId : kSysGroupIndex;
        return status::kSuccess;
      case kOpConstantBuffer: {
        uint32_t slot, element;
        if (v51) {
          // cb[range][index][element]: the range declared as b<slot>, its one register, an element
          if (o.dims != 3 || o.index[0] >= 8 || cb_register[o.index[0]] < 0 || cb_register[o.index[0]] >= static_cast<int32_t>(kMaxConstantBuffers)) [[unlikely]] return dxbc_refused(__LINE__);
          slot = static_cast<uint32_t>(cb_register[o.index[0]]);
          if (o.index[1] != slot) [[unlikely]] return dxbc_refused(__LINE__);
          element = o.index[2];
        } else {
          if (o.dims != 2 || o.index[0] >= kMaxConstantBuffers) [[unlikely]] return dxbc_refused(__LINE__);
          slot = o.index[0];
          element = o.index[1];
        }
        const uint32_t size = cb_size[slot];
        if (size == 0 || (!o.relative && element >= size) || element > size) [[unlikely]] return dxbc_refused(__LINE__);
        if (bound_mask >> slot & 1) {
          // (a bound constant buffer: element `element` of the stage's cb<slot>, read from its storage slot; with a relative address it stays below the declared size)
          s->type = kBoundConst, s->number = static_cast<uint16_t>(element), s->buffer = static_cast<uint16_t>(graphics::constant_buffer_slot(program->stage_, slot));
          s->relative_limit = static_cast<uint16_t>(size);
          if (o.relative) s->relative = true, s->relative_temp = static_cast<int16_t>(o.relative_temp), s->relative_component = o.relative_component;
          return status::kSuccess;
        }
        const uint32_t base = cb_base(slot);
        s->type = kConst, s->number = static_cast<uint16_t>(base + element);
        if (o.relative) {
          s->relative = true, s->relative_temp = static_cast<int16_t>(o.relative_temp), s->relative_component = o.relative_component, s->relative_limit = static_cast<uint16_t>(base + size);
        }
        return status::kSuccess;
      }
      case kOpImmediateConstantBuffer:
        if (o.dims != 1 || immediate_buffer_size == 0 || (!o.relative && o.index[0] >= immediate_buffer_size) || o.index[0] > immediate_buffer_size) [[unlikely]] return dxbc_refused(__LINE__);
        s->type = kConst, s->number = static_cast<uint16_t>(kImmediateBufferBase + o.index[0]);
        if (o.relative) {
          s->relative = true, s->relative_temp = static_cast<int16_t>(o.relative_temp), s->relative_component = o.relative_component;
          s->relative_limit = static_cast<uint16_t>(kImmediateBufferBase + immediate_buffer_size);
        }
        return status::kSuccess;
      case kOpImmediate: {
        uint16_t number = 0;
        const NtStatus r = literal(o.imm, &number);
        s->type = kConst, s->number = number;
        return r;
      }
      default: return dxbc_refused(__LINE__);
    }
  };

  uint32_t color_outputs = 1;   // (SV_Target0 .. n-1 of a pixel shader)
  auto to_dst = [&](const Operand& o, Instr::Dst* d) -> NtStatus {
    d->mask = o.mask;
    if (o.type == kOpOutputCoverage && o.components == 1) d->mask = 1;   // (oMask: one component)
    else if (o.components != 2) [[unlikely]] return status::kInvalidParameter;
    switch (o.type) {
      case kOpTemp:
        if (o.dims != 1 || o.index[0] >= kMaxTemps) [[unlikely]] return dxbc_refused(__LINE__);
        d->type = kTemp, d->number = static_cast<uint16_t>(o.index[0]);
        return status::kSuccess;
      case kOpOutputCoverage:   // (oMask: the samples a pixel shader's result reaches)
        if (!pixel || o.dims != 0) [[unlikely]] return dxbc_refused(__LINE__);
        d->type = kCoverageOut, d->number = 0;
        program->writes_coverage_ = true;
        program->extra_features3_ |= graphics::kFeature3Coverage;
        return status::kSuccess;
      case kOpOutput: {
        if (o.dims != 1 || o.index[0] >= kRegisters) [[unlikely]] return dxbc_refused(__LINE__);
        if (hull && (phase == 2 || phase == 3)) {   // (a patch constant register)
          if (o.index[0] >= graphics::kMaxPatchRegisters) [[unlikely]] return dxbc_refused(__LINE__);
          d->type = kPatchOut, d->number = static_cast<uint16_t>(o.index[0]);
          return status::kSuccess;
        }
        if (!vertex && !geometry && !patch_stage) {
          if (out_slot[o.index[0]] == kSlotDepth) {
            d->type = kDepthOut, d->slot = 0, d->mask = 1;   // (SV_Depth is scalar, in component x)
            program->writes_depth_ = true;
            return status::kSuccess;
          }
          if (o.index[0] >= graphics::kMaxColorTargets) [[unlikely]] return dxbc_refused(__LINE__);   // (SV_Target0..3)
          d->type = kColorOut, d->slot = static_cast<int8_t>(o.index[0]);
          if (o.index[0] + 1 > color_outputs) color_outputs = o.index[0] + 1;
          return status::kSuccess;
        }
        const int8_t slot = out_slot[o.index[0]];
        if (slot == kSlotNone) [[unlikely]] return dxbc_refused(__LINE__);
        if (slot == kSlotLayer || slot == kSlotViewport) {
          // (from a geometry shader; from a vertex or domain shader it is Direct3D 11.3's VPAndRTArrayIndexFromAnyShaderFeedingRasterizer: kFeature2LayerFromAnyStage. A hull shader's
          // outputs do not reach the rasterizer)
          if (!geometry && !vertex && !(patch_stage && !hull)) [[unlikely]] return dxbc_refused(__LINE__);
          d->type = kRastOut, d->slot = slot;
          d->number = static_cast<uint16_t>(o.index[0]);
          (slot == kSlotLayer ? program->writes_layer_ : program->writes_viewport_) = true;
          if (slot == kSlotLayer && program->viewport_shares_layer_) program->writes_viewport_ = true;
          if (!geometry) program->layer_before_geometry_ = true;
          return status::kSuccess;
        }
        if (slot == kSlotPointSize) {
          if (!geometry && !vertex && !domain) [[unlikely]] return dxbc_refused(__LINE__);   // (a hull shader's outputs do not reach the rasterizer)
          d->type = kRastOut, d->slot = slot;
          d->number = static_cast<uint16_t>(o.index[0]);
          program->writes_point_size_ = true;
          program->extra_features3_ |= graphics::kFeature3PointSize;
          return status::kSuccess;
        }
        if (slot == kSlotDistance) {   // (a register of clip and cull distances alone)
          d->type = kRastOut, d->slot = slot;
          d->number = static_cast<uint16_t>(o.index[0]);
          return status::kSuccess;
        }
        if (slot == kSlotShadingRate) {
          if (!geometry && !vertex) [[unlikely]] return dxbc_refused(__LINE__);   // (a domain shader's does not reach the rasterizer as a rate: Direct3D says vertex and geometry shaders)
          d->type = kRastOut, d->slot = slot;
          d->number = static_cast<uint16_t>(o.index[0]);
          program->extra_features2_ |= graphics::kFeature2ShadingRate;
          return status::kSuccess;
        }
        if (slot == kSlotPosition) d->type = kRastOut, d->slot = kSlotPosition;
        else d->type = kAttrOut, d->slot = slot;
        d->number = static_cast<uint16_t>(o.index[0]);
        return status::kSuccess;
      }
      default: return dxbc_refused(__LINE__);
    }
  };

  struct Alu {
    uint32_t dxbc;
    uint16_t op;
    uint8_t sources;
    bool vector;
  };
  static const Alu kAlu[] = {
      {kMov4, kMov, 1, false},   {kAdd4, kAdd, 2, false},     {kMul4, kMul, 2, false},   {kMad4, kMad, 3, false},      {kDiv4, kDiv, 2, false},     {kDp2_4, kDp2, 2, false},
      {kDp3_4, kDp3, 2, false},  {kDp4_4, kDp4, 2, false},    {kMin4, kMin, 2, false},   {kMax4, kMax, 2, false},      {kEq4, kSeq, 2, false},      {kNe4, kSne, 2, false},
      {kLt4, kSlt, 2, false},    {kGe4, kSge, 2, false},      {kExp4, kExp, 1, true},    {kLog4, kLog, 1, true},       {kRsq4, kRsq, 1, true},      {kSqrt4, kSqrt, 1, false},
      {kFrc4, kFrc, 1, false},   {kRoundNe4, kRoundNe, 1, false}, {kRoundNi4, kFloor, 1, false}, {kRoundPi4, kCeil, 1, false}, {kRoundZ4, kTrunc, 1, false}, {kMovc4, kSelect, 3, false},
      // integer and bitwise (opcode numbers of d3d10tokenizedprogramformat.hpp)
      {30, kIAdd, 2, false}, {40, kINeg, 1, false}, {35, kIMad, 3, false}, {36, kIMax, 2, false}, {37, kIMin, 2, false}, {83, kUMax, 2, false}, {84, kUMin, 2, false}, {82, kUMad, 3, false},
      {41, kIShl, 2, false}, {42, kIShr, 2, false}, {85, kUShr, 2, false}, {1, kAnd, 2, false}, {60, kOr, 2, false}, {87, kXor, 2, false}, {59, kNot, 1, false},
      {27, kFtoI, 1, false}, {28, kFtoU, 1, false}, {43, kItoF, 1, false}, {86, kUtoF, 1, false}, {32, kIEq, 2, false}, {39, kINe, 2, false}, {34, kILt, 2, false}, {33, kIGe, 2, false},
      {79, kULt, 2, false}, {80, kUGe, 2, false},
      {130, kF32ToF16, 1, false}, {131, kF16ToF32, 1, false},
      // bit operations of Shader Model 5 (countbits, firstbit_hi / _lo / _shi, ubfe, ibfe, bfi, bfrev)
      {134, kCountBits, 1, false}, {135, kFirstBitHi, 1, false}, {136, kFirstBitLo, 1, false}, {137, kFirstBitSHi, 1, false}, {138, kUBfe, 3, false}, {139, kIBfe, 3, false},
      {140, kBfi, 4, false}, {141, kBfrev, 1, false},
      // double precision (opcode numbers of d3d11tokenizedprogramformat.hpp)
      {191, kDAdd, 2, false}, {192, kDMax, 2, false}, {193, kDMin, 2, false}, {194, kDMul, 2, false}, {195, kDEq, 2, false}, {196, kDGe, 2, false}, {197, kDLt, 2, false}, {198, kDNe, 2, false},
      {199, kDMov, 1, false}, {200, kDMovc, 3, false}, {201, kDToF, 1, false}, {202, kFToD, 1, false}, {209, kDDiv, 2, false}, {210, kDFma, 3, false}, {211, kDRcp, 1, false},
      {213, kDToI, 1, false}, {214, kDToU, 1, false}, {215, kIToD, 1, false}, {216, kUToD, 1, false},
      // derivatives (Shader Model 4 has the one kind: fine here)
      {11, kDdx, 1, false}, {12, kDdy, 1, false}, {122, kDdxCoarse, 1, false}, {123, kDdx, 1, false}, {124, kDdyCoarse, 1, false}, {125, kDdy, 1, false},
  };

  List<uint32_t> open_ifs(allocator);
  constexpr uint64_t kMaxNesting = 64;   // (loops in loops, ifs in ifs: Direct3D's limit of flow control nesting; switches and subroutines add loops and ifs of their own)
  bool returned = false;
  // Open loops: where each began, how many ifs were open then, and the breaks / continues waiting for their endloop.
  struct LoopFrame {
    uint32_t begin, ifs;
  };
  List<LoopFrame> loops(allocator);
  List<uint64_t> pending_exits(allocator), pending_continues(allocator);   // (loop depth << 32) | instruction index
  uint32_t tail_block = 0, tail_start = 0;   // (kDxbcTailBegin: the block + 1 of the copy being read, and where its instructions began)
  auto emit_one = [&](Instr& ins) -> NtStatus {
    if (program->code_.count() >= kMaxInstructions) [[unlikely]] return dxbc_refused(__LINE__);
    const uint32_t index = static_cast<uint32_t>(program->code_.count());
    ins.tail = tail_block;
    ins.tail_at = tail_block ? index - tail_start : 0;
    if (ins.op == kLoopBegin) {
      if (loops.count() >= kMaxNesting || !loops.push_back({index, static_cast<uint32_t>(open_ifs.count())})) [[unlikely]] return dxbc_refused(__LINE__);
    } else if (ins.op == kLoopEnd) {
      if (!loops.count() || loops[loops.count() - 1].ifs != open_ifs.count()) [[unlikely]] return status::kInvalidParameter;   // (an if that straddles the end)
      const LoopFrame frame = loops[loops.count() - 1];
      const uint64_t depth = loops.count();
      loops.remove_at(loops.count() - 1);
      program->code_[frame.begin].target = index + 1;
      ins.target = frame.begin + 1;
      for (uint64_t i = pending_exits.count(); i > 0; --i)
        if ((pending_exits[i - 1] >> 32) == depth) {
          program->code_[pending_exits[i - 1] & 0xFFFFFFFFu].target = index + 1;
          pending_exits.remove_at(i - 1);
        }
      for (uint64_t i = pending_continues.count(); i > 0; --i)
        if ((pending_continues[i - 1] >> 32) == depth) {
          program->code_[pending_continues[i - 1] & 0xFFFFFFFFu].target = index;
          pending_continues.remove_at(i - 1);
        }
    } else if (ins.op == kBreak0 || ins.op == kBreakNz || ins.op == kBreakZ) {
      if (!loops.count() || !pending_exits.push_back((uint64_t{loops.count()} << 32) | index)) [[unlikely]] return status::kInvalidParameter;
    } else if (ins.op == kContinue0 || ins.op == kContinueNz || ins.op == kContinueZ) {
      if (!loops.count() || !pending_continues.push_back((uint64_t{loops.count()} << 32) | index)) [[unlikely]] return status::kInvalidParameter;
    }
    if (ins.op == kIfNz || ins.op == kIfZ) {
      if (open_ifs.count() >= kMaxNesting || !open_ifs.push_back(index)) [[unlikely]] return dxbc_refused(__LINE__);
    } else if (ins.op == kElse) {
      if (!open_ifs.count()) [[unlikely]] return status::kInvalidParameter;
      Instr& open = program->code_[open_ifs[open_ifs.count() - 1]];
      if (open.op == kElse) [[unlikely]] return status::kInvalidParameter;
      open.target = index + 1;
      open_ifs.remove_at(open_ifs.count() - 1);
      if (!open_ifs.push_back(index)) [[unlikely]] return status::kNoMemory;
    } else if (ins.op == kEndIf) {
      if (!open_ifs.count()) [[unlikely]] return status::kInvalidParameter;
      program->code_[open_ifs[open_ifs.count() - 1]].target = index + 1;
      open_ifs.remove_at(open_ifs.count() - 1);
    }
    return program->code_.push_back(ins) ? status::kSuccess : status::kNoMemory;
  };
  // An instruction whose source is an input of a vertex (control point) a temporary picks (Src::vertex_temp, from v[rN.c + k][register]): that source is first gathered into a
  // temporary above the declared ones - the input of the first vertex, then for each other one a movc of it where the index is that vertex - and the instruction reads that.
  // Every device runs the plain instructions; an index outside the primitive reads the first vertex (Direct3D leaves it undefined).
  uint32_t declared_temps = 0;
  auto emit = [&](Instr& ins) -> NtStatus {
    uint32_t gathered = 0;
    for (uint32_t k = 0; k < ins.src_count && k < 4; ++k) {
      Instr::Src& src = ins.src[k];
      if (src.type != kInput || src.vertex_temp < 0) continue;
      const uint32_t limit = geometry ? geometry_vertices : input_points;
      const uint32_t value_temp = declared_temps + 2 * gathered, cond_temp = value_temp + 1;
      if (limit == 0 || cond_temp >= kMaxTemps - 3) [[unlikely]] return dxbc_refused(__LINE__);   // (the last three are the one-dimensional textures')
      ++gathered;
      Instr::Src vertex_input = src;
      vertex_input.vertex_temp = -1;
      vertex_input.modifier = kModNone;
      for (uint32_t c = 0; c < 4; ++c) vertex_input.swizzle[c] = static_cast<uint8_t>(c);
      Instr first;
      first.op = kMov;
      first.dst.type = kTemp, first.dst.number = static_cast<uint16_t>(value_temp), first.dst.mask = 0xF;
      first.src[0] = vertex_input;
      first.src[0].vertex = 0;
      first.src_count = 1;
      NtStatus st = emit_one(first);
      for (uint32_t v = 1; v < limit && st == status::kSuccess; ++v) {
        Instr test;
        test.op = kIEq;
        test.dst.type = kTemp, test.dst.number = static_cast<uint16_t>(cond_temp), test.dst.mask = 1;
        test.src[0].type = kTemp, test.src[0].number = static_cast<uint16_t>(src.vertex_temp);
        for (uint8_t& c : test.src[0].swizzle) c = src.vertex_component;
        const uint32_t wanted = v - src.vertex;   // (the temporary's value that picks vertex v: v minus the immediate, wrapping as the integers do)
        const float bits[4] = {__builtin_bit_cast(float, wanted), __builtin_bit_cast(float, wanted), __builtin_bit_cast(float, wanted), __builtin_bit_cast(float, wanted)};
        uint16_t number = 0;
        if ((st = literal(bits, &number)) != status::kSuccess) break;
        test.src[1].type = kConst, test.src[1].number = number;
        test.src_count = 2;
        if ((st = emit_one(test)) != status::kSuccess) break;
        Instr pick;
        pick.op = kSelect;
        pick.dst.type = kTemp, pick.dst.number = static_cast<uint16_t>(value_temp), pick.dst.mask = 0xF;
        pick.src[0].type = kTemp, pick.src[0].number = static_cast<uint16_t>(cond_temp);
        for (uint8_t& c : pick.src[0].swizzle) c = 0;
        pick.src[1] = vertex_input;
        pick.src[1].vertex = static_cast<uint8_t>(v);
        pick.src[2].type = kTemp, pick.src[2].number = static_cast<uint16_t>(value_temp);
        pick.src_count = 3;
        st = emit_one(pick);
      }
      if (st != status::kSuccess) [[unlikely]] return st;
      // (the instruction reads the gathered value with its own swizzle and modifier)
      src.type = kTemp, src.number = static_cast<uint16_t>(value_temp), src.slot = kSlotNone, src.vertex = 0, src.vertex_temp = -1;
    }
    return emit_one(ins);
  };

  // Whether the atomic instruction at `at` (its operands) works on a storage image: its u# (the first operand, or the second of an immediate one) was declared typed.
  auto atomic_on_image = [&](const ByteReader& at, uint32_t op) {
    ByteReader peek = at;
    Operand first, second;
    if (read_operand(peek, &first) != status::kSuccess) return false;
    if (op >= 180 && read_operand(peek, &second) != status::kSuccess) return false;
    const Operand& u = op >= 180 ? second : first;
    return u.type == kOpUav && u.dims == 1 && u.index[0] < graphics::kMaxStorageImages && program->image_mask_.test(u.index[0]);
  };

  // One-dimensional textures (texture1d, texture1darray) are two-dimensional ones a texel high, and arrays of those. An access to one goes through the last three
  // temporaries, which such a program may not declare: its coordinate (and the gradients of sample_d) gets a second component - the middle of the row to sample, row 0
  // to load - and an array's layer moves from the second component to the third; resinfo's result gets its second component back (0, or the array's size).
  uint32_t one_d_units = 0;
  auto one_d_fix = [&](Instr& ins) -> NtStatus {
    constexpr uint16_t kScratch = static_cast<uint16_t>(kMaxTemps - 1), kGradX = static_cast<uint16_t>(kMaxTemps - 2), kGradY = static_cast<uint16_t>(kMaxTemps - 3);
    if (declared_temps > kMaxTemps - 3) [[unlikely]] return dxbc_refused(__LINE__);
    const bool array = program->texture_kind_[ins.src[1].number] == graphics::TextureKind::Texture2DArray;
    auto set_literal = [&](uint16_t temp, uint8_t mask, float value) -> NtStatus {
      Instr m;
      m.op = kMov;
      m.dst.type = kTemp, m.dst.number = temp, m.dst.mask = mask;
      Operand o;
      o.type = kOpImmediate, o.components = 2;
      for (float& f : o.imm) f = value;
      NtStatus r = to_src(o, &m.src[0]);
      if (r != status::kSuccess) [[unlikely]] return r;
      m.src_count = 1;
      return emit(m);
    };
    auto copy = [&](uint16_t temp, uint8_t mask, const Instr::Src& from, int component) -> NtStatus {
      Instr m;
      m.op = kMov;
      m.dst.type = kTemp, m.dst.number = temp, m.dst.mask = mask;
      m.src[0] = from;
      if (component >= 0) for (uint8_t& c : m.src[0].swizzle) c = from.swizzle[component];
      m.src_count = 1;
      return emit(m);
    };
    auto plain = [&](Instr::Src* src, uint16_t temp) {
      Instr::Src t;
      t.type = kTemp, t.number = temp;
      *src = t;
    };
    NtStatus r = status::kSuccess;
    if (ins.op == kTexSize) {
      // resinfo: into the scratch register, its second component made right, then where it was asked for
      Instr::Dst wanted = ins.dst;
      uint8_t swizzle[4];
      for (uint32_t k = 0; k < 4; ++k) swizzle[k] = ins.tex_swizzle[k], ins.tex_swizzle[k] = static_cast<uint8_t>(k);      // (the components in their places first)
      ins.dst.type = kTemp, ins.dst.number = kScratch, ins.dst.mask = 0xF, ins.dst.saturate = false;
      if ((r = emit(ins)) != status::kSuccess) return r;
      if (array) {
        Instr::Src layers;
        layers.type = kTemp, layers.number = kScratch;
        if ((r = copy(kScratch, 2, layers, 2)) != status::kSuccess) return r;      // (the size of the array, from the third component)
        if ((r = set_literal(kScratch, 4, 0.0f)) != status::kSuccess) return r;
      } else if ((r = set_literal(kScratch, 2, 0.0f)) != status::kSuccess) {
        return r;
      }
      Instr m;
      m.op = kMov;
      m.dst = wanted;
      m.src[0].type = kTemp, m.src[0].number = kScratch;
      for (uint32_t k = 0; k < 4; ++k) m.src[0].swizzle[k] = swizzle[k];
      m.src_count = 1;
      return emit(m);
    }
    const float row = ins.op == kTexFetch ? 0.0f : 0.5f;      // (a load names texel 0; a lookup the middle of the one row)
    if ((r = copy(kScratch, 0xF, ins.src[0], -1)) != status::kSuccess) return r;
    if (array && (r = copy(kScratch, 4, ins.src[0], 1)) != status::kSuccess) return r;
    if ((r = set_literal(kScratch, 2, row)) != status::kSuccess) return r;
    plain(&ins.src[0], kScratch);
    if (ins.op == kTexGrad) {
      // (sample_d: the gradients have no second component either)
      if ((r = copy(kGradX, 0xF, ins.src[2], -1)) != status::kSuccess || (r = set_literal(kGradX, 2, 0.0f)) != status::kSuccess) return r;
      if ((r = copy(kGradY, 0xF, ins.src[3], -1)) != status::kSuccess || (r = set_literal(kGradY, 2, 0.0f)) != status::kSuccess) return r;
      plain(&ins.src[2], kGradX);
      plain(&ins.src[3], kGradY);
    }
    return emit(ins);
  };

  // Texture and sampler pairs: the sampler register an s# operand names (5.1: s[range][index], the range's register), and the texture unit a lookup of texture t<texture> with
  // sampler s<sampler> goes through - t<texture>'s own unit, with the sampler of the first lookup of it (most textures are read with one sampler, often s0 for all), and for each
  // other sampler a unit of that pair's own, the first no t# is declared at (the declarations come before the code), so that the units a pipeline has stay few. kNotSupported
  // when the units run out.
  auto sampler_number = [&](const Operand& sampler, uint32_t* number) -> NtStatus {
    if (sampler.type != kOpSampler) [[unlikely]] return dxbc_refused(__LINE__);
    if (v51) {
      if (sampler.dims != 2 || sampler.index[0] >= 8 || sampler_register[sampler.index[0]] < 0 || sampler.index[1] != static_cast<uint32_t>(sampler_register[sampler.index[0]])) [[unlikely]] return dxbc_refused(__LINE__);
      *number = sampler.index[1];
    } else {
      if (sampler.dims != 1) [[unlikely]] return dxbc_refused(__LINE__);
      *number = sampler.index[0];
    }
    return *number < graphics::kMaxTextureUnits ? status::kSuccess : status::kNotSupported;
  };
  uint32_t paired_textures = 0;   // (bit n: t<n>'s own unit has the sampler of its first lookup)
  auto pair_unit = [&](uint32_t texture, uint32_t sampler, uint32_t* unit) -> NtStatus {
    if (texture >= graphics::kMaxTextureUnits || sampler >= graphics::kMaxTextureUnits) [[unlikely]] return dxbc_refused(__LINE__);
    if (!(paired_textures >> texture & 1) && program->unit_texture_[texture] == texture) {
      paired_textures |= 1u << texture;
      program->unit_sampler_[texture] = static_cast<uint8_t>(sampler);
    }
    if (program->unit_texture_[texture] == texture && program->unit_sampler_[texture] == sampler) {
      *unit = texture;
      program->sampled_units_ |= 1u << texture;
      return status::kSuccess;
    }
    for (uint32_t u = 0; u < graphics::kMaxTextureUnits; ++u)
      if (u != program->unit_texture_[u] && program->unit_texture_[u] == texture && program->unit_sampler_[u] == sampler) {
        *unit = u;
        return status::kSuccess;
      }
    for (uint32_t u = 0; u < graphics::kMaxTextureUnits; ++u) {
      if (program->texture_unit_mask_ >> u & 1) continue;
      program->texture_unit_mask_ |= 1u << u;
      program->sampled_units_ |= 1u << u;
      program->unit_texture_[u] = static_cast<uint8_t>(texture);
      program->unit_sampler_[u] = static_cast<uint8_t>(sampler);
      program->texture_kind_[u] = program->texture_kind_[texture];
      program->texture_return_[u] = program->texture_return_[texture];
      program->texture_samples_[u] = program->texture_samples_[texture];
      if (one_d_units >> texture & 1) one_d_units |= 1u << u;
      *unit = u;
      return status::kSuccess;
    }
    return dxbc_refused(__LINE__);
  };

  // The residency feedback forms of the lookups (Shader Model 5 for tiled resources: the ones that end in _s, D3DWDDM1_3_SB_OPCODE_*_FEEDBACK) and the instruction they are a form of:
  // gather4_s 0xDB, gather4_c_s 0xDC, gather4_po_s 0xDD, gather4_po_c_s 0xDE, ld_s 0xDF, ld2dms_s 0xE0, ld_uav_typed_s 0xE1, ld_raw_s 0xE2, ld_structured_s 0xE3, sample_l_s 0xE4,
  // sample_c_lz_s 0xE5, sample_cl_s 0xE6, sample_b_cl_s 0xE7, sample_d_cl_s 0xE8, sample_c_cl_s 0xE9. Their operands are the form's with the status destination after the first and,
  // for the _cl_ ones, the clamp (the finest level of detail) last. `operands`: how many the plain form has after its destination.
  struct FeedbackForm {
    uint32_t base, operands;
    bool clamp;
  };
  auto feedback_form = [](uint32_t op, FeedbackForm* f) {
    static const FeedbackForm kForms[] = {{109, 3, false}, {126, 4, false}, {127, 4, false}, {128, 5, false}, {45, 2, false}, {46, 3, false}, {163, 2, false}, {165, 2, false},
                                          {167, 3, false}, {72, 4, false}, {71, 4, false}, {69, 3, true}, {74, 4, true}, {73, 5, true}, {70, 4, true}};
    if (op < 0xDB || op > 0xE9) return false;
    *f = kForms[op - 0xDB];
    return true;
  };
  bool feedback_unchecked = false;   // (a feedback form was decoded into something that is not a lookup of a texture: refused)

  // What an instruction does to the marks of vOutputControlPointID (applied before the next one): flow control and declarations of phases clear them all, a mov of it into a
  // temporary's component marks that, any other write to a temporary's components clears theirs.
  CpIdMark cp_id_clears[16];
  uint32_t cp_id_pending_clear = 0;
  bool cp_id_clear_all = false, cp_id_pending_mark = false;
  CpIdMark cp_id_new_mark = {0, 0};
  auto note_cp_id_effects = [&](uint32_t token, ConstByteView body) {
    const uint32_t opcode = token & 0x7FF;
    const bool flow = opcode == kIf4 || opcode == kElse4 || opcode == kEndif4 || opcode == kLoop4 || opcode == kEndloop4 || opcode == kBreak4 || opcode == kBreakc4 || opcode == kContinue4 ||
                      opcode == kContinuec4 || opcode == kRet4 || opcode == kHsControlPointPhase4 || opcode == kHsForkPhase4 || opcode == kHsJoinPhase4 || opcode == kCustomData4;
    if (flow) {
      cp_id_clear_all = true;
      return;
    }
    // the operands (after the extended opcode tokens), the temporaries in mask mode among them: the destinations
    ByteReader r(body);
    uint32_t words[127];
    uint32_t n = 0;
    while (!r.at_end() && n < 127) words[n++] = r.le32();
    const ArrayView<const uint32_t> view(words, n);
    uint32_t at = 0;
    for (uint32_t ext = token; (ext >> 31) && at < n;) ext = words[at++];
    bool first = true;
    while (at < n) {
      const uint32_t length = dxbc_operand_words(view, at, n);
      if (!length) {
        cp_id_clear_all = true;   // (not understood: forget them all)
        return;
      }
      const uint32_t t = words[at];
      if (((t >> 12) & 0xFF) == kOpTemp && (t & 3) == 2 && ((t >> 2) & 3) == 0 && ((t >> 20) & 3) == 1 && ((t >> 22) & 7) == 0 && !(t >> 31) && at + 1 < n) {
        const uint32_t mask = (t >> 4) & 0xF;
        for (uint8_t c = 0; c < 4; ++c)
          if ((mask >> c & 1) && cp_id_pending_clear < 16) cp_id_clears[cp_id_pending_clear++] = {words[at + 1], c};
        if (first && opcode == kMov4 && !((token >> 13) & 1) && at + length < n && (mask == 1 || mask == 2 || mask == 4 || mask == 8)) {
          const uint32_t source = words[at + length];
          if (((source >> 12) & 0xFF) == kOpOutputControlPointId && ((source >> 20) & 3) == 0 && !(source >> 31)) {
            cp_id_pending_mark = true;
            cp_id_new_mark = {words[at + 1], static_cast<uint8_t>(mask == 1 ? 0 : mask == 2 ? 1 : mask == 4 ? 2 : 3)};
          }
        }
      }
      first = false;
      at += length;
    }
  };

  // --- the instructions
  while (!in.at_end()) {
    if (feedback_unchecked) [[unlikely]] return dxbc_refused(__LINE__);   // (a status of an instruction that has none)
    const uint32_t token = in.le32();
    if (returned && (token & 0x7FF) != kDxbcTailEnd) [[unlikely]] return dxbc_refused(__LINE__);   // (code after a ret; the end of the copy of a return block it ends may follow)
    uint32_t words = (token >> 24) & 0x7F;
    const uint32_t raw_opcode = token & 0x7FF;
    FeedbackForm form;
    const bool feedback = feedback_form(raw_opcode, &form);
    const uint32_t opcode = feedback ? form.base : raw_opcode;
    if (!in.ok()) [[unlikely]] return status::kInvalidParameter;
    if (opcode == kCustomData4) {
      // The length is the next word. Class 3 is the immediate constant buffer (vec4s, indexed by icb[i]); the other classes (comments, debug information) matter to nothing here.
      const uint32_t data_class = token >> 11, total_words = in.le32();
      if (!in.ok() || total_words < 2) [[unlikely]] return status::kInvalidParameter;
      const uint32_t payload = total_words - 2;
      if (data_class == 3) {
        if (payload % 4 || payload / 4 > kMaxImmediateBuffer || immediate_buffer_size != 0) [[unlikely]] return dxbc_refused(__LINE__);
        immediate_buffer_size = payload / 4;
        for (uint32_t i = 0; i < immediate_buffer_size; ++i) {
          float v[4];
          for (float& f : v) f = __builtin_bit_cast(float, in.le32());
          if (!in.ok()) [[unlikely]] return status::kInvalidParameter;
          if (!program->defs_.push_back({static_cast<uint16_t>(kImmediateBufferBase + i), {v[0], v[1], v[2], v[3]}})) [[unlikely]] return status::kNoMemory;
        }
        continue;
      }
      if (!in.skip(uint64_t{payload} * 4)) [[unlikely]] return status::kInvalidParameter;
      continue;
    }
    if (words < 1) [[unlikely]] return status::kInvalidParameter;
    ConstByteView body = in.take(uint64_t{words - 1} * 4);
    if (!in.ok()) [[unlikely]] return status::kInvalidParameter;
    if (hull) {
      // (the marks of vOutputControlPointID in temporaries: what the instruction before did to them - this one reads them as they are)
      for (uint32_t k = 0; k < cp_id_pending_clear; ++k) {
        for (uint32_t m = 0; m < cp_id_mark_count; ++m)
          if (cp_id_marks[m].temp == cp_id_clears[k].temp && cp_id_marks[m].component == cp_id_clears[k].component) cp_id_marks[m] = cp_id_marks[--cp_id_mark_count];
      }
      if (cp_id_clear_all) cp_id_mark_count = 0;
      if (cp_id_pending_mark && cp_id_mark_count < 8) cp_id_marks[cp_id_mark_count++] = cp_id_new_mark;
      cp_id_pending_clear = 0, cp_id_clear_all = false, cp_id_pending_mark = false;
      note_cp_id_effects(token, body);
    }
    ByteReader p(body);
    // Extended opcode tokens: sample offsets are taken by gather4 and sample_c / sample_c_lz only (and are zero for the rest); the others (resource dimension, return type) change nothing.
    int32_t sample_offset[3] = {0, 0, 0};
    for (uint32_t ext = token; (ext >> 31) != 0;) {
      ext = p.le32();
      if (!p.ok()) [[unlikely]] return status::kInvalidParameter;
      if ((ext & 0x3F) == 1) {
        for (uint32_t k = 0; k < 3; ++k) {
          const int32_t value = static_cast<int32_t>((ext >> (9 + 4 * k)) & 0xF);
          sample_offset[k] = value >= 8 ? value - 16 : value;
        }
        const bool gather = opcode == 109 || opcode == 126, compare = opcode == 70 || opcode == 71;   // (and sample_c / sample_c_lz: a shadow map's taps)
        if ((sample_offset[0] || sample_offset[1] || sample_offset[2]) && (!(gather || compare) || sample_offset[2])) [[unlikely]] return dxbc_refused(__LINE__);
      }
    }
    NtStatus s = status::kSuccess;
    // (a feedback form: its status and clamp are taken out, and the plain form's operands are decoded as the plain form is)
    ByteBuffer plain_operands(allocator);
    Operand feedback_status, feedback_clamp;
    if (feedback) {
      ByteReader q(p.rest());
      Operand o;
      if ((s = read_operand(q, &o)) != status::kSuccess) return s;
      const uint64_t after_dst = q.position();
      if ((s = read_operand(q, &feedback_status)) != status::kSuccess) return s;
      const uint64_t after_status = q.position();
      for (uint32_t k = 0; k < form.operands; ++k)
        if ((s = read_operand(q, &o)) != status::kSuccess) return s;
      const uint64_t after_operands = q.position();
      if (form.clamp && (s = read_operand(q, &feedback_clamp)) != status::kSuccess) return s;
      // (what is left is padding the compiler writes after these instructions' operands: zeros)
      for (ByteReader pad(q.rest()); !pad.at_end();)
        if (pad.le32() != 0 || !pad.ok()) [[unlikely]] return status::kInvalidParameter;
      const ConstByteView rest = p.rest();
      if (!plain_operands.append(rest.first(after_dst)) || !plain_operands.append(rest.subview(after_status, after_operands - after_status))) [[unlikely]] return status::kNoMemory;
      p = ByteReader(plain_operands.view());
      if (feedback_status.type != kOpNull && (feedback_status.type != kOpTemp || feedback_status.components != 2)) [[unlikely]] return dxbc_refused(__LINE__);
      feedback_unchecked = true;
    }
    if (opcode == kDxbcTailBegin || opcode == kDxbcTailEnd) {
      // (a copy of a return block begins or ends)
      if (opcode == kDxbcTailEnd) {
        if (!tail_block || !p.at_end()) [[unlikely]] return status::kInvalidParameter;
        tail_block = 0;
        continue;
      }
      Operand block;
      if ((s = read_operand(p, &block)) != status::kSuccess) return s;
      if (tail_block || !p.at_end() || block.type != kOpImmediate || block.components != 1 || __builtin_bit_cast(uint32_t, block.imm[0]) == ~0u) [[unlikely]] return status::kInvalidParameter;
      tail_block = __builtin_bit_cast(uint32_t, block.imm[0]) + 1;
      tail_start = static_cast<uint32_t>(program->code_.count());
      continue;
    }
    if (opcode >= kDxbcWaveFirst && opcode <= kDxbcWaveLast) {
      // (a wave operation: Shader Model 6's, from the DXIL translator)
      Instr w;
      w.op = static_cast<uint16_t>(kWaveFirst + (opcode - kDxbcWaveFirst));
      w.control = static_cast<uint8_t>((token >> 11) & 0xFF);
      Operand d, site;
      if ((s = read_operand(p, &d)) != status::kSuccess || (s = to_dst(d, &w.dst)) != status::kSuccess) return s;
      const uint8_t sources = kWaveSources[opcode - kDxbcWaveFirst];
      for (uint32_t k = 0; k < sources; ++k) {
        Operand o;
        if ((s = read_operand(p, &o)) != status::kSuccess || (s = to_src(o, &w.src[k])) != status::kSuccess) return s;
      }
      w.src_count = sources;
      if ((s = read_operand(p, &site)) != status::kSuccess) return s;
      if (!p.at_end() || site.type != kOpImmediate || site.components != 1 || w.dst.type != kTemp) [[unlikely]] return status::kInvalidParameter;
      w.stride = __builtin_bit_cast(uint32_t, site.imm[0]);
      const uint8_t type = w.control & 0xF, operation = w.control >> 4;
      const bool typed = w.op == kWaveAllEqual || w.op == kWaveReadLaneAt || w.op == kWaveReadFirst || w.op == kWaveActive || w.op == kWavePrefix || w.op == kQuadReadLaneAt ||
                         w.op == kQuadReadAcross || w.op == kWaveMatch || w.op == kWaveMultiPrefix;
      if (typed && type > kWaveU64) [[unlikely]] return status::kInvalidParameter;
      if ((w.op == kWaveActive || w.op == kWavePrefix || w.op == kWaveMultiPrefix) && operation > kWaveXor) [[unlikely]] return status::kInvalidParameter;
      if (w.op == kQuadReadAcross && (operation < 1 || operation > 3)) [[unlikely]] return status::kInvalidParameter;
      const bool later = w.op == kWaveMatch || w.op == kWaveMultiPrefix || w.op == kWaveMultiPrefixCountBits || w.op == kQuadAny || w.op == kQuadAll;
      program->extra_features3_ |= later ? graphics::kFeature3WaveMatch | graphics::kFeature3WaveOps : graphics::kFeature3WaveOps;
      program->uses_wave_ = true;
      if (pixel) program->uses_system_values_ = true;   // (the function with the FragmentContext: the quad)
      if ((s = emit(w)) != status::kSuccess) return s;
      continue;
    }
    switch (opcode) {
      case 0xEA: {
        // check_access_fully_mapped dst, status: all ones when the status says every texel the lookup read was mapped (the status is 1 then, 0 if not)
        Operand d, a;
        if ((s = read_operand(p, &d)) != status::kSuccess || (s = read_operand(p, &a)) != status::kSuccess) return s;
        if (!p.at_end()) [[unlikely]] return status::kInvalidParameter;
        Instr m;
        m.op = kINe;
        if ((s = to_dst(d, &m.dst)) != status::kSuccess || (s = to_src(a, &m.src[0])) != status::kSuccess) return s;
        Operand zero;
        zero.type = kOpImmediate, zero.components = 2;
        if ((s = to_src(zero, &m.src[1])) != status::kSuccess) return s;
        m.src_count = 2;
        if ((s = emit(m)) != status::kSuccess) return s;
        continue;
      }
      case kDclGlobalFlags4: case kNop4: continue;
      case kDclSampler4: {
        // dcl_sampler s#, mode (5.1: s[ID][lower:upper], space - the range's register); the mode (default, comparison, mono) changes nothing here: the sampler bound says how it compares
        if (!v51) continue;
        Operand o;
        s = read_operand(p, &o);
        if (s != status::kSuccess) [[unlikely]] return s;
        const uint32_t space = p.le32();
        if (!p.ok() || o.type != kOpSampler || o.dims != 3) [[unlikely]] return status::kInvalidParameter;
        if (o.index[0] >= 8 || o.index[1] != o.index[2] || o.index[1] >= graphics::kMaxTextureUnits || space != 0) [[unlikely]] return dxbc_refused(__LINE__);
        sampler_register[o.index[0]] = static_cast<int32_t>(o.index[1]);
        continue;
      }
      case kDclTemps4: {
        const uint32_t n = p.le32();
        if (!p.ok() || n > kMaxTemps) [[unlikely]] return dxbc_refused(__LINE__);
        declared_temps = n;
        continue;
      }
      case kDclConstantBuffer4: {
        Operand o;
        s = read_operand(p, &o);
        if (s != status::kSuccess) [[unlikely]] return s;
        if (v51) {
          // dcl_constant_buffer cb[ID][lower:upper], size, space
          const uint32_t size = p.le32(), space = p.le32();
          (void)size;
          if (!p.ok() || o.type != kOpConstantBuffer || o.dims != 3) [[unlikely]] return status::kInvalidParameter;
          if (o.index[0] >= 8 || o.index[1] != o.index[2] || o.index[1] >= kMaxConstantBuffers || space != 0 || size == 0 || size > cb_limit(o.index[1])) [[unlikely]] return dxbc_refused(__LINE__);
          cb_register[o.index[0]] = static_cast<int32_t>(o.index[1]);
          cb_size[o.index[1]] = size;
          continue;
        }
        if (o.type != kOpConstantBuffer || o.dims != 2) [[unlikely]] return status::kInvalidParameter;
        if (o.index[0] >= kMaxConstantBuffers || o.index[1] == 0 || o.index[1] > cb_limit(o.index[0])) [[unlikely]] return dxbc_refused(__LINE__);
        cb_size[o.index[0]] = o.index[1];
        continue;
      }
      case kDclResource4: {
        graphics::TextureKind kind = graphics::TextureKind::Texture2D;
        Operand o;
        s = read_operand(p, &o);
        if (s != status::kSuccess) [[unlikely]] return s;
        if (((token >> 11) & 0x1F) == 1 && !v51) {
          // dcl_resource_buffer (return types) t#: a typed view of a buffer (Buffer<>), read with ld - a read-only storage image of the slots after the u# ones
          const uint32_t returns = p.le32();
          if (!p.ok()) [[unlikely]] return status::kInvalidParameter;
          if (o.type != kOpResource || o.dims != 1 || o.index[0] >= graphics::kMaxTexelBufferViews) [[unlikely]] return dxbc_refused(__LINE__);
          const uint32_t slot = graphics::kTexelBufferSlotBase + o.index[0];
          if (program->image_mask_.test(slot)) [[unlikely]] return status::kInvalidParameter;
          const uint32_t type = returns & 0xF;   // (D3D10_SB_RESOURCE_RETURN_TYPE of the first component: 1 unorm, 2 snorm, 5 float - floats; 3 sint; 4 uint)
          if (type != 1 && type != 2 && type != 3 && type != 4 && type != 5) [[unlikely]] return dxbc_refused(__LINE__);
          program->image_dim_[slot] = D3d9Program::ImageDim::Buffer;
          program->image_return_[slot] = type == 3 ? D3d9Program::ImageReturn::Sint : type == 4 ? D3d9Program::ImageReturn::Uint : D3d9Program::ImageReturn::Float;
          program->image_mask_.set(slot);
          if (!compute) program->uses_system_values_ = true;   // (the function with the context, which has them)
          continue;
        }
        if (v51) {
          // dcl_resource_texture2d t[ID][lower:upper], return type, space
          const uint32_t return_type = p.le32(), space = p.le32();
          if (!p.ok() || o.type != kOpResource || o.dims != 3) [[unlikely]] return status::kInvalidParameter;
          if (!resource_kind((token >> 11) & 0x1F, &kind) || o.index[0] >= 8 || o.index[1] != o.index[2] || o.index[1] >= graphics::kMaxTextureUnits || space != 0) [[unlikely]] return dxbc_refused(__LINE__);
          texture_register[o.index[0]] = static_cast<int32_t>(o.index[1]);
          if (((token >> 11) & 0x1F) == 2 || ((token >> 11) & 0x1F) == 7) one_d_units |= 1u << o.index[1];
          program->texture_unit_mask_ |= 1u << o.index[1];
          program->texture_kind_[o.index[1]] = kind;
          const uint32_t rt = return_type & 0xF;
          program->texture_return_[o.index[1]] = rt == 3 ? D3d9Program::ImageReturn::Sint : rt == 4 ? D3d9Program::ImageReturn::Uint : D3d9Program::ImageReturn::Float;
          program->texture_samples_[o.index[1]] = static_cast<uint8_t>((token >> 16) & 0x7F);
          if (graphics::is_multisampled_kind(kind)) program->extra_features3_ |= multisample_features(kind);
          continue;
        }
        if (o.type != kOpResource || o.dims != 1 || !resource_kind((token >> 11) & 0x1F, &kind) || o.index[0] >= graphics::kMaxTextureUnits) [[unlikely]] return dxbc_refused(__LINE__);   // two units
        // (a return-type word after the operand: 5 float, 4 uint, 3 sint; absent in a program that does not give one - float)
        uint32_t returns = 0;
        bool has_returns = false;
        if (!p.at_end()) {
          returns = p.le32();
          has_returns = p.ok();
        }
        if (((token >> 11) & 0x1F) == 2 || ((token >> 11) & 0x1F) == 7) one_d_units |= 1u << o.index[0];
        program->texture_unit_mask_ |= 1u << o.index[0];
        program->texture_kind_[o.index[0]] = kind;
        const uint32_t rt = returns & 0xF;
        program->texture_return_[o.index[0]] = has_returns && rt == 3 ? D3d9Program::ImageReturn::Sint : has_returns && rt == 4 ? D3d9Program::ImageReturn::Uint : D3d9Program::ImageReturn::Float;
        program->texture_samples_[o.index[0]] = static_cast<uint8_t>((token >> 16) & 0x7F);
        if (graphics::is_multisampled_kind(kind)) program->extra_features3_ |= multisample_features(kind);
        continue;
      }
      case kDclInput4: case kDclInputPs4: case kDclOutput4: case kDclInputSiv4: case kDclInputPsSiv4: case kDclOutputSiv4: case kDclInputSgv4: case kDclInputPsSgv4: case kDclOutputSgv4: {
        Operand o;
        s = read_operand(p, &o);
        if (s != status::kSuccess) [[unlikely]] return s;
        if (geometry && opcode == kDclInput4 && (o.type == kOpGsInstanceId || o.type == kOpInputPrimitiveId)) continue;   // (vGSInstanceID, vPrim)
        if (geometry && (opcode == kDclInput4 || opcode == kDclInputSiv4) && o.type == kOpInput) {
          // v[N][register] (and for the _siv form the system value after it): the signature says what the register is
          // (the vertex count is the input primitive's, which Microsoft's compiler may declare after the inputs: checked there, or here when it came first)
          if (o.dims != 2 || o.index[0] == 0 || (geometry_input_declared && o.index[0] != geometry_vertices) || o.index[1] >= kRegisters || in_slot[o.index[1]] == kSlotNone) [[unlikely]] return dxbc_refused(__LINE__);
          if (declared_input_vertices && declared_input_vertices != o.index[0]) [[unlikely]] return status::kInvalidParameter;
          declared_input_vertices = o.index[0];
          continue;
        }
        if (patch_stage && (opcode == kDclInput4 || opcode == kDclInputSiv4)) [[unlikely]] {
          // control points (v[N][register] of a hull shader, vicp[N][register] of a domain shader), the control point being made, the domain location, the patch constants
          if (o.type == kOpInput || o.type == kOpInputControlPoint) {
            if (o.dims != 2 || o.index[0] != input_points || o.index[1] >= kRegisters || in_slot[o.index[1]] == kSlotNone) [[unlikely]] return dxbc_refused(__LINE__);
            continue;
          }
          if (o.type == kOpOutputControlPointId || o.type == kOpDomainPoint || o.type == kOpInputPatchConstant || o.type == kOpForkInstanceId || o.type == kOpJoinInstanceId) continue;
          return dxbc_refused(__LINE__);
        }
        if (hull && opcode == kDclOutputSiv4 && o.type == kOpOutput && (phase == 2 || phase == 3)) {
          // a tessellation factor: the register of the patch constant outputs it is in (D3D_NAME 11..14 a quad's edges, 15 and 16 its inside, 17..19 a triangle's edges, 20 its inside, 21 an
          // isoline's detail, 22 its density)
          const uint32_t name = p.le32() & 0xFFFF;
          if (!p.ok() || o.dims != 1 || o.index[0] >= graphics::kMaxPatchRegisters) [[unlikely]] return dxbc_refused(__LINE__);
          const int8_t reg = static_cast<int8_t>(o.index[0]);
          uint32_t factor_domain = 0;
          if (name >= 11 && name <= 14) program->outer_factor_reg_[name - 11] = reg, factor_domain = 3;
          else if (name == 15 || name == 16) program->inner_factor_reg_[name - 15] = reg, factor_domain = 3;
          else if (name >= 17 && name <= 19) program->outer_factor_reg_[name - 17] = reg, factor_domain = 2;
          else if (name == 20) program->inner_factor_reg_[0] = reg, factor_domain = 2;
          else if (name == 21) program->outer_factor_reg_[1] = reg, factor_domain = 1;   // (the detail: the second factor)
          else if (name == 22) program->outer_factor_reg_[0] = reg, factor_domain = 1;   // (the density: the first)
          else return dxbc_refused(__LINE__);
          if (factors_domain != 0 && factors_domain != factor_domain) [[unlikely]] return status::kInvalidParameter;
          factors_domain = factor_domain;
          continue;
        }
        if (hull && opcode == kDclOutput4 && o.type == kOpOutput && (phase == 2 || phase == 3)) continue;   // (a patch constant register)
        if (compute && opcode == kDclInput4 && (o.type == kOpThreadId || o.type == kOpThreadGroupId || o.type == kOpThreadIdInGroup || o.type == kOpThreadIdFlat)) continue;
        if (pixel && opcode == kDclInput4 && (o.type == kOpInputCoverage || o.type == kOpInnerCoverage) && o.dims == 0) {   // (vCoverage, vInnerCoverage)
          program->uses_system_values_ = true;
          program->extra_features3_ |= o.type == kOpInputCoverage ? graphics::kFeature3Coverage : graphics::kFeature3InnerCoverage;
          continue;
        }
        if (pixel && opcode == kDclOutput4 && o.type == kOpOutputCoverage && o.dims == 0) {   // (oMask)
          program->writes_coverage_ = true;
          program->extra_features3_ |= graphics::kFeature3Coverage;
          continue;
        }
        if (opcode == kDclOutputSiv4 && o.type == kOpOutput && (vertex || geometry || domain || pixel)) {
          // (an output that is a system value: the private point size - DxgTypes.hpp kDxbcNamePointSize -, which a driver may name here as well as in the output signature; the
          // others take their meaning from the signature)
          const uint32_t name = p.le32() & 0xFFFF;
          if (!p.ok() || o.dims != 1 || o.index[0] >= kRegisters) [[unlikely]] return status::kInvalidParameter;
          if (pixel) {
            if (name == 65) {
              out_slot[o.index[0]] = kSlotDepth;
              program->writes_depth_ = true;
            }
          } else if (name == kDxbcNamePointSize) {
            out_slot[o.index[0]] = kSlotPointSize;
            for (auto& slots : stream_slot) slots[o.index[0]] = kSlotPointSize;
          }
          continue;
        }
        if ((o.type != kOpInput && o.type != kOpOutput) || o.dims != 1 || o.index[0] >= kRegisters) [[unlikely]] return dxbc_refused(__LINE__);   // (depth and the like)
        // How a pixel shader's input is interpolated (D3D10_SB_INTERPOLATION_MODE in the declaration: 1 constant, 2 linear, 3 linear centroid, 4 linear noperspective, 5 linear
        // noperspective centroid, 6 linear sample, 7 linear noperspective sample; 0 is the _sgv / _siv forms' undefined): the varying's, or the position's location.
        uint8_t interpolation = 0;
        if (pixel && o.type == kOpInput && (opcode == kDclInputPs4 || opcode == kDclInputPsSiv4 || opcode == kDclInputPsSgv4)) {
          const uint32_t mode = (token >> 11) & 0xF;
          if (mode > 7) [[unlikely]] return status::kInvalidParameter;
          const graphics::InterpolationKind kind = mode == 1 ? graphics::kInterpolateFlat : mode == 4 || mode == 5 || mode == 7 ? graphics::kInterpolateNoPerspective : graphics::kInterpolatePerspective;
          const graphics::InterpolationLocation at = mode == 3 || mode == 5 ? graphics::kAtCentroid : mode == 6 || mode == 7 ? graphics::kAtSample : graphics::kAtCentre;
          interpolation = graphics::interpolation_word(kind, at);
          // (what a device needs: a sample location runs the shader for each sample; the centroid and noperspective - of an input, not of the position, which is always linear - need
          // the interpolation modes. A flat input does not: a device without them interpolates it as it always did, which only an integer varying that differs between the vertices tells)
          if (at == graphics::kAtSample) program->sample_shading_ = true, program->extra_features3_ |= graphics::kFeature3SampleShading;
          if (at == graphics::kAtCentroid || (opcode == kDclInputPs4 && kind == graphics::kInterpolateNoPerspective)) program->extra_features3_ |= graphics::kFeature3InterpolationModes;
          if (opcode == kDclInputPs4 && in_slot[o.index[0]] >= 0 && static_cast<uint32_t>(in_slot[o.index[0]]) < graphics::kMaxVaryings) program->interpolation_[in_slot[o.index[0]]] = interpolation;
        }
        // An input that is a system value says which in its declaration (a name after the operand); the rest take their meaning from the signature.
        if (o.type == kOpInput && (opcode == kDclInputSgv4 || opcode == kDclInputSiv4 || opcode == kDclInputPsSgv4 || opcode == kDclInputPsSiv4)) {
          const uint32_t name = p.le32() & 0xFFFF;
          if (!p.ok()) [[unlikely]] return status::kInvalidParameter;
          int sys = -1;
          if (!vertex && name == 1) {                              // SV_Position (at the centroid or the sample its interpolation mode says)
            sys = kSysPosition;
            if (pixel) program->position_location_ = graphics::interpolation_location(interpolation);
          } else if (pixel && name == 10) {                        // SV_SampleIndex: the shader runs for each sample
            sys = kSysSampleIndex;
            program->sample_shading_ = true;
            program->extra_features3_ |= graphics::kFeature3SampleShading;
          }
          if (sys >= 0) {
          } else if (!vertex && name == 9) sys = kSysFrontFacing;    // SV_IsFrontFace
          else if (!vertex && name == 7) sys = kSysPrimitiveId;    // SV_PrimitiveID
          else if (!vertex && name == 24) sys = kSysShadingRate, program->extra_features2_ |= graphics::kFeature2ShadingRate;   // SV_ShadingRate
          else if (pixel && name == kDxbcNamePointCoord) sys = kSysPointCoord, program->extra_features3_ |= graphics::kFeature3PointSize;   // (the place in the point)
          else if (pixel && (name == 2 || name == 3)) {
            // SV_ClipDistance / SV_CullDistance: the input signature says which components of the register they are (distance_in_; read interpolated)
            if (in_slot[o.index[0]] != kSlotDistance && program->distance_in_count_ == 0) [[unlikely]] return status::kInvalidParameter;
            continue;
          }
          else if (vertex && name == 6) sys = kSysVertexId;        // SV_VertexID
          else if (vertex && name == 8) sys = kSysInstanceId;      // SV_InstanceID
          if (sys < 0) [[unlikely]] return dxbc_refused(__LINE__);
          in_sys[o.index[0]] = static_cast<int8_t>(sys);
          continue;
        }
        if (o.type == kOpInput && vertex) {
          if (o.index[0] >= graphics::kMaxVertexAttributes) [[unlikely]] return dxbc_refused(__LINE__);
          if (o.index[0] + 1 > program->attributes_used_) program->attributes_used_ = o.index[0] + 1;
        }
        continue;
      }
      case kDclIndexableTemp4: return dxbc_refused(__LINE__);
      case kHsDecls4:
        if (!hull) [[unlikely]] return dxbc_refused(__LINE__);
        phase = 0;
        continue;
      case kHsControlPointPhase4: case kHsForkPhase4: case kHsJoinPhase4: {
        if (!hull) [[unlikely]] return dxbc_refused(__LINE__);
        const int next = opcode == kHsControlPointPhase4 ? 1 : opcode == kHsForkPhase4 ? 2 : 3;
        if (next <= phase) [[unlikely]] return dxbc_refused(__LINE__);   // (the phases come once each, in order)
        if (next == 1) control_point_phase = true;
        phase = next;
        (next == 1 ? program->hs_cp_begin_ : next == 2 ? program->hs_fork_begin_ : program->hs_join_begin_) = program->code_.count();
        continue;
      }
      case kDclInputControlPointCount4: case kDclOutputControlPointCount4: {
        const uint32_t n = (token >> 11) & 0x3F;
        if (!patch_stage || n == 0 || n > graphics::kMaxPatchControlPoints || (opcode == kDclOutputControlPointCount4 && !hull)) [[unlikely]] return dxbc_refused(__LINE__);
        (opcode == kDclInputControlPointCount4 ? input_points : output_points) = n;
        continue;
      }
      case kDclTessDomain4: {
        // (D3D11_SB_TESSELLATOR_DOMAIN: 1 isoline, 2 triangle, 3 quad)
        const uint32_t mode = (token >> 11) & 7;
        if (!patch_stage || mode < 1 || mode > 3) [[unlikely]] return dxbc_refused(__LINE__);
        program->tess_domain_ = mode == 1 ? graphics::TessDomain::Isoline : mode == 2 ? graphics::TessDomain::Triangle : graphics::TessDomain::Quad;
        tess_domain_declared = true;
        continue;
      }
      case kDclTessPartitioning4: {
        // (D3D11_SB_TESSELLATOR_PARTITIONING: 1 integer, 2 power of two, 3 fractional odd, 4 fractional even)
        const uint32_t mode = (token >> 11) & 7;
        if (!hull || mode < 1 || mode > 4) [[unlikely]] return dxbc_refused(__LINE__);
        program->tess_partitioning_ = mode == 1 ? graphics::TessPartitioning::Integer : mode == 2 ? graphics::TessPartitioning::Pow2 : mode == 3 ? graphics::TessPartitioning::FractionalOdd : graphics::TessPartitioning::FractionalEven;
        continue;
      }
      case kDclTessOutputPrimitive4: {
        // (D3D11_SB_TESSELLATOR_OUTPUT_PRIMITIVE: 1 point, 2 line, 3 triangle_cw, 4 triangle_ccw)
        // Direct3D names the order as it is in a domain drawn with its origin at the top left, graphics::TessOutput as in one with the origin at the bottom left (OpenGL's, which the
        // devices have): the same triangles are clockwise in the one and counter-clockwise in the other. So triangle_cw is TriangleCcw: the order that leaves a patch facing the way
        // its control points do - a mesh is drawn with the same culling state as patches and as plain triangles.
        const uint32_t mode = (token >> 11) & 7;
        if (!hull || mode < 1 || mode > 4) [[unlikely]] return dxbc_refused(__LINE__);
        program->tess_output_ = mode == 1 ? graphics::TessOutput::Point : mode == 2 ? graphics::TessOutput::Line : mode == 3 ? graphics::TessOutput::TriangleCcw : graphics::TessOutput::TriangleCw;
        tess_output_declared = true;
        continue;
      }
      case kDclHsMaxTessFactor4:
        p.le32();
        continue;
      case kDclHsForkInstances4: case kDclHsJoinInstances4:
        if (!hull || p.le32() != 1 || !p.ok()) [[unlikely]] return dxbc_refused(__LINE__);   // (one instance of a phase)
        continue;
      case kDclInputPrimitive4: {
        // (D3D10_SB_PRIMITIVE: 1 point, 2 line, 3 triangle, 6 line with adjacency, 7 triangle with adjacency)
        const uint32_t primitive = (token >> 11) & 0x3F;
        if (!geometry || !((primitive >= 1 && primitive <= 3) || primitive == 6 || primitive == 7)) [[unlikely]] return dxbc_refused(__LINE__);
        program->geometry_input_ = primitive == 1 ? graphics::GeometryPrimitive::Point : primitive == 2 ? graphics::GeometryPrimitive::Line : primitive == 3 ? graphics::GeometryPrimitive::Triangle
                                   : primitive == 6 ? graphics::GeometryPrimitive::LineAdjacency : graphics::GeometryPrimitive::TriangleAdjacency;
        geometry_vertices = primitive == 6 ? 4 : primitive == 7 ? 6 : primitive;
        if (declared_input_vertices && declared_input_vertices != geometry_vertices) [[unlikely]] return dxbc_refused(__LINE__);
        geometry_input_declared = true;
        continue;
      }
      case kDclOutputTopology4: {
        // (D3D10_SB_PRIMITIVE_TOPOLOGY: 1 point list, 3 line strip, 5 triangle strip)
        const uint32_t topology = (token >> 11) & 0x3F;
        if (!geometry || (topology != 1 && topology != 3 && topology != 5)) [[unlikely]] return dxbc_refused(__LINE__);
        program->geometry_output_ = topology == 1 ? graphics::GeometryTopology::PointList : topology == 3 ? graphics::GeometryTopology::LineStrip : graphics::GeometryTopology::TriangleStrip;
        geometry_output_declared = true;
        continue;
      }
      case 143: {   // dcl_stream m#
        Operand o;
        s = read_operand(p, &o);
        if (s != status::kSuccess) [[unlikely]] return s;
        if (!geometry || o.type != 16 || o.dims != 1 || o.index[0] >= graphics::kMaxGeometryStreams || o.index[0] != streams_declared) [[unlikely]] return dxbc_refused(__LINE__);
        ++streams_declared;
        continue;
      }
      case kDclGsInstanceCount4: {
        const uint32_t n = p.le32();
        if (!geometry || !p.ok() || n == 0 || n > 32) [[unlikely]] return dxbc_refused(__LINE__);
        program->geometry_instances_ = n;
        continue;
      }
      case kDclMaxOutputVertices4: {
        const uint32_t n = p.le32();
        if (!geometry || !p.ok() || n == 0 || n > graphics::kMaxGeometryVertices) [[unlikely]] return dxbc_refused(__LINE__);
        program->geometry_max_vertices_ = n;
        continue;
      }
      case kDclThreadGroup4: {
        if (!compute) [[unlikely]] return dxbc_refused(__LINE__);
        const uint32_t x = p.le32(), y = p.le32(), z = p.le32();
        if (!p.ok() || x == 0 || y == 0 || z == 0 || x > graphics::kMaxThreadsPerGroup || y > graphics::kMaxThreadsPerGroup || z > graphics::kMaxThreadsPerGroup ||
            uint64_t{x} * y * z > graphics::kMaxThreadsPerGroup) [[unlikely]]
          return status::kInvalidParameter;
        program->thread_group_[0] = x, program->thread_group_[1] = y, program->thread_group_[2] = z;
        thread_group_declared = true;
        continue;
      }
      case kDclTgsmRaw4: case kDclTgsmStructured4: {
        // dcl_tgsm_raw g#, bytes / dcl_tgsm_structured g#, stride, count: group-shared memory
        Operand o;
        s = read_operand(p, &o);
        if (s != status::kSuccess) [[unlikely]] return s;
        const uint32_t first = p.le32(), second = opcode == kDclTgsmStructured4 ? p.le32() : 0;
        if (!compute || !p.ok() || o.type != kOpTgsm || o.dims != 1 || o.index[0] >= graphics::kMaxSharedMemories || program->shared_bytes_[o.index[0]] != 0) [[unlikely]] return dxbc_refused(__LINE__);
        const uint32_t slot = graphics::kMaxStorageBuffers + o.index[0];
        uint64_t bytes = first;
        if (opcode == kDclTgsmStructured4) {
          if (first == 0 || first > 2048 || first % 4 || second == 0) [[unlikely]] return dxbc_refused(__LINE__);
          bytes = uint64_t{first} * second;
        }
        if (bytes == 0 || bytes % 4 || bytes > graphics::kMaxSharedBytes || program->shared_total_bytes() + bytes > graphics::kMaxSharedBytes) [[unlikely]] return dxbc_refused(__LINE__);
        program->shared_bytes_[o.index[0]] = static_cast<uint32_t>(bytes);
        program->uav_kind_[slot] = opcode == kDclTgsmRaw4 ? D3d9Program::BufferKind::Raw : D3d9Program::BufferKind::Structured;
        program->uav_stride_[slot] = opcode == kDclTgsmStructured4 ? first : 0;
        continue;
      }
      case kDclUavTyped4: {
        // dcl_uav_typed_buffer / texture1d / 1darray / 2d / 2darray / 3d (return types) u#: a storage image (a typed view of a buffer, or of a texture), in any stage
        Operand o;
        s = read_operand(p, &o);
        if (s != status::kSuccess) [[unlikely]] return s;
        const uint32_t returns = p.le32();
        if (!p.ok()) [[unlikely]] return status::kInvalidParameter;
        if (o.type != kOpUav || o.dims != 1 || o.index[0] >= graphics::kMaxStorageImages) [[unlikely]] return dxbc_refused(__LINE__);
        const uint32_t slot = o.index[0];
        if (program->image_mask_.test(slot) || (slot < graphics::kMaxUavBuffers && program->uav_kind_[slot] != D3d9Program::BufferKind::None)) [[unlikely]] return status::kInvalidParameter;
        D3d9Program::ImageDim dim;
        switch ((token >> 11) & 0x1F) {
          case 1: dim = D3d9Program::ImageDim::Buffer; break;
          case 2: dim = D3d9Program::ImageDim::Texture1D; break;
          case 3: dim = D3d9Program::ImageDim::Texture2D; break;
          case 5: dim = D3d9Program::ImageDim::Texture3D; break;
          case 7: dim = D3d9Program::ImageDim::Texture1DArray; break;
          case 8: dim = D3d9Program::ImageDim::Texture2DArray; break;
          default: return dxbc_refused(__LINE__);
        }
        // (D3D10_SB_RESOURCE_RETURN_TYPE of the first component: 1 unorm, 2 snorm, 5 float - floats; 3 sint; 4 uint)
        const uint32_t type = returns & 0xF;
        D3d9Program::ImageReturn ret;
        if (type == 1 || type == 2 || type == 5) ret = D3d9Program::ImageReturn::Float;
        else if (type == 3) ret = D3d9Program::ImageReturn::Sint;
        else if (type == 4) ret = D3d9Program::ImageReturn::Uint;
        else return dxbc_refused(__LINE__);
        // (D3D11_SB_RASTERIZER_ORDERED_ACCESS, bit 17: a rasterizer ordered view - a pixel shader's, on a device that orders them; bit 16, globally coherent, asks for what every
        // device's storage already is)
        if (token & kUavRasterizerOrdered) {
          if (!pixel) [[unlikely]] return status::kInvalidParameter;
          program->extra_features3_ |= graphics::kFeature3RasterizerOrderedViews;
        }
        program->image_dim_[slot] = dim;
        program->image_return_[slot] = ret;
        program->image_mask_.set(slot);
        program->writes_images_ = true;
        if (!compute) program->uses_system_values_ = true;   // (a shader of a draw that reads and writes images: the function with the context, which has them)
        if (vertex) program->uses_vertex_stores_ = true;
        if (geometry) program->uses_geometry_stores_ = true;
        if (hull || domain) program->uses_tessellation_stores_ = true;
        continue;
      }
      case kDclUavRaw4: case kDclUavStructured4: case kDclResourceRaw4: case kDclResourceStructured4: {
        // (a shader resource view of a buffer, t#, is a read-only storage buffer in the slot after the u# ones)
        const bool srv = opcode == kDclResourceRaw4 || opcode == kDclResourceStructured4, structured_decl = opcode == kDclUavStructured4 || opcode == kDclResourceStructured4;
        Operand o;
        s = read_operand(p, &o);
        if (s != status::kSuccess) [[unlikely]] return s;
        const uint32_t stride = structured_decl ? p.le32() : 0;
        if ((!compute && !srv && !pixel && !vertex && !geometry && !hull && !domain) || !p.ok() || o.type != (srv ? kOpResource : kOpUav) || o.dims != 1 || o.index[0] >= (srv ? graphics::kMaxSrvBuffers : graphics::kMaxUavBuffers)) [[unlikely]] return dxbc_refused(__LINE__);
        const uint32_t slot = srv ? graphics::kMaxUavBuffers + o.index[0] : o.index[0];
        if (program->uav_kind_[slot] != D3d9Program::BufferKind::None || (!srv && program->image_mask_.test(slot))) [[unlikely]] return dxbc_refused(__LINE__);
        if (structured_decl && (stride == 0 || stride > 2048 || stride % 4)) [[unlikely]] return dxbc_refused(__LINE__);
        if (!srv && (token & kUavRasterizerOrdered)) {   // (a rasterizer ordered buffer: RasterizerOrderedBuffer / ByteAddressBuffer / StructuredBuffer)
          if (!pixel) [[unlikely]] return status::kInvalidParameter;
          program->extra_features3_ |= graphics::kFeature3RasterizerOrderedViews;
        }
        program->uav_kind_[slot] = structured_decl ? D3d9Program::BufferKind::Structured : D3d9Program::BufferKind::Raw;
        program->uav_stride_[slot] = stride;
        if (!compute) program->uses_graphics_storage_ = program->uses_system_values_ = true;
        if (pixel && !srv) program->uses_fragment_stores_ = true;
        if (vertex && !srv) program->uses_vertex_stores_ = true;
        if (geometry && !srv) program->uses_geometry_stores_ = true;
        if ((hull || domain) && !srv) program->uses_tessellation_stores_ = true;   // (a view of a buffer in a vertex or pixel shader: the function that takes the context, and a device that binds them in draws)
        continue;
      }
      default: break;
    }

    Instr ins;
    if (feedback) {
      ins.feedback = true;
      ins.status.mask = 0;
      if (feedback_status.type != kOpNull && (s = to_dst(feedback_status, &ins.status)) != status::kSuccess) return s;
      if (form.clamp) {
        if ((s = to_src(feedback_clamp, &ins.clamp)) != status::kSuccess) return s;
        ins.has_clamp = true;
      }
    }
    if (opcode == kRet4) {
      if (hull && (open_ifs.count() || loops.count())) {
        // (a return in the middle of a phase - a patch constant function that gives up on a patch with factors of 0 -: it ends the run of that phase, not the
        // phase's code, which goes on to the return that is not inside anything)
        if (phase < 1 || phase > 3) [[unlikely]] return status::kInvalidParameter;
        Instr early;
        early.op = kRetEarly;
        if ((s = emit(early)) != status::kSuccess) return s;
        continue;
      }
      if (hull) {
        // (a phase ends; a program with no more phases is done)
        if (phase == 1) program->hs_cp_end_ = program->code_.count();
        else if (phase == 2) program->hs_fork_end_ = program->code_.count();
        else if (phase == 3) program->hs_join_end_ = program->code_.count();
        else return status::kInvalidParameter;
        continue;
      }
      if (open_ifs.count() || loops.count()) {
        // (a return in the middle of the program: it ends the run there)
        Instr early;
        early.op = kRetEarly;
        s = emit(early);
        if (s != status::kSuccess) [[unlikely]] return s;
        continue;
      }
      returned = true;
      continue;
    }
    if (opcode == kIf4 || opcode == kDiscard4) {
      Operand c;
      s = read_operand(p, &c);
      if (s != status::kSuccess) [[unlikely]] return s;
      const bool nonzero = ((token >> 18) & 1) != 0;
      if (opcode == kDiscard4 && vertex) [[unlikely]] return dxbc_refused(__LINE__);
      ins.op = opcode == kIf4 ? (nonzero ? kIfNz : kIfZ) : (nonzero ? kDiscardNz : kDiscardZ);
      s = to_src(c, &ins.src[0]);
      if (s != status::kSuccess) [[unlikely]] return s;
      ins.src_count = 1;
    } else if (!compute && opcode == kSync4) {
      // sync_uglobal in a shader of a draw (the only sync it may have): what it wrote is in memory before what follows - one invocation runs at a time here, a GPU's is a memory barrier
      if (((token >> 11) & 0xF) != 8) [[unlikely]] return dxbc_refused(__LINE__);
      ins.op = kNop;
    } else if (opcode == 178 || opcode == 179) {
      // imm_atomic_alloc / imm_atomic_consume dst, u#: the hidden counter of a structured unordered access view (an append, consume or counter view)
      Operand d, uav;
      if ((s = read_operand(p, &d)) != status::kSuccess || (s = read_operand(p, &uav)) != status::kSuccess) return s;
      if (uav.type != kOpUav || uav.dims != 1 || uav.index[0] >= graphics::kMaxUavBuffers || program->uav_kind_[uav.index[0]] != D3d9Program::BufferKind::Structured) [[unlikely]] return dxbc_refused(__LINE__);
      const uint32_t slot = graphics::kCounterSlotBase + uav.index[0];
      program->uav_kind_[slot] = D3d9Program::BufferKind::Raw;   // (the counter's word: a buffer the draw or dispatch must bind)
      ins.op = kBufCounter;
      ins.control = opcode == 178 ? 0 : 1;
      ins.uav = static_cast<uint16_t>(slot);
      if ((s = to_dst(d, &ins.dst)) != status::kSuccess) return s;
      ins.src_count = 0;
      if (pixel) program->uses_fragment_stores_ = true;
      if (vertex) program->uses_vertex_stores_ = true;
      if (geometry) program->uses_geometry_stores_ = true;
      if (hull || domain) program->uses_tessellation_stores_ = true;
    } else if (opcode == 121) {
      // bufinfo dst, t# / u#: the size of a buffer view - in elements for a typed one, structures for a structured one, bytes for a raw one
      Operand d, resource;
      if ((s = read_operand(p, &d)) != status::kSuccess || (s = read_operand(p, &resource)) != status::kSuccess) return s;
      if ((resource.type != kOpUav && resource.type != kOpResource) || resource.dims != 1) [[unlikely]] return dxbc_refused(__LINE__);
      const bool view = resource.type == kOpResource;
      const uint32_t n = resource.index[0];
      if (n >= (view ? graphics::kMaxSrvBuffers : graphics::kMaxUavBuffers)) [[unlikely]] return dxbc_refused(__LINE__);
      const uint32_t image_slot = view ? graphics::kTexelBufferSlotBase + n : n, storage_slot = view ? graphics::kMaxUavBuffers + n : n;
      if (image_slot < graphics::kMaxImageSlots && program->image_mask_.test(image_slot) && program->image_dim_[image_slot] == D3d9Program::ImageDim::Buffer) {
        ins.control = 1;
        ins.uav = static_cast<uint16_t>(image_slot);
      } else if (program->uav_kind_[storage_slot] != D3d9Program::BufferKind::None) {
        ins.control = 0;
        ins.uav = static_cast<uint16_t>(storage_slot);
        ins.stride = program->uav_stride_[storage_slot];
      } else {
        return dxbc_refused(__LINE__);   // (not a buffer the shader declared)
      }
      ins.op = kBufInfo;
      if ((s = to_dst(d, &ins.dst)) != status::kSuccess) return s;
      ins.src_count = 0;
    } else if (compute && opcode == kSync4) {
      // sync_g / sync_ug...: the flags say what it waits for; only the threads of the group matter here (everything else a thread does is already in order for the one running)
      const uint32_t flags = (token >> 11) & 0xF;
      if (flags & 1) {
        ins.op = kBarrier;
        program->uses_barrier_ = true;
      } else {
        ins.op = kNop;
      }
    } else if (geometry && (opcode == kEmit4 || opcode == kCut4)) {
      ins.op = opcode == kEmit4 ? kGsEmit : kGsCut;
    } else if (geometry && (opcode == 117 || opcode == 118 || opcode == 119)) {
      // emit_stream / cut_stream / emitthencut_stream m#
      Operand m;
      s = read_operand(p, &m);
      if (s != status::kSuccess) [[unlikely]] return s;
      if (m.type != 16 || m.dims != 1 || m.index[0] >= graphics::kMaxGeometryStreams) [[unlikely]] return dxbc_refused(__LINE__);
      ins.control = static_cast<uint8_t>(m.index[0]);
      ins.op = opcode == 118 ? kGsCut : kGsEmit;
      if (opcode == 119) {
        s = emit(ins);
        if (s != status::kSuccess) [[unlikely]] return s;
        ins.op = kGsCut;
      }
    } else if (opcode == kLoop4 || opcode == kEndloop4 || opcode == kBreak4 || opcode == kContinue4) {
      ins.op = opcode == kLoop4 ? kLoopBegin : opcode == kEndloop4 ? kLoopEnd : opcode == kBreak4 ? kBreak0 : kContinue0;
    } else if (opcode == kBreakc4 || opcode == kContinuec4) {
      Operand c;
      s = read_operand(p, &c);
      if (s != status::kSuccess) [[unlikely]] return s;
      const bool nonzero = ((token >> 18) & 1) != 0;
      ins.op = opcode == kBreakc4 ? (nonzero ? kBreakNz : kBreakZ) : (nonzero ? kContinueNz : kContinueZ);
      s = to_src(c, &ins.src[0]);
      if (s != status::kSuccess) [[unlikely]] return s;
      ins.src_count = 1;
    } else if (opcode == kElse4 || opcode == kEndif4) {
      ins.op = opcode == kElse4 ? kElse : kEndIf;
    } else if (opcode == kSincos4) {
      // sincos sin_dst, cos_dst, src: either destination may be null.
      Operand sine, cosine, a;
      if ((s = read_operand(p, &sine)) != status::kSuccess || (s = read_operand(p, &cosine)) != status::kSuccess || (s = read_operand(p, &a)) != status::kSuccess) return s;
      Instr::Src source;
      s = to_src(a, &source);
      if (s != status::kSuccess) [[unlikely]] return s;
      for (int k = 0; k < 2; ++k) {
        const Operand& d = k == 0 ? sine : cosine;
        if (d.type == kOpNull) continue;
        Instr one_ins;
        one_ins.op = k == 0 ? kSin : kCos;
        one_ins.src[0] = source;
        one_ins.src_count = 1;
        s = to_dst(d, &one_ins.dst);
        if (s != status::kSuccess) [[unlikely]] return s;
        one_ins.dst.saturate = ((token >> 13) & 1) != 0;
        s = emit(one_ins);
        if (s != status::kSuccess) [[unlikely]] return s;
      }
      if (!p.at_end()) [[unlikely]] return status::kInvalidParameter;
      continue;
    } else if (opcode == 38 || opcode == 81 || opcode == 78) {
      // imul / umul (high, low, a, b) and udiv (quotient, remainder, a, b): two destinations, either may be null; the high word of a product is not taken.
      Operand first, second, a, b;
      if ((s = read_operand(p, &first)) != status::kSuccess || (s = read_operand(p, &second)) != status::kSuccess || (s = read_operand(p, &a)) != status::kSuccess ||
          (s = read_operand(p, &b)) != status::kSuccess)
        return s;
      Instr::Src source_a, source_b;
      if ((s = to_src(a, &source_a)) != status::kSuccess || (s = to_src(b, &source_b)) != status::kSuccess) return s;
      const bool divide = opcode == 78;
      for (int k = 0; k < 2; ++k) {
        const Operand& d = k == 0 ? first : second;
        if (d.type == kOpNull) continue;
        Instr one_ins;
        one_ins.op = divide ? (k == 0 ? kUDiv : kURem) : k == 0 ? (opcode == 38 ? kIMulHi : kUMulHi) : (opcode == 38 ? kIMul : kUMul);   // (the first destination of a product is the high word)
        one_ins.src[0] = source_a, one_ins.src[1] = source_b;
        one_ins.src_count = 2;
        s = to_dst(d, &one_ins.dst);
        if (s != status::kSuccess) [[unlikely]] return s;
        s = emit(one_ins);
        if (s != status::kSuccess) [[unlikely]] return s;
      }
      if (!p.at_end()) [[unlikely]] return status::kInvalidParameter;
      continue;
    } else if (opcode == 203 || opcode == 204 || opcode == 205) {
      // eval_snapped (dst, input, offset), eval_sample_index (dst, input, sample), eval_centroid (dst, input): a pixel shader's input taken at another point of the pixel (Shader
      // Model 5's EvaluateAttributeSnapped / AtSample / AtCentroid). The input is a v# register of an interpolated varying.
      if (!pixel || major < 5) [[unlikely]] return dxbc_refused(__LINE__);
      Operand d, input, where;
      if ((s = read_operand(p, &d)) != status::kSuccess || (s = read_operand(p, &input)) != status::kSuccess) return s;
      if (opcode != 205 && (s = read_operand(p, &where)) != status::kSuccess) return s;
      if (input.type != kOpInput || input.dims != 1 || input.index[0] >= kRegisters || in_slot[input.index[0]] < 0 || in_sys[input.index[0]] >= 0) [[unlikely]] return dxbc_refused(__LINE__);
      ins.op = opcode == 203 ? kEvalSnapped : opcode == 204 ? kEvalSample : kEvalCentroid;
      if ((s = to_dst(d, &ins.dst)) != status::kSuccess || (s = to_src(input, &ins.src[0])) != status::kSuccess) return s;
      ins.src_count = 1;
      if (opcode != 205) {
        if ((s = to_src(where, &ins.src[1])) != status::kSuccess) return s;
        ins.src_count = 2;
      }
      program->uses_system_values_ = true;
      program->extra_features3_ |= graphics::kFeature3EvaluateAttributes;
      if (!p.at_end()) [[unlikely]] return status::kInvalidParameter;
      if ((s = emit(ins)) != status::kSuccess) return s;
      continue;
    } else if (opcode == 45 || opcode == 46 || opcode == 72 || opcode == 61 || opcode == 111 || opcode == 110) {
      // ld (dst, integer address, resource), sample_l (dst, coordinate, resource, sampler, level), resinfo (dst, level, resource): Shader Model 4 texture access beyond sample.
      // ld2dms (dst, address, resource, sample), sampleinfo (dst, resource or rasterizer), samplepos (dst, resource or rasterizer, sample): Shader Model 4.1's multisampled reads.
      // (in any stage: none of them takes a derivative)
      Operand d, address, resource, sampler, lod;
      if ((s = read_operand(p, &d)) != status::kSuccess) return s;
      if (opcode != 111 && opcode != 110 && (s = read_operand(p, &address)) != status::kSuccess) return s;   // (sampleinfo has no address)
      if ((s = read_operand(p, &resource)) != status::kSuccess) return s;
      if (opcode == 110) {   // (samplepos: the sample after the resource, and then a word of padding the compiler writes: zero)
        if ((s = read_operand(p, &address)) != status::kSuccess) return s;
        while (!p.at_end())
          if (p.le32() != 0 || !p.ok()) [[unlikely]] return status::kInvalidParameter;
      }
      if ((opcode == 110 || opcode == 111) && !major_at_least_41) [[unlikely]] return status::kInvalidParameter;   // (Shader Model 4.1 instructions)
      if ((opcode == 110 || opcode == 111) && resource.type == kOpRasterizer) {
        // Of the rasterizer: the pass's sample count, or the position of one of its samples (Direct3D's GetRenderTargetSampleCount / GetRenderTargetSamplePosition), in a pixel shader
        if (!pixel || resource.dims != 0) [[unlikely]] return dxbc_refused(__LINE__);
        ins.op = opcode == 111 ? kTexSamples : kSamplePos;
        ins.control = 1;
        ins.vector = opcode == 111 && ((token >> 11) & 1) != 0;   // (sampleinfo_uint)
        if ((s = to_dst(d, &ins.dst)) != status::kSuccess) return s;
        ins.src_count = 0;
        if (opcode == 110) {
          if ((s = to_src(address, &ins.src[0])) != status::kSuccess) return s;
          ins.src_count = 1;
        }
        if (resource.components == 2)
          for (uint32_t k = 0; k < 4; ++k) ins.tex_swizzle[k] = resource.swizzle[k];
        program->uses_system_values_ = true;
        program->reads_rasterizer_ = true;
        program->extra_features3_ |= graphics::kFeature3SampleShading;
        if (!p.at_end()) [[unlikely]] return status::kInvalidParameter;
        if ((s = emit(ins)) != status::kSuccess) return s;
        continue;
      }
      if (opcode == 72 && ((s = read_operand(p, &sampler)) != status::kSuccess || (s = read_operand(p, &lod)) != status::kSuccess)) return s;
      if (opcode == 46 && (s = read_operand(p, &lod)) != status::kSuccess) return s;   // (ld_ms: the sample)
      if (opcode == 61 && resource.type == kOpUav) {
        // resinfo of a storage image: its size (the level operand names the view's one level)
        if (v51 || resource.dims != 1 || resource.index[0] >= graphics::kMaxStorageImages || !program->image_mask_.test(resource.index[0]) ||
            program->image_dim_[resource.index[0]] == D3d9Program::ImageDim::Buffer) [[unlikely]]
          return dxbc_refused(__LINE__);   // (a buffer's size is bufinfo's)
        const uint32_t mode = (token >> 11) & 3;
        if (mode > 2) [[unlikely]] return dxbc_refused(__LINE__);
        ins.op = kImgSize;
        ins.control = static_cast<uint8_t>(mode);
        ins.uav = static_cast<uint16_t>(resource.index[0]);
        if ((s = to_dst(d, &ins.dst)) != status::kSuccess || (s = to_src(address, &ins.src[0])) != status::kSuccess) return s;
        ins.src_count = 1;
        if (resource.components == 2)
          for (uint32_t k = 0; k < 4; ++k) ins.tex_swizzle[k] = resource.swizzle[k];
        if (!p.at_end()) [[unlikely]] return status::kInvalidParameter;
        if ((s = emit(ins)) != status::kSuccess) return s;
        continue;
      }
      if (opcode == 45 && !v51 && resource.type == kOpResource && resource.dims == 1 && resource.index[0] < graphics::kMaxTexelBufferViews &&
          program->image_mask_.test(graphics::kTexelBufferSlotBase + resource.index[0])) {
        // ld of a typed view of a buffer (Buffer<>): the element the address's x names, through its read-only image slot
        ins.op = kImgLoad;
        ins.uav = static_cast<uint16_t>(graphics::kTexelBufferSlotBase + resource.index[0]);
        if ((s = to_dst(d, &ins.dst)) != status::kSuccess || (s = to_src(address, &ins.src[0])) != status::kSuccess) return s;
        ins.src_count = 1;
        if (resource.components == 2)
          for (uint32_t k = 0; k < 4; ++k) ins.tex_swizzle[k] = resource.swizzle[k];
        if (!p.at_end()) [[unlikely]] return status::kInvalidParameter;
        if ((s = emit(ins)) != status::kSuccess) return s;
        continue;
      }
      uint32_t unit = resource.index[0];
      if (v51) {
        if (resource.type != kOpResource || resource.dims != 2 || resource.index[0] >= 8 || texture_register[resource.index[0]] < 0 || resource.index[1] != static_cast<uint32_t>(texture_register[resource.index[0]])) [[unlikely]]
          return dxbc_refused(__LINE__);
        unit = resource.index[1];
      } else if (resource.type != kOpResource || resource.dims != 1) [[unlikely]] {
        return dxbc_refused(__LINE__);
      }
      if (resource.type != kOpResource || unit >= graphics::kMaxTextureUnits || (opcode == 72 && sampler.type != kOpSampler)) [[unlikely]] return dxbc_refused(__LINE__);
      if (opcode == 72) {   // (sample_l: the unit of the texture and sampler pair)
        uint32_t sampler_reg = 0;
        if ((s = sampler_number(sampler, &sampler_reg)) != status::kSuccess || (s = pair_unit(unit, sampler_reg, &unit)) != status::kSuccess) return s;
      }
      if (opcode == 45 && (program->texture_kind_[unit] == graphics::TextureKind::TextureCube || program->texture_kind_[unit] == graphics::TextureKind::TextureCubeArray)) [[unlikely]] return dxbc_refused(__LINE__);   // (a cube has no Load)
      const bool multisampled = graphics::is_multisampled_kind(program->texture_kind_[unit]);
      if ((opcode == 46 || opcode == 111 || opcode == 110) != multisampled && (opcode == 46 || opcode == 111 || opcode == 110 || opcode == 45 || opcode == 72)) [[unlikely]] return dxbc_refused(__LINE__);   // (ld_ms, sampleinfo and samplepos go with a multisampled texture, and ld and sample_l do not)
      ins.op = opcode == 45 ? kTexFetch : opcode == 46 ? kTexFetchMs : opcode == 111 ? kTexSamples : opcode == 110 ? kSamplePos : opcode == 72 ? kTexLod : kTexSize;
      if (opcode == 111 || opcode == 110) {
        // sampleinfo: the sample count of the texture bound (an unsigned result when the instruction says so; `stride` the count it was declared with, 0 when it declared none);
        // samplepos: the position of a sample of its standard pattern
        ins.control = 0;
        ins.stride = program->texture_samples_[unit];
        ins.vector = opcode == 111 && ((token >> 11) & 1) != 0;
        s = to_dst(d, &ins.dst);
        if (s != status::kSuccess) [[unlikely]] return s;
        ins.src_count = 0;
        if (opcode == 110) {
          if ((s = to_src(address, &ins.src[0])) != status::kSuccess) return s;
          ins.src[1].type = kSampler, ins.src[1].number = static_cast<uint16_t>(unit);
          ins.src_count = 2;
        } else {
          ins.src[0].type = kSampler, ins.src[0].number = static_cast<uint16_t>(unit);
        }
        if (resource.components == 2)
          for (uint32_t k = 0; k < 4; ++k) ins.tex_swizzle[k] = resource.swizzle[k];
        program->uses_textures_ = true;
        program->uses_texel_access_ = true;
        if (!p.at_end()) [[unlikely]] return status::kInvalidParameter;
        s = emit(ins);
        if (s != status::kSuccess) [[unlikely]] return s;
        continue;
      }
      if (opcode == 61) {
        const uint32_t mode = (token >> 11) & 3;
        if (mode > 2) [[unlikely]] return dxbc_refused(__LINE__);
        ins.control = static_cast<uint8_t>(mode);
      }
      s = to_dst(d, &ins.dst);
      if (s != status::kSuccess) [[unlikely]] return s;
      s = to_src(address, &ins.src[0]);
      if (s != status::kSuccess) [[unlikely]] return s;
      ins.src[1].type = kSampler, ins.src[1].number = static_cast<uint16_t>(unit);
      ins.src_count = 2;
      if (opcode == 72 || opcode == 46) {
        s = to_src(lod, &ins.src[2]);
        if (s != status::kSuccess) [[unlikely]] return s;
        ins.src_count = 3;
      }
      if (resource.components == 2)
        for (uint32_t k = 0; k < 4; ++k) ins.tex_swizzle[k] = resource.swizzle[k];
      program->uses_textures_ = true;
      program->uses_texel_access_ = true;
    } else if (opcode == kLdUavTyped4 || opcode == kStoreUavTyped4 || (((opcode >= 169 && opcode <= 177) || (opcode >= 180 && opcode <= 189)) && atomic_on_image(p, opcode))) {
      // Storage images: ld_uav_typed (dst, coordinate, u#), store_uav_typed (u#.mask, coordinate, value), the atomics (u#, coordinate, [compare,] value) and the immediate ones that return
      // the old value (dst, u#, coordinate, [compare,] value)
      const bool load = opcode == kLdUavTyped4, store = opcode == kStoreUavTyped4, immediate = opcode >= 180, exchange = opcode == 172 || opcode == 185;
      Operand d, uav, address, value, compare;
      if (load) {
        if ((s = read_operand(p, &d)) != status::kSuccess || (s = read_operand(p, &address)) != status::kSuccess || (s = read_operand(p, &uav)) != status::kSuccess) return s;
      } else if (store) {
        if ((s = read_operand(p, &uav)) != status::kSuccess || (s = read_operand(p, &address)) != status::kSuccess || (s = read_operand(p, &value)) != status::kSuccess) return s;
      } else {
        if (immediate && (s = read_operand(p, &d)) != status::kSuccess) return s;
        if ((s = read_operand(p, &uav)) != status::kSuccess || (s = read_operand(p, &address)) != status::kSuccess) return s;
        if (exchange && (s = read_operand(p, &compare)) != status::kSuccess) return s;
        if ((s = read_operand(p, &value)) != status::kSuccess) return s;
      }
      if (uav.type != kOpUav || uav.dims != 1 || uav.index[0] >= graphics::kMaxStorageImages || !program->image_mask_.test(uav.index[0])) [[unlikely]] return dxbc_refused(__LINE__);
      ins.uav = static_cast<uint16_t>(uav.index[0]);
      if (load) {
        ins.op = kImgLoad;
        if ((s = to_dst(d, &ins.dst)) != status::kSuccess || (s = to_src(address, &ins.src[0])) != status::kSuccess) return s;
        ins.src_count = 1;
        for (uint32_t k = 0; k < 4; ++k) ins.tex_swizzle[k] = uav.swizzle[k];
      } else if (store) {
        ins.op = kImgStore;
        ins.dst.mask = uav.mask;
        if ((s = to_src(address, &ins.src[0])) != status::kSuccess || (s = to_src(value, &ins.src[1])) != status::kSuccess) return s;
        ins.src_count = 2;
      } else {
        const uint32_t base = immediate ? opcode - 180 : opcode - 169;
        static const uint8_t kPlain[] = {kAtomicAnd, kAtomicOr, kAtomicXor, kAtomicCompareExchange, kAtomicAdd, kAtomicIMax, kAtomicIMin, kAtomicUMax, kAtomicUMin};   // 169 .. 177
        static const uint8_t kImm[] = {kAtomicAdd, kAtomicAnd, kAtomicOr, kAtomicXor, kAtomicExchange, kAtomicCompareExchange, kAtomicIMax, kAtomicIMin, kAtomicUMax, kAtomicUMin};   // 180 .. 189
        ins.control = immediate ? kImm[base] : kPlain[base];
        ins.op = immediate ? kImgImmAtomic : kImgAtomic;
        if (immediate && (s = to_dst(d, &ins.dst)) != status::kSuccess) return s;
        if ((s = to_src(address, &ins.src[0])) != status::kSuccess || (s = to_src(value, &ins.src[1])) != status::kSuccess) return s;
        if (exchange && (s = to_src(compare, &ins.src[2])) != status::kSuccess) return s;
        ins.src_count = exchange ? 3 : 2;
      }
    } else if ((compute || pixel || vertex || geometry || hull || domain || opcode == kLdRaw4 || opcode == kLdStructured4) && ((opcode >= 165 && opcode <= 168) || (opcode >= 169 && opcode <= 177) || (opcode >= 180 && opcode <= 189))) {
      // Storage buffers: ld_raw / ld_structured (dst, address, [offset,] u#), store_raw / store_structured (u#.mask, address, [offset,] value), the atomics (u#, address, value) and the
      // immediate ones that return the old value (dst, u#, address, value).
      const bool load = opcode == kLdRaw4 || opcode == kLdStructured4, store = opcode == kStoreRaw4 || opcode == kStoreStructured4;
      const bool structured = opcode == kLdStructured4 || opcode == kStoreStructured4;
      const bool immediate = opcode >= 180;
      const bool exchange = opcode == 172 || opcode == 185;   // (atomic_cmp_store, imm_atomic_cmp_exch: the compare value before the value)
      Operand d, uav, address, offset, value, compare;
      if (immediate && (s = read_operand(p, &d)) != status::kSuccess) return s;
      if (load && (s = read_operand(p, &d)) != status::kSuccess) return s;
      if (load) {
        if ((s = read_operand(p, &address)) != status::kSuccess) return s;
        if (structured && (s = read_operand(p, &offset)) != status::kSuccess) return s;
        if ((s = read_operand(p, &uav)) != status::kSuccess) return s;
      } else {
        if ((s = read_operand(p, &uav)) != status::kSuccess || (s = read_operand(p, &address)) != status::kSuccess) return s;
        if (structured && (s = read_operand(p, &offset)) != status::kSuccess) return s;
        if (exchange && (s = read_operand(p, &compare)) != status::kSuccess) return s;
        if ((s = read_operand(p, &value)) != status::kSuccess) return s;
      }
      const bool group_shared = uav.type == kOpTgsm;
      const bool read_only_view = uav.type == kOpResource && load;   // (t#: a load only)
      if (!compute && !pixel && !vertex && !geometry && !hull && !domain && !read_only_view) [[unlikely]] return dxbc_refused(__LINE__);
      if (!compute && uav.type == kOpTgsm) [[unlikely]] return dxbc_refused(__LINE__);       // (group-shared memory is a compute shader's)
      if ((uav.type != kOpUav && !group_shared && !read_only_view) || uav.dims != 1 || uav.index[0] >= (group_shared ? graphics::kMaxSharedMemories : read_only_view ? graphics::kMaxSrvBuffers : graphics::kMaxUavBuffers)) [[unlikely]]
        return dxbc_refused(__LINE__);
      const uint32_t slot = group_shared ? graphics::kMaxStorageBuffers + uav.index[0] : read_only_view ? graphics::kMaxUavBuffers + uav.index[0] : uav.index[0];
      const D3d9Program::BufferKind kind = program->uav_kind_[slot];
      if (kind == D3d9Program::BufferKind::None || ((load || store) && structured != (kind == D3d9Program::BufferKind::Structured))) [[unlikely]] return dxbc_refused(__LINE__);   // (an atomic works on either kind)
      ins.uav = static_cast<uint16_t>(slot);
      ins.stride = program->uav_stride_[slot];
      if (load) {
        ins.op = kBufLoad;
        s = to_dst(d, &ins.dst);
        if (s != status::kSuccess) [[unlikely]] return s;
        s = to_src(address, &ins.src[0]);
        if (s != status::kSuccess) [[unlikely]] return s;
        if (structured && (s = to_src(offset, &ins.src[1])) != status::kSuccess) return s;
        ins.src_count = structured ? 2 : 1;
        for (uint32_t k = 0; k < 4; ++k) ins.tex_swizzle[k] = uav.swizzle[k];
      } else if (store) {
        ins.op = kBufStore;
        ins.dst.mask = uav.mask;
        s = to_src(address, &ins.src[0]);
        if (s != status::kSuccess) [[unlikely]] return s;
        if (structured && (s = to_src(offset, &ins.src[1])) != status::kSuccess) return s;
        if ((s = to_src(value, &ins.src[2])) != status::kSuccess) return s;
        ins.src_count = 3;
      } else {
        // (the kind of atomic by opcode: add, and, or, xor, imax, imin, umax, umin, exchange)
        const uint32_t base = immediate ? opcode - 180 : opcode - 169;
        static const uint8_t kPlain[] = {kAtomicAnd, kAtomicOr, kAtomicXor, kAtomicCompareExchange, kAtomicAdd, kAtomicIMax, kAtomicIMin, kAtomicUMax, kAtomicUMin};   // 169 .. 177
        static const uint8_t kImm[] = {kAtomicAdd, kAtomicAnd, kAtomicOr, kAtomicXor, kAtomicExchange, kAtomicCompareExchange, kAtomicIMax, kAtomicIMin, kAtomicUMax, kAtomicUMin};   // 180 .. 189
        ins.control = immediate ? kImm[base] : kPlain[base];
        ins.op = immediate ? kBufImmAtomic : kBufAtomic;
        if (immediate && (s = to_dst(d, &ins.dst)) != status::kSuccess) return s;
        s = to_src(address, &ins.src[0]);
        if (s != status::kSuccess) [[unlikely]] return s;
        if ((s = to_src(value, &ins.src[1])) != status::kSuccess) return s;
        if (exchange && (s = to_src(compare, &ins.src[2])) != status::kSuccess) return s;
        ins.src_count = exchange ? 3 : 2;
      }
    } else if (opcode == kSample4 || opcode == 109 || opcode == 73 || opcode == 74 || opcode == 108 || opcode == 70 || opcode == 71 || opcode == 126 || opcode == 127 || opcode == 128) {   // (sample, gather4 and its variants, sample_d, sample_b, lod, sample_c, sample_c_lz)
      // (a vertex or compute shader has no derivatives: the lookups that take the level from them are refused there; gather4, sample_d and sample_c_lz are fine)
      if ((vertex || compute) && (opcode == kSample4 || opcode == 74 || opcode == 108 || opcode == 70)) [[unlikely]] return dxbc_refused(__LINE__);
      Operand d, coordinate, resource, sampler, gather_offset;
      const bool gather_op = opcode == 109 || opcode == 126 || opcode == 127 || opcode == 128;
      if ((s = read_operand(p, &d)) != status::kSuccess || (s = read_operand(p, &coordinate)) != status::kSuccess) return s;
      if ((opcode == 127 || opcode == 128) && (s = read_operand(p, &gather_offset)) != status::kSuccess) return s;   // (gather4_po: the offset in a register)
      if ((s = read_operand(p, &resource)) != status::kSuccess || (s = read_operand(p, &sampler)) != status::kSuccess) return s;
      uint32_t unit = resource.index[0];
      if (v51) {
        // t[range][index]: the range's register, indexed from it
        if (resource.type != kOpResource || resource.dims != 2 || resource.index[0] >= 8 || texture_register[resource.index[0]] < 0 ||
            resource.index[1] != static_cast<uint32_t>(texture_register[resource.index[0]])) [[unlikely]]
          return dxbc_refused(__LINE__);
        unit = resource.index[1];
      } else if (resource.type != kOpResource || resource.dims != 1) [[unlikely]] {
        return dxbc_refused(__LINE__);
      }
      if (resource.type != kOpResource || unit >= graphics::kMaxTextureUnits || sampler.type != kOpSampler) [[unlikely]] return dxbc_refused(__LINE__);
      {
        // (the unit of the texture and sampler pair: a texture sampled with two samplers is read through two units)
        uint32_t sampler_reg = 0;
        if ((s = sampler_number(sampler, &sampler_reg)) != status::kSuccess || (s = pair_unit(unit, sampler_reg, &unit)) != status::kSuccess) return s;
      }
      Operand extra[2];
      if (opcode == 108 && program->texture_kind_[unit] != graphics::TextureKind::Texture2D) [[unlikely]] return dxbc_refused(__LINE__);
      // (sample_c / sample_c_lz: of a 2D texture, an array of them (a one-dimensional texture or array is one of those) or a cube; with an offset in texels on all but a cube)
      if ((opcode == 70 || opcode == 71) && program->texture_kind_[unit] != graphics::TextureKind::Texture2D && program->texture_kind_[unit] != graphics::TextureKind::Texture2DArray &&
          program->texture_kind_[unit] != graphics::TextureKind::TextureCube) [[unlikely]]
        return dxbc_refused(__LINE__);
      if ((opcode == 70 || opcode == 71) && (sample_offset[0] || sample_offset[1]) && program->texture_kind_[unit] == graphics::TextureKind::TextureCube) [[unlikely]] return dxbc_refused(__LINE__);
      if (opcode == 70 || opcode == 71 || opcode == 126 || opcode == 128) {   // sample_c, gather4_c: the reference value
        if ((s = read_operand(p, &extra[0])) != status::kSuccess) return s;
      }
      if (opcode == 73 || opcode == 74) {   // sample_d: the two gradients, sample_b: the bias (2D textures only)
        for (uint32_t k = 0; k < (opcode == 73 ? 2u : 1u); ++k)
          if ((s = read_operand(p, &extra[k])) != status::kSuccess) return s;
        if (program->texture_kind_[unit] != graphics::TextureKind::Texture2D) [[unlikely]] return dxbc_refused(__LINE__);
      }
      ins.op = gather_op ? kTexGather : opcode == 73 ? kTexGrad : opcode == 74 ? kTexBias : opcode == 108 ? kTexQueryLod : (opcode == 70 || opcode == 71) ? kTexCompare : kTexLd;
      s = to_dst(d, &ins.dst);
      if (s != status::kSuccess) [[unlikely]] return s;
      s = to_src(coordinate, &ins.src[0]);
      if (s != status::kSuccess) [[unlikely]] return s;
      ins.src[1].type = kSampler, ins.src[1].number = static_cast<uint16_t>(unit);
      ins.src_count = 2;
      if (opcode == 73 || opcode == 74) {
        for (uint32_t k = 0; k < (opcode == 73 ? 2u : 1u); ++k) {
          s = to_src(extra[k], &ins.src[2 + k]);
          if (s != status::kSuccess) [[unlikely]] return s;
        }
        ins.src_count = opcode == 73 ? 4 : 3;
        if (resource.components == 2)
          for (uint32_t k = 0; k < 4; ++k) ins.tex_swizzle[k] = resource.swizzle[k];
        if (opcode == 74) program->uses_system_values_ = true;   // (the bias goes with the implicit derivatives: needs the quad)
      } else if (opcode == 70 || opcode == 71) {
        s = to_src(extra[0], &ins.src[2]);
        if (s != status::kSuccess) [[unlikely]] return s;
        ins.src_count = 3;
        ins.control = opcode == 71 ? 1 : 0;   // (sample_c_lz: level zero)
        ins.texel_offset[0] = static_cast<int8_t>(sample_offset[0]), ins.texel_offset[1] = static_cast<int8_t>(sample_offset[1]);
        program->compare_units_ |= 1u << unit;
        if (resource.components == 2)
          for (uint32_t k = 0; k < 4; ++k) ins.tex_swizzle[k] = resource.swizzle[k];
        program->uses_system_values_ = true;   // (the required-features path: the function with the texture set)
      } else if (opcode == 108) {
        program->uses_system_values_ = true;   // (the quad)
        if (resource.components == 2)
          for (uint32_t k = 0; k < 4; ++k) ins.tex_swizzle[k] = resource.swizzle[k];
      } else if (gather_op) {
        // The component to gather is the one the sampler operand selects (fxc's and Wine's `s0.z` of GatherBlue: a four-component sampler of select_1) through the resource operand's
        // swizzle - or the resource operand's first when the sampler has no components, as the DXIL translator writes it (gather4_c always compares the red); the footprint may be offset in texels (a register, or the extended opcode token's
        // constant) on 2D textures and arrays; the comparison (reference <= texel) is of the texels one by one. A volume has no gather; a cube and a cube array (the cube in the
        // coordinate's w) have no offsets (Direct3D's gather4_po and offsets are of 2D resources).
        const graphics::TextureKind kind = program->texture_kind_[unit];
        const bool compare = opcode == 126 || opcode == 128, programmable = opcode == 127 || opcode == 128, offset_static = sample_offset[0] || sample_offset[1];
        const bool cube_kind = kind == graphics::TextureKind::TextureCube || kind == graphics::TextureKind::TextureCubeArray;
        if ((kind != graphics::TextureKind::Texture2D && kind != graphics::TextureKind::Texture2DArray && !cube_kind) || resource.components != 2) [[unlikely]] return dxbc_refused(__LINE__);
        if ((programmable || offset_static) && cube_kind) [[unlikely]] return dxbc_refused(__LINE__);
        const uint8_t channel = resource.swizzle[sampler.components == 2 ? sampler.swizzle[0] & 3 : 0];
        ins.control = static_cast<uint8_t>((compare ? 0 : channel) | (compare ? 4 : 0) | (programmable ? 8 : 0) | (offset_static ? 16 : 0));
        if (compare) program->compare_units_ |= 1u << unit;
        uint32_t next = 2;
        if (programmable) {
          s = to_src(gather_offset, &ins.src[next++]);
          if (s != status::kSuccess) [[unlikely]] return s;
        }
        if (compare) {
          s = to_src(extra[0], &ins.src[next++]);
          if (s != status::kSuccess) [[unlikely]] return s;
        }
        ins.src_count = static_cast<uint8_t>(next);
        ins.texel_offset[0] = static_cast<int8_t>(sample_offset[0]), ins.texel_offset[1] = static_cast<int8_t>(sample_offset[1]);
      } else if (resource.components == 2) {
        for (uint32_t k = 0; k < 4; ++k) ins.tex_swizzle[k] = resource.swizzle[k];
      }
      program->uses_textures_ = true;
    } else {
      const Alu* alu = nullptr;
      for (const Alu& a : kAlu)
        if (a.dxbc == opcode) alu = &a;
      if (!alu) [[unlikely]] return dxbc_refused(__LINE__);
      Operand d;
      s = read_operand(p, &d);
      if (s != status::kSuccess) [[unlikely]] return s;
      ins.op = alu->op;
      ins.vector = alu->vector;
      if (alu->op >= kDdx && alu->op <= kDdyCoarse) program->uses_system_values_ = true;   // (derivatives need the pixel's quad: the function that takes the FragmentContext)
      ins.mask_result = alu->op == kSeq || alu->op == kSne || alu->op == kSlt || alu->op == kSge;   // (all ones for true, as the integer instructions read them)
      s = to_dst(d, &ins.dst);
      if (s != status::kSuccess) [[unlikely]] return s;
      ins.dst.saturate = ((token >> 13) & 1) != 0;
      for (uint32_t k = 0; k < alu->sources; ++k) {
        Operand o;
        s = read_operand(p, &o);
        if (s != status::kSuccess) [[unlikely]] return s;
        s = to_src(o, &ins.src[k]);
        if (s != status::kSuccess) [[unlikely]] return s;
      }
      ins.src_count = alu->sources;
    }
    if (!p.at_end()) [[unlikely]] return status::kInvalidParameter;
    if (ins.feedback) {
      // (the lookups of textures report residency, and the loads of buffers and storage images - ld_raw_s, ld_structured_s, ld_uav_typed_s -; anything else with a status is
      // refused at the next instruction)
      const bool lookup = ins.op == kTexLd || ins.op == kTexFetch || ins.op == kTexFetchMs || ins.op == kTexLod || ins.op == kTexGrad || ins.op == kTexBias || ins.op == kTexCompare ||
                          ins.op == kTexGather || ins.op == kBufLoad || ins.op == kImgLoad;
      if (lookup) feedback_unchecked = false;
      program->uses_feedback_ = true;
    }
    if (ins.op >= kTexFetch && ins.op <= kTexCompare && ins.op != kTexSamples && ins.op != kTexFetchMs && ins.src[1].type == kSampler && ins.src[1].number < 32 &&
        (one_d_units >> ins.src[1].number & 1)) {
      s = one_d_fix(ins);
      if (s != status::kSuccess) [[unlikely]] return s;
      continue;
    }
    s = emit(ins);
    if (s != status::kSuccess) [[unlikely]] return s;
  }
  if (feedback_unchecked) [[unlikely]] return dxbc_refused(__LINE__);
  if (open_ifs.count() || loops.count() || tail_block) [[unlikely]] return status::kInvalidParameter;
  {
    uint32_t total = 0;
    for (uint32_t k = 0; k < kMaxConstantBuffers; ++k) {
      if (!(bound_mask >> k & 1)) {
        total += cb_size[k];
        continue;
      }
      program->bound_constant_rows_[k] = static_cast<uint16_t>(cb_size[k]);   // (0: declared bound, but the shader has no such buffer)
      if (cb_size[k]) program->bound_constant_buffers_ |= 1u << k;
    }
    if (total > kMaxConstantRegisters - constant_base) [[unlikely]] return dxbc_refused(__LINE__);
    if (total) program->constant_registers_ = constant_base + total;
    if (bound_mask) program->extra_features3_ |= graphics::kFeature3BoundConstantBuffers;   // (the stream binds them: a device without the feature cannot)
    program->color_outputs_ = color_outputs;
  }
  // (a pixel shader that reads SV_SampleIndex or SV_Coverage, writes SV_Coverage or evaluates an input at a sample works with samples by number: its TGSI text turns Direct3D's numbers
  // into the host's by the pass's count, which the device's constants have)
  if (pixel) {
    for (const Instr& ins : program->code_.view()) {
      bool by_number = ins.dst.type == kCoverageOut || ins.op == kEvalSample;
      for (uint32_t k = 0; k < ins.src_count; ++k) by_number = by_number || (ins.src[k].type == kSysValue && (ins.src[k].number == kSysSampleIndex || ins.src[k].number == kSysCoverage));
      if (by_number) program->reads_rasterizer_ = true;
    }
  }
  if (compute && (!thread_group_declared || program->code_.count() == 0)) [[unlikely]] return status::kInvalidParameter;
  if (compute && program->keeps_group() && program->thread_group_[0] * program->thread_group_[1] * program->thread_group_[2] > graphics::kMaxBarrierThreads) [[unlikely]] return dxbc_refused(__LINE__);   // (a thread that waits keeps registers of its own)
  if (geometry && (!geometry_input_declared || !geometry_output_declared || program->geometry_max_vertices_ == 0)) [[unlikely]] return status::kInvalidParameter;
  if (geometry) {
    program->geometry_streams_ = streams_declared ? streams_declared : 1;
    // (several streams are lists of points)
    if (program->geometry_streams_ > 1 && program->geometry_output_ != graphics::GeometryTopology::PointList) [[unlikely]] return dxbc_refused(__LINE__);
    if (program->geometry_streams_ > 1) {
      // What an output register means depends on the stream of the emit it is written for: the next one after the instruction.
      uint32_t stream_after = 0;
      for (uint64_t i = program->code_.count(); i > 0; --i) {
        Instr& ins = program->code_[i - 1];
        if (ins.op == kGsEmit) stream_after = ins.control;
        if ((ins.dst.type == kRastOut || ins.dst.type == kAttrOut) && ins.dst.number < kRegisters) {
          const int8_t slot = stream_slot[stream_after][ins.dst.number];
          if (slot == kSlotNone) continue;   // (a register the stream has no element for: left as the first meaning had it)
          ins.dst.slot = slot;
          ins.dst.type = slot == kSlotPosition || slot == kSlotLayer || slot == kSlotViewport || slot == kSlotShadingRate || slot == kSlotPointSize || slot == kSlotDistance ? kRastOut : kAttrOut;
        }
      }
    }
  }
  if (patch_stage) {
    if (!tess_domain_declared || input_points == 0) [[unlikely]] return status::kInvalidParameter;
    if (hull && (output_points == 0 || phase == 0 || !tess_output_declared)) [[unlikely]] return status::kInvalidParameter;
    if (hull) {
      // (the factors, and the primitives the tessellator makes, go with the domain: lines come from isolines and triangles from the others, points from any)
      const bool isoline = program->tess_domain_ == graphics::TessDomain::Isoline;
      const uint32_t want = isoline ? 1 : program->tess_domain_ == graphics::TessDomain::Triangle ? 2 : 3;
      if (factors_domain != want) [[unlikely]] return status::kInvalidParameter;
      if ((program->tess_output_ == graphics::TessOutput::Line) != isoline && program->tess_output_ != graphics::TessOutput::Point) [[unlikely]] return status::kInvalidParameter;
      for (uint32_t k = 0; k < (isoline ? 2u : want == 2 ? 3u : 4u); ++k)
        if (program->outer_factor_reg_[k] < 0) [[unlikely]] return status::kInvalidParameter;
    }
    program->tess_input_points_ = input_points;
    program->tess_output_points_ = hull ? output_points : input_points;
    if (hull && !control_point_phase) {
      // No control point phase: the output control points are the input ones, register for register (what the compiler leaves of a control point function
      // that only returns its input). The two signatures then name the same registers the same way, and there are as many points out as in.
      if (output_points != input_points) [[unlikely]] return dxbc_refused(__LINE__);
      for (uint32_t r = 0; r < kRegisters; ++r)
        if (out_slot[r] != kSlotNone && out_slot[r] != in_slot[r]) [[unlikely]] return dxbc_refused(__LINE__);
      program->hs_pass_through_ = true;
    }
  }
  if (vertex || geometry || domain) {
    bool writes_position = false;
    for (const Instr& ins : program->code_.view())
      if (ins.dst.slot == kSlotPosition) writes_position = true;
    if (!writes_position) [[unlikely]] return status::kInvalidParameter;
  }
  // (a vertex shader that reads textures is given them through its context: the function with system values, and texel access)
  if (vertex && program->uses_textures_) {
    program->uses_system_values_ = true;
    program->uses_texel_access_ = true;
  }
  // A shader that declares textures and reads none of them (d3d11.dll's specialisation for class instances that sample nothing leaves the declarations of
  // the others) takes no texture units: a pipeline gets the units its shaders read.
  if (!program->uses_textures_) program->texture_unit_mask_ = 0;
  program->count_temps();
  // (where each distance written is: the varying slot of its register, or the register of its own)
  for (uint32_t k = 0; k < uint32_t{program->clip_out_} + program->cull_out_; ++k) {
    const int8_t slot = out_slot[program->distance_out_[k].reg];
    if (slot != kSlotDistance && (slot < 0 || slot >= static_cast<int8_t>(graphics::kMaxVaryings))) [[unlikely]] return dxbc_refused(__LINE__);
    program->distance_out_slot_[k] = slot;
  }
  *out = util::move(program);
  return status::kSuccess;
}

}  // namespace dxgk
