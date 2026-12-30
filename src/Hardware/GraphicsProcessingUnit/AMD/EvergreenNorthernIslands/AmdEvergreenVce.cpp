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

#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenVce.hpp"

#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenCp.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenSubmit.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonVce.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonVceCs.hpp"

namespace hardware::amd_evergreen {
namespace {

using amd_radeon::RingIndex;
using amd_radeon::VceEngineStatus;

static_assert(static_cast<uint8_t>(VceState::Ok) == static_cast<uint8_t>(VceEngineStatus::Ok) &&
              static_cast<uint8_t>(VceState::Unsupported) == static_cast<uint8_t>(VceEngineStatus::Unsupported) &&
              static_cast<uint8_t>(VceState::BadBuffer) == static_cast<uint8_t>(VceEngineStatus::BadBuffer) &&
              static_cast<uint8_t>(VceState::BadFirmware) == static_cast<uint8_t>(VceEngineStatus::BadFirmware) &&
              static_cast<uint8_t>(VceState::NoSignature) == static_cast<uint8_t>(VceEngineStatus::NoSignature) &&
              static_cast<uint8_t>(VceState::SignatureTimedOut) == static_cast<uint8_t>(VceEngineStatus::SignatureTimedOut) &&
              static_cast<uint8_t>(VceState::SignatureRejected) == static_cast<uint8_t>(VceEngineStatus::SignatureRejected) &&
              static_cast<uint8_t>(VceState::BadRing) == static_cast<uint8_t>(VceEngineStatus::BadRing) &&
              static_cast<uint8_t>(VceState::NotResponding) == static_cast<uint8_t>(VceEngineStatus::NotResponding) &&
              static_cast<uint8_t>(VceState::RingTestFailed) == static_cast<uint8_t>(VceEngineStatus::RingTestFailed) &&
              static_cast<uint8_t>(VceState::NoRoom) == static_cast<uint8_t>(VceEngineStatus::NoRoom) &&
              static_cast<uint8_t>(VceState::TimedOut) == static_cast<uint8_t>(VceEngineStatus::TimedOut) &&
              static_cast<uint8_t>(VceState::Failed) == static_cast<uint8_t>(VceEngineStatus::Failed));
static_assert(AmdEvergreenVce::kEncodeEvclk == amd_radeon::vce::kEncodeEvclk && AmdEvergreenVce::kEncodeEcclk == amd_radeon::vce::kEncodeEcclk);

constexpr uint32_t kVceNoOp = 0;   // the VCE NO_OP command (RadeonKmsCore.md 13.2)

VceState state(VceEngineStatus status) { return static_cast<VceState>(static_cast<uint8_t>(status)); }
RingIndex ring_index(uint32_t n) { return n == 0 ? RingIndex::Vce1 : RingIndex::Vce2; }

}  // namespace

const char* vce_state_name(VceState s) { return amd_radeon::vce_status_name(static_cast<VceEngineStatus>(static_cast<uint8_t>(s))); }

AmdEvergreenVce::AmdEvergreenVce(allocators::IAllocator& allocator, amd_radeon::AmdRadeonRegisterAccess& access,
                                 driver::ITimeSource& time, ConstByteView file)
    : allocator_(allocator), access_(access), time_(time) {
  engine_ = UniquePointer<amd_radeon::AmdRadeonVce>::make(allocator_, access_, file);
}

AmdEvergreenVce::~AmdEvergreenVce() = default;

bool AmdEvergreenVce::valid() const { return static_cast<bool>(engine_); }

uint64_t AmdEvergreenVce::buffer_bytes() const { return engine_ ? amd_radeon::vce_buffer_bytes(engine_->version()) : 0; }

uint32_t AmdEvergreenVce::key_select() const { return engine_ ? engine_->key_select() : 0; }

VceState AmdEvergreenVce::set_buffer(ByteView cpu, uint64_t address) {
  if (!engine_) [[unlikely]] return VceState::Failed;
  return state(engine_->set_buffer(cpu, address));
}

VceState AmdEvergreenVce::create_ring(uint32_t n, ArrayView<uint32_t> memory, uint64_t address, ArrayView<uint32_t> writeback,
                                      uint64_t writeback_address) {
  if (n >= kRings || writeback_address == 0) [[unlikely]] return VceState::BadRing;
  VceRing& r = rings_[n];
  r.pointers = UniquePointer<amd_radeon::IAmdRadeonRingHardware>::make_as<amd_radeon::AmdRadeonVceRingHardware>(allocator_, access_, n == 1);
  if (!r.pointers) [[unlikely]] return VceState::Failed;
  r.ring = UniquePointer<amd_radeon::AmdRadeonRing>::make(allocator_, *r.pointers);
  if (!r.ring) [[unlikely]] return VceState::Failed;
  if (!r.ring->init(memory, kVceNoOp, kRingAlignWords)) [[unlikely]] return VceState::BadRing;
  r.address = address;
  // The fence goes to the ring's write-back event slot (10.1: 3072 + 4 x ring).
  const RingIndex index = ring_index(n);
  r.source = UniquePointer<AmdEvergreenFenceSource>::make(allocator_, *r.ring, *r.pointers, time_, writeback, index);
  if (!r.source) [[unlikely]] return VceState::Failed;
  r.fences = UniquePointer<amd_radeon::AmdRadeonFenceRing>::make(allocator_, *r.source);
  r.packets = UniquePointer<amd_radeon::AmdRadeonVcePackets>::make(allocator_, writeback_address + wb::fence_slot(static_cast<uint32_t>(index)));
  if (!r.fences || !r.packets) [[unlikely]] return VceState::Failed;
  return VceState::Ok;
}

VceState AmdEvergreenVce::start(AmdEvergreenRingPackets& packets) {
  if (!engine_) [[unlikely]] return VceState::Failed;
  for (VceRing& r : rings_) {
    if (!r.ring) [[unlikely]] return VceState::BadRing;
    if (!r.ring->restart_at(0)) [[unlikely]] return VceState::BadRing;
  }
  for (uint32_t n = 0; n < kRings; ++n) packets.set_vce_packets(n, rings_[n].packets.get());
  const amd_radeon::VceRingSetup ring1{rings_[0].ring.get(), rings_[0].address};
  const amd_radeon::VceRingSetup ring2{rings_[1].ring.get(), rings_[1].address};
  const VceEngineStatus status = engine_->bring_up(ring1, *rings_[0].pointers, ring2, *rings_[1].pointers);
  if (status != VceEngineStatus::Ok) [[unlikely]] {
    for (uint32_t n = 0; n < kRings; ++n) packets.set_vce_packets(n, nullptr);
    return state(status);
  }
  // Aruba's only clock-gating flag is VCE medium-grain clock gating (13.2).
  engine_->set_mgcg(true);
  started_ = true;
  return VceState::Ok;
}

VceState AmdEvergreenVce::test(amd_radeon::AmdRadeonScheduler& scheduler, amd_radeon::AmdRadeonIbPool& pool) {
  if (!started_) [[unlikely]] return VceState::Failed;
  for (uint32_t n = 0; n < kRings; ++n) {
    scheduler.attach(ring_index(n), *rings_[n].ring, *rings_[n].fences);
    rings_[n].attached = true;
    const VceEngineStatus status = amd_radeon::vce_ib_test(scheduler, pool, ring_index(n));
    if (status != VceEngineStatus::Ok) [[unlikely]] return state(status);
  }
  return VceState::Ok;
}

void AmdEvergreenVce::halt(amd_radeon::AmdRadeonScheduler* scheduler, AmdEvergreenRingPackets* packets) {
  for (uint32_t n = 0; n < kRings; ++n) {
    VceRing& r = rings_[n];
    if (r.attached && scheduler) scheduler->detach(ring_index(n));
    r.attached = false;
    if (r.fences && r.fences->last_complete() != r.fences->last_emitted()) r.fences->force_complete_failed();
    if (packets) packets->set_vce_packets(n, nullptr);
  }
  // 15.8: VCE is not stopped explicitly; its resume at the next start-up puts the block back into its start state.
  started_ = false;
}

void AmdEvergreenVce::process_fences() {
  for (VceRing& r : rings_) {
    if (r.fences) (void)r.fences->process();
  }
}

void AmdEvergreenVce::wait_fences(uint64_t timeout_us) {
  for (VceRing& r : rings_) {
    if (!r.attached || !r.fences) continue;
    const uint64_t last = r.fences->last_emitted();
    if (last != 0) (void)r.fences->wait(last, timeout_us);
  }
}

void AmdEvergreenVce::set_mgcg(bool enable) {
  if (engine_) engine_->set_mgcg(enable);
}

}  // namespace hardware::amd_evergreen
