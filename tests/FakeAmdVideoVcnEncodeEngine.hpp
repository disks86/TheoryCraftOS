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

// A model of a VCN encoder for the host tests of the VCN encode sessions (AmdVideoVcnSession) and the device over them: the ring front end of
// a VCN encode ring or VCN 4+ unified ring (docs/Hardware/AMD/VideoCodecs.md 10.5: NO_OP 0, END 1, IB 2 with vmid, lo, hi, dwords, FENCE 3
// with lo, hi, sequence, TRAP 4), the unified wrapper of 10.7 (signature {0x10, 0x30000002, checksum, n} with its checksum, engine info
// {0x10, 0x30000001, 2, bytes}), and the firmware's reading of an encode task (10.6, VideoCodecs.EncodeCommands.md parts 1 and 3): packets
// `[size in bytes][id][payload]` with the parameter identifiers of each generation (RENCODE_IB_PARAM_* on VCN 1, RENCODE_V2_* from VCN 2,
// V4 and V5 on top), the task size of task info (the bytes from the task-info packet to the end), and these fields:
//   session info: version 2, session address hi, lo 3, 4; session init: standard 2, aligned width 3, height 4, padding 5, 6;
//   slice header: template dwords 2..17 (MSB first), then 16 pairs (instruction, bits) from dword 18;
//   encode params: picture type 2, luma hi, lo 4, 5, chroma 6, 7, luma pitch 8, chroma pitch 9, reference 11 and reconstructed 12
//     (VCN 5: reconstructed 11, the reference in the H.264 params' ref_list0[0] at dword 7 with the count at 39);
//   context: VCN 1-4 address 2, 3, luma pitch 5, chroma pitch 6, count 7, slot i luma / chroma offsets at 8 + 2i, 9 + 2i (VCN 4: 8 + 4i,
//     9 + 4i); VCN 5 address 2, 3, count 4, luma pitch 7, chroma pitch 10, and the offsets in the override packet (2 + 3i, 3 + 3i);
//   rate control per picture: qp 2 (VCN 1-4), qp_i 2 and qp_p 3 (VCN 5); bitstream: address 3, 4, size 5, offset 6; feedback: address 3, 4.
// Every number here is written out from the document, independently of the code under test.
//
// The stand-in firmware codes the session's standard (session init dword 2: 1 H.264, 0 H.265, 2 AV1 from VCN 4).
//
// H.264 (CAVLC) is coded as an encoder that only knows two macroblock types: a P picture's macroblock that equals the
// same macroblock of the reference picture (the reconstruction in the reference slot) is skipped, every other macroblock is I_PCM (its
// samples as they are). Its NAL unit is the start code, then the template's bits with first_mb_in_slice (ue 0) and slice_qp_delta (se of the
// picture's quantiser - 26) put in where the instructions say, the slice data and the trailing bits, with emulation prevention after the NAL
// header byte. The picture's reconstruction goes into the reconstructed slot. A decoder reproduces the input exactly while the deblocking
// filter changes nothing (QP below 32: the filter's thresholds are 0 on the PCM and skipped edges). After the task it writes the feedback
// (dword 1 = 1, dword 6 = the bytes written, dword 8 = 0).
//
// H.265 is coded with CABAC (ITU-T H.265 9.3, the context tables of the CPU decoder's H265CabacInit.inc) for the stream the session's
// parameter sets describe (coding tree blocks of 64, every coding unit 8 x 8, transform hierarchy depth 4, no SAO, no cu_qp_delta, five
// merge candidates). Every coding unit of an I picture is intra 2Nx2N with the planar or the DC mode (the closer of the two, sent as a
// most probable mode of 8.4.2) and chroma mode 4, one 8 x 8 luma and two 4 x 4 chroma transform blocks: the residual transformed and quantised
// (rounding), coded with residual_coding() of 7.3.8.11 in the diagonal scan, and reconstructed as a decoder does (the prediction of
// 8.4.4.2 with its filters, the scaling of 8.6.2 and the inverse transform of 8.6.4.2 worked out exactly). A P
// picture's coding unit is skipped (merge candidate 0: the reference's block, no residual) when that is as close to the source as the
// intra coding, otherwise coded intra. The header is the template with first_slice_segment_in_pic_flag = 1 (FIRST_SLICE), nothing for
// SLICE_SEGMENT and DEPENDENT_SLICE_END (the first segment), se(QP - 26) for SLICE_QP_DELTA; then byte_alignment() and the slice data.
// The reconstruction (before the in-loop filters) goes into the reconstructed slot; a decoder's pictures are within a small error of the
// source (its deblocking smooths the 8 x 8 edges).
//
// AV1 (VCN 4 and 5; VideoCodecs.EncodeCommands.md parts 1 and 3) reads these packets besides the common ones: spec misc AV1 (0x00300001:
// palette 2, mv precision 3, cdef mode 4, disable_cdf_update 5 (VCN 5: 40), disable_frame_end_update_cdf 6 (41), VCN 4 num_of_tiles 7), the bitstream
// instructions (VCN 4 0x00300002, VCN 5 0x00300003), the CDF default table (0x19: use_cdf_default 2, the buffer address lo 3 / hi 4 on VCN
// 4, hi 3 / lo 4 on VCN 5), on VCN 5 the tile configuration (0x00300002: columns 2, rows 3, widths 4.., heights 6.., groups 22, starts 23..,
// ends 55.., mode 87, tile id 88, size bytes 89) and the AV1 encode params (0x00300004: ref_frames 2..8, lsm index 9, 10, order hint 11);
// the reconstructed-picture slots' CDF / CDEF context offsets are context dwords 10 + 4i / 11 + 4i (VCN 4) and 17 + 15i / 18 + 15i (VCN 5).
// The instruction stream is [size][instruction] (COPY: [size][1][bits][the bits, MSB first]; OBU_START: [12][2][start type]) up to END.
// It is played the way the firmware does: COPY bits go into the open OBU, OBU_START opens one, OBU_SIZE ends its header (which must be
// whole bytes), OBU_END writes the header, the leb128 size and the payload (a frame header OBU gets its trailing bits), and each syntax
// group the firmware owns is written where its instruction stands, from what the stand-in coder chose: tile_info() (VCN 4: uniform, the
// fewest tiles; VCN 5 writes context_update_tile_id only), quantization_params() (VCN 4) or base_q_idx (VCN 5) from the per-picture
// quantiser, delta_q_present 0, no delta_lf, loop filter levels 0 with sharpness 0 and no deltas, no CDEF (the sequence has none),
// tx_mode_select 0, allow_high_precision_mv from the mv precision, the interpolation filter EIGHTTAP (is_filter_switchable 0), and at
// TILE_GROUP_OBU byte_alignment(), tile_start_and_end_present_flag 0 when there are several tiles, byte_alignment() and the tiles, each but
// the last after its tile_size_minus_1 in four little-endian bytes. The tiles are coded by the CPU's Av1PictureEncoder for the frame the
// header the session wrote describes (frame type, order hint, refresh flags and ref_frame_idx are read back from its bits and checked
// against the packets), with the reference slot's reconstruction in every slot ref_frame_idx names; its reconstruction goes into the
// reconstructed slot. A decoder reproduces the stand-in coder's reconstruction exactly.
//
// Generation kUvdEnc (0) models the UVD-ENC encoder of UVD 6.3 / 7 instead (VideoCodecs.md 10.5 and 10.6, VideoCodecs.EncodeCommands.md
// parts 1 to 3, radeon_uvd_enc.c): the ring's IB_VM 0x102 (vmid, lo, hi, dwords), FENCE 3 (lo, hi, sequence) and TRAP 4; the packets
// RENC_UVD_IB_PARAM_* (session info: 0 at 2, version 3, address hi, lo 4, 5; task info: total size 2; session init: aligned width 2,
// height 3, padding 4, 5, pre-encode 6, 7; slice header: template 2..17, then 16 pairs (instruction, bits) from dword 18 with the
// RENC_UVD_HEADER_INSTRUCTION_* ids END 0, DEPENDENT_SLICE_END 1, COPY 2, FIRST_SLICE 3, SLICE_SEGMENT 4, SLICE_QP_DELTA 5; encode params:
// picture type 2, luma hi, lo 4, 5, chroma 6, 7, pitches 8, 9, reference 12, reconstructed 13; context: address hi, lo 2, 3, luma pitch 6,
// chroma pitch 7, count 8, slot i luma / chroma offsets 9 + 2i, 10 + 2i (149 dwords); rate control per picture: qp 2; bitstream: address 3,
// 4, size 5, offset 6; feedback: address 3, 4) and the operations RENC_UVD_IB_OP_* 0x08000001 .. 0x08000008. The session's standard is
// H.265 (UVD-ENC codes nothing else), coded as above; the feedback is radeon_uvd_enc_feedback_t (status 0 at dword 3, has_bitstream 1 at 4,
// the offset at 5, the size at 6, extra_bytes 0 at 9).
#pragma once
#include <stdint.h>
#include <string.h>
#include <cmath>
#include <functional>
#include <map>
#include <vector>
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/VideoCodec/Software/Av1PictureEncoder.hpp"
#include "Hardware/VideoCodec/Software/H265Cabac.hpp"
#include "RegisterModel.hpp"

namespace drivertest {

class FakeAmdVideoVcnEncodeEngine {
 public:
  // The parameter identifiers the model reads (VideoCodecs.EncodeCommands.md part 1).
  struct Ids {
    uint32_t session_init, layer_control, layer_select, rc_session_init, rc_layer_init, rc_per_pic, quality, slice_header, enc_params,
        intra_refresh, ctx, bitstream, feedback, qp_map, latency, input_format, output_format, metadata, ctx_override;
  };
  static Ids ids(int generation) {
    if (generation == 1) return {3, 4, 5, 6, 7, 8, 9, 0xA, 0xB, 0xC, 0xD, 0xE, 0x10, 0x21, 0x22, 0, 0, 0, 0};
    Ids i{3, 4, 5, 6, 7, 8, 9, 0xB, 0xF, 0x10, 0x11, 0x12, 0x15, 0x14, 0x18, 0xC, 0xD, 0, 0};
    if (generation >= 5) {
      i.metadata = 0x1C;
      i.ctx_override = 0x1D;
    }
    return i;
  }
  static constexpr uint32_t kSessionInfo = 1, kTaskInfo = 2, kOpInit = 0x01000001, kOpClose = 0x01000002, kOpEncode = 0x01000003,
                            kOpInitRc = 0x01000004, kOpInitRcVbv = 0x01000005, kH264SliceControl = 0x00200001, kH264SpecMisc = 0x00200002,
                            kH264EncodeParams = 0x00200003, kH264Deblocking = 0x00200004, kHevcSliceControl = 0x00100001,
                            kHevcSpecMisc = 0x00100002, kHevcDeblocking = 0x00100003, kV5HevcEncodeParams = 0x00100004;
  static constexpr uint32_t kStandardHevc = 0, kStandardH264 = 1, kStandardAv1 = 2;
  static constexpr uint32_t kAv1SpecMisc = 0x00300001, kV4Av1Instructions = 0x00300002, kV5Av1TileConfig = 0x00300002,
                            kV5Av1Instructions = 0x00300003, kV5Av1EncodeParams = 0x00300004, kCdfDefaultTable = 0x19;
  static constexpr uint32_t kAv1CdfBytes = 22528;
  static constexpr int kUvdEnc = 0;   // the generation of the UVD-ENC model
  static constexpr uint32_t kUvdSessionInfo = 1, kUvdTaskInfo = 2, kUvdSessionInit = 3, kUvdLayerControl = 4, kUvdLayerSelect = 5,
                            kUvdSliceControl = 6, kUvdSpecMisc = 7, kUvdRcSessionInit = 8, kUvdRcLayerInit = 9, kUvdRcPerPic = 0xA,
                            kUvdSliceHeader = 0xB, kUvdEncodeParams = 0xC, kUvdQuality = 0xD, kUvdDeblocking = 0xE, kUvdIntraRefresh = 0xF,
                            kUvdCtx = 0x10, kUvdBitstream = 0x11, kUvdFeedback = 0x12, kUvdOpInit = 0x08000001, kUvdOpClose = 0x08000002,
                            kUvdOpEncode = 0x08000003, kUvdOpInitRc = 0x08000004, kUvdOpInitRcVbv = 0x08000005;
  bool uvd_failed_status = false;   // UVD-ENC: the feedback reports a status other than 0

  struct Encode {
    uint32_t pic_type = 0, reference = 0, reconstructed = 0, qp = 0;
    uint32_t standard = 0;
    uint32_t skipped = 0, pcm = 0, intra = 0, bytes = 0;
    std::vector<uint8_t> luma;   // H.265, AV1: the reconstructed luma (aligned width x height; H.265 before the in-loop filters)
    // AV1: what the frame header said, the OBUs written (types), the tiles, the reconstructed slot's context offsets, the CDF packet.
    uint32_t frame_type = 0, order_hint = 0, refresh = 0, ref_frame_idx[7] = {};
    std::vector<uint32_t> obu_types;
    uint32_t tiles = 0, instructions = 0;
    uint32_t cdf_offset = 0, cdef_offset = 0, sdb_offset = 0;
    bool use_cdf_default = false, cdf_matches = false;
    uint32_t base_q_idx = 0, mv_precision = 0;
  };
  struct Session {
    uint32_t width = 0, height = 0, standard = 0, wa_flags = 0;
    std::map<uint32_t, uint32_t> order_hints;   // AV1: reconstructed slot -> its order hint
  };

  FakeAmdVideoVcnEncodeEngine(RegisterModel& mmio, uint64_t rptr_offset, int generation, const uint32_t* ring_words, uint32_t ring_dwords)
      : mmio_(mmio), rptr_offset_(rptr_offset), generation_(generation), ring_(ring_words), ring_dwords_(ring_dwords) {}

  bool stalled = false;
  bool no_output = false;          // the firmware finishes the task without data (feedback dword 1 stays 0)
  bool corrupt_feedback = false;   // dword 8 larger than dword 6
  uint32_t unknown = 0, jobs = 0, fences = 0, traps = 0, ends = 0, problems = 0;
  int inits = 0, closes = 0, encodes = 0, rc_inits = 0, rc_per_pic_packets = 0;
  std::vector<std::vector<uint32_t>> ibs;               // every IB, as the engine read it
  std::vector<std::vector<uint32_t>> task_packets;      // the packet ids of each task
  std::vector<Encode> encoded;                          // every encode, in order
  std::map<uint64_t, Session> sessions;                 // session address -> aligned width, height, standard
  std::function<uint8_t*(uint64_t address, uint64_t bytes)> memory;
  allocators::IAllocator* allocator = nullptr;   // AV1: for the stand-in coder
  std::vector<uint8_t> expected_cdf;                       // AV1: what the CDF buffer must hold (empty: not checked)
  std::vector<int> problem_lines;                          // AV1: where each problem was found (this file's lines, for diagnostics)

  void kick(uint32_t wptr) {
    if (stalled) return;
    const uint32_t mask = ring_dwords_ - 1;
    uint32_t rptr = static_cast<uint32_t>(mmio_.peek(rptr_offset_)) & mask;
    std::vector<uint32_t> words;
    while (rptr != (wptr & mask)) {
      words.push_back(ring_[rptr]);
      rptr = (rptr + 1) & mask;
    }
    for (size_t i = 0; i < words.size();) {
      switch (words[i]) {
        case 0x0: i += 1; break;
        case 0x1: ++ends; i += 1; break;
        case 0x4: ++traps; i += 1; break;
        case 0x2:
        case 0x102: {
          if ((words[i] == 0x102) != (generation_ == kUvdEnc)) ++unknown;   // VCN: IB 2; UVD-ENC: IB_VM 0x102
          const uint64_t address = (uint64_t{at(words, i + 3)} << 32) | at(words, i + 2);
          if (at(words, i + 1) != 0) ++unknown;   // the sessions run their IBs in VMID 0
          run_ib(address, at(words, i + 4));
          i += 5;
          break;
        }
        case 0x3: {
          const uint32_t sequence = at(words, i + 3);
          memcpy(hardware::driver::dma_pointer((uint64_t{at(words, i + 2)} << 32) | at(words, i + 1)), &sequence, 4);
          ++fences;
          i += 4;
          break;
        }
        default: ++unknown; i += 1; break;
      }
    }
    mmio_.poke(rptr_offset_, rptr);
  }

 private:
  static uint32_t at(const std::vector<uint32_t>& w, size_t i) { return i < w.size() ? w[i] : 0; }
  static uint64_t address(const std::vector<uint32_t>& p, size_t hi) { return (uint64_t{at(p, hi)} << 32) | at(p, hi + 1); }

  // The state of one task while the model reads it.
  struct Task {
    uint64_t session = 0;
    std::vector<uint32_t> session_init, slice_header, enc_params, h264_params, hevc_params, ctx, ctx_override, bitstream, feedback, rc_per_pic;
    std::vector<uint32_t> av1_spec_misc, av1_instructions, av1_tile_config, av1_params, av1_cdf;
    bool init = false;
  };

  void run_ib(uint64_t at_address, uint32_t dwords) {
    ++jobs;
    const uint8_t* bytes = memory ? memory(at_address, uint64_t{dwords} * 4) : nullptr;
    if (!bytes || dwords == 0) {
      ++unknown;
      return;
    }
    std::vector<uint32_t> ib(dwords);
    memcpy(ib.data(), bytes, uint64_t{dwords} * 4);
    ibs.push_back(ib);
    size_t i = 0;
    if (generation_ >= 4) {
      // 10.7: the optional signature, then the engine info of an encode IB whose size runs to the end.
      if (at(ib, 1) == 0x30000002u) {
        const uint32_t n = at(ib, 3);
        uint32_t sum = 0;
        for (size_t k = 4; k < ib.size(); ++k) sum += ib[k];
        if (at(ib, 0) != 0x10 || n + 4 != ib.size() || sum != at(ib, 2)) ++unknown;
        i = 4;
      }
      if (at(ib, i) != 0x10 || at(ib, i + 1) != 0x30000001u || at(ib, i + 2) != 2 || at(ib, i + 3) != (ib.size() - i) * 4) ++unknown;
      i += 4;
    }
    run_task(std::vector<uint32_t>(ib.begin() + static_cast<long>(i), ib.end()));
  }

  // UVD-ENC: the task in the UVD packets, turned into the VCN 1-3 layout the coder reads.
  void run_task_uvd(const std::vector<uint32_t>& t) {
    Task task;
    std::vector<uint32_t> packets;
    size_t task_start = 0;
    uint32_t task_bytes = 0;
    for (size_t i = 0; i < t.size();) {
      const uint32_t size = t[i];
      if (size < 8 || size % 4 != 0 || i + size / 4 > t.size()) {
        ++unknown;
        return;
      }
      const std::vector<uint32_t> p(t.begin() + static_cast<long>(i), t.begin() + static_cast<long>(i + size / 4));
      const uint32_t pid = p[1];
      packets.push_back(pid);
      if (pid == kUvdSessionInfo) {
        if (size != 0x18 || at(p, 2) != 0 || at(p, 3) != 0x00010001u) ++problems;
        task.session = address(p, 4);
      } else if (pid == kUvdTaskInfo) {
        task_start = i;
        task_bytes = at(p, 2);
      } else if (pid == kUvdOpInit) {
        task.init = true;
      } else if (pid == kUvdOpClose) {
        ++closes;
        if (sessions.erase(task.session) == 0) ++problems;
      } else if (pid == kUvdOpEncode) {
        encode(task);
      } else if (pid == kUvdOpInitRc || pid == kUvdOpInitRcVbv) {
        ++rc_inits;
      } else if (pid >= 0x08000006 && pid <= 0x08000008) {
        // the preset
      } else if (pid == kUvdSessionInit) {
        if (size != 32) ++problems;
        task.session_init = {32, 0, kStandardHevc, at(p, 2), at(p, 3), at(p, 4), at(p, 5)};
      } else if (pid == kUvdSliceHeader) {
        if (size != 200) ++problems;
        static constexpr uint32_t kVcnIds[] = {0, 0x00010000, 1, 0x00010001, 0x00010002, 0x00010003};
        task.slice_header.assign(50, 0);
        for (uint32_t k = 0; k < 18; ++k) task.slice_header[k] = at(p, k);
        for (uint32_t j = 0; j < 16; ++j) {
          const uint32_t instruction = at(p, 18 + 2 * j);
          task.slice_header[18 + 2 * j] = instruction < 6 ? kVcnIds[instruction] : 0xDEAD0000u + instruction;
          task.slice_header[19 + 2 * j] = at(p, 19 + 2 * j);
        }
      } else if (pid == kUvdEncodeParams) {
        if (size != 56) ++problems;
        task.enc_params = {56, 0, at(p, 2), at(p, 3), at(p, 4), at(p, 5), at(p, 6), at(p, 7), at(p, 8), at(p, 9), at(p, 10), at(p, 12), at(p, 13)};
      } else if (pid == kUvdCtx) {
        if (size != 149 * 4 || at(p, 4) != 0) ++problems;
        task.ctx.assign(8 + 2 * 34, 0);
        task.ctx[2] = at(p, 2);
        task.ctx[3] = at(p, 3);
        task.ctx[5] = at(p, 6);
        task.ctx[6] = at(p, 7);
        task.ctx[7] = at(p, 8);
        for (uint32_t k = 0; k < 2 * 34; ++k) task.ctx[8 + k] = at(p, 9 + k);
      } else if (pid == kUvdBitstream) {
        task.bitstream = p;
      } else if (pid == kUvdFeedback) {
        task.feedback = p;
      } else if (pid == kUvdRcPerPic) {
        task.rc_per_pic = p;
        ++rc_per_pic_packets;
        last_qp_ = at(p, 2);
      } else if (pid == kUvdLayerControl || pid == kUvdLayerSelect || pid == kUvdSliceControl || pid == kUvdSpecMisc ||
                 pid == kUvdRcSessionInit || pid == kUvdRcLayerInit || pid == kUvdQuality || pid == kUvdDeblocking || pid == kUvdIntraRefresh) {
        // read, not modelled
      } else {
        ++unknown;
      }
      i += size / 4;
    }
    if (task_bytes != (t.size() - task_start) * 4) ++unknown;
    task_packets.push_back(packets);
    if (task.init) {
      ++inits;
      if (task.session_init.size() < 7) ++problems;
      Session s;
      s.width = at(task.session_init, 3);
      s.height = at(task.session_init, 4);
      s.standard = kStandardHevc;
      sessions[task.session] = s;
    }
  }

  void run_task(const std::vector<uint32_t>& t) {
    if (generation_ == kUvdEnc) {
      run_task_uvd(t);
      return;
    }
    const Ids id = ids(generation_);
    Task task;
    std::vector<uint32_t> packets;
    size_t task_start = 0;
    uint32_t task_bytes = 0;
    for (size_t i = 0; i < t.size();) {
      const uint32_t size = t[i];
      if (size < 8 || size % 4 != 0 || i + size / 4 > t.size()) {
        ++unknown;
        return;
      }
      const std::vector<uint32_t> p(t.begin() + static_cast<long>(i), t.begin() + static_cast<long>(i + size / 4));
      const uint32_t pid = p[1];
      packets.push_back(pid);
      if (pid == kSessionInfo) {
        task.session = address(p, 3);
        if (size != 0x18) ++unknown;
      } else if (pid == kTaskInfo) {
        task_start = i;
        task_bytes = at(p, 2);
      } else if (pid == kOpInit) {
        task.init = true;
      } else if (pid == kOpClose) {
        ++closes;
        if (sessions.erase(task.session) == 0) ++problems;
      } else if (pid == kOpEncode) {
        encode(task);
      } else if (pid == kOpInitRc || pid == kOpInitRcVbv) {
        ++rc_inits;
      } else if (pid >= 0x01000006 && pid <= 0x01000009) {
        // the preset
      } else if (generation_ >= 4 && pid == kAv1SpecMisc) {
        task.av1_spec_misc = p;
      } else if (generation_ == 4 && pid == kV4Av1Instructions) {
        task.av1_instructions = p;
      } else if (generation_ >= 5 && pid == kV5Av1TileConfig) {
        task.av1_tile_config = p;
      } else if (generation_ >= 5 && pid == kV5Av1Instructions) {
        task.av1_instructions = p;
      } else if (generation_ >= 5 && pid == kV5Av1EncodeParams) {
        task.av1_params = p;
      } else if (generation_ >= 4 && pid == kCdfDefaultTable) {
        task.av1_cdf = p;
      } else if (pid == id.session_init) {
        task.session_init = p;
      } else if (pid == id.slice_header) {
        task.slice_header = p;
      } else if (pid == id.enc_params) {
        task.enc_params = p;
      } else if (pid == kH264EncodeParams) {
        task.h264_params = p;
      } else if (generation_ >= 5 && pid == kV5HevcEncodeParams) {
        task.hevc_params = p;
      } else if (pid == id.ctx) {
        task.ctx = p;
      } else if (id.ctx_override != 0 && pid == id.ctx_override) {
        task.ctx_override = p;
      } else if (pid == id.bitstream) {
        task.bitstream = p;
      } else if (pid == id.feedback) {
        task.feedback = p;
      } else if (pid == id.rc_per_pic) {
        task.rc_per_pic = p;
        ++rc_per_pic_packets;
        // The quantisers hold from here on (rate control NONE).
        if (generation_ >= 5) {
          last_qp_i_ = at(p, 2);
          last_qp_p_ = at(p, 3);
        } else {
          last_qp_ = at(p, 2);
        }
      } else if (pid == id.layer_control || pid == id.layer_select || pid == id.rc_session_init || pid == id.rc_layer_init ||
                 pid == id.quality || pid == id.intra_refresh || pid == id.qp_map || pid == id.latency || pid == kH264SliceControl ||
                 pid == kH264SpecMisc || pid == kH264Deblocking || pid == kHevcSliceControl || pid == kHevcSpecMisc ||
                 pid == kHevcDeblocking || (id.input_format != 0 && pid == id.input_format) ||
                 (id.output_format != 0 && pid == id.output_format) || (id.metadata != 0 && pid == id.metadata)) {
        // read, not modelled
      } else {
        ++unknown;
      }
      i += size / 4;
    }
    if (task_bytes != (t.size() - task_start) * 4) ++unknown;
    task_packets.push_back(packets);
    if (task.init) {
      ++inits;
      const uint32_t standard = at(task.session_init, 2);
      if (task.session_init.size() < 7 || (standard != kStandardH264 && standard != kStandardHevc && !(standard == kStandardAv1 && generation_ >= 4)))
        ++problems;
      Session s;
      s.width = at(task.session_init, 3);
      s.height = at(task.session_init, 4);
      s.standard = standard;
      s.wa_flags = generation_ == 4 ? at(task.session_init, 11) : 0;
      sessions[task.session] = s;
    }
  }

  // --- the stand-in firmware

  class Bits {
   public:
    void bit(uint32_t b) {
      if ((count_ & 7) == 0) bytes.push_back(0);
      if (b & 1) bytes.back() |= static_cast<uint8_t>(0x80u >> (count_ & 7));
      ++count_;
    }
    void put(uint64_t v, uint32_t n) {
      for (uint32_t k = n; k-- > 0;) bit(static_cast<uint32_t>(v >> k) & 1);
    }
    void ue(uint32_t v) {
      const uint64_t x = uint64_t{v} + 1;
      uint32_t len = 0;
      while ((x >> (len + 1)) != 0) ++len;
      put(0, len);
      put(x, len + 1);
    }
    void se(int32_t v) { ue(v > 0 ? 2 * static_cast<uint32_t>(v) - 1 : static_cast<uint32_t>(-2 * v)); }
    void align_zero() {
      while ((count_ & 7) != 0) bit(0);
    }
    bool aligned() const { return (count_ & 7) == 0; }
    std::vector<uint8_t> bytes;

   private:
    uint64_t count_ = 0;
  };

  // CABAC arithmetic encoder (H.265 9.3.4.3 encoder side, as H.264 9.3.4.2) writing into Bits.
  class CabacEncoder {
   public:
    explicit CabacEncoder(Bits& bits) : bits_(bits) {}
    void init(int init_type, int slice_qp) {
      static const uint8_t kInit[3][hardware::h265::kContextCount] =
#include "Hardware/VideoCodec/Software/H265CabacInit.inc"
          ;
      const int qp = slice_qp < 0 ? 0 : (slice_qp > 51 ? 51 : slice_qp);
      for (int i = 0; i < hardware::h265::kContextCount; ++i) {
        const int v = kInit[init_type][i];
        const int m = (v >> 4) * 5 - 45, n = ((v & 15) << 3) - 16;
        int pre = ((m * qp) >> 4) + n;
        pre = pre < 1 ? 1 : (pre > 126 ? 126 : pre);
        state_[i] = pre <= 63 ? static_cast<uint8_t>((63 - pre) << 1) : static_cast<uint8_t>(((pre - 64) << 1) | 1);
      }
    }
    void decision(int ctx, int bin) {
      uint8_t& st = state_[ctx];
      const uint32_t lps = hardware::h265::kCabacRangeLps[(st >> 1) * 4 + ((range_ >> 6) & 3)];
      range_ -= lps;
      const int other = bin != (st & 1);
      if (other) {
        low_ += range_;
        range_ = lps;
      }
      st = hardware::h265::kCabacNext.next[st * 2 + other];
      renorm();
    }
    void bypass(int bin) {
      low_ <<= 1;
      if (bin) low_ += range_;
      if (low_ >= 1024) {
        put_bit(1);
        low_ -= 1024;
      } else if (low_ < 512) {
        put_bit(0);
      } else {
        low_ -= 512;
        ++outstanding_;
      }
    }
    void terminate(int bin) {
      range_ -= 2;
      if (bin) {
        low_ += range_;
        range_ = 2;   // flush
        renorm();
        put_bit((low_ >> 9) & 1);
        bits_.put(((low_ >> 7) & 3) | 1, 2);
      } else {
        renorm();
      }
    }

   private:
    void put_bit(uint32_t b) {
      if (first_) first_ = false;
      else bits_.bit(b);
      for (; outstanding_ > 0; --outstanding_) bits_.bit(1 - b);
    }
    void renorm() {
      while (range_ < 256) {
        if (low_ < 256) {
          put_bit(0);
        } else if (low_ >= 512) {
          low_ -= 512;
          put_bit(1);
        } else {
          low_ -= 256;
          ++outstanding_;
        }
        range_ <<= 1;
        low_ <<= 1;
      }
    }
    Bits& bits_;
    uint32_t low_ = 0, range_ = 510;
    uint64_t outstanding_ = 0;
    bool first_ = true;
    uint8_t state_[hardware::h265::kContextCount] = {};
  };

  // The H.265 slice data of one picture (see the header comment).
  struct HevcCoder {
    explicit HevcCoder(Bits& b) : bits(b) {}
    Bits& bits;
    uint32_t width = 0, height = 0;
    bool p = false;
    int qp = 26;
    const uint8_t* in_y = nullptr;
    const uint8_t* in_c = nullptr;
    uint32_t luma_pitch = 0, chroma_pitch = 0;
    uint8_t* rec_y = nullptr;
    uint8_t* rec_c = nullptr;
    const uint8_t* ref_y = nullptr;
    const uint8_t* ref_c = nullptr;
    uint32_t rec_pitch = 0, rec_crow = 0;
    uint32_t skipped = 0, intra = 0;

    void code() {
      using namespace hardware::h265;
      bw_ = width / 8;
      decoded_.assign(uint64_t{bw_} * (height / 8), 0);
      skip_.assign(decoded_.size(), 0);
      mode_.assign(decoded_.size(), 1);
      cabac_.init(p ? 1 : 0, qp);
      const uint32_t cw = (width + 63) / 64, ch = (height + 63) / 64;
      for (uint32_t cy = 0; cy < ch; ++cy) {
        for (uint32_t cx = 0; cx < cw; ++cx) {
          quadtree(cx * 64, cy * 64, 6);
          cabac_.terminate(cy + 1 == ch && cx + 1 == cw ? 1 : 0);   // end_of_slice_segment_flag
        }
      }
    }

   private:
    CabacEncoder cabac_{bits};
    uint32_t bw_ = 0;
    std::vector<uint8_t> decoded_, skip_, mode_;   // per 8 x 8 block: coded yet, skipped, intra mode (DC for inter blocks)

    bool block_decoded(int x, int y) const {
      if (x < 0 || y < 0 || static_cast<uint32_t>(x) >= width || static_cast<uint32_t>(y) >= height) return false;
      return decoded_[uint64_t(y / 8) * bw_ + uint64_t(x / 8)] != 0;
    }

    void quadtree(uint32_t x0, uint32_t y0, uint32_t log2) {
      using namespace hardware::h265;
      const uint32_t size = 1u << log2;
      bool split = log2 > 3;
      if (x0 + size <= width && y0 + size <= height && log2 > 3) {
        // Every coding unit is at depth 3, deeper than this node: the context counts the available neighbours.
        cabac_.decision(kCtxSplitCu + int(x0 > 0) + int(y0 > 0), 1);
        split = true;
      }
      if (!split) {
        coding_unit(x0, y0);
        return;
      }
      const uint32_t half = size / 2;
      const uint32_t xs[4] = {x0, x0 + half, x0, x0 + half}, ys[4] = {y0, y0, y0 + half, y0 + half};
      for (int k = 0; k < 4; ++k)
        if (xs[k] < width && ys[k] < height) quadtree(xs[k], ys[k], log2 - 1);
    }

    // 8.4.4.2.2 reference samples (with substitution), then 8.4.4.2.5 DC (mode 1) or 8.4.4.2.5 planar (mode 0) prediction of an n x n
    // block at (x0, y0) of a plane. `shift` maps the plane's samples to luma positions (0 luma, 1 chroma). For luma, DC has its edge
    // filter and 8 x 8 planar its [1 2 1] reference filter (8.4.4.2.3; strong smoothing is off in the SPS).
    void predict(const uint8_t* plane, uint32_t pitch, uint32_t step, int x0, int y0, int n, int shift, bool luma, int mode, int* pred) const {
      std::vector<int> ref(4 * n + 1);
      std::vector<bool> avail(4 * n + 1);
      // Order: p[-1][2n-1] .. p[-1][-1] (index 0 .. 2n), then p[0][-1] .. p[2n-1][-1] (2n + 1 .. 4n).
      auto at = [&](int k, int* x, int* y) {
        if (k <= 2 * n) { *x = -1; *y = 2 * n - 1 - k; }
        else { *x = k - 2 * n - 1; *y = -1; }
      };
      bool any = false;
      for (int k = 0; k <= 4 * n; ++k) {
        int x, y;
        at(k, &x, &y);
        const int px = x0 + x, py = y0 + y;
        avail[k] = block_decoded(px << shift, py << shift);
        if (avail[k]) {
          ref[k] = plane[uint64_t(py) * pitch + uint64_t(px) * step];
          any = true;
        }
      }
      if (!any) {
        for (int& r : ref) r = 128;
      } else {
        if (!avail[0]) {
          int k = 1;
          while (!avail[k]) ++k;
          ref[0] = ref[k];
          avail[0] = true;
        }
        for (int k = 1; k <= 4 * n; ++k)
          if (!avail[k]) ref[k] = ref[k - 1];
      }
      auto left = [&](int y) { return ref[2 * n - 1 - y]; };   // p[-1][y]
      auto top = [&](int x) { return ref[2 * n + 1 + x]; };    // p[x][-1]
      const int log2n = n == 8 ? 3 : 2;
      if (mode == 0) {
        if (luma && n == 8) {
          // The array runs along the edge from p[-1][2n-1] to p[2n-1][-1]: the filter smooths every sample but the two ends.
          std::vector<int> f(ref);
          for (int k = 1; k < 4 * n; ++k) f[k] = (ref[k - 1] + 2 * ref[k] + ref[k + 1] + 2) >> 2;
          ref.swap(f);
        }
        for (int y = 0; y < n; ++y)
          for (int x = 0; x < n; ++x)
            pred[y * n + x] = ((n - 1 - x) * left(y) + (x + 1) * top(n) + (n - 1 - y) * top(x) + (y + 1) * left(n) + n) >> (log2n + 1);
        return;
      }
      const bool filter = luma && n < 32;
      int sum = n;
      for (int i = 0; i < n; ++i) sum += left(i) + top(i);
      const int dc = sum >> (log2n + 1);
      for (int y = 0; y < n; ++y)
        for (int x = 0; x < n; ++x) pred[y * n + x] = dc;
      if (filter) {
        pred[0] = (left(0) + 2 * dc + top(0) + 2) >> 2;
        for (int x = 1; x < n; ++x) pred[x] = (top(x) + 3 * dc + 2) >> 2;
        for (int y = 1; y < n; ++y) pred[y * n] = (left(y) + 3 * dc + 2) >> 2;
      }
    }

    // The 4- and 8-point transform matrices of 8.6.4.2 (rows k = 0 .. n - 1 of the 32-point matrix taken every 32 / n rows).
    static int transform(int n, int k, int i) {
      static constexpr int8_t kT8[8][8] = {
          {64, 64, 64, 64, 64, 64, 64, 64},         {89, 75, 50, 18, -18, -50, -75, -89}, {83, 36, -36, -83, -83, -36, 36, 83},
          {75, -18, -89, -50, 50, 89, 18, -75},     {64, -64, -64, 64, 64, -64, -64, 64}, {50, -89, 18, 75, -75, -18, 89, -50},
          {36, -83, 83, -36, -36, 83, -83, 36},     {18, -50, 75, -89, 89, -75, 50, -18}};
      return n == 8 ? kT8[k][i] : kT8[2 * k][i];   // the 4-point rows are the first halves of the even 8-point rows
    }
    static int chroma_qp(int qpy) {
      static constexpr int kTable[14] = {29, 30, 31, 32, 33, 33, 34, 34, 35, 35, 36, 36, 37, 37};   // qPi 30 .. 43
      if (qpy < 30) return qpy;
      if (qpy > 43) return qpy - 6;
      return kTable[qpy - 30];
    }

    // One transform block: forward transform of the residual src - pred, rounding quantisation, then the decoder's scaling (8.6.2, m = 16)
    // and inverse transform (8.6.4.2, first stage clipped to 16 bits, shift 7 then 12) worked out exactly into `residual`.
    static void transform_block(const int* src, const int* pred, int n, int qp_value, int* levels, int* residual) {
      static constexpr int kLevelScale[6] = {40, 45, 51, 57, 64, 72};
      const int log2n = n == 8 ? 3 : 2;
      const int bd_shift = log2n + 3;   // bitDepth + Log2(nTbS) + 10 - 15
      const int64_t scale = int64_t(16) * kLevelScale[qp_value % 6] * (int64_t(1) << (qp_value / 6));
      const double step = double(scale) / double(1 << bd_shift);
      double r[64];
      for (int i = 0; i < n * n; ++i) r[i] = src[i] - pred[i];
      int64_t d[64];
      for (int u = 0; u < n; ++u)
        for (int v = 0; v < n; ++v) {
          double f = 0;
          for (int y = 0; y < n; ++y)
            for (int x = 0; x < n; ++x) f += double(transform(n, u, y)) * transform(n, v, x) * r[y * n + x];
          // The inverse divides by 2^19 and the matrices' rows have norm 64^2 n: the scaled coefficient is F 2^19 / (4096 n)^2.
          const double target = f * 524288.0 / (4096.0 * n * 4096.0 * n);
          const int level = static_cast<int>(std::lround(target / step));
          levels[u * n + v] = level;
          int64_t c = (int64_t(level) * scale + (int64_t(1) << (bd_shift - 1))) >> bd_shift;
          d[u * n + v] = c < -32768 ? -32768 : (c > 32767 ? 32767 : c);
        }
      int64_t g[64];
      for (int x = 0; x < n; ++x)
        for (int y = 0; y < n; ++y) {
          int64_t e = 0;
          for (int j = 0; j < n; ++j) e += int64_t(transform(n, j, y)) * d[j * n + x];
          const int64_t t = (e + 64) >> 7;
          g[y * n + x] = t < -32768 ? -32768 : (t > 32767 ? 32767 : t);
        }
      for (int y = 0; y < n; ++y)
        for (int x = 0; x < n; ++x) {
          int64_t e = 0;
          for (int j = 0; j < n; ++j) e += int64_t(transform(n, j, x)) * g[y * n + j];
          residual[y * n + x] = static_cast<int>((e + 2048) >> 12);
        }
    }

    // The up-right diagonal scan of a 2 x 2 or 4 x 4 grid (6.5.3).
    static void diagonal_scan(int size, int* xs, int* ys) {
      int i = 0, x = 0, y = 0;
      while (i < size * size) {
        while (y >= 0) {
          if (x < size && y < size) {
            xs[i] = x;
            ys[i] = y;
            ++i;
          }
          --y;
          ++x;
        }
        y = x;
        x = 0;
      }
    }

    void write_remaining(uint32_t v, int k) {
      if ((v >> k) < 4) {
        for (uint32_t i = 0; i < (v >> k); ++i) cabac_.bypass(1);
        cabac_.bypass(0);
        for (int b = k - 1; b >= 0; --b) cabac_.bypass((v >> b) & 1);
        return;
      }
      int prefix = 4;
      while (v >= ((uint32_t(1) << (prefix - 2)) + 2) << k) ++prefix;
      const uint32_t base = ((uint32_t(1) << (prefix - 3)) + 2) << k;
      for (int i = 0; i < prefix; ++i) cabac_.bypass(1);
      cabac_.bypass(0);
      const uint32_t rest = v - base;
      for (int b = prefix - 3 + k - 1; b >= 0; --b) cabac_.bypass((rest >> b) & 1);
    }

    // residual_coding() (7.3.8.11) of a block with at least one level, diagonal scan (planar and DC intra blocks), no sign hiding, no
    // transform skip, with the contexts of 9.3.4.2.
    void residual(const int* levels, int log2n, int c_idx) {
      using namespace hardware::h265;
      const int n = 1 << log2n, sb_w = n / 4, sb_count = sb_w * sb_w;
      int sbx[4], sby[4], px[16], py[16];
      diagonal_scan(sb_w, sbx, sby);
      diagonal_scan(4, px, py);
      auto level_at = [&](int i, int p) { return levels[(sby[i] * 4 + py[p]) * n + sbx[i] * 4 + px[p]]; };
      int last_sub = -1, last_pos = 0;
      for (int i = sb_count - 1; i >= 0 && last_sub < 0; --i)
        for (int p = 15; p >= 0; --p)
          if (level_at(i, p) != 0) {
            last_sub = i;
            last_pos = p;
            break;
          }
      const int last_x = sbx[last_sub] * 4 + px[last_pos], last_y = sby[last_sub] * 4 + py[last_pos];
      const int ctx_offset = c_idx == 0 ? 3 * (log2n - 2) + ((log2n - 1) >> 2) : 15;
      const int ctx_shift = c_idx == 0 ? (log2n + 1) >> 2 : log2n - 2;
      const int max_prefix = (log2n << 1) - 1;
      auto prefix_of = [](int pos) { return pos < 4 ? pos : (pos < 6 ? 4 : 5); };   // positions up to 7
      const int pfx = prefix_of(last_x), pfy = prefix_of(last_y);
      for (int i = 0; i < pfx; ++i) cabac_.decision(kCtxLastX + ctx_offset + (i >> ctx_shift), 1);
      if (pfx < max_prefix) cabac_.decision(kCtxLastX + ctx_offset + (pfx >> ctx_shift), 0);
      for (int i = 0; i < pfy; ++i) cabac_.decision(kCtxLastY + ctx_offset + (i >> ctx_shift), 1);
      if (pfy < max_prefix) cabac_.decision(kCtxLastY + ctx_offset + (pfy >> ctx_shift), 0);
      if (pfx > 3) cabac_.bypass(last_x & 1);   // one suffix bit for prefixes 4 and 5
      if (pfy > 3) cabac_.bypass(last_y & 1);

      static constexpr int kCtxIdxMap[16] = {0, 1, 4, 5, 2, 3, 4, 5, 6, 6, 8, 8, 7, 7, 8, 8};
      uint8_t csbf[2][2] = {};
      int c1 = 1;
      for (int i = last_sub; i >= 0; --i) {
        const int xs = sbx[i], ys = sby[i];
        bool any = false;
        for (int p = 0; p < 16; ++p) any |= level_at(i, p) != 0;
        int csbf_ctx = 0;
        if (xs < sb_w - 1) csbf_ctx |= csbf[ys][xs + 1];
        if (ys < sb_w - 1) csbf_ctx |= csbf[ys + 1][xs];
        bool infer_dc = false;
        if (i < last_sub && i > 0) {
          cabac_.decision(kCtxCodedSubBlock + (c_idx ? 2 : 0) + csbf_ctx, any);
          infer_dc = true;
        }
        const bool coded = any || i == last_sub || i == 0;
        csbf[ys][xs] = coded ? 1 : 0;
        if (!coded) continue;
        const int prev_csbf = (xs < sb_w - 1 ? csbf[ys][xs + 1] : 0) | ((ys < sb_w - 1 ? csbf[ys + 1][xs] : 0) << 1);
        const int start = i == last_sub ? last_pos - 1 : 15;
        int num_sig = i == last_sub ? 1 : 0;
        for (int p = start; p >= 0; --p) {
          if (p == 0 && infer_dc) {
            ++num_sig;   // inferred: the only coefficient left
            break;
          }
          const int xp = px[p], yp = py[p], xc = xs * 4 + xp, yc = ys * 4 + yp;
          int sig_ctx;
          if (log2n == 2) {
            sig_ctx = kCtxIdxMap[(yc << 2) + xc];
          } else if (xc + yc == 0) {
            sig_ctx = 0;
          } else {
            if (prev_csbf == 0) sig_ctx = (xp + yp == 0) ? 2 : (xp + yp < 3) ? 1 : 0;
            else if (prev_csbf == 1) sig_ctx = yp == 0 ? 2 : yp == 1 ? 1 : 0;
            else if (prev_csbf == 2) sig_ctx = xp == 0 ? 2 : xp == 1 ? 1 : 0;
            else sig_ctx = 2;
            if (c_idx == 0) sig_ctx += ((xs > 0 || ys > 0) ? 3 : 0) + 9;   // 8 x 8 luma, diagonal scan
            else sig_ctx += 9;
          }
          const bool sig = level_at(i, p) != 0;
          cabac_.decision(kCtxSigCoeff + sig_ctx + (c_idx > 0 ? 27 : 0), sig);
          if (sig) {
            ++num_sig;
            infer_dc = false;
          }
        }
        if (num_sig == 0) continue;
        int ctx_set = (i == 0 || c_idx > 0) ? 0 : 2;
        if (c1 == 0) ++ctx_set;
        c1 = 1;
        int num_g1 = 0, last_g1_pos = -1;
        uint8_t g1[16] = {}, g2[16] = {};
        for (int p = 15; p >= 0; --p) {
          const int v = level_at(i, p);
          if (v == 0 || num_g1 >= 8) continue;
          const int a = v < 0 ? -v : v;
          g1[p] = a > 1;
          cabac_.decision(kCtxGreater1 + ctx_set * 4 + c1 + (c_idx > 0 ? 16 : 0), g1[p]);
          ++num_g1;
          if (g1[p]) {
            c1 = 0;
            if (last_g1_pos == -1) last_g1_pos = p;
          } else if (c1 > 0 && c1 < 3) {
            ++c1;
          }
        }
        if (last_g1_pos != -1) {
          const int v = level_at(i, last_g1_pos);
          g2[last_g1_pos] = (v < 0 ? -v : v) > 2;
          cabac_.decision(kCtxGreater2 + ctx_set + (c_idx > 0 ? 4 : 0), g2[last_g1_pos]);
        }
        for (int p = 15; p >= 0; --p)
          if (level_at(i, p) != 0) cabac_.bypass(level_at(i, p) < 0);   // coeff_sign_flag
        int num_sig_coeff = 0, rice = 0;
        for (int p = 15; p >= 0; --p) {
          const int v = level_at(i, p);
          if (v == 0) continue;
          const int a = v < 0 ? -v : v;
          const int base = 1 + g1[p] + g2[p];
          if (base == ((num_sig_coeff < 8) ? ((p == last_g1_pos) ? 3 : 2) : 1)) {
            write_remaining(static_cast<uint32_t>(a - base), rice);
            if (a > (3 << rice)) rice = rice + 1 < 4 ? rice + 1 : 4;
          }
          ++num_sig_coeff;
        }
      }
    }

    void coding_unit(uint32_t x0, uint32_t y0) {
      using namespace hardware::h265;
      // The intra candidates: planar (mode 0) and DC (mode 1) prediction with the transformed residual of the luma block and of each
      // chroma block (chroma mode 4 follows luma); the closer one is coded.
      int src_y[64], src_c[2][16];
      for (int y = 0; y < 8; ++y)
        for (int x = 0; x < 8; ++x) src_y[y * 8 + x] = in_y[uint64_t(y0 + y) * luma_pitch + x0 + x];
      for (int c = 0; c < 2; ++c)
        for (int y = 0; y < 4; ++y)
          for (int x = 0; x < 4; ++x) src_c[c][y * 4 + x] = in_c[uint64_t(y0 / 2 + y) * chroma_pitch + (x0 / 2 + x) * 2 + c];
      auto clip = [](int v) { return v < 0 ? 0 : (v > 255 ? 255 : v); };
      auto nonzero = [](const int* levels, int count) {
        bool any = false;
        for (int i = 0; i < count; ++i) any |= levels[i] != 0;
        return any;
      };
      const int qpc = chroma_qp(qp);
      struct Candidate {
        int pred_y[64], pred_c[2][16];
        int levels_y[64], res_y[64], levels_c[2][16], res_c[2][16];
        int64_t error = 0;
      };
      Candidate candidates[2];
      for (int mode = 0; mode < 2; ++mode) {
        Candidate& k = candidates[mode];
        predict(rec_y, rec_pitch, 1, int(x0), int(y0), 8, 0, true, mode, k.pred_y);
        transform_block(src_y, k.pred_y, 8, qp, k.levels_y, k.res_y);
        for (int i = 0; i < 64; ++i) {
          const int d = src_y[i] - clip(k.pred_y[i] + k.res_y[i]);
          k.error += d * d;
        }
        for (int c = 0; c < 2; ++c) {
          predict(rec_c + c, rec_crow, 2, int(x0 / 2), int(y0 / 2), 4, 1, false, mode, k.pred_c[c]);
          transform_block(src_c[c], k.pred_c[c], 4, qpc, k.levels_c[c], k.res_c[c]);
          for (int i = 0; i < 16; ++i) {
            const int d = src_c[c][i] - clip(k.pred_c[c][i] + k.res_c[c][i]);
            k.error += d * d;
          }
        }
      }
      const int mode = candidates[1].error < candidates[0].error ? 1 : 0;
      const Candidate& chosen = candidates[mode];
      const int64_t intra_error = chosen.error;
      int64_t skip_error = 0;
      bool skip = false;
      if (p) {
        for (int y = 0; y < 8; ++y)
          for (int x = 0; x < 8; ++x) {
            const int d = src_y[y * 8 + x] - ref_y[uint64_t(y0 + y) * rec_pitch + x0 + x];
            skip_error += d * d;
          }
        for (int c = 0; c < 2; ++c)
          for (int y = 0; y < 4; ++y)
            for (int x = 0; x < 4; ++x) {
              const int d = src_c[c][y * 4 + x] - ref_c[uint64_t(y0 / 2 + y) * rec_crow + (x0 / 2 + x) * 2 + c];
              skip_error += d * d;
            }
        skip = skip_error <= intra_error + 32;   // (a little slack: skipping costs almost no bits)
        const int ctx = int(x0 > 0 && skip_[uint64_t(y0 / 8) * bw_ + (x0 / 8 - 1)]) + int(y0 > 0 && skip_[uint64_t(y0 / 8 - 1) * bw_ + x0 / 8]);
        cabac_.decision(kCtxSkip + ctx, skip);   // cu_skip_flag
      }
      const uint64_t block = uint64_t(y0 / 8) * bw_ + x0 / 8;
      if (skip) {
        cabac_.decision(kCtxMergeIdx, 0);   // merge_idx 0 (five candidates): the reference's block, no motion
        for (int y = 0; y < 8; ++y)
          for (int x = 0; x < 8; ++x) rec_y[uint64_t(y0 + y) * rec_pitch + x0 + x] = ref_y[uint64_t(y0 + y) * rec_pitch + x0 + x];
        for (int y = 0; y < 4; ++y)
          for (int x = 0; x < 8; ++x)
            rec_c[uint64_t(y0 / 2 + y) * rec_crow + x0 + x] = ref_c[uint64_t(y0 / 2 + y) * rec_crow + x0 + x];
        skip_[block] = 1;
        mode_[block] = 1;
        decoded_[block] = 1;
        ++skipped;
        return;
      }
      const bool cbf_y = nonzero(chosen.levels_y, 64), cbf_cb = nonzero(chosen.levels_c[0], 16), cbf_cr = nonzero(chosen.levels_c[1], 16);
      if (p) cabac_.decision(kCtxPredMode, 1);   // pred_mode_flag: intra
      cabac_.decision(kCtxPartMode, 1);          // part_mode 2Nx2N
      cabac_.decision(kCtxPrevIntraLuma, 1);     // prev_intra_luma_pred_flag
      // 8.4.2: the candidates from the left and above blocks (DC when not available, not intra, or above the coding tree block), then
      // the list {planar, DC, vertical} when they match, otherwise {A, B, vertical} (both planar and DC are among A and B).
      const int cand_a = x0 > 0 && block_decoded(int(x0) - 1, int(y0)) && !skip_[block - 1] ? mode_[block - 1] : 1;
      const int cand_b = (y0 & 63) != 0 && !skip_[block - bw_] ? mode_[block - bw_] : 1;
      const int list0 = cand_a == cand_b ? 0 : cand_a;
      const int mpm_idx = mode == list0 ? 0 : 1;
      cabac_.bypass(mpm_idx != 0);               // mpm_idx, truncated rice with cMax 2: '0' or '10'
      if (mpm_idx) cabac_.bypass(0);
      cabac_.decision(kCtxChromaPred, 0);        // intra_chroma_pred_mode 4 (as luma)
      cabac_.decision(kCtxSplitTransform + 2, 0);   // split_transform_flag (log2 3: context 5 - 3)
      cabac_.decision(kCtxCbfChroma + 0, cbf_cb);
      cabac_.decision(kCtxCbfChroma + 0, cbf_cr);
      cabac_.decision(kCtxCbfLuma + 1, cbf_y);
      if (cbf_y) residual(chosen.levels_y, 3, 0);
      if (cbf_cb) residual(chosen.levels_c[0], 2, 1);
      if (cbf_cr) residual(chosen.levels_c[1], 2, 2);
      for (int y = 0; y < 8; ++y)
        for (int x = 0; x < 8; ++x)
          rec_y[uint64_t(y0 + y) * rec_pitch + x0 + x] = static_cast<uint8_t>(clip(chosen.pred_y[y * 8 + x] + (cbf_y ? chosen.res_y[y * 8 + x] : 0)));
      for (int c = 0; c < 2; ++c) {
        const bool coded = c == 0 ? cbf_cb : cbf_cr;
        for (int y = 0; y < 4; ++y)
          for (int x = 0; x < 4; ++x)
            rec_c[uint64_t(y0 / 2 + y) * rec_crow + (x0 / 2 + x) * 2 + c] =
                static_cast<uint8_t>(clip(chosen.pred_c[c][y * 4 + x] + (coded ? chosen.res_c[c][y * 4 + x] : 0)));
      }
      skip_[block] = 0;
      mode_[block] = static_cast<uint8_t>(mode);
      decoded_[block] = 1;
      ++intra;
    }
  };

  void encode(const Task& task) {
    ++encodes;
    const auto session = sessions.find(task.session);
    if (session != sessions.end() && session->second.standard == kStandardAv1) {
      encode_av1(task, session->second);
      return;
    }
    const bool hevc = session != sessions.end() && session->second.standard == kStandardHevc;
    if (session == sessions.end() || task.enc_params.empty() || task.ctx.empty() || task.slice_header.size() != 50 || task.bitstream.empty() ||
        task.feedback.empty() ||
        (generation_ >= 5 && (task.ctx_override.empty() || (hevc ? task.hevc_params.size() != 19 : task.h264_params.empty()))) ||
        (hevc && !task.h264_params.empty())) {
      ++problems;
      return;
    }
    const uint32_t width = session->second.width, height = session->second.height;
    const std::vector<uint32_t>& e = task.enc_params;
    Encode out;
    out.standard = session->second.standard;
    out.pic_type = at(e, 2);
    const bool p_picture = out.pic_type == 1;
    if (generation_ >= 5) {
      out.reconstructed = at(e, 11);
      if (hevc) out.reference = at(task.hevc_params, 17) != 0 ? at(task.hevc_params, 2) : 0xFFFFFFFFu;
      else out.reference = at(task.h264_params, 39) != 0 ? at(task.h264_params, 7) : 0xFFFFFFFFu;
    } else {
      out.reference = at(e, 11);
      out.reconstructed = at(e, 12);
    }
    out.qp = generation_ >= 5 ? (p_picture ? last_qp_p_ : last_qp_i_) : last_qp_;

    // Surfaces.
    const uint32_t luma_pitch = at(e, 8), chroma_pitch = at(e, 9);
    const uint8_t* in_y = memory(address(e, 4), uint64_t{luma_pitch} * height);
    const uint8_t* in_c = memory(address(e, 6), uint64_t{chroma_pitch} * (height / 2));
    const uint64_t ctx = address(task.ctx, 2);
    uint32_t rec_pitch = 0, rec_cpitch = 0, count = 0;
    auto slot_offsets = [&](uint32_t slot, uint64_t* luma, uint64_t* chroma) {
      if (generation_ >= 5) {
        *luma = at(task.ctx_override, 2 + 3 * slot);
        *chroma = at(task.ctx_override, 3 + 3 * slot);
      } else {
        const uint32_t stride = generation_ == 4 ? 4 : 2;
        *luma = at(task.ctx, 8 + stride * slot);
        *chroma = at(task.ctx, 9 + stride * slot);
      }
    };
    if (generation_ >= 5) {
      count = at(task.ctx, 4);
      rec_pitch = at(task.ctx, 7);
      rec_cpitch = at(task.ctx, 10);
    } else {
      rec_pitch = at(task.ctx, 5);
      rec_cpitch = at(task.ctx, 6);
      count = at(task.ctx, 7);
    }
    if (!in_y || !in_c || out.reconstructed >= count || (p_picture && out.reference >= count) || rec_pitch < width || rec_cpitch < width / (generation_ >= 5 ? 2 : 1)) {
      ++problems;
      return;
    }
    uint64_t rl = 0, rc = 0, fl = 0, fc = 0;
    slot_offsets(out.reconstructed, &rl, &rc);
    if (p_picture) slot_offsets(out.reference, &fl, &fc);
    // The chroma planes of the reconstruction are interleaved (NV12): VCN 5's chroma pitch counts one plane of half width, so the
    // interleaved row is twice that.
    const uint32_t rec_crow = generation_ >= 5 ? rec_cpitch * 2 : rec_cpitch;
    uint8_t* rec_y = memory(ctx + rl, uint64_t{rec_pitch} * height);
    uint8_t* rec_c = memory(ctx + rc, uint64_t{rec_crow} * (height / 2));
    const uint8_t* ref_y = p_picture ? memory(ctx + fl, uint64_t{rec_pitch} * height) : nullptr;
    const uint8_t* ref_c = p_picture ? memory(ctx + fc, uint64_t{rec_crow} * (height / 2)) : nullptr;
    if (!rec_y || !rec_c || (p_picture && (!ref_y || !ref_c))) {
      ++problems;
      return;
    }

    // The NAL unit: the template, its inserted values, the slice data.
    Bits bits;
    uint32_t cursor = 0;
    bool ended = false;
    for (uint32_t j = 0; j < 16 && !ended; ++j) {
      const uint32_t instruction = at(task.slice_header, 18 + 2 * j), n = at(task.slice_header, 19 + 2 * j);
      switch (instruction) {
        case 0: ended = true; break;                                   // END
        case 1:                                                        // COPY
          for (uint32_t k = 0; k < n; ++k, ++cursor) {
            if (cursor >= 16 * 32) { ++problems; return; }
            bits.bit(at(task.slice_header, 2 + cursor / 32) >> (31 - cursor % 32));
          }
          break;
        case 0x00020000:                                               // H.264 FIRST_MB
          if (hevc) { ++unknown; return; }
          bits.ue(0);
          break;
        case 0x00020001:                                               // H.264 SLICE_QP_DELTA
          if (hevc) { ++unknown; return; }
          bits.se(static_cast<int32_t>(out.qp) - 26);
          break;
        case 0x00010001:                                               // HEVC FIRST_SLICE
          if (!hevc) { ++unknown; return; }
          bits.bit(1);
          break;
        case 0x00010002:                                               // HEVC SLICE_SEGMENT (the first segment: nothing)
        case 0x00010000:                                               // HEVC DEPENDENT_SLICE_END
          if (!hevc) { ++unknown; return; }
          break;
        case 0x00010003:                                               // HEVC SLICE_QP_DELTA
          if (!hevc) { ++unknown; return; }
          bits.se(static_cast<int32_t>(out.qp) - 26);
          break;
        default: ++unknown; return;
      }
    }
    if (!ended) ++problems;
    if (hevc) {
      bits.bit(1);   // byte_alignment(): alignment_bit_equal_to_one, then zeros
      bits.align_zero();
      HevcCoder coder(bits);
      coder.width = width;
      coder.height = height;
      coder.p = p_picture;
      coder.qp = static_cast<int>(out.qp);
      coder.in_y = in_y;
      coder.in_c = in_c;
      coder.luma_pitch = luma_pitch;
      coder.chroma_pitch = chroma_pitch;
      coder.rec_y = rec_y;
      coder.rec_c = rec_c;
      coder.ref_y = ref_y;
      coder.ref_c = ref_c;
      coder.rec_pitch = rec_pitch;
      coder.rec_crow = rec_crow;
      coder.code();
      out.luma.resize(uint64_t{width} * height);
      for (uint32_t y = 0; y < height; ++y) memcpy(&out.luma[uint64_t{y} * width], rec_y + uint64_t{y} * rec_pitch, width);
      out.skipped = coder.skipped;
      out.intra = coder.intra;
      bits.align_zero();
      finish(task, out, bits);
      return;
    }
    const uint32_t mbs_w = width / 16, mbs_h = height / 16;
    uint32_t run = 0;
    for (uint32_t my = 0; my < mbs_h; ++my) {
      for (uint32_t mx = 0; mx < mbs_w; ++mx) {
        bool same = p_picture;
        for (uint32_t y = 0; same && y < 16; ++y)
          same = memcmp(in_y + uint64_t{my * 16 + y} * luma_pitch + mx * 16, ref_y + uint64_t{my * 16 + y} * rec_pitch + mx * 16, 16) == 0;
        for (uint32_t y = 0; same && y < 8; ++y)
          same = memcmp(in_c + uint64_t{my * 8 + y} * chroma_pitch + mx * 16, ref_c + uint64_t{my * 8 + y} * rec_crow + mx * 16, 16) == 0;
        for (uint32_t y = 0; y < 16; ++y)
          memcpy(rec_y + uint64_t{my * 16 + y} * rec_pitch + mx * 16, in_y + uint64_t{my * 16 + y} * luma_pitch + mx * 16, 16);
        for (uint32_t y = 0; y < 8; ++y)
          memcpy(rec_c + uint64_t{my * 8 + y} * rec_crow + mx * 16, in_c + uint64_t{my * 8 + y} * chroma_pitch + mx * 16, 16);
        if (same) {
          ++run;
          ++out.skipped;
          continue;
        }
        if (p_picture) {
          bits.ue(run);   // mb_skip_run
          run = 0;
        }
        bits.ue(p_picture ? 30 : 25);   // mb_type I_PCM
        bits.align_zero();
        for (uint32_t y = 0; y < 16; ++y)
          for (uint32_t x = 0; x < 16; ++x) bits.put(in_y[uint64_t{my * 16 + y} * luma_pitch + mx * 16 + x], 8);
        for (uint32_t plane = 0; plane < 2; ++plane)
          for (uint32_t y = 0; y < 8; ++y)
            for (uint32_t x = 0; x < 8; ++x) bits.put(in_c[uint64_t{my * 8 + y} * chroma_pitch + mx * 16 + 2 * x + plane], 8);
        ++out.pcm;
      }
    }
    if (p_picture && run != 0) bits.ue(run);
    bits.bit(1);
    bits.align_zero();
    finish(task, out, bits);
  }

  // --- AV1

  void problem(int line) {
    ++problems;
    problem_lines.push_back(line);
  }

  // The tile geometry of AV1 5.9.15 for a frame (superblocks of 64), written out from the specification.
  struct Av1Geometry {
    uint32_t sb_cols = 0, sb_rows = 0, min_log2_cols = 0, max_log2_cols = 0, max_log2_rows = 0, min_log2_tiles = 0;
    static uint32_t tile_log2(uint32_t block, uint32_t target) {
      uint32_t k = 0;
      while ((uint64_t{block} << k) < target) ++k;
      return k;
    }
    Av1Geometry(uint32_t w, uint32_t h) {
      const uint32_t mi_cols = 2 * ((w + 7) >> 3), mi_rows = 2 * ((h + 7) >> 3);
      sb_cols = (mi_cols + 15) >> 4;
      sb_rows = (mi_rows + 15) >> 4;
      max_log2_cols = tile_log2(1, sb_cols < 64 ? sb_cols : 64);
      max_log2_rows = tile_log2(1, sb_rows < 64 ? sb_rows : 64);
      min_log2_cols = tile_log2(64, sb_cols);   // MAX_TILE_WIDTH 4096 / 64
      const uint32_t area = tile_log2(2304, sb_cols * sb_rows);   // MAX_TILE_AREA 4096 * 2304 / 64^2
      min_log2_tiles = min_log2_cols > area ? min_log2_cols : area;
    }
  };

  // One instruction of the bitstream-instruction packet.
  struct Instruction {
    uint32_t type = 0, start_type = 0;
    std::vector<uint8_t> bits;   // COPY: one entry a bit
  };

  // Splits the packet into instructions (false: a malformed stream).
  static bool parse_instructions(const std::vector<uint32_t>& p, std::vector<Instruction>* out) {
    size_t i = 2;
    while (i < p.size()) {
      const uint32_t size = p[i], type = at(p, i + 1);
      if (size < 8 || size % 4 != 0 || i + size / 4 > p.size()) return false;
      Instruction ins;
      ins.type = type;
      if (type == 1) {
        const uint32_t n = at(p, i + 2);
        if (n == 0 || size != 12 + (n + 31) / 32 * 4) return false;
        for (uint32_t k = 0; k < n; ++k) ins.bits.push_back(static_cast<uint8_t>((p[i + 3 + k / 32] >> (31 - k % 32)) & 1));
      } else if (type == 2) {
        if (size != 12) return false;
        ins.start_type = at(p, i + 2);
      } else if (size != 8) {
        return false;
      }
      out->push_back(ins);
      i += size / 4;
      if (type == 0) return i == p.size();
    }
    return false;   // no END
  }

  // Reads the copied bits in order (the frame header fields the session wrote).
  struct CopyReader {
    const std::vector<uint8_t>& bits;
    size_t pos = 0;
    bool overrun = false;
    uint32_t u(uint32_t n) {
      uint32_t v = 0;
      for (uint32_t k = 0; k < n; ++k) {
        if (pos >= bits.size()) { overrun = true; return 0; }
        v = (v << 1) | bits[pos++];
      }
      return v;
    }
  };

  void encode_av1(const Task& task, Session& session) {
    const bool five = generation_ >= 5;
    if (!allocator || task.enc_params.empty() || task.ctx.empty() || task.bitstream.empty() || task.feedback.empty() ||
        !task.slice_header.empty() || !task.h264_params.empty() || !task.hevc_params.empty() ||
        task.av1_spec_misc.size() != (five ? 50u : 12u) || task.av1_instructions.size() < 3 || task.av1_cdf.size() != 5 ||
        (five && (task.ctx_override.empty() || task.av1_tile_config.size() != 90 || task.av1_params.size() != 12))) {
      problem(__LINE__);
      return;
    }
    const uint32_t width = session.width, height = session.height;
    const std::vector<uint32_t>& e = task.enc_params;
    const std::vector<uint32_t>& m = task.av1_spec_misc;
    // disable_cdf_update and disable_frame_end_update_cdf: dwords 5, 6 (VCN 4), 40, 41 (VCN 5, after the CDEF strengths).
    const uint32_t cdf_update_at = five ? 40 : 5;
    Encode out;
    out.standard = kStandardAv1;
    out.pic_type = at(e, 2);
    const bool p_picture = out.pic_type == 1;
    if (five) {
      out.reconstructed = at(e, 11);
      const std::vector<uint32_t>& a = task.av1_params;
      out.reference = p_picture ? at(a, 2) : 0xFFFFFFFFu;
      for (uint32_t k = 0; k < 7; ++k)
        if (at(a, 2 + k) != (p_picture ? out.reference : 0xFFFFFFFFu)) problem(__LINE__);
      if (at(a, 9) != (p_picture ? 0u : 0xFFFFFFFFu) || at(a, 10) != 0xFFFFFFFFu) problem(__LINE__);
    } else {
      out.reference = at(e, 11);
      out.reconstructed = at(e, 12);
    }
    out.qp = five ? (p_picture ? last_qp_p_ : last_qp_i_) : last_qp_;
    out.base_q_idx = out.qp;
    out.mv_precision = at(m, 3);
    if (at(m, 2) != 0 || at(m, 4) != 0 || (out.mv_precision != 0 && out.mv_precision != 0x10) || out.qp == 0 || out.qp > 255) {
      problem(__LINE__);   // palette, CDEF or a precision the stand-in coder does not model
      return;
    }

    // The CDF default table: the session's buffer of 22 528 bytes.
    const std::vector<uint32_t>& c = task.av1_cdf;
    out.use_cdf_default = at(c, 2) == 1;
    const uint64_t cdf_address = five ? address(c, 3) : (uint64_t{at(c, 4)} << 32) | at(c, 3);
    const uint8_t* cdf = memory(cdf_address, kAv1CdfBytes);
    if (!cdf) {
      problem(__LINE__);
      return;
    }
    out.cdf_matches = expected_cdf.size() == kAv1CdfBytes && memcmp(cdf, expected_cdf.data(), kAv1CdfBytes) == 0;

    // Surfaces (as for H.264 and H.265).
    const uint32_t luma_pitch = at(e, 8), chroma_pitch = at(e, 9);
    const uint8_t* in_y = memory(address(e, 4), uint64_t{luma_pitch} * height);
    const uint8_t* in_c = memory(address(e, 6), uint64_t{chroma_pitch} * (height / 2));
    const uint64_t ctx = address(task.ctx, 2);
    const uint32_t count = five ? at(task.ctx, 4) : at(task.ctx, 7);
    const uint32_t rec_pitch = five ? at(task.ctx, 7) : at(task.ctx, 5), rec_cpitch = five ? at(task.ctx, 10) : at(task.ctx, 6);
    if (!in_y || !in_c || out.reconstructed >= count || (p_picture && out.reference >= count) || rec_pitch < width ||
        rec_cpitch < width / (five ? 2 : 1)) {
      problem(__LINE__);
      return;
    }
    auto slot_offsets = [&](uint32_t slot, uint64_t* luma, uint64_t* chroma) {
      if (five) {
        *luma = at(task.ctx_override, 2 + 3 * slot);
        *chroma = at(task.ctx_override, 3 + 3 * slot);
      } else {
        *luma = at(task.ctx, 8 + 4 * slot);
        *chroma = at(task.ctx, 9 + 4 * slot);
      }
    };
    out.cdf_offset = five ? at(task.ctx, 17 + 15 * out.reconstructed) : at(task.ctx, 10 + 4 * out.reconstructed);
    out.cdef_offset = five ? at(task.ctx, 18 + 15 * out.reconstructed) : at(task.ctx, 11 + 4 * out.reconstructed);
    out.sdb_offset = task.ctx.back();
    uint64_t rl = 0, rc = 0, fl = 0, fc = 0;
    slot_offsets(out.reconstructed, &rl, &rc);
    if (p_picture) slot_offsets(out.reference, &fl, &fc);
    const uint32_t rec_crow = five ? rec_cpitch * 2 : rec_cpitch;
    uint8_t* rec_y = memory(ctx + rl, uint64_t{rec_pitch} * height);
    uint8_t* rec_c = memory(ctx + rc, uint64_t{rec_crow} * (height / 2));
    const uint8_t* ref_y = p_picture ? memory(ctx + fl, uint64_t{rec_pitch} * height) : nullptr;
    const uint8_t* ref_c = p_picture ? memory(ctx + fc, uint64_t{rec_crow} * (height / 2)) : nullptr;
    if (!rec_y || !rec_c || (p_picture && (!ref_y || !ref_c))) {
      problem(__LINE__);
      return;
    }

    // The instructions, and the frame header fields of the first OBU's first copy after OBU_SIZE.
    std::vector<Instruction> ins;
    if (!parse_instructions(task.av1_instructions, &ins)) {
      ++unknown;
      return;
    }
    out.instructions = static_cast<uint32_t>(ins.size());
    const std::vector<uint8_t>* header_bits = nullptr;
    for (size_t k = 0; k + 1 < ins.size(); ++k)
      if (ins[k].type == 3 && ins[k + 1].type == 1) {
        header_bits = &ins[k + 1].bits;
        break;
      }
    if (!header_bits) {
      problem(__LINE__);
      return;
    }
    CopyReader h{*header_bits};
    const uint32_t show_existing = h.u(1);
    out.frame_type = h.u(2);
    const uint32_t show_frame = h.u(1);
    const uint32_t error_resilient = out.frame_type == 0 ? 1 : h.u(1);
    const uint32_t disable_cdf_update = h.u(1);
    const uint32_t size_override = h.u(1);
    out.order_hint = h.u(8);
    uint32_t primary_ref_frame = 7;
    out.refresh = 0xFF;
    if (out.frame_type != 0) {
      primary_ref_frame = h.u(3);
      out.refresh = h.u(8);
      if (h.u(1) != 0) problem(__LINE__);   // frame_refs_short_signaling
      for (uint32_t& idx : out.ref_frame_idx) idx = h.u(3);
    }
    if (h.overrun || show_existing != 0 || show_frame != 1 || error_resilient != (out.frame_type == 0 ? 1u : 0u) || size_override != 0 ||
        primary_ref_frame != 7 || out.frame_type != (p_picture ? 1u : 0u) || disable_cdf_update != at(m, cdf_update_at)) {
      problem(__LINE__);
      return;
    }
    if (five && at(task.av1_params, 11) != out.order_hint) problem(__LINE__);

    // The planes in 16 bits: the source (NV12 input), the reference, the reconstruction.
    const uint32_t cw = (width + 1) / 2, ch = (height + 1) / 2;
    std::vector<uint16_t> sy(uint64_t{width} * height), su(uint64_t{cw} * ch), sv(su.size());
    std::vector<uint16_t> fy(sy.size()), fu(su.size()), fv(su.size()), ry(sy.size()), ru(su.size()), rv(su.size());
    for (uint32_t y = 0; y < height; ++y)
      for (uint32_t x = 0; x < width; ++x) {
        sy[uint64_t{y} * width + x] = in_y[uint64_t{y} * luma_pitch + x];
        if (p_picture) fy[uint64_t{y} * width + x] = ref_y[uint64_t{y} * rec_pitch + x];
      }
    for (uint32_t y = 0; y < ch; ++y)
      for (uint32_t x = 0; x < cw; ++x) {
        su[uint64_t{y} * cw + x] = in_c[uint64_t{y} * chroma_pitch + 2 * x];
        sv[uint64_t{y} * cw + x] = in_c[uint64_t{y} * chroma_pitch + 2 * x + 1];
        if (p_picture) {
          fu[uint64_t{y} * cw + x] = ref_c[uint64_t{y} * rec_crow + 2 * x];
          fv[uint64_t{y} * cw + x] = ref_c[uint64_t{y} * rec_crow + 2 * x + 1];
        }
      }
    using namespace hardware;
    Av1EncPicture pic;
    pic.seq.width = width;
    pic.seq.height = height;
    pic.seq.order_hint_bits = 8;
    pic.type = p_picture ? Av1EncFrameType::Inter : Av1EncFrameType::Key;
    pic.disable_cdf_update = disable_cdf_update != 0;
    pic.disable_frame_end_update_cdf = at(m, cdf_update_at + 1) != 0;
    pic.allow_high_precision_mv = out.mv_precision == 0;
    pic.order_hint = out.order_hint;
    pic.refresh_frame_flags = static_cast<uint8_t>(out.refresh);
    pic.base_q_idx = static_cast<uint8_t>(out.qp);
    const EncPlanes16 reference{ArrayView<const uint16_t>(fy.data(), fy.size()), ArrayView<const uint16_t>(fu.data(), fu.size()),
                                ArrayView<const uint16_t>(fv.data(), fv.size()), width, height};
    if (p_picture) {
      const auto hint = session.order_hints.find(out.reference);
      for (uint32_t k = 0; k < 7; ++k) {
        pic.ref_frame_idx[k] = static_cast<uint8_t>(out.ref_frame_idx[k]);
        Av1EncReference& slot = pic.slots[out.ref_frame_idx[k] & 7];
        slot.valid = true;
        slot.picture = reference;
        slot.order_hint = hint != session.order_hints.end() ? hint->second : 0;
        slot.frame_type = Av1EncFrameType::Inter;
      }
    }
    if (!Av1PictureEncoder::tile_layout(width, height, &pic.tiles)) {
      problem(__LINE__);
      return;
    }
    out.tiles = pic.tiles.cols * pic.tiles.rows;
    if (five) {
      const std::vector<uint32_t>& t = task.av1_tile_config;
      bool same = at(t, 2) == pic.tiles.cols && at(t, 3) == pic.tiles.rows && at(t, 22) == 1 && at(t, 23) == 0 && at(t, 55) == out.tiles - 1 &&
                  at(t, 87) == 2 && at(t, 88) == 0 && at(t, 89) == 3;
      for (uint32_t k = 0; k < pic.tiles.cols && k < 2; ++k) same = same && at(t, 4 + k) == pic.tiles.col_width_sb[k];
      for (uint32_t k = 0; k < pic.tiles.rows && k < 16; ++k) same = same && at(t, 6 + k) == pic.tiles.row_height_sb[k];
      if (!same) problem(__LINE__);
    } else if (at(m, 7) != out.tiles) {
      problem(__LINE__);
    }
    const EncPlanes16 source{ArrayView<const uint16_t>(sy.data(), sy.size()), ArrayView<const uint16_t>(su.data(), su.size()),
                             ArrayView<const uint16_t>(sv.data(), sv.size()), width, height};
    const EncWritablePlanes16 recon{ArrayView<uint16_t>(ry.data(), ry.size()), ArrayView<uint16_t>(ru.data(), ru.size()),
                                    ArrayView<uint16_t>(rv.data(), rv.size()), width, height};
    Av1PictureEncoder coder(*allocator);
    ByteBuffer tile_data(*allocator);
    List<Av1EncTile> tiles(*allocator);
    Av1EncPostEncode post;
    EncStatistics statistics;
    if (coder.encode(pic, source, recon, &tile_data, &tiles, &post, &statistics) != Av1EncResult::Ok || post.primary_ref_frame != 7 ||
        tiles.count() != out.tiles) {
      problem(__LINE__);
      return;
    }
    out.intra = static_cast<uint32_t>(statistics.intra);
    out.skipped = static_cast<uint32_t>(statistics.skipped);
    const Av1Geometry g(width, height);

    // Plays the instructions.
    std::vector<uint8_t> stream;
    Bits obu_header, payload;
    uint32_t header_bit_count = 0, obu_type = 0;
    bool open = false, in_payload = false;
    auto put_bits = [&](uint32_t value, uint32_t n) {
      Bits& b = in_payload ? payload : obu_header;
      b.put(value, n);
      if (!in_payload) header_bit_count += n;
    };
    for (const Instruction& i : ins) {
      if (i.type != 2 && i.type != 0 && !open) {
        problem(__LINE__);
        return;
      }
      switch (i.type) {
        case 0: break;                                                       // END
        case 1:                                                              // COPY
          for (uint8_t b : i.bits) put_bits(b, 1);
          break;
        case 2:                                                              // OBU_START
          if (open || i.start_type < 1 || i.start_type > 3) { problem(__LINE__); return; }
          open = true;
          in_payload = false;
          obu_header = Bits();
          payload = Bits();
          header_bit_count = 0;
          break;
        case 3:                                                              // OBU_SIZE
          if (in_payload || header_bit_count != 8) { problem(__LINE__); return; }
          obu_type = (obu_header.bytes[0] >> 3) & 0xF;
          if ((obu_header.bytes[0] & 0x87) != 0x02) problem(__LINE__);         // forbidden bit, extension flag, has_size_field 1, reserved
          in_payload = true;
          break;
        case 4: {                                                            // OBU_END
          if (!in_payload) { problem(__LINE__); return; }
          if (obu_type == 3) {                                               // a frame header OBU: trailing_bits()
            payload.bit(1);
            payload.align_zero();
          }
          if (!payload.aligned()) { problem(__LINE__); return; }
          stream.insert(stream.end(), obu_header.bytes.begin(), obu_header.bytes.end());
          uint64_t size = payload.bytes.size();
          do {
            stream.push_back(static_cast<uint8_t>((size & 0x7F) | (size >= 0x80 ? 0x80 : 0)));
            size >>= 7;
          } while (size != 0);
          stream.insert(stream.end(), payload.bytes.begin(), payload.bytes.end());
          out.obu_types.push_back(obu_type);
          open = false;
          in_payload = false;
          break;
        }
        case 5:                                                              // ALLOW_HIGH_PRECISION_MV
          put_bits(pic.allow_high_precision_mv ? 1 : 0, 1);
          break;
        case 6:                                                              // DELTA_LF_PARAMS
          if (post.delta_q_present) put_bits(0, 1);                        // delta_lf_present
          break;
        case 7:                                                              // READ_INTERPOLATION_FILTER
          put_bits(0, 1);                                                    // is_filter_switchable
          put_bits(0, 2);                                                    // EIGHTTAP
          break;
        case 8:                                                              // LOOP_FILTER_PARAMS
          put_bits(0, 6);
          put_bits(0, 6);
          put_bits(0, 3);                                                    // sharpness
          put_bits(0, 1);                                                    // loop_filter_delta_enabled
          break;
        case 9:
          if (five) {                                                        // CONTEXT_UPDATE_TILE_ID
            put_bits(post.tiles.context_update_tile_id, post.tiles.cols_log2 + post.tiles.rows_log2);
          } else {                                                           // TILE_INFO
            put_bits(1, 1);                                                  // uniform_tile_spacing_flag
            for (uint32_t k = g.min_log2_cols; k < post.tiles.cols_log2; ++k) put_bits(1, 1);
            if (post.tiles.cols_log2 < g.max_log2_cols) put_bits(0, 1);
            const uint32_t min_rows = g.min_log2_tiles > post.tiles.cols_log2 ? g.min_log2_tiles - post.tiles.cols_log2 : 0;
            for (uint32_t k = min_rows; k < post.tiles.rows_log2; ++k) put_bits(1, 1);
            if (post.tiles.rows_log2 < g.max_log2_rows) put_bits(0, 1);
            if (post.tiles.cols_log2 + post.tiles.rows_log2 > 0) {
              put_bits(post.tiles.context_update_tile_id, post.tiles.cols_log2 + post.tiles.rows_log2);
              put_bits(3, 2);                                                // tile_size_bytes_minus_1
            }
          }
          break;
        case 0xA:
          put_bits(post.base_q_idx, 8);                                      // base_q_idx
          if (!five) put_bits(0, 4);                                         // (VCN 4) the three delta_coded 0, using_qmatrix 0
          break;
        case 0xB:                                                            // DELTA_Q_PARAMS
          if (post.base_q_idx != 0) {
            put_bits(post.delta_q_present ? 1 : 0, 1);
            if (post.delta_q_present) put_bits(post.delta_q_res, 2);
          }
          break;
        case 0xC: break;                                                     // CDEF_PARAMS (enable_cdef 0)
        case 0xD:                                                            // READ_TX_MODE
          put_bits(0, 1);                                                    // tx_mode_select: TX_MODE_LARGEST
          break;
        case 0xE: {                                                          // TILE_GROUP_OBU
          if (!in_payload) { problem(__LINE__); return; }
          payload.align_zero();
          if (out.tiles > 1) payload.bit(0);                                 // tile_start_and_end_present_flag
          payload.align_zero();
          const ConstByteView data = tile_data.view();
          for (uint64_t k = 0; k < tiles.count(); ++k) {
            const Av1EncTile& tile = tiles[k];
            if (tile.size == 0 || tile.offset + tile.size > data.size()) { problem(__LINE__); return; }
            if (k + 1 < tiles.count()) {
              const uint32_t minus1 = static_cast<uint32_t>(tile.size - 1);
              for (uint32_t byte = 0; byte < 4; ++byte) payload.put((minus1 >> (8 * byte)) & 0xFF, 8);
            }
            for (uint64_t b = 0; b < tile.size; ++b) payload.put(data[tile.offset + b], 8);
          }
          break;
        }
        default:
          ++unknown;
          return;
      }
    }
    if (open) problem(__LINE__);

    // The reconstruction into the reconstructed slot (NV12), its order hint for the frames that refer to it.
    for (uint32_t y = 0; y < height; ++y)
      for (uint32_t x = 0; x < width; ++x) rec_y[uint64_t{y} * rec_pitch + x] = static_cast<uint8_t>(ry[uint64_t{y} * width + x]);
    for (uint32_t y = 0; y < ch; ++y)
      for (uint32_t x = 0; x < cw; ++x) {
        rec_c[uint64_t{y} * rec_crow + 2 * x] = static_cast<uint8_t>(ru[uint64_t{y} * cw + x]);
        rec_c[uint64_t{y} * rec_crow + 2 * x + 1] = static_cast<uint8_t>(rv[uint64_t{y} * cw + x]);
      }
    session.order_hints[out.reconstructed] = out.order_hint;
    out.luma.assign(ry.begin(), ry.end());
    output(task, out, stream);
  }

  // The NAL unit with emulation prevention into the bitstream buffer, and the feedback.
  void finish(const Task& task, Encode& out, const Bits& bits) {
    std::vector<uint8_t> nal = {0, 0, 0, 1};
    uint32_t zeros = 0;
    for (size_t k = 0; k < bits.bytes.size(); ++k) {
      const uint8_t b = bits.bytes[k];
      if (k > 0 && zeros >= 2 && b <= 3) {
        nal.push_back(3);
        zeros = 0;
      }
      nal.push_back(b);
      zeros = k > 0 && b == 0 ? zeros + 1 : 0;
    }
    output(task, out, nal);
  }

  // The coded bytes into the bitstream buffer, and the feedback.
  void output(const Task& task, Encode& out, const std::vector<uint8_t>& nal) {
    const uint32_t buffer_size = at(task.bitstream, 5), offset = at(task.bitstream, 6);
    uint8_t* bs = memory(address(task.bitstream, 3), buffer_size);
    uint8_t* fb = memory(address(task.feedback, 3), 36);
    if (!bs || !fb || offset > buffer_size || nal.size() > buffer_size - offset) {
      ++problems;
      return;
    }
    if (no_output) {
      encoded.push_back(out);
      return;
    }
    memcpy(bs + offset, nal.data(), nal.size());
    out.bytes = static_cast<uint32_t>(nal.size());
    if (generation_ == kUvdEnc) {
      // radeon_uvd_enc_feedback_t (40 bytes).
      uint8_t* fb40 = memory(address(task.feedback, 3), 40);
      if (!fb40) {
        ++problems;
        return;
      }
      uint32_t words[10] = {};
      words[3] = uvd_failed_status ? 1u : 0u;
      words[4] = 1;
      words[5] = offset;
      words[6] = corrupt_feedback ? buffer_size + 1 : out.bytes;
      memcpy(fb40, words, sizeof(words));
      encoded.push_back(out);
      return;
    }
    uint32_t words[9] = {};
    words[1] = 1;
    words[6] = out.bytes;
    words[8] = corrupt_feedback ? out.bytes + 1 : 0;
    memcpy(fb, words, sizeof(words));
    encoded.push_back(out);
  }

  RegisterModel& mmio_;
  uint64_t rptr_offset_;
  int generation_;
  const uint32_t* ring_;
  uint32_t ring_dwords_;
  uint32_t last_qp_ = 26, last_qp_i_ = 26, last_qp_p_ = 26;
};

}  // namespace drivertest
