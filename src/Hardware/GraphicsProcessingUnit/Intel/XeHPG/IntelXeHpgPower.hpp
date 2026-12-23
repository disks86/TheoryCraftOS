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

// Power, clocks and thermal of the family (docs/Hardware/Intel/XeHPG.md 15.1, 15.2, 15.3, 15.5, 15.6):
//
//  - RC6 (15.1): the host's own programming (RC_IDLE_HYSTERSIS, RC_CONTROL) and its disable, or the hand-over to the GuC ("setup PC
//    GuC-RC", firmware control) through IXeHpgGucPc; the "in RC6 now" state of each GT; the residency counters through IntelMemRc6
//    (1.28 us units, wraps accumulated in software);
//  - frequency (15.2): the fused limits (RP0, RP1, RPn, RPe, RPa) and the current frequency of each GT in MHz, and SLPC on each GT: the
//    shared-data page, the RESET event, the wait for RUNNING (5 ms, then 1 s more), the frequency bounds with the efficient-frequency
//    rule, the strategy and power profile, then RC6 under firmware control; the soft limits read back through the task-state query;
//  - power gating (15.3): the hysteresis when the GuC does not manage power, POWERGATE_ENABLE per GT (render on the primary GT, media and
//    the per-VCS HCP / MFX bits on the GT that has the video engines), the domain status and which media slice an engine lives in;
//  - hardware monitoring of DG2 / ATS-M (15.6): power and energy units, the package power SKU, the energy counter (32 bits, accumulated),
//    package and local-memory temperatures, GT voltage, power limit 1 with its time window (read, and written with a read-modify-write of
//    bits 15:0), and the I1 current limit of the pcode power-setup command (15.5).
//
// GT registers go through the GT's IntelMemUncore (forcewake, the media GT's 0x380000 move for offsets below 0x40000); the MCHBAR mirror
// (0x140000 and up) and the 0x138xxx registers are plain BAR 0 offsets that the uncore leaves where they are.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemPcode.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemRc6.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgEngines.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_mem {
class IntelMemUncore;
}

namespace hardware::intel_xehpg {

// The GuC's host-to-GuC actions this file sends (owned by the GuC unit once it runs; a test double in the tests). `data` are the dwords
// after the action code. The GuC's answer in this unit's terms.
class IXeHpgGucPc {
 public:
  [[nodiscard]] virtual XeHpgStatus send_action(uint32_t action, ArrayView<const uint32_t> data) = 0;

 protected:
  ~IXeHpgGucPc() = default;
};

namespace power {
inline constexpr uint32_t kRcControl = 0xa090, kRcState = 0xa094, kRcIdleHysteresis = 0xa0ac;
inline constexpr uint32_t kRcHwEnable = 1u << 31, kRcTimeoutMode = 1u << 28, kRc6Enable = 1u << 18;
inline constexpr uint32_t kRcIdleHysteresisValue = 0x3b9aca;
inline constexpr uint32_t kMediaPgHysteresis = 0xa0c4, kRenderPgHysteresis = 0xa0c8, kPgHysteresisValue = 25;   // 1.28 us units
inline constexpr uint32_t kPowergateEnable = 0xa210, kPowergateStatus = 0xa2a0;
inline constexpr uint32_t kPgRender = 1u << 0, kPgMedia = 1u << 1;
inline constexpr uint32_t kGtCoreStatus = 0x138060, kMirrorTargetWp1 = 0xc60;
inline constexpr uint32_t kRpStateCap = 0x145998, kFreqInfoRec = 0x145ef0, kGtPerfStatus = 0x1381b4;
inline constexpr uint32_t kMtlRpStateCap = 0x138000, kMtlGtRpa = 0x138008, kMtlGtRpe = 0x13800c;
inline constexpr uint32_t kMtlMediaStateCap = 0x138020, kMtlMediaRpa = 0x138028, kMtlMediaRpe = 0x13802c;
// GuC actions and SLPC (GuCHuC.md 15.1, GuCHuC.Abi.md 6).
inline constexpr uint32_t kActionSlpcRequest = 0x3003, kActionSetupGucRc = 0x3004;
inline constexpr uint32_t kGucRcHost = 0, kGucRcFirmware = 1;
inline constexpr uint32_t kSlpcEventReset = 0, kSlpcEventQueryTaskState = 5, kSlpcEventParameterSet = 6;
inline constexpr uint32_t kSlpcParamMinFreq = 6, kSlpcParamMaxFreq = 7, kSlpcParamStrategies = 26, kSlpcParamPowerProfile = 27;
inline constexpr uint32_t kSlpcParamIgnoreEfficient = 28;
inline constexpr uint32_t kSlpcStrategyCompute = 1u << 0;
inline constexpr uint32_t kSlpcSharedBytes = 8192;
inline constexpr uint32_t kSlpcStateOffset = 4, kSlpcTaskFreqOffset = 128 + 4;
inline constexpr uint32_t kSlpcRunning = 3;
inline constexpr uint64_t kSlpcFirstWaitUs = 5'000, kSlpcSecondWaitUs = 1'000'000, kSlpcPollUs = 20;
// 15.6 (MCHBAR mirror).
inline constexpr uint32_t kPackagePowerSku = 0x145930, kPackagePowerSkuUnit = 0x145938, kPackageEnergyStatus = 0x14593c;
inline constexpr uint32_t kPackageTemperature = 0x145978, kPackageRaplLimit = 0x1459a0, kVramTemperature = 0x1382c0;
inline constexpr uint32_t kRaplLimitMask = 0x7FFF, kRaplEnable = 1u << 15;
}  // namespace power

// --- 15.1 RC6
// Host-controlled RC6 (no GuC power control), with GT forcewake held: RC_IDLE_HYSTERSIS = 0x3b9aca, then RC_CONTROL = HW enable | timeout
// mode | RC6 enable. NoWake / Dead from the GT.
[[nodiscard]] XeHpgStatus rc6_enable_host(intel_mem::IntelMemUncore& uncore);
// RC_CONTROL = 0 and RC_STATE = 0 (forcewake held).
[[nodiscard]] XeHpgStatus rc6_disable_host(intel_mem::IntelMemUncore& uncore);
// RC6 under the GuC: "setup PC GuC-RC" with firmware control (`firmware` true) or back to the host (false, before unload or suspend). The
// RC registers are not touched. The GuC's status otherwise.
[[nodiscard]] XeHpgStatus rc6_hand_to_guc(IXeHpgGucPc& guc, bool firmware);

enum class GtCState : uint8_t { C0 = 0, C6 = 3, Other = 0xFF };
// Whether the GT is in RC6 now: Meteor Lake bits 12:9 of MTL_MIRROR_TARGET_WP1 of the GT, DG2 GT_CORE_STATUS bits 2:0. `*raw` the field.
[[nodiscard]] XeHpgStatus gt_c_state(const XeHpgIdentity& identity, intel_mem::IntelMemUncore& uncore, GtCState* state, uint32_t* raw = nullptr);
// The residency counter of a GT in IntelMemRc6's terms: GT_GFX_RC6 for the primary GT, MTL_MEDIA_MC6 for the media GT.
intel_mem::Rc6Counter residency_counter(GtKind gt);

// --- 15.2 frequency
struct FrequencyLimits {
  uint32_t rp0_mhz = 0;   // maximum
  uint32_t rp1_mhz = 0;   // DG2 / ATS-M only (0 on Meteor Lake)
  uint32_t rpn_mhz = 0;   // minimum
  uint32_t rpe_mhz = 0;   // efficient
  uint32_t rpa_mhz = 0;   // achievable now
};
// MHz of a ratio in 50/3 MHz units, to the nearest MHz; MHz of a ratio in 50 MHz units.
constexpr uint32_t ratio_third_mhz(uint32_t raw) { return (raw * 50 + 1) / 3; }
constexpr uint32_t ratio_50_mhz(uint32_t raw) { return raw * 50; }
// The fused limits of a GT (`gt` names which: the Meteor Lake media GT has its own registers). Dead when every register reads all-ones;
// Invalid when RPn is above RP0; Unsupported for the media GT on DG2.
[[nodiscard]] XeHpgStatus read_frequency_limits(const XeHpgIdentity& identity, intel_mem::IntelMemUncore& uncore, GtKind gt, FrequencyLimits* out);
// The current frequency of a GT in MHz (0 while it is in RC6).
[[nodiscard]] XeHpgStatus current_frequency_mhz(const XeHpgIdentity& identity, intel_mem::IntelMemUncore& uncore, uint32_t* mhz);

enum class PowerProfile : uint8_t { Base = 0, PowerSaving = 1 };

// SLPC on one GT (15.2 and GuCHuC.md 15.1). `shared` is the CPU view of the shared-data buffer (at least 8 KiB, cache-line aligned),
// `shared_ggtt` its GGTT address. The object is used by one thread at a time (the GT's bring-up and its sysfs-like users take turns:
// every call takes the object's lock).
class XeHpgSlpc {
 public:
  XeHpgSlpc(IXeHpgGucPc& guc, intel_mem::IntelMemUncore& uncore, ByteView shared, uint32_t shared_ggtt, const FrequencyLimits& limits);
  XeHpgSlpc(const XeHpgSlpc&) = delete;
  XeHpgSlpc& operator=(const XeHpgSlpc&) = delete;

  // Steps 1 to 6 of 15.2: GT forcewake held, the shared data zeroed with its size, RESET with the GGTT address, the wait for RUNNING,
  // the bounds `min_mhz` / `max_mhz` (0: RPn / RP0), the compute strategy and `profile`, then RC6 under firmware control. BadArgument for a
  // buffer that is too small or bounds outside RPn..RP0 (or min above max); NoWake; Timeout when SLPC did not reach RUNNING (`state()`
  // tells which state it stayed in); Invalid when it reported its error state; the GuC's status for a refused request.
  [[nodiscard]] XeHpgStatus start(uint32_t min_mhz, uint32_t max_mhz, PowerProfile profile);
  // New bounds while SLPC runs: parameter 28 (ignore the efficient frequency) = 1 when the minimum is below RPe, else 0, then 6 and 7.
  // NotReady when SLPC is not running; BadArgument as for start().
  [[nodiscard]] XeHpgStatus set_limits(uint32_t min_mhz, uint32_t max_mhz);
  [[nodiscard]] XeHpgStatus set_power_profile(PowerProfile profile);
  // The GuC's soft limits now: the task-state query, then the `freq` word (unslice minimum and maximum, 50/3 MHz units).
  [[nodiscard]] XeHpgStatus soft_limits(uint32_t* min_mhz, uint32_t* max_mhz);
  // The global state in the shared data (0 not running, 1 initializing, 2 resetting, 3 running, 4 shutting down, 5 error).
  uint32_t state() const;
  bool running() const { return state() == power::kSlpcRunning; }

 private:
  [[nodiscard]] XeHpgStatus request(uint32_t event, ArrayView<const uint32_t> args);
  [[nodiscard]] XeHpgStatus set_parameter(uint32_t id, uint32_t value);
  [[nodiscard]] XeHpgStatus limits_locked(uint32_t min_mhz, uint32_t max_mhz);
  [[nodiscard]] bool wait_running(uint64_t timeout_us);
  uint32_t load32(uint32_t offset) const;
  void store32(uint32_t offset, uint32_t value);
  bool bounds_ok(uint32_t min_mhz, uint32_t max_mhz) const;

  IXeHpgGucPc& guc_;
  intel_mem::IntelMemUncore& uncore_;
  ByteView shared_;
  uint32_t shared_ggtt_;
  FrequencyLimits limits_;
  mutable kernel::Mutex mutex_;
};

// --- 15.3 power gating
// POWERGATE_ENABLE for a GT: render on the GT that has the render / compute engines, media plus HCP (bit 3 + 2n) and MFX (bit 4 + 2n) of
// each video engine n on the GT that has them.
uint32_t powergate_value(const XeHpgEngineList& engines);
// When the GuC does not manage power (`guc_manages` false): both hysteresis registers = 25 first. Then POWERGATE_ENABLE. NoWake / Dead.
[[nodiscard]] XeHpgStatus enable_power_gating(intel_mem::IntelMemUncore& uncore, const XeHpgEngineList& engines, bool guc_manages);
// POWERGATE_ENABLE = 0 (15.7 suspend step 3).
[[nodiscard]] XeHpgStatus disable_power_gating(intel_mem::IntelMemUncore& uncore);
struct PowergateStatus {
  bool render_awake = false;
  uint8_t media_slices_awake = 0;   // bit s: media slice s
  bool gsc_awake = false;
};
[[nodiscard]] XeHpgStatus read_powergate_status(intel_mem::IntelMemUncore& uncore, PowergateStatus* out);
// The media slice of a video engine: slice s holds VCS 2s, VCS 2s+1 and VECS s. False for other classes.
[[nodiscard]] bool media_slice_of(intel_mem::EngineClass engine_class, uint32_t instance, uint32_t* slice);

// --- 15.6 hardware monitoring (DG2, ATS-M) and the I1 limit of 15.5
struct HwmonUnits {
  uint8_t power_shift = 0;    // a power unit is 1 / 2^shift W
  uint8_t energy_shift = 0;   // J
  uint8_t time_shift = 0;     // s
};
struct PowerSku {
  uint64_t tdp_uw = 0, min_uw = 0, max_uw = 0;
  uint32_t max_window_raw = 0;   // bits 54:48 as read
};
struct PowerLimit {
  uint64_t limit_uw = 0;
  bool enabled = false;
  uint64_t window_ms = 0;
  uint32_t raw = 0;   // PACKAGE_RAPL_LIMIT as read
};
// The I1 limit of pcode power setup: bits 15:0 are 10.6 fixed point, data bit 31 selects watts (milliwatts below) or amperes (milliamps).
struct I1Limit {
  uint32_t milli = 0;
  bool watts = false;
};

class XeHpgHwmon {
 public:
  // `bar0` reaches the MCHBAR mirror and GT_PERF_STATUS (plain offsets, no forcewake); `pcode` the mailbox for the I1 limit (may be null).
  XeHpgHwmon(const XeHpgIdentity& identity, driver::IRegisterSpace& bar0, intel_mem::IntelMemPcode* pcode);
  XeHpgHwmon(const XeHpgHwmon&) = delete;
  XeHpgHwmon& operator=(const XeHpgHwmon&) = delete;

  // Unsupported on Meteor Lake / Arrow Lake (no GPU hardware monitoring there); Dead for an all-ones read; otherwise Ok. Every reader
  // returns the same Unsupported / Dead.
  [[nodiscard]] XeHpgStatus read_units(HwmonUnits* out);
  [[nodiscard]] XeHpgStatus read_power_sku(PowerSku* out);
  // The energy used since the first call, in microjoules: the 32-bit counter's differences accumulated (call more often than the counter
  // wraps). Thread-safe.
  [[nodiscard]] XeHpgStatus energy_uj(uint64_t* out);
  [[nodiscard]] XeHpgStatus package_temperature_mc(int32_t* out);   // millidegrees Celsius
  [[nodiscard]] XeHpgStatus vram_temperature_mc(int32_t* out);
  [[nodiscard]] XeHpgStatus gt_voltage_uv(uint32_t* out);           // GT_PERF_STATUS bits 10:0, 2.5 mV units
  [[nodiscard]] XeHpgStatus read_power_limit(PowerLimit* out);
  // Writes power limit 1 (microwatts, rounded down to a power unit) and its enable bit with a read-modify-write of bits 15:0; the time
  // window is left alone. BadArgument when the value does not fit 15 bits.
  [[nodiscard]] XeHpgStatus write_power_limit(uint64_t limit_uw, bool enable);
  // 15.5 power setup through pcode (subcommand 4 / 5). Unsupported without the mailbox or on the integrated parts; BadArgument for a
  // value that does not fit 10.6 fixed point in 16 bits; the mailbox's status otherwise.
  [[nodiscard]] XeHpgStatus read_i1(I1Limit* out);
  [[nodiscard]] XeHpgStatus write_i1(const I1Limit& limit);

  // Conversions of 15.6.
  static uint64_t power_uw(uint64_t value, uint8_t shift) { return (value * 1'000'000) >> shift; }
  static uint64_t energy_uj_of(uint64_t value, uint8_t shift) { return (value * 1'000'000) >> shift; }
  // ((4 | X) << Y) * 1000 >> (time unit + 2), X = bits 23:22, Y = bits 21:17 of the limit register.
  static uint64_t window_ms(uint32_t rapl, uint8_t time_shift);

 private:
  [[nodiscard]] XeHpgStatus supported() const;
  [[nodiscard]] XeHpgStatus read(uint32_t offset, uint32_t* value);

  XeHpgIdentity identity_;
  driver::IRegisterSpace& bar0_;
  intel_mem::IntelMemPcode* pcode_;
  kernel::Mutex mutex_;   // the energy accumulator and the limit read-modify-write
  bool energy_started_ = false;
  uint32_t energy_last_ = 0;
  uint64_t energy_ticks_ = 0;
};

}  // namespace hardware::intel_xehpg
