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

#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaDummyQuery.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaCommands.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaEnums.hpp"
#include "Utility/ByteStream.hpp"

namespace hardware::vmw_svga {

namespace {
static_assert(layout::SVGA3dQueryResult::kBytes == VmwSvgaDummyQuery::kResultBytes);
static_assert(layout::SVGA3dCmdWaitForGBQuery::kBytes == 16 && layout::SVGA3dCmdWaitForQuery::kBytes == 16);

void write_result(ByteView page) {
  ByteWriter writer(page.first(VmwSvgaDummyQuery::kResultBytes));
  writer.le32(VmwSvgaDummyQuery::kResultBytes);   // totalSize
  writer.le32(def::kQuerystatePending);            // state
  writer.le32(VmwSvgaDummyQuery::kPendingResult);  // result32
  driver::dma_clean(page);
}
}  // namespace

MobLifeStatus VmwSvgaDummyQuery::create(VmwSvgaMobs& mobs) {
  if (valid()) [[unlikely]] return MobLifeStatus::Ok;
  VmwSvgaMob* mob = nullptr;
  const MobLifeStatus status = mobs.create(kMobPageBytes, &mob);
  if (status != MobLifeStatus::Ok) [[unlikely]] return status;
  // (The define is already in the stream; the device reads the page only for a query, which comes later in the stream than this write.)
  write_result(mob->view());
  mobs_ = &mobs;
  mob_ = mob;
  return MobLifeStatus::Ok;
}

GmrStatus VmwSvgaDummyQuery::create(VmwSvgaGmrs& gmrs, allocators::IAllocator& allocator, VmwSvgaFences& fences) {
  if (valid()) [[unlikely]] return GmrStatus::Ok;
  if (!page_.allocate(allocator, kMobPageBytes, kMobPageBytes, driver::DmaZone::Below4G)) [[unlikely]] return GmrStatus::NoMemory;
  write_result(page_.view());
  const uint64_t ppn = page_.bus() / kMobPageBytes;
  uint32_t id = 0;
  const GmrStatus status = gmrs.define(ArrayView<const uint64_t>(&ppn, 1), &id);
  if (status != GmrStatus::Ok) [[unlikely]] {
    page_.release();
    return status;
  }
  gmrs_ = &gmrs;
  fences_ = &fences;
  gmr_ = id;
  gmr_valid_ = true;
  return GmrStatus::Ok;
}

ConstByteView VmwSvgaDummyQuery::result() const {
  if (mob_ != nullptr) {
    driver::dma_invalidate(mob_->view().first(kResultBytes));
    return mob_->view().first(kResultBytes);
  }
  if (gmr_valid_) {
    driver::dma_invalidate(page_.view().first(kResultBytes));
    return page_.view().first(kResultBytes);
  }
  return {};
}

bool VmwSvgaDummyQuery::write_wait(VmwSvgaCommandWriter& writer, uint32_t context_id) const {
  if (mob_ != nullptr) {
    const uint32_t body[4] = {context_id, def::kQuerytypeOcclusion, mob_->id, 0};
    return writer.command_3d(cmd::k3dWaitForGbQuery, ArrayView<const uint32_t>(body, 4));
  }
  if (gmr_valid_) {
    const uint32_t body[4] = {context_id, def::kQuerytypeOcclusion, gmr_, 0};
    return writer.command_3d(cmd::k3dWaitForQuery, ArrayView<const uint32_t>(body, 4));
  }
  return false;
}

bool VmwSvgaDummyQuery::release() {
  if (mob_ != nullptr) {
    const bool ok = mobs_->destroy(mob_) == MobLifeStatus::Ok;   // (its page is freed by the manager once the destroy's fence passed)
    mob_ = nullptr;
    mobs_ = nullptr;
    return ok;
  }
  if (!gmr_valid_) return true;
  uint64_t fence = 0;
  if (gmrs_->destroy(gmr_, &fence) != GmrStatus::Ok) [[unlikely]] return false;
  gmr_valid_ = false;
  if (fence != 0 && fences_->wait(fence) != driver::FenceStatus::Done) [[unlikely]] return false;   // (the page stays until this object goes)
  page_.release();
  return true;
}

}  // namespace hardware::vmw_svga
