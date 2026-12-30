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

#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgVideo.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgAuxTable.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgCommandBuilder.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgEngines.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgVideoCommandTables.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgWorkarounds.hpp"

namespace hardware::intel_xehpg {

namespace vt = video_tables;
using intel_mem::IntelMemCommands;
using intel_mem::IntelMemCommandWriter;

namespace {

constexpr uint64_t kAddressLimit = 1ull << 48;
constexpr uint32_t kMfxWaitIdle = vcmd::mfx_wait::kHeader | (1u << 8);   // MFX_WAIT with the MFX sync control flag (section 2)
constexpr uint32_t kHucRegions = 16;                                     // HUC_VIRTUAL_ADDR_STATE elements
constexpr uint32_t kHucDmemMaxBytes = 0x1ffc0;                           // HUC_DMEM_STATE length field: bits 16:6
constexpr uint32_t kHucStreamAddressLimit = 1u << 29;                    // HUC_STREAM_OBJECT stream-in address: bits 28:0
constexpr uint32_t kSdiDwords = 4, kSrmDwords = 4, kFlushDwDwords = 4;   // MI_STORE_DATA_IMM, MI_STORE_REGISTER_MEM, MI_FLUSH_DW (12.55+)

constexpr uint64_t ceil_div(uint64_t a, uint64_t b) { return (a + b - 1) / b; }
constexpr uint64_t align_up(uint64_t a, uint64_t b) { return ceil_div(a, b) * b; }
constexpr uint64_t even(uint64_t a) { return a + (a & 1); }

[[nodiscard]] XeHpgStatus put(IntelMemCommandWriter& w, ArrayView<const uint32_t> dwords) {
  if (!w.room(dwords.size())) [[unlikely]] return XeHpgStatus::NoSpace;
  return w.emit(dwords) ? XeHpgStatus::Ok : XeHpgStatus::NoSpace;
}

bool picture_ok(uint32_t width, uint32_t height) {
  return width != 0 && height != 0 && width <= kVideoMaxDimension && height <= kVideoMaxDimension;
}

bool is_mfx(VideoCodec codec) {
  return codec == VideoCodec::Avc || codec == VideoCodec::Mpeg2 || codec == VideoCodec::Jpeg || codec == VideoCodec::Vp8;
}

// A command's header with its length: the bits a command is known by (type, pipeline, opcode, sub-opcode, length).
constexpr uint32_t kHeaderIdentityMask = 0xffff0fffu;

}  // namespace

// --- Section 1.

bool vdbox_register(uint32_t instance, uint32_t offset, uint32_t* out) {
  uint32_t base = 0;
  if (offset >= kVdboxRegisterSpan || (offset & 3) != 0) [[unlikely]] return false;
  if (!engine_base(intel_mem::EngineClass::Video, instance, &base)) [[unlikely]] return false;
  *out = base + offset;
  return true;
}

bool vdbox_register_mmio(const XeHpgIdentity& identity, uint32_t instance, uint32_t offset, uint32_t* out) {
  uint32_t reg = 0;
  if (!identity.valid() || !vdbox_register(instance, offset, &reg)) [[unlikely]] return false;
  *out = reg + (identity.mtl_class() ? kMediaGtCpuOffset : 0u);
  return true;
}

// --- Sections 2 to 7.

VideoFramePlan video_frame_plan(VideoCodec codec) {
  VideoFramePlan plan{};
  if (is_mfx(codec)) {
    // Sections 3 and 7: the MFX well, no VD_CONTROL_STATE, no VD_PIPELINE_FLUSH; MFX_ERROR_FLAG, MFX_FRAME_CRC, MFX_MB_COUNT.
    plan.pipe = VideoPipe::Mfx;
    plan.force_wakeup = kForceWakeWellMasks | kForceWakeMfxWell;
    plan.vd_control = false;
    plan.pipeline_flush = 0;
    plan.pipe_mode_header = vcmd::mfx_pipe_mode_select::kHeader;
    plan.pipe_mode_dwords = vcmd::mfx_pipe_mode_select::kDwords;
    plan.status_count = 3;
    plan.status[0] = vt::kMfxErrorFlag;
    plan.status[1] = vt::kMfxFrameCrc;
    plan.status[2] = vt::kMfxMbCount;
    return plan;
  }
  plan.force_wakeup = kForceWakeWellMasks | kForceWakeHevcWell;
  plan.vd_control = true;
  if (codec == VideoCodec::Av1) {
    // Section 6: AVP done, AVP flush (and the parser, as the media driver's AV1 packet waits for it too; see the status file).
    plan.pipe = VideoPipe::Avp;
    plan.pipeline_flush = kVdFlushAvpDone | kVdFlushAvp | kVdFlushParserDone;
    plan.pipe_mode_header = vcmd::avp_pipe_mode_select::kHeader;
    plan.pipe_mode_dwords = vcmd::avp_pipe_mode_select::kDwords;
    plan.status_count = 1;
    plan.status[0] = vt::kAvpDecErrorStatus;
    return plan;
  }
  // Sections 4 and 5: HEVC done, HEVC flush, the VD command parser done (VP9 runs on the same HCP pipe and takes the same bits).
  plan.pipe = VideoPipe::Hcp;
  plan.pipeline_flush = kVdFlushHevcDone | kVdFlushHevc | kVdFlushParserDone;
  plan.pipe_mode_header = vcmd::hcp_pipe_mode_select::kHeader;
  plan.pipe_mode_dwords = vcmd::hcp_pipe_mode_select::kDwords;
  if (codec == VideoCodec::Hevc) {
    plan.status_count = 3;
    plan.status[0] = vt::kHcpDecStatus;
    plan.status[1] = vt::kHcpCabacStatus;
    plan.status[2] = vt::kHcpFrameCrc;
  } else {
    plan.status_count = 2;
    plan.status[0] = vt::kHcpDecStatus;
    plan.status[1] = vt::kHcpFrameCrc;
  }
  return plan;
}

uint32_t video_pipe_mode_dwords(VideoCodec codec) {
  const VideoFramePlan plan = video_frame_plan(codec);
  return (plan.vd_control ? vcmd::vd_control_state::kDwords : 0u) + 2u + plan.pipe_mode_dwords;
}

uint32_t XeHpgVideoFrame::status_register_count() const { return plan_.status_count + (setup_.huc_s2l ? 2u : 0u); }

uint32_t video_end_dwords(const VideoFrameSetup& setup) {
  const VideoFramePlan plan = video_frame_plan(setup.codec);
  const uint32_t registers = plan.status_count + (setup.huc_s2l ? 2u : 0u);
  return (plan.vd_control ? vcmd::vd_control_state::kDwords : 0u) + (plan.pipeline_flush != 0 ? vcmd::vd_pipeline_flush::kDwords : 0u) +
         kFlushDwDwords + registers * kSrmDwords + kFlushDwDwords + kSdiDwords + 1u;
}

XeHpgStatus XeHpgVideoFrame::begin() {
  if (state_ != State::Created) [[unlikely]] return XeHpgStatus::NotReady;
  if (!identity_.valid()) [[unlikely]] return XeHpgStatus::NotReady;
  uint32_t probe = 0;
  if (!vdbox_register(setup_.instance, 0, &probe)) [[unlikely]] return XeHpgStatus::BadArgument;
  if (setup_.status_slot == 0 || (setup_.status_slot & (kVideoStatusSlotBytes - 1)) != 0 ||
      setup_.status_slot > kAddressLimit - kVideoStatusSlotBytes) [[unlikely]]
    return XeHpgStatus::BadArgument;
  if (setup_.fence_address != 0 && ((setup_.fence_address & 7) != 0 || setup_.fence_address >= kAddressLimit)) [[unlikely]]
    return XeHpgStatus::BadArgument;
  // HuC work runs on VCS0 and its registers are VCS0's (section 1); only short-format HEVC uses it.
  if (setup_.huc_s2l && (setup_.codec != VideoCodec::Hevc || setup_.instance != 0)) [[unlikely]] return XeHpgStatus::BadArgument;
  if (status_register_count() > kVideoStatusMaxRegisters) [[unlikely]] return XeHpgStatus::BadArgument;
  if (setup_.aux_table_root != 0) {
    if (!identity_.mtl_class()) [[unlikely]] return XeHpgStatus::Unsupported;   // DG2 / ATS-M: flat CCS, no aux table (9.9)
    if ((setup_.aux_table_root & 0x7fff) != 0 || setup_.aux_table_root >= kAddressLimit) [[unlikely]] return XeHpgStatus::BadArgument;
  }
  if (!w_.room(kVideoBeginMaxDwords)) [[unlikely]] return XeHpgStatus::NoSpace;

  const uint32_t wake[2] = {cmd::mi_force_wakeup::kHeader, plan_.force_wakeup};
  XeHpgStatus status = put(w_, ArrayView<const uint32_t>(wake, 2));
  if (status != XeHpgStatus::Ok) [[unlikely]] return status;
  if (setup_.aux_table_root != 0) {
    status = emit_aux_context_setup(identity_, w_, intel_mem::EngineClass::Video, setup_.aux_table_root);
    if (status != XeHpgStatus::Ok) [[unlikely]] return status;
  }
  const IntelMemCommands commands(identity_.mem());
  status = from_mem_status(commands.store_dword(w_, setup_.status_slot + kVideoStatusStartDword * 4, setup_.submission + 1, setup_.status_ggtt));
  if (status != XeHpgStatus::Ok) [[unlikely]] return status;
  state_ = State::Begun;
  return XeHpgStatus::Ok;
}

uint64_t XeHpgVideoFrame::huc_s2l_dwords(uint64_t slices) {
  return vcmd::huc_imem_state::kDwords + 2 + vcmd::huc_pipe_mode_select::kDwords + vcmd::huc_ind_obj_base_addr_state::kDwords +
         vcmd::huc_virtual_addr_state::kDwords + vcmd::huc_dmem_state::kDwords +
         slices * (vcmd::huc_stream_object::kDwords + vcmd::huc_start::kDwords) + vcmd::vd_pipeline_flush::kDwords;
}

XeHpgStatus XeHpgVideoFrame::huc_s2l(const HucS2lJob& job) {
  if (state_ != State::Begun || !setup_.huc_s2l) [[unlikely]] return XeHpgStatus::NotReady;
  // Arguments.
  if (job.bitstream == 0 || job.bitstream_end <= job.bitstream || job.bitstream_end > kAddressLimit) [[unlikely]]
    return XeHpgStatus::BadArgument;
  if (job.regions.size() > kHucRegions || job.slices.empty()) [[unlikely]] return XeHpgStatus::BadArgument;
  if (job.dmem == 0 || (job.dmem & 63) != 0 || job.dmem >= kAddressLimit) [[unlikely]] return XeHpgStatus::BadArgument;
  if (job.dmem_bytes == 0 || (job.dmem_bytes & 63) != 0 || job.dmem_bytes > kHucDmemMaxBytes) [[unlikely]] return XeHpgStatus::BadArgument;
  if (job.dmem_mocs > 127 || job.bitstream_mocs > 127) [[unlikely]] return XeHpgStatus::BadArgument;
  for (const HucRegion& r : job.regions)
    if (r.address >= kAddressLimit || r.mocs > 127) [[unlikely]] return XeHpgStatus::BadArgument;
  const uint64_t span = job.bitstream_end - job.bitstream;
  for (const HucS2lSlice& s : job.slices) {
    if (s.bytes == 0 || s.offset >= kHucStreamAddressLimit || s.offset > span || s.bytes > span - s.offset) [[unlikely]]
      return XeHpgStatus::BadArgument;
  }
  if (!w_.room(huc_s2l_dwords(job.slices.size()))) [[unlikely]] return XeHpgStatus::NoSpace;

  namespace mat = st::memoryaddressattributes;
  // 1. HUC_IMEM_STATE: the kernel of the loaded firmware.
  XeHpgPacket<vcmd::huc_imem_state::kDwords> imem(vcmd::huc_imem_state::kHeader);
  imem.set(vcmd::huc_imem_state::kHucFirmwareDescriptor, job.firmware_descriptor);
  // 2. MFX_WAIT, HUC_PIPE_MODE_SELECT, MFX_WAIT.
  XeHpgPacket<vcmd::huc_pipe_mode_select::kDwords> mode(vcmd::huc_pipe_mode_select::kHeader);
  mode.flag(vcmd::huc_pipe_mode_select::kIndirectStreamOutEnable, false);
  mode.set(vcmd::huc_pipe_mode_select::kMediaSoftResetCounter, job.media_soft_reset_counter);
  // 3. HUC_IND_OBJ_BASE_ADDR_STATE: the bitstream in, no stream-out.
  XeHpgPacket<vcmd::huc_ind_obj_base_addr_state::kDwords> ind(vcmd::huc_ind_obj_base_addr_state::kHeader);
  ind.set(vcmd::huc_ind_obj_base_addr_state::kHucIndirectStreamInObjectAddress, job.bitstream);
  ind.set_at(vcmd::huc_ind_obj_base_addr_state::kHucIndirectStreamInObjectAddressAttributesDword, mat::kMocs, job.bitstream_mocs);
  ind.set(vcmd::huc_ind_obj_base_addr_state::kHucIndirectStreamInObjectAccessUpperBound, job.bitstream_end);
  // 4. HUC_VIRTUAL_ADDR_STATE: up to 16 regions.
  XeHpgPacket<vcmd::huc_virtual_addr_state::kDwords> regions(vcmd::huc_virtual_addr_state::kHeader);
  for (uint32_t i = 0; i < job.regions.size(); ++i) {
    namespace el = vcmd::huc_virtual_addr_state::element;
    const uint16_t at = static_cast<uint16_t>(el::kStartBit / 32 + i * (el::kElementBits / 32) + el::kHucVirtualAddressRegionDword);
    regions.set_at(at, st::huc_virtual_addr_region::kAddress, job.regions[i].address);
    regions.set_at(static_cast<uint16_t>(at + st::huc_virtual_addr_region::kAddressAttributesDword), mat::kMocs, job.regions[i].mocs);
  }
  // 5. HUC_DMEM_STATE: the parameter block to HuC data memory 0x2000.
  XeHpgPacket<vcmd::huc_dmem_state::kDwords> dmem(vcmd::huc_dmem_state::kHeader);
  dmem.set(vcmd::huc_dmem_state::kHucDataSourceAddress, job.dmem);
  dmem.set_at(vcmd::huc_dmem_state::kHucDataSourceAddressAttributesDword, mat::kMocs, job.dmem_mocs);
  dmem.set(vcmd::huc_dmem_state::kHucDataDestinationAddress, kHucDmemOffset);
  dmem.set(vcmd::huc_dmem_state::kHucDataLength, job.dmem_bytes >> 6);
  if (!imem.ok() || !mode.ok() || !ind.ok() || !regions.ok() || !dmem.ok()) [[unlikely]] return XeHpgStatus::BadArgument;

  const uint32_t wait[1] = {kMfxWaitIdle};
  bool ok = imem.emit(w_) && w_.emit(ArrayView<const uint32_t>(wait, 1)) && mode.emit(w_) && w_.emit(ArrayView<const uint32_t>(wait, 1)) &&
            ind.emit(w_) && regions.emit(w_) && dmem.emit(w_);
  // 6. Per slice: HUC_STREAM_OBJECT (the slice data, start-code search for 00 00 01 with emulation-prevention removal), HUC_START.
  for (uint32_t i = 0; ok && i < job.slices.size(); ++i) {
    namespace so = vcmd::huc_stream_object;
    XeHpgPacket<so::kDwords> stream(so::kHeader);
    stream.set(so::kIndirectStreamInDataLength, job.slices[i].bytes);
    stream.set(so::kIndirectStreamInAddress, job.slices[i].offset);
    stream.flag(so::kHucProcessing, true);
    stream.set(so::kIndirectStreamOutAddress, 0);
    stream.set(so::kStartCodeByte0, 0);
    stream.set(so::kStartCodeByte1, 0);
    stream.set(so::kStartCodeByte2, 1);
    stream.flag(so::kStartCodeSearchEngine, true);
    stream.flag(so::kEmulationPreventionByteRemoval, true);
    stream.flag(so::kStreamOut, false);
    stream.set(so::kDrmLengthMode, 0);
    stream.flag(so::kHucBitstreamEnable, true);
    XeHpgPacket<vcmd::huc_start::kDwords> start(vcmd::huc_start::kHeader);
    start.flag(vcmd::huc_start::kLastStreamObject, i + 1 == job.slices.size());
    ok = stream.emit(w_) && start.emit(w_);
  }
  // 7. VD_PIPELINE_FLUSH: the HuC runs on the HEVC pipe (HEVC done, HEVC flush, the parser done).
  const uint32_t flush[2] = {vcmd::vd_pipeline_flush::kHeader, kVdFlushHevcDone | kVdFlushHevc | kVdFlushParserDone};
  ok = ok && w_.emit(ArrayView<const uint32_t>(flush, 2));
  if (!ok) [[unlikely]] return XeHpgStatus::NoSpace;   // not reached: the room was checked
  state_ = State::HucDone;
  return XeHpgStatus::Ok;
}

XeHpgStatus XeHpgVideoFrame::vd_control(uint32_t dword1, uint32_t dword2) {
  // VD_CONTROL_STATE (HCP) or AVP_VD_CONTROL_STATE (AV1): the same body (VD_CONTROL_STATE_BODY at dword 1).
  const uint32_t header = plan_.pipe == VideoPipe::Avp ? vcmd::avp_vd_control_state::kHeader : vcmd::vd_control_state::kHeader;
  // Wa_16021867713 (Meteor Lake / Arrow Lake media 13.00, as Mesa applies it): every VD_CONTROL_STATE sets VDBOX Pipeline
  // Architecture Clockgate Disable (body dword 0 bit 1) besides the kernel's VDBOX clock-gating register.
  const UserWorkaround* wa = find_user_workaround(16021867713ull);
  if (wa != nullptr && user_workaround_applies(*wa, identity_))
    dword1 |= 1u << st::vd_control_state_body::kVdboxPipelineArchitectureClockgateDisable.lo;
  const uint32_t words[3] = {header, dword1, dword2};
  return put(w_, ArrayView<const uint32_t>(words, 3));
}

XeHpgStatus XeHpgVideoFrame::pipe_mode_select(ArrayView<const uint32_t> command, bool reinitialize) {
  const bool first = state_ == State::Begun || state_ == State::HucDone;
  if (!first && state_ != State::Picture) [[unlikely]] return XeHpgStatus::NotReady;
  if (setup_.huc_s2l && state_ == State::Begun) [[unlikely]] return XeHpgStatus::NotReady;   // the S2L run comes first
  if (command.size() != plan_.pipe_mode_dwords || (command[0] & kHeaderIdentityMask) != (plan_.pipe_mode_header & kHeaderIdentityMask))
      [[unlikely]]
    return XeHpgStatus::BadArgument;
  const bool init = (first || reinitialize) && plan_.vd_control;
  const uint64_t dwords = (init ? 3u : 0u) + 2u + command.size();
  if (!w_.room(dwords)) [[unlikely]] return XeHpgStatus::NoSpace;
  // VD_CONTROL_STATE_BODY dword 1 bit 0: pipeline initialization.
  if (init && vd_control(1u, 0u) != XeHpgStatus::Ok) [[unlikely]] return XeHpgStatus::NoSpace;
  const uint32_t wait[1] = {kMfxWaitIdle};
  if (!w_.emit(ArrayView<const uint32_t>(wait, 1)) || !w_.emit(command) || !w_.emit(ArrayView<const uint32_t>(wait, 1))) [[unlikely]]
    return XeHpgStatus::NoSpace;
  state_ = State::Picture;
  return XeHpgStatus::Ok;
}

XeHpgStatus XeHpgVideoFrame::scalable_pipe(bool lock) {
  if (!plan_.vd_control) [[unlikely]] return XeHpgStatus::Unsupported;
  if (state_ != State::Picture) [[unlikely]] return XeHpgStatus::NotReady;
  return vd_control(0u, lock ? 1u : 2u);   // body dword 2: bit 0 pipe lock, bit 1 pipe unlock
}

XeHpgStatus XeHpgVideoFrame::command(ArrayView<const uint32_t> dwords) {
  if (state_ != State::Picture) [[unlikely]] return XeHpgStatus::NotReady;
  if (dwords.empty()) [[unlikely]] return XeHpgStatus::BadArgument;
  return put(w_, dwords);
}

XeHpgStatus XeHpgVideoFrame::end() {
  if (state_ != State::Picture) [[unlikely]] return XeHpgStatus::NotReady;
  if (!w_.room(video_end_dwords(setup_))) [[unlikely]] return XeHpgStatus::NoSpace;
  const IntelMemCommands commands(identity_.mem());
  XeHpgStatus status = XeHpgStatus::Ok;
  // Step 6: memory implicit flush (body dword 2 bit 2), VD_PIPELINE_FLUSH, MI_FLUSH_DW with the fence.
  if (plan_.vd_control) status = vd_control(0u, 4u);
  if (status == XeHpgStatus::Ok && plan_.pipeline_flush != 0) {
    const uint32_t flush[2] = {vcmd::vd_pipeline_flush::kHeader, plan_.pipeline_flush};
    status = put(w_, ArrayView<const uint32_t>(flush, 2));
  }
  if (status == XeHpgStatus::Ok) {
    const bool fence = setup_.fence_address != 0;
    status = from_mem_status(commands.flush_dw(w_, 0, fence ? intel_mem::PostSync::Dword : intel_mem::PostSync::None,
                                               setup_.fence_address, setup_.fence_value, setup_.status_ggtt));
  }
  // Step 7: the status registers (the codec's, then HUC_STATUS and HUC_STATUS2 of VCS0 after an S2L run), MI_FLUSH_DW, the end tag.
  uint32_t registers[kVideoStatusMaxRegisters] = {};
  uint32_t count = 0;
  for (uint32_t i = 0; i < plan_.status_count; ++i) registers[count++] = plan_.status[i];
  if (setup_.huc_s2l) {
    registers[count++] = vt::kHucStatus;
    registers[count++] = vt::kHucStatus2;
  }
  for (uint32_t i = 0; status == XeHpgStatus::Ok && i < count; ++i) {
    uint32_t offset = 0;
    const bool huc = setup_.huc_s2l && i >= plan_.status_count;
    if (!vdbox_register(huc ? 0u : setup_.instance, registers[i], &offset)) [[unlikely]] return XeHpgStatus::BadArgument;
    intel_mem::RegisterCommandFlags flags;
    flags.ggtt = setup_.status_ggtt;
    status = from_mem_status(commands.store_register_mem(w_, offset, setup_.status_slot + (kVideoStatusRegisterDword + i) * 4, flags));
  }
  if (status == XeHpgStatus::Ok) status = from_mem_status(commands.flush_dw(w_, 0));
  if (status == XeHpgStatus::Ok)
    status = from_mem_status(commands.store_dword(w_, setup_.status_slot + kVideoStatusEndDword * 4, setup_.submission + 1, setup_.status_ggtt));
  // Step 8.
  if (status == XeHpgStatus::Ok) status = from_mem_status(commands.batch_buffer_end(w_));
  if (status != XeHpgStatus::Ok) [[unlikely]] return status;
  state_ = State::Ended;
  return XeHpgStatus::Ok;
}

XeHpgStatus read_video_status(const VideoFrameSetup& setup, ConstByteView slot, VideoDecodeStatus* out) {
  if (slot.size() != kVideoStatusSlotBytes) [[unlikely]] return XeHpgStatus::BadArgument;
  auto dword = [&](uint32_t index) {
    const ConstByteView b = slot.subview(index * 4, 4);
    return static_cast<uint32_t>(b[0]) | (static_cast<uint32_t>(b[1]) << 8) | (static_cast<uint32_t>(b[2]) << 16) |
           (static_cast<uint32_t>(b[3]) << 24);
  };
  const uint32_t tag = setup.submission + 1;
  // A frame that has not finished (or a slot of another submission): the tags are written first and last.
  if (dword(kVideoStatusStartDword) != tag || dword(kVideoStatusEndDword) != tag) return XeHpgStatus::NotReady;
  const VideoFramePlan plan = video_frame_plan(setup.codec);
  const uint32_t count = plan.status_count + (setup.huc_s2l ? 2u : 0u);
  if (count > kVideoStatusMaxRegisters) [[unlikely]] return XeHpgStatus::BadArgument;
  VideoDecodeStatus result;
  for (uint32_t i = 0; i < count; ++i) result.raw[i] = dword(kVideoStatusRegisterDword + i);
  if (result.raw[0] == 0xffffffffu) [[unlikely]] return XeHpgStatus::Dead;
  switch (plan.pipe) {
    case VideoPipe::Mfx:
      result.error = (result.raw[0] & kMfxErrorMask) != 0;
      result.crc_known = true;
      result.crc = result.raw[1];
      // MFX_MB_COUNT 15:0 on the AVC, MPEG-2 and JPEG paths; the sources disagree for VP8 (section 1), so it is not read there.
      result.error_blocks_known = setup.codec != VideoCodec::Vp8;
      result.error_blocks = result.error_blocks_known ? (result.raw[2] & 0xffffu) : 0u;
      break;
    case VideoPipe::Hcp:
      result.error_blocks_known = true;
      result.error_blocks = (result.raw[0] & 0xfffc0000u) >> 18;
      result.error = result.error_blocks != 0;
      if (setup.codec == VideoCodec::Hevc) {
        result.error = result.error || (result.raw[1] & kHcpCabacErrorMask) != 0;
        result.crc = result.raw[2];
      } else {
        result.crc = result.raw[1];
      }
      result.crc_known = true;
      break;
    case VideoPipe::Avp:
      result.error = result.raw[0] != 0;
      break;
  }
  if (setup.huc_s2l) {
    result.huc_ran = true;
    result.huc_s2l_failed = (result.raw[plan.status_count] & kHucS2lFailed) != 0;
    result.huc_loaded = (result.raw[plan.status_count + 1] & kHucFirmwareLoaded) != 0;
    result.error = result.error || result.huc_s2l_failed || !result.huc_loaded;
  }
  *out = result;
  return XeHpgStatus::Ok;
}

// --- Internal buffers.

XeHpgStatus avc_buffer_size(AvcBuffer buffer, uint32_t width, uint32_t height, uint64_t* bytes) {
  if (!picture_ok(width, height)) [[unlikely]] return XeHpgStatus::BadArgument;
  const uint64_t wmb = ceil_div(width, 16), hmb = ceil_div(height, 16);
  switch (buffer) {
    case AvcBuffer::DeblockingFilterRowStore: *bytes = wmb * 4 * 64; return XeHpgStatus::Ok;
    case AvcBuffer::BsdMpcRowStore: *bytes = wmb * 2 * 64; return XeHpgStatus::Ok;
    case AvcBuffer::IntraRowStore: *bytes = wmb * 64; return XeHpgStatus::Ok;
    case AvcBuffer::MprRowStore: *bytes = wmb * 2 * 64; return XeHpgStatus::Ok;
    case AvcBuffer::DirectMvPerPicture: *bytes = 64 * wmb * even(hmb); return XeHpgStatus::Ok;
  }
  return XeHpgStatus::BadArgument;
}

XeHpgStatus hevc_buffer_size(HevcBuffer buffer, const HevcBufferParams& p, uint64_t* bytes) {
  if (!picture_ok(p.width, p.height)) [[unlikely]] return XeHpgStatus::BadArgument;
  if (p.log2_ctb < 4 || p.log2_ctb > 6 || p.bit_depth < 8 || p.bit_depth > 12) [[unlikely]] return XeHpgStatus::BadArgument;
  if (static_cast<uint8_t>(p.chroma) > static_cast<uint8_t>(ChromaFormat::Yuv444)) [[unlikely]] return XeHpgStatus::BadArgument;
  const uint64_t wc = ceil_div(p.width, 16), hc = ceil_div(p.height, 16);   // 16-pixel units for every CTB size (4.1)
  const uint64_t units = 1ull << (p.log2_ctb - 2);
  const uint64_t bdf = p.bit_depth > 8 ? 2 : 1;
  const uint32_t b = p.log2_ctb - 4;
  const bool mono = p.chroma == ChromaFormat::Yuv400;
  const bool c444 = p.chroma == ChromaFormat::Yuv444;
  // The per-CTB deblocking value: ceil(2 * units * f * 128 * bdf / 512), f = 1.5 for 4:4:4 (doubled to stay in integers).
  const uint64_t deblock = ceil_div(2 * units * 128 * bdf * (c444 ? 3 : 2), 2 * 512);
  // c tables: intra a = bit depth above 8; SAO a = 12-bit and above (4.1).
  const uint32_t a_intra = p.bit_depth > 8 ? 1 : 0, a_sao = p.bit_depth >= 12 ? 1 : 0;
  auto c_row = [&](uint32_t row) -> uint64_t { return vt::kHevcCacheLines[row][row >= 4 ? a_sao : a_intra][b]; };
  switch (buffer) {
    case HevcBuffer::DeblockingLine: *bytes = deblock * 64 * wc; return XeHpgStatus::Ok;
    case HevcBuffer::DeblockingTileLine: *bytes = 2 * deblock * 64 * wc; return XeHpgStatus::Ok;
    case HevcBuffer::DeblockingTileColumn: {
      // 2 * ceil((2 * units * f * 128 * bdf + 3 * 128 * bdf) / 512), f = 1 for 4:2:0, else 1.5 (doubled).
      const uint64_t f2 = p.chroma == ChromaFormat::Yuv420 ? 2 : 3;
      *bytes = 2 * ceil_div(2 * units * f2 * 128 * bdf + 2 * 3 * 128 * bdf, 2 * 512) * 64 * hc;
      return XeHpgStatus::Ok;
    }
    case HevcBuffer::MvUpRightColumn: *bytes = 64 * hc; return XeHpgStatus::Ok;
    case HevcBuffer::MetadataLine: *bytes = (p.log2_ctb == 6 ? 2 : 1) * 64 * wc; return XeHpgStatus::Ok;
    case HevcBuffer::MetadataTileLine: *bytes = (p.log2_ctb == 6 ? 4 : 2) * 64 * wc; return XeHpgStatus::Ok;
    case HevcBuffer::MetadataTileColumn: *bytes = (p.log2_ctb == 6 ? 4 : 2) * 64 * hc; return XeHpgStatus::Ok;
    case HevcBuffer::IntraUpRightColumn:
      if (mono) [[unlikely]] return XeHpgStatus::BadArgument;
      *bytes = c_row(c444 ? 1 : 0) * 64 * hc;
      return XeHpgStatus::Ok;
    case HevcBuffer::IntraLeftReconColumn:
      if (mono) [[unlikely]] return XeHpgStatus::BadArgument;
      *bytes = c_row(p.chroma == ChromaFormat::Yuv420 ? 2 : 3) * 64 * hc;
      return XeHpgStatus::Ok;
    case HevcBuffer::SaoLine:
      if (mono) [[unlikely]] return XeHpgStatus::BadArgument;
      *bytes = c_row(c444 ? 5 : 4) * 64 * wc;
      return XeHpgStatus::Ok;
    case HevcBuffer::SaoTileLine:
      if (mono) [[unlikely]] return XeHpgStatus::BadArgument;
      *bytes = c_row(c444 ? 7 : 6) * 64 * wc;
      return XeHpgStatus::Ok;
    case HevcBuffer::SaoTileColumn:
      if (mono) [[unlikely]] return XeHpgStatus::BadArgument;
      *bytes = uint64_t{vt::kHevcSaoTileColumn[p.chroma == ChromaFormat::Yuv420 ? 0 : 1][b]} * 64 * hc;
      return XeHpgStatus::Ok;
    case HevcBuffer::SaoRowStore: *bytes = align_up(wc + 3 * ceil_div(p.width, 128), 4) * 16; return XeHpgStatus::Ok;
    case HevcBuffer::MvTemporal: {
      const uint64_t x = even(ceil_div(p.width, 64) * ceil_div(p.height, 16));
      const uint64_t y = even(ceil_div(p.width, 32) * ceil_div(p.height, 32));
      *bytes = 64 * (x > y ? x : y);
      return XeHpgStatus::Ok;
    }
    case HevcBuffer::CabacStreamOut: {
      if (p.max_frame_bytes == 0 || p.max_frame_bytes > (1ull << 40)) [[unlikely]] return XeHpgStatus::BadArgument;
      const uint64_t per = (p.bit_depth == 8 && p.chroma == ChromaFormat::Yuv420) ? 256 : 384;
      *bytes = align_up(wc * hc * per + wc * hc + 3 * p.max_frame_bytes, 64);
      return XeHpgStatus::Ok;
    }
  }
  return XeHpgStatus::BadArgument;
}

XeHpgStatus vp9_buffer_size(Vp9Buffer buffer, const Vp9BufferParams& p, uint64_t* bytes) {
  if (!picture_ok(p.width, p.height)) [[unlikely]] return XeHpgStatus::BadArgument;
  if (p.bit_depth != 8 && p.bit_depth != 10 && p.bit_depth != 12) [[unlikely]] return XeHpgStatus::BadArgument;
  if (p.chroma != ChromaFormat::Yuv420 && p.chroma != ChromaFormat::Yuv444) [[unlikely]] return XeHpgStatus::BadArgument;
  const uint32_t row = (p.chroma == ChromaFormat::Yuv444 ? 2u : 0u) + (p.bit_depth > 8 ? 1u : 0u);
  const uint64_t ws = ceil_div(p.width, 64), hs = ceil_div(p.height, 64);
  const uint64_t deblock_row = vt::kVp9Multipliers[row][0], deblock_col = vt::kVp9Multipliers[row][1], intra = vt::kVp9Multipliers[row][2];
  switch (buffer) {
    case Vp9Buffer::DeblockingLine:
    case Vp9Buffer::DeblockingTileLine: *bytes = ws * deblock_row * 64; return XeHpgStatus::Ok;
    case Vp9Buffer::DeblockingTileColumn: *bytes = hs * deblock_col * 64; return XeHpgStatus::Ok;
    case Vp9Buffer::MetadataLine:
    case Vp9Buffer::MetadataTileLine: *bytes = ws * 5 * 64; return XeHpgStatus::Ok;
    case Vp9Buffer::MetadataTileColumn: *bytes = hs * 5 * 64; return XeHpgStatus::Ok;
    case Vp9Buffer::MvTemporal: *bytes = ws * hs * 9 * 64; return XeHpgStatus::Ok;
    case Vp9Buffer::SegmentId: *bytes = ws * hs * 64; return XeHpgStatus::Ok;
    case Vp9Buffer::HvdLine:
    case Vp9Buffer::HvdTile: *bytes = ws * 64; return XeHpgStatus::Ok;
    case Vp9Buffer::IntraUpRightColumn:
    case Vp9Buffer::IntraLeftReconColumn: *bytes = intra * hs * 64; return XeHpgStatus::Ok;
    case Vp9Buffer::CabacStreamOut: {
      if (p.max_frame_bytes == 0 || p.max_frame_bytes > (1ull << 40)) [[unlikely]] return XeHpgStatus::BadArgument;
      const uint64_t n = (ws * 8) * (hs * 8);
      const uint64_t per = (p.bit_depth == 8 && p.chroma == ChromaFormat::Yuv420) ? 256 : 384;
      *bytes = align_up(n * per + n + 3 * p.max_frame_bytes, 64);
      return XeHpgStatus::Ok;
    }
  }
  return XeHpgStatus::BadArgument;
}

XeHpgStatus av1_buffer_size(uint32_t buffer, const Av1BufferParams& p, uint64_t* bytes) {
  if (buffer >= vt::kAvpBufferCount || !picture_ok(p.width, p.height)) [[unlikely]] return XeHpgStatus::BadArgument;
  if (p.bit_depth != 8 && p.bit_depth != 10) [[unlikely]] return XeHpgStatus::BadArgument;
  const uint64_t sb = p.sb128 ? 128 : 64;
  const uint64_t f = ceil_div(p.width, sb), h = ceil_div(p.height, sb);
  if (p.tile_width_sb == 0 || p.tile_width_sb > f || p.tile_columns == 0 || p.tile_columns > f || p.tiles < p.tile_columns ||
      p.tiles > p.tile_columns * h) [[unlikely]]
    return XeHpgStatus::BadArgument;
  const vt::AvpBufferRow& row = vt::kAvpBuffers[buffer];
  const uint32_t column = (p.bit_depth > 8 ? 2u : 0u) + (p.sb128 ? 1u : 0u);
  const uint64_t w = row.w[column], e = row.e[column], t = p.tile_width_sb;
  uint64_t lines = 0;
  switch (row.size_class) {
    case vt::AvpSizeClass::SegmentId: lines = (p.sb128 ? 8 : 2) * f * h; break;
    case vt::AvpSizeClass::MvTemporal: lines = (p.sb128 ? 16 : 4) * f * h; break;
    case vt::AvpSizeClass::RowStore: lines = t * w; break;
    case vt::AvpSizeClass::RowStoreExtra: lines = t * w + e; break;
    case vt::AvpSizeClass::TileLine: lines = f * w; break;
    case vt::AvpSizeClass::TileLineExtra: lines = f * w + e; break;
    case vt::AvpSizeClass::TileColumn: lines = h * w; break;
    case vt::AvpSizeClass::TileColumnExtra: lines = h * w + e; break;
    case vt::AvpSizeClass::PerTile: lines = uint64_t{p.tiles} * w; break;
    case vt::AvpSizeClass::PerTileColumn: lines = p.tile_columns; break;
    case vt::AvpSizeClass::PerTileColumn7: lines = uint64_t{p.tile_columns} * 7; break;
    case vt::AvpSizeClass::PerTileColumn5: lines = uint64_t{p.tile_columns} * 5; break;
    case vt::AvpSizeClass::Fixed1: lines = 1; break;
    case vt::AvpSizeClass::FixedExtra: lines = w + e; break;
  }
  *bytes = lines * 64;
  return XeHpgStatus::Ok;
}

}  // namespace hardware::intel_xehpg
