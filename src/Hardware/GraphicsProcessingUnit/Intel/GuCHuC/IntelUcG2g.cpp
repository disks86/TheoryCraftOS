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

#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcG2g.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcAbi.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcMessage.hpp"

namespace hardware::intel_uc {

bool uc_g2g_slot(UcG2gGt near, UcG2gGt far, uint32_t type, const UcG2gTopology& topology, uint32_t* slot) {
  const uint32_t n = topology.gt_count;
  if (type > kG2gTypeOut || n < 2 || n > kG2gMaxGts) [[unlikely]] return false;
  // Step 1.
  uint32_t a = near.tile, b = far.tile;
  if (topology.fold_dev()) {
    a = (a << 1) | (near.dev & 1u);
    b = (b << 1) | (far.dev & 1u);
  }
  if (a == b || a >= n || b >= n) [[unlikely]] return false;
  // Step 2.
  const uint32_t x = b > a ? b : a;
  const uint32_t y = b > a ? a : b;
  const uint32_t dir = b > a ? type : 1 - type;
  // Step 3.
  uint32_t idx = 0;
  for (uint32_t i = y; i >= 1; --i) idx += n - i;
  idx += x - 1 - y;
  *slot = idx * 2 + dir;
  return true;
}

bool uc_g2g_decode_test_recv(ArrayView<const uint32_t> event_payload, UcG2gTestMessage* out) {
  if (event_payload.size() < 3) [[unlikely]] return false;
  const uint32_t length = event_payload[2];
  if (length > event_payload.size() - 3) [[unlikely]] return false;
  out->sender.tile = static_cast<uint8_t>(event_payload[0]);
  out->sender.dev = static_cast<uint8_t>(event_payload[1]);
  out->payload = event_payload.subview(3, length);
  return true;
}

UcG2gStatus UcG2g::allocate() {
  if (uc_g2g_slot_count(topology_.gt_count) == 0 || topology_.gt_count > kG2gMaxGts) [[unlikely]] return UcG2gStatus::BadTopology;
  const uint64_t bytes = uc_g2g_bytes(topology_.gt_count);
  if (!memory_.allocate(ggtt_, bytes, UcMemoryPlace::System, floor_, top_)) [[unlikely]] return UcG2gStatus::OutOfMemory;
  cpu_ = memory_.cpu().first(bytes);
  base_ = memory_.ggtt();
  cpu_.fill(0);
  memory_.cpu_wrote(ConstByteView(cpu_));
  return UcG2gStatus::Ok;
}

UcG2gStatus UcG2g::use_shared(ByteView cpu, uint64_t ggtt) {
  if (uc_g2g_slot_count(topology_.gt_count) == 0 || topology_.gt_count > kG2gMaxGts) [[unlikely]] return UcG2gStatus::BadTopology;
  const uint64_t bytes = uc_g2g_bytes(topology_.gt_count);
  if (cpu.size() < bytes || (ggtt & (kUcGgttAlignment - 1)) != 0 || ggtt < floor_ || ggtt >= top_ || bytes > top_ - ggtt) [[unlikely]] {
    return UcG2gStatus::NoMemory;
  }
  memory_.release();
  cpu_ = cpu.first(bytes);
  base_ = ggtt;
  return UcG2gStatus::Ok;
}

UcG2gStatus UcG2g::register_all(ArrayView<const UcG2gGt> gts) {
  if (cpu_.empty()) [[unlikely]] return UcG2gStatus::NoMemory;
  if (registered_count_ != 0) [[unlikely]] return UcG2gStatus::AlreadyRegistered;
  if (gts.size() > topology_.gt_count) [[unlikely]] return UcG2gStatus::BadTopology;
  // Every slot this GuC will register must exist, and no GuC may be named twice, before anything is sent.
  for (uint64_t i = 0; i < gts.size(); ++i) {
    if (gts[i] == self_) continue;
    uint32_t slot = 0;
    if (!uc_g2g_slot(self_, gts[i], kG2gTypeIn, topology_, &slot)) [[unlikely]] return UcG2gStatus::BadTopology;
    for (uint64_t j = 0; j < i; ++j) {
      if (gts[j] == gts[i]) [[unlikely]] return UcG2gStatus::BadTopology;
    }
  }
  for (const UcG2gGt& far : gts) {
    if (far == self_) continue;
    for (uint32_t type = kG2gTypeIn; type <= kG2gTypeOut; ++type) {
      uint32_t slot = 0;
      (void)uc_g2g_slot(self_, far, type, topology_, &slot);
      cpu_.subview(uint64_t{slot} * kG2gDescriptorBytes, kG2gDescriptorBytes).fill(0);
      if (memory_.valid()) memory_.cpu_wrote(ConstByteView(cpu_.subview(uint64_t{slot} * kG2gDescriptorBytes, kG2gDescriptorBytes)));
      const uint32_t message[4] = {hxg_request(HxgType::Request, abi::kActionRegisterG2g), uc_g2g_register_param(far, type, kG2gRingBytes),
                                   static_cast<uint32_t>(descriptor_ggtt(slot)), static_cast<uint32_t>(ring_ggtt(slot))};
      UcCtReply reply;
      if (ct_.send_blocking(ArrayView<const uint32_t>(message, 4), ArrayView<uint32_t>(), &reply) != UcCtStatus::Ok) [[unlikely]] {
        return UcG2gStatus::Transport;
      }
      registered_[registered_count_++] = Registered{far, type};
    }
  }
  return UcG2gStatus::Ok;
}

UcG2gStatus UcG2g::deregister_all() {
  UcG2gStatus status = UcG2gStatus::Ok;
  for (uint32_t i = registered_count_; i-- > 0;) {
    const uint32_t message[2] = {hxg_request(HxgType::Request, abi::kActionDeregisterG2g), uc_g2g_deregister_param(registered_[i].far, registered_[i].type)};
    UcCtReply reply;
    if (ct_.send_blocking(ArrayView<const uint32_t>(message, 2), ArrayView<uint32_t>(), &reply) != UcCtStatus::Ok) [[unlikely]] {
      status = UcG2gStatus::Transport;
    }
  }
  registered_count_ = 0;
  return status;
}

UcCtStatus UcG2g::test_send(UcG2gGt far, ArrayView<const uint32_t> payload) {
  constexpr uint32_t kFixed = 4;   // header, far tile, far device, length
  if (payload.size() > kCtMaxHxgDwords - kFixed) [[unlikely]] return UcCtStatus::BadRequest;
  uint32_t message[kCtMaxHxgDwords];
  message[0] = hxg_request(HxgType::Request, abi::kActionTestG2gSend);
  message[1] = far.tile;
  message[2] = far.dev;
  message[3] = static_cast<uint32_t>(payload.size());
  const ArrayView<uint32_t> rest = ArrayView<uint32_t>(message, kCtMaxHxgDwords).subview(kFixed, payload.size());
  (void)rest.copy_from(payload);
  UcCtReply reply;
  return ct_.send_blocking(ArrayView<const uint32_t>(message, kFixed + payload.size()), ArrayView<uint32_t>(), &reply);
}

}  // namespace hardware::intel_uc
