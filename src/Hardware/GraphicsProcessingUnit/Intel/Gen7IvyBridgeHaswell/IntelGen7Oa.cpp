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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Oa.hpp"

#include "Utility/ByteStream.hpp"

namespace hardware::intel_gen7 {

using intel_mem::MemStatus;

namespace {

// Report sizes by format code (section 15); format 3 is not used.
constexpr uint32_t kReportBytes[8] = {64, 128, 128, 0, 64, 256, 128, 64};

struct Range {
  uint32_t first, last;   // inclusive
};
constexpr Range kNoaRanges[] = {{0x91b8, 0x91cc}, {0x9800, 0x9888}, {0xe180, 0xe180}, {0x9e80, 0x9ea4}, {0x9ec0, 0x9ec0}, {0x25100, 0x2ff90}};
constexpr Range kTriggerRanges[] = {{0x2710, 0x272c}, {0x2740, 0x275c}, {0x2770, 0x27ac}};

template <uint32_t N>
bool in_ranges(const Range (&ranges)[N], uint32_t address) {
  bool hit = false;
  for (const Range& r : ranges) hit |= (address - r.first) <= (r.last - r.first);
  return hit & ((address & 3u) == 0);
}

}  // namespace

uint32_t oa_report_bytes(OaFormat format) {
  const uint32_t code = static_cast<uint32_t>(format);
  return code < 8 ? kReportBytes[code] : 0;
}

bool oa_noa_address_allowed(uint32_t address) { return in_ranges(kNoaRanges, address); }
bool oa_trigger_address_allowed(uint32_t address) { return in_ranges(kTriggerRanges, address); }

MemStatus oa_check_config(ArrayView<const oa::OaRegister> noa, ArrayView<const oa::OaRegister> triggers) {
  for (const oa::OaRegister& r : noa) {
    if (!oa_noa_address_allowed(r.address)) [[unlikely]] return MemStatus::BadArgument;
  }
  for (const oa::OaRegister& r : triggers) {
    if (!oa_trigger_address_allowed(r.address)) [[unlikely]] return MemStatus::BadArgument;
  }
  return MemStatus::Ok;
}

namespace {

uint64_t lri_dwords(uint64_t registers) { return registers == 0 ? 0 : registers * 2 + (registers + kOaLriRegisters - 1) / kOaLriRegisters; }

bool emit_list(intel_mem::IntelMemCommandWriter& w, ArrayView<const oa::OaRegister> list) {
  uint64_t done = 0;
  while (done < list.size()) {
    const uint64_t left = list.size() - done;
    const uint32_t n = static_cast<uint32_t>(left < kOaLriRegisters ? left : kOaLriRegisters);
    if (!w.emit(mi::kLoadRegisterImm | (2 * n - 1))) [[unlikely]] return false;
    for (const oa::OaRegister& r : list.subview(done, n)) {
      if (!w.emit(r.address) || !w.emit(r.value)) [[unlikely]] return false;
    }
    done += n;
  }
  return true;
}

}  // namespace

MemStatus oa_emit_config(intel_mem::IntelMemCommandWriter& w, ArrayView<const oa::OaRegister> noa, ArrayView<const oa::OaRegister> triggers) {
  const MemStatus st = oa_check_config(noa, triggers);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  uint64_t total = lri_dwords(noa.size()) + lri_dwords(triggers.size());
  const bool pad = ((w.count() + total) & 1u) != 0;
  total += pad;
  if (!w.room(total)) [[unlikely]] return MemStatus::NoSpace;
  if (!emit_list(w, noa) || !emit_list(w, triggers)) [[unlikely]] return MemStatus::NoSpace;
  if (pad && !w.emit(mi::kNoop)) [[unlikely]] return MemStatus::NoSpace;
  return MemStatus::Ok;
}

ArrayView<const oa::OaRegister> oa_noa(const oa::OaMetricSet& set) { return ArrayView<const oa::OaRegister>(set.noa, set.noa_count); }
ArrayView<const oa::OaRegister> oa_triggers(const oa::OaMetricSet& set) { return ArrayView<const oa::OaRegister>(set.oa, set.oa_count); }
ArrayView<const oa::OaCounter> oa_counters(const oa::OaMetricSet& set) {
  return ArrayView<const oa::OaCounter>(set.counters, set.counter_count);
}
ArrayView<const oa::OaMetricSet> oa_metric_sets() { return ArrayView<const oa::OaMetricSet>(oa::kMetricSets); }

namespace {

bool same_text(const char* a, const char* b) {
  if (!a || !b) return false;
  while (*a && *a == *b) {
    ++a;
    ++b;
  }
  return *a == *b;
}

}  // namespace

const oa::OaMetricSet* oa_find_set(const char* symbol) {
  for (const oa::OaMetricSet& set : oa_metric_sets()) {
    if (same_text(set.symbol, symbol)) return &set;
  }
  return nullptr;
}

// ---------------------------------------------------------------------------------------------------------------------------------
// The stream.

uint32_t IntelGen7Oa::dword(uint32_t offset) const {
  ByteReader r(ConstByteView(buffer_.cpu).subview(offset, 4));
  return r.le32();
}

void IntelGen7Oa::zero_header(uint32_t offset) { buffer_.cpu.subview(offset, 8).fill(0); }

void IntelGen7Oa::restore_gates() {
  if (!gates_changed_) return;
  (void)mmio_.write32(oa_reg::kMiscCpCtl, saved_misccpctl_);
  (void)mmio_.write32(oa_reg::kUcgCtl1, saved_ucgctl1_);
  uint32_t gdt = 0;
  if (mmio_.read32(oa_reg::kGdtChickenBits, &gdt) && gdt != 0xffffffffu) (void)mmio_.write32(oa_reg::kGdtChickenBits, gdt & ~oa_reg::kGdtNoaEnable);
  gates_changed_ = false;
}

MemStatus IntelGen7Oa::write_pointers() {
  const uint32_t base = buffer_.ggtt;
  if (!mmio_.write32(oa_reg::kStatus2, base | oa_reg::kStatus2Ggtt)) [[unlikely]] return MemStatus::NoWake;
  if (!mmio_.write32(oa_reg::kBuffer, base)) [[unlikely]] return MemStatus::NoWake;
  if (!mmio_.write32(oa_reg::kStatus1, base | oa_reg::kStatus1Size16M)) [[unlikely]] return MemStatus::NoWake;
  head_ = 0;
  trusted_tail_ = 0;
  seen_tail_ = 0;
  seen_since_ = time_.now_us();
  lost_seen_ = false;
  return MemStatus::Ok;
}

MemStatus IntelGen7Oa::write_control() {
  uint32_t control = (uint32_t{config_.exponent} << 6) | (static_cast<uint32_t>(config_.format) << 2) | oa_reg::kControlEnable;
  if (config_.periodic) control |= oa_reg::kControlTimer;
  if (config_.per_context) control |= config_.context_ggtt | oa_reg::kControlPerContext;
  return mmio_.write32(oa_reg::kControl, control) ? MemStatus::Ok : MemStatus::NoWake;
}

MemStatus IntelGen7Oa::wait_stopped() {
  const uint64_t start = time_.now_us();
  for (;;) {
    uint32_t control = 0;
    if (!mmio_.read32(oa_reg::kControl, &control)) [[unlikely]] return MemStatus::NoWake;
    if (control == 0xffffffffu) [[unlikely]] return MemStatus::Dead;
    if ((control & oa_reg::kControlEnable) == 0) return MemStatus::Ok;
    if (time_.now_us() - start >= kOaDisableTimeoutUs) [[unlikely]] return MemStatus::Timeout;
    time_.delay_us(10);
  }
}

MemStatus IntelGen7Oa::enable(const OaStreamConfig& config) {
  if (!variant_.hsw()) [[unlikely]] return MemStatus::Unsupported;
  if (enabled_) [[unlikely]] return MemStatus::Busy;
  const uint32_t report = oa_report_bytes(config.format);
  if (report == 0) [[unlikely]] return MemStatus::BadArgument;
  if (config.periodic && config.exponent > kOaMaxExponent) [[unlikely]] return MemStatus::BadArgument;
  if (config.per_context && (config.context_ggtt == 0 || (config.context_ggtt & 0xfffu) != 0)) [[unlikely]] return MemStatus::BadArgument;
  MemStatus st = oa_check_config(config.noa, config.triggers);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  // The configuration commands first, so that a list too long for them fails before anything is touched.
  constexpr uint32_t kCommandDwords = 1024;
  uint32_t commands[kCommandDwords];
  intel_mem::IntelMemCommandWriter w(ArrayView<uint32_t>(commands, kCommandDwords));
  st = oa_emit_config(w, config.noa, config.triggers);
  if (st != MemStatus::Ok) [[unlikely]] return st;

  // Step 1: the 16 MiB buffer, zeroed, in the GGTT.
  Gen7GgttObject buffer;
  st = objects_.allocate(kOaBufferBytes, Gen7Usage::Shared, &buffer);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  if (buffer.cpu.size() < kOaBufferBytes || (buffer.ggtt & 0xfffu) != 0 || buffer.ggtt > 0xffffffffu - kOaBufferBytes) [[unlikely]] {
    objects_.release(buffer);
    return MemStatus::BadArgument;
  }
  buffer.cpu.first(kOaBufferBytes).fill(0);
  buffer_ = buffer;
  config_ = config;
  report_bytes_ = report;

  auto undo = [&](MemStatus why) {
    (void)mmio_.write32(oa_reg::kControl, 0);
    restore_gates();
    objects_.release(buffer_);
    buffer_ = Gen7GgttObject{};
    report_bytes_ = 0;
    return why;
  };

  // Step 2: the clock gates.
  uint32_t misc = 0, ucg = 0;
  if (!mmio_.read32(oa_reg::kMiscCpCtl, &misc) || !mmio_.read32(oa_reg::kUcgCtl1, &ucg)) [[unlikely]] return undo(MemStatus::NoWake);
  if (misc == 0xffffffffu || ucg == 0xffffffffu) [[unlikely]] return undo(MemStatus::Dead);
  saved_misccpctl_ = misc;
  saved_ucgctl1_ = ucg;
  gates_changed_ = true;
  if (!mmio_.write32(oa_reg::kMiscCpCtl, misc & ~oa_reg::kMiscCpDopGating) || !mmio_.write32(oa_reg::kUcgCtl1, ucg | oa_reg::kUcgCsUnitDisable))
      [[unlikely]] {
    return undo(MemStatus::NoWake);
  }
  // Step 3: the counter configuration on the render engine.
  st = ring_.run(ArrayView<const uint32_t>(commands, w.count()));
  if (st != MemStatus::Ok) [[unlikely]] return undo(st);
  // Steps 4 and 5.
  st = write_pointers();
  if (st == MemStatus::Ok) st = write_control();
  if (st != MemStatus::Ok) [[unlikely]] return undo(st);
  enabled_ = true;
  return MemStatus::Ok;
}

MemStatus IntelGen7Oa::restart() {
  // Step 7: disable, reinitialize the pointers, enable again.
  if (!mmio_.write32(oa_reg::kControl, 0)) [[unlikely]] return MemStatus::NoWake;
  MemStatus st = wait_stopped();
  if (st != MemStatus::Ok) [[unlikely]] return st;
  buffer_.cpu.first(kOaBufferBytes).fill(0);
  st = write_pointers();
  if (st == MemStatus::Ok) st = write_control();
  if (st == MemStatus::Ok) ++restarts_;
  return st;
}

MemStatus IntelGen7Oa::read(ByteView out, OaReadResult* result) {
  *result = OaReadResult{};
  if (!enabled_) [[unlikely]] return MemStatus::NotReady;
  uint32_t status = 0;
  if (!mmio_.read32(oa_reg::kStatus1, &status)) [[unlikely]] return MemStatus::NoWake;
  if (status == 0xffffffffu) [[unlikely]] return MemStatus::Dead;
  result->counter_overflow = (status & oa_reg::kStatus1CounterOverflow) != 0;
  if ((status & oa_reg::kStatus1Lost) && !lost_seen_) {
    lost_seen_ = true;
    result->report_lost = true;
  }
  if (status & oa_reg::kStatus1BufferOverflow) {
    result->buffer_overflow = true;
    return restart();
  }
  const uint32_t tail_address = status & oa_reg::kPointerMask;
  const uint32_t tail = tail_address - buffer_.ggtt;
  if (tail_address < buffer_.ggtt || tail >= kOaBufferBytes) [[unlikely]] return MemStatus::Invalid;
  const uint64_t now = time_.now_us();
  if (tail != seen_tail_) {
    seen_tail_ = tail;
    seen_since_ = now;
  } else if (now - seen_since_ >= kOaTailStableUs) {
    trusted_tail_ = tail;
  }

  const uint32_t start = head_;
  uint64_t written = 0;
  while (head_ != trusted_tail_) {
    const uint32_t available = (trusted_tail_ - head_) & (kOaBufferBytes - 1);
    if (available < report_bytes_) [[unlikely]] break;   // a tail inside a report: wait for the rest
    if (dword(head_) == 0) {
      ++result->skipped;
    } else {
      if (out.size() - written < report_bytes_) break;   // the caller's buffer is full: the rest stays for the next read
      if (!out.subview(written, report_bytes_).copy_from(ConstByteView(buffer_.cpu).subview(head_, report_bytes_))) [[unlikely]] {
        return MemStatus::BadArgument;
      }
      written += report_bytes_;
      ++result->reports;
    }
    zero_header(head_);
    head_ = (head_ + report_bytes_) & (kOaBufferBytes - 1);
  }
  if (head_ != start) {
    if (!mmio_.write32(oa_reg::kStatus2, ((buffer_.ggtt + head_) & oa_reg::kPointerMask) | oa_reg::kStatus2Ggtt)) [[unlikely]] {
      return MemStatus::NoWake;
    }
  }
  return MemStatus::Ok;
}

MemStatus IntelGen7Oa::disable() {
  if (!enabled_) return MemStatus::Ok;
  if (!mmio_.write32(oa_reg::kControl, 0)) [[unlikely]] return MemStatus::NoWake;
  const MemStatus st = wait_stopped();
  if (st != MemStatus::Ok) [[unlikely]] return st;
  restore_gates();
  objects_.release(buffer_);
  buffer_ = Gen7GgttObject{};
  enabled_ = false;
  report_bytes_ = 0;
  return MemStatus::Ok;
}

// ---------------------------------------------------------------------------------------------------------------------------------
// Reports and equations.

MemStatus oa_accumulate(OaAccumulator& sums, ConstByteView earlier, ConstByteView later) {
  constexpr uint32_t kBytes = kOaReportDwords * 4;
  if (earlier.size() < kBytes || later.size() < kBytes) [[unlikely]] return MemStatus::BadArgument;
  ByteReader e(earlier.first(kBytes)), l(later.first(kBytes));
  uint32_t ed[kOaReportDwords], ld[kOaReportDwords];
  for (uint32_t i = 0; i < kOaReportDwords; ++i) {
    ed[i] = e.le32();
    ld[i] = l.le32();
  }
  sums.gpu_time += uint32_t(ld[1] - ed[1]);
  for (uint32_t i = 0; i < 45; ++i) sums.a[i] += uint32_t(ld[3 + i] - ed[3 + i]);
  for (uint32_t i = 0; i < 8; ++i) sums.b[i] += uint32_t(ld[48 + i] - ed[48 + i]);
  for (uint32_t i = 0; i < 8; ++i) sums.c[i] += uint32_t(ld[56 + i] - ed[56 + i]);
  ++sums.samples;
  return MemStatus::Ok;
}

OaVariables oa_variables(const Gen7Variant& variant, uint32_t min_mhz, uint32_t max_mhz, bool query_mode) {
  const doc::Resources& r = resources(variant);
  OaVariables v;
  v.timestamp_hz = facts(variant).timestamp_hz;
  v.eu_count = r.eus;
  v.slice_count = r.slices;
  v.subslice_count = uint64_t{r.slices} * r.subslices;
  v.threads_per_eu = r.threads_per_eu;
  v.slice_mask = (uint64_t{1} << v.slice_count) - 1;
  v.subslice_mask = (uint64_t{1} << v.subslice_count) - 1;
  v.min_hz = uint64_t{min_mhz} * 1'000'000;
  v.max_hz = uint64_t{max_mhz} * 1'000'000;
  v.revision = variant.revision;
  v.query_mode = query_mode;
  return v;
}

namespace {

constexpr uint32_t kStackDepth = 32;
constexpr uint32_t kMaxNesting = 8;

struct Token {
  const char* start = nullptr;
  uint32_t length = 0;
  bool is(const char* text) const {
    uint32_t i = 0;
    for (; i < length; ++i) {
      if (text[i] != start[i]) return false;
    }
    return text[i] == 0;
  }
};

// The next space-separated token at `*p`; false at the end.
bool next_token(const char** p, Token* t) {
  const char* s = *p;
  while (*s == ' ') ++s;
  if (*s == 0) return false;
  t->start = s;
  while (*s != 0 && *s != ' ') ++s;
  t->length = static_cast<uint32_t>(s - t->start);
  *p = s;
  return true;
}

bool parse_number(const Token& t, uint64_t* out) {
  uint64_t v = 0;
  uint32_t i = 0;
  uint32_t base = 10;
  if (t.length > 2 && t.start[0] == '0' && (t.start[1] == 'x' || t.start[1] == 'X')) {
    base = 16;
    i = 2;
  }
  if (i >= t.length) return false;
  for (; i < t.length; ++i) {
    const char c = t.start[i];
    uint32_t digit;
    if (uint32_t(c - '0') < 10) {
      digit = uint32_t(c - '0');
    } else if (base == 16 && uint32_t((c | 0x20) - 'a') < 6) {
      digit = uint32_t((c | 0x20) - 'a') + 10;
    } else {
      return false;
    }
    if (__builtin_mul_overflow(v, base, &v) || __builtin_add_overflow(v, digit, &v)) return false;
  }
  *out = v;
  return true;
}

uint64_t as_u(const OaValue& v) {
  if (!v.is_float) return v.u;
  if (!(v.f > 0.0)) return 0;                       // negative and NaN
  if (v.f >= 18446744073709551616.0) return ~uint64_t{0};
  return static_cast<uint64_t>(v.f);
}
double as_f(const OaValue& v) { return v.is_float ? v.f : static_cast<double>(v.u); }
OaValue make_u(uint64_t u) { return OaValue{false, u, 0.0}; }
OaValue make_f(double f) { return OaValue{true, 0, f}; }

// A group name (`A`, `B`, `C`, `GPU_TIME`, `PERFCNT`) on the stack waits for its index and READ; it is not a value.
enum class Group : uint8_t { None, A, B, C, GpuTime, PerfCnt };

struct Slot {
  OaValue value;
  Group group = Group::None;
};

struct Evaluator {
  const oa::OaMetricSet& set;
  const OaAccumulator& sums;
  const OaVariables& vars;

  bool variable(const Token& name, OaValue* out) const {
    struct Var {
      const char* name;
      uint64_t value;
    };
    const Var table[] = {
        {"GpuTimestampFrequency", vars.timestamp_hz}, {"EuCoresTotalCount", vars.eu_count}, {"EuSlicesTotalCount", vars.slice_count},
        {"EuSubslicesTotalCount", vars.subslice_count}, {"EuThreadsCount", vars.threads_per_eu}, {"SliceMask", vars.slice_mask},
        {"SubsliceMask", vars.subslice_mask}, {"GpuMinFrequency", vars.min_hz}, {"GpuMaxFrequency", vars.max_hz},
        {"SkuRevisionId", vars.revision}, {"QueryMode", vars.query_mode ? 1u : 0u},
    };
    for (const Var& v : table) {
      if (name.is(v.name)) {
        *out = make_u(v.value);
        return true;
      }
    }
    return false;
  }

  const oa::OaCounter* counter(const Token& name) const {
    for (const oa::OaCounter& c : oa_counters(set)) {
      if (name.is(c.symbol)) return &c;
    }
    return nullptr;
  }

  OaEvalError read(Group group, uint64_t index, OaValue* out) const {
    switch (group) {
      case Group::A:
        if (index >= 45) [[unlikely]] return OaEvalError::BadRead;
        *out = make_u(sums.a[index]);
        return OaEvalError::None;
      case Group::B:
        if (index >= 8) [[unlikely]] return OaEvalError::BadRead;
        *out = make_u(sums.b[index]);
        return OaEvalError::None;
      case Group::C:
        if (index >= 8) [[unlikely]] return OaEvalError::BadRead;
        *out = make_u(sums.c[index]);
        return OaEvalError::None;
      case Group::GpuTime:
        if (index != 0) [[unlikely]] return OaEvalError::BadRead;
        *out = make_u(sums.gpu_time);
        return OaEvalError::None;
      case Group::PerfCnt:
        if (index >= 2) [[unlikely]] return OaEvalError::BadRead;
        *out = make_u(sums.perfcnt[index]);
        return OaEvalError::None;
      case Group::None:
        break;
    }
    return OaEvalError::BadRead;
  }

  OaEvalError run(const char* text, uint32_t depth, OaValue* result) const {
    if (depth > kMaxNesting) [[unlikely]] return OaEvalError::TooDeep;
    if (!text) [[unlikely]] return OaEvalError::Syntax;
    Slot stack[kStackDepth];
    uint32_t top = 0;
    const char* p = text;
    Token t;
    while (next_token(&p, &t)) {
      Slot pushed;
      bool push = true;
      uint64_t number = 0;
      if (t.is("A")) {
        pushed.group = Group::A;
      } else if (t.is("B")) {
        pushed.group = Group::B;
      } else if (t.is("C")) {
        pushed.group = Group::C;
      } else if (t.is("GPU_TIME")) {
        pushed.group = Group::GpuTime;
      } else if (t.is("PERFCNT")) {
        pushed.group = Group::PerfCnt;
      } else if (t.is("true")) {
        pushed.value = make_u(1);
      } else if (t.length > 1 && t.start[0] == '$') {
        Token name{t.start + 1, t.length - 1};
        if (!variable(name, &pushed.value)) {
          const oa::OaCounter* c = counter(name);
          if (!c) [[unlikely]] return OaEvalError::UnknownName;
          const OaEvalError e = run(c->equation, depth + 1, &pushed.value);
          if (e != OaEvalError::None) [[unlikely]] return e;
        }
      } else if (uint32_t(t.start[0] - '0') < 10) {
        if (!parse_number(t, &number)) [[unlikely]] return OaEvalError::Syntax;   // a bad digit or a literal above 2^64
        pushed.value = make_u(number);
      } else {
        push = false;
        // An operator: two operands (the top is the right one).
        if (top < 2) [[unlikely]] return OaEvalError::StackUnderflow;
        const Slot right = stack[top - 1];
        const Slot left = stack[top - 2];
        top -= 2;
        Slot r;
        if (t.is("READ")) {
          if (left.group == Group::None || right.group != Group::None || right.value.is_float) [[unlikely]] return OaEvalError::BadRead;
          const OaEvalError e = read(left.group, right.value.u, &r.value);
          if (e != OaEvalError::None) [[unlikely]] return e;
        } else {
          if (left.group != Group::None || right.group != Group::None) [[unlikely]] return OaEvalError::Syntax;
          const uint64_t a = as_u(left.value), b = as_u(right.value);
          const double fa = as_f(left.value), fb = as_f(right.value);
          if (t.is("UADD")) {
            r.value = make_u(a + b);
          } else if (t.is("USUB")) {
            r.value = make_u(a - b);
          } else if (t.is("UMUL")) {
            r.value = make_u(a * b);
          } else if (t.is("UDIV")) {
            r.value = make_u(b == 0 ? 0 : a / b);
          } else if (t.is("UMIN")) {
            r.value = make_u(a < b ? a : b);
          } else if (t.is("FADD")) {
            r.value = make_f(fa + fb);
          } else if (t.is("FSUB")) {
            r.value = make_f(fa - fb);
          } else if (t.is("FMUL")) {
            r.value = make_f(fa * fb);
          } else if (t.is("FDIV")) {
            r.value = make_f(fb == 0.0 ? 0.0 : fa / fb);
          } else if (t.is("FMAX")) {
            r.value = make_f(fa > fb ? fa : fb);
          } else if (t.is("<<")) {
            r.value = make_u(b >= 64 ? 0 : a << b);
          } else if (t.is(">>")) {
            r.value = make_u(b >= 64 ? 0 : a >> b);
          } else if (t.is("AND")) {
            r.value = make_u(a & b);
          } else if (t.is("UGT")) {
            r.value = make_u(a > b);
          } else if (t.is("UGTE")) {
            r.value = make_u(a >= b);
          } else if (t.is("ULT")) {
            r.value = make_u(a < b);
          } else if (t.is("ULTE")) {
            r.value = make_u(a <= b);
          } else if (t.is("&&")) {
            r.value = make_u((a != 0) & (b != 0));
          } else [[unlikely]] {
            return OaEvalError::Syntax;
          }
        }
        stack[top++] = r;
      }
      if (push) {
        if (top >= kStackDepth) [[unlikely]] return OaEvalError::StackOverflow;
        stack[top++] = pushed;
      }
    }
    if (top != 1 || stack[0].group != Group::None) [[unlikely]] return top == 0 ? OaEvalError::StackUnderflow : OaEvalError::LeftOver;
    *result = stack[0].value;
    return OaEvalError::None;
  }
};

}  // namespace

OaEvalError oa_evaluate(const oa::OaMetricSet& set, const char* equation, const OaAccumulator& sums, const OaVariables& vars, OaValue* out) {
  const Evaluator e{set, sums, vars};
  return e.run(equation, 0, out);
}

OaEvalError oa_counter_value(const oa::OaMetricSet& set, const oa::OaCounter& counter, const OaAccumulator& sums, const OaVariables& vars,
                             OaValue* out, bool* available) {
  *available = true;
  if (counter.availability && counter.availability[0] != 0) {
    OaValue a;
    const OaEvalError e = oa_evaluate(set, counter.availability, sums, vars, &a);
    if (e != OaEvalError::None) [[unlikely]] return e;
    if (as_u(a) == 0 && !(a.is_float && a.f != 0.0)) {
      *available = false;
      *out = OaValue{};
      return OaEvalError::None;
    }
  }
  OaValue v;
  const OaEvalError e = oa_evaluate(set, counter.equation, sums, vars, &v);
  if (e != OaEvalError::None) [[unlikely]] return e;
  // The counter's declared type decides the result's kind.
  *out = counter.type == oa::CounterType::Float ? make_f(as_f(v)) : make_u(as_u(v));
  return OaEvalError::None;
}

}  // namespace hardware::intel_gen7
