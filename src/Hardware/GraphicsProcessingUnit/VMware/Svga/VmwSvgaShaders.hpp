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

// Shaders of a VMware SVGA device (Svga.md 11.2, 11.4; Svga.ShaderTokens.md).
//
// SM 2/3 (pre-DX) token streams: a version token (type 0xFFFE vertex, 0xFFFF pixel; the versions SVGA3D_VS_10 .. _30 and SVGA3D_PS_10 .. _30), then
// instructions, ending with the END token 0x0000FFFF as the last word. check_sm23_shader() walks a 2.0 or 3.0 stream by its instruction lengths
// (bits 27..24) and comment lengths (bits 31..16 of a COMMENT token), so an END inside a comment or an instruction's operands is not taken for the
// end, and nothing may follow the END; a 1.x stream (no length field) is checked for its version and final END only.
//   Host-backed (legacy contexts): SHADER_DEFINE {cid, shid, type} + the tokens, SHADER_DESTROY {cid, shid, type}; ids per shader type below
//   SVGA3D_MAX_SHADERIDS (5000), handed out once across all contexts (11.2: ids are per context and type, so one namespace is a valid choice).
//   Guest-backed: DEFINE_GB_SHADER {shid, type, sizeInBytes}, the tokens in a MOB, BIND_GB_SHADER {shid, mob, 0}; destroy: BIND {shid, INVALID, 0},
//   DESTROY_GB_SHADER, then the MOB. Ids below the entries of the shader OTable.
//   SET_SHADER {cid, type, shid} selects one for a context (SVGA3D_INVALID_ID: the fixed-function pipeline).
//   Constants: SET_SHADER_CONST {cid, reg, type, ctype, values[4]} + 16 bytes per further register, or for guest-backed contexts
//   SET_GB_SHADERCONSTS_INLINE {cid, regStart, shaderType, constType} + 16 bytes per register.
//
// VGPU10 (DX contexts, 11.4): word 0 the program token (minor 3..0, major 7..4, program type 31..16: 0 PS, 1 VS, 2 GS, 3 HS, 4 DS, 5 CS), word 1 the
// length in words, which must be the code's length. 4.0 needs SM 4.0, 4.1 SM 4.1, 5.0 (hull, domain and compute shaders) SM 5. The signature blob
// follows the code in the same MOB: {0x08A92D12, inputs, outputs, patch constants} and 20-byte entries {registerIndex, semanticName (0..22), mask
// (4 bits), componentType (0..3), minPrecision (0)}; patch-constant entries only for hull and domain shaders. DX_DEFINE_SHADER {shid, type, code +
// signature bytes} runs in the DX context (its id is a DXSHADER COTable entry, the table grown for it), DX_BIND_SHADER {cid, shid, mob, 0} names the
// context in its body; DX_SET_SHADER {shid, type} in the context; destroy: DX_BIND_SHADER {.., INVALID, 0}, DX_DESTROY_SHADER, the MOB, the id.
// At most SVGA3D_MAX_SHADER_MEMORY_BYTES (8 MiB) of code and signature per shader (11.3: whether per shader or in total is not said).
//
// Thread-safe: one lock. Lock order: this lock, the context manager's, the MOB manager's, the fences', the sinks'.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaContexts.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaRegisters.hpp"
#include "Kernel/Sync.hpp"
#include "ObjectContainer/Hive.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::vmw_svga {

enum class ShaderStatus : uint8_t {
  Ok,
  NotStarted,     // no contexts of the kind the shader needs
  BadCode,        // the token stream is malformed or of another type
  BadSignature,   // a signature entry out of range, or patch constants on a stage without them
  Unsupported,    // a shader model, version or stage the device does not have
  TooLarge,
  NoId,
  NoMemory,
  NotLive,        // not a live shader or context of these managers, or a context of the wrong kind
  NotBound,       // the DX context is not bound
  SinkFailed,
  FenceFailed,
};
const char* shader_status_name(ShaderStatus status);

inline constexpr uint32_t kSm23End = 0x0000FFFFu;
inline constexpr uint32_t kSm23Comment = 0xFFFEu;
inline constexpr uint32_t kVsTypeToken = 0xFFFEu;   // SVGA3D_VS_TYPE
inline constexpr uint32_t kPsTypeToken = 0xFFFFu;   // SVGA3D_PS_TYPE

struct Sm23ShaderInfo {
  uint32_t type = 0;            // SVGA3D_SHADERTYPE_VS or _PS
  uint32_t major = 0, minor = 0;
  uint32_t tokens = 0;          // up to and including END
};
// `type`: SVGA3D_SHADERTYPE_VS (1) or _PS (2).
[[nodiscard]] ShaderStatus check_sm23_shader(ArrayView<const uint32_t> tokens, uint32_t type, Sm23ShaderInfo* out);

struct Vgpu10ShaderInfo {
  uint32_t program_type = 0;    // VGPU10_*_SHADER
  uint32_t svga_type = 0;       // SVGA3D_SHADERTYPE_*
  uint32_t major = 0, minor = 0;
};
// The SVGA3D_SHADERTYPE of a VGPU10 program type, 0 if there is none.
uint32_t vgpu10_svga_type(uint32_t program_type);
[[nodiscard]] ShaderStatus check_vgpu10_shader(ArrayView<const uint32_t> words, ShaderModel model, Vgpu10ShaderInfo* out);

struct DxSignatureEntry {
  uint32_t register_index = 0;
  uint32_t semantic_name = 0;     // SVGADX_SIGNATURE_SEMANTIC_NAME_*
  uint32_t mask = 0;              // 4 bits
  uint32_t component_type = 0;    // 0 unknown, 1 uint32, 2 int32, 3 float
  uint32_t min_precision = 0;     // 0 (default)
};
struct DxSignature {
  ArrayView<const DxSignatureEntry> inputs;
  ArrayView<const DxSignatureEntry> outputs;
  ArrayView<const DxSignatureEntry> patch_constants;
};
inline constexpr uint32_t kDxSignatureHeaderBytes = 16;
inline constexpr uint32_t kDxSignatureEntryBytes = 20;
// The blob's size, or 0 when the counts overflow.
uint64_t dx_signature_bytes(const DxSignature& signature);
// The blob into `out` (exactly dx_signature_bytes() long). BadSignature for an entry out of range or patch constants on another stage.
[[nodiscard]] ShaderStatus write_dx_signature(ByteView out, const DxSignature& signature, uint32_t svga_type);

// The commands, written whole or not at all.
bool write_host_shader_define(VmwSvgaCommandWriter& writer, uint32_t cid, uint32_t shid, uint32_t type, ArrayView<const uint32_t> tokens);
bool write_host_shader_destroy(VmwSvgaCommandWriter& writer, uint32_t cid, uint32_t shid, uint32_t type);
bool write_define_gb_shader(VmwSvgaCommandWriter& writer, uint32_t shid, uint32_t type, uint32_t bytes);
bool write_bind_gb_shader(VmwSvgaCommandWriter& writer, uint32_t shid, uint32_t mob_id, uint32_t offset);
bool write_destroy_gb_shader(VmwSvgaCommandWriter& writer, uint32_t shid);
bool write_set_shader(VmwSvgaCommandWriter& writer, uint32_t cid, uint32_t type, uint32_t shid);
// `values`: four words per register, at least one register.
bool write_set_shader_const(VmwSvgaCommandWriter& writer, uint32_t cid, uint32_t reg, uint32_t type, uint32_t const_type, ArrayView<const uint32_t> values);
bool write_set_gb_shaderconsts_inline(VmwSvgaCommandWriter& writer, uint32_t cid, uint32_t reg_start, uint32_t type, uint32_t const_type,
                                      ArrayView<const uint32_t> values);
bool write_dx_define_shader(VmwSvgaCommandWriter& writer, uint32_t shid, uint32_t type, uint32_t bytes);
bool write_dx_bind_shader(VmwSvgaCommandWriter& writer, uint32_t cid, uint32_t shid, uint32_t mob_id, uint32_t offset);
bool write_dx_set_shader(VmwSvgaCommandWriter& writer, uint32_t shid, uint32_t type);
bool write_dx_destroy_shader(VmwSvgaCommandWriter& writer, uint32_t shid);

enum class ShaderKind : uint8_t { HostBacked, GuestBacked, Dx };

struct VmwSvgaShader {
  ShaderKind kind = ShaderKind::GuestBacked;
  uint32_t shid = 0;
  uint32_t type = 0;            // SVGA3D_SHADERTYPE_*
  uint32_t bytes = 0;           // code (+ signature for DX)
  uint32_t code_bytes = 0;
  VmwSvgaContext* context = nullptr;   // host-backed: the defining context; DX: the owning context
  VmwSvgaMob* mob = nullptr;    // GB and DX
};

class VmwSvgaShaders {
 public:
  static constexpr uint32_t kMaxGbShaders = 20000;   // Linux's shader OTable entries

  VmwSvgaShaders(allocators::IAllocator& allocator, IVmwSvgaCommandSink& sink, IVmwSvgaDxSink* dx, VmwSvgaMobs* mobs, VmwSvgaContexts& contexts)
      : allocator_(allocator), sink_(sink), dx_(dx), mobs_(mobs), contexts_(contexts), shaders_(allocator) {}
  VmwSvgaShaders(const VmwSvgaShaders&) = delete;
  VmwSvgaShaders& operator=(const VmwSvgaShaders&) = delete;

  // After the contexts started.
  [[nodiscard]] ShaderStatus start(const VmwSvgaDeviceInfo& info);
  void forget_all();

  // A host-backed shader in a legacy context.
  [[nodiscard]] ShaderStatus create_host(VmwSvgaContext* context, uint32_t type, ArrayView<const uint32_t> tokens, VmwSvgaShader** out);
  // A guest-backed SM 2/3 shader (no context: SET_SHADER selects it for a guest-backed context).
  [[nodiscard]] ShaderStatus create_gb(uint32_t type, ArrayView<const uint32_t> tokens, VmwSvgaShader** out);
  // A VGPU10 shader of a DX context, with its signature.
  [[nodiscard]] ShaderStatus create_dx(VmwSvgaContext* context, ArrayView<const uint32_t> words, const DxSignature& signature, VmwSvgaShader** out);
  // SET_SHADER (host-backed and guest-backed contexts; `shader` null: the fixed-function pipeline for `type`) or DX_SET_SHADER (DX contexts; null:
  // no shader for `type`).
  [[nodiscard]] ShaderStatus select(VmwSvgaContext* context, uint32_t type, const VmwSvgaShader* shader);
  [[nodiscard]] ShaderStatus destroy(VmwSvgaShader* shader);
  // SET_SHADER_CONST / SET_GB_SHADERCONSTS_INLINE (by the context's kind): four words per register.
  [[nodiscard]] ShaderStatus set_constants(VmwSvgaContext* context, uint32_t type, uint32_t const_type, uint32_t first_register,
                                           ArrayView<const uint32_t> values);
  // Every shader destroyed (the device's take-down): true when every destroy was sent.
  bool destroy_all();
  // Destroys every shader of `context` (before the context goes).
  [[nodiscard]] ShaderStatus destroy_all_of(VmwSvgaContext* context);

  uint32_t live() const;

 private:
  [[nodiscard]] ShaderStatus send_locked(ConstByteView commands);
  [[nodiscard]] ShaderStatus send_dx_locked(uint32_t cid, ConstByteView commands);
  [[nodiscard]] ShaderStatus destroy_locked(VmwSvgaShader* shader);
  bool live_locked(const VmwSvgaShader* shader) const { return shader != nullptr && shaders_.contains(shader); }

  allocators::IAllocator& allocator_;
  IVmwSvgaCommandSink& sink_;
  IVmwSvgaDxSink* dx_;
  VmwSvgaMobs* mobs_;
  VmwSvgaContexts& contexts_;
  mutable kernel::Mutex mutex_;
  Hive<VmwSvgaShader> shaders_;
  VmwSvgaIdPool<kMaxGbShaders> gb_ids_;
  VmwSvgaIdPool<reg::kMaxShaderids> host_ids_[2];   // vertex, pixel
  ShaderModel model_ = ShaderModel::None;
  bool started_ = false;
};

}  // namespace hardware::vmw_svga
