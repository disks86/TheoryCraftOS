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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspFsp.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspBytes.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspLayouts.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspRegisters.hpp"

namespace hardware::nv_gsp {
namespace {

using S = NvGspFspStatus;

NvGspFspResult fail(NvGspFspStatus status, uint32_t code = 0) {
  NvGspFspResult result;
  result.status = status;
  result.code = code;
  return result;
}

constexpr uint32_t kEmemc = reg::kFspFalcon + reg::kFalconEmemc;
constexpr uint32_t kEmemd = reg::kFspFalcon + reg::kFalconEmemd;

bool locked(uint32_t value) { return value == 0 || (value & reg::kHwcfg2LockedMask) == reg::kHwcfg2LockedValue; }

}  // namespace

const char* nv_gsp_fsp_status_name(NvGspFspStatus status) {
  switch (status) {
    case S::Ok: return "ok";
    case S::SecureBootTimeout: return "FSP secure boot did not complete";
    case S::QueueBusy: return "FSP command queue busy";
    case S::NoReply: return "no FSP reply";
    case S::BadMessage: return "bad message";
    case S::BadReply: return "malformed FSP reply";
    case S::FspError: return "FSP error";
    case S::LockdownTimeout: return "GSP lockdown not released";
    case S::FmcError: return "FMC error";
    case S::DeviceDead: return "device reads all-ones";
    case S::BadArgument: return "bad argument";
    case S::OutOfMemory: return "out of memory";
    case S::NotFspChip: return "not an FSP chip";
  }
  return "unknown";
}

NvGspFspResult nv_gsp_check_fsp_response(ConstByteView message, uint8_t nvdm_type, ConstByteView* extra) {
  if (message.size() < kFspHeaderBytes + kFspResponseBytes) [[unlikely]] return fail(S::BadReply);
  const uint32_t mctp = get32(message, 0);
  const uint32_t nvdm = get32(message, 4);
  const bool framing_ok = (mctp & (kMctpSom | kMctpEom)) == (kMctpSom | kMctpEom) && (nvdm & 0x7f) == kMctpTypeVendorPci &&
                          ((nvdm >> 8) & 0xffff) == kNvdmVendorNvidia && (nvdm >> 24) == kNvdmTypeResponse;
  if (!framing_ok) [[unlikely]] return fail(S::BadReply);
  // {taskId, commandNvdmType, errorCode}
  if (get32(message, 12) != nvdm_type) [[unlikely]] return fail(S::BadReply, get32(message, 12));
  const uint32_t error = get32(message, 16);
  if (error != 0) [[unlikely]] return fail(S::FspError, error);
  if (extra) *extra = message.subview(kFspHeaderBytes + kFspResponseBytes);
  return NvGspFspResult{};
}

bool nv_gsp_fill_cot_payload(const NvGspCotParams& p, ByteView out) {
  if (out.size() < kCotPayloadBytes || p.hash.size() != kCotHashBytes || p.public_key.size() > kCotKeyBytes || p.signature.size() > kCotSignatureBytes) [[unlikely]] {
    return false;
  }
  const ByteView d = out.first(kCotPayloadBytes);
  d.fill(0);
  put16(d, 0x000, p.version);
  put16(d, 0x002, kCotPayloadBytes);
  put64(d, 0x004, p.fmc_address);
  put64(d, 0x00c, 0);                      // frtsSysmemOffset
  put32(d, 0x014, 0);                      // frtsSysmemSize
  put64(d, 0x018, p.frts_vidmem_offset);
  put32(d, 0x020, p.frts_vidmem_size);
  (void)d.subview(0x024, kCotHashBytes).copy_from(p.hash);
  (void)d.subview(0x054, kCotKeyBytes).copy_from(p.public_key);         // zero-padded
  (void)d.subview(0x1d4, kCotSignatureBytes).copy_from(p.signature);    // zero-padded
  put64(d, 0x354, p.boot_params_address);
  return true;
}

void nv_gsp_fill_fmc_boot_params(const NvGspFmcBootParams& p, ByteView out) {
  namespace boot = r570::GSP_FMC_BOOT_PARAMS;
  namespace rm_boot = r570::GSP_ACR_BOOT_GSP_RM_PARAMS;
  const ByteView d = out.first(boot::kBytes);
  d.fill(0);
  put32(d, boot::kInitParams + r570::GSP_FMC_INIT_PARAMS::kRegkeys, p.regkeys);
  put32(d, boot::kBootGspRmParams + rm_boot::kTarget, p.rm_desc_target);
  put32(d, boot::kBootGspRmParams + rm_boot::kGspRmDescSize, p.rm_desc_size);
  put64(d, boot::kBootGspRmParams + rm_boot::kGspRmDescOffset, p.rm_desc_address);
  put64(d, boot::kBootGspRmParams + rm_boot::kWprCarveoutOffset, 0);
  put32(d, boot::kBootGspRmParams + rm_boot::kWprCarveoutSize, 0);
  put8(d, boot::kBootGspRmParams + rm_boot::kBIsGspRmBoot, 1);
  put32(d, boot::kGspRmParams + r570::GSP_RM_PARAMS::kTarget, p.boot_args_target);
  put64(d, boot::kGspRmParams + r570::GSP_RM_PARAMS::kBootArgsOffset, p.boot_args_address);
  // gspSpdmParams: 0 without confidential computing (8.7.2).
}

// --- the transport

NvGspFspResult NvGspFsp::wait_secure_boot() {
  if (chip_.booter()) [[unlikely]] return fail(S::NotFspChip);
  const uint32_t scratch = chip_.family == NvGspFamily::Gb20x ? reg::kThermI2csScratchGb202 : reg::kThermI2csScratchGh100;
  uint32_t last = 0;
  if (!bar0_.poll32(scratch, 0xffffffffu, reg::kFspSecureBootComplete, time_, kSecureBootTimeoutUs, kPollUs, &last)) [[unlikely]] {
    return fail(last == 0xffffffffu ? S::DeviceDead : S::SecureBootTimeout, last);
  }
  return NvGspFspResult{};
}

NvGspFspResult NvGspFsp::send(ConstByteView message) {
  if (message.empty() || (message.size() & 3) != 0 || message.size() > kFspChannelBytes) [[unlikely]] return fail(S::BadMessage);
  // 1. FSP has consumed the previous message.
  const bool idle = driver::IRegisterSpace::poll(time_, kQueueIdleTimeoutUs, kPollUs, [&] {
    return bar0_.read32(reg::kFspQueueHead0) == bar0_.read32(reg::kFspQueueTail0);
  });
  if (!idle) [[unlikely]] return fail(bar0_.read32(reg::kFspQueueHead0) == 0xffffffffu ? S::DeviceDead : S::QueueBusy);
  // 2. EMEM offset 0 of block 0 with auto-increment on write, one word at a time.
  bar0_.write32(kEmemc, reg::kEmemcAutoIncrementWrite);
  for (uint64_t offset = 0; offset < message.size(); offset += 4) bar0_.write32(kEmemd, get32(message, offset));
  // 3. The tail points at the last word; writing the head hands the message over.
  bar0_.write32(reg::kFspQueueTail0, static_cast<uint32_t>(message.size() - 4));
  bar0_.write32(reg::kFspQueueHead0, 0);
  return NvGspFspResult{};
}

NvGspFspResult NvGspFsp::receive(ByteView buffer, uint32_t* size) {
  *size = 0;
  uint32_t head = 0, tail = 0;
  const bool posted = driver::IRegisterSpace::poll(time_, kReplyTimeoutUs, kPollUs, [&] {
    head = bar0_.read32(reg::kFspMsgqHead0);
    tail = bar0_.read32(reg::kFspMsgqTail0);
    return head != tail;
  });
  if (!posted) [[unlikely]] return fail(S::NoReply);
  if (head == 0xffffffffu || tail == 0xffffffffu) [[unlikely]] return fail(S::DeviceDead);
  // Size = tail - head + 4: a multiple of 4, at most the channel and the caller's buffer.
  const uint64_t bytes = tail >= head ? uint64_t{tail} - head + 4 : 0;
  if (bytes == 0 || (bytes & 3) != 0 || bytes > kFspChannelBytes || bytes > buffer.size()) [[unlikely]] {
    // Dropped: the channel is cleared so that the next exchange starts from a clean state.
    bar0_.write32(reg::kFspMsgqTail0, 0);
    bar0_.write32(reg::kFspMsgqHead0, 0);
    return fail(S::BadReply, static_cast<uint32_t>(tail - head));
  }
  bar0_.write32(kEmemc, reg::kEmemcAutoIncrementRead);
  for (uint64_t offset = 0; offset < bytes; offset += 4) put32(buffer, offset, bar0_.read32(kEmemd));
  bar0_.write32(reg::kFspMsgqTail0, 0);
  bar0_.write32(reg::kFspMsgqHead0, 0);
  *size = static_cast<uint32_t>(bytes);
  return NvGspFspResult{};
}

NvGspFspResult NvGspFsp::command(uint8_t nvdm_type, ConstByteView payload, ByteView extra, uint32_t* extra_size) {
  if (extra_size) *extra_size = 0;
  if (payload.size() > kFspChannelBytes - kFspHeaderBytes) [[unlikely]] return fail(S::BadMessage);
  uint8_t message[kFspChannelBytes];
  const ByteView out(message, sizeof(message));
  put32(out, 0, nv_gsp_mctp_header());
  put32(out, 4, nv_gsp_nvdm_header(nvdm_type));
  (void)out.subview(kFspHeaderBytes, payload.size()).copy_from(payload);
  NvGspFspResult result = send(ConstByteView(message, kFspHeaderBytes + payload.size()));
  if (!result.ok()) [[unlikely]] return result;
  // The reply reuses the buffer: the channel carries one message at a time.
  uint32_t size = 0;
  result = receive(out, &size);
  if (!result.ok()) [[unlikely]] return result;
  ConstByteView rest;
  result = nv_gsp_check_fsp_response(ConstByteView(message, size), nvdm_type, &rest);
  if (!result.ok()) [[unlikely]] return result;
  const uint64_t copied = rest.size() < extra.size() ? rest.size() : extra.size();
  (void)extra.copy_from(rest.first(copied));
  if (extra_size) *extra_size = static_cast<uint32_t>(rest.size());
  return result;
}

NvGspFspResult NvGspFsp::read_prc_knob(uint8_t object_id, uint8_t flags, uint16_t* value) {
  const uint8_t payload[4] = {kPrcReadSubMessage, flags, object_id, 0};
  uint8_t extra[4] = {};
  uint32_t extra_size = 0;
  const NvGspFspResult result = command(kNvdmTypePrc, ConstByteView(payload, sizeof(payload)), ByteView(extra, sizeof(extra)), &extra_size);
  if (!result.ok()) [[unlikely]] return result;
  // {value low, value high, 2 reserved} after the response header.
  if (extra_size < 4) [[unlikely]] return fail(S::BadReply, extra_size);
  *value = static_cast<uint16_t>(extra[0] | extra[1] << 8);
  return result;
}

NvGspFspResult NvGspFsp::send_cot(const NvGspCotParams& params) {
  uint8_t payload[kCotPayloadBytes];
  if (!nv_gsp_fill_cot_payload(params, ByteView(payload, sizeof(payload)))) [[unlikely]] return fail(S::BadArgument);
  return command(kNvdmTypeCot, ConstByteView(payload, sizeof(payload)), ByteView(), nullptr);
}

// --- 7.3 step 6

NvGspFspResult nv_gsp_wait_lockdown_release(NvGspFalcon& gsp, driver::ITimeSource& time, uint64_t boot_params_address, uint64_t timeout_us) {
  NvGspFspResult outcome = fail(S::LockdownTimeout);
  const bool decided = driver::IRegisterSpace::poll(time, timeout_us, NvGspFsp::kPollUs, [&] {
    const uint32_t hwcfg2 = gsp.read(reg::kFalconHwcfg2);
    if (hwcfg2 == 0xffffffffu) {
      outcome = fail(S::DeviceDead);
      return true;
    }
    if (locked(hwcfg2)) return false;   // the PRIV target mask is still held
    const uint32_t mailbox0 = gsp.read(reg::kFalconMailbox0);
    if (mailbox0 != 0) {
      const uint64_t mailboxes = uint64_t{gsp.read(reg::kFalconMailbox1)} << 32 | mailbox0;
      if (mailboxes == boot_params_address) return false;   // the FMC has not taken the arguments yet
      outcome = fail(S::FmcError, mailbox0);
      return true;
    }
    if ((hwcfg2 & reg::kHwcfg2RiscvBrLockdown) != 0) return false;
    outcome = NvGspFspResult{};
    return true;
  });
  return decided ? outcome : fail(S::LockdownTimeout);
}

// --- NvGspFspBoot

NvGspFspResult NvGspFspBoot::exchange(const NvGspChip& chip, const NvGspFmcImage& fmc, uint64_t frts_offset, uint32_t frts_size, NvGspFalcon& gsp,
                                      driver::IRegisterSpace& bar0, driver::ITimeSource& time) {
  nv_gsp_fill_fmc_boot_params(boot_params_, params_.view());
  params_.clean();
  NvGspCotParams cot;
  cot.version = static_cast<uint16_t>(fmc.cot_version);
  cot.fmc_address = image_.bus();
  cot.frts_vidmem_offset = frts_offset;
  cot.frts_vidmem_size = frts_size;
  cot.hash = fmc.hash;
  cot.public_key = fmc.public_key;
  cot.signature = fmc.signature;
  cot.boot_params_address = params_.bus();
  NvGspFsp fsp(bar0, time, chip);
  const NvGspFspResult sent = fsp.send_cot(cot);
  if (!sent.ok()) [[unlikely]] return sent;
  return nv_gsp_wait_lockdown_release(gsp, time, params_.bus());
}

NvGspFspResult NvGspFspBoot::boot(const NvGspChip& chip, const NvGspFmcImage& fmc, const NvGspWprLayout& layout, uint64_t wpr_meta_address,
                                  uint64_t libos_address, NvGspFalcon& gsp, driver::IRegisterSpace& bar0, driver::ITimeSource& time,
                                  allocators::IAllocator& allocator) {
  if (chip.booter()) [[unlikely]] return fail(S::NotFspChip);
  if (fmc.image.empty() || layout.host_placed) [[unlikely]] return fail(S::BadArgument);
  NvGspFsp fsp(bar0, time, chip);
  // Step 1.
  NvGspFspResult result = fsp.wait_secure_boot();
  if (!result.ok()) [[unlikely]] return result;
  // Step 2: the image section in DMA memory; step 4: the boot parameters.
  if (!image_.allocate(allocator, fmc.image.size(), 4096) || !params_.allocate(allocator, r570::GSP_FMC_BOOT_PARAMS::kBytes, 4096)) [[unlikely]] {
    release();
    return fail(S::OutOfMemory);
  }
  (void)image_.view().copy_from(fmc.image);
  image_.clean();
  boot_params_ = NvGspFmcBootParams{};
  boot_params_.rm_desc_target = kGspDmaTargetCoherentSystem;   // the WPR metadata is cached memory (8.7.2)
  boot_params_.rm_desc_size = static_cast<uint32_t>(kWprMetaBytes);
  boot_params_.rm_desc_address = wpr_meta_address;
  boot_params_.boot_args_target = kGspDmaTargetNoncoherentSystem;
  boot_params_.boot_args_address = libos_address;
  // Steps 5 and 6.
  return exchange(chip, fmc, nv_gsp_fmc_frts_vidmem_offset(chip, layout), static_cast<uint32_t>(kCotFrtsVidmemBytes), gsp, bar0, time);
}

NvGspFspResult NvGspFspBoot::resume(const NvGspChip& chip, const NvGspFmcImage& fmc, uint64_t sr_meta_address, uint32_t sr_meta_target, NvGspFalcon& gsp,
                                    driver::IRegisterSpace& bar0, driver::ITimeSource& time) {
  if (chip.booter()) [[unlikely]] return fail(S::NotFspChip);
  if (!image_.valid() || !params_.valid() || sr_meta_target > kGspDmaTargetNoncoherentSystem) [[unlikely]] return fail(S::BadArgument);
  boot_params_.rm_desc_target = sr_meta_target;
  boot_params_.rm_desc_size = static_cast<uint32_t>(kWprMetaBytes);   // GspFwSRMeta is 256 bytes as well
  boot_params_.rm_desc_address = sr_meta_address;
  return exchange(chip, fmc, 0, 0, gsp, bar0, time);
}

}  // namespace hardware::nv_gsp
