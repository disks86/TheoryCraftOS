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

// The PowerVR Rogue control streams (PowerVrRogue/PvrRogueControlStream, PvrRogueCsbPack, the generated PvrRogueCsb.hpp): the generated layouts
// against words worked out by hand from PowerVrRogue.ControlStream.md, every field check of the packer (width, MAX_SIZE, address alignment, the
// 40-bit range, units, defaults, fields across two dwords), each VDM and CDM block with its presence rules and minus-one counts, and the writer:
// segments chained by STREAM_LINK, the reserved tail (link + 64-byte guard) never written past, failure of the segment source, bad segments, use
// after termination; a random stream walked back through its links block by block.
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <random>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueControlStream.hpp"
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueCsbPack.hpp"

using namespace hardware;
using namespace hardware::pvr_rogue;
namespace vdm = hardware::pvr_rogue::csb::vdmctrl;
namespace cdm = hardware::pvr_rogue::csb::cdmctrl;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

void test_pack() {
  uint32_t w[2] = {};
  ArrayView<uint32_t> v(w);
  // VDM PPP_STATE0: block type 31:29 default 0, word_count 15:8, addrmsb 7:0.
  CHECK(vdm::PppState0::block_type.low == 29 && vdm::PppState0::block_type.width == 3 && vdm::PppState0::block_type.has_default);
  CHECK(vdm::PppState0::word_count.low == 8 && vdm::PppState0::word_count.width == 8);
  CHECK(cdm::Kernel0::block_type.low == 30 && cdm::Kernel0::block_type.width == 2);
  CHECK(cdm::Kernel0::usc_common_size.unit == 64 && cdm::Kernel0::usc_common_size.max == 256);
  CHECK(vdm::IndexList0::degen_cull_enable.conditional && !vdm::IndexList0::index_size.conditional);
  CHECK(csb::pdsinst::DoutFieldsDoutdSrc0::kDwords == 2 && csb::pdsinst::DoutFieldsDoutdSrc0::sbase.width == 40);
  CHECK(csb::cr::kPmVheapTableSize == 0x180 && vdm::kGuardSizeDefault == 64);

  CHECK(csb::set(v, vdm::PppState0::word_count, 0xFF));
  CHECK(w[0] == 0xFF00);
  CHECK(!csb::set(v, vdm::PppState0::word_count, 0x100));   // too wide: nothing written
  CHECK(w[0] == 0xFF00);
  CHECK(csb::set(v, vdm::PppState0::word_count, 3) && w[0] == 0x300);   // replaces the old value only
  CHECK(!csb::set(v, vdm::PppState0::addrmsb, 1));                      // an address field through the plain setter
  CHECK(csb::set(v, vdm::PppState0::block_type, 1) && csb::get(v, vdm::PppState0::block_type) == 1);   // a raw enumeration value
  CHECK(!csb::set(v, vdm::PppState0::block_type, 8));
  CHECK(csb::set(v, vdm::PppState0::block_type, vdm::BlockType::kStreamTerminate) && csb::get(v, vdm::PppState0::block_type) == 6);
  // MAX_SIZE below the width.
  uint32_t k[1] = {};
  CHECK(csb::set(ArrayView<uint32_t>(k), cdm::Kernel0::usc_common_size, 256));
  CHECK(!csb::set(ArrayView<uint32_t>(k), cdm::Kernel0::usc_common_size, 257));
  CHECK(!csb::set_bytes(ArrayView<uint32_t>(k), cdm::Kernel0::usc_common_size, 256 * 64 + 1));   // rounds up to 257 units
  CHECK(csb::set_bytes(ArrayView<uint32_t>(k), cdm::Kernel0::usc_common_size, 65) && csb::get(ArrayView<uint32_t>(k), cdm::Kernel0::usc_common_size) == 2);
  CHECK(!csb::set_bytes(ArrayView<uint32_t>(k), cdm::Kernel0::fence, 1));   // no unit
  // A 40-bit address across two dwords, and a field above it.
  uint32_t d[2] = {};
  ArrayView<uint32_t> dv(d);
  CHECK(csb::set_address(dv, csb::pdsinst::DoutFieldsDoutdSrc0::sbase, 0xAB'1234'5678));
  CHECK(d[0] == 0x12345678 && d[1] == 0xAB);
  CHECK(csb::set(dv, csb::pdsinst::DoutFieldsDoutdSrc0::doffset, 0x1FFF) && d[1] == (0xABu | 0x1FFFu << 8) && d[0] == 0x12345678);
  CHECK(csb::get(dv, csb::pdsinst::DoutFieldsDoutdSrc0::sbase) == 0xAB'1234'5678);
  CHECK(!csb::set_address(dv, csb::pdsinst::DoutFieldsDoutdSrc0::sbase, uint64_t{1} << 40));
  // Alignment and range of shifted addresses.
  uint32_t p[1] = {};
  ArrayView<uint32_t> pv(p);
  CHECK(!csb::set_address(pv, vdm::PdsState1::pds_data_addr, 0x18));          // not 16-byte aligned
  CHECK(!csb::set_address(pv, vdm::PdsState1::pds_data_addr, 0x1'0000'0000));  // a whole address: beyond the field
  CHECK(csb::set_address(pv, vdm::PdsState1::pds_data_addr, 0xFFFF'FFF0) && p[0] == 0xFFFFFFF0);
  CHECK(!csb::set_address(pv, vdm::PppState1::addrlsb, 0x2));
  CHECK(csb::set_address(pv, vdm::PppState1::addrlsb, 0xFF'8765'4324) && p[0] == 0x87654324);   // the low half keeps its bits only
  // Fields outside the view.
  uint32_t one[1] = {};
  CHECK(!csb::set_address(ArrayView<uint32_t>(one), csb::pdsinst::DoutFieldsDoutdSrc0::sbase, 0x10));
  // Signed fields (none in these sections: a field made for the test).
  constexpr csb::Field s{4, 4, csb::FieldKind::Int, 0, 0, false, false, 0, 0};
  uint32_t sw[1] = {};
  CHECK(csb::set_signed(ArrayView<uint32_t>(sw), s, -8) && sw[0] == 0x80);
  CHECK(csb::set_signed(ArrayView<uint32_t>(sw), s, 7) && sw[0] == 0x70);
  CHECK(!csb::set_signed(ArrayView<uint32_t>(sw), s, 8) && !csb::set_signed(ArrayView<uint32_t>(sw), s, -9));
  CHECK(!csb::set_default(ArrayView<uint32_t>(sw), s));
}

void test_vdm_blocks() {
  CsBlock b;
  // PPP_STATE0/1 for a 12-dword block at 0x12_3456_7890.
  CHECK(encode_ppp_state_update(0x12'3456'7890, 12, &b) == CsStatus::Ok);
  CHECK(b.count == 2 && b.words[0] == (0u << 29 | 12u << 8 | 0x12) && b.words[1] == 0x34567890);
  CHECK(encode_ppp_state_update(0x12'3456'7892, 12, &b) == CsStatus::Invalid && b.count == 0);
  CHECK(encode_ppp_state_update(0x1000, 0, &b) == CsStatus::Invalid);
  CHECK(encode_ppp_state_update(0x1000, 32, &b) == CsStatus::Invalid);
  CHECK(encode_ppp_state_update(uint64_t{1} << 40, 4, &b) == CsStatus::Invalid);

  // PDS_STATE0..2.
  VdmPdsState pds;
  pds.dm_target = vdm::DmTarget::kDdm;
  pds.usc_target = vdm::UscTarget::kAny;
  pds.usc_common_bytes = 130;    // 3 units of 64
  pds.usc_unified_bytes = 32;    // 2 of 16
  pds.pds_temp_bytes = 16;       // 1
  pds.pds_data_bytes = 48;       // 3
  pds.pds_data_address = 0x1230;
  pds.sd_type = vdm::SdType::kPds;
  pds.sd_next_type = vdm::SdType::kUsc;
  pds.pds_code_address = 0x4560;
  CHECK(encode_pds_state_update(pds, &b) == CsStatus::Ok && b.count == 3);
  CHECK(b.words[0] == (1u << 29 | 1u << 28 | 1u << 25 | 3u << 16 | 2u << 10 | 1u << 6 | 3u));
  CHECK(b.words[1] == (0x1230u | 1u << 2 | 2u));
  CHECK(b.words[2] == 0x4560);
  pds.pds_temp_bytes = 16 * 16;   // 16 units: the field has 4 bits
  CHECK(encode_pds_state_update(pds, &b) == CsStatus::Invalid && b.count == 0);

  // VDM_STATE0 alone, then with every optional word.
  VdmState s;
  s.cam_size = 0x7F;
  s.flatshade_control = vdm::FlatshadeControl::kVertex2;
  s.generate_primitive_id = true;
  CHECK(encode_vdm_state_update(s, &b) == CsStatus::Ok && b.count == 1);
  CHECK(b.words[0] == (2u << 29 | 0x7Fu << 7 | 2u << 1 | 1u));
  s.cut_index_present = true;
  s.cut_index_enable = true;
  s.cut_index = 0xFFFFFFFF;
  s.vs_data_present = true;
  s.vs_pds_data_address = 0xABC0;
  s.vs_other_present = true;
  s.vs_pds_code_address = 0xDEF0;
  s.vs_output_bytes = 4 * 17;
  s.vs_max_instances = 16;
  s.vs_max_instances_ext = true;
  s.vs_usc_common_bytes = 64;
  s.vs_usc_unified_bytes = 17;    // 2 units
  s.vs_pds_temp_bytes = 32;
  s.vs_pds_data_bytes = 16;
  s.uvs_scratch_size_select = vdm::UvsScratchSizeSelect::kOne;
  CHECK(encode_vdm_state_update(s, &b) == CsStatus::Ok && b.count == 6);
  CHECK(b.words[0] == (2u << 29 | 1u << 28 | 1u << 27 | 1u << 26 | 0x7Fu << 7 | 1u << 6 | 1u << 5 | 2u << 1 | 1u));
  CHECK(b.words[1] == 0xFFFFFFFF && b.words[2] == 0xABC0 && b.words[3] == 0xDEF0 && b.words[4] == 17);
  CHECK(b.words[5] == (1u << 31 | 16u << 25 | 1u << 16 | 2u << 10 | 2u << 6 | 1u));
  // Only VDM_STATE3..5 present: they follow VDM_STATE0 directly.
  VdmState other;
  other.vs_other_present = true;
  other.vs_pds_code_address = 0x10;
  CHECK(encode_vdm_state_update(other, &b) == CsStatus::Ok && b.count == 4 && b.words[1] == 0x10);
  VdmState bad = s;
  bad.cut_index_present = false;   // enabled without the index
  CHECK(encode_vdm_state_update(bad, &b) == CsStatus::Invalid);
  bad = s;
  bad.tess_enable = true;
  CHECK(encode_vdm_state_update(bad, &b) == CsStatus::Unsupported && b.count == 0);
  bad = s;
  bad.gs_enable = true;
  CHECK(encode_vdm_state_update(bad, &b) == CsStatus::Unsupported);
  bad = s;
  bad.vs_max_instances = 32;
  CHECK(encode_vdm_state_update(bad, &b) == CsStatus::Invalid);
  bad = s;
  bad.vs_output_bytes = 4 * 256;
  CHECK(encode_vdm_state_update(bad, &b) == CsStatus::Invalid);
}

void test_index_list() {
  CsBlock b;
  VdmIndexList l;
  l.index_count = 3;
  CHECK(encode_index_list(l, false, &b) == CsStatus::Ok && b.count == 2);
  CHECK(b.words[0] == (3u << 29 | 1u << 27 | 2u << 17 | 6u << 8) && b.words[1] == 3);
  // Indexed, instanced, offset, start, split, on a core with degenerate culling.
  l.indexed = true;
  l.index_size = vdm::IndexSize::kB16;
  l.index_address = 0x56'0000'1002;
  l.instance_count = 5;
  l.offset_present = true;
  l.index_offset = 7;
  l.start_present = true;
  l.start_index = 9;
  l.start_instance = 11;
  l.split_present = true;
  l.split_count = 0xFFFF;
  l.degenerate_cull = true;
  CHECK(encode_index_list(l, true, &b) == CsStatus::Ok && b.count == 8);
  CHECK(b.words[0] == (3u << 29 | 1u << 28 | 1u << 27 | 1u << 26 | 1u << 25 | 1u << 24 | 1u << 22 | 1u << 19 | 1u << 17 | 6u << 8 | 0x56u));
  CHECK(b.words[1] == 0x1002 && b.words[2] == 3 && b.words[3] == 4 && b.words[4] == 7 && b.words[5] == 9 && b.words[6] == 11 && b.words[7] == 0xFFFF);
  CHECK(encode_index_list(l, false, &b) == CsStatus::Unsupported && b.count == 0);   // degenerate culling on a core without it
  VdmIndexList x = l;
  x.degenerate_cull = false;
  CHECK(encode_index_list(x, false, &b) == CsStatus::Ok && (b.words[0] & (1u << 19)) == 0);
  x.index_address = 0x1001;   // not aligned to 16-bit indices
  CHECK(encode_index_list(x, false, &b) == CsStatus::Invalid);
  x = l;
  x.degenerate_cull = false;
  x.instance_count = 0;
  CHECK(encode_index_list(x, false, &b) == CsStatus::Invalid);
  x.instance_count = 1;
  x.split_count = 0x10000;
  CHECK(encode_index_list(x, false, &b) == CsStatus::Invalid);
  // Patches need a patch count, and only patches have one.
  VdmIndexList patches;
  patches.topology = vdm::PrimitiveTopology::kPatchList;
  patches.index_count = 4;
  CHECK(encode_index_list(patches, false, &b) == CsStatus::Invalid);
  patches.patch_count = 3;
  CHECK(encode_index_list(patches, false, &b) == CsStatus::Ok && ((b.words[0] >> 12) & 0x1F) == 3);
  patches.patch_count = 32;
  CHECK(encode_index_list(patches, false, &b) == CsStatus::Invalid);
  VdmIndexList tris;
  tris.patch_count = 3;
  CHECK(encode_index_list(tris, false, &b) == CsStatus::Invalid);
  // Indirect: the address in INDEX_LIST7/8, no count words.
  VdmIndexList ind;
  ind.indirect = true;
  ind.count_present = false;
  ind.indirect_address = 0x3'0000'0010;
  CHECK(encode_index_list(ind, false, &b) == CsStatus::Ok && b.count == 3);
  CHECK(b.words[0] == (3u << 29 | 1u << 23 | 2u << 17 | 6u << 8) && b.words[1] == 3 && b.words[2] == 0x10);
  ind.indirect_address = 0x12;
  CHECK(encode_index_list(ind, false, &b) == CsStatus::Invalid);
  ind.indirect_address = 0x10;
  ind.count_present = true;
  CHECK(encode_index_list(ind, false, &b) == CsStatus::Invalid);
  VdmIndexList direct;
  direct.count_present = false;
  CHECK(encode_index_list(direct, false, &b) == CsStatus::Invalid);
}

void test_cdm_and_structure() {
  CsBlock b;
  CdmKernel k;
  k.workgroups[0] = 10;
  k.workgroups[1] = 1;
  k.workgroups[2] = 2;
  k.usc_common_bytes = 128;
  k.usc_unified_bytes = 16;
  k.pds_temp_bytes = 32;
  k.pds_data_bytes = 64;
  k.usc_target = cdm::UscTarget::kAny;
  k.fence = true;
  k.pds_data_address = 0x100;
  k.sd_type = cdm::SdType::kUsc;
  k.usc_common_shared = true;
  k.pds_code_address = 0x200;
  k.one_workgroup_per_task = true;
  k.workgroup_size[0] = 512;
  k.workgroup_size[1] = 2;
  k.workgroup_size[2] = 1;
  CHECK(encode_compute_kernel(k, &b) == CsStatus::Ok && b.count == 7);
  CHECK(b.words[0] == (0u << 30 | 2u << 18 | 1u << 12 | 2u << 8 | 4u << 2 | 1u << 1 | 1u));
  CHECK(b.words[1] == (0x100u | 2u << 2 | 1u << 1) && b.words[2] == (0x200u | 1u));
  CHECK(b.words[3] == 9 && b.words[4] == 0 && b.words[5] == 1);
  CHECK(b.words[6] == (0u << 27 | 511u << 18 | 1u << 9 | 0u));   // 32 instances are encoded as 0
  k.max_instances = 7;
  k.global_offsets_present = true;
  k.global_offset[0] = 1;
  k.global_offset[1] = 2;
  k.global_offset[2] = 3;
  CHECK(encode_compute_kernel(k, &b) == CsStatus::Ok && b.count == 10);
  CHECK((b.words[0] >> 28 & 1) == 1 && (b.words[6] >> 27) == 7 && b.words[7] == 1 && b.words[8] == 2 && b.words[9] == 3);
  CdmKernel ind = k;
  ind.indirect = true;
  ind.indirect_address = 0xFF'FFFF'FFFC;
  ind.global_offsets_present = false;
  CHECK(encode_compute_kernel(ind, &b) == CsStatus::Ok && b.count == 6);
  CHECK((b.words[0] >> 29 & 1) == 1 && b.words[3] == 0xFF && b.words[4] == 0xFFFFFFFC);
  CdmKernel bad = k;
  bad.workgroups[1] = 0;
  CHECK(encode_compute_kernel(bad, &b) == CsStatus::Invalid && b.count == 0);
  bad = k;
  bad.workgroup_size[2] = 513;
  CHECK(encode_compute_kernel(bad, &b) == CsStatus::Invalid);
  bad = k;
  bad.max_instances = 33;
  CHECK(encode_compute_kernel(bad, &b) == CsStatus::Invalid);
  bad = k;
  bad.usc_common_bytes = 257 * 64;
  CHECK(encode_compute_kernel(bad, &b) == CsStatus::Invalid);
  bad = k;
  bad.event_object = true;
  CHECK(encode_compute_kernel(bad, &b) == CsStatus::Unsupported);

  // Links, returns, terminates.
  CHECK(encode_stream_link(CsKind::Vdm, 0x7F'0000'0040, true, &b) == CsStatus::Ok && b.count == 2);
  CHECK(b.words[0] == (4u << 29 | 1u << 28 | 0x7Fu) && b.words[1] == 0x40);
  CHECK(encode_stream_link(CsKind::Cdm, 0x7F'0000'0040, false, &b) == CsStatus::Ok && b.words[0] == (1u << 30 | 0x7Fu) && b.words[1] == 0x40);
  CHECK(encode_stream_link(CsKind::Cdm, 0x40, true, &b) == CsStatus::Invalid);
  CHECK(encode_stream_link(CsKind::Vdm, 0x41, false, &b) == CsStatus::Invalid);
  CHECK(encode_stream_terminate(CsKind::Vdm, true, &b) == CsStatus::Ok && b.count == 1 && b.words[0] == (6u << 29 | 1u));
  CHECK(encode_stream_terminate(CsKind::Cdm, false, &b) == CsStatus::Ok && b.words[0] == 2u << 30);
  CHECK(encode_stream_terminate(CsKind::Cdm, true, &b) == CsStatus::Invalid);
  encode_stream_return(&b);
  CHECK(b.count == 1 && b.words[0] == 5u << 29);
}

constexpr uint32_t kSentinel = 0xDEADBEEF;

struct FakeSegments final : ICsSegmentSource {
  std::vector<std::vector<uint32_t>> buffers;
  std::vector<uint64_t> addresses;
  uint32_t limit = 1000;
  uint32_t words = 64;
  uint64_t next_address = 0x12'0000'0000;
  bool misalign = false, too_small = false, too_high = false;

  bool next_segment(CsSegment* out) override {
    if (buffers.size() >= limit) return false;
    buffers.emplace_back(too_small ? PvrRogueCsWriter::kMinSegmentWords - 1 : words, kSentinel);
    uint64_t address = next_address + (misalign ? 2 : 0);
    if (too_high) address = (uint64_t{1} << 40) - 16;
    addresses.push_back(address);
    next_address += 0x10000;
    out->words = ArrayView<uint32_t>(buffers.back().data(), buffers.back().size());
    out->gpu_address = address;
    return true;
  }
  // The CPU words at a GPU address.
  const uint32_t* at(uint64_t address) const {
    for (size_t i = 0; i < buffers.size(); ++i)
      if (address >= addresses[i] && address < addresses[i] + buffers[i].size() * 4) return &buffers[i][(address - addresses[i]) / 4];
    return nullptr;
  }
};

// Block length from its first word (only the blocks the test writes: CDM kernels with no optional words, CDM links and terminates).
uint32_t cdm_block_words(uint32_t first) {
  switch (first >> 30) {
    case 0: return 7;
    case 1: return 2;
    case 2: return 1;
  }
  return 0;
}

void test_writer() {
  // Use before begin, and bad segments.
  {
    FakeSegments src;
    PvrRogueCsWriter w(CsKind::Vdm, src);
    const uint32_t word[1] = {0};
    CHECK(w.emit(ArrayView<const uint32_t>(word)) == CsStatus::Ended);
    CHECK(w.terminate() == CsStatus::Ended);
  }
  {
    FakeSegments src;
    src.misalign = true;
    PvrRogueCsWriter w(CsKind::Vdm, src);
    CHECK(w.begin() == CsStatus::BadSegment);
  }
  {
    FakeSegments src;
    src.too_small = true;
    PvrRogueCsWriter w(CsKind::Vdm, src);
    CHECK(w.begin() == CsStatus::BadSegment);
  }
  {
    FakeSegments src;
    src.too_high = true;
    PvrRogueCsWriter w(CsKind::Vdm, src);
    CHECK(w.begin() == CsStatus::BadSegment);
  }
  {
    FakeSegments src;
    src.limit = 0;
    PvrRogueCsWriter w(CsKind::Vdm, src);
    CHECK(w.begin() == CsStatus::NoMemory);
  }
  // A segment of 40 words: 40 - 18 reserved = 22 usable. Six 3-word blocks fit (18), the seventh too (21), the eighth links.
  {
    FakeSegments src;
    src.words = 40;
    src.limit = 2;
    PvrRogueCsWriter w(CsKind::Vdm, src);
    CHECK(w.begin() == CsStatus::Ok);
    CHECK(w.start_address() == src.addresses[0]);
    CsBlock pds;
    VdmPdsState state;
    CHECK(encode_pds_state_update(state, &pds) == CsStatus::Ok && pds.count == 3);
    for (int i = 0; i < 7; ++i) CHECK(w.emit(pds) == CsStatus::Ok);
    CHECK(w.segments() == 1 && w.words_written() == 21);
    CHECK(w.emit(pds) == CsStatus::Ok);
    CHECK(w.segments() == 2 && w.words_written() == 21 + 2 + 3);
    const std::vector<uint32_t>& first = src.buffers[0];
    CHECK(first[21] == (4u << 29 | uint32_t(src.addresses[1] >> 32)) && first[22] == uint32_t(src.addresses[1]));
    for (size_t i = 23; i < first.size(); ++i) CHECK(first[i] == kSentinel);   // the guard is never written
    // The second segment: 7 more fit, then the source has nothing; the segment is left as it was.
    for (int i = 0; i < 6; ++i) CHECK(w.emit(pds) == CsStatus::Ok);
    CHECK(w.emit(pds) == CsStatus::NoMemory);
    CHECK(src.buffers[1][21] == kSentinel && w.segments() == 2);
    // The terminate word still fits before the reserved tail? 21 used + 1 <= 22: yes.
    CHECK(w.terminate() == CsStatus::Ok && src.buffers[1][21] == 6u << 29);
    CHECK(w.ended() && w.emit(pds) == CsStatus::Ended && w.terminate() == CsStatus::Ended && w.finish_with_return() == CsStatus::Ended);
    CHECK(w.begin() == CsStatus::Ended);
  }
  // Block size limits; CDM has no return form.
  {
    FakeSegments src;
    PvrRogueCsWriter w(CsKind::Cdm, src);
    CHECK(w.begin() == CsStatus::Ok);
    uint32_t big[kCsMaxBlockWords + 1] = {};
    CHECK(w.emit(ArrayView<const uint32_t>(big)) == CsStatus::Invalid);
    CHECK(w.emit(ArrayView<const uint32_t>()) == CsStatus::Invalid);
    CHECK(w.finish_with_return() == CsStatus::Invalid);
    CHECK(w.terminate(true) == CsStatus::Invalid);   // no context bit in the CDM terminate word
    CHECK(w.terminate() == CsStatus::Ok);
  }
  // A VDM sub-stream ends with STREAM_RETURN.
  {
    FakeSegments src;
    PvrRogueCsWriter w(CsKind::Vdm, src);
    CHECK(w.begin() == CsStatus::Ok && w.finish_with_return() == CsStatus::Ok && src.buffers[0][0] == 5u << 29);
  }
  // Random CDM streams over small segments, walked back through their links.
  std::mt19937 rng(1234);
  for (int round = 0; round < 50; ++round) {
    FakeSegments src;
    src.words = PvrRogueCsWriter::kMinSegmentWords + rng() % 40;
    PvrRogueCsWriter w(CsKind::Cdm, src);
    CHECK(w.begin() == CsStatus::Ok);
    std::vector<uint32_t> expected;
    const int kernels = 1 + rng() % 60;
    for (int i = 0; i < kernels; ++i) {
      CdmKernel k;
      k.workgroups[0] = 1 + rng() % 1000;
      k.pds_code_address = (rng() % 0x1000) * 16;
      CsBlock b;
      CHECK(encode_compute_kernel(k, &b) == CsStatus::Ok && b.count == 7);
      CHECK(w.emit(b) == CsStatus::Ok);
      expected.insert(expected.end(), b.words, b.words + b.count);
    }
    CHECK(w.terminate() == CsStatus::Ok);
    expected.push_back(2u << 30);
    // Walk.
    std::vector<uint32_t> seen;
    uint64_t address = w.start_address();
    for (int guard = 0; guard < 10000; ++guard) {
      const uint32_t* p = src.at(address);
      CHECK(p != nullptr);
      if (!p) break;
      const uint32_t n = cdm_block_words(p[0]);
      CHECK(n != 0);
      if (n == 2) {
        address = uint64_t(p[0] & 0xFF) << 32 | (p[1] & ~3u);
        continue;
      }
      seen.insert(seen.end(), p, p + n);
      if (n == 1) break;
      address += n * 4;
    }
    CHECK(seen == expected);
    for (size_t s = 0; s < src.buffers.size(); ++s) {
      const std::vector<uint32_t>& buf = src.buffers[s];
      for (size_t i = buf.size() - PvrRogueCsWriter::kGuardWords; i < buf.size(); ++i) CHECK(buf[i] == kSentinel);
    }
  }
}

}  // namespace

// The other file sections of the document (texstate, pbestate, cr, kmd_stream, ipf), fields typed by hand from their tables.
void test_other_sections() {
  namespace pbe = hardware::pvr_rogue::csb::pbestate;
  namespace tex = hardware::pvr_rogue::csb::texstate;
  namespace cr = hardware::pvr_rogue::csb::cr;
  namespace kmd = hardware::pvr_rogue::csb::kmd_stream;
  // PBE STATE_WORD0 address_low 31:0 (address >> 2) and STATE_WORD1 address_high 5:0 (address >> 34): one 40-bit address split in two.
  CHECK(pbe::StateWord0::address_low.low == 0 && pbe::StateWord0::address_low.width == 32 && pbe::StateWord0::address_low.shift == 2);
  CHECK(pbe::StateWord0::address_low.kind == csb::FieldKind::AddressLow && pbe::StateWord1::address_high.kind == csb::FieldKind::AddressHigh);
  uint32_t w0[1] = {}, w1[1] = {};
  const uint64_t address = 0xAB'CDEF'1234ull;
  CHECK(csb::set_address(ArrayView<uint32_t>(w0), pbe::StateWord0::address_low, address) && w0[0] == static_cast<uint32_t>(address >> 2));
  CHECK(csb::set_address(ArrayView<uint32_t>(w1), pbe::StateWord1::address_high, address) && w1[0] == (address >> 34));
  CHECK(!csb::set_address(ArrayView<uint32_t>(w0), pbe::StateWord0::address_low, address | 1));   // 4-byte aligned
  // STATE_WORD1: packmode 12:7, norm 13, source_pos 15:14, mrt_index 18:16; source_pos_offset_128 only on some cores.
  CHECK(pbe::StateWord1::packmode.low == 7 && pbe::StateWord1::packmode.width == 6 && pbe::StateWord1::norm.low == 13);
  CHECK(pbe::StateWord1::mrt_index.low == 16 && pbe::StateWord1::mrt_index.width == 3 && pbe::StateWord1::source_pos_offset_128.conditional);
  CHECK(static_cast<uint32_t>(pbe::Packmode::kU8u8u8u8) == 0 && static_cast<uint32_t>(pbe::Packmode::kF32) == 0x36 &&
        static_cast<uint32_t>(pbe::Packmode::kF32f32f32f32) == 0xD);
  CHECK(csb::set(ArrayView<uint32_t>(w1), pbe::StateWord1::packmode, pbe::Packmode::kF16f16f16f16) && ((w1[0] >> 7) & 0x3F) == 0xA);
  // REG_WORD0: linestride 49:34 in units of 2 pixels, memlayout 33:32, swizzles 31:20, size_z 55:52; REG_WORD1 sizes and clips.
  uint32_t r0[2] = {};
  CHECK(pbe::RegWord0::kDwords == 2 && pbe::RegWord0::linestride.low == 34 && pbe::RegWord0::linestride.width == 16 && pbe::RegWord0::linestride.unit == 2);
  CHECK(csb::set_bytes(ArrayView<uint32_t>(r0), pbe::RegWord0::linestride, 641) && r0[1] == (321u << 2));
  CHECK(csb::set(ArrayView<uint32_t>(r0), pbe::RegWord0::memlayout, pbe::Memlayout::kTwiddle2d) && r0[1] == (321u << 2 | 1));
  CHECK(pbe::RegWord0::swiz_chan3.low == 29 && pbe::RegWord0::swiz_chan0.low == 20 && pbe::RegWord0::minclip_x.low == 6 && pbe::RegWord0::minclip_x.width == 14);
  CHECK(pbe::RegWord1::size_x.low == 60 && pbe::RegWord1::maxclip_x.low == 32 && pbe::RegWord1::maxclip_y.width == 14 && pbe::RegWord1::size_y.low == 28);
  CHECK(static_cast<uint32_t>(pbe::Size::k16kPixel) == 14 && pbe::RegWord2::surface_y_size.low == 32);
  // TEXSTATE IMAGE_WORD0: textype 2:0, texformat 33:27 (MAX 127), width 47:34 and height 61:48 (minus one), smpcnt 63:62.
  CHECK(tex::ImageWord0::textype.low == 0 && tex::ImageWord0::texformat.low == 27 && tex::ImageWord0::texformat.width == 7);
  CHECK(tex::ImageWord0::width.low == 34 && tex::ImageWord0::height.low == 48 && tex::ImageWord0::smpcnt.low == 62 && tex::ImageWord0::minlod.low == 17);
  // SAMPLER_WORD0 texaddr_plane2_lo 63:50 (address >> 2) and SAMPLER_WORD1 texaddr_plane2_hi 23:0 (address >> 16): one address split in two.
  uint32_t s0[2] = {}, s1[2] = {};
  const uint64_t plane = 0x12'3456'789Cull;
  CHECK(csb::set_address(ArrayView<uint32_t>(s0), tex::SamplerWord0::texaddr_plane2_lo, plane) && csb::get(ArrayView<const uint32_t>(s0), tex::SamplerWord0::texaddr_plane2_lo) == ((plane >> 2) & 0x3FFF));
  CHECK(csb::set_address(ArrayView<uint32_t>(s1), tex::SamplerWord1::texaddr_plane2_hi, plane) && s1[0] == (plane >> 16));
  CHECK(tex::SamplerWord0::addrmode_u.low == 41 && tex::SamplerWord0::minfilter.low == 38 && tex::SamplerWord0::magfilter.low == 36 &&
        tex::SamplerWord0::dadjust.width == 13);
  // CR: ISP_ZLSCTL (zloaden 15, zstoreen 19, the formats 24:23 / 26:25, mloaden / mstoreen only on non-XE cores), ISP_ZLOAD_BASE addr >> 4,
  // EVENT_PIXEL_PDS_INFO, PM_VHEAP_TABLE_SIZE still there.
  CHECK(cr::IspZlsctl::kDwords == 2 && cr::IspZlsctl::zloaden.low == 15 && cr::IspZlsctl::zstoreen.low == 19 && cr::IspZlsctl::zloadformat.low == 23 &&
        cr::IspZlsctl::zstoreformat.low == 25 && cr::IspZlsctl::mloaden.conditional && cr::IspZlsctl::zlsextent_y_s.low == 48);
  CHECK(cr::IspZloadBase::addr.low == 4 && cr::IspZloadBase::addr.shift == 4 && cr::IspZloadBase::addr.kind == csb::FieldKind::Address);
  CHECK(cr::kPmVheapTableSize == 0x180);
  // KMD_STREAM: EXTHDR_GEOM0 type 31:29 default 0, continuation 28, has_brn49927 0; the clear-register count 8.
  CHECK(kmd::ExthdrGeom0::type.low == 29 && kmd::ExthdrGeom0::type.has_default && kmd::ExthdrGeom0::continuation.low == 28 &&
        kmd::ExthdrFrag0::has_brn49927.low == 1 && kmd::ExthdrFrag0::has_brn47217.low == 0 && kmd::kUscClearRegisterCount == 8);
  CHECK(kmd::PixelPhantom::phantom_1.low == 4 && static_cast<uint32_t>(kmd::PixelPhantomState::kEnabled) == 0xF);
}

int main() {
  test_pack();
  test_other_sections();
  test_vdm_blocks();
  test_index_list();
  test_cdm_and_structure();
  test_writer();
  if (g_failed) {
    printf("PvrRogueControlStreamTest: %d failed\n", g_failed);
    return 1;
  }
  printf("PvrRogueControlStreamTest: all passed\n");
  return 0;
}
