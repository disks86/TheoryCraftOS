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

// The BCL and RCL builders (docs/Hardware/Broadcom/VideoCoreVIandVII.md 11.3, 11.4 and the section 16 workarounds). Each list is walked packet by
// packet with the decoder and compared with the order the document gives; field values are read back with the codec; golden bytes are worked by
// hand from the Packets companion. Every list is also run through the validator, cut short at every length, and built into every short buffer.
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <random>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/Broadcom/VideoCoreVIandVII/Vc6V3dControlLists.hpp"

using namespace hardware::vc6_v3d;
namespace cl = hardware::vc6_v3d::cl;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

struct Packet {
  uint16_t layout;
  uint32_t offset;
};
// Indexing past the end gives a packet no layout matches, so that a short list fails its checks instead of reading out of bounds.
struct Packets : std::vector<Packet> {
  using std::vector<Packet>::vector;
  const Packet& operator[](size_t i) const {
    static const Packet none{0xFFFF, 0};
    return i < size() ? std::vector<Packet>::operator[](i) : none;
  }
};

Packets walk(uint32_t version, cl::ListKind kind, ConstByteView bytes) {
  Packets out;
  uint64_t offset = 0;
  while (offset < bytes.size()) {
    cl::Decoded d;
    const cl::CodecError e = cl::decode(version, kind, ConstByteView(bytes.data() + offset, bytes.size() - offset), &d);
    if (e != cl::CodecError::None) {
      printf("  decode error %s at %llu\n", cl::codec_error_name(e), (unsigned long long)offset);
      out.push_back(Packet{0xFFFF, uint32_t(offset)});
      return out;
    }
    out.push_back(Packet{d.layout, uint32_t(offset)});
    offset += d.bytes + cl::trailing_bytes(d.layout, ConstByteView(bytes.data() + offset, d.bytes));
  }
  return out;
}

bool layouts_are(const Packets& got, std::initializer_list<uint16_t> want) {
  bool ok = got.size() == want.size();
  uint32_t i = 0;
  for (uint16_t w : want) {
    if (i >= got.size() || got[i].layout != w) {
      printf("  packet %u: %s, want %s\n", i, i < got.size() && got[i].layout < cl::kLayoutCount ? cl::kLayouts[got[i].layout].name : "-",
             cl::kLayouts[w].name);
      return false;
    }
    ++i;
  }
  if (!ok) printf("  %zu packets, want %zu\n", got.size(), want.size());
  return ok;
}

uint64_t field_at(ConstByteView list, const Packet& p, uint8_t id) {
  uint64_t v = ~uint64_t(0);
  if (p.layout >= cl::kLayoutCount || p.offset >= list.size()) return ~uint64_t(0) - 2;
  if (!cl::field_value(p.layout, ConstByteView(list.data() + p.offset, cl::layout_bytes(p.layout)), id, &v)) return ~uint64_t(0) - 1;
  return v;
}

uint32_t count_of(const Packets& packets, uint16_t layout) {
  uint32_t n = 0;
  for (const Packet& p : packets) n += p.layout == layout;
  return n;
}

uint32_t host_float_bits(float f) {
  uint32_t b;
  memcpy(&b, &f, 4);
  return b;
}

void test_float_helpers() {
  CHECK(float_bits_scaled(0, 0) == 0);
  CHECK(float_bits_scaled(245760, 0) == 0x48700000u);           // 960 * 256 = 1.875 * 2^17
  CHECK(float_bits_scaled(1920 * 256 * 256, 9) == 0x48700000u);  // the same as a half width in 1/256 pixel
  CHECK(float_bits_scaled(-1, 0) == 0xBF800000u);
  CHECK(float_bits_scaled(1, 9) == host_float_bits(1.0f / 512));
  CHECK(float_bits_scaled(int64_t(1) << 40, 0) == host_float_bits(1099511627776.0f));
  CHECK(float_bits_scaled(0x1000001, 0) == 0x4B800000u);   // 2^24 + 1 rounds to even (2^24)
  CHECK(float_bits_scaled(0x1000003, 0) == 0x4B800002u);   // 2^24 + 3 rounds up to 2^24 + 4
  std::mt19937_64 rng(5);
  for (uint32_t i = 0; i < 200000; ++i) {
    const int64_t n = int64_t(rng() >> (rng() % 64)) * ((rng() & 1) ? -1 : 1);
    const int64_t bounded = n % (int64_t(1) << 52);
    const uint32_t shift = uint32_t(rng() % 10);
    const float want = float(double(bounded) / double(uint64_t(1) << shift));
    if (float_bits_scaled(bounded, shift) != host_float_bits(want)) {
      printf("  %lld >> %u\n", (long long)bounded, shift);
      CHECK(false);
      break;
    }
  }
  CHECK(float_magnitude_below_hundredth(host_float_bits(0.005f)));
  CHECK(float_magnitude_below_hundredth(host_float_bits(-0.0099f)));
  CHECK(!float_magnitude_below_hundredth(host_float_bits(0.01f)));
  CHECK(!float_magnitude_below_hundredth(host_float_bits(-0.5f)));
  CHECK(float_magnitude_below_hundredth(0));
}

BinningFrame frame_1080p() {
  BinningFrame f;
  f.width = 1920;
  f.height = 1080;
  f.tiles.render_targets = 1;
  return f;
}

Draw triangle_draw() {
  Draw d;
  d.shader_state_address = 0x00104000;
  d.attribute_count = 1;
  d.vcm_binning = 4;
  d.vcm_rendering = 4;
  d.count = 3;
  return d;
}

void test_bcl_prefix_and_draws(uint32_t version) {
  std::vector<uint8_t> buf(4096);
  BinningListBuilder b(version, ByteView(buf.data(), buf.size()));
  CHECK(b.begin(frame_1080p()) == ControlListError::None);
  CHECK(b.tile().width == 64 && b.frame_tiles().tiles_x == 30 && b.frame_tiles().tiles_y == 17);
  const uint8_t* p = buf.data();
  if (version < 71) {
    // Tile Binning Mode Cfg 4.2: opcode 120; byte 1 initial block size 1 at bits 11:10 = 0x04; byte 2 zero (1 target, 32 bpp, no MSAA);
    // width - 1 = 1919 = 0x077f at bytes 5-6; height - 1 = 1079 = 0x0437 at bytes 7-8.
    const uint8_t want[9] = {120, 0x04, 0x00, 0x00, 0x00, 0x7F, 0x07, 0x37, 0x04};
    CHECK(memcmp(p, want, 9) == 0);
  } else {
    // 7.1: log2 tile width code 3 at bits 18:16 and height code 3 at 21:19: byte 2 = 3 | 3 << 3 = 0x1b.
    const uint8_t want[9] = {120, 0x04, 0x1B, 0x00, 0x00, 0x7F, 0x07, 0x37, 0x04};
    CHECK(memcmp(p, want, 9) == 0);
  }
  CHECK(p[9] == 19);                                                     // Flush VCD Cache
  CHECK(p[10] == 92 && p[11] == 0 && p[12] == 0 && p[13] == 0 && p[14] == 0);   // Occlusion Query Counter 0
  CHECK(p[15] == 6);                                                     // Start Tile Binning
  CHECK(b.written().size() == 16);

  const uint16_t cfg = version >= 71 ? cl::kCfgBitsV71 : cl::kCfgBitsV42;
  const uint8_t forward = version >= 71 ? uint8_t(cl::cfg_bits_v71::kEnableForwardFacingPrimitive) : uint8_t(cl::cfg_bits_v42::kEnableForwardFacingPrimitive);
  const uint8_t depth_fn = version >= 71 ? uint8_t(cl::cfg_bits_v71::kDepthTestFunction) : uint8_t(cl::cfg_bits_v42::kDepthTestFunction);
  CHECK(b.state(cfg, {{forward, 1}, {depth_fn, cl::compare_function::kLess}}) == ControlListError::None);
  CHECK(b.written().size() == 20);
  CHECK(b.state(cfg, {{forward, 1}, {depth_fn, cl::compare_function::kLess}}) == ControlListError::None);
  CHECK(b.written().size() == 20);   // unchanged: not emitted again
  CHECK(b.state(cfg, {{forward, 1}, {depth_fn, cl::compare_function::kLequal}}) == ControlListError::None);
  CHECK(b.written().size() == 24);
  // The occlusion query of the prefix is known: setting it to 0 again emits nothing.
  CHECK(b.state(cl::kOcclusionQueryCounter, {{cl::occlusion_query_counter::kAddress, 0}}) == ControlListError::None);
  CHECK(b.written().size() == 24);

  Viewport vp;
  vp.width_256 = 1920 * 256;
  vp.height_256 = 1080 * 256;
  vp.z_scale = host_float_bits(0.5f);
  vp.z_offset = host_float_bits(0.5f);
  CHECK(b.viewport(vp) == ControlListError::None);
  const uint64_t after_viewport = b.written().size();
  CHECK(b.viewport(vp) == ControlListError::None);
  CHECK(b.written().size() == after_viewport);

  CHECK(b.draw(triangle_draw()) == ControlListError::None);
  const uint64_t after_draw = b.written().size();
  CHECK(b.draw(triangle_draw()) == ControlListError::None);   // the same draw again: only the shader state and the primitive packet
  CHECK(b.written().size() - after_draw == cl::layout_bytes(cl::kGlShaderState) + cl::layout_bytes(cl::kVertexArrayPrims));
  Draw instanced = triangle_draw();
  instanced.instances = 5;
  instanced.base_instance = 2;
  CHECK(b.draw(instanced) == ControlListError::None);
  Draw indexed = triangle_draw();
  indexed.kind = DrawKind::Indexed;
  indexed.index_buffer_address = 0x00200000;
  indexed.index_buffer_size = 600;
  indexed.first = 12;
  indexed.count = 36;
  indexed.primitive_restart = true;
  CHECK(b.draw(indexed) == ControlListError::None);
  indexed.instances = 2;
  CHECK(b.draw(indexed) == ControlListError::None);
  Draw indirect = triangle_draw();
  indirect.kind = DrawKind::IndirectIndexed;
  indirect.index_buffer_address = 0x00200000;
  indirect.index_buffer_size = 600;
  indirect.indirect_address = 0x00300000;
  indirect.indirect_count = 4;
  indirect.indirect_stride = 20;
  CHECK(b.draw(indirect) == ControlListError::None);
  indirect.kind = DrawKind::IndirectArrays;
  indirect.indirect_stride = 16;
  CHECK(b.draw(indirect) == ControlListError::None);
  Draw empty = triangle_draw();
  empty.count = 0;
  const uint64_t before_empty = b.written().size();
  CHECK(b.draw(empty) == ControlListError::None && b.written().size() == before_empty);
  BinningEpilogue ep;
  CHECK(b.end(ep) == ControlListError::None);

  const ConstByteView list = b.written();
  CHECK(cl::check_control_list(version, cl::ListKind::Binning, list).error == cl::CodecError::None);
  const Packets packets = walk(version, cl::ListKind::Binning, list);
  const uint16_t tbm = version >= 71 ? cl::kTileBinningModeCfgV71 : cl::kTileBinningModeCfgV42;
  const uint16_t xy = version >= 71 ? cl::kClipperXyScalingV71 : cl::kClipperXyScalingV42;
  CHECK(layouts_are(packets, {tbm, cl::kFlushVcdCache, cl::kOcclusionQueryCounter, cl::kStartTileBinning, cfg, cfg, xy, cl::kViewportOffset,
                              cl::kClipperZScaleAndOffset, cl::kClipperZMinMaxClippingPlanes,
                              // first draw
                              cl::kVcmCacheSize, cl::kGlShaderState, cl::kBaseVertexBaseInstance, cl::kVertexArrayPrims,
                              // the same again
                              cl::kGlShaderState, cl::kVertexArrayPrims,
                              // instanced, base instance 2
                              cl::kGlShaderState, cl::kBaseVertexBaseInstance, cl::kVertexArrayInstancedPrims,
                              // indexed: base instance back to 0, the index buffer
                              cl::kGlShaderState, cl::kBaseVertexBaseInstance, cl::kIndexBufferSetup, cl::kIndexedPrimList,
                              cl::kGlShaderState, cl::kIndexedInstancedPrimList,
                              cl::kGlShaderState, cl::kIndirectIndexedInstancedPrimList,
                              cl::kGlShaderState, cl::kIndirectVertexArrayInstancedPrims,
                              // epilogue (no transform feedback, no query): TF specs disabled, Flush
                              cl::kTransformFeedbackSpecs, cl::kFlush}));
  if (packets.size() == 31) {
    // Clipper XY: half extents in 1/256 (4.2) or 1/64 (7.1) pixel.
    const float g = version >= 71 ? 64.0f : 256.0f;
    CHECK(field_at(list, packets[6], 0) == host_float_bits(540.0f * g));   // half height (field 0 in both layouts)
    CHECK(field_at(list, packets[6], 1) == host_float_bits(960.0f * g));
    CHECK(field_at(list, packets[7], cl::viewport_offset::kFineX) == 960 * 256 && field_at(list, packets[7], cl::viewport_offset::kCoarseX) == 0);
    CHECK(field_at(list, packets[7], cl::viewport_offset::kFineY) == 540 * 256);
    CHECK(field_at(list, packets[10], cl::vcm_cache_size::kNumberOf16VertexBatchesForBinning) == 4);
    CHECK(field_at(list, packets[11], cl::gl_shader_state::kAddress) == 0x00104000);
    CHECK(field_at(list, packets[11], cl::gl_shader_state::kNumberOfAttributeArrays) == 1);
    CHECK(field_at(list, packets[13], cl::vertex_array_prims::kLength) == 3);
    CHECK(field_at(list, packets[13], cl::vertex_array_prims::kMode) == cl::primitive::kTriangles);
    CHECK(field_at(list, packets[17], cl::base_vertex_base_instance::kBaseInstance) == 2);
    CHECK(field_at(list, packets[18], cl::vertex_array_instanced_prims::kNumberOfInstances) == 5);
    CHECK(field_at(list, packets[22], cl::indexed_prim_list::kIndexOffset) == 12);
    CHECK(field_at(list, packets[22], cl::indexed_prim_list::kIndexType) == 1);
    CHECK(field_at(list, packets[22], cl::indexed_prim_list::kEnablePrimitiveRestarts) == 1);
    CHECK(field_at(list, packets[21], cl::index_buffer_setup::kSize) == 600);
    CHECK(field_at(list, packets[26], cl::indirect_indexed_instanced_prim_list::kStrideInMultiplesOf4Bytes) == 5);
    CHECK(field_at(list, packets[28], cl::indirect_vertex_array_instanced_prims::kStrideInMultiplesOf4Bytes) == 4);
    CHECK(field_at(list, packets[29], cl::transform_feedback_specs::kEnable) == 0);
  }
  // After end() nothing more is accepted.
  CHECK(b.draw(triangle_draw()) == ControlListError::WrongOrder);
  CHECK(b.end(ep) == ControlListError::WrongOrder);
  CHECK(b.begin(frame_1080p()) == ControlListError::WrongOrder);
}

void test_bcl_viewport_rules() {
  std::vector<uint8_t> buf(4096);
  // A negative centre: x = -200 px, width 100 px -> centre -150 px = -38400 in 1/256 pixel: coarse floor(-38400 / 16384) = -3, fine 10752 (42 px).
  {
    BinningListBuilder b(42, ByteView(buf.data(), buf.size()));
    CHECK(b.begin(frame_1080p()) == ControlListError::None);
    Viewport vp;
    vp.x_256 = -200 * 256;
    vp.width_256 = 100 * 256;
    vp.y_256 = 10 * 256;
    vp.height_256 = -20 * 256;   // a flipped Y axis: the half height is negative, the centre at 0
    CHECK(b.viewport(vp) == ControlListError::None);
    const Packets packets = walk(42, cl::ListKind::Binning, b.written());
    CHECK(packets.size() == 8);
    if (packets.size() == 8) {
      CHECK(field_at(b.written(), packets[5], cl::viewport_offset::kCoarseX) == uint64_t(int64_t(-3)));
      CHECK(field_at(b.written(), packets[5], cl::viewport_offset::kFineX) == 10752);
      CHECK(field_at(b.written(), packets[5], cl::viewport_offset::kFineY) == 0 && field_at(b.written(), packets[5], cl::viewport_offset::kCoarseY) == 0);
      CHECK(field_at(b.written(), packets[4], cl::clipper_xy_scaling_v42::kViewportHalfHeightIn1256thOfPixel) == host_float_bits(-10.0f * 256));
    }
  }
  // 7.1: a Z scale below 0.01 uses the no-guard-band packet; switching back emits the guard-band one again even with the earlier values.
  {
    BinningListBuilder b(71, ByteView(buf.data(), buf.size()));
    CHECK(b.begin(frame_1080p()) == ControlListError::None);
    Viewport a;
    a.width_256 = 256 * 256;
    a.height_256 = 256 * 256;
    a.z_scale = host_float_bits(0.5f);
    Viewport tiny = a;
    tiny.z_scale = host_float_bits(0.005f);
    CHECK(b.viewport(a) == ControlListError::None);
    CHECK(b.viewport(tiny) == ControlListError::None);
    CHECK(b.viewport(a) == ControlListError::None);
    const Packets packets = walk(71, cl::ListKind::Binning, b.written());
    CHECK(count_of(packets, cl::kClipperZScaleAndOffset) == 2 && count_of(packets, cl::kClipperZScaleAndOffsetNoGuardbandV71) == 1);
    CHECK(count_of(packets, cl::kClipperXyScalingV71) == 1 && count_of(packets, cl::kViewportOffset) == 1);
  }
  // 4.2 never uses the 7.1-only packet.
  {
    BinningListBuilder b(42, ByteView(buf.data(), buf.size()));
    CHECK(b.begin(frame_1080p()) == ControlListError::None);
    Viewport tiny;
    tiny.width_256 = 256;
    tiny.height_256 = 256;
    tiny.z_scale = host_float_bits(0.001f);
    CHECK(b.viewport(tiny) == ControlListError::None);
    CHECK(count_of(walk(42, cl::ListKind::Binning, b.written()), cl::kClipperZScaleAndOffset) == 1);
  }
}

void test_bcl_keyed_state() {
  std::vector<uint8_t> buf(4096);
  BinningListBuilder b(42, ByteView(buf.data(), buf.size()));
  CHECK(b.begin(frame_1080p()) == ControlListError::None);
  namespace s = cl::stencil_cfg;
  const uint64_t base = b.written().size();
  CHECK(b.state(cl::kStencilCfg, {{s::kFrontConfig, 1}, {s::kStencilRefValue, 3}}) == ControlListError::None);
  CHECK(b.state(cl::kStencilCfg, {{s::kBackConfig, 1}, {s::kStencilRefValue, 4}}) == ControlListError::None);
  CHECK(b.state(cl::kStencilCfg, {{s::kFrontConfig, 1}, {s::kStencilRefValue, 3}}) == ControlListError::None);   // front unchanged
  const uint32_t stencil = cl::layout_bytes(cl::kStencilCfg);
  CHECK(b.written().size() - base == 2 * stencil);
  CHECK(b.state(cl::kStencilCfg, {{s::kFrontConfig, 1}, {s::kBackConfig, 1}, {s::kStencilRefValue, 7}}) == ControlListError::None);
  CHECK(b.state(cl::kStencilCfg, {{s::kFrontConfig, 1}, {s::kStencilRefValue, 3}}) == ControlListError::None);   // overwritten by both-faces
  CHECK(b.written().size() - base == 4 * stencil);
  // Blend Cfg per render-target mask.
  namespace bc = cl::blend_cfg_v42;
  const uint64_t blend_base = b.written().size();
  CHECK(b.state(cl::kBlendCfgV42, {{bc::kRenderTargetMask, 1}, {bc::kColorBlendSrcFactor, cl::blend_factor::kOne}}) == ControlListError::None);
  CHECK(b.state(cl::kBlendCfgV42, {{bc::kRenderTargetMask, 2}, {bc::kColorBlendSrcFactor, cl::blend_factor::kOne}}) == ControlListError::None);
  CHECK(b.state(cl::kBlendCfgV42, {{bc::kRenderTargetMask, 1}, {bc::kColorBlendSrcFactor, cl::blend_factor::kOne}}) == ControlListError::None);
  CHECK(b.written().size() - blend_base == 2 * cl::layout_bytes(cl::kBlendCfgV42));
  // Transform feedback buffers per buffer number.
  namespace tb = cl::transform_feedback_buffer;
  const uint64_t tf_base = b.written().size();
  CHECK(b.state(cl::kTransformFeedbackBuffer, {{tb::kBufferNumber, 0}, {tb::kBufferAddress, 0x1000}, {tb::kBufferSizeIn32BitWords, 64}}) == ControlListError::None);
  CHECK(b.state(cl::kTransformFeedbackBuffer, {{tb::kBufferNumber, 1}, {tb::kBufferAddress, 0x2000}, {tb::kBufferSizeIn32BitWords, 64}}) == ControlListError::None);
  CHECK(b.state(cl::kTransformFeedbackBuffer, {{tb::kBufferNumber, 0}, {tb::kBufferAddress, 0x1000}, {tb::kBufferSizeIn32BitWords, 64}}) == ControlListError::None);
  CHECK(b.written().size() - tf_base == 2 * cl::layout_bytes(cl::kTransformFeedbackBuffer));

  // Refusals: not per-draw state, packets draw() owns, a 7.1-only packet on 4.2, a value out of range (nothing written).
  const uint64_t before = b.written().size();
  CHECK(b.state(cl::kStoreTileBufferGeneral, {}) == ControlListError::NotStateLayout);
  CHECK(b.state(cl::kVcmCacheSize, {}) == ControlListError::NotStateLayout);
  CHECK(b.state(cl::kIndexBufferSetup, {}) == ControlListError::NotStateLayout);
  CHECK(b.state(cl::kCfgBitsV71, {}) == ControlListError::Encode && b.codec_error() == cl::CodecError::WrongVersion);
  CHECK(b.state(cl::kStencilCfg, {{s::kStencilRefValue, 256}}) == ControlListError::Encode && b.codec_error() == cl::CodecError::OutOfRange);
  CHECK(b.written().size() == before);
  CHECK(cl::check_control_list(42, cl::ListKind::Binning, b.written()).error == cl::CodecError::None);
}

void test_bcl_varyings_and_tf() {
  std::vector<uint8_t> buf(4096);
  BinningListBuilder b(42, ByteView(buf.data(), buf.size()));
  CHECK(b.begin(frame_1080p()) == ControlListError::None);
  const uint64_t base = b.written().size();
  uint32_t bits[12] = {};
  bits[0] = 0x1;   // varying 0
  CHECK(b.varying_flags(BinningListBuilder::VaryingFlags::FlatShade, ArrayView<const uint32_t>(bits, 1)) == ControlListError::None);
  CHECK(b.varying_flags(BinningListBuilder::VaryingFlags::FlatShade, ArrayView<const uint32_t>(bits, 1)) == ControlListError::None);
  CHECK(b.written().size() - base == 5);
  // Varying 0 and varying 30 (group 1, bit 6) and varying 100 (group 4, bit 4).
  bits[0] = 0x40000001u;
  bits[3] = 0x10;   // bit 100 = word 3 bit 4
  CHECK(b.varying_flags(BinningListBuilder::VaryingFlags::NonPerspective, ArrayView<const uint32_t>(bits, 4)) == ControlListError::None);
  memset(bits, 0, sizeof(bits));
  CHECK(b.varying_flags(BinningListBuilder::VaryingFlags::Centroid, ArrayView<const uint32_t>(bits, 12)) == ControlListError::None);
  CHECK(b.varying_flags(BinningListBuilder::VaryingFlags::Centroid, ArrayView<const uint32_t>(bits, 13)) == ControlListError::BadDraw);
  Packets packets = walk(42, cl::ListKind::Binning, b.written());
  CHECK(layouts_are(packets, {cl::kTileBinningModeCfgV42, cl::kFlushVcdCache, cl::kOcclusionQueryCounter, cl::kStartTileBinning, cl::kFlatShadeFlags,
                              cl::kNonPerspectiveFlags, cl::kNonPerspectiveFlags, cl::kNonPerspectiveFlags, cl::kZeroAllCentroidFlags}));
  if (packets.size() == 9) {
    namespace f = cl::non_perspective_flags;
    const ConstByteView l = b.written();
    CHECK(field_at(l, packets[4], cl::flat_shade_flags::kFlatShadeFlagsForVaryingsV024) == 1);
    CHECK(field_at(l, packets[4], cl::flat_shade_flags::kActionForFlatShadeFlagsOfHigherNumberedVaryings) == cl::varying_flags_action::kZeroed);
    CHECK(field_at(l, packets[5], f::kNonPerspectiveFlagsForVaryingsV024) == 1 && field_at(l, packets[5], f::kVaryingOffsetV0) == 0);
    CHECK(field_at(l, packets[5], f::kActionForNonPerspectiveFlagsOfLowerNumberedVaryings) == cl::varying_flags_action::kZeroed);
    CHECK(field_at(l, packets[6], f::kNonPerspectiveFlagsForVaryingsV024) == (1u << 6) && field_at(l, packets[6], f::kVaryingOffsetV0) == 1);
    CHECK(field_at(l, packets[6], f::kActionForNonPerspectiveFlagsOfHigherNumberedVaryings) == cl::varying_flags_action::kUnchanged);
    CHECK(field_at(l, packets[7], f::kNonPerspectiveFlagsForVaryingsV024) == (1u << 4) && field_at(l, packets[7], f::kVaryingOffsetV0) == 4);
  }

  // Transform feedback: GFXH-1559 on 4.2 refuses a first spec starting at value 8; 7.1 takes it.
  TransformFeedbackSpec specs[2] = {{8, 4, 0, 0}, {0, 2, 1, 0}};
  const uint64_t before = b.written().size();
  CHECK(b.transform_feedback(ArrayView<const TransformFeedbackSpec>(specs, 2)) == ControlListError::BadTransformFeedback);
  CHECK(b.written().size() == before);
  specs[0].first_value = 4;
  specs[1].count = 17;   // too many values: refused before anything is written
  CHECK(b.transform_feedback(ArrayView<const TransformFeedbackSpec>(specs, 2)) == ControlListError::Encode && b.written().size() == before);
  specs[1].count = 2;
  CHECK(b.transform_feedback(ArrayView<const TransformFeedbackSpec>(specs, 2)) == ControlListError::None);
  // Specs packet (74): enable bit 15 = byte 1 bit 7, count 2 -> 0x82; spec 0: first value 4, count 4 - 1 = 3 at bits 11:8; spec 1: 0, 1, buffer 1.
  const uint8_t* p = b.written().data() + before;
  CHECK(p[0] == 74 && p[1] == 0x82 && p[2] == 4 && p[3] == 0x03 && p[4] == 0 && p[5] == (0x01 | 0x10));
  TransformFeedbackSpec many[32] = {};
  CHECK(b.transform_feedback(ArrayView<const TransformFeedbackSpec>(many, 32)) == ControlListError::BadTransformFeedback);
  CHECK(b.transform_feedback_used());
  // With transform feedback used the epilogue needs the primitive counts address (32-byte aligned).
  BinningEpilogue ep;
  CHECK(b.end(ep) == ControlListError::Misaligned);
  ep.primitive_counts_address = 0x00400010;
  CHECK(b.end(ep) == ControlListError::Misaligned);
  ep.primitive_counts_address = 0x00400020;
  CHECK(b.end(ep) == ControlListError::None);
  packets = walk(42, cl::ListKind::Binning, b.written());
  CHECK(packets.size() >= 3 && packets[packets.size() - 3].layout == cl::kPrimitiveCountsFeedback &&
        packets[packets.size() - 2].layout == cl::kTransformFeedbackSpecs && packets.back().layout == cl::kFlush);
  CHECK(cl::check_control_list(42, cl::ListKind::Binning, b.written()).error == cl::CodecError::None);
  // A list cut inside the specs that follow the packet is refused by the validator.
  CHECK(cl::check_control_list(42, cl::ListKind::Binning, ConstByteView(b.written().data(), before + 3)).error == cl::CodecError::Truncated);
  {
    BinningListBuilder b71(71, ByteView(buf.data(), buf.size()));
    CHECK(b71.begin(frame_1080p()) == ControlListError::None);
    specs[0].first_value = 8;
    CHECK(b71.transform_feedback(ArrayView<const TransformFeedbackSpec>(specs, 2)) == ControlListError::None);
    CHECK(b71.transform_feedback(ArrayView<const TransformFeedbackSpec>()) == ControlListError::None);   // disable
    BinningEpilogue e71;
    e71.primitive_counts_address = 0x1000;
    CHECK(b71.end(e71) == ControlListError::None);
  }
}

void test_bcl_refusals() {
  std::vector<uint8_t> buf(4096);
  {
    BinningListBuilder b(41, ByteView(buf.data(), buf.size()));
    CHECK(b.begin(frame_1080p()) == ControlListError::UnsupportedVersion);
  }
  BinningListBuilder b(42, ByteView(buf.data(), buf.size()));
  CHECK(b.state(cl::kPointSize, {}) == ControlListError::WrongOrder);
  CHECK(b.draw(triangle_draw()) == ControlListError::WrongOrder);
  CHECK(b.end(BinningEpilogue{}) == ControlListError::WrongOrder);
  BinningFrame bad = frame_1080p();
  bad.width = 4097;   // above the 4.2 framebuffer
  CHECK(b.begin(bad) == ControlListError::BadFrame);
  bad = frame_1080p();
  bad.layers = 0;
  CHECK(b.begin(bad) == ControlListError::BadFrame);
  bad.layers = 257;
  CHECK(b.begin(bad) == ControlListError::BadFrame);
  bad = frame_1080p();
  bad.tiles.msaa = bad.tiles.double_buffer = true;
  CHECK(b.begin(bad) == ControlListError::BadFrame);
  BinningFrame layered = frame_1080p();
  layered.layers = 6;
  CHECK(b.begin(layered) == ControlListError::None);
  CHECK(buf[0] == 119 && buf[1] == 5 && buf[2] == 120);   // Number of Layers (6 - 1) before the binning mode
  Draw d = triangle_draw();
  d.shader_state_address = 0x00104010;
  CHECK(b.draw(d) == ControlListError::Misaligned);
  d = triangle_draw();
  d.kind = DrawKind::Indexed;
  d.index_bytes = 3;
  CHECK(b.draw(d) == ControlListError::BadDraw);
  d.index_bytes = 4;
  d.first = 6;
  CHECK(b.draw(d) == ControlListError::Misaligned);
  d = triangle_draw();
  d.kind = DrawKind::IndirectArrays;
  d.indirect_count = 1;
  d.indirect_stride = 1024;
  CHECK(b.draw(d) == ControlListError::Misaligned);
  d.indirect_stride = 6;
  CHECK(b.draw(d) == ControlListError::Misaligned);
  d = triangle_draw();
  d.vcm_rendering = 1;   // GFXH-1744
  CHECK(b.draw(d) == ControlListError::BadDraw);
  d = triangle_draw();
  d.mode = 7;   // not a Primitive value
  CHECK(b.draw(d) == ControlListError::Encode && b.codec_error() == cl::CodecError::NotInEnumeration);
  d = triangle_draw();
  d.attribute_count = 32;
  CHECK(b.draw(d) == ControlListError::Encode);

  // Every short buffer: the build stops with ShortBuffer and never writes past the buffer (ASan watches the vector).
  uint32_t full = 0;
  for (uint32_t room = 0; room < 512; ++room) {
    std::vector<uint8_t> small(room);
    BinningListBuilder s(71, ByteView(small.data(), room));
    ControlListError e = s.begin(frame_1080p());
    Viewport vp;
    vp.width_256 = vp.height_256 = 256 * 64;
    if (e == ControlListError::None) e = s.viewport(vp);
    if (e == ControlListError::None) e = s.draw(triangle_draw());
    if (e == ControlListError::None) e = s.end(BinningEpilogue{});
    if (e == ControlListError::None) {
      full = room;
      CHECK(cl::check_control_list(71, cl::ListKind::Binning, s.written()).error == cl::CodecError::None);
      break;
    }
    CHECK(e == ControlListError::Encode && s.codec_error() == cl::CodecError::ShortBuffer);
  }
  CHECK(full != 0);
  CHECK(control_list_error_name(ControlListError::BadDraw)[0] != '?' && control_list_error_name(static_cast<ControlListError>(77))[0] == '?');
}

// ---- RCL

RenderingFrame frame_rcl(uint32_t width, uint32_t height) {
  RenderingFrame f;
  f.width = width;
  f.height = height;
  f.tiles.render_targets = 1;
  f.targets[0].internal_type = cl::internal_type::k8;
  f.targets[0].type_clamp = cl::render_target_type_clamp::k8;
  f.targets[0].clear = true;
  f.targets[0].clear_color[0] = 0xFF336699u;
  f.tile_allocation_address = 0x00100000;
  f.store_count = 1;
  f.stores[0].buffer = TileBuffer::Rt0;
  f.stores[0].address = 0x00800000;
  f.stores[0].memory_format = cl::memory_format::kUifXor;
  f.stores[0].height_in_ub_or_stride = 34;
  return f;
}

void test_rcl_basic(uint32_t version) {
  std::vector<uint8_t> rcl(4096), sub(1024);
  RenderingResult r;
  const RenderingFrame f = frame_rcl(1920, 1080);
  CHECK(build_rendering_list(version, f, ByteView(rcl.data(), rcl.size()), ByteView(sub.data(), sub.size()), 0x00200000, &r) == ControlListError::None);
  CHECK(r.tile.width == 64 && r.frame.tiles_x == 30 && r.frame.tiles_y == 17 && !r.early_z_disabled && !r.early_depth_stencil_clear);
  const ConstByteView list(rcl.data(), r.rcl_bytes);
  const ConstByteView sublist(sub.data(), r.sublist_bytes);
  CHECK(cl::check_control_list(version, cl::ListKind::Rendering, list).error == cl::CodecError::None);
  // Set InstanceID is a binning-list packet in the Packets companion, but 11.4 puts it in the generic tile list: checked as either kind.
  CHECK(cl::check_control_list(version, cl::ListKind::Either, sublist).error == cl::CodecError::None);
  const Packets packets = walk(version, cl::ListKind::Rendering, list);
  const bool v71 = version >= 71;
  const uint16_t clear = v71 ? cl::kClearRenderTargetsV71 : cl::kClearTileBuffersV42;
  std::vector<uint16_t> want;
  if (v71) {
    want = {cl::kTileRenderingModeCfgCommonV71, cl::kTileRenderingModeCfgRenderTargetPart1V71, cl::kTileRenderingModeCfgZsClearValuesV71};
  } else {
    want = {cl::kTileRenderingModeCfgCommonV42, cl::kTileRenderingModeCfgClearColorsPart1V42, cl::kTileRenderingModeCfgColorV42,
            cl::kTileRenderingModeCfgZsClearValuesV42};
  }
  for (uint16_t l : {cl::kTileListInitialBlockSize, cl::kMulticoreRenderingTileListSetBase, cl::kMulticoreRenderingSupertileCfg, cl::kTileCoordinates,
                     cl::kEndOfLoads, cl::kStoreTileBufferGeneral, clear, cl::kEndOfTileMarker, cl::kEndOfLoads, cl::kStoreTileBufferGeneral,
                     cl::kEndOfTileMarker, cl::kFlushVcdCache, cl::kStartAddressOfGenericTileList})
    want.push_back(l);
  const uint32_t supertiles = r.frame.frame_width_supertiles * r.frame.frame_height_supertiles;
  CHECK(r.supertiles == supertiles && supertiles > 0);
  for (uint32_t i = 0; i < supertiles; ++i) want.push_back(cl::kSupertileCoordinates);
  want.push_back(cl::kEndOfRendering);
  bool same = packets.size() == want.size();
  for (uint32_t i = 0; same && i < want.size(); ++i) same = packets[i].layout == want[i];
  CHECK(same);
  if (!same) {
    for (uint32_t i = 0; i < packets.size() && i < 24; ++i) printf("  %u %s\n", i, packets[i].layout < cl::kLayoutCount ? cl::kLayouts[packets[i].layout].name : "?");
  }
  if (same) {
    const uint32_t first = v71 ? 3 : 4;
    const Packet& base = packets[first + 1];
    CHECK(field_at(list, base, cl::multicore_rendering_tile_list_set_base::kAddress) == 0x00100000);
    const Packet& st = packets[first + 2];
    CHECK(field_at(list, st, cl::multicore_rendering_supertile_cfg::kTotalFrameWidthInTiles) == 30);
    CHECK(field_at(list, st, cl::multicore_rendering_supertile_cfg::kTotalFrameHeightInTiles) == 17);
    CHECK(field_at(list, st, cl::multicore_rendering_supertile_cfg::kSupertileWidthInTiles) == r.frame.supertile_width);
    CHECK(field_at(list, st, cl::multicore_rendering_supertile_cfg::kNumberOfBinTileLists) == 1);
    CHECK(field_at(list, packets[first + 5], cl::store_tile_buffer_general::kBufferToStore) == 8);   // dummy store: NONE
    if (!v71) {
      CHECK(field_at(list, packets[first + 6], cl::clear_tile_buffers_v42::kClearAllRenderTargets) == 1);
      CHECK(field_at(list, packets[first + 6], cl::clear_tile_buffers_v42::kClearZStencilBuffer) == 1);   // no early Z/S clear in use
      CHECK(field_at(list, packets[1], cl::tile_rendering_mode_cfg_clear_colors_part1_v42::kClearColorLow32Bits) == 0xFF336699u);
    } else {
      // One 32 bpp target: stride 64 * 1 / 2 = 32, base 0.
      CHECK(field_at(list, packets[1], cl::tile_rendering_mode_cfg_render_target_part1_v71::kStride) == 32);
      CHECK(field_at(list, packets[1], cl::tile_rendering_mode_cfg_render_target_part1_v71::kBaseAddress) == 0);
      CHECK(field_at(list, packets[1], cl::tile_rendering_mode_cfg_render_target_part1_v71::kClearColorLowBits) == 0xFF336699u);
      CHECK(field_at(list, packets[0], cl::tile_rendering_mode_cfg_common_v71::kDepthBufferDisable) == 1);
      CHECK(field_at(list, packets[0], cl::tile_rendering_mode_cfg_common_v71::kLog2TileWidth) == 3);
    }
    const Packet& gen = packets[first + 12];
    CHECK(field_at(list, gen, cl::start_address_of_generic_tile_list::kStart) == 0x00200000);
    CHECK(field_at(list, gen, cl::start_address_of_generic_tile_list::kEnd) == 0x00200000 + r.sublist_bytes);
    CHECK(field_at(list, packets[first + 13], cl::supertile_coordinates::kColumnNumberInSupertiles) == 0);
    CHECK(field_at(list, packets[first + 14], cl::supertile_coordinates::kColumnNumberInSupertiles) == (r.frame.frame_width_supertiles > 1 ? 1 : 0));
  }
  const Packets subs = walk(version, cl::ListKind::Either, sublist);
  CHECK(layouts_are(subs, {cl::kTileCoordinatesImplicit, cl::kEndOfLoads, cl::kPrimListFormat, cl::kSetInstanceid, cl::kBranchToImplicitTileList,
                           cl::kStoreTileBufferGeneral, clear, cl::kEndOfTileMarker, cl::kReturnFromSubList}));
  if (subs.size() == 9) {
    CHECK(field_at(sublist, subs[2], cl::prim_list_format::kPrimitiveType) == 2);
    CHECK(field_at(sublist, subs[5], cl::store_tile_buffer_general::kAddress) == 0x00800000);
    CHECK(field_at(sublist, subs[5], cl::store_tile_buffer_general::kMemoryFormat) == cl::memory_format::kUifXor);
    CHECK(field_at(sublist, subs[5], cl::store_tile_buffer_general::kHeightInUbOrStride) == 34);
    CHECK(field_at(sublist, subs[5], cl::store_tile_buffer_general::kClearBufferBeingStored) == 0);   // GFXH-1689
  }
  // Every truncated prefix of the list is refused by the validator or stops at a packet boundary.
  for (uint64_t cut = 1; cut < list.size(); ++cut) {
    const cl::ListCheck c = cl::check_control_list(version, cl::ListKind::Rendering, ConstByteView(list.data(), cut));
    CHECK(c.error == cl::CodecError::None || c.error == cl::CodecError::Truncated);
  }
}

void test_rcl_depth_rules() {
  std::vector<uint8_t> rcl(8192), sub(2048);
  RenderingResult r;
  // Both aspects cleared, nothing loaded: the early depth/stencil clear, and Clear Tile Buffers without Z/S (GFXH-1689).
  RenderingFrame f = frame_rcl(1920, 1080);
  f.has_depth = f.has_stencil = true;
  f.clear_depth = f.clear_stencil = true;
  f.stencil_clear = 0x80;
  f.depth_clear = 0x3F000000u;
  CHECK(build_rendering_list(42, f, ByteView(rcl.data(), rcl.size()), ByteView(sub.data(), sub.size()), 0x200000, &r) == ControlListError::None);
  CHECK(r.early_depth_stencil_clear && !r.depth_stencil_clear_dropped);
  Packets p = walk(42, cl::ListKind::Rendering, ConstByteView(rcl.data(), r.rcl_bytes));
  CHECK(field_at(ConstByteView(rcl.data(), r.rcl_bytes), p[0], cl::tile_rendering_mode_cfg_common_v42::kEarlyDepthStencilClear) == 1);
  CHECK(p.size() > 10 && p[3].layout == cl::kTileRenderingModeCfgZsClearValuesV42);
  if (p.size() > 10) {
    CHECK(field_at(ConstByteView(rcl.data(), r.rcl_bytes), p[3], cl::tile_rendering_mode_cfg_zs_clear_values_v42::kZClearValue) == 0x3F000000u);
    CHECK(field_at(ConstByteView(rcl.data(), r.rcl_bytes), p[3], cl::tile_rendering_mode_cfg_zs_clear_values_v42::kStencilClearValue) == 0x80);
    CHECK(p[10].layout == cl::kClearTileBuffersV42 &&
          field_at(ConstByteView(rcl.data(), r.rcl_bytes), p[10], cl::clear_tile_buffers_v42::kClearZStencilBuffer) == 0);
  }
  // GFXH-1461: depth cleared, stencil loaded: the clear is dropped (the caller draws it) and no early clear.
  f.clear_stencil = false;
  f.load_count = 1;
  f.loads[0].buffer = TileBuffer::Stencil;
  f.loads[0].address = 0x00900000;
  f.loads[0].image_format = cl::output_image_format::kS8;
  CHECK(build_rendering_list(42, f, ByteView(rcl.data(), rcl.size()), ByteView(sub.data(), sub.size()), 0x200000, &r) == ControlListError::None);
  CHECK(r.depth_stencil_clear_dropped && !r.early_depth_stencil_clear);
  // A loaded buffer cannot also be cleared.
  f.loads[0].buffer = TileBuffer::ZStencil;
  CHECK(build_rendering_list(42, f, ByteView(rcl.data(), rcl.size()), ByteView(sub.data(), sub.size()), 0x200000, &r) == ControlListError::BadLoadStore);
  f.loads[0].buffer = TileBuffer::Rt0;   // RT0 is cleared
  CHECK(build_rendering_list(42, f, ByteView(rcl.data(), rcl.size()), ByteView(sub.data(), sub.size()), 0x200000, &r) == ControlListError::BadLoadStore);

  // GFXH-1918 (4.2): an odd width, or MSAA with a 16-bit depth load, disables early Z; 7.1 keeps it.
  RenderingFrame odd = frame_rcl(1919, 1080);
  CHECK(build_rendering_list(42, odd, ByteView(rcl.data(), rcl.size()), ByteView(sub.data(), sub.size()), 0x200000, &r) == ControlListError::None);
  CHECK(r.early_z_disabled);
  CHECK(field_at(ConstByteView(rcl.data(), r.rcl_bytes), walk(42, cl::ListKind::Rendering, ConstByteView(rcl.data(), r.rcl_bytes))[0],
                 cl::tile_rendering_mode_cfg_common_v42::kEarlyZDisable) == 1);
  CHECK(build_rendering_list(71, odd, ByteView(rcl.data(), rcl.size()), ByteView(sub.data(), sub.size()), 0x200000, &r) == ControlListError::None);
  CHECK(!r.early_z_disabled);
  RenderingFrame ms = frame_rcl(1920, 1080);
  ms.tiles.msaa = true;
  ms.has_depth = true;
  ms.load_count = 1;
  ms.loads[0].buffer = TileBuffer::Z;
  ms.loads[0].address = 0x00A00000;
  ms.loads[0].image_format = cl::output_image_format::kD16;
  ms.loads[0].decimate = cl::decimate_mode::kAllSamples;
  CHECK(build_rendering_list(42, ms, ByteView(rcl.data(), rcl.size()), ByteView(sub.data(), sub.size()), 0x200000, &r) == ControlListError::None);
  CHECK(r.early_z_disabled && r.tile.width == 32 && r.tile.height == 32);   // MSAA: two entries down the table
  ms.loads[0].image_format = cl::output_image_format::kD24s8;
  CHECK(build_rendering_list(42, ms, ByteView(rcl.data(), rcl.size()), ByteView(sub.data(), sub.size()), 0x200000, &r) == ControlListError::None);
  CHECK(!r.early_z_disabled);
  ms.early_z = false;
  CHECK(build_rendering_list(42, ms, ByteView(rcl.data(), rcl.size()), ByteView(sub.data(), sub.size()), 0x200000, &r) == ControlListError::None);
  CHECK(r.early_z_disabled);
  // A 4x resolve is a store; as a load it is refused.
  ms.loads[0].decimate = cl::decimate_mode::k4x;
  CHECK(build_rendering_list(42, ms, ByteView(rcl.data(), rcl.size()), ByteView(sub.data(), sub.size()), 0x200000, &r) == ControlListError::BadLoadStore);
}

void test_rcl_targets_and_layers() {
  std::vector<uint8_t> rcl(16384), sub(4096);
  RenderingResult r;
  // 7.1, two targets (64 bpp then 32 bpp): tile 64x32? The colour bytes are 8 + 4 = 12 per pixel: 64x64 -> 48 KiB > 32 KiB; 64x32 -> 24 KiB fits
  // with the auxiliary depth (4 bytes x 2048 = 8 KiB). Target 1's base = 32 rows x stride 64 / 8 = 256, its stride 64 * 1 / 2 = 32.
  RenderingFrame f = frame_rcl(800, 600);
  f.tiles.render_targets = 2;
  f.tiles.bpp[0] = InternalBpp::Bpp64;
  f.targets[0].type_clamp = cl::render_target_type_clamp::k16f;
  f.targets[0].clear_color[1] = 0x12345678u;
  f.targets[0].clear_color[2] = 0xAB;
  f.targets[1].clear = false;
  f.store_count = 2;
  f.stores[1].buffer = TileBuffer::Rt1;
  f.stores[1].address = 0x00C00000;
  CHECK(build_rendering_list(71, f, ByteView(rcl.data(), rcl.size()), ByteView(sub.data(), sub.size()), 0x200000, &r) == ControlListError::None);
  CHECK(r.tile.width == 64 && r.tile.height == 32);
  const ConstByteView list(rcl.data(), r.rcl_bytes);
  Packets p = walk(71, cl::ListKind::Rendering, list);
  CHECK(p.size() > 5 && p[1].layout == cl::kTileRenderingModeCfgRenderTargetPart1V71 && p[2].layout == cl::kTileRenderingModeCfgRenderTargetPart2V71 &&
        p[3].layout == cl::kTileRenderingModeCfgRenderTargetPart1V71 && p[4].layout == cl::kTileRenderingModeCfgZsClearValuesV71);
  if (p.size() > 5) {
    namespace c1 = cl::tile_rendering_mode_cfg_render_target_part1_v71;
    CHECK(field_at(list, p[1], c1::kStride) == 64 && field_at(list, p[1], c1::kBaseAddress) == 0 && field_at(list, p[1], c1::kInternalBpp) == 1);
    CHECK(field_at(list, p[1], c1::kInternalTypeAndClamping) == cl::render_target_type_clamp::k16f);
    CHECK(field_at(list, p[2], cl::tile_rendering_mode_cfg_render_target_part2_v71::kClearColorMidBits) == (0x12345678ull | (0xABull << 32)));
    CHECK(field_at(list, p[3], c1::kStride) == 32 && field_at(list, p[3], c1::kBaseAddress) == 256 && field_at(list, p[3], c1::kRenderTargetNumber) == 1);
    CHECK(field_at(list, p[0], cl::tile_rendering_mode_cfg_common_v71::kNumberOfRenderTargets) == 2);
  }
  // A depth-only pass on 7.1: render target 0 as a 32 bpp 8-bit target nothing stores ("invalid", 32, does not fit the 5-bit field).
  RenderingFrame depth_only = frame_rcl(640, 480);
  depth_only.tiles.render_targets = 0;
  depth_only.targets[0].clear = false;
  depth_only.has_depth = true;
  depth_only.clear_depth = true;
  depth_only.stores[0].buffer = TileBuffer::Z;
  depth_only.stores[0].image_format = cl::output_image_format::kD24s8;
  {
    const ControlListError e = build_rendering_list(71, depth_only, ByteView(rcl.data(), rcl.size()), ByteView(sub.data(), sub.size()), 0x200000, &r);
    if (e != ControlListError::None) printf("  depth only: %s (%s)\n", control_list_error_name(e), cl::codec_error_name(r.codec_error));
    CHECK(e == ControlListError::None);
  }
  p = walk(71, cl::ListKind::Rendering, ConstByteView(rcl.data(), r.rcl_bytes));
  CHECK(field_at(ConstByteView(rcl.data(), r.rcl_bytes), p[1], cl::tile_rendering_mode_cfg_render_target_part1_v71::kInternalTypeAndClamping) ==
        cl::render_target_type_clamp::k8);
  CHECK(r.early_depth_stencil_clear);
  // The generic list has no clear packet (no colour target is cleared; Z/S by the early clear).
  CHECK(count_of(walk(71, cl::ListKind::Either, ConstByteView(sub.data(), r.sublist_bytes)), cl::kClearRenderTargetsV71) == 0);
  // A store of a render target the frame does not have.
  depth_only.stores[0].buffer = TileBuffer::Rt0;
  CHECK(build_rendering_list(71, depth_only, ByteView(rcl.data(), rcl.size()), ByteView(sub.data(), sub.size()), 0x200000, &r) == ControlListError::BadLoadStore);
  depth_only.stores[0].buffer = TileBuffer::Stencil;   // no stencil
  CHECK(build_rendering_list(71, depth_only, ByteView(rcl.data(), rcl.size()), ByteView(sub.data(), sub.size()), 0x200000, &r) == ControlListError::BadLoadStore);

  // 4.2, 128 bpp: Part1, Part2, Part3; and a 32 bpp UIF target with a padded height 15 blocks above the frame gets Part3 with it.
  RenderingFrame wide = frame_rcl(256, 256);
  wide.tiles.render_targets = 2;
  wide.tiles.bpp[0] = InternalBpp::Bpp128;
  wide.targets[0].clear_color[3] = 0xDEADBEEFu;
  wide.targets[1].uif = true;
  wide.targets[1].uif_block_height = 16;
  wide.targets[1].padded_height_ub = 16 + 15;   // the frame is 256 / 16 = 16 blocks high
  CHECK(build_rendering_list(42, wide, ByteView(rcl.data(), rcl.size()), ByteView(sub.data(), sub.size()), 0x200000, &r) == ControlListError::None);
  const ConstByteView wl(rcl.data(), r.rcl_bytes);
  p = walk(42, cl::ListKind::Rendering, wl);
  CHECK(p.size() >= 7 && layouts_are(Packets(p.begin(), p.begin() + 7),
                    {cl::kTileRenderingModeCfgCommonV42, cl::kTileRenderingModeCfgClearColorsPart1V42, cl::kTileRenderingModeCfgClearColorsPart2V42,
                     cl::kTileRenderingModeCfgClearColorsPart3V42, cl::kTileRenderingModeCfgClearColorsPart1V42,
                     cl::kTileRenderingModeCfgClearColorsPart3V42, cl::kTileRenderingModeCfgColorV42}));
  CHECK(field_at(wl, p[3], cl::tile_rendering_mode_cfg_clear_colors_part3_v42::kClearColorHigh16Bits) == 0xDEAD);
  CHECK(field_at(wl, p[3], cl::tile_rendering_mode_cfg_clear_colors_part3_v42::kUifPaddedHeightInUifBlocks) == 0);
  CHECK(field_at(wl, p[5], cl::tile_rendering_mode_cfg_clear_colors_part3_v42::kUifPaddedHeightInUifBlocks) == 31);
  CHECK(field_at(wl, p[5], cl::tile_rendering_mode_cfg_clear_colors_part3_v42::kRenderTargetNumber) == 1);
  CHECK(field_at(wl, p[6], cl::tile_rendering_mode_cfg_color_v42::kRenderTarget0InternalBpp) == 2);
  CHECK(field_at(wl, p[0], cl::tile_rendering_mode_cfg_common_v42::kMaximumBppOfAllRenderTargets) == 2);
  wide.targets[1].padded_height_ub = 16 + 14;   // one block short: no Part3 for it
  CHECK(build_rendering_list(42, wide, ByteView(rcl.data(), rcl.size()), ByteView(sub.data(), sub.size()), 0x200000, &r) == ControlListError::None);
  CHECK(count_of(walk(42, cl::ListKind::Rendering, ConstByteView(rcl.data(), r.rcl_bytes)), cl::kTileRenderingModeCfgClearColorsPart3V42) == 1);

  // Three layers: three tile list bases 30 x 17 x 128 bytes apart, three generic lists with the store address stepping by the layer stride.
  RenderingFrame layered = frame_rcl(1920, 1080);
  layered.layers = 3;
  layered.stores[0].layer_stride = 0x00100000;
  CHECK(build_rendering_list(42, layered, ByteView(rcl.data(), rcl.size()), ByteView(sub.data(), sub.size()), 0x200000, &r) == ControlListError::None);
  const ConstByteView ll(rcl.data(), r.rcl_bytes);
  p = walk(42, cl::ListKind::Rendering, ll);
  CHECK(count_of(p, cl::kMulticoreRenderingTileListSetBase) == 3 && count_of(p, cl::kStartAddressOfGenericTileList) == 3);
  uint32_t layer = 0;
  uint64_t previous_end = 0x200000;
  for (const Packet& q : p) {
    if (q.layout == cl::kMulticoreRenderingTileListSetBase)
      CHECK(field_at(ll, q, cl::multicore_rendering_tile_list_set_base::kAddress) == 0x00100000 + layer * 30 * 17 * 128);
    if (q.layout == cl::kStartAddressOfGenericTileList) {
      const uint64_t start = field_at(ll, q, cl::start_address_of_generic_tile_list::kStart);
      CHECK(start == previous_end);
      previous_end = field_at(ll, q, cl::start_address_of_generic_tile_list::kEnd);
      ++layer;
    }
  }
  const Packets subs = walk(42, cl::ListKind::Either, ConstByteView(sub.data(), r.sublist_bytes));
  uint32_t store = 0;
  for (const Packet& q : subs)
    if (q.layout == cl::kStoreTileBufferGeneral)
      CHECK(field_at(ConstByteView(sub.data(), r.sublist_bytes), q, cl::store_tile_buffer_general::kAddress) == 0x00800000u + 0x00100000u * store++);
  CHECK(store == 3);
  // A layer whose address passes 4 GiB.
  layered.stores[0].address = 0xFFF00000u;
  CHECK(build_rendering_list(42, layered, ByteView(rcl.data(), rcl.size()), ByteView(sub.data(), sub.size()), 0x200000, &r) == ControlListError::BadLoadStore);
}

void test_rcl_scissor_and_double_buffer() {
  std::vector<uint8_t> rcl(8192), sub(2048);
  RenderingResult r;
  // 256x256 with 64x64 tiles: 4x4 tiles, supertiles of one tile; a scissor of the top-left 64x64 leaves one supertile, one that crosses into the
  // second column and row leaves four.
  RenderingFrame f = frame_rcl(256, 256);
  f.scissor_x1 = 64;
  f.scissor_y1 = 64;
  CHECK(build_rendering_list(42, f, ByteView(rcl.data(), rcl.size()), ByteView(sub.data(), sub.size()), 0x200000, &r) == ControlListError::None);
  CHECK(r.frame.supertile_width == 1 && r.supertiles == 1);
  f.scissor_x0 = 63;
  f.scissor_y0 = 63;
  f.scissor_x1 = 65;
  f.scissor_y1 = 65;
  CHECK(build_rendering_list(42, f, ByteView(rcl.data(), rcl.size()), ByteView(sub.data(), sub.size()), 0x200000, &r) == ControlListError::None);
  CHECK(r.supertiles == 4);
  Packets p = walk(42, cl::ListKind::Rendering, ConstByteView(rcl.data(), r.rcl_bytes));
  CHECK(count_of(p, cl::kSupertileCoordinates) == 4);
  // Double-buffering more than one tile: both dummy tiles clear. 64x64 has one 32x32? No: double-buffer moves one entry down, 64x32 tiles: two tiles.
  RenderingFrame db = frame_rcl(64, 64);
  db.tiles.double_buffer = true;
  CHECK(build_rendering_list(42, db, ByteView(rcl.data(), rcl.size()), ByteView(sub.data(), sub.size()), 0x200000, &r) == ControlListError::None);
  CHECK(r.tile.width == 64 && r.tile.height == 32 && r.frame.tiles_y == 2);
  CHECK(count_of(walk(42, cl::ListKind::Rendering, ConstByteView(rcl.data(), r.rcl_bytes)), cl::kClearTileBuffersV42) == 2);
  // A single tile: only the first dummy tile clears.
  db.height = 32;
  CHECK(build_rendering_list(42, db, ByteView(rcl.data(), rcl.size()), ByteView(sub.data(), sub.size()), 0x200000, &r) == ControlListError::None);
  CHECK(count_of(walk(42, cl::ListKind::Rendering, ConstByteView(rcl.data(), r.rcl_bytes)), cl::kClearTileBuffersV42) == 1);
  // An empty scissor draws no supertile.
  f.scissor_x0 = 100;
  f.scissor_x1 = 100;
  CHECK(build_rendering_list(42, f, ByteView(rcl.data(), rcl.size()), ByteView(sub.data(), sub.size()), 0x200000, &r) == ControlListError::None);
  CHECK(r.supertiles == 0);
}

void test_rcl_refusals() {
  std::vector<uint8_t> rcl(8192), sub(2048);
  RenderingResult r;
  RenderingFrame f = frame_rcl(1920, 1080);
  CHECK(build_rendering_list(41, f, ByteView(rcl.data(), rcl.size()), ByteView(sub.data(), sub.size()), 0, &r) == ControlListError::UnsupportedVersion);
  f.tile_allocation_address = 0x00100010;
  CHECK(build_rendering_list(42, f, ByteView(rcl.data(), rcl.size()), ByteView(sub.data(), sub.size()), 0, &r) == ControlListError::Misaligned);
  f = frame_rcl(0, 1080);
  CHECK(build_rendering_list(42, f, ByteView(rcl.data(), rcl.size()), ByteView(sub.data(), sub.size()), 0, &r) == ControlListError::BadFrame);
  f = frame_rcl(5000, 1080);   // fits 7.1, not 4.2
  CHECK(build_rendering_list(42, f, ByteView(rcl.data(), rcl.size()), ByteView(sub.data(), sub.size()), 0, &r) == ControlListError::BadFrame);
  CHECK(build_rendering_list(71, f, ByteView(rcl.data(), rcl.size()), ByteView(sub.data(), sub.size()), 0, &r) == ControlListError::None);
  f = frame_rcl(1920, 1080);
  f.layers = 257;
  CHECK(build_rendering_list(42, f, ByteView(rcl.data(), rcl.size()), ByteView(sub.data(), sub.size()), 0, &r) == ControlListError::BadFrame);
  f = frame_rcl(1920, 1080);
  f.tiles.render_targets = 5;   // 4.2 has four
  CHECK(build_rendering_list(42, f, ByteView(rcl.data(), rcl.size()), ByteView(sub.data(), sub.size()), 0, &r) == ControlListError::BadFrame);
  f = frame_rcl(1920, 1080);
  f.load_count = 13;
  CHECK(build_rendering_list(42, f, ByteView(rcl.data(), rcl.size()), ByteView(sub.data(), sub.size()), 0, &r) == ControlListError::BadLoadStore);
  f = frame_rcl(1920, 1080);
  f.stores[0].buffer = TileBuffer::None;
  CHECK(build_rendering_list(42, f, ByteView(rcl.data(), rcl.size()), ByteView(sub.data(), sub.size()), 0, &r) == ControlListError::BadLoadStore);
  f = frame_rcl(1920, 1080);
  f.stores[0].memory_format = 6;   // not a Memory Format value
  CHECK(build_rendering_list(42, f, ByteView(rcl.data(), rcl.size()), ByteView(sub.data(), sub.size()), 0, &r) == ControlListError::Encode);
  CHECK(r.codec_error == cl::CodecError::NotInEnumeration);
  f = frame_rcl(1920, 1080);
  f.targets[0].internal_type = 3;   // not an Internal Type value
  CHECK(build_rendering_list(42, f, ByteView(rcl.data(), rcl.size()), ByteView(sub.data(), sub.size()), 0, &r) == ControlListError::Encode);

  // Every short RCL and every short sub-list buffer.
  f = frame_rcl(1920, 1080);
  CHECK(build_rendering_list(71, f, ByteView(rcl.data(), rcl.size()), ByteView(sub.data(), sub.size()), 0x200000, &r) == ControlListError::None);
  const uint64_t rcl_need = r.rcl_bytes, sub_need = r.sublist_bytes;
  for (uint64_t room = 0; room < rcl_need; ++room) {
    std::vector<uint8_t> small(room);
    CHECK(build_rendering_list(71, f, ByteView(small.data(), room), ByteView(sub.data(), sub.size()), 0x200000, &r) == ControlListError::Encode);
    CHECK(r.codec_error == cl::CodecError::ShortBuffer);
  }
  for (uint64_t room = 0; room < sub_need; ++room) {
    std::vector<uint8_t> small(room);
    CHECK(build_rendering_list(71, f, ByteView(rcl.data(), rcl.size()), ByteView(small.data(), room), 0x200000, &r) == ControlListError::Encode);
    CHECK(r.codec_error == cl::CodecError::ShortBuffer);
  }
  std::vector<uint8_t> exact_rcl(rcl_need), exact_sub(sub_need);
  CHECK(build_rendering_list(71, f, ByteView(exact_rcl.data(), rcl_need), ByteView(exact_sub.data(), sub_need), 0x200000, &r) == ControlListError::None);
  // A sub-list placed so that it would end past 4 GiB.
  CHECK(build_rendering_list(71, f, ByteView(rcl.data(), rcl.size()), ByteView(sub.data(), sub.size()), 0xFFFFFFF0u, &r) != ControlListError::None);
}

}  // namespace

int main() {
  test_float_helpers();
  test_bcl_prefix_and_draws(42);
  test_bcl_prefix_and_draws(71);
  test_bcl_viewport_rules();
  test_bcl_keyed_state();
  test_bcl_varyings_and_tf();
  test_bcl_refusals();
  test_rcl_basic(42);
  test_rcl_basic(71);
  test_rcl_depth_rules();
  test_rcl_targets_and_layers();
  test_rcl_scissor_and_double_buffer();
  test_rcl_refusals();
  if (g_failed != 0) {
    printf("Vc6V3dControlListTest: %d failed\n", g_failed);
    return 1;
  }
  printf("Vc6V3dControlListTest: all passed\n");
  return 0;
}
