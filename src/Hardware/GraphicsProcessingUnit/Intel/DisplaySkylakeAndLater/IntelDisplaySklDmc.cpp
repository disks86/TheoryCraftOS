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

#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklDmc.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklRegisters.hpp"
#include "Utility/ByteStream.hpp"

namespace hardware::intel_display_skl {
namespace {

constexpr uint32_t kCssBytes = 128;
constexpr uint32_t kCssHeaderDwords = 32;
constexpr uint32_t kCssVersionOffset = 0x58;
constexpr uint32_t kPackageFixedBytes = 16;
constexpr uint32_t kEntryBytes = 12;
constexpr uint32_t kDmcSignature = 0x40403E3E;
constexpr uint32_t kV1HeaderBytes = 128, kV3HeaderBytes = 256;
constexpr uint32_t kNoOffset = 0xFFFFFFFFu;

struct Range {
  uint32_t first, last;   // inclusive
  bool contains(uint64_t a, uint64_t bytes) const { return bytes != 0 && a >= first && a <= last && bytes - 1 <= last - a; }
};

// 8.3: where each DMC's payload may be loaded.
constexpr Range kLoadRange[kDmcCount] = {{0x80000, 0x86FFF}, {0x90000, 0x96FFF}, {0x98000, 0x9EFFF}, {0x52000, 0x53FFF}, {0x59000, 0x5AFFF}};

// 8.3: where a DMC's MMIO pairs may write. False: this DMC can have none on this version (the image is then rejected).
bool mmio_range(const DisplayInfo& info, uint32_t dmc_id, uint8_t header_version, Range* out) {
  if (header_version == 1 || info.version < 12) {   // the document gives the v3 ranges from version 12; version 11 keeps the v1 range
    *out = {0x80000, 0x8FFFF};
    return dmc_id == 0;
  }
  if (dmc_id == 0) {
    *out = {0x8F000, 0x8FFFF};
    return true;
  }
  if (info.version >= 13) {
    *out = {0x5F000, 0x5FFFF};
    return true;
  }
  // Version 12: TGL_PIPE_MMIO_START/END(dmc_id) of the companion, 0x8E000 + 0x4000 * id .. 0x8FFFF + 0x4000 * id (pipe A 0x92000-0x93FFF,
  // pipe B 0x96000-0x97FFF as 8.3 lists them).
  *out = {0x8E000u + 0x4000u * dmc_id, 0x8FFFFu + 0x4000u * dmc_id};
  return true;
}

bool step_matches(const DisplayInfo& info, char letter, char digit) {
  const bool any_letter = letter == '*', any_digit = digit == '*';
  if (any_letter && any_digit) return true;
  if (!info.stepping.letter || info.stepping.future) return false;   // no known stepping: only "**" entries apply
  if (letter != info.stepping.letter) return false;
  return any_digit || digit == char('0' + info.stepping.digit);
}

DmcError parse_program(ConstByteView file, uint64_t base, const DisplayInfo& info, uint32_t dmc_id, uint32_t max_payload, DmcProgram* out) {
  if (base > file.size()) [[unlikely]] return DmcError::Truncated;
  const ConstByteView rest = file.subview(base);
  ByteReader in(rest);
  const uint32_t signature = in.le32();
  const uint8_t header_length = in.u8();
  const uint8_t header_version = in.u8();
  (void)in.le16();   // DMCC version
  (void)in.le32();   // project
  const uint32_t firmware_dwords = in.le32();
  const uint32_t firmware_version = in.le32();
  if (!in.ok()) [[unlikely]] return DmcError::Truncated;
  if (signature != kDmcSignature) [[unlikely]] return DmcError::BadDmcHeader;
  uint32_t header_bytes = 0, mmio_max = 0, count_offset = 0, address_offset = 0, data_offset = 0, start = 0;
  if (header_version == 1) {
    if (header_length != kV1HeaderBytes || info.version > 11 || dmc_id != 0) [[unlikely]] return DmcError::BadDmcHeader;
    header_bytes = kV1HeaderBytes, mmio_max = 8, count_offset = 20, address_offset = 24, data_offset = 56;
    start = 0x80000;
  } else if (header_version == 3) {
    if (uint32_t{header_length} * 4u != kV3HeaderBytes || info.version < 11) [[unlikely]] return DmcError::BadDmcHeader;
    header_bytes = kV3HeaderBytes, mmio_max = 20, count_offset = 92, address_offset = 96, data_offset = 176;
    start = in.le32();   // offset 20
  } else [[unlikely]] {
    return DmcError::BadDmcHeader;
  }
  ConstByteView header;
  if (!rest.try_subview(0, header_bytes, &header)) [[unlikely]] return DmcError::Truncated;
  ByteReader fields(header);
  (void)fields.seek(count_offset);
  const uint32_t count = fields.le32();
  if (!fields.ok()) [[unlikely]] return DmcError::Truncated;
  if (count == 0 || count > mmio_max) [[unlikely]] return DmcError::BadMmioCount;
  Range allowed;
  if (!mmio_range(info, dmc_id, header_version, &allowed)) [[unlikely]] return DmcError::MmioOutOfRange;
  DmcProgram program;
  for (uint32_t i = 0; i < count; ++i) {
    ByteReader a(header), d(header);
    (void)a.seek(address_offset + 4 * i);
    (void)d.seek(data_offset + 4 * i);
    program.mmio_address[i] = a.le32();
    program.mmio_data[i] = d.le32();
    if (!a.ok() || !d.ok()) [[unlikely]] return DmcError::Truncated;
    if (!allowed.contains(program.mmio_address[i], 4)) [[unlikely]] return DmcError::MmioOutOfRange;
  }
  const uint64_t payload_bytes = uint64_t{firmware_dwords} * 4u;
  if (payload_bytes > max_payload) [[unlikely]] return DmcError::PayloadTooLarge;
  if (payload_bytes == 0 || !kLoadRange[dmc_id].contains(start, payload_bytes)) [[unlikely]] return DmcError::LoadAddressOutOfRange;
  if (!rest.try_subview(header_bytes, payload_bytes, &program.payload)) [[unlikely]] return DmcError::Truncated;
  program.present = true;
  program.header_version = header_version;
  program.start = start;
  program.firmware_version = firmware_version;
  program.mmio_count = count;
  *out = program;
  return DmcError::None;
}

}  // namespace

uint32_t dmc_evt_ctl_disabled(uint32_t data) { return (data & kDmcEvtCtlEnable) | kDmcEvtCtlDisabled; }

const char* dmc_error_name(DmcError error) {
  switch (error) {
    case DmcError::None: return "ok";
    case DmcError::Truncated: return "truncated";
    case DmcError::BadCssHeader: return "bad CSS header";
    case DmcError::BadPackageHeader: return "bad package header";
    case DmcError::BadDmcHeader: return "bad DMC header";
    case DmcError::BadMmioCount: return "bad MMIO count";
    case DmcError::MmioOutOfRange: return "MMIO address out of range";
    case DmcError::PayloadTooLarge: return "payload too large";
    case DmcError::LoadAddressOutOfRange: return "load address out of range";
    case DmcError::NoMainProgram: return "no program for this stepping";
    case DmcError::NoFile: return "no firmware file";
    case DmcError::OutOfMemory: return "out of memory";
  }
  return "?";
}

DmcError parse_dmc(ConstByteView file, const DisplayInfo& info, uint32_t max_payload, DmcPackage* out) {
  DmcPackage package;
  ByteReader css(file);
  (void)css.le32();                          // module type
  const uint32_t css_dwords = css.le32();    // header length
  if (!css.ok() || file.size() < kCssBytes) [[unlikely]] return DmcError::Truncated;
  if (css_dwords != kCssHeaderDwords) [[unlikely]] return DmcError::BadCssHeader;
  (void)css.seek(kCssVersionOffset);
  package.css_version = css.le32();

  ByteReader pkg(file);
  (void)pkg.seek(kCssBytes);
  const uint8_t package_dwords = pkg.u8();
  const uint8_t package_version = pkg.u8();
  (void)pkg.skip(10);
  const uint32_t entries = pkg.le32();
  if (!pkg.ok()) [[unlikely]] return DmcError::Truncated;
  const uint32_t max_entries = package_version == 1 ? 20 : package_version == 2 ? 32 : 0;
  if (max_entries == 0 || uint32_t{package_dwords} * 4u != kPackageFixedBytes + kEntryBytes * max_entries || entries > max_entries) [[unlikely]]
    return DmcError::BadPackageHeader;
  const uint64_t package_end = kCssBytes + uint64_t{package_dwords} * 4u;
  if (package_end > file.size()) [[unlikely]] return DmcError::Truncated;
  package.package_version = package_version;

  bool chosen[kDmcCount] = {};
  for (uint32_t i = 0; i < entries; ++i) {
    ByteReader entry(file);
    (void)entry.seek(kCssBytes + kPackageFixedBytes + kEntryBytes * i);
    (void)entry.u8();
    const uint8_t id = entry.u8();
    const char letter = char(entry.u8());
    const char digit = char(entry.u8());
    const uint32_t offset = entry.le32();
    if (!entry.ok()) [[unlikely]] return DmcError::Truncated;
    const uint32_t dmc_id = package_version == 1 ? 0 : id;   // version 1 entries are all the main DMC
    if (dmc_id >= kDmcCount) continue;                       // unknown DMC id: ignored
    if (dmc_id != 0 && (info.version < 12 || !info.has_pipe(dmc_id - 1))) continue;   // a pipe this part does not have
    if (chosen[dmc_id] || !step_matches(info, letter, digit)) continue;
    chosen[dmc_id] = true;
    if (offset == kNoOffset) {
      package.program[dmc_id].no_firmware_for_step = true;   // 8.3: no firmware for this stepping
      continue;
    }
    const DmcError error = parse_program(file, package_end + uint64_t{offset} * 4u, info, dmc_id, max_payload, &package.program[dmc_id]);
    if (error != DmcError::None) [[unlikely]] return error;
  }
  if (!package.program[0].present) return DmcError::NoMainProgram;
  *out = package;
  return DmcError::None;
}

uint32_t dmc_evt_htp(const DisplayInfo& info, uint32_t dmc_id, uint32_t handler) {
  if (handler >= kDmcHandlers || dmc_id >= kDmcCount) [[unlikely]] return reg::kNoRegister;
  if (dmc_id == 0) return 0x8F004u + 4u * handler;
  if (info.version >= 13) return 0x5F004u + 0x400u * (dmc_id - 1) + 4u * handler;
  if (info.version == 12) return 0x8E004u + 0x4000u * dmc_id + 4u * handler;   // 0x92004 for pipe A, 0x96004 for pipe B
  return reg::kNoRegister;
}

uint32_t dmc_evt_ctl(const DisplayInfo& info, uint32_t dmc_id, uint32_t handler) {
  const uint32_t htp = dmc_evt_htp(info, dmc_id, handler);
  return htp == reg::kNoRegister ? htp : htp + 0x30u;   // DMC_EVT_CTL_0 is 0x30 above DMC_EVT_HTP_0 (0x8F034 / 0x8F004)
}

DmcError IntelDisplaySklDmc::take(driver::IFirmwareSource& source) {
  ready_ = false;
  const DmcFile file = dmc_file(info_);
  if (file.name.empty()) [[unlikely]] return DmcError::NoFile;
  const StringView names[2] = {file.name, file.fallback};
  const uint32_t count = file.fallback.empty() ? 1 : 2;
  if (!source.read_first(ArrayView<const StringView>(names, count), image_)) return DmcError::NoFile;
  const DmcError error = parse_dmc(image_.view(), info_, file.max_payload, &package_);
  ready_ = error == DmcError::None;
  return error;
}

DmcError IntelDisplaySklDmc::take_image(ConstByteView file) {
  ready_ = false;
  image_.clear();
  if (!image_.append(file)) [[unlikely]] return DmcError::OutOfMemory;
  const DmcFile platform_file = dmc_file(info_);
  const DmcError error = parse_dmc(image_.view(), info_, platform_file.max_payload, &package_);
  ready_ = error == DmcError::None;
  return error;
}

void IntelDisplaySklDmc::disable_handlers(uint32_t dmc_id) {
  for (uint32_t handler = 0; handler < kDmcHandlers; ++handler) {
    const uint32_t ctl = dmc_evt_ctl(info_, dmc_id, handler), htp = dmc_evt_htp(info_, dmc_id, handler);
    if (ctl == reg::kNoRegister) return;
    r_.write32(ctl, kDmcEvtCtlDisabled);
    r_.write32(htp, 0);
  }
}

bool IntelDisplaySklDmc::configure_event(uint32_t dmc_id, uint32_t event_id, bool enable) {
  if (!loaded_ || dmc_id >= kDmcCount || !package_.program[dmc_id].present) [[unlikely]] return false;
  const uint32_t ctl0 = info_.version >= 12 ? dmc_evt_ctl(info_, dmc_id, 0) : reg::kNoRegister;
  if (ctl0 == reg::kNoRegister) [[unlikely]] return false;
  const DmcProgram& program = package_.program[dmc_id];
  uint32_t handlers = 0;
  for (uint32_t i = 0; i < program.mmio_count; ++i) {
    const uint32_t address = program.mmio_address[i], data = program.mmio_data[i];
    const bool is_ctl = address >= ctl0 && address < ctl0 + 4 * kDmcHandlers;
    if (!is_ctl || ((data >> 8) & 0xFFu) != event_id) continue;
    r_.write32(address, enable ? data : dmc_evt_ctl_disabled(data));
    ++handlers;
  }
  return handlers == 1;
}

void IntelDisplaySklDmc::write_payload(const DmcProgram& program) {
  const uint64_t dwords = program.payload.size() / 4;
  for (uint64_t i = 0; i < dwords; ++i) {
    ByteReader in(program.payload.subview(i * 4, 4));
    r_.write32(program.start + 4 * i, in.le32());
  }
}

void IntelDisplaySklDmc::write_mmio(uint32_t dmc_id, const DmcProgram& program) {
  const bool tgl = info_.platform == Platform::TigerLake;
  const bool adls = info_.platform == Platform::AlderLakeS;
  const uint32_t ctl0 = info_.version >= 12 ? dmc_evt_ctl(info_, dmc_id, 0) : reg::kNoRegister;
  for (uint32_t i = 0; i < program.mmio_count; ++i) {
    const uint32_t address = program.mmio_address[i];
    uint32_t data = program.mmio_data[i];
    const bool is_ctl = ctl0 != reg::kNoRegister && address >= ctl0 && address < ctl0 + 4 * kDmcHandlers && (address - ctl0) % 4 == 0;
    if (is_ctl) {
      const uint32_t handler = (address - ctl0) / 4;
      if (dmc_id != 0) {
        data = dmc_evt_ctl_disabled(data);   // every pipe DMC handler is kept disabled
      } else {
        uint32_t event = (data >> 8) & 0xFFu;
        const bool followed = i + 1 < program.mmio_count && program.mmio_address[i + 1] == dmc_evt_htp(info_, dmc_id, handler);
        if (adls && event == kMainDmcEventVblankA && followed) {
          r_.write32(address, 0);   // ADL-S: the VBLANK_A handler and its HTP are both written as 0
          r_.write32(program.mmio_address[i + 1], 0);
          ++i;
          continue;
        }
        if ((tgl || adls) && event == kMainDmcEventVblankA && followed) {
          data = (data & ~0xFF00u) | (kMainDmcEventVblankDelayedA << 8);
          event = kMainDmcEventVblankDelayedA;
        }
        if ((tgl && event == kMainDmcEventClkMsec) || ((tgl || adls) && event == kMainDmcEventVblankDelayedA)) data = dmc_evt_ctl_disabled(data);
      }
    }
    r_.write32(address, data);
  }
}

bool IntelDisplaySklDmc::load(uint32_t pipe_dmcs) {
  if (!ready_) [[unlikely]] return false;
  const uint32_t debug = r_.read32(reg::kDcStateDebug);
  if (debug == 0xFFFFFFFFu) [[unlikely]] return false;
  // Wa_16015201720, before loading.
  if (info_.version == 13) {
    for (uint32_t pipe = 0; pipe < 4; ++pipe) r_.set_bits32(reg::ClkgateDisPslExt(pipe), reg::kPipedmcGatingDis.mask());
  } else if (info_.platform == Platform::MeteorLake) {
    r_.set_bits32(reg::kGen9ClkgateDis0, reg::MtlPipedmcGatingDis(0) | reg::MtlPipedmcGatingDis(1));
  }
  bool selected[kDmcCount] = {};
  for (uint32_t id = 0; id < kDmcCount; ++id) {
    const DmcProgram& program = package_.program[id];
    selected[id] = program.present && (id == 0 || ((pipe_dmcs >> (id - 1)) & 1u));
  }
  if (info_.version >= 12) {
    for (uint32_t id = 0; id < kDmcCount; ++id) {
      if (selected[id]) disable_handlers(id);
    }
  }
  for (uint32_t id = 0; id < kDmcCount; ++id) {
    if (selected[id]) write_payload(package_.program[id]);
  }
  for (uint32_t id = 0; id < kDmcCount; ++id) {
    if (selected[id]) write_mmio(id, package_.program[id]);
  }
  // Version 20+: each pipe's flip-queue timestamp source is its own pipe.
  if (info_.version >= 20) {
    uint32_t mask = 0, value = 0;
    for (uint32_t pipe = 0; pipe < 4; ++pipe) {
      if (!info_.has_pipe(pipe)) continue;
      mask |= 7u << (8 * pipe);
      value |= pipe << (8 * pipe);
    }
    r_.update32(reg::kDmcFqW2PtsCfgSel, mask, value);
  }
  r_.set_bits32(reg::kDcStateDebug, reg::kDcStateDebugMaskCores.mask() | reg::kDcStateDebugMaskMemoryUp.mask());
  if (info_.version >= 35) r_.write32(reg::kDcCountEn, reg::kDcCountEnCounterEnable.mask());
  // Wa_16015201720, after loading: pipes C and D get their clock gating back (A and B keep it disabled).
  if (info_.version == 13) {
    for (uint32_t pipe = 2; pipe < 4; ++pipe) r_.clear_bits32(reg::ClkgateDisPslExt(pipe), reg::kPipedmcGatingDis.mask());
  }
  loaded_ = true;
  return true;
}

DcCounterRegisters dc_counter_registers(const DisplayInfo& info) {
  DcCounterRegisters r;
  if (info.platform == Platform::Broxton || info.platform == Platform::GeminiLake) {
    r.dc5 = reg::kBxtDmcDc3Dc5Count;
  } else if (info.version <= 11) {
    r.dc5 = reg::kSklDmcDc3Dc5Count;
    r.dc6 = reg::kSklDmcDc5Dc6Count;
  } else if (info.discrete || info.version >= 14) {
    r.dc5 = reg::kDg1DmcDebugDc5Count;
  } else {
    r.dc5 = reg::kTglDmcDebugDc5Count;
    r.dc6 = reg::kTglDmcDebugDc6Count;
  }
  if (info.version >= 35) {
    r.dc3co = reg::kXe3pDmcDc3coCount;
    r.dc3co_residency = reg::kDcStateDc3coResidency;
  }
  return r;
}

bool IntelDisplaySklDmc::read_counters(DcCounters* out) {
  const DcCounterRegisters regs = dc_counter_registers(info_);
  DcCounters counters;
  uint32_t* const values[4] = {&counters.dc5, &counters.dc6, &counters.dc3co, &counters.dc3co_residency};
  const uint32_t offsets[4] = {regs.dc5, regs.dc6, regs.dc3co, regs.dc3co_residency};
  for (uint32_t i = 0; i < 4; ++i) {
    if (offsets[i] == reg::kNoRegister) continue;
    *values[i] = r_.read32(offsets[i]);
  }
  if (counters.dc5 == 0xFFFFFFFFu) [[unlikely]] return false;   // the counter itself never reaches all-ones in practice
  *out = counters;
  return true;
}

uint32_t pipedmc_interrupt_mask(const DisplayInfo& info) {
  constexpr uint32_t kFlipqProgDone = 1u << 3, kError = 1u << 2, kGttFault = 1u << 1, kAtsFault = 1u << 0;
  if (info.version >= 35) return kFlipqProgDone | kError;
  if (info.version >= 30) return kFlipqProgDone | kGttFault | kAtsFault | kError;
  if (info.version >= 20) return kFlipqProgDone | kGttFault | kAtsFault;
  return 0;
}

void IntelDisplaySklDmc::reset_flip_queues(uint32_t pipe) {
  const uint32_t base = 0x400u * pipe;
  r_.write32(0x5F078 + base, 0);   // PIPEDMC_FQ_CTRL
  r_.write32(0x5F120 + base, 0);   // PIPEDMC_SCANLINECMPLOWER
  r_.write32(0x5F124 + base, 0);   // PIPEDMC_SCANLINECMPUPPER
  // Head and current head of the plane 1, 2, 3, general and fast queues.
  constexpr uint32_t kHeads[5][2] = {{0x5F128, 0x5F130}, {0x5F138, 0x5F140}, {0x5F168, 0x5F170}, {0x5F174, 0x5F17C}, {0x5F180, 0x5F188}};
  for (const auto& queue : kHeads) {
    r_.write32(queue[0] + base, 0);
    r_.write32(queue[1] + base, 0);
  }
  r_.write32(0x5F0A0 + base, 0);   // PIPEDMC_FPQ_ATOMIC_TP
}

bool IntelDisplaySklDmc::enable_pipe(uint32_t pipe) {
  if (pipe >= 4 || !info_.has_pipe(pipe)) [[unlikely]] return false;
  if (!loaded_ || !package_.program[pipe + 1].present || info_.version < 12) return true;   // no pipe DMC for this pipe: nothing to do
  if (r_.read32(reg::kDcStateDebug) == 0xFFFFFFFFu) [[unlikely]] return false;
  if (info_.version >= 20) {
    reset_flip_queues(pipe);
    const uint32_t mask = pipedmc_interrupt_mask(info_);
    r_.write32(reg::PipedmcInterrupt(pipe), mask);         // clear what may be pending
    r_.write32(reg::PipedmcInterruptMask(pipe), ~mask);    // and unmask those
  }
  if (info_.version >= 14) r_.set_bits32(reg::kMtlPipedmcControl, reg::PipedmcEnableMtl(pipe));
  else r_.set_bits32(reg::PipedmcControl(pipe), reg::kPipedmcEnable.mask());
  return true;
}

bool IntelDisplaySklDmc::disable_pipe(uint32_t pipe) {
  if (pipe >= 4 || !info_.has_pipe(pipe)) [[unlikely]] return false;
  if (!loaded_ || !package_.program[pipe + 1].present || info_.version < 12) return true;
  if (r_.read32(reg::kDcStateDebug) == 0xFFFFFFFFu) [[unlikely]] return false;
  if (info_.version >= 14) r_.clear_bits32(reg::kMtlPipedmcControl, reg::PipedmcEnableMtl(pipe));
  else r_.clear_bits32(reg::PipedmcControl(pipe), reg::kPipedmcEnable.mask());
  if (info_.version >= 20) {
    r_.write32(reg::PipedmcInterruptMask(pipe), ~0u);
    r_.write32(reg::PipedmcInterrupt(pipe), pipedmc_interrupt_mask(info_));
    reset_flip_queues(pipe);
  }
  return true;
}

bool IntelDisplaySklDmc::reload_pipe(uint32_t pipe) {
  if (!ready_ || pipe >= 4) [[unlikely]] return false;
  const uint32_t id = pipe + 1;
  const DmcProgram& program = package_.program[id];
  if (!program.present) return true;   // no program for this pipe: nothing lost
  if (r_.read32(reg::kDcStateDebug) == 0xFFFFFFFFu) [[unlikely]] return false;
  if (info_.version == 12) {
    disable_handlers(id);
    write_payload(program);
    write_mmio(id, program);
  } else if (pipe >= 2 && ((info_.version >= 13 && info_.version <= 14) || info_.version >= 30)) {
    write_mmio(id, program);
  }
  return true;
}

}  // namespace hardware::intel_display_skl
