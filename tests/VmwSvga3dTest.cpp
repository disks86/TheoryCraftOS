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

// 3D contexts, COTables, shaders and queries (Svga.md 10.5, 11.2 - 11.4) against the device model: the encodings; legacy, guest-backed and DX
// contexts (define, backing, bind, readback and unbind in the order of 10.5 step 4, rebind with validContents, destroy); COTable sizes and growth
// (readback, copy, DX_GROW_COTABLE or DX_SET_COTABLE, the old contents kept); the SM 2/3 and VGPU10 checks with truncation and bit-flip cases; the
// signature blob; host-backed, guest-backed and DX shaders; pre-DX and DX queries and their result layouts; failures undone; several threads.
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <thread>
#include <vector>
#include "FakeVmwSvgaRig.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaContexts.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaQueries.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaShaders.hpp"

using namespace hardware::vmw_svga;
using namespace vmwsvgatest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

DeviceConfig sm5_config(bool grow = true) {
  DeviceConfig c = svga3_gb_config();
  c.capabilities2 = (grow ? reg::kCap2GrowOtable : 0) | reg::kCap2Dx2 | reg::kCap2Dx3;
  c.devcaps[reg::kDevcapSm41] = 1;
  c.devcaps[reg::kDevcapSm5] = 1;
  return c;
}

struct Rig3d : CbRig {
  explicit Rig3d(const DeviceConfig& c = svga3_gb_config(), uint64_t arena_bytes = 64ull << 20)
      : CbRig(c, arena_bytes), mobs(arena, cbs, fences), dx(cbs), contexts(arena, cbs, fences, &mobs, &dx), shaders(arena, cbs, &dx, &mobs, contexts),
        queries(arena, cbs, &dx, fences, &mobs, contexts) {}
  ~Rig3d() {
    queries.forget_all();
    shaders.forget_all();
    contexts.forget_all();
    mobs.release_all();
  }
  bool up() {
    return bring_up() && mobs.start(info) == MobLifeStatus::Ok && mobs.setup_otables() == MobLifeStatus::Ok &&
           contexts.start(info, true, true) == ContextStatus::Ok && shaders.start(info) == ShaderStatus::Ok && queries.start(info) == QueryStatus::Ok;
  }
  VmwSvgaMobs mobs;
  VmwSvgaCbDxSink dx;
  VmwSvgaContexts contexts;
  VmwSvgaShaders shaders;
  VmwSvgaQueries queries;
};

std::vector<uint32_t> words_of(const VmwSvgaCommandWriter& w) {
  std::vector<uint32_t> out(w.size() / 4);
  memcpy(out.data(), w.written().data(), w.size());
  return out;
}

// The executed 3D commands from index `from` on, as {id, body...} without the size word.
std::vector<std::vector<uint32_t>> executed_since(const FakeVmwSvgaDevice& d, size_t from) {
  std::vector<std::vector<uint32_t>> out;
  for (size_t i = from; i < d.executed.size(); ++i) {
    const auto& e = d.executed[i];
    if (e.id < cmd::k3dFirst || e.id == cmd::k3dDefineGbMob64 || e.id == cmd::k3dDestroyGbMob) continue;
    std::vector<uint32_t> v{e.id};
    v.insert(v.end(), e.words.begin() + 2, e.words.end());
    out.push_back(v);
  }
  return out;
}

bool no_errors(const FakeVmwSvgaDevice& d) {
  for (const auto& e : d.object_errors) printf("  model: %s\n", e.c_str());
  return d.object_errors.empty();
}

// A vs_3_0 stream: dcl, mov, a comment holding an END-looking word, END.
const uint32_t kVs30[] = {0xFFFE0300, 0x0200001F, 0x80000000, 0x900F0000, 0x02000001, 0xC00F0000, 0x90E40000,
                          0x0002FFFE, 0x0000FFFF, 0x12345678, 0x0000FFFF};
const uint32_t kPs20[] = {0xFFFF0200, 0x02000001, 0x800F0800, 0xA0E40000, 0x0000FFFF};
// A VGPU10 vertex shader 4.0 of four words (program token, length, two instruction words).
const uint32_t kVgpuVs40[] = {(1u << 16) | (4u << 4), 4, 0x0100003E, 0};

void test_sizes_and_encodings() {
  CHECK(cotable_initial_bytes(def::kCotableRtview) == 4096 && cotable_initial_bytes(def::kCotableElementlayout) == 8192);
  CHECK(cotable_initial_bytes(def::kCotableBlendstate) == 8192 && cotable_initial_bytes(def::kCotableStreamoutput) == 4096);
  CHECK(cotable_initial_bytes(def::kCotableDxquery) == 4096 && cotable_initial_bytes(def::kCotableUaview) == 4096 && cotable_initial_bytes(12) == 0);
  CHECK(kCotableUnbindOrder[3] == def::kCotableDxshader && kCotableUnbindOrder[11] == def::kCotableUaview);
  CHECK(dx_query_result_bytes(def::kQuerytypePipelinestats) == 88 && dx_query_slot_bytes(def::kQuerytypePipelinestats) == 96);
  CHECK(dx_query_slot_bytes(def::kQuerytypeOcclusion) == 8 && dx_query_slot_bytes(def::kQuerytypeTimestampdisjoint) == 16 &&
        dx_query_slot_bytes(16) == 0);
  uint8_t buffer[512];
  {
    VmwSvgaCommandWriter w(ByteView(buffer, sizeof(buffer)));
    CHECK(write_context_define(w, ContextKind::Legacy, 3) && write_context_define(w, ContextKind::GuestBacked, 4) &&
          write_context_define(w, ContextKind::Dx, 5) && write_bind_context(w, ContextKind::Dx, 5, 9, true) &&
          write_readback_context(w, ContextKind::GuestBacked, 4) && write_context_destroy(w, ContextKind::Dx, 5));
    const auto x = words_of(w);
    CHECK(x.size() == 3 * 3 + 5 + 3 + 3);
    CHECK(x[0] == cmd::k3dContextDefine && x[1] == 4 && x[2] == 3 && x[3] == cmd::k3dDefineGbContext && x[6] == cmd::k3dDxDefineContext);
    CHECK(x[9] == cmd::k3dDxBindContext && x[10] == 12 && x[11] == 5 && x[12] == 9 && x[13] == 1);
    CHECK(x[14] == cmd::k3dReadbackGbContext && x[17] == cmd::k3dDxDestroyContext);
    CHECK(!write_bind_context(w, ContextKind::Legacy, 1, 2, false) && !write_readback_context(w, ContextKind::Legacy, 1));
  }
  {
    VmwSvgaCommandWriter w(ByteView(buffer, sizeof(buffer)));
    CHECK(write_dx_set_cotable(w, 1, 7, def::kCotableSampler, 4096) && write_dx_readback_cotable(w, 1, def::kCotableSampler) &&
          write_dx_grow_cotable(w, 1, 8, def::kCotableSampler, 4096));
    const auto x = words_of(w);
    CHECK(x[0] == cmd::k3dDxSetCotable && x[1] == 16 && x[2] == 1 && x[3] == 7 && x[4] == def::kCotableSampler && x[5] == 4096);
    CHECK(x[6] == cmd::k3dDxReadbackCotable && x[7] == 8 && x[9] == def::kCotableSampler);
    CHECK(x[10] == cmd::k3dDxGrowCotable && x[12] == 1 && x[13] == 8 && x[14] == def::kCotableSampler && x[15] == 4096);
    CHECK(!write_dx_set_cotable(w, 1, 7, 12, 0) && !write_dx_grow_cotable(w, 1, def::kInvalidId, 0, 0));
  }
  {
    VmwSvgaCommandWriter w(ByteView(buffer, sizeof(buffer)));
    const uint32_t values[8] = {1, 2, 3, 4, 5, 6, 7, 8};
    CHECK(write_set_shader_const(w, 2, 10, def::kShadertypeVs, def::kConstTypeFloat, ArrayView<const uint32_t>(values, 8)));
    CHECK(write_set_gb_shaderconsts_inline(w, 2, 10, def::kShadertypePs, def::kConstTypeInt, ArrayView<const uint32_t>(values, 4)));
    CHECK(write_dx_bind_shader(w, 3, 4, 5, 6) && write_dx_define_shader(w, 4, def::kShadertypeGs, 100) && write_dx_set_shader(w, 4, 3));
    const auto x = words_of(w);
    CHECK(x[0] == cmd::k3dSetShaderConst && x[1] == 48 && x[2] == 2 && x[3] == 10 && x[4] == 1 && x[5] == 0 && x[6] == 1 && x[13] == 8);
    CHECK(x[14] == cmd::k3dSetGbShaderconstsInline && x[15] == 32 && x[17] == 10 && x[18] == 2 && x[19] == 1 && x[20] == 1);
    CHECK(x[24] == cmd::k3dDxBindShader && x[26] == 3 && x[27] == 4 && x[28] == 5 && x[29] == 6);
    CHECK(x[30] == cmd::k3dDxDefineShader && x[32] == 4 && x[33] == 3 && x[34] == 100 && x[35] == cmd::k3dDxSetShader && x[37] == 4 && x[38] == 3);
    CHECK(!write_set_shader_const(w, 0, 0, 1, 3, ArrayView<const uint32_t>(values, 4)) &&
          !write_set_shader_const(w, 0, 0, 1, 0, ArrayView<const uint32_t>(values, 3)));
  }
  {
    VmwSvgaCommandWriter w(ByteView(buffer, sizeof(buffer)));
    CHECK(write_begin_query(w, true, 1, 0) && write_end_query(w, true, 1, 0, 7, 16) && write_wait_for_query(w, false, 1, 0, 0xFFFFFFFEu, 32));
    CHECK(write_dx_define_query(w, 2, 3, 1) && write_dx_bind_query(w, 2, 9) && write_dx_set_query_offset(w, 2, 8) &&
          write_dx_query_command(w, cmd::k3dDxReadbackQuery, 2) && !write_dx_query_command(w, cmd::k3dDxBindQuery, 2));
    const auto x = words_of(w);
    CHECK(x[0] == cmd::k3dBeginGbQuery && x[4] == cmd::k3dEndGbQuery && x[8] == 7 && x[9] == 16 && x[10] == cmd::k3dWaitForQuery && x[14] == 0xFFFFFFFEu);
    CHECK(x[16] == cmd::k3dDxDefineQuery && x[18] == 2 && x[19] == 3 && x[20] == 1 && x[21] == cmd::k3dDxBindQuery && x[25] == cmd::k3dDxSetQueryOffset);
    CHECK(x[29] == cmd::k3dDxReadbackQuery && x[31] == 2);
  }
}

void test_sm23_check() {
  Sm23ShaderInfo info;
  CHECK(check_sm23_shader(ArrayView<const uint32_t>(kVs30, 11), def::kShadertypeVs, &info) == ShaderStatus::Ok && info.major == 3 &&
        info.tokens == 11);
  CHECK(check_sm23_shader(ArrayView<const uint32_t>(kPs20, 5), def::kShadertypePs, &info) == ShaderStatus::Ok && info.major == 2);
  // The other type's version token, an unknown type.
  CHECK(check_sm23_shader(ArrayView<const uint32_t>(kVs30, 11), def::kShadertypePs, &info) == ShaderStatus::BadCode);
  CHECK(check_sm23_shader(ArrayView<const uint32_t>(kVs30, 11), def::kShadertypeGs, &info) == ShaderStatus::Unsupported);
  // Every truncation fails (the END inside the comment is not the end).
  for (uint32_t n = 0; n < 11; ++n) CHECK(check_sm23_shader(ArrayView<const uint32_t>(kVs30, n), def::kShadertypeVs, &info) != ShaderStatus::Ok);
  // Words after END.
  uint32_t longer[12];
  memcpy(longer, kVs30, sizeof(kVs30));
  longer[11] = 0;
  CHECK(check_sm23_shader(ArrayView<const uint32_t>(longer, 12), def::kShadertypeVs, &info) == ShaderStatus::BadCode);
  // An instruction whose length runs past the stream, an unknown opcode.
  uint32_t bad[5] = {0xFFFF0200, 0x0F000001, 0, 0, 0x0000FFFF};
  CHECK(check_sm23_shader(ArrayView<const uint32_t>(bad, 5), def::kShadertypePs, &info) == ShaderStatus::BadCode);
  bad[1] = 0x00000070;
  CHECK(check_sm23_shader(ArrayView<const uint32_t>(bad, 5), def::kShadertypePs, &info) == ShaderStatus::BadCode);
  // Versions: ps_1_4 yes, vs_1_4 no, 4.0 no.
  const uint32_t ps14[] = {0xFFFF0104, 0x00000001, 0x0000FFFF};
  CHECK(check_sm23_shader(ArrayView<const uint32_t>(ps14, 3), def::kShadertypePs, &info) == ShaderStatus::Ok);
  const uint32_t vs14[] = {0xFFFE0104, 0x0000FFFF};
  CHECK(check_sm23_shader(ArrayView<const uint32_t>(vs14, 2), def::kShadertypeVs, &info) == ShaderStatus::Unsupported);
  const uint32_t vs40[] = {0xFFFE0400, 0x0000FFFF};
  CHECK(check_sm23_shader(ArrayView<const uint32_t>(vs40, 2), def::kShadertypeVs, &info) == ShaderStatus::Unsupported);
  // Bit flips: whatever the verdict, an accepted stream still ends with END and nothing is read outside it (ASan).
  for (uint32_t word = 0; word < 11; ++word)
    for (uint32_t bit = 0; bit < 32; ++bit) {
      uint32_t flipped[11];
      memcpy(flipped, kVs30, sizeof(kVs30));
      flipped[word] ^= 1u << bit;
      if (check_sm23_shader(ArrayView<const uint32_t>(flipped, 11), def::kShadertypeVs, &info) == ShaderStatus::Ok)
        CHECK(flipped[10] == 0x0000FFFF && info.tokens == 11);
    }
}

void test_vgpu10_check() {
  Vgpu10ShaderInfo info;
  CHECK(check_vgpu10_shader(ArrayView<const uint32_t>(kVgpuVs40, 4), ShaderModel::Sm40, &info) == ShaderStatus::Ok && info.svga_type == 1);
  CHECK(check_vgpu10_shader(ArrayView<const uint32_t>(kVgpuVs40, 4), ShaderModel::None, &info) == ShaderStatus::Unsupported);
  uint32_t w[4] = {(0u << 16) | (4u << 4) | 1, 4, 0, 0};   // ps_4_1
  CHECK(check_vgpu10_shader(ArrayView<const uint32_t>(w, 4), ShaderModel::Sm40, &info) == ShaderStatus::Unsupported);
  CHECK(check_vgpu10_shader(ArrayView<const uint32_t>(w, 4), ShaderModel::Sm41, &info) == ShaderStatus::Ok && info.svga_type == 2);
  w[0] = (3u << 16) | (5u << 4);   // hs_5_0
  CHECK(check_vgpu10_shader(ArrayView<const uint32_t>(w, 4), ShaderModel::Sm41, &info) == ShaderStatus::Unsupported);
  CHECK(check_vgpu10_shader(ArrayView<const uint32_t>(w, 4), ShaderModel::Sm50, &info) == ShaderStatus::Ok && info.svga_type == def::kShadertypeHs);
  w[0] = (3u << 16) | (4u << 4);   // hs_4_0 does not exist
  CHECK(check_vgpu10_shader(ArrayView<const uint32_t>(w, 4), ShaderModel::Sm50, &info) == ShaderStatus::Unsupported);
  w[0] = (6u << 16) | (5u << 4);   // program type 6
  CHECK(check_vgpu10_shader(ArrayView<const uint32_t>(w, 4), ShaderModel::Sm50, &info) == ShaderStatus::BadCode);
  w[0] = (1u << 16) | (4u << 4) | 0x100;   // reserved bits
  CHECK(check_vgpu10_shader(ArrayView<const uint32_t>(w, 4), ShaderModel::Sm50, &info) == ShaderStatus::BadCode);
  w[0] = kVgpuVs40[0];
  w[1] = 5;   // length mismatch
  CHECK(check_vgpu10_shader(ArrayView<const uint32_t>(w, 4), ShaderModel::Sm50, &info) == ShaderStatus::BadCode);
  for (uint32_t n = 0; n < 4; ++n) CHECK(check_vgpu10_shader(ArrayView<const uint32_t>(kVgpuVs40, n), ShaderModel::Sm50, &info) != ShaderStatus::Ok);
  for (uint32_t word = 0; word < 2; ++word)
    for (uint32_t bit = 0; bit < 32; ++bit) {
      uint32_t flipped[4];
      memcpy(flipped, kVgpuVs40, sizeof(kVgpuVs40));
      flipped[word] ^= 1u << bit;
      if (check_vgpu10_shader(ArrayView<const uint32_t>(flipped, 4), ShaderModel::Sm50, &info) == ShaderStatus::Ok) CHECK(flipped[1] == 4);
    }
}

void test_signature() {
  const DxSignatureEntry in[2] = {{0, def::kSvgadxSignatureSemanticNameUndefined, 0xF, 3, 0}, {1, def::kSvgadxSignatureSemanticNameVertexId, 1, 1, 0}};
  const DxSignatureEntry outs[1] = {{0, def::kSvgadxSignatureSemanticNamePosition, 0xF, 3, 0}};
  DxSignature s{ArrayView<const DxSignatureEntry>(in, 2), ArrayView<const DxSignatureEntry>(outs, 1), {}};
  CHECK(dx_signature_bytes(s) == 16 + 3 * 20);
  uint8_t blob[76];
  CHECK(write_dx_signature(ByteView(blob, 76), s, def::kShadertypeVs) == ShaderStatus::Ok);
  uint32_t w[19];
  memcpy(w, blob, 76);
  CHECK(w[0] == 0x08A92D12 && w[1] == 2 && w[2] == 1 && w[3] == 0);
  CHECK(w[4] == 0 && w[5] == 0 && w[6] == 0xF && w[7] == 3 && w[9] == 1 && w[10] == def::kSvgadxSignatureSemanticNameVertexId && w[12] == 1);
  CHECK(w[14] == 0 && w[15] == def::kSvgadxSignatureSemanticNamePosition);
  CHECK(write_dx_signature(ByteView(blob, 75), s, def::kShadertypeVs) == ShaderStatus::BadSignature);
  // Patch constants only on hull and domain shaders.
  DxSignature p{{}, {}, ArrayView<const DxSignatureEntry>(outs, 1)};
  CHECK(write_dx_signature(ByteView(blob, 36), p, def::kShadertypeVs) == ShaderStatus::BadSignature);
  CHECK(write_dx_signature(ByteView(blob, 36), p, def::kShadertypeHs) == ShaderStatus::Ok);
  // Entries out of range.
  for (int k = 0; k < 4; ++k) {
    DxSignatureEntry e = outs[0];
    if (k == 0) e.semantic_name = def::kSvgadxSignatureSemanticNameMax;
    if (k == 1) e.mask = 0x10;
    if (k == 2) e.component_type = 4;
    if (k == 3) e.min_precision = 1;
    DxSignature b{{}, ArrayView<const DxSignatureEntry>(&e, 1), {}};
    CHECK(write_dx_signature(ByteView(blob, 36), b, def::kShadertypeVs) == ShaderStatus::BadSignature);
  }
}

void test_legacy_and_gb_contexts() {
  Rig3d rig;
  CHECK(rig.up());
  CHECK(rig.contexts.has(ContextKind::Legacy) && rig.contexts.has(ContextKind::GuestBacked) && rig.contexts.has(ContextKind::Dx));
  VmwSvgaContext* legacy = nullptr;
  CHECK(rig.contexts.create(ContextKind::Legacy, &legacy) == ContextStatus::Ok && legacy->backing == nullptr);
  CHECK(rig.cbs.drain());   // (completions are scanned by the interrupt thread: buffers may still be pending)
  CHECK(rig.device.legacy_contexts.count(legacy->cid));
  CHECK(rig.contexts.unbind(legacy, true) == ContextStatus::NotBound);
  const uint32_t mobs_before = rig.mobs.live();
  VmwSvgaContext* gb = nullptr;
  CHECK(rig.contexts.create(ContextKind::GuestBacked, &gb) == ContextStatus::Ok && gb->bound && !gb->valid_contents);
  CHECK(rig.mobs.live() == mobs_before + 1 && gb->backing->size_bytes() == kGbContextBytes);
  CHECK(rig.cbs.drain());
  CHECK(rig.device.gb_contexts[gb->cid].mob == gb->backing->id && !rig.device.gb_contexts[gb->cid].last_valid_contents);
  // Evict keeping the state: READBACK, BIND INVALID, waited; rebind says validContents 1.
  CHECK(rig.cbs.drain());
  size_t mark = rig.device.executed.size();
  CHECK(rig.contexts.unbind(gb, true) == ContextStatus::Ok && !gb->bound && gb->valid_contents);
  CHECK(rig.cbs.drain());
  auto x = executed_since(rig.device, mark);
  CHECK(x.size() == 2 && x[0][0] == cmd::k3dReadbackGbContext && x[1][0] == cmd::k3dBindGbContext && x[1][2] == def::kInvalidId);
  CHECK(rig.cbs.drain());
  CHECK(rig.device.gb_contexts[gb->cid].readbacks == 1 && rig.device.gb_contexts[gb->cid].mob == def::kInvalidId);
  CHECK(rig.contexts.unbind(gb, true) == ContextStatus::NotBound);
  CHECK(rig.cbs.drain());
  CHECK(rig.contexts.rebind(gb) == ContextStatus::Ok && gb->bound);
  CHECK(rig.cbs.drain());
  CHECK(rig.device.gb_contexts[gb->cid].last_valid_contents);
  // Evict dropping the state: no readback, and the next bind says 0.
  CHECK(rig.cbs.drain());
  mark = rig.device.executed.size();
  CHECK(rig.contexts.unbind(gb, false) == ContextStatus::Ok && !gb->valid_contents);
  CHECK(rig.cbs.drain());
  x = executed_since(rig.device, mark);
  CHECK(x.size() == 1 && x[0][0] == cmd::k3dBindGbContext);
  CHECK(rig.cbs.drain());
  CHECK(rig.contexts.rebind(gb) == ContextStatus::Ok);
  CHECK(rig.cbs.drain());
  CHECK(!rig.device.gb_contexts[gb->cid].last_valid_contents);
  // Destroy: unbind, destroy, the MOB after.
  CHECK(rig.cbs.drain());
  CHECK(rig.contexts.destroy(gb) == ContextStatus::Ok);
  CHECK(rig.cbs.drain());
  CHECK(rig.device.gb_contexts.empty());
  CHECK(rig.contexts.destroy(gb) == ContextStatus::NotLive);
  CHECK(rig.cbs.drain());
  CHECK(rig.contexts.destroy(legacy) == ContextStatus::Ok);
  CHECK(rig.cbs.drain());
  CHECK(rig.device.legacy_contexts.empty());
  CHECK(rig.mobs.live() == mobs_before);
  // Ids: 256 in all, one namespace for every kind.
  std::vector<VmwSvgaContext*> all;
  for (uint32_t i = 0; i < 256; ++i) {
    VmwSvgaContext* c = nullptr;
    CHECK(rig.contexts.create(ContextKind::Legacy, &c) == ContextStatus::Ok);
    all.push_back(c);
  }
  VmwSvgaContext* extra = nullptr;
  CHECK(rig.contexts.create(ContextKind::Legacy, &extra) == ContextStatus::NoId && extra == nullptr);
  for (VmwSvgaContext* c : all) CHECK(rig.contexts.destroy(c) == ContextStatus::Ok);
  CHECK(rig.cbs.drain());
  CHECK(rig.contexts.count() == 0);
  CHECK(rig.cbs.drain());
  CHECK(no_errors(rig.device));
}

void test_dx_context(const DeviceConfig& config, uint32_t tables) {
  Rig3d rig(config);
  CHECK(rig.up());
  CHECK(rig.cbs.drain());
  size_t mark = rig.device.executed.size();
  VmwSvgaContext* c = nullptr;
  CHECK(rig.contexts.create(ContextKind::Dx, &c) == ContextStatus::Ok && c->cotable_count == tables && c->bound);
  CHECK(rig.cbs.drain());
  auto x = executed_since(rig.device, mark);
  CHECK(x.size() == 2 + tables && x[0][0] == cmd::k3dDxDefineContext && x[1][0] == cmd::k3dDxBindContext && x[1][3] == 0);
  for (uint32_t t = 0; t < tables; ++t) {
    CHECK(x[2 + t][0] == cmd::k3dDxSetCotable && x[2 + t][3] == t && x[2 + t][4] == 0 && x[2 + t][2] == c->cotables[t].mob->id);
    CHECK(rig.cbs.drain());
    CHECK(rig.device.dx_contexts[c->cid].cotables[t].mob == c->cotables[t].mob->id);
  }
  CHECK(rig.cbs.drain());
  CHECK(rig.device.dx_contexts[c->cid].cotables[def::kCotableElementlayout].mob != def::kInvalidId);
  CHECK(c->cotables[def::kCotableElementlayout].bytes == 8192 && c->cotables[def::kCotableElementlayout].entries() == 8);
  // Unbind with readback: the tables in 10.5's order, then the context.
  CHECK(rig.cbs.drain());
  mark = rig.device.executed.size();
  CHECK(rig.contexts.unbind(c, true) == ContextStatus::Ok && c->valid_contents);
  CHECK(rig.cbs.drain());
  x = executed_since(rig.device, mark);
  CHECK(x.size() == 2 * tables + 2);
  uint32_t k = 0;
  for (uint32_t type : kCotableUnbindOrder) {
    if (type >= tables) continue;
    CHECK(x[k][0] == cmd::k3dDxReadbackCotable && x[k][2] == type);
    CHECK(x[k + 1][0] == cmd::k3dDxSetCotable && x[k + 1][3] == type && x[k + 1][2] == def::kInvalidId);
    k += 2;
  }
  CHECK(x[k][0] == cmd::k3dDxReadbackContext && x[k + 1][0] == cmd::k3dDxBindContext && x[k + 1][2] == def::kInvalidId);
  // Rebind: the context with validContents 1, every table with its read-back size.
  CHECK(rig.cbs.drain());
  mark = rig.device.executed.size();
  CHECK(rig.contexts.rebind(c) == ContextStatus::Ok);
  CHECK(rig.cbs.drain());
  x = executed_since(rig.device, mark);
  CHECK(x.size() == 1 + tables && x[0][3] == 1);
  for (uint32_t t = 0; t < tables; ++t) CHECK(x[1 + t][4] == c->cotables[t].bytes);
  CHECK(rig.cbs.drain());
  CHECK(rig.device.dx_contexts[c->cid].last_valid_contents);
  // UAVIEW only with SM 5.
  CHECK(rig.contexts.ensure_cotable(c, def::kCotableUaview, 0) == (tables == 12 ? ContextStatus::Ok : ContextStatus::Unsupported));
  CHECK(rig.contexts.ensure_cotable(c, def::kCotableRtview, def::kCotableMaxIds) == ContextStatus::TooLarge);
  CHECK(rig.cbs.drain());
  CHECK(rig.contexts.destroy(c) == ContextStatus::Ok);
  CHECK(rig.cbs.drain());
  CHECK(rig.device.dx_contexts.empty() && no_errors(rig.device));
}

void test_cotable_growth(bool grow) {
  Rig3d rig(sm5_config(grow));
  CHECK(rig.up());
  VmwSvgaContext* c = nullptr;
  CHECK(rig.contexts.create(ContextKind::Dx, &c) == ContextStatus::Ok);
  const uint32_t first_mob = c->cotables[def::kCotableDxshader].mob->id;
  // 128 shaders fill the first page of the DXSHADER table (32-byte entries); the 129th grows it.
  std::vector<VmwSvgaShader*> shaders;
  const DxSignatureEntry outs[1] = {{0, def::kSvgadxSignatureSemanticNamePosition, 0xF, 3, 0}};
  const DxSignature sig{{}, ArrayView<const DxSignatureEntry>(outs, 1), {}};
  for (uint32_t i = 0; i < 128; ++i) {
    VmwSvgaShader* s = nullptr;
    CHECK(rig.shaders.create_dx(c, ArrayView<const uint32_t>(kVgpuVs40, 4), sig, &s) == ShaderStatus::Ok && s->shid == i);
    shaders.push_back(s);
  }
  CHECK(c->cotables[def::kCotableDxshader].bytes == 4096 && c->cotables[def::kCotableDxshader].mob->id == first_mob);
  CHECK(rig.cbs.drain());
  const size_t mark = rig.device.executed.size();
  VmwSvgaShader* s = nullptr;
  CHECK(rig.shaders.create_dx(c, ArrayView<const uint32_t>(kVgpuVs40, 4), sig, &s) == ShaderStatus::Ok && s->shid == 128);
  shaders.push_back(s);
  CHECK(rig.cbs.drain());
  const auto x = executed_since(rig.device, mark);
  CHECK(x.size() >= 2 && x[0][0] == cmd::k3dDxReadbackCotable && x[0][2] == def::kCotableDxshader);
  CHECK(x[1][0] == (grow ? cmd::k3dDxGrowCotable : cmd::k3dDxSetCotable) && x[1][3] == def::kCotableDxshader && x[1][4] == 4096);
  CHECK(c->cotables[def::kCotableDxshader].bytes == 8192 && c->cotables[def::kCotableDxshader].valid_bytes == 4096);
  CHECK(rig.cbs.drain());
  CHECK(rig.device.dx_contexts[c->cid].cotables[def::kCotableDxshader].mob == c->cotables[def::kCotableDxshader].mob->id);
  CHECK(rig.cbs.drain());
  CHECK(rig.device.dx_contexts[c->cid].cotables[def::kCotableDxshader].entries.size() == 129);
  // A large jump doubles until the id fits.
  CHECK(rig.contexts.ensure_cotable(c, def::kCotableDxshader, 1000) == ContextStatus::Ok && c->cotables[def::kCotableDxshader].bytes == 32768);
  for (VmwSvgaShader* sh : shaders) CHECK(rig.shaders.destroy(sh) == ShaderStatus::Ok);
  CHECK(rig.cbs.drain());
  CHECK(rig.device.dx_shaders.empty() && rig.device.dx_contexts[c->cid].cotables[def::kCotableDxshader].entries.empty());
  CHECK(rig.cbs.drain());
  CHECK(rig.contexts.destroy(c) == ContextStatus::Ok);
  CHECK(rig.cbs.drain());
  CHECK(no_errors(rig.device));
}

void test_gb_and_host_shaders() {
  Rig3d rig;
  CHECK(rig.up());
  VmwSvgaContext* gb = nullptr;
  VmwSvgaContext* legacy = nullptr;
  CHECK(rig.contexts.create(ContextKind::GuestBacked, &gb) == ContextStatus::Ok && rig.contexts.create(ContextKind::Legacy, &legacy) == ContextStatus::Ok);
  VmwSvgaShader* vs = nullptr;
  CHECK(rig.shaders.create_gb(def::kShadertypeVs, ArrayView<const uint32_t>(kVs30, 11), &vs) == ShaderStatus::Ok && vs->bytes == 44);
  CHECK(rig.cbs.drain());
  CHECK(rig.device.gb_shaders.count(vs->shid) && rig.device.gb_shaders[vs->shid].tokens == std::vector<uint32_t>(kVs30, kVs30 + 11));
  CHECK(rig.cbs.drain());
  CHECK(rig.shaders.select(gb, def::kShadertypeVs, vs) == ShaderStatus::Ok);
  CHECK(rig.cbs.drain());
  CHECK(rig.device.gb_contexts[gb->cid].selected[1] == vs->shid);
  CHECK(rig.shaders.select(gb, def::kShadertypePs, vs) == ShaderStatus::BadCode);
  CHECK(rig.shaders.select(legacy, def::kShadertypeVs, vs) == ShaderStatus::NotLive);   // (a GB shader in a legacy context)
  CHECK(rig.shaders.select(gb, def::kShadertypeVs, nullptr) == ShaderStatus::Ok);
  CHECK(rig.cbs.drain());
  CHECK(rig.device.gb_contexts[gb->cid].selected[1] == def::kInvalidId);
  const uint32_t values[8] = {0x3F800000, 0, 0, 0x3F800000, 1, 2, 3, 4};
  CHECK(rig.shaders.set_constants(gb, def::kShadertypeVs, def::kConstTypeFloat, 31, ArrayView<const uint32_t>(values, 8)) == ShaderStatus::Ok);
  CHECK(rig.cbs.drain());
  CHECK(rig.device.gb_contexts[gb->cid].constants[1u << 16 | 32] == std::vector<uint32_t>({1, 2, 3, 4}));
  CHECK(rig.shaders.set_constants(gb, def::kShadertypeVs, 3, 0, ArrayView<const uint32_t>(values, 4)) == ShaderStatus::BadCode);
  // Host-backed in the legacy context.
  VmwSvgaShader* ps = nullptr;
  CHECK(rig.shaders.create_host(legacy, def::kShadertypePs, ArrayView<const uint32_t>(kPs20, 5), &ps) == ShaderStatus::Ok);
  const uint64_t key = uint64_t{legacy->cid} << 32 | uint64_t{2} << 16 | ps->shid;
  CHECK(rig.cbs.drain());
  CHECK(rig.device.host_shaders.count(key) && rig.device.host_shaders[key].tokens.size() == 5);
  CHECK(rig.cbs.drain());
  CHECK(rig.shaders.select(legacy, def::kShadertypePs, ps) == ShaderStatus::Ok);
  CHECK(rig.cbs.drain());
  CHECK(rig.device.legacy_contexts[legacy->cid].selected[2] == ps->shid);
  CHECK(rig.shaders.create_host(gb, def::kShadertypePs, ArrayView<const uint32_t>(kPs20, 5), &ps) == ShaderStatus::NotLive);
  CHECK(rig.shaders.set_constants(legacy, def::kShadertypePs, def::kConstTypeInt, 0, ArrayView<const uint32_t>(values, 8)) == ShaderStatus::Ok);
  CHECK(rig.cbs.drain());
  CHECK(rig.device.legacy_contexts[legacy->cid].constants[2u << 16 | 1u << 12 | 1] == std::vector<uint32_t>({1, 2, 3, 4}));
  // A malformed stream sends nothing.
  CHECK(rig.cbs.drain());
  const size_t mark = rig.device.executed.size();
  VmwSvgaShader* bad = nullptr;
  CHECK(rig.shaders.create_gb(def::kShadertypeVs, ArrayView<const uint32_t>(kVs30, 10), &bad) == ShaderStatus::BadCode && bad == nullptr);
  CHECK(rig.cbs.drain());
  CHECK(rig.device.executed.size() == mark);
  // Destroy: BIND INVALID before DESTROY (the model refuses a destroy of a bound shader), the MOB after.
  CHECK(rig.cbs.drain());
  CHECK(rig.shaders.destroy(vs) == ShaderStatus::Ok);
  CHECK(rig.cbs.drain());
  CHECK(rig.device.gb_shaders.empty());
  CHECK(rig.cbs.drain());
  CHECK(rig.shaders.destroy_all_of(legacy) == ShaderStatus::Ok);
  CHECK(rig.cbs.drain());
  CHECK(rig.device.host_shaders.empty() && rig.shaders.live() == 0);
  CHECK(rig.cbs.drain());
  CHECK(rig.contexts.destroy(gb) == ContextStatus::Ok && rig.contexts.destroy(legacy) == ContextStatus::Ok);
  CHECK(rig.cbs.drain());
  CHECK(no_errors(rig.device));
}

void test_dx_shaders() {
  Rig3d rig(sm5_config());
  CHECK(rig.up());
  VmwSvgaContext* c = nullptr;
  CHECK(rig.contexts.create(ContextKind::Dx, &c) == ContextStatus::Ok);
  const DxSignatureEntry in[1] = {{0, 0, 0xF, 3, 0}};
  const DxSignatureEntry outs[1] = {{0, def::kSvgadxSignatureSemanticNamePosition, 0xF, 3, 0}};
  const DxSignature sig{ArrayView<const DxSignatureEntry>(in, 1), ArrayView<const DxSignatureEntry>(outs, 1), {}};
  VmwSvgaShader* vs = nullptr;
  CHECK(rig.shaders.create_dx(c, ArrayView<const uint32_t>(kVgpuVs40, 4), sig, &vs) == ShaderStatus::Ok);
  CHECK(vs->bytes == 16 + 16 + 40 && vs->code_bytes == 16 && vs->type == def::kShadertypeVs);
  const uint64_t key = uint64_t{c->cid} << 32 | vs->shid;
  CHECK(rig.cbs.drain());
  CHECK(rig.device.dx_shaders.count(key) && rig.device.dx_shaders[key].mob == vs->mob->id && rig.device.dx_shaders[key].tokens.size() == 4);
  // (The model refuses DX_DEFINE_SHADER, DX_SET_SHADER and the query commands outside a buffer of their DX context: no_errors() below.)
  CHECK(rig.cbs.drain());
  CHECK(rig.shaders.select(c, def::kShadertypeVs, vs) == ShaderStatus::Ok);
  CHECK(rig.cbs.drain());
  CHECK(rig.device.dx_contexts[c->cid].selected[1] == vs->shid);
  CHECK(rig.shaders.select(c, def::kShadertypeCs, nullptr) == ShaderStatus::Ok);
  CHECK(rig.shaders.select(c, 7, nullptr) == ShaderStatus::Unsupported);
  // A bad signature defines nothing and gives the id back.
  DxSignatureEntry wrong = outs[0];
  wrong.component_type = 9;
  const DxSignature bad{{}, ArrayView<const DxSignatureEntry>(&wrong, 1), {}};
  VmwSvgaShader* s = nullptr;
  CHECK(rig.cbs.drain());
  const size_t defined = rig.device.dx_shaders.size();
  CHECK(rig.shaders.create_dx(c, ArrayView<const uint32_t>(kVgpuVs40, 4), bad, &s) == ShaderStatus::BadSignature && s == nullptr);
  CHECK(rig.cbs.drain());
  CHECK(rig.device.dx_shaders.size() == defined);
  CHECK(rig.shaders.create_dx(c, ArrayView<const uint32_t>(kVgpuVs40, 4), sig, &s) == ShaderStatus::Ok && s->shid == 1);
  // An evicted context takes no DX commands.
  CHECK(rig.contexts.unbind(c, true) == ContextStatus::Ok);
  CHECK(rig.shaders.destroy(s) == ShaderStatus::NotBound && rig.shaders.select(c, 1, vs) == ShaderStatus::NotBound);
  CHECK(rig.contexts.rebind(c) == ContextStatus::Ok);
  // The shader survives the eviction: its COTable entries came back (the model compares them).
  CHECK(rig.shaders.select(c, def::kShadertypeVs, vs) == ShaderStatus::Ok);
  CHECK(rig.cbs.drain());
  CHECK(rig.shaders.destroy_all_of(c) == ShaderStatus::Ok);
  CHECK(rig.cbs.drain());
  CHECK(rig.device.dx_shaders.empty() && rig.shaders.live() == 0);
  // Not a DX context.
  VmwSvgaContext* gb = nullptr;
  CHECK(rig.contexts.create(ContextKind::GuestBacked, &gb) == ContextStatus::Ok);
  CHECK(rig.shaders.create_dx(gb, ArrayView<const uint32_t>(kVgpuVs40, 4), sig, &s) == ShaderStatus::NotLive);
  CHECK(rig.cbs.drain());
  CHECK(rig.contexts.destroy(gb) == ContextStatus::Ok && rig.contexts.destroy(c) == ContextStatus::Ok);
  CHECK(rig.cbs.drain());
  CHECK(no_errors(rig.device));
}

void test_pre_dx_queries() {
  Rig3d rig;
  CHECK(rig.up());
  VmwSvgaContext* gb = nullptr;
  CHECK(rig.contexts.create(ContextKind::GuestBacked, &gb) == ContextStatus::Ok);
  VmwSvgaQuery* q = nullptr;
  CHECK(rig.queries.create(gb, def::kQuerytypeTimestamp, 0, &q) == QueryStatus::BadType);
  CHECK(rig.queries.create(gb, def::kQuerytypeOcclusion, 0, &q) == QueryStatus::Ok);
  uint32_t value = 0;
  const ByteView out(reinterpret_cast<uint8_t*>(&value), 4);
  CHECK(rig.queries.result(q, false, out) == QueryStatus::NotActive);
  CHECK(rig.queries.end(q) == QueryStatus::NotActive);
  CHECK(rig.queries.begin(q) == QueryStatus::Ok);
  VmwSvgaQuery* other = nullptr;
  CHECK(rig.queries.create(gb, def::kQuerytypeOcclusion, 0, &other) == QueryStatus::Ok && rig.queries.begin(other) == QueryStatus::Busy);
  CHECK(rig.queries.end(q) == QueryStatus::Ok);
  CHECK(rig.queries.result(q, false, out) == QueryStatus::NotReady);   // END wrote PENDING
  CHECK(rig.queries.result(q, true, out) == QueryStatus::Ok && value == 1234);
  CHECK(rig.queries.result(q, true, ByteView(reinterpret_cast<uint8_t*>(&value), 3)) == QueryStatus::TooSmall);
  rig.device.query_fail = true;
  CHECK(rig.queries.begin(q) == QueryStatus::Ok && rig.queries.end(q) == QueryStatus::Ok && rig.queries.result(q, true, out) == QueryStatus::Failed);
  rig.device.query_fail = false;
  // Destroying an active query ends it first.
  CHECK(rig.queries.begin(other) == QueryStatus::Ok && rig.queries.destroy(other) == QueryStatus::Ok);
  CHECK(rig.cbs.drain());
  CHECK(rig.device.gb_contexts[gb->cid].active_queries.empty());
  // Host-backed: the result in VRAM.
  VmwSvgaContext* legacy = nullptr;
  CHECK(rig.contexts.create(ContextKind::Legacy, &legacy) == ContextStatus::Ok);
  CHECK(rig.cbs.drain());
  QueryLocation where{reg::kGmrFramebuffer, 256, ByteView(rig.device.vram.data() + 256, 12)};
  VmwSvgaQuery* hq = nullptr;
  CHECK(rig.queries.create(gb, def::kQuerytypeOcclusion, 0, &hq) == QueryStatus::Ok && rig.queries.destroy(hq) == QueryStatus::Ok);
  CHECK(rig.queries.create_host(gb, def::kQuerytypeOcclusion, where, &hq) == QueryStatus::NotLive);
  CHECK(rig.queries.create_host(legacy, def::kQuerytypeOcclusion, QueryLocation{reg::kGmrFramebuffer, 0, ByteView()}, &hq) == QueryStatus::TooSmall);
  CHECK(rig.queries.create_host(legacy, def::kQuerytypeOcclusion, where, &hq) == QueryStatus::Ok);
  CHECK(rig.queries.begin(hq) == QueryStatus::Ok && rig.queries.end(hq) == QueryStatus::Ok);
  CHECK(rig.queries.result(hq, false, out) == QueryStatus::NotReady && rig.queries.result(hq, true, out) == QueryStatus::Ok && value == 1234);
  CHECK(rig.queries.destroy_all_of(legacy) == QueryStatus::Ok && rig.queries.destroy_all_of(gb) == QueryStatus::Ok && rig.queries.live() == 0);
  CHECK(rig.cbs.drain());
  CHECK(rig.contexts.destroy(gb) == ContextStatus::Ok && rig.contexts.destroy(legacy) == ContextStatus::Ok);
  CHECK(rig.cbs.drain());
  CHECK(no_errors(rig.device));
}

void test_dx_queries() {
  Rig3d rig;   // SM 4.0
  CHECK(rig.up());
  VmwSvgaContext* c = nullptr;
  CHECK(rig.contexts.create(ContextKind::Dx, &c) == ContextStatus::Ok);
  VmwSvgaQuery* q = nullptr;
  CHECK(rig.queries.create(c, def::kQuerytypeSostatsStream1, 0, &q) == QueryStatus::Unsupported);
  CHECK(rig.queries.create(c, def::kQuerytypeOcclusion, 2, &q) == QueryStatus::BadType);
  CHECK(rig.queries.create(c, 16, 0, &q) == QueryStatus::BadType);
  CHECK(rig.queries.create(c, def::kQuerytypeOcclusion, def::kDxqueryFlagPredicatehint, &q) == QueryStatus::Ok);
  const uint64_t key = uint64_t{c->cid} << 32 | q->query_id;
  CHECK(rig.cbs.drain());
  CHECK(rig.device.dx_queries.count(key) && rig.device.dx_queries[key].mob == q->mob->id && rig.device.dx_queries[key].flags == 1);
  uint8_t out[88] = {};
  CHECK(rig.queries.begin(q) == QueryStatus::Ok && rig.queries.end(q) == QueryStatus::Ok);
  CHECK(rig.queries.result(q, false, ByteView(out, 4)) == QueryStatus::NotReady);
  CHECK(rig.queries.result(q, true, ByteView(out, 4)) == QueryStatus::Ok);
  uint32_t samples;
  memcpy(&samples, out, 4);
  CHECK(samples == 1234);
  // The pipeline statistics structure (88 bytes): the model writes its words.
  VmwSvgaQuery* stats = nullptr;
  CHECK(rig.queries.create(c, def::kQuerytypePipelinestats, 0, &stats) == QueryStatus::Ok);
  CHECK(rig.queries.begin(stats) == QueryStatus::Ok && rig.queries.end(stats) == QueryStatus::Ok);
  CHECK(rig.queries.result(stats, true, ByteView(out, 87)) == QueryStatus::TooSmall);
  CHECK(rig.queries.result(stats, true, ByteView(out, 88)) == QueryStatus::Ok);
  uint64_t first, second;
  memcpy(&first, out, 8);
  memcpy(&second, out + 8, 8);
  CHECK(first == 1234 && second == 12);
  // A timestamp has no begin.
  VmwSvgaQuery* ts = nullptr;
  CHECK(rig.queries.create(c, def::kQuerytypeTimestamp, 0, &ts) == QueryStatus::Ok && rig.queries.begin(ts) == QueryStatus::BadType);
  CHECK(rig.queries.end(ts) == QueryStatus::Ok && rig.queries.result(ts, true, ByteView(out, 8)) == QueryStatus::Ok);
  // 256 queries fill a page of the DXQUERY table (16-byte entries); the next grows it.
  std::vector<VmwSvgaQuery*> many;
  for (uint32_t i = 0; i < 256; ++i) {
    VmwSvgaQuery* m = nullptr;
    CHECK(rig.queries.create(c, def::kQuerytypeOcclusion64, 0, &m) == QueryStatus::Ok);
    many.push_back(m);
  }
  CHECK(rig.cbs.drain());
  CHECK(c->cotables[def::kCotableDxquery].bytes == 8192 && rig.device.dx_contexts[c->cid].cotables[def::kCotableDxquery].entries.size() == 259);
  for (VmwSvgaQuery* m : many) CHECK(rig.queries.destroy(m) == QueryStatus::Ok);
  CHECK(rig.cbs.drain());
  CHECK(rig.queries.destroy_all_of(c) == QueryStatus::Ok);
  CHECK(rig.cbs.drain());
  CHECK(rig.device.dx_queries.empty() && rig.queries.live() == 0);
  CHECK(rig.cbs.drain());
  CHECK(rig.contexts.destroy(c) == ContextStatus::Ok);
  CHECK(rig.cbs.drain());
  CHECK(no_errors(rig.device));
}

void test_failures() {
  // Command submission failing: the context is not left behind.
  {
    Rig3d rig;
    CHECK(rig.up());
    const uint32_t mobs = rig.mobs.live();
    rig.device.submission_error_next = 1;
    VmwSvgaContext* c = nullptr;
    CHECK(rig.contexts.create(ContextKind::GuestBacked, &c) != ContextStatus::Ok && c == nullptr && rig.contexts.count() == 0);
    CHECK(rig.mobs.live() == mobs);
  }
  // Running out of device memory at every step of a DX context: everything done is undone.
  for (uint32_t n = 0; n < 16; ++n) {
    Rig3d rig;
    CHECK(rig.up());
    const uint32_t mobs = rig.mobs.live();
    rig.arena.fail_after(n, true);
    VmwSvgaContext* c = nullptr;
    const ContextStatus status = rig.contexts.create(ContextKind::Dx, &c);
    rig.arena.clear_failures();
    if (status == ContextStatus::Ok) {
      CHECK(rig.contexts.destroy(c) == ContextStatus::Ok);
    } else {
      CHECK(rig.cbs.drain());
      CHECK(c == nullptr && rig.contexts.count() == 0);
      CHECK(rig.cbs.drain());
      CHECK(rig.device.dx_contexts.empty());
    }
    (void)rig.mobs.reclaim();
    CHECK(rig.cbs.drain());
    CHECK(rig.mobs.live() == mobs && no_errors(rig.device));
  }
  // Nothing without 3D, MOBs or DX.
  {
    DeviceConfig config = svga3_gb_config();
    Rig3d rig(config);
    CHECK(rig.bring_up() && rig.mobs.start(rig.info) == MobLifeStatus::Ok && rig.mobs.setup_otables() == MobLifeStatus::Ok);
    CHECK(rig.contexts.start(rig.info, false, true) == ContextStatus::NotStarted);
    CHECK(rig.shaders.start(rig.info) == ShaderStatus::NotStarted && rig.queries.start(rig.info) == QueryStatus::NotStarted);
    VmwSvgaContext* c = nullptr;
    CHECK(rig.contexts.create(ContextKind::Legacy, &c) == ContextStatus::NotStarted);
    CHECK(rig.contexts.start(rig.info, true, false) == ContextStatus::Ok && !rig.contexts.has(ContextKind::Dx));   // (no command buffers)
    CHECK(rig.contexts.create(ContextKind::Dx, &c) == ContextStatus::NotStarted);
  }
}

void test_threads() {
  Rig3d rig;
  CHECK(rig.up());
  std::vector<std::thread> threads;
  std::atomic<int> bad{0};
  for (int t = 0; t < 4; ++t)
    threads.emplace_back([&] {
      for (int i = 0; i < 20; ++i) {
        VmwSvgaContext* c = nullptr;
        VmwSvgaShader* s = nullptr;
        VmwSvgaQuery* q = nullptr;
        if (rig.contexts.create(ContextKind::GuestBacked, &c) != ContextStatus::Ok) ++bad;
        if (rig.shaders.create_gb(def::kShadertypePs, ArrayView<const uint32_t>(kPs20, 5), &s) != ShaderStatus::Ok) ++bad;
        if (c == nullptr || s == nullptr) continue;
        if (rig.shaders.select(c, def::kShadertypePs, s) != ShaderStatus::Ok) ++bad;
        if (rig.queries.create(c, def::kQuerytypeOcclusion, 0, &q) != QueryStatus::Ok) ++bad;
        if (q != nullptr && (rig.queries.begin(q) != QueryStatus::Ok || rig.queries.end(q) != QueryStatus::Ok)) ++bad;
        if (rig.contexts.unbind(c, true) != ContextStatus::Ok || rig.contexts.rebind(c) != ContextStatus::Ok) ++bad;
        if (q != nullptr && rig.queries.destroy(q) != QueryStatus::Ok) ++bad;
        if (rig.shaders.destroy(s) != ShaderStatus::Ok || rig.contexts.destroy(c) != ContextStatus::Ok) ++bad;
      }
    });
  for (auto& t : threads) t.join();
  CHECK(rig.cbs.drain());
  CHECK(bad == 0 && rig.contexts.count() == 0 && rig.shaders.live() == 0 && rig.queries.live() == 0);
  CHECK(rig.cbs.drain());
  CHECK(no_errors(rig.device));
}

}  // namespace

int main() {
  test_sizes_and_encodings();
  test_sm23_check();
  test_vgpu10_check();
  test_signature();
  test_legacy_and_gb_contexts();
  test_dx_context(svga3_gb_config(), 11);
  test_dx_context(sm5_config(), 12);
  test_cotable_growth(true);
  test_cotable_growth(false);
  test_gb_and_host_shaders();
  test_dx_shaders();
  test_pre_dx_queries();
  test_dx_queries();
  test_failures();
  test_threads();
  if (g_failed != 0) {
    printf("VmwSvga3dTest: %d FAILED\n", g_failed);
    return 1;
  }
  printf("VmwSvga3dTest: all passed\n");
  return 0;
}
