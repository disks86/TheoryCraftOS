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

// What the display needs to know about the memory behind it (docs/Hardware/Intel/DisplaySkylakeAndLater.md 12.9.2, 12.9.4):
//
//   - the DRAM information: memory type, populated channels, symmetric population, 16 Gb DIMMs, QGV and PSF point counts
//       version 9/10: the MCHBAR channel registers (SKL_MAD_*, Broxton/Gemini Lake BXT_D_CR_DRP0_DUNIT) through the BAR 0 mirror
//       version 11-13: pcode 0xD "read global info" (and, on 11, the DIMM registers for the 16 Gb rule); DG2 reads nothing
//       version 14+: MTL_MEM_SS_INFO_GLOBAL
//   - the QGV points (memory clock and DRAM timings per SAGV operating point) and the Alder Lake-S+ PSF points
//   - the watermark latency table (pcode 0x6 on 9-13, MTL_LATENCY_* on 14+) with the adjustments of 12.9.2
//   - the SAGV block time
//
// Everything here is read once at initialisation; the decoders are pure functions of the register values, so the tests feed them
// every field combination. Not synchronised (initialisation only); the pcode object serialises its own mailbox.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklDbuf.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklPcode.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklPlatform.hpp"

namespace hardware::intel_display_skl {

enum class [[nodiscard]] MemoryStatus : uint8_t {
  Ok,
  NotSupported,        // the part has no such information (DG2's DRAM, QGV points below version 11)
  PcodeFailed,         // a pcode read failed; pcode_status() says how
  Undecodable,         // a register value the tables do not cover (unknown memory type, a QGV point with a zero clock)
  OutOfRange,          // more points than the hardware interface can name
  DeviceNotAnswering,  // a register read all-ones
};
const char* memory_status_name(MemoryStatus status);

// One DIMM of a version 9 / 11 channel register.
struct DimmInfo {
  uint16_t size_gbit = 0;   // the whole DIMM, in Gb (0: no DIMM)
  uint8_t width = 0;        // device width: 8, 16 or 32 (0: no DIMM or an undefined code)
  uint8_t ranks = 0;        // 1 or 2 (version 9), 1 to 4 (version 11)
  constexpr bool present() const { return size_gbit != 0; }
  // Devices per DIMM = ranks x 64 / width; the device size decides the "16 Gb DIMM" rule.
  constexpr uint32_t devices() const { return width ? uint32_t(ranks) * 64u / width : 0u; }
  constexpr bool is_16gb() const { return devices() != 0 && size_gbit / devices() >= 16u; }
  constexpr bool operator==(const DimmInfo&) const = default;
};
struct ChannelInfo {
  DimmInfo l, s;            // the "L" and "S" DIMMs of the register
  uint8_t ranks = 0;        // 2 if either DIMM has 2 ranks or both have 1, else 1; 0 when not populated
  bool is_16gb = false;
  constexpr bool populated() const { return l.present() || s.present(); }
  constexpr bool operator==(const ChannelInfo&) const = default;
};
// SKL_MAD_DIMM_CH0/CH1 decoded with the field layout of the version (9 or 11).
[[nodiscard]] ChannelInfo decode_mad_dimm(uint8_t version, uint32_t value);
// SKL_MAD_INTER_CHANNEL [1:0] (version 9 except Broxton/Gemini Lake).
[[nodiscard]] DramType decode_mad_inter_channel(uint32_t value);
// The pcode "global info" type field (12.9.4 table; version 11 has its own numbering). Unknown for a code the table lacks.
[[nodiscard]] DramType decode_pcode_dram_type(uint8_t version, uint32_t field);
// MTL_MEM_SS_INFO_GLOBAL [3:0] (version 14+): the version 12 numbering plus 8 GDDR and 9 GDDR with ECC.
[[nodiscard]] DramType decode_mtl_dram_type(uint32_t field);

// One Broxton / Gemini Lake DUNIT register (BXT_D_CR_DRP0_DUNIT(n)).
struct DunitInfo {
  bool present = false;     // the register did not read 0xFFFFFFFF
  uint8_t ranks = 0;        // 1 (field 1), 2 (field 3), 0 for another code
  uint8_t width = 0;        // 8 << field
  uint8_t device_gbit = 0;  // size per device: 4, 6, 8, 12, 16 Gb (0 for another code)
  DramType type = DramType::Unknown;
};
[[nodiscard]] DunitInfo decode_bxt_dunit(uint32_t value);

struct DramInfo {
  DramType type = DramType::Unknown;
  uint8_t channels = 0;          // populated channels (version 35: a field value of 15 means 16, Wa_16030862157)
  bool symmetric = false;        // both channels decode identically and channel 0's S DIMM is absent or equal to its L DIMM
  bool has_16gb_dimms = false;   // the 12.9.2 latency adjustment (Skylake class and version 11)
  bool ecc_impacts_bandwidth = false;   // version 35: MTL_MEM_SS_INFO_GLOBAL [12]
  uint8_t qgv_points = 0;        // version 11+
  uint8_t psf_points = 0;        // version 12-13 (Alder Lake-S and later report them)
  bool valid = false;            // false for DG2 (no DRAM information: its bandwidth table is fixed)
};

// A SAGV operating point.
struct QgvPoint {
  uint16_t dclk_mhz = 0;         // round(ratio x 100 / 6)
  uint16_t t_rp = 0, t_rcd = 0, t_rdpre = 0, t_ras = 0;
  uint16_t t_rc = 0;             // tRP + tRAS
  constexpr bool operator==(const QgvPoint&) const = default;
};
inline constexpr uint32_t kMaxQgvPoints = 16;   // the 4-bit point count of version 14+
inline constexpr uint32_t kMaxPcodeQgvPoints = 8;   // the 8-bit mask of the pcode restriction (versions 11-13)
inline constexpr uint32_t kMaxPsfPoints = 3;

// dclk_MHz from a ratio in 16.666 MHz steps.
constexpr uint16_t qgv_dclk_mhz(uint32_t ratio) { return uint16_t((ratio * 100u + 3u) / 6u); }
// A PSF point's bandwidth (MB/s) from its clock ratio: round(64 x clk x 100 / 6).
constexpr uint32_t psf_bandwidth_mbs(uint32_t clk) { return (64u * clk * 100u + 3u) / 6u; }
// The pcode reply words of a QGV point (version 11-13) and the MTL_MEM_SS_INFO_QGV_POINT LOW/HIGH registers (14+).
[[nodiscard]] QgvPoint decode_pcode_qgv_point(uint32_t data0, uint32_t data1);
[[nodiscard]] QgvPoint decode_mtl_qgv_point(uint32_t low, uint32_t high);
// DG1's single point from the MCHBAR registers SA_PERF_STATUS, MC_BIOS_DATA, CH0_CR_TC_PRE (low and high).
[[nodiscard]] QgvPoint decode_dg1_qgv_point(uint32_t perf_status, uint32_t bios_data, uint32_t tc_pre_low, uint32_t tc_pre_high);

// The watermark latency table in microseconds, after the adjustments of 12.9.2 (applied by finish_latency()).
struct WmLatency {
  uint16_t us[8] = {};
  uint8_t levels = 0;            // wm_levels()
  // The highest non-zero latency at or above level `from` (package C-state latency, 12.9.6); 0 if none.
  [[nodiscard]] uint16_t max_from(uint8_t from) const;
};
// The hardware SAGV watermark registers (PLANE_WM_SAGV 0x70258, PLANE_WM_SAGV_TRANS 0x7025C) exist on integrated parts of version 13
// and later; they take the addresses of levels 6 and 7 of PLANE_WM, so those parts have six levels.
constexpr bool wm_has_hw_sagv_wm(const DisplayInfo& info) { return info.version >= 13 && !info.discrete; }
// The levels the part has: 6 with the hardware SAGV registers, else 8 (discrete 14+ parts read six latencies; 6 and 7 stay 0).
constexpr uint8_t wm_levels(const DisplayInfo& info) { return wm_has_hw_sagv_wm(info) ? 6 : 8; }
// The read latency 12.9.2 adds when level 0 reads 0: 2 µs on 9-11, 3 on 12-13, 6 on 14+.
constexpr uint16_t wm_read_latency_us(const DisplayInfo& info) { return info.version >= 14 ? 6 : info.version >= 12 ? 3 : 2; }
// The adjustments of 12.9.2 in their order (DG2 x2; 35: level 0 forced to 0; a zero level zeroes the levels above it; monotonic;
// the read latency if level 0 is 0; +1 µs with 16 Gb DIMMs on Skylake, Kaby/Coffee/Comet Lake and version 11).
void finish_latency(const DisplayInfo& info, const DramInfo& dram, WmLatency* table);

class IntelDisplaySklMemory {
 public:
  // The MCHBAR mirror in BAR 0 (12.9.4).
  static constexpr uint32_t kMadInterChannel = 0x145000, kMadDimmCh0 = 0x14500C, kMadDimmCh1 = 0x145010;
  static constexpr uint32_t bxt_dunit(uint32_t n) { return 0x141000u + 0x200u * (n - 8u); }
  // DG1's QGV point (mchbar_regs.h offsets of the reference; the document names the registers only).
  static constexpr uint32_t kDg1SaPerfStatus = 0x145918, kDg1McBiosData = 0x145E04, kDg1TcPreLow = 0x144000, kDg1TcPreHigh = 0x144004;

  IntelDisplaySklMemory(driver::IRegisterSpace& registers, IntelDisplaySklPcode& pcode, const DisplayInfo& info)
      : r_(registers), pcode_(pcode), info_(info) {}

  // The DRAM information of the version. DG2: Ok with valid = false.
  [[nodiscard]] MemoryStatus read_dram(DramInfo* out);
  // The QGV points (version 11+; DG1 from MCHBAR, one point). `count` is the DRAM information's point count; DG2 NotSupported.
  [[nodiscard]] MemoryStatus read_qgv_points(uint8_t count, QgvPoint (&points)[kMaxQgvPoints]);
  // The PSF points' clock ratios (pcode sub-command 2, one byte per point, up to 3).
  [[nodiscard]] MemoryStatus read_psf_points(uint8_t count, uint8_t (&clocks)[kMaxPsfPoints]);
  // The raw latency table (pcode on 9-13, MTL_LATENCY_* on 14+), before finish_latency().
  [[nodiscard]] MemoryStatus read_latency(WmLatency* out);
  // The SAGV block time (12.9.4): 30 µs on 9/10, 10 on 11, pcode 0x23 on 12/13, MTL_LATENCY_SAGV on 14+; 0 = no SAGV
  // (Broxton and Gemini Lake have none).
  [[nodiscard]] MemoryStatus read_sagv_block_time(uint16_t* out_us);

  PcodeStatus pcode_status() const { return last_pcode_; }

 private:
  MemoryStatus read_dimm_registers(ChannelInfo* ch0, ChannelInfo* ch1);
  MemoryStatus pcode_read(uint32_t mbox, uint32_t* data0, uint32_t* data1);

  driver::IRegisterSpace& r_;
  IntelDisplaySklPcode& pcode_;
  DisplayInfo info_;
  PcodeStatus last_pcode_ = PcodeStatus::Ok;
};

}  // namespace hardware::intel_display_skl
