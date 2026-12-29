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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxHwInit.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuRgmu.hpp"

namespace hardware::adreno_a6xx {

namespace {

using adreno_gmu::AdrenoGmuRegisterMap;
using adreno_gmu::PowerControl;

// GPU_GMU_AO_GPU_CX_BUSY_STATUS and its GPUBUSYIGNAHB bit (AdrenoGmu.md 15.5 "GPU idle"; GMU dword offset in the GPU space).
constexpr uint32_t kGmuCxBusyStatus = 0x23b0c;
constexpr uint32_t kGmuGpuBusyIgnAhb = 1u << 23;

// Step 5, in the document's order.
constexpr uint32_t kAddrModeRegisters[] = {
    reg::gpu::kCpAddrModeCntl,  reg::gpu::kVscAddrModeCntl, reg::gpu::kGrasAddrModeCntl, reg::gpu::kRbAddrModeCntl,
    reg::gpu::kPcAddrModeCntl,  reg::gpu::kHlsqAddrModeCntl, reg::gpu::kVfdAddrModeCntl, reg::gpu::kVpcAddrModeCntl,
    reg::gpu::kUcheAddrModeCntl, reg::gpu::kSpAddrModeCntl,  reg::gpu::kTpl1AddrModeCntl, reg::gpu::kRbbmSecvidTsbAddrModeCntl,
};

// 7.6 item 8 (A612 with RGMU).
constexpr uint32_t kRbbmInt2Mask = 0x0003a;
constexpr uint32_t kRgmuGxRetention = 0x7fb;
constexpr uint32_t kRgmuInt2Mask = 0x10;   // CP IPC

constexpr uint64_t byte_of(uint32_t reg) { return uint64_t{reg} * 4; }

// Steps 5 to 28 (6 and 23 through AdrenoGmu).
HwInitError program_blocks(const HwInitInputs& in, HwInitReport& report) {
  using namespace reg::gpu;
  AdrenoGmuRegisterMap& map = *in.map;
  const ChipEntry& chip = *in.chip.entry;
  // 5.
  for (const uint32_t r : kAddrModeRegisters) map.gpu_write(r, 1);
  // 6. With Linux's CGC triple (section 15.4 step 2), on the AdrenoGmu catalog's lists.
  adreno_gmu::ChipInfo gmu = *in.chip.gmu;
  gmu.cgc = cgc_triple(chip);
  report.clock_gating = adreno_gmu::set_clock_gating(map, gmu, *in.time, true);
  // 7.
  if (is_a610_family(chip)) {
    for (const uint32_t r : {kGbifQsbSide0, kGbifQsbSide1, kGbifQsbSide2, kGbifQsbSide3}) map.gpu_write(r, kGbifQsbSideValue);
  }
  // 8, 9, 10.
  map.gpu_write(qos_register(chip) == QosRegister::Gbif ? kRbbmGbifClientQosCntl : kRbbmVbifClientQosCntl, kBusQos);
  if (chip.chip == Chip::A630) map.gpu_write(kVbifGateOffWrreqEn, kVbifGateOffWrreqValue);
  map.gpu_write(kRbbmPerfctrGpuBusyMasked, 0xffffffffu);
  // 11.
  map.gpu_write64(kUcheWriteRangeMax, kUcheTrapAddress + kUcheWriteRangeSpan);
  map.gpu_write64(kUcheTrapBase, kUcheTrapAddress);
  map.gpu_write64(kUcheWriteThruBase, kUcheTrapAddress);
  // 12.
  if (writes_uche_gmem_range(chip)) {
    map.gpu_write64(kUcheGmemRangeMin, kGmemShaderBase);
    map.gpu_write64(kUcheGmemRangeMax, kGmemShaderBase + chip.gmem_bytes - 1);
  }
  // 13, 14.
  map.gpu_write(kUcheFilterCntl, kUcheFilterValue);
  map.gpu_write(kUcheCacheWays, kUcheCacheWaysValue);
  const RoqThresholds roq = roq_thresholds(chip);
  map.gpu_write(kCpRoqThresholds2, roq.thresholds_2);
  map.gpu_write(kCpRoqThresholds1, roq.thresholds_1);
  // 15, 16, 17.
  if (is_a660_family(chip)) map.gpu_write(reg::gpu::kCpLpacProgFifoSize, kLpacProgFifoSize);
  const MemoryPool pool = memory_pool(chip);
  map.gpu_write(kCpMemPoolSize, pool.size);
  if (pool.has_debug_address) map.gpu_write(kCpMemPoolDbgAddr, pool.debug_address);
  if (chip.prim_fifo_threshold != 0) map.gpu_write(kPcDbgEcoCntl, chip.prim_fifo_threshold);
  // 18.
  map.gpu_write(kCpAhbCntl, 1);
  map.gpu_write(kRbbmPerfctrCntl, 1);
  map.gpu_write(kCpPerfctrCpSel, 0);   // PERF_CP_ALWAYS_COUNT
  // 7.6 item 8, KGSL's start of an A612 that runs its RGMU: GX block retention on (RBBM_BLOCK_GX_RETENTION_CNTL = 0x7fb; the RGMU's power-down
  // writes 0 again, AdrenoGmu rgmu_stop) and the CP IPC interrupt routed (RBBM_INT_2_MASK = 0x10). Neither register is in the Registers
  // companion; both offsets are section 7.6's.
  if (host_power(in.chip, in.power) == PowerControl::Rgmu) {
    map.gpu_write(adreno_gmu::rgmu_reg::kRbbmBlockGxRetentionCntl, kRgmuGxRetention);
    map.gpu_write(kRbbmInt2Mask, kRgmuInt2Mask);
  }
  // 19.
  write_ubwc(map.gpu(), *in.ubwc);
  // 20, 21, 22.
  map.gpu_write(kRbbmInterfaceHangIntCntl, kHangDetectEnable | hang_mask(chip));
  map.gpu_write(kUcheClientPf, kUcheClientPfValue);
  if (is_a650_family(chip)) {
    for (uint32_t i = 0; i < 5; ++i) map.gpu_write(kTpl1BicubicWeightsTable + i * kTpl1BicubicWeightsTableStride, kBicubicWeights[i]);
  }
  // 23.
  adreno_gmu::setup_busy_counter(map, *in.chip.gmu);
  // 24.
  if (!program_protect_table(map.gpu(), protect_table(chip))) [[unlikely]] return HwInitError::Protect;
  // 25.
  const OptionalValue chicken = cp_chicken_dbg(chip);
  if (chicken.write) map.gpu_write(kCpChickenDbg, chicken.value);
  if (is_a660_family(chip)) map.gpu_write(kRbbmGbifClientQosCntl, 0);
  // 26, 27, 28.
  const OptionalValue cmdq = uche_cmdq_config(chip);
  if (cmdq.write) map.gpu_write(kUcheCmdqConfig, cmdq.value);
  if (has_quirk(chip, kQuirkHwApriv)) map.gpu_write(kCpAprivCntl, kAprivValue);
  map.gpu_write(kRbbmInt0Mask, kInterruptMask);
  return HwInitError::None;
}

}  // namespace

PowerControl host_power(const ChipInfo& chip, PowerControl power) {
  // The a610 family is driven as Linux drives it (wrapper callbacks), except an A612 whose GMU node is an RGMU node: that one runs the RGMU
  // firmware as KGSL does (15.2 "RGMU"), with its OOB vote, fence and keep-alive.
  return is_a610_family(*chip.entry) && power != PowerControl::Rgmu ? PowerControl::Wrapper : power;
}

bool program_protect_table(driver::IRegisterSpace& gpu, const tables::ProtectTable& table) {
  using namespace reg::gpu;
  const uint64_t count = table.rows.size();
  if (count == 0 || table.slots > kProtectSlotsMax || count > table.slots) [[unlikely]] return false;
  gpu.write32(byte_of(kCpProtectCntl), kProtectCntl);
  for (uint32_t i = 0; i + 1 < count; ++i) {
    const uint32_t value = table.rows[i].value;
    if (value != 0) gpu.write32(byte_of(kCpProtect + i * kCpProtectStride), value);
  }
  gpu.write32(byte_of(kCpProtect + (table.slots - 1) * kCpProtectStride), table.rows[count - 1].value);
  return true;
}

bool AdrenoA6xxIdle::idle() {
  using namespace reg::gpu;
  if (gmu_ && (map_.gmu_read(kGmuCxBusyStatus) & kGmuGpuBusyIgnAhb) != 0) return false;
  if ((map_.gpu_read(kRbbmStatus) & ~kRbbmStatus_CpAhbBusyCxMaster.mask()) != 0) return false;
  return (map_.gpu_read(kRbbmInt0Status) & kIntHangDetect) == 0;
}

const char* hw_init_error_name(HwInitError error) {
  switch (error) {
    case HwInitError::None: return "none";
    case HwInitError::BadInputs: return "bad inputs";
    case HwInitError::Oob: return "GMU OOB vote";
    case HwInitError::Protect: return "CP protect table";
    case HwInitError::Cp: return "CP bring-up";
    case HwInitError::OobRelease: return "GMU OOB release";
  }
  return "unknown";
}

adreno_cs::RptrPolicy rptr_policy(const ChipEntry& chip, bool firmware_where_am_i) {
  return adreno_cs::rptr_policy(adreno_cs::Generation::A6xx, has_quirk(chip, kQuirkHwApriv), firmware_where_am_i);
}

adreno_cs::ZapResult zap_result(adreno_gmu::AdrenoGmuZap::State state) {
  switch (state) {
    case adreno_gmu::AdrenoGmuZap::State::Loaded: return adreno_cs::ZapResult::Loaded;
    case adreno_gmu::AdrenoGmuZap::State::None: return adreno_cs::ZapResult::NoNode;
    case adreno_gmu::AdrenoGmuZap::State::Unknown: return adreno_cs::ZapResult::PasUnavailable;
    case adreno_gmu::AdrenoGmuZap::State::Failed: return adreno_cs::ZapResult::Failed;
  }
  return adreno_cs::ZapResult::Failed;
}

HwInitReport hw_init(const HwInitInputs& in) {
  HwInitReport report;
  const bool complete = in.map && in.chip.entry && in.chip.gmu && in.ubwc && in.ring && in.memptrs && in.doorbell && in.rptr && in.idle &&
                        in.allocator && in.time;
  if (!complete) [[unlikely]] {
    report.error = HwInitError::BadInputs;
    return report;
  }
  const PowerControl power = host_power(in.chip, in.power);
  if (power != PowerControl::Wrapper && !in.oob) [[unlikely]] {
    report.error = HwInitError::BadInputs;
    return report;
  }
  AdrenoGmuRegisterMap& map = *in.map;
  // 1-4. The holi test is AdrenoGmu's: an A619 whose power control is the wrapper.
  const adreno_gmu::GpuInitBeginReport begin = adreno_gmu::begin_gpu_init(map, *in.chip.gmu, power, in.oob, *in.time);
  report.oob = begin.oob;
  report.sptprac_failed = begin.sptprac_failed;
  if (!begin.ok()) [[unlikely]] {
    report.error = HwInitError::Oob;
    return report;
  }
  // 5-28.
  report.error = program_blocks(in, report);
  if (report.error == HwInitError::None) {
    // 29. The aperture call (a failure is only logged).
    if (in.secure && in.secure->present()) report.aperture_failed = in.secure->set_gpu_aperture(0) != adreno_gmu::SecureStatus::Ok;
    // 29-37. Protect and APRIV are done above (steps 24 and 27), so the bring-up gets an empty table and no APRIV; it writes CP_PROTECT_CNTL
    // once more with the same value (status file, integration request R1).
    adreno_cs::CpBringUp cp;
    cp.generation = adreno_cs::Generation::A6xx;
    cp.has_apriv = false;
    cp.ring = in.ring;
    cp.memptrs = in.memptrs;
    cp.last_fence_issued = in.last_fence_issued;
    cp.last_fence_completed = in.last_fence_completed;
    cp.pm4_or_sqe_address = in.sqe_address;
    cp.rptr = rptr_policy(*in.chip.entry, in.firmware_where_am_i);
    cp.zap = in.zap;
    cp.secvid_trust_cntl = reg::gpu::kRbbmSecvidTrustCntl;
    report.cp = adreno_cs::bring_up_cp(map.gpu(), *in.allocator, cp, *in.doorbell, *in.rptr, *in.idle, *in.time);
    if (report.cp != adreno_cs::BringUpError::None) [[unlikely]] report.error = HwInitError::Cp;
  }
  // 38. Released whatever happened above.
  if (power != PowerControl::Wrapper) {
    adreno_gmu::GpuInitEndInput end_input;
    end_input.boot_slumber_held = in.boot_slumber_held;
    const adreno_gmu::GpuInitEndReport end = adreno_gmu::end_gpu_init(power, *in.oob, end_input);
    if (!end.ok() && report.error == HwInitError::None) [[unlikely]] {
      report.error = HwInitError::OobRelease;
      report.oob = end.gpu != adreno_gmu::OobStatus::Ok ? end.gpu : end.boot_slumber;
    }
  }
  return report;
}

}  // namespace hardware::adreno_a6xx
