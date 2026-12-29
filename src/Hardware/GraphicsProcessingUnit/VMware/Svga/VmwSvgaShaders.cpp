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

#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaShaders.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaCommands.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaRegisters.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/ByteStream.hpp"

namespace hardware::vmw_svga {

namespace {
constexpr uint64_t kCommandBytes = 8 + 16;
constexpr uint32_t kMaxConstRegisters = 256;   // per command (the D3D9 float constant file); larger updates are split by the caller
constexpr uint32_t kSm23LastInst = 0x61;       // SVGA3DOP_LAST_INST
constexpr uint32_t kSm23Phase = 0xFFFD;
static_assert(layout::SVGA3dCmdDefineShader::kBytes == 12 && layout::SVGA3dCmdSetShaderConst::kBytes == 32 &&
              layout::SVGA3dCmdSetGBShaderConstInline::kBytes == 16 && layout::SVGA3dCmdDXBindShader::kBytes == 16 &&
              layout::SVGA3dCmdDXDefineShader::kBytes == 12 && layout::SVGA3dCmdDXSetShader::kBytes == 8);
static_assert(layout::SVGA3dDXShaderSignatureHeader::kBytes == kDxSignatureHeaderBytes &&
              layout::SVGA3dDXShaderSignatureEntry::kBytes == kDxSignatureEntryBytes);

// The SM 1.x .. 3.0 versions of Svga.ShaderTokens.md ("#define constants"): bit n of the row is minor n.
bool sm23_version_known(uint32_t type, uint32_t major, uint32_t minor) {
  constexpr uint8_t kVs[4] = {0, 0x03, 0x03, 0x01};   // 1.0 1.1, 2.0 2.1, 3.0
  constexpr uint8_t kPs[4] = {0, 0x1F, 0x03, 0x01};   // 1.0 .. 1.4, 2.0 2.1, 3.0
  if (major == 0 || major > 3 || minor > 7) return false;
  const uint8_t row = type == def::kShadertypeVs ? kVs[major] : kPs[major];
  return ((row >> minor) & 1u) != 0;
}

bool entry_ok(const DxSignatureEntry& e) {
  return e.semantic_name < def::kSvgadxSignatureSemanticNameMax && e.mask <= 0xF && e.component_type <= 3 &&
         e.min_precision == def::kSvgadxSignatureMinPrecisionDefault;
}

void write_entries(ByteWriter& out, ArrayView<const DxSignatureEntry> entries) {
  for (const DxSignatureEntry& e : entries) {
    out.le32(e.register_index);
    out.le32(e.semantic_name);
    out.le32(e.mask);
    out.le32(e.component_type);
    out.le32(e.min_precision);
  }
}

ShaderStatus from_context(ContextStatus status) {
  switch (status) {
    case ContextStatus::Ok: return ShaderStatus::Ok;
    case ContextStatus::NoId: return ShaderStatus::NoId;
    case ContextStatus::NoMemory: return ShaderStatus::NoMemory;
    case ContextStatus::TooLarge: return ShaderStatus::TooLarge;
    case ContextStatus::NotBound: return ShaderStatus::NotBound;
    case ContextStatus::FenceFailed: return ShaderStatus::FenceFailed;
    case ContextStatus::NotLive: return ShaderStatus::NotLive;
    case ContextStatus::Unsupported:
    case ContextStatus::NotStarted: return ShaderStatus::Unsupported;
    case ContextStatus::SinkFailed: return ShaderStatus::SinkFailed;
  }
  return ShaderStatus::SinkFailed;
}

ShaderStatus from_mob(MobLifeStatus status) {
  switch (status) {
    case MobLifeStatus::Ok: return ShaderStatus::Ok;
    case MobLifeStatus::NoMemory: return ShaderStatus::NoMemory;
    case MobLifeStatus::TooLarge: return ShaderStatus::TooLarge;
    case MobLifeStatus::NoId: return ShaderStatus::NoId;
    case MobLifeStatus::FenceFailed: return ShaderStatus::FenceFailed;
    default: return ShaderStatus::SinkFailed;
  }
}
}  // namespace

const char* shader_status_name(ShaderStatus status) {
  switch (status) {
    case ShaderStatus::Ok: return "ok";
    case ShaderStatus::NotStarted: return "shaders not available";
    case ShaderStatus::BadCode: return "malformed shader code";
    case ShaderStatus::BadSignature: return "malformed shader signature";
    case ShaderStatus::Unsupported: return "shader model not supported";
    case ShaderStatus::TooLarge: return "shader too large";
    case ShaderStatus::NoId: return "no free shader id";
    case ShaderStatus::NoMemory: return "out of memory";
    case ShaderStatus::NotLive: return "not a live shader or context";
    case ShaderStatus::NotBound: return "DX context not bound";
    case ShaderStatus::SinkFailed: return "shader command could not be written";
    case ShaderStatus::FenceFailed: return "shader fence failed";
  }
  return "unknown";
}

ShaderStatus check_sm23_shader(ArrayView<const uint32_t> tokens, uint32_t type, Sm23ShaderInfo* out) {
  if (type != def::kShadertypeVs && type != def::kShadertypePs) [[unlikely]] return ShaderStatus::Unsupported;
  if (tokens.size() < 2 || tokens.size() > reg::kMaxShaderMemoryBytes / 4) [[unlikely]]
    return tokens.size() < 2 ? ShaderStatus::BadCode : ShaderStatus::TooLarge;
  const uint32_t version = tokens[0];
  const uint32_t kind = version >> 16, major = (version >> 8) & 0xFF, minor = version & 0xFF;
  if (kind != (type == def::kShadertypeVs ? kVsTypeToken : kPsTypeToken)) [[unlikely]] return ShaderStatus::BadCode;
  if (!sm23_version_known(type, major, minor)) [[unlikely]] return ShaderStatus::Unsupported;
  const uint64_t count = tokens.size();
  if (major < 2) {
    // 1.x instructions carry no length: only the last token can be checked.
    if (tokens[count - 1] != kSm23End) [[unlikely]] return ShaderStatus::BadCode;
  } else {
    uint64_t at = 1;
    for (;;) {
      if (at >= count) [[unlikely]] return ShaderStatus::BadCode;   // no END
      const uint32_t token = tokens[at];
      const uint32_t op = token & 0xFFFF;
      if (token == kSm23End) break;
      uint64_t operands;
      if (op == kSm23Comment) {
        operands = token >> 16;
      } else {
        if (op >= kSm23LastInst && op != kSm23Phase) [[unlikely]] return ShaderStatus::BadCode;
        operands = (token >> 24) & 0xF;
      }
      if (operands > count - at - 1) [[unlikely]] return ShaderStatus::BadCode;   // runs past the stream
      at += 1 + operands;
    }
    if (at != count - 1) [[unlikely]] return ShaderStatus::BadCode;   // words after END
  }
  out->type = type;
  out->major = major;
  out->minor = minor;
  out->tokens = static_cast<uint32_t>(count);
  return ShaderStatus::Ok;
}

uint32_t vgpu10_svga_type(uint32_t program_type) {
  constexpr uint32_t kMap[6] = {def::kShadertypePs, def::kShadertypeVs, def::kShadertypeGs,
                                def::kShadertypeHs, def::kShadertypeDs, def::kShadertypeCs};
  return program_type < 6 ? kMap[program_type] : 0;
}

ShaderStatus check_vgpu10_shader(ArrayView<const uint32_t> words, ShaderModel model, Vgpu10ShaderInfo* out) {
  if (words.size() < 2) [[unlikely]] return ShaderStatus::BadCode;
  if (words.size() > reg::kMaxShaderMemoryBytes / 4) [[unlikely]] return ShaderStatus::TooLarge;
  const uint32_t token = words[0];
  const uint32_t program = token >> 16, major = (token >> 4) & 0xF, minor = token & 0xF;
  if ((token & 0xFF00) != 0 || words[1] != words.size()) [[unlikely]] return ShaderStatus::BadCode;
  const uint32_t svga_type = vgpu10_svga_type(program);
  if (svga_type == 0) [[unlikely]] return ShaderStatus::BadCode;
  ShaderModel needed;
  if (major == 4 && minor == 0) needed = ShaderModel::Sm40;
  else if (major == 4 && minor == 1) needed = ShaderModel::Sm41;
  else if (major == 5 && minor == 0) needed = ShaderModel::Sm50;
  else [[unlikely]] return ShaderStatus::Unsupported;
  // Hull, domain and compute shaders are SM 5 stages (SVGA3D_SHADERTYPE_DX10_MAX ends before them); hull and domain programs exist only as 5.0.
  if (svga_type >= def::kShadertypeDx10Max) needed = ShaderModel::Sm50;
  if ((svga_type == def::kShadertypeHs || svga_type == def::kShadertypeDs) && major != 5) [[unlikely]] return ShaderStatus::Unsupported;
  if (model < needed || model == ShaderModel::None) [[unlikely]] return ShaderStatus::Unsupported;
  out->program_type = program;
  out->svga_type = svga_type;
  out->major = major;
  out->minor = minor;
  return ShaderStatus::Ok;
}

uint64_t dx_signature_bytes(const DxSignature& s) {
  const uint64_t entries = s.inputs.size() + s.outputs.size() + s.patch_constants.size();
  if (s.inputs.size() > 0xFFFFFFFFu || s.outputs.size() > 0xFFFFFFFFu || s.patch_constants.size() > 0xFFFFFFFFu ||
      entries > (reg::kMaxShaderMemoryBytes - kDxSignatureHeaderBytes) / kDxSignatureEntryBytes) [[unlikely]]
    return 0;
  return kDxSignatureHeaderBytes + entries * kDxSignatureEntryBytes;
}

ShaderStatus write_dx_signature(ByteView out, const DxSignature& s, uint32_t svga_type) {
  const uint64_t bytes = dx_signature_bytes(s);
  if (bytes == 0 || out.size() != bytes) [[unlikely]] return ShaderStatus::BadSignature;
  if (!s.patch_constants.empty() && svga_type != def::kShadertypeHs && svga_type != def::kShadertypeDs) [[unlikely]] return ShaderStatus::BadSignature;
  const ArrayView<const DxSignatureEntry> lists[3] = {s.inputs, s.outputs, s.patch_constants};
  for (const ArrayView<const DxSignatureEntry>& list : lists)
    for (const DxSignatureEntry& e : list)
      if (!entry_ok(e)) [[unlikely]] return ShaderStatus::BadSignature;
  ByteWriter writer(out);
  writer.le32(def::kSvgadxSignatureHeaderVersion0);
  writer.le32(static_cast<uint32_t>(s.inputs.size()));
  writer.le32(static_cast<uint32_t>(s.outputs.size()));
  writer.le32(static_cast<uint32_t>(s.patch_constants.size()));
  write_entries(writer, s.inputs);
  write_entries(writer, s.outputs);
  write_entries(writer, s.patch_constants);
  return writer.ok() && writer.position() == bytes ? ShaderStatus::Ok : ShaderStatus::BadSignature;
}

bool write_host_shader_define(VmwSvgaCommandWriter& writer, uint32_t cid, uint32_t shid, uint32_t type, ArrayView<const uint32_t> tokens) {
  if (tokens.empty()) [[unlikely]] return false;
  const uint32_t body[3] = {cid, shid, type};
  return writer.command_3d(cmd::k3dShaderDefine, ArrayView<const uint32_t>(body, 3), words_as_bytes(tokens));
}

bool write_host_shader_destroy(VmwSvgaCommandWriter& writer, uint32_t cid, uint32_t shid, uint32_t type) {
  const uint32_t body[3] = {cid, shid, type};
  return writer.command_3d(cmd::k3dShaderDestroy, ArrayView<const uint32_t>(body, 3));
}

bool write_define_gb_shader(VmwSvgaCommandWriter& writer, uint32_t shid, uint32_t type, uint32_t bytes) {
  const uint32_t body[3] = {shid, type, bytes};
  return writer.command_3d(cmd::k3dDefineGbShader, ArrayView<const uint32_t>(body, 3));
}

bool write_bind_gb_shader(VmwSvgaCommandWriter& writer, uint32_t shid, uint32_t mob_id, uint32_t offset) {
  const uint32_t body[3] = {shid, mob_id, offset};
  return writer.command_3d(cmd::k3dBindGbShader, ArrayView<const uint32_t>(body, 3));
}

bool write_destroy_gb_shader(VmwSvgaCommandWriter& writer, uint32_t shid) {
  const uint32_t body[1] = {shid};
  return writer.command_3d(cmd::k3dDestroyGbShader, ArrayView<const uint32_t>(body, 1));
}

bool write_set_shader(VmwSvgaCommandWriter& writer, uint32_t cid, uint32_t type, uint32_t shid) {
  const uint32_t body[3] = {cid, type, shid};
  return writer.command_3d(cmd::k3dSetShader, ArrayView<const uint32_t>(body, 3));
}

bool write_set_shader_const(VmwSvgaCommandWriter& writer, uint32_t cid, uint32_t reg, uint32_t type, uint32_t const_type, ArrayView<const uint32_t> values) {
  if (values.size() < 4 || values.size() % 4 != 0 || const_type >= def::kConstTypeMax) [[unlikely]] return false;
  // The body holds the first register's four values; the others follow.
  const uint32_t body[8] = {cid, reg, type, const_type, values[0], values[1], values[2], values[3]};
  return writer.command_3d(cmd::k3dSetShaderConst, ArrayView<const uint32_t>(body, 8), words_as_bytes(values.subview(4)));
}

bool write_set_gb_shaderconsts_inline(VmwSvgaCommandWriter& writer, uint32_t cid, uint32_t reg_start, uint32_t type, uint32_t const_type,
                                      ArrayView<const uint32_t> values) {
  if (values.size() < 4 || values.size() % 4 != 0 || const_type >= def::kConstTypeMax) [[unlikely]] return false;
  const uint32_t body[4] = {cid, reg_start, type, const_type};
  return writer.command_3d(cmd::k3dSetGbShaderconstsInline, ArrayView<const uint32_t>(body, 4), words_as_bytes(values));
}

bool write_dx_define_shader(VmwSvgaCommandWriter& writer, uint32_t shid, uint32_t type, uint32_t bytes) {
  const uint32_t body[3] = {shid, type, bytes};
  return writer.command_3d(cmd::k3dDxDefineShader, ArrayView<const uint32_t>(body, 3));
}

bool write_dx_bind_shader(VmwSvgaCommandWriter& writer, uint32_t cid, uint32_t shid, uint32_t mob_id, uint32_t offset) {
  const uint32_t body[4] = {cid, shid, mob_id, offset};
  return writer.command_3d(cmd::k3dDxBindShader, ArrayView<const uint32_t>(body, 4));
}

bool write_dx_set_shader(VmwSvgaCommandWriter& writer, uint32_t shid, uint32_t type) {
  const uint32_t body[2] = {shid, type};
  return writer.command_3d(cmd::k3dDxSetShader, ArrayView<const uint32_t>(body, 2));
}

bool write_dx_destroy_shader(VmwSvgaCommandWriter& writer, uint32_t shid) {
  const uint32_t body[1] = {shid};
  return writer.command_3d(cmd::k3dDxDestroyShader, ArrayView<const uint32_t>(body, 1));
}

// ---- the manager ----

ShaderStatus VmwSvgaShaders::start(const VmwSvgaDeviceInfo& info) {
  kernel::ScopedMutex guard(mutex_);
  const bool legacy = contexts_.has(ContextKind::Legacy), gb = contexts_.has(ContextKind::GuestBacked) && mobs_ != nullptr;
  const bool dx = contexts_.has(ContextKind::Dx) && mobs_ != nullptr && dx_ != nullptr;
  if (!legacy && !gb && !dx) [[unlikely]] {
    started_ = false;
    return ShaderStatus::NotStarted;
  }
  model_ = dx ? info.shader_model : ShaderModel::None;
  if (!started_) {
    const uint32_t entries = gb ? mobs_->otable_entries(def::kOtableShader) : 0;
    gb_ids_.reset(entries < kMaxGbShaders ? entries : kMaxGbShaders);
    for (auto& pool : host_ids_) pool.reset(legacy ? reg::kMaxShaderids : 0);
  }
  started_ = true;
  return ShaderStatus::Ok;
}

void VmwSvgaShaders::forget_all() {
  kernel::ScopedMutex guard(mutex_);
  shaders_.clear();
  gb_ids_.reset(0);
  for (auto& pool : host_ids_) pool.reset(0);
  started_ = false;
}

uint32_t VmwSvgaShaders::live() const {
  kernel::ScopedMutex guard(mutex_);
  return static_cast<uint32_t>(shaders_.count());
}

ShaderStatus VmwSvgaShaders::send_locked(ConstByteView commands) {
  if (commands.empty() || !sink_.submit_commands(commands)) [[unlikely]] return ShaderStatus::SinkFailed;
  return ShaderStatus::Ok;
}

ShaderStatus VmwSvgaShaders::send_dx_locked(uint32_t cid, ConstByteView commands) {
  if (dx_ == nullptr || commands.empty() || !dx_->submit_dx(cid, commands)) [[unlikely]] return ShaderStatus::SinkFailed;
  return ShaderStatus::Ok;
}

ShaderStatus VmwSvgaShaders::create_host(VmwSvgaContext* context, uint32_t type, ArrayView<const uint32_t> tokens, VmwSvgaShader** out) {
  *out = nullptr;
  kernel::ScopedMutex guard(mutex_);
  if (!started_ || host_ids_[0].limit() == 0) [[unlikely]] return ShaderStatus::NotStarted;
  if (!contexts_.live(context) || context->kind != ContextKind::Legacy) [[unlikely]] return ShaderStatus::NotLive;
  Sm23ShaderInfo info;
  const ShaderStatus checked = check_sm23_shader(tokens, type, &info);
  if (checked != ShaderStatus::Ok) [[unlikely]] return checked;
  VmwSvgaIdPool<reg::kMaxShaderids>& ids = host_ids_[type - def::kShadertypeVs];
  const Optional<uint32_t> shid = ids.allocate();
  if (!shid.has_value()) [[unlikely]] return ShaderStatus::NoId;
  ByteBuffer command(allocator_);
  const uint64_t bytes = 8 + layout::SVGA3dCmdDefineShader::kBytes + tokens.size() * 4;
  VmwSvgaShader* shader = nullptr;
  ShaderStatus status = ShaderStatus::NoMemory;
  if (command.append_unwritten(bytes) && (shader = shaders_.emplace()) != nullptr) {
    VmwSvgaCommandWriter writer(command.writable_view());
    status = write_host_shader_define(writer, context->cid, shid.value(), type, tokens) ? send_locked(writer.written()) : ShaderStatus::SinkFailed;
  }
  if (status != ShaderStatus::Ok) [[unlikely]] {
    if (shader != nullptr) (void)shaders_.erase(shader);
    (void)ids.release(shid.value());
    return status;
  }
  shader->kind = ShaderKind::HostBacked;
  shader->shid = shid.value();
  shader->type = type;
  shader->bytes = shader->code_bytes = static_cast<uint32_t>(tokens.size() * 4);
  shader->context = context;
  *out = shader;
  return ShaderStatus::Ok;
}

ShaderStatus VmwSvgaShaders::create_gb(uint32_t type, ArrayView<const uint32_t> tokens, VmwSvgaShader** out) {
  *out = nullptr;
  kernel::ScopedMutex guard(mutex_);
  if (!started_ || gb_ids_.limit() == 0) [[unlikely]] return ShaderStatus::NotStarted;
  Sm23ShaderInfo info;
  const ShaderStatus checked = check_sm23_shader(tokens, type, &info);
  if (checked != ShaderStatus::Ok) [[unlikely]] return checked;
  const uint32_t bytes = static_cast<uint32_t>(tokens.size() * 4);
  const Optional<uint32_t> shid = gb_ids_.allocate();
  if (!shid.has_value()) [[unlikely]] return ShaderStatus::NoId;
  VmwSvgaShader* shader = shaders_.emplace();
  if (shader == nullptr) [[unlikely]] {
    (void)gb_ids_.release(shid.value());
    return ShaderStatus::NoMemory;
  }
  auto fail = [&](ShaderStatus status) {
    if (shader->mob != nullptr) (void)mobs_->destroy(shader->mob);
    (void)gb_ids_.release(shid.value());
    (void)shaders_.erase(shader);
    return status;
  };
  const MobLifeStatus made = mobs_->create(bytes, &shader->mob);
  if (made != MobLifeStatus::Ok) [[unlikely]] return fail(from_mob(made));
  const ByteView code = shader->mob->view().first(bytes);
  if (!code.copy_from(words_as_bytes(tokens))) [[unlikely]] return fail(ShaderStatus::NoMemory);
  driver::dma_clean(code);
  uint8_t buffer[2 * kCommandBytes];
  VmwSvgaCommandWriter writer(ByteView(buffer, sizeof(buffer)));
  if (!write_define_gb_shader(writer, shid.value(), type, bytes) || !write_bind_gb_shader(writer, shid.value(), shader->mob->id, 0)) [[unlikely]]
    return fail(ShaderStatus::SinkFailed);
  const ShaderStatus sent = send_locked(writer.written());
  if (sent != ShaderStatus::Ok) [[unlikely]] return fail(sent);
  shader->kind = ShaderKind::GuestBacked;
  shader->shid = shid.value();
  shader->type = type;
  shader->bytes = shader->code_bytes = bytes;
  *out = shader;
  return ShaderStatus::Ok;
}

ShaderStatus VmwSvgaShaders::create_dx(VmwSvgaContext* context, ArrayView<const uint32_t> words, const DxSignature& signature, VmwSvgaShader** out) {
  *out = nullptr;
  kernel::ScopedMutex guard(mutex_);
  if (!started_ || model_ == ShaderModel::None) [[unlikely]] return ShaderStatus::NotStarted;
  if (!contexts_.live(context) || context->kind != ContextKind::Dx) [[unlikely]] return ShaderStatus::NotLive;
  Vgpu10ShaderInfo info;
  const ShaderStatus checked = check_vgpu10_shader(words, model_, &info);
  if (checked != ShaderStatus::Ok) [[unlikely]] return checked;
  const uint64_t code_bytes = words.size() * 4, signature_bytes = dx_signature_bytes(signature);
  if (signature_bytes == 0 || signature_bytes > reg::kMaxShaderMemoryBytes - code_bytes) [[unlikely]]
    return signature_bytes == 0 ? ShaderStatus::BadSignature : ShaderStatus::TooLarge;
  const uint32_t bytes = static_cast<uint32_t>(code_bytes + signature_bytes);
  uint32_t shid = 0;
  const ContextStatus id = contexts_.allocate_cotable_id(context, def::kCotableDxshader, &shid);
  if (id != ContextStatus::Ok) [[unlikely]] return from_context(id);
  VmwSvgaShader* shader = shaders_.emplace();
  auto fail = [&](ShaderStatus status) {
    if (shader != nullptr && shader->mob != nullptr) (void)mobs_->destroy(shader->mob);
    if (shader != nullptr) (void)shaders_.erase(shader);
    (void)contexts_.release_cotable_id(context, def::kCotableDxshader, shid);
    return status;
  };
  if (shader == nullptr) [[unlikely]] return fail(ShaderStatus::NoMemory);
  const MobLifeStatus made = mobs_->create(bytes, &shader->mob);
  if (made != MobLifeStatus::Ok) [[unlikely]] return fail(from_mob(made));
  // Code, then the signature (11.4 step 4).
  const ByteView image = shader->mob->view().first(bytes);
  if (!image.first(code_bytes).copy_from(words_as_bytes(words))) [[unlikely]] return fail(ShaderStatus::NoMemory);
  const ShaderStatus signed_ = write_dx_signature(image.subview(code_bytes), signature, info.svga_type);
  if (signed_ != ShaderStatus::Ok) [[unlikely]] return fail(signed_);
  driver::dma_clean(image);
  uint8_t buffer[kCommandBytes];
  VmwSvgaCommandWriter define(ByteView(buffer, sizeof(buffer)));
  if (!write_dx_define_shader(define, shid, info.svga_type, bytes)) [[unlikely]] return fail(ShaderStatus::SinkFailed);
  const ShaderStatus defined = send_dx_locked(context->cid, define.written());
  if (defined != ShaderStatus::Ok) [[unlikely]] return fail(defined);
  VmwSvgaCommandWriter bind(ByteView(buffer, sizeof(buffer)));
  ShaderStatus bound = write_dx_bind_shader(bind, context->cid, shid, shader->mob->id, 0) ? send_locked(bind.written()) : ShaderStatus::SinkFailed;
  if (bound != ShaderStatus::Ok) [[unlikely]] {
    VmwSvgaCommandWriter undo(ByteView(buffer, sizeof(buffer)));
    if (write_dx_destroy_shader(undo, shid)) (void)send_dx_locked(context->cid, undo.written());
    return fail(bound);
  }
  shader->kind = ShaderKind::Dx;
  shader->shid = shid;
  shader->type = info.svga_type;
  shader->bytes = bytes;
  shader->code_bytes = static_cast<uint32_t>(code_bytes);
  shader->context = context;
  *out = shader;
  return ShaderStatus::Ok;
}

ShaderStatus VmwSvgaShaders::select(VmwSvgaContext* context, uint32_t type, const VmwSvgaShader* shader) {
  kernel::ScopedMutex guard(mutex_);
  if (!started_) [[unlikely]] return ShaderStatus::NotStarted;
  if (!contexts_.live(context) || (shader != nullptr && !live_locked(shader))) [[unlikely]] return ShaderStatus::NotLive;
  uint8_t buffer[kCommandBytes];
  VmwSvgaCommandWriter writer(ByteView(buffer, sizeof(buffer)));
  const uint32_t shid = shader != nullptr ? shader->shid : def::kInvalidId;
  if (shader != nullptr && shader->type != type) [[unlikely]] return ShaderStatus::BadCode;
  if (context->kind == ContextKind::Dx) {
    const uint32_t last = model_ == ShaderModel::Sm50 ? def::kShadertypeCs : def::kShadertypeGs;
    if (type < def::kShadertypeVs || type > last) [[unlikely]] return ShaderStatus::Unsupported;
    if (shader != nullptr && (shader->kind != ShaderKind::Dx || shader->context != context)) [[unlikely]] return ShaderStatus::NotLive;
    if (!context->bound) [[unlikely]] return ShaderStatus::NotBound;
    if (!write_dx_set_shader(writer, shid, type)) [[unlikely]] return ShaderStatus::SinkFailed;
    return send_dx_locked(context->cid, writer.written());
  }
  if (type != def::kShadertypeVs && type != def::kShadertypePs) [[unlikely]] return ShaderStatus::Unsupported;
  const ShaderKind wanted = context->kind == ContextKind::Legacy ? ShaderKind::HostBacked : ShaderKind::GuestBacked;
  if (shader != nullptr && (shader->kind != wanted || (wanted == ShaderKind::HostBacked && shader->context != context))) [[unlikely]]
    return ShaderStatus::NotLive;
  if (!write_set_shader(writer, context->cid, type, shid)) [[unlikely]] return ShaderStatus::SinkFailed;
  return send_locked(writer.written());
}

ShaderStatus VmwSvgaShaders::set_constants(VmwSvgaContext* context, uint32_t type, uint32_t const_type, uint32_t first_register,
                                           ArrayView<const uint32_t> values) {
  kernel::ScopedMutex guard(mutex_);
  if (!started_) [[unlikely]] return ShaderStatus::NotStarted;
  if (!contexts_.live(context) || context->kind == ContextKind::Dx) [[unlikely]] return ShaderStatus::NotLive;   // (DX: VmwSvgaDxState::set_constant_buffer)
  if (type != def::kShadertypeVs && type != def::kShadertypePs) [[unlikely]] return ShaderStatus::Unsupported;
  if (values.empty() || values.size() % 4 != 0 || const_type >= def::kConstTypeMax) [[unlikely]] return ShaderStatus::BadCode;
  if (values.size() / 4 > kMaxConstRegisters) [[unlikely]] return ShaderStatus::TooLarge;
  uint8_t buffer[8 + 16 + kMaxConstRegisters * 16];
  VmwSvgaCommandWriter writer(ByteView(buffer, sizeof(buffer)));
  const bool written = context->kind == ContextKind::Legacy
                           ? write_set_shader_const(writer, context->cid, first_register, type, const_type, values)
                           : write_set_gb_shaderconsts_inline(writer, context->cid, first_register, type, const_type, values);
  if (!written) [[unlikely]] return ShaderStatus::SinkFailed;
  return send_locked(writer.written());
}

ShaderStatus VmwSvgaShaders::destroy_locked(VmwSvgaShader* shader) {
  uint8_t buffer[2 * kCommandBytes];
  VmwSvgaCommandWriter writer(ByteView(buffer, sizeof(buffer)));
  switch (shader->kind) {
    case ShaderKind::HostBacked: {
      if (!write_host_shader_destroy(writer, shader->context->cid, shader->shid, shader->type)) [[unlikely]] return ShaderStatus::SinkFailed;
      const ShaderStatus sent = send_locked(writer.written());
      if (sent != ShaderStatus::Ok) [[unlikely]] return sent;
      (void)host_ids_[shader->type - def::kShadertypeVs].release(shader->shid);
      break;
    }
    case ShaderKind::GuestBacked: {
      if (!write_bind_gb_shader(writer, shader->shid, def::kInvalidId, 0) || !write_destroy_gb_shader(writer, shader->shid)) [[unlikely]]
        return ShaderStatus::SinkFailed;
      const ShaderStatus sent = send_locked(writer.written());
      if (sent != ShaderStatus::Ok) [[unlikely]] return sent;
      (void)mobs_->destroy(shader->mob);   // (after the unbind in the stream)
      (void)gb_ids_.release(shader->shid);
      break;
    }
    case ShaderKind::Dx: {
      VmwSvgaContext* context = shader->context;
      if (!context->bound) [[unlikely]] return ShaderStatus::NotBound;
      if (!write_dx_bind_shader(writer, context->cid, shader->shid, def::kInvalidId, 0)) [[unlikely]] return ShaderStatus::SinkFailed;
      ShaderStatus sent = send_locked(writer.written());
      if (sent != ShaderStatus::Ok) [[unlikely]] return sent;
      VmwSvgaCommandWriter destroy(ByteView(buffer, sizeof(buffer)));
      if (!write_dx_destroy_shader(destroy, shader->shid)) [[unlikely]] return ShaderStatus::SinkFailed;
      sent = send_dx_locked(context->cid, destroy.written());
      if (sent != ShaderStatus::Ok) [[unlikely]] return sent;
      (void)mobs_->destroy(shader->mob);
      (void)contexts_.release_cotable_id(context, def::kCotableDxshader, shader->shid);
      break;
    }
  }
  (void)shaders_.erase(shader);
  return ShaderStatus::Ok;
}

ShaderStatus VmwSvgaShaders::destroy(VmwSvgaShader* shader) {
  kernel::ScopedMutex guard(mutex_);
  if (!live_locked(shader)) [[unlikely]] return ShaderStatus::NotLive;
  return destroy_locked(shader);
}

bool VmwSvgaShaders::destroy_all() {
  kernel::ScopedMutex guard(mutex_);
  bool clean = true;
  while (shaders_.count() != 0) {
    VmwSvgaShader* first = nullptr;
    for (VmwSvgaShader& s : shaders_) {
      first = &s;
      break;
    }
    if (destroy_locked(first) != ShaderStatus::Ok) [[unlikely]] {
      clean = false;   // (forgotten: the MOBs go with the MOB take-down)
      (void)shaders_.erase(first);
    }
  }
  return clean;
}

ShaderStatus VmwSvgaShaders::destroy_all_of(VmwSvgaContext* context) {
  kernel::ScopedMutex guard(mutex_);
  for (;;) {
    VmwSvgaShader* found = nullptr;
    for (VmwSvgaShader& s : shaders_)
      if (s.context == context) {
        found = &s;
        break;
      }
    if (found == nullptr) return ShaderStatus::Ok;
    const ShaderStatus status = destroy_locked(found);
    if (status != ShaderStatus::Ok) [[unlikely]] return status;
  }
}

}  // namespace hardware::vmw_svga
