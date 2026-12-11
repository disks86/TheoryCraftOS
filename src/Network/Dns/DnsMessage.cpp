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

#include "Network/Dns/DnsMessage.hpp"

namespace network::dns {

namespace {
char lower(char c) { return (c >= 'A' && c <= 'Z') ? static_cast<char>(c + 32) : c; }

// Reads a (possibly compressed) name at `offset` into dotted text. Sets *next to
// the offset just past the name as it appears at `offset` (compression pointers
// are not followed for that). False on malformed data, and with `host_only` also for a label that does not belong in a host name (a dot,
// which the text could not tell from a label boundary, a space, a control or non-ASCII byte).
bool read_name(ConstByteView m, uint64_t offset, ArrayView<char> out, uint64_t* next, bool host_only = false) {
  uint64_t written = 0, jumps = 0;
  bool jumped = false;
  for (;;) {
    uint8_t b;
    if (!m.try_get(offset, &b)) [[unlikely]] return false;
    if ((b & 0xC0) == 0xC0) {  // compression pointer: the name continues elsewhere
      uint8_t low;
      if (!m.try_get(offset + 1, &low)) [[unlikely]] return false;
      if (!jumped) *next = offset + 2;
      jumped = true;
      offset = (uint64_t{static_cast<uint8_t>(b & 0x3F)} << 8) | low;
      if (++jumps > 64) return false;  // a pointer loop
    } else if (b == 0) {
      if (!jumped) *next = offset + 1;
      if (written >= out.size()) [[unlikely]] return false;
      out[written] = '\0';
      return true;
    } else if (b & 0xC0) {
      return false;  // reserved label types
    } else {
      ConstByteView label;
      if (!m.try_subview(offset + 1, b, &label)) [[unlikely]] return false;  // the label runs past the end
      if (written + b + 2 > out.size()) [[unlikely]] return false;
      if (written) out[written++] = '.';
      bool unfit = false;
      for (uint8_t c : label) {
        unfit |= (c <= ' ') | (c >= 0x7F) | (c == '.');
        out[written++] = static_cast<char>(c);
      }
      if (host_only && unfit) return false;
      offset += 1 + b;
    }
  }
}

// Copies a name into a text buffer of known size (with a NUL); false if it does not fit.
bool copy_name(ArrayView<char> to, StringView from) { return from.copy_to(to); }
}  // namespace

bool is_host_name(StringView name) {
  if (name.ends_with('.')) name = name.without_suffix(1);
  if (name.empty() || name.size() > kMaxTextName) return false;
  bool previous_dot = true, unfit = false;
  for (char ch : name) {
    const uint8_t c = static_cast<uint8_t>(ch);
    unfit |= (c <= ' ') | (c >= 0x7F) | (previous_dot & (c == '.'));
    previous_dot = c == '.';
  }
  return !unfit && !previous_dot;
}

bool names_equal(StringView a, StringView b) {
  if (a.ends_with('.')) a = a.without_suffix(1);  // ignore one trailing dot
  if (b.ends_with('.')) b = b.without_suffix(1);
  return a.equals_ignore_case(b);
}

uint32_t encode_name(StringView name, ByteView out) {
  if (name.ends_with('.')) name = name.without_suffix(1);  // an absolute name: drop the trailing dot
  if (name.empty() || name.size() > kMaxTextName) return 0;

  ByteWriter w(out);
  StringView rest = name, label;
  while (true) {  // labels are what lies between the dots, last one included
    const uint64_t dot = rest.find('.');
    label = dot == StringView::npos ? rest : rest.first(dot);
    if (label.empty() || label.size() > 63) return 0;  // empty label ("a..b") or too long
    w.u8(static_cast<uint8_t>(label.size()));
    w.bytes(label.bytes());
    if (dot == StringView::npos) break;
    rest = rest.without_prefix(dot + 1);
  }
  w.u8(0);
  return w.ok() ? static_cast<uint32_t>(w.position()) : 0;
}

uint32_t build_query(uint16_t id, StringView name, ByteView out, uint16_t type) {
  ByteWriter w(out);
  w.be16(id);
  w.be16(0x0100);  // standard query, recursion desired
  w.be16(1);       // one question
  w.be16(0);
  w.be16(0);
  w.be16(0);
  if (!w.ok()) return 0;
  // Room for the name plus the four bytes (type, class) after it.
  const uint64_t room = out.size() > kHeaderSize + 4 ? out.size() - kHeaderSize - 4 : 0;
  const uint32_t n = encode_name(name, out.subview(kHeaderSize, room));
  if (!n) return 0;
  w.reserve(n);  // the name is already in place
  w.be16(type);
  w.be16(kClassIn);
  return w.ok() ? static_cast<uint32_t>(w.position()) : 0;
}

namespace {

// The header and question of an answer: checks that `m` answers the question (id, `name`, `type_asked`) and reports its outcome. Answer
// means "no error, the answer section follows": *offset is where it starts, *answers how many records it holds, `qname` the name asked.
ParseResult check_answer(ConstByteView m, uint16_t id, StringView name, uint16_t type_asked, ArrayView<char> qname, uint64_t* offset, uint16_t* answers) {
  ByteReader in(m);
  const uint16_t wire_id = in.be16();
  const uint16_t flags = in.be16();
  const uint16_t questions = in.be16();
  *answers = in.be16();
  in.skip(4);  // authority and additional record counts
  if (!in.ok() || wire_id != id) [[unlikely]] return ParseResult::Invalid;
  if (!(flags & 0x8000) || (flags & 0x7800)) [[unlikely]] return ParseResult::Invalid;  // not a response to a standard query
  if (questions != 1) [[unlikely]] return ParseResult::Invalid;

  // The question must be the one we asked.
  uint64_t o = kHeaderSize;
  if (!read_name(m, o, qname, &o)) [[unlikely]] return ParseResult::Invalid;
  in.seek(o);
  const uint16_t qtype = in.be16(), qclass = in.be16();
  if (!in.ok()) [[unlikely]] return ParseResult::Invalid;
  if (!names_equal(StringView(qname.data()), name) || qtype != type_asked || qclass != kClassIn) [[unlikely]] return ParseResult::Invalid;
  *offset = in.position();

  if (flags & 0x0200) [[unlikely]] return ParseResult::Truncated;
  const uint8_t rcode = flags & 0x0F;
  if (rcode == 3) return ParseResult::NoSuchName;
  if (rcode != 0) [[unlikely]] return ParseResult::ServerError;
  return ParseResult::Answer;
}

// One resource record of the answer section.
struct Record {
  char owner[kMaxName + 1];
  uint16_t type;
  uint16_t klass;
  uint32_t ttl;
  uint64_t rdata_offset;  // where the record data starts in the message
  ConstByteView rdata;
};

// Reads the record at *offset and moves *offset past it. False on malformed data (the record runs past the end of the message).
bool read_record(ConstByteView m, uint64_t* offset, Record* r) {
  uint64_t o = *offset;
  if (!read_name(m, o, ArrayView<char>(r->owner), &o)) [[unlikely]] return false;
  ByteReader in(m);
  in.seek(o);
  r->type = in.be16();
  r->klass = in.be16();
  r->ttl = in.be32();
  const uint16_t rdlength = in.be16();
  r->rdata_offset = in.position();
  r->rdata = in.take(rdlength);  // the record data must lie inside the message
  if (!in.ok()) [[unlikely]] return false;
  *offset = in.position();
  return true;
}

// Follows the CNAME chain in the answer section (`answers` records from `start`) from `target` (the name asked) to the name that holds the
// records, leaving that name in `target` and lowering *min_ttl to the smallest TTL along the way. Every record must be well-formed,
// whatever it is for. Servers put the chain in order, but nothing requires it: each step looks through the whole answer section again.
// Answer, or Invalid for a malformed message or a CNAME loop.
ParseResult follow_aliases(ConstByteView m, uint64_t start, uint16_t answers, ArrayView<char> target, uint32_t* min_ttl) {
  Record r;
  for (uint32_t hop = 0;; ++hop) {
    uint64_t o = start;
    bool aliased = false;
    for (uint16_t i = 0; i < answers; ++i) {
      if (!read_record(m, &o, &r)) [[unlikely]] return ParseResult::Invalid;
      if (aliased || r.klass != kClassIn || r.type != kTypeCname || !names_equal(StringView(r.owner), StringView(target.data()))) continue;
      uint64_t unused;
      char next_storage[kMaxName + 1];
      // The alias may use compression pointers into the whole message, so it is read from there.
      if (!read_name(m, r.rdata_offset, ArrayView<char>(next_storage), &unused)) [[unlikely]] return ParseResult::Invalid;
      if (!copy_name(target, StringView(next_storage))) [[unlikely]] return ParseResult::Invalid;
      *min_ttl = r.ttl < *min_ttl ? r.ttl : *min_ttl;
      aliased = true;
    }
    if (!aliased) return ParseResult::Answer;
    if (hop >= 16) [[unlikely]] return ParseResult::Invalid;  // a CNAME loop, or a chain longer than any real one
  }
}

}  // namespace

ParseResult parse_response(ConstByteView m, uint16_t id, StringView name, Answer* answer, uint16_t type_asked) {
  char qname_storage[kMaxName + 1];
  const ArrayView<char> qname(qname_storage);
  uint64_t start = 0;
  uint16_t answers = 0;
  const ParseResult header = check_answer(m, id, name, type_asked, qname, &start, &answers);
  if (header != ParseResult::Answer) return header;

  // The CNAME chain from the name asked for (for PTR also RFC 2317's classless delegation), then that name's record of the type asked.
  char target_storage[kMaxName + 1];
  const ArrayView<char> target(target_storage);
  if (!copy_name(target, StringView(qname.data()))) [[unlikely]] return ParseResult::Invalid;
  uint32_t min_ttl = 0xFFFFFFFF;
  const ParseResult chain = follow_aliases(m, start, answers, target, &min_ttl);
  if (chain != ParseResult::Answer) [[unlikely]] return chain;
  uint64_t o = start;
  Record r;
  for (uint16_t i = 0; i < answers; ++i) {
    if (!read_record(m, &o, &r)) [[unlikely]] return ParseResult::Invalid;
    if (r.klass != kClassIn || r.type != type_asked || !names_equal(StringView(r.owner), StringView(target.data()))) continue;
    const uint32_t ttl = r.ttl < min_ttl ? r.ttl : min_ttl;
    if (type_asked == kTypePtr) {
      // The host name the record points to; it may use compression pointers into the whole message, so it is read from there. A
      // malformed one makes the message invalid; one that is no host name is passed over.
      uint64_t name_end = 0;
      char host_storage[kMaxName + 1];
      if (!read_name(m, r.rdata_offset, ArrayView<char>(host_storage), &name_end)) [[unlikely]] return ParseResult::Invalid;
      if (name_end > r.rdata_offset + r.rdata.size()) [[unlikely]] return ParseResult::Invalid;  // the name runs past its record
      if (read_name(m, r.rdata_offset, ArrayView<char>(host_storage), &name_end, true) && is_host_name(StringView(host_storage)) &&
          copy_name(ArrayView<char>(answer->host), StringView(host_storage))) {
        answer->address = IpAddress();
        answer->ttl = ttl;
        return ParseResult::Answer;
      }
    } else if ((type_asked == kTypeA && r.rdata.size() == 4) || (type_asked == kTypeAaaa && r.rdata.size() == 16)) {
      ByteReader address(r.rdata);
      if (type_asked == kTypeA) answer->address = IpAddress(Ipv4Address::read(address));
      else answer->address = IpAddress(Ipv6Address::read(address));
      answer->ttl = ttl;
      return ParseResult::Answer;
    }
  }
  return ParseResult::NoAddress;
}

ParseResult parse_srv_response(ConstByteView m, uint16_t id, StringView name, ArrayView<SrvRecord> out, uint32_t* count, uint32_t* ttl) {
  *count = 0;
  *ttl = 0;
  char qname_storage[kMaxName + 1];
  const ArrayView<char> qname(qname_storage);
  uint64_t start = 0;
  uint16_t answers = 0;
  const ParseResult header = check_answer(m, id, name, kTypeSrv, qname, &start, &answers);
  if (header != ParseResult::Answer) return header;

  // The CNAME chain from the name asked for to the name that holds the SRV records.
  char target_storage[kMaxName + 1];
  const ArrayView<char> target(target_storage);
  if (!copy_name(target, StringView(qname.data()))) [[unlikely]] return ParseResult::Invalid;
  uint32_t min_ttl = 0xFFFFFFFF;
  const ParseResult chain = follow_aliases(m, start, answers, target, &min_ttl);
  if (chain != ParseResult::Answer) [[unlikely]] return chain;
  Record r;

  // The SRV records of that name: priority, weight, port, then the target (RFC 2782).
  uint64_t o = start;
  uint32_t found = 0;
  for (uint16_t i = 0; i < answers; ++i) {
    if (!read_record(m, &o, &r)) [[unlikely]] return ParseResult::Invalid;
    if (r.klass != kClassIn || r.type != kTypeSrv || !names_equal(StringView(r.owner), StringView(target.data()))) continue;
    ByteReader fields(r.rdata);
    SrvRecord record{};
    record.priority = fields.be16();
    record.weight = fields.be16();
    record.port = fields.be16();
    if (!fields.ok()) [[unlikely]] return ParseResult::Invalid;
    char host_storage[kMaxName + 1];
    uint64_t name_end = 0;
    // (RFC 2782 forbids compression in the target, but servers use it: read from the whole message, the name itself inside the record)
    if (!read_name(m, r.rdata_offset + 6, ArrayView<char>(host_storage), &name_end)) [[unlikely]] return ParseResult::Invalid;
    if (name_end != r.rdata_offset + r.rdata.size()) [[unlikely]] return ParseResult::Invalid;
    StringView host(host_storage);
    if (host.ends_with('.')) host = host.without_suffix(1);
    min_ttl = r.ttl < min_ttl ? r.ttl : min_ttl;
    if (host.empty()) continue;  // the target ".": the service is not offered at this name
    if (!host.copy_to(ArrayView<char>(record.target))) [[unlikely]] return ParseResult::Invalid;
    ++found;
    if (*count < out.size()) out[(*count)++] = record;
  }
  if (found == 0) return ParseResult::NoAddress;
  *ttl = min_ttl;
  return ParseResult::Answer;
}

}  // namespace network::dns
