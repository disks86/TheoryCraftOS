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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA3xx/AdrenoA3xxHang.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsFault.hpp"

namespace hardware::adreno_a3xx {

using adreno_cs::Generation;

bool AdrenoA3xxHangMonitor::init(allocators::IAllocator& allocator) {
  if (check_) return true;
  // A3xx has progress detection and no IFPC.
  check_ = UniquePointer<adreno_cs::AdrenoCsHangCheck>::make(allocator, Generation::A3xx, false);
  return check_.get() != nullptr;
}

uint32_t AdrenoA3xxHangMonitor::period_ms() const { return check_ ? check_->period_ms() : adreno_cs::kHangCheckProgressMs; }

AdrenoA3xxHangMonitor::Verdict AdrenoA3xxHangMonitor::check(driver::IRegisterSpace& registers, uint32_t completed, uint32_t issued) {
  if (!check_) [[unlikely]] return Verdict::Idle;
  const adreno_cs::CpProgress progress = adreno_cs::read_cp_progress(registers, Generation::A3xx);
  switch (check_->check(completed, issued, progress)) {
    case adreno_cs::AdrenoCsHangCheck::Verdict::Idle: return Verdict::Idle;
    case adreno_cs::AdrenoCsHangCheck::Verdict::Progress: return Verdict::Progress;
    case adreno_cs::AdrenoCsHangCheck::Verdict::Extended: return Verdict::Extended;
    case adreno_cs::AdrenoCsHangCheck::Verdict::Hung: return Verdict::Hung;
  }
  return Verdict::Hung;
}

void AdrenoA3xxHangMonitor::reset() {
  if (check_) check_->reset();
}

namespace {

// One address space on A3xx: no VM is user-managed, none becomes unusable.
class Adapter final : public adreno_cs::IRecoveryHost {
 public:
  explicit Adapter(IAdrenoA3xxRecoveryHost& host) : host_(host) {}
  void count_fault(bool found, uint64_t cookie) override { host_.count_fault(found, cookie); }
  bool vm_is_user_managed(uint64_t) override { return false; }
  void mark_vm_unusable(uint64_t) override {}
  void capture_crash_dump(uint32_t, bool, uint64_t) override { host_.capture(); }
  bool reinitialize() override { return host_.reinitialize(); }
  void retired(uint64_t cookie, uint32_t seqno) override { host_.retired(cookie, seqno); }
  void resubmit(uint32_t, uint64_t cookie, uint32_t seqno, bool) override { host_.resubmit(cookie, seqno); }
  bool vm_unusable(uint64_t) override { return false; }

 private:
  IAdrenoA3xxRecoveryHost& host_;
};

}  // namespace

AdrenoA3xxRecoveryResult run_recovery(adreno_cs::AdrenoCsRingSchedule& schedule, adreno_cs::Memptrs& memptrs, IAdrenoA3xxRecoveryHost& host) {
  Adapter adapter(host);
  adreno_cs::Memptrs* const rings[1] = {&memptrs};
  const adreno_cs::RecoveryResult r = adreno_cs::recover(schedule, ArrayView<adreno_cs::Memptrs* const>(rings, 1), 0, adapter);
  AdrenoA3xxRecoveryResult out;
  out.reinitialized = r.reinitialized;
  out.blamed_found = r.blamed_found;
  out.blamed_cookie = r.blamed_cookie;
  out.retired = r.retired;
  out.resubmitted = r.resubmitted;
  return out;
}

}  // namespace hardware::adreno_a3xx
