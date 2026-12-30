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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xInterrupts.hpp"

namespace hardware::amd_navi3x {

AmdNavi3xInterrupts::AmdNavi3xInterrupts(AmdNavi3xKernelRings& rings, bool retry_cam, AmdNavi3xHub* gfxhub, AmdNavi3xHub* mmhub)
    : rings_(rings), router_(*this, retry_cam), gfxhub_(gfxhub), mmhub_(mmhub) {}

bool AmdNavi3xInterrupts::init() {
  if (ready_ || table_.sealed()) [[unlikely]] return false;
  if (!rings_.bind_interrupts(router_)) [[unlikely]] return false;
  if (!router_.register_handlers(table_)) [[unlikely]] return false;
  router_.seal();
  table_.seal();
  ready_ = true;
  return true;
}

uint32_t AmdNavi3xInterrupts::poll(AmdNavi3xIh& ih) {
  if (!ready_) [[unlikely]] return 0;
  uint32_t handled = 0;
  {
    kernel::ScopedMutex guard(proc_lock_);
    handled = ih.process(table_);
  }
  rings_.process();
  return handled;
}

void AmdNavi3xInterrupts::on_work(void* context) {
  AmdNavi3xInterrupts* self = static_cast<AmdNavi3xInterrupts*>(context);
  if (self->ih_ != nullptr) (void)self->poll(*self->ih_);
}

bool AmdNavi3xInterrupts::attach(AmdNavi3xIh& ih, driver::IInterruptLines& lines, uint32_t line) {
  if (!ready_ || lines_ != nullptr) [[unlikely]] return false;
  amd_core::AmdCoreIh* controller = ih.controller();
  if (controller == nullptr) [[unlikely]] return false;
  ih_ = &ih;
  // (Without a thread the work runs from pump(); the owner then polls as well.)
  (void)work_.start("navi3x-ih", &on_work, this);
  if (!controller->attach(lines, line, work_)) {
    work_.stop();
    ih_ = nullptr;
    return false;
  }
  lines_ = &lines;
  line_ = line;
  return true;
}

void AmdNavi3xInterrupts::detach() {
  if (lines_ == nullptr) return;
  if (amd_core::AmdCoreIh* controller = ih_->controller()) controller->detach(*lines_, line_);
  work_.stop();
  lines_ = nullptr;
  line_ = 0;
  ih_ = nullptr;
}

InterruptEvents AmdNavi3xInterrupts::events() const {
  InterruptEvents e;
  e.kernel_fences = router_.kernel_fences();
  e.user_fences = __atomic_load_n(&user_fences_, __ATOMIC_RELAXED);
  e.user_sdma_fences = __atomic_load_n(&user_sdma_, __ATOMIC_RELAXED);
  e.mes_messages = __atomic_load_n(&mes_, __ATOMIC_RELAXED);
  e.queue_faults = __atomic_load_n(&queue_faults_, __ATOMIC_RELAXED);
  e.kernel_queue_faults = __atomic_load_n(&kernel_faults_, __ATOMIC_RELAXED);
  e.vm_faults = __atomic_load_n(&vm_faults_, __ATOMIC_RELAXED);
  e.fatal_errors = __atomic_load_n(&fatal_errors_, __ATOMIC_RELAXED);
  e.self_interrupts = __atomic_load_n(&self_, __ATOMIC_RELAXED);
  return e;
}

Optional<VmFaultRecord> AmdNavi3xInterrupts::last_vm_fault() {
  kernel::ScopedMutex guard(proc_lock_);
  return last_vm_;
}

void AmdNavi3xInterrupts::set_user_queues(IUserQueueInterrupts* user) {
  // Under the processing mutex: a sink call in progress finishes with the old pointer before this returns.
  kernel::ScopedMutex guard(proc_lock_);
  user_ = user;
}

void AmdNavi3xInterrupts::user_queue_fence(const amd_core::CpRingId&, uint32_t doorbell_offset) {
  bump(user_fences_);
  if (user_ != nullptr) user_->user_end_of_pipe(doorbell_offset);
}

void AmdNavi3xInterrupts::user_sdma_fence(const SdmaRingId&, bool doorbell_known, uint32_t doorbell) {
  bump(user_sdma_);
  // A trap of a user SDMA queue carries no doorbell; its fence interrupt (source 67) does.
  if (!doorbell_known) return;
  if (user_ != nullptr) user_->user_sdma_fence(doorbell);
}
void AmdNavi3xInterrupts::mes_message(uint8_t, const amd_core::IvEntry&) { bump(mes_); }
void AmdNavi3xInterrupts::self_interrupt(const amd_core::IvEntry&) { bump(self_); }

void AmdNavi3xInterrupts::queue_fault(QueueFault, const amd_core::CpRingId& ring, const amd_core::IvEntry&) {
  bump(queue_faults_);
  if (rings_.note_fault(ring.me, ring.pipe, ring.queue).has_value()) bump(kernel_faults_);
}

void AmdNavi3xInterrupts::vm_fault(FaultHub hub, const amd_core::VmFault& fault, const amd_core::IvEntry&) {
  bump(vm_faults_);
  VmFaultRecord record;
  record.hub = hub;
  record.fault = fault;
  // 9.6: the hub's status register says which client faulted and how; reading it re-arms the hub for the next fault.
  AmdNavi3xHub* h = hub == FaultHub::kGfx ? gfxhub_ : mmhub_;
  if (h != nullptr && h->read_fault(&record.status) == HubStatus::kOk) record.has_status = true;
  last_vm_ = record;
}

void AmdNavi3xInterrupts::fatal_error(const amd_core::IvEntry&) {
  bump(fatal_errors_);
  __atomic_store_n(&fatal_, true, __ATOMIC_RELEASE);
}

}  // namespace hardware::amd_navi3x
