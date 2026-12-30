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

// The AVC encoding session (status file I3; Video companion section 7) through the instance's video device on the board model
// (tests/FakeIntelGen7Board.hpp), on Ivy Bridge, Bay Trail and Haswell (both MFX command forms):
//
//  - the render ring runs the session's VME batches on the media-pipeline and VME model of tests/FakeIntelGen7Eu.hpp (the kernels
//    decoded from the binary the session put in its instruction heap, each message checked against the pictures);
//  - the video ring runs the PAK batches on an MFC stand-in written from section 7: it reads the picture batch (the source, the
//    reconstructed-picture output and the reference of PIPE_BUF_ADDR_STATE, the MV object and the PAK-BSE range of
//    IND_OBJ_BASE_ADDR_STATE, AVC_IMG_STATE's size and non-first-pass bit) and the slice batch (AVC_SLICE_STATE, the packed headers of
//    MFC_AVC_INSERT_OBJECT, with the engine's emulation prevention applied past the skipped bytes, one MFC_AVC_PAK_OBJECT per
//    macroblock with its vector read from the MV object, the tail), checks them against each other, and codes the slice data with the
//    CPU's H264PictureEncoder from the source surface and the reference surface, steered by the PAK objects' vectors; the slice data
//    is spliced after the session's own slice header, the end marker written, and the reconstruction tiled into the output surface;
//  - the packets are decoded with the CPU decoder (H264Decoder): the pictures come out identical to the stand-in's reconstructions
//    and close to the source; keyframes, P pictures referring to the previous reconstruction, presentation times;
//  - step 5: a coded buffer that overflows (the stand-in fills it without an end marker) is coded again with a higher QP and the
//    non-first-pass bit; a picture still too big at QP 51 is refused, and the next picture is an IDR picture;
//  - the configurations the session refuses, a frame of another format, a full session, a hung VME batch.
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <map>
#include <memory>
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "FakeIntelGen7Board.hpp"
#include "FakeIntelGen7Eu.hpp"
#include "FakeInterruptLines.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7AvcEncoder.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Instance.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7MediaLayouts.hpp"
#include "Hardware/VideoCodec/Software/H264.hpp"
#include "Hardware/VideoCodec/Software/H264PictureEncoder.hpp"

using namespace hardware;
using namespace hardware::intel_gen7;
using drivertest::DmaArena;
using drivertest::FakeDriverTime;
using drivertest::FakeIntelGen7Board;
using drivertest::FakeInterruptLines;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

constexpr uint32_t kRenderBase = 0x2000, kVideoBase = 0x12000;

struct TestAllocator final : allocators::IAllocator {
  void* allocate(uint64_t size) override { return malloc(size); }
  void* allocate_aligned(uint64_t size, uint64_t alignment) override {
    const uint64_t al = alignment < 16 ? 16 : alignment;
    return aligned_alloc(al, (size + al - 1) / al * al);
  }
  void deallocate(void* p) override { free(p); }
};
TestAllocator g_allocator;

uint32_t rd32(const uint8_t* p) {
  uint32_t v;
  memcpy(&v, p, 4);
  return v;
}

// The emulation prevention of H.264 7.4.1 from byte `skip` on.
std::vector<uint8_t> escape(const std::vector<uint8_t>& in, size_t skip) {
  std::vector<uint8_t> out;
  uint32_t zeros = 0;
  for (size_t i = 0; i < in.size(); ++i) {
    if (i >= skip && zeros >= 2 && in[i] <= 3) {
      out.push_back(3);
      zeros = 0;
    }
    out.push_back(in[i]);
    zeros = in[i] == 0 ? zeros + 1 : 0;
  }
  return out;
}
// A bit string (MSB first).
struct Bits {
  std::vector<uint8_t> bytes;
  uint64_t count = 0;
  void put(uint32_t bit) {
    if (count % 8 == 0) bytes.push_back(0);
    if (bit) bytes.back() |= uint8_t(0x80u >> (count % 8));
    ++count;
  }
  void append(const uint8_t* b, uint64_t from_bit, uint64_t to_bit) {
    for (uint64_t i = from_bit; i < to_bit; ++i) put((b[i / 8] >> (7 - i % 8)) & 1);
  }
};

// ---------------------------------------------------------------------------------------------------------- the MFC stand-in

struct FakeMfc {
  IntelGen7VideoEngine* engine = nullptr;
  bool long_form = false, haswell = false, swizzle = false;
  uint32_t problems = 0, batches = 0;
  int overflow_passes = 0;
  int16_t expected[2] = {0, 0};     // the next this many PAK batches overflow
  bool hang_next = false;
  struct Picture {
    bool idr = false, non_first_pass = false, overflowed = false;
    uint32_t qp = 0, intra = 0, inter = 0, width_mbs = 0, height_mbs = 0;
    uint32_t reference = 0, reconstructed = 0;
    int64_t mv_x_sum = 0, mv_y_sum = 0;
    uint32_t exact = 0;   // inter macroblocks whose vector is `expected`
    std::vector<uint8_t> recon_y;   // the reconstruction (luma, whole macroblocks)
  };
  std::vector<Picture> pictures;
  std::map<uint32_t, std::vector<uint8_t>> recon_by_address[3];   // the stand-in's reconstruction of each output surface (Y, U, V)
  std::unique_ptr<H264PictureEncoder> coder{new H264PictureEncoder(g_allocator)};

  void problem(const char* what) {
    if (problems++ < 30) printf("  fake MFC (batch %u): %s\n", batches, what);
  }
  uint8_t* host(uint64_t address, uint64_t bytes) {
    if (engine == nullptr || engine->space() == nullptr || address == 0 || bytes == 0) return nullptr;
    const Optional<uint64_t> first = engine->space()->translate(address);
    const Optional<uint64_t> last = engine->space()->translate(address + bytes - 1);
    if (!first.has_value() || !last.has_value() || last.value() - first.value() != bytes - 1) return nullptr;
    return reinterpret_cast<uint8_t*>(first.value());   // bus addresses are host pointers (DmaArena)
  }
  // Commands of a batch in the PPGTT, to its MI_BATCH_BUFFER_END or a jump.
  bool commands(uint32_t address, std::vector<std::vector<uint32_t>>* out, uint32_t* jump) {
    *jump = 0;
    for (uint32_t at = address, guard = 0; guard < 1u << 22; ++guard) {
      const uint8_t* p = host(at, 4);
      if (!p) return false;
      const uint32_t d0 = rd32(p);
      uint32_t len = 1;
      if ((d0 >> 29) == 3) {
        len = (d0 & 0xFFF) + 2;
      } else if ((d0 >> 29) == 0) {
        const uint32_t op = (d0 >> 23) & 0x3F;
        if (op == 0x0A) return true;
        if (op == 0x31) {
          if (!(d0 & (1u << 8))) problem("a slice batch jump outside the PPGTT");
          const uint8_t* q = host(at + 4, 4);
          *jump = q ? rd32(q) : 0;
          return true;
        }
        len = op == 0 ? 1 : op == 0x26 ? (d0 & 0x3F) + 2 : 1;
      } else {
        problem("a command of an unknown type");
        return false;
      }
      const uint8_t* q = host(at, 4ull * len);
      if (!q) return false;
      std::vector<uint32_t> c(len);
      memcpy(c.data(), q, 4ull * len);
      out->push_back(c);
      at += 4 * len;
    }
    return false;
  }

  bool run(uint32_t address) {
    ++batches;
    if (hang_next) {
      hang_next = false;
      return false;
    }
    std::vector<std::vector<uint32_t>> picture, slices;
    uint32_t slice_batch = 0, none = 0;
    if (!commands(address, &picture, &slice_batch) || slice_batch == 0 || !commands(slice_batch, &slices, &none)) {
      problem("an unreadable batch");
      return true;
    }
    namespace m7 = media::gen7;
    namespace m75 = media::gen75;
    namespace mc = media::common;
    const std::vector<uint32_t>* pipe_buf = nullptr;
    const std::vector<uint32_t>* ind_obj = nullptr;
    const std::vector<uint32_t>* img = nullptr;
    bool encode_mode = false;
    for (const std::vector<uint32_t>& c : picture) {
      const uint32_t h = c[0] & 0xFFFF0000u;
      if (h == m7::mfx_pipe_mode_select::kHeader) encode_mode = m7::mfx_pipe_mode_select::kCodecSelect.take(c[1]) == 1;
      if (h == m7::mfx_pipe_buf_addr_state::kHeader) pipe_buf = &c;
      if (h == m7::mfx_ind_obj_base_addr_state::kHeader) ind_obj = &c;
      if (h == m7::mfx_avc_img_state::kHeader) img = &c;
    }
    if (!encode_mode || !pipe_buf || !ind_obj || !img) {
      problem("a picture batch without its encode state");
      return true;
    }
    uint32_t recon, source, reference, mv_object, pak_start, pak_end;
    if (long_form) {
      namespace pb = m75::mfx_pipe_buf_addr_state;
      namespace io = m75::mfx_ind_obj_base_addr_state;
      recon = (*pipe_buf)[pb::kPostDeblockingDestinationAddress.dword];
      source = (*pipe_buf)[pb::kOriginalUncompressedPictureSourceAddress.dword];
      reference = (*pipe_buf)[pb::kGroup0.first_dword];
      mv_object = (*ind_obj)[io::kMfxIndirectMvObjectAddress.dword];
      pak_start = (*ind_obj)[io::kMfcIndirectPakBseObjectAddress.dword];
      pak_end = (*ind_obj)[io::kMfcIndirectPakBseObjectAddress.dword + 3u];
    } else {
      namespace pb = m7::mfx_pipe_buf_addr_state;
      namespace io = m7::mfx_ind_obj_base_addr_state;
      recon = (*pipe_buf)[pb::kPostDeblockingDestinationAddress.dword];
      source = (*pipe_buf)[pb::kOriginalUncompressedPictureSourceAddress.dword];
      reference = (*pipe_buf)[pb::kGroup0.first_dword];
      mv_object = (*ind_obj)[io::kMfxIndirectMvObjectAddress.dword];
      pak_start = (*ind_obj)[io::kMfcIndirectPakBseObjectAddress.dword];
      pak_end = (*ind_obj)[io::kMfcIndirectPakBseObjectAccessUpperBound.dword];
    }
    Picture pic;
    pic.width_mbs = m7::mfx_avc_img_state::kFrameWidth.take((*img)[2]) + 1u;
    pic.height_mbs = m7::mfx_avc_img_state::kFrameHeight.take((*img)[2]) + 1u;
    pic.non_first_pass = m7::mfx_avc_img_state::kNonFirstPass.take((*img)[5]) != 0;
    pic.reference = reference;
    pic.reconstructed = recon;
    const uint32_t W = pic.width_mbs, H = pic.height_mbs;
    Gen7Nv12Layout layout;
    if (!gen7_nv12_layout(W * 16, H * 16, &layout) || pak_end <= pak_start) {
      problem("a bad picture size or coded range");
      return true;
    }
    // The slice batch: one slice here.
    const std::vector<uint32_t>* slice_state = nullptr;
    struct Insert {
      std::vector<uint8_t> bytes;
      uint64_t bits;
      uint32_t skip;
      bool emulation, last_header, end_of_slice;
    };
    std::vector<Insert> inserts;
    std::vector<const std::vector<uint32_t>*> paks;
    for (const std::vector<uint32_t>& c : slices) {
      const uint32_t h = c[0] & 0xFFFF0000u;
      if (h == mc::mfx_avc_slice_state::kHeader) slice_state = &c;
      if (h == mfc::kAvcInsertObjectHeader) {
        namespace io = mc::mfx_pak_insert_object;
        Insert in;
        const uint32_t payload = uint32_t(c.size()) - 2;
        const uint32_t last = io::kDataBitsInLastDw.take(c[1]);
        in.bits = uint64_t(payload - 1) * 32 + (last == 0 ? 32 : last);
        in.skip = io::kSkipEmulationByteCount.take(c[1]);
        in.emulation = io::kEmulationByteBitsInsertEnable.take(c[1]) != 0;
        in.last_header = io::kLastHeader.take(c[1]) != 0;
        in.end_of_slice = io::kEndOfSlice.take(c[1]) != 0;
        for (uint32_t d = 0; d < payload; ++d)
          for (uint32_t k = 0; k < 4; ++k) in.bytes.push_back(uint8_t(c[2 + d] >> (8 * k)));
        in.bytes.resize((in.bits + 7) / 8);
        inserts.push_back(in);
      }
      if (h == m7::mfc_avc_pak_object::kHeader) paks.push_back(&c);
    }
    if (!slice_state || inserts.size() < 2 || paks.size() != W * H) {
      problem("a slice batch without its slice state, headers or every macroblock");
      return true;
    }
    namespace ss = mc::mfx_avc_slice_state;
    const uint32_t type = ss::kSliceType.take((*slice_state)[1]);
    pic.qp = ss::kSliceQuantizationParameter.take((*slice_state)[3]);
    const uint32_t refs = ss::kNumberOfReferencePicturesInInterPredictionList0.take((*slice_state)[2]);
    const uint32_t deblock = ss::kDisableDeblockingFilterIndicator.take((*slice_state)[3]);
    if (type != 0 && type != 2) problem("a slice type other than I or P");
    if ((type == 0) != (refs == 1)) problem("a reference count that does not match the slice type");
    if (type == 0 && (reference == 0 || mv_object == 0)) problem("a P picture without a reference or an MV object");
    // The headers: every one escaped past its skipped bytes; the slice header the last header, the tail (five zero bytes) after it.
    const Insert& tail = inserts.back();
    const Insert& slice_header = inserts[inserts.size() - 2];
    if (!tail.end_of_slice || tail.bits != 40 || !slice_header.last_header || slice_header.end_of_slice || !slice_header.emulation ||
        slice_header.skip != 5)
      problem("the slice header or the tail");
    const uint8_t nal_type = slice_header.bytes.size() > 4 ? slice_header.bytes[4] & 0x1F : 0;
    pic.idr = nal_type == 5;
    if (pic.idr != (type == 2)) problem("an I slice that is not an IDR slice (the session codes IDR and P pictures only)");
    if (pic.idr != (inserts.size() == 4)) problem("the parameter sets not before exactly the IDR pictures");
    // The PAK objects: positions in raster order, the slice's QP, the last flag, the vectors inside the MV object.
    const uint8_t* mvs = mv_object ? host(mv_object, uint64_t(W) * H * 160) : nullptr;
    std::vector<H264EncHint> hints(W * H);
    for (uint32_t i = 0; i < paks.size(); ++i) {
      const std::vector<uint32_t>& p = *paks[i];
      const uint32_t d = m7::mfc_avc_pak_object::kGroup0.first_dword;
      if (p.size() != (haswell ? 12u : 11u)) problem("a PAK object of another length");
      const uint32_t pos = p[d + 1];
      if ((pos & 0xFF) != i % W || ((pos >> 8) & 0xFF) != i / W) problem("a PAK object out of raster order");
      if ((p[d + 3] & 0x3F) != pic.qp) problem("a macroblock QP other than the slice's");
      if (((p[d + 3] >> 26) & 1) != (i + 1 == paks.size() ? 1u : 0u)) problem("the last-macroblock flag");
      const bool intra = (p[d] & mfc::kPakIntraFlag) != 0;
      if (type == 2 && !intra) problem("an inter macroblock in an I slice");
      if (intra) {
        ++pic.intra;
        continue;
      }
      ++pic.inter;
      const uint32_t count = m7::mfc_avc_pak_object::kIndirectPakMvDataLength.take(p[1]);
      const uint32_t offset = m7::mfc_avc_pak_object::kIndirectPakMvDataStartAddressOffset.take(p[2]);
      if (count != 32 || offset != i * 160 || !mvs) {
        problem("an inter macroblock's vectors outside its record");
        continue;
      }
      int16_t v[2];
      memcpy(v, mvs + offset, 4);
      hints[i].ref[0] = 0;
      hints[i].mv[0][0] = v[0];
      hints[i].mv[0][1] = v[1];
      pic.mv_x_sum += v[0];
      pic.mv_y_sum += v[1];
      pic.exact += v[0] == expected[0] && v[1] == expected[1];
    }
    // The source and the reference from their surfaces.
    const uint32_t pw = W * 16, ph = H * 16;
    std::vector<uint8_t> sy(pw * ph), su(pw * ph / 4), sv(pw * ph / 4), ry, ru, rv;
    uint8_t* src = host(source, layout.bytes);
    if (!src || !gen7_detile_nv12(ConstByteView(src, layout.bytes), layout, swizzle, Gen7Plane{ByteView(sy.data(), sy.size()), pw},
                                  Gen7Plane{ByteView(su.data(), su.size()), pw / 2}, Gen7Plane{ByteView(sv.data(), sv.size()), pw / 2}, 0, 1)) {
      problem("an unreadable source surface");
      return true;
    }
    std::vector<H264EncReference> list0;
    if (type == 0) {
      // The reference must be a picture this engine reconstructed, and the surface must still hold it.
      auto it = recon_by_address[0].find(reference);
      uint8_t* ref = host(reference, layout.bytes);
      if (it == recon_by_address[0].end() || !ref) {
        problem("a reference the engine never reconstructed");
        return true;
      }
      ry.resize(pw * ph), ru.resize(pw * ph / 4), rv.resize(pw * ph / 4);
      if (!gen7_detile_nv12(ConstByteView(ref, layout.bytes), layout, swizzle, Gen7Plane{ByteView(ry.data(), ry.size()), pw},
                            Gen7Plane{ByteView(ru.data(), ru.size()), pw / 2}, Gen7Plane{ByteView(rv.data(), rv.size()), pw / 2}, 0, 1) ||
          ry != it->second || ru != recon_by_address[1][reference] || rv != recon_by_address[2][reference])
        problem("a reference surface that is not the engine's reconstruction");
      H264EncReference r;
      r.picture = H264EncPlanes{ConstByteView(ry.data(), ry.size()), ConstByteView(ru.data(), ru.size()), ConstByteView(rv.data(), rv.size()), pw, ph};
      r.identity = 1;
      list0.push_back(r);
    }
    // Code the slice data.
    H264EncPicture e;
    e.mb_width = W;
    e.mb_height = H;
    e.disable_deblocking_filter_idc = uint8_t(deblock);
    e.log2_max_frame_num = avc_encoder::kLog2MaxFrameNum;
    e.pic_order_cnt_type = 0;
    e.log2_max_poc_lsb = avc_encoder::kLog2MaxPocLsb;
    e.type = type == 2 ? H264EncFrameType::Idr : H264EncFrameType::P;
    e.frame_num = type == 2 ? 0 : 1;
    e.qp = uint8_t(pic.qp);
    e.list[0] = ArrayView<const H264EncReference>(list0.data(), list0.size());
    if (type == 0) {
      e.hints = ArrayView<const H264EncHint>(hints.data(), hints.size());
      e.hint_mode = H264EncHintMode::StartHintLimited;
      e.hint_limit = 0;
    }
    std::vector<uint8_t> oy(pw * ph), ou(pw * ph / 4), ov(pw * ph / 4);
    ByteBuffer coded(g_allocator);
    List<H264EncSlice> out_slices(g_allocator);
    H264EncStatistics st;
    const H264EncResult r = coder->encode(e, H264EncPlanes{ConstByteView(sy.data(), sy.size()), ConstByteView(su.data(), su.size()), ConstByteView(sv.data(), sv.size()), pw, ph},
                                          H264EncWritablePlanes{ByteView(oy.data(), oy.size()), ByteView(ou.data(), ou.size()), ByteView(ov.data(), ov.size()), pw, ph}, &coded,
                                          &out_slices, &st);
    if (r != H264EncResult::Ok || out_slices.count() != 1) {
      problem("the CPU coder refused the picture");
      return true;
    }
    // The coder's slice NAL without emulation prevention; its slice data from the bit after its header.
    const H264EncSlice& os = out_slices[0];
    const uint8_t* nal = coded.view().data() + os.offset + 4;
    const uint64_t nal_bytes = os.size - 4;
    std::vector<uint8_t> rbsp;
    uint64_t header_rbsp_bits = os.header_bits - 32;
    uint32_t zeros = 0;
    for (uint64_t i = 0; i < nal_bytes; ++i) {
      if (zeros >= 2 && nal[i] == 3) {
        zeros = 0;
        if ((i + 1) * 8 <= os.header_bits - 32) header_rbsp_bits -= 8;
        continue;
      }
      rbsp.push_back(nal[i]);
      zeros = nal[i] == 0 ? zeros + 1 : 0;
    }
    Bits joined;
    joined.append(slice_header.bytes.data(), 0, slice_header.bits);
    joined.append(rbsp.data(), header_rbsp_bits, rbsp.size() * 8);
    // The coded buffer: the headers before the slice header, the slice, the tail.
    std::vector<uint8_t> stream;
    for (size_t i = 0; i + 2 < inserts.size(); ++i) {
      const std::vector<uint8_t> b = inserts[i].emulation ? escape(inserts[i].bytes, inserts[i].skip) : inserts[i].bytes;
      if (inserts[i].bits % 8 != 0) problem("a parameter set that does not end on a byte");
      stream.insert(stream.end(), b.begin(), b.end());
    }
    const std::vector<uint8_t> s = escape(joined.bytes, 5);
    stream.insert(stream.end(), s.begin(), s.end());
    stream.insert(stream.end(), tail.bytes.begin(), tail.bytes.end());
    uint8_t* out = host(pak_start, pak_end - pak_start);
    if (!out) {
      problem("an unmapped coded buffer");
      return true;
    }
    if (overflow_passes > 0 || stream.size() > pak_end - pak_start) {
      if (overflow_passes > 0) --overflow_passes;
      memset(out, 0xA5, pak_end - pak_start);
      pic.overflowed = true;
    } else {
      memcpy(out, stream.data(), stream.size());
    }
    // The reconstruction into the output surface.
    uint8_t* rec = host(recon, layout.bytes);
    if (!rec || !gen7_tile_nv12(ByteView(rec, layout.bytes), layout, swizzle, ConstByteView(oy.data(), oy.size()), pw, ConstByteView(ou.data(), ou.size()), pw / 2,
                                ConstByteView(ov.data(), ov.size()), pw / 2, 0, 1)) {
      problem("an unmapped reconstruction surface");
      return true;
    }
    if (recon == reference) problem("the reconstruction written over its own reference");
    recon_by_address[0][recon] = oy;
    recon_by_address[1][recon] = ou;
    recon_by_address[2][recon] = ov;
    pic.recon_y = oy;
    pictures.push_back(pic);
    return true;
  }
};

// ---------------------------------------------------------------------------------------------------------- the rig

struct VideoChip {
  uint16_t device;
  bool haswell, bay_trail;
  uint32_t revision;
  const char* name;
};
constexpr VideoChip kIvb{0x0162, false, false, 9, "Ivy Bridge"};
constexpr VideoChip kByt{0x0155, false, true, 9, "Bay Trail"};
constexpr VideoChip kHsw{0x0412, true, false, 9, "Haswell B0+"};
constexpr VideoChip kHswA{0x0412, true, false, 1, "Haswell before B0"};

uint32_t fixed_mhz() { return 3400; }

struct Rig {
  DmaArena arena{768ull << 20};
  FakeDriverTime time;
  FakeInterruptLines lines;
  FakeIntelGen7Board board;
  driver::DriverRegistry registry;
  VideoChip chip;
  UniquePointer<driver::IDriverInstance> instance;
  FakeMfc mfc;
  std::unique_ptr<fake_gen7_eu::MediaEngine> media;
  bool hang_render_next = false;
  uint32_t render_batches = 0;

  explicit Rig(const VideoChip& c, bool swizzle = false) : board(c.device, c.haswell, c.bay_trail), chip(c) {
    board.pci.set32(0x08, 0x03000000u | c.revision);
    register_intel_gen7(registry);
    IntelGen7Instance::set_cpu_frequency_source(&fixed_mhz);
    const PciDeviceInfo device{{0, 2, 0}, 0x8086, chip.device, 0x03, 0x00, 0x00};
    const driver::DriverRegistry::Match match = registry.match_pci(device, 0);
    if (!match) return;
    driver::DriverBindContext context;
    context.services.allocator = &arena;
    context.services.register_spaces = &board;
    context.services.time = &time;
    context.services.interrupts = &lines;
    context.services.pci = &board.pci;
    context.pci_device = device;
    context.match_index = match.match_index;
    instance = match.description->create(context);
    if (!instance) return;
    gen7()->set_ticker(false);
    gen7()->set_graphics(false);
    gen7()->set_display(false);
    gen7()->gt_options().bit6_swizzle = swizzle;
    if (!instance->start()) printf("start failed: %s\n", instance->status());
    mfc.long_form = c.haswell && c.revision >= 2;
    mfc.haswell = c.haswell;
    mfc.swizzle = swizzle;
    if (gen7()->video_part()) mfc.engine = gen7()->video_part()->engine();
    media.reset(new fake_gen7_eu::MediaEngine(c.haswell ? intel_eu::Generation::Gen7_5 : intel_eu::Generation::Gen7));
    media->swizzle = swizzle;
    media->host = [this](uint64_t a, uint64_t n) { return mfc.host(a, n); };
    board.on_batch = [this](uint32_t base, uint32_t dw0, uint32_t address) {
      if (base == kVideoBase) return mfc.run(address);
      if (base == kRenderBase && (dw0 & (1u << 8)) != 0 && mfc.engine != nullptr) {
        ++render_batches;
        if (hang_render_next) {
          hang_render_next = false;
          return false;
        }
        const uint32_t before = media->stats.problems;
        const bool ran = media->run(address);
        if (!ran || media->stats.problems != before) printf("  media model: %s\n", media->stats.first_problem.c_str());
        return true;
      }
      return true;
    };
  }
  ~Rig() { board.on_batch = nullptr; }
  IntelGen7Instance* gen7() { return static_cast<IntelGen7Instance*>(instance.get()); }
  IVideoCodecDevice* video() { return instance ? instance->video_codec() : nullptr; }
  void recover() {
    for (int i = 0; i < 8 && (board.hung(kVideoBase) || board.hung(kRenderBase)); ++i) {
      time.advance(kDefaultHeartbeatMs * 1000 + 1000);
      gen7()->tick_once();
    }
  }
};

// A moving picture: a smooth pattern with texture, shifted (dx, dy) per frame.
struct Source {
  uint32_t w, h;
  std::vector<uint8_t> y, u, v;
};
Source make_source(uint32_t w, uint32_t h, uint32_t frame, int32_t dx, int32_t dy) {
  Source s{w, h, std::vector<uint8_t>(w * h), std::vector<uint8_t>((w / 2) * (h / 2)), std::vector<uint8_t>((w / 2) * (h / 2))};
  for (uint32_t yy = 0; yy < h; ++yy)
    for (uint32_t x = 0; x < w; ++x) {
      const int32_t X = int32_t(x) + int32_t(frame) * dx, Y = int32_t(yy) + int32_t(frame) * dy;
      const double v = 128 + 60 * sin(X * 0.21) * cos(Y * 0.17) + 30 * sin((X + Y) * 0.05);
      uint32_t hsh = uint32_t(X) * 2654435761u ^ uint32_t(Y) * 40503u;
      hsh ^= hsh >> 15;
      s.y[yy * w + x] = uint8_t(fmax(16, fmin(235, 0.6 * (v - 128) + 128 + double(hsh % 61) - 30)));
    }
  for (uint32_t yy = 0; yy < h / 2; ++yy)
    for (uint32_t x = 0; x < w / 2; ++x) {
      s.u[yy * (w / 2) + x] = uint8_t(128 + 40 * sin((int32_t(x) + int32_t(frame) * dx / 2) * 0.3));
      s.v[yy * (w / 2) + x] = uint8_t(128 + 40 * cos((int32_t(yy) + int32_t(frame) * dy / 2) * 0.25));
    }
  return s;
}
VideoFrame i420_frame(const Source& s, int64_t pts) {
  VideoFrame f;
  f.format = VideoFormat{s.w, s.h, PixelFormat::I420};
  f.plane[0] = s.y.data(), f.plane[1] = s.u.data(), f.plane[2] = s.v.data();
  f.stride[0] = s.w, f.stride[1] = s.w / 2, f.stride[2] = s.w / 2;
  f.pts_us = pts;
  f.limited_range = true;
  return f;
}

double psnr(const uint8_t* a, const uint8_t* b, uint32_t w, uint32_t h, uint32_t sa, uint32_t sb) {
  double e = 0;
  for (uint32_t y = 0; y < h; ++y)
    for (uint32_t x = 0; x < w; ++x) {
      const double d = double(a[y * sa + x]) - double(b[y * sb + x]);
      e += d * d;
    }
  e /= double(w) * h;
  return e == 0 ? 99 : 10 * log10(255.0 * 255.0 / e);
}

// A decoded picture's luma plane, copied out of the decoder.
struct Luma {
  uint32_t w = 0, h = 0;
  int64_t pts = 0;
  std::vector<uint8_t> y;
};
Luma copy_luma(const VideoFrame& f) {
  Luma l{f.format.width, f.format.height, f.pts_us, std::vector<uint8_t>(size_t(f.format.width) * f.format.height)};
  for (uint32_t y = 0; y < l.h; ++y) memcpy(&l.y[size_t(y) * l.w], f.plane[0] + size_t(y) * f.stride[0], l.w);
  return l;
}

EncoderConfig h264_config(uint32_t w, uint32_t h, uint32_t interval, PixelFormat input = PixelFormat::I420) {
  EncoderConfig c;
  c.codec = VideoCodec::H264;
  c.width = w;
  c.height = h;
  c.input = input;
  c.quality = 75;
  c.keyframe_interval = interval;
  return c;
}

// ---------------------------------------------------------------------------------------------------------- tests

void test_stream(const VideoChip& chip, bool swizzle, uint32_t w, uint32_t h) {
  printf("%s%s %ux%u\n", chip.name, swizzle ? " (swizzle)" : "", w, h);
  Rig rig(chip, swizzle);
  IVideoCodecDevice* video = rig.video();
  CHECK(video != nullptr);
  if (!video) return;
  CHECK((video->info().encode_codecs & (1u << uint32_t(VideoCodec::H264))) != 0);
  UniquePointer<IVideoEncoder> enc = video->create_encoder(h264_config(w, h, 4));
  CHECK(enc);
  if (!enc) return;
  IntelGen7AvcEncoder* session = static_cast<IntelGen7AvcEncoder*>(enc.get());
  CHECK(enc->codec() == VideoCodec::H264);
  rig.mfc.expected[0] = 8;
  rig.mfc.expected[1] = 4;
  H264Decoder decoder(g_allocator);
  std::vector<Luma> decoded;
  const uint32_t frames = 7;
  const uint32_t W = (w + 15) / 16, H = (h + 15) / 16;
  std::vector<Source> sources;
  for (uint32_t f = 0; f < frames; ++f) {
    sources.push_back(make_source(w, h, f, 2, 1));
    const uint32_t objects_before = rig.media->objects;
    CHECK(enc->submit(i420_frame(sources.back(), int64_t(f) * 33333)) == SubmitResult::Accepted);
    CHECK_EQ(rig.media->objects - objects_before, W * H);
    CHECK(enc->submit(i420_frame(sources.back(), 0)) == SubmitResult::Full);
    VideoPacket p;
    CHECK(enc->receive(&p));
    CHECK(!enc->receive(&p));
    if (rig.mfc.pictures.size() != f + 1) {
      CHECK_EQ(rig.mfc.pictures.size(), f + 1);
      return;
    }
    const FakeMfc::Picture& pic = rig.mfc.pictures.back();
    const bool key = f % 4 == 0;
    CHECK(pic.idr == key);
    CHECK(p.keyframe == key);
    CHECK(p.pts_us == int64_t(f) * 33333);
    CHECK(!pic.non_first_pass && !pic.overflowed);
    CHECK_EQ(pic.qp, avc_encoder_qp(75));
    CHECK(pic.width_mbs == W && pic.height_mbs == H);
    if (!key) {
      // The reference is the previous picture's reconstruction; the content moves by (2, 1) pixels a picture.
      CHECK_EQ(pic.reference, rig.mfc.pictures[f - 1].reconstructed);
      CHECK(pic.inter > 0);
    }
    // The packets decode (below) to the stand-in's reconstructions.
    std::vector<uint8_t> bytes(p.data.data(), p.data.data() + p.data.size());
    CHECK(decoder.decode(ConstByteView(bytes.data(), bytes.size()), p.pts_us));
    VideoFrame out;
    while (decoder.receive(&out)) decoded.push_back(copy_luma(out));
  }
  decoder.flush();
  VideoFrame out;
  while (decoder.receive(&out)) decoded.push_back(copy_luma(out));
  CHECK_EQ(decoded.size(), frames);
  for (uint32_t f = 0; f < decoded.size() && f < frames && f < rig.mfc.pictures.size(); ++f) {
    const Luma& d = decoded[f];
    CHECK(d.w == w && d.h == h && d.pts == int64_t(f) * 33333);
    bool same = true;
    for (uint32_t yy = 0; yy < h && same; ++yy)
      for (uint32_t x = 0; x < w; ++x)
        if (d.y[yy * w + x] != rig.mfc.pictures[f].recon_y[yy * W * 16 + x]) {
          same = false;
          break;
        }
    CHECK(same);
    const double q = psnr(d.y.data(), sources[f].y.data(), w, h, w, w);
    if (q < 32) printf("  picture %u: PSNR %.1f dB\n", f, q);
    CHECK(q >= 32);
  }
  CHECK_EQ(session->pictures_encoded(), frames);
  CHECK_EQ(enc->statistics().frames, frames);
  CHECK_EQ(enc->statistics().packets, frames);
  CHECK_EQ(enc->statistics().errors, 0u);
  CHECK_EQ(rig.mfc.problems, 0u);
  CHECK_EQ(rig.media->stats.problems, 0u);
  // The VME model found the motion: most inter macroblocks of the P pictures have the vector (2, 1) pixels (8, 4 in quarter pixels).
  for (const FakeMfc::Picture& pic : rig.mfc.pictures) {
    if (pic.idr) continue;
    if (pic.exact * 2 < pic.inter)
      printf("  %u of %u inter macroblocks at (8, 4); mean (%.2f, %.2f)\n", pic.exact, pic.inter, double(pic.mv_x_sum) / pic.inter,
             double(pic.mv_y_sum) / pic.inter);
    CHECK(pic.exact * 2 >= pic.inter);
  }
}

void test_inputs() {
  // A Bgra8888 input of a size that is not whole macroblocks (cropped in the SPS).
  Rig rig(kHsw);
  IVideoCodecDevice* video = rig.video();
  CHECK(video != nullptr);
  if (!video) return;
  const uint32_t w = 100, h = 36;
  UniquePointer<IVideoEncoder> enc = video->create_encoder(h264_config(w, h, 0, PixelFormat::Bgra8888));
  CHECK(enc);
  if (!enc) return;
  std::vector<uint32_t> pixels(w * h);
  for (uint32_t y = 0; y < h; ++y)
    for (uint32_t x = 0; x < w; ++x) pixels[y * w + x] = 0xFF000000u | (x * 2) << 16 | (y * 6) << 8 | ((x + y) & 0xFF);
  VideoFrame f;
  f.format = VideoFormat{w, h, PixelFormat::Bgra8888};
  f.plane[0] = reinterpret_cast<const uint8_t*>(pixels.data());
  f.stride[0] = w * 4;
  H264Decoder decoder(g_allocator);
  for (uint32_t i = 0; i < 3; ++i) {
    CHECK(enc->submit(f) == SubmitResult::Accepted);
    VideoPacket p;
    CHECK(enc->receive(&p));
    CHECK(p.keyframe);   // interval 0: every picture
    std::vector<uint8_t> bytes(p.data.data(), p.data.data() + p.data.size());
    CHECK(decoder.decode(ConstByteView(bytes.data(), bytes.size()), 0));
  }
  decoder.flush();
  uint32_t got = 0;
  VideoFrame out;
  while (decoder.receive(&out)) {
    ++got;
    CHECK(out.format.width == w && out.format.height == h);
  }
  CHECK_EQ(got, 3u);
  CHECK_EQ(rig.mfc.problems, 0u);
  // A frame of another format or size.
  VideoFrame bad = f;
  bad.format.width = 98;
  CHECK(enc->submit(bad) == SubmitResult::Invalid);
  CHECK_EQ(enc->statistics().errors, 1u);
}

void test_refusals() {
  Rig rig(kIvb);
  IVideoCodecDevice* video = rig.video();
  CHECK(video != nullptr);
  if (!video) return;
  CHECK(!video->create_encoder(h264_config(63, 48, 1)));     // odd
  CHECK(!video->create_encoder(h264_config(64, 47, 1)));
  CHECK(!video->create_encoder(h264_config(8, 48, 1)));      // below 16
  CHECK(!video->create_encoder(h264_config(4112, 64, 1)));   // beyond 4096
  CHECK(!video->create_encoder(h264_config(64, 4096, 1)));   // 256 rows
  CHECK(video->create_encoder(h264_config(64, 4080, 1)));
  EncoderConfig mpeg = h264_config(64, 48, 1);
  mpeg.codec = VideoCodec::Mpeg2;
  CHECK(!video->create_encoder(mpeg));
}

void test_rate_control(const VideoChip& chip) {
  Rig rig(chip);
  IVideoCodecDevice* video = rig.video();
  CHECK(video != nullptr);
  if (!video) return;
  UniquePointer<IVideoEncoder> enc = video->create_encoder(h264_config(64, 48, 8));
  CHECK(enc);
  if (!enc) return;
  IntelGen7AvcEncoder* session = static_cast<IntelGen7AvcEncoder*>(enc.get());
  H264Decoder decoder(g_allocator);
  uint32_t decoded = 0;
  auto code = [&](uint32_t f) {
    const Source s = make_source(64, 48, f, 1, 0);
    const SubmitResult r = enc->submit(i420_frame(s, f));
    VideoPacket p;
    if (r == SubmitResult::Accepted && enc->receive(&p)) {
      std::vector<uint8_t> bytes(p.data.data(), p.data.data() + p.data.size());
      CHECK(decoder.decode(ConstByteView(bytes.data(), bytes.size()), f));
      VideoFrame out;
      while (decoder.receive(&out)) ++decoded;
    }
    return r;
  };
  CHECK(code(0) == SubmitResult::Accepted);
  CHECK(code(1) == SubmitResult::Accepted);
  // Step 5: the first pass of picture 2 overflows: coded again at QP + 6 with the non-first-pass bit, the VME results kept.
  const uint32_t render_before = rig.render_batches;
  rig.mfc.overflow_passes = 1;
  const size_t n = rig.mfc.pictures.size();
  CHECK(code(2) == SubmitResult::Accepted);
  CHECK_EQ(rig.render_batches - render_before, 1u);
  CHECK_EQ(rig.mfc.pictures.size(), n + 2);
  if (rig.mfc.pictures.size() == n + 2) {
    CHECK(rig.mfc.pictures[n].overflowed && !rig.mfc.pictures[n].non_first_pass);
    CHECK(!rig.mfc.pictures[n + 1].overflowed && rig.mfc.pictures[n + 1].non_first_pass);
    CHECK_EQ(rig.mfc.pictures[n + 1].qp, rig.mfc.pictures[n].qp + avc_encoder::kQpStep);
    CHECK(!rig.mfc.pictures[n + 1].idr);
  }
  CHECK_EQ(session->last_passes(), 2u);
  CHECK_EQ(session->last_qp(), session->quantiser() + avc_encoder::kQpStep);
  // Too big even at QP 51: refused; the next picture starts a new group.
  rig.mfc.overflow_passes = 100;
  CHECK(code(3) == SubmitResult::Invalid);
  CHECK(session->last_failure() == Gen7VideoFailure::JobFailed);
  CHECK_EQ(rig.mfc.pictures.back().qp, avc_encoder::kMaxQp);
  rig.mfc.overflow_passes = 0;
  CHECK(code(4) == SubmitResult::Accepted);
  CHECK(rig.mfc.pictures.back().idr);
  CHECK_EQ(enc->statistics().errors, 1u);
  CHECK_EQ(rig.mfc.problems, 0u);
  decoder.flush();
  VideoFrame out;
  while (decoder.receive(&out)) ++decoded;
  CHECK_EQ(decoded, 4u);   // pictures 0, 1, 2 and 4
}

void test_hang(const VideoChip& chip) {
  Rig rig(chip);
  IVideoCodecDevice* video = rig.video();
  CHECK(video != nullptr);
  if (!video) return;
  UniquePointer<IVideoEncoder> enc = video->create_encoder(h264_config(48, 32, 8));
  CHECK(enc);
  if (!enc) return;
  IntelGen7AvcEncoder* session = static_cast<IntelGen7AvcEncoder*>(enc.get());
  const Source s = make_source(48, 32, 0, 0, 0);
  VideoPacket p;
  CHECK(enc->submit(i420_frame(s, 0)) == SubmitResult::Accepted && enc->receive(&p));
  // A hung VME batch: the picture is refused.
  rig.hang_render_next = true;
  CHECK(enc->submit(i420_frame(s, 1)) == SubmitResult::Invalid);
  CHECK(session->last_failure() == Gen7VideoFailure::JobFailed || session->last_failure() == Gen7VideoFailure::SubmitRefused);
  rig.recover();
  CHECK(!rig.board.hung(kRenderBase));
  // The engines work again; the next picture is an IDR picture.
  CHECK(enc->submit(i420_frame(s, 2)) == SubmitResult::Accepted && enc->receive(&p));
  CHECK(p.keyframe);
  // A hung PAK batch.
  rig.mfc.hang_next = true;
  CHECK(enc->submit(i420_frame(s, 3)) == SubmitResult::Invalid);
  rig.recover();
  CHECK(!rig.board.hung(kVideoBase));
  CHECK(enc->submit(i420_frame(s, 4)) == SubmitResult::Accepted && enc->receive(&p));
  CHECK(p.keyframe);
  CHECK_EQ(enc->statistics().errors, 2u);
  // A suspended engine takes no picture; after resume() the stream goes on (its reference was kept).
  rig.gen7()->video_part()->suspend();
  CHECK(enc->submit(i420_frame(s, 5)) == SubmitResult::Invalid);
  CHECK(session->last_failure() == Gen7VideoFailure::NotReady);
  rig.gen7()->video_part()->resume();
  CHECK(enc->submit(i420_frame(s, 6)) == SubmitResult::Accepted && enc->receive(&p));
  CHECK(!p.keyframe);
  CHECK_EQ(enc->statistics().errors, 3u);
  CHECK_EQ(rig.mfc.problems, 0u);
  // A session that outlives its device refuses every picture.
  rig.gen7()->video_part()->shutdown();
  CHECK(enc->submit(i420_frame(s, 7)) == SubmitResult::Invalid);
}

// Every allocation of create_encoder() and of the first two pictures failing in turn: the session refuses or the picture is Invalid,
// and nothing is left behind (device memory beyond the space's page tables, heap memory, GGTT objects).
void test_allocation_failures() {
  printf("allocation failures\n");
  Rig rig(kIvb);
  IVideoCodecDevice* video = rig.video();
  CHECK(video != nullptr);
  if (!video) return;
  const uint64_t device_before = rig.arena.live_device_allocations(), heap_before = rig.arena.live_heap_allocations();
  const uint64_t tables_before = rig.gen7()->video_part()->engine()->space()->page_tables();
  const Source s = make_source(48, 32, 0, 0, 0);
  for (const bool device_only : {true, false}) {
    bool reached_success = false;
    uint32_t refused = 0, invalid = 0;
    for (uint32_t n = 0; n < 400 && !reached_success; ++n) {
      {
        rig.arena.fail_after(n, device_only);
        UniquePointer<IVideoEncoder> enc = video->create_encoder(h264_config(48, 32, 8));
        if (!enc) {
          rig.arena.clear_failures();
          ++refused;
        } else {
          VideoPacket p;
          const bool a = enc->submit(i420_frame(s, 0)) == SubmitResult::Accepted && enc->receive(&p);
          const bool b = enc->submit(i420_frame(s, 1)) == SubmitResult::Accepted && enc->receive(&p);
          rig.arena.clear_failures();
          reached_success = a && b && enc->statistics().errors == 0;
          if (!reached_success) {
            ++invalid;
            CHECK(enc->statistics().errors > 0);
          }
        }
      }
      const uint64_t tables = rig.gen7()->video_part()->engine()->space()->page_tables() - tables_before;
      CHECK_EQ(rig.arena.live_device_allocations(), device_before + tables);
      CHECK_EQ(rig.arena.live_heap_allocations(), heap_before);
    }
    CHECK(reached_success);
    CHECK(refused > 10);
    printf("  %s: %u refused, %u with a failed picture\n", device_only ? "device memory" : "all memory", refused, invalid);
  }
}

}  // namespace

int main() {
  test_refusals();
  test_stream(kIvb, false, 64, 48);
  test_stream(kByt, false, 80, 64);
  test_stream(kHsw, false, 64, 48);
  test_stream(kHswA, true, 96, 48);
  test_stream(kIvb, true, 128, 80);
  test_inputs();
  test_rate_control(kIvb);
  test_rate_control(kHsw);
  test_hang(kHsw);
  test_hang(kByt);
  test_allocation_failures();
  if (g_failed != 0) {
    printf("IntelGen7AvcEncodeTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelGen7AvcEncodeTest: all passed\n");
  return 0;
}
