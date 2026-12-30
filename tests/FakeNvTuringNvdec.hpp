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

// A model of NVDEC running H.264 (docs/Hardware/Nvidia/TuringAndLater.md 13.2 and 13.3), behind the INvTuringVideoEngine interface the
// decode sessions use. Written from the document, not from the session's code:
//
// - memory: blocks at GPU virtual addresses of its own choosing (256-byte aligned, below 2^40, with unmapped gaps between them); every
//   address the methods carry must fall inside a mapped block with room for what is read or written there;
// - run(): decodes the 10.5 headers with MemoryAndFifo's reader, keeps the NVDEC methods of subchannel 4, and on EXECUTE decodes the
//   picture the methods and the nvdec_h264_pic_s describe; SEMAPHORE_D performs the release of SEMAPHORE_A-C;
// - the decode: the stream's syntax is taken from the slices in the bitstream buffer (behind start codes, at the offsets of the slice
//   table) and from the parameter sets the test hands the model (the engine knows them only as structure fields, which the model checks
//   against its own parse of them, field by field); the samples come from the CPU decoder's decode_external(), which decodes one
//   picture from the references it is told (the DPB entries of the structure: slot, field markings, long-term, order counts, FrameIdx)
//   into the slot CurrPicIdx names. The result is written into the slot's luma and chroma surfaces in block linear layout with the GOB
//   arrangement of 9.8 (TuringColor2D) and the pitch and GOB height of the structure, and nvdec_status_s is written. So a reference the
//   session names wrongly, a wrong order count, a wrong slot or a wrong surface layout shows up as samples that differ from the CPU
//   decoder's own decode of the stream.
// - a DPB entry with not_existing set reads the samples its surface holds: the model finds the picture it last wrote whose samples the
//   surface holds (the session copies the reference before the gap there) and reads that one.
//
// Failure switches: an allocation that fails, run() answering a status without running, the release not written, an error status.
#pragma once
#include <string.h>
#include <map>
#include <memory>
#include <string>
#include <vector>
#include "DmaArena.hpp"
#include "FakeNvTuringCheck.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoPush.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringStruct.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringVideo.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringVideoEngine.hpp"
#include "Hardware/VideoCodec/Software/H264.hpp"
#include "Hardware/VideoCodec/Software/H264Parser.hpp"

namespace nvturingtest {

class FakeNvTuringNvdec final : public hardware::nv_turing::INvTuringVideoEngine {
 public:
  using F = hardware::nv_turing::NvTuringFifoStatus;
  using Memory = hardware::nv_turing::NvTuringVideoMemory;

  explicit FakeNvTuringNvdec(drivertest::DmaArena& arena, uint16_t chipset = 0x164) : arena_(arena) {
    CHECK(hardware::nv_memfifo::nvmf_describe_chip(chipset, &chip));
    new_session();
  }

  // ---- switches ----
  hardware::nv_memfifo::NvMemFifoChip chip;
  uint32_t cls = 0xc5b0;
  bool running = true;
  int fail_allocation = -1;            // the allocation this many allocations from now fails (0: the next one)
  F run_result = F::Ok;                // anything else: run() answers it and the engine does nothing
  bool skip_release = false;           // EXECUTE runs, the semaphore is not written
  uint32_t error_status = 0;           // written into nvdec_status_s (with mbs_in_error) for every picture
  uint32_t mbs_in_error = 0;
  uint64_t generation = 1;             // what mapped() compares (a restart of the engine bumps it)
  // The stream's parameter set NAL units (Annex B) up to the picture being decoded: what the engine is told through the structure.
  std::vector<uint8_t> parameter_sets;

  // ---- records ----
  std::vector<std::string> violations;
  uint32_t executes = 0, runs = 0, releases_written = 0, live_blocks = 0;
  uint32_t non_existing_entries = 0, self_references = 0, max_references = 0, field_pictures = 0;
  uint32_t last_picture_index = 0;
  uint32_t last_control = 0;
  bool saw_scaling_lists = false;

  // A new stream: the CPU decoder that does the engine's decoding starts empty.
  void new_session() {
    engine_ = std::make_unique<hardware::H264Decoder>(arena_);
    written_.clear();
    keys_.clear();
  }
  bool clean() const { return violations.empty(); }

  // ---- INvTuringVideoEngine ----
  uint32_t video_class() const override { return running ? cls : 0; }

  bool allocate(uint64_t bytes, Memory* out) override {
    release(*out);
    if (!running || bytes == 0) return false;
    if (fail_allocation == 0) {
      fail_allocation = -1;
      return false;
    }
    if (fail_allocation > 0) --fail_allocation;
    if (!out->buffer.allocate(arena_, bytes, 4096)) return false;
    out->va = next_va_;
    out->generation = generation;
    next_va_ += ((out->buffer.size() + 0xffff) & ~uint64_t{0xffff}) + 0x10000;   // an unmapped gap after every block
    blocks_[out->va] = out->buffer.view();
    ++live_blocks;
    return true;
  }
  void release(Memory& memory) override {
    if (memory.va != 0 && blocks_.erase(memory.va) == 1) --live_blocks;
    memory.va = 0;
    memory.generation = 0;
    memory.buffer.release();
  }
  bool mapped(const Memory& memory) const override {
    return running && memory.va != 0 && memory.generation == generation && blocks_.count(memory.va) == 1;
  }

  F run(ArrayView<const uint32_t> words, uint64_t timeout_us) override {
    ++runs;
    if (timeout_us == 0) violation("run without a timeout");
    if (!running) return F::Unsupported;
    if (run_result != F::Ok) return run_result;
    hardware::nv_memfifo::NvMemFifoPushReader reader(chip, words);
    hardware::nv_memfifo::NvMemFifoPushCommand cmd;
    using K = hardware::nv_memfifo::NvMemFifoPushKind;
    while (reader.next(&cmd)) {
      if (cmd.kind == K::Immediate) {
        method(cmd.subchannel, cmd.method, cmd.value);
        continue;
      }
      for (uint64_t i = 0; i < cmd.data.size(); ++i) {
        const uint32_t m = cmd.kind == K::Increasing ? cmd.method + 4 * uint32_t(i) : cmd.kind == K::NonIncreasing ? cmd.method : (i == 0 ? cmd.method : cmd.method + 4);
        method(cmd.subchannel, m, cmd.data[i]);
      }
    }
    if (reader.error() != hardware::nv_memfifo::NvMemFifoPushError::None) violation("push buffer does not decode");
    return F::Ok;
  }

  // The bytes at a GPU virtual address (empty, and a violation, when they are not inside one mapped block).
  ByteView at(uint64_t va, uint64_t bytes, const char* what) {
    auto it = blocks_.upper_bound(va);
    if (it != blocks_.begin()) {
      --it;
      const uint64_t offset = va - it->first;
      if (offset <= it->second.size() && bytes <= it->second.size() - offset) return it->second.subview(offset, bytes);
    }
    violation(std::string(what) + " outside any mapped block");
    return ByteView();
  }

 private:
  static constexpr uint32_t kSubchannel = 4;

  void violation(const std::string& text) {
    if (violations.size() < 32) violations.push_back(text);
  }

  static uint32_t u32(ConstByteView b, uint64_t offset) {
    return b[offset] | uint32_t(b[offset + 1]) << 8 | uint32_t(b[offset + 2]) << 16 | uint32_t(b[offset + 3]) << 24;
  }
  static void put32(ByteView b, uint64_t offset, uint32_t v) {
    for (uint32_t i = 0; i < 4; ++i) b[offset + i] = uint8_t(v >> (8 * i));
  }
  uint64_t field(ConstByteView words, hardware::nv_turing::StructField f, uint32_t index = 0) {
    uint64_t v = 0;
    ArrayView<const uint32_t> w(reinterpret_cast<const uint32_t*>(words.data()), words.size() / 4);
    if (!hardware::nv_turing::nv_turing_struct_get(w, f, &v, index)) violation("structure field outside the structure");
    return v;
  }
  uint64_t offset_of(uint32_t m) { return uint64_t{state_[m]} << 8; }

  void method(uint32_t subchannel, uint32_t m, uint32_t value) {
    namespace N = hardware::nv_turing::vmthd::nvdec;
    if (subchannel != kSubchannel) violation("a video method off subchannel 4");
    state_[m] = value;
    if (m == N::kExecute) execute(value);
    if (m == N::kSemaphoreD) semaphore(value);
  }

  // 13.2: SEMAPHORE_A bits 7:0 address 39:32, B 31:0, C the payload; D bits 17:16 OPERATION (0 release), bit 0 four words.
  void semaphore(uint32_t d) {
    namespace N = hardware::nv_turing::vmthd::nvdec;
    const uint64_t address = (uint64_t{state_[N::kSemaphoreA] & 0xff} << 32) | state_[N::kSemaphoreB];
    if (((d >> 16) & 3) != 0) {
      violation("completion is not a release");
      return;
    }
    if ((d & 1) != 0) violation("completion with a timestamp (four words)");
    if (skip_release) return;
    const ByteView b = at(address, 4, "semaphore");
    if (b.empty()) return;
    if ((address & 3) != 0) violation("semaphore not 4-byte aligned");
    put32(b, 0, state_[N::kSemaphoreC]);
    ++releases_written;
  }

  // The 9.8 TuringColor2D GOB arrangement and block order for x_log2 = 0.
  static uint64_t block_linear(uint64_t pitch, uint32_t y_log2, uint64_t x, uint64_t y) {
    const uint64_t bh = uint64_t{8} << y_log2;
    const uint64_t block = (y / bh) * (pitch / 64) + x / 64;
    const uint64_t gob = (y % bh) / 8;
    const uint64_t gx = x % 64, gy = y % 8;
    const uint64_t in_gob = (gx / 32) * 256 + ((gy / 4) % 2) * 128 + ((gx / 16) % 2) * 64 + (gy % 4) * 16 + gx % 16;
    return block * 64 * bh + gob * 512 + in_gob;
  }

  void execute(uint32_t value) {
    namespace N = hardware::nv_turing::vmthd::nvdec;
    namespace P = hardware::nv_turing::vstruct::nvdec_h264_pic_s;
    namespace D = hardware::nv_turing::vstruct::nvdec_dpb_entry_s;
    namespace S = hardware::nv_turing::vstruct::nvdec_status_s;
    ++executes;
    if ((value & 1) != 0 || (value & 0x100) != 0) violation("EXECUTE with NOTIFY or AWAKEN");
    if (state_[N::kSetApplicationId] != 3) violation("application is not H264");
    const uint32_t control = state_[N::kSetControlParams];
    last_control = control;
    if ((control & 0xf) != 3 || ((control >> 4) & 1) == 0 || ((control >> 6) & 1) == 0 || ((control >> 13) & 1) == 0)
      violation("SET_CONTROL_PARAMS is not {H264, GPTIMER_ON, ERR_CONCEAL_ON, MBTIMER_ON}");
    last_picture_index = state_[N::kSetPictureIndex];

    const ByteView pic = at(offset_of(N::kSetDrvPicSetupOffset), P::kBytes, "picture structure");
    if (pic.empty()) return;
    // 13.3 step 1: the end-of-sequence marker, its flag, the timeout.
    static const uint8_t kEos[16] = {0, 0, 1, 0x0b, 0, 0, 1, 0x0b, 0, 0, 0, 0, 0, 0, 0, 0};
    if (memcmp(pic.data() + P::kEos.offset, kEos, 16) != 0 || pic[P::kExpliciteospresentflag.offset] != 1) violation("eos marker");
    if (u32(pic, P::kGptimerTimeoutValue.offset) != 81000000) violation("gptimer timeout");
    if (field(pic, P::kTileformat) != 1) violation("tile format is not block linear");
    const uint32_t stream_len = u32(pic, P::kStreamLen.offset), slices = u32(pic, P::kSliceCount.offset);
    if (stream_len < 16 || slices == 0) {
      violation("no stream");
      return;
    }
    const uint32_t bytes = stream_len - 16;
    const ByteView table = at(offset_of(N::kSetSliceOffsetsBufOffset), 4 * (uint64_t{slices} + 1), "slice table");
    const ByteView bits = at(offset_of(N::kSetInBufBaseOffset), bytes, "bitstream");
    if (table.empty() || bits.empty()) return;
    for (uint32_t i = 0; i <= slices; ++i) {
      const uint32_t o = u32(table, 4 * i);
      if (i > 0 && o <= u32(table, 4 * (i - 1))) violation("slice offsets do not increase");
      if (i == slices && o != bytes) violation("the last slice table entry is not the end of the stream");
      if (i < slices && (o + 3 > bytes || bits[o] != 0 || bits[o + 1] != 0 || bits[o + 2] != 1)) violation("a slice without its start code");
    }

    const uint32_t width_mbs = u32(pic, P::kPicwidthinmbs.offset), height_mbs = u32(pic, P::kFrameheightinmbs.offset);
    const uint32_t hist = u32(pic, P::kHistbuffersize.offset) * 256, mbhist = u32(pic, P::kMbhistBufferSize.offset);
    if (hist != ((width_mbs * 0x300 + 511) & ~511u) || mbhist != ((width_mbs * 104 + 255) & ~255u)) violation("history sizes");
    (void)at(offset_of(N::kSetHistoryOffset), hist, "history buffer");
    (void)at(offset_of(N::kH264SetMbhistBufOffset), mbhist, "mbhist buffer");
    (void)at(offset_of(N::kSetColocDataOffset), 64, "coloc buffer");
    const ByteView status = at(offset_of(N::kSetNvdecStatusOffset), S::kBytes, "status buffer");

    // The engine's view of the syntax, against the model's own parse of the parameter sets and the first slice.
    std::vector<uint8_t> unit = parameter_sets;
    unit.insert(unit.end(), bits.data(), bits.data() + bytes);
    hardware::H264StreamParser parser(arena_);
    List<hardware::H264Slice> parsed(arena_);
    if (!parser.parse(ConstByteView(unit.data(), unit.size()), &parsed) || parsed.view().empty()) {
      violation("the bitstream holds no slice");
      return;
    }
    const hardware::h264::SliceHeader& sh = parsed.view()[0].header;
    const hardware::h264::Sps* sps = parser.sps_for(sh);
    const hardware::h264::Pps* pps = parser.pps_for(sh);
    if (!sps || !pps) {
      violation("no parameter sets for the slice");
      return;
    }
    if (parsed.view().size() != slices) violation("slice count");
    auto expect = [&](bool ok, const char* what) {
      if (!ok) violation(std::string("field ") + what);
    };
    expect(int(u32(pic, P::kLog2MaxPicOrderCntLsbMinus4.offset)) == sps->log2_max_poc_lsb - 4, "log2_max_pic_order_cnt_lsb_minus4");
    expect((u32(pic, P::kDeltaPicOrderAlwaysZeroFlag.offset) != 0) == sps->delta_pic_order_always_zero, "delta_pic_order_always_zero_flag");
    expect((u32(pic, P::kFrameMbsOnlyFlag.offset) != 0) == sps->frame_mbs_only, "frame_mbs_only_flag");
    expect(int(width_mbs) == sps->mb_w && int(height_mbs) == sps->mb_h, "PicWidthInMbs / FrameHeightInMbs");
    expect((u32(pic, P::kEntropyCodingModeFlag.offset) != 0) == pps->cabac, "entropy_coding_mode_flag");
    expect((u32(pic, P::kPicOrderPresentFlag.offset) != 0) == pps->bottom_field_pic_order, "pic_order_present_flag");
    expect(int(u32(pic, P::kNumRefIdxL0ActiveMinus1.offset)) == pps->num_ref_idx_default[0] - 1, "num_ref_idx_l0");
    expect(int(u32(pic, P::kNumRefIdxL1ActiveMinus1.offset)) == pps->num_ref_idx_default[1] - 1, "num_ref_idx_l1");
    expect((u32(pic, P::kDeblockingFilterControlPresentFlag.offset) != 0) == pps->deblocking_control, "deblocking_filter_control_present_flag");
    expect((u32(pic, P::kRedundantPicCntPresentFlag.offset) != 0) == pps->redundant_pic_cnt_present, "redundant_pic_cnt_present_flag");
    expect((u32(pic, P::kTransform8x8ModeFlag.offset) != 0) == pps->transform_8x8, "transform_8x8_mode_flag");
    expect(u32(pic, P::kLumaBotOffset.offset) == width_mbs * 16, "luma_bot_offset");
    expect(u32(pic, P::kChromaBotOffset.offset) == u32(pic, P::kPitchChroma.offset) / 2, "chroma_bot_offset");
    const bool mbaff = field(pic, P::kMbaffframeflag) != 0;
    expect(mbaff == (sps->mbaff && !sh.field_pic), "MbaffFrameFlag");
    expect((field(pic, P::kDirect8x8InferenceFlag) != 0) == sps->direct_8x8_inference, "direct_8x8_inference_flag");
    expect((field(pic, P::kWeightedPredFlag) != 0) == pps->weighted_pred, "weighted_pred_flag");
    expect(int(field(pic, P::kWeightedBipredIdc)) == pps->weighted_bipred_idc, "weighted_bipred_idc");
    expect((field(pic, P::kConstrainedIntraPredFlag) != 0) == pps->constrained_intra_pred, "constrained_intra_pred_flag");
    expect((field(pic, P::kRefPicFlag) != 0) == (sh.nal_ref_idc != 0), "RefPicFlag");
    expect((field(pic, P::kFieldPicFlag) != 0) == sh.field_pic, "field_pic_flag");
    expect((field(pic, P::kBottomFieldFlag) != 0) == sh.bottom_field, "bottom_field_flag");
    expect(int(field(pic, P::kLog2MaxFrameNumMinus4)) == sps->log2_max_frame_num - 4, "log2_max_frame_num_minus4");
    expect(int(field(pic, P::kChromaFormatIdc)) == sps->chroma_format_idc, "chroma_format_idc");
    expect(int(field(pic, P::kPicOrderCntType)) == sps->poc_type, "pic_order_cnt_type");
    auto sext = [](uint64_t v, int bits) { return int((v ^ (uint64_t{1} << (bits - 1))) - (uint64_t{1} << (bits - 1))); };
    expect(sext(field(pic, P::kPicInitQpMinus26), 6) == pps->pic_init_qp - 26, "pic_init_qp_minus26");
    expect(sext(field(pic, P::kChromaQpIndexOffset), 5) == pps->chroma_qp_offset[0], "chroma_qp_index_offset");
    expect(sext(field(pic, P::kSecondChromaQpIndexOffset), 5) == pps->chroma_qp_offset[1], "second_chroma_qp_index_offset");
    expect(int(field(pic, P::kFrameNum)) == sh.frame_num, "frame_num");
    expect((field(pic, P::kQpprimeYZeroTransformBypassFlag) != 0) == sps->qpprime_bypass, "qpprime_y_zero_transform_bypass_flag");
    // Scaling lists: the effective lists of 7.4.2.1.1 / 7.4.2.2 in raster order, or flat 16.
    uint8_t w4[6][16], w8[2][64];
    const bool lists = sps->scaling_matrix_present || pps->scaling_matrix_present;
    if (lists) {
      parser.parameter_sets()->effective_scaling(*sps, *pps, w4, w8);
      saw_scaling_lists = true;
    }
    for (uint32_t i = 0; i < 96; ++i) expect(pic[P::kWeightscale.offset + i] == (lists ? w4[i / 16][i % 16] : 16), "WeightScale");
    for (uint32_t i = 0; i < 128; ++i) expect(pic[P::kWeightscale8x8.offset + i] == (lists ? w8[i / 64][i % 64] : 16), "WeightScale8x8");
    if (sh.field_pic) ++field_pictures;

    // The picture slots.
    const uint32_t cur = uint32_t(field(pic, P::kCurrpicidx));
    expect(cur < 17 && field(pic, P::kCurrcolidx) == cur, "CurrPicIdx / CurrColIdx");
    if (cur >= 17) return;
    const uint32_t y_log2 = uint32_t(field(pic, P::kGobHeight)) + 1;
    const uint64_t luma_pitch = u32(pic, P::kPitchLuma.offset), chroma_pitch = u32(pic, P::kPitchChroma.offset);
    const uint64_t rows = (uint64_t{height_mbs} * 16 + (8u << y_log2) - 1) & ~uint64_t((8u << y_log2) - 1);
    const uint64_t crows = (uint64_t{height_mbs} * 8 + (8u << y_log2) - 1) & ~uint64_t((8u << y_log2) - 1);
    if (luma_pitch % 64 != 0 || luma_pitch < uint64_t{width_mbs} * 16 || chroma_pitch % 64 != 0 || chroma_pitch < uint64_t{width_mbs} * 16) violation("pitches");
    auto luma_of = [&](uint32_t slot) { return offset_of(N::kSetPictureLumaOffset0 + 4 * slot); };
    auto chroma_of = [&](uint32_t slot) { return offset_of(N::kSetPictureChromaOffset0 + 4 * slot); };
    const ByteView luma = at(luma_of(cur), luma_pitch * rows, "current luma surface");
    const ByteView chroma = at(chroma_of(cur), chroma_pitch * crows, "current chroma surface");
    if (luma.empty() || chroma.empty()) return;

    // 13.3 step 2: the references.
    std::vector<hardware::H264Decoder::ExternalReference> refs;
    uint32_t count = 0;
    for (uint32_t e = 0; e < 16; ++e) {
      const ConstByteView entry = pic.subview(P::kDpb.offset + e * D::kBytes, D::kBytes);
      const uint32_t state = uint32_t(field(entry, D::kState));
      if (state == 0) continue;
      ++count;
      const uint32_t slot = uint32_t(field(entry, D::kIndex));
      if (field(entry, D::kColIdx) != slot || slot >= 17) violation("dpb index / col_idx");
      const uint32_t top = uint32_t(field(entry, D::kTopFieldMarking)), bottom = uint32_t(field(entry, D::kBottomFieldMarking));
      const bool long_term = field(entry, D::kIsLongTerm) != 0;
      if (((state & 1) != 0) != (top != 0) || ((state & 2) != 0) != (bottom != 0)) violation("dpb state against the field markings");
      if ((top != 0 && top != (long_term ? 2u : 1u)) || (bottom != 0 && bottom != (long_term ? 2u : 1u))) violation("dpb marking against is_long_term");
      if (slot >= 17 || luma_of(slot) == 0 || chroma_of(slot) == 0) {
        violation("a reference without a surface");
        continue;
      }
      if (slot == cur) {
        // Only the second field of a frame names its own frame: the first field, of the other parity.
        ++self_references;
        if (!sh.field_pic || field(pic, P::kSecondField) == 0 || (sh.bottom_field ? top == 0 : bottom == 0)) violation("the current slot as a reference");
      }
      hardware::H264Decoder::ExternalReference r;
      r.key = slot;
      r.long_term = long_term;
      r.non_existing = field(entry, D::kNotExisting) != 0;
      r.frame_num = int32_t(u32(entry, D::kFrameidx.offset));
      r.top_poc = int32_t(u32(entry, D::kFieldordercnt.offset));
      r.bottom_poc = int32_t(u32(entry, D::kFieldordercnt.offset + 4));
      r.fields = uint8_t((top ? 1 : 0) | (bottom ? 2 : 0));
      if (r.non_existing) {
        ++non_existing_entries;
        // The samples the surface holds: the picture the model last wrote with these samples.
        const ByteView mine = at(luma_of(slot), luma_pitch * rows, "non-existing surface");
        for (const auto& [key, bytes] : written_) {
          if (!mine.empty() && bytes.size() == mine.size() && memcmp(bytes.data(), mine.data(), bytes.size()) == 0) {
            r.key = key;
            r.non_existing = false;
          }
        }
      } else {
        r.key = keys_.count(slot) ? keys_[slot] : slot;
      }
      refs.push_back(r);
    }
    if (count > max_references) max_references = count;

    // The decode, into a key of its own for each picture written (so that a surface copied by the session keeps the samples it had).
    hardware::H264Decoder::ExternalPicture picture;
    const uint32_t key = cur_key(cur, sh.field_pic && field(pic, P::kSecondField) != 0);
    picture.key = key;
    picture.top_poc = int32_t(u32(pic, P::kCurrfieldordercnt.offset));
    picture.bottom_poc = int32_t(u32(pic, P::kCurrfieldordercnt.offset + 4));
    picture.references = ArrayView<const hardware::H264Decoder::ExternalReference>(refs.data(), refs.size());
    hardware::VideoFrame decoded;
    int structure = 0;
    const auto result = engine_->decode_external(ConstByteView(unit.data(), unit.size()), picture, &decoded, &structure);
    using R = hardware::H264Decoder::ExternalStatus;
    const uint32_t mbs = width_mbs * height_mbs / (sh.field_pic ? 2 : 1);
    if (!status.empty()) {
      status.fill(0);
      put32(status, S::kMbsCorrectlyDecoded.offset, result == R::Decoded ? mbs - mbs_in_error : 0);
      put32(status, S::kMbsInError.offset, result == R::Decoded ? mbs_in_error : mbs);
      put32(status, S::kCycleCount.offset, 1000 + executes);
      put32(status, S::kErrorStatus.offset, result == R::Decoded || result == R::MissingReference ? error_status : 0x10);
    }
    if (result == R::MissingReference) violation("a reference the engine model holds no picture for");
    if (result != R::Decoded && result != R::MissingReference) {
      violation("the engine model could not decode the picture");
      return;
    }
    // The samples into the slot's surfaces (NV12: chroma U, V interleaved).
    for (uint32_t y = 0; y < decoded.format.height; ++y)
      for (uint32_t x = 0; x < decoded.format.width; ++x) luma[block_linear(luma_pitch, y_log2, x, y)] = decoded.plane[0][uint64_t{y} * decoded.stride[0] + x];
    for (uint32_t y = 0; y < decoded.format.chroma_height(); ++y)
      for (uint32_t x = 0; x < decoded.format.chroma_width(); ++x) {
        chroma[block_linear(chroma_pitch, y_log2, 2 * x, y)] = decoded.plane[1][uint64_t{y} * decoded.stride[1] + x];
        chroma[block_linear(chroma_pitch, y_log2, 2 * x + 1, y)] = decoded.plane[2][uint64_t{y} * decoded.stride[2] + x];
      }
    written_[key].assign(luma.data(), luma.data() + luma.size());
    keys_[cur] = key;
  }

  // A frame (or a first field) goes under a new key; the second field goes in beside its first field.
  uint32_t cur_key(uint32_t slot, bool second_field) {
    if (second_field && keys_.count(slot)) return keys_[slot];
    return next_key_++;
  }

  drivertest::DmaArena& arena_;
  std::unique_ptr<hardware::H264Decoder> engine_;
  std::map<uint64_t, ByteView> blocks_;
  std::map<uint32_t, uint32_t> state_;
  std::map<uint32_t, std::vector<uint8_t>> written_;   // key -> the luma bytes the model wrote for that picture (the last write)
  std::map<uint32_t, uint32_t> keys_;                  // slot -> the decode_external key of the picture written there last
  uint32_t next_key_ = 100;
  uint64_t next_va_ = 0x200000000ull;
};

}  // namespace nvturingtest
