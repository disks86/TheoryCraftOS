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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV50Tesla/Nv50Pcounter.hpp"
#include "Utility/ByteStream.hpp"

namespace hardware::nv_nv50 {

namespace {

using S = Nv50PcounterStatus;
using C = Nv50PcounterClock;

bool g92_or_later(const Nv50Chip& chip) { return chip.chipset >= 0x92; }
bool mcp7x(const Nv50Chip& chip) { return chip.chipset == 0xaa || chip.chipset == 0xac; }

// The clocks of the domains, by layout (1).
constexpr C kG80Clocks[] = {C::Host, C::CoreA, C::CoreB, C::Shader, C::Memory};
constexpr C kMcp7xClocks[] = {C::Host, C::CoreA, C::CoreB, C::Shader, C::CoreC, C::Vdec, C::CoreD};
constexpr C kFullClocks[] = {C::Host, C::CoreA, C::CoreB, C::Shader, C::Memory, C::CoreC, C::Vdec, C::CoreD};

ArrayView<const C> clocks_of(const Nv50Chip& chip) {
  if (chip.chipset == 0x50) return ArrayView<const C>(kG80Clocks, sizeof(kG80Clocks) / sizeof(kG80Clocks[0]));
  if (mcp7x(chip)) return ArrayView<const C>(kMcp7xClocks, sizeof(kMcp7xClocks) / sizeof(kMcp7xClocks[0]));
  return ArrayView<const C>(kFullClocks, sizeof(kFullClocks) / sizeof(kFullClocks[0]));
}

bool same_name(const char* a, const char* b) {
  for (;; ++a, ++b) {
    if (*a != *b) return false;
    if (*a == '\0') return true;
  }
}

uint32_t pack_sources(const uint8_t (&sources)[4]) {
  return uint32_t{sources[0]} | (uint32_t{sources[1]} << 8) | (uint32_t{sources[2]} << 16) | (uint32_t{sources[3]} << 24);
}

constexpr uint32_t kAllOnes = 0xffffffff;

}  // namespace

const char* nv50_pcounter_status_name(Nv50PcounterStatus status) {
  switch (status) {
    case S::Ok: return "ok";
    case S::BadArgument: return "bad argument";
    case S::NotSupported: return "not supported on this chip";
    case S::NoDomain: return "no such domain";
    case S::NotConfigured: return "domain not in that mode";
    case S::Busy: return "record target bound to another channel";
    case S::Stuck: return "domain stuck after a record-buffer fault";
    case S::NoResponse: return "no response";
  }
  return "unknown";
}

Optional<Nv50PcounterColumn> nv50_pcounter_column(uint16_t chipset) {
  using Col = Nv50PcounterColumn;
  switch (chipset) {
    case 0x50: return Col::G80;
    case 0x84: return Col::G84;
    case 0x86: return Col::G86;
    case 0x92: return Col::G92;
    case 0x94: return Col::G94;
    case 0x96: return Col::G96;
    case 0x98: return Col::G98;
    case 0xa0: return Col::G200;
    case 0xaa: return Col::Mcp77;
    case 0xac: return Col::Mcp79;
    case 0xa3: return Col::Gt215;
    case 0xa5: return Col::Gt216;
    case 0xa8: return Col::Gt218;
    case 0xaf: return Col::Mcp89;
    default: return {};
  }
}

uint32_t nv50_pcounter_domains(const Nv50Chip& chip) {
  if (!nv50_pcounter_column(chip.chipset).has_value()) [[unlikely]] return 0;
  return static_cast<uint32_t>(clocks_of(chip).size());
}

Optional<Nv50PcounterClock> nv50_pcounter_clock(const Nv50Chip& chip, uint32_t domain) {
  if (domain >= nv50_pcounter_domains(chip)) [[unlikely]] return {};
  return clocks_of(chip)[domain];
}

Optional<uint32_t> nv50_pcounter_domain(const Nv50Chip& chip, Nv50PcounterClock clock) {
  const uint32_t count = nv50_pcounter_domains(chip);
  const ArrayView<const C> clocks = clocks_of(chip);
  for (uint32_t d = 0; d < count; ++d) {
    if (clocks[d] == clock) return d;
  }
  return {};
}

Optional<Nv50PcounterTable> nv50_pcounter_table(const Nv50Chip& chip, uint32_t domain) {
  const Optional<C> clock = nv50_pcounter_clock(chip, domain);
  if (!clock.has_value()) [[unlikely]] return {};
  using T = Nv50PcounterTable;
  switch (clock.value()) {
    case C::Host: return T::Host;
    case C::CoreA: return T::CoreA;
    case C::CoreB: return T::CoreB;
    case C::Shader: return T::Shader;
    case C::Memory: return T::Memory;
    case C::CoreC: return T::CoreC;
    case C::CoreD: return T::CoreD;
    case C::Vdec: {
      // The VP2 table has the columns G84, G86, G92, G94, G96 and G200; every other chip with a vdec domain is VP3/VP4.
      const uint16_t c = chip.chipset;
      const bool vp2 = c == 0x84 || c == 0x86 || c == 0x92 || c == 0x94 || c == 0x96 || c == 0xa0;
      return vp2 ? T::VdecVp2 : T::VdecVp3;
    }
  }
  return {};
}

Nv50PcounterLookup nv50_pcounter_find(const Nv50Chip& chip, Nv50PcounterClock clock, const char* name, Nv50PcounterRange* range,
                                      uint32_t occurrence) {
  using L = Nv50PcounterLookup;
  if (name == nullptr || range == nullptr) [[unlikely]] return L::NoSuchName;
  const Optional<Nv50PcounterColumn> column = nv50_pcounter_column(chip.chipset);
  const Optional<uint32_t> domain = nv50_pcounter_domain(chip, clock);
  if (!column.has_value() || !domain.has_value()) [[unlikely]] return L::NoDomain;
  const Optional<Nv50PcounterTable> table = nv50_pcounter_table(chip, domain.value());
  if (!table.has_value()) [[unlikely]] return L::NoDomain;
  const Nv50PcounterTableSpan span = kNv50PcounterTableSpans[static_cast<uint32_t>(table.value())];
  const ArrayView<const Nv50PcounterSignalRow> rows(kNv50PcounterSignals, kNv50PcounterSignalRows);
  uint32_t seen = 0;
  for (const Nv50PcounterSignalRow& row : rows.subview(span.first, span.count)) {
    if (!same_name(row.name, name)) continue;
    if (seen++ != occurrence) continue;
    const uint16_t at = row.at[static_cast<uint32_t>(column.value())];
    if (at == kNv50PcounterAbsent) return L::Absent;
    if (at == kNv50PcounterUnknown) return L::Unknown;
    range->first = static_cast<uint8_t>(at);
    range->last = static_cast<uint8_t>(at >> 8);
    return L::Found;
  }
  return L::NoSuchName;
}

Optional<uint8_t> nv50_pcounter_trailer_base(const Nv50Chip& chip, uint32_t domain) {
  const Optional<C> clock = nv50_pcounter_clock(chip, domain);
  if (!clock.has_value()) [[unlikely]] return {};
  Nv50PcounterRange range;
  if (nv50_pcounter_find(chip, clock.value(), "PCOUNTER.TRAILER", &range) != Nv50PcounterLookup::Found) [[unlikely]] return {};
  return static_cast<uint8_t>(range.first & ~0x1fu);
}

Optional<uint8_t> nv50_pcounter_trailer_signal(const Nv50Chip& chip, uint32_t domain, Nv50PcounterTrailer which, uint32_t other) {
  const Optional<C> clock = nv50_pcounter_clock(chip, domain);
  if (!clock.has_value()) [[unlikely]] return {};
  Nv50PcounterRange range;
  if (nv50_pcounter_find(chip, clock.value(), "PCOUNTER.TRAILER", &range) != Nv50PcounterLookup::Found) [[unlikely]] return {};
  const uint32_t base = range.first & ~0x1fu;
  uint32_t offset = 0;
  switch (which) {
    case Nv50PcounterTrailer::Always0: offset = 0x0c; break;
    case Nv50PcounterTrailer::Periodic: offset = 0x0d; break;
    case Nv50PcounterTrailer::WrcacheFlush: offset = 0x0e; break;
    case Nv50PcounterTrailer::PmTrigger: offset = 0x0f; break;
    case Nv50PcounterTrailer::Event:
    case Nv50PcounterTrailer::Flag:
      // Domains 7 down to 0 at 0x10-0x17 (EVENT) and 0x18-0x1f (FLAG); only the chip's own domains drive theirs.
      if (other >= nv50_pcounter_domains(chip)) [[unlikely]] return {};
      offset = (which == Nv50PcounterTrailer::Event ? 0x10 : 0x18) + 7 - other;
      break;
  }
  const bool g84_only = which == Nv50PcounterTrailer::Always0 || which == Nv50PcounterTrailer::Periodic ||
                        which == Nv50PcounterTrailer::WrcacheFlush;
  if (g84_only && !chip.g84_or_later) [[unlikely]] return {};
  const uint32_t number = base + offset;
  if (number < range.first || number > range.last) [[unlikely]] return {};
  return static_cast<uint8_t>(number);
}

Optional<uint32_t> nv50_pcounter_op_word(const Nv50Chip& chip, Nv50PcounterInput input, const Nv50PcounterOp& op) {
  const bool g92 = g92_or_later(chip);
  const uint32_t select = op.select;
  if (select > 7) [[unlikely]] return {};
  switch (input) {
    case Nv50PcounterInput::Pre:
    case Nv50PcounterInput::Start:
    case Nv50PcounterInput::SetFlag:
    case Nv50PcounterInput::ClrFlag:
      // Bits 18 and 19 are the G92 delayed-argument selections; bit 20 is not defined for these inputs.
      if ((select & 4) != 0 || (select != 0 && !g92)) [[unlikely]] return {};
      break;
    case Nv50PcounterInput::Event:
    case Nv50PcounterInput::Stop:
      // Bit 18 (argument 3 = SETFLAG) is on every chip; 19 and 20 are G92+, and 20 applies only while 18 is clear.
      if ((select & 6) != 0 && !g92) [[unlikely]] return {};
      if ((select & 5) == 5) [[unlikely]] return {};
      break;
  }
  return uint32_t{op.truth} | (uint32_t{op.previous_arg0} << 16) | (uint32_t{op.previous_arg1} << 17) | (select << 18);
}

Optional<uint32_t> nv50_pcounter_ctrl_word(const Nv50Chip& chip, const Nv50PcounterConfig& config) {
  const uint32_t mode = static_cast<uint32_t>(config.mode);
  const uint32_t counter = static_cast<uint32_t>(config.counter);
  if (mode > 2 || counter > 4 || config.periodic > 7) [[unlikely]] return {};
  if (!chip.g84_or_later && (config.mode == Nv50PcounterMode::Record || config.periodic != 0 || config.swap_on_signal)) [[unlikely]]
    return {};
  if (config.record_short && config.mode != Nv50PcounterMode::Record) [[unlikely]] return {};
  if (config.swap_on_signal && config.mode != Nv50PcounterMode::Quad) [[unlikely]] return {};
  return (mode << kPcCtrlModeShift) | (counter << kPcCtrlCounterShift) | (config.sum_periods ? kPcCtrlSumPeriods : 0) |
         (config.event_import_pulse ? kPcCtrlEventImportPulse : 0) | (config.flag_import_pulse ? kPcCtrlFlagImportPulse : 0) |
         (config.record_short ? kPcCtrlRecordShort : 0) | (uint32_t{config.periodic} << kPcCtrlPeriodicShift);
}

uint32_t nv50_pcounter_share_ppm(uint32_t event, uint32_t cycles) {
  if (cycles == 0) return 0;
  const uint64_t ppm = uint64_t{event} * 1000000 / cycles;
  return ppm > 1000000 ? 1000000 : static_cast<uint32_t>(ppm);
}

Optional<Nv50PcounterPacket> nv50_pcounter_decode_packet(ConstByteView bytes, bool short_format) {
  const uint32_t size = short_format ? kNv50PcounterShortPacket : kNv50PcounterLongPacket;
  if (bytes.size() < size) [[unlikely]] return {};
  ByteReader reader(bytes.first(size));
  Nv50PcounterPacket packet;
  const uint64_t c0 = reader.le16(), c1 = reader.le16(), c2 = reader.le16();
  packet.cycles = c0 | (c1 << 16) | (c2 << 32);
  packet.stops = static_cast<uint16_t>(reader.le16() & 0x0fff);
  packet.counter_count = short_format ? 4 : 12;
  for (uint32_t i = 0; i < packet.counter_count; ++i) packet.counters[i] = reader.le16();
  if (!reader.ok()) [[unlikely]] return {};
  return packet;
}

// ---- Nv50Pcounter ----

Nv50PcounterStatus Nv50Pcounter::init(const Nv50Chip& chip, driver::IRegisterSpace& bar0) {
  chip_ = chip;
  domains_ = nv50_pcounter_domains(chip);
  record_domains_ = 0;
  record_instance_ = 0;
  record_dma_ = 0;
  for (Domain& d : state_) d = Domain{};
  if (domains_ == 0) [[unlikely]] {
    bar0_ = nullptr;
    return S::NoDomain;
  }
  for (uint32_t d = 0; d < domains_; ++d) {
    bar0.write32(nv50_pc_reg(kPcCtrl, d), 0);
    bar0.write32(nv50_pc_reg(kPcStopSrc, d), 0);   // a source write ends a single count (3)
  }
  if (bar0.read32(nv50_pc_reg(kPcCtrl, 0)) == kAllOnes) [[unlikely]] {
    bar0_ = nullptr;
    return S::NoResponse;
  }
  if (chip.g84_or_later) {
    bar0.write32(kPcRecordChan, 0);
    bar0.write32(kPcGctrl, 0);
    // A domain that faulted on its record buffer stays stuck until the GPU is reset (5.3 step 5), across a restart of the driver too.
    for (uint32_t d = 0; d < domains_; ++d) state_[d].stuck = (bar0.read32(nv50_pc_reg(kPcRecordStatus, d)) & kPcRecordStatusFault) != 0;
  }
  bar0_ = &bar0;
  return S::Ok;
}

void Nv50Pcounter::shutdown() {
  if (bar0_ == nullptr) return;
  for (uint32_t d = 0; d < domains_; ++d) {
    if (state_[d].running) (void)stop(d);
  }
  bar0_ = nullptr;
}

Nv50PcounterStatus Nv50Pcounter::check(uint32_t domain) const {
  if (bar0_ == nullptr) [[unlikely]] return S::NotConfigured;
  if (domain >= domains_) [[unlikely]] return S::NoDomain;
  if (state_[domain].stuck) [[unlikely]] return S::Stuck;
  return S::Ok;
}

Nv50PcounterStatus Nv50Pcounter::program(uint32_t domain, const Nv50PcounterConfig& config, uint32_t ctrl, bool* dead) {
  using I = Nv50PcounterInput;
  const Optional<uint32_t> pre = nv50_pcounter_op_word(chip_, I::Pre, config.pre);
  const Optional<uint32_t> start = nv50_pcounter_op_word(chip_, I::Start, config.start);
  const Optional<uint32_t> event = nv50_pcounter_op_word(chip_, I::Event, config.event);
  const Optional<uint32_t> stop = nv50_pcounter_op_word(chip_, I::Stop, config.stop);
  const Optional<uint32_t> setflag = nv50_pcounter_op_word(chip_, I::SetFlag, config.setflag);
  const Optional<uint32_t> clrflag = nv50_pcounter_op_word(chip_, I::ClrFlag, config.clrflag);
  if (!pre.has_value() || !start.has_value() || !event.has_value() || !stop.has_value() || !setflag.has_value() || !clrflag.has_value())
      [[unlikely]]
    return S::NotSupported;
  uint32_t spec = 0;
  if (chip_.g84_or_later) {
    // Without a SWAP signal the swap input is tied to the trailer's always-0 signal, so that only a PRE_OP write swaps.
    const Optional<uint8_t> never = nv50_pcounter_trailer_signal(chip_, domain, Nv50PcounterTrailer::Always0);
    if (!never.has_value()) [[unlikely]] return S::NoDomain;
    spec = config.swap_on_signal ? config.swap_signal : never.value();
  }
  driver::IRegisterSpace& r = *bar0_;
  r.write32(nv50_pc_reg(kPcCtrl, domain), ctrl);
  r.write32(nv50_pc_reg(kPcPreSrc, domain), pack_sources(config.pre_src));
  r.write32(nv50_pc_reg(kPcStartSrc, domain), pack_sources(config.start_src));
  r.write32(nv50_pc_reg(kPcEventSrc, domain), pack_sources(config.event_src));
  r.write32(nv50_pc_reg(kPcStopSrc, domain), pack_sources(config.stop_src));
  r.write32(nv50_pc_reg(kPcStartOp, domain), start.value());
  r.write32(nv50_pc_reg(kPcEventOp, domain), event.value());
  r.write32(nv50_pc_reg(kPcStopOp, domain), stop.value());
  r.write32(nv50_pc_reg(kPcSetflagOp, domain), setflag.value());
  r.write32(nv50_pc_reg(kPcClrflagOp, domain), clrflag.value());
  if (chip_.g84_or_later) r.write32(nv50_pc_reg(kPcSpecSrc, domain), spec);
  r.write32(nv50_pc_reg(kPcThreshold, domain), config.threshold);
  r.write32(nv50_pc_reg(kPcCtrPre, domain), config.pre_count);
  r.write32(nv50_pc_reg(kPcCtrStop, domain), config.stop_count);
  // PRE_OP last: from INACTIVE it starts a single count (5.1); in quad mode it swaps (5.2).
  r.write32(nv50_pc_reg(kPcPreOp, domain), pre.value());
  *dead = r.read32(nv50_pc_reg(kPcCtrl, domain)) == kAllOnes;
  Domain& state = state_[domain];
  state.mode = config.mode;
  state.ctrl = ctrl;
  state.pre_op = pre.value();
  state.record_short = config.record_short;
  state.running = !*dead;
  return *dead ? S::NoResponse : S::Ok;
}

Nv50PcounterStatus Nv50Pcounter::start(uint32_t domain, const Nv50PcounterConfig& config) {
  const S checked = check(domain);
  if (checked != S::Ok) [[unlikely]] return checked;
  if (config.mode == Nv50PcounterMode::Record) [[unlikely]] return S::BadArgument;   // start_record()
  const Optional<uint32_t> ctrl = nv50_pcounter_ctrl_word(chip_, config);
  if (!ctrl.has_value()) [[unlikely]] {
    const bool g84_feature = config.periodic != 0 || config.swap_on_signal;
    return !chip_.g84_or_later && g84_feature ? S::NotSupported : S::BadArgument;
  }
  if ((record_domains_ & (1u << domain)) != 0) {
    const S stopped = stop(domain);
    if (stopped != S::Ok) [[unlikely]] return stopped;
  }
  bool dead = false;
  const S programmed = program(domain, config, ctrl.value(), &dead);
  if (programmed != S::Ok) [[unlikely]] return programmed;
  if (config.mode == Nv50PcounterMode::Quad) {
    // The PRE_OP write swapped once (and the state may already have been VALID from an earlier run): acknowledge until EMPTY, so that
    // the first set collect() returns is a whole period.
    for (uint32_t tries = 0; tries < 3; ++tries) {
      const uint32_t value = bar0_->read32(nv50_pc_reg(kPcCtrl, domain));
      if (value == kAllOnes) [[unlikely]] break;
      if (((value >> kPcCtrlQuadStateShift) & 3) == 0) return S::Ok;
      bar0_->write32(nv50_pc_reg(kPcQuadAck, domain), 1);
    }
    state_[domain].running = false;
    return S::NoResponse;
  }
  return S::Ok;
}

void Nv50Pcounter::unbind_if_idle() {
  if (record_domains_ != 0 || record_instance_ == 0) return;
  bar0_->write32(kPcRecordChan, 0);   // VALID clear: PCOUNTER no longer holds the channel
  record_instance_ = 0;
  record_dma_ = 0;
}

Nv50PcounterStatus Nv50Pcounter::stop(uint32_t domain) {
  if (bar0_ == nullptr) [[unlikely]] return S::NotConfigured;
  if (domain >= domains_) [[unlikely]] return S::NoDomain;
  bar0_->write32(nv50_pc_reg(kPcCtrl, domain), 0);
  bar0_->write32(nv50_pc_reg(kPcStopSrc, domain), 0);
  Domain& state = state_[domain];
  state.running = false;
  state.mode = Nv50PcounterMode::Single;
  state.ctrl = 0;
  if ((record_domains_ & (1u << domain)) != 0) {
    record_domains_ &= ~(1u << domain);
    unbind_if_idle();
  }
  return S::Ok;
}

Nv50PcounterStatus Nv50Pcounter::read(uint32_t domain, Nv50PcounterSample* out) {
  if (out == nullptr) [[unlikely]] return S::BadArgument;
  if (bar0_ == nullptr) [[unlikely]] return S::NotConfigured;
  if (domain >= domains_) [[unlikely]] return S::NoDomain;
  driver::IRegisterSpace& r = *bar0_;
  const uint32_t ctrl = r.read32(nv50_pc_reg(kPcCtrl, domain));
  if (ctrl == kAllOnes) [[unlikely]] return S::NoResponse;
  Nv50PcounterSample s;
  s.cycles = r.read32(nv50_pc_reg(kPcCtrCycles, domain));
  s.cycles_alt = r.read32(nv50_pc_reg(kPcCtrCyclesAlt, domain));
  s.event = r.read32(nv50_pc_reg(kPcCtrEvent, domain));
  s.start = r.read32(nv50_pc_reg(kPcCtrStart, domain));
  s.pre = r.read32(nv50_pc_reg(kPcCtrPre, domain));
  s.stop = r.read32(nv50_pc_reg(kPcCtrStop, domain));
  s.single = static_cast<Nv50PcounterSingleState>((ctrl >> kPcCtrlSingleStateShift) & 3);
  const uint32_t quad = (ctrl >> kPcCtrlQuadStateShift) & 3;
  // QUAD_STATE 2 is not a defined value (4): the register did not read back as PCOUNTER's.
  if (quad == 2) [[unlikely]] return S::NoResponse;
  s.quad = quad == 0 ? Nv50PcounterQuadState::Empty : quad == 1 ? Nv50PcounterQuadState::Valid : Nv50PcounterQuadState::Overflow;
  s.overflowed = quad == 3;
  *out = s;
  return S::Ok;
}

Nv50PcounterStatus Nv50Pcounter::swap(uint32_t domain) {
  const S checked = check(domain);
  if (checked != S::Ok) [[unlikely]] return checked;
  if (state_[domain].mode != Nv50PcounterMode::Quad || !state_[domain].running) [[unlikely]] return S::NotConfigured;
  bar0_->write32(nv50_pc_reg(kPcPreOp, domain), state_[domain].pre_op);
  return S::Ok;
}

Nv50PcounterStatus Nv50Pcounter::collect(uint32_t domain, Nv50PcounterSample* out, bool* got) {
  if (out == nullptr || got == nullptr) [[unlikely]] return S::BadArgument;
  *got = false;
  const S checked = check(domain);
  if (checked != S::Ok) [[unlikely]] return checked;
  if (state_[domain].mode != Nv50PcounterMode::Quad || !state_[domain].running) [[unlikely]] return S::NotConfigured;
  Nv50PcounterSample sample;
  const S status = read(domain, &sample);
  if (status != S::Ok) [[unlikely]] return status;
  if (sample.quad == Nv50PcounterQuadState::Empty) return S::Ok;   // nothing swapped in since the last acknowledge
  bar0_->write32(nv50_pc_reg(kPcQuadAck, domain), 1);
  if (sample.overflowed) bar0_->write32(nv50_pc_reg(kPcQuadAck, domain), 1);   // the overwritten set is gone with it
  *out = sample;
  *got = true;
  return S::Ok;
}

Nv50PcounterStatus Nv50Pcounter::start_record(uint32_t domain, const Nv50PcounterConfig& config, uint64_t channel_instance,
                                              uint32_t dma_object, uint64_t va, uint64_t bytes) {
  if (bar0_ != nullptr && !chip_.g84_or_later) [[unlikely]] return S::NotSupported;
  const S checked = check(domain);
  if (checked != S::Ok) [[unlikely]] return checked;
  if (config.mode != Nv50PcounterMode::Record) [[unlikely]] return S::BadArgument;
  const Optional<uint32_t> ctrl = nv50_pcounter_ctrl_word(chip_, config);
  if (!ctrl.has_value()) [[unlikely]] return S::BadArgument;
  const uint64_t packet = config.record_short ? kNv50PcounterShortPacket : kNv50PcounterLongPacket;
  // The channel: an instance block address, 4 KiB aligned, whose >> 12 fits RECORD_CHAN bits 29:0. The DMA object: 16 bits, never 0
  // (offset 0 of an instance block is RAMFC, never an object).
  if (channel_instance == 0 || (channel_instance & 0xfff) != 0 || (channel_instance >> 12) > kPcRecordChanMask) [[unlikely]]
    return S::BadArgument;
  if (dma_object == 0 || dma_object > 0xffff) [[unlikely]] return S::BadArgument;
  // The buffer: 16-byte aligned, whole packets, below 2^40 (2^32 without RECORD_ADDRESS_HIGH before G92), one 4 GiB block (32-bit
  // address arithmetic, 5.3 step 4).
  const uint64_t top = g92_or_later(chip_) ? (uint64_t{1} << 40) : (uint64_t{1} << 32);
  if ((va & 0xf) != 0 || bytes < packet || bytes % packet != 0 || va >= top || bytes > top - va) [[unlikely]] return S::BadArgument;
  if ((va >> 32) != ((va + bytes - 1) >> 32)) [[unlikely]] return S::BadArgument;
  const uint32_t others = record_domains_ & ~(1u << domain);
  const uint64_t chan_word = channel_instance >> 12;
  if (others != 0 && (record_instance_ != channel_instance || record_dma_ != dma_object)) [[unlikely]] return S::Busy;

  bool dead = false;
  const S programmed = program(domain, config, ctrl.value(), &dead);   // step 1: CTRL with the mode and format first
  if (programmed != S::Ok) [[unlikely]] return programmed;
  driver::IRegisterSpace& r = *bar0_;
  if (record_domains_ == 0 || record_instance_ != channel_instance || record_dma_ != dma_object) {
    // Step 2: the DMA object first; the channel write binds both.
    r.write32(kPcRecordDma, dma_object);
    r.write32(kPcRecordChan, static_cast<uint32_t>(chan_word) | kPcRecordChanValid);
    record_instance_ = channel_instance;
    record_dma_ = dma_object;
  }
  // Step 3: the high byte (G92+), the last packet's address, then the start, which arms the buffer and resets the counters.
  if (g92_or_later(chip_)) r.write32(nv50_pc_reg(kPcRecordAddressHigh, domain), static_cast<uint32_t>(va >> 32) & 0xff);
  r.write32(nv50_pc_reg(kPcRecordLimit, domain), static_cast<uint32_t>(va + bytes - packet) & kPcRecordAddressMask);
  r.write32(nv50_pc_reg(kPcRecordStart, domain), static_cast<uint32_t>(va) & kPcRecordAddressMask);
  Domain& state = state_[domain];
  state.record_va = va;
  state.record_bytes = bytes;
  record_domains_ |= 1u << domain;
  return S::Ok;
}

Nv50PcounterStatus Nv50Pcounter::restart_record(uint32_t domain) {
  const S checked = check(domain);
  if (checked != S::Ok) [[unlikely]] return checked;
  if ((record_domains_ & (1u << domain)) == 0) [[unlikely]] return S::NotConfigured;
  bar0_->write32(nv50_pc_reg(kPcRecordStart, domain), static_cast<uint32_t>(state_[domain].record_va) & kPcRecordAddressMask);
  return S::Ok;
}

Nv50PcounterStatus Nv50Pcounter::record_progress(uint32_t domain, Nv50PcounterRecordProgress* out) {
  if (out == nullptr) [[unlikely]] return S::BadArgument;
  if (bar0_ == nullptr) [[unlikely]] return S::NotConfigured;
  if (domain >= domains_) [[unlikely]] return S::NoDomain;
  if ((record_domains_ & (1u << domain)) == 0) [[unlikely]] return S::NotConfigured;
  const uint32_t status = bar0_->read32(nv50_pc_reg(kPcRecordStatus, domain));
  if (status == kAllOnes) [[unlikely]] return S::NoResponse;
  Domain& state = state_[domain];
  Nv50PcounterRecordProgress p;
  p.faulted = (status & kPcRecordStatusFault) != 0;
  p.next_va = (state.record_va & ~uint64_t{0xffffffff}) | (status & kPcRecordAddressMask);
  if (p.next_va < state.record_va || p.next_va - state.record_va > state.record_bytes) [[unlikely]] return S::NoResponse;
  p.bytes_written = p.next_va - state.record_va;
  p.packets = static_cast<uint32_t>(p.bytes_written / (state.record_short ? kNv50PcounterShortPacket : kNv50PcounterLongPacket));
  p.full = p.bytes_written >= state.record_bytes;
  if (p.faulted) [[unlikely]] state.stuck = true;
  *out = p;
  return S::Ok;
}

uint32_t Nv50Pcounter::release_channel(uint64_t channel_instance) {
  if (bar0_ == nullptr || record_domains_ == 0 || record_instance_ != channel_instance) return 0;
  uint32_t stopped = 0;
  for (uint32_t d = 0; d < domains_; ++d) {
    if ((record_domains_ & (1u << d)) == 0) continue;
    (void)stop(d);
    ++stopped;
  }
  return stopped;
}

Nv50PcounterStatus Nv50Pcounter::hold(bool record_reset, bool periodic_reset) {
  if (bar0_ == nullptr) [[unlikely]] return S::NotConfigured;
  if (!chip_.g84_or_later) [[unlikely]] return S::NotSupported;
  bar0_->write32(kPcGctrl, (record_reset ? kPcGctrlRecordReset : 0) | (periodic_reset ? kPcGctrlPeriodicReset : 0));
  return S::Ok;
}

Nv50PcounterStatus Nv50Pcounter::user_trigger(uint32_t domain, uint32_t bits) {
  if (bar0_ == nullptr) [[unlikely]] return S::NotConfigured;
  if (!chip_.gt215_family) [[unlikely]] return S::NotSupported;
  if (domain >= domains_) [[unlikely]] return S::NoDomain;
  if (bits > 0xf) [[unlikely]] return S::BadArgument;
  bar0_->write32(nv50_pc_reg(kPcUserTrigger, domain), bits);
  return S::Ok;
}

Nv50PcounterStatus Nv50Pcounter::signal(uint32_t domain, uint8_t number, bool* level) {
  if (level == nullptr) [[unlikely]] return S::BadArgument;
  if (bar0_ == nullptr) [[unlikely]] return S::NotConfigured;
  if (domain >= domains_) [[unlikely]] return S::NoDomain;
  const uint32_t word = bar0_->read32(nv50_pc_sig_status(domain, number / 32));
  *level = ((word >> (number % 32)) & 1) != 0;
  return S::Ok;
}

Nv50PcounterStatus Nv50Pcounter::source_status(uint32_t domain, uint16_t* bits) {
  if (bits == nullptr) [[unlikely]] return S::BadArgument;
  if (bar0_ == nullptr) [[unlikely]] return S::NotConfigured;
  if (domain >= domains_) [[unlikely]] return S::NoDomain;
  const uint32_t value = bar0_->read32(nv50_pc_reg(kPcSrcStatus, domain));
  if (value == kAllOnes) [[unlikely]] return S::NoResponse;
  *bits = static_cast<uint16_t>(value);
  return S::Ok;
}

}  // namespace hardware::nv_nv50
