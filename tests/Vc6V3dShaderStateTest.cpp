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

// Shader state records, attribute records and VPM sizing (docs/Hardware/Broadcom/VideoCoreVIandVII.md 11.5, 11.6, section 16 GFXH-930/1602 and
// GFXH-1744). Segment sizes and VCM batches are worked by hand from the rules of 11.6; record bytes from the Packets companion's bit tables.
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/Broadcom/VideoCoreVIandVII/Vc6V3dShaderState.hpp"

using namespace hardware::vc6_v3d;
namespace cl = hardware::vc6_v3d::cl;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

uint64_t field(uint16_t layout, const uint8_t* bytes, uint8_t id) {
  uint64_t v = ~uint64_t(0);
  if (!cl::field_value(layout, ConstByteView(bytes, cl::layout_bytes(layout)), id, &v)) return ~uint64_t(0) - 1;
  return v;
}

VertexAttribute attribute(uint32_t address, uint8_t components, uint8_t vs, uint8_t cs) {
  VertexAttribute a;
  a.address = address;
  a.stride = components * 4;
  a.max_index = 99;
  a.components = components;
  a.vs_reads = vs;
  a.cs_reads = cs;
  return a;
}

ShaderStateInput basic_input() {
  ShaderStateInput in;
  in.coordinate = {0x00010000, 0x00011000, true, false, false};
  in.vertex = {0x00010100, 0x00011100, true, false, false};
  in.fragment = {0x00010200, 0x00011200, true, true, false};
  in.attributes[0] = attribute(0x00102000, 3, 3, 3);
  in.attribute_count = 1;
  in.vs_output_words = 8;   // screen X, Y, Z, 1/Wc, four varyings
  in.cs_output_words = 6;   // clip X, Y, Z, W, screen X, Y
  in.vs.vertex_id = true;
  in.fragment_varyings = 4;
  in.clipping = true;
  in.default_attributes_address = 0x00103000;
  return in;
}

void test_vpm() {
  BuiltinReads none, vid;
  vid.vertex_id = true;
  VertexAttribute a[4] = {attribute(0x1000, 3, 3, 3)};
  VpmConfig c;
  // 3 + vertex ID = 4 input words: 1 sector; 8 output words: 1 sector. Half of 64 KiB holds 64 one-sector segments: clamped to 4.
  CHECK(vpm_config(42, 64 * 1024, ArrayView<const VertexAttribute>(a, 1), 8, 6, vid, none, &c) == ShaderStateError::None);
  CHECK(c.vs_output == 1 && c.cs_output == 1 && c.vs_input == 1 && c.cs_input == 1 && !c.separate);
  CHECK(c.min_input_segments == 1 && c.min_output_extra == 0 && c.vcm_binning == 4 && c.vcm_rendering == 4);
  // 7.1: input size 0 means shared.
  CHECK(vpm_config(71, 64 * 1024, ArrayView<const VertexAttribute>(a, 1), 8, 6, vid, none, &c) == ShaderStateError::None);
  CHECK(c.vs_input == 0 && c.cs_input == 0 && c.vs_output == 1);
  // Inputs larger than outputs: four vec4 + vertex ID + instance ID + base instance = 19 words -> 3 sectors; output 8 words -> 1: output = 3.
  BuiltinReads all;
  all.vertex_id = all.instance_id = all.base_instance = true;
  for (uint32_t i = 0; i < 4; ++i) a[i] = attribute(0x1000 + i * 0x100, 4, 4, 1);
  CHECK(vpm_config(42, 64 * 1024, ArrayView<const VertexAttribute>(a, 4), 8, 6, all, none, &c) == ShaderStateError::None);
  CHECK(c.vs_output == 3 && c.cs_output == 1);   // cs: 4 words in, 6 out -> 1
  // VCM: 4 KiB VPM, 3-sector segments: 2048 / 1536 = 1 fits, GFXH-1744 raises it to 2; 1-sector: 2048 / 512 = 4.
  CHECK(vpm_config(42, 4096, ArrayView<const VertexAttribute>(a, 4), 8, 6, all, none, &c) == ShaderStateError::None);
  CHECK(c.vcm_rendering == 2 && c.vcm_binning == 4);
  // 6 KiB VPM with 1-sector segments: 3072 / 512 = 6 -> 4; 3 sectors: 3072 / 1536 = 2.
  CHECK(vpm_config(42, 6144, ArrayView<const VertexAttribute>(a, 4), 8, 6, all, none, &c) == ShaderStateError::None);
  CHECK(c.vcm_rendering == 2 && c.vcm_binning == 4);
  // 16 output words = 2 sectors, 8 KiB: 4096 / 1024 = 4; 9 words = 2 sectors.
  CHECK(vpm_config(71, 8192, ArrayView<const VertexAttribute>(a, 1), 16, 9, none, none, &c) == ShaderStateError::None);
  CHECK(c.vs_output == 2 && c.cs_output == 2 && c.vcm_rendering == 4 && c.vcm_binning == 4);

  // Refusals.
  CHECK(vpm_config(41, 4096, ArrayView<const VertexAttribute>(a, 1), 8, 6, none, none, &c) == ShaderStateError::UnsupportedVersion);
  CHECK(vpm_config(42, 0, ArrayView<const VertexAttribute>(a, 1), 8, 6, none, none, &c) == ShaderStateError::BadVpm);
  CHECK(vpm_config(42, 4096, ArrayView<const VertexAttribute>(a, 1), 121, 6, none, none, &c) == ShaderStateError::SegmentTooLarge);
  CHECK(vpm_config(42, 4096, ArrayView<const VertexAttribute>(a, 1), 120, 120, none, none, &c) == ShaderStateError::None);
  CHECK(c.vs_output == 15);
  CHECK(vpm_config(42, 4096, ArrayView<const VertexAttribute>(a, 1), 0, 6, none, none, &c) == ShaderStateError::SegmentTooLarge);
  VertexAttribute bad = attribute(0x1000, 5, 1, 1);
  CHECK(vpm_config(42, 4096, ArrayView<const VertexAttribute>(&bad, 1), 8, 6, none, none, &c) == ShaderStateError::BadAttribute);
  bad = attribute(0x1000, 2, 3, 1);
  CHECK(vpm_config(42, 4096, ArrayView<const VertexAttribute>(&bad, 1), 8, 6, none, none, &c) == ShaderStateError::BadAttribute);
  bad = attribute(0x1000, 2, 1, 1);
  bad.type = static_cast<AttributeType>(0);
  CHECK(vpm_config(42, 4096, ArrayView<const VertexAttribute>(&bad, 1), 8, 6, none, none, &c) == ShaderStateError::BadAttribute);
  // 16 vec4 attributes read by the vertex shader = 64 words = 8 sectors; 31 vec4 = 124 words = 16 sectors: too large.
  VertexAttribute many[31];
  for (VertexAttribute& m : many) m = attribute(0x1000, 4, 4, 0);
  CHECK(vpm_config(42, 65536, ArrayView<const VertexAttribute>(many, 16), 8, 6, none, none, &c) == ShaderStateError::None && c.vs_output == 8);
  CHECK(vpm_config(42, 65536, ArrayView<const VertexAttribute>(many, 31), 8, 6, none, none, &c) == ShaderStateError::SegmentTooLarge);
}

void test_workaround() {
  VertexAttribute a[4];
  uint32_t count = 0;
  // 4.2 without attributes: a dummy float from the given buffer, read by both shaders.
  CHECK(apply_attribute_workaround(42, a, &count, 4, 0x5000));
  CHECK(count == 1 && a[0].address == 0x5000 && a[0].components == 1 && a[0].vs_reads == 1 && a[0].cs_reads == 1 && a[0].stride == 0);
  count = 0;
  CHECK(!apply_attribute_workaround(42, a, &count, 4, 0));
  CHECK(!apply_attribute_workaround(42, a, &count, 0, 0x5000));
  // Only built-ins read by the coordinate shader: the first attribute is kept and read by it.
  a[0] = attribute(0x1000, 4, 4, 0);
  a[1] = attribute(0x2000, 2, 2, 0);
  count = 2;
  CHECK(apply_attribute_workaround(42, a, &count, 4, 0));
  CHECK(count == 2 && a[0].cs_reads == 1 && a[1].cs_reads == 0 && a[0].vs_reads == 4);
  // Already reading: unchanged.
  CHECK(apply_attribute_workaround(42, a, &count, 4, 0) && a[0].cs_reads == 1);
  // 7.1 is not affected.
  count = 0;
  CHECK(apply_attribute_workaround(71, a, &count, 4, 0) && count == 0);
  a[0] = attribute(0x1000, 4, 0, 0);
  count = 1;
  CHECK(apply_attribute_workaround(71, a, &count, 4, 0) && a[0].vs_reads == 0);
}

void test_defaults() {
  VertexAttribute a[2] = {attribute(0x1000, 4, 4, 4), attribute(0x2000, 4, 4, 4)};
  a[1].read_as_int = true;
  uint8_t out[40];
  memset(out, 0xAA, sizeof(out));
  CHECK(fill_default_attributes(ArrayView<const VertexAttribute>(a, 2), ByteView(out, 32)));
  for (uint32_t i = 0; i < 12; ++i) CHECK(out[i] == 0);
  CHECK(out[12] == 0x00 && out[13] == 0x00 && out[14] == 0x80 && out[15] == 0x3F);   // 1.0f
  CHECK(out[28] == 1 && out[29] == 0 && out[30] == 0 && out[31] == 0);               // integer 1
  CHECK(out[32] == 0xAA);
  CHECK(!fill_default_attributes(ArrayView<const VertexAttribute>(a, 2), ByteView(out, 31)));
}

void test_record_42() {
  ShaderStateInput in = basic_input();
  uint8_t out[256];
  memset(out, 0xEE, sizeof(out));
  ShaderStateResult r;
  CHECK(encode_shader_state(42, false, 64 * 1024, in, 0x00104000, ByteView(out, sizeof(out)), &r) == ShaderStateError::None);
  CHECK(r.record_layout == cl::kGlShaderStateRecordV42 && r.packet_layout == cl::kGlShaderState && r.record_offset == 0);
  CHECK(r.bytes == 36 + 16 && r.attribute_count == 1 && r.vpm.vcm_rendering == 4);
  CHECK(out[52] == 0xEE);   // nothing past the records
  CHECK(cl::check_layout(42, cl::kGlShaderStateRecordV42, ConstByteView(out, 36)) == cl::CodecError::None);
  // Bytes worked from the table: byte 0 bit 1 clipping, bit 5 vertex ID read by the vertex shader; byte 3 the varyings; bytes 4-7 the segments:
  // byte 4 = cs output 1, byte 5 = cs input 1 | (min cs input 1 - 1) << 4, byte 6 = vs output 1, byte 7 = vs input 1.
  CHECK(out[0] == 0x22 && out[1] == 0x00 && out[2] == 0x00 && out[3] == 4);
  CHECK(out[4] == 0x01 && out[5] == 0x01 && out[6] == 0x01 && out[7] == 0x01);
  // Default attributes at bytes 8-11; fragment code at 12-15 with flags: 4-way (bit 96) and final thread section (bit 97).
  CHECK(out[8] == 0x00 && out[9] == 0x30 && out[10] == 0x10 && out[11] == 0x00);
  CHECK(out[12] == (0x00 | 0x03) && out[13] == 0x02 && out[14] == 0x01 && out[15] == 0x00);
  CHECK(field(cl::kGlShaderStateRecordV42, out, cl::gl_shader_state_record_v42::kCoordinateShaderCodeAddress) == 0x00010000);
  CHECK(field(cl::kGlShaderStateRecordV42, out, cl::gl_shader_state_record_v42::kCoordinateShaderUniformsAddress) == 0x00011000);
  CHECK(field(cl::kGlShaderStateRecordV42, out, cl::gl_shader_state_record_v42::kVertexShaderCodeAddress) == 0x00010100);
  CHECK(field(cl::kGlShaderStateRecordV42, out, cl::gl_shader_state_record_v42::kVertexShader4WayThreadable) == 1);
  CHECK(field(cl::kGlShaderStateRecordV42, out, cl::gl_shader_state_record_v42::kVertexShaderHasSeparateInputAndOutputVpmBlocks) == 0);
  // The attribute record (16 bytes at 36): address, vec size 3 | float (2) << 2, cs reads 3 | vs reads 3 << 4, divisor 0, stride 12, max index 99.
  const uint8_t* ar = out + 36;
  const uint8_t want[16] = {0x00, 0x20, 0x10, 0x00, 0x0B, 0x33, 0x00, 0x00, 0x0C, 0x00, 0x00, 0x00, 0x63, 0x00, 0x00, 0x00};
  CHECK(memcmp(ar, want, 16) == 0);
  CHECK(cl::check_layout(42, cl::kGlShaderStateAttributeRecord, ConstByteView(ar, 16)) == cl::CodecError::None);

  // A vec4 attribute stores vec size 0 (the 2-bit field); an int read keeps its flags.
  in.attributes[0] = attribute(0x00102000, 4, 4, 4);
  in.attributes[0].type = AttributeType::Byte;
  in.attributes[0].normalized = true;
  in.attributes[0].instance_divisor = 3;
  CHECK(encode_shader_state(42, false, 64 * 1024, in, 0x00104000, ByteView(out, sizeof(out)), &r) == ShaderStateError::None);
  CHECK(out[36 + 4] == ((4 << 2) | 0 | (1 << 6)) && out[36 + 5] == 0x44 && out[36 + 6] == 3);
}

void test_record_71() {
  ShaderStateInput in = basic_input();
  in.default_attributes_address = 0;   // not on 7.1
  in.never_defer_fep_depth_writes = true;
  uint8_t out[256];
  ShaderStateResult r;
  CHECK(encode_shader_state(71, false, 64 * 1024, in, 0x00104000, ByteView(out, sizeof(out)), &r) == ShaderStateError::None);
  CHECK(r.record_layout == cl::kGlShaderStateRecordV71 && r.bytes == 32 + 16);
  CHECK(out[4] == 0x01 && out[5] == 0x00 && out[6] == 0x01 && out[7] == 0x00);   // input sizes 0: shared
  CHECK(out[2] == 0x10);                                                             // bit 20: never defer FEP depth writes
  CHECK(field(cl::kGlShaderStateRecordV71, out, cl::gl_shader_state_record_v71::kFragmentShaderCodeAddress) == 0x00010200);
  CHECK(cl::check_layout(71, cl::kGlShaderStateRecordV71, ConstByteView(out, 32)) == cl::CodecError::None);
  // Rev 10 and later: the Draw Index record, with its draw index and base vertex reads.
  in.vs.draw_index = true;
  in.cs.base_vertex = true;
  CHECK(encode_shader_state(71, false, 64 * 1024, in, 0x00104000, ByteView(out, sizeof(out)), &r) == ShaderStateError::BadAttribute);
  CHECK(encode_shader_state(71, true, 64 * 1024, in, 0x00104000, ByteView(out, sizeof(out)), &r) == ShaderStateError::None);
  CHECK(r.record_layout == cl::kGlShaderStateRecordDrawIndexV71 && r.bytes == 32 + 16);
  CHECK(field(cl::kGlShaderStateRecordDrawIndexV71, out, cl::gl_shader_state_record_draw_index_v71::kVsDrawindex) == 1);
  CHECK(field(cl::kGlShaderStateRecordDrawIndexV71, out, cl::gl_shader_state_record_draw_index_v71::kCsBasevertex) == 1);
  CHECK(field(cl::kGlShaderStateRecordDrawIndexV71, out, cl::gl_shader_state_record_draw_index_v71::kVertexIdReadByVertexShader) == 1);
  CHECK(cl::check_layout(71, cl::kGlShaderStateRecordDrawIndexV71, ConstByteView(out, 32)) == cl::CodecError::None);
  // 4.2 refuses the 7.1-only reads.
  in.default_attributes_address = 0x103000;
  CHECK(encode_shader_state(42, true, 64 * 1024, in, 0x00104000, ByteView(out, sizeof(out)), &r) == ShaderStateError::BadAttribute);
}

void test_geometry() {
  ShaderStateInput in = basic_input();
  GeometryStage g;
  g.bin = {0x00020000, 0x00021000, true, false, false};
  g.render = {0x00020100, 0x00021100, true, false, false};
  g.instances = 2;
  g.output_format = 2;
  namespace p = cl::tessellation_geometry_shader_params;
  const cl::FieldValue bin[] = {{p::kGsOutputSegmentSizeInSectors, 2}, {p::kGbgMinGsOutputSegmentsRequiredInPlay, 1}};
  const cl::FieldValue render[] = {{p::kGsOutputSegmentSizeInSectors, 3}, {p::kGbgMinGsOutputSegmentsRequiredInPlay, 1},
                                   {p::kGsOutputSegmentPackMode, cl::pack_mode::k8Way}};
  g.params[0] = ArrayView<const cl::FieldValue>(bin, 2);
  g.params[1] = ArrayView<const cl::FieldValue>(render, 3);
  in.geometry = &g;
  uint8_t out[256];
  ShaderStateResult r;
  CHECK(encode_shader_state(42, false, 64 * 1024, in, 0x00104000, ByteView(out, sizeof(out)), &r) == ShaderStateError::None);
  CHECK(r.packet_layout == cl::kGlShaderStateIncludingGs && r.record_offset == 36 && r.bytes == 36 + 36 + 16);
  CHECK(r.bytes <= shader_state_bytes(42, 1, true));
  CHECK(field(cl::kGeometryShaderStateRecord, out, cl::geometry_shader_state_record::kGeometryBinModeShaderCodeAddress) == 0x00020000);
  CHECK(field(cl::kGeometryShaderStateRecord, out, cl::geometry_shader_state_record::kGeometryRenderModeShaderUniformsAddress) == 0x00021100);
  CHECK(field(cl::kTessellationGeometryCommonParams, out + 16, cl::tessellation_geometry_common_params::kGeometryShaderInstances) == 2);
  CHECK(field(cl::kTessellationGeometryShaderParams, out + 20, p::kGsOutputSegmentSizeInSectors) == 2);
  CHECK(field(cl::kTessellationGeometryShaderParams, out + 28, p::kGsOutputSegmentSizeInSectors) == 3);
  CHECK(field(cl::kTessellationGeometryShaderParams, out + 28, p::kGsOutputSegmentPackMode) == cl::pack_mode::k8Way);
  CHECK(field(cl::kGlShaderStateRecordV42, out + 36, cl::gl_shader_state_record_v42::kVertexShaderCodeAddress) == 0x00010100);
  // Bad geometry: no instances, an output format the field does not name, a misaligned stage, a params value that does not fit.
  g.instances = 0;
  CHECK(encode_shader_state(42, false, 64 * 1024, in, 0x00104000, ByteView(out, sizeof(out)), &r) == ShaderStateError::BadGeometry);
  g.instances = 2;
  g.output_format = 3;
  CHECK(encode_shader_state(42, false, 64 * 1024, in, 0x00104000, ByteView(out, sizeof(out)), &r) == ShaderStateError::BadGeometry);
  g.output_format = 0;
  g.bin.code_address = 0x00020004;
  CHECK(encode_shader_state(42, false, 64 * 1024, in, 0x00104000, ByteView(out, sizeof(out)), &r) == ShaderStateError::Misaligned);
  g.bin.code_address = 0x00020000;
  const cl::FieldValue too_big[] = {{p::kGsOutputSegmentSizeInSectors, 64}};
  g.params[1] = ArrayView<const cl::FieldValue>(too_big, 1);
  CHECK(encode_shader_state(42, false, 64 * 1024, in, 0x00104000, ByteView(out, sizeof(out)), &r) == ShaderStateError::Encode);
  CHECK(r.codec_error == cl::CodecError::OutOfRange);
}

void test_refusals() {
  uint8_t out[256];
  ShaderStateResult r;
  ShaderStateInput in = basic_input();
  CHECK(encode_shader_state(41, false, 65536, in, 0x104000, ByteView(out, sizeof(out)), &r) == ShaderStateError::UnsupportedVersion);
  CHECK(encode_shader_state(42, false, 65536, in, 0x104010, ByteView(out, sizeof(out)), &r) == ShaderStateError::Misaligned);
  in.vertex.code_address |= 4;
  CHECK(encode_shader_state(42, false, 65536, in, 0x104000, ByteView(out, sizeof(out)), &r) == ShaderStateError::Misaligned);
  in = basic_input();
  in.fragment.uniforms_address |= 2;
  CHECK(encode_shader_state(42, false, 65536, in, 0x104000, ByteView(out, sizeof(out)), &r) == ShaderStateError::Misaligned);
  in = basic_input();
  in.default_attributes_address = 0;
  CHECK(encode_shader_state(42, false, 65536, in, 0x104000, ByteView(out, sizeof(out)), &r) == ShaderStateError::NoDefaultAttributes);
  in = basic_input();
  in.attribute_count = 32;
  CHECK(encode_shader_state(42, false, 65536, in, 0x104000, ByteView(out, sizeof(out)), &r) == ShaderStateError::TooManyAttributes);
  in = basic_input();
  in.attribute_count = 0;
  CHECK(encode_shader_state(42, false, 65536, in, 0x104000, ByteView(out, sizeof(out)), &r) == ShaderStateError::NoAttributeBuffer);
  in.dummy_attribute_address = 0x7000;
  CHECK(encode_shader_state(42, false, 65536, in, 0x104000, ByteView(out, sizeof(out)), &r) == ShaderStateError::None);
  CHECK(r.attribute_count == 1 && r.bytes == 52);
  // 7.1 without attributes: none added, the record alone.
  in.default_attributes_address = 0;
  CHECK(encode_shader_state(71, false, 65536, in, 0x104000, ByteView(out, sizeof(out)), &r) == ShaderStateError::None);
  CHECK(r.attribute_count == 0 && r.bytes == 32);
  // A value the record cannot hold: 256 varyings.
  in = basic_input();
  in.fragment_varyings = 256;
  CHECK(encode_shader_state(42, false, 65536, in, 0x104000, ByteView(out, sizeof(out)), &r) == ShaderStateError::Encode);
  CHECK(r.codec_error == cl::CodecError::OutOfRange);
  // Every short buffer fails with ShortBuffer and writes nothing past it.
  in = basic_input();
  for (uint32_t room = 0; room < 52; ++room) {
    std::vector<uint8_t> small(room);
    const ShaderStateError e = encode_shader_state(42, false, 65536, in, 0x104000, ByteView(small.data(), room), &r);
    CHECK(e == ShaderStateError::ShortBuffer);
  }
  std::vector<uint8_t> exact(52);
  CHECK(encode_shader_state(42, false, 65536, in, 0x104000, ByteView(exact.data(), 52), &r) == ShaderStateError::None);
  CHECK(shader_state_error_name(ShaderStateError::Encode)[0] != '?' && shader_state_error_name(static_cast<ShaderStateError>(99))[0] == '?');
}

}  // namespace

int main() {
  test_vpm();
  test_workaround();
  test_defaults();
  test_record_42();
  test_record_71();
  test_geometry();
  test_refusals();
  if (g_failed != 0) {
    printf("Vc6V3dShaderStateTest: %d failed\n", g_failed);
    return 1;
  }
  printf("Vc6V3dShaderStateTest: all passed\n");
  return 0;
}
