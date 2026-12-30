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

// Host test of docs/Hardware/Intel/XeHPG.VideoProgramming.md sections 1 to 7 (IntelXeHpgVideo.cpp) and of the generated video tables
// (IntelXeHpgVideoCommandTables.hpp, IntelXeHpgVideoTables.hpp): headers worked out by hand from XeHPG.CommandsVideo.md, the register
// addressing, every dword of an AVC frame on DG2, a short-format HEVC frame with its HuC S2L run and the aux table on Meteor Lake, an AV1
// frame, every order and argument rule, a writer too short at every step (nothing written, the writer still usable), the status slot
// decoding of every codec, and the internal buffer sizes worked out by hand from the formulas of 3, 4.1, 5.1 and 6.1.
#include <stdio.h>
#include <string.h>
#define XEHPG_TEST_RIG
#include "FakeIntelXeHpgGt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgVideo.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgVideoCommandTables.hpp"

using namespace hardware::intel_xehpg;
using hardware::intel_mem::IntelMemCommandWriter;
namespace vt = hardware::intel_xehpg::video_tables;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

XeHpgIdentity dg2() {
  XeHpgIdentity id;
  if (identify(0x56A0, 8, nullptr, &id) != XeHpgStatus::Ok) printf("identify failed\n");
  return id;
}

XeHpgIdentity mtl() {
  drivertest::FakeDriverTime time;
  xehpgtest::FakeXeHpgBar0 bar0(time);
  bar0.configure_mtl();
  XeHpgIdentity id;
  if (identify(0x7D55, 0, &bar0.regs, &id) != XeHpgStatus::Ok) printf("identify failed\n");
  return id;
}

constexpr uint32_t kMfxWait = 0x68000100u;           // type 3, subtype 1, sub-opcode 0, bit 8
constexpr uint32_t kSdi = 0x10000002u;              // MI_STORE_DATA_IMM, 4 dwords
constexpr uint32_t kSrm = 0x12000002u;              // MI_STORE_REGISTER_MEM, 4 dwords
constexpr uint32_t kFlushDw = 0x13000002u;          // MI_FLUSH_DW, 4 dwords
constexpr uint32_t kGgtt = 1u << 22;
constexpr uint32_t kBbe = 0x05000000u;

void test_generated_tables() {
  // Headers from the field tables: Command Type 31:29, Pipeline / Subtype 28:27, opcode 26:23, sub-opcode, DWord Length.
  CHECK(vcmd::mfx_wait::kHeader == 0x68000000u);
  CHECK(vcmd::vd_control_state::kHeader == ((3u << 29) | (2u << 27) | (7u << 23) | (10u << 16) | 1u));
  CHECK(vcmd::avp_vd_control_state::kHeader == ((3u << 29) | (2u << 27) | (3u << 23) | (10u << 16) | 1u));
  CHECK(vcmd::vd_pipeline_flush::kHeader == ((3u << 29) | (2u << 27) | (15u << 23)));
  CHECK(vcmd::huc_start::kHeader == ((3u << 29) | (2u << 27) | (11u << 23) | (33u << 16)));
  CHECK(vcmd::huc_stream_object::kHeader == ((3u << 29) | (2u << 27) | (11u << 23) | (32u << 16) | 3u));
  CHECK(vcmd::huc_virtual_addr_state::kHeader == ((3u << 29) | (2u << 27) | (11u << 23) | (4u << 16) | 47u));
  CHECK(vcmd::huc_virtual_addr_state::element::kCount == 16 && vcmd::huc_virtual_addr_state::element::kElementBits == 96);
  CHECK(vcmd::mfx_pipe_mode_select::kDwords == 5 && vcmd::hcp_pipe_mode_select::kDwords == 7 && vcmd::avp_pipe_mode_select::kDwords == 7);
  CHECK(vcmd::kVideoCommandCount == 107);
  // Every fixed-length command's DWord Length is its length minus the bias (the generator checks it; spot-check the result).
  uint32_t fixed = 0;
  for (const cmd::CommandInfo& c : vcmd::kVideoCommands) {
    if (c.dwords == 0) continue;
    ++fixed;
    CHECK((c.header & 0xfffu) == static_cast<uint32_t>(c.dwords - c.bias) || (c.header >> 29) != 3u);
  }
  // Five commands the document gives as variable, and three whose stated length is shorter than their fields (taken as variable).
  CHECK(fixed == vcmd::kVideoCommandCount - 8);
  CHECK(vcmd::hcp_pak_object::kDwords == 0 && vcmd::hcp_rdoq_state::kDwords == 0 && vcmd::hcp_vp9_pak_object::kDwords == 0);
  // A wide table field: HCP_PIC_STATE SSE thresholds, 8 dwords from dword 24.
  CHECK(vcmd::hcp_pic_state::kSseThresholdsForClass18Dword == 24 && vcmd::hcp_pic_state::kSseThresholdsForClass18Dwords == 8);
  // VideoProgramming tables.
  CHECK(vt::kVdboxRegisterCount == 42);
  CHECK(vt::kMfxErrorFlag == 0x800 && vt::kMfxMbCount == 0x868 && vt::kHucStatus2 == 0x23b0 && vt::kHcpFrameCrc == 0x2920);
  CHECK(vt::kAvpEncQpStatusCount == 0x2e64 && vt::kAvpEncBitstreamByteCountTile == 0x2e48 && vt::kVdencBlock == 0x2d00);
  CHECK(vt::kHcpVp9EncBitstreamByteCountFrameNoHeader == 0x28e4 && vt::kMfcImageStatusCtrl == 0x8b8);
  CHECK(vt::kVdboxRegisters[3].offset == 0x600 && vt::kVdboxRegisters[3].dwords == 32);
  CHECK(vt::kAvpBufferCount == 38);
  CHECK(strcmp(vt::kAvpBuffers[16].name, "deblockTileLineVBuffer") == 0);   // V before U in the enumeration order
  CHECK(vt::kAvpBuffers[27].w[3] == 58 && vt::kAvpBuffers[27].e[3] == 58);
  CHECK(vt::kHevcCacheLines[3][1][2] == 6 && vt::kHevcSaoTileColumn[1][2] == 24 && vt::kVp9Multipliers[3][1] == 50);
}

void test_registers() {
  uint32_t r = 0;
  CHECK(vdbox_register(0, vt::kMfxErrorFlag, &r) && r == 0x1c0800);
  CHECK(vdbox_register(1, vt::kHcpDecStatus, &r) && r == 0x1c6800);
  CHECK(vdbox_register(2, vt::kHucStatus, &r) && r == 0x1d2000);
  CHECK(vdbox_register(3, vt::kVdencBlock, &r) && r == 0x1d6d00);
  CHECK(!vdbox_register(8, 0x800, &r));
  CHECK(!vdbox_register(0, 0x4000, &r));
  CHECK(!vdbox_register(0, 0x802, &r));
  const XeHpgIdentity d = dg2(), m = mtl();
  CHECK(vdbox_register_mmio(d, 0, vt::kMfxErrorFlag, &r) && r == 0x1c0800);
  CHECK(vdbox_register_mmio(m, 0, vt::kMfxErrorFlag, &r) && r == 0x1c0800 + 0x380000);
  CHECK(!vdbox_register_mmio(XeHpgIdentity{}, 0, 0x800, &r));
}

uint32_t mfx_pipe_mode() { return vcmd::mfx_pipe_mode_select::kHeader; }

void test_avc_frame() {
  const XeHpgIdentity id = dg2();
  uint32_t space[128] = {};
  IntelMemCommandWriter w(ArrayView<uint32_t>(space, 128));
  VideoFrameSetup s;
  s.codec = VideoCodec::Avc;
  s.instance = 2;
  s.status_slot = 0x1'2345'6780ull;
  s.status_ggtt = true;
  s.submission = 41;
  s.fence_address = 0x8000'0008ull;
  s.fence_value = 0xabcd;
  XeHpgVideoFrame f(id, w, s);
  const uint32_t pms[5] = {mfx_pipe_mode(), 0x11, 0x22, 0x33, 0x44};
  CHECK(f.pipe_mode_select(ArrayView<const uint32_t>(pms, 5)) == XeHpgStatus::NotReady);   // before begin
  CHECK(f.end() == XeHpgStatus::NotReady);
  CHECK(f.begin() == XeHpgStatus::Ok);
  CHECK(f.begin() == XeHpgStatus::NotReady);
  CHECK(f.scalable_pipe(true) == XeHpgStatus::Unsupported);   // MFX has no VD_CONTROL_STATE
  const uint32_t picture[2] = {0x71230000, 7};
  CHECK(f.command(ArrayView<const uint32_t>(picture, 2)) == XeHpgStatus::NotReady);   // before the pipe-mode select
  uint32_t wrong[5] = {vcmd::hcp_pipe_mode_select::kHeader, 0, 0, 0, 0};
  CHECK(f.pipe_mode_select(ArrayView<const uint32_t>(wrong, 5)) == XeHpgStatus::BadArgument);
  CHECK(f.pipe_mode_select(ArrayView<const uint32_t>(pms, 4)) == XeHpgStatus::BadArgument);
  CHECK(f.pipe_mode_select(ArrayView<const uint32_t>(pms, 5)) == XeHpgStatus::Ok);
  CHECK(f.command(ArrayView<const uint32_t>(picture, 2)) == XeHpgStatus::Ok);
  CHECK(f.command(ArrayView<const uint32_t>()) == XeHpgStatus::BadArgument);
  CHECK(f.end() == XeHpgStatus::Ok);
  CHECK(f.ended() && f.end() == XeHpgStatus::NotReady);
  uint32_t i = 0;
  // MI_FORCE_WAKEUP: both masks and the MFX well (bit 9), not the HEVC one.
  CHECK(space[i++] == 0x0e800000u);
  CHECK(space[i++] == ((1u << 25) | (1u << 24) | (1u << 9)));
  // Status start: MI_STORE_DATA_IMM of 42 to the slot.
  CHECK(space[i++] == (kSdi | kGgtt));
  CHECK(space[i++] == 0x23456780u);
  CHECK(space[i++] == 0x1u);
  CHECK(space[i++] == 42u);
  // MFX_WAIT, MFX_PIPE_MODE_SELECT, MFX_WAIT.
  CHECK(space[i++] == kMfxWait);
  for (uint32_t k = 0; k < 5; ++k) CHECK(space[i++] == pms[k]);
  CHECK(space[i++] == kMfxWait);
  CHECK(space[i++] == picture[0]);
  CHECK(space[i++] == picture[1]);
  // No VD_CONTROL_STATE or VD_PIPELINE_FLUSH; MI_FLUSH_DW with the fence (store dword, GGTT).
  CHECK(space[i++] == (kFlushDw | 0x4000u));
  CHECK(space[i++] == (0x80000008u | 4u));
  CHECK(space[i++] == 0u);
  CHECK(space[i++] == 0xabcdu);
  // MFX_ERROR_FLAG, MFX_FRAME_CRC, MFX_MB_COUNT of VCS2 (0x1d0000) to dwords 1, 2, 3 of the slot.
  const uint32_t regs[3] = {0x1d0800, 0x1d0850, 0x1d0868};
  for (uint32_t k = 0; k < 3; ++k) {
    CHECK(space[i++] == (kSrm | kGgtt));
    CHECK(space[i++] == regs[k]);
    CHECK(space[i++] == 0x23456780u + 4 * (k + 1));
    CHECK(space[i++] == 1u);
  }
  CHECK(space[i++] == kFlushDw);
  i += 3;
  // End tag at dword 15, then MI_BATCH_BUFFER_END.
  CHECK(space[i++] == (kSdi | kGgtt));
  CHECK(space[i++] == 0x23456780u + 60);
  CHECK(space[i++] == 1u);
  CHECK(space[i++] == 42u);
  CHECK(space[i++] == kBbe);
  CHECK(w.count() == i);
  CHECK(i == 6 + video_pipe_mode_dwords(VideoCodec::Avc) + 2 + video_end_dwords(s));
}

void test_hevc_s2l_frame() {
  const XeHpgIdentity id = mtl();
  uint32_t space[256] = {};
  IntelMemCommandWriter w(ArrayView<uint32_t>(space, 256));
  VideoFrameSetup s;
  s.codec = VideoCodec::Hevc;
  s.instance = 0;
  s.status_slot = 0x40000ull;
  s.submission = 0xffffffffu;   // the tag wraps to 0
  s.huc_s2l = true;
  s.aux_table_root = 0x1'0000'8000ull;
  XeHpgVideoFrame f(id, w, s);
  CHECK(f.begin() == XeHpgStatus::Ok);
  const uint32_t hcp[7] = {vcmd::hcp_pipe_mode_select::kHeader, 1, 2, 3, 4, 5, 6};
  CHECK(f.pipe_mode_select(ArrayView<const uint32_t>(hcp, 7)) == XeHpgStatus::NotReady);   // the S2L run comes first
  const XeHpgVideoFrame::HucRegion regions[2] = {{0x10000, 2}, {0x2'0000'0040ull, 3}};
  const XeHpgVideoFrame::HucS2lSlice slices[2] = {{0, 100}, {100, 28}};
  XeHpgVideoFrame::HucS2lJob job;
  job.firmware_descriptor = 4;
  job.bitstream = 0x5000'0000ull;
  job.bitstream_end = 0x5000'0080ull;
  job.bitstream_mocs = 6;
  job.regions = ArrayView<const XeHpgVideoFrame::HucRegion>(regions, 2);
  job.dmem = 0x6000'0040ull;
  job.dmem_bytes = 0x140;
  job.dmem_mocs = 5;
  job.media_soft_reset_counter = 9;
  job.slices = ArrayView<const XeHpgVideoFrame::HucS2lSlice>(slices, 2);
  const uint64_t before = w.count();
  CHECK(f.huc_s2l(job) == XeHpgStatus::Ok);
  CHECK(w.count() - before == XeHpgVideoFrame::huc_s2l_dwords(2));
  CHECK(f.huc_s2l(job) == XeHpgStatus::NotReady);
  CHECK(f.pipe_mode_select(ArrayView<const uint32_t>(hcp, 7)) == XeHpgStatus::Ok);
  CHECK(f.scalable_pipe(true) == XeHpgStatus::Ok);
  CHECK(f.scalable_pipe(false) == XeHpgStatus::Ok);
  // A second pipe-mode select (another phase) takes no second initialization.
  const uint64_t mark = w.count();
  CHECK(f.pipe_mode_select(ArrayView<const uint32_t>(hcp, 7)) == XeHpgStatus::Ok);
  CHECK(w.count() - mark == 9);
  CHECK(f.end() == XeHpgStatus::Ok);

  uint32_t i = 0;
  CHECK(space[i++] == 0x0e800000u);
  CHECK(space[i++] == ((1u << 25) | (1u << 24) | (1u << 8)));   // the HEVC well
  // The aux table: one MI_LOAD_REGISTER_IMM of the VCS0 and VCS2 base pairs.
  CHECK(space[i++] == 0x11000007u);
  CHECK(space[i++] == 0x4210u && space[i++] == 0x8000u && space[i++] == 0x4214u && space[i++] == 1u);
  CHECK(space[i++] == 0x4290u && space[i++] == 0x8000u && space[i++] == 0x4294u && space[i++] == 1u);
  CHECK(space[i++] == kSdi);   // PPGTT
  CHECK(space[i++] == 0x40000u && space[i++] == 0u && space[i++] == 0u);
  // HUC_IMEM_STATE: descriptor in dword 4.
  CHECK(space[i++] == vcmd::huc_imem_state::kHeader);
  CHECK(space[i++] == 0 && space[i++] == 0 && space[i++] == 0 && space[i++] == 4u);
  CHECK(space[i++] == kMfxWait);
  CHECK(space[i++] == vcmd::huc_pipe_mode_select::kHeader && space[i++] == 0u && space[i++] == 9u);
  CHECK(space[i++] == kMfxWait);
  // HUC_IND_OBJ_BASE_ADDR_STATE.
  CHECK(space[i++] == vcmd::huc_ind_obj_base_addr_state::kHeader);
  CHECK(space[i++] == 0x50000000u && space[i++] == 0u && space[i++] == 6u);
  CHECK(space[i++] == 0x50000080u && space[i++] == 0u);
  for (uint32_t k = 0; k < 5; ++k) CHECK(space[i++] == 0u);   // no stream-out
  // HUC_VIRTUAL_ADDR_STATE: two regions, fourteen zero.
  CHECK(space[i++] == vcmd::huc_virtual_addr_state::kHeader);
  CHECK(space[i++] == 0x10000u && space[i++] == 0u && space[i++] == 2u);
  CHECK(space[i++] == 0x40u && space[i++] == 2u && space[i++] == 3u);
  for (uint32_t k = 0; k < 14 * 3; ++k) CHECK(space[i++] == 0u);
  // HUC_DMEM_STATE: source, its MOCS, destination 0x2000, length 0x140 (field value 5 at bit 6).
  CHECK(space[i++] == vcmd::huc_dmem_state::kHeader);
  CHECK(space[i++] == 0x60000040u && space[i++] == 0u && space[i++] == 5u && space[i++] == 0x2000u && space[i++] == 0x140u);
  // Per slice: HUC_STREAM_OBJECT and HUC_START (last on the second).
  const uint32_t so4 = (1u << 16) | (1u << 24) | (1u << 25) | (1u << 29);   // start code 00 00 01, search, EPB removal, bitstream
  CHECK(space[i++] == vcmd::huc_stream_object::kHeader);
  CHECK(space[i++] == 100u && space[i++] == (1u << 31) && space[i++] == 0u && space[i++] == so4);
  CHECK(space[i++] == vcmd::huc_start::kHeader && space[i++] == 0u);
  CHECK(space[i++] == vcmd::huc_stream_object::kHeader);
  CHECK(space[i++] == 28u && space[i++] == ((1u << 31) | 100u) && space[i++] == 0u && space[i++] == so4);
  CHECK(space[i++] == vcmd::huc_start::kHeader && space[i++] == 1u);
  // VD_PIPELINE_FLUSH after the HuC: HEVC done, parser done, HEVC flush.
  CHECK(space[i++] == vcmd::vd_pipeline_flush::kHeader && space[i++] == ((1u << 0) | (1u << 4) | (1u << 16)));
  // VD_CONTROL_STATE initialization, MFX_WAIT, HCP_PIPE_MODE_SELECT, MFX_WAIT. Meteor Lake: every VD_CONTROL_STATE also disables
  // the VDBOX pipeline clock gating (Wa_16021867713, body bit 1).
  CHECK(space[i++] == vcmd::vd_control_state::kHeader && space[i++] == 3u && space[i++] == 0u);
  CHECK(space[i++] == kMfxWait);
  for (uint32_t k = 0; k < 7; ++k) CHECK(space[i++] == hcp[k]);
  CHECK(space[i++] == kMfxWait);
  // Pipe lock and unlock.
  CHECK(space[i++] == vcmd::vd_control_state::kHeader && space[i++] == 2u && space[i++] == 1u);
  CHECK(space[i++] == vcmd::vd_control_state::kHeader && space[i++] == 2u && space[i++] == 2u);
  i += 9;   // the second pipe-mode select
  // End: memory implicit flush, VD_PIPELINE_FLUSH, MI_FLUSH_DW (no fence).
  CHECK(space[i++] == vcmd::vd_control_state::kHeader && space[i++] == 2u && space[i++] == 4u);
  CHECK(space[i++] == vcmd::vd_pipeline_flush::kHeader && space[i++] == ((1u << 0) | (1u << 4) | (1u << 16)));
  CHECK(space[i++] == kFlushDw);
  i += 3;
  // HCP_DEC_STATUS, HCP_CABAC_STATUS, HCP_FRAME_CRC of VCS0, then HUC_STATUS and HUC_STATUS2 (PPGTT).
  const uint32_t regs[5] = {0x1c2800, 0x1c2804, 0x1c2920, 0x1c2000, 0x1c23b0};
  for (uint32_t k = 0; k < 5; ++k) {
    CHECK(space[i++] == kSrm);
    CHECK(space[i++] == regs[k]);
    CHECK(space[i++] == 0x40000u + 4 * (k + 1));
    CHECK(space[i++] == 0u);
  }
  CHECK(space[i++] == kFlushDw);
  i += 3;
  CHECK(space[i++] == kSdi && space[i++] == 0x4003cu && space[i++] == 0u && space[i++] == 0u);
  CHECK(space[i++] == kBbe);
  CHECK(w.count() == i);
}

void test_av1_frame() {
  const XeHpgIdentity id = dg2();
  uint32_t space[64] = {};
  IntelMemCommandWriter w(ArrayView<uint32_t>(space, 64));
  VideoFrameSetup s;
  s.codec = VideoCodec::Av1;
  s.status_slot = 0x1000;
  s.submission = 1;
  XeHpgVideoFrame f(id, w, s);
  CHECK(f.begin() == XeHpgStatus::Ok);
  const uint32_t avp[7] = {vcmd::avp_pipe_mode_select::kHeader, 0, 0, 0, 0, 0, 0};
  CHECK(f.pipe_mode_select(ArrayView<const uint32_t>(avp, 7)) == XeHpgStatus::Ok);
  CHECK(f.end() == XeHpgStatus::Ok);
  CHECK(space[1] == ((1u << 25) | (1u << 24) | (1u << 8)));
  CHECK(space[6] == vcmd::avp_vd_control_state::kHeader && space[7] == 1u && space[8] == 0u);
  CHECK(space[9] == kMfxWait && space[17] == kMfxWait);
  CHECK(space[18] == vcmd::avp_vd_control_state::kHeader && space[19] == 0u && space[20] == 4u);
  CHECK(space[21] == vcmd::vd_pipeline_flush::kHeader && space[22] == ((1u << 5) | (1u << 4) | (1u << 20)));
  CHECK(space[27] == kSrm && space[28] == 0x1c2b08u);
  CHECK(space[31] == kFlushDw && space[35] == kSdi && space[39] == kBbe);
  CHECK(w.count() == 40);
}

void test_rules() {
  const XeHpgIdentity d = dg2(), m = mtl();
  uint32_t space[256] = {};
  auto begin_with = [&](const XeHpgIdentity& id, VideoFrameSetup s) {
    IntelMemCommandWriter w(ArrayView<uint32_t>(space, 256));
    XeHpgVideoFrame f(id, w, s);
    const XeHpgStatus st = f.begin();
    CHECK(st == XeHpgStatus::Ok || w.count() == 0);
    return st;
  };
  VideoFrameSetup s;
  s.status_slot = 0x1000;
  CHECK(begin_with(d, s) == XeHpgStatus::Ok);
  CHECK(begin_with(XeHpgIdentity{}, s) == XeHpgStatus::NotReady);
  VideoFrameSetup b = s;
  b.instance = 8;
  CHECK(begin_with(d, b) == XeHpgStatus::BadArgument);
  b = s;
  b.status_slot = 0;
  CHECK(begin_with(d, b) == XeHpgStatus::BadArgument);
  b.status_slot = 0x1020;
  CHECK(begin_with(d, b) == XeHpgStatus::BadArgument);
  b.status_slot = (1ull << 48) - 64;
  CHECK(begin_with(d, b) == XeHpgStatus::Ok);
  b.status_slot = 1ull << 48;
  CHECK(begin_with(d, b) == XeHpgStatus::BadArgument);
  b = s;
  b.fence_address = 0x1004;
  CHECK(begin_with(d, b) == XeHpgStatus::BadArgument);
  b.fence_address = 1ull << 48;
  CHECK(begin_with(d, b) == XeHpgStatus::BadArgument);
  b = s;
  b.huc_s2l = true;   // AVC
  CHECK(begin_with(d, b) == XeHpgStatus::BadArgument);
  b.codec = VideoCodec::Hevc;
  b.instance = 2;     // HuC runs on VCS0 only
  CHECK(begin_with(d, b) == XeHpgStatus::BadArgument);
  b.instance = 0;
  CHECK(begin_with(d, b) == XeHpgStatus::Ok);
  b = s;
  b.aux_table_root = 0x8000;
  CHECK(begin_with(d, b) == XeHpgStatus::Unsupported);   // flat CCS on DG2
  CHECK(begin_with(m, b) == XeHpgStatus::Ok);
  b.aux_table_root = 0x8800;
  CHECK(begin_with(m, b) == XeHpgStatus::BadArgument);
  b.aux_table_root = 1ull << 48;
  CHECK(begin_with(m, b) == XeHpgStatus::BadArgument);

  // HuC job rules (each on a fresh frame that has begun).
  const XeHpgVideoFrame::HucRegion regions[17] = {};
  const XeHpgVideoFrame::HucS2lSlice slices[1] = {{0, 16}};
  XeHpgVideoFrame::HucS2lJob job;
  job.bitstream = 0x10000;
  job.bitstream_end = 0x10010;
  job.dmem = 0x20000;
  job.dmem_bytes = 64;
  job.slices = ArrayView<const XeHpgVideoFrame::HucS2lSlice>(slices, 1);
  VideoFrameSetup h = s;
  h.codec = VideoCodec::Hevc;
  h.huc_s2l = true;
  auto huc_with = [&](const XeHpgVideoFrame::HucS2lJob& j) {
    IntelMemCommandWriter w(ArrayView<uint32_t>(space, 256));
    XeHpgVideoFrame f(d, w, h);
    if (f.begin() != XeHpgStatus::Ok) return XeHpgStatus::Invalid;
    const uint64_t count = w.count();
    const XeHpgStatus st = f.huc_s2l(j);
    CHECK(st == XeHpgStatus::Ok || w.count() == count);
    return st;
  };
  CHECK(huc_with(job) == XeHpgStatus::Ok);
  XeHpgVideoFrame::HucS2lJob j = job;
  j.bitstream = 0;
  CHECK(huc_with(j) == XeHpgStatus::BadArgument);
  j = job;
  j.bitstream_end = job.bitstream;
  CHECK(huc_with(j) == XeHpgStatus::BadArgument);
  j.bitstream_end = (1ull << 48) + 1;
  CHECK(huc_with(j) == XeHpgStatus::BadArgument);
  j = job;
  j.regions = ArrayView<const XeHpgVideoFrame::HucRegion>(regions, 17);
  CHECK(huc_with(j) == XeHpgStatus::BadArgument);
  j.regions = ArrayView<const XeHpgVideoFrame::HucRegion>(regions, 16);
  CHECK(huc_with(j) == XeHpgStatus::Ok);
  j = job;
  j.slices = ArrayView<const XeHpgVideoFrame::HucS2lSlice>();
  CHECK(huc_with(j) == XeHpgStatus::BadArgument);
  j = job;
  j.dmem = 0x20020;
  CHECK(huc_with(j) == XeHpgStatus::BadArgument);
  j = job;
  j.dmem_bytes = 0;
  CHECK(huc_with(j) == XeHpgStatus::BadArgument);
  j.dmem_bytes = 65;
  CHECK(huc_with(j) == XeHpgStatus::BadArgument);
  j.dmem_bytes = 0x1ffc0;
  CHECK(huc_with(j) == XeHpgStatus::Ok);
  j.dmem_bytes = 0x20000;
  CHECK(huc_with(j) == XeHpgStatus::BadArgument);
  j = job;
  j.dmem_mocs = 128;
  CHECK(huc_with(j) == XeHpgStatus::BadArgument);
  j = job;
  const XeHpgVideoFrame::HucRegion bad_region[1] = {{1ull << 48, 0}};
  j.regions = ArrayView<const XeHpgVideoFrame::HucRegion>(bad_region, 1);
  CHECK(huc_with(j) == XeHpgStatus::BadArgument);
  const XeHpgVideoFrame::HucS2lSlice outside[1] = {{8, 9}};
  j = job;
  j.slices = ArrayView<const XeHpgVideoFrame::HucS2lSlice>(outside, 1);
  CHECK(huc_with(j) == XeHpgStatus::BadArgument);
  const XeHpgVideoFrame::HucS2lSlice empty[1] = {{0, 0}};
  j.slices = ArrayView<const XeHpgVideoFrame::HucS2lSlice>(empty, 1);
  CHECK(huc_with(j) == XeHpgStatus::BadArgument);
  // The S2L on a frame without huc_s2l is out of order.
  {
    IntelMemCommandWriter w(ArrayView<uint32_t>(space, 256));
    VideoFrameSetup plain = s;
    plain.codec = VideoCodec::Hevc;
    XeHpgVideoFrame f(d, w, plain);
    CHECK(f.begin() == XeHpgStatus::Ok);
    CHECK(f.huc_s2l(job) == XeHpgStatus::NotReady);
  }
}

// A writer one dword too short for each step: NoSpace, nothing written, the writer still usable.
void test_short_writer() {
  const XeHpgIdentity id = mtl();
  VideoFrameSetup s;
  s.codec = VideoCodec::Hevc;
  s.huc_s2l = true;
  s.status_slot = 0x1000;
  s.aux_table_root = 0x8000;
  s.fence_address = 0x2000;
  const XeHpgVideoFrame::HucS2lSlice slices[3] = {{0, 4}, {4, 4}, {8, 4}};
  XeHpgVideoFrame::HucS2lJob job;
  job.bitstream = 0x10000;
  job.bitstream_end = 0x10010;
  job.dmem = 0x20000;
  job.dmem_bytes = 64;
  job.slices = ArrayView<const XeHpgVideoFrame::HucS2lSlice>(slices, 3);
  const uint32_t hcp[7] = {vcmd::hcp_pipe_mode_select::kHeader, 0, 0, 0, 0, 0, 0};
  // The full length of each step, found with a large writer.
  uint32_t big[512] = {};
  IntelMemCommandWriter wb(ArrayView<uint32_t>(big, 512));
  XeHpgVideoFrame fb(id, wb, s);
  uint64_t lengths[4] = {};
  uint64_t at = 0;
  CHECK(fb.begin() == XeHpgStatus::Ok);
  lengths[0] = wb.count() - at;
  at = wb.count();
  CHECK(fb.huc_s2l(job) == XeHpgStatus::Ok);
  lengths[1] = wb.count() - at;
  at = wb.count();
  CHECK(fb.pipe_mode_select(ArrayView<const uint32_t>(hcp, 7)) == XeHpgStatus::Ok);
  lengths[2] = wb.count() - at;
  at = wb.count();
  CHECK(fb.end() == XeHpgStatus::Ok);
  lengths[3] = wb.count() - at;
  CHECK(lengths[1] == XeHpgVideoFrame::huc_s2l_dwords(3));
  CHECK(lengths[2] == video_pipe_mode_dwords(VideoCodec::Hevc));
  CHECK(lengths[3] == video_end_dwords(s));
  for (uint32_t step = 0; step < 4; ++step) {
    uint64_t prefix = 0;
    for (uint32_t k = 0; k < step; ++k) prefix += lengths[k];
    // begin() checks the room for its largest form (the aux pairs included).
    const uint64_t need = step == 0 ? kVideoBeginMaxDwords : lengths[step];
    uint32_t space[512] = {};
    IntelMemCommandWriter w(ArrayView<uint32_t>(space, prefix + need - 1));
    XeHpgVideoFrame f(id, w, s);
    XeHpgStatus st = XeHpgStatus::Ok;
    if (step > 0) st = f.begin();
    if (step > 1 && st == XeHpgStatus::Ok) st = f.huc_s2l(job);
    if (step > 2 && st == XeHpgStatus::Ok) st = f.pipe_mode_select(ArrayView<const uint32_t>(hcp, 7));
    CHECK(st == XeHpgStatus::Ok);
    const uint64_t count = w.count();
    switch (step) {
      case 0: st = f.begin(); break;
      case 1: st = f.huc_s2l(job); break;
      case 2: st = f.pipe_mode_select(ArrayView<const uint32_t>(hcp, 7)); break;
      default: st = f.end(); break;
    }
    CHECK(st == XeHpgStatus::NoSpace);
    CHECK(w.count() == count && w.ok());
    CHECK(!f.ended());
  }
  // scalable_pipe and command with no room left after the pipe-mode select.
  uint32_t tiny[512] = {};
  IntelMemCommandWriter w(ArrayView<uint32_t>(tiny, kVideoBeginMaxDwords + lengths[1] + lengths[2] + 2));
  XeHpgVideoFrame f(id, w, s);
  CHECK(f.begin() == XeHpgStatus::Ok && f.huc_s2l(job) == XeHpgStatus::Ok);
  CHECK(f.pipe_mode_select(ArrayView<const uint32_t>(hcp, 7)) == XeHpgStatus::Ok);
  const uint64_t count = w.count();
  CHECK(f.scalable_pipe(true) == XeHpgStatus::NoSpace);
  CHECK(f.command(ArrayView<const uint32_t>(hcp, 7)) == XeHpgStatus::NoSpace);
  CHECK(w.count() == count && w.ok());
}

void put32(uint8_t* slot, uint32_t index, uint32_t value) {
  for (uint32_t b = 0; b < 4; ++b) slot[index * 4 + b] = static_cast<uint8_t>(value >> (8 * b));
}

void test_status_decoding() {
  uint8_t slot[64] = {};
  VideoFrameSetup s;
  s.codec = VideoCodec::Avc;
  s.submission = 6;
  VideoDecodeStatus out;
  const ConstByteView view(slot, 64);
  CHECK(read_video_status(s, ConstByteView(slot, 63), &out) == XeHpgStatus::BadArgument);
  CHECK(read_video_status(s, view, &out) == XeHpgStatus::NotReady);
  put32(slot, 0, 7);
  CHECK(read_video_status(s, view, &out) == XeHpgStatus::NotReady);   // started, not ended
  put32(slot, 15, 7);
  put32(slot, 1, 0x0400);         // bit 10 is not an error bit
  put32(slot, 2, 0x1234abcd);
  put32(slot, 3, 0xffff0005);     // 5 concealed macroblocks
  CHECK(read_video_status(s, view, &out) == XeHpgStatus::Ok);
  CHECK(!out.error && out.crc_known && out.crc == 0x1234abcd && out.error_blocks_known && out.error_blocks == 5 && !out.huc_ran);
  put32(slot, 1, 0x0001);
  CHECK(read_video_status(s, view, &out) == XeHpgStatus::Ok && out.error);
  s.codec = VideoCodec::Vp8;
  CHECK(read_video_status(s, view, &out) == XeHpgStatus::Ok && !out.error_blocks_known && out.error_blocks == 0);
  put32(slot, 1, 0xffffffff);
  CHECK(read_video_status(s, view, &out) == XeHpgStatus::Dead);
  // HEVC with the S2L: HCP_DEC_STATUS, HCP_CABAC_STATUS, HCP_FRAME_CRC, HUC_STATUS, HUC_STATUS2.
  s.codec = VideoCodec::Hevc;
  s.huc_s2l = true;
  put32(slot, 1, 3u << 18);
  put32(slot, 2, 0x0780);   // no bit of 0x0879
  put32(slot, 3, 0xcafe);
  put32(slot, 4, 0);
  put32(slot, 5, 1u << 6);
  CHECK(read_video_status(s, view, &out) == XeHpgStatus::Ok);
  CHECK(out.error && out.error_blocks == 3 && out.crc == 0xcafe && out.huc_ran && out.huc_loaded && !out.huc_s2l_failed);
  put32(slot, 1, 0x3ffff);  // bits below 18 are not the count
  CHECK(read_video_status(s, view, &out) == XeHpgStatus::Ok && !out.error && out.error_blocks == 0);
  put32(slot, 2, 0x0008);
  CHECK(read_video_status(s, view, &out) == XeHpgStatus::Ok && out.error);
  put32(slot, 2, 0);
  put32(slot, 4, 1u << 15);
  CHECK(read_video_status(s, view, &out) == XeHpgStatus::Ok && out.error && out.huc_s2l_failed);
  put32(slot, 4, 0);
  put32(slot, 5, 0);
  CHECK(read_video_status(s, view, &out) == XeHpgStatus::Ok && out.error && !out.huc_loaded);
  // VP9: HCP_DEC_STATUS, HCP_FRAME_CRC.
  s.codec = VideoCodec::Vp9;
  s.huc_s2l = false;
  put32(slot, 1, 0);
  put32(slot, 2, 0x99);
  CHECK(read_video_status(s, view, &out) == XeHpgStatus::Ok && !out.error && out.crc == 0x99);
  // AV1: AVP_DEC_ERROR_STATUS, non-zero is an error.
  s.codec = VideoCodec::Av1;
  CHECK(read_video_status(s, view, &out) == XeHpgStatus::Ok && !out.error && !out.crc_known && !out.error_blocks_known);
  put32(slot, 1, 0x10);
  CHECK(read_video_status(s, view, &out) == XeHpgStatus::Ok && out.error && out.raw[0] == 0x10);
  // Every single-bit flip of a finished HEVC + S2L slot: a tag bit gives NotReady, a register bit a decoded result in which only the
  // flipped register's meaning changed, and the unused dwords are ignored.
  s.codec = VideoCodec::Hevc;
  s.huc_s2l = true;
  uint8_t good[64] = {};
  put32(good, 0, 7);
  put32(good, 15, 7);
  put32(good, 5, 1u << 6);
  VideoDecodeStatus clean;
  CHECK(read_video_status(s, ConstByteView(good, 64), &clean) == XeHpgStatus::Ok && !clean.error);
  for (uint32_t bit = 0; bit < 64 * 8; ++bit) {
    uint8_t flipped[64];
    for (uint32_t k = 0; k < 64; ++k) flipped[k] = good[k];
    flipped[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    const uint32_t dword = bit / 32, in = bit % 32;
    const XeHpgStatus st = read_video_status(s, ConstByteView(flipped, 64), &out);
    if (dword == 0 || dword == 15) {
      CHECK(st == XeHpgStatus::NotReady);
      continue;
    }
    CHECK(st == XeHpgStatus::Ok);
    if (st != XeHpgStatus::Ok) continue;
    bool expect_error = false;
    if (dword == 1) expect_error = in >= 18;                              // an errored CTB
    if (dword == 2) expect_error = ((1u << in) & kHcpCabacErrorMask) != 0;
    if (dword == 4) expect_error = in == 15;                              // S2L failed
    if (dword == 5) expect_error = in == 6;                               // the firmware no longer reported loaded
    CHECK(out.error == expect_error);
  }
}

void test_avc_sizes() {
  uint64_t b = 0;
  CHECK(avc_buffer_size(AvcBuffer::DeblockingFilterRowStore, 1920, 1080, &b) == XeHpgStatus::Ok && b == 30720);
  CHECK(avc_buffer_size(AvcBuffer::BsdMpcRowStore, 1920, 1080, &b) == XeHpgStatus::Ok && b == 15360);
  CHECK(avc_buffer_size(AvcBuffer::IntraRowStore, 1920, 1080, &b) == XeHpgStatus::Ok && b == 7680);
  CHECK(avc_buffer_size(AvcBuffer::MprRowStore, 1920, 1080, &b) == XeHpgStatus::Ok && b == 15360);
  CHECK(avc_buffer_size(AvcBuffer::DirectMvPerPicture, 1920, 1080, &b) == XeHpgStatus::Ok && b == 64ull * 120 * 68);
  CHECK(avc_buffer_size(AvcBuffer::DirectMvPerPicture, 16, 16, &b) == XeHpgStatus::Ok && b == 128);   // one MB row rounded to two
  CHECK(avc_buffer_size(AvcBuffer::IntraRowStore, 0, 16, &b) == XeHpgStatus::BadArgument);
  CHECK(avc_buffer_size(AvcBuffer::IntraRowStore, 16, kVideoMaxDimension + 1, &b) == XeHpgStatus::BadArgument);
  CHECK(avc_buffer_size(static_cast<AvcBuffer>(9), 16, 16, &b) == XeHpgStatus::BadArgument);
}

void test_hevc_sizes() {
  HevcBufferParams p;
  p.width = 1920;
  p.height = 1080;
  p.log2_ctb = 6;
  p.max_frame_bytes = 1000000;
  uint64_t b = 0;
  struct Case { HevcBuffer buffer; uint64_t bytes; };
  const Case cases[] = {
      {HevcBuffer::DeblockingLine, 61440}, {HevcBuffer::DeblockingTileLine, 122880}, {HevcBuffer::DeblockingTileColumn, 78336},
      {HevcBuffer::MvUpRightColumn, 4352}, {HevcBuffer::MetadataLine, 15360}, {HevcBuffer::MetadataTileLine, 30720},
      {HevcBuffer::MetadataTileColumn, 17408}, {HevcBuffer::IntraUpRightColumn, 4352}, {HevcBuffer::IntraLeftReconColumn, 8704},
      {HevcBuffer::SaoLine, 38400}, {HevcBuffer::SaoTileLine, 76800}, {HevcBuffer::SaoTileColumn, 78336},
      {HevcBuffer::SaoRowStore, 2688}, {HevcBuffer::MvTemporal, 130560}, {HevcBuffer::CabacStreamOut, 5097152},
  };
  for (const Case& c : cases) {
    b = 0;
    CHECK(hevc_buffer_size(c.buffer, p, &b) == XeHpgStatus::Ok);
    if (b != c.bytes) printf("  HEVC buffer %u: %llu, expected %llu\n", static_cast<unsigned>(c.buffer), static_cast<unsigned long long>(b),
                             static_cast<unsigned long long>(c.bytes));
    CHECK(b == c.bytes);
  }
  // 10-bit 4:4:4, CTB 32: units 8, bdf 2, f 1.5.
  p.bit_depth = 10;
  p.chroma = ChromaFormat::Yuv444;
  p.log2_ctb = 5;
  CHECK(hevc_buffer_size(HevcBuffer::DeblockingLine, p, &b) == XeHpgStatus::Ok && b == 12ull * 64 * 120);
  CHECK(hevc_buffer_size(HevcBuffer::DeblockingTileColumn, p, &b) == XeHpgStatus::Ok && b == 2ull * 14 * 64 * 68);
  CHECK(hevc_buffer_size(HevcBuffer::IntraUpRightColumn, p, &b) == XeHpgStatus::Ok && b == 3ull * 64 * 68);
  CHECK(hevc_buffer_size(HevcBuffer::IntraLeftReconColumn, p, &b) == XeHpgStatus::Ok && b == 3ull * 64 * 68);
  CHECK(hevc_buffer_size(HevcBuffer::SaoLine, p, &b) == XeHpgStatus::Ok && b == 4ull * 64 * 120);        // SAO a = 0 below 12-bit
  CHECK(hevc_buffer_size(HevcBuffer::SaoTileColumn, p, &b) == XeHpgStatus::Ok && b == 14ull * 64 * 68);
  CHECK(hevc_buffer_size(HevcBuffer::CabacStreamOut, p, &b) == XeHpgStatus::Ok && b == ((8160ull * 384 + 8160 + 3000000 + 63) / 64) * 64);
  p.bit_depth = 12;
  CHECK(hevc_buffer_size(HevcBuffer::SaoLine, p, &b) == XeHpgStatus::Ok && b == 5ull * 64 * 120);
  CHECK(hevc_buffer_size(HevcBuffer::SaoTileLine, p, &b) == XeHpgStatus::Ok && b == 10ull * 64 * 120);
  // 4:2:2 uses the 4:2:0 rows of the SAO lines and the 4:2:2 / 4:4:4 tile-column counts.
  p.chroma = ChromaFormat::Yuv422;
  p.bit_depth = 8;
  p.log2_ctb = 4;
  CHECK(hevc_buffer_size(HevcBuffer::SaoLine, p, &b) == XeHpgStatus::Ok && b == 2ull * 64 * 120);
  CHECK(hevc_buffer_size(HevcBuffer::SaoTileColumn, p, &b) == XeHpgStatus::Ok && b == 10ull * 64 * 68);
  CHECK(hevc_buffer_size(HevcBuffer::DeblockingTileColumn, p, &b) == XeHpgStatus::Ok && b == 2ull * 4 * 64 * 68);   // (1536+384)/512
  // Monochrome: the deblocking buffers are sized, the c-table buffers are rejected.
  p.chroma = ChromaFormat::Yuv400;
  CHECK(hevc_buffer_size(HevcBuffer::DeblockingLine, p, &b) == XeHpgStatus::Ok);
  CHECK(hevc_buffer_size(HevcBuffer::SaoTileColumn, p, &b) == XeHpgStatus::BadArgument);
  CHECK(hevc_buffer_size(HevcBuffer::IntraUpRightColumn, p, &b) == XeHpgStatus::BadArgument);
  CHECK(hevc_buffer_size(HevcBuffer::SaoLine, p, &b) == XeHpgStatus::BadArgument);
  p.chroma = ChromaFormat::Yuv420;
  p.log2_ctb = 3;
  CHECK(hevc_buffer_size(HevcBuffer::DeblockingLine, p, &b) == XeHpgStatus::BadArgument);
  p.log2_ctb = 7;
  CHECK(hevc_buffer_size(HevcBuffer::DeblockingLine, p, &b) == XeHpgStatus::BadArgument);
  p.log2_ctb = 4;
  p.bit_depth = 13;
  CHECK(hevc_buffer_size(HevcBuffer::DeblockingLine, p, &b) == XeHpgStatus::BadArgument);
  p.bit_depth = 7;
  CHECK(hevc_buffer_size(HevcBuffer::DeblockingLine, p, &b) == XeHpgStatus::BadArgument);
  p.bit_depth = 8;
  p.max_frame_bytes = 0;
  CHECK(hevc_buffer_size(HevcBuffer::CabacStreamOut, p, &b) == XeHpgStatus::BadArgument);
  p.chroma = static_cast<ChromaFormat>(7);
  CHECK(hevc_buffer_size(HevcBuffer::DeblockingLine, p, &b) == XeHpgStatus::BadArgument);
  p.chroma = ChromaFormat::Yuv420;
  p.width = 0;
  CHECK(hevc_buffer_size(HevcBuffer::DeblockingLine, p, &b) == XeHpgStatus::BadArgument);
}

void test_vp9_sizes() {
  Vp9BufferParams p;
  p.width = 1920;
  p.height = 1080;
  p.max_frame_bytes = 4096;
  uint64_t b = 0;
  CHECK(vp9_buffer_size(Vp9Buffer::DeblockingLine, p, &b) == XeHpgStatus::Ok && b == 34560);
  CHECK(vp9_buffer_size(Vp9Buffer::DeblockingTileLine, p, &b) == XeHpgStatus::Ok && b == 34560);
  CHECK(vp9_buffer_size(Vp9Buffer::DeblockingTileColumn, p, &b) == XeHpgStatus::Ok && b == 18496);
  CHECK(vp9_buffer_size(Vp9Buffer::MetadataLine, p, &b) == XeHpgStatus::Ok && b == 9600);
  CHECK(vp9_buffer_size(Vp9Buffer::MetadataTileColumn, p, &b) == XeHpgStatus::Ok && b == 5440);
  CHECK(vp9_buffer_size(Vp9Buffer::MvTemporal, p, &b) == XeHpgStatus::Ok && b == 293760);
  CHECK(vp9_buffer_size(Vp9Buffer::SegmentId, p, &b) == XeHpgStatus::Ok && b == 32640);
  CHECK(vp9_buffer_size(Vp9Buffer::HvdLine, p, &b) == XeHpgStatus::Ok && b == 1920);
  CHECK(vp9_buffer_size(Vp9Buffer::HvdTile, p, &b) == XeHpgStatus::Ok && b == 1920);
  CHECK(vp9_buffer_size(Vp9Buffer::IntraUpRightColumn, p, &b) == XeHpgStatus::Ok && b == 2176);
  CHECK(vp9_buffer_size(Vp9Buffer::CabacStreamOut, p, &b) == XeHpgStatus::Ok && b == ((32640ull * 256 + 32640 + 3 * 4096 + 63) / 64) * 64);
  p.bit_depth = 10;
  p.chroma = ChromaFormat::Yuv444;
  CHECK(vp9_buffer_size(Vp9Buffer::DeblockingLine, p, &b) == XeHpgStatus::Ok && b == 30ull * 54 * 64);
  CHECK(vp9_buffer_size(Vp9Buffer::DeblockingTileColumn, p, &b) == XeHpgStatus::Ok && b == 17ull * 50 * 64);
  CHECK(vp9_buffer_size(Vp9Buffer::IntraLeftReconColumn, p, &b) == XeHpgStatus::Ok && b == 6ull * 17 * 64);
  CHECK(vp9_buffer_size(Vp9Buffer::CabacStreamOut, p, &b) == XeHpgStatus::Ok && b == ((32640ull * 384 + 32640 + 3 * 4096 + 63) / 64) * 64);
  p.chroma = ChromaFormat::Yuv422;
  CHECK(vp9_buffer_size(Vp9Buffer::DeblockingLine, p, &b) == XeHpgStatus::BadArgument);
  p.chroma = ChromaFormat::Yuv420;
  p.bit_depth = 11;
  CHECK(vp9_buffer_size(Vp9Buffer::DeblockingLine, p, &b) == XeHpgStatus::BadArgument);
  p.bit_depth = 12;
  CHECK(vp9_buffer_size(Vp9Buffer::DeblockingLine, p, &b) == XeHpgStatus::Ok && b == 30ull * 36 * 64);
  p.max_frame_bytes = 0;
  CHECK(vp9_buffer_size(Vp9Buffer::CabacStreamOut, p, &b) == XeHpgStatus::BadArgument);
}

void test_av1_sizes() {
  Av1BufferParams p;
  p.width = 1920;
  p.height = 1080;
  p.tile_width_sb = 30;
  uint64_t b = 0;
  struct Case { uint32_t buffer; uint64_t lines; };
  const Case cases[] = {{0, 1020}, {1, 2040}, {2, 60}, {3, 60}, {8, 18}, {9, 7}, {10, 5}, {11, 5}, {12, 270}, {18, 136}, {21, 241},
                        {22, 241}, {23, 137}, {24, 1}, {26, 1}, {33, 1}, {34, 1}, {36, 96}, {37, 69}};
  for (const Case& c : cases) {
    b = 0;
    CHECK(av1_buffer_size(c.buffer, p, &b) == XeHpgStatus::Ok);
    if (b != c.lines * 64) printf("  AVP buffer %u: %llu, expected %llu\n", c.buffer, static_cast<unsigned long long>(b),
                                  static_cast<unsigned long long>(c.lines * 64));
    CHECK(b == c.lines * 64);
  }
  // 10-bit with 128x128 superblocks: F = 15, H = 9; four tiles in two columns, T = 8.
  p.bit_depth = 10;
  p.sb128 = true;
  p.tile_width_sb = 8;
  p.tile_columns = 2;
  p.tiles = 4;
  CHECK(av1_buffer_size(27, p, &b) == XeHpgStatus::Ok && b == (9ull * 58 + 58) * 64);
  CHECK(av1_buffer_size(0, p, &b) == XeHpgStatus::Ok && b == 8ull * 15 * 9 * 64);
  CHECK(av1_buffer_size(12, p, &b) == XeHpgStatus::Ok && b == 8ull * 21 * 64);
  CHECK(av1_buffer_size(26, p, &b) == XeHpgStatus::Ok && b == 4ull * 64);
  CHECK(av1_buffer_size(9, p, &b) == XeHpgStatus::Ok && b == 14ull * 64);
  CHECK(av1_buffer_size(36, p, &b) == XeHpgStatus::Ok && b == 192ull * 64);
  // Rules.
  CHECK(av1_buffer_size(38, p, &b) == XeHpgStatus::BadArgument);
  Av1BufferParams q = p;
  q.bit_depth = 12;
  CHECK(av1_buffer_size(0, q, &b) == XeHpgStatus::BadArgument);
  q = p;
  q.tile_width_sb = 0;
  CHECK(av1_buffer_size(0, q, &b) == XeHpgStatus::BadArgument);
  q.tile_width_sb = 16;   // F = 15
  CHECK(av1_buffer_size(0, q, &b) == XeHpgStatus::BadArgument);
  q = p;
  q.tiles = 1;            // fewer tiles than columns
  CHECK(av1_buffer_size(0, q, &b) == XeHpgStatus::BadArgument);
  q.tiles = 2 * 9 + 1;    // more than columns x superblock rows
  CHECK(av1_buffer_size(0, q, &b) == XeHpgStatus::BadArgument);
  q = p;
  q.tile_columns = 0;
  CHECK(av1_buffer_size(0, q, &b) == XeHpgStatus::BadArgument);
  q = p;
  q.height = 0;
  CHECK(av1_buffer_size(0, q, &b) == XeHpgStatus::BadArgument);
}

void test_plans() {
  const VideoCodec mfx[4] = {VideoCodec::Avc, VideoCodec::Mpeg2, VideoCodec::Jpeg, VideoCodec::Vp8};
  for (VideoCodec c : mfx) {
    const VideoFramePlan p = video_frame_plan(c);
    CHECK(p.pipe == VideoPipe::Mfx && !p.vd_control && p.pipeline_flush == 0 && p.status_count == 3);
    CHECK(p.force_wakeup == ((1u << 25) | (1u << 24) | (1u << 9)));
  }
  const VideoFramePlan vp9 = video_frame_plan(VideoCodec::Vp9);
  CHECK(vp9.pipe == VideoPipe::Hcp && vp9.vd_control && vp9.status_count == 2 && vp9.status[1] == vt::kHcpFrameCrc);
  CHECK(vp9.pipe_mode_header == vcmd::hcp_pipe_mode_select::kHeader);
  const VideoFramePlan av1 = video_frame_plan(VideoCodec::Av1);
  CHECK(av1.pipe == VideoPipe::Avp && av1.status_count == 1 && av1.pipe_mode_dwords == 7);
}

}  // namespace

int main() {
  test_generated_tables();
  test_registers();
  test_plans();
  test_avc_frame();
  test_hevc_s2l_frame();
  test_av1_frame();
  test_rules();
  test_short_writer();
  test_status_decoding();
  test_avc_sizes();
  test_hevc_sizes();
  test_vp9_sizes();
  test_av1_sizes();
  if (g_failed != 0) {
    printf("IntelXeHpgVideoTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelXeHpgVideoTest: all passed\n");
  return 0;
}
