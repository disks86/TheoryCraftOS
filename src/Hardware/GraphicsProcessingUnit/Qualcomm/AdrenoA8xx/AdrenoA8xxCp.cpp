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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxCp.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsWriter.hpp"
#include "ObjectContainer/List.hpp"

namespace hardware::adreno_a8xx {

namespace g = reg::gpu;
using adreno_cs::Generation;

const char* cp_start_step_name(CpStartStep step) {
  switch (step) {
    case CpStartStep::None: return "ok";
    case CpStartStep::Input: return "init input incomplete";
    case CpStartStep::OobSet: return "GMU did not grant the GPU vote";
    case CpStartStep::HwRegisters: return "protection table refused";
    case CpStartStep::Buffers: return "preemption records could not be written";
    case CpStartStep::Stream: return "CP packets did not fit the ring";
    case CpStartStep::Doorbell: return "CP_RB_WPTR write dropped by the GMU fence";
    case CpStartStep::CpInitIdle: return "CP not idle after CP_ME_INIT";
    case CpStartStep::SecureIdle: return "CP not idle after leaving secure mode";
    case CpStartStep::ZapFailed: return "zap shader failed";
    case CpStartStep::ZapRetry: return "secure world not ready";
    case CpStartStep::PowerUpList: return "power-up list not filled";
    case CpStartStep::PreemptIdle: return "CP not idle after the preemption yield";
  }
  return "?";
}

AdrenoA8xxCp::FlushStatus AdrenoA8xxCp::ring_doorbell(uint32_t wptr) {
  const adreno_gmu::FencedWrite result = fenced_write(aperture_, gmu_, time_, g::kCpRbWptr, wptr, kFenceMaskWptr);
  if (!adreno_gmu::succeeded(result)) [[unlikely]] return FlushStatus::Lost;
  return result == adreno_gmu::FencedWrite::Delayed ? FlushStatus::Delayed : FlushStatus::Ok;
}

AdrenoA8xxCp::FlushStatus AdrenoA8xxCp::write_and_flush(adreno_cs::Ring& ring, adreno_cs::Memptrs& memptrs, ArrayView<const uint32_t> stream,
                                                        bool doorbell, adreno_cs::RingStatus* ring_status) {
  adreno_cs::ShadowRptrReader rptr(memptrs);
  const adreno_cs::RingStatus status = ring.write_stream(Generation::A8xx, stream, rptr, time_);
  if (ring_status) *ring_status = status;
  if (status != adreno_cs::RingStatus::Ok) [[unlikely]] return FlushStatus::Ring;
  const uint32_t wptr = ring.commit();
  if (!doorbell) return FlushStatus::Ok;
  return ring_doorbell(wptr);
}

adreno_cs::IdleStatus AdrenoA8xxCp::wait_idle(adreno_cs::Memptrs& memptrs, uint32_t wptr) {
  adreno_cs::ShadowRptrReader rptr(memptrs);
  return adreno_cs::wait_idle(rptr, wptr, idle_, time_);
}

void AdrenoA8xxCp::halt_sqe() {
  AdrenoA8xxAperture::Scope scope(aperture_);
  scope.write(g::kCpSqeCntl, kSqeCntlHalt);
}

CpStartStep AdrenoA8xxCp::submit_and_wait(AdrenoA8xxBuffers& buffers, ArrayView<const uint32_t> stream, CpStartStep idle_step,
                                          CpStartReport* report) {
  adreno_cs::Ring& ring = buffers.ring(0);
  adreno_cs::Memptrs& memptrs = buffers.memptrs(0);
  const FlushStatus flush = write_and_flush(ring, memptrs, stream, true, &report->ring);
  if (flush == FlushStatus::Ring) [[unlikely]] return CpStartStep::Stream;
  if (flush == FlushStatus::Lost) [[unlikely]] return CpStartStep::Doorbell;
  report->idle = wait_idle(memptrs, ring.committed());
  report->rbbm_status = idle_.last_rbbm_status();
  report->rbbm_interrupt_status = idle_.last_interrupt_status();
  if (report->idle != adreno_cs::IdleStatus::Idle) [[unlikely]] return idle_step;
  return CpStartStep::None;
}

CpStartReport AdrenoA8xxCp::start(const CpStartInput& input) {
  CpStartReport report;
  AdrenoA8xxBuffers* buffers = input.buffers;
  if (input.chip == nullptr || buffers == nullptr || !buffers->allocated() || buffers->sqe_address() == 0 || input.power_up_list == nullptr ||
      !input.power_up_list->allocated()) [[unlikely]] {
    report.failed = CpStartStep::Input;
    return report;
  }
  const ChipInfo& chip = *input.chip;

  // Step 1: keep GX on until the end.
  report.oob = oob_.set(adreno_gmu::OobRequest::Gpu);
  if (report.oob != adreno_gmu::OobStatus::Ok) [[unlikely]] {
    report.failed = CpStartStep::OobSet;
    return report;
  }
  // KGSL resets the cached aperture value at every hardware init: the register may have reset with GX.
  aperture_.power_lost();

  auto finish = [&](CpStartStep failed) -> CpStartReport {
    report.failed = failed;
    if (failed != CpStartStep::None && report.sqe_started) {
      halt_sqe();
      report.sqe_halted = true;
    }
    (void)oob_.clear(adreno_gmu::OobRequest::Gpu);
    return report;
  };

  // Steps 2-21.
  report.hw_error = program_hw_registers(aperture_, gmu_, chip, input.values, &report.hw);
  if (report.hw_error != HwInitError::None) [[unlikely]] return finish(CpStartStep::HwRegisters);

  // Step 24 (memory side first, so that nothing below points the CP at stale pointers).
  if (buffers->reset_for_init(input.global_ttbr0) != BufferStatus::Ok) [[unlikely]] return finish(CpStartStep::Buffers);
  adreno_cs::Ring& ring0 = buffers->ring(0);
  const adreno_cs::Memptrs& memptrs0 = buffers->memptrs(0);
  {
    AdrenoA8xxAperture::Scope scope(aperture_);
    // Step 22.
    scope.write64(g::kCpSqeInstrBase, buffers->sqe_address());
    if (buffers->aqe_loaded()) scope.write64(g::kCpAqeInstrBase0, buffers->aqe_address());
    // Step 23.
    scope.write64(g::kCpRbBase, ring0.gpu_address());
    scope.write(g::kCpRbCntl, kRbCntlValue);
    scope.write64(g::kCpRbRptrAddr, memptrs0.address_of(adreno_cs::kMemptrsRptr));
    scope.write64(g::kCpRbRptrAddrBv, memptrs0.address_of(adreno_cs::kMemptrsBvRptr));
    // Step 24, the registers: no pagetable switch pending; with preemption the GMEM save and restore on (through BR).
    scope.write64(g::kCpContextSwitchSmmuInfo, 0);
    if (buffers->preemption()) {
      scope.select(Pipe::Br);
      scope.write(g::kRbContextSwitchGmemSaveRestoreEnable, 1);
      scope.clear();
    }
    // Step 25.
    scope.write(g::kCpSqeCntl, kSqeCntlRun);
  }
  report.sqe_started = true;

  // Step 26.
  {
    List<uint32_t> stream(allocator_);
    adreno_cs::StreamWriter out(Generation::A8xx, stream);
    adreno_cs::MeInitParams me;
    me.power_up_list = input.power_up_list->gpu_address();
    adreno_cs::write_me_init(out, me);
    if (!out.ok()) [[unlikely]] return finish(CpStartStep::Stream);
    const CpStartStep step = submit_and_wait(*buffers, stream.view(), CpStartStep::CpInitIdle, &report);
    if (step != CpStartStep::None) [[unlikely]] return finish(step);
  }

  // Step 27.
  switch (adreno_cs::secure_exit(Generation::A8xx, input.zap)) {
    case adreno_cs::SecureExit::SetSecureMode0: {
      report.secure_mode_packet = true;
      List<uint32_t> stream(allocator_);
      adreno_cs::StreamWriter out(Generation::A8xx, stream);
      out.set_secure_mode(false);
      if (!out.ok()) [[unlikely]] return finish(CpStartStep::Stream);
      const CpStartStep step = submit_and_wait(*buffers, stream.view(), CpStartStep::SecureIdle, &report);
      if (step != CpStartStep::None) [[unlikely]] return finish(step);
      break;
    }
    case adreno_cs::SecureExit::TrustCntlZero: {
      AdrenoA8xxAperture::Scope scope(aperture_);
      scope.write(g::kRbbmSecvidTrustCntl, 0);
      break;
    }
    case adreno_cs::SecureExit::RetryLater: return finish(CpStartStep::ZapRetry);
    case adreno_cs::SecureExit::Fail: return finish(CpStartStep::ZapFailed);
    case adreno_cs::SecureExit::NotNeeded: break;
  }

  {
    AdrenoA8xxAperture::Scope scope(aperture_);
    // Step 28: only now that the GPU has left secure mode.
    if (report.hw.has_gmem_protect) {
      scope.select(Pipe::Br);
      scope.write(g::kRbGcGmemProtect, report.hw.gmem_protect);
      scope.clear();
    }
    // Step 29: the list reads every value through the pipes itself (CP_APERTURE_CNTL_HOST written directly), so it runs inside this scope and
    // the cached aperture is forgotten afterwards.
    report.power_up_list = input.power_up_list->fill(gmu_, *gmu_chip(chip), aperture_.slice_mask());
    scope.forget();
    scope.clear();
    if (report.power_up_list != adreno_gmu::AdrenoGmuPowerUpList::Status::Ok) [[unlikely]] return finish(CpStartStep::PowerUpList);
    // Step 30.
    if (input.hwcg) report.hwcg = set_hwcg(scope, gmu_, chip, time_, true);
  }

  // Step 31.
  if (buffers->preemption()) {
    if (buffers->set_postamble(!input.sysprof) != BufferStatus::Ok) [[unlikely]] return finish(CpStartStep::Buffers);
    List<uint32_t> stream(allocator_);
    adreno_cs::StreamWriter out(Generation::A8xx, stream);
    adreno_cs::PreemptStart start;
    start.generation = Generation::A8xx;
    start.preempt_record = buffers->record_address(0);
    start.kernel_postamble = buffers->postamble_address();
    adreno_cs::emit_preemption_start(out, start);
    if (!out.ok()) [[unlikely]] return finish(CpStartStep::Stream);
    const CpStartStep step = submit_and_wait(*buffers, stream.view(), CpStartStep::PreemptIdle, &report);
    if (step != CpStartStep::None) [[unlikely]] return finish(step);
    report.preemption_started = true;
  }
  if (input.sysprof && oob_.perf_counter_holders() == 0) {
    // Profiling keeps IFPC off; a vote that is not granted leaves profiling without that guarantee but does not fail the init (Linux logs it).
    report.perf_counter_vote = oob_.acquire_perf_counter() == adreno_gmu::OobStatus::Ok;
  }
  return finish(CpStartStep::None);
}

}  // namespace hardware::adreno_a8xx
