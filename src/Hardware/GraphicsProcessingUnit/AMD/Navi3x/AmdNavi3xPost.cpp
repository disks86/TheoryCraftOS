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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xPost.hpp"

namespace hardware::amd_navi3x {

namespace {

constexpr uint32_t kCommandDword = 0x04;   // command (bits 15:0) and status (31:16, write-one-to-clear) share this dword

// The bytes [offset, offset + bytes) lie in one dword of the configuration space and the width is one the interpreter uses.
bool config_access_ok(uint32_t offset, uint8_t bytes) {
  const bool width = bytes == 1 || bytes == 2 || bytes == 4;
  return width && offset < kPciConfigBytes && (offset & 3u) + bytes <= 4;
}

}  // namespace

const char* post_status_name(PostStatus status) {
  switch (status) {
    case PostStatus::kNotRun: return "not run";
    case PostStatus::kPosted: return "posted";
    case PostStatus::kNotNeeded: return "already posted";
    case PostStatus::kNoImage: return "no video BIOS";
    case PostStatus::kNoMemory: return "out of memory";
    case PostStatus::kBadImage: return "video BIOS scratch plan refused";
    case PostStatus::kBootloader: return "PSP bootloader not ready";
    case PostStatus::kFailed: return "ASIC_Init failed";
  }
  return "unknown";
}

bool AmdNavi3xAtomHost::read_config(uint32_t offset, uint8_t bytes, uint32_t* value) {
  if (!bus_ || !config_access_ok(offset, bytes)) [[unlikely]] return false;
  const uint32_t dword = bus_->read32(address_, static_cast<uint16_t>(offset & ~3u));
  const uint32_t shift = (offset & 3u) * 8;
  const uint32_t mask = bytes == 4 ? 0xFFFFFFFFu : (1u << (8 * bytes)) - 1;
  *value = (dword >> shift) & mask;
  return true;
}

bool AmdNavi3xAtomHost::write_config(uint32_t offset, uint8_t bytes, uint32_t value) {
  if (!bus_ || !config_access_ok(offset, bytes)) [[unlikely]] return false;
  const uint16_t aligned = static_cast<uint16_t>(offset & ~3u);
  if (bytes == 4) {
    bus_->write32(address_, aligned, value);
    return true;
  }
  const uint32_t shift = (offset & 3u) * 8;
  const uint32_t mask = ((1u << (8 * bytes)) - 1) << shift;
  uint32_t dword = bus_->read32(address_, aligned);
  // Writing the status half back as read would clear every status bit that is set.
  if (aligned == kCommandDword && shift < 16) dword &= 0x0000FFFFu;
  dword = (dword & ~mask) | ((value << shift) & mask);
  bus_->write32(address_, aligned, dword);
  return true;
}

bool AmdNavi3xPost::ready_interpreter() {
  if (!vbios_ || !vbios_->present()) [[unlikely]] {
    status_ = PostStatus::kNoImage;
    return false;
  }
  if (interpreter_ && interpreter_->ready()) return true;
  amd_atom::AtomScratchPlan scratch;
  if (amd_atom::plan_scratch(vbios_->atom(), amd_atom::kAmdgpuLegacyScratchBase, false, &scratch) != amd_atom::AtomError::None) [[unlikely]] {
    status_ = PostStatus::kBadImage;
    return false;
  }
  interpreter_ = UniquePointer<amd_atom::AmdAtomInterpreter>::make(allocator_, vbios_->atom(), host_, time_, allocator_);
  if (!interpreter_) [[unlikely]] {
    status_ = PostStatus::kNoMemory;
    return false;
  }
  amd_atom::AmdAtomInterpreter::Config config;
  config.scratch_bytes = scratch.scratch_bytes;
  const amd_atom::AtomError e = interpreter_->initialize(config);
  if (e != amd_atom::AtomError::None) [[unlikely]] {
    interpreter_ = UniquePointer<amd_atom::AmdAtomInterpreter>();
    status_ = e == amd_atom::AtomError::OutOfMemory ? PostStatus::kNoMemory : PostStatus::kBadImage;
    return false;
  }
  // GC 11 images are atomfirmware: the v2.1 form, the BIOS_SCRATCH_7 test (AtomBios.md 7.4 rule 6, 7.6).
  plan_ = amd_atom::AtomPostPlan();
  plan_.form = amd_atom::AtomPostForm::V2_1;
  plan_.test = amd_atom::AtomPostTest::Scratch7;
  plan_.scratch_base = vbios_->scratch_base();   // firmware_info's, as plan_scratch reads it for an atomfirmware image
  return true;
}

bool AmdNavi3xPost::finish(const amd_atom::AtomPostResult& result) {
  result_ = result;
  if (result.error != amd_atom::AtomError::None || (result.needed && !result.posted)) [[unlikely]] {
    status_ = PostStatus::kFailed;
    return false;
  }
  if (result.posted) ++posts_;
  status_ = result.posted ? PostStatus::kPosted : PostStatus::kNotNeeded;
  return true;
}

bool AmdNavi3xPost::post_after_reset() {
  result_ = amd_atom::AtomPostResult();
  if (!ready_interpreter()) [[unlikely]] return false;
  return finish(amd_atom::post_after_reset(*interpreter_, vbios_->atom(), host_, plan_));
}

bool AmdNavi3xPost::post_if_needed() {
  result_ = amd_atom::AtomPostResult();
  if (!ready_interpreter()) [[unlikely]] return false;
  if (!amd_atom::needs_post_scratch(host_, plan_.scratch_base)) {
    status_ = PostStatus::kNotNeeded;
    return true;
  }
  // AmdgpuCore.md 7.5, GC 11.0.0 and later: the PSP bootloader first.
  if (!reset_host_.wait_psp_bootloader()) [[unlikely]] {
    status_ = PostStatus::kBootloader;
    return false;
  }
  return finish(amd_atom::post_on_resume(*interpreter_, vbios_->atom(), host_, plan_));
}

}  // namespace hardware::amd_navi3x
