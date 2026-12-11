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
#include "Network/RemoteDesktop/Rdp/RdpSmartCard.hpp"
#include "Kernel/Delay.hpp"
#include "Utility/ByteStream.hpp"
#include "Utility/Move.hpp"
#include "Utility/Utf16.hpp"

namespace network::remote::rdp {

using namespace smartcard;

namespace {

constexpr uint32_t kReferentBase = 0x00020000;
constexpr uint32_t kMaxName = 1024;   // characters of a reader, group, card or cache item name

// NDR (MS-RPCE 2.2.6 with the NDR transfer syntax, little-endian) as MS-RDPESC's IDL uses it: 4-byte integers aligned to 4, embedded pointers
// as referent ids whose referents follow the outermost structure in field order, conformant arrays (MaxCount, then the elements) and
// conformant varying strings (MaxCount, Offset, ActualCount, then the characters). Anything that does not fit the bytes fails the reader.
class NdrReader {
 public:
  explicit NdrReader(ConstByteView data) : r_(data) {}
  bool ok() const { return r_.ok() && !bad_; }
  void fail() { bad_ = true; }
  void align4() {
    const uint64_t pad = (4 - r_.position() % 4) % 4;
    if (pad) (void)r_.skip(pad);
  }
  uint32_t u32() {
    align4();
    return r_.le32();
  }
  bool pointer() { return u32() != 0; }
  // A [range(0, max)] count.
  uint32_t count(uint32_t max) {
    const uint32_t n = u32();
    if (n > max) [[unlikely]] fail();
    return n;
  }
  ConstByteView fixed(uint32_t n) { return r_.take(n); }
  // A conformant byte array of `expected` bytes.
  ConstByteView array(uint32_t expected) {
    const uint32_t n = u32();
    if (n != expected) [[unlikely]] {
      fail();
      return ConstByteView();
    }
    return r_.take(n);
  }
  // A conformant varying string ([string] char* or wchar_t*) into UTF-8, without its terminating zero.
  bool string(bool wide, String* out) {
    out->clear();
    const uint32_t max = u32();
    const uint32_t offset = u32();
    const uint32_t actual = u32();
    if (offset != 0 || actual > max || actual > kMaxName) [[unlikely]] {
      fail();
      return false;
    }
    ConstByteView units = r_.take(uint64_t(actual) * (wide ? 2 : 1));
    if (!r_.ok()) [[unlikely]] return false;
    // (the characters end at the first zero)
    uint64_t length = 0;
    const uint64_t width = wide ? 2 : 1;
    while (length < actual && (units[length * width] | (wide ? units[length * width + 1] : 0)) != 0) ++length;
    units = units.first(length * width);
    const bool converted = wide ? util::append_utf8_from_utf16le(out, units) : out->append(StringView(reinterpret_cast<const char*>(units.data()), units.size()));
    if (!converted) [[unlikely]] fail();
    return converted;
  }

 private:
  ByteReader r_;
  bool bad_ = false;
};

class NdrWriter {
 public:
  explicit NdrWriter(ByteBuffer& out) : out_(out) {}
  bool ok() const { return ok_; }
  void u32(uint32_t v) { ok_ = ok_ && out_.put32(v); }
  void pointer(bool present) {
    u32(present ? referent_ : 0);
    referent_ += present ? 4 : 0;
  }
  void fixed(ConstByteView bytes) { ok_ = ok_ && out_.append(bytes); }
  void pad4() { ok_ = ok_ && out_.put_zeros((4 - out_.size() % 4) % 4); }
  void array(ConstByteView bytes) {
    u32(static_cast<uint32_t>(bytes.size()));
    fixed(bytes);
    pad4();
  }

 private:
  ByteBuffer& out_;
  uint32_t referent_ = kReferentBase;
  bool ok_ = true;
};

// The fixed part of a REDIR_SCARDCONTEXT or the handle half of a REDIR_SCARDHANDLE: the length and the pointer.
struct Ref {
  uint32_t length = 0;
  bool present = false;
};
Ref read_ref(NdrReader& r) {
  Ref ref;
  ref.length = r.count(16);
  ref.present = r.pointer();
  return ref;
}
// Its bytes, deferred: this end's ids are 4 bytes; anything else names nothing (0).
uint32_t read_id(NdrReader& r, const Ref& ref) {
  if (!ref.present) return 0;
  const ConstByteView bytes = r.array(ref.length);
  if (bytes.size() != 4) return 0;
  return uint32_t(bytes[0]) | uint32_t(bytes[1]) << 8 | uint32_t(bytes[2]) << 16 | uint32_t(bytes[3]) << 24;
}
struct HandleRef {
  Ref context, card;
};
HandleRef read_handle(NdrReader& r) {
  HandleRef h;
  h.context = read_ref(r);
  h.card = read_ref(r);
  return h;
}
uint32_t read_card(NdrReader& r, const HandleRef& h) {
  (void)read_id(r, h.context);
  return read_id(r, h.card);
}

void le32_bytes(uint32_t v, uint8_t out[4]) {
  out[0] = static_cast<uint8_t>(v), out[1] = static_cast<uint8_t>(v >> 8), out[2] = static_cast<uint8_t>(v >> 16), out[3] = static_cast<uint8_t>(v >> 24);
}

// A multi-string (names each followed by a zero, then one more zero) of the call into names.
bool parse_multi_string(ConstByteView bytes, bool wide, List<String>* out, allocators::IAllocator& allocator) {
  const uint64_t width = wide ? 2 : 1;
  uint64_t start = 0;
  for (uint64_t i = 0; i + width <= bytes.size(); i += width) {
    const bool zero = bytes[i] == 0 && (!wide || bytes[i + 1] == 0);
    if (!zero) continue;
    if (i == start) break;   // (the closing zero)
    String name(allocator);
    const ConstByteView units = bytes.subview(start, i - start);
    const bool ok = wide ? util::append_utf8_from_utf16le(&name, units) : name.append(StringView(reinterpret_cast<const char*>(units.data()), units.size()));
    if (!ok || !out->push_back(util::move(name))) [[unlikely]] return false;
    start = i + width;
  }
  return true;
}

bool build_multi_string(const List<String>& names, bool wide, ByteBuffer* out) {
  for (const String& name : names) {
    if (wide ? !(util::append_utf16le(out, name.view()) && out->put16(0)) : !(out->append(ConstByteView(reinterpret_cast<const uint8_t*>(name.data()), name.size())) && out->put8(0)))
      [[unlikely]]
      return false;
  }
  return wide ? out->put16(0) : out->put8(0);
}

// What a caller with room for `capacity` bytes gets for `needed` bytes: the data (kSuccess, *with_data), the length only (a null buffer:
// kSuccess), or the length only with SCARD_E_INSUFFICIENT_BUFFER.
uint32_t fit(bool is_null, uint64_t capacity, uint64_t needed, bool* with_data) {
  *with_data = false;
  if (is_null) return scard::kSuccess;
  if (capacity != RdpSmartCard::kAutoAllocate && capacity < needed) return scard::kInsufficientBuffer;
  *with_data = true;
  return scard::kSuccess;
}
uint64_t char_capacity(uint32_t characters, bool wide) { return characters == RdpSmartCard::kAutoAllocate ? characters : uint64_t(characters) * (wide ? 2 : 1); }

}  // namespace

struct RdpSmartCard::Call {
  uint32_t ioctl = 0, completion_id = 0, output_limit = 0;
  ConstByteView ndr;
};

// Reader states of a call (ReaderStateA/W) with the names they own.
struct ReaderStates {
  explicit ReaderStates(allocators::IAllocator& allocator) : names(allocator) {}
  List<String> names;
  ReaderStateQuery states[RdpSmartCard::kMaxReaderStates];
  uint32_t count = 0;
  ArrayView<ReaderStateQuery> view() {
    for (uint32_t i = 0; i < count; ++i) states[i].reader = names[i].view();
    return ArrayView<ReaderStateQuery>(states, count);
  }
};

struct RdpSmartCard::Wait {
  explicit Wait(allocators::IAllocator& allocator) : states(allocator) {}
  enum class Kind : uint8_t { StatusChange, Transaction } kind = Kind::StatusChange;
  uint32_t completion_id = 0, output_limit = 0, context = 0, card = 0;
  uint64_t deadline_ms = 0;   // (UINT64_MAX: none)
  ReaderStates states;
};

namespace {

// The fixed part of each ReaderStateA/W (szReader, then ReaderState_Common_Call), then the names, deferred.
bool read_states(NdrReader& r, bool present, uint32_t count, bool wide, ReaderStates* out, allocators::IAllocator& allocator) {
  out->count = 0;
  if (!present) {
    if (count) [[unlikely]] r.fail();
    return r.ok();
  }
  if (r.u32() != count) [[unlikely]] {
    r.fail();
    return false;
  }
  bool has_name[RdpSmartCard::kMaxReaderStates] = {};
  for (uint32_t i = 0; i < count; ++i) {
    ReaderStateQuery& q = out->states[i];
    has_name[i] = r.pointer();
    q.current_state = r.u32();
    q.event_state = r.u32();
    q.atr_length = r.count(kReaderStateAtrBytes);
    const ConstByteView atr = r.fixed(kReaderStateAtrBytes);
    if (!r.ok()) [[unlikely]] return false;
    ByteView(q.atr, sizeof q.atr).copy_from(atr);
  }
  for (uint32_t i = 0; i < count; ++i) {
    String name(allocator);
    if (has_name[i] && !r.string(wide, &name)) [[unlikely]] return false;
    if (!out->names.push_back(util::move(name))) [[unlikely]] {
      r.fail();
      return false;
    }
  }
  out->count = count;
  return r.ok();
}

// ReaderState_Return of each state (GetStatusChange_Return, LocateCards_Return).
void write_states(NdrWriter& w, uint32_t code, ReaderStates& states) {
  const bool with_states = code == scard::kSuccess || code == scard::kTimeout;
  const uint32_t n = with_states ? states.count : 0;
  w.u32(code);
  w.u32(n);
  w.pointer(n > 0);
  if (!n) return;
  w.u32(n);
  for (uint32_t i = 0; i < n; ++i) {
    const ReaderStateQuery& q = states.states[i];
    w.u32(q.current_state);
    w.u32(q.event_state);
    w.u32(q.atr_length);
    w.fixed(ConstByteView(q.atr, sizeof q.atr));
  }
}

// longAndMultiString_Return and the like: ReturnCode, a length and a unique pointer to that many bytes.
void write_bytes_return(NdrWriter& w, uint32_t code, uint32_t length, ConstByteView data, bool with_data) {
  w.u32(code);
  w.u32(length);
  w.pointer(with_data);
  if (with_data) w.array(data);
}

}  // namespace

RdpSmartCard::RdpSmartCard(allocators::IAllocator& allocator, SmartCardManager& manager, uint32_t device_id, IIoCompletions& completions)
    : allocator_(allocator), manager_(manager), device_id_(device_id), completions_(completions), contexts_(allocator), waits_(allocator) {}

RdpSmartCard::~RdpSmartCard() { close_all(); }

void RdpSmartCard::close_all() {
  waits_.clear();
  for (uint32_t context : contexts_) (void)manager_.release_context(context);
  contexts_.clear();
}

bool RdpSmartCard::owns_context(uint32_t context) const {
  if (!context) return false;
  for (uint32_t c : contexts_)
    if (c == context) return true;
  return false;
}

bool RdpSmartCard::owns_card(uint32_t card) const { return card && owns_context(manager_.context_of(card)); }

bool RdpSmartCard::answer_status(uint32_t completion_id, uint32_t status) {
  const uint8_t zeros[4] = {};
  return completions_.complete(device_id_, completion_id, status, ConstByteView(zeros, sizeof zeros));
}

bool RdpSmartCard::answer(uint32_t completion_id, uint32_t output_limit, ConstByteView ndr) {
  // DR_CONTROL_RSP: OutputBufferLength, then the output: the common type header (Version 1, little-endian 0x10, CommonHeaderLength 8,
  // Filler 0xCCCCCCCC), the private header (ObjectBufferLength, a multiple of 8; Filler 0) and the NDR.
  const uint64_t padded = (ndr.size() + 7) & ~uint64_t(7);
  const uint64_t total = 16 + padded;
  if (total > output_limit) return answer_status(completion_id, ntstatus::kBufferTooSmall);
  ByteBuffer out(allocator_);
  const bool ok = out.put32(static_cast<uint32_t>(total)) && out.put8(1) && out.put8(0x10) && out.put16(8) && out.put32(0xCCCCCCCC) &&
                  out.put32(static_cast<uint32_t>(padded)) && out.put32(0) && out.append(ndr) && out.put_zeros(padded - ndr.size());
  if (!ok) [[unlikely]] return answer_status(completion_id, ntstatus::kNoMemory);
  return completions_.complete(device_id_, completion_id, ntstatus::kSuccess, out.view());
}

bool RdpSmartCard::answer_long(uint32_t completion_id, uint32_t output_limit, uint32_t code) {
  uint8_t ndr[4];
  le32_bytes(code, ndr);
  return answer(completion_id, output_limit, ConstByteView(ndr, 4));
}

bool RdpSmartCard::handle(const DeviceIoRequest& request) {
  switch (request.major) {
    case irp::kCreate: {
      // DR_CREATE_RSP: FileId, Information (FILE_OPENED). The device has no files: one id serves every open.
      const uint8_t reply[5] = {1, 0, 0, 0, 1};
      return completions_.complete(device_id_, request.completion_id, ntstatus::kSuccess, ConstByteView(reply, sizeof reply));
    }
    case irp::kClose: return answer_status(request.completion_id, ntstatus::kSuccess);
    case irp::kDeviceControl: return device_control(request);
    default: return answer_status(request.completion_id, ntstatus::kInvalidDeviceRequest);
  }
}

bool RdpSmartCard::device_control(const DeviceIoRequest& request) {
  // DR_CONTROL_REQ: OutputBufferLength, InputBufferLength, IoControlCode, Padding (20), InputBuffer.
  ByteReader r(request.body);
  Call call;
  call.completion_id = request.completion_id;
  call.output_limit = r.le32();
  const uint32_t input_length = r.le32();
  call.ioctl = r.le32();
  r.skip(20);
  const ConstByteView input = r.take(input_length);
  if (!r.ok()) [[unlikely]] return answer_status(call.completion_id, ntstatus::kInvalidParameter);
  // The type serialization headers (MS-RPCE 2.2.6.1 and 2.2.6.2).
  ByteReader h(input);
  const uint8_t version = h.u8();
  const uint8_t endianness = h.u8();
  const uint16_t header_length = h.le16();
  const uint32_t filler = h.le32();
  const uint32_t object_length = h.le32();
  h.le32();
  if (!h.ok() || version != 1 || endianness != 0x10 || header_length != 8 || filler != 0xCCCCCCCC || object_length > h.remaining()) [[unlikely]]
    return answer_status(call.completion_id, ntstatus::kInvalidParameter);
  call.ndr = h.rest().first(object_length);
  return dispatch(call);
}

bool RdpSmartCard::finish_wait(Wait& wait, uint32_t code) {
  if (wait.kind == Wait::Kind::Transaction) return answer_long(wait.completion_id, wait.output_limit, code);
  ByteBuffer ndr(allocator_);
  NdrWriter w(ndr);
  write_states(w, code, wait.states);
  if (!w.ok()) [[unlikely]] return answer_status(wait.completion_id, ntstatus::kNoMemory);
  return answer(wait.completion_id, wait.output_limit, ndr.view());
}

// Ends the waits of `context` (every kind) or of `card` (transactions) with `code`.
bool RdpSmartCard::end_waits(uint32_t context, uint32_t card, uint32_t code) {
  for (uint64_t i = 0; i < waits_.count();) {
    Wait& wait = *waits_[i];
    const bool match = (context && wait.context == context) || (card && wait.kind == Wait::Kind::Transaction && wait.card == card);
    if (!match) {
      ++i;
      continue;
    }
    if (!finish_wait(wait, code)) return false;
    (void)waits_.remove_at(i);
  }
  return true;
}

bool RdpSmartCard::poll(uint64_t) {
  const uint64_t now_ms = hardware::uptime_us() / 1000;
  for (uint64_t i = 0; i < waits_.count();) {
    Wait& wait = *waits_[i];
    // A transaction waits while another handle holds the card; a status change while nothing differs and its time is not up.
    const uint32_t code = wait.kind == Wait::Kind::Transaction ? manager_.try_begin_transaction(wait.card) : manager_.check_status_change(wait.context, wait.states.view());
    const bool still = code == scard::kTimeout && (wait.kind == Wait::Kind::Transaction || now_ms < wait.deadline_ms);
    if (still) {
      ++i;
      continue;
    }
    if (!finish_wait(wait, code)) return false;
    (void)waits_.remove_at(i);
  }
  return true;
}

bool RdpSmartCard::dispatch(Call& call) {
  NdrReader r(call.ndr);
  ByteBuffer ndr(allocator_);
  NdrWriter w(ndr);
  const uint32_t id = call.ioctl;
  auto bad = [&]() { return answer_status(call.completion_id, ntstatus::kInvalidParameter); };
  auto send = [&]() {
    if (!w.ok()) [[unlikely]] return answer_status(call.completion_id, ntstatus::kNoMemory);
    return answer(call.completion_id, call.output_limit, ndr.view());
  };
  auto ret = [&](uint32_t code) { return answer_long(call.completion_id, call.output_limit, code); };
  auto context_code = [&](uint32_t context) { return owns_context(context) ? scard::kSuccess : scard::kInvalidHandle; };
  auto card_code = [&](uint32_t card) { return owns_card(card) ? scard::kSuccess : scard::kInvalidHandle; };
  const bool wide_even = (id & 4) != 0;   // (W is the odd function of each pair but Connect's)

  switch (id) {
    case scard_ioctl::kEstablishContext: {
      // EstablishContext_Call: dwScope. EstablishContext_Return: ReturnCode, REDIR_SCARDCONTEXT.
      const uint32_t scope = r.u32();
      if (!r.ok()) [[unlikely]] return bad();
      uint32_t context = 0;
      uint32_t code = contexts_.count() >= kMaxContexts ? scard::kNoMemory : manager_.establish_context(scope, &context);
      if (code == scard::kSuccess && !contexts_.push_back(context)) [[unlikely]] {
        (void)manager_.release_context(context);
        code = scard::kNoMemory;
      }
      const bool ok = code == scard::kSuccess;
      uint8_t bytes[4];
      le32_bytes(context, bytes);
      w.u32(code);
      w.u32(ok ? 4 : 0);
      w.pointer(ok);
      if (ok) w.array(ConstByteView(bytes, 4));
      return send();
    }
    case scard_ioctl::kReleaseContext:
    case scard_ioctl::kIsValidContext:
    case scard_ioctl::kCancel: {
      // Context_Call: REDIR_SCARDCONTEXT. long_Return.
      const Ref ref = read_ref(r);
      const uint32_t context = read_id(r, ref);
      if (!r.ok()) [[unlikely]] return bad();
      uint32_t code = context_code(context);
      if (code != scard::kSuccess) return ret(code);
      if (id == scard_ioctl::kIsValidContext) return ret(manager_.is_valid_context(context));
      if (id == scard_ioctl::kCancel) {
        // SCardCancel ends the context's GetStatusChange calls.
        code = manager_.cancel(context);
        for (uint64_t i = 0; i < waits_.count();) {
          Wait& wait = *waits_[i];
          if (wait.context != context || wait.kind != Wait::Kind::StatusChange) {
            ++i;
            continue;
          }
          if (!finish_wait(wait, scard::kCancelled)) return false;
          (void)waits_.remove_at(i);
        }
        return ret(code);
      }
      // Releasing a context ends its waits and closes its cards.
      if (!end_waits(context, 0, scard::kCancelled)) return false;
      code = manager_.release_context(context);
      for (uint64_t i = 0; i < contexts_.count(); ++i)
        if (contexts_[i] == context) {
          (void)contexts_.remove_at(i);
          break;
        }
      return ret(code);
    }
    case scard_ioctl::kListReaderGroupsA:
    case scard_ioctl::kListReaderGroupsW:
    case scard_ioctl::kListReadersA:
    case scard_ioctl::kListReadersW: {
      // ListReaderGroups_Call: Context, fmszGroupsIsNULL, cchGroups. ListReaders_Call: Context, cBytes, mszGroups, fmszReadersIsNULL,
      // cchReaders. longAndMultiString_Return.
      const bool readers = id == scard_ioctl::kListReadersA || id == scard_ioctl::kListReadersW;
      const bool wide = wide_even;
      const Ref ref = read_ref(r);
      uint32_t group_bytes = 0;
      bool groups_present = false;
      if (readers) group_bytes = r.count(kMaxMultiString), groups_present = r.pointer();
      const bool is_null = r.u32() != 0;
      const uint32_t characters = r.u32();
      const uint32_t context = read_id(r, ref);
      List<String> group_names(allocator_);
      if (groups_present) {
        const ConstByteView groups = r.array(group_bytes);
        if (r.ok() && !parse_multi_string(groups, wide, &group_names, allocator_)) [[unlikely]] return answer_status(call.completion_id, ntstatus::kNoMemory);
      }
      if (!r.ok()) [[unlikely]] return bad();
      List<String> names(allocator_);
      uint32_t code = context_code(context);
      if (code == scard::kSuccess && readers) {
        List<StringView> views(allocator_);
        for (const String& g : group_names)
          if (!views.push_back(g.view())) [[unlikely]] return answer_status(call.completion_id, ntstatus::kNoMemory);
        code = manager_.list_readers(context, ArrayView<const StringView>(views.view()), &names);
      } else if (code == scard::kSuccess) {
        code = manager_.list_reader_groups(context, &names);
      }
      ByteBuffer text(allocator_);
      bool with_data = false;
      if (code == scard::kSuccess) {
        if (!build_multi_string(names, wide, &text)) [[unlikely]] return answer_status(call.completion_id, ntstatus::kNoMemory);
        code = fit(is_null, char_capacity(characters, wide), text.size(), &with_data);
      }
      write_bytes_return(w, code, static_cast<uint32_t>(text.size()), text.view(), with_data);
      return send();
    }
    case scard_ioctl::kIntroduceReaderGroupA:
    case scard_ioctl::kIntroduceReaderGroupW:
    case scard_ioctl::kForgetReaderGroupA:
    case scard_ioctl::kForgetReaderGroupW:
    case scard_ioctl::kForgetReaderA:
    case scard_ioctl::kForgetReaderW: {
      // ContextAndStringA/W_Call: Context, sz. long_Return.
      const bool wide = wide_even;
      const Ref ref = read_ref(r);
      const bool present = r.pointer();
      const uint32_t context = read_id(r, ref);
      String name(allocator_);
      if (present) (void)r.string(wide, &name);
      if (!r.ok()) [[unlikely]] return bad();
      uint32_t code = context_code(context);
      if (code != scard::kSuccess) return ret(code);
      if (!present) return ret(scard::kInvalidParameter);
      if (id == scard_ioctl::kIntroduceReaderGroupA || id == scard_ioctl::kIntroduceReaderGroupW) code = manager_.introduce_reader_group(context, name.view());
      else if (id == scard_ioctl::kForgetReaderGroupA || id == scard_ioctl::kForgetReaderGroupW) code = manager_.forget_reader_group(context, name.view());
      else code = manager_.forget_reader(context, name.view());
      return ret(code);
    }
    case scard_ioctl::kIntroduceReaderA:
    case scard_ioctl::kIntroduceReaderW:
    case scard_ioctl::kAddReaderToGroupA:
    case scard_ioctl::kAddReaderToGroupW:
    case scard_ioctl::kRemoveReaderFromGroupA:
    case scard_ioctl::kRemoveReaderFromGroupW: {
      // ContextAndTwoStringA/W_Call: Context, sz1, sz2. long_Return.
      const bool wide = wide_even;
      const Ref ref = read_ref(r);
      const bool first_present = r.pointer();
      const bool second_present = r.pointer();
      const uint32_t context = read_id(r, ref);
      String first(allocator_), second(allocator_);
      if (first_present) (void)r.string(wide, &first);
      if (second_present) (void)r.string(wide, &second);
      if (!r.ok()) [[unlikely]] return bad();
      uint32_t code = context_code(context);
      if (code != scard::kSuccess) return ret(code);
      if (!first_present || !second_present) return ret(scard::kInvalidParameter);
      if (id == scard_ioctl::kIntroduceReaderA || id == scard_ioctl::kIntroduceReaderW) code = manager_.introduce_reader(context, first.view(), second.view());
      else if (id == scard_ioctl::kAddReaderToGroupA || id == scard_ioctl::kAddReaderToGroupW) code = manager_.add_reader_to_group(context, first.view(), second.view());
      else code = manager_.remove_reader_from_group(context, first.view(), second.view());
      return ret(code);
    }
    case scard_ioctl::kLocateCardsA:
    case scard_ioctl::kLocateCardsW:
    case scard_ioctl::kLocateCardsByAtrA:
    case scard_ioctl::kLocateCardsByAtrW:
    case scard_ioctl::kGetStatusChangeA:
    case scard_ioctl::kGetStatusChangeW: {
      // LocateCardsA/W_Call: Context, cBytes, mszCards, cReaders, rgReaderStates. LocateCardsByATRA/W_Call: Context, cAtrs, rgAtrMasks,
      // cReaders, rgReaderStates. GetStatusChangeA/W_Call: Context, dwTimeOut, cReaders, rgReaderStates. LocateCards_Return /
      // GetStatusChange_Return.
      const bool wide = wide_even;
      const bool by_name = id == scard_ioctl::kLocateCardsA || id == scard_ioctl::kLocateCardsW;
      const bool by_atr = id == scard_ioctl::kLocateCardsByAtrA || id == scard_ioctl::kLocateCardsByAtrW;
      const Ref ref = read_ref(r);
      uint32_t timeout = 0, list_count = 0;
      bool list_present = false;
      if (by_name) list_count = r.count(kMaxMultiString), list_present = r.pointer();
      else if (by_atr) list_count = r.count(kMaxAtrMasks), list_present = r.pointer();
      else timeout = r.u32();
      const uint32_t reader_count = r.count(by_name || by_atr ? 10 : kMaxReaderStates);
      const bool states_present = r.pointer();
      const uint32_t context = read_id(r, ref);
      List<String> cards(allocator_);
      List<AtrMask> masks(allocator_);
      if (list_present && by_name) {
        const ConstByteView bytes = r.array(list_count);
        if (r.ok() && !parse_multi_string(bytes, wide, &cards, allocator_)) [[unlikely]] return answer_status(call.completion_id, ntstatus::kNoMemory);
      } else if (list_present && by_atr) {
        if (r.u32() != list_count) [[unlikely]] r.fail();
        for (uint32_t i = 0; i < list_count && r.ok(); ++i) {
          AtrMask mask;
          mask.length = r.count(kReaderStateAtrBytes);
          ByteView(mask.atr, sizeof mask.atr).copy_from(r.fixed(kReaderStateAtrBytes));
          ByteView(mask.mask, sizeof mask.mask).copy_from(r.fixed(kReaderStateAtrBytes));
          if (r.ok() && !masks.push_back(mask)) [[unlikely]] return answer_status(call.completion_id, ntstatus::kNoMemory);
        }
      } else if (list_count && (by_name || by_atr)) {
        r.fail();
      }
      UniquePointer<Wait> wait = UniquePointer<Wait>::make(allocator_, allocator_);
      if (!wait) [[unlikely]] return answer_status(call.completion_id, ntstatus::kNoMemory);
      if (r.ok()) (void)read_states(r, states_present, reader_count, wide, &wait->states, allocator_);
      if (!r.ok()) [[unlikely]] return bad();
      uint32_t code = context_code(context);
      if (code == scard::kSuccess && by_name) {
        List<StringView> views(allocator_);
        for (const String& c : cards)
          if (!views.push_back(c.view())) [[unlikely]] return answer_status(call.completion_id, ntstatus::kNoMemory);
        code = manager_.locate_cards(context, ArrayView<const StringView>(views.view()), wait->states.view());
      } else if (code == scard::kSuccess && by_atr) {
        code = manager_.locate_cards_by_atr(context, ArrayView<const AtrMask>(masks.view()), wait->states.view());
      } else if (code == scard::kSuccess) {
        code = manager_.check_status_change(context, wait->states.view());
        if (code == scard::kTimeout && timeout != 0) {
          // Nothing yet: the call waits (poll()).
          if (waits_.count() >= kMaxWaits) {
            code = scard::kNoMemory;
          } else {
            wait->kind = Wait::Kind::StatusChange;
            wait->completion_id = call.completion_id;
            wait->output_limit = call.output_limit;
            wait->context = context;
            wait->deadline_ms = timeout == kInfinite ? ~uint64_t(0) : hardware::uptime_us() / 1000 + timeout;
            if (!waits_.push_back(util::move(wait))) [[unlikely]] return answer_status(call.completion_id, ntstatus::kNoMemory);
            return true;
          }
        }
      }
      write_states(w, code, wait->states);
      return send();
    }
    case scard_ioctl::kConnectA:
    case scard_ioctl::kConnectW: {
      // ConnectA/W_Call: szReader, Connect_Common (Context, dwShareMode, dwPreferredProtocols). Connect_Return: ReturnCode, REDIR_SCARDHANDLE,
      // dwActiveProtocol.
      const bool wide = id == scard_ioctl::kConnectW;
      const bool present = r.pointer();
      const Ref ref = read_ref(r);
      const uint32_t share = r.u32();
      const uint32_t preferred = r.u32();
      String reader(allocator_);
      if (present) (void)r.string(wide, &reader);
      const uint32_t context = read_id(r, ref);
      if (!r.ok()) [[unlikely]] return bad();
      uint32_t card = 0, protocol = 0;
      uint32_t code = context_code(context);
      if (code == scard::kSuccess) code = present ? manager_.connect(context, reader.view(), share, preferred, &card, &protocol) : scard::kInvalidParameter;
      const bool ok = code == scard::kSuccess;
      uint8_t context_bytes[4], card_bytes[4];
      le32_bytes(context, context_bytes);
      le32_bytes(card, card_bytes);
      w.u32(code);
      w.u32(ok ? 4 : 0);
      w.pointer(ok);
      w.u32(ok ? 4 : 0);
      w.pointer(ok);
      w.u32(protocol);
      if (ok) w.array(ConstByteView(context_bytes, 4)), w.array(ConstByteView(card_bytes, 4));
      return send();
    }
    case scard_ioctl::kReconnect: {
      // Reconnect_Call: hCard, dwShareMode, dwPreferredProtocols, dwInitialization. Reconnect_Return: ReturnCode, dwActiveProtocol.
      const HandleRef h = read_handle(r);
      const uint32_t share = r.u32();
      const uint32_t preferred = r.u32();
      const uint32_t initialization = r.u32();
      const uint32_t card = read_card(r, h);
      if (!r.ok()) [[unlikely]] return bad();
      uint32_t protocol = 0;
      uint32_t code = card_code(card);
      if (code == scard::kSuccess) code = manager_.reconnect(card, share, preferred, initialization, &protocol);
      w.u32(code);
      w.u32(protocol);
      return send();
    }
    case scard_ioctl::kDisconnect:
    case scard_ioctl::kEndTransaction:
    case scard_ioctl::kBeginTransaction: {
      // HCardAndDisposition_Call: hCard, dwDisposition. long_Return.
      const HandleRef h = read_handle(r);
      const uint32_t disposition = r.u32();
      const uint32_t card = read_card(r, h);
      if (!r.ok()) [[unlikely]] return bad();
      uint32_t code = card_code(card);
      if (code != scard::kSuccess) return ret(code);
      if (id == scard_ioctl::kEndTransaction) return ret(manager_.end_transaction(card, disposition));
      if (id == scard_ioctl::kDisconnect) {
        if (!end_waits(0, card, scard::kInvalidHandle)) return false;
        return ret(manager_.disconnect(card, disposition));
      }
      code = manager_.try_begin_transaction(card);
      if (code != scard::kTimeout) return ret(code);
      // Another handle holds the card: the call waits until it lets go (poll()).
      if (waits_.count() >= kMaxWaits) return ret(scard::kNoMemory);
      UniquePointer<Wait> wait = UniquePointer<Wait>::make(allocator_, allocator_);
      if (!wait) [[unlikely]] return answer_status(call.completion_id, ntstatus::kNoMemory);
      wait->kind = Wait::Kind::Transaction;
      wait->completion_id = call.completion_id;
      wait->output_limit = call.output_limit;
      wait->context = manager_.context_of(card);
      wait->card = card;
      if (!waits_.push_back(util::move(wait))) [[unlikely]] return answer_status(call.completion_id, ntstatus::kNoMemory);
      return true;
    }
    case scard_ioctl::kState:
    case scard_ioctl::kStatusA:
    case scard_ioctl::kStatusW: {
      // State_Call: hCard, fpbAtrIsNULL, cbAtrLen. State_Return: ReturnCode, dwState, dwProtocol, cbAtrLen, rgAtr.
      // Status_Call: hCard, fmszReaderNamesIsNULL, cchReaderLen, cbAtrLen. Status_Return: ReturnCode, cBytes, mszReaderNames, dwState,
      // dwProtocol, pbAtr[32], cbAtrLen.
      const bool is_state = id == scard_ioctl::kState;
      const bool wide = id == scard_ioctl::kStatusW;
      const HandleRef h = read_handle(r);
      const bool is_null = r.u32() != 0;
      const uint32_t characters = is_state ? 0 : r.u32();
      const uint32_t atr_capacity = r.u32();
      const uint32_t card = read_card(r, h);
      if (!r.ok()) [[unlikely]] return bad();
      String reader(allocator_);
      uint32_t state = 0, protocol = 0, atr_length = 0;
      uint8_t atr[kMaxAtr] = {};
      uint32_t code = card_code(card);
      if (code == scard::kSuccess) code = manager_.status(card, &reader, &state, &protocol, atr, &atr_length);
      if (is_state) {
        bool with_data = false;
        if (code == scard::kSuccess) code = fit(is_null, atr_capacity, atr_length, &with_data);
        w.u32(code);
        w.u32(state);
        w.u32(protocol);
        w.u32(code == scard::kSuccess || code == scard::kInsufficientBuffer ? atr_length : 0);
        w.pointer(with_data);
        if (with_data) w.array(ConstByteView(atr, atr_length));
        return send();
      }
      ByteBuffer names(allocator_);
      bool with_names = false;
      if (code == scard::kSuccess) {
        List<String> one(allocator_);
        String copy(allocator_);
        if (!copy.append(reader.view()) || !one.push_back(util::move(copy)) || !build_multi_string(one, wide, &names)) [[unlikely]]
          return answer_status(call.completion_id, ntstatus::kNoMemory);
        code = fit(is_null, char_capacity(characters, wide), names.size(), &with_names);
        // (pbAtr holds 32 bytes: a 33-byte ATR does not fit it)
        if (code == scard::kSuccess && (atr_length > 32 || (atr_capacity != kAutoAllocate && atr_capacity < atr_length))) code = scard::kInsufficientBuffer, with_names = false;
      }
      uint8_t fixed_atr[32] = {};
      ByteView(fixed_atr, sizeof fixed_atr).copy_from(ConstByteView(atr, atr_length < 32 ? atr_length : 32));
      w.u32(code);
      w.u32(static_cast<uint32_t>(names.size()));
      w.pointer(with_names);
      w.u32(state);
      w.u32(protocol);
      w.fixed(ConstByteView(fixed_atr, sizeof fixed_atr));
      w.u32(atr_length < 32 ? atr_length : 32);
      if (with_names) w.array(names.view());
      return send();
    }
    case scard_ioctl::kTransmit: {
      // Transmit_Call: hCard, ioSendPci (dwProtocol, cbExtraBytes, pbExtraBytes), cbSendLength, pbSendBuffer, pioRecvPci, fpbRecvBufferIsNULL,
      // cbRecvLength. Transmit_Return: ReturnCode, pioRecvPci, cbRecvLength, pbRecvBuffer.
      const HandleRef h = read_handle(r);
      const uint32_t send_protocol = r.u32();
      const uint32_t send_extra = r.count(1024);
      const bool send_extra_present = r.pointer();
      const uint32_t send_length = r.count(kMaxBuffer);
      const bool send_present = r.pointer();
      const bool recv_pci_present = r.pointer();
      const bool recv_is_null = r.u32() != 0;
      const uint32_t recv_capacity = r.u32();
      const uint32_t card = read_card(r, h);
      if (send_extra_present) (void)r.array(send_extra);
      ConstByteView command;
      if (send_present) command = r.array(send_length);
      else if (send_length) r.fail();
      uint32_t recv_protocol = 0, recv_extra_length = 0;
      ConstByteView recv_extra;
      if (recv_pci_present) {
        recv_protocol = r.u32();
        recv_extra_length = r.count(1024);
        if (r.pointer()) recv_extra = r.array(recv_extra_length);
        else if (recv_extra_length) r.fail();
      }
      if (!r.ok()) [[unlikely]] return bad();
      ByteBuffer response(allocator_);
      uint32_t code = card_code(card);
      // (the response needs somewhere to go)
      if (code == scard::kSuccess && (recv_is_null || !send_present)) code = scard::kInvalidParameter;
      if (code == scard::kSuccess) code = manager_.transmit(card, send_protocol, command, &response);
      bool with_data = false;
      if (code == scard::kSuccess) code = fit(false, recv_capacity, response.size(), &with_data);
      const bool with_pci = recv_pci_present && code == scard::kSuccess;
      w.u32(code);
      w.pointer(with_pci);
      w.u32(code == scard::kSuccess || code == scard::kInsufficientBuffer ? static_cast<uint32_t>(response.size()) : 0);
      w.pointer(with_data);
      if (with_pci) {
        // The receive PCI comes back as it was: T=0 and T=1 put nothing in it.
        w.u32(recv_protocol);
        w.u32(static_cast<uint32_t>(recv_extra.size()));
        w.pointer(recv_extra.size() > 0);
        if (recv_extra.size() > 0) w.array(recv_extra);
      }
      if (with_data) w.array(response.view());
      return send();
    }
    case scard_ioctl::kControl: {
      // Control_Call: hCard, dwControlCode, cbInBufferSize, pvInBuffer, fpvOutBufferIsNULL, cbOutBufferSize. Control_Return: ReturnCode,
      // cbOutBufferSize, pvOutBuffer.
      const HandleRef h = read_handle(r);
      const uint32_t control_code = r.u32();
      const uint32_t in_length = r.count(kMaxBuffer);
      const bool in_present = r.pointer();
      const bool out_is_null = r.u32() != 0;
      const uint32_t out_capacity = r.u32();
      const uint32_t card = read_card(r, h);
      ConstByteView in;
      if (in_present) in = r.array(in_length);
      else if (in_length) r.fail();
      if (!r.ok()) [[unlikely]] return bad();
      ByteBuffer out(allocator_);
      uint32_t code = card_code(card);
      if (code == scard::kSuccess) code = manager_.control(card, control_code, in, &out);
      bool with_data = false;
      if (code == scard::kSuccess) code = fit(false, out_is_null ? 0 : out_capacity, out.size(), &with_data);
      write_bytes_return(w, code, code == scard::kSuccess || code == scard::kInsufficientBuffer ? static_cast<uint32_t>(out.size()) : 0, out.view(), with_data && out.size() > 0);
      return send();
    }
    case scard_ioctl::kGetAttrib: {
      // GetAttrib_Call: hCard, dwAttrId, fpbAttrIsNULL, cbAttrLen. GetAttrib_Return: ReturnCode, cbAttrLen, pbAttr.
      const HandleRef h = read_handle(r);
      const uint32_t attribute = r.u32();
      const bool is_null = r.u32() != 0;
      const uint32_t capacity = r.u32();
      const uint32_t card = read_card(r, h);
      if (!r.ok()) [[unlikely]] return bad();
      ByteBuffer value(allocator_);
      uint32_t code = card_code(card);
      if (code == scard::kSuccess) code = manager_.get_attrib(card, attribute, &value);
      bool with_data = false;
      if (code == scard::kSuccess) code = fit(is_null, capacity, value.size(), &with_data);
      write_bytes_return(w, code, code == scard::kSuccess || code == scard::kInsufficientBuffer ? static_cast<uint32_t>(value.size()) : 0, value.view(), with_data);
      return send();
    }
    case scard_ioctl::kSetAttrib: {
      // SetAttrib_Call: hCard, dwAttrId, cbAttrLen, pbAttr. long_Return.
      const HandleRef h = read_handle(r);
      const uint32_t attribute = r.u32();
      const uint32_t length = r.count(kMaxMultiString);
      const bool present = r.pointer();
      const uint32_t card = read_card(r, h);
      ConstByteView value;
      if (present) value = r.array(length);
      else if (length) r.fail();
      if (!r.ok()) [[unlikely]] return bad();
      const uint32_t code = card_code(card);
      return ret(code == scard::kSuccess ? manager_.set_attrib(card, attribute, value) : code);
    }
    case scard_ioctl::kGetTransmitCount: {
      // GetTransmitCount_Call: hCard. GetTransmitCount_Return: ReturnCode, cTransmitCount.
      const HandleRef h = read_handle(r);
      const uint32_t card = read_card(r, h);
      if (!r.ok()) [[unlikely]] return bad();
      uint32_t count = 0;
      uint32_t code = card_code(card);
      if (code == scard::kSuccess) code = manager_.get_transmit_count(card, &count);
      w.u32(code);
      w.u32(count);
      return send();
    }
    case scard_ioctl::kAccessStartedEvent:
    case scard_ioctl::kReleaseStartedEvent:
      // The resource manager runs (this device exists only then): its started event is set, and a reference to it holds nothing to let go.
      return ret(scard::kSuccess);
    case scard_ioctl::kReadCacheA:
    case scard_ioctl::kReadCacheW:
    case scard_ioctl::kWriteCacheA:
    case scard_ioctl::kWriteCacheW: {
      // ReadCacheA/W_Call: szLookupName, ReadCache_Common (Context, CardIdentifier, FreshnessCounter, fPbDataIsNULL, cbDataLen).
      // WriteCacheA/W_Call: szLookupName, WriteCache_Common (Context, CardIdentifier, FreshnessCounter, cbDataLen, pbData).
      // ReadCache_Return: ReturnCode, cbDataLen, pbData. long_Return.
      const bool wide = wide_even;
      const bool write = id == scard_ioctl::kWriteCacheA || id == scard_ioctl::kWriteCacheW;
      const bool name_present = r.pointer();
      const Ref ref = read_ref(r);
      const bool uuid_present = r.pointer();
      const uint32_t freshness = r.u32();
      bool is_null = false, data_present = false;
      uint32_t length = 0;
      if (write) {
        length = r.count(kMaxMultiString);
        data_present = r.pointer();
      } else {
        is_null = r.u32() != 0;
        length = r.u32();
      }
      String name(allocator_);
      if (name_present) (void)r.string(wide, &name);
      const uint32_t context = read_id(r, ref);
      uint8_t uuid[16] = {};
      if (uuid_present) ByteView(uuid, sizeof uuid).copy_from(r.fixed(16));
      ConstByteView data;
      if (write && data_present) data = r.array(length);
      else if (write && length) r.fail();
      if (!r.ok()) [[unlikely]] return bad();
      uint32_t code = context_code(context);
      if (code == scard::kSuccess && (!name_present || !uuid_present)) code = scard::kInvalidParameter;
      if (write) return ret(code == scard::kSuccess ? manager_.write_cache(context, uuid, freshness, name.view(), data) : code);
      ByteBuffer value(allocator_);
      if (code == scard::kSuccess) code = manager_.read_cache(context, uuid, freshness, name.view(), &value);
      bool with_data = false;
      if (code == scard::kSuccess) code = fit(is_null, length, value.size(), &with_data);
      write_bytes_return(w, code, code == scard::kSuccess || code == scard::kInsufficientBuffer ? static_cast<uint32_t>(value.size()) : 0, value.view(), with_data);
      return send();
    }
    case scard_ioctl::kGetReaderIcon:
    case scard_ioctl::kGetDeviceTypeId: {
      // GetReaderIcon_Call / GetDeviceTypeId_Call: Context, szReaderName (Unicode). GetReaderIcon_Return: ReturnCode, cbDataLen, pbData.
      // GetDeviceTypeId_Return: ReturnCode, dwDeviceId.
      const Ref ref = read_ref(r);
      const bool present = r.pointer();
      const uint32_t context = read_id(r, ref);
      String reader(allocator_);
      if (present) (void)r.string(true, &reader);
      if (!r.ok()) [[unlikely]] return bad();
      uint32_t code = context_code(context);
      if (code == scard::kSuccess && !present) code = scard::kInvalidParameter;
      uint32_t type = 0;
      if (code == scard::kSuccess) code = manager_.get_device_type_id(context, reader.view(), &type);
      if (id == scard_ioctl::kGetDeviceTypeId) {
        w.u32(code);
        w.u32(type);
        return send();
      }
      // A reader's icon comes from its driver package; CCID readers bring none, and Windows answers that case with SCARD_E_FILE_NOT_FOUND.
      if (code == scard::kSuccess) code = scard::kFileNotFound;
      write_bytes_return(w, code, 0, ConstByteView(), false);
      return send();
    }
    default: return answer_status(call.completion_id, ntstatus::kNotSupported);
  }
}

}  // namespace network::remote::rdp
