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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA7xx/AdrenoA7xxCp.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA7xx/AdrenoA7xxInterrupts.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA7xx/AdrenoA7xxRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsSubmit.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsWriter.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuMessages.hpp"
#include "ObjectContainer/List.hpp"

namespace hardware::adreno_a7xx {
namespace {

using adreno_gmu::AdrenoGmuRegisterMap;
using adreno_gmu::FencedWrite;
using adreno_gmu::GpuBuffer;

// The one place a shared dword of GPU memory is read or written: a 4-byte-aligned dword inside a view the GPU also writes. One atomic access
// so the compiler neither tears nor caches it; the caller cleans or invalidates the line around it.
uint32_t load_shared(ConstByteView view, uint64_t offset) {
  const ConstByteView word = view.subview(offset, 4);
  return __atomic_load_n(reinterpret_cast<const uint32_t*>(word.data()), __ATOMIC_ACQUIRE);
}
void store_shared(ByteView view, uint64_t offset, uint32_t value) {
  const ByteView word = view.subview(offset, 4);
  __atomic_store_n(reinterpret_cast<uint32_t*>(word.data()), value, __ATOMIC_RELEASE);
}

bool in_fenced_range(uint32_t reg, uint32_t dwords) {
  return reg >= kFencedRangeFirst && dwords <= kFencedRangeCount && reg - kFencedRangeFirst <= kFencedRangeCount - dwords;
}

}  // namespace

adreno_cs::Generation cs_generation(const ChipConfig& chip) {
  return has_bv_pipe(chip) ? adreno_cs::Generation::A7xx : adreno_cs::Generation::A6xx;
}

// ------------------------------------------------------------------------------------------------------------------- fenced writes

FencedWrite write_wptr(AdrenoGmuRegisterMap& map, const ChipConfig& chip, driver::ITimeSource& time, uint32_t wptr) {
  const adreno_gmu::PowerControl power = has_gmu(chip) ? adreno_gmu::PowerControl::Gmu : adreno_gmu::PowerControl::Wrapper;
  return adreno_gmu::fenced_write(map, power, time, reg::gpu::kCpRbWptr, wptr, adreno_gmu::kFenceDroppedWrite);
}

FencedWrite write_context_switch(AdrenoGmuRegisterMap& map, const ChipConfig& chip, driver::ITimeSource& time, uint32_t reg, uint32_t value) {
  if (!in_fenced_range(reg, 1)) [[unlikely]] return FencedWrite::Lost;
  const adreno_gmu::PowerControl power = has_gmu(chip) ? adreno_gmu::PowerControl::Gmu : adreno_gmu::PowerControl::Wrapper;
  return adreno_gmu::fenced_write(map, power, time, reg, value, adreno_gmu::kFenceDroppedContextSwitch);
}

FencedWrite write_context_switch64(AdrenoGmuRegisterMap& map, const ChipConfig& chip, driver::ITimeSource& time, uint32_t reg, uint64_t value) {
  if (!in_fenced_range(reg, 2)) [[unlikely]] return FencedWrite::Lost;
  const adreno_gmu::PowerControl power = has_gmu(chip) ? adreno_gmu::PowerControl::Gmu : adreno_gmu::PowerControl::Wrapper;
  return adreno_gmu::fenced_write64(map, power, time, reg, value, adreno_gmu::kFenceDroppedContextSwitch);
}

bool wait_gmu_active(AdrenoGmuRegisterMap& map, const ChipConfig& chip, driver::ITimeSource& time) {
  if (!has_gmu(chip)) return true;
  return map.gmu_poll(map.set().rpmh_power_state, kRpmhPowerStateMask, kRpmhPowerStateActive, time, kWakeTimeoutUs, kWakePollUs);
}

// ------------------------------------------------------------------------------------------------------------------- kernel buffers

bool AdrenoA7xxKernelBuffers::allocate_slot(adreno_gmu::IAdrenoGmuGpuMemory& memory, Slot& slot, uint64_t record_bytes) {
  if (!memory.allocate_writable(kRingBytes, true, &slot.ring_buffer)) [[unlikely]] return false;
  slot.ring_buffer.host.fill(0);
  if (!memory.allocate_writable(4096, true, &slot.memptrs_buffer)) [[unlikely]] return false;
  slot.memptrs_buffer.host.fill(0);
  if (!slot.ring.attach(slot.ring_buffer.host, slot.ring_buffer.gpu_address)) [[unlikely]] return false;
  if (!slot.memptrs.attach(slot.memptrs_buffer.host.first(adreno_cs::kMemptrsBytes), slot.memptrs_buffer.gpu_address)) [[unlikely]] return false;
  if (record_bytes != 0) {
    if (!memory.allocate_writable(record_bytes, true, &slot.record)) [[unlikely]] return false;
    slot.record.host.fill(0);
    if (!memory.allocate_read_only(kSmmuInfoBytes, &slot.smmu_info)) [[unlikely]] return false;
    slot.smmu_info.host.fill(0);
  }
  return true;
}

void AdrenoA7xxKernelBuffers::release_slot(adreno_gmu::IAdrenoGmuGpuMemory& memory, Slot& slot) {
  GpuBuffer* buffers[] = {&slot.ring_buffer, &slot.memptrs_buffer, &slot.record, &slot.smmu_info};
  for (GpuBuffer* buffer : buffers) {
    if (buffer->gpu_address != 0) memory.release(*buffer);
    *buffer = GpuBuffer{};
  }
  slot.ring = adreno_cs::Ring();
  slot.memptrs = adreno_cs::Memptrs();
}

AdrenoA7xxKernelBuffers::Status AdrenoA7xxKernelBuffers::allocate(adreno_gmu::IAdrenoGmuGpuMemory& memory, const ChipConfig& chip, uint32_t rings) {
  if (allocated() || rings == 0 || rings > kMaxRings) [[unlikely]] return Status::BadInput;
  if (rings > 1 && (!has_quirk(chip, kQuirkPreemption) || chip.preempt_record_kib == 0)) [[unlikely]] return Status::BadInput;
  const uint64_t record_bytes = rings > 1 ? uint64_t{chip.preempt_record_kib} * 1024 : 0;
  bool ok = memory.allocate_writable(kShadowBytes, true, &shadow_);
  if (ok) shadow_.host.fill(0);
  for (uint32_t i = 0; ok && i < rings; ++i) ok = allocate_slot(memory, slots_[i], record_bytes);
  if (ok && rings > 1) {
    uint32_t words[adreno_cs::kKernelPostambleDwords];
    ok = adreno_cs::build_kernel_postamble(reg::gpu::kRbbmPerfctrSramInitCmd, reg::gpu::kRbbmPerfctrSramInitStatus, false, words) &&
         memory.allocate_read_only(sizeof(words), &postamble_);
    if (ok) {
      for (uint32_t i = 0; i < adreno_cs::kKernelPostambleDwords; ++i) store_shared(postamble_.host, uint64_t{i} * 4, words[i]);
      driver::dma_clean(postamble_.host);
    }
  }
  if (ok && has_gmu(chip)) ok = power_up_list_.allocate(memory) == adreno_gmu::AdrenoGmuPowerUpList::Status::Ok;
  if (!ok) [[unlikely]] {
    release(memory);   // walks every slot, whatever was reached
    return Status::NoMemory;
  }
  rings_ = rings;
  return Status::Ok;
}

void AdrenoA7xxKernelBuffers::release(adreno_gmu::IAdrenoGmuGpuMemory& memory) {
  for (Slot& slot : slots_) release_slot(memory, slot);
  if (shadow_.gpu_address != 0) memory.release(shadow_);
  if (postamble_.gpu_address != 0) memory.release(postamble_);
  shadow_ = GpuBuffer{};
  postamble_ = GpuBuffer{};
  power_up_list_.release(memory);
  rings_ = 0;
}

uint32_t AdrenoA7xxKernelBuffers::shadow_rptr(uint32_t index) const {
  const ConstByteView word = ConstByteView(shadow_.host).subview(uint64_t{index} * 4, 4);
  driver::dma_invalidate(word);
  return load_shared(word, 0);
}

uint32_t AdrenoA7xxKernelBuffers::bv_rptr(uint32_t index) {
  adreno_cs::Memptrs& m = slots_[index].memptrs;
  m.invalidate();
  return m.bv_rptr();
}

void AdrenoA7xxKernelBuffers::reset_rings() {
  for (uint32_t i = 0; i < rings_; ++i) {
    Slot& slot = slots_[i];
    slot.ring.reset();
    slot.ring_buffer.host.fill(0);
    slot.memptrs_buffer.host.fill(0);
    driver::dma_clean(slot.ring_buffer.host);
    slot.memptrs.clean();
  }
  shadow_.host.fill(0);
  driver::dma_clean(shadow_.host);
}

bool AdrenoA7xxKernelBuffers::reset_preemption_records(uint64_t global_ttbr0) {
  if (!preemption()) [[unlikely]] return false;
  for (uint32_t i = 0; i < rings_; ++i) {
    Slot& slot = slots_[i];
    adreno_cs::PreemptRecordInit init;
    init.cntl = kRbCntlValue;
    init.rptr_shadow = shadow_address(i);
    init.ring_base = slot.ring.gpu_address();
    init.counter = 0;
    init.bv_rptr_shadow = slot.memptrs.address_of(adreno_cs::kMemptrsBvRptr);
    if (!adreno_cs::write_preempt_record(adreno_cs::Generation::A7xx, slot.record.host, init)) [[unlikely]] return false;
    slot.smmu_info.host.fill(0);
    if (!adreno_cs::write_smmu_info(slot.smmu_info.host, global_ttbr0, adreno_cs::kSmmuInfoInitialAsid, 0, 0)) [[unlikely]] return false;
    driver::dma_clean(slot.record.host.first(adreno_cs::kA6xxRecordHeaderBytes));
    driver::dma_clean(slot.smmu_info.host);
  }
  return true;
}

void AdrenoA7xxKernelBuffers::prepare_switch(uint32_t index, uint64_t ttbr0, uint32_t asid, uint32_t context_idr, uint32_t wptr) {
  Slot& slot = slots_[index];
  store_shared(slot.smmu_info.host, kSmmuInfoTtbr0, static_cast<uint32_t>(ttbr0));
  store_shared(slot.smmu_info.host, kSmmuInfoTtbr0 + 4, static_cast<uint32_t>(ttbr0 >> 32));
  store_shared(slot.smmu_info.host, kSmmuInfoAsid, asid);
  store_shared(slot.smmu_info.host, kSmmuInfoContextIdr, context_idr);
  store_shared(slot.record.host, kRecordWptr, wptr);
  driver::dma_clean(slot.smmu_info.host.first(adreno_cs::kSmmuInfoHeaderBytes));
  driver::dma_clean(slot.record.host.first(adreno_cs::kA6xxRecordHeaderBytes));
}

// ------------------------------------------------------------------------------------------------------------------- idle

const char* idle_status_name(IdleStatus status) {
  switch (status) {
    case IdleStatus::Idle: return "idle";
    case IdleStatus::RingNotDrained: return "ring not drained";
    case IdleStatus::Busy: return "busy";
  }
  return "unknown";
}

bool gpu_idle(AdrenoGmuRegisterMap& map, const ChipConfig& chip) {
  const bool rbbm_idle = (map.gpu_read(reg::gpu::kRbbmStatus) & ~kRbbmStatusCpAhbBusyCxMaster) == 0;
  const bool no_hang = (map.gpu_read(reg::gpu::kRbbmInt0Status) & kIrqHangDetect) == 0;
  const bool gmu_idle =
      !has_gmu(chip) || reg::gmu::kGpuGmuAoGpuCxBusyStatus_Gpubusyignahb.take(map.gmu_read(reg::gmu::kGpuGmuAoGpuCxBusyStatus)) == 0;
  return rbbm_idle & no_hang & gmu_idle;
}

IdleStatus wait_for_idle(AdrenoGmuRegisterMap& map, const ChipConfig& chip, AdrenoA7xxKernelBuffers& buffers, uint32_t index, uint32_t wptr,
                         driver::ITimeSource& time) {
  const bool bv = has_bv_pipe(chip);
  const bool drained = driver::IRegisterSpace::poll(time, kIdleTimeoutUs, kIdlePollUs, [&] {
    return buffers.shadow_rptr(index) == wptr && (!bv || buffers.bv_rptr(index) == wptr);
  });
  if (!drained) [[unlikely]] return IdleStatus::RingNotDrained;
  if (!driver::IRegisterSpace::poll(time, kIdleTimeoutUs, kIdlePollUs, [&] { return gpu_idle(map, chip); })) [[unlikely]] return IdleStatus::Busy;
  return IdleStatus::Idle;
}

// ------------------------------------------------------------------------------------------------------------------- CP start

namespace {

class ShadowRptr final : public adreno_cs::IRptrReader {
 public:
  ShadowRptr(AdrenoA7xxKernelBuffers& buffers, uint32_t index) : buffers_(buffers), index_(index) {}
  uint32_t read_rptr() override { return buffers_.shadow_rptr(index_); }

 private:
  AdrenoA7xxKernelBuffers& buffers_;
  uint32_t index_;
};

}  // namespace

RingWrite write_to_ring(AdrenoGmuRegisterMap& map, const ChipConfig& chip, AdrenoA7xxKernelBuffers& buffers, uint32_t index,
                        ArrayView<const uint32_t> stream, driver::ITimeSource& time, uint32_t* wptr_out) {
  ShadowRptr rptr(buffers, index);
  adreno_cs::Ring& ring = buffers.ring(index);
  if (ring.write_stream(cs_generation(chip), stream, rptr, time) != adreno_cs::RingStatus::Ok) [[unlikely]] return RingWrite::Stream;
  const uint32_t wptr = ring.commit();
  if (wptr_out) *wptr_out = wptr;
  if (!adreno_gmu::succeeded(write_wptr(map, chip, time, wptr))) [[unlikely]] return RingWrite::Doorbell;
  return RingWrite::Ok;
}

bool build_cp_init_stream(const ChipConfig& chip, const adreno_gmu::ChipInfo& gmu_chip, uint64_t power_up_list, adreno_cs::StreamWriter& out) {
  adreno_gmu::CpPayload me_init;
  if (has_bv_pipe(chip)) {
    adreno_gmu::CpPayload thread;
    if (!adreno_gmu::build_cp_thread_control_for_init(gmu_chip, &thread)) [[unlikely]] return false;
    if (!adreno_gmu::build_cp_me_init(gmu_chip, power_up_list, &me_init)) [[unlikely]] return false;
    out.packet(adreno_cs::op::kCpThreadControl, thread.view());
  } else {
    if (!adreno_gmu::build_cp_me_init(gmu_chip, 0, &me_init)) [[unlikely]] return false;
  }
  out.packet(adreno_cs::op::kCpMeInit, me_init.view());
  return out.ok();
}

const char* cp_start_error_name(CpStartError error) {
  switch (error) {
    case CpStartError::None: return "ok";
    case CpStartError::BadInput: return "bad input";
    case CpStartError::Ring: return "ring control";
    case CpStartError::Preemption: return "preemption records";
    case CpStartError::PowerUpList: return "power-up list";
    case CpStartError::OutOfMemory: return "out of memory";
    case CpStartError::Stream: return "ring full";
    case CpStartError::Doorbell: return "WPTR write lost at the GMU fence";
    case CpStartError::NotIdle: return "CP not idle";
    case CpStartError::Zap: return "no zap-shader decision";
  }
  return "unknown";
}

CpStartReport run_cp_start(AdrenoGmuRegisterMap& map, const CpStartInput& input, driver::ITimeSource& time, allocators::IAllocator& allocator) {
  using namespace reg::gpu;
  CpStartReport report;
  if (!input.chip || !input.gmu_chip || !input.buffers || !input.buffers->allocated() || input.sqe_address == 0 || !input.zap) [[unlikely]]
    return report;
  const ChipConfig& chip = *input.chip;
  AdrenoA7xxKernelBuffers& buffers = *input.buffers;
  const bool a7xx = has_bv_pipe(chip);
  const bool preemption = a7xx && buffers.preemption();
  auto fail = [&](CpStartError error, uint32_t step) {
    report.error = error;
    report.step = step;
    if (step > 38) {
      map.gpu_write(kCpSqeCntl, adreno_gmu::kSqeHalt);
      report.sqe_halted = true;
    }
    return report;
  };

  uint32_t rb_cntl = 0;
  if (!adreno_cs::rb_cntl_value(kRingBytes, kRptrBlockBytes, true, &rb_cntl) || rb_cntl != kRbCntlValue) [[unlikely]]
    return fail(CpStartError::Ring, 34);
  buffers.reset_rings();

  // Steps 32-36.
  map.gpu_write64(kCpSqeInstrBase, input.sqe_address);
  map.gpu_write64(kCpRbBase, buffers.ring(0).gpu_address());
  map.gpu_write(kCpRbCntl, rb_cntl);
  map.gpu_write64(kCpRbRptrAddr, buffers.shadow_address(0));
  if (a7xx) map.gpu_write64(kCpBvRbRptrAddr, buffers.memptrs(0).address_of(adreno_cs::kMemptrsBvRptr));

  // Step 37: preemption hardware init.
  if (preemption) {
    if (!buffers.reset_preemption_records(input.global_ttbr0)) [[unlikely]] return fail(CpStartError::Preemption, 37);
    map.gpu_write64(kCpContextSwitchSmmuInfo, 0);
    map.gpu_write(kRbContextSwitchGmemSaveRestoreEnable, 1);
  }

  // Step 38.
  map.gpu_write(kCpSqeCntl, adreno_gmu::kSqeStart);

  // Step 39: the power-up list (filled the first time after boot; later calls keep it).
  if (a7xx) {
    report.list = buffers.power_up_list().fill(map, *input.gmu_chip);
    if (report.list != adreno_gmu::AdrenoGmuPowerUpList::Status::Ok) [[unlikely]] return fail(CpStartError::PowerUpList, 39);
  }

  // Step 40: CP init on ring 0, then wait for idle.
  {
    List<uint32_t> stream(allocator);
    adreno_cs::StreamWriter out(cs_generation(chip), stream);
    if (!build_cp_init_stream(chip, *input.gmu_chip, a7xx ? buffers.power_up_list().gpu_address() : 0, out)) [[unlikely]]
      return fail(CpStartError::OutOfMemory, 40);
    uint32_t wptr = 0;
    const RingWrite written = write_to_ring(map, chip, buffers, 0, stream.view(), time, &wptr);
    if (written != RingWrite::Ok) [[unlikely]] return fail(written == RingWrite::Stream ? CpStartError::Stream : CpStartError::Doorbell, 40);
    report.idle = wait_for_idle(map, chip, buffers, 0, wptr, time);
    if (report.idle != IdleStatus::Idle) [[unlikely]] return fail(CpStartError::NotIdle, 40);
  }

  // Step 41: leave secure mode (the aperture was asked for in step 31, so the zap object is not given the secure world again).
  switch (input.zap->secure_mode(map, nullptr)) {
    case adreno_gmu::AdrenoGmuZap::Action::EmitSecureMode: {
      List<uint32_t> stream(allocator);
      adreno_cs::StreamWriter out(cs_generation(chip), stream);
      adreno_gmu::CpPayload payload;
      adreno_gmu::build_cp_set_secure_mode(&payload);
      out.packet(adreno_cs::op::kCpSetSecureMode, payload.view());
      if (!out.ok()) [[unlikely]] return fail(CpStartError::OutOfMemory, 41);
      uint32_t wptr = 0;
      const RingWrite written = write_to_ring(map, chip, buffers, 0, stream.view(), time, &wptr);
      if (written != RingWrite::Ok) [[unlikely]] return fail(written == RingWrite::Stream ? CpStartError::Stream : CpStartError::Doorbell, 41);
      report.idle = wait_for_idle(map, chip, buffers, 0, wptr, time);
      if (report.idle != IdleStatus::Idle) [[unlikely]] return fail(CpStartError::NotIdle, 41);
      report.secure_mode_left = true;
      break;
    }
    case adreno_gmu::AdrenoGmuZap::Action::Done: break;
    case adreno_gmu::AdrenoGmuZap::Action::Abort: return fail(CpStartError::Zap, 41);
  }

  // Step 42: preemption start (ring 0), then the fenced WPTR write.
  if (preemption) {
    List<uint32_t> stream(allocator);
    adreno_cs::StreamWriter out(adreno_cs::Generation::A7xx, stream);
    adreno_cs::PreemptStart start;
    start.generation = adreno_cs::Generation::A7xx;
    start.preempt_record = buffers.record_address(0);
    start.kernel_postamble = buffers.postamble_address();
    adreno_cs::emit_preemption_start(out, start);
    if (!out.ok()) [[unlikely]] return fail(CpStartError::OutOfMemory, 42);
    const RingWrite written = write_to_ring(map, chip, buffers, 0, stream.view(), time);
    if (written != RingWrite::Ok) [[unlikely]] return fail(written == RingWrite::Stream ? CpStartError::Stream : CpStartError::Doorbell, 42);
    report.preemption_started = true;
  }
  report.error = CpStartError::None;
  return report;
}

}  // namespace hardware::adreno_a7xx
