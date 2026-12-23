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

#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueControlStream.hpp"
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueCsbPack.hpp"

namespace hardware::pvr_rogue {

namespace {

namespace vdm = csb::vdmctrl;
namespace cdm = csb::cdmctrl;

// Collects the words of one block; every setter's failure is remembered, so a block is either whole and correct or refused.
class BlockBuilder {
 public:
  explicit BlockBuilder(CsBlock* out) : out_(out) { *out_ = CsBlock{}; }

  // Starts the next dword group of `dwords` words.
  void next(uint32_t dwords) {
    if (out_->count + dwords > kCsMaxBlockWords) [[unlikely]] {
      ok_ = false;
      return;
    }
    first_ = out_->count;
    size_ = dwords;
    out_->count += dwords;
  }
  void header(const csb::Field& f) { ok_ = ok_ && csb::set_default(group(), f); }
  void value(const csb::Field& f, uint64_t v) { ok_ = ok_ && csb::set(group(), f, v); }
  template <class E>
  void value(const csb::Field& f, E v) { ok_ = ok_ && csb::set(group(), f, v); }
  void flag(const csb::Field& f, bool v) { ok_ = ok_ && csb::set(group(), f, uint64_t{v}); }
  void address(const csb::Field& f, uint64_t a) { ok_ = ok_ && csb::set_address(group(), f, a); }
  void bytes(const csb::Field& f, uint64_t b) { ok_ = ok_ && csb::set_bytes(group(), f, b); }

  [[nodiscard]] CsStatus finish() {
    if (!ok_) [[unlikely]] {
      *out_ = CsBlock{};
      return CsStatus::Invalid;
    }
    return CsStatus::Ok;
  }

 private:
  ArrayView<uint32_t> group() const { return ArrayView<uint32_t>(out_->words).subview(first_, size_); }

  CsBlock* out_;
  uint32_t first_ = 0, size_ = 0;
  bool ok_ = true;
};

constexpr uint32_t index_bytes(vdm::IndexSize size) {
  return size == vdm::IndexSize::kB8 ? 1u : size == vdm::IndexSize::kB16 ? 2u : 4u;
}

}  // namespace

CsStatus encode_ppp_state_update(uint64_t address, uint32_t word_count, CsBlock* out) {
  // The PPP state block is at most 31 dwords (section 11) and is never empty: it has its header.
  if (word_count == 0 || word_count > 31) [[unlikely]] {
    *out = CsBlock{};
    return CsStatus::Invalid;
  }
  BlockBuilder b(out);
  b.next(vdm::PppState0::kDwords);
  b.header(vdm::PppState0::block_type);
  b.value(vdm::PppState0::word_count, word_count);
  b.address(vdm::PppState0::addrmsb, address);
  b.next(vdm::PppState1::kDwords);
  b.address(vdm::PppState1::addrlsb, address);
  return b.finish();
}

CsStatus encode_pds_state_update(const VdmPdsState& s, CsBlock* out) {
  BlockBuilder b(out);
  b.next(vdm::PdsState0::kDwords);
  b.header(vdm::PdsState0::block_type);
  b.value(vdm::PdsState0::dm_target, s.dm_target);
  b.value(vdm::PdsState0::usc_target, s.usc_target);
  b.bytes(vdm::PdsState0::usc_common_size, s.usc_common_bytes);
  b.bytes(vdm::PdsState0::usc_unified_size, s.usc_unified_bytes);
  b.bytes(vdm::PdsState0::pds_temp_size, s.pds_temp_bytes);
  b.bytes(vdm::PdsState0::pds_data_size, s.pds_data_bytes);
  b.next(vdm::PdsState1::kDwords);
  b.address(vdm::PdsState1::pds_data_addr, s.pds_data_address);
  b.value(vdm::PdsState1::sd_type, s.sd_type);
  b.value(vdm::PdsState1::sd_next_type, s.sd_next_type);
  b.next(vdm::PdsState2::kDwords);
  b.address(vdm::PdsState2::pds_code_addr, s.pds_code_address);
  return b.finish();
}

CsStatus encode_vdm_state_update(const VdmState& s, CsBlock* out) {
  if (s.tess_enable || s.gs_enable) [[unlikely]] {
    *out = CsBlock{};
    return CsStatus::Unsupported;
  }
  // The cut index is used only when it is sent.
  if (s.cut_index_enable && !s.cut_index_present) [[unlikely]] {
    *out = CsBlock{};
    return CsStatus::Invalid;
  }
  BlockBuilder b(out);
  b.next(vdm::VdmState0::kDwords);
  b.header(vdm::VdmState0::block_type);
  b.flag(vdm::VdmState0::cut_index_present, s.cut_index_present);
  b.flag(vdm::VdmState0::vs_data_addr_present, s.vs_data_present);
  b.flag(vdm::VdmState0::vs_other_present, s.vs_other_present);
  b.value(vdm::VdmState0::cam_size, s.cam_size);
  b.value(vdm::VdmState0::uvs_scratch_size_select, s.uvs_scratch_size_select);
  b.flag(vdm::VdmState0::cut_index_enable, s.cut_index_enable);
  b.value(vdm::VdmState0::flatshade_control, s.flatshade_control);
  b.flag(vdm::VdmState0::generate_primitive_id, s.generate_primitive_id);
  if (s.cut_index_present) {
    b.next(vdm::VdmState1::kDwords);
    b.value(vdm::VdmState1::cut_index, s.cut_index);
  }
  if (s.vs_data_present) {
    b.next(vdm::VdmState2::kDwords);
    b.address(vdm::VdmState2::vs_pds_data_base_addr, s.vs_pds_data_address);
  }
  if (s.vs_other_present) {
    b.next(vdm::VdmState3::kDwords);
    b.address(vdm::VdmState3::vs_pds_code_base_addr, s.vs_pds_code_address);
    b.next(vdm::VdmState4::kDwords);
    b.bytes(vdm::VdmState4::vs_output_size, s.vs_output_bytes);
    b.next(vdm::VdmState5::kDwords);
    b.flag(vdm::VdmState5::vs_max_instances_ext, s.vs_max_instances_ext);
    b.value(vdm::VdmState5::vs_max_instances, s.vs_max_instances);
    b.bytes(vdm::VdmState5::vs_usc_common_size, s.vs_usc_common_bytes);
    b.bytes(vdm::VdmState5::vs_usc_unified_size, s.vs_usc_unified_bytes);
    b.bytes(vdm::VdmState5::vs_pds_temp_size, s.vs_pds_temp_bytes);
    b.bytes(vdm::VdmState5::vs_pds_data_size, s.vs_pds_data_bytes);
  }
  return b.finish();
}

CsStatus encode_index_list(const VdmIndexList& l, bool core_degenerate_culling, CsBlock* out) {
  if (l.degenerate_cull && !core_degenerate_culling) [[unlikely]] {
    *out = CsBlock{};
    return CsStatus::Unsupported;
  }
  const bool bad_index_address = l.indexed && (l.index_address % index_bytes(l.index_size)) != 0;
  const bool bad_patch = (l.topology == vdm::PrimitiveTopology::kPatchList) != (l.patch_count != 0);
  // A direct draw states its count; an indirect one reads it (and the instance count) from memory.
  const bool bad_count = l.indirect ? (l.count_present || l.instance_count != 1) : !l.count_present;
  if (bad_index_address || bad_patch || bad_count || l.instance_count == 0) [[unlikely]] {
    *out = CsBlock{};
    return CsStatus::Invalid;
  }
  const bool instances = l.instance_count > 1;
  BlockBuilder b(out);
  b.next(vdm::IndexList0::kDwords);
  b.header(vdm::IndexList0::block_type);
  b.flag(vdm::IndexList0::index_addr_present, l.indexed);
  b.flag(vdm::IndexList0::index_count_present, l.count_present);
  b.flag(vdm::IndexList0::index_instance_count_present, instances);
  b.flag(vdm::IndexList0::index_offset_present, l.offset_present);
  b.flag(vdm::IndexList0::start_present, l.start_present);
  b.flag(vdm::IndexList0::indirect_addr_present, l.indirect);
  b.flag(vdm::IndexList0::split_count_present, l.split_present);
  if (core_degenerate_culling) b.flag(vdm::IndexList0::degen_cull_enable, l.degenerate_cull);
  b.value(vdm::IndexList0::index_size, l.index_size);
  b.value(vdm::IndexList0::patch_count, l.patch_count);
  b.value(vdm::IndexList0::primitive_topology, l.topology);
  if (l.indexed) {
    b.address(vdm::IndexList0::index_base_addrmsb, l.index_address);
    b.next(vdm::IndexList1::kDwords);
    b.address(vdm::IndexList1::index_base_addrlsb, l.index_address);
  }
  if (l.count_present) {
    b.next(vdm::IndexList2::kDwords);
    b.value(vdm::IndexList2::index_count, l.index_count);
  }
  if (instances) {
    b.next(vdm::IndexList3::kDwords);
    b.value(vdm::IndexList3::instance_count, l.instance_count - 1);
  }
  if (l.offset_present) {
    b.next(vdm::IndexList4::kDwords);
    b.value(vdm::IndexList4::index_offset, l.index_offset);
  }
  if (l.start_present) {
    b.next(vdm::IndexList5::kDwords);
    b.value(vdm::IndexList5::start_index, l.start_index);
    b.next(vdm::IndexList6::kDwords);
    b.value(vdm::IndexList6::start_instance, l.start_instance);
  }
  if (l.indirect) {
    b.next(vdm::IndexList7::kDwords);
    b.address(vdm::IndexList7::indirect_base_addrmsb, l.indirect_address);
    b.next(vdm::IndexList8::kDwords);
    b.address(vdm::IndexList8::indirect_base_addrlsb, l.indirect_address);
  }
  if (l.split_present) {
    b.next(vdm::IndexList9::kDwords);
    b.value(vdm::IndexList9::split_count, l.split_count);
  }
  return b.finish();
}

CsStatus encode_compute_kernel(const CdmKernel& k, CsBlock* out) {
  if (k.event_object) [[unlikely]] {
    *out = CsBlock{};
    return CsStatus::Unsupported;
  }
  bool bad = k.max_instances == 0 || k.max_instances > 32;
  for (uint32_t i = 0; i < 3; ++i) {
    bad |= k.workgroup_size[i] == 0 || k.workgroup_size[i] > 512;
    bad |= !k.indirect && k.workgroups[i] == 0;
  }
  if (bad) [[unlikely]] {
    *out = CsBlock{};
    return CsStatus::Invalid;
  }
  BlockBuilder b(out);
  b.next(cdm::Kernel0::kDwords);
  b.header(cdm::Kernel0::block_type);
  b.flag(cdm::Kernel0::indirect_present, k.indirect);
  b.flag(cdm::Kernel0::global_offsets_present, k.global_offsets_present);
  b.flag(cdm::Kernel0::event_object_present, false);
  b.bytes(cdm::Kernel0::usc_common_size, k.usc_common_bytes);
  b.bytes(cdm::Kernel0::usc_unified_size, k.usc_unified_bytes);
  b.bytes(cdm::Kernel0::pds_temp_size, k.pds_temp_bytes);
  b.bytes(cdm::Kernel0::pds_data_size, k.pds_data_bytes);
  b.value(cdm::Kernel0::usc_target, k.usc_target);
  b.flag(cdm::Kernel0::fence, k.fence);
  b.next(cdm::Kernel1::kDwords);
  b.address(cdm::Kernel1::data_addr, k.pds_data_address);
  b.value(cdm::Kernel1::sd_type, k.sd_type);
  b.flag(cdm::Kernel1::usc_common_shared, k.usc_common_shared);
  b.next(cdm::Kernel2::kDwords);
  b.address(cdm::Kernel2::code_addr, k.pds_code_address);
  b.flag(cdm::Kernel2::one_wg_per_task, k.one_workgroup_per_task);
  if (k.indirect) {
    b.next(cdm::Kernel6::kDwords);
    b.address(cdm::Kernel6::indirect_addrmsb, k.indirect_address);
    b.next(cdm::Kernel7::kDwords);
    b.address(cdm::Kernel7::indirect_addrlsb, k.indirect_address);
  } else {
    b.next(cdm::Kernel3::kDwords);
    b.value(cdm::Kernel3::workgroup_x, k.workgroups[0] - 1);
    b.next(cdm::Kernel4::kDwords);
    b.value(cdm::Kernel4::workgroup_y, k.workgroups[1] - 1);
    b.next(cdm::Kernel5::kDwords);
    b.value(cdm::Kernel5::workgroup_z, k.workgroups[2] - 1);
  }
  b.next(cdm::Kernel8::kDwords);
  b.value(cdm::Kernel8::max_instances, k.max_instances == 32 ? 0 : k.max_instances);
  b.value(cdm::Kernel8::workgroup_size_x, k.workgroup_size[0] - 1);
  b.value(cdm::Kernel8::workgroup_size_y, k.workgroup_size[1] - 1);
  b.value(cdm::Kernel8::workgroup_size_z, k.workgroup_size[2] - 1);
  if (k.global_offsets_present) {
    b.next(cdm::Kernel9::kDwords);
    b.value(cdm::Kernel9::global_offset_x, k.global_offset[0]);
    b.next(cdm::Kernel10::kDwords);
    b.value(cdm::Kernel10::global_offset_y, k.global_offset[1]);
    b.next(cdm::Kernel11::kDwords);
    b.value(cdm::Kernel11::global_offset_z, k.global_offset[2]);
  }
  return b.finish();
}

CsStatus encode_stream_link(CsKind kind, uint64_t address, bool with_return, CsBlock* out) {
  BlockBuilder b(out);
  if (kind == CsKind::Vdm) {
    b.next(vdm::StreamLink0::kDwords);
    b.header(vdm::StreamLink0::block_type);
    b.flag(vdm::StreamLink0::with_return, with_return);
    b.address(vdm::StreamLink0::link_addrmsb, address);
    b.next(vdm::StreamLink1::kDwords);
    b.address(vdm::StreamLink1::link_addrlsb, address);
    return b.finish();
  }
  if (with_return) [[unlikely]] {
    *out = CsBlock{};
    return CsStatus::Invalid;   // the CDM link has no return form
  }
  b.next(cdm::StreamLink0::kDwords);
  b.header(cdm::StreamLink0::block_type);
  b.address(cdm::StreamLink0::link_addrmsb, address);
  b.next(cdm::StreamLink1::kDwords);
  b.address(cdm::StreamLink1::link_addrlsb, address);
  return b.finish();
}

CsStatus encode_stream_terminate(CsKind kind, bool context, CsBlock* out) {
  BlockBuilder b(out);
  if (kind == CsKind::Vdm) {
    b.next(vdm::StreamTerminate::kDwords);
    b.header(vdm::StreamTerminate::block_type);
    b.flag(vdm::StreamTerminate::context, context);
    return b.finish();
  }
  if (context) [[unlikely]] {
    *out = CsBlock{};
    return CsStatus::Invalid;   // the CDM terminate word has no context bit
  }
  b.next(cdm::StreamTerminate::kDwords);
  b.header(cdm::StreamTerminate::block_type);
  return b.finish();
}

void encode_stream_return(CsBlock* out) {
  BlockBuilder b(out);
  b.next(vdm::StreamReturn::kDwords);
  b.header(vdm::StreamReturn::block_type);
  (void)b.finish();   // a fixed word: cannot fail
}

// ---- Writer ------------------------------------------------------------------------------------------------------------------------------------

CsStatus PvrRogueCsWriter::take_segment(CsSegment* out) {
  CsSegment next;
  if (!source_.next_segment(&next)) [[unlikely]] return CsStatus::NoMemory;
  const uint64_t bytes = next.words.size_bytes();
  const bool bad = next.words.size() < kMinSegmentWords || (next.gpu_address & 3) != 0 || (next.gpu_address >> csb::kGpuAddressBits) != 0 ||
                   bytes > (uint64_t{1} << csb::kGpuAddressBits) - next.gpu_address;
  if (bad) [[unlikely]] return CsStatus::BadSegment;
  *out = next;
  ++segments_;
  return CsStatus::Ok;
}

void PvrRogueCsWriter::put(ArrayView<const uint32_t> block) {
  // The caller made room: copy_from cannot fail here.
  (void)current_.words.subview(used_).copy_from(block);
  used_ += block.size();
  words_written_ += block.size();
}

CsStatus PvrRogueCsWriter::begin() {
  if (begun_) [[unlikely]] return CsStatus::Ended;
  CsSegment first;
  const CsStatus status = take_segment(&first);
  if (status != CsStatus::Ok) [[unlikely]] return status;
  current_ = first;
  used_ = 0;
  start_address_ = first.gpu_address;
  begun_ = true;
  return CsStatus::Ok;
}

CsStatus PvrRogueCsWriter::emit(ArrayView<const uint32_t> block) {
  if (!begun_ || ended_) [[unlikely]] return CsStatus::Ended;
  if (block.empty() || block.size() > kCsMaxBlockWords) [[unlikely]] return CsStatus::Invalid;
  if (used_ + block.size() > current_.words.size() - kReservedWords) {
    // Full: the next segment first (a failure leaves this one as it was, with its reserved tail free), then the link in the tail.
    CsSegment next;
    const CsStatus status = take_segment(&next);
    if (status != CsStatus::Ok) [[unlikely]] return status;
    CsBlock link;
    const CsStatus linked = encode_stream_link(kind_, next.gpu_address, false, &link);
    if (linked != CsStatus::Ok) [[unlikely]] return linked;   // checked by take_segment: cannot happen
    put(link.view());
    current_ = next;
    used_ = 0;
  }
  put(block);
  return CsStatus::Ok;
}

CsStatus PvrRogueCsWriter::finish(const CsBlock& last) {
  const CsStatus status = emit(last);
  if (status != CsStatus::Ok) [[unlikely]] return status;
  ended_ = true;
  return CsStatus::Ok;
}

CsStatus PvrRogueCsWriter::terminate(bool context) {
  CsBlock word;
  const CsStatus status = encode_stream_terminate(kind_, context, &word);
  if (status != CsStatus::Ok) [[unlikely]] return status;
  return finish(word);
}

CsStatus PvrRogueCsWriter::finish_with_return() {
  if (kind_ != CsKind::Vdm) [[unlikely]] return CsStatus::Invalid;
  CsBlock word;
  encode_stream_return(&word);
  return finish(word);
}

}  // namespace hardware::pvr_rogue
