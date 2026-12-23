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

#include "Hardware/GraphicsProcessingUnit/Broadcom/VideoCoreVIandVII/Vc6V3dShaderState.hpp"

namespace hardware::vc6_v3d {

namespace {

using cl::FieldValue;

// A fixed list of field values for one structure (the 7.1 Draw Index record has the most fields: 47).
class Fields {
 public:
  void add(uint8_t field, uint64_t value) {
    if (count_ < kCapacity) values_[count_++] = FieldValue{field, value};
  }
  ArrayView<const FieldValue> view() const { return ArrayView<const FieldValue>(values_, count_); }

 private:
  static constexpr uint32_t kCapacity = 48;
  FieldValue values_[kCapacity] = {};
  uint32_t count_ = 0;
};

constexpr uint32_t div_round_up(uint32_t value, uint32_t by) { return (value + by - 1) / by; }

uint32_t input_words(ArrayView<const VertexAttribute> attributes, const BuiltinReads& reads, bool vertex) {
  uint32_t words = uint32_t(reads.vertex_id) + uint32_t(reads.instance_id) + uint32_t(reads.base_instance);
  for (const VertexAttribute& a : attributes) words += vertex ? a.vs_reads : a.cs_reads;
  return words;
}

uint32_t vcm_batches(uint32_t vpm_bytes, uint32_t output_sectors) {
  const uint32_t fit = (vpm_bytes / 2) / (output_sectors * kVpmSectorBytes);
  const uint32_t low = fit < kVcmMinBatches ? kVcmMinBatches : fit;
  return low > kVcmMaxBatches ? kVcmMaxBatches : low;
}

bool attribute_valid(const VertexAttribute& a) {
  const uint32_t type = static_cast<uint32_t>(a.type);
  return a.components >= 1 && a.components <= 4 && a.vs_reads <= a.components && a.cs_reads <= a.components && type >= 1 && type <= 7 &&
         a.instance_divisor <= 0xFFFF;
}

bool stage_aligned(const ShaderStage& s) { return (s.code_address & 7) == 0 && (s.uniforms_address & 3) == 0; }

// The per-stage fields share their order in every record variant: uniforms, code, propagate NaNs, final thread section, 4-way.
void add_stage(Fields& f, uint8_t first, const ShaderStage& s) {
  f.add(first, s.uniforms_address);
  f.add(uint8_t(first + 1), s.code_address);
  f.add(uint8_t(first + 2), s.propagate_nans);
  f.add(uint8_t(first + 3), s.single_segment);
  f.add(uint8_t(first + 4), s.four_thread);
}

ShaderStateError encode_into(uint32_t version, uint16_t layout, const Fields& fields, ByteView out, uint32_t offset, ShaderStateResult* result) {
  ByteView rest;
  const uint32_t bytes = cl::layout_bytes(layout);
  if (!out.try_subview(offset, bytes, &rest)) [[unlikely]] return ShaderStateError::ShortBuffer;
  const cl::CodecError error = cl::encode(version, layout, fields.view(), rest);
  if (error != cl::CodecError::None) [[unlikely]] {
    result->codec_error = error;
    return ShaderStateError::Encode;
  }
  return ShaderStateError::None;
}

// The fields that the 4.2 and both 7.1 records name alike, written through each layout's own ids.
template <typename Ids>
void add_common_flags(Fields& f, const ShaderStateInput& in, const VpmConfig& vpm) {
  f.add(Ids::kMinVertexShaderInputSegmentsRequiredInPlay, vpm.min_input_segments);
  f.add(Ids::kVertexShaderInputVpmSegmentSize, vpm.vs_input);
  f.add(Ids::kMinVertexShaderOutputSegmentsRequiredInPlayInAdditionToVcmCacheSize, vpm.min_output_extra);
  f.add(Ids::kVertexShaderOutputVpmSegmentSize, vpm.vs_output);
  f.add(Ids::kMinCoordShaderInputSegmentsRequiredInPlay, vpm.min_input_segments);
  f.add(Ids::kCoordinateShaderInputVpmSegmentSize, vpm.cs_input);
  f.add(Ids::kMinCoordShaderOutputSegmentsRequiredInPlayInAdditionToVcmCacheSize, vpm.min_output_extra);
  f.add(Ids::kCoordinateShaderOutputVpmSegmentSize, vpm.cs_output);
  f.add(Ids::kNumberOfVaryingsInFragmentShader, in.fragment_varyings);
  f.add(Ids::kNoPrimPack, in.no_prim_pack);
  f.add(Ids::kDisableImplicitPointLineVaryings, in.disable_implicit_point_line_varyings);
  f.add(Ids::kDoScoreboardWaitOnFirstThreadSwitch, in.scoreboard_wait_on_first_switch);
  f.add(Ids::kTurnOffScoreboard, in.turn_off_scoreboard);
  f.add(Ids::kInsertPrimitiveIdAsFirstVaryingToFragmentShader, in.insert_primitive_id);
  f.add(Ids::kAnyShaderReadsHardwareWrittenPrimitiveId, in.reads_primitive_id);
  f.add(Ids::kEnableSampleRateShading, in.sample_rate_shading);
  f.add(Ids::kFragmentShaderUsesRealPixelCentreWInAdditionToCentroidW2, in.real_pixel_centre_w);
  f.add(Ids::kTurnOffEarlyZTest, in.early_z_off);
  f.add(Ids::kFragmentShaderDoesZWrites, in.fragment_writes_z);
  f.add(Ids::kBaseInstanceIdReadByVertexShader, in.vs.base_instance);
  f.add(Ids::kInstanceIdReadByVertexShader, in.vs.instance_id);
  f.add(Ids::kVertexIdReadByVertexShader, in.vs.vertex_id);
  f.add(Ids::kBaseInstanceIdReadByCoordinateShader, in.cs.base_instance);
  f.add(Ids::kInstanceIdReadByCoordinateShader, in.cs.instance_id);
  f.add(Ids::kVertexIdReadByCoordinateShader, in.cs.vertex_id);
  f.add(Ids::kEnableClipping, in.clipping);
  f.add(Ids::kPointSizeInShadedVertexData, in.point_size_in_vertex_data);
}

struct Ids42 {
  enum : uint8_t {
#define V(name) name = cl::gl_shader_state_record_v42::name
    V(kMinVertexShaderInputSegmentsRequiredInPlay), V(kVertexShaderInputVpmSegmentSize),
    V(kMinVertexShaderOutputSegmentsRequiredInPlayInAdditionToVcmCacheSize), V(kVertexShaderOutputVpmSegmentSize),
    V(kMinCoordShaderInputSegmentsRequiredInPlay), V(kCoordinateShaderInputVpmSegmentSize),
    V(kMinCoordShaderOutputSegmentsRequiredInPlayInAdditionToVcmCacheSize), V(kCoordinateShaderOutputVpmSegmentSize),
    V(kNumberOfVaryingsInFragmentShader), V(kNoPrimPack), V(kDisableImplicitPointLineVaryings), V(kDoScoreboardWaitOnFirstThreadSwitch),
    V(kTurnOffScoreboard), V(kInsertPrimitiveIdAsFirstVaryingToFragmentShader), V(kAnyShaderReadsHardwareWrittenPrimitiveId),
    V(kEnableSampleRateShading), V(kFragmentShaderUsesRealPixelCentreWInAdditionToCentroidW2), V(kTurnOffEarlyZTest),
    V(kFragmentShaderDoesZWrites), V(kBaseInstanceIdReadByVertexShader), V(kInstanceIdReadByVertexShader), V(kVertexIdReadByVertexShader),
    V(kBaseInstanceIdReadByCoordinateShader), V(kInstanceIdReadByCoordinateShader), V(kVertexIdReadByCoordinateShader), V(kEnableClipping),
    V(kPointSizeInShadedVertexData)
#undef V
  };
};
struct Ids71 {
  enum : uint8_t {
#define V(name) name = cl::gl_shader_state_record_v71::name
    V(kMinVertexShaderInputSegmentsRequiredInPlay), V(kVertexShaderInputVpmSegmentSize),
    V(kMinVertexShaderOutputSegmentsRequiredInPlayInAdditionToVcmCacheSize), V(kVertexShaderOutputVpmSegmentSize),
    V(kMinCoordShaderInputSegmentsRequiredInPlay), V(kCoordinateShaderInputVpmSegmentSize),
    V(kMinCoordShaderOutputSegmentsRequiredInPlayInAdditionToVcmCacheSize), V(kCoordinateShaderOutputVpmSegmentSize),
    V(kNumberOfVaryingsInFragmentShader), V(kNoPrimPack), V(kDisableImplicitPointLineVaryings), V(kDoScoreboardWaitOnFirstThreadSwitch),
    V(kTurnOffScoreboard), V(kInsertPrimitiveIdAsFirstVaryingToFragmentShader), V(kAnyShaderReadsHardwareWrittenPrimitiveId),
    V(kEnableSampleRateShading), V(kFragmentShaderUsesRealPixelCentreWInAdditionToCentroidW2), V(kTurnOffEarlyZTest),
    V(kFragmentShaderDoesZWrites), V(kBaseInstanceIdReadByVertexShader), V(kInstanceIdReadByVertexShader), V(kVertexIdReadByVertexShader),
    V(kBaseInstanceIdReadByCoordinateShader), V(kInstanceIdReadByCoordinateShader), V(kVertexIdReadByCoordinateShader), V(kEnableClipping),
    V(kPointSizeInShadedVertexData)
#undef V
  };
};
struct IdsDrawIndex71 {
  enum : uint8_t {
#define V(name) name = cl::gl_shader_state_record_draw_index_v71::name
    V(kMinVertexShaderInputSegmentsRequiredInPlay), V(kVertexShaderInputVpmSegmentSize),
    V(kMinVertexShaderOutputSegmentsRequiredInPlayInAdditionToVcmCacheSize), V(kVertexShaderOutputVpmSegmentSize),
    V(kMinCoordShaderInputSegmentsRequiredInPlay), V(kCoordinateShaderInputVpmSegmentSize),
    V(kMinCoordShaderOutputSegmentsRequiredInPlayInAdditionToVcmCacheSize), V(kCoordinateShaderOutputVpmSegmentSize),
    V(kNumberOfVaryingsInFragmentShader), V(kNoPrimPack), V(kDisableImplicitPointLineVaryings), V(kDoScoreboardWaitOnFirstThreadSwitch),
    V(kTurnOffScoreboard), V(kInsertPrimitiveIdAsFirstVaryingToFragmentShader), V(kAnyShaderReadsHardwareWrittenPrimitiveId),
    V(kEnableSampleRateShading), V(kFragmentShaderUsesRealPixelCentreWInAdditionToCentroidW2), V(kTurnOffEarlyZTest),
    V(kFragmentShaderDoesZWrites), V(kBaseInstanceIdReadByVertexShader), V(kInstanceIdReadByVertexShader), V(kVertexIdReadByVertexShader),
    V(kBaseInstanceIdReadByCoordinateShader), V(kInstanceIdReadByCoordinateShader), V(kVertexIdReadByCoordinateShader), V(kEnableClipping),
    V(kPointSizeInShadedVertexData)
#undef V
  };
};

// The attribute record's 2-bit vec size: 1, 2, 3, and 4 as 0 (the field cannot hold 4; Open gaps).
constexpr uint32_t vec_size_field(uint8_t components) { return components & 3u; }

}  // namespace

const char* shader_state_error_name(ShaderStateError error) {
  switch (error) {
    case ShaderStateError::None: return "none";
    case ShaderStateError::UnsupportedVersion: return "no shader records for this version";
    case ShaderStateError::BadVpm: return "no VPM size";
    case ShaderStateError::TooManyAttributes: return "too many attributes";
    case ShaderStateError::BadAttribute: return "attribute out of range";
    case ShaderStateError::NoAttributeBuffer: return "GFXH-930 needs a dummy attribute address";
    case ShaderStateError::NoDefaultAttributes: return "4.2 needs default attribute values";
    case ShaderStateError::SegmentTooLarge: return "VPM segment above 15 sectors";
    case ShaderStateError::Misaligned: return "misaligned address";
    case ShaderStateError::ShortBuffer: return "no room for the records";
    case ShaderStateError::BadGeometry: return "bad geometry stage";
    case ShaderStateError::Encode: return "a field value was refused";
  }
  return "?";
}

ShaderStateError vpm_config(uint32_t version, uint32_t vpm_bytes, ArrayView<const VertexAttribute> attributes, uint32_t vs_output_words,
                            uint32_t cs_output_words, const BuiltinReads& vs, const BuiltinReads& cs, VpmConfig* out) {
  if (cl::version_mask(version) == 0) [[unlikely]] return ShaderStateError::UnsupportedVersion;
  if (vpm_bytes < kVpmSectorBytes) [[unlikely]] return ShaderStateError::BadVpm;
  for (const VertexAttribute& a : attributes)
    if (!attribute_valid(a)) [[unlikely]] return ShaderStateError::BadAttribute;
  if (vs_output_words == 0 || cs_output_words == 0 || vs_output_words > kMaxSegmentSectors * kVpmWordsPerSector ||
      cs_output_words > kMaxSegmentSectors * kVpmWordsPerSector) [[unlikely]]
    return ShaderStateError::SegmentTooLarge;

  const uint32_t vs_in = div_round_up(input_words(attributes, vs, true), kVpmWordsPerSector);
  const uint32_t cs_in = div_round_up(input_words(attributes, cs, false), kVpmWordsPerSector);
  const uint32_t vs_out = div_round_up(vs_output_words, kVpmWordsPerSector);
  const uint32_t cs_out = div_round_up(cs_output_words, kVpmWordsPerSector);
  if (vs_in > kMaxSegmentSectors || cs_in > kMaxSegmentSectors) [[unlikely]] return ShaderStateError::SegmentTooLarge;

  VpmConfig c;
  // Shared input and output segments: the output segment is made large enough for the inputs (11.6).
  c.vs_output = vs_out > vs_in ? vs_out : vs_in;
  c.cs_output = cs_out > cs_in ? cs_out : cs_in;
  // 4.2 writes input size 1 with the "separate" flags cleared; on 7.1 input size 0 means shared (11.6).
  c.vs_input = version >= 71 ? 0 : 1;
  c.cs_input = c.vs_input;
  c.separate = false;
  c.min_input_segments = 1;
  c.min_output_extra = 0;
  c.vcm_binning = vcm_batches(vpm_bytes, c.cs_output);
  c.vcm_rendering = vcm_batches(vpm_bytes, c.vs_output);
  *out = c;
  return ShaderStateError::None;
}

bool apply_attribute_workaround(uint32_t version, VertexAttribute* attributes, uint32_t* count, uint32_t capacity, uint32_t dummy_address) {
  if (version >= 71) return true;   // GFXH-930/1602 are 4.x errata
  uint32_t vs_total = 0, cs_total = 0;
  for (uint32_t i = 0; i < *count; ++i) {
    vs_total += attributes[i].vs_reads;
    cs_total += attributes[i].cs_reads;
  }
  if (vs_total != 0 && cs_total != 0) return true;
  if (*count == 0) {
    if (dummy_address == 0 || capacity == 0) [[unlikely]] return false;
    VertexAttribute dummy;
    dummy.address = dummy_address;
    dummy.stride = 0;
    dummy.max_index = 0;
    dummy.type = AttributeType::Float;
    dummy.components = 1;
    dummy.vs_reads = 1;
    dummy.cs_reads = 1;
    attributes[0] = dummy;
    *count = 1;
    return true;
  }
  // Only built-ins are read by one of the shaders: keep the first attribute and have that shader read one component of it.
  if (vs_total == 0) attributes[0].vs_reads = 1;
  if (cs_total == 0) attributes[0].cs_reads = 1;
  return true;
}

bool fill_default_attributes(ArrayView<const VertexAttribute> attributes, ByteView out) {
  if (attributes.size() > out.size() / kDefaultAttributeBytes) [[unlikely]] return false;
  uint64_t offset = 0;
  for (const VertexAttribute& a : attributes) {
    const uint32_t one = a.read_as_int ? 1u : 0x3F800000u;   // 1 or 1.0f
    const uint32_t words[4] = {0, 0, 0, one};
    for (uint32_t w = 0; w < 4; ++w)
      for (uint32_t b = 0; b < 4; ++b) out[offset + w * 4 + b] = uint8_t(words[w] >> (8 * b));
    offset += kDefaultAttributeBytes;
  }
  return true;
}

ShaderStateError encode_shader_state(uint32_t version, bool draw_index_record, uint32_t vpm_bytes, const ShaderStateInput& input, uint32_t gpu_address,
                                     ByteView out, ShaderStateResult* result) {
  *result = ShaderStateResult{};
  if (cl::version_mask(version) == 0) [[unlikely]] return ShaderStateError::UnsupportedVersion;
  if (input.attribute_count > kMaxAttributes) [[unlikely]] return ShaderStateError::TooManyAttributes;
  if ((gpu_address & (kShaderStateAlignment - 1)) != 0) [[unlikely]] return ShaderStateError::Misaligned;
  if (!stage_aligned(input.coordinate) || !stage_aligned(input.vertex) || !stage_aligned(input.fragment)) [[unlikely]]
    return ShaderStateError::Misaligned;
  const bool v71 = version >= 71;
  if (!v71 && input.default_attributes_address == 0) [[unlikely]] return ShaderStateError::NoDefaultAttributes;
  if (!v71 && (input.default_attributes_address & 3) != 0) [[unlikely]] return ShaderStateError::Misaligned;
  if ((input.vs.draw_index || input.vs.base_vertex || input.cs.draw_index || input.cs.base_vertex) && !(v71 && draw_index_record)) [[unlikely]]
    return ShaderStateError::BadAttribute;   // only the 7.1 Draw Index record carries them

  VertexAttribute attributes[kMaxAttributes];
  uint32_t count = input.attribute_count;
  for (uint32_t i = 0; i < count; ++i) attributes[i] = input.attributes[i];
  if (!apply_attribute_workaround(version, attributes, &count, kMaxAttributes, input.dummy_attribute_address)) [[unlikely]]
    return ShaderStateError::NoAttributeBuffer;
  const ArrayView<const VertexAttribute> attribute_view(attributes, count);

  VpmConfig vpm;
  const ShaderStateError vpm_error = vpm_config(version, vpm_bytes, attribute_view, input.vs_output_words, input.cs_output_words, input.vs, input.cs, &vpm);
  if (vpm_error != ShaderStateError::None) [[unlikely]] return vpm_error;

  uint32_t offset = 0;
  if (input.geometry != nullptr) {
    const GeometryStage& g = *input.geometry;
    if (!stage_aligned(g.bin) || !stage_aligned(g.render)) [[unlikely]] return ShaderStateError::Misaligned;
    if (g.instances == 0 || g.instances > 31 || g.output_format > 2) [[unlikely]] return ShaderStateError::BadGeometry;
    Fields gs;
    namespace gr = cl::geometry_shader_state_record;
    add_stage(gs, gr::kGeometryRenderModeShaderUniformsAddress, g.render);
    add_stage(gs, gr::kGeometryBinModeShaderUniformsAddress, g.bin);
    ShaderStateError e = encode_into(version, cl::kGeometryShaderStateRecord, gs, out, offset, result);
    if (e != ShaderStateError::None) [[unlikely]] return e;
    offset += cl::layout_bytes(cl::kGeometryShaderStateRecord);
    Fields common;
    common.add(cl::tessellation_geometry_common_params::kGeometryShaderInstances, g.instances);
    common.add(cl::tessellation_geometry_common_params::kGeometryShaderOutputFormat, g.output_format);
    e = encode_into(version, cl::kTessellationGeometryCommonParams, common, out, offset, result);
    if (e != ShaderStateError::None) [[unlikely]] return e;
    offset += cl::layout_bytes(cl::kTessellationGeometryCommonParams);
    for (const ArrayView<const FieldValue>& params : g.params) {
      ByteView rest;
      const uint32_t bytes = cl::layout_bytes(cl::kTessellationGeometryShaderParams);
      if (!out.try_subview(offset, bytes, &rest)) [[unlikely]] return ShaderStateError::ShortBuffer;
      const cl::CodecError error = cl::encode(version, cl::kTessellationGeometryShaderParams, params, rest);
      if (error != cl::CodecError::None) [[unlikely]] {
        result->codec_error = error;
        return ShaderStateError::Encode;
      }
      offset += bytes;
    }
  }

  Fields record;
  uint16_t layout = 0;
  if (!v71) {
    namespace r = cl::gl_shader_state_record_v42;
    layout = cl::kGlShaderStateRecordV42;
    add_stage(record, r::kCoordinateShaderUniformsAddress, input.coordinate);
    add_stage(record, r::kVertexShaderUniformsAddress, input.vertex);
    add_stage(record, r::kFragmentShaderUniformsAddress, input.fragment);
    record.add(r::kAddressOfDefaultAttributeValues, input.default_attributes_address);
    record.add(r::kVertexShaderHasSeparateInputAndOutputVpmBlocks, vpm.separate);
    record.add(r::kCoordinateShaderHasSeparateInputAndOutputVpmBlocks, vpm.separate);
    add_common_flags<Ids42>(record, input, vpm);
  } else if (draw_index_record) {
    namespace r = cl::gl_shader_state_record_draw_index_v71;
    layout = cl::kGlShaderStateRecordDrawIndexV71;
    add_stage(record, r::kCoordinateShaderUniformsAddress, input.coordinate);
    add_stage(record, r::kVertexShaderUniformsAddress, input.vertex);
    add_stage(record, r::kFragmentShaderUniformsAddress, input.fragment);
    record.add(r::kNeverDeferFepDepthWrites, input.never_defer_fep_depth_writes);
    record.add(r::kVsDrawindex, input.vs.draw_index);
    record.add(r::kVsBasevertex, input.vs.base_vertex);
    record.add(r::kCsDrawindex, input.cs.draw_index);
    record.add(r::kCsBasevertex, input.cs.base_vertex);
    add_common_flags<IdsDrawIndex71>(record, input, vpm);
  } else {
    namespace r = cl::gl_shader_state_record_v71;
    layout = cl::kGlShaderStateRecordV71;
    add_stage(record, r::kCoordinateShaderUniformsAddress, input.coordinate);
    add_stage(record, r::kVertexShaderUniformsAddress, input.vertex);
    add_stage(record, r::kFragmentShaderUniformsAddress, input.fragment);
    record.add(r::kNeverDeferFepDepthWrites, input.never_defer_fep_depth_writes);
    add_common_flags<Ids71>(record, input, vpm);
  }
  result->record_offset = offset;
  ShaderStateError e = encode_into(version, layout, record, out, offset, result);
  if (e != ShaderStateError::None) [[unlikely]] return e;
  offset += cl::layout_bytes(layout);

  for (const VertexAttribute& a : attribute_view) {
    namespace ar = cl::gl_shader_state_attribute_record;
    Fields f;
    f.add(ar::kMaximumIndex, a.max_index);
    f.add(ar::kStride, a.stride);
    f.add(ar::kInstanceDivisor, a.instance_divisor);
    f.add(ar::kNumberOfValuesReadByVertexShader, a.vs_reads);
    f.add(ar::kNumberOfValuesReadByCoordinateShader, a.cs_reads);
    f.add(ar::kReadAsIntUint, a.read_as_int);
    f.add(ar::kNormalizedIntType, a.normalized);
    f.add(ar::kSignedIntType, a.is_signed);
    f.add(ar::kType, static_cast<uint32_t>(a.type));
    f.add(ar::kVecSize, vec_size_field(a.components));
    f.add(ar::kAddress, a.address);
    e = encode_into(version, cl::kGlShaderStateAttributeRecord, f, out, offset, result);
    if (e != ShaderStateError::None) [[unlikely]] return e;
    offset += cl::layout_bytes(cl::kGlShaderStateAttributeRecord);
  }

  result->record_layout = layout;
  result->packet_layout = input.geometry != nullptr ? cl::kGlShaderStateIncludingGs : cl::kGlShaderState;
  result->bytes = offset;
  result->attribute_count = count;
  result->vpm = vpm;
  return ShaderStateError::None;
}

}  // namespace hardware::vc6_v3d
