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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV50Tesla/Nv50Ram.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosGpio.hpp"

namespace hardware::nv_nv50 {

namespace vb = nv_vbios;
namespace mf = nv_memfifo;
using S = Nv50RamStatus;
using T = vb::NvVbiosTableStatus;

namespace {

// 15.6, the GDDR3 code tables: index = CL - 5 (5-17) and WR - 4 (4-13); -1 = no code.
constexpr int8_t kClLow[13] = {5, -1, 7, 0, 1, 2, 3, 8, 9, 6, -1, -1, -1};
constexpr int8_t kClHigh[13] = {-1, -1, -1, -1, -1, 2, 3, 4, 5, 6, 7, 0, 1};
constexpr int8_t kWr[10] = {0, 2, 3, 4, 5, 6, 7, 0, 1, 1};

int cl_code(int cl, bool high) {
  const uint32_t i = static_cast<uint32_t>(cl - 5);
  return i < 13 ? (high ? kClHigh[i] : kClLow[i]) : -1;
}
int wr_code(int wr) {
  const uint32_t i = static_cast<uint32_t>(wr - 4);
  return i < 10 ? kWr[i] : -1;
}

bool byte_ok(int v) { return v >= 0 && v <= 0xff; }

uint32_t pack(int b3, int b2, int b1, int b0) {
  return static_cast<uint32_t>(b3 & 0xff) << 24 | static_cast<uint32_t>(b2 & 0xff) << 16 | static_cast<uint32_t>(b1 & 0xff) << 8 |
         static_cast<uint32_t>(b0 & 0xff);
}

}  // namespace

const char* nv50_ram_status_name(Nv50RamStatus status) {
  switch (status) {
    case S::Ok: return "ok";
    case S::Unsupported: return "memory reclock: not supported on this board";
    case S::NotFound: return "memory reclock: no performance entry for the clock";
    case S::BadTable: return "memory reclock: VBIOS table unreadable";
    case S::BadTiming: return "memory reclock: timing values out of range";
    case S::NoSolution: return "memory reclock: no MPLL coefficients";
    case S::BadArgument: return "memory reclock: bad argument";
    case S::ScriptFailed: return "memory reclock: HWSQ script failed";
    case S::ScriptTooLong: return "memory reclock: script longer than the sequencer holds";
    case S::Timeout: return "memory reclock: HWSQ timeout";
    case S::DeviceLost: return "memory reclock: device lost";
  }
  return "?";
}

bool nv50_ram_timings(uint16_t chipset, mf::NvMemFifoRamType type, const vb::NvVbiosTiming10* timing, bool gt200_bit,
                      const uint32_t (&current)[9], Nv50RamTimings* out) {
  const bool gddr3 = type == mf::NvMemFifoRamType::Gddr3;
  if (!gddr3 && type != mf::NvMemFifoRamType::Ddr2) [[unlikely]] return false;
  Nv50RamTimings r;
  for (uint32_t i = 0; i < 9; ++i) r.word[i] = current[i];
  if (timing == nullptr) {
    // No timing entry: the words stay; the mode registers take CL = T3 bits 7:0 + 1 and CWL, WR derived from them.
    r.cl = static_cast<int>(current[3] & 0xff) + 1;
    r.cwl = gddr3 ? static_cast<int>(current[2] >> 24) + 1 : r.cl - 1;
    r.wr = static_cast<int>((current[1] >> 24) & 0xff) - 1 - r.cwl;
    *out = r;
    return true;
  }
  const vb::NvVbiosTiming10& t = *timing;
  const int cl = t.cl, wr = t.t_wr, wtr = t.t_wtr;
  // A timing entry without CWL: CL - 1 for DDR2, the present T2 bits 31:24 + 1 for GDDR3.
  const int cwl = t.cwl != 0 ? t.cwl : (gddr3 ? static_cast<int>(current[2] >> 24) + 1 : cl - 1);
  if (cl < 4 || cwl < 1 || cwl > cl + 3) [[unlikely]] return false;
  const bool gt200 = chipset == 0xa0;
  const int bit = gt200 && gt200_bit ? 1 : 0;
  const int u = gt200 ? 0x19 + bit : 0x16;
  const int unk18 = t.unk18 > 1 ? t.unk18 : 1;
  const int rcd = t.t_rcd_read > t.t_rcd_write ? t.t_rcd_read : t.t_rcd_write;
  const int fields[] = {wr + 1 + cwl, wtr + 1 + cwl, 3 + cl - cwl, cwl - 1, u - 2 + cl, cl - 1, cl + (gddr3 ? 2 : 3),
                        0x2b + cl - cwl, 0x2e + cl - cwl, 0x2d + cl - cwl + bit, 0x2f + cl - cwl, cl - (gddr3 ? 2 : 4)};
  for (const int f : fields) {
    if (!byte_ok(f)) [[unlikely]] return false;
  }
  r.word[0] = pack(t.t_rp, t.t_ras, t.t_rfc, t.t_rc);
  r.word[1] = pack(wr + 1 + cwl, unk18, wtr + 1 + cwl, 3 + cl - cwl);
  r.word[2] = pack(cwl - 1, t.t_rrd, t.t_rcd_write, t.t_rcd_read);
  r.word[3] = pack(u - 2 + cl, u, cl - 1, cl - 1);
  r.word[4] = (current[4] & 0xffff0000u) | uint32_t{t.unk13} << 8 | t.unk13;
  r.word[5] = pack(t.t_rfc, rcd, cl + (gddr3 ? 2 : 3), t.t_rp);
  if (gt200) {
    r.word[6] = static_cast<uint32_t>(0x2d + cl - cwl + bit) << 16 | static_cast<uint32_t>(cwl) << 8 | static_cast<uint32_t>(0x2f + cl - cwl);
  } else {
    const int w = cwl - 2 > 1 ? cwl - 2 : 1;
    r.word[6] = static_cast<uint32_t>(0x2b + cl - cwl) << 16 | static_cast<uint32_t>(w) << 8 | static_cast<uint32_t>(0x2e + cl - cwl);
  }
  r.word[7] = (current[7] & ~0x00ff0000u) | static_cast<uint32_t>(cl - 1) << 16;
  r.word[8] = (current[8] & ~0xffu) | static_cast<uint32_t>(cl - (gddr3 ? 2 : 4));
  r.cl = cl;
  r.cwl = cwl;
  r.wr = wr;
  *out = r;
  return true;
}

bool nv50_gddr3_mode_registers(int cl, int cwl, int wr, int odt, uint8_t ron, bool dll, uint32_t (&mr)[3]) {
  const int clc = cl_code(cl, (mr[2] & 1u) != 0);
  const int wrc = wr_code(wr);
  if (clc < 0 || wrc < 0 || cwl < 1 || cwl > 7) [[unlikely]] return false;
  const uint32_t odt_bits = odt < 0 ? (mr[1] >> 2) & 3u : static_cast<uint32_t>(odt) & 3u;
  uint32_t mr0 = mr[0] & ~0xf74u;
  mr0 |= static_cast<uint32_t>(cwl & 7) << 9;
  mr0 |= static_cast<uint32_t>(clc & 7) << 4;
  mr0 |= static_cast<uint32_t>(clc & 8) >> 1;
  uint32_t mr1 = mr[1] & ~0x3fcu;
  mr1 |= odt_bits << 2;
  mr1 |= uint32_t{ron & 3u} << 8;
  mr1 |= static_cast<uint32_t>(wrc & 3) << 4;
  mr1 |= static_cast<uint32_t>(wrc & 4) << 5;
  mr1 |= dll ? 0u : 1u << 6;
  mr[0] = mr0;
  mr[1] = mr1;
  return true;
}

uint8_t nv50_ram_vblank_event(driver::IRegisterSpace& bar0) {
  const uint32_t enabled = bar0.read32(kRamHeadEnable);
  if (enabled == 0xffffffffu) [[unlikely]] return 0xff;
  uint64_t largest = 0;
  uint8_t event = 0xff;
  for (uint32_t head = 0; head < 2; ++head) {
    if ((enabled & (2u << (8 * head))) == 0) continue;
    const uint32_t mode = bar0.read32(kRamHeadMode + kRamHeadStride * head);
    const uint64_t pixels = uint64_t{mode & 0xffffu} * (mode >> 16);
    if (pixels > largest) {
      largest = pixels;
      event = head == 0 ? kHwsqEventHead0Vblank : kHwsqEventHead1Vblank;
    }
  }
  return event;
}

Nv50RamStatus nv50_ram_plan(const Nv50Chip& chip, driver::IRegisterSpace& bar0, mf::NvMemFifoRamType type, const Nv50RamBios& bios,
                            uint32_t target_khz, Nv50RamPlan* plan) {
  if (plan == nullptr || target_khz == 0 || bios.rom == nullptr) [[unlikely]] return S::BadArgument;
  // GT215 family: the MEMX script (I4b). MCP7x / MCP89: no MPLL of this kind. Only GDDR3 (the mode-register calculation).
  if (chip.clocks != Nv50ClockFamily::Nv50 || chip.integrated) [[unlikely]] return S::Unsupported;
  if (type != mf::NvMemFifoRamType::Gddr3) [[unlikely]] return S::Unsupported;
  if (bios.perf.table == 0) [[unlikely]] return S::NotFound;
  // Perf versions 0x30-0x3f carry the RAM configuration sub-entries the VideoBios unit reads; 0x25-0x2f boards are a gap (status file).
  if (bios.perf.bmp_form || bios.perf.version < 0x30 || bios.perf.version > 0x3f) [[unlikely]] return S::Unsupported;
  if (bar0.read32(kBoot0) == 0xffffffffu) [[unlikely]] return S::DeviceLost;
  const vb::NvVbiosRom& rom = *bios.rom;
  Nv50RamPlan p;
  p.target_khz = target_khz;
  // Step 1: the first entry whose memory clock is at least the target (unused entries passed over).
  bool found = false;
  for (uint32_t i = 0; i < bios.perf.entry_count && !found; ++i) {
    vb::NvVbiosPerfEntry e;
    const T s = vb::read_perf_entry(rom, bios.perf, i, chip.chipset, &e);
    if (s == T::Absent) continue;
    if (s != T::Ok) [[unlikely]] return S::BadTable;
    if (e.memory_khz < target_khz) continue;
    p.perf_index = i;
    p.perf_memory_khz = e.memory_khz;
    found = true;
  }
  if (!found) return S::NotFound;
  if (vb::read_perf_ramcfg(rom, bios.perf, p.perf_index, bios.ramcfg, &p.ramcfg) != T::Ok) [[unlikely]] return S::BadTable;
  p.map_16_20 = p.ramcfg.has_perf_flags && (p.ramcfg.perf_16 & 0x20) != 0;
  p.map_16_40 = p.ramcfg.has_perf_flags && (p.ramcfg.perf_16 & 0x40) != 0;
  p.map_17_02 = p.ramcfg.has_perf_flags && (p.ramcfg.perf_17 & 0x02) != 0;
  p.dll_off = p.ramcfg.dll_off();
  p.fbvddq = p.ramcfg.fbvddq();
  // The timing entry the RAM configuration names (0xff: none).
  const uint8_t timing_index = p.ramcfg.timing_index();
  if (timing_index != 0xff && bios.has_timing_table) {
    vb::NvVbiosTimingEntry t;
    const T s = vb::read_timing_entry(rom, bios.timing, timing_index, &t);
    if (s == T::Ok && t.version == 0x10) {
      p.has_timing = true;
      p.timing = t.v10;
    } else if (s != T::Absent) [[unlikely]] {
      return S::BadTable;
    }
  }
  p.odt = p.has_timing && p.timing.odt != 0;
  uint32_t current[9];
  for (uint32_t i = 0; i < 9; ++i) current[i] = bar0.read32(kRamTiming0 + 4 * i);
  if (!nv50_ram_timings(chip.chipset, type, p.has_timing ? &p.timing : nullptr, p.map_16_40, current, &p.timings)) [[unlikely]] {
    return S::BadTiming;
  }
  uint32_t mr[3] = {bar0.read32(kRamMr0), bar0.read32(kRamMr1), bar0.read32(kRamMr2)};
  const uint8_t ron = static_cast<uint8_t>((p.ramcfg.byte(0x03) & 0x10u) >> 3);
  if (!nv50_gddr3_mode_registers(p.timings.cl, p.timings.cwl, p.timings.wr, p.has_timing ? p.timing.odt : -1, ron, !p.dll_off, mr))
      [[unlikely]] {
    return S::BadTiming;
  }
  p.mr0 = mr[0];
  p.mr1 = mr[1];
  // The MPLL, single stage, for the target clock.
  p.mpll = nv50_pll_search(bios.mpll, bios.mpll_ref_khz, target_khz);
  if (p.mpll.khz == 0 || p.mpll.n > 0xff || p.mpll.m > 0xff || p.mpll.p > 7) [[unlikely]] return S::NoSolution;
  p.mpll_word = (target_khz <= kRamSlowMpllKhz ? 0x90000000u : 0x80000000u) | (bios.mpll.p_bias & 7u) << 19 | p.mpll.p << 22 |
                p.mpll.p << 16;
  p.vblank_event = nv50_ram_vblank_event(bar0);
  *plan = p;
  return S::Ok;
}

namespace {

// Builds steps 2-12 into one script, tracking every register the script read-modify-writes.
class RamScript {
 public:
  RamScript(const Nv50Chip& chip, driver::IRegisterSpace& bar0, const Nv50RamBios& bios, const Nv50RamPlan& plan, Nv50HwsqScript& s)
      : chip_(chip), bar0_(bar0), bios_(bios), plan_(plan), s_(s) {}

  bool track(uint32_t reg) {
    uint32_t v = 0;
    if (s_.shadow(reg, &v)) return true;
    return s_.track(reg, bar0_.read32(reg));
  }

  // The ODT / FBVDDQ line of the GPIO table driven to `state` (no line for the function: nothing).
  bool gpio(uint8_t function, bool state) {
    if (bios_.gpio == nullptr || bios_.rom == nullptr) return true;
    vb::NvVbiosGpioEntry e;
    bool found = false;
    for (uint32_t i = 0; i < bios_.gpio->entry_count && i < 0x100 && !found; ++i) {
      if (vb::read_gpio_entry(*bios_.rom, *bios_.gpio, static_cast<uint8_t>(i), &e) != T::Ok) continue;
      found = e.function == function;
    }
    if (!found) return true;
    if (e.line >= 32) [[unlikely]] return false;
    const uint32_t reg = vb::kGpioNv50Drive[e.line >> 3];
    const uint32_t shift = (e.line & 7u) * 4u;
    if (!track(reg)) [[unlikely]] return false;
    uint32_t value = 0;
    (void)s_.shadow(reg, &value);
    bool v = state;
    if ((value & (8u << shift)) != 0) v = !v;
    if ((e.log[1] & 1u) == 0) v = !v;
    const uint32_t bits = (uint32_t{v} | 2u) << shift;
    if ((value & (3u << shift)) == bits) return true;   // already driven so
    s_.mask(reg, 3u << shift, bits);
    s_.wait_us(20);
    return true;
  }

  [[nodiscard]] bool build() {
    const Nv50RamPlan& p = plan_;
    const bool upto_g96 = chip_.chipset <= 0x96;
    const vb::NvVbiosRamcfgEntry& rc = p.ramcfg;
    const bool rc_03_01 = rc.bits(0x03, 0x01) != 0, rc_03_02 = rc.bits(0x03, 0x02) != 0, rc_03_08 = rc.bits(0x03, 0x08) != 0;
    const bool rc_04_02 = rc.bits(0x04, 0x02) != 0, rc_04_04 = rc.bits(0x04, 0x04) != 0, rc_04_20 = rc.bits(0x04, 0x20) != 0;
    constexpr uint32_t kTracked[] = {0x100710u, 0x100714u, 0x100718u, 0x10071cu, 0x100200u, 0x10021cu, 0x10053cu, kClkMaster, kPllM,
                                     kRamMpllCoef, kRamMr0, kRamMr1};
    for (const uint32_t reg : kTracked) {
      if (!track(reg)) [[unlikely]] return false;
    }
    for (uint32_t i = 0; i < 9; ++i) {
      if (!track(kRamTiming0 + 4 * i)) [[unlikely]] return false;
    }
    // Step 2.
    if (upto_g96 && !rc_03_02) s_.mask(0x100710, 0x200, 0);
    s_.mask(0x100200, 0x800, 0);
    // Step 3: vblank on the largest head (section 12), the display's fetch held, PFIFO frozen, memory paused.
    if (p.vblank_event != 0xff) {
      s_.wait_event(p.vblank_event, 0);
      s_.wait_event(p.vblank_event, 1);
    }
    s_.write(kRamDisplayFetch, 0x3300);
    s_.write(kFifoFreeze, 1);
    s_.wait_us(8);
    s_.pause_memory();
    s_.wait_us(2);
    // Step 4.
    if (p.odt && !gpio(kRamGpioOdt, true)) [[unlikely]] return false;
    // Step 5.
    s_.write(kRamPrecharge, 1);
    s_.write(kRamRefresh, 1);
    s_.write(kRamRefresh, 1);
    s_.write(kRamAutoRefresh, 0);
    s_.write(kRamSelfRefresh, 1);
    // Step 6: the MPLL.
    s_.mask(kClkMaster, 0xc000c000u, 0x0000c000u);
    s_.mask(kPllM, 0x00004200u, 0x00000200u | uint32_t{p.map_16_40} << 14);
    s_.mask(kRamMpllCoef, 0x0000ffffu, p.mpll.n << 8 | p.mpll.m);
    s_.mask(kPllM, 0x91ff0000u, p.mpll_word);
    if (chip_.chipset >= 0x92) s_.write(kRamG92Unk, p.target_khz <= kRamSlowMpllKhz ? 0x10u : 0u);
    if (!gpio(kRamGpioFbvddq, !p.fbvddq)) [[unlikely]] return false;
    s_.wait_us(96);
    // Step 7.
    s_.mask(kPllM, 0x00002200u, 0x00002000u);
    s_.write(kRamSelfRefresh, 0);
    s_.write(kRamPrecharge, 1);
    s_.write(kRamAutoRefresh, 0x80000000u);
    s_.wait_us(12);
    // Step 8: MR1 then MR0, written even if unchanged; the timings in the order of 15.6.
    s_.write(kRamMr1, p.mr1);
    s_.write(kRamMr0, p.mr0);
    constexpr uint32_t kTimingOrder[] = {3u, 1u, 6u, 7u, 8u, 0u, 2u, 4u, 5u};
    for (const uint32_t i : kTimingOrder) s_.mask(kRamTiming0 + 4 * i, 0xffffffffu, p.timings.word[i]);
    // Step 9.
    if (!rc_03_02) s_.mask(0x10021c, 0x00010000u, 0);
    s_.mask(0x100200, 0x00001000u, uint32_t{!rc_04_02} << 12);
    uint32_t r710 = 0, r714 = 0, r718 = 0, r71c = 0;
    (void)s_.shadow(0x100710, &r710);
    (void)s_.shadow(0x100714, &r714);
    (void)s_.shadow(0x100718, &r718);
    (void)s_.shadow(0x10071c, &r71c);
    r710 &= ~0x100u;
    r714 &= ~0xf0000020u;
    r718 &= ~0x100u;
    r71c &= ~0x100u;
    if (upto_g96) {
      r710 &= ~0x6eu;
      r714 &= ~0x100u;
      r710 |= rc_03_08 ? 0u : 0x60u;
      r714 |= p.fbvddq ? 0u : 0x100u;
      r710 |= rc_04_04 ? 0x0eu : 0u;
    } else {
      r710 &= ~0x1u;
      r710 |= rc_03_08 ? 0u : 0x1u;
    }
    r71c |= rc_03_01 ? 0x100u : 0u;
    r710 |= rc_03_02 ? 0x100u : 0u;
    r714 |= rc_03_08 ? 0u : 0x20u;
    r714 |= rc_04_04 ? 0x70000000u : 0u;
    r718 |= rc_04_20 ? 0x100u : 0u;
    s_.mask(0x100714, 0xffffffffu, r714);
    s_.mask(0x10071c, 0xffffffffu, r71c);
    s_.mask(0x100718, 0xffffffffu, r718);
    s_.mask(0x100710, 0xffffffffu, r710);
    if (p.map_16_20) {
      s_.write(0x1005a0, uint32_t{rc.byte(0x07)} << 16 | uint32_t{rc.byte(0x06)} << 8 | rc.byte(0x05));
      s_.write(0x1005a4, uint32_t{rc.byte(0x09)} << 8 | rc.byte(0x08));
      s_.mask(0x10053c, 0x00001000u, 0);
    } else {
      s_.mask(0x10053c, 0x00001000u, 0x00001000u);
    }
    // "Write MR1 again": a masked write, which emits nothing when the register already holds the value (it does, from step 8).
    s_.mask(kRamMr1, 0xffffffffu, p.mr1);
    // Step 10.
    if (!p.odt && !gpio(kRamGpioOdt, false)) [[unlikely]] return false;
    if (!p.dll_off) {
      s_.mask(kRamMr0, 0x100u, 0x100u);
      s_.mask(kRamMr0, 0x100u, 0);
      s_.wait_us(24);
    }
    // Step 11.
    s_.resume_memory();
    s_.write(kRamDisplayFetch, 0x3330);
    s_.write(kFifoFreeze, 0);
    // Step 12.
    if (p.map_17_02) s_.mask(0x100200, 0x00000800u, 0x00000800u);
    if (!p.map_16_40) s_.mask(kPllM, 0x00004000u, 0);
    if (rc_03_02) s_.mask(0x10021c, 0x00010000u, 0x00010000u);
    if (upto_g96 && rc_03_02) s_.mask(0x100710, 0x00000200u, 0x00000200u);
    return true;
  }

 private:
  const Nv50Chip& chip_;
  driver::IRegisterSpace& bar0_;
  const Nv50RamBios& bios_;
  const Nv50RamPlan& plan_;
  Nv50HwsqScript& s_;
};

}  // namespace

Nv50RamStatus nv50_ram_script(const Nv50Chip& chip, driver::IRegisterSpace& bar0, const Nv50RamBios& bios, const Nv50RamPlan& plan,
                              Nv50HwsqScript* script) {
  if (script == nullptr || plan.target_khz == 0) [[unlikely]] return S::BadArgument;
  if (bar0.read32(kBoot0) == 0xffffffffu) [[unlikely]] return S::DeviceLost;
  *script = Nv50HwsqScript();
  RamScript builder(chip, bar0, bios, plan, *script);
  if (!builder.build()) [[unlikely]] return S::ScriptFailed;
  const Nv50HwsqStatus finished = script->finish();
  if (finished == Nv50HwsqStatus::TooLong) [[unlikely]] return S::ScriptTooLong;
  if (finished != Nv50HwsqStatus::Ok) [[unlikely]] return S::ScriptFailed;
  if (script->word_count() > chip.hwsq_max_words) [[unlikely]] return S::ScriptTooLong;
  return S::Ok;
}

Nv50RamStatus nv50_ram_set(const Nv50Chip& chip, driver::IRegisterSpace& bar0, driver::ITimeSource& time, mf::NvMemFifoRamType type,
                           const Nv50RamBios& bios, uint32_t target_khz, Nv50RamPlan* plan) {
  Nv50RamPlan p;
  Nv50RamStatus s = nv50_ram_plan(chip, bar0, type, bios, target_khz, &p);
  if (s != S::Ok) [[unlikely]] return s;
  if (plan != nullptr) *plan = p;
  // The script is 512 bytes at most: it lives in the caller's frame only as long as the run.
  Nv50HwsqScript script;
  s = nv50_ram_script(chip, bar0, bios, p, &script);
  if (s != S::Ok) [[unlikely]] return s;
  switch (nv50_hwsq_run(chip, bar0, time, script)) {
    case Nv50HwsqStatus::Ok: return S::Ok;
    case Nv50HwsqStatus::Timeout: return S::Timeout;
    case Nv50HwsqStatus::DeviceLost: return S::DeviceLost;
    case Nv50HwsqStatus::TooLong: return S::ScriptTooLong;
    case Nv50HwsqStatus::BadOperand: return S::ScriptFailed;
  }
  return S::ScriptFailed;
}

}  // namespace hardware::nv_nv50
