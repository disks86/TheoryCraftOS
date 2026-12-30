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

#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Oa.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Commands.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Registers.hpp"
#include "ObjectContainer/List.hpp"

namespace hardware::intel_xe2 {

namespace {

constexpr Xe2OaFormatInfo kFormats[kOaFormatCount] = {
    {"MPEC8u64_B8_C8", OaFormatType::OamMpec, 1, 192, 0, 0},
    {"MPEC8u32_B8_C8", OaFormatType::OamMpec, 2, 128, 0, 0},
    {"PEC64u64", OaFormatType::Pec, 1, 576, 1, 0},
    {"PEC64u64_B8_C8", OaFormatType::Pec, 1, 640, 1, 1},
    {"PEC64u32", OaFormatType::Pec, 1, 320, 0, 0},
    {"PEC32u64_G1", OaFormatType::Pec, 5, 320, 1, 0},
    {"PEC32u32_G1", OaFormatType::Pec, 5, 192, 0, 0},
    {"PEC32u64_G2", OaFormatType::Pec, 6, 320, 1, 0},
    {"PEC32u32_G2", OaFormatType::Pec, 6, 192, 0, 0},
    {"PEC36u64_G1_32_G2_4", OaFormatType::Pec, 3, 320, 1, 0},
    {"PEC36u64_G1_4_G2_32", OaFormatType::Pec, 4, 320, 1, 0},
};

// 13.2.1: the register blocks.
constexpr Xe2OaRegisters kOagRegisters{reg::kOagOacontrol, reg::kOagOaDebug,   reg::kOagOastatus,     reg::kOagOaheadptr,
                                       reg::kOagOatailptr, reg::kOagOabuffer,  reg::kOagOaglbctxctrl, reg::kOagMmiotrigger};
constexpr Xe2OaRegisters kMertRegisters{reg::kOamertControl,     reg::kOamertDebug,  reg::kOamertStatus,
                                        reg::kOamertHeadPointer, reg::kOamertTailPointer, reg::kOamertBuffer,
                                        reg::kOamertContextControl, reg::kOamertMmioTrg};
constexpr Xe2OaRegisters oam_registers(uint32_t base) {
  return {static_cast<uint32_t>(base + reg::kOamControlOffset),     static_cast<uint32_t>(base + reg::kOamDebugOffset),
          static_cast<uint32_t>(base + reg::kOamStatusOffset),      static_cast<uint32_t>(base + reg::kOamHeadPointerOffset),
          static_cast<uint32_t>(base + reg::kOamTailPointerOffset), static_cast<uint32_t>(base + reg::kOamBufferOffset),
          static_cast<uint32_t>(base + reg::kOamContextControlOffset), static_cast<uint32_t>(base + reg::kOamMmioTrgOffset)};
}
constexpr uint32_t kOamBases[3] = {static_cast<uint32_t>(reg::kXeOamSagBaseAdj), static_cast<uint32_t>(reg::kXeOamScmi0BaseAdj),
                                   static_cast<uint32_t>(reg::kXeOamScmi1BaseAdj)};
static_assert(reg::kXeOamSagBaseAdj == reg::kXeOamSagBase + 0x380000 && reg::kXeOamScmi1BaseAdj == reg::kXeOamScmi1Base + 0x380000);

// 13.2.5, as inclusive (first, last) dword ranges.
struct Range {
  uint32_t first, last;
};
constexpr Range kAllowed[] = {
    {0xE458, 0xE458},     {0xE558, 0xE558},     {0xE658, 0xE658},     {0xE758, 0xE758},   {0xE45C, 0xE45C},
    {0xE55C, 0xE55C},     {0xE65C, 0xE65C},     {0x5194, 0x5194},     {0x8704, 0x8704},   {0xB01C, 0xB01C},
    {0xB1BC, 0xB1BC},     {0xD0E0, 0xD0F4},     {0xE18C, 0xE18C},     {0xE590, 0xE590},   {0x13000, 0x137FC},
    {0x145194, 0x145194}, {0x145340, 0x14537C}, {0x393200, 0x39323C}, {0x394200, 0x39423C}, {0x394A00, 0x394A3C},
    {0x2B2C, 0x2B2C},     {0xD900, 0xD97C},     {0xDC00, 0xDC48},     {0xDD00, 0xDD48},   {0x393000, 0x39307C},
};

constexpr uint32_t kStatusBits =
    reg::kOastatusMmioTrgQFull | reg::kOastatusCounterOverflow | reg::kOastatusBufferOverflow | reg::kOastatusReportLost;
constexpr uint32_t kPointerMask = 0xFFFFFFC0u;                     // head, tail, buffer: bits 31:6
constexpr uint32_t kPesDisaggregation = 0x3Fu << 22;               // OACONTROL 27:22, every bit
constexpr uint64_t kDisableTimeoutUs = 50000;                      // closing: 50 ms for bit 0
constexpr uint32_t kDebugVersion20Bits = reg::kOagOaDebugStartTriggerScopeControl | reg::kOagOaDebugDisableStartTrg2CountQual |
                                            reg::kOagOaDebugDisableStartTrg1CountQual;
constexpr uint32_t kDebugMask = reg::kOagOaDebugDisableMmioTrg | kDebugVersion20Bits | reg::kOagOaDebugBufSizeSelect |
                                reg::kOagOaDebugIncludeClkRatio | reg::kOagOaDebugDisableClkRatioReports |
                                reg::kOagOaDebugDisableCtxSwitchReports;
constexpr uint32_t masked_bits(uint32_t bits, uint32_t value) { return (bits << 16) | (value & bits); }

// Little-endian loads from a report (the buffer is device memory read through its CPU view; no alignment is assumed).
uint64_t load(ConstByteView bytes, uint64_t offset, uint32_t width) {
  uint64_t v = 0;
  for (uint32_t i = 0; i < width; ++i) v |= uint64_t{bytes[offset + i]} << (8 * i);
  return v;
}

bool media_class(EngineClass c) { return c == EngineClass::Video || c == EngineClass::VideoEnhance; }

}  // namespace

const Xe2OaFormatInfo& oa_format_info(OaFormat format) {
  const uint32_t i = static_cast<uint32_t>(format);
  return kFormats[i < kOaFormatCount ? i : static_cast<uint32_t>(OaFormat::Pec64u64)];
}

bool oa_format_from_uapi(uint64_t value, OaFormat* out) {
  if ((value >> 32) != 0) [[unlikely]] return false;
  const uint32_t type = value & 0xFF, select = (value >> 8) & 0xFF, size = (value >> 16) & 0xFF, bc = (value >> 24) & 0xFF;
  for (uint32_t i = 0; i < kOaFormatCount; ++i) {
    const Xe2OaFormatInfo& f = kFormats[i];
    if (static_cast<uint32_t>(f.type) == type && f.counter_select == select && f.counter_size == size && f.bc_report == bc) {
      *out = static_cast<OaFormat>(i);
      return true;
    }
  }
  return false;
}

uint64_t oa_format_to_uapi(OaFormat format) {
  const Xe2OaFormatInfo& f = oa_format_info(format);
  return uint64_t{static_cast<uint32_t>(f.type)} | (uint64_t{f.counter_select} << 8) | (uint64_t{f.counter_size} << 16) |
         (uint64_t{f.bc_report} << 24);
}

const char* oa_unit_type_name(OaUnitType type) {
  switch (type) {
    case OaUnitType::Oag: return "OAG";
    case OaUnitType::Oam: return "OAM";
    case OaUnitType::OamSag: return "OAM_SAG";
    case OaUnitType::Mert: return "MERT";
  }
  return "?";
}

bool oa_engine_unit(const Xe2Identity& identity, EngineId id, uint8_t* gt_index) {
  if (static_cast<uint32_t>(id) >= kEngineCount) [[unlikely]] return false;
  const Xe2Engine& e = engine(id);
  if (e.engine_class == EngineClass::Render || e.engine_class == EngineClass::Compute) {
    *gt_index = 0;
    return true;
  }
  if (!media_class(e.engine_class)) return false;   // copy engines and gsccs0 have no unit
  if (!identity.properties().discrete) {
    *gt_index = 1;   // SCMI 0
    return true;
  }
  if (e.engine_class == EngineClass::VideoEnhance && identity.media_version() < 3500) {
    *gt_index = static_cast<uint8_t>((e.instance & 1u) + 1u);
  } else {
    *gt_index = static_cast<uint8_t>(((e.instance / 2u) & 1u) + 1u);
  }
  return true;
}

Xe2OaUnits oa_units(const Xe2Identity& identity, EngineMask engines) {
  Xe2OaUnits out;
  auto add = [&](OaUnitType type, Gt gt, uint8_t index, const Xe2OaRegisters& regs) {
    Xe2OaUnit& u = out.units[out.count];
    u.id = out.count;
    u.type = type;
    u.gt = gt;
    u.gt_index = index;
    u.regs = regs;
    ++out.count;
  };
  add(OaUnitType::Oag, Gt::Primary, 0, kOagRegisters);
  if (identity.properties().sysctrl_ras_mert) add(OaUnitType::Mert, Gt::Primary, 1, kMertRegisters);
  add(OaUnitType::OamSag, Gt::Media, 0, oam_registers(kOamBases[0]));
  add(OaUnitType::Oam, Gt::Media, 1, oam_registers(kOamBases[1]));
  if (identity.properties().discrete) add(OaUnitType::Oam, Gt::Media, 2, oam_registers(kOamBases[2]));

  for (const Xe2Engine& e : intel_xe2::engines()) {
    if ((engines & engine_bit(e.id)) == 0) continue;
    uint8_t index = 0;
    if (!oa_engine_unit(identity, e.id, &index)) continue;
    for (uint32_t i = 0; i < out.count; ++i) {
      Xe2OaUnit& u = out.units[i];
      // The MERT unit has index 1 on the primary GT but no engines (13.2.1).
      if (u.gt == e.gt && u.gt_index == index && u.type != OaUnitType::Mert) u.engines |= engine_bit(e.id);
    }
  }
  return out;
}

bool oa_unit_accepts(const Xe2OaUnit& unit, OaFormat format, const Xe2DeviceWorkarounds& workarounds) {
  if (static_cast<uint32_t>(format) >= kOaFormatCount) [[unlikely]] return false;
  const OaFormatType type = kFormats[static_cast<uint32_t>(format)].type;
  switch (unit.type) {
    case OaUnitType::Oag: return type == OaFormatType::Pec;
    case OaUnitType::Oam:
    case OaUnitType::OamSag: return type == OaFormatType::OamMpec;
    case OaUnitType::Mert:
      if (workarounds.mert_mpec8_only_14026746987) return format == OaFormat::Mpec8u32B8C8;
      return type == OaFormatType::OamMpec;
  }
  return false;
}

bool oa_batch_engine(const Xe2OaUnits& units, const Xe2OaUnit& unit, EngineId* out) {
  EngineMask pick = unit.engines;
  if (pick == 0) {
    for (const Xe2OaUnit& u : units.view()) {
      if (u.gt == unit.gt) pick |= u.engines;
    }
  }
  if (pick == 0) return false;
  *out = static_cast<EngineId>(__builtin_ctz(pick));   // the lowest id: Linux's first engine in its own engine order too
  return true;
}

bool oa_buffer_in_local_memory(const Xe2OaUnit& unit, const Xe2DeviceWorkarounds& workarounds) {
  return unit.type == OaUnitType::Mert && workarounds.mert_buffer_in_lmem_14026633728;
}

uint32_t oa_format_control(OaFormat format, bool oag_layout) {
  const Xe2OaFormatInfo& f = oa_format_info(format);
  const uint32_t select = oag_layout ? reg::kOagOacontrolOaCounterSelMask.place(f.counter_select)
                                     : reg::kOamControlCounterSelMask.place(f.counter_select);
  return select | reg::kOaOacontrolReportBcMask.place(f.bc_report) | reg::kOaOacontrolCounterSizeMask.place(f.counter_size);
}

bool oa_buffer_size_field(uint64_t bytes, uint32_t* field, bool* large) {
  if (bytes < kOaMinBufferBytes || bytes > kOaMaxBufferBytes || (bytes & (bytes - 1)) != 0) [[unlikely]] return false;
  const uint32_t log2 = static_cast<uint32_t>(__builtin_ctzll(bytes));
  const bool big = log2 > 24;   // above 16 MiB: OA_DEBUG bit 12 and units 8 times larger
  *field = big ? log2 - 20 : log2 - 17;
  *large = big;
  return true;
}

uint64_t oa_ring_bytes(uint64_t buffer_bytes, uint32_t report_bytes, bool oag_sampling) {
  if (!oag_sampling || report_bytes == 0) return buffer_bytes;
  return buffer_bytes - buffer_bytes % report_bytes;
}

uint64_t oa_period_ns(uint32_t exponent, uint32_t reference_hz) {
  if (exponent > kOaMaxPeriodExponent || reference_hz == 0) [[unlikely]] return 0;
  return ((uint64_t{1} << (exponent + 1)) * 1000000000ull) / reference_hz;   // at most 2^32 * 10^9: no overflow
}

bool oa_register_allowed(uint32_t offset) {
  for (const Range& r : kAllowed) {
    if (offset >= r.first && offset <= r.last) return true;
  }
  return false;
}

const char* oa_config_check_name(OaConfigCheck check) {
  switch (check) {
    case OaConfigCheck::Ok: return "ok";
    case OaConfigCheck::Empty: return "no registers";
    case OaConfigCheck::OddLength: return "not whole register pairs";
    case OaConfigCheck::Unaligned: return "unaligned register";
    case OaConfigCheck::NotAllowed: return "register not allowed";
    case OaConfigCheck::LatencyBit: return "SYS_MEM_LAT_MEASURE bit 31 (14026779378)";
  }
  return "?";
}

OaConfigCheck check_oa_config(ArrayView<const uint32_t> pairs, const Xe2DeviceWorkarounds& workarounds, uint32_t* bad_pair) {
  if (pairs.empty()) [[unlikely]] return OaConfigCheck::Empty;
  if ((pairs.size() & 1u) != 0) [[unlikely]] return OaConfigCheck::OddLength;
  for (uint64_t i = 0; i < pairs.size(); i += 2) {
    const uint32_t offset = pairs[i], value = pairs[i + 1];
    OaConfigCheck verdict = OaConfigCheck::Ok;
    if ((offset & 3u) != 0) [[unlikely]] {
      verdict = OaConfigCheck::Unaligned;
    } else if (!oa_register_allowed(offset)) [[unlikely]] {
      verdict = OaConfigCheck::NotAllowed;
    } else if (workarounds.refuse_latency_measure_14026779378 && offset == reg::kSysMemLatMeasure &&
               (value & reg::kSysMemLatMeasureEn) != 0) [[unlikely]] {
      verdict = OaConfigCheck::LatencyBit;
    }
    if (verdict != OaConfigCheck::Ok) [[unlikely]] {
      if (bad_pair) *bad_pair = static_cast<uint32_t>(i / 2);
      return verdict;
    }
  }
  return OaConfigCheck::Ok;
}

uint64_t oa_config_batch_dwords(uint64_t registers) {
  return 2 * registers + (registers + kOaLriMaxRegisters - 1) / kOaLriMaxRegisters + 1;
}

bool build_oa_config_batch(ArrayView<const uint32_t> pairs, ArrayView<uint32_t> out, uint32_t* used) {
  if (pairs.empty() || (pairs.size() & 1u) != 0) [[unlikely]] return false;
  const uint64_t registers = pairs.size() / 2;
  if (oa_config_batch_dwords(registers) > out.size()) [[unlikely]] return false;
  Xe2CommandWriter w(out);
  for (uint64_t r = 0; r < registers; r += kOaLriMaxRegisters) {
    const uint64_t n = registers - r < kOaLriMaxRegisters ? registers - r : kOaLriMaxRegisters;
    if (!mi_load_register_imm(w, pairs.subview(2 * r, 2 * n))) [[unlikely]] return false;
  }
  if (!mi_batch_buffer_end(w) || !w.ok()) [[unlikely]] return false;
  *used = w.size();
  return true;
}

bool decode_oa_report_header(ConstByteView report, OaFormat format, Xe2OaReportHeader* out) {
  if (static_cast<uint32_t>(format) >= kOaFormatCount || report.size() != oa_format_info(format).bytes) [[unlikely]] return false;
  Xe2OaReportHeader h;
  h.report_id = static_cast<uint32_t>(load(report, 0, 4));
  h.reason = static_cast<uint8_t>((h.report_id >> 19) & 0x7Fu);
  h.timestamp = load(report, 8, 8);
  h.context_id = static_cast<uint32_t>(load(report, 16, 4));
  h.gpu_clock = load(report, 24, 8);
  *out = h;
  return true;
}

bool oa_report_counter(ConstByteView report, OaFormat format, OaCounterBank bank, uint32_t index, uint64_t* out) {
  if (static_cast<uint32_t>(format) >= kOaFormatCount || report.size() != oa_format_info(format).bytes) [[unlikely]] return false;
  uint32_t offset = 0, width = 0, count = 0;
  switch (format) {
    case OaFormat::Pec64u64:
      if (bank == OaCounterBank::Pec) offset = 32, width = 8, count = 64;
      break;
    case OaFormat::Mpec8u32B8C8:
      if (bank == OaCounterBank::A) offset = 32, width = 4, count = 8;
      if (bank == OaCounterBank::B) offset = 64, width = 4, count = 8;
      if (bank == OaCounterBank::C) offset = 96, width = 4, count = 8;
      break;
    case OaFormat::Mpec8u64B8C8:
      if (bank == OaCounterBank::A) offset = 32, width = 8, count = 8;
      if (bank == OaCounterBank::B) offset = 96, width = 4, count = 8;
      if (bank == OaCounterBank::C) offset = 128, width = 4, count = 8;
      break;
    default:
      break;   // 13.2.2 gives no counter layout for the other PEC formats
  }
  if (index >= count) [[unlikely]] return false;
  *out = load(report, offset + uint64_t{index} * width, width);
  return true;
}

uint32_t oa_status_to_uapi(uint32_t oastatus) {
  return (oastatus & (reg::kOastatusCounterOverflow | reg::kOastatusBufferOverflow | reg::kOastatusReportLost)) |
         ((oastatus & reg::kOastatusMmioTrgQFull) != 0 ? (1u << 3) : 0u);
}

const char* oa_status_name(OaStatus status) {
  switch (status) {
    case OaStatus::Ok: return "ok";
    case OaStatus::BadArgument: return "bad argument";
    case OaStatus::BadFormat: return "format not taken by the unit";
    case OaStatus::BadConfig: return "configuration refused";
    case OaStatus::Busy: return "unit busy";
    case OaStatus::NotOpen: return "no stream";
    case OaStatus::NoEngine: return "no engine for the batches";
    case OaStatus::Forcewake: return "forcewake";
    case OaStatus::BatchFailed: return "batch failed";
    case OaStatus::OutOfMemory: return "out of memory";
    case OaStatus::NoSpace: return "no space";
    case OaStatus::Stopped: return "unit stopped";
    case OaStatus::DisableTimeout: return "disable timeout";
    case OaStatus::Disabled: return "disabled";
  }
  return "?";
}

// --- IntelXe2Oa

IntelXe2Oa::IntelXe2Oa(IntelXe2Mmio& mmio, IntelXe2Forcewake& forcewake, driver::ITimeSource& time, allocators::IAllocator& allocator,
                       IXe2OaBatchRunner& runner, const Xe2Identity& identity, EngineMask engines, uint32_t reference_hz)
    : mmio_(mmio),
      forcewake_(forcewake),
      time_(time),
      allocator_(allocator),
      runner_(runner),
      identity_(identity),
      workarounds_(device_workarounds(identity)),
      units_(oa_units(identity, engines)),
      reference_hz_(reference_hz) {}

IntelXe2Oa::~IntelXe2Oa() {
  for (uint32_t i = 0; i < units_.count; ++i) (void)close(i);
}

uint32_t IntelXe2Oa::gt_version(Gt gt) const {
  return gt == Gt::Media ? identity_.media_version() : identity_.graphics_version();
}

void IntelXe2Oa::rmw(uint32_t offset, uint32_t clear, uint32_t set) {
  const uint32_t old = mmio_.read32(offset);
  mmio_.write32(offset, (old & ~clear) | set);
}

uint32_t IntelXe2Oa::debug_value(const Stream& s) const {
  uint32_t v = reg::kOagOaDebugDisableClkRatioReports | reg::kOagOaDebugIncludeClkRatio;
  if (identity_.graphics_version() >= 2000) v |= kDebugVersion20Bits;
  if (!s.sample) v |= reg::kOagOaDebugDisableCtxSwitchReports | reg::kOagOaDebugDisableMmioTrg;
  if (s.large) v |= reg::kOagOaDebugBufSizeSelect;
  return masked_bits(kDebugMask, v);
}

uint32_t IntelXe2Oa::control_mask(const Xe2OaUnit& unit) const {
  const uint32_t common = reg::kOaOacontrolReportBcMask.mask() | reg::kOaOacontrolCounterSizeMask.mask() | 1u;
  if (unit.type == OaUnitType::Oag) {
    return common | reg::kOagOacontrolOaPesDisagEn.mask() | reg::kOagOacontrolOaCcsSelectMask.mask() |
           reg::kOagOacontrolOaCounterSelMask.mask();
  }
  return common | reg::kOamControlCounterSelMask.mask();
}

uint32_t IntelXe2Oa::control_value(const Xe2OaUnit& unit, const Stream& s) const {
  const bool oag = unit.type == OaUnitType::Oag;
  uint32_t v = oa_format_control(s.format, oag) | reg::kOagOacontrolOaCounterEnable;
  if (oag) {
    const Xe2Engine& e = engine(s.engine);
    if (e.engine_class == EngineClass::Compute) v |= reg::kOagOacontrolOaCcsSelectMask.place(e.instance);
    if (identity_.graphics_version() >= 2000) v |= kPesDisaggregation;
  }
  return v;
}

OaStatus IntelXe2Oa::run_config(Stream& s, ArrayView<const uint32_t> pairs) {
  List<uint32_t> batch(allocator_);
  if (!batch.resize(oa_config_batch_dwords(pairs.size() / 2))) [[unlikely]] return OaStatus::OutOfMemory;
  uint32_t used = 0;
  if (!build_oa_config_batch(pairs, batch.view(), &used)) [[unlikely]] return OaStatus::BadConfig;
  if (!runner_.run_batch(s.engine, s.queue, batch.view().first(used))) [[unlikely]] return OaStatus::BatchFailed;
  return OaStatus::Ok;
}

OaStatus IntelXe2Oa::context_counters(const Xe2OaUnit& unit, Stream& s, bool enable) {
  if (s.queue == 0) return OaStatus::Ok;
  const Xe2Engine& e = engine(s.engine);
  const bool render = e.engine_class == EngineClass::Render, compute = e.engine_class == EngineClass::Compute;
  if (!render && !compute) return OaStatus::Ok;   // video contexts have no per-context counters (13.2.4)
  const uint32_t base = engine_mmio_base(s.engine);
  const uint32_t en = enable ? 1u : 0u;
  const uint32_t ctx_bits = render ? reg::kCtxCtrlOacContextEnable : (reg::kCtxCtrlOacContextEnable | reg::kCtxCtrlRunAlone);
  const uint32_t pairs[6] = {
      base + reg::engine::kOactxcontrol, enable ? reg::kOaCounterResume : 0u,
      render ? reg::kOarOacontrol : reg::kOacOacontrol, oa_format_control(s.format, false) | en,
      base + reg::engine::kRingContextControl, masked_bits(ctx_bits, enable ? ctx_bits : 0u),
  };
  // Compute: the engine select alone in OAG's control register lets the context program OAC_OACONTROL.
  if (compute) mmio_.write32(unit.regs.control, reg::kOagOacontrolOaCcsSelectMask.place(e.instance));
  uint32_t batch[1 + 6 + 1];
  Xe2CommandWriter w{ArrayView<uint32_t>(batch)};
  if (!mi_load_register_imm(w, ArrayView<const uint32_t>(pairs)) || !mi_batch_buffer_end(w)) [[unlikely]] return OaStatus::BatchFailed;
  if (!runner_.run_batch(s.engine, s.queue, w.written())) [[unlikely]] return OaStatus::BatchFailed;
  s.context_counters = enable;
  return OaStatus::Ok;
}

void IntelXe2Oa::enable_locked(const Xe2OaUnit& unit, Stream& s) {
  // Step 8: the buffer register after the head and before the tail, so that the overflow bit works.
  mmio_.write32(unit.regs.status, 0);
  mmio_.write32(unit.regs.head, s.ggtt & kPointerMask);
  mmio_.write32(unit.regs.buffer, (s.ggtt & kPointerMask) | reg::kOabufferSizeMask.place(s.size_field) | reg::kOagOabufferMemorySelect);
  mmio_.write32(unit.regs.tail, s.ggtt & kPointerMask);
  s.buffer.first(s.buffer_bytes).fill(0);   // unwritten reports read with id and timestamp 0
  s.head = 0;
  s.tail = 0;
  // Step 9.
  rmw(unit.regs.control, control_mask(unit), control_value(unit, s));
  s.enabled = true;
}

OaStatus IntelXe2Oa::disable_locked(const Xe2OaUnit& unit, Stream& s) {
  if (!s.enabled) return OaStatus::Ok;
  rmw(unit.regs.control, control_mask(unit), 0);
  s.enabled = false;
  if (!mmio_.wait_for(unit.regs.control, reg::kOagOacontrolOaCounterEnable, 0, time_, kDisableTimeoutUs)) [[unlikely]] {
    return OaStatus::DisableTimeout;
  }
  return OaStatus::Ok;
}

OaStatus IntelXe2Oa::teardown_locked(const Xe2OaUnit& unit, Stream& s) {
  OaStatus first = OaStatus::Ok;
  mmio_.write32(unit.regs.debug, masked_bits(reg::kOagOaDebugDisableMmioTrg, reg::kOagOaDebugDisableMmioTrg));
  if (s.context_counters) {
    const OaStatus off = context_counters(unit, s, false);
    if (off != OaStatus::Ok) [[unlikely]] first = off;
    s.context_counters = false;
  }
  if (gt_version(unit.gt) < 3500) rmw(static_cast<uint32_t>(gt_offset(unit.gt, reg::kRpmConfig1)), reg::kGtNoaEnable, 0);
  rmw(static_cast<uint32_t>(gt_offset(unit.gt, reg::kXelpmpSqcnt1)), reg::kSqcnt1PmonEnable | reg::kSqcnt1Oabpc, 0);
  if (s.wells) forcewake_.put_all(unit.gt);
  s = Stream{};
  return first;
}

void IntelXe2Oa::reset_units() {
  kernel::ScopedMutex lock(mutex_);
  for (const Xe2OaUnit& u : units_.view()) {
    if (streams_[u.id].open) continue;   // a running stream keeps its programming
    mmio_.write32(u.regs.control, 0);
    mmio_.write32(u.regs.debug, masked_bits(reg::kOagOaDebugDisableMmioTrg, reg::kOagOaDebugDisableMmioTrg));
  }
}

OaStatus IntelXe2Oa::open(const Xe2OaStreamParams& p) {
  const Xe2OaUnit* unit = units_.find(p.unit);
  if (!unit || static_cast<uint32_t>(p.format) >= kOaFormatCount) [[unlikely]] return OaStatus::BadArgument;
  if (!oa_unit_accepts(*unit, p.format, workarounds_)) [[unlikely]] return OaStatus::BadFormat;
  Stream s;
  s.format = p.format;
  s.report = oa_format_info(p.format).bytes;
  s.sample = p.sample;
  s.periodic = p.periodic;
  s.exponent = p.period_exponent;
  if (!oa_buffer_size_field(p.buffer_bytes, &s.size_field, &s.large)) [[unlikely]] return OaStatus::BadArgument;
  if ((p.ggtt_address & ~kPointerMask) != 0 || p.buffer_bytes > (uint64_t{1} << 32) - p.ggtt_address ||
      p.buffer.size() < p.buffer_bytes) [[unlikely]] {
    return OaStatus::BadArgument;
  }
  if (p.periodic && p.period_exponent > kOaMaxPeriodExponent) [[unlikely]] return OaStatus::BadArgument;
  if (check_oa_config(p.config, workarounds_) != OaConfigCheck::Ok) [[unlikely]] return OaStatus::BadConfig;
  if (p.queue != 0) {
    if (static_cast<uint32_t>(p.queue_engine) >= kEngineCount || (unit->engines & engine_bit(p.queue_engine)) == 0) [[unlikely]] {
      return OaStatus::BadArgument;
    }
    s.engine = p.queue_engine;
  } else if (!oa_batch_engine(units_, *unit, &s.engine)) [[unlikely]] {
    return OaStatus::NoEngine;
  }
  s.queue = p.queue;
  s.ggtt = p.ggtt_address;
  s.buffer = p.buffer;
  s.buffer_bytes = p.buffer_bytes;
  s.ring = static_cast<uint32_t>(oa_ring_bytes(p.buffer_bytes, s.report, unit->type == OaUnitType::Oag && p.sample));

  kernel::ScopedMutex lock(mutex_);
  Stream& slot = streams_[unit->id];
  if (slot.open) [[unlikely]] return OaStatus::Busy;

  // Step 1: every well of the GT, so that it does not enter RC6 while the stream lives.
  if (forcewake_.get_all(unit->gt) != ForcewakeStatus::Ok) [[unlikely]] return OaStatus::Forcewake;
  s.wells = true;
  s.open = true;
  // Step 3 to 5.
  mmio_.write32(unit->regs.debug, debug_value(s));
  mmio_.write32(unit->regs.context_control,
                reg::kOagOaglbctxctrlCounterResume |
                    (s.periodic ? reg::kOagOaglbctxctrlTimerEnable | reg::kOagOaglbctxctrlTimerPeriodMask.place(s.exponent) : 0u));
  rmw(static_cast<uint32_t>(gt_offset(unit->gt, reg::kXelpmpSqcnt1)), 0, reg::kSqcnt1PmonEnable | reg::kSqcnt1Oabpc);
  if ((unit->type == OaUnitType::Oam || unit->type == OaUnitType::OamSag) && identity_.graphics_version() >= 3000) {
    rmw(reg::kOamCompressionT3Control, 0, reg::kOamLatMeasureEnable);   // never cleared again (13.2.1)
  }
  // Step 6 and 7.
  OaStatus status = context_counters(*unit, s, true);
  if (status == OaStatus::Ok) status = run_config(s, p.config);
  if (status != OaStatus::Ok) [[unlikely]] {
    (void)teardown_locked(*unit, s);
    return status;
  }
  slot = s;
  if (!p.disabled) enable_locked(*unit, slot);
  return OaStatus::Ok;
}

OaStatus IntelXe2Oa::enable(uint32_t id) {
  const Xe2OaUnit* unit = units_.find(id);
  if (!unit) [[unlikely]] return OaStatus::BadArgument;
  kernel::ScopedMutex lock(mutex_);
  Stream& s = streams_[id];
  if (!s.open) [[unlikely]] return OaStatus::NotOpen;
  if (!s.enabled) enable_locked(*unit, s);
  return OaStatus::Ok;
}

OaStatus IntelXe2Oa::disable(uint32_t id) {
  const Xe2OaUnit* unit = units_.find(id);
  if (!unit) [[unlikely]] return OaStatus::BadArgument;
  kernel::ScopedMutex lock(mutex_);
  Stream& s = streams_[id];
  if (!s.open) [[unlikely]] return OaStatus::NotOpen;
  return disable_locked(*unit, s);
}

OaStatus IntelXe2Oa::set_config(uint32_t id, ArrayView<const uint32_t> config) {
  const Xe2OaUnit* unit = units_.find(id);
  if (!unit) [[unlikely]] return OaStatus::BadArgument;
  if (check_oa_config(config, workarounds_) != OaConfigCheck::Ok) [[unlikely]] return OaStatus::BadConfig;
  kernel::ScopedMutex lock(mutex_);
  Stream& s = streams_[id];
  if (!s.open) [[unlikely]] return OaStatus::NotOpen;
  return run_config(s, config);
}

bool IntelXe2Oa::report_landed(const Stream& s, uint32_t offset) const {
  // Report starts and the ring are multiples of 64 bytes, so the 16 header bytes never wrap.
  const ConstByteView b = s.buffer;
  return load(b, offset, 4) != 0 || load(b, uint64_t{offset} + 8, 8) != 0;
}

void IntelXe2Oa::clear_report(Stream& s, uint32_t offset) {
  if (s.ring % s.report == 0) {
    s.buffer.subview(offset, 4).fill(0);
    s.buffer.subview(uint64_t{offset} + 8, 8).fill(0);
    return;
  }
  const uint32_t first = s.ring - offset < s.report ? s.ring - offset : s.report;
  s.buffer.subview(offset, first).fill(0);
  if (first < s.report) s.buffer.first(s.report - first).fill(0);
}

void IntelXe2Oa::copy_report(const Stream& s, uint32_t offset, ByteView out) const {
  const ConstByteView b = s.buffer;
  const uint32_t first = s.ring - offset < s.report ? s.ring - offset : s.report;
  (void)out.first(first).copy_from(b.subview(offset, first));
  if (first < s.report) (void)out.subview(first, s.report - first).copy_from(b.first(s.report - first));
}

uint64_t IntelXe2Oa::available_locked(const Xe2OaUnit& unit, Stream& s, bool* stopped) {
  *stopped = false;
  const uint32_t hw = mmio_.read32(unit.regs.tail) & kPointerMask;
  const uint32_t base = s.ggtt & kPointerMask;
  if (hw < base || hw - base >= s.ring) [[unlikely]] {
    *stopped = true;
    return 0;
  }
  // The tail moves in 64-byte steps: a part of a report is still being written.
  const uint32_t partial = ring_taken(s, hw - base, s.tail) % s.report;
  uint32_t t = (hw - base + s.ring - partial) % s.ring;
  // Reports whose id and timestamp are both still 0 have not landed in memory yet.
  while (ring_taken(s, t, s.tail) >= s.report) {
    const uint32_t start = (t + s.ring - s.report) % s.ring;
    if (report_landed(s, start)) break;
    t = start;
  }
  s.tail = t;
  return ring_taken(s, s.tail, s.head);
}

uint64_t IntelXe2Oa::available(uint32_t id) {
  const Xe2OaUnit* unit = units_.find(id);
  if (!unit) [[unlikely]] return 0;
  kernel::ScopedMutex lock(mutex_);
  Stream& s = streams_[id];
  if (!s.open || !s.enabled) return 0;
  bool stopped = false;
  return available_locked(*unit, s, &stopped);
}

Xe2OaRead IntelXe2Oa::read(uint32_t id, ByteView out) {
  Xe2OaRead r;
  const Xe2OaUnit* unit = units_.find(id);
  if (!unit) [[unlikely]] {
    r.status = OaStatus::BadArgument;
    return r;
  }
  kernel::ScopedMutex lock(mutex_);
  Stream& s = streams_[id];
  if (!s.open) [[unlikely]] {
    r.status = OaStatus::NotOpen;
    return r;
  }
  if (!s.sample) [[unlikely]] {
    r.status = OaStatus::BadArgument;
    return r;
  }
  if (!s.enabled) {
    r.status = OaStatus::Disabled;
    return r;
  }
  bool stopped = false;
  const uint64_t waiting = available_locked(*unit, s, &stopped);
  if (stopped) [[unlikely]] {
    r.status = OaStatus::Stopped;
    return r;
  }
  // Steps 4 and 5.
  while (s.head != s.tail && out.size() - r.bytes >= s.report) {
    copy_report(s, s.head, out.subview(r.bytes, s.report));
    clear_report(s, s.head);
    s.head = (s.head + s.report) % s.ring;
    r.bytes += s.report;
  }
  if (r.bytes != 0) mmio_.write32(unit->regs.head, ((s.ggtt & kPointerMask) + s.head) & kPointerMask);
  if (r.bytes == 0 && waiting != 0) r.status = OaStatus::NoSpace;
  // Step 6: clear only the four status bits.
  const uint32_t status = mmio_.read32(unit->regs.status);
  const uint32_t bits = status & kStatusBits;
  if (bits != 0) {
    mmio_.write32(unit->regs.status, status & ~bits);
    r.oa_status = oa_status_to_uapi(bits);
    s.status |= r.oa_status;
  }
  return r;
}

uint32_t IntelXe2Oa::take_status(uint32_t id) {
  if (!units_.find(id)) [[unlikely]] return 0;
  kernel::ScopedMutex lock(mutex_);
  Stream& s = streams_[id];
  const uint32_t bits = s.status;
  s.status = 0;
  return bits;
}

OaStatus IntelXe2Oa::close(uint32_t id) {
  const Xe2OaUnit* unit = units_.find(id);
  if (!unit) [[unlikely]] return OaStatus::BadArgument;
  kernel::ScopedMutex lock(mutex_);
  Stream& s = streams_[id];
  if (!s.open) return OaStatus::NotOpen;
  const OaStatus disabled = disable_locked(*unit, s);
  const OaStatus rest = teardown_locked(*unit, s);
  return disabled != OaStatus::Ok ? disabled : rest;
}

bool IntelXe2Oa::is_open(uint32_t id) {
  if (!units_.find(id)) return false;
  kernel::ScopedMutex lock(mutex_);
  return streams_[id].open;
}

bool IntelXe2Oa::is_enabled(uint32_t id) {
  if (!units_.find(id)) return false;
  kernel::ScopedMutex lock(mutex_);
  return streams_[id].enabled;
}

uint64_t IntelXe2Oa::ring_bytes(uint32_t id) {
  if (!units_.find(id)) return 0;
  kernel::ScopedMutex lock(mutex_);
  return streams_[id].open ? streams_[id].ring : 0;
}

}  // namespace hardware::intel_xe2
