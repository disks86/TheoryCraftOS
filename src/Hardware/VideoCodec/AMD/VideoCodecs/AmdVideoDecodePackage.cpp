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

#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoDecodePackage.hpp"

namespace hardware::amd_video {
namespace {

// One address slot of rvcn_decode_buffer_t, in structure order (DecodeMessages: offsets 0x04 to 0x80, hi then lo).
struct Slot {
  uint64_t DecodeBuffers::*address;
  uint32_t flag;
};
constexpr Slot kSlots[] = {
    {&DecodeBuffers::message, dec_flag::kMsg},                    // 0x04 msg_buffer_address
    {&DecodeBuffers::dpb, dec_flag::kDpb},                        // 0x0C dpb_buffer_address
    {&DecodeBuffers::target, dec_flag::kTarget},                  // 0x14 target_buffer_address
    {&DecodeBuffers::session_context, dec_flag::kSessionContext}, // 0x1C session_contex_buffer_address
    {&DecodeBuffers::bitstream, dec_flag::kBitstream},            // 0x24 bitstream_buffer_address
    {&DecodeBuffers::context, dec_flag::kContext},                // 0x2C context_buffer_address
    {&DecodeBuffers::feedback, dec_flag::kFeedback},              // 0x34 feedback_buffer_address
    {&DecodeBuffers::luma_hist, dec_flag::kLumaHist},             // 0x3C luma_hist_buffer_address
    {&DecodeBuffers::prob_table, dec_flag::kProbTable},           // 0x44 prob_tbl_buffer_address
    {&DecodeBuffers::sclr_coeff, dec_flag::kSclrCoef},            // 0x4C sclr_coeff_buffer_address
    {&DecodeBuffers::it_scaling, dec_flag::kItScaling},           // 0x54 it_sclr_table_buffer_address
    {&DecodeBuffers::sclr_target, dec_flag::kScalerTarget},       // 0x5C sclr_target_buffer_address
    {&DecodeBuffers::subsample, dec_flag::kSubsampleSizeInfo},    // 0x64 subsample
    {&DecodeBuffers::mpeg2_pic_param, dec_flag::kPictureParam},   // 0x6C mpeg2_pic_param_buffer_address
    {&DecodeBuffers::mpeg2_mb_control, dec_flag::kMbControl},     // 0x74 mpeg2_mb_control_buffer_address
    {&DecodeBuffers::mpeg2_idct_coeff, dec_flag::kIdctCoef},      // 0x7C mpeg2_idct_coeff_buffer_address
};
static_assert(1 + 2 * (sizeof(kSlots) / sizeof(kSlots[0])) == kDecodeBufferDwords, "valid_buf_flag plus 16 address pairs");

constexpr uint32_t kAllowedExtraFlags = dec_flag::kRefBuffer;

// A GPU virtual address in canonical 48-bit form: bits 63:47 all equal (the high half is the sign-extended GMC hole form).
constexpr bool canonical_va(uint64_t address) {
  const uint64_t top = address >> 47;
  return top == 0 || top == (uint64_t{1} << 17) - 1;
}

}  // namespace

uint32_t decode_buffer_flags(const DecodeBuffers& buffers) {
  uint32_t flags = buffers.extra_flags;
  for (const Slot& slot : kSlots) flags |= (buffers.*slot.address != 0) ? slot.flag : 0u;
  return flags;
}

bool write_decode_buffer(DwordWriter& w, const DecodeBuffers& buffers) {
  if (buffers.message == 0) [[unlikely]] return false;
  if ((buffers.extra_flags & ~kAllowedExtraFlags) != 0) [[unlikely]] return false;
  bool canonical = true;
  for (const Slot& slot : kSlots) canonical &= canonical_va(buffers.*slot.address);
  if (!canonical) [[unlikely]] return false;
  w.put(decode_buffer_flags(buffers));
  for (const Slot& slot : kSlots) {
    const uint64_t address = buffers.*slot.address;
    w.put(static_cast<uint32_t>(address >> 32));
    w.put(static_cast<uint32_t>(address));
  }
  return w.ok();
}

bool unified_decode_ib(DwordWriter& w, const DecodeBuffers& buffers, bool signature) {
  const UnifiedIb ib = begin_unified_ib(w, UnifiedEngine::Decode, signature);
  w.put(kDecodePackageBytes);
  w.put(dec_param::kDecodeBuffer);
  if (!write_decode_buffer(w, buffers)) [[unlikely]] return false;
  return finish_unified_ib(w, ib);
}

}  // namespace hardware::amd_video
