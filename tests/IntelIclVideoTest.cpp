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

// The Gen11 video engines (docs/Hardware/Intel/Gen11IceLake.md 13 and Gen11IceLake.Video.md), against values worked out by hand from the
// document:
//  - the engine list with the SFC rule and VEBOX slices per platform and fusing, the SFC lock status registers;
//  - the relative-MMIO convention: address conversion, the CS MMIO bits of LRI/SRM/LRM/LRR, LRIs split by relativity and length;
//  - the status register table, the sets per operation, the image status and HuC decoders;
//  - the frame epilog, word by word, and its refusals;
//  - the command order checker on good and bad batches of every sequence, with truncation and bit flips;
//  - the HCP scratch sizes (5.1, 5.2) for several formats, the row-store table (5.3) and the scalable-decode rules (6).
#include <stdio.h>
#include <vector>
#include "FakeIntelIclGt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen11IceLake/IntelIclCommands.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen11IceLake/IntelIclVideo.hpp"

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

using namespace hardware;
using namespace hardware::intel_icl;
using intel_mem::IntelMemCommandWriter;
using intel_mem::MemStatus;
using intel_mem::RegisterWrite;

namespace {

IclTopology topology(IclPlatform platform, uint32_t vebox_vdbox_disable, uint32_t subslice_disable) {
  IclFuses f;
  f.vebox_vdbox_disable = vebox_vdbox_disable;
  f.subslice_disable = subslice_disable;
  IclTopology t;
  const MemStatus st = decode_topology(platform, f, &t);
  if (st != MemStatus::Ok) printf("topology: %s\n", intel_mem::mem_status_name(st));
  return t;
}

IclDevice make(uint16_t id) {
  IclDevice d;
  (void)identify(0x8086, id, 7, &d);
  return d;
}

// A codec command of `dwords` dwords (header with its length field, zero body).
void codec(std::vector<uint32_t>& b, uint32_t header, uint32_t dwords) {
  b.push_back(header | (dwords - 2));
  for (uint32_t i = 1; i < dwords; ++i) b.push_back(0);
}
void vd_flush(std::vector<uint32_t>& b) {
  b.push_back(0x77800000);
  b.push_back(0x00010001);
}
void flush_dw(std::vector<uint32_t>& b, bool invalidate = true) {
  b.push_back(0x13000002 | (invalidate ? 0x80u : 0u));
  b.push_back(0);
  b.push_back(0);
  b.push_back(0);
}
void bb_end(std::vector<uint32_t>& b) { b.push_back(0x05000000); }
void sdi(std::vector<uint32_t>& b) {
  b.push_back(0x10400002);
  b.push_back(0x1000);
  b.push_back(0);
  b.push_back(1);
}

namespace v = video;

std::vector<uint32_t> hevc_picture() {
  std::vector<uint32_t> b;
  sdi(b);
  b.push_back(0x68000100);   // MFX_WAIT with sync
  codec(b, v::hcp_pipe_mode_select::kHeader, 6);
  b.push_back(0x68000100);
  codec(b, v::hcp_surface_state::kHeader, 4);
  codec(b, v::hcp_pipe_buf_addr_state::kHeader, 121);
  codec(b, v::hcp_ind_obj_base_addr_state::kHeader, 29);
  codec(b, v::hcp_qm_state::kHeader, 18);
  codec(b, v::hcp_pic_state::kHeader, 38);
  return b;
}
void hevc_slice(std::vector<uint32_t>& b, uint32_t refs, uint32_t weights) {
  codec(b, v::hcp_slice_state::kHeader, 11);
  for (uint32_t i = 0; i < refs; ++i) codec(b, v::hcp_ref_idx_state::kHeader, 18);
  for (uint32_t i = 0; i < weights; ++i) codec(b, v::hcp_weightoffset_state::kHeader, 42);
  codec(b, v::hcp_bsd_object::kHeader, 3);
}
std::vector<uint32_t> hevc_frame() {
  std::vector<uint32_t> b = hevc_picture();
  hevc_slice(b, 1, 0);
  hevc_slice(b, 2, 2);
  vd_flush(b);
  flush_dw(b);
  sdi(b);
  bb_end(b);
  return b;
}

std::vector<uint32_t> mfx_picture(bool avc = true) {
  std::vector<uint32_t> b;
  codec(b, v::mfx_pipe_mode_select::kHeader, 5);
  codec(b, v::mfx_surface_state::kHeader, 6);
  codec(b, v::mfx_pipe_buf_addr_state::kHeader, 65);
  codec(b, v::mfx_ind_obj_base_addr_state::kHeader, 26);
  if (avc) {
    codec(b, v::mfx_bsp_buf_base_addr_state::kHeader, 10);
    codec(b, v::mfd_avc_dpb_state::kHeader, 27);
    codec(b, v::mfx_avc_img_state::kHeader, 21);
    for (int i = 0; i < 4; ++i) codec(b, v::mfx_qm_state::kHeader, 18);
    codec(b, v::mfx_avc_directmode_state::kHeader, 71);
  }
  return b;
}

}  // namespace

static void test_engines() {
  // Ice Lake GT2, everything present, eight subslices: two VDBOXes, SFC on VCS0 and the VEBOX, two VEBOX slices.
  IclTopology t = topology(IclPlatform::IceLake, 0, 0);
  IclVideoEngines e = video_engines(IclPlatform::IceLake, t);
  CHECK(e.vdbox_count == 2 && e.vdbox[0] == IclEngine::Vcs0 && e.vdbox[1] == IclEngine::Vcs2);
  CHECK(e.sfc_engines == (engine_bit(IclEngine::Vcs0) | engine_bit(IclEngine::Vecs0)));
  CHECK(e.vebox && e.vebox_slices == 2 && e.scalable_decode && e.hevc_vdbox[0] && e.hevc_vdbox[1]);
  CHECK(check_sfc_user(t, IclEngine::Vcs0) == MemStatus::Ok);
  CHECK(check_sfc_user(t, IclEngine::Vcs2) == MemStatus::Unsupported);
  CHECK(check_sfc_user(t, IclEngine::Vecs0) == MemStatus::Ok);
  CHECK(check_sfc_user(t, IclEngine::Rcs0) == MemStatus::Unsupported);
  CHECK(check_sfc_user(t, IclEngine::Bcs0) == MemStatus::Unsupported);
  // Three subslices: one VEBOX slice.
  t = topology(IclPlatform::IceLake, 0, 0xF8);
  CHECK(video_engines(IclPlatform::IceLake, t).vebox_slices == 1);
  t = topology(IclPlatform::IceLake, 0, 0xF0);
  CHECK(video_engines(IclPlatform::IceLake, t).vebox_slices == 2);
  // VCS0 fused off: VCS2 is the first VDBOX and gets the SFC; no scalable decode.
  t = topology(IclPlatform::IceLake, 0x1, 0);
  e = video_engines(IclPlatform::IceLake, t);
  CHECK(e.vdbox_count == 1 && e.vdbox[0] == IclEngine::Vcs2 && !e.scalable_decode);
  CHECK(e.sfc_engines == (engine_bit(IclEngine::Vcs2) | engine_bit(IclEngine::Vecs0)));
  CHECK(check_sfc_user(t, IclEngine::Vcs0) == MemStatus::Unsupported && check_sfc_user(t, IclEngine::Vcs2) == MemStatus::Ok);
  // VEBOX fused off: no SFC user but the VDBOX.
  t = topology(IclPlatform::IceLake, 0x10000, 0);
  e = video_engines(IclPlatform::IceLake, t);
  CHECK(!e.vebox && e.vebox_slices == 0 && e.sfc_engines == engine_bit(IclEngine::Vcs0));
  // Elkhart Lake: one VDBOX, one VEBOX slice whatever the subslices.
  t = topology(IclPlatform::ElkhartLake, 0, 0xF0);
  e = video_engines(IclPlatform::ElkhartLake, t);
  CHECK(e.vdbox_count == 1 && e.vdbox[0] == IclEngine::Vcs0 && e.vebox_slices == 1 && !e.scalable_decode);
}

static void test_sfc_owner() {
  const IclDevice d = make(0x8A52);
  drivertest::FakeIntelIclGt gt(d.mem);
  const IclTopology t = topology(IclPlatform::IceLake, 0, 0);
  auto& r = gt.regs();
  bool in_use = true;
  IclEngine owner = IclEngine::Rcs0;
  CHECK(read_sfc_owner(gt.rig.uncore, t, &in_use, &owner) == MemStatus::Ok && !in_use);
  // VCS0 + 0x890 bit 0 (bit 1, the acknowledge, alone does not claim it).
  r.poke(0x1C0890, 0x2);
  CHECK(read_sfc_owner(gt.rig.uncore, t, &in_use, &owner) == MemStatus::Ok && !in_use);
  r.poke(0x1C0890, 0x3);
  CHECK(read_sfc_owner(gt.rig.uncore, t, &in_use, &owner) == MemStatus::Ok && in_use && owner == IclEngine::Vcs0);
  // VCS2 has no SFC access: its register is not read as a claim.
  r.poke(0x1C0890, 0);
  r.poke(0x1D0890, 1);
  CHECK(read_sfc_owner(gt.rig.uncore, t, &in_use, &owner) == MemStatus::Ok && !in_use);
  CHECK(r.read_count(0x1D0890) == 0);
  // VECS0 + 0x2014 bit 0.
  r.poke(0x1CA014, 1);
  CHECK(read_sfc_owner(gt.rig.uncore, t, &in_use, &owner) == MemStatus::Ok && in_use && owner == IclEngine::Vecs0);
  // Both: the status is contradictory.
  r.poke(0x1C0890, 1);
  CHECK(read_sfc_owner(gt.rig.uncore, t, &in_use, &owner) == MemStatus::Invalid);
  r.poke(0x1C0890, 0xFFFFFFFF);
  CHECK(read_sfc_owner(gt.rig.uncore, t, &in_use, &owner) == MemStatus::Dead);
}

static void test_relative_mmio() {
  CHECK(video_mmio(0x1C2000).relative && video_mmio(0x1C2000).offset == 0x2000);
  CHECK(video_mmio(0x1C0000).relative && video_mmio(0x1C0000).offset == 0);
  CHECK(video_mmio(0x1FFFFC).relative && video_mmio(0x1FFFFC).offset == 0x3FFC);
  CHECK(!video_mmio(0x1BFFFC).relative && video_mmio(0x1BFFFC).offset == 0x1BFFFC);
  CHECK(!video_mmio(0x200000).relative && video_mmio(0x200000).offset == 0x200000);
  CHECK(!video_mmio(0x2358).relative);
  uint32_t a = 0;
  CHECK(video_absolute(IclEngine::Vcs2, 0x1C2000, &a) == MemStatus::Ok && a == 0x1D2000);
  CHECK(video_absolute(IclEngine::Vcs0, 0x1C28A0, &a) == MemStatus::Ok && a == 0x1C28A0);
  CHECK(video_absolute(IclEngine::Vecs0, 0x1C0600, &a) == MemStatus::Ok && a == 0x1C8600);
  CHECK(video_absolute(IclEngine::Rcs0, 0x1C2000, &a) == MemStatus::BadArgument);
  CHECK(video_absolute(IclEngine::Vcs2, 0x2000, &a) == MemStatus::BadArgument);

  IntelIclVideoMmio m;
  uint32_t space[600] = {};
  {
    IntelMemCommandWriter w{ArrayView<uint32_t>(space)};
    const RegisterWrite writes[] = {{0x1C0178, 1}, {0x1C017C, 2}, {0x2358, 3}, {0x1C0600, 4}};
    CHECK(m.load_register_imm(w, ArrayView<const RegisterWrite>(writes)) == MemStatus::Ok);
    // Three commands: relative (2 writes), absolute (1), relative (1).
    CHECK(w.count() == 5 + 3 + 3);
    CHECK(space[0] == (0x11000000u | (1u << 19) | 3u) && space[1] == 0x178 && space[2] == 1 && space[3] == 0x17C && space[4] == 2);
    CHECK(space[5] == (0x11000000u | 1u) && space[6] == 0x2358 && space[7] == 3);
    CHECK(space[8] == (0x11000000u | (1u << 19) | 1u) && space[9] == 0x600 && space[10] == 4);
  }
  {
    // 130 relative registers: 126 then 4.
    std::vector<RegisterWrite> many;
    for (uint32_t i = 0; i < 130; ++i) many.push_back({0x1C0600u + 4u * (i % 32u), i});
    IntelMemCommandWriter w{ArrayView<uint32_t>(space)};
    CHECK(m.load_register_imm(w, ArrayView<const RegisterWrite>(many.data(), many.size())) == MemStatus::Ok);
    CHECK(w.count() == 1 + 252 + 1 + 8);
    CHECK(space[0] == (0x11000000u | (1u << 19) | 251u) && space[253] == (0x11000000u | (1u << 19) | 7u));
    // One dword short: nothing is written.
    uint32_t small[261] = {};
    IntelMemCommandWriter s{ArrayView<uint32_t>(small)};
    CHECK(m.load_register_imm(s, ArrayView<const RegisterWrite>(many.data(), many.size())) == MemStatus::NoSpace && small[0] == 0);
    const RegisterWrite odd[] = {{0x1C0602, 0}};
    IntelMemCommandWriter o{ArrayView<uint32_t>(space)};
    CHECK(m.load_register_imm(o, ArrayView<const RegisterWrite>(odd)) == MemStatus::BadArgument && o.count() == 0);
  }
  {
    IntelMemCommandWriter w{ArrayView<uint32_t>(space)};
    CHECK(m.store_register_mem(w, 0x1C2800, 0x12345678) == MemStatus::Ok);
    CHECK(space[0] == (0x10000000u | (0x24u << 23) | (1u << 22) | (1u << 19) | 2u) && space[1] == 0x2800 && space[2] == 0x12345678 && space[3] == 0);
    CHECK(m.load_register_mem(w, 0x2358, 0x1000, false) == MemStatus::Ok);
    CHECK(space[4] == ((0x29u << 23) | 2u) && space[5] == 0x2358);
    // LRR: bit 18 for the source, bit 19 for the destination.
    CHECK(m.load_register_reg(w, 0x1C0600, 0x2358) == MemStatus::Ok);
    CHECK((space[8] & (1u << 18)) != 0 && (space[8] & (1u << 19)) == 0 && space[9] == 0x600 && space[10] == 0x2358);
    CHECK(m.load_register_reg(w, 0x2358, 0x1C0608) == MemStatus::Ok);
    CHECK((space[11] & (1u << 18)) == 0 && (space[11] & (1u << 19)) != 0 && space[12] == 0x2358 && space[13] == 0x608);
  }
}

static void test_status_registers() {
  CHECK(video_status_register(VideoStatus::CsEngineId) == 0x1C008C);
  CHECK(video_status_register(VideoStatus::MfxErrorFlags) == 0x1C0800);
  CHECK(video_status_register(VideoStatus::MfxMbCount) == 0x1C0868);
  CHECK(video_status_register(VideoStatus::MfcImageStatusControl) == 0x1C08B8);
  CHECK(video_status_register(VideoStatus::MfcAvcSlices) == 0x1C0954);
  CHECK(video_status_register(VideoStatus::Vp8Brc0) == 0x1C0900 && video_status_register(VideoStatus::Vp8Brc10) == 0x1C0928);
  CHECK(video_status_register(VideoStatus::HucStatus) == 0x1C2000 && video_status_register(VideoStatus::HucKernelHeader) == 0x1C2014);
  CHECK(video_status_register(VideoStatus::HucStatus2) == 0x1C23B0);
  CHECK(video_status_register(VideoStatus::HcpFrontEndStreamOutSize) == 0x1C2828);
  CHECK(video_status_register(VideoStatus::HcpImageStatusControl) == 0x1C28BC);
  CHECK(video_status_register(VideoStatus::VdencModeTimer) == 0x1C28DC);
  CHECK(video_status_register(VideoStatus::HcpVp9ImageStatusControl) == 0x1C28F4);
  CHECK(video_status_register(VideoStatus::Count) == 0);
  // Every register lies in the VCS0 range (so it converts to a relative offset).
  for (uint32_t i = 0; i < kVideoStatusCount; ++i) CHECK(video_mmio(video_status_register(static_cast<VideoStatus>(i))).relative);
  CHECK(status_set(VideoOperation::Huc).size() == 2 && status_set(VideoOperation::Huc)[0] == VideoStatus::HucStatus);
  CHECK(status_set(VideoOperation::MfxDecode).size() == 3 && status_set(VideoOperation::MfxDecode)[0] == VideoStatus::MfxErrorFlags);
  CHECK(status_set(VideoOperation::Vp8Encode).size() == 16 && status_set(VideoOperation::Vp8Encode)[15] == VideoStatus::Vp8Brc10);
  CHECK(status_set(VideoOperation::ScalableFrontEnd).size() == 3 &&
        status_set(VideoOperation::ScalableFrontEnd)[2] == VideoStatus::HcpFrontEndStreamOutSize);

  // Image status control: bits 0-3, passes 11:8, bit 12, polarity 14:13, bit 15, QP delta 23:16 (bit 23 its top bit), 31:24.
  MfxImageStatus m = decode_mfx_image_status(0xFE80F30Fu);
  CHECK(m.max_mb_size_exceeded && m.frame_bit_count_exceeded && m.panic && m.missing_huffman_code && m.passes == 3 && m.slice_overflow &&
        m.passes_polarity_change == 3 && m.slice_qp_polarity_change && m.suggested_slice_qp_delta == -128 && m.cumulative_slice_delta_qp == -2);
  m = decode_mfx_image_status(0x03050200u);
  CHECK(!m.panic && m.passes == 2 && m.suggested_slice_qp_delta == 5 && m.cumulative_slice_delta_qp == 3 && !m.slice_overflow);
  HcpImageStatus h = decode_hcp_image_status(0xFF7F0506u);
  CHECK(!h.lcu_max_size_violated && h.frame_bit_count_overrun && h.frame_bit_count_underrun && h.passes == 5 &&
        h.cumulative_loop_filter_delta == 0x7F && h.cumulative_frame_delta_qp == -1);
  HucStatus s = decode_huc_status(0x8000u);
  CHECK(s.kernel_ok && !s.avc_brc_error && !s.hevc_vp9_brc_error && !s.reencode);
  s = decode_huc_status(0xE0000000u);
  CHECK(!s.kernel_ok && s.avc_brc_error && s.hevc_vp9_brc_error && s.reencode);
  HucStatus2 s2 = decode_huc_status2(0x40u);
  CHECK(s2.image_loaded && s2.errors == 0);
  s2 = decode_huc_status2(0x10003u);
  CHECK(!s2.image_loaded && s2.errors == 0x2);
  CHECK(mfx_decode_clean(0, 8160, 8160) && !mfx_decode_clean(1, 8160, 8160) && !mfx_decode_clean(0, 8000, 8160));
}

static void test_epilog() {
  IntelIclVideoFrame f;
  VideoFrameStatus st;
  st.tag_address = 0x10000;
  st.started_tag = 7;
  st.done_tag = 8;
  st.registers = 0x20000;
  uint32_t space[64] = {};
  IntelMemCommandWriter w{ArrayView<uint32_t>(space)};
  CHECK(f.prolog(w, st) == MemStatus::Ok);
  CHECK(space[0] == (0x10000002u | (1u << 22)) && space[1] == 0x10000 && space[2] == 0 && space[3] == 7);
  CHECK(f.mfx_wait(w) == MemStatus::Ok && space[4] == 0x68000100u);
  CHECK(f.mfx_wait(w, false) == MemStatus::Ok && space[5] == 0x68000000u);
  const uint64_t start = w.count();
  CHECK(f.epilog(w, VideoOperation::HevcDecode, kVdFlushHcpFrame, st) == MemStatus::Ok);
  CHECK(w.count() - start == IntelIclVideoFrame::epilog_dwords(VideoOperation::HevcDecode, kVdFlushHcpFrame, true));
  const uint32_t* e = space + start;
  CHECK(e[0] == 0x77800000u && e[1] == 0x00010001u);                // VD_PIPELINE_FLUSH, HEVC done + flush
  CHECK(e[2] == (0x13000002u | 0x80u) && e[3] == 0 && e[4] == 0);   // MI_FLUSH_DW with the video pipeline cache invalidate
  // MI_STORE_REGISTER_MEM of HCP decode status then CABAC status, relative, to consecutive dwords.
  CHECK(e[6] == (0x12000002u | (1u << 22) | (1u << 19)) && e[7] == 0x2800 && e[8] == 0x20000);
  CHECK(e[10] == e[6] && e[11] == 0x2804 && e[12] == 0x20004);
  CHECK(e[14] == (0x10000002u | (1u << 22)) && e[15] == 0x10000 && e[17] == 8);
  CHECK(e[18] == 0x05000000u);
  // The order checker accepts the HEVC frame built with the same prolog and epilog.
  // An MFX frame: no VD_PIPELINE_FLUSH.
  CHECK(IntelIclVideoFrame::epilog_dwords(VideoOperation::MfxDecode, 0, false) == 4 + 12 + 4);
  // Refusals: undefined VD flush bits, an unaligned status record, no room (nothing written).
  uint32_t small[10] = {};
  IntelMemCommandWriter s{ArrayView<uint32_t>(small)};
  CHECK(f.epilog(s, VideoOperation::HevcDecode, 1u << 2, st) == MemStatus::BadArgument && s.count() == 0);
  VideoFrameStatus bad = st;
  bad.registers = 0x20002;
  CHECK(f.epilog(s, VideoOperation::HevcDecode, kVdFlushHcpFrame, bad) == MemStatus::BadArgument && s.count() == 0);
  CHECK(f.epilog(s, VideoOperation::HevcDecode, kVdFlushHcpFrame, st) == MemStatus::NoSpace && s.count() == 0 && small[0] == 0);
  uint32_t two[2] = {};
  IntelMemCommandWriter t{ArrayView<uint32_t>(two)};
  CHECK(f.vd_pipeline_flush(t, 0) == MemStatus::BadArgument);
  CHECK(f.vd_pipeline_flush(t, kVdFlushMfxDone | kVdFlushMfxFlush) == MemStatus::Ok && two[1] == 0x00080008u);
}

static void test_order_hevc() {
  std::vector<uint32_t> b = hevc_frame();
  VideoOrderResult r = check_video_order(VideoSequence::HevcDecode, ArrayView<const uint32_t>(b.data(), b.size()));
  CHECK(r.status == MemStatus::Ok && r.slices == 2 && r.flushed);
  // The same through the unit's own epilog.
  {
    std::vector<uint32_t> p = hevc_picture();
    hevc_slice(p, 0, 0);
    uint32_t tail[64] = {};
    IntelMemCommandWriter w{ArrayView<uint32_t>(tail)};
    VideoFrameStatus st;
    st.tag_address = 0x1000;
    st.registers = 0x2000;
    IntelIclVideoFrame f;
    CHECK(f.epilog(w, VideoOperation::HevcDecode, kVdFlushHcpFrame, st) == MemStatus::Ok);
    for (uint64_t i = 0; i < w.count(); ++i) p.push_back(tail[i]);
    r = check_video_order(VideoSequence::HevcDecode, ArrayView<const uint32_t>(p.data(), p.size()));
    CHECK(r.status == MemStatus::Ok && r.slices == 1 && r.flushed);
  }
  // Picture state missing: the first slice command is out of place.
  {
    std::vector<uint32_t> p;
    codec(p, v::hcp_pipe_mode_select::kHeader, 6);
    codec(p, v::hcp_surface_state::kHeader, 4);
    codec(p, v::hcp_pipe_buf_addr_state::kHeader, 121);
    codec(p, v::hcp_ind_obj_base_addr_state::kHeader, 29);
    const uint32_t at = static_cast<uint32_t>(p.size());
    hevc_slice(p, 0, 0);
    vd_flush(p);
    flush_dw(p);
    r = check_video_order(VideoSequence::HevcDecode, ArrayView<const uint32_t>(p.data(), p.size()));
    CHECK(r.status == MemStatus::BadArgument && r.dword == at);
  }
  // Surface state before the pipe mode select.
  {
    std::vector<uint32_t> p;
    codec(p, v::hcp_surface_state::kHeader, 4);
    r = check_video_order(VideoSequence::HevcDecode, ArrayView<const uint32_t>(p.data(), p.size()));
    CHECK(r.status == MemStatus::BadArgument && r.dword == 0);
  }
  // Three reference lists in one slice.
  {
    std::vector<uint32_t> p = hevc_picture();
    hevc_slice(p, 3, 0);
    vd_flush(p);
    flush_dw(p);
    CHECK(check_video_order(VideoSequence::HevcDecode, ArrayView<const uint32_t>(p.data(), p.size())).status == MemStatus::BadArgument);
  }
  // No VD_PIPELINE_FLUSH before the MI_FLUSH_DW.
  {
    std::vector<uint32_t> p = hevc_picture();
    hevc_slice(p, 0, 0);
    const uint32_t at = static_cast<uint32_t>(p.size());
    flush_dw(p);
    r = check_video_order(VideoSequence::HevcDecode, ArrayView<const uint32_t>(p.data(), p.size()));
    CHECK(r.status == MemStatus::BadArgument && r.dword == at);
  }
  // A slice cut short (BSD missing) before the flush.
  {
    std::vector<uint32_t> p = hevc_picture();
    codec(p, v::hcp_slice_state::kHeader, 11);
    const uint32_t at = static_cast<uint32_t>(p.size());
    vd_flush(p);
    flush_dw(p);
    r = check_video_order(VideoSequence::HevcDecode, ArrayView<const uint32_t>(p.data(), p.size()));
    CHECK(r.status == MemStatus::BadArgument && r.dword == at);
  }
  // A codec command after the flush.
  {
    std::vector<uint32_t> p = hevc_picture();
    hevc_slice(p, 0, 0);
    vd_flush(p);
    flush_dw(p);
    const uint32_t at = static_cast<uint32_t>(p.size());
    hevc_slice(p, 0, 0);
    r = check_video_order(VideoSequence::HevcDecode, ArrayView<const uint32_t>(p.data(), p.size()));
    CHECK(r.status == MemStatus::BadArgument && r.dword == at);
  }
  // No flush at all, and a flush without the invalidate bit.
  {
    std::vector<uint32_t> p = hevc_picture();
    hevc_slice(p, 0, 0);
    vd_flush(p);
    flush_dw(p, false);
    CHECK(check_video_order(VideoSequence::HevcDecode, ArrayView<const uint32_t>(p.data(), p.size())).status == MemStatus::BadArgument);
  }
  // Slice commands in a second-level batch (after the HuC conversion).
  {
    std::vector<uint32_t> p = hevc_picture();
    p.push_back(0x18800101);   // MI_BATCH_BUFFER_START, second level
    p.push_back(0x4000);
    p.push_back(0);
    vd_flush(p);
    flush_dw(p);
    r = check_video_order(VideoSequence::HevcDecode, ArrayView<const uint32_t>(p.data(), p.size()));
    CHECK(r.status == MemStatus::Ok && r.slices == 0);
  }
  // Scalable back end: HCP_TILE_CODING after the picture state.
  {
    std::vector<uint32_t> p = hevc_picture();
    codec(p, v::hcp_tile_state::kHeader, 17);
    codec(p, v::hcp_tile_coding::kHeader, 14);
    hevc_slice(p, 0, 0);
    vd_flush(p);
    flush_dw(p);
    CHECK(check_video_order(VideoSequence::HevcDecode, ArrayView<const uint32_t>(p.data(), p.size())).status == MemStatus::Ok);
  }
  // A blitter command, and a command that runs past the batch.
  {
    std::vector<uint32_t> p = hevc_picture();
    p.push_back(0x54C00005);
    CHECK(check_video_order(VideoSequence::HevcDecode, ArrayView<const uint32_t>(p.data(), p.size())).status == MemStatus::Invalid);
    std::vector<uint32_t> q = hevc_picture();
    q.push_back(v::hcp_slice_state::kHeader | 9u);
    q.push_back(0);
    r = check_video_order(VideoSequence::HevcDecode, ArrayView<const uint32_t>(q.data(), q.size()));
    CHECK(r.status == MemStatus::Invalid && r.dword == q.size() - 2);
  }
}

static void test_order_others() {
  // VP9: one BSD object per frame.
  std::vector<uint32_t> b;
  codec(b, v::hcp_pipe_mode_select::kHeader, 6);
  for (int i = 0; i < 4; ++i) codec(b, v::hcp_surface_state::kHeader, 4);
  codec(b, v::hcp_pipe_buf_addr_state::kHeader, 121);
  codec(b, v::hcp_ind_obj_base_addr_state::kHeader, 29);
  codec(b, v::hcp_vp9_segment_state::kHeader, 8);
  codec(b, v::hcp_vp9_pic_state::kHeader, 42);
  codec(b, v::hcp_bsd_object::kHeader, 3);
  std::vector<uint32_t> two = b;
  vd_flush(b);
  flush_dw(b);
  VideoOrderResult r = check_video_order(VideoSequence::Vp9Decode, ArrayView<const uint32_t>(b.data(), b.size()));
  CHECK(r.status == MemStatus::Ok && r.slices == 1);
  codec(two, v::hcp_bsd_object::kHeader, 3);
  vd_flush(two);
  flush_dw(two);
  CHECK(check_video_order(VideoSequence::Vp9Decode, ArrayView<const uint32_t>(two.data(), two.size())).status == MemStatus::BadArgument);
  // VP9 without a segment state.
  {
    std::vector<uint32_t> p;
    codec(p, v::hcp_pipe_mode_select::kHeader, 6);
    codec(p, v::hcp_surface_state::kHeader, 4);
    codec(p, v::hcp_pipe_buf_addr_state::kHeader, 121);
    codec(p, v::hcp_ind_obj_base_addr_state::kHeader, 29);
    codec(p, v::hcp_vp9_pic_state::kHeader, 42);
    CHECK(check_video_order(VideoSequence::Vp9Decode, ArrayView<const uint32_t>(p.data(), p.size())).status == MemStatus::BadArgument);
  }

  // AVC long format: an I slice with the dummy reference, a P slice with weights, a B slice with explicit weights.
  b = mfx_picture();
  codec(b, v::mfx_avc_ref_idx_state::kHeader, 10);
  codec(b, v::mfx_avc_slice_state::kHeader, 10);
  codec(b, v::mfd_avc_bsd_object::kHeader, 7);
  codec(b, v::mfx_avc_ref_idx_state::kHeader, 10);
  codec(b, v::mfx_avc_weightoffset_state::kHeader, 98);
  codec(b, v::mfx_avc_slice_state::kHeader, 10);
  codec(b, v::mfd_avc_bsd_object::kHeader, 7);
  codec(b, v::mfx_avc_ref_idx_state::kHeader, 10);
  codec(b, v::mfx_avc_ref_idx_state::kHeader, 10);
  codec(b, v::mfx_avc_weightoffset_state::kHeader, 98);
  codec(b, v::mfx_avc_weightoffset_state::kHeader, 98);
  codec(b, v::mfx_avc_slice_state::kHeader, 10);
  codec(b, v::mfd_avc_bsd_object::kHeader, 7);
  flush_dw(b);
  r = check_video_order(VideoSequence::AvcDecodeLong, ArrayView<const uint32_t>(b.data(), b.size()));
  CHECK(r.status == MemStatus::Ok && r.slices == 3);
  // AVC: the direct mode state missing.
  {
    std::vector<uint32_t> p = mfx_picture();
    p.resize(p.size() - 71);
    codec(p, v::mfx_avc_slice_state::kHeader, 10);
    CHECK(check_video_order(VideoSequence::AvcDecodeLong, ArrayView<const uint32_t>(p.data(), p.size())).status == MemStatus::BadArgument);
  }
  // AVC short format: the slice address for every slice but the last.
  b = mfx_picture();
  codec(b, v::mfd_avc_sliceaddr::kHeader, 4);
  codec(b, v::mfd_avc_bsd_object::kHeader, 7);
  codec(b, v::mfd_avc_bsd_object::kHeader, 7);
  std::vector<uint32_t> last = b;
  flush_dw(b);
  r = check_video_order(VideoSequence::AvcDecodeShort, ArrayView<const uint32_t>(b.data(), b.size()));
  CHECK(r.status == MemStatus::Ok && r.slices == 2);
  codec(last, v::mfd_avc_sliceaddr::kHeader, 4);
  codec(last, v::mfd_avc_bsd_object::kHeader, 7);
  flush_dw(last);
  CHECK(check_video_order(VideoSequence::AvcDecodeShort, ArrayView<const uint32_t>(last.data(), last.size())).status == MemStatus::BadArgument);
  // An MFX frame may end with a VD_PIPELINE_FLUSH (MFX done) before its MI_FLUSH_DW.
  {
    std::vector<uint32_t> p = mfx_picture();
    codec(p, v::mfd_avc_bsd_object::kHeader, 7);
    p.push_back(0x77800000);
    p.push_back(0x00080008);
    flush_dw(p);
    CHECK(check_video_order(VideoSequence::AvcDecodeShort, ArrayView<const uint32_t>(p.data(), p.size())).status == MemStatus::Ok);
  }

  // MPEG-2.
  b = mfx_picture(false);
  codec(b, v::mfx_bsp_buf_base_addr_state::kHeader, 10);
  codec(b, v::mfx_mpeg2_pic_state::kHeader, 2);
  codec(b, v::mfx_qm_state::kHeader, 18);
  codec(b, v::mfx_qm_state::kHeader, 18);
  for (int i = 0; i < 5; ++i) codec(b, v::mfd_mpeg2_bsd_object::kHeader, 5);
  flush_dw(b);
  r = check_video_order(VideoSequence::Mpeg2Decode, ArrayView<const uint32_t>(b.data(), b.size()));
  CHECK(r.status == MemStatus::Ok && r.slices == 5);

  // JPEG: three quantiser tables, two Huffman pairs, two scans.
  b = mfx_picture(false);
  codec(b, v::mfx_jpeg_pic_state::kHeader, 3);
  for (int i = 0; i < 3; ++i) codec(b, v::mfx_qm_state::kHeader, 18);
  for (int i = 0; i < 2; ++i) codec(b, v::mfx_jpeg_huff_table_state::kHeader, 831);
  codec(b, v::mfd_jpeg_bsd_object::kHeader, 6);
  codec(b, v::mfd_jpeg_bsd_object::kHeader, 6);
  flush_dw(b);
  r = check_video_order(VideoSequence::JpegDecode, ArrayView<const uint32_t>(b.data(), b.size()));
  CHECK(r.status == MemStatus::Ok && r.slices == 2);

  // VC-1 with the short picture state (the alternative of the long one).
  b = mfx_picture(false);
  codec(b, v::mfx_bsp_buf_base_addr_state::kHeader, 10);
  codec(b, v::mfx_vc1_pred_pipe_state::kHeader, 6);
  codec(b, v::mfd_vc1_short_pic_state::kHeader, 5);
  codec(b, v::mfx_vc1_directmode_state::kHeader, 7);
  codec(b, v::mfd_vc1_bsd_object::kHeader, 5);
  flush_dw(b);
  CHECK(check_video_order(VideoSequence::Vc1Decode, ArrayView<const uint32_t>(b.data(), b.size())).status == MemStatus::Ok);
  // VC-1 with both picture states.
  {
    std::vector<uint32_t> p = mfx_picture(false);
    codec(p, v::mfx_bsp_buf_base_addr_state::kHeader, 10);
    codec(p, v::mfx_vc1_pred_pipe_state::kHeader, 6);
    codec(p, v::mfd_vc1_long_pic_state::kHeader, 6);
    codec(p, v::mfd_vc1_short_pic_state::kHeader, 5);
    CHECK(check_video_order(VideoSequence::Vc1Decode, ArrayView<const uint32_t>(p.data(), p.size())).status == MemStatus::BadArgument);
  }

  // VP8 (the VP8 BSP buffer command in place of the generic one), one BSD per frame.
  b = mfx_picture(false);
  codec(b, v::mfx_vp8_bsp_buf_base_addr_state::kHeader, 2);
  codec(b, v::mfx_vp8_pic_state::kHeader, 2);
  codec(b, v::mfd_vp8_bsd_object::kHeader, 22);
  flush_dw(b);
  CHECK(check_video_order(VideoSequence::Vp8Decode, ArrayView<const uint32_t>(b.data(), b.size())).status == MemStatus::Ok);

  // HuC short-to-long: descriptor 1, DMEM at 0x2000.
  auto huc = [](uint32_t descriptor, uint32_t dmem) {
    std::vector<uint32_t> p;
    codec(p, v::huc_imem_state::kHeader, 5);
    p.back() = descriptor;
    codec(p, v::huc_pipe_mode_select::kHeader, 3);
    codec(p, v::huc_ind_obj_base_addr_state::kHeader, 11);
    codec(p, v::huc_virtual_addr_state::kHeader, 49);
    codec(p, v::huc_dmem_state::kHeader, 6);
    p[p.size() - 2] = dmem;   // dword 4: the destination address (bits 16:6)
    codec(p, v::huc_stream_object::kHeader, 5);
    codec(p, v::huc_start::kHeader, 2);
    vd_flush(p);
    flush_dw(p);
    return p;
  };
  b = huc(1, 0x2000);
  CHECK(check_video_order(VideoSequence::HucShortToLong, ArrayView<const uint32_t>(b.data(), b.size())).status == MemStatus::Ok);
  b = huc(9, 0x2000);
  CHECK(check_video_order(VideoSequence::HucShortToLong, ArrayView<const uint32_t>(b.data(), b.size())).status == MemStatus::BadArgument);
  b = huc(1, 0x1000);
  CHECK(check_video_order(VideoSequence::HucShortToLong, ArrayView<const uint32_t>(b.data(), b.size())).status == MemStatus::BadArgument);
}

static void test_order_fuzz() {
  const std::vector<uint32_t> good = hevc_frame();
  // Every truncation: never Ok before the flush is reached, never a crash.
  uint32_t ok_prefixes = 0;
  for (uint64_t n = 0; n < good.size(); ++n) {
    const VideoOrderResult r = check_video_order(VideoSequence::HevcDecode, ArrayView<const uint32_t>(good.data(), n));
    ok_prefixes += r.status == MemStatus::Ok;
  }
  // Only prefixes that keep the final flush (the done tag and the end after it) may pass: the tag (4 dwords) and the end (1).
  CHECK(ok_prefixes <= 5);
  // Bit flips in every dword: whatever the verdict, the walk stays in the batch (ASan watches).
  uint32_t seed = 0x1234567u;
  for (uint32_t round = 0; round < 2000; ++round) {
    std::vector<uint32_t> b = good;
    seed = seed * 1664525u + 1013904223u;
    const uint32_t at = seed % b.size();
    seed = seed * 1664525u + 1013904223u;
    b[at] ^= 1u << (seed % 32u);
    const VideoOrderResult r = check_video_order(VideoSequence::HevcDecode, ArrayView<const uint32_t>(b.data(), b.size()));
    CHECK(r.dword <= b.size());
  }
}

static void test_scratch_sizes() {
  HevcScratchRequest q;
  q.width = 1920;
  q.height = 1080;
  q.max_frame_bytes = 1000000;
  HevcScratchSizes s;
  CHECK(hevc_scratch_sizes(q, &s) == MemStatus::Ok);
  // Wctb 120, Hctb 68, nbu 16, bd 1.
  CHECK(s.deblocking_line == 61440 && s.deblocking_tile_line == 61440);
  CHECK(s.deblocking_tile_column == 39168);
  CHECK(s.mv_up_right_column == 8704 && s.metadata_line == 15360 && s.metadata_tile_line == 15360 && s.metadata_tile_column == 8704);
  CHECK(s.intra_up_right_column == 8704 && s.intra_left_recon_column == 8704);
  CHECK(s.sao_line == 38400 && s.sao_tile_line == 38400 && s.sao_tile_column == 39168);
  CHECK(s.mv_temporal == 130560);
  CHECK(s.cabac_stream_out == 5097152);
  // 3840x2160 4:4:4 10-bit, LCU 32: Wctb 240, Hctb 135, nbu 8, bd 2.
  q.width = 3840;
  q.height = 2160;
  q.log2_lcu = 5;
  q.bit_depth = 10;
  q.chroma = VideoChroma::Yuv444;
  q.max_frame_bytes = 0;
  CHECK(hevc_scratch_sizes(q, &s) == MemStatus::Ok);
  CHECK(s.deblocking_line == 184320 && s.deblocking_tile_column == 120960);
  CHECK(s.mv_up_right_column == 8640 && s.metadata_line == 15360);
  CHECK(s.intra_up_right_column == 25920 && s.sao_line == 61440 && s.sao_tile_column == 60480);
  CHECK(s.mv_temporal == 522240 && s.cabac_stream_out == 0);
  // 4:2:2 8-bit, LCU 16, 64x64: Wctb = Hctb = 4, nbu 4. Line: (2*4*128 + 511)/512 = 2 -> 512; column f 1.5: (3*4*128 + 384 + 511)/512 = 4.
  q.width = 64;
  q.height = 64;
  q.log2_lcu = 4;
  q.bit_depth = 8;
  q.chroma = VideoChroma::Yuv422;
  q.max_frame_bytes = 100;
  CHECK(hevc_scratch_sizes(q, &s) == MemStatus::Ok);
  CHECK(s.deblocking_line == 512 && s.deblocking_tile_column == 1024);
  CHECK(s.intra_up_right_column == 256 && s.sao_line == 512 && s.sao_tile_column == 1280);
  // MV temporal: max(1 * 4, 2 * 2) = 4 -> 256. CABAC: 16 * 384 + 16 + 300 = 6460 -> 6464.
  CHECK(s.mv_temporal == 256 && s.cabac_stream_out == 6464);
  // An odd MV count rounds up to even: 64x16 -> max(1*1, 2*1) = 2; 128x16 -> max(2*1, 4*1) = 4; 192x48 -> max(3*3, 6*2) = 12;
  // 64x48 -> max(1*3, 2*2) = 4; 192x16 -> max(3*1, 6*1) = 6; 64 x 80 -> max(1*5, 2*3) = 6; 64 x 144 -> max(9, 2*5) = 10; 576x16 -> max(9, 18).
  q.width = 64;
  q.height = 272;   // max(1 * 17, 2 * 9 = 18) = 18
  q.chroma = VideoChroma::Yuv420;
  CHECK(hevc_scratch_sizes(q, &s) == MemStatus::Ok && s.mv_temporal == 18 * 64);
  q.width = 192;
  q.height = 16;    // max(3 * 1, 6 * 1) = 6
  CHECK(hevc_scratch_sizes(q, &s) == MemStatus::Ok && s.mv_temporal == 6 * 64);
  q.width = 64;
  q.height = 1;     // max(1 * 1, 2 * 1) = 2
  CHECK(hevc_scratch_sizes(q, &s) == MemStatus::Ok && s.mv_temporal == 2 * 64);
  q.width = 1;
  q.height = 1;     // max(1, 1) = 1 -> 2
  CHECK(hevc_scratch_sizes(q, &s) == MemStatus::Ok && s.mv_temporal == 2 * 64);
  // Refusals.
  HevcScratchRequest bad;
  bad.width = 0;
  bad.height = 16;
  CHECK(hevc_scratch_sizes(bad, &s) == MemStatus::BadArgument);
  bad.width = 16385;
  CHECK(hevc_scratch_sizes(bad, &s) == MemStatus::BadArgument);
  bad.width = 16;
  bad.log2_lcu = 3;
  CHECK(hevc_scratch_sizes(bad, &s) == MemStatus::BadArgument);
  bad.log2_lcu = 7;
  CHECK(hevc_scratch_sizes(bad, &s) == MemStatus::BadArgument);
  bad.log2_lcu = 6;
  bad.bit_depth = 13;
  CHECK(hevc_scratch_sizes(bad, &s) == MemStatus::BadArgument);
  bad.bit_depth = 8;
  bad.chroma = VideoChroma::Monochrome;
  CHECK(hevc_scratch_sizes(bad, &s) == MemStatus::Unsupported);
  bad.chroma = VideoChroma::Yuv420;
  bad.max_frame_bytes = (uint64_t{1} << 40) + 1;
  CHECK(hevc_scratch_sizes(bad, &s) == MemStatus::BadArgument);

  // VP9 1920x1080 4:2:0 8-bit: Wsb 30, Hsb 17.
  Vp9ScratchRequest p;
  p.width = 1920;
  p.height = 1080;
  p.max_frame_bytes = 1000;
  Vp9ScratchSizes v;
  CHECK(vp9_scratch_sizes(p, &v) == MemStatus::Ok);
  CHECK(v.deblocking_line == 34560 && v.deblocking_tile_line == 34560 && v.deblocking_tile_column == 18496);
  CHECK(v.intra_up_right_column == 2176 && v.intra_left_recon_column == 2176);
  CHECK(v.hvd_line == 1920 && v.hvd_tile_line == 1920 && v.metadata_line == 9600 && v.metadata_tile_column == 5440);
  CHECK(v.mv_temporal == 293760 && v.segment_id == 32640);
  // CABAC: (240 * 136) blocks * 256 + blocks + 3000, aligned.
  CHECK(v.cabac_stream_out == ((32640ull * 256 + 32640 + 3000 + 63) & ~63ull));
  p.bit_depth = 10;
  p.chroma = VideoChroma::Yuv444;
  CHECK(vp9_scratch_sizes(p, &v) == MemStatus::Ok);
  CHECK(v.deblocking_line == 103680 && v.deblocking_tile_column == 50 * 64 * 17 && v.intra_up_right_column == 6 * 64 * 17);
  CHECK(v.cabac_stream_out == ((32640ull * 384 + 32640 + 3000 + 63) & ~63ull));
  p.bit_depth = 10;
  p.chroma = VideoChroma::Yuv420;
  CHECK(vp9_scratch_sizes(p, &v) == MemStatus::Ok && v.deblocking_line == 36 * 64 * 30 && v.deblocking_tile_column == 34 * 64 * 17);
  p.bit_depth = 8;
  p.chroma = VideoChroma::Yuv444;
  CHECK(vp9_scratch_sizes(p, &v) == MemStatus::Ok && v.deblocking_line == 27 * 64 * 30 && v.intra_up_right_column == 3 * 64 * 17);
  p.chroma = VideoChroma::Yuv422;
  CHECK(vp9_scratch_sizes(p, &v) == MemStatus::Unsupported);
  p.chroma = VideoChroma::Monochrome;
  CHECK(vp9_scratch_sizes(p, &v) == MemStatus::Unsupported);
  p.chroma = VideoChroma::Yuv420;
  p.height = 0;
  CHECK(vp9_scratch_sizes(p, &v) == MemStatus::BadArgument);
}

static void test_row_store() {
  RowStorePlacement p = hevc_row_store(1920, 8, VideoChroma::Yuv420);
  CHECK(p.dat.sram && p.dat.address == 0 && p.df.sram && p.df.address == 120 && p.sao.sram && p.sao.address == 360 && !p.hvd.sram);
  p = hevc_row_store(1920, 8, VideoChroma::Yuv444);
  CHECK(!p.dat.sram && p.df.sram && p.df.address == 0 && p.sao.sram && p.sao.address == 360);
  p = hevc_row_store(1280, 10, VideoChroma::Yuv420);
  CHECK(p.dat.sram && p.dat.address == 0 && p.df.sram && p.df.address == 120 && !p.sao.sram);
  p = hevc_row_store(1920, 10, VideoChroma::Yuv444);
  CHECK(p.dat.sram && p.dat.address == 0 && !p.df.sram && p.sao.sram && p.sao.address == 120);
  p = hevc_row_store(3840, 8, VideoChroma::Yuv420);
  CHECK(!p.dat.sram && !p.df.sram && p.sao.sram && p.sao.address == 0);
  p = hevc_row_store(3841, 8, VideoChroma::Yuv420);
  CHECK(!p.dat.sram && !p.df.sram && !p.sao.sram);
  RowStoreSupport no_df;
  no_df.df = false;
  p = hevc_row_store(1920, 8, VideoChroma::Yuv420, no_df);
  CHECK(p.dat.sram && !p.df.sram && p.sao.sram);
  p = vp9_row_store(1920, 8, VideoChroma::Yuv420);
  CHECK(!p.dat.sram && p.df.sram && p.df.address == 30 && p.hvd.sram && p.hvd.address == 0);
  p = vp9_row_store(1920, 10, VideoChroma::Yuv420);
  CHECK(p.dat.sram && p.dat.address == 30 && !p.df.sram && p.hvd.sram);
  p = vp9_row_store(1920, 8, VideoChroma::Yuv444);
  CHECK(p.dat.sram && p.dat.address == 30 && !p.df.sram);
  p = vp9_row_store(2560, 8, VideoChroma::Yuv420);
  CHECK(p.dat.sram && p.dat.address == 60 && !p.df.sram && p.hvd.sram && p.hvd.address == 0);
  p = vp9_row_store(4096, 8, VideoChroma::Yuv420);
  CHECK(!p.dat.sram && !p.df.sram && !p.hvd.sram);
  RowStoreSupport no_hvd;
  no_hvd.hvd = false;
  CHECK(!vp9_row_store(1920, 8, VideoChroma::Yuv420, no_hvd).hvd.sram);
  RowStoreSlot s = vdenc_vp9_row_store(1920, 8, VideoChroma::Yuv420);
  CHECK(s.sram && s.address == 180);
  s = vdenc_vp9_row_store(1920, 10, VideoChroma::Yuv420);
  CHECK(s.sram && s.address == 570);
  s = vdenc_vp9_row_store(1920, 8, VideoChroma::Yuv444);
  CHECK(s.sram && s.address == 570);
  CHECK(!vdenc_vp9_row_store(1921, 8, VideoChroma::Yuv420).sram);
}

static void test_scalable() {
  CHECK(hcp_pipe_mode_bits(HcpPipeRole::Legacy) == 0);
  CHECK(hcp_pipe_mode_bits(HcpPipeRole::FrontEnd) == (1u << 15));
  CHECK(hcp_pipe_mode_bits(HcpPipeRole::BackEndLeft) == ((2u << 15) | (1u << 13)));
  CHECK(hcp_pipe_mode_bits(HcpPipeRole::BackEndRight) == ((2u << 15) | (2u << 13)));
  const IclVideoEngines two = video_engines(IclPlatform::IceLake, topology(IclPlatform::IceLake, 0, 0));
  const IclVideoEngines one = video_engines(IclPlatform::IceLake, topology(IclPlatform::IceLake, 0x4, 0));
  ScalableDecodeRequest q;
  q.balanced_engine = true;
  q.width = 3840;
  q.height = 2160;
  CHECK(!use_scalable_decode(two, q));   // 8-bit 4:2:0 below 5120x2160
  q.width = 5120;
  CHECK(use_scalable_decode(two, q));
  q.bit_depth = 10;
  q.vp9 = true;
  CHECK(use_scalable_decode(two, q));
  CHECK(!use_scalable_decode(one, q));
  q.balanced_engine = false;
  CHECK(!use_scalable_decode(two, q));
  q.balanced_engine = true;
  q.width = 3840;
  q.height = 1440;
  q.chroma = VideoChroma::Yuv444;
  CHECK(use_scalable_decode(two, q));
  q.height = 1439;
  CHECK(!use_scalable_decode(two, q));
  q.chroma = VideoChroma::Yuv422;
  q.width = 1920;
  q.height = 4320;   // area above the threshold but at most 2048 wide
  CHECK(!use_scalable_decode(two, q));
}

int main() {
  test_engines();
  test_sfc_owner();
  test_relative_mmio();
  test_status_registers();
  test_epilog();
  test_order_hevc();
  test_order_others();
  test_order_fuzz();
  test_scratch_sizes();
  test_row_store();
  test_scalable();
  if (g_failed) {
    printf("IntelIclVideoTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelIclVideoTest: all passed\n");
  return 0;
}
