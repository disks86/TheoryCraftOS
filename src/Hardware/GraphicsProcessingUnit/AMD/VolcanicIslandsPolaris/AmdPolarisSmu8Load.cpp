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
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisSmu8Load.hpp"

namespace hardware::amd_polaris {
namespace {

using amd_fw::Smu8FwId;

uint64_t page_round(uint64_t bytes) { return (bytes + kGpuPageBytes - 1) & ~(kGpuPageBytes - 1); }

// 8.6.1: the part of a gfx v1.0 image that is copied: the payload less its jump table. False when the jump table does not fit.
bool cp_code(const Smu8Image& image, ConstByteView* out) {
  const uint64_t jt = uint64_t{image.jt_size} * 4;
  if (image.payload.empty() || jt >= image.payload.size() || image.payload.size() > UINT32_MAX) [[unlikely]] return false;
  *out = image.payload.first(image.payload.size() - jt);
  return true;
}

Smu8LoadStatus vm_status(VmResult result) { return result == VmResult::OutOfMemory ? Smu8LoadStatus::OutOfMemory : Smu8LoadStatus::NoSpace; }

}  // namespace

const char* smu8_load_status_name(Smu8LoadStatus status) {
  switch (status) {
    case Smu8LoadStatus::Done: return "done";
    case Smu8LoadStatus::BadImages: return "bad images";
    case Smu8LoadStatus::OutOfMemory: return "out of memory";
    case Smu8LoadStatus::NoSpace: return "no GART space";
    case Smu8LoadStatus::NotPrepared: return "not prepared";
    case Smu8LoadStatus::NotSmu8: return "not an SMU 8 chip";
    case Smu8LoadStatus::TocFailed: return "TOC refused";
    case Smu8LoadStatus::MessageFailed: return "SMU message failed";
    case Smu8LoadStatus::Timeout: return "firmware load timeout";
  }
  return "unknown";
}

void AmdPolarisSmu8Loader::release() {
  firmware_.release();
  toc_.release();
  scratch_.release();
  for (amd_fw::Smu8Image& image : images_) image = amd_fw::Smu8Image{};
  toc_info_ = amd_fw::Smu8Toc{};
  mec_address_ = 0;
  chip_ = Chip::Count;
}

Smu8LoadStatus AmdPolarisSmu8Loader::prepare(allocators::IAllocator& allocator, AmdPolarisGart& gart, const Smu8Images& in, Chip chip) {
  release();
  if (chip != Chip::Carrizo && chip != Chip::Stoney) [[unlikely]] return Smu8LoadStatus::NotSmu8;
  const bool stoney = chip == Chip::Stoney;
  // What is copied.
  ConstByteView ce, pfp, me;
  if (!cp_code(in.ce, &ce) || !cp_code(in.pfp, &pfp) || !cp_code(in.me, &me)) [[unlikely]] return Smu8LoadStatus::BadImages;
  const ConstByteView mec_payload = in.mec.payload;
  const uint64_t jt_start = uint64_t{in.mec.jt_offset} * 4, jt_bytes = uint64_t{in.mec.jt_size} * 4;
  if (jt_bytes == 0 || jt_start == 0 || jt_start > mec_payload.size() || jt_bytes > mec_payload.size() - jt_start ||
      mec_payload.size() > UINT32_MAX) [[unlikely]] {
    return Smu8LoadStatus::BadImages;
  }
  const ConstByteView mec_code = mec_payload.first(jt_start), jump_table = mec_payload.subview(jt_start, jt_bytes);
  const ConstByteView rlc = in.rlc.payload, sdma0 = in.sdma0.payload, sdma1 = stoney ? ConstByteView() : in.sdma1.payload;
  if (rlc.empty() || sdma0.empty() || (!stoney && sdma1.empty()) || rlc.size() > UINT32_MAX || sdma0.size() > UINT32_MAX ||
      sdma1.size() > UINT32_MAX) [[unlikely]] {
    return Smu8LoadStatus::BadImages;
  }
  // 8.6.1: every image 4 KiB aligned; the jump table at ALIGN(MEC ucode size, page) after the MEC image.
  const uint64_t ce_at = 0, pfp_at = ce_at + page_round(ce.size()), me_at = pfp_at + page_round(pfp.size());
  const uint64_t mec_at = me_at + page_round(me.size()), jt_at = mec_at + page_round(mec_payload.size());
  const uint64_t rlc_at = jt_at + page_round(jt_bytes), sdma0_at = rlc_at + page_round(rlc.size());
  const uint64_t sdma1_at = sdma0_at + page_round(sdma0.size()), total = sdma1_at + page_round(sdma1.size());
  const VmResult firmware = firmware_.allocate(allocator, gart, total);
  if (firmware != VmResult::Done) [[unlikely]] {
    release();
    return vm_status(firmware);
  }
  const ByteView fw = firmware_.view();
  // (Each copy fits: the buffer was sized from these views.)
  (void)fw.subview(ce_at).copy_from(ce);
  (void)fw.subview(pfp_at).copy_from(pfp);
  (void)fw.subview(me_at).copy_from(me);
  (void)fw.subview(mec_at).copy_from(mec_code);
  (void)fw.subview(jt_at).copy_from(jump_table);
  (void)fw.subview(rlc_at).copy_from(rlc);
  (void)fw.subview(sdma0_at).copy_from(sdma0);
  if (!stoney) (void)fw.subview(sdma1_at).copy_from(sdma1);
  driver::dma_clean(fw);
  const auto set = [&](Smu8FwId id, uint64_t at, uint64_t bytes) {
    images_[static_cast<uint32_t>(id)] = amd_fw::Smu8Image{firmware_.gpu_address(at), static_cast<uint32_t>(bytes)};
  };
  set(Smu8FwId::CpCe, ce_at, ce.size());
  set(Smu8FwId::CpPfp, pfp_at, pfp.size());
  set(Smu8FwId::CpMe, me_at, me.size());
  set(Smu8FwId::CpMecJt1, jt_at, jt_bytes);
  set(Smu8FwId::RlcG, rlc_at, rlc.size());
  set(Smu8FwId::Sdma0, sdma0_at, sdma0.size());
  if (!stoney) {
    set(Smu8FwId::CpMecJt2, jt_at, jt_bytes);   // MEC2 runs the MEC1 image (status file)
    set(Smu8FwId::Sdma1, sdma1_at, sdma1.size());
  }
  mec_address_ = firmware_.gpu_address(mec_at);
  // The scratch areas and the TOC.
  const VmResult scratch = scratch_.allocate(allocator, gart, amd_fw::smu8_scratch_bytes());
  if (scratch != VmResult::Done) [[unlikely]] {
    release();
    return vm_status(scratch);
  }
  const VmResult toc = toc_.allocate(allocator, gart, amd_fw::kSmu8TocBytes);
  if (toc != VmResult::Done) [[unlikely]] {
    release();
    return vm_status(toc);
  }
  amd_fw::Smu8TocInput input;
  input.stoney = stoney;
  for (uint32_t i = 0; i < amd_fw::kSmu8FwIdCount; ++i) input.images[i] = images_[i];
  input.scratch_address = scratch_.gpu_address();
  if (amd_fw::smu8_build_toc(toc_.view(), input, &toc_info_) != amd_fw::Smu8Error::None) [[unlikely]] {
    release();
    return Smu8LoadStatus::TocFailed;
  }
  driver::dma_clean(toc_.view());
  stoney_ = stoney;
  chip_ = chip;
  return Smu8LoadStatus::Done;
}

Smu8LoadStatus AmdPolarisSmu8Loader::load(AmdPolarisAccess& access) {
  if (!prepared()) [[unlikely]] return Smu8LoadStatus::NotPrepared;
  if (access.info().chip != chip_) [[unlikely]] return Smu8LoadStatus::NotSmu8;
  amd_fw::AmdFwSmu8 smu8(access.bar(), access.time(), access.mailbox());
  amd_fw::SmuStatus status;
  {
    // AmdFwSmu8 drives the MP0PUB pair itself: no access of AmdPolarisAccess may interleave with it.
    kernel::ScopedMutex guard(access.smc_pair_mutex());
    status = smu8.load_firmware(toc_info_, toc_.gpu_address(), stoney_);
  }
  // (A mailbox that never answers reports Timeout as well.)
  if (status == amd_fw::SmuStatus::Timeout) [[unlikely]] return Smu8LoadStatus::Timeout;
  if (status != amd_fw::SmuStatus::Ok) [[unlikely]] return Smu8LoadStatus::MessageFailed;
  smu8.point_mec(mec_address_);
  return Smu8LoadStatus::Done;
}

}  // namespace hardware::amd_polaris
