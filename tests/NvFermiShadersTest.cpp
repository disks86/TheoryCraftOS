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

// Shader programs of section 11.5 (NvFermiShaders): the SM 2.x generation of every Fermi chip and the refusal of the others; vertex and
// pixel TGSI compiled by the ShaderIsa unit's backend for GF100 and GF119, placed in the code segment (0x40-aligned starts, the code copied
// byte for byte, first fit after the previous program), the SET_PIPELINE_* stream worked out by hand from NVC0Fermi.Methods3D.md (0x2000 +
// j * 0x40; the disable form equals step 9's SP_SELECT(2) = 0x20 and SP_SELECT(0) = 0), the local-memory size of step 5 grown for a program
// that needs more than the screen's default (by hand), and every refusal: stage, metadata, header, register count, offset, binding, short
// code, short segment (nothing stays placed), a full heap, short output.
#include "DmaArena.hpp"
#include "FakeNvFermiCheck.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiShaders.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaPreVoltaBackend.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaShaderInfo.hpp"

using namespace hardware::nv_fermi;
namespace gpu = hardware::gpu;
namespace nv_isa = hardware::nv_isa;
using nvfermitest::chip;

namespace {

drivertest::DmaArena g_arena{64ull << 20};

const char* const kVertex =
    "VERT\n"
    "DCL IN[0]\n"
    "DCL IN[1]\n"
    "DCL OUT[0], POSITION\n"
    "DCL OUT[1], GENERIC[0]\n"
    "DCL CONST[0..3]\n"
    "DCL TEMP[0]\n"
    "MUL TEMP[0], IN[0].xxxx, CONST[0]\n"
    "MAD TEMP[0], IN[0].yyyy, CONST[1], TEMP[0]\n"
    "MAD TEMP[0], IN[0].zzzz, CONST[2], TEMP[0]\n"
    "MAD OUT[0], IN[0].wwww, CONST[3], TEMP[0]\n"
    "MOV OUT[1], IN[1]\n"
    "END\n";

const char* const kPixel =
    "FRAG\n"
    "DCL IN[0], GENERIC[0], PERSPECTIVE\n"
    "DCL OUT[0], COLOR\n"
    "DCL SAMP[0]\n"
    "DCL SVIEW[0], 2D, FLOAT\n"
    "DCL TEMP[0]\n"
    "TEX TEMP[0], IN[0], SAMP[0], 2D\n"
    "MUL OUT[0], TEMP[0], IN[0]\n"
    "END\n";

bool compile(uint16_t chipset, gpu::ShaderBackendStage stage, const char* text, gpu::ShaderBinary& out) {
  nv_isa::Generation g;
  if (nvf_shader_generation(chip(chipset), &g) != NvFermiStatus::Ok) return false;
  const nv_isa::NvIsaPreVoltaBackend backend(g_arena, g);
  gpu::ShaderSource source;
  source.stage = stage;
  source.text = StringView(text);
  const gpu::ShaderError e = backend.compile(source, gpu::ShaderOptions{}, out);
  if (e != gpu::ShaderError::None) printf("compile failed: %s (%s)\n", gpu::shader_error_name(e), out.message);
  return e == gpu::ShaderError::None;
}

// A binary with made-up metadata: `info` packed into the target words, `bytes` of code (each byte its offset).
void synthetic(gpu::ShaderBinary& b, gpu::ShaderBackendStage stage, const nv_isa::ShaderInfo& info, uint32_t bytes) {
  b.metadata.stage = stage;
  CHECK(nv_isa::pack_shader_info(info, ArrayView<uint32_t>(b.metadata.target, gpu::ShaderMetadata::kTargetWords)));
  for (uint32_t i = 0; i < bytes; ++i) CHECK(b.code.put8(static_cast<uint8_t>(i)));
}

nv_isa::ShaderInfo plain_info() {
  nv_isa::ShaderInfo info;
  info.gpr_count = 8;
  info.header_bytes = kNvfShaderHeaderBytes;
  return info;
}

void test_generation() {
  struct Row {
    uint16_t chipset;
    uint8_t sm;
  };
  // ShaderIsa.md 1.1: GF100 and GF110 SM 2.0, the other Fermi chips SM 2.1.
  constexpr Row kRows[] = {{0xc0, 20}, {0xc3, 21}, {0xc4, 21}, {0xc1, 21}, {0xc8, 20}, {0xce, 21}, {0xcf, 21}, {0xd7, 21}, {0xd9, 21}};
  for (const Row& r : kRows) {
    nv_isa::Generation g;
    CHECK(nvf_shader_generation(chip(r.chipset), &g) == NvFermiStatus::Ok);
    CHECK(g.family == nv_isa::Family::Fermi);
    CHECK(g.encoder == nv_isa::Encoder::Sm20);
    CHECK(g.sm == r.sm);
  }
  NvFermiChip other;
  other.chipset = 0xe4;   // GK104
  nv_isa::Generation g;
  CHECK(nvf_shader_generation(other, &g) == NvFermiStatus::Unsupported);
  other.chipset = 0xb0;   // no row
  CHECK(nvf_shader_generation(other, &g) == NvFermiStatus::Unsupported);
  CHECK(nvf_shader_generation(chip(0xc0), nullptr) == NvFermiStatus::BadArgument);
}

void test_program_of() {
  for (const uint16_t chipset : {uint16_t{0xc0}, uint16_t{0xd9}}) {
    gpu::ShaderBinary vs(g_arena);
    gpu::ShaderBinary fs(g_arena);
    CHECK(compile(chipset, gpu::ShaderBackendStage::Vertex, kVertex, vs));
    CHECK(compile(chipset, gpu::ShaderBackendStage::Fragment, kPixel, fs));
    nv_isa::ShaderInfo info;
    CHECK(nv_isa::unpack_shader_info(ArrayView<const uint32_t>(vs.metadata.target, gpu::ShaderMetadata::kTargetWords), &info));
    NvFermi3dProgram p;
    CHECK(nvf_3d_program_of(vs, 0x1c0, 0, &p) == NvFermiStatus::Ok);
    CHECK(p.stage == NvFermi3dStage::Vertex);
    CHECK(p.offset == 0x1c0);
    CHECK(p.bytes == vs.code.size());
    CHECK(p.registers == info.gpr_count);
    CHECK(p.registers >= 4 && p.registers <= kNvfMaxProgramRegisters);
    CHECK(p.binding == 0);
    CHECK(p.local_bytes == info.local_memory_bytes);
    CHECK(p.crs_bytes == info.crs_bytes);
    CHECK(nvf_3d_program_of(fs, 0x40, 4, &p) == NvFermiStatus::Ok);
    CHECK(p.stage == NvFermi3dStage::Pixel);
    CHECK(p.binding == 4);
    // Refusals of a real program.
    CHECK(nvf_3d_program_of(vs, 0x20, 0, &p) == NvFermiStatus::BadArgument);   // not 0x40-aligned
    CHECK(nvf_3d_program_of(vs, 0x41, 0, &p) == NvFermiStatus::BadArgument);
    CHECK(nvf_3d_program_of(vs, 0, kNvf3dBindGroups, &p) == NvFermiStatus::BadArgument);
    CHECK(nvf_3d_program_of(vs, 0, 0, nullptr) == NvFermiStatus::BadArgument);
  }
  NvFermi3dProgram p;
  {
    gpu::ShaderBinary b(g_arena);
    synthetic(b, gpu::ShaderBackendStage::Compute, plain_info(), 0x60);
    CHECK(nvf_3d_program_of(b, 0, 0, &p) == NvFermiStatus::BadArgument);   // not a 3D stage
  }
  {
    gpu::ShaderBinary b(g_arena);
    synthetic(b, gpu::ShaderBackendStage::Geometry, plain_info(), 0x60);
    CHECK(nvf_3d_program_of(b, 0, 0, &p) == NvFermiStatus::BadArgument);
  }
  {
    gpu::ShaderBinary b(g_arena);
    nv_isa::ShaderInfo info = plain_info();
    info.header_bytes = 0x80;   // the Turing header
    synthetic(b, gpu::ShaderBackendStage::Vertex, info, 0xa0);
    CHECK(nvf_3d_program_of(b, 0, 0, &p) == NvFermiStatus::BadArgument);
  }
  {
    gpu::ShaderBinary b(g_arena);
    synthetic(b, gpu::ShaderBackendStage::Vertex, plain_info(), kNvfShaderHeaderBytes - 8);   // shorter than its header
    CHECK(nvf_3d_program_of(b, 0, 0, &p) == NvFermiStatus::BadArgument);
  }
  {
    gpu::ShaderBinary b(g_arena);
    synthetic(b, gpu::ShaderBackendStage::Vertex, plain_info(), kNvfShaderHeaderBytes);   // a header and nothing else is still a program
    CHECK(nvf_3d_program_of(b, 0, 0, &p) == NvFermiStatus::Ok);
  }
  for (const uint32_t registers : {0u, 3u, 64u, 255u}) {
    gpu::ShaderBinary b(g_arena);
    nv_isa::ShaderInfo info = plain_info();
    info.gpr_count = registers;
    synthetic(b, gpu::ShaderBackendStage::Fragment, info, 0x60);
    CHECK(nvf_3d_program_of(b, 0, 0, &p) == NvFermiStatus::BadArgument);
  }
  {
    gpu::ShaderBinary b(g_arena);
    nv_isa::ShaderInfo info = plain_info();
    info.gpr_count = kNvfMaxProgramRegisters;
    synthetic(b, gpu::ShaderBackendStage::Fragment, info, 0x60);
    CHECK(nvf_3d_program_of(b, 0, 0, &p) == NvFermiStatus::Ok);
    CHECK(p.registers == 63);
  }
  {
    // Target words that unpack to nothing: a reserved bit pattern in every word.
    gpu::ShaderBinary b(g_arena);
    synthetic(b, gpu::ShaderBackendStage::Vertex, plain_info(), 0x60);
    for (uint32_t& w : b.metadata.target) w = 0xffffffffu;
    CHECK(nvf_3d_program_of(b, 0, 0, &p) == NvFermiStatus::BadArgument);
  }
}

void test_upload() {
  gpu::ShaderBinary vs(g_arena);
  gpu::ShaderBinary fs(g_arena);
  CHECK(compile(0xc4, gpu::ShaderBackendStage::Vertex, kVertex, vs));
  CHECK(compile(0xc4, gpu::ShaderBackendStage::Fragment, kPixel, fs));
  constexpr uint32_t kSegment = 0x4000;
  static uint8_t segment[kSegment];
  for (uint8_t& b : segment) b = 0xee;
  NvFermiCodeHeap heap;
  CHECK(heap.init(kSegment) == NvFermiStatus::Ok);
  NvFermi3dProgram v;
  NvFermi3dProgram f;
  CHECK(nvf_upload_program(heap, ByteView(segment, kSegment), vs, 0, &v) == NvFermiStatus::Ok);
  CHECK(v.offset == 0);
  CHECK(v.stage == NvFermi3dStage::Vertex);
  CHECK(ConstByteView(segment, v.bytes).equals(vs.code.view()));
  CHECK(nvf_upload_program(heap, ByteView(segment, kSegment), fs, 4, &f) == NvFermiStatus::Ok);
  const uint32_t expected = (v.bytes + kNvfProgramAlign - 1) & ~(kNvfProgramAlign - 1);
  CHECK(f.offset == expected);
  CHECK(f.offset % kNvfProgramAlign == 0);
  CHECK(f.stage == NvFermi3dStage::Pixel);
  CHECK(ConstByteView(segment + f.offset, f.bytes).equals(fs.code.view()));
  // The bytes between the two programs are untouched.
  for (uint32_t i = v.bytes; i < f.offset; ++i) CHECK(segment[i] == 0xee);
  CHECK(segment[f.offset + f.bytes] == 0xee);
  CHECK(heap.programs() == 2);

  // A segment view shorter than the heap thinks: refused, nothing stays placed, the view unchanged.
  static uint8_t shorter[0x200];
  for (uint8_t& b : shorter) b = 0x5a;
  NvFermiCodeHeap small;
  CHECK(small.init(kSegment) == NvFermiStatus::Ok);
  NvFermi3dProgram p;
  CHECK(nvf_upload_program(small, ByteView(shorter, 0x20), vs, 0, &p) == NvFermiStatus::BadArgument);
  CHECK(small.programs() == 0);
  CHECK(small.free_bytes() == small.usable_bytes());
  for (const uint8_t b : shorter) CHECK(b == 0x5a);

  // A binary that would be refused never takes space.
  gpu::ShaderBinary bad(g_arena);
  nv_isa::ShaderInfo info = plain_info();
  info.gpr_count = 64;
  synthetic(bad, gpu::ShaderBackendStage::Vertex, info, 0x60);
  CHECK(nvf_upload_program(small, ByteView(segment, kSegment), bad, 0, &p) == NvFermiStatus::BadArgument);
  CHECK(nvf_upload_program(small, ByteView(segment, kSegment), vs, kNvf3dBindGroups, &p) == NvFermiStatus::BadArgument);
  CHECK(small.programs() == 0);
  CHECK(nvf_upload_program(small, ByteView(segment, kSegment), vs, 0, nullptr) == NvFermiStatus::BadArgument);

  // The heap's answers pass through: a program larger than the whole heap is BadArgument, one that finds no gap NoSpace.
  NvFermiCodeHeap tiny;
  CHECK(tiny.init(kNvfCodePrefetchPad + 0xc0) == NvFermiStatus::Ok);
  static uint8_t tiny_segment[kNvfCodePrefetchPad + 0xc0];
  gpu::ShaderBinary huge(g_arena);
  synthetic(huge, gpu::ShaderBackendStage::Vertex, plain_info(), 0x100);
  CHECK(nvf_upload_program(tiny, ByteView(tiny_segment, sizeof(tiny_segment)), huge, 0, &p) == NvFermiStatus::BadArgument);
  CHECK(tiny.programs() == 0);
  gpu::ShaderBinary half(g_arena);
  synthetic(half, gpu::ShaderBackendStage::Vertex, plain_info(), 0x60);   // 0x80 in the heap
  CHECK(nvf_upload_program(tiny, ByteView(tiny_segment, sizeof(tiny_segment)), half, 0, &p) == NvFermiStatus::Ok && p.offset == 0);
  CHECK(nvf_upload_program(tiny, ByteView(tiny_segment, sizeof(tiny_segment)), half, 0, &p) == NvFermiStatus::NoSpace);
  CHECK(tiny.programs() == 1);
  // Release gives the space back for the next program.
  CHECK(heap.release(v.offset) == NvFermiStatus::Ok);
  NvFermi3dProgram again;
  CHECK(nvf_upload_program(heap, ByteView(segment, kSegment), vs, 0, &again) == NvFermiStatus::Ok);
  CHECK(again.offset == 0);
}

void test_methods() {
  NvFermiPushMethod out[8];
  uint32_t count = 0;
  NvFermi3dProgram v;
  v.stage = NvFermi3dStage::Vertex;
  v.offset = 0x1c0;
  v.bytes = 0x100;
  v.registers = 17;
  v.binding = 0;
  CHECK(nvf_3d_program_methods(v, ArrayView<NvFermiPushMethod>(out, 8), &count) == NvFermiStatus::Ok);
  CHECK(count == 4);
  // j = 1: 0x2040 SET_PIPELINE_SHADER = ENABLE | TYPE VERTEX << 4 (Mesa's SP_SELECT(1) = 0x11), 0x2044, 0x204c, 0x2050.
  CHECK(out[0].method == 0x2040 && out[0].value == 0x11 && out[0].subchannel == kNvfSubc3d);
  CHECK(out[1].method == 0x2044 && out[1].value == 0x1c0 && out[1].subchannel == kNvfSubc3d);
  CHECK(out[2].method == 0x204c && out[2].value == 17);
  CHECK(out[3].method == 0x2050 && out[3].value == 0);
  NvFermi3dProgram f = v;
  f.stage = NvFermi3dStage::Pixel;
  f.offset = 0x300;
  f.registers = 63;
  f.binding = 4;
  CHECK(nvf_3d_program_methods(f, ArrayView<NvFermiPushMethod>(out, 8), &count) == NvFermiStatus::Ok);
  CHECK(out[0].method == 0x2140 && out[0].value == 0x51);   // j = 5, TYPE PIXEL
  CHECK(out[1].method == 0x2144 && out[1].value == 0x300);
  CHECK(out[2].method == 0x214c && out[2].value == 63);
  CHECK(out[3].method == 0x2150 && out[3].value == 4);
  NvFermi3dProgram g = v;
  g.stage = NvFermi3dStage::Geometry;
  CHECK(nvf_3d_program_methods(g, ArrayView<NvFermiPushMethod>(out, 8), &count) == NvFermiStatus::Ok);
  CHECK(out[0].method == 0x2100 && out[0].value == 0x41);
  // Refusals.
  CHECK(nvf_3d_program_methods(v, ArrayView<NvFermiPushMethod>(out, 3), &count) == NvFermiStatus::NoSpace);
  CHECK(nvf_3d_program_methods(v, ArrayView<NvFermiPushMethod>(out, 8), nullptr) == NvFermiStatus::BadArgument);
  NvFermi3dProgram bad = v;
  bad.offset = 0x1c8;
  CHECK(nvf_3d_program_methods(bad, ArrayView<NvFermiPushMethod>(out, 8), &count) == NvFermiStatus::BadArgument);
  bad = v;
  bad.registers = 64;
  CHECK(nvf_3d_program_methods(bad, ArrayView<NvFermiPushMethod>(out, 8), &count) == NvFermiStatus::BadArgument);
  bad = v;
  bad.registers = 3;
  CHECK(nvf_3d_program_methods(bad, ArrayView<NvFermiPushMethod>(out, 8), &count) == NvFermiStatus::BadArgument);
  bad = v;
  bad.binding = 5;
  CHECK(nvf_3d_program_methods(bad, ArrayView<NvFermiPushMethod>(out, 8), &count) == NvFermiStatus::BadArgument);
  bad = v;
  bad.bytes = 0x40;
  CHECK(nvf_3d_program_methods(bad, ArrayView<NvFermiPushMethod>(out, 8), &count) == NvFermiStatus::BadArgument);
  bad = v;
  bad.stage = static_cast<NvFermi3dStage>(6);
  CHECK(nvf_3d_program_methods(bad, ArrayView<NvFermiPushMethod>(out, 8), &count) == NvFermiStatus::BadArgument);

  // Disabled pipelines: step 9's SP_SELECT(2) = 0x20 and SP_SELECT(0) = 0.
  CHECK(nvf_3d_pipeline_disable_methods(NvFermi3dStage::TessellationInit, ArrayView<NvFermiPushMethod>(out, 8), &count) == NvFermiStatus::Ok);
  CHECK(count == 1 && out[0].method == 0x2080 && out[0].value == 0x20 && out[0].subchannel == kNvfSubc3d);
  CHECK(nvf_3d_pipeline_disable_methods(NvFermi3dStage::VertexCullBeforeFetch, ArrayView<NvFermiPushMethod>(out, 8), &count) == NvFermiStatus::Ok);
  CHECK(out[0].method == 0x2000 && out[0].value == 0);
  CHECK(nvf_3d_pipeline_disable_methods(NvFermi3dStage::Geometry, ArrayView<NvFermiPushMethod>(out, 8), &count) == NvFermiStatus::Ok);
  CHECK(out[0].method == 0x2100 && out[0].value == 0x40);
  CHECK(nvf_3d_pipeline_disable_methods(NvFermi3dStage::Pixel, ArrayView<NvFermiPushMethod>(out, 8), &count) == NvFermiStatus::Ok);
  CHECK(out[0].method == 0x2140 && out[0].value == 0x50);
  CHECK(nvf_3d_pipeline_disable_methods(NvFermi3dStage::Vertex, ArrayView<NvFermiPushMethod>(out, 8), &count) == NvFermiStatus::BadArgument);
  CHECK(nvf_3d_pipeline_disable_methods(static_cast<NvFermi3dStage>(6), ArrayView<NvFermiPushMethod>(out, 8), &count) == NvFermiStatus::BadArgument);
  CHECK(nvf_3d_pipeline_disable_methods(NvFermi3dStage::Geometry, ArrayView<NvFermiPushMethod>(), &count) == NvFermiStatus::NoSpace);
  CHECK(nvf_3d_pipeline_disable_methods(NvFermi3dStage::Geometry, ArrayView<NvFermiPushMethod>(out, 8), nullptr) == NvFermiStatus::BadArgument);
}

void test_local_memory() {
  uint64_t size = 0;
  uint64_t base = 0;
  // No program: the screen's default size.
  CHECK(nvf_programs_local_memory(ArrayView<const NvFermi3dProgram>(), 4, &size) == NvFermiStatus::Ok);
  CHECK(nvf_local_memory_size(kNvfTlsDefaultLpos, 0, kNvfTlsDefaultCstack, 4, &base) == NvFermiStatus::Ok);
  CHECK(size == base);
  // Programs within the default change nothing.
  NvFermi3dProgram small[2];
  small[0].local_bytes = 16;
  small[1].crs_bytes = 0x200;
  CHECK(nvf_programs_local_memory(ArrayView<const NvFermi3dProgram>(small, 2), 4, &size) == NvFermiStatus::Ok);
  CHECK(size == base);
  // 4096 bytes per thread on 4 SMs: per warp 4096 * 32 + 0x200 = 131584; * 48 = 6316032 -> 0x8000 multiple 6324224; * 4 = 25296896,
  // already a 128 KiB multiple (193 * 131072).
  NvFermi3dProgram big[2];
  big[0].local_bytes = 4096;
  CHECK(nvf_programs_local_memory(ArrayView<const NvFermi3dProgram>(big, 2), 4, &size) == NvFermiStatus::Ok);
  CHECK(size == 25296896u);
  // A CRS of 0x400 per warp on 1 SM: 2048 * 32 + 0x400 = 66560; * 48 = 3194880 -> 3211264; -> 128 KiB multiple 3276800.
  NvFermi3dProgram crs;
  crs.crs_bytes = 0x400;
  CHECK(nvf_programs_local_memory(ArrayView<const NvFermi3dProgram>(&crs, 1), 1, &size) == NvFermiStatus::Ok);
  CHECK(size == 3276800u);
  // The largest of each need counts, from different programs.
  NvFermi3dProgram both[2];
  both[0].local_bytes = 4096;
  both[1].crs_bytes = 0x400;
  CHECK(nvf_programs_local_memory(ArrayView<const NvFermi3dProgram>(both, 2), 1, &size) == NvFermiStatus::Ok);
  uint64_t by_hand = 0;
  CHECK(nvf_local_memory_size(4096, 0, 0x400, 1, &by_hand) == NvFermiStatus::Ok);
  CHECK(size == by_hand);
  // Refusals: no SM, too many, a per-warp size of 1 MiB, no output.
  CHECK(nvf_programs_local_memory(ArrayView<const NvFermi3dProgram>(), 0, &size) == NvFermiStatus::BadArgument);
  CHECK(nvf_programs_local_memory(ArrayView<const NvFermi3dProgram>(), 17, &size) == NvFermiStatus::BadArgument);
  NvFermi3dProgram huge;
  huge.local_bytes = 32768;   // 32768 * 32 = 1 MiB per warp
  CHECK(nvf_programs_local_memory(ArrayView<const NvFermi3dProgram>(&huge, 1), 1, &size) == NvFermiStatus::BadArgument);
  CHECK(nvf_programs_local_memory(ArrayView<const NvFermi3dProgram>(), 1, nullptr) == NvFermiStatus::BadArgument);
}

}  // namespace

int main() {
  test_generation();
  test_program_of();
  test_upload();
  test_methods();
  test_local_memory();
  return nvfermitest::report("NvFermiShadersTest");
}
