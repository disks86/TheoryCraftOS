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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxCp.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxPackets.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsInit.hpp"

namespace hardware::adreno_a5xx {

namespace {

using adreno_cs::StreamWriter;
constexpr adreno_cs::Generation kGen = adreno_cs::Generation::A5xx;

// The idle test of section 7: RBBM_STATUS has no busy bit but HI_BUSY, and no MISC_HANG_DETECT is pending.
class A5xxIdleTest final : public adreno_cs::ICpIdleTest {
 public:
  explicit A5xxIdleTest(driver::IRegisterSpace& gpu) : gpu_(gpu) {}
  bool idle() override {
    return (gpu_.read32(reg::byte(reg::kRbbmStatus)) & ~kRbbmStatusHiBusy) == 0 &&
           (gpu_.read32(reg::byte(reg::kRbbmInt0Status)) & kMiscHangDetect) == 0;
  }

 private:
  driver::IRegisterSpace& gpu_;
};

}  // namespace

const char* cp_status_name(CpStatus status) {
  switch (status) {
    case CpStatus::Ok: return "ok";
    case CpStatus::Stream: return "ring stream failed";
    case CpStatus::RingNotIdle: return "ring did not drain";
    case CpStatus::Busy: return "GPU did not go idle";
    case CpStatus::GpmuLoad: return "GPMU microcode load did not complete";
    case CpStatus::ZapFailed: return "zap shader failed";
    case CpStatus::ZapRetry: return "secure monitor not ready";
    case CpStatus::NotCurrent: return "ring is not the current one";
  }
  return "unknown";
}

adreno_cs::IRptrReader& AdrenoA5xxCp::rptr_reader(uint32_t ring) {
  if (rings_.has_shadow()) return rings_.shadow_reader(ring);
  return mmio_rptr_;
}

uint32_t AdrenoA5xxCp::read_rptr(uint32_t ring) { return rptr_reader(ring).read_rptr(); }

void AdrenoA5xxCp::write_wptr(uint32_t wptr) {
  __atomic_thread_fence(__ATOMIC_SEQ_CST);   // the ring contents reach memory before the doorbell
  gpu_.write32(reg::byte(reg::kCpRbWptr), wptr);
}

void AdrenoA5xxCp::kick_current() { write_wptr(rings_.ring(current_).committed()); }

CpStatus AdrenoA5xxCp::write(uint32_t ring, ArrayView<const uint32_t> stream) {
  if (ring >= rings_.count()) [[unlikely]] return CpStatus::Stream;
  const adreno_cs::RingStatus s = rings_.ring(ring).write_stream(kGen, stream, rptr_reader(ring), time_);
  return s == adreno_cs::RingStatus::Ok ? CpStatus::Ok : CpStatus::Stream;
}

CpStatus AdrenoA5xxCp::flush(uint32_t ring, bool where_am_i, uint32_t* wptr) {
  if (ring >= rings_.count()) [[unlikely]] return CpStatus::Stream;
  if (where_am_i && rings_.has_shadow()) {
    const uint64_t shadow = rings_.shadow_address(ring);
    const uint32_t packet[3] = {adreno_cs::pkt7(op::kCpWhereAmI, 2), static_cast<uint32_t>(shadow), static_cast<uint32_t>(shadow >> 32)};
    if (rings_.ring(ring).write_packet(ArrayView<const uint32_t>(packet, 3), rptr_reader(ring), time_) != adreno_cs::RingStatus::Ok) [[unlikely]]
      return CpStatus::Stream;
  }
  // The read pointer to wait on (section 7 "Wait for idle", section 10 "Rings"): the shadow when this flush made the CP write it, else
  // CP_RB_RPTR, which always holds the active ring's read pointer (after a yield the shadow is stale).
  shadow_valid_[ring] = where_am_i && rings_.has_shadow();
  const uint32_t value = rings_.ring(ring).commit();
  if (wptr) *wptr = value;
  if (ring == current_ && !switching_) write_wptr(value);
  return CpStatus::Ok;
}

CpStatus AdrenoA5xxCp::wait_idle(uint32_t ring) {
  if (ring != current_) [[unlikely]] return CpStatus::NotCurrent;
  A5xxIdleTest test(gpu_);
  adreno_cs::IRptrReader& rptr = shadow_valid_[ring] ? rings_.shadow_reader(ring) : static_cast<adreno_cs::IRptrReader&>(mmio_rptr_);
  switch (adreno_cs::wait_idle(rptr, rings_.ring(ring).committed(), test, time_)) {
    case adreno_cs::IdleStatus::Idle: return CpStatus::Ok;
    case adreno_cs::IdleStatus::RingNotDrained: return CpStatus::RingNotIdle;
    case adreno_cs::IdleStatus::Busy: return CpStatus::Busy;
  }
  return CpStatus::Busy;
}

CpStatus AdrenoA5xxCp::run(uint32_t ring, ArrayView<const uint32_t> stream, bool where_am_i) {
  CpStatus s = write(ring, stream);
  if (s == CpStatus::Ok) s = flush(ring, where_am_i);
  if (s == CpStatus::Ok) s = wait_idle(ring);
  return s;
}

bool AdrenoA5xxCp::run_gpmu_load(uint64_t ib_address, uint32_t ib_dwords) {
  List<uint32_t> words(allocator_);
  StreamWriter out(kGen, words);
  write_gpmu_load_stream(out, ib_address, ib_dwords);
  if (!out.ok()) [[unlikely]] return false;
  return run(0, words.view()) == CpStatus::Ok;
}

CpStatus AdrenoA5xxCp::start(const CpStart& params, GpmuResult* gpmu) {
  current_ = 0;
  switching_ = false;
  for (bool& valid : shadow_valid_) valid = false;
  // 26: software ring state; with more than one ring also the records' CPU fields (31). The fence clamp of section 10: a memptrs fence ahead of
  // the last submitted seqno is corrupt and is reset to it.
  rings_.reset_for_init();
  for (uint32_t i = 0; i < rings_.count(); ++i) {
    adreno_cs::Memptrs& m = rings_.memptrs(i);
    m.invalidate();
    if (adreno_cs::fence_before(params.last_fence[i], m.fence())) {
      m.set_fence(params.last_fence[i]);
      m.clean();
    }
  }
  // 28: microcode; 29: ring 0; 30: the shadow.
  gpu_.write64_split(reg::byte(reg::kCpMeInstrBaseLo), params.pm4_address);
  gpu_.write64_split(reg::byte(reg::kCpPfpInstrBaseLo), params.pfp_address);
  gpu_.write64_split(reg::byte(reg::kCpRbBase), rings_.ring(0).gpu_address());
  gpu_.write32(reg::byte(reg::kCpRbCntl), kRbCntl);
  if (rings_.has_shadow()) gpu_.write64_split(reg::byte(reg::kCpRbRptrAddr), rings_.shadow_address(0));
  // 31: no page-table switch on preemption.
  if (rings_.preemption()) gpu_.write64_split(reg::byte(reg::kCpContextSwitchSmmuInfoLo), 0);
  // 32, 33.
  gpu_.write32(reg::byte(reg::kRbbmInt0Mask), kInterruptMask);
  gpu_.write32(reg::byte(reg::kCpPfpMeCntl), 0);

  List<uint32_t> words(allocator_);
  // 34: CP_ME_INIT on ring 0, then idle.
  {
    StreamWriter out(kGen, words);
    adreno_cs::MeInitParams me;
    me.chip_id = chip_.chip_ids[0];
    adreno_cs::write_me_init(out, me);
    if (!out.ok()) [[unlikely]] return CpStatus::Stream;
    const CpStatus s = run(0, words.view());
    if (s != CpStatus::Ok) [[unlikely]] return s;
  }
  // 35: GPMU power init.
  if (chip_.has_gpmu()) {
    const GpmuResult r = gpmu_power_init(gpu_, chip_, params.agc, params.gpmu, *this, time_);
    if (gpmu) *gpmu = r;
    if (r.status == GpmuStatus::LoadFailed) [[unlikely]] return CpStatus::GpmuLoad;
  }
  // 36: A530 STAT_EVENT.
  if (chip_.has(quirk::kStatEvent)) {
    words.clear();
    StreamWriter out(kGen, words);
    out.packet(op::kCpEventWrite, {kStatEventA530});
    if (!out.ok()) [[unlikely]] return CpStatus::Stream;
    const CpStatus s = run(0, words.view());
    if (s != CpStatus::Ok) [[unlikely]] return s;
  }
  // 37: leave secure mode.
  const adreno_cs::ZapResult zap = params.zap_step ? params.zap_step->zap_step() : params.zap;
  switch (adreno_cs::secure_exit(kGen, zap)) {
    case adreno_cs::SecureExit::SetSecureMode0: {
      words.clear();
      StreamWriter out(kGen, words);
      out.packet(op::kCpSetSecureMode, {0});
      if (!out.ok()) [[unlikely]] return CpStatus::Stream;
      const CpStatus s = run(0, words.view());
      if (s != CpStatus::Ok) [[unlikely]] return s;
      break;
    }
    case adreno_cs::SecureExit::TrustCntlZero:
      gpu_.write32(reg::byte(reg::kRbbmSecvidTrustCntl), 0);
      break;
    case adreno_cs::SecureExit::RetryLater:
      return CpStatus::ZapRetry;
    case adreno_cs::SecureExit::NotNeeded:
      break;
    case adreno_cs::SecureExit::Fail:
      return CpStatus::ZapFailed;
  }
  // 38: preemption start ("Preemption start" of section 7): ring 0 made yieldable.
  if (rings_.preemption()) {
    words.clear();
    StreamWriter out(kGen, words);
    out.packet(op::kCpSetProtectedMode, {0});
    out.write_register64(reg::kCpContextSwitchSaveAddrLo, rings_.record_address(0));
    out.packet(op::kCpSetProtectedMode, {1});
    out.packet(op::kCpPreemptEnableGlobal, {0});
    out.packet(op::kCpPreemptEnableLocal, {1});
    out.packet(op::kCpYieldEnable, {1});
    out.packet(op::kCpContextSwitchYield, {0, 0, 1, 1});
    if (!out.ok()) [[unlikely]] return CpStatus::Stream;
    const CpStatus s = run(0, words.view(), false);   // no CP_WHERE_AM_I after a yield
    if (s != CpStatus::Ok) [[unlikely]] return s;
  }
  return CpStatus::Ok;
}

}  // namespace hardware::adreno_a5xx
