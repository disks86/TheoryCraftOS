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

// Job validation of section 10.6 (Vc4V3dJob): a whole job - binning list with an indexed and an array draw, one shader record with a textured
// fragment shader, uniform streams, a colour surface - validated, and every byte the validator wrote checked against values worked out from the
// document (the rewritten binning configuration on the slot, GEM_HANDLES dropped, the relocated index, record, code, uniform, attribute and texture
// addresses, the job layout of 10.7), then the frame given to build_render_list(); every rule broken once; every truncation and every single-bit
// flip of the three client streams (never a crash or out-of-bounds access under ASan, and what passes still lies inside the job memory); memory
// running out at every allocation.
#include <stdint.h>
#include <stdio.h>
#include <vector>
#include "DmaArena.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/VideoCoreIV/Vc4V3dControlList.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/VideoCoreIV/Vc4V3dJob.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/VideoCoreIV/Vc4V3dQpu.hpp"

using namespace hardware;
using namespace hardware::vc4_v3d;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

drivertest::DmaArena g_arena;

uint64_t w(const qpu::Alu& alu) { return qpu::encode(alu).value_or(0); }
uint64_t nop() { return qpu::kNop; }
uint64_t mov_unif(uint32_t waddr) { return w(qpu::add_only(qpu::add::kOr, waddr, qpu::mux::kA, qpu::mux::kA, qpu::raddr::kUnif)); }
uint64_t mov_r0(uint32_t waddr) { return w(qpu::add_only(qpu::add::kOr, waddr, qpu::mux::kR0, qpu::mux::kR0)); }
std::vector<uint8_t> bytes_of(std::vector<uint64_t> words) {
  for (uint64_t e : {w(qpu::signal_nop(qpu::sig::kProgEnd)), nop(), nop()}) words.push_back(e);
  std::vector<uint8_t> out;
  for (uint64_t word : words)
    for (int i = 0; i < 8; ++i) out.push_back(static_cast<uint8_t>(word >> (8 * i)));
  return out;
}
void put32(std::vector<uint8_t>& v, uint32_t value) {
  for (int i = 0; i < 4; ++i) v.push_back(static_cast<uint8_t>(value >> (8 * i)));
}
uint32_t get32(const std::vector<uint8_t>& v, uint64_t at) {
  return uint32_t{v[at]} | uint32_t{v[at + 1]} << 8 | uint32_t{v[at + 2]} << 16 | uint32_t{v[at + 3]} << 24;
}

// Buffer indices of the fixture.
enum : uint32_t { kFs = 0, kVs = 1, kVertices = 2, kIndices = 3, kTexture = 4, kColor = 5, kZs = 6, kCount = 7 };
constexpr uint32_t kJobBus = 0x08000000, kSlotBus = 0x01000000;
constexpr uint32_t kTextureP0 = 0x0 << 4;                       // offset 0, RGBA8888, no mips
constexpr uint32_t kTextureP1 = (64u << 20) | (64u << 8);       // 64 x 64

struct Fixture {
  Vc4V3dValidatedShader fs{g_arena}, vs{g_arena};
  std::vector<Vc4V3dJobBuffer> buffers;
  std::vector<uint8_t> bcl, rec, uniforms;
  Vc4V3dSubmit submit;
  std::vector<uint8_t> memory, slot_memory;
  Vc4V3dBinSlot slot;
  Vc4V3dValidatedJob job;

  Fixture() {
    // FS: r0 = uniform 0; texture request t, s on TMU0 (P0 at 4, P1 at 8); unthreaded. VS/CS: one uniform.
    const std::vector<uint8_t> fs_code = bytes_of({mov_unif(qpu::waddr::kAcc0), mov_r0(qpu::waddr::kTmu0T), mov_r0(qpu::waddr::kTmu0S),
                                                    w(qpu::signal_nop(qpu::sig::kLoadTmu0))});
    const std::vector<uint8_t> vs_code = bytes_of({mov_unif(qpu::waddr::kAcc0)});
    if (validate_shader(ConstByteView(fs_code.data(), fs_code.size()), &fs) != ShaderError::None ||
        validate_shader(ConstByteView(vs_code.data(), vs_code.size()), &vs) != ShaderError::None)
      printf("fixture shaders do not validate\n");
    buffers.resize(kCount);
    buffers[kFs] = {0x10000000, 4096, &fs, 256};
    buffers[kVs] = {0x10010000, 4096, &vs, 0};
    buffers[kVertices] = {0x20000000, 4096, nullptr, 0};
    buffers[kIndices] = {0x21000000, 64, nullptr, 0};
    buffers[kTexture] = {0x30000000, 16384, nullptr, 0};
    buffers[kColor] = {0x40000000, 64 * 64 * 4, nullptr, 0};
    buffers[kZs] = {0x50000000, 64 * 64 * 4, nullptr, 0};

    Vc4V3dControlList cl(g_arena);
    cl.tile_binning_mode_config(0x1234, 0x5678, 0x9abc, 1, 1, kBinMsaa4x | kBinBlock128 | (1u << 3));   // user addresses and flags are replaced
    cl.start_tile_binning();
    cl.primitive_list_format(1, 2);
    cl.gl_shader_state(1);   // one attribute, normal record
    cl.gem_handles(kIndices, 0);
    cl.indexed_primitive(4, 1, 3, 2, 2);   // triangles, 16-bit, 3 indices at byte 2, max index 2
    cl.array_primitive(4, 3, 5);           // vertices 5..7
    cl.increment_semaphore();
    cl.flush();
    bcl.assign(cl.bytes().data(), cl.bytes().data() + cl.bytes().size());

    for (uint32_t index : {kFs, kVs, kVs, kVertices}) put32(rec, index);
    std::vector<uint8_t> record(44, 0);
    record[0] = 1;            // FS single-threaded
    record[36] = 16;          // attribute offset 16
    record[40] = 11;          // 12 bytes
    record[41] = 12;          // stride 12
    rec.insert(rec.end(), record.begin(), record.end());

    put32(uniforms, kTexture);   // FS: one texture index, then three uniforms
    put32(uniforms, 0xdeadbeef);
    put32(uniforms, kTextureP0);
    put32(uniforms, kTextureP1);
    put32(uniforms, 0x11111111);   // VS
    put32(uniforms, 0x22222222);   // CS

    submit.width = 64;
    submit.height = 64;
    submit.color_write.hindex = kColor;
    submit.color_write.bits = kRenderColorRgba8888 << kRenderColorFormatShift;
    submit.zs_read.hindex = kZs;
    submit.zs_read.bits = kGeneralBufferZStencil;
    submit.clear_color[0] = 0xff00ff00;
    submit.clear_z = 0x12ffffff;
    submit.flags = kSubmitUseClearColor;
    slot_memory.assign(kBinSlotBytes, 0x5a);
    slot.bus = kSlotBus;
    refresh();
  }
  void refresh() {
    submit.bin_cl = ConstByteView(bcl.data(), bcl.size());
    submit.shader_rec = ConstByteView(rec.data(), rec.size());
    submit.uniforms = ConstByteView(uniforms.data(), uniforms.size());
    submit.buffers = ArrayView<const Vc4V3dJobBuffer>(buffers.data(), buffers.size());
    submit.shader_rec_count = 1;
    slot.memory = ByteView(slot_memory.data(), slot_memory.size());
  }
  JobError run() {
    refresh();
    const uint64_t bound = job_memory_bound(submit);
    memory.assign(bound ? bound : 1, 0xcc);
    return validate_job(g_arena, submit, ByteView(memory.data(), memory.size()), kJobBus, &slot, &job);
  }
};

void whole_job() {
  Fixture f;
  CHECK(f.run() == JobError::None);
  const Vc4V3dValidatedJob& job = f.job;
  // GEM_HANDLES (9 bytes) is not copied.
  CHECK(job.bcl_bytes == f.bcl.size() - 9 && job.bcl_start == kJobBus && job.bcl_end == kJobBus + job.bcl_bytes);
  CHECK(job.draws == 2 && job.records == 1 && job.bin_tiles_x == 1 && job.bin_tiles_y == 1 && job.bin_msaa);
  const std::vector<uint8_t>& m = f.memory;
  // TILE_BINNING_MODE_CONFIG: TSDA align(48, 4096) = 4096 at the slot (zeroed), tile allocation after it to the end, flags MS4x | auto-init |
  // block 128 with initial block 32.
  CHECK(m[0] == packet::kTileBinningModeConfig && get32(m, 1) == kSlotBus + 4096 && get32(m, 5) == kBinSlotBytes - 4096 && get32(m, 9) == kSlotBus);
  CHECK(m[13] == 1 && m[14] == 1 && m[15] == (kBinMsaa4x | kBinAutoInitTsda | kBinBlock128));
  bool zeroed = true;
  for (uint32_t i = 0; i < 4096; ++i) zeroed &= f.slot_memory[i] == 0;
  CHECK(zeroed && f.slot_memory[4096] == 0x5a);
  // START (16), PRIMITIVE_LIST_FORMAT (17..18), GL_SHADER_STATE at 19, then GL_INDEXED_PRIMITIVE at 24 (GEM_HANDLES gone).
  CHECK(m[16] == packet::kStartTileBinning && m[17] == packet::kPrimitiveListFormat && m[19] == packet::kGlShaderState);
  const uint32_t records_at = (job.bcl_bytes + 15) & ~15u;
  CHECK(get32(m, 20) == ((kJobBus + records_at) | 1));
  CHECK(m[24] == packet::kGlIndexedPrimitive && get32(m, 25 + 5) == 0x21000002 && get32(m, 25 + 9) == 2);
  CHECK(m[job.bcl_bytes - 2] == packet::kIncrementSemaphore && m[job.bcl_bytes - 1] == packet::kFlush);
  // The record: code addresses with the placement offset, stream addresses after the record (records_at + 44 rounded to 16).
  const uint32_t streams = (records_at + 44 + 15) & ~15u;
  CHECK(m[records_at] == 1 && get32(m, records_at + 4) == 0x10000100 && get32(m, records_at + 16) == 0x10010000 &&
        get32(m, records_at + 28) == 0x10010000);
  CHECK(get32(m, records_at + 8) == kJobBus + streams && get32(m, records_at + 20) == kJobBus + streams + 12 &&
        get32(m, records_at + 32) == kJobBus + streams + 16);
  CHECK(get32(m, records_at + 36) == 0x20000010 && m[records_at + 40] == 11 && m[records_at + 41] == 12);
  // FS stream: the uniform, P0 relocated to the texture's bus address with its low bits kept, P1 as given; VS and CS streams.
  CHECK(get32(m, streams) == 0xdeadbeef && get32(m, streams + 4) == (0x30000000 | kTextureP0) && get32(m, streams + 8) == kTextureP1);
  CHECK(get32(m, streams + 12) == 0x11111111 && get32(m, streams + 16) == 0x22222222 && job.used_bytes == streams + 20);
  CHECK(job.used_bytes <= job_memory_bound(f.submit));
  // The frame.
  const RenderFrame& fr = job.frame;
  CHECK(fr.width == 64 && fr.height == 64 && fr.color_write && fr.color_write_address == 0x40000000 && fr.zs_read.present &&
        fr.zs_read.address == 0x50000000 && !fr.zs_read.full_res && fr.zs_read.bits == kGeneralBufferZStencil && !fr.color_read.present);
  CHECK(fr.clear && fr.clear_color[0] == 0xff00ff00 && fr.clear_z == 0xffffff && fr.has_bin && fr.tile_alloc_base == kSlotBus + 4096 &&
        fr.bin_tiles_x == 1);
  Vc4V3dControlList rcl(g_arena);
  CHECK(build_render_list(fr, rcl) == RenderListError::None && rcl.size() > 0);
}

void render_only() {
  Fixture f;
  f.bcl.clear();
  f.rec.clear();
  f.uniforms.clear();
  f.refresh();
  f.submit.shader_rec_count = 0;
  Vc4V3dValidatedJob job;
  std::vector<uint8_t> memory(16);
  CHECK(validate_job(g_arena, f.submit, ByteView(memory.data(), memory.size()), kJobBus, nullptr, &job) == JobError::None);
  CHECK(job.bcl_bytes == 0 && !job.frame.has_bin && job.used_bytes == 0);
}

template <typename Change>
JobError broken(Change change) {
  Fixture f;
  change(f);
  return f.run();
}

void bcl_rules() {
  CHECK(broken([](Fixture& f) { f.bcl.insert(f.bcl.begin() + 16, packet::kBranch); }) == JobError::BclBadPacket);
  CHECK(broken([](Fixture& f) { f.bcl.insert(f.bcl.begin() + 16, 0x99); }) == JobError::BclBadPacket);
  CHECK(broken([](Fixture& f) { f.bcl.push_back(packet::kGlShaderState); }) == JobError::BclTruncated);
  CHECK(broken([](Fixture& f) { f.bcl.pop_back(); }) == JobError::BclBadEnd);
  CHECK(broken([](Fixture& f) { std::swap(f.bcl[f.bcl.size() - 1], f.bcl[f.bcl.size() - 2]); }) == JobError::BclBadEnd);
  CHECK(broken([](Fixture& f) { f.bcl.insert(f.bcl.begin() + 16, f.bcl.begin(), f.bcl.begin() + 16); }) == JobError::BclDuplicateConfig);
  CHECK(broken([](Fixture& f) { f.bcl.erase(f.bcl.begin() + 16); }) == JobError::BclDrawBeforeBinning);
  CHECK(broken([](Fixture& f) { f.bcl.erase(f.bcl.begin(), f.bcl.begin() + 16); }) == JobError::BclStartBeforeConfig);
  CHECK(broken([](Fixture& f) { f.bcl.erase(f.bcl.begin(), f.bcl.begin() + 17); }) == JobError::BclDrawBeforeBinning);
  CHECK(broken([](Fixture& f) { f.bcl[13] = 0; }) == JobError::BclBadConfig);
  CHECK(broken([](Fixture& f) { f.bcl[14] = 0; }) == JobError::BclBadConfig);
  CHECK(broken([](Fixture& f) { f.bcl[15] |= kBinDoubleBuffer; }) == JobError::BclBadConfig);
  CHECK(broken([](Fixture& f) { f.bcl[15] |= kBin64BitColor; }) == JobError::BclBadConfig);
  // 48 * 105 * 105 = 529200 -> align 4096 = 532480 >= 512 KiB; 103 x 103 fits (509232 -> 512000).
  CHECK(broken([](Fixture& f) { f.bcl[13] = 105; f.bcl[14] = 105; }) == JobError::BclTooManyTiles);
  CHECK(broken([](Fixture& f) { f.bcl[13] = 103; f.bcl[14] = 103; }) == JobError::None);
  CHECK(broken([](Fixture& f) { f.bcl[20] |= 0x10; }) == JobError::BclBadShaderState);
  CHECK(broken([](Fixture& f) { f.submit.shader_rec_count = 0; f.bcl.erase(f.bcl.begin() + 19, f.bcl.begin() + 24); }) ==
        JobError::BclDrawBeforeShaderState);
  // (refresh() puts the record count back to 1: test the limit with a second state instead.)
  CHECK(broken([](Fixture& f) { f.bcl.insert(f.bcl.begin() + 19, f.bcl.begin() + 19, f.bcl.begin() + 24); }) == JobError::BclTooManyShaderStates);
  // Draws: primitive mode 7, index type 2, no GEM_HANDLES, index range past the buffer, an array draw that wraps.
  CHECK(broken([](Fixture& f) { f.bcl[34] = (f.bcl[34] & 0xf0) | 7; }) == JobError::BclBadPrimitive);
  CHECK(broken([](Fixture& f) { f.bcl[34] = (f.bcl[34] & 0x0f) | 0x20; }) == JobError::BclBadPrimitive);
  CHECK(broken([](Fixture& f) { f.bcl.erase(f.bcl.begin() + 24, f.bcl.begin() + 33); }) == JobError::BclNoIndexBuffer);
  CHECK(broken([](Fixture& f) { f.bcl[25] = 99; }) == JobError::BadBufferIndex);
  CHECK(broken([](Fixture& f) { f.bcl[35] = 32; }) == JobError::BclBadIndexRange);   // 32 x 2 bytes from offset 2 > 64
  CHECK(broken([](Fixture& f) { f.bcl[35] = 31; }) == JobError::None);
  CHECK(broken([](Fixture& f) { f.bcl[39] = 63; }) == JobError::BclBadIndexRange);   // offset 63: (64 - 63) / 2 = 0 < 3
  CHECK(broken([](Fixture& f) { f.bcl[39] = 65; }) == JobError::BclBadIndexRange);
  CHECK(broken([](Fixture& f) { f.bcl[49] = 0xff; f.bcl[50] = 0xff; f.bcl[51] = 0xff; f.bcl[52] = 0xff; }) == JobError::BclArrayOverflow);
  CHECK(broken([](Fixture& f) { f.bcl[53] = 0xfd; f.bcl[54] = 0xff; f.bcl[55] = 0xff; f.bcl[56] = 0xff; f.rec[16 + 41] = 0; }) == JobError::None);
  // HALT ends parsing: what follows it is not looked at, and the end check sees HALT.
  CHECK(broken([](Fixture& f) { f.bcl.insert(f.bcl.end() - 2, packet::kHalt); }) == JobError::BclBadEnd);
  CHECK(broken([](Fixture& f) { f.bcl.push_back(packet::kHalt); f.bcl.push_back(0x99); }) == JobError::BclBadEnd);
  CHECK(broken([](Fixture& f) { f.bcl.clear(); f.bcl.push_back(packet::kNop); }) == JobError::BclMissingConfig);
  {
    Fixture f;
    f.refresh();
    std::vector<uint8_t> memory(job_memory_bound(f.submit));
    Vc4V3dValidatedJob job;
    CHECK(validate_job(g_arena, f.submit, ByteView(memory.data(), memory.size()), kJobBus, nullptr, &job) == JobError::NoBinSlot);
    CHECK(validate_job(g_arena, f.submit, ByteView(memory.data(), memory.size() - 1), kJobBus, &f.slot, &job) == JobError::JobMemoryTooSmall);
    CHECK(validate_job(g_arena, f.submit, ByteView(memory.data(), memory.size()), 0xfffffff0, &f.slot, &job) == JobError::AddressOverflow);
  }
}

void record_rules() {
  constexpr uint32_t r = 16;   // the record after its four indices
  CHECK(broken([](Fixture& f) { f.rec.pop_back(); }) == JobError::RecordTruncated);
  CHECK(broken([](Fixture& f) { f.rec[0] = 99; }) == JobError::BadBufferIndex);
  CHECK(broken([](Fixture& f) { f.rec[0] = kVertices; }) == JobError::NotShaderBuffer);
  CHECK(broken([](Fixture& f) { f.rec[r + 4] = 8; }) == JobError::BadShaderOffset);
  CHECK(broken([](Fixture& f) { f.rec[r + 16] = 8; }) == JobError::BadShaderOffset);
  CHECK(broken([](Fixture& f) { f.rec[r + 0] = 0; }) == JobError::ThreadingMismatch);
  CHECK(broken([](Fixture& f) {
          f.fs.threaded = true;   // a threaded FS needs the flag clear
          f.rec[r + 0] = 0;
        }) == JobError::None);
  CHECK(broken([](Fixture& f) { f.vs.threaded = true; f.rec[r + 0] = 1; }) == JobError::ThreadedVertexShader);
  CHECK(broken([](Fixture& f) { f.rec[12] = 99; }) == JobError::BadBufferIndex);
  // Attributes: offset + size past the buffer; the largest index (7 from the array draw) past it: (4096 - 16 - 12) / stride >= 7.
  CHECK(broken([](Fixture& f) { f.rec[r + 36] = 0xf8; f.rec[r + 37] = 0x0f; }) == JobError::BadAttribute);   // offset 4088 + 12 > 4096
  CHECK(broken([](Fixture& f) { f.rec[r + 36] = 0xf4; f.rec[r + 37] = 0x0f; f.rec[r + 41] = 0; }) == JobError::None);   // 4084 + 12, stride 0
  CHECK(broken([](Fixture& f) { f.rec[r + 41] = 255; f.buffers[kVertices].bytes = 255 * 7 + 16 + 12 - 1; }) == JobError::BadAttribute);
  CHECK(broken([](Fixture& f) { f.rec[r + 41] = 255; f.buffers[kVertices].bytes = 255 * 7 + 16 + 12; }) == JobError::None);
  // Extended record: GL_SHADER_STATE bit 3, 100 + 4 bytes, the stride's bits 31:8 from byte 100.
  CHECK(broken([](Fixture& f) {
          f.bcl[20] |= 8;
          f.rec.resize(16 + 104, 0);
          f.rec[16 + 100 + 1] = 1;   // stride 256 + 12 = 268
          f.buffers[kVertices].bytes = 268 * 7 + 16 + 12 - 1;
        }) == JobError::BadAttribute);
  CHECK(broken([](Fixture& f) {
          f.bcl[20] |= 8;
          f.rec.resize(16 + 104, 0);
          f.rec[16 + 100 + 1] = 1;
          f.buffers[kVertices].bytes = 268 * 7 + 16 + 12;
        }) == JobError::None);
  CHECK(broken([](Fixture& f) { f.bcl[20] |= 8; }) == JobError::RecordTruncated);
}

void uniform_and_texture_rules() {
  CHECK(broken([](Fixture& f) { f.uniforms.pop_back(); }) == JobError::UniformsTruncated);
  CHECK(broken([](Fixture& f) { f.uniforms[0] = 99; }) == JobError::BadBufferIndex);
  CHECK(broken([](Fixture& f) { f.buffers[kTexture].bytes = 16383; }) == JobError::BadTexture);
  CHECK(broken([](Fixture& f) { f.buffers[kTexture].bus += 16; }) == JobError::BadTexture);
  for (uint32_t type : {12u, 13u, 14u, 15u}) {
    CHECK(broken([type](Fixture& f) { f.uniforms[8] = static_cast<uint8_t>(type << 4); }) == JobError::BadTexture);
  }
  CHECK(broken([](Fixture& f) { f.uniforms[15] |= 0x80; f.uniforms[8] = 1 << 4; }) == JobError::BadTexture);   // type 17, YUV422R
  CHECK(broken([](Fixture& f) { f.uniforms[15] |= 0x80; }) == JobError::None);   // type 16, RGBA32R raster: 64 * 64 * 4 fits too
  CHECK(broken([](Fixture& f) { f.uniforms[8] = 5 << 4; f.buffers[kTexture].bytes = 4096; }) == JobError::None);   // LUMINANCE: 4 KiB
  // Mip levels must lie below the base: one level of 32 x 32 RGBA8888 (4 KiB) below an offset of 4 KiB.
  CHECK(broken([](Fixture& f) { f.uniforms[8] |= 1; }) == JobError::BadTexture);
  CHECK(broken([](Fixture& f) { f.uniforms[8] |= 1; f.uniforms[9] = 0x10; f.buffers[kTexture].bytes = 4096 + 16384; }) == JobError::None);
  // A cube map without a stride parameter (the FS has only P0 and P1).
  CHECK(broken([](Fixture& f) { f.uniforms[9] |= 2; }) == JobError::BadTexture);
  // 2048 for a zero width.
  CHECK(broken([](Fixture& f) { f.uniforms[13] = 0; }) == JobError::BadTexture);
}

void surface_rules() {
  CHECK(broken([](Fixture& f) { f.submit.flags = 0x10; }) == JobError::BadArguments);
  CHECK(broken([](Fixture& f) { f.submit.width = 0; }) == JobError::BadArguments);
  CHECK(broken([](Fixture& f) { f.submit.height = 4097; }) == JobError::BadArguments);
  CHECK(broken([](Fixture& f) { f.submit.color_write.hindex = kNoSurface; f.submit.zs_read.hindex = kNoSurface; }) == JobError::NoWriteSurface);
  CHECK(broken([](Fixture& f) { f.submit.color_write.hindex = 99; }) == JobError::BadBufferIndex);
  CHECK(broken([](Fixture& f) { f.submit.color_write.offset = 8; }) == JobError::BadSurface);
  CHECK(broken([](Fixture& f) { f.submit.color_write.offset = 16; }) == JobError::BadSurface);   // no longer fits
  CHECK(broken([](Fixture& f) { f.submit.color_write.bits |= kRender64BitColor; }) == JobError::BadSurface);
  CHECK(broken([](Fixture& f) { f.submit.color_write.bits |= 3u << kRenderColorFormatShift; }) == JobError::BadSurface);
  CHECK(broken([](Fixture& f) { f.submit.color_write.bits |= 3u << kRenderMemoryFormatShift; }) == JobError::BadSurface);
  CHECK(broken([](Fixture& f) { f.submit.color_write.bits |= 1u << 8; }) == JobError::BadSurface);
  CHECK(broken([](Fixture& f) { f.submit.color_write.flags = kSurfaceReadIsFullRes; }) == JobError::BadSurface);
  CHECK(broken([](Fixture& f) { f.submit.color_write.bits = kRenderColorBgr565 << kRenderColorFormatShift; f.buffers[kColor].bytes = 8192; }) ==
        JobError::None);
  CHECK(broken([](Fixture& f) { f.submit.zs_read.bits = kGeneralBufferColor; }) == JobError::BadSurface);
  CHECK(broken([](Fixture& f) { f.submit.zs_read.bits |= 1u << 8; }) == JobError::BadSurface);   // a format on Z/stencil
  CHECK(broken([](Fixture& f) { f.submit.zs_read.bits |= 1u << 12; }) == JobError::BadSurface);
  CHECK(broken([](Fixture& f) { f.submit.zs_read.bits |= 3u << 4; }) == JobError::BadSurface);
  CHECK(broken([](Fixture& f) { f.submit.zs_write = f.submit.zs_read; f.submit.zs_write.flags = kSurfaceReadIsFullRes; f.submit.zs_write.bits = 0; }) ==
        JobError::BadSurface);
  CHECK(broken([](Fixture& f) { f.submit.zs_write = f.submit.zs_read; }) == JobError::None);
  // Full-resolution: no bits; the last tile's whole 16 KiB image.
  CHECK(broken([](Fixture& f) { f.submit.zs_read.flags = kSurfaceReadIsFullRes; }) == JobError::BadSurface);
  CHECK(broken([](Fixture& f) { f.submit.zs_read.flags = kSurfaceReadIsFullRes; f.submit.zs_read.bits = 0; f.buffers[kZs].bytes = 16384; }) ==
        JobError::None);
  CHECK(broken([](Fixture& f) { f.submit.zs_read.flags = kSurfaceReadIsFullRes; f.submit.zs_read.bits = 0; f.buffers[kZs].bytes = 16383; }) ==
        JobError::BadSurface);
  CHECK(broken([](Fixture& f) { f.submit.msaa_color_write = {kZs, 0, 1, 0}; }) == JobError::BadSurface);
  CHECK(broken([](Fixture& f) { f.submit.msaa_color_write = {kZs, 0, 0, 1}; }) == JobError::BadSurface);
  CHECK(broken([](Fixture& f) { f.submit.msaa_color_write = {kZs, 0, 0, 0}; f.submit.color_write.hindex = kNoSurface; }) == JobError::None);
  // Tile range: inverted, past the frame, past the binned area.
  CHECK(broken([](Fixture& f) { f.submit.min_x_tile = 1; }) == JobError::BadTileRange);
  CHECK(broken([](Fixture& f) { f.submit.max_y_tile = 1; }) == JobError::BadTileRange);
  CHECK(broken([](Fixture& f) { f.submit.width = 128; f.buffers[kColor].bytes = 1 << 20; f.buffers[kZs].bytes = 1 << 20; f.submit.max_x_tile = 1; }) ==
        JobError::BadTileRange);
  CHECK(broken([](Fixture& f) {
          f.submit.width = 128;
          f.buffers[kColor].bytes = 1 << 20;
          f.buffers[kZs].bytes = 1 << 20;
          f.submit.max_x_tile = 1;
          f.bcl[13] = 2;
        }) == JobError::None);
}

// Every prefix and every bit flip of each client stream.
void fuzzing() {
  for (int stream = 0; stream < 3; ++stream) {
    Fixture base;
    std::vector<uint8_t>& v = stream == 0 ? base.bcl : stream == 1 ? base.rec : base.uniforms;
    const std::vector<uint8_t> original = v;
    uint32_t passed = 0;
    for (size_t n = 0; n < original.size(); ++n) {
      v.assign(original.begin(), original.begin() + n);
      const JobError error = base.run();
      passed += error == JobError::None;
      if (error == JobError::None) CHECK(base.job.used_bytes <= base.memory.size());
    }
    CHECK(stream != 0 || passed == 1);   // only the empty list: a render-only job
    for (size_t bit = 0; bit < original.size() * 8; ++bit) {
      v = original;
      v[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
      if (base.run() == JobError::None) {
        CHECK(base.job.used_bytes <= base.memory.size() && base.job.bcl_bytes <= base.job.used_bytes);
        const RenderFrame& fr = base.job.frame;
        CHECK(fr.max_x_tile < base.job.bin_tiles_x && fr.max_y_tile < base.job.bin_tiles_y);
      }
    }
  }
}

void out_of_memory() {
  const uint64_t before = g_arena.live_heap_allocations();
  bool done = false;
  for (uint32_t n = 0; n < 16 && !done; ++n) {
    {
      Fixture f;
      g_arena.fail_after(n);
      const JobError error = f.run();
      g_arena.clear_failures();
      CHECK(error == JobError::None || error == JobError::OutOfMemory);
      done = error == JobError::None;
    }
    CHECK(g_arena.live_heap_allocations() == before);
  }
  CHECK(done);
}

void names_and_types() {
  CHECK(texture_type_bytes(0) == 4 && texture_type_bytes(kTextureEtc1) == 8 && texture_type_bytes(kTextureRgba32R) == 4 && texture_type_bytes(10) == 1);
  CHECK(texture_type_bytes(12) == 0 && texture_type_bytes(17) == 0 && texture_type_bytes(99) == 0);
  CHECK(job_error_name(JobError::BclBadEnd)[0] == 'b' && job_error_name(static_cast<JobError>(200))[0] == 'u');
}

}  // namespace

int main() {
  whole_job();
  render_only();
  bcl_rules();
  record_rules();
  uniform_and_texture_rules();
  surface_rules();
  fuzzing();
  out_of_memory();
  names_and_types();
  if (g_failed) {
    printf("Vc4V3dJobTest: %d failed\n", g_failed);
    return 1;
  }
  printf("Vc4V3dJobTest: all passed\n");
  return 0;
}
