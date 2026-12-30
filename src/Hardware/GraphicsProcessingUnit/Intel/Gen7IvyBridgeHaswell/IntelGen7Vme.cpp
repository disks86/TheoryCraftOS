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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Vme.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuAssembler.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuMedia.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuVme.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Commands.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Draw.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Layouts.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7State.hpp"

namespace hardware::intel_gen7 {

using intel_mem::IntelMemCommandWriter;
using intel_mem::MemStatus;
namespace eu = intel_eu;

namespace {

namespace idd = layout::gen7::interface_descriptor_data;
namespace idd75 = layout::gen75::interface_descriptor_data;
namespace rss = layout::gen7::render_surface_state;
namespace vfe = layout::gen7::media_vfe_state;
namespace mo = layout::gen7::media_object;
namespace curbe_load = layout::gen7::media_curbe_load;
namespace idd_load = layout::gen7::media_interface_descriptor_load;
static_assert(idd::kKernelStartPointer.shift == idd75::kKernelStartPointer.shift && idd::kSamplerStatePointer.shift == idd75::kSamplerStatePointer.shift &&
                  idd::kBindingTablePointer.shift == idd75::kBindingTablePointer.shift &&
                  idd::kConstantUrbEntryReadLength.shift == idd75::kConstantUrbEntryReadLength.shift,
              "both generations place the descriptor fields the kernels use alike");
static_assert(vfe::kDwords == layout::gen75::media_vfe_state::kDwords && vfe::kMaximumNumberOfThreads.shift == 16 &&
              vfe::kNumberOfUrbEntries.shift == 8 && vfe::kUrbEntryAllocationSize.shift == 16);
static_assert(vme::kObjectHeaderDwords == mo::kGroup0.first_dword, "inline data starts at DW6");
static_assert(vme::kInlineDwords == 10 && vme::kCurbeBytes == 192);

constexpr uint32_t kFormatR8Unorm = 320, kFormatR32Uint = 215;
constexpr uint32_t kVmeSurfaceFormatPlanar420 = 4;   // the VME surface's PLANAR_420_8 (the MFX enumeration, Video section 1)

// ------------------------------------------------------------------------------------------------- kernel registers

// r0 the payload, r1 to r6 the CURBE, r7 and r8 the inline data (vme_inline_data).
constexpr uint16_t kCurbeM0 = 1, kCurbeM1 = 2, kCurbeMisc = 3, kCurbePath0 = 4, kCurbePath1 = 5;
constexpr uint16_t kInline0 = 7, kInline1 = 8, kTemp = 9;
constexpr uint16_t kMessageA = 10, kResponseA = 20, kMessageB = 50, kResponseB = 60;
constexpr uint16_t kHeaderTop = 30, kTop = 31, kLeft = 32 /* and 33 */, kChromaTop = 34, kChromaLeft = 35;
constexpr uint16_t kHeaderLeft = 36, kHeaderChromaTop = 37, kHeaderChromaLeft = 38;
constexpr uint16_t kWriteA = 40 /* 41, 42 */, kWriteB = 43 /* 44, 45 */, kWriteC = 46 /* 47 */;
constexpr uint16_t kEot = 127;

eu::Operand ud(uint16_t nr, uint8_t dword) { return eu::grf(nr, static_cast<uint8_t>(dword * 4u), eu::Type::UD, eu::kScalarRegion); }
eu::Operand d_scalar(uint16_t nr, uint8_t dword) { return eu::grf(nr, static_cast<uint8_t>(dword * 4u), eu::Type::D, eu::kScalarRegion); }
eu::Operand uw_scalar(uint16_t nr, uint8_t word) { return eu::grf(nr, static_cast<uint8_t>(word * 2u), eu::Type::UW, eu::kScalarRegion); }
eu::Operand reg(uint16_t nr) { return eu::grf(nr, 0, eu::Type::UD); }
eu::Operand dst_ud(uint16_t nr, uint8_t dword) { return eu::grf_dst(nr, static_cast<uint8_t>(dword * 4u), eu::Type::UD); }
eu::Operand imm(uint32_t v) { return eu::immediate(eu::Type::UD, v); }

eu::Instruction alu(eu::Mnemonic op, uint8_t exec, const eu::Operand& dst, const eu::Operand& s0, const eu::Operand& s1 = eu::null_operand()) {
  eu::Instruction i;
  i.op = op;
  i.exec_size = exec;
  i.no_mask = true;
  i.dst = dst;
  i.src[0] = s0;
  i.src[1] = s1;
  return i;
}

// Collects a kernel; the first failure sticks.
class Emitter {
 public:
  Emitter(allocators::IAllocator& allocator, const eu::DeviceTraits& device) : b_(allocator, device), device_(device) {}
  const eu::DeviceTraits& device() const { return device_; }
  bool hsw() const { return device_.generation == eu::Generation::Gen7_5; }
  void put(const eu::Instruction& i) { note(b_.emit(i)); }
  void put(const Optional<eu::Instruction>& i) {
    if (!i.has_value()) [[unlikely]] {
      note(false);
      return;
    }
    put(i.value());
  }
  void put(const Optional<eu::InstructionSequence>& s) {
    if (!s.has_value()) [[unlikely]] {
      note(false);
      return;
    }
    note(b_.emit(s.value().view()));
  }
  // The step (a count of put() calls) that failed first, for the status.
  uint32_t failed_step() const { return failed_step_; }
  void mov(uint8_t exec, const eu::Operand& dst, const eu::Operand& src) { put(alu(eu::Mnemonic::Mov, exec, dst, src)); }
  void zero(uint16_t r) { mov(8, eu::grf_dst(r, 0, eu::Type::UD), imm(0)); }
  void copy(uint16_t to, uint16_t from) { mov(8, eu::grf_dst(to, 0, eu::Type::UD), reg(from)); }
  bool ok() const { return ok_; }
  eu::KernelBuilder& builder() { return b_; }

 private:
  void note(bool ok) {
    if (!ok && ok_) [[unlikely]] failed_step_ = steps_;
    ok_ = ok_ && ok;
    ++steps_;
  }
  uint32_t steps_ = 0, failed_step_ = 0;
  eu::KernelBuilder b_;
  eu::DeviceTraits device_;
  bool ok_ = true;
};

eu::MediaBlockMessage block(bool write, uint8_t bti, uint8_t width, uint8_t height) {
  eu::MediaBlockMessage m;
  m.write = write;
  m.binding_table_index = bti;
  m.width = width;
  m.height = height;
  return m;
}

// A media block read of the source into `response` (header `header`, offsets from the inline data).
void read_block(Emitter& e, uint16_t header, uint16_t response, uint8_t width, uint8_t height, const eu::Operand& x, const eu::Operand& y) {
  const eu::MediaBlockMessage m = block(false, vme::kBtiMedia, width, height);
  e.put(eu::media_block_header_code(e.device(), m, eu::grf(header, 0, eu::Type::UD), x, y));
  eu::MediaBlockSend s;
  s.message = m;
  s.payload = eu::grf(header, 0, eu::Type::UD);
  s.response = eu::grf(response, 0, eu::Type::UW);
  e.put(eu::build_media_block_send(e.device(), s));
}

// A media block write of the record buffer from `header` + 1 on.
void write_block(Emitter& e, uint16_t header, uint8_t width, const eu::Operand& x, const eu::Operand& y) {
  const eu::MediaBlockMessage m = block(true, vme::kBtiOutput, width, 1);
  e.put(eu::media_block_header_code(e.device(), m, eu::grf(header, 0, eu::Type::UD), x, y));
  eu::MediaBlockSend s;
  s.message = m;
  s.payload = eu::grf(header, 0, eu::Type::UD);
  e.put(eu::build_media_block_send(e.device(), s));
}

// Media 3.3 and 3.4: the universal M0 and M1 at `base` and base + 1 (after the start code zeroed them and set the dispatch ID).
void universal(Emitter& e, uint16_t base) {
  e.mov(1, dst_ud(base, 0), ud(kInline0, 0));   // window 0 origin
  e.mov(1, dst_ud(base, 1), ud(kInline0, 0));   // window 1: a copy
  e.mov(1, dst_ud(base, 2), ud(kInline0, 1));   // source position
  e.mov(1, dst_ud(base, 3), ud(kCurbeM0, 3));   // search and mode control
  e.put(alu(eu::Mnemonic::Or, 1, dst_ud(base, 5), ud(base, 5), ud(kCurbeM0, 5)));   // the window size beside the dispatch ID
  e.copy(static_cast<uint16_t>(base + 1), kCurbeM1);
  e.put(alu(eu::Mnemonic::Or, 1, dst_ud(base + 1, 7), ud(base + 1, 7), ud(kInline0, 2)));   // partition mask, neighbours
}

// Media 3.5: the neighbour registers. `top`, `left` and (Haswell SIC) `chroma` are message registers.
void neighbours(Emitter& e, uint16_t top, uint16_t left, uint16_t chroma, bool sic) {
  read_block(e, kHeaderTop, kTop, 32, 1, d_scalar(kInline0, 3), d_scalar(kInline0, 5));
  read_block(e, kHeaderLeft, kLeft, 4, 16, d_scalar(kInline0, 4), d_scalar(kInline0, 6));
  if (sic) {
    read_block(e, kHeaderChromaTop, kChromaTop, 32, 1, d_scalar(kInline0, 3), d_scalar(kInline0, 7));
    read_block(e, kHeaderChromaLeft, kChromaLeft, 4, 8, d_scalar(kInline0, 4), d_scalar(kInline1, 0));
  }
  // Top: the top-left pixel in byte 7, the 16 top and 8 top-right pixels in bytes 8 to 31.
  e.copy(top, kTop);
  e.mov(1, dst_ud(top, 0), imm(0));
  e.put(alu(eu::Mnemonic::And, 1, dst_ud(top, 1), ud(top, 1), imm(0xFF000000u)));
  if (sic) e.put(alu(eu::Mnemonic::Or, 1, dst_ud(top, 1), ud(top, 1), imm(0x100u)));   // byte 5: luma intra mode
  // Left: byte 3 of each of the 16 rows into bytes 0 to 15; the neighbours' modes in DW4.
  e.zero(left);
  e.mov(16, eu::grf_dst(left, 0, eu::Type::UB), eu::grf(kLeft, 3, eu::Type::UB, eu::Region{32, 8, 4}));
  e.mov(1, dst_ud(left, 4), imm(vme::kNeighbourModes));
  if (sic) {
    e.mov(1, dst_ud(left, 7), imm(vme::kIntraModePenalty));
    e.mov(1, eu::grf_dst(left, 20, eu::Type::UW), uw_scalar(kChromaTop, 3));   // the top-left CbCr pair
    // Chroma: the top row's bytes 8 to 23 in DW4 to DW7, the left column's right-most pair of each row in words 0 to 7.
    e.zero(chroma);
    e.mov(4, eu::grf_dst(chroma, 16, eu::Type::UD), eu::grf(kChromaTop, 8, eu::Type::UD, eu::Region{4, 4, 1}));
    e.mov(8, eu::grf_dst(chroma, 0, eu::Type::UW), eu::grf(kChromaLeft, 2, eu::Type::UW, eu::Region{16, 8, 2}));
  }
}

void send_vme(Emitter& e, const eu::VmeMessage& m, uint16_t payload, uint16_t response, bool descriptor_in_a0, uint8_t curbe_dword) {
  eu::VmeSend s;
  s.message = m;
  s.payload = eu::grf(payload, 0, eu::Type::UD);
  s.response = eu::grf(response, 0, eu::Type::UW);
  Optional<eu::Instruction> i = eu::build_vme_send(e.device(), s);
  if (i.has_value() && descriptor_in_a0) {
    // Media 3.1: the Gen7 kernels build the descriptor in a0.0, with the QP's look-up index the CPU put in the CURBE.
    e.mov(1, eu::arf_reg(eu::arf::kAddress, 0, eu::Type::UD), ud(kCurbeMisc, curbe_dword));
    i.value().send.desc_is_reg = true;
    i.value().send.desc = 0;
  }
  e.put(i);
}

void end_thread(Emitter& e) {
  e.put(eu::copy_r0_header(e.device(), eu::grf(kEot, 0, eu::Type::UD)));
  e.put(eu::end_of_thread(e.device(), eu::grf(kEot, 0, eu::Type::UD)));
}

// The record's place (inline dword 9: bits 15:0 the byte offset in the row, 31:16 the row), widened into r9.2 and r9.3 because a
// header dword takes a dword scalar; r9.0 and r9.1 hold the offsets of the inter record's second and third writes.
void record_place(Emitter& e) {
  e.mov(1, eu::grf_dst(kTemp, 8, eu::Type::D), uw_scalar(kInline1, 2));
  e.mov(1, eu::grf_dst(kTemp, 12, eu::Type::D), uw_scalar(kInline1, 3));
}
eu::Operand record_x() { return d_scalar(kTemp, 2); }
eu::Operand record_y() { return d_scalar(kTemp, 3); }

void intra_kernel(Emitter& e) {
  const bool hsw = e.hsw();
  // Gen7: the intra message, m2 0, m3 top, m4 left. Haswell: SIC, m2 the cost table, m3 0, m4 top, m5 left, m6 chroma.
  e.put(eu::vme_message_start_code(e.device(), eu::grf(kMessageA, 0, eu::Type::UD), 5));
  universal(e, kMessageA);
  eu::VmeMessage m;
  if (hsw) {
    e.copy(kMessageA + 2, kCurbeMisc);
    e.zero(kMessageA + 3);
    neighbours(e, kMessageA + 4, kMessageA + 5, kMessageA + 6, true);
    m.op = eu::VmeOperation::Sic;
    send_vme(e, m, kMessageA, kResponseA, false, 0);
  } else {
    neighbours(e, kMessageA + 3, kMessageA + 4, 0, false);
    m.op = eu::VmeOperation::Intra;
    send_vme(e, m, kMessageA, kResponseA, true, 0);
  }
  // The 16-byte record: DW0, then DW4 to DW6 of the response.
  e.mov(1, dst_ud(kWriteA + 1, 0), ud(kResponseA, 0));
  e.mov(4, eu::grf_dst(kWriteA + 1, 4, eu::Type::UD), eu::grf(kResponseA, 16, eu::Type::UD, eu::Region{4, 4, 1}));
  record_place(e);
  write_block(e, kWriteA, 16, record_x(), record_y());
  end_thread(e);
}

void inter_kernel(Emitter& e) {
  const bool hsw = e.hsw();
  e.put(eu::vme_message_start_code(e.device(), eu::grf(kMessageA, 0, eu::Type::UD), 5));
  universal(e, kMessageA);
  uint16_t intra_response = kResponseA;
  eu::VmeMessage m;
  if (hsw) {
    // IME: m2 the cost table, m3 and m4 the search path.
    e.copy(kMessageA + 2, kCurbeMisc);
    e.copy(kMessageA + 3, kCurbePath0);
    e.copy(kMessageA + 4, kCurbePath1);
    m.op = eu::VmeOperation::Ime;
    send_vme(e, m, kMessageA, kResponseA, false, 0);
    // SIC for the intra check, with the same universal registers.
    e.copy(kMessageB, kMessageA);
    e.copy(kMessageB + 1, kMessageA + 1);
    e.copy(kMessageB + 2, kCurbeMisc);
    e.zero(kMessageB + 3);
    neighbours(e, kMessageB + 4, kMessageB + 5, kMessageB + 6, true);
    eu::VmeMessage sic;
    sic.op = eu::VmeOperation::Sic;
    send_vme(e, sic, kMessageB, kResponseB, false, 0);
    intra_response = kResponseB;
  } else {
    neighbours(e, kMessageA + 3, kMessageA + 4, 0, false);
    m.op = eu::VmeOperation::Mixed;
    send_vme(e, m, kMessageA, kResponseA, true, 1);
  }
  // The 160-byte record in three writes: vectors 0..63 and 64..127 bytes, then the 32 bytes of mode and costs.
  e.copy(kWriteA + 1, kResponseA + 1);
  e.copy(kWriteA + 2, kResponseA + 2);
  e.copy(kWriteB + 1, kResponseA + 3);
  e.copy(kWriteB + 2, kResponseA + 4);
  const uint16_t t = kWriteC + 1;
  e.mov(1, dst_ud(t, 0), ud(kResponseA, 0));
  e.mov(1, dst_ud(t, 1), ud(kResponseA, 6));
  e.mov(1, dst_ud(t, 2), uw_scalar(intra_response, 6));    // bytes 12-13: the best intra distortion
  if (hsw) {
    e.mov(1, dst_ud(t, 3), uw_scalar(kResponseA, 4));      // bytes 8-9: the best inter distortion
  } else {
    e.mov(1, dst_ud(t, 3), ud(kResponseA, 2));
  }
  e.mov(4, eu::grf_dst(t, 16, eu::Type::UD), eu::grf(intra_response, 16, eu::Type::UD, eu::Region{4, 4, 1}));
  e.mov(1, dst_ud(t, 7), ud(intra_response, 0));
  record_place(e);
  e.put(alu(eu::Mnemonic::Add, 1, eu::grf_dst(kTemp, 0, eu::Type::D), record_x(), eu::immediate(eu::Type::D, 64)));
  e.put(alu(eu::Mnemonic::Add, 1, eu::grf_dst(kTemp, 4, eu::Type::D), record_x(), eu::immediate(eu::Type::D, 128)));
  write_block(e, kWriteA, 64, record_x(), record_y());
  write_block(e, kWriteB, 64, d_scalar(kTemp, 0), record_y());
  write_block(e, kWriteC, 32, d_scalar(kTemp, 1), record_y());
  end_thread(e);
}

uint32_t align_up(uint32_t v, uint32_t a) { return (v + a - 1u) & ~(a - 1u); }

void store32(ByteView out, uint64_t offset, uint32_t v) {
  for (uint32_t b = 0; b < 4; ++b) out[offset + b] = static_cast<uint8_t>(v >> (8 * b));
}
uint32_t load32(ConstByteView in, uint64_t offset) {
  uint32_t v = 0;
  for (uint32_t b = 0; b < 4; ++b) v |= uint32_t{in[offset + b]} << (8 * b);
  return v;
}

}  // namespace

bool IntelGen7VmeKernels::build(const Gen7Variant& variant) {
  ready_ = false;
  binary_.clear();
  const eu::DeviceTraits device = eu::default_device_traits(variant.hsw() ? eu::Generation::Gen7_5 : eu::Generation::Gen7);
  uint32_t at = 0;
  for (uint32_t k = 0; k < kVmeKernelCount; ++k) {
    Emitter e(allocator_, device);
    if (k == static_cast<uint32_t>(VmeKernel::Intra)) {
      intra_kernel(e);
    } else {
      inter_kernel(e);
    }
    failed_kernel_ = k;
    if (!e.ok()) [[unlikely]] {
      status_ = 0x100u + e.failed_step();
      return false;
    }
    eu::AssembledKernel out(allocator_);
    const eu::AssembleStatus s = e.builder().assemble(eu::AssembleOptions{}, out);
    if (s != eu::AssembleStatus::Ok) [[unlikely]] {
      status_ = static_cast<uint32_t>(s);
      return false;
    }
    const uint32_t bytes = out.bytes();
    const uint32_t start = align_up(at, 64);
    if (!binary_.put_zeros(start - at)) [[unlikely]] {
      status_ = 0xFF;
      return false;
    }
    for (uint64_t q : out.qwords) {
      if (!binary_.put32(static_cast<uint32_t>(q)) || !binary_.put32(static_cast<uint32_t>(q >> 32))) [[unlikely]] {
        status_ = 0xFF;
        return false;
      }
    }
    offsets_[k] = start;
    sizes_[k] = bytes;
    at = start + bytes;
  }
  failed_kernel_ = 0;
  status_ = 0;
  ready_ = true;
  return true;
}

uint8_t vme_neighbour_flags(uint32_t mb_x, uint32_t mb_y, uint32_t width_mbs, uint32_t slice_first_mb) {
  // A neighbour is available when the picture has it and it belongs to the macroblock's slice (its index is not before the slice's
  // first): left (A and E), top (B), top-right (C), top-left (D). On a slice's first row this leaves at most the left pair, which is
  // the kernels' AND with 0xE0, and a top-right neighbour where the slice began left of it on the row above.
  const uint32_t index = mb_y * width_mbs + mb_x;
  const bool left = mb_x != 0 && index - 1u >= slice_first_mb;
  const bool top = mb_y != 0 && index - width_mbs >= slice_first_mb;
  const bool top_right = mb_y != 0 && mb_x + 1u < width_mbs && index - width_mbs + 1u >= slice_first_mb;
  const bool top_left = mb_y != 0 && mb_x != 0 && index - width_mbs - 1u >= slice_first_mb;
  return static_cast<uint8_t>((left ? vme::kAvailLeft : 0u) | (top ? vme::kAvailTop : 0u) | (top_right ? vme::kAvailTopRight : 0u) |
                              (top_left ? vme::kAvailTopLeft : 0u));
}

uint32_t vme_window_origin(uint32_t mb_x, uint32_t mb_y, uint32_t width_mbs, uint32_t height_mbs) {
  // The window's left edge in pixels, kept inside [0, width - 48] when the picture is at least as wide (and the same vertically).
  auto place = [](uint32_t mb, uint32_t mbs, uint32_t before, uint32_t window) -> int32_t {
    const int32_t pos = static_cast<int32_t>(mb * 16u);
    int32_t edge = pos - static_cast<int32_t>(before);
    const int32_t limit = static_cast<int32_t>(mbs * 16u) - static_cast<int32_t>(window);
    if (limit >= 0) {
      edge = edge < 0 ? 0 : edge;
      edge = edge > limit ? limit : edge;
    }
    return edge - pos;
  };
  const int32_t x = place(mb_x, width_mbs, 16, vme::kWindowWidth);
  const int32_t y = place(mb_y, height_mbs, 12, vme::kWindowHeight);
  return (static_cast<uint32_t>(x) & 0xFFFFu) | (static_cast<uint32_t>(y) << 16);
}

void vme_search_path(uint8_t (&path)[vme::kSearchPathBytes]) {
  // Right, down, left, up with run lengths 1, 1, 2, 2, ..., 7, 7: 2 x (1 + ... + 7) = 56 steps.
  static constexpr uint8_t kSteps[4] = {0x01, 0x10, 0x0F, 0xF0};
  uint32_t n = 0;
  for (uint32_t run = 1, dir = 0; n < vme::kSearchPathBytes; ++dir) {
    for (uint32_t s = 0; s < run && n < vme::kSearchPathBytes; ++s) path[n++] = kSteps[dir & 3u];
    if ((dir & 1u) != 0) ++run;
  }
}

uint64_t vme_output_bytes(const VmePicture& p) {
  return uint64_t{p.width_mbs} * p.height_mbs * (p.inter ? vme::kInterRecordBytes : vme::kIntraRecordBytes);
}
uint64_t vme_object_bytes(const VmePicture& p) { return (uint64_t{p.width_mbs} * p.height_mbs + 1u) * vme::kObjectBytes; }

bool vme_job_ok(const Gen7Variant& variant, const VmeJob& job) {
  (void)variant;
  const VmePicture& p = job.picture;
  if (p.width_mbs == 0 || p.height_mbs == 0 || p.width_mbs > mfx::kMaxMbs || p.height_mbs > mfx::kMaxMbs || p.qp > 51) [[unlikely]] return false;
  if (job.width != p.width_mbs * 16u || job.height != p.height_mbs * 16u) [[unlikely]] return false;
  if (job.source_layout_pitch == 0 || job.source_layout_pitch % 128u != 0 || job.source_layout_pitch < job.width ||
      job.source_layout_pitch > (1u << 18)) [[unlikely]]
    return false;
  if (job.chroma_row < job.height || job.surface_rows < job.chroma_row + job.height / 2u || job.surface_rows > (1u << 14)) [[unlikely]] return false;
  const uint32_t page_mask = 0xFFFu;
  if (job.source == 0 || (job.source & page_mask) != 0 || job.output == 0 || (job.output & page_mask) != 0 || job.state == 0 ||
      (job.state & page_mask) != 0 || job.kernels == 0 || (job.kernels & page_mask) != 0 || job.objects == 0 || (job.objects & 63u) != 0)
      [[unlikely]]
    return false;
  if (p.inter && (job.reference == 0 || (job.reference & page_mask) != 0)) [[unlikely]] return false;
  for (uint32_t k = 0; k < kVmeKernelCount; ++k)
    if ((job.kernel_offset[k] & 63u) != 0 || job.kernel_offset[k] >= job.kernels_bytes) [[unlikely]] return false;
  // Slices: ascending, the first at 0, all inside the picture.
  const uint32_t mbs = p.width_mbs * p.height_mbs;
  uint32_t previous = 0;
  for (uint32_t i = 0; i < p.slice_first_mb.size(); ++i) {
    const uint32_t f = p.slice_first_mb[i];
    if ((i == 0 && f != 0) || (i != 0 && f <= previous) || f >= mbs) [[unlikely]] return false;
    previous = f;
  }
  return true;
}

void vme_state_table(ArrayView<uint32_t> out) {
  uint8_t path[vme::kSearchPathBytes];
  vme_search_path(path);
  for (uint32_t e = 0; e < vme::kVmeStateEntries; ++e) {
    ArrayView<uint32_t> entry = out.subview(e * vme::kVmeStateEntryDwords, vme::kVmeStateEntryDwords);
    entry.fill(0);
    for (uint32_t d = 0; d < 14; ++d)
      entry[d] = uint32_t{path[4 * d]} | uint32_t{path[4 * d + 1]} << 8 | uint32_t{path[4 * d + 2]} << 16 | uint32_t{path[4 * d + 3]} << 24;
    entry[14] = vme::kModeCost16 | vme::kModeCost16 << 16;   // sets 0 and 1
    entry[15] = vme::kModeCost16 | vme::kModeCost16 << 16;   // sets 2 and 3
    for (uint32_t j = 0; j < 4; ++j) {
      entry[16 + 4 * j] = vme::kModeCostDword;
      entry[17 + 4 * j] = vme::kModeCostDword;
      entry[18 + 4 * j] = vme::kMvCostLow;
      entry[19 + 4 * j] = vme::kMvCostHigh;
    }
  }
}

Optional<uint32_t> vme_gen7_descriptor(const Gen7Variant& variant, VmeKernel kernel, uint32_t qp) {
  if (variant.hsw() || qp > 51) [[unlikely]] return {};
  eu::VmeMessage m;
  m.op = kernel == VmeKernel::Intra ? eu::VmeOperation::Intra : eu::VmeOperation::Mixed;
  m.binding_table_index = vme::kBtiSource;
  m.qp = static_cast<uint8_t>(qp);
  const Optional<eu::Descriptor> d = eu::vme_descriptor(eu::Generation::Gen7, m);
  if (!d.has_value()) [[unlikely]] return {};
  return eu::make_descriptor(eu::Generation::Gen7, d.value());
}

bool vme_curbe(const Gen7Variant& variant, const VmePicture& p, ByteView out) {
  if (out.size() < vme::kCurbeBytes || p.qp > 51) [[unlikely]] return false;
  ByteView c = out.first(vme::kCurbeBytes);
  c.fill(0);
  // r1 (offset 0): M0's search control and window size.
  store32(c, 0 + 12, vme::kSearchQuarterPel);
  store32(c, 0 + 20, vme::kWindowHeight << 24 | vme::kWindowWidth << 16);
  // r2 (offset 32): M1.
  store32(c, 32 + 0, vme::kM1Adaptive);
  store32(c, 32 + 4, vme::kM1MaxVectors);
  store32(c, 32 + 8, vme::kM1SearchLengths);
  if (!variant.hsw()) {
    const Optional<uint32_t> intra = vme_gen7_descriptor(variant, VmeKernel::Intra, p.qp);
    const Optional<uint32_t> mixed = vme_gen7_descriptor(variant, VmeKernel::Inter, p.qp);
    if (!intra.has_value() || !mixed.has_value()) [[unlikely]] return false;
    store32(c, 64 + 0, intra.value());
    store32(c, 64 + 4, mixed.value());
    return true;
  }
  // Haswell r3: the cost table (universal input r2), r4 and r5: the IME search path.
  uint8_t universal[96] = {};
  ByteView u(universal, sizeof universal);
  using F = eu::VmeUniInput;
  const F modes[] = {F::Mode0Cost, F::Mode1Cost, F::Mode2Cost, F::Mode3Cost, F::Mode4Cost,
                     F::Mode5Cost, F::Mode6Cost, F::Mode7Cost, F::Mode8Cost, F::Mode9Cost};
  for (F f : modes)
    if (!eu::vme_write(eu::Generation::Gen7_5, f, u, vme::kModeCost16 & 0xFFu)) [[unlikely]] return false;
  const F mvs[] = {F::MV0Cost, F::MV1Cost, F::MV2Cost, F::MV3Cost, F::MV4Cost, F::MV5Cost, F::MV6Cost, F::MV7Cost};
  for (uint32_t i = 0; i < 8; ++i) {
    const uint32_t v = ((i < 4 ? vme::kMvCostLow : vme::kMvCostHigh) >> (8 * (i & 3u))) & 0xFFu;
    if (!eu::vme_write(eu::Generation::Gen7_5, mvs[i], u, v)) [[unlikely]] return false;
  }
  c.subview(64, 32).copy_from(u.subview(64, 32));
  uint8_t path[vme::kSearchPathBytes];
  vme_search_path(path);
  uint8_t ime[64] = {};
  ByteView im(ime, sizeof ime);
  for (uint32_t i = 0; i < vme::kSearchPathBytes; ++i)
    if (!eu::vme_write(eu::Generation::Gen7_5, static_cast<eu::VmeImeInput>(static_cast<uint32_t>(eu::VmeImeInput::IMESearchPathDelta0) + i), im,
                       path[i])) [[unlikely]]
      return false;
  c.subview(96, 64).copy_from(im);
  return true;
}

void vme_inline_data(const VmeJob& job, uint32_t mb_x, uint32_t mb_y, uint32_t (&out)[vme::kInlineDwords]) {
  const VmePicture& p = job.picture;
  const uint32_t index = mb_y * p.width_mbs + mb_x;
  uint32_t slice = 0;
  for (uint32_t f : p.slice_first_mb) slice = f <= index ? f : slice;
  uint32_t m1 = p.transform_8x8 ? 0u : uint32_t{vme::kPartitionNo8x8};
  m1 |= uint32_t{vme_neighbour_flags(mb_x, mb_y, p.width_mbs, slice)} << 8;
  const uint32_t x = mb_x * 16u, y = mb_y * 16u;
  const uint32_t record = p.inter ? vme::kInterRecordBytes : vme::kIntraRecordBytes;
  out[0] = vme_window_origin(mb_x, mb_y, p.width_mbs, p.height_mbs);
  out[1] = x | y << 16;
  out[2] = m1;
  out[3] = x - 8u;
  out[4] = x - 4u;
  out[5] = y - 1u;
  out[6] = y;
  out[7] = job.chroma_row + y / 2u - 1u;
  out[8] = job.chroma_row + y / 2u;
  out[9] = (mb_x * record) | mb_y << 16;
}

namespace {

// RENDER_SURFACE_STATE of a 2D surface for the media block messages.
MemStatus media_surface(const Gen7Variant& variant, uint32_t format, uint32_t address, uint32_t width, uint32_t height, uint32_t pitch, bool tiled,
                        uint8_t mocs, uint32_t (&s)[rss::kDwords]) {
  if (width == 0 || height == 0 || width > (1u << 14) || height > (1u << 14) || pitch == 0 || pitch > (1u << 18)) [[unlikely]]
    return MemStatus::BadArgument;
  for (uint32_t& d : s) d = 0;
  s[0] = rss::kSurfaceType.place(rss::kSurfaceType_Surftype2d) | rss::kSurfaceFormat.place(format) |
         rss::kTiledSurface.place(tiled ? 1u : 0u) | rss::kTileWalk.place(tiled ? rss::kTileWalk_TilewalkYmajor : 0u);
  s[1] = address;
  s[2] = rss::kWidth.place(width - 1u) | rss::kHeight.place(height - 1u);
  s[3] = rss::kSurfacePitch.place(pitch - 1u);
  s[5] = rss::kMocs.place(mocs);
  const Swizzle identity[4] = {Swizzle::Red, Swizzle::Green, Swizzle::Blue, Swizzle::Alpha};
  bool shader_swizzle = false;
  const MemStatus sw = apply_texture_swizzle(variant, identity, &s[7], &shader_swizzle);
  if (sw != MemStatus::Ok || shader_swizzle) [[unlikely]] return MemStatus::Invalid;
  return MemStatus::Ok;
}

// The VME (advanced) surface state of an NV12 picture. Its layout is not in the document (status file gap): DW0 the base; DW1 bits
// 31:18 height - 1, 17:4 width - 1 (pixels), 3:2 the picture structure (0 frame); DW2 bits 31:28 the format, 27 interleaved chroma,
// 25:22 MOCS, 20:3 pitch - 1, 1 tiled, 0 the Y-major walk; DW3 bits 14:0 the Cb row; DW4 the Cr offsets (0); DW5 to DW7 0.
void vme_surface(const VmeJob& job, uint32_t address, uint32_t (&s)[8]) {
  for (uint32_t& d : s) d = 0;
  s[0] = address;
  s[1] = (job.height - 1u) << 18 | (job.width - 1u) << 4;
  s[2] = kVmeSurfaceFormatPlanar420 << 28 | 1u << 27 | (uint32_t{job.mocs} & 0xFu) << 22 | (job.source_layout_pitch - 1u) << 3 | 1u << 1 | 1u;
  s[3] = job.chroma_row & 0x7FFFu;
}

}  // namespace

MemStatus build_vme_batch(const Gen7Variant& variant, const VmeJob& job, ByteView state, ArrayView<uint32_t> objects, IntelMemCommandWriter& batch) {
  if (!vme_job_ok(variant, job)) [[unlikely]] return MemStatus::BadArgument;
  const VmePicture& p = job.picture;
  const uint64_t object_dwords = vme_object_bytes(p) / 4u;
  if (state.size() < vme::kStateBytes || objects.size() < object_dwords || !batch.room(kVmeBatchMaxDwords)) [[unlikely]] return MemStatus::NoSpace;
  const uint32_t record = p.inter ? vme::kInterRecordBytes : vme::kIntraRecordBytes;
  // The surfaces.
  uint32_t media[rss::kDwords], output[rss::kDwords];
  MemStatus s = media_surface(variant, kFormatR8Unorm, job.source, job.width, job.surface_rows, job.source_layout_pitch, true, job.mocs, media);
  if (s == MemStatus::Ok)
    s = media_surface(variant, kFormatR32Uint, job.output, p.width_mbs * record / 4u, p.height_mbs, p.width_mbs * record, false, job.mocs, output);
  if (s != MemStatus::Ok) [[unlikely]] return s;
  uint32_t source[8], reference[8];
  vme_surface(job, job.source, source);
  vme_surface(job, p.inter ? job.reference : job.source, reference);
  // Everything is checked; from here on only writes.
  ByteView st = state.first(vme::kStateBytes);
  st.fill(0);
  auto put_state = [&](uint32_t offset, ArrayView<const uint32_t> dwords) {
    for (uint32_t i = 0; i < dwords.size(); ++i) store32(st, offset + 4u * i, dwords[i]);
  };
  const uint32_t surface_of[vme::kBindingEntries] = {vme::kBtiSource, vme::kBtiReference0, vme::kBtiReference1, vme::kBtiOutput, vme::kBtiMedia};
  for (uint32_t b : surface_of) store32(st, vme::kSurfaceRegion + vme::kBindingTableOffset + 4u * b, vme::kSurfaceStateOffset + 32u * b);
  put_state(vme::kSurfaceRegion + vme::kSurfaceStateOffset + 32u * vme::kBtiSource, ArrayView<const uint32_t>(source));
  put_state(vme::kSurfaceRegion + vme::kSurfaceStateOffset + 32u * vme::kBtiReference0, ArrayView<const uint32_t>(reference));
  put_state(vme::kSurfaceRegion + vme::kSurfaceStateOffset + 32u * vme::kBtiReference1, ArrayView<const uint32_t>(reference));
  put_state(vme::kSurfaceRegion + vme::kSurfaceStateOffset + 32u * vme::kBtiOutput, ArrayView<const uint32_t>(output));
  put_state(vme::kSurfaceRegion + vme::kSurfaceStateOffset + 32u * vme::kBtiMedia, ArrayView<const uint32_t>(media));
  // The interface descriptors.
  for (uint32_t k = 0; k < kVmeKernelCount; ++k) {
    uint32_t d[idd::kDwords] = {};
    d[0] = idd::kKernelStartPointer.place(job.kernel_offset[k] >> 6);
    d[2] = variant.hsw() ? 0u : idd::kSamplerStatePointer.place(vme::kVmeStateOffset >> 5);
    d[3] = idd::kBindingTablePointer.place(vme::kBindingTableOffset >> 5) | idd::kBindingTableEntryCount.place(vme::kBindingEntries);
    d[4] = idd::kConstantUrbEntryReadLength.place(vme::kCurbeRegisters);
    put_state(vme::kDynamicRegion + vme::kDescriptorOffset + 32u * k, ArrayView<const uint32_t>(d));
  }
  (void)vme_curbe(variant, p, st.subview(vme::kDynamicRegion + vme::kCurbeOffset, vme::kCurbeBytes));   // (checked by vme_job_ok's QP)
  if (!variant.hsw()) {
    uint32_t table[vme::kVmeStateEntries * vme::kVmeStateEntryDwords];
    vme_state_table(ArrayView<uint32_t>(table));
    put_state(vme::kDynamicRegion + vme::kVmeStateOffset, ArrayView<const uint32_t>(table));
  }
  // The second-level batch: one MEDIA_OBJECT per macroblock, then the end.
  const uint32_t kernel = p.inter ? 1u : 0u;
  uint64_t at = 0;
  for (uint32_t y = 0; y < p.height_mbs; ++y) {
    for (uint32_t x = 0; x < p.width_mbs; ++x) {
      uint32_t inline_data[vme::kInlineDwords];
      vme_inline_data(job, x, y, inline_data);
      objects[at + 0] = mo::kHeader | (vme::kObjectDwords - mo::kBias);
      objects[at + 1] = mo::kInterfaceDescriptorOffset.place(kernel);
      for (uint32_t i = 2; i < vme::kObjectHeaderDwords; ++i) objects[at + i] = 0;
      for (uint32_t i = 0; i < vme::kInlineDwords; ++i) objects[at + vme::kObjectHeaderDwords + i] = inline_data[i];
      at += vme::kObjectDwords;
    }
  }
  for (uint32_t i = 0; i < vme::kObjectDwords; ++i) objects[at + i] = 0;
  objects[at + 1] = mi::kBatchBufferEnd;

  // The first-level batch.
  IntelGen7StateEmitter emitter(variant, job.tlb_scratch_ggtt, ScratchTarget{job.tlb_scratch_ggtt, true});
  const IntelMemCommandWriter saved = batch;
  s = emitter.pipeline_select(batch, Pipeline::Media);
  BaseAddresses b;
  b.general = StateBase{0, job.mocs, true};
  b.surface = StateBase{job.state + vme::kSurfaceRegion, job.mocs, true};
  b.dynamic = StateBase{job.state + vme::kDynamicRegion, job.mocs, true};
  b.indirect = StateBase{0, job.mocs, true};
  b.instruction = StateBase{job.kernels, job.mocs, true};
  b.dynamic_bound = StateBound{job.state + vme::kStateBytes, true};
  b.instruction_bound = StateBound{job.kernels + align_up(job.kernels_bytes, 4096), true};
  b.stateless_mocs = job.mocs;
  if (s == MemStatus::Ok) s = emitter.state_base_address(batch, b);
  uint32_t v[vfe::kDwords] = {};
  v[0] = vfe::kHeader | (vfe::kDwords - vfe::kBias);
  v[2] = vfe::kMaximumNumberOfThreads.place(vme::kThreads - 1u) | vfe::kNumberOfUrbEntries.place(vme::kUrbEntries);
  v[4] = vfe::kUrbEntryAllocationSize.place(vme::kUrbEntryRegisters - 1u) | vfe::kCurbeAllocationSize.place(vme::kVfeCurbeField);
  const uint32_t curbe[curbe_load::kDwords] = {curbe_load::kHeader | (curbe_load::kDwords - curbe_load::kBias), 0,
                                               curbe_load::kCurbeTotalDataLength.place(vme::kCurbeBytes), vme::kCurbeOffset};
  const uint32_t descriptors[idd_load::kDwords] = {idd_load::kHeader | (idd_load::kDwords - idd_load::kBias), 0,
                                                   idd_load::kInterfaceDescriptorTotalLength.place(32u * kVmeKernelCount), vme::kDescriptorOffset};
  const uint32_t start = mi::kBatchBufferStart | mi::kBatchPpgtt | (variant.hsw() ? mi::kBatchNonSecureHsw : 0u);
  if (s == MemStatus::Ok && !(batch.emit(ArrayView<const uint32_t>(v)) && batch.emit(ArrayView<const uint32_t>(curbe)) &&
                              batch.emit(ArrayView<const uint32_t>(descriptors)) && batch.emit(start) && batch.emit(job.objects))) [[unlikely]]
    s = MemStatus::NoSpace;
  if (s != MemStatus::Ok) [[unlikely]] {
    batch = saved;
    return s;
  }
  return MemStatus::Ok;
}

Optional<AvcPakMacroblock> vme_macroblock(const Gen7Variant& variant, const VmePicture& p, ConstByteView records, uint32_t mb_x, uint32_t mb_y) {
  if (mb_x >= p.width_mbs || mb_y >= p.height_mbs || p.qp > 51) [[unlikely]] return {};
  const uint32_t record = p.inter ? vme::kInterRecordBytes : vme::kIntraRecordBytes;
  const uint64_t index = uint64_t{mb_y} * p.width_mbs + mb_x;
  const uint64_t offset = index * record;
  if (records.size() < offset || records.size() - offset < record) [[unlikely]] return {};
  const ConstByteView r = records.subview(offset, record);
  AvcPakMacroblock mb;
  mb.x = mb_x;
  mb.y = mb_y;
  mb.qp = p.qp;
  if (!p.inter) {
    mb.intra = true;
    mb.mode = load32(r, 0);
    for (uint32_t i = 0; i < 3; ++i) mb.intra_modes[i] = load32(r, 4u + 4u * i);
    return mb;
  }
  const uint32_t t = vme::kInterVectorBytes;
  const uint32_t intra_cost = load32(r, t + 8) & 0xFFFFu;
  const uint32_t inter_cost = variant.hsw() ? (load32(r, t + 12) & 0xFFFFu) : load32(r, t + 12);
  mb.intra = avc_pak_choose_intra(intra_cost, inter_cost);
  if (mb.intra) {
    mb.mode = load32(r, t + 28);
    for (uint32_t i = 0; i < 3; ++i) mb.intra_modes[i] = load32(r, t + 16u + 4u * i);
  } else {
    mb.mode = load32(r, t + 0);
    mb.inter_modes = (load32(r, t + 4) >> 8) & 0xFFFFu;
    mb.mv_count = vme::kRecordVectors;
    mb.mv_offset = static_cast<uint32_t>(offset);
  }
  return mb;
}

}  // namespace hardware::intel_gen7
