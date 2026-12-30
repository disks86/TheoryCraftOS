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

// GFX10.3 command building (docs/Hardware/AMD/Navi2x.md 11.6 to 11.9): buffer, image and sampler descriptors with the MALL bits, draw
// and dispatch packets, the barrier sequence with its GCR words and the non-power-of-two L2 rules, and the SQ thread-trace start and
// stop streams with the RB-harvest workaround. Every stream is split into packets and checked word by word, with the refusals.
#include <stdio.h>
#include <map>
#include <vector>
#include "FakeAmdNavi2xPm4.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xBarrier.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xCpPackets.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xDescriptors.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xDraw.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xRenderTarget.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xThreadTrace.hpp"

using namespace hardware::amd_navi2x;
using hardware::amd_core::AmdCorePm4Writer;
using hardware::amd_core::CpGeneration;
using navi2xtest::Packet;
namespace en = hardware::amd_navi2x::pipe::en;
namespace op = hardware::amd_navi2x::cp_packet;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

struct Stream {
  uint32_t words[1024] = {};
  AmdCorePm4Writer w{ArrayView<uint32_t>(words, 1024), CpGeneration::kGfx10};
  std::vector<Packet> packets() const {
    std::vector<Packet> p;
    if (!navi2xtest::split_packets(words, w.written(), &p)) p.clear();
    return p;
  }
};

void test_buffer_descriptor() {
  BufferDescriptor d;
  d.address = 0x0000123456789ABCull;
  d.stride = 16;
  d.num_records = 1000;
  d.format = 0x4D;
  d.llc_noalloc = llc_noalloc(true, true);
  d.oob_select = 3;
  uint32_t w[4] = {};
  CHECK(pack_buffer_descriptor(d, ArrayView<uint32_t>(w, 4)));
  CHECK_EQ(w[0], 0x56789ABC);
  CHECK_EQ(w[1], 0x1234 | 16u << 16);
  CHECK_EQ(w[2], 1000);
  CHECK_EQ(w[3] & 0xFFF, 4 | 5u << 3 | 6u << 6 | 7u << 9);
  CHECK_EQ(w[3] >> 12 & 0x7F, 0x4D);
  CHECK_EQ(w[3] >> 24 & 1, 1);         // RESOURCE_LEVEL
  CHECK_EQ(w[3] >> 26 & 3, 3);         // LLC_NOALLOC
  CHECK_EQ(w[3] >> 28 & 3, 3);         // OOB_SELECT
  CHECK_EQ(w[3] >> 30, 0);             // TYPE buffer
  BufferDescriptor bad = d;
  bad.address = 1ull << 48;
  CHECK(!pack_buffer_descriptor(bad, ArrayView<uint32_t>(w, 4)));
  bad = d;
  bad.stride = 1u << 14;
  CHECK(!pack_buffer_descriptor(bad, ArrayView<uint32_t>(w, 4)));
  bad = d;
  bad.llc_noalloc = 4;
  CHECK(!pack_buffer_descriptor(bad, ArrayView<uint32_t>(w, 4)));
  bad = d;
  bad.dst_sel[0] = 2;   // reserved select
  CHECK(!pack_buffer_descriptor(bad, ArrayView<uint32_t>(w, 4)));
  CHECK(!pack_buffer_descriptor(d, ArrayView<uint32_t>(w, 3)));
}

void test_image_descriptor() {
  ImageDescriptor d;
  d.address = 0x0000AB1234567800ull;
  d.width = 1920;
  d.height = 1080;
  d.format = 0x38;
  d.sw_mode = 27;
  d.big_page = true;
  d.llc_noalloc = 1;
  d.write_compress_enable = true;
  d.compression_en = true;
  d.meta_address = 0x0000001122334400ull;
  uint32_t w[8] = {};
  CHECK(pack_image_descriptor(Chip::kNavi21, d, true, ArrayView<uint32_t>(w, 8)));
  CHECK_EQ(w[0], 0x12345678);
  CHECK_EQ(w[1] & 0xFF, 0xAB);
  CHECK_EQ(w[1] >> 20 & 0x1FF, 0x38);
  CHECK_EQ((w[1] >> 30) | (w[2] & 0xFFF) << 2, 1919);
  CHECK_EQ(w[2] >> 14 & 0x3FFF, 1079);
  CHECK_EQ(w[2] >> 31, 1);
  CHECK_EQ(w[3] >> 20 & 0x1F, 27);
  CHECK_EQ(w[3] >> 28, static_cast<uint32_t>(ImageType::k2d));
  CHECK_EQ(w[5] >> 31, 1);            // BIG_PAGE
  CHECK_EQ(w[6] >> 8 & 3, 1);         // LLC_NOALLOC
  CHECK_EQ(w[6] >> 20 & 1, 1);        // WRITE_COMPRESS_ENABLE kept on Navi 21
  CHECK_EQ(w[6] >> 24, 0x44);         // META_DATA_ADDRESS [15:8]
  CHECK_EQ(w[7], 0x00112233);         // META_DATA_ADDRESS [47:16]
  // Navi 23, Van Gogh, Rembrandt: no write compression in a read descriptor; a storage descriptor keeps it.
  CHECK(pack_image_descriptor(Chip::kNavi23, d, true, ArrayView<uint32_t>(w, 8)));
  CHECK_EQ(w[6] >> 20 & 1, 0);
  CHECK(pack_image_descriptor(Chip::kRembrandt, d, false, ArrayView<uint32_t>(w, 8)));
  CHECK_EQ(w[6] >> 20 & 1, 1);
  // Linear pitch: (pitch - 1) in DEPTH plus PITCH_MSB.
  ImageDescriptor lin = d;
  lin.linear_pitch = 9000;
  CHECK(pack_image_descriptor(Chip::kNavi22, lin, false, ArrayView<uint32_t>(w, 8)));
  CHECK_EQ(w[4] & 0x1FFF, 8999 & 0x1FFF);
  CHECK_EQ(w[4] >> 13 & 1, 8999 >> 13);
  // Refusals.
  ImageDescriptor bad = d;
  bad.address += 0x80;
  CHECK(!pack_image_descriptor(Chip::kNavi21, bad, true, ArrayView<uint32_t>(w, 8)));
  bad = d;
  bad.width = 16385;
  CHECK(!pack_image_descriptor(Chip::kNavi21, bad, true, ArrayView<uint32_t>(w, 8)));
  bad = d;
  bad.height = 0;
  CHECK(!pack_image_descriptor(Chip::kNavi21, bad, true, ArrayView<uint32_t>(w, 8)));
  bad = d;
  bad.tile_swizzle = 0x08;   // overlaps the address bits (0x78)
  CHECK(!pack_image_descriptor(Chip::kNavi21, bad, true, ArrayView<uint32_t>(w, 8)));
  bad = lin;
  bad.depth_field = 1;
  CHECK(!pack_image_descriptor(Chip::kNavi21, bad, true, ArrayView<uint32_t>(w, 8)));
  bad = d;
  bad.meta_address = 0x10;
  CHECK(!pack_image_descriptor(Chip::kNavi21, bad, true, ArrayView<uint32_t>(w, 8)));
  CHECK(!pack_image_descriptor(Chip::kNavi21, d, true, ArrayView<uint32_t>(w, 7)));
}

void test_sampler_descriptor() {
  SamplerDescriptor s;
  s.clamp_x = 2;
  s.max_aniso_ratio = 4;
  s.max_lod = 0xFFF;
  s.border_color_ptr = 0x123;
  s.border_color_type = 3;
  uint32_t w[4] = {};
  CHECK(pack_sampler_descriptor(s, ArrayView<uint32_t>(w, 4)));
  CHECK_EQ(w[0] & 7, 2);
  CHECK(w[1] != 0);
  CHECK_EQ(w[3] >> 30, 3);
  SamplerDescriptor bad = s;
  bad.clamp_x = 8;
  CHECK(!pack_sampler_descriptor(bad, ArrayView<uint32_t>(w, 4)));
  bad = s;
  bad.border_color_ptr = 0x1000;
  CHECK(!pack_sampler_descriptor(bad, ArrayView<uint32_t>(w, 4)));
}

void test_draw_packets() {
  Stream s;
  emit_primitive_type(s.w, kUconfigRegIndexFeature, 4);
  emit_index_type(s.w, kUconfigRegIndexFeature, 1);
  emit_index_type(s.w, kUconfigRegIndexFeature - 1, 1);   // old microcode: plain SET_UCONFIG_REG
  emit_index_base(s.w, 0x1000);
  emit_draw_index_2(s.w, 300, 0x2000, 300, false);
  emit_draw_index_auto(s.w, 3, false);
  CHECK(s.w.ok());
  const std::vector<Packet> p = s.packets();
  CHECK_EQ(p.size(), 6);
  if (p.size() == 6) {
    CHECK_EQ(p[0].opcode, op::kSetUconfigRegIndex);
    CHECK_EQ(p[0].body[0], (pipe::kVgtPrimitiveType.word() - op::kSetUconfigRegStart) | 1u << 28);
    CHECK_EQ(p[0].body[1], 4);
    CHECK_EQ(p[1].opcode, op::kSetUconfigRegIndex);
    CHECK_EQ(p[1].body[0] >> 28, 2);
    CHECK_EQ(p[2].opcode, op::kSetUconfigReg);
    CHECK_EQ(p[3].body.size(), 2);
    CHECK_EQ(p[4].opcode, op::kDrawIndex2);
    CHECK_EQ(p[4].body[0], 300);
    CHECK_EQ(p[4].body[1], 0x2000);
    CHECK_EQ(p[4].body[3], 300);
    CHECK_EQ(p[5].opcode, op::kDrawIndexAuto);
    CHECK_EQ(p[5].body[0], 3);
  }
  // Multi-draw with a count buffer and the draw id.
  Stream m;
  IndirectMultiDraw md;
  md.draw.indexed = true;
  md.draw.data_offset = 64;
  md.draw.base_vertex_reg = 0x10;
  md.draw.start_instance_reg = 0x11;
  md.draw_id_reg = 0x12;
  md.draw_index_enable = true;
  md.count_indirect = true;
  md.count_address = 0x9000;
  md.max_draws = 7;
  md.stride = 20;
  emit_draw_indirect_multi(m.w, md);
  CHECK(m.w.ok());
  const std::vector<Packet> mp = m.packets();
  CHECK_EQ(mp.size(), 1);
  if (mp.size() == 1) {
    CHECK_EQ(mp[0].opcode, op::kDrawIndexIndirectMulti);
    CHECK_EQ(mp[0].body[3], 0x12u | 1u << 30 | 1u << 31);
    CHECK_EQ(mp[0].body[4], 7);
    CHECK_EQ(mp[0].body[5], 0x9000);
    CHECK_EQ(mp[0].body[7], 20);
  }
  IndirectMultiDraw bad = md;
  bad.count_address = 0x9002;
  Stream b;
  emit_draw_indirect_multi(b.w, bad);
  CHECK(!b.w.ok());
  CHECK_EQ(b.w.written(), 0);
  Stream b2;
  emit_draw_index_2(b2.w, 1, 0x2001, 1, false);   // odd index address
  CHECK(!b2.w.ok());
  Stream b3;
  emit_set_uconfig_reg_index(b3.w, pipe::kPaClVrsCntl, 1, 0);   // a context register
  CHECK(!b3.w.ok());
  // Event indices.
  CHECK_EQ(event_write_index(en::VgtEventType::kCsPartialFlush), 4);
  CHECK_EQ(event_write_index(en::VgtEventType::kZpassDone), 1);
  CHECK_EQ(*release_mem_event_index(en::VgtEventType::kBottomOfPipeTs), 5);
  CHECK_EQ(*release_mem_event_index(en::VgtEventType::kCsDone), 6);
  CHECK(!release_mem_event_index(en::VgtEventType::kCsPartialFlush));
  CHECK_EQ(pipe::kVgtDrawPayloadCntl_EnVrsRate.take(vgt_draw_payload_cntl(false, false, false)), 1);
  Stream d;
  DispatchFlags f;
  f.wave32 = true;
  emit_dispatch_direct(d.w, 4, 2, 1, f, true);
  const std::vector<Packet> dp = d.packets();
  CHECK_EQ(dp.size(), 1);
  if (dp.size() == 1) {
    CHECK_EQ(dp[0].opcode, op::kDispatchDirect);
    CHECK(dp[0].compute);
    CHECK_EQ(dp[0].body[0], 4);
    CHECK_EQ(dp[0].body[3], dispatch_initiator(f));
  }
}

void test_gcr() {
  // The RELEASE_MEM positions of each ACQUIRE_MEM bit.
  CHECK_EQ(release_mem_gcr(gcr::kGlmWb), 1u << 12);
  CHECK_EQ(release_mem_gcr(gcr::kGlmInv), 1u << 13);
  CHECK_EQ(release_mem_gcr(gcr::kGlvInv), 1u << 14);
  CHECK_EQ(release_mem_gcr(gcr::kGl1Inv), 1u << 15);
  CHECK_EQ(release_mem_gcr(gcr::kGl2Us), 1u << 16);
  CHECK_EQ(release_mem_gcr(gcr::kGl2RangeMask), 3u << 17);
  CHECK_EQ(release_mem_gcr(gcr::kGl2Discard), 1u << 19);
  CHECK_EQ(release_mem_gcr(gcr::kGl2Inv), 1u << 20);
  CHECK_EQ(release_mem_gcr(gcr::kGl2Wb), 1u << 21);
  CHECK_EQ(release_mem_gcr(gcr::kSeqMask), 3u << 22);
  CHECK_EQ(release_mem_gcr(gcr::kGliInvMask | gcr::kGlkInv | gcr::kGlkWb), 0);
  BarrierRequest r;
  r.inv_vector = true;
  r.inv_l2 = true;
  CHECK_EQ(barrier_gcr(r), gcr::kGlvInv | gcr::kGl1Inv | gcr::kGl2Inv | gcr::kGl2Wb | gcr::kGlmInv | gcr::kGlmWb);
}

void test_barrier_cb_flush() {
  Stream s;
  BarrierRequest r;
  r.flush_cb = true;
  r.inv_vector = true;
  r.inv_icache = true;
  const BarrierCounter counter{0x100000, 7};
  CHECK(emit_barrier(s.w, r, &counter));
  const std::vector<Packet> p = s.packets();
  CHECK_EQ(p.size(), 4);
  if (p.size() == 4) {
    CHECK_EQ(p[0].opcode, op::kEventWrite);
    CHECK_EQ(p[0].body[0] & 0x3F, en::VgtEventType::kFlushAndInvCbMeta);
    CHECK_EQ(p[1].opcode, op::kReleaseMem);
    CHECK_EQ(p[1].body.size(), 7);
    CHECK_EQ(p[1].body[0] & 0x3F, en::VgtEventType::kFlushAndInvCbDataTs);
    CHECK_EQ(p[1].body[0] >> 8 & 0xF, 5);
    CHECK_EQ(p[1].body[0] & (1u << 14 | 1u << 15), 1u << 14 | 1u << 15);   // GLV_INV, GL1_INV moved to the release
    CHECK_EQ(p[1].body[0] >> 22 & 3, 1);                                    // SEQ forward
    CHECK_EQ(p[1].body[1] >> 29, 1);                                        // DATA_SEL 32 bit
    CHECK_EQ(p[1].body[1] >> 24 & 7, 3);                                    // INT_SEL after confirm
    CHECK_EQ(p[1].body[2], 0x100000);
    CHECK_EQ(p[1].body[4], 7);
    CHECK_EQ(p[2].opcode, op::kWaitRegMem);
    CHECK_EQ(p[2].body[1], 0x100000);
    CHECK_EQ(p[2].body[3], 7);
    CHECK_EQ(p[2].body[0] & 7, 3);                                          // equal
    CHECK_EQ(p[3].opcode, op::kAcquireMem);                                 // the instruction cache stays for ACQUIRE_MEM
    CHECK_EQ(p[3].body.size(), 7);
    CHECK_EQ(p[3].body[1], 0xFFFFFFFF);
    CHECK_EQ(p[3].body[2], 0xFF);
    CHECK_EQ(p[3].body[5], 0x0A);
    CHECK_EQ(p[3].body[6], gcr::kGliInvAll);
  }
}

void test_barrier_cb_db_and_waits() {
  Stream s;
  BarrierRequest r;
  r.flush_cb = r.flush_db = true;
  const BarrierCounter counter{0x2000, 1};
  CHECK(emit_barrier(s.w, r, &counter));
  std::vector<Packet> p = s.packets();
  CHECK_EQ(p.size(), 2);
  if (p.size() == 2) CHECK_EQ(p[0].body[0] & 0x3F, en::VgtEventType::kCacheFlushAndInvTsEvent);
  // No end-of-pipe work: partial flushes, then PFP_SYNC_ME when only the PFP must wait.
  Stream w;
  BarrierRequest waits;
  waits.wait_ps = waits.wait_cs = true;
  waits.pfp_wait = true;
  CHECK(emit_barrier(w.w, waits, nullptr));
  p = w.packets();
  CHECK_EQ(p.size(), 3);
  if (p.size() == 3) {
    CHECK_EQ(p[0].body[0], en::VgtEventType::kPsPartialFlush | 4u << 8);
    CHECK_EQ(p[1].body[0], en::VgtEventType::kCsPartialFlush | 4u << 8);
    CHECK_EQ(p[2].opcode, op::kPfpSyncMe);
  }
  // The PFP engine select on ACQUIRE_MEM.
  Stream a;
  BarrierRequest inv;
  inv.inv_scalar = true;
  inv.pfp_wait = true;
  CHECK(emit_barrier(a.w, inv, nullptr));
  p = a.packets();
  CHECK_EQ(p.size(), 1);
  if (p.size() == 1) {
    CHECK_EQ(p[0].opcode, op::kAcquireMem);
    CHECK_EQ(p[0].body[0] >> 31, 1);
    CHECK_EQ(p[0].body[6], gcr::kGlkInv | gcr::kGl1Inv);
  }
  // Refusals: an end-of-pipe event without a counter or with an unaligned one, CB flush on a compute queue.
  Stream f1;
  BarrierRequest cb;
  cb.flush_cb = true;
  CHECK(!emit_barrier(f1.w, cb, nullptr));
  CHECK_EQ(f1.w.written(), 0);
  Stream f2;
  const BarrierCounter odd{0x2002, 0};
  CHECK(!emit_barrier(f2.w, cb, &odd));
  Stream f3;
  cb.compute_queue = true;
  CHECK(!emit_barrier(f3.w, cb, &counter));
  // No room.
  uint32_t small[6] = {};
  AmdCorePm4Writer tight(ArrayView<uint32_t>(small, 6), CpGeneration::kGfx10);
  BarrierRequest bop;
  bop.bottom_of_pipe = true;
  bop.inv_l2 = true;
  CHECK(!emit_barrier(tight, bop, &counter));
}

void test_non_pow2_tcc() {
  CHECK_EQ(enabled_tccs(16, 0), 16);
  CHECK_EQ(enabled_tccs(16, 0x3), 14);
  CHECK_EQ(enabled_tccs(16, 0x30000), 16);   // bits above the TCC count are ignored
  CHECK(tcc_rb_non_coherent(12));
  CHECK(!tcc_rb_non_coherent(16));
  CHECK(!tcc_rb_non_coherent(0));
  BarrierRequest r;
  apply_transition(&r, Transition::kCbToShader, true, false, false);
  CHECK(r.flush_cb && r.inv_l2);
  BarrierRequest c;
  apply_transition(&c, Transition::kCbToShader, false, true, false);
  CHECK(c.flush_cb && !c.inv_l2 && c.inv_l2_metadata);
  BarrierRequest d;
  apply_transition(&d, Transition::kDbToShader, false, true, true);
  CHECK(d.flush_db && d.inv_l2);
  BarrierRequest e;
  apply_transition(&e, Transition::kBufferCrossEngine, true, false, false);
  CHECK(e.wb_l2);
  BarrierRequest g;
  apply_transition(&g, Transition::kBufferCrossEngine, false, false, false);
  CHECK(!g.wb_l2);
  CHECK(!l2_flush_skippable(true) && l2_flush_skippable(false));
  // Depth: bpe + samples + pipes > 8.
  CHECK(!depth_meta_pipe_misaligned(2, 2, 4, false));
  CHECK(depth_meta_pipe_misaligned(2, 3, 4, false));
  CHECK(depth_meta_pipe_misaligned(0, 0, 0, true));
  // Colour: min(samples, overlap) > max(0, samples - max compressed frags).
  CHECK(!color_meta_pipe_misaligned(2, 0, 4, 3, false));   // no samples
  CHECK(!color_meta_pipe_misaligned(2, 3, 4, 2, false));   // overlap 1: min(3, 1) = 1, not above max(0, 3 - 2) = 1
  CHECK(color_meta_pipe_misaligned(2, 3, 4, 3, false));    // min(3, 1) = 1 > max(0, 3 - 3) = 0
  CHECK(color_meta_pipe_misaligned(0, 0, 0, 0, true));
}

GfxTopology sqtt_topology(bool harvested) {
  GfxTopology t;
  t.shader_engines = 2;
  t.arrays_per_se = 2;
  t.rb_per_se = 4;
  t.active_rbs = harvested ? 6 : 8;
  t.active_sa_mask = 0x0F;
  t.active_wgp[0] = 0x1C;   // SE 0: first WGP 2
  t.active_wgp[1] = 0x1F;
  t.active_wgp[2] = 0;      // SE 1, SA 0 has none: SA 1
  t.active_wgp[3] = 0x03;
  return t;
}

SqttConfig sqtt_config() {
  SqttConfig c;
  c.se[0] = SqttSeBuffer{0x0000001000000000ull, 0x200000, 0x5000};
  c.se[1] = SqttSeBuffer{0x0000001000200000ull, 0x200000, 0x5010};
  c.idle_counter = BarrierCounter{0x6000, 3};
  return c;
}

void test_sqtt_start() {
  const GfxTopology t = sqtt_topology(false);
  const SqttConfig c = sqtt_config();
  const Optional<SqttSeRegisters> r = sqtt_se_registers(t, 0, c.se[0], true);
  CHECK(r);
  CHECK_EQ(pipe::kSqThreadTraceBuf0Size_Size.take(r->buf0_size), 0x200);
  CHECK_EQ(r->buf0_base, 0x01000000);
  CHECK_EQ(pipe::kSqThreadTraceMask_WgpSel.take(r->mask), 2);
  CHECK_EQ(pipe::kSqThreadTraceMask_SaSel.take(r->mask), 0);
  CHECK_EQ(pipe::kSqThreadTraceMask_WtypeInclude.take(r->mask), 0x7F);
  CHECK_EQ(pipe::kSqThreadTraceTokenMask_TokenExclude.take(r->token_mask), 3);
  CHECK_EQ(pipe::kSqThreadTraceTokenMask_RegInclude.take(r->token_mask), 0x3F);
  CHECK_EQ(pipe::kSqThreadTraceCtrl_Mode.take(r->ctrl), 1);
  CHECK_EQ(pipe::kSqThreadTraceCtrl_LowaterOffset.take(r->ctrl), 4);
  CHECK_EQ(pipe::kSqThreadTraceCtrl_AutoFlushMode.take(r->ctrl), 1);
  const Optional<SqttSeRegisters> r1 = sqtt_se_registers(t, 1, c.se[1], false);
  CHECK(r1);
  CHECK_EQ(pipe::kSqThreadTraceMask_SaSel.take(r1->mask), 1);
  CHECK_EQ(pipe::kSqThreadTraceTokenMask_TokenExclude.take(r1->token_mask), 3u | 4u | 32u | 256u);

  Stream s;
  CHECK(emit_sqtt_start(s.w, t, c));
  const std::vector<Packet> p = s.packets();
  CHECK_EQ(p.size(), 13);   // 2 x 6 + broadcast
  std::map<uint32_t, uint32_t> regs;
  navi2xtest::replay_registers(p, &regs);
  CHECK_EQ(regs[pipe::kGrbmGfxIndex.offset], kGrbmBroadcast);
  CHECK_EQ(regs[pipe::kSqThreadTraceBuf0Base.offset], 0x01000200);   // the last SE written
  if (p.size() == 13) {
    CHECK_EQ(p[0].body[1], 0x40000000u);              // SE 0, instance broadcast
    CHECK_EQ(p[6].body[1], 0x40010000u);              // SE 1
    CHECK_EQ(p[5].opcode, op::kSetConfigReg);         // SQ_THREAD_TRACE_CTRL last
    CHECK_EQ(p[5].body[0], pipe::kSqThreadTraceCtrl.word() - 0x2000u);
  }
  // A SE without CUs is skipped; a bad buffer on an active SE refuses.
  GfxTopology one = t;
  one.active_wgp[2] = one.active_wgp[3] = 0;
  Stream s1;
  CHECK(emit_sqtt_start(s1.w, one, c));
  CHECK_EQ(s1.packets().size(), 7);
  SqttConfig bad = c;
  bad.se[1].address += 0x800;
  Stream s2;
  CHECK(!emit_sqtt_start(s2.w, t, bad));
  bad = c;
  bad.se[0].size = 0;
  CHECK(!sqtt_se_registers(t, 0, bad.se[0], true));
  bad.se[0] = c.se[0];
  bad.se[0].size = 1ull << 40;   // above the SIZE field
  CHECK(!sqtt_se_registers(t, 0, bad.se[0], true));
}

void test_sqtt_stop() {
  const SqttConfig c = sqtt_config();
  // Navi 21: FINISH_DONE wait.
  Stream s;
  CHECK(emit_sqtt_stop(s.w, Chip::kNavi21, sqtt_topology(false), c));
  std::vector<Packet> p = s.packets();
  uint32_t waits = 0, copies = 0, releases = 0;
  for (const Packet& k : p) {
    waits += k.opcode == op::kWaitRegMem;
    copies += k.opcode == op::kCopyData;
    releases += k.opcode == op::kReleaseMem;
  }
  CHECK_EQ(waits, 4);      // FINISH_DONE and BUSY per SE
  CHECK_EQ(copies, 6);
  CHECK_EQ(releases, 0);
  bool first_copy = true;
  for (const Packet& k : p) {
    if (k.opcode != op::kCopyData || !first_copy) continue;
    first_copy = false;
    CHECK_EQ(k.body[0], 4u | 2u << 8 | 1u << 20);
    CHECK_EQ(k.body[1], pipe::kSqThreadTraceWptr.word());
    CHECK_EQ(k.body[3], 0x5000);
  }
  // Navi 23: an idle wait instead (one end-of-pipe RELEASE_MEM and its memory wait), BUSY waits only.
  Stream i;
  CHECK(emit_sqtt_stop(i.w, Chip::kNavi23, sqtt_topology(false), c));
  p = i.packets();
  waits = releases = 0;
  for (const Packet& k : p) {
    waits += k.opcode == op::kWaitRegMem;
    releases += k.opcode == op::kReleaseMem;
  }
  CHECK_EQ(releases, 1);
  CHECK_EQ(waits, 3);
  // Van Gogh only with harvested RBs.
  CHECK(rbs_harvested(sqtt_topology(true)));
  CHECK(!rbs_harvested(sqtt_topology(false)));
  Stream v;
  CHECK(emit_sqtt_stop(v.w, Chip::kVanGogh, sqtt_topology(true), c));
  releases = 0;
  for (const Packet& k : v.packets()) releases += k.opcode == op::kReleaseMem;
  CHECK_EQ(releases, 1);
  // Unaligned info record: refused.
  SqttConfig bad = c;
  bad.se[0].info_address = 0x5002;
  Stream b;
  CHECK(!emit_sqtt_stop(b.w, Chip::kNavi21, sqtt_topology(false), bad));
  CHECK_EQ(b.w.written(), 0);
}

void test_perfmon() {
  CHECK_EQ(pipe::kCpPerfmonCntl_PerfmonState.take(cp_perfmon_cntl_start()), en::CpPerfmonState::kCpPerfmonStateStartCounting);
  CHECK_EQ(cp_perfmon_cntl_stop(true), cp_perfmon_cntl_start());
  CHECK_EQ(pipe::kCpPerfmonCntl_PerfmonState.take(cp_perfmon_cntl_stop(false)), en::CpPerfmonState::kCpPerfmonStateStopCounting);
  CHECK_EQ(pipe::kCpPerfmonCntl_PerfmonState.take(cp_perfmon_cntl_teardown()), en::CpPerfmonState::kCpPerfmonStateDisableAndReset);
}

}  // namespace

// Section 16: the draw-time workarounds (SQ_NON_EVENT, instance packing, legacy-GS cut mode, CMASK image padding).
void test_draw_workarounds() {
  namespace pt = en::VgtDiPrimType;
  CHECK(primitive_restart_needs_sq_non_event(true, false));
  CHECK(!primitive_restart_needs_sq_non_event(true, true));
  CHECK(!primitive_restart_needs_sq_non_event(false, false));
  Stream s;
  emit_sq_non_event(s.w);
  CHECK(s.w.ok());
  const std::vector<Packet> p = s.packets();
  CHECK_EQ(p.size(), 1);
  if (p.size() == 1) {
    CHECK_EQ(p[0].opcode, op::kEventWrite);
    CHECK_EQ(p[0].body.size(), 1);
    if (p[0].body.size() == 1) CHECK_EQ(p[0].body[0], en::VgtEventType::kSqNonEvent);   // event index 0
  }

  for (uint32_t t = 0; t < 32; ++t) {
    const bool adj = t == pt::kDiPtLinelistAdj || t == pt::kDiPtLinestripAdj || t == pt::kDiPtTrilistAdj || t == pt::kDiPtTristripAdj;
    CHECK(is_adjacency_primitive(t) == adj);
  }
  CHECK(!is_adjacency_primitive(0xFFFFFFFFu));
  CHECK(draw_disables_instance_packing(true, pt::kDiPtTrilistAdj, 2, false));
  CHECK(draw_disables_instance_packing(true, pt::kDiPtLinestripAdj, 1, true));
  CHECK(!draw_disables_instance_packing(true, pt::kDiPtTrilistAdj, 1, false));   // one instance, direct
  CHECK(!draw_disables_instance_packing(false, pt::kDiPtTrilistAdj, 4, true));   // no query
  CHECK(!draw_disables_instance_packing(true, pt::kDiPtTrilist, 4, true));       // not adjacency
  // The bit lands in VGT_INDEX_TYPE [14] on both register paths.
  Stream ix;
  emit_index_type(ix.w, kUconfigRegIndexFeature, 1, true);
  emit_index_type(ix.w, kUconfigRegIndexFeature - 1, 2, true);
  CHECK(ix.w.ok());
  const std::vector<Packet> ip = ix.packets();
  CHECK_EQ(ip.size(), 2);
  if (ip.size() == 2 && ip[0].body.size() == 2 && ip[1].body.size() == 2) {
    CHECK_EQ(ip[0].body[1], 1u | 1u << 14);
    CHECK_EQ(ip[1].opcode, op::kSetUconfigReg);
    CHECK_EQ(ip[1].body[1], 2u | 1u << 14);
  }

  CHECK(legacy_gs_cut_mode_needs_vgt_flush(true, 0, true, 2));
  CHECK(!legacy_gs_cut_mode_needs_vgt_flush(true, 1, true, 1));
  CHECK(!legacy_gs_cut_mode_needs_vgt_flush(false, 0, true, 2));   // from NGG / no GS
  CHECK(!legacy_gs_cut_mode_needs_vgt_flush(true, 0, false, 2));

  constexpr uint64_t kFrag = 2ull << 20;
  Optional<uint64_t> b = cmask_image_allocation_bytes(0x100001, true, 27, kFrag);
  CHECK(b.has_value() && *b == kFrag);
  b = cmask_image_allocation_bytes(kFrag * 3, true, 27, kFrag);
  CHECK(b.has_value() && *b == kFrag * 3);
  b = cmask_image_allocation_bytes(0x100001, true, kCmaskImageSyncMicrocode, kFrag);   // new microcode: unchanged
  CHECK(b.has_value() && *b == 0x100001);
  b = cmask_image_allocation_bytes(0x100001, false, 0, kFrag);                         // no CMASK: unchanged
  CHECK(b.has_value() && *b == 0x100001);
  CHECK(!cmask_image_allocation_bytes(UINT64_MAX - 5, true, 0, kFrag).has_value());    // overflow refused
  CHECK(!cmask_image_allocation_bytes(0x1000, true, 0, 3 << 20).has_value());          // not a power of two
  CHECK(!cmask_image_allocation_bytes(0x1000, true, 0, 0).has_value());
}

// SET_PREDICATION and the task / mesh dispatches (11.7, 11.1, 16; layouts of Navi3x.Commands.md): the words, the 32-bit predication gate
// of ME feature 32, and the zero-count rule of old MEC microcode.
static void test_predication_and_taskmesh() {
  CpFirmwareVersions old_me;
  old_me.me_feature = 31;
  CpFirmwareVersions new_me;
  new_me.me_feature = 32;
  {
    Stream s;
    Predication p;
    p.op = PredicationOp::kZpass;
    p.address = 0x0000123456789AB0ull;
    p.draw_if_visible = true;
    p.no_wait = true;
    emit_set_predication(s.w, p, old_me);
    p.continue_set = true;
    p.address += 0x10;
    emit_set_predication(s.w, p, old_me);
    Predication b32;
    b32.op = PredicationOp::kBool32;
    b32.address = 0x4000;
    b32.draw_if_visible = false;
    emit_set_predication(s.w, b32, new_me);
    emit_set_predication(s.w, Predication{}, old_me);   // clear: no address
    CHECK(s.w.ok());
    const std::vector<Packet> pk = s.packets();
    CHECK_EQ(pk.size(), 4);
    if (pk.size() == 4) {
      CHECK_EQ(pk[0].opcode, op::kSetPredication);
      CHECK(!pk[0].compute);
      CHECK_EQ(pk[0].body.size(), 3);
      CHECK_EQ(pk[0].body[0], 1u << 8 | 1u << 12 | 1u << 16);
      CHECK_EQ(pk[0].body[1], 0x56789AB0);
      CHECK_EQ(pk[0].body[2], 0x1234);
      CHECK_EQ(pk[1].body[0], 1u << 8 | 1u << 12 | 1u << 16 | 1u << 31);
      CHECK_EQ(pk[1].body[1], 0x56789AC0);
      CHECK_EQ(pk[2].body[0], 4u << 16);
      CHECK_EQ(pk[2].body[1], 0x4000);
      CHECK_EQ(pk[3].body[0], 1u << 8);   // PRED_OP 0 (clear) keeps the default PRED_BOOL
      CHECK_EQ(pk[3].body[1], 0);
      CHECK_EQ(pk[3].body[2], 0);
    }
    // Refusals: 32-bit predication on ME feature 31, a 64-bit boolean accepted there, misaligned and out-of-range addresses, CONTINUE
    // with a clear, an unknown op.
    const auto refused = [](const Predication& q, const CpFirmwareVersions& v) {
      Stream r;
      emit_set_predication(r.w, q, v);
      return !r.w.ok() && r.w.written() == 0;
    };
    CHECK(refused(b32, old_me));
    Predication b64 = b32;
    b64.op = PredicationOp::kBool64;
    CHECK(!refused(b64, old_me));
    Predication q = b64;
    q.address = 0x4008;
    CHECK(refused(q, new_me));
    q.address = 1ull << 48;
    CHECK(refused(q, new_me));
    Predication c;
    c.continue_set = true;
    CHECK(refused(c, new_me));
    Predication u = b64;
    u.op = static_cast<PredicationOp>(5);
    CHECK(refused(u, new_me));
  }
  {
    // Graphics side and the direct ACE dispatch: the ring-entry register on both.
    Stream g;
    TaskMeshGfx mesh;
    mesh.xyz_dim_reg = 0x24;
    mesh.ring_entry_reg = 0x26;
    mesh.xyz_dim_enable = true;
    mesh.linear_dispatch = true;
    mesh.draw_initiator = draw_initiator_auto(false);
    emit_dispatch_taskmesh_gfx(g.w, mesh);
    DispatchFlags f;
    f.wave32 = true;
    Stream a;
    emit_dispatch_taskmesh_direct_ace(a.w, 8, 4, 2, f, 0x26);
    CHECK(g.w.ok() && a.w.ok());
    const std::vector<Packet> gp = g.packets(), ap = a.packets();
    CHECK_EQ(gp.size(), 1);
    CHECK_EQ(ap.size(), 1);
    if (gp.size() == 1 && ap.size() == 1) {
      CHECK_EQ(gp[0].opcode, kDispatchTaskmeshGfx);
      CHECK(!gp[0].compute);
      CHECK_EQ(gp[0].body.size(), 3);
      CHECK_EQ(gp[0].body[0], 0x24u | 0x26u << 16);
      CHECK_EQ(gp[0].body[1], 1u << 28 | 1u << 30);
      CHECK_EQ(gp[0].body[2], draw_initiator_auto(false));
      CHECK_EQ(ap[0].opcode, kDispatchTaskmeshDirectAce);
      CHECK(ap[0].compute);
      CHECK_EQ(ap[0].body.size(), 5);
      CHECK_EQ(ap[0].body[0], 8);
      CHECK_EQ(ap[0].body[2], 2);
      CHECK_EQ(ap[0].body[3], dispatch_initiator(f));
      CHECK_EQ(ap[0].body[4], 0x26);
    }
    Stream bad;
    TaskMeshGfx far = mesh;
    far.ring_entry_reg = 0x400;   // past the SH register range
    emit_dispatch_taskmesh_gfx(bad.w, far);
    CHECK(!bad.w.ok());
    Stream bad2;
    emit_dispatch_taskmesh_direct_ace(bad2.w, 1, 1, 1, f, 0x400);
    CHECK(!bad2.w.ok() && bad2.w.written() == 0);
  }
  {
    // The indirect multi ACE dispatch with a count buffer, the dispatch index and the dimensions.
    TaskMeshIndirectAce d;
    d.data_address = 0x0000000180000040ull;
    d.ring_entry_reg = 0x26;
    d.dispatch_index_enable = true;
    d.dispatch_index_reg = 0x28;
    d.xyz_dim_enable = true;
    d.xyz_dim_reg = 0x24;
    d.count = 16;
    d.count_indirect = true;
    d.count_address = 0x0000000180001000ull;
    d.stride = 16;
    d.thread_trace_marker = true;
    Stream s;
    emit_dispatch_taskmesh_indirect_multi_ace(s.w, d, true);
    CHECK(s.w.ok());
    const std::vector<Packet> p = s.packets();
    CHECK_EQ(p.size(), 1);
    if (p.size() == 1) {
      CHECK_EQ(p[0].opcode, kDispatchTaskmeshIndirectMultiAce);
      CHECK(p[0].compute);
      CHECK_EQ(p[0].body.size(), 10);
      CHECK_EQ(p[0].body[0], 0x80000040);
      CHECK_EQ(p[0].body[1], 1);
      CHECK_EQ(p[0].body[2], 0x26);
      CHECK_EQ(p[0].body[3], 1u | 1u << 1 | 1u << 2 | 1u << 3 | 0x28u << 16);
      CHECK_EQ(p[0].body[4], 0x24);
      CHECK_EQ(p[0].body[5], 16);
      CHECK_EQ(p[0].body[6], 0x80001000);
      CHECK_EQ(p[0].body[7], 1);
      CHECK_EQ(p[0].body[8], 16);
      CHECK_EQ(p[0].body[9], dispatch_initiator(d.flags));
    }
    // Without a count buffer the count address words are 0.
    TaskMeshIndirectAce direct = d;
    direct.count_indirect = false;
    direct.count_address = 0x3;   // ignored without COUNT_INDIRECT
    Stream s2;
    emit_dispatch_taskmesh_indirect_multi_ace(s2.w, direct, false);
    const std::vector<Packet> p2 = s2.packets();
    CHECK(s2.w.ok() && p2.size() == 1);
    if (p2.size() == 1) {
      CHECK_EQ(p2[0].body[3] & 2, 0);
      CHECK_EQ(p2[0].body[6], 0);
      CHECK_EQ(p2[0].body[7], 0);
    }
    // 16: the zero-count rule on old MEC microcode, and its gate per chip.
    CHECK(taskmesh_indirect_plan(true, true, 0) == TaskMeshPlan::kEmit);
    CHECK(taskmesh_indirect_plan(true, false, 0) == TaskMeshPlan::kEmit);
    CHECK(taskmesh_indirect_plan(false, false, 0) == TaskMeshPlan::kSkip);
    CHECK(taskmesh_indirect_plan(false, false, 3) == TaskMeshPlan::kEmit);
    CHECK(taskmesh_indirect_plan(false, true, 3) == TaskMeshPlan::kRefuse);
    CHECK(!taskmesh_zero_count_safe(Chip::kNavi21, 99) && taskmesh_zero_count_safe(Chip::kNavi21, 100));
    CHECK(!taskmesh_zero_count_safe(Chip::kRaphael, 17) && taskmesh_zero_count_safe(Chip::kRaphael, 18));
    const auto refused = [](const TaskMeshIndirectAce& q, bool safe) {
      Stream r;
      emit_dispatch_taskmesh_indirect_multi_ace(r.w, q, safe);
      return !r.w.ok() && r.w.written() == 0;
    };
    CHECK(refused(d, false));                 // a count read from memory on old microcode
    TaskMeshIndirectAce zero = direct;
    zero.count = 0;
    CHECK(refused(zero, false));              // kSkip: nothing is written
    CHECK(!refused(zero, true));
    TaskMeshIndirectAce q = d;
    q.data_address = 0x1002;
    CHECK(refused(q, true));
    q = d;
    q.count_address = 0x1001;
    CHECK(refused(q, true));
    q = d;
    q.count_address = 1ull << 48;
    CHECK(refused(q, true));
    q = d;
    q.stride = 0;
    CHECK(refused(q, true));
    q = d;
    q.stride = 6;
    CHECK(refused(q, true));
    q = d;
    q.dispatch_index_reg = 0x400;
    CHECK(refused(q, true));
    q = d;
    q.xyz_dim_reg = 0x400;
    CHECK(refused(q, true));
  }
}

int main() {
  test_buffer_descriptor();
  test_image_descriptor();
  test_sampler_descriptor();
  test_draw_packets();
  test_gcr();
  test_barrier_cb_flush();
  test_barrier_cb_db_and_waits();
  test_non_pow2_tcc();
  test_sqtt_start();
  test_sqtt_stop();
  test_perfmon();
  test_draw_workarounds();
  test_predication_and_taskmesh();
  if (g_failed) {
    printf("AmdNavi2xCommandTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdNavi2xCommandTest: all passed\n");
  return 0;
}
