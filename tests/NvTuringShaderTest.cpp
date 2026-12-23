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

// Shader program headers, pipeline stages and constant buffers (docs/Hardware/Nvidia/TuringAndLater.md 11.3, 11.4; the SPH tables of
// TuringAndLater.Descriptors.md): SPH bits checked at the companion's bit numbers written here as literals, every map bit landing on
// a distinct header bit, every refusal zeroing the header; the stage, invalidation and constant-buffer methods decoded with MemoryAndFifo's
// reader against literal offsets of the Commands companion; the prefetch and bindless-handle formulas worked by hand.
#include "FakeNvTuringCheck.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoPush.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringShader.hpp"

using namespace hardware::nv_turing;
using hardware::nv_memfifo::NvMemFifoChip;
using hardware::nv_memfifo::NvMemFifoPushCommand;
using hardware::nv_memfifo::NvMemFifoPushKind;
using hardware::nv_memfifo::NvMemFifoPushReader;
using hardware::nv_memfifo::NvMemFifoPushWriter;

namespace {

struct Delivered {
  uint32_t subc, method, value;
  bool operator==(const Delivered& o) const { return subc == o.subc && method == o.method && value == o.value; }
};

uint32_t decode(const NvMemFifoChip& chip, ArrayView<const uint32_t> words, Delivered* out, uint32_t max) {
  NvMemFifoPushReader reader(chip, words);
  NvMemFifoPushCommand cmd;
  uint32_t n = 0;
  while (reader.next(&cmd)) {
    if (cmd.kind == NvMemFifoPushKind::Immediate) {
      if (n < max) out[n] = {cmd.subchannel, cmd.method, cmd.value};
      ++n;
      continue;
    }
    for (uint64_t i = 0; i < cmd.data.size(); ++i) {
      const uint32_t m = cmd.kind == NvMemFifoPushKind::Increasing      ? cmd.method + 4 * static_cast<uint32_t>(i)
                         : cmd.kind == NvMemFifoPushKind::NonIncreasing ? cmd.method
                                                                        : (i == 0 ? cmd.method : cmd.method + 4);
      if (n < max) out[n] = {cmd.subchannel, m, cmd.data[i]};
      ++n;
    }
  }
  CHECK(reader.error() == hardware::nv_memfifo::NvMemFifoPushError::None);
  return n;
}

NvMemFifoChip chip_of(uint16_t chipset) {
  NvMemFifoChip chip;
  CHECK(hardware::nv_memfifo::nvmf_describe_chip(chipset, &chip));
  return chip;
}

template <uint64_t N>
void expect(const NvMemFifoChip& chip, const NvMemFifoPushWriter& push, const Delivered (&want)[N]) {
  Delivered got[64];
  const uint32_t n = decode(chip, push.words(), got, 64);
  CHECK(n == N);
  for (uint64_t i = 0; i < N && i < n; ++i) {
    if (!(got[i] == want[i])) {
      printf("  word %llu: got subc %u method 0x%x value 0x%x, want subc %u method 0x%x value 0x%x\n",
             static_cast<unsigned long long>(i), got[i].subc, got[i].method, got[i].value, want[i].subc, want[i].method, want[i].value);
    }
    CHECK(got[i] == want[i]);
  }
}

bool bit(const uint32_t* words, uint32_t n) { return ((words[n / 32] >> (n % 32)) & 1u) != 0; }
uint32_t bits(const uint32_t* words, uint32_t lo, uint32_t count) {
  uint32_t v = 0;
  for (uint32_t i = 0; i < count; ++i) v |= uint32_t{bit(words, lo + i)} << i;
  return v;
}
uint32_t popcount(const uint32_t* words) {
  uint32_t n = 0;
  for (uint32_t i = 0; i < kNvTuringSphWords; ++i) n += static_cast<uint32_t>(__builtin_popcount(words[i]));
  return n;
}
bool all_zero(const uint32_t* words) { return popcount(words) == 0; }

void sph_vtg() {
  uint32_t w[kNvTuringSphWords];
  NvTuringSphVtg s;
  s.common.stage = NvTuringSphStage::Geometry;
  s.common.sass_version = 0xa;
  s.common.does_global_store = true;
  s.common.stream_out_mask = 0x5;
  s.common.local_memory_low_bytes = 0x123450;
  s.common.local_memory_high_bytes = 0x10;
  s.common.per_patch_attribute_count = 0x21;
  s.common.threads_per_input_primitive = 3;
  s.common.output_topology = 7;    // TRIANGLESTRIP
  s.common.max_output_vertex_count = 0x3ff;
  s.common.store_req_start = 0x12;
  s.common.store_req_end = 0x34;
  s.inputs.system = nv_turing_sph_bit(NvTuringSphSystemValue::PositionX) | nv_turing_sph_bit(NvTuringSphSystemValue::VertexId);
  s.inputs.generic[0] = 1u << 12;   // attribute 3, X
  s.inputs.texture = uint64_t{1} << 39;   // texture 9, Q
  s.outputs.system = nv_turing_sph_bit(NvTuringSphSystemValue::PositionW) | nv_turing_sph_bit(NvTuringSphSystemValue::Barycentric2W);
  s.outputs.generic[3] = 1u << 31;  // attribute 31, W
  s.vmap.system = nv_turing_sph_bit(NvTuringSphSystemValue::VertexId);
  s.vmap.texture = 1;               // texture 0, S
  CHECK(nv_turing_sph_vtg(s, ArrayView<uint32_t>(w)));
  // Word 0: SPH_TYPE 4:0 = 1, VERSION 9:5 = 4, SHADER_TYPE 13:10 = GEOMETRY 4, DOES_GLOBAL_STORE 16, SASS_VERSION 20:17, STREAM_OUT_MASK 31:28.
  CHECK(w[0] == (1u | (4u << 5) | (4u << 10) | (1u << 16) | (0xau << 17) | (0x5u << 28)));
  CHECK(w[1] == (0x123450u | (0x21u << 24)));    // SHADER_LOCAL_MEMORY_LOW_SIZE 23:0, PER_PATCH_ATTRIBUTE_COUNT 31:24
  CHECK(w[2] == (0x10u | (3u << 24)));           // SHADER_LOCAL_MEMORY_HIGH_SIZE, THREADS_PER_INPUT_PRIMITIVE
  CHECK(w[3] == (7u << 24));                     // OUTPUT_TOPOLOGY 27:24
  CHECK(w[4] == (0x3ffu | (0x12u << 12) | (0x34u << 24)));
  CHECK(bit(w, 188));    // IMAP_POSITION_X
  CHECK(bit(w, 351));    // IMAP_VERTEX_ID
  CHECK(bit(w, 204));    // GENERIC_IMAP_X(3) = 192 + 12
  CHECK(bit(w, 391));    // TEX_IMAP_Q(9) = 355 + 36
  CHECK(bit(w, 431));    // OMAP_POSITION_W
  CHECK(bit(w, 639));    // OMAP_BARYCENTRIC2_W
  CHECK(bit(w, 559));    // GENERIC_OMAP_W(31) = 435 + 124
  CHECK(bit(w, 831));    // VMAP_VERTEX_ID
  CHECK(bit(w, 832));    // TEX_VMAP_S(0)
  // Nothing else in words 5 to 31.
  uint32_t map_bits = 0;
  for (uint32_t i = 5; i < 32; ++i) map_bits += static_cast<uint32_t>(__builtin_popcount(w[i]));
  CHECK(map_bits == 9);

  // Every map bit lands on its own header bit: all system values, generics and textures of all three maps.
  NvTuringSphVtg all;
  all.common.stage = NvTuringSphStage::Vertex;
  NvTuringSphMap* const maps[3] = {&all.inputs, &all.outputs, &all.vmap};
  for (NvTuringSphMap* m : maps) {
    m->system = (uint64_t{1} << kNvTuringSphSystemValues) - 1;
    for (uint32_t& g : m->generic) g = ~0u;
    m->texture = (uint64_t{1} << 40) - 1;
  }
  CHECK(nv_turing_sph_vtg(all, ArrayView<uint32_t>(w)));
  // Word 0 contributes SPH_TYPE (1 bit), VERSION 4 (1 bit), SHADER_TYPE 1 (1 bit).
  CHECK(popcount(w) == 3 + 3 * (kNvTuringSphSystemValues + 128 + 40));
  CHECK(bits(w, 880, 16) == 0);   // PADDING stays zero

  // Refusals zero the header.
  NvTuringSphVtg bad = s;
  bad.common.stage = NvTuringSphStage::Pixel;
  w[0] = 0x1234;
  CHECK(!nv_turing_sph_vtg(bad, ArrayView<uint32_t>(w)) && all_zero(w));
  bad = s;
  bad.common.output_topology = 2;
  CHECK(!nv_turing_sph_vtg(bad, ArrayView<uint32_t>(w)) && all_zero(w));
  bad = s;
  bad.common.sass_version = 16;
  CHECK(!nv_turing_sph_vtg(bad, ArrayView<uint32_t>(w)) && all_zero(w));
  bad = s;
  bad.common.local_memory_low_bytes = 1u << 24;
  CHECK(!nv_turing_sph_vtg(bad, ArrayView<uint32_t>(w)) && all_zero(w));
  bad = s;
  bad.common.max_output_vertex_count = 0x1000;
  CHECK(!nv_turing_sph_vtg(bad, ArrayView<uint32_t>(w)) && all_zero(w));
  bad = s;
  bad.outputs.texture = uint64_t{1} << 40;
  CHECK(!nv_turing_sph_vtg(bad, ArrayView<uint32_t>(w)) && all_zero(w));
  bad = s;
  bad.vmap.system = uint64_t{1} << kNvTuringSphSystemValues;
  CHECK(!nv_turing_sph_vtg(bad, ArrayView<uint32_t>(w)) && all_zero(w));
  bad = s;
  bad.common.stage = static_cast<NvTuringSphStage>(0);
  CHECK(!nv_turing_sph_vtg(bad, ArrayView<uint32_t>(w)) && all_zero(w));
  uint32_t short_view[31];
  CHECK(!nv_turing_sph_vtg(s, ArrayView<uint32_t>(short_view)));
}

void sph_ps() {
  uint32_t w[kNvTuringSphWords];
  NvTuringSphPs s;
  s.common.stage = NvTuringSphStage::Pixel;
  s.common.kills_pixels = true;
  s.common.mrt_enable = true;
  s.system_inputs = nv_turing_sph_bit(NvTuringSphSystemValue::PositionZ) | nv_turing_sph_bit(NvTuringSphSystemValue::VertexId);
  s.generic[5][2] = NvTuringSphInterpolation::Perspective;
  s.color[7] = NvTuringSphInterpolation::ScreenLinear;
  s.texture[9][3] = NvTuringSphInterpolation::Constant;
  s.barycentric[5] = NvTuringSphInterpolation::ScreenLinear;
  s.viewport_mask2 = NvTuringSphInterpolation::Perspective;
  s.target_outputs = 0x8000000f;   // target 0 RGBA, target 7 alpha
  s.depth_output = true;
  s.uses_inner_coverage = true;
  s.system_values_a_ext = 1u << 23;
  s.system_values_b_ext = 1u << 7;
  s.system_values_c_ext = 1u << 15;
  s.generic_ext[3] = 1u << 31;
  s.color_ext = 1u << 4;
  s.texture_ext = uint64_t{1} << 39;
  s.viewport_barycentric_ext = 1u << 7;
  CHECK(nv_turing_sph_ps(s, ArrayView<uint32_t>(w)));
  CHECK(w[0] == (2u | (4u << 5) | (5u << 10) | (1u << 14) | (1u << 15)));   // TYPE_02_PS, VERSION 4, PIXEL, MRT, KILLS_PIXELS
  CHECK(bit(w, 190) && bit(w, 479));            // IMAP_POSITION_Z, IMAP_VERTEX_ID
  CHECK(bits(w, 236, 2) == 2);                  // GENERIC_IMAP_Z(5) = 196 + 40
  CHECK(bits(w, 462, 2) == 3);                  // IMAP_COLOR_SPECULAR_ALPHA
  CHECK(bits(w, 558, 2) == 1);                  // TEX_IMAP_Q(9) = 486 + 72
  CHECK(bits(w, 574, 2) == 3);                  // IMAP_BARYCENTRIC2_W
  CHECK(bits(w, 562, 2) == 2);                  // IMAP_VIEWPORT_MASK2
  CHECK(bits(w, 576, 4) == 0xf && bit(w, 607)); // OMAP_RED..ALPHA(0), OMAP_ALPHA(7) = 579 + 28
  CHECK(bit(w, 609) && bit(w, 611) && !bit(w, 608) && !bit(w, 610));
  CHECK(bit(w, 663) && bit(w, 671) && bit(w, 823));   // A_EXT(23), B_EXT(7), C_EXT(15)
  CHECK(bit(w, 799));                           // GENERIC_IMAP_W_EXT(31) = 675 + 124
  CHECK(bit(w, 804));                           // IMAP_COLOR_SPECULAR_RED_EXT
  CHECK(bit(w, 863));                           // TEX_IMAP_Q_EXT(9) = 827 + 36
  CHECK(bit(w, 871));                           // IMAP_BARYCENTRIC2_W_EXT
  uint32_t map_bits = 0;
  for (uint32_t i = 5; i < 32; ++i) map_bits += static_cast<uint32_t>(__builtin_popcount(w[i]));
  // 2 inputs, modes 1+2+1+2+1 bits, 5 outputs, depth and inner coverage, 7 extension bits.
  CHECK(map_bits == 2 + 7 + 5 + 2 + 7);

  NvTuringSphPs bad = s;
  bad.system_inputs |= nv_turing_sph_bit(NvTuringSphSystemValue::ColorFrontDiffuseRed);   // a mode, not a bit, in the pixel header
  w[3] = 7;
  CHECK(!nv_turing_sph_ps(bad, ArrayView<uint32_t>(w)) && all_zero(w));
  bad = s;
  bad.system_inputs |= nv_turing_sph_bit(NvTuringSphSystemValue::Barycentric0);
  CHECK(!nv_turing_sph_ps(bad, ArrayView<uint32_t>(w)) && all_zero(w));
  bad = s;
  bad.common.stage = NvTuringSphStage::Vertex;
  CHECK(!nv_turing_sph_ps(bad, ArrayView<uint32_t>(w)) && all_zero(w));
  bad = s;
  bad.system_values_a_ext = 1u << 24;
  CHECK(!nv_turing_sph_ps(bad, ArrayView<uint32_t>(w)) && all_zero(w));
  bad = s;
  bad.texture_ext = uint64_t{1} << 40;
  CHECK(!nv_turing_sph_ps(bad, ArrayView<uint32_t>(w)) && all_zero(w));
  bad = s;
  bad.generic[0][0] = static_cast<NvTuringSphInterpolation>(4);
  CHECK(!nv_turing_sph_ps(bad, ArrayView<uint32_t>(w)) && all_zero(w));
  bad = s;
  bad.common.per_patch_attribute_count = 256;
  CHECK(!nv_turing_sph_ps(bad, ArrayView<uint32_t>(w)) && all_zero(w));
}

void pipeline_stages() {
  CHECK(nv_turing_program_prefetch(0) == 0);
  CHECK(nv_turing_program_prefetch(1) == 1);
  CHECK(nv_turing_program_prefetch(256) == 1);
  CHECK(nv_turing_program_prefetch(257) == 2);
  CHECK(nv_turing_program_prefetch(126 * 256 + 1) == 127);
  CHECK(nv_turing_program_prefetch(uint64_t{1} << 40) == 127);

  NvTuringPipelineStage st;
  st.slot = NvTuringPipelineSlot::Pixel;
  st.type = NvTuringPipelineType::Pixel;
  st.header_address = 0x12'3456'7880ull;
  st.registers = 0x1ff;
  st.binding_group = 4;
  st.code_bytes = 1000;   // 4 blocks of 256 bytes
  {
    const NvMemFifoChip chip = chip_of(0x164);
    uint32_t buffer[64];
    NvMemFifoPushWriter push(chip, ArrayView<uint32_t>(buffer));
    CHECK(nv_turing_bind_pipeline_stage(push, 0xc597, st));   // TURING_A: no SET_PIPELINE_PROGRAM_PREFETCH
    const Delivered want[] = {{0, 0x2140, 0x51}, {0, 0x214c, 0x1ff}, {0, 0x2150, 4}, {0, 0x2154, 0x12}, {0, 0x2158, 0x34567880}};
    expect(chip, push, want);
  }
  {
    const NvMemFifoChip chip = chip_of(0x172);
    uint32_t buffer[64];
    NvMemFifoPushWriter push(chip, ArrayView<uint32_t>(buffer));
    st.slot = NvTuringPipelineSlot::VertexB;
    st.type = NvTuringPipelineType::Vertex;
    CHECK(nv_turing_bind_pipeline_stage(push, 0xc797, st));   // AMPERE_B: prefetch at 0x201c + 64 * 1
    const Delivered want[] = {{0, 0x2040, 0x11}, {0, 0x204c, 0x1ff}, {0, 0x2050, 4}, {0, 0x2054, 0x12}, {0, 0x2058, 0x34567880},
                              {0, 0x205c, 4}};
    expect(chip, push, want);
    NvMemFifoPushWriter p2(chip, ArrayView<uint32_t>(buffer));
    NvTuringPipelineStage off = st;
    off.enable = false;
    off.header_address = 0x3;   // ignored for a disabled stage
    CHECK(nv_turing_bind_pipeline_stage(p2, 0xc797, off));
    const Delivered want2[] = {{0, 0x2040, 0}};
    expect(chip, p2, want2);
  }
  // Refusals.
  const NvMemFifoChip chip = chip_of(0x164);
  uint32_t buffer[64];
  NvMemFifoPushWriter push(chip, ArrayView<uint32_t>(buffer));
  NvTuringPipelineStage bad = st;
  bad.header_address = 0x1040;
  CHECK(!nv_turing_bind_pipeline_stage(push, 0xc597, bad));
  bad = st;
  bad.header_address = uint64_t{1} << 40;
  CHECK(!nv_turing_bind_pipeline_stage(push, 0xc597, bad));
  bad = st;
  bad.registers = 512;
  CHECK(!nv_turing_bind_pipeline_stage(push, 0xc597, bad));
  bad = st;
  bad.binding_group = 5;
  CHECK(!nv_turing_bind_pipeline_stage(push, 0xc597, bad));
  bad = st;
  bad.slot = static_cast<NvTuringPipelineSlot>(6);
  CHECK(!nv_turing_bind_pipeline_stage(push, 0xc597, bad));
  bad = st;
  bad.type = static_cast<NvTuringPipelineType>(6);
  CHECK(!nv_turing_bind_pipeline_stage(push, 0xc597, bad));
  CHECK(!nv_turing_bind_pipeline_stage(push, 0xc5c0, st));
  CHECK(push.size() == 0 && !push.failed());
  uint32_t tiny[4];
  NvMemFifoPushWriter short_push(chip, ArrayView<uint32_t>(tiny));
  CHECK(!nv_turing_bind_pipeline_stage(short_push, 0xc597, st));
  CHECK(short_push.size() == 0 && !short_push.failed());
}

void invalidation() {
  const NvMemFifoChip chip = chip_of(0x164);
  uint32_t buffer[16];
  NvMemFifoPushWriter push(chip, ArrayView<uint32_t>(buffer));
  CHECK(nv_turing_invalidate_instructions(push, 0xc597, false));   // INVALIDATE_SHADER_CACHES_NO_WFI 0x0da4 INSTRUCTION bit 0
  CHECK(nv_turing_invalidate_instructions(push, 0xc597, true));    // INVALIDATE_SHADER_CACHES 0x021c
  CHECK(nv_turing_invalidate_instructions(push, 0xc5c0, false));   // compute 0x1698
  CHECK(nv_turing_invalidate_instructions(push, 0xc5c0, true));    // compute 0x021c
  const Delivered want[] = {{0, 0x0da4, 1}, {0, 0x021c, 1}, {1, 0x1698, 1}, {1, 0x021c, 1}};
  expect(chip, push, want);
  NvMemFifoPushWriter p2(chip, ArrayView<uint32_t>(buffer));
  CHECK(!nv_turing_invalidate_instructions(p2, 0xc5b5, false));
  CHECK(p2.size() == 0);
}

void constant_buffers() {
  const NvMemFifoChip chip = chip_of(0x164);
  uint32_t buffer[64];
  NvMemFifoPushWriter push(chip, ArrayView<uint32_t>(buffer));
  CHECK(nv_turing_select_constant_buffer(push, 0xc597, 0x12'3456'7840ull, 0x10000));
  const uint32_t data[3] = {0x11111111, 0x22222222, 0x33333333};
  CHECK(nv_turing_load_constant_buffer(push, 0xc597, 0x100, ArrayView<const uint32_t>(data)));
  CHECK(nv_turing_bind_constant_buffer(push, 0xc597, 4, 15, true));
  CHECK(nv_turing_bind_constant_buffer(push, 0xc597, 0, 3, false));
  const Delivered want[] = {
      {0, 0x2380, 0x10000}, {0, 0x2384, 0x12}, {0, 0x2388, 0x34567840},       // SET_CONSTANT_BUFFER_SELECTOR_A..C
      {0, 0x238c, 0x100},                                                       // LOAD_CONSTANT_BUFFER_OFFSET
      {0, 0x2390, 0x11111111}, {0, 0x2390, 0x22222222}, {0, 0x2390, 0x33333333},
      {0, 0x2410 + 32 * 4, 1u | (15u << 4)},                                    // BIND_GROUP_CONSTANT_BUFFER(4) VALID, SHADER_SLOT 15
      {0, 0x2410, 3u << 4},
  };
  expect(chip, push, want);
  NvMemFifoPushWriter p2(chip, ArrayView<uint32_t>(buffer));
  CHECK(!nv_turing_select_constant_buffer(p2, 0xc597, 0x1020, 256));               // 32-byte aligned only
  CHECK(!nv_turing_select_constant_buffer(p2, 0xc597, uint64_t{1} << 40, 256));
  CHECK(!nv_turing_select_constant_buffer(p2, 0xc597, 0x1000, 0));
  CHECK(!nv_turing_select_constant_buffer(p2, 0xc597, 0x1000, 8));
  CHECK(!nv_turing_select_constant_buffer(p2, 0xc597, 0x1000, 0x10010));
  CHECK(!nv_turing_select_constant_buffer(p2, 0xc5c0, 0x1000, 256));
  CHECK(!nv_turing_load_constant_buffer(p2, 0xc597, 2, ArrayView<const uint32_t>(data)));
  CHECK(!nv_turing_load_constant_buffer(p2, 0xc597, 0, ArrayView<const uint32_t>(data, 0)));
  CHECK(!nv_turing_load_constant_buffer(p2, 0xc597, 0xfffc, ArrayView<const uint32_t>(data, 2)));   // past 64 KiB
  CHECK(!nv_turing_load_constant_buffer(p2, 0xc597, 0x10000, ArrayView<const uint32_t>(data, 1)));
  CHECK(!nv_turing_bind_constant_buffer(p2, 0xc597, 5, 0, true));
  CHECK(!nv_turing_bind_constant_buffer(p2, 0xc597, 0, 16, true));
  CHECK(p2.size() == 0 && !p2.failed());
  CHECK(nv_turing_load_constant_buffer(p2, 0xc597, 0xfffc, ArrayView<const uint32_t>(data, 1)));     // the last word fits
  uint32_t tiny[4];
  NvMemFifoPushWriter short_push(chip, ArrayView<uint32_t>(tiny));
  CHECK(!nv_turing_load_constant_buffer(short_push, 0xc597, 0, ArrayView<const uint32_t>(data)));
  CHECK(short_push.size() == 0 && !short_push.failed());
}

void bindless() {
  uint32_t h[4];
  // Turing to Ada: (address >> 4) in 44:0, (size >> 4) in 63:45.
  CHECK(nv_turing_bindless_constant_buffer(0xc597, 0x12'3456'7840ull, 0x1000, h));
  const uint64_t turing = (0x12'3456'7840ull >> 4) | (uint64_t{0x100} << 45);
  CHECK(h[0] == static_cast<uint32_t>(turing) && h[1] == static_cast<uint32_t>(turing >> 32) && h[2] == 0 && h[3] == 0);
  CHECK(nv_turing_bindless_constant_buffer(0xc9c0, 0x40, 0x10000, h));       // ADA_COMPUTE_A: the Turing form
  CHECK(h[0] == 4 && h[1] == (0x1000u << 13));
  // Hopper and later: (address >> 6) in 50:0, (size >> 4) in 63:51.
  CHECK(nv_turing_bindless_constant_buffer(0xcb97, 0x1'0000'0000'0040ull, 0x10000, h));
  const uint64_t hopper = (0x1'0000'0000'0040ull >> 6) | (uint64_t{0x1000} << 51);
  CHECK(h[0] == static_cast<uint32_t>(hopper) && h[1] == static_cast<uint32_t>(hopper >> 32));
  CHECK(nv_turing_bindless_constant_buffer(0xcec0, 0x80, 16, h));
  CHECK(h[0] == 2 && h[1] == (1u << 19));
  // Refusals zero the handle.
  CHECK(!nv_turing_bindless_constant_buffer(0xc597, 0x1020, 256, h) && h[0] == 0 && h[1] == 0);
  CHECK(!nv_turing_bindless_constant_buffer(0xc597, 0x1000, 0, h));
  CHECK(!nv_turing_bindless_constant_buffer(0xc597, 0x1000, 24, h));
  CHECK(!nv_turing_bindless_constant_buffer(0xc597, uint64_t{1} << 49, 256, h));    // address field 45 bits
  CHECK(nv_turing_bindless_constant_buffer(0xcb97, uint64_t{1} << 49, 256, h));     // Hopper reaches 2^57
  CHECK(!nv_turing_bindless_constant_buffer(0xcb97, uint64_t{1} << 57, 256, h));
  CHECK(!nv_turing_bindless_constant_buffer(0xcb97, 0x1000, 0x20000, h));           // 13-bit size field: 8192 units of 16 is too many
  CHECK(nv_turing_bindless_constant_buffer(0xcb97, 0x1000, 0x1fff0, h));
  CHECK(!nv_turing_bindless_constant_buffer(0xc5b5, 0x1000, 256, h));               // copy class
}

}  // namespace

int main() {
  sph_vtg();
  sph_ps();
  pipeline_stages();
  invalidation();
  constant_buffers();
  bindless();
  return nvturingtest::report("NvTuringShaderTest");
}
