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

#include "Network/Ftp/FtpFileSystem.hpp"
#include "Crypto/Crypto.hpp"
#include "FileSystem/Path.hpp"
#include "Kernel/Thread.hpp"
#include "Network/Dns/IDnsResolver.hpp"
#include "Network/HostPort.hpp"
#include "Utility/Move.hpp"

namespace network {

using namespace filesystem;

namespace {

constexpr uint32_t kStallMs = 30000;
constexpr uint32_t kConnectMs = 10000;
constexpr uint32_t kAcceptMs = 15000;       // how long the server may take to connect back (active mode)
constexpr uint32_t kMappingSeconds = 3600;  // how long the NAT router is asked to keep a data connection's port (renewed at half time)
constexpr uint32_t kMaxConnections = 10;
constexpr uint64_t kMaxListing = 32u << 20;

bool is_digit(char c) { return c >= '0' && c <= '9'; }

bool has_control_characters(StringView text) {
  for (char c : text)
    if (c == '\r' || c == '\n' || c == 0) return true;
  return false;
}

// Splits `text` at whitespace into at most `max` tokens; *rest is what follows the last token taken (leading blanks dropped).
uint32_t tokenize(StringView text, StringView* tokens, uint32_t max, StringView* rest) {
  uint64_t i = 0;
  uint32_t count = 0;
  while (count < max) {
    while (i < text.size() && (text[i] == ' ' || text[i] == '\t')) ++i;
    if (i >= text.size()) break;
    const uint64_t start = i;
    while (i < text.size() && text[i] != ' ' && text[i] != '\t') ++i;
    tokens[count++] = text.substr(start, i - start);
  }
  while (i < text.size() && (text[i] == ' ' || text[i] == '\t')) ++i;
  *rest = text.substr(i);
  return count;
}

bool all_digits(StringView text) {
  if (text.empty()) return false;
  for (char c : text)
    if (!is_digit(c)) return false;
  return true;
}

uint64_t to_number(StringView text) {
  uint64_t v = 0;
  for (char c : text) v = v * 10 + static_cast<uint64_t>(c - '0');
  return v;
}

// The number written in `text`, which must be `least` to `most` digits and nothing else.
bool small_number(StringView text, uint64_t least, uint64_t most, uint32_t* value) {
  if (text.size() < least || text.size() > most || most > 9 || !all_digits(text)) return false;
  *value = static_cast<uint32_t>(to_number(text));
  return true;
}

// Seconds since 1970 of a date and time (UTC); false for one that does not exist, or is before 1970 or after 9999.
bool unix_from_civil(uint32_t year, uint32_t month, uint32_t day, uint32_t hour, uint32_t minute, uint32_t second, uint64_t* seconds) {
  static constexpr uint8_t kDays[12] = {31, 29, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
  if (year < 1970 || year > 9999 || month - 1 >= 12 || day - 1 >= kDays[month - 1] || hour > 23 || minute > 59 || second > 60) return false;
  const bool leap = year % 4 == 0 && (year % 100 != 0 || year % 400 == 0);
  if (month == 2 && day == 29 && !leap) return false;
  second -= second == 60;   // (a leap second is the second before it here)
  *seconds = static_cast<uint64_t>(days_from_civil(year, month, day)) * 86400 + hour * 3600 + minute * 60 + second;
  return true;
}

// "Jan" .. "Dec", in any case: 1 .. 12, or 0.
uint32_t month_of(StringView name) {
  static constexpr const char* kMonths[12] = {"jan", "feb", "mar", "apr", "may", "jun", "jul", "aug", "sep", "oct", "nov", "dec"};
  if (name.size() != 3) return 0;
  for (uint32_t i = 0; i < 12; ++i)
    if (name.equals_ignore_case(kMonths[i])) return i + 1;
  return 0;
}

// "HH:MM" (or "H:MM").
bool parse_clock(StringView text, uint32_t* hour, uint32_t* minute) {
  const uint64_t colon = text.find(':');
  return colon != StringView::npos && small_number(text.first(colon), 1, 2, hour) && small_number(text.substr(colon + 1), 2, 2, minute);
}

// The date of a Unix "ls -l" line: "Jan  2  2020", or "Jan  2 12:34" for a file changed in the last months. 0 for one that makes no sense, and
// for the second kind while the clock is not known (the year cannot be told).
uint64_t unix_list_time(StringView month_name, StringView day_text, StringView year_or_clock) {
  const uint32_t month = month_of(month_name);
  uint32_t day = 0, year = 0, hour = 0, minute = 0;
  uint64_t seconds = 0;
  if (month == 0 || !small_number(day_text, 1, 2, &day)) return 0;
  if (small_number(year_or_clock, 4, 4, &year)) return unix_from_civil(year, month, day, 0, 0, 0, &seconds) ? seconds : 0;
  if (!parse_clock(year_or_clock, &hour, &minute)) return 0;
  const uint64_t now = unix_time_now();
  if (now == 0) return 0;
  // The latest year in which the date is not in the future. (A day is allowed for: a server that lists its local time is up to 14 hours ahead
  // of UTC. February 29 may need a few years back.)
  const uint64_t limit = now + 86400;
  year = static_cast<uint32_t>(civil_from_unix(limit).year);
  for (uint32_t back = 0; back < 8; ++back)
    if (unix_from_civil(year - back, month, day, hour, minute, 0, &seconds) && seconds <= limit) return seconds;
  return 0;
}

// The date of a Windows (IIS) line: "10-02-24" or "10-02-2024" (month, day, year) and "09:15AM", "09:15PM" or "21:15". 0 for one that makes no sense.
uint64_t windows_list_time(StringView date, StringView clock) {
  uint32_t month = 0, day = 0, year = 0, hour = 0, minute = 0;
  if (date.size() < 8 || date[2] != '-' || date[5] != '-') return 0;
  if (!small_number(date.first(2), 2, 2, &month) || !small_number(date.substr(3, 2), 2, 2, &day)) return 0;
  const StringView y = date.substr(6);
  if (y.size() == 2 && small_number(y, 2, 2, &year)) year += year < 70 ? 2000 : 1900;
  else if (!small_number(y, 4, 4, &year)) return 0;
  if (clock.size() >= 2 && (clock[clock.size() - 1] | 0x20) == 'm') {
    const char half = static_cast<char>(clock[clock.size() - 2] | 0x20);
    if ((half != 'a' && half != 'p') || !parse_clock(clock.first(clock.size() - 2), &hour, &minute) || hour - 1 >= 12) return 0;
    hour = hour % 12 + (half == 'p' ? 12 : 0);   // (12AM is midnight, 12PM noon)
  } else if (!parse_clock(clock, &hour, &minute)) {
    return 0;
  }
  uint64_t seconds = 0;
  return unix_from_civil(year, month, day, hour, minute, 0, &seconds) ? seconds : 0;
}

// Text a server sent, as characters (the bytes are looked at one by one and never taken for anything wider, so any alignment will do; the view
// lives as long as the buffer it is of).
StringView text_of(ConstByteView bytes) { return StringView(reinterpret_cast<const char*>(bytes.data()), bytes.size()); }

// Six numbers of at most 255 with commas between them, from text[at] on.
bool six_numbers(StringView text, uint64_t at, uint32_t* numbers) {
  uint32_t count = 0;
  uint64_t i = at;
  while (i < text.size() && count < 6) {
    if (!is_digit(text[i])) return false;
    uint32_t v = 0;
    while (i < text.size() && is_digit(text[i])) {
      v = v * 10 + static_cast<uint32_t>(text[i] - '0');
      if (v > 255) return false;
      ++i;
    }
    numbers[count++] = v;
    if (i < text.size() && text[i] == ',') ++i;
    else break;
  }
  return count == 6;
}

bool append_octal(String* out, uint32_t value, uint32_t least_digits) {
  char digits[11];
  uint32_t count = 0;
  do {
    digits[count++] = static_cast<char>('0' + (value & 7));
    value >>= 3;
  } while (value != 0 || count < least_digits);
  while (count > 0)
    if (!out->push_back(digits[--count])) [[unlikely]] return false;
  return true;
}

bool append_hex(String* out, uint32_t value) {
  static constexpr char kDigits[] = "0123456789abcdef";
  char digits[8];
  uint32_t count = 0;
  do {
    digits[count++] = kDigits[value & 15];
    value >>= 4;
  } while (value != 0);
  while (count > 0)
    if (!out->push_back(digits[--count])) [[unlikely]] return false;
  return true;
}

}  // namespace

// ---------------------------------------------------------------------------------------------------------------------------------------- parsing

Status FtpFileSystem::map_reply(uint32_t code) {
  switch (code) {
    case 421: case 425: case 426: return Status::Network;
    case 530: case 532: return Status::LoginRequired;
    case 450: return Status::Busy;   // (file unavailable; also what some servers say for an empty folder)
    case 550: return Status::NotFound;
    case 452: case 552: return Status::NoSpace;
    case 553: return Status::AccessDenied;
    case 551: return Status::InvalidPath;
    case 500: case 501: case 502: case 504: return Status::Unsupported;
    default: return Status::IoError;
  }
}

bool FtpFileSystem::parse_passive_reply(uint32_t code, StringView text, uint16_t* port) {
  const uint64_t open = text.find('(');
  if (code == 229) {   // (|||port|)
    if (open == StringView::npos) return false;
    StringView rest = text.substr(open + 1);
    if (rest.size() < 5) [[unlikely]] return false;
    const char d = rest[0];
    if (rest[1] != d || rest[2] != d) return false;
    rest = rest.substr(3);
    const uint64_t end = rest.find(d);
    if (end == StringView::npos || end == 0 || end > 5 || !all_digits(rest.first(end))) return false;
    const uint64_t value = to_number(rest.first(end));
    if (value == 0 || value > 65535) return false;
    *port = static_cast<uint16_t>(value);
    return true;
  }
  if (code == 227) {   // (h1,h2,h3,h4,p1,p2); some servers leave the brackets out
    uint32_t numbers[6];
    bool found = false;
    if (open != StringView::npos) {
      found = six_numbers(text, open + 1, numbers);
    } else {
      for (uint64_t i = 0; i < text.size() && !found; ++i)
        if (is_digit(text[i]) && (i == 0 || !is_digit(text[i - 1]))) found = six_numbers(text, i, numbers);
    }
    if (!found) return false;
    const uint32_t value = numbers[4] * 256 + numbers[5];
    if (value == 0) return false;
    *port = static_cast<uint16_t>(value);
    return true;
  }
  return false;
}

bool FtpFileSystem::parse_host(StringView host, uint16_t default_port, StringView* name, uint16_t* port, bool* ipv6, Ipv6Address* address) {
  *name = StringView();
  *port = default_port;
  *ipv6 = false;
  if (host.empty()) [[unlikely]] return false;
  if (host[0] == '[') {
    const uint64_t close = host.find(']');
    if (close == StringView::npos || !parse_ipv6(host.substr(1, close - 1), address)) return false;
    const StringView tail = host.substr(close + 1);
    if (!tail.empty()) {
      uint32_t value = 0;
      if (tail[0] != ':' || !small_number(tail.substr(1), 1, 5, &value) || value - 1 >= 65535) return false;
      *port = static_cast<uint16_t>(value);
    }
    *name = host.substr(1, close - 1);
    *ipv6 = true;
    return true;
  }
  if (parse_ipv6(host, address)) {   // (a bare address: every colon is the address's)
    *name = host;
    *ipv6 = true;
    return true;
  }
  // (more than one colon and no address: an address with a port needs its brackets, "[::1]:21")
  const uint64_t colon = host.find(':');
  if (colon != StringView::npos && host.substr(colon + 1).find(':') != StringView::npos) return false;
  split_host_port(host, default_port, name, port);
  return !name->empty();
}

bool FtpFileSystem::append_port_argument(String* out, Ipv4Address address, uint16_t port) {
  if (port == 0) [[unlikely]] return false;
  const uint32_t parts[6] = {address.octets[0], address.octets[1], address.octets[2], address.octets[3], static_cast<uint32_t>(port >> 8), static_cast<uint32_t>(port & 255)};
  for (uint32_t i = 0; i < 6; ++i) {
    if ((i != 0 && !out->push_back(',')) || !out->append_uint(parts[i])) [[unlikely]] return false;
  }
  return true;
}

bool FtpFileSystem::append_eprt_argument(String* out, const IpAddress& address, uint16_t port) {
  if (port == 0) [[unlikely]] return false;
  if (!out->append(address.v6 ? "|2|" : "|1|")) [[unlikely]] return false;
  if (address.v6) {   // all eight groups: every server's parser takes the long form
    for (uint32_t i = 0; i < 8; ++i) {
      if ((i != 0 && !out->push_back(':')) || !append_hex(out, address.ipv6.group(i))) [[unlikely]] return false;
    }
  } else {
    for (uint32_t i = 0; i < 4; ++i) {
      if ((i != 0 && !out->push_back('.')) || !out->append_uint(address.ipv4.octets[i])) [[unlikely]] return false;
    }
  }
  return out->push_back('|') && out->append_uint(port) && out->push_back('|');
}

bool FtpFileSystem::parse_pwd_reply(StringView text, String* path) {
  path->clear();
  const uint64_t quote = text.find('"');
  if (quote == StringView::npos) {   // (no quotes: the first word)
    const StringView trimmed = text.trimmed();
    const uint64_t space = trimmed.find(' ');
    const StringView word = space == StringView::npos ? trimmed : trimmed.first(space);
    if (word.empty() || word[0] != '/' || has_control_characters(word)) return false;
    return path->assign(word);
  }
  bool closed = false;
  for (uint64_t i = quote + 1; i < text.size(); ++i) {
    const char c = text[i];
    if (c == '"') {
      if (i + 1 < text.size() && text[i + 1] == '"') {   // a doubled quote is one quote of the name
        ++i;
      } else {
        closed = true;
        break;
      }
    }
    if (c == '\r' || c == '\n' || c == 0 || !path->push_back(c)) [[unlikely]] {
      closed = false;
      break;
    }
  }
  if (!closed || path->empty() || (*path)[0] != '/') {
    path->clear();
    return false;
  }
  return true;
}

bool FtpFileSystem::parse_unix_mode_string(StringView text, uint16_t* mode) {
  static constexpr char kLetters[9] = {'r', 'w', 'x', 'r', 'w', 'x', 'r', 'w', 'x'};
  static constexpr uint16_t kSpecial[3] = {04000, 02000, 01000};
  if (text.size() != 10 && text.size() != 11) return false;
  uint32_t bits = 0;
  for (uint32_t i = 0; i < 9; ++i) {
    const char c = text[i + 1];
    const uint32_t bit = 0400u >> i;
    if (c == '-') continue;
    if (c == kLetters[i]) {
      bits |= bit;
      continue;
    }
    if (i % 3 != 2) return false;
    const char lower = i == 8 ? 't' : 's';
    if (c == lower) bits |= bit | kSpecial[i / 3];                              // the special bit, and execute
    else if (c == static_cast<char>(lower - 32)) bits |= kSpecial[i / 3];      // 'S' or 'T': the special bit without execute
    else return false;
  }
  *mode = static_cast<uint16_t>(bits);
  return true;
}

FtpFeatures FtpFileSystem::parse_features(StringView text) {
  FtpFeatures features;
  StringView rest = text;
  while (!rest.empty()) {
    const uint64_t nl = rest.find('\n');
    const StringView line = (nl == StringView::npos ? rest : rest.first(nl)).trimmed();
    rest = nl == StringView::npos ? StringView() : rest.substr(nl + 1);
    const uint64_t space = line.find(' ');
    const StringView word = space == StringView::npos ? line : line.first(space);
    const StringView parameters = space == StringView::npos ? StringView() : line.substr(space + 1).trimmed();
    if (word.equals_ignore_case("MLST")) {
      // "MLST type*;size*;modify*;UNIX.mode;": the facts the server knows, a star behind those it sends unasked.
      features.mlst = true;
      uint64_t start = 0;
      while (start < parameters.size()) {
        uint64_t end = start;
        while (end < parameters.size() && parameters[end] != ';') ++end;
        StringView fact = parameters.substr(start, end - start).trimmed();
        const bool on = !fact.empty() && fact[fact.size() - 1] == '*';
        if (on) fact = fact.first(fact.size() - 1);
        if (fact.equals_ignore_case("UNIX.mode")) {
          features.mlst_unix_mode = true;
          features.mlst_unix_mode_on = features.mlst_unix_mode_on || on;
        }
        start = end + 1;
      }
    }
    else if (word.equals_ignore_case("MDTM")) features.mdtm = true;
    else if (word.equals_ignore_case("MFMT")) features.mfmt = true;
    else if (word.equals_ignore_case("UTF8")) features.utf8 = true;
    else if (word.equals_ignore_case("EPSV")) features.epsv = true;
    else if (word.equals_ignore_case("EPRT")) features.eprt = true;
    else if (word.equals_ignore_case("REST")) features.rest_stream = features.rest_stream || parameters.equals_ignore_case("STREAM");
    else if (word.equals_ignore_case("AUTH") || word.equals_ignore_case("MFF")) {
      // A list of words: "AUTH TLS;SSL", "AUTH TLS", "MFF modify;UNIX.group;UNIX.mode;".
      const bool mff = word.size() == 3;
      uint64_t start = 0;
      while (start < parameters.size()) {
        uint64_t end = start;
        while (end < parameters.size() && parameters[end] != ';' && parameters[end] != ' ' && parameters[end] != ',') ++end;
        const StringView item = parameters.substr(start, end - start);
        if (mff) {
          features.mff_modify = features.mff_modify || item.equals_ignore_case("modify");
          features.mff_unix_mode = features.mff_unix_mode || item.equals_ignore_case("UNIX.mode");
        } else {
          features.auth_tls = features.auth_tls || item.equals_ignore_case("TLS") || item.equals_ignore_case("TLS-C");
        }
        start = end + 1;
      }
    }
  }
  return features;
}

bool FtpFileSystem::parse_time_value(StringView text, uint64_t* seconds) {
  if (text.size() < 14 || !all_digits(text.first(14))) return false;
  if (text.size() > 14 && (text[14] != '.' || !all_digits(text.substr(15)))) return false;   // (a fraction of a second: dropped)
  uint32_t part[6];
  static constexpr uint8_t kAt[6] = {0, 4, 6, 8, 10, 12}, kDigits[6] = {4, 2, 2, 2, 2, 2};
  for (uint32_t i = 0; i < 6; ++i) part[i] = static_cast<uint32_t>(to_number(text.substr(kAt[i], kDigits[i])));
  return unix_from_civil(part[0], part[1], part[2], part[3], part[4], part[5], seconds);
}

bool FtpFileSystem::append_time_value(String* out, uint64_t seconds) {
  if (seconds > 253402300799ull) [[unlikely]] return false;   // (the last second of the year 9999)
  const CivilTime t = civil_from_unix(seconds);
  const uint32_t part[6] = {static_cast<uint32_t>(t.year), t.month, t.day, t.hour, t.minute, t.second};
  char digits[14];
  uint32_t at = 0;
  for (uint32_t i = 0; i < 6; ++i) {
    const uint32_t width = i == 0 ? 4 : 2;
    uint32_t v = part[i];
    for (uint32_t k = width; k-- > 0;) {
      digits[at + k] = static_cast<char>('0' + v % 10);
      v /= 10;
    }
    at += width;
  }
  return out->append(StringView(digits, 14));
}

// "type=file;size=123;modify=2024...;perm=adfrw;UNIX.mode=0644; name"
bool FtpFileSystem::parse_mlsx_line(StringView line, DirectoryEntry* entry) {
  const uint64_t space = line.find(' ');
  if (space == StringView::npos) return false;
  const StringView facts = line.first(space), name = line.substr(space + 1);
  if (name.empty() || name.equals(".") || name.equals("..")) return false;
  bool directory = false, have_type = false, read_only = false, have_mode = false;
  uint64_t size = 0, modified = 0;
  uint32_t mode = 0;
  uint64_t start = 0;
  while (start < facts.size()) {
    uint64_t end = start;
    while (end < facts.size() && facts[end] != ';') ++end;
    const StringView fact = facts.substr(start, end - start);
    const uint64_t eq = fact.find('=');
    if (eq != StringView::npos) {
      const StringView key = fact.first(eq), value = fact.substr(eq + 1);
      if (key.equals_ignore_case("type")) {
        have_type = true;
        if (value.equals_ignore_case("dir")) directory = true;
        else if (value.equals_ignore_case("cdir") || value.equals_ignore_case("pdir")) return false;
      } else if (key.equals_ignore_case("size") && all_digits(value)) {
        size = to_number(value);
      } else if (key.equals_ignore_case("modify")) {
        if (!parse_time_value(value, &modified)) modified = 0;
      } else if (key.equals_ignore_case("perm")) {
        bool writable = false;
        for (char c : value)
          if (c == 'w' || c == 'a' || c == 'c' || c == 'm') writable = true;
        read_only = !writable;
      } else if (key.equals_ignore_case("UNIX.mode")) {   // octal, "0644" (some servers give the file type's bits too: "100644")
        // (pyftpdlib writes it the way Python does: "0o644")
        const bool prefixed = value.size() > 2 && value[0] == '0' && (value[1] == 'o' || value[1] == 'O');
        const StringView digits = prefixed ? value.substr(2) : value;
        bool octal = !digits.empty() && digits.size() <= 7;
        uint32_t bits = 0;
        for (char c : digits) {
          octal = octal && static_cast<uint32_t>(c - '0') < 8;
          bits = (bits << 3) | (static_cast<uint32_t>(c - '0') & 7);
        }
        have_mode = octal;
        mode = bits & 07777;
      }
    }
    start = end + 1;
  }
  if (!have_type) return false;
  *entry = DirectoryEntry();
  if (!entry->name.assign(name)) [[unlikely]] return false;
  entry->type = directory ? NodeType::Directory : NodeType::File;
  entry->size = directory ? 0 : size;
  entry->read_only = !directory && read_only;
  entry->modified = modified;
  entry->unix_mode = static_cast<uint16_t>(have_mode ? mode : 0);
  entry->unix_mode_known = have_mode;
  return true;
}

bool FtpFileSystem::parse_list_line(StringView line, DirectoryEntry* entry) {
  StringView tokens[9], rest;
  const uint32_t count = tokenize(line, tokens, 9, &rest);
  if (count < 4) return false;
  // Windows (IIS): "10-02-24  09:15AM       <DIR>          name" or "...AM      1234 name".
  if (tokens[0].size() >= 8 && is_digit(tokens[0][0]) && tokens[0][2] == '-' && count >= 4 && (tokens[2].equals("<DIR>") || all_digits(tokens[2]))) {
    StringView t[3], name;
    tokenize(line, t, 3, &name);
    if (name.empty() || name.equals(".") || name.equals("..")) return false;
    *entry = DirectoryEntry();
    if (!entry->name.assign(name)) [[unlikely]] return false;
    const bool directory = t[2].equals("<DIR>");
    entry->type = directory ? NodeType::Directory : NodeType::File;
    entry->size = directory ? 0 : to_number(t[2]);
    entry->modified = windows_list_time(t[0], t[1]);
    return true;
  }
  // Unix: "drwxr-xr-x 2 owner group 4096 Jan  1 12:00 name" (the group is missing on some servers).
  const char kind = tokens[0].empty() ? 0 : tokens[0][0];
  if (tokens[0].size() < 10 || (kind != '-' && kind != 'd' && kind != 'l')) return false;
  uint32_t size_index;
  uint32_t name_after;
  if (count >= 5 && all_digits(tokens[4])) {
    size_index = 4;
    name_after = 8;
  } else if (count >= 4 && all_digits(tokens[3])) {
    size_index = 3;
    name_after = 7;
  } else {
    return false;
  }
  StringView t[9], name;
  if (tokenize(line, t, name_after, &name) < name_after) return false;
  if (kind == 'l') {
    const uint64_t arrow = name.find(StringView(" -> "));
    if (arrow != StringView::npos) name = name.first(arrow);
  }
  if (name.empty() || name.equals(".") || name.equals("..")) return false;
  *entry = DirectoryEntry();
  if (!entry->name.assign(name)) [[unlikely]] return false;
  entry->type = kind == 'd' ? NodeType::Directory : NodeType::File;
  entry->size = kind == 'd' ? 0 : to_number(t[size_index]);
  entry->read_only = kind != 'd' && tokens[0][2] != 'w';
  entry->modified = unix_list_time(t[size_index + 1], t[size_index + 2], t[size_index + 3]);
  entry->unix_mode_known = parse_unix_mode_string(tokens[0], &entry->unix_mode);
  if (!entry->unix_mode_known) entry->unix_mode = 0;
  return true;
}

// ---------------------------------------------------------------------------------------------------------------------------------------- connections of a server

bool FtpFileSystem::Settings::copy_from(const Settings& other) {
  if (!name.assign(other.name.view()) || !user.assign(other.user.view()) || !password.assign(other.password.view()) || !proxy.assign(other.proxy)) [[unlikely]] return false;
  port = other.port;
  ipv6 = other.ipv6;
  address6 = other.address6;
  has_login = other.has_login;
  security = other.security;
  data_mode = other.data_mode;
  active_address = other.active_address;
  fixed_address = other.fixed_address;
  active_first = other.active_first;
  active_last = other.active_last;
  return true;
}

// A connection that is the holder's alone until this goes away.
class FtpFileSystem::Lease {
 public:
  Lease() = default;
  ~Lease() { end(); }
  Lease(const Lease&) = delete;
  Lease& operator=(const Lease&) = delete;

  void begin(FtpFileSystem& fs, const SharedPointer<Server>& server, const SharedPointer<Connection>& connection) {
    fs_ = &fs;
    server_ = server;
    connection_ = connection;
  }
  void end() {
    if (!fs_) return;
    fs_->release(server_, connection_);
    fs_ = nullptr;
    server_ = SharedPointer<Server>();
    connection_ = SharedPointer<Connection>();
  }
  Connection& c() { return *connection_; }
  const SharedPointer<Connection>& connection() const { return connection_; }

 private:
  FtpFileSystem* fs_ = nullptr;
  SharedPointer<Server> server_;
  SharedPointer<Connection> connection_;
};

Status FtpFileSystem::acquire(const SharedPointer<Server>& server, const Settings* expected, Lease* lease) {
  SharedPointer<Connection> chosen;
  {
    kernel::ScopedMutex lock(mutex_);
    for (;;) {
      if (!server->settings || (expected && server->settings.get() != expected)) return Status::Network;
      for (const SharedPointer<Connection>& c : server->connections.view())
        if (!c->busy && !c->parked) {
          chosen = c;
          break;
        }
      if (!chosen && server->connections.count() < server->limit) {
        chosen = SharedPointer<Connection>::make(allocator_, allocator_, *server, server->settings);
        if (!chosen || !server->connections.push_back(chosen)) [[unlikely]] return Status::OutOfMemory;
      }
      if (!chosen) {   // one that a file holds between two calls: its transfer is ended below
        for (const SharedPointer<Connection>& c : server->connections.view())
          if (!c->busy) {
            chosen = c;
            break;
          }
      }
      if (chosen) break;
      idle_.wait(mutex_, 20000);   // every connection is in the middle of a call
    }
    chosen->busy = true;
    chosen->parked = false;
  }
  lease->begin(*this, server, chosen);
  if (chosen->owner) {
    Transfer* transfer = chosen->owner;
    transfer->stop(*chosen);
    chosen->owner = nullptr;
  }
  return Status::Ok;
}

bool FtpFileSystem::acquire_exact(const SharedPointer<Server>& server, const SharedPointer<Connection>& connection, Lease* lease) {
  {
    kernel::ScopedMutex lock(mutex_);
    for (;;) {
      if (connection->retired) return false;
      if (!connection->busy) break;
      idle_.wait(mutex_, 20000);
    }
    connection->busy = true;
    connection->parked = false;
  }
  lease->begin(*this, server, connection);
  return true;
}

void FtpFileSystem::release(const SharedPointer<Server>& server, const SharedPointer<Connection>& connection) {
  Connection& c = *connection;
  if (c.cancelled() || (c.control && c.control->failed())) drop_connection(c);
  bool close = false;
  {
    kernel::ScopedMutex lock(mutex_);
    c.busy = false;
    const bool surplus = !c.owner && server->connections.count() > server->limit;
    if (!c.control || surplus || c.cancelled()) {
      for (uint64_t i = 0; i < server->connections.count(); ++i)
        if (server->connections[i].get() == &c) {
          server->connections.remove_at(i);
          break;
        }
      c.retired = true;
      close = true;
    } else {
      c.parked = c.owner != nullptr;
    }
    if (server->connections.count() == 0) server->has_certificate = false;
    idle_.notify_all();
  }
  if (close) drop_connection(c);   // (retired: nobody else can come by it any more)
}

void FtpFileSystem::retire_connections(Server& server, List<SharedPointer<Connection>>* idle) {
  for (uint64_t i = server.connections.count(); i-- > 0;) {
    const SharedPointer<Connection> c = server.connections[i];
    if (c->busy) {   // its thread gives up at its next wait, and takes it out of the list
      __atomic_store_n(&c->doomed, true, __ATOMIC_RELEASE);
      continue;
    }
    c->busy = true;   // (ours now, to close)
    c->parked = false;
    server.connections.remove_at(i);
    if (!idle->push_back(c)) [[unlikely]] {
      // No memory to hand it on: it closes when its last holder lets go. A file that had a transfer on it starts over.
      c->retired = true;
    }
  }
  if (server.connections.count() == 0) server.has_certificate = false;
}

void FtpFileSystem::close_retired(List<SharedPointer<Connection>>& idle) {
  for (SharedPointer<Connection>& c : idle.view()) {
    if (c->owner) {   // an upload under way is completed with what was sent
      Transfer* transfer = c->owner;
      transfer->stop(*c);
      c->owner = nullptr;
    }
    drop_connection(*c);
  }
  if (idle.count() == 0) return;
  kernel::ScopedMutex lock(mutex_);
  for (SharedPointer<Connection>& c : idle.view()) {
    c->busy = false;
    c->retired = true;
  }
  idle_.notify_all();
}

// ---------------------------------------------------------------------------------------------------------------------------------------- files

// The fields marked "connection's" are touched only by the thread that has the file's connection busy: the file's own calls, or a call
// that takes the connection away between two of them (stop()). The others are the file's own (one call at a time: mutex_).
class FtpFileSystem::File final : public IFile, public Transfer {
 public:
  File(FtpFileSystem& fs, SharedPointer<Server> server, SharedPointer<Settings> settings, StringView path, uint64_t size, bool writable, bool create_pending)
      : fs_(fs), server_(util::move(server)), settings_(util::move(settings)), path_(fs.allocator_), size_(size), writable_(writable), create_pending_(create_pending) {
    usable_ = path_.assign(path);
  }
  ~File() {
    if (attached_) {
      Lease lease;
      if (fs_.acquire_exact(server_, connection_, &lease) && connection_->owner == this) {
        stop(*connection_);
        connection_->owner = nullptr;
      }
    }
    if (create_pending_ && usable_ && !broken_) {
      Lease lease;
      if (hold(&lease) == Status::Ok) (void)end_upload_with_empty(lease.c());
    }
  }
  uint64_t size() const override { return size_; }

  // (Transfer) The connection is wanted by someone else, who has it now.
  void stop(Connection& c) override {
    if (uploading_) {
      const Status s = end_upload(c);
      if (s != Status::Ok) taken_status_ = s;
    }
    if (reading_) (void)end_download(c, true);
    forget_transfer();
  }
  void lost() override {
    if (uploading_) taken_status_ = Status::Network;
    forget_transfer();
  }

  Status read(uint64_t offset, ByteView buffer, uint64_t* transferred) override {
    kernel::ScopedMutex guard(mutex_);
    *transferred = 0;
    Lease lease;
    Status s = hold(&lease);
    if (s != Status::Ok) [[unlikely]] return s;
    s = read_on(lease.c(), offset, buffer, transferred);
    remember(lease.c());
    return s;
  }

  Status write(uint64_t offset, ConstByteView bytes, uint64_t* transferred) override {
    kernel::ScopedMutex guard(mutex_);
    *transferred = 0;
    if (!writable_) [[unlikely]] return Status::ReadOnly;
    if (broken_) [[unlikely]] return Status::Network;
    if (bytes.empty()) return Status::Ok;
    Lease lease;
    Status s = hold(&lease);
    if (s != Status::Ok) [[unlikely]] return s;
    s = write_on(lease.c(), offset, bytes, transferred);
    remember(lease.c());
    return s;
  }

  Status resize(uint64_t new_size) override {
    kernel::ScopedMutex guard(mutex_);
    if (!writable_) [[unlikely]] return Status::ReadOnly;
    if (broken_) [[unlikely]] return Status::Network;
    if (new_size == size_) return Status::Ok;
    if (new_size != 0) [[unlikely]] return Status::Unsupported;
    Lease lease;
    Status s = hold(&lease);
    if (s != Status::Ok) [[unlikely]] return s;
    Connection& c = lease.c();
    if (reading_) (void)end_download(c, true);
    if (uploading_) s = end_upload(c);
    if (s == Status::Ok) s = take_status();
    if (s == Status::Ok) s = end_upload_with_empty(c);
    remember(c);
    return s;
  }

  Status flush() override {
    kernel::ScopedMutex guard(mutex_);
    if (broken_) [[unlikely]] return Status::Network;
    if (!was_uploading_ && !(create_pending_ && writable_)) return Status::Ok;
    Lease lease;
    Status s = hold(&lease);
    if (s != Status::Ok) [[unlikely]] return s;
    Connection& c = lease.c();
    if (uploading_) s = end_upload(c);
    if (s == Status::Ok) s = take_status();   // (how an upload ended that another call had to end)
    if (s == Status::Ok && create_pending_ && writable_) s = end_upload_with_empty(c);
    remember(c);
    return s;
  }

 private:
  // A connection for one call: the one the file's transfer runs on, as long as it is there, else any.
  Status hold(Lease* lease) {
    if (!usable_) [[unlikely]] return Status::OutOfMemory;
    if (attached_) {
      if (fs_.acquire_exact(server_, connection_, lease)) {
        Connection& c = *connection_;
        if (c.owner != this) {   // the transfer was ended by another call; the connection will do for this one all the same
          forget_transfer();
          attached_ = false;
          if (c.owner) {   // (once the transfer that runs on it now has given way in turn)
            Transfer* other = c.owner;
            other->stop(c);
            c.owner = nullptr;
          }
        }
        return Status::Ok;
      }
      forget_transfer();   // (the connection went away, and the transfer with it)
      attached_ = false;
    }
    connection_ = SharedPointer<Connection>();
    const Status s = fs_.acquire(server_, settings_.get(), lease);
    if (s != Status::Ok) [[unlikely]] return s;
    connection_ = lease->connection();
    return Status::Ok;
  }
  // What the next call needs to know of this one, noted while the connection is still held.
  void remember(Connection& c) {
    attached_ = c.owner == this;
    was_uploading_ = attached_ && uploading_;
  }
  Status take_status() {
    const Status s = taken_status_;
    taken_status_ = Status::Ok;
    return s;
  }
  void forget_transfer() {
    if (data_.open()) data_.socket->abort();
    if (data_.listener) data_.listener->abort();
    data_ = Data();
    reading_ = false;
    uploading_ = false;
  }
  // The transfer broke: the server's reply to it, if any, would be taken for the next command's, so the connection goes too.
  void fail_transfer(Connection& c) {
    if (c.owner == this) c.owner = nullptr;
    forget_transfer();
    fs_.drop_connection(c);
  }

  Status read_on(Connection& c, uint64_t offset, ByteView buffer, uint64_t* transferred) {
    if (uploading_) {
      const Status s = end_upload(c);
      if (s != Status::Ok) [[unlikely]] return s;
    }
    if (offset >= size_ || buffer.empty()) return Status::Ok;
    if (!reading_ || offset != data_position_) {
      if (reading_) (void)end_download(c, true);
      const Status s = begin_download(c, offset);
      if (s != Status::Ok) [[unlikely]] return s;
    }
    uint64_t done = 0;
    while (done < buffer.size()) {
      uint32_t got = 0;
      const Status s = fs_.data_read(c, data_, buffer.subview(done, buffer.size() - done), &got);
      if (s != Status::Ok) [[unlikely]] {
        *transferred = done;
        fail_transfer(c);
        return s;
      }
      if (got == 0) {   // the end of the data: the file's end, unless the server says the transfer failed
        const Status e = end_download(c, false);
        if (e != Status::Ok && done == 0) [[unlikely]] return e;
        break;
      }
      done += got;
      data_position_ += got;
    }
    *transferred = done;
    return Status::Ok;
  }

  Status write_on(Connection& c, uint64_t offset, ConstByteView bytes, uint64_t* transferred) {
    if (reading_) (void)end_download(c, true);
    Status s = take_status();
    if (s != Status::Ok) [[unlikely]] {   // the upload so far did not arrive: what follows cannot be put after it
      broken_ = true;
      return s;
    }
    if (!uploading_) {
      if (offset != 0 && offset != size_) [[unlikely]] return Status::Unsupported;   // (FTP writes whole files from the start, or append)
      s = begin_upload(c, offset == 0 ? "STOR" : "APPE");
      if (s != Status::Ok) [[unlikely]] return s;
      if (offset == 0) size_ = 0;
      upload_position_ = offset;
    } else if (offset != upload_position_) [[unlikely]] {
      return Status::Unsupported;
    }
    s = fs_.data_write(c, data_, bytes);
    if (s != Status::Ok) [[unlikely]] {
      fail_transfer(c);
      broken_ = true;   // (nobody knows how much of it the server has)
      return s;
    }
    upload_position_ += bytes.size();
    if (upload_position_ > size_) size_ = upload_position_;
    create_pending_ = false;
    *transferred = bytes.size();
    return Status::Ok;
  }

  Status begin_download(Connection& c, uint64_t offset) {
    Status s = Status::Network;
    for (int attempt = 0; attempt < 2; ++attempt) {
      s = fs_.start_transfer(c, "RETR", path_.view(), offset, &data_);
      if (s != Status::Network || c.control) break;   // (not: an idle connection the server had closed, which is made again)
    }
    if (s != Status::Ok) [[unlikely]] return s;
    reading_ = true;
    data_position_ = offset;
    c.owner = this;
    return Status::Ok;
  }

  Status end_download(Connection& c, bool abort) {
    if (!reading_) return Status::Ok;
    reading_ = false;
    if (c.owner == this) c.owner = nullptr;
    return fs_.finish_transfer(c, data_, abort);
  }

  Status begin_upload(Connection& c, const char* verb) {
    Status s = Status::Network;
    for (int attempt = 0; attempt < 2; ++attempt) {
      s = fs_.start_transfer(c, verb, path_.view(), 0, &data_);
      if (s != Status::Network || c.control) break;
    }
    if (s != Status::Ok) return s == Status::NotFound ? Status::AccessDenied : s;
    uploading_ = true;
    c.owner = this;
    return Status::Ok;
  }

  Status end_upload(Connection& c) {
    if (!uploading_) return Status::Ok;
    uploading_ = false;
    if (c.owner == this) c.owner = nullptr;
    const Status s = fs_.finish_transfer(c, data_, false);
    return s == Status::NotFound ? Status::AccessDenied : s;
  }

  Status end_upload_with_empty(Connection& c) {
    create_pending_ = false;
    const Status s = begin_upload(c, "STOR");
    if (s != Status::Ok) [[unlikely]] return s;
    size_ = 0;
    return end_upload(c);
  }

  FtpFileSystem& fs_;
  const SharedPointer<Server> server_;
  const SharedPointer<Settings> settings_;   // the server's when the file was opened: the file ends with them
  kernel::Mutex mutex_;
  String path_;
  bool usable_ = false;
  uint64_t size_;
  bool writable_;
  bool create_pending_;       // made empty on the server when closed or flushed, if nothing was written
  bool broken_ = false;       // an upload failed half way: writing on would put the rest after a hole
  SharedPointer<Connection> connection_;   // the one used last
  bool attached_ = false;     // a transfer was under way on connection_ when the last call ended
  bool was_uploading_ = false;
  uint64_t data_position_ = 0, upload_position_ = 0;
  // The connection's:
  Data data_;
  bool reading_ = false, uploading_ = false;
  Status taken_status_ = Status::Ok;   // how an upload ended that was ended for the file
};

class FtpFileSystem::ListDirectory final : public IDirectory {
 public:
  explicit ListDirectory(allocators::IAllocator& allocator) : entries_(allocator) {}
  List<DirectoryEntry>& entries() { return entries_; }
  bool add_name(StringView name) {
    DirectoryEntry e;
    if (!e.name.assign(name)) return true;
    e.type = NodeType::Directory;
    return entries_.push_back(e);
  }
  Status next(DirectoryEntry* entry) override {
    if (index_ >= entries_.count()) return Status::EndOfDirectory;
    *entry = entries_[index_++];
    return Status::Ok;
  }
  void rewind() override { index_ = 0; }

 private:
  List<DirectoryEntry> entries_;
  uint64_t index_ = 0;
};

// ---------------------------------------------------------------------------------------------------------------------------------------- servers

FtpFileSystem::FtpFileSystem(IServerNetwork& network, allocators::IAllocator& allocator, const FtpEnvironment& environment)
    : network_(network), allocator_(allocator), environment_(environment), servers_(allocator) {}

FtpFileSystem::~FtpFileSystem() {
  List<SharedPointer<Connection>> idle(allocator_);
  {
    kernel::ScopedMutex lock(mutex_);
    for (SharedPointer<Server>& s : servers_.view()) {
      s->settings = SharedPointer<Settings>();
      retire_connections(*s, &idle);
    }
  }
  close_retired(idle);
}

FileSystemInfo FtpFileSystem::info() const {
  FileSystemInfo result;
  result.type_name.assign("ftps");
  return result;
}

bool FtpFileSystem::trust_key(StringView host, String* key) {
  StringView name;
  uint16_t port = 21;
  bool ipv6 = false;
  Ipv6Address address;
  if (!parse_host(host, 21, &name, &port, &ipv6, &address)) {   // (not a server's name: filed as it stands)
    name = host;
    port = 21;
    ipv6 = false;
  }
  key->clear();
  if (!key->append(ipv6 ? "ftps:[" : "ftps:")) [[unlikely]] return false;
  for (char c : name) {
    if (!key->push_back(c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : c)) [[unlikely]] return false;
  }
  return key->append(ipv6 ? "]:" : ":") && key->append_uint(port);
}

SharedPointer<FtpFileSystem::Server> FtpFileSystem::find_server(StringView host, bool create) {
  for (SharedPointer<Server>& s : servers_.view())
    if (s->host.view().equals_ignore_case(host)) return s;
  if (!create) return SharedPointer<Server>();
  SharedPointer<Server> server = SharedPointer<Server>::make(allocator_, allocator_);
  SharedPointer<Settings> settings = SharedPointer<Settings>::make(allocator_, allocator_);
  if (!server || !settings || !server->host.assign(host)) [[unlikely]] return SharedPointer<Server>();
  StringView name;
  if (!parse_host(host, 21, &name, &settings->port, &settings->ipv6, &settings->address6)) {
    // Not a name a server can have (brackets around something else than an address): kept as typed, and never found on the network.
    name = host;
    settings->port = 21;
    settings->ipv6 = false;
  }
  if (!settings->name.assign(name)) [[unlikely]] return SharedPointer<Server>();
  server->settings = util::move(settings);
  if (!servers_.push_back(server)) [[unlikely]] return SharedPointer<Server>();
  return server;
}

SharedPointer<FtpFileSystem::Server> FtpFileSystem::server_for(StringView host) {
  kernel::ScopedMutex lock(mutex_);
  return find_server(host, true);
}

template <typename Change>
void FtpFileSystem::change_settings(StringView host, Change change) {
  List<SharedPointer<Connection>> idle(allocator_);
  {
    kernel::ScopedMutex lock(mutex_);
    SharedPointer<Server> server = find_server(host, true);
    if (!server) [[unlikely]] return;
    SharedPointer<Settings> settings = SharedPointer<Settings>::make(allocator_, allocator_);
    if (!settings || !settings->copy_from(*server->settings)) [[unlikely]] return;
    if (!change(*settings)) [[unlikely]] return;
    server->settings = util::move(settings);
    retire_connections(*server, &idle);
  }
  close_retired(idle);
}

void FtpFileSystem::set_credentials(StringView host, StringView user, StringView password) {
  change_settings(host, [&](Settings& s) {
    s.has_login = true;
    return s.user.assign(user) && s.password.assign(password);
  });
}

void FtpFileSystem::set_security(StringView host, FtpSecurity security) {
  change_settings(host, [&](Settings& s) {
    s.security = security;
    return true;
  });
}

FtpSecurity FtpFileSystem::security(StringView host) {
  kernel::ScopedMutex lock(mutex_);
  const SharedPointer<Server> server = find_server(host, false);
  return server ? server->settings->security : FtpSecurity::Auto;
}

void FtpFileSystem::set_data_mode(StringView host, FtpDataMode mode) {
  change_settings(host, [&](Settings& s) {
    s.data_mode = mode;
    return true;
  });
}

FtpDataMode FtpFileSystem::data_mode(StringView host) {
  kernel::ScopedMutex lock(mutex_);
  const SharedPointer<Server> server = find_server(host, false);
  return server ? server->settings->data_mode : FtpDataMode::Passive;
}

void FtpFileSystem::set_port_mapper(IPortMapper* mapper) { __atomic_store_n(&mapper_, mapper, __ATOMIC_RELEASE); }

bool FtpFileSystem::set_active_address(StringView host, FtpActiveAddress mode, const IpAddress& fixed) {
  if (mode == FtpActiveAddress::Fixed && (fixed.is_unspecified() || fixed.is_multicast())) return false;
  change_settings(host, [&](Settings& s) {
    s.active_address = mode;
    s.fixed_address = mode == FtpActiveAddress::Fixed ? fixed : IpAddress();
    return true;
  });
  return true;
}

FtpActiveAddress FtpFileSystem::active_address(StringView host, IpAddress* fixed) {
  kernel::ScopedMutex lock(mutex_);
  const SharedPointer<Server> server = find_server(host, false);
  if (fixed) *fixed = server ? server->settings->fixed_address : IpAddress();
  return server ? server->settings->active_address : FtpActiveAddress::Automatic;
}

bool FtpFileSystem::set_active_ports(StringView host, uint16_t first, uint16_t last) {
  if (first == 0 || first > last) return false;
  change_settings(host, [&](Settings& s) {
    s.active_first = first;
    s.active_last = last;
    return true;
  });
  return true;
}

void FtpFileSystem::active_ports(StringView host, uint16_t* first, uint16_t* last) {
  kernel::ScopedMutex lock(mutex_);
  const SharedPointer<Server> server = find_server(host, false);
  *first = server ? server->settings->active_first : 49152;
  *last = server ? server->settings->active_last : 65535;
}

bool FtpFileSystem::behind_nat(const IpAddress& local, const IpAddress& peer) {
  if (local.v6 || peer.v6) return false;   // (IPv6 has no NAT to speak of)
  // 10/8, 172.16/12, 192.168/16 (RFC 1918), 100.64/10 (RFC 6598, the provider's NAT), 169.254/16 (link-local)
  const auto is_private = [](Ipv4Address a) {
    const uint32_t v = a.value();
    return ((v >> 24) == 10) | ((v >> 20) == (172u << 4 | 1)) | ((v >> 16) == (192u << 8 | 168)) | ((v >> 22) == (100u << 2 | 1)) | ((v >> 16) == (169u << 8 | 254));
  };
  const Ipv4Address p = peer.ipv4;
  const bool peer_public = !is_private(p) && !p.is_loopback() && !p.is_unspecified() && !p.is_multicast() && !p.is_limited_broadcast();
  return is_private(local.ipv4) && peer_public;
}

void FtpFileSystem::set_proxy(StringView host, const ProxySettings& proxy) {
  change_settings(host, [&](Settings& s) { return s.proxy.assign(proxy); });
}

void FtpFileSystem::set_connection_limit(StringView host, uint32_t limit) {
  kernel::ScopedMutex lock(mutex_);
  SharedPointer<Server> server = find_server(host, true);
  if (!server) [[unlikely]] return;
  server->limit = limit < 1 ? 1 : limit > kMaxConnections ? kMaxConnections : limit;
  idle_.notify_all();   // (a call that waits for a connection may now make one)
}

uint32_t FtpFileSystem::connection_limit(StringView host) {
  kernel::ScopedMutex lock(mutex_);
  const SharedPointer<Server> server = find_server(host, false);
  return server ? server->limit : 1;
}

void FtpFileSystem::forget(StringView host) {
  List<SharedPointer<Connection>> idle(allocator_);
  {
    kernel::ScopedMutex lock(mutex_);
    for (uint64_t i = 0; i < servers_.count(); ++i)
      if (servers_[i]->host.view().equals_ignore_case(host)) {
        servers_[i]->settings = SharedPointer<Settings>();   // (its open files end here)
        retire_connections(*servers_[i], &idle);
        servers_.remove_at(i);
        break;
      }
    idle_.notify_all();
  }
  close_retired(idle);
}

Status FtpFileSystem::home_folder(StringView host, String* path) {
  path->clear();
  if (host.empty()) [[unlikely]] return Status::InvalidArgument;
  const SharedPointer<Server> server = server_for(host);
  if (!server) [[unlikely]] return Status::OutOfMemory;
  Lease lease;
  Status s = acquire(server, nullptr, &lease);
  if (s != Status::Ok) [[unlikely]] return s;
  Connection& c = lease.c();
  s = ensure_connected(c);
  if (s != Status::Ok) return s;
  if (c.home_status != Status::Ok) return c.home_status;
  return path->assign(c.home.view()) ? Status::Ok : Status::OutOfMemory;
}

// ---------------------------------------------------------------------------------------------------------------------------------------- the control connection

void FtpFileSystem::drop_connection(Connection& c) {
  if (c.owner) {
    Transfer* transfer = c.owner;
    c.owner = nullptr;
    transfer->lost();
  }
  if (c.control) c.control->abort();
  c.control = SharedPointer<ITcpSocket>();
  c.control_tls = nullptr;
}

Status FtpFileSystem::secure(Connection& c, SharedPointer<ITcpSocket> inner, SharedPointer<ITcpSocket>* out, TlsSocket** tls) {
  const Settings& settings = *c.settings;
  TlsConfig config;
  Ipv4Address literal;
  const bool is_ipv4 = !settings.ipv6 && parse_ipv4(settings.name.view(), &literal);
  config.server_name = is_ipv4 || settings.ipv6 ? nullptr : settings.name.c_str();
  config.server_ipv4 = is_ipv4 ? literal.value() : 0;
  config.has_server_ipv6 = settings.ipv6;
  config.server_ipv6 = settings.address6;
  config.trust = environment_.roots;
  config.verify_certificates = environment_.roots != nullptr;
  config.clock = environment_.clock;
  config.clock_context = environment_.clock_context;
  config.random = environment_.random;
  SharedPointer<ITcpSocket> socket = SharedPointer<ITcpSocket>::make_as<TlsSocket>(allocator_, *c.stack, allocator_, config, util::move(inner));
  if (!socket) [[unlikely]] return Status::OutOfMemory;
  TlsSocket* t = static_cast<TlsSocket*>(socket.get());
  const uint64_t started = c.stack->now_ms();
  while (!t->handshake_complete()) {
    if (t->failed() || t->error() != TlsError::None) {
      socket->abort();
      return t->error() == TlsError::Certificate ? Status::UntrustedHost : Status::Network;
    }
    if (c.stack->now_ms() - started > kStallMs || c.cancelled()) {
      socket->abort();
      return Status::Network;
    }
    c.stack->poll();
    kernel::sleep_us(100);
  }
  uint8_t fingerprint[32];
  crypto::hash(crypto::HashKind::Sha256, t->server_certificate(), fingerprint);
  {
    // Every connection of the server shows the certificate its first one showed.
    kernel::ScopedMutex lock(mutex_);
    if (c.server.has_certificate && !ConstByteView(c.server.certificate).equals(ConstByteView(fingerprint))) [[unlikely]] {
      socket->abort();
      return Status::UntrustedHost;
    }
  }
  if (!environment_.roots) {   // no certificate authorities: the first certificate seen is the one to expect
    if (!environment_.trust) {
      socket->abort();
      return Status::UntrustedHost;
    }
    String key(allocator_);
    if (!trust_key(c.server.host.view(), &key)) [[unlikely]] {
      socket->abort();
      return Status::OutOfMemory;
    }
    const HostTrust::Result trusted = environment_.trust->check(key.view(), fingerprint);
    if (trusted == HostTrust::Result::Changed || trusted == HostTrust::Result::Unconfirmed) {   // (not the one expected, or one nobody agreed to yet)
      socket->abort();
      return Status::UntrustedHost;
    }
    if (trusted == HostTrust::Result::OutOfMemory) [[unlikely]] {
      socket->abort();
      return Status::OutOfMemory;
    }
  }
  {
    kernel::ScopedMutex lock(mutex_);
    if (!c.server.has_certificate) {
      (void)ByteView(c.server.certificate).copy_from(ConstByteView(fingerprint));
      c.server.has_certificate = true;
    }
  }
  *out = util::move(socket);
  *tls = t;
  return Status::Ok;
}

Status FtpFileSystem::send_line(Connection& c, StringView line) {
  if (!c.control) return Status::Network;
  ByteBuffer bytes(allocator_);
  if (!bytes.append(line.bytes()) || !bytes.put8('\r') || !bytes.put8('\n')) [[unlikely]] return Status::OutOfMemory;
  ConstByteView rest = bytes.view();
  c.last_progress_ms = c.stack->now_ms();
  while (!rest.empty()) {
    if (c.control->failed()) {
      drop_connection(c);
      return Status::Network;
    }
    const uint32_t n = c.control->send(rest);
    if (n > 0) {
      rest = rest.subview(n);
      c.last_progress_ms = c.stack->now_ms();
      continue;
    }
    if (c.stack->now_ms() - c.last_progress_ms > kStallMs || c.cancelled()) {
      drop_connection(c);
      return Status::Network;
    }
    c.stack->poll();
    kernel::sleep_us(100);
  }
  return Status::Ok;
}

Status FtpFileSystem::read_reply(Connection& c, uint32_t* code, String* text) {
  text->clear();
  String line(allocator_);
  bool first = true, multiline = false;
  uint32_t reply_code = 0;
  uint64_t total = 0;
  if (!c.control) return Status::Network;
  c.last_progress_ms = c.stack->now_ms();
  for (;;) {
    // one line
    line.clear();
    for (;;) {
      uint8_t b = 0;
      if (c.control->receive(ByteView(&b, 1)) == 1) {
        c.last_progress_ms = c.stack->now_ms();
        if (b == '\n') break;
        if (b != '\r' && (line.size() > 8192 || !line.push_back(static_cast<char>(b)))) {
          drop_connection(c);
          return Status::Network;
        }
        continue;
      }
      if (c.control->failed() || (c.control->peer_closed() && c.control->available() == 0) || c.stack->now_ms() - c.last_progress_ms > kStallMs || c.cancelled()) {
        drop_connection(c);
        return Status::Network;
      }
      c.stack->poll();
      kernel::sleep_us(100);
    }
    total += line.size();
    if (total > (1u << 20)) [[unlikely]] {   // (a reply without an end)
      drop_connection(c);
      return Status::Network;
    }
    if (first) {
      if (line.size() < 3 || !is_digit(line[0]) || !is_digit(line[1]) || !is_digit(line[2]) || (line.size() > 3 && line[3] != ' ' && line[3] != '-')) {
        drop_connection(c);
        return Status::Network;
      }
      reply_code = static_cast<uint32_t>((line[0] - '0') * 100 + (line[1] - '0') * 10 + (line[2] - '0'));
      if (reply_code < 100 || reply_code > 599) [[unlikely]] {   // (RFC 959: the first digit is 1 to 5)
        drop_connection(c);
        return Status::Network;
      }
      multiline = line.size() > 3 && line[3] == '-';
      first = false;
      if (line.size() > 4 && !text->append(line.view().substr(4))) [[unlikely]] return Status::OutOfMemory;
      if (!multiline) break;
      continue;
    }
    // A multi-line reply ends with "code<space>" (or the bare code).
    const bool last = line.size() >= 3 && is_digit(line[0]) && is_digit(line[1]) && is_digit(line[2]) && (line.size() == 3 || line[3] == ' ') &&
                      static_cast<uint32_t>((line[0] - '0') * 100 + (line[1] - '0') * 10 + (line[2] - '0')) == reply_code;
    const StringView shown = !last ? line.view() : line.size() > 4 ? line.view().substr(4) : StringView();
    if (!text->push_back('\n') || !text->append(shown)) [[unlikely]] return Status::OutOfMemory;
    if (last) break;
  }
  *code = reply_code;
  return Status::Ok;
}

Status FtpFileSystem::raw_command(Connection& c, StringView text, uint32_t* code, String* reply) {
  if (has_control_characters(text)) [[unlikely]] return Status::InvalidPath;
  Status s = send_line(c, text);
  if (s != Status::Ok) [[unlikely]] return s;
  for (;;) {
    s = read_reply(c, code, reply);
    if (s != Status::Ok) [[unlikely]] return s;
    if (*code >= 100 && *code < 200 && *code != 125 && *code != 150) continue;   // (a progress remark)
    break;
  }
  if (*code == 421) {   // the server is closing the connection
    drop_connection(c);
    return Status::Network;
  }
  return Status::Ok;
}

Status FtpFileSystem::raw_command(Connection& c, StringView verb, StringView argument, uint32_t* code, String* reply) {
  String line(allocator_);
  if (!line.assign(verb) || !line.push_back(' ') || !line.append(argument)) [[unlikely]] return Status::OutOfMemory;
  return raw_command(c, line.view(), code, reply);
}

Status FtpFileSystem::connect_address(Connection& c, INetworkStack& stack, const IpAddress& address, uint16_t port, uint32_t timeout_ms, SharedPointer<ITcpSocket>* socket) {
  SharedPointer<ITcpSocket> opened = stack.tcp_open();
  if (!opened || !opened->connect_ip(address, port)) return Status::Network;
  const uint64_t started = stack.now_ms();
  while (!opened->is_connected()) {
    if (opened->failed() || stack.now_ms() - started > timeout_ms || c.cancelled()) {
      opened->abort();
      return Status::Network;
    }
    stack.poll();
    kernel::sleep_us(100);
  }
  *socket = util::move(opened);
  return Status::Ok;
}

Status FtpFileSystem::connect_control(Connection& c, SharedPointer<ITcpSocket>* socket) {
  const Settings& settings = *c.settings;
  c.has_peer = false;
  c.stack = nullptr;
  if (settings.name.empty()) [[unlikely]] return Status::Network;
  if (settings.proxy.kind != ProxyKind::None) {
    const Status s = proxy_connect(network_, settings.proxy, settings.name.view(), settings.port, kConnectMs, socket, &c.stack);
    return s == Status::Ok && (!*socket || !c.stack) ? Status::Network : s;
  }
  // (IPv4, or IPv6 for an address of that kind and for a name that has no other)
  const Status s = network_.connect(settings.name.view(), settings.port, kConnectMs, socket, &c.stack);
  if (s != Status::Ok) return s;
  if (!*socket || !c.stack) [[unlikely]] return Status::Network;
  c.peer = (*socket)->remote_ip();
  c.has_peer = true;
  return Status::Ok;
}

Status FtpFileSystem::ensure_connected(Connection& c) {
  if (c.cancelled()) [[unlikely]] {
    drop_connection(c);
    return Status::Network;
  }
  if (c.control && !c.control->failed()) return Status::Ok;
  drop_connection(c);
  const Settings& settings = *c.settings;
  c.features = FtpFeatures();
  c.epsv = true;
  c.site_chmod = true;
  c.mode = settings.data_mode;
  c.fell_back = false;
  c.home.clear();
  c.home_status = Status::Network;
  SharedPointer<ITcpSocket> socket;
  Status s = connect_control(c, &socket);
  if (s != Status::Ok) [[unlikely]] return s;
  const bool plain = settings.security == FtpSecurity::Plain;
  const bool implicit = settings.security == FtpSecurity::ImplicitTls || (settings.security == FtpSecurity::Auto && settings.port == 990);
  if (implicit) {
    s = secure(c, util::move(socket), &c.control, &c.control_tls);
    if (s != Status::Ok) [[unlikely]] return s;
  } else {
    c.control = util::move(socket);
    c.control_tls = nullptr;
  }
  uint32_t code = 0;
  String text(allocator_);
  s = read_reply(c, &code, &text);
  while (s == Status::Ok && code == 120) s = read_reply(c, &code, &text);   // ("service ready in nnn minutes": the 220 follows)
  if (s != Status::Ok) [[unlikely]] return s;
  if (code != 220) {
    drop_connection(c);
    return code == 421 ? Status::Network : Status::Unsupported;
  }
  if (!implicit && !plain) {   // AUTH TLS, then everything else is encrypted. A server that cannot is not used: the password would go in the clear.
    s = raw_command(c, "AUTH TLS", &code, &text);
    if (s != Status::Ok) [[unlikely]] return s;
    if (code != 234) [[unlikely]] {
      drop_connection(c);
      return Status::Unsupported;
    }
    SharedPointer<ITcpSocket> secured;
    TlsSocket* tls = nullptr;
    s = secure(c, util::move(c.control), &secured, &tls);
    c.control = SharedPointer<ITcpSocket>();
    if (s != Status::Ok) [[unlikely]] return s;
    c.control = util::move(secured);
    c.control_tls = tls;
  }
  if (!plain) {   // Protected data connections.
    s = raw_command(c, "PBSZ 0", &code, &text);
    if (s != Status::Ok) [[unlikely]] return s;
    if (code != 200) [[unlikely]] {
      drop_connection(c);
      return Status::Unsupported;
    }
    s = raw_command(c, "PROT P", &code, &text);
    if (s != Status::Ok) [[unlikely]] return s;
    if (code != 200) [[unlikely]] {
      drop_connection(c);
      return Status::Unsupported;
    }
  }
  return log_in(c);
}

Status FtpFileSystem::log_in(Connection& c) {
  const Settings& settings = *c.settings;
  uint32_t code = 0;
  String text(allocator_);
  // The login: the given one, else anonymous.
  Status s = raw_command(c, "USER", settings.has_login ? settings.user.view() : StringView("anonymous"), &code, &text);
  if (s == Status::InvalidPath) [[unlikely]] {   // (a user name with a line break in it)
    drop_connection(c);
    return Status::LoginFailed;
  }
  if (s != Status::Ok) [[unlikely]] return s;
  if (code == 331) {
    s = raw_command(c, "PASS", settings.has_login ? settings.password.view() : StringView("tcos@"), &code, &text);
    if (s == Status::InvalidPath) [[unlikely]] {
      drop_connection(c);
      return Status::LoginFailed;
    }
    if (s != Status::Ok) [[unlikely]] return s;
  }
  // 230: logged in (202: the server needs no login at all). 332 asks for an account (ACCT), which there is none of here.
  if (code != 230 && code != 202) {
    drop_connection(c);
    return settings.has_login ? Status::LoginFailed : Status::LoginRequired;
  }
  // Where the server put the user.
  s = raw_command(c, "PWD", &code, &text);
  if (s != Status::Ok) [[unlikely]] return s;
  if (code == 257) c.home_status = parse_pwd_reply(text.view(), &c.home) ? Status::Ok : Status::Unsupported;
  else c.home_status = Status::Unsupported;
  s = raw_command(c, "TYPE I", &code, &text);
  if (s != Status::Ok) [[unlikely]] return s;
  s = raw_command(c, "FEAT", &code, &text);
  if (s != Status::Ok) [[unlikely]] return s;
  if (code == 211) c.features = parse_features(text.view());
  s = raw_command(c, "OPTS UTF8 ON", &code, &text);
  if (s != Status::Ok) [[unlikely]] return s;
  if (c.features.mlst_unix_mode && !c.features.mlst_unix_mode_on) {
    // The permissions are a fact the server tells only when asked (RFC 3659 section 7.9); the facts read here, and no others. A server
    // that refuses keeps its own choice, and the permissions are then not known.
    s = raw_command(c, "OPTS MLST type;size;modify;perm;UNIX.mode;", &code, &text);
    if (s != Status::Ok) [[unlikely]] return s;
  }
  return Status::Ok;
}

Status FtpFileSystem::command(Connection& c, StringView text, uint32_t* code, String* reply) {
  for (int attempt = 0; attempt < 2; ++attempt) {
    Status s = ensure_connected(c);
    if (s != Status::Ok) [[unlikely]] return s;
    s = raw_command(c, text, code, reply);
    if (s == Status::Network && attempt == 0 && !c.cancelled()) {   // (an idle connection the server closed)
      drop_connection(c);
      continue;
    }
    return s;
  }
  return Status::Network;
}

// ---------------------------------------------------------------------------------------------------------------------------------------- transfers

Status FtpFileSystem::open_passive(Connection& c, Data* data, bool* refused) {
  const Settings& settings = *c.settings;
  String text(allocator_);
  uint32_t code = 0;
  uint16_t port = 0;
  bool have_port = false;
  const bool v6 = c.has_peer && c.peer.v6;
  if (c.epsv || v6) {   // (EPSV is all there is over IPv6. "EPSV ALL" is not sent: the server would then refuse PORT and PASV for good.)
    const Status s = raw_command(c, "EPSV", &code, &text);
    if (s != Status::Ok) [[unlikely]] return s;
    have_port = code == 229 && parse_passive_reply(229, text.view(), &port);
    if (!have_port && v6) {
      *refused = code >= 500;
      return code == 229 ? Status::Network : map_reply(code);
    }
    if (!have_port && code >= 500) c.epsv = false;   // (not asked again on this connection)
  }
  if (!have_port) {
    const Status s = raw_command(c, "PASV", &code, &text);
    if (s != Status::Ok) [[unlikely]] return s;
    if (code != 227 || !parse_passive_reply(227, text.view(), &port)) {
      *refused = code >= 500;
      return code == 227 ? Status::Network : map_reply(code);
    }
  }
  // The data connection goes to the address the control connection goes to (the address in a PASV reply is often a private one behind a
  // NAT), and through the proxy when that one does.
  INetworkStack* stack = nullptr;
  if (settings.proxy.kind != ProxyKind::None) return proxy_connect(network_, settings.proxy, settings.name.view(), port, kConnectMs, &data->socket, &stack);
  if (!c.has_peer) [[unlikely]] return Status::Network;
  return connect_address(c, *c.stack, c.peer, port, kConnectMs, &data->socket);
}

Status FtpFileSystem::open_active(Connection& c, Data* data, bool* refused) {
  // A proxy (SOCKS CONNECT, HTTP CONNECT) only carries connections this machine opens: the server could not connect back through it,
  // and the address it would be told is one behind the proxy that it cannot reach.
  if (c.settings->proxy.kind != ProxyKind::None || !c.has_peer) return Status::Unsupported;
  // The address the server is to connect to: the one this machine has on the network the server is on.
  IpAddress local;
  if (c.peer.is_loopback()) {
    local = c.peer;
  } else if (!c.peer.v6) {
    const IpConfiguration configuration = c.stack->configuration();
    if (!configuration.configured()) [[unlikely]] return Status::Network;
    local = IpAddress(configuration.address);
  } else {
    const Ipv6Configuration configuration = c.stack->configuration6();
    const bool link = c.peer.ipv6.is_link_local();
    if (!(link ? configuration.link_local_ready : configuration.global_ready)) [[unlikely]] return Status::Network;
    local = IpAddress(link ? configuration.link_local : configuration.global);
  }
  // What the server is told: that address, unless this machine is behind a NAT router (then the router's outer address, and a port the
  // router sends on to the one listened on) or the user named another.
  const Settings& settings = *c.settings;
  IPortMapper* const mapper = __atomic_load_n(&mapper_, __ATOMIC_ACQUIRE);
  IpAddress advertised = local;
  bool map = false;
  switch (settings.active_address) {
    case FtpActiveAddress::Automatic: map = mapper != nullptr && behind_nat(local, c.peer); break;
    case FtpActiveAddress::Interface: break;
    case FtpActiveAddress::Mapped: map = !local.v6; break;
    case FtpActiveAddress::Fixed:
      if (settings.fixed_address.v6 == local.v6) advertised = settings.fixed_address;
      break;
  }
  if (map && !mapper) {   // (asked for, and there is nobody to ask: the other way of making data connections, as for a mapping that fails)
    *refused = true;
    return Status::Network;
  }
  // A port nobody listens on yet, from the server's range for such ports (49152 to 65535 unless set otherwise): from a random one on.
  SharedPointer<ITcpSocket> listener;
  uint16_t port = 0;
  const IpFamilies family = local.v6 ? IpFamilies::V6 : IpFamilies::V4;
  uint8_t random[2] = {};
  if (!environment_.random || !environment_.random->fill(ByteView(random))) [[unlikely]] return Status::IoError;
  const uint32_t span = static_cast<uint32_t>(settings.active_last) - settings.active_first + 1;
  const uint32_t start = (static_cast<uint32_t>(random[0]) << 8 | random[1]) % span;
  const uint32_t tries = span < 32 ? span : 32;
  for (uint32_t attempt = 0; attempt < tries && !listener; ++attempt) {
    port = static_cast<uint16_t>(settings.active_first + (start + attempt) % span);
    SharedPointer<ITcpSocket> socket = c.stack->tcp_open();
    if (!socket) [[unlikely]] return Status::OutOfMemory;
    if (socket->listen_families(port, family) || socket->listen(port)) listener = util::move(socket);
  }
  if (!listener) [[unlikely]] return Status::Network;
  SharedPointer<Mapped> mapped;
  uint16_t advertised_port = port;
  if (map) {
    PortMapping mapping;
    const PortMapStatus mapping_status = mapper->map_tcp(*c.stack, port, port, kMappingSeconds, &mapping);
    if (mapping_status != PortMapStatus::Ok) {
      // The router gives no port (it speaks none of the protocols, or refuses): the server could not get through to this machine.
      // Passive mode instead, as when the server refuses PORT (open_data()).
      listener->abort();
      *refused = true;
      return mapping_status == PortMapStatus::OutOfMemory ? Status::OutOfMemory : Status::Network;
    }
    mapped = SharedPointer<Mapped>::make(allocator_, *mapper, mapping, c.stack->now_ms());
    if (!mapped) [[unlikely]] {
      (void)mapper->unmap(mapping);
      listener->abort();
      return Status::OutOfMemory;
    }
    advertised = IpAddress(mapping.external_address);
    advertised_port = mapping.external_port;
  }
  String argument(allocator_), text(allocator_);
  uint32_t code = 0;
  Status s = Status::Ok;
  if (!advertised.v6) {   // PORT, and EPRT for a server that has dropped it
    if (!append_port_argument(&argument, advertised.ipv4, advertised_port)) [[unlikely]] s = Status::OutOfMemory;
    if (s == Status::Ok) s = raw_command(c, "PORT", argument.view(), &code, &text);
  }
  if (s == Status::Ok && (advertised.v6 || code >= 500)) {
    argument.clear();
    if (!append_eprt_argument(&argument, advertised, advertised_port)) [[unlikely]] s = Status::OutOfMemory;
    if (s == Status::Ok) s = raw_command(c, "EPRT", argument.view(), &code, &text);
  }
  if (s == Status::Ok && code != 200) {
    *refused = code >= 500;
    s = map_reply(code);
  }
  if (s != Status::Ok) {
    listener->abort();
    return s;   // (the mapping, if there is one, goes with `mapped`)
  }
  data->listener = util::move(listener);
  data->mapped = util::move(mapped);
  return Status::Ok;
}

Status FtpFileSystem::open_data(Connection& c, Data* data) {
  *data = Data();
  for (;;) {
    bool refused = false;
    const Status s = c.mode == FtpDataMode::Passive ? open_passive(c, data, &refused) : open_active(c, data, &refused);
    if (s == Status::Ok || !refused || c.fell_back || !c.control) return s;
    // The server refuses this way of making data connections (a 5xx reply): the other way, once, and from now on for this connection.
    if (c.mode == FtpDataMode::Passive && c.settings->proxy.kind != ProxyKind::None) return s;   // (see open_active)
    c.fell_back = true;
    c.mode = c.mode == FtpDataMode::Passive ? FtpDataMode::Active : FtpDataMode::Passive;
  }
}

// Active mode: the server connects once it has the transfer command.
Status FtpFileSystem::accept_data(Connection& c, Data* data) {
  const uint64_t started = c.stack->now_ms();
  for (;;) {
    SharedPointer<ITcpSocket> socket = data->listener->accept();
    if (socket) {
      // (Through a NAT router's mapped port too the connection comes from the server's own address: the router sends it on as it is.)
      if (socket->remote_ip() == c.peer) {
        data->socket = util::move(socket);
        break;
      }
      socket->abort();   // (somebody else found the port: only the server's own connection carries the file)
      continue;
    }
    if (c.stack->now_ms() - started > kAcceptMs || c.cancelled() || (c.control && c.control->failed())) return Status::Network;
    c.stack->poll();
    kernel::sleep_us(100);
  }
  data->listener->abort();
  data->listener = SharedPointer<ITcpSocket>();
  return Status::Ok;
}

Status FtpFileSystem::start_transfer(Connection& c, StringView verb, StringView path, uint64_t rest, Data* data, bool* verb_unknown) {
  if (verb_unknown) *verb_unknown = false;
  if (has_control_characters(path)) [[unlikely]] return Status::InvalidPath;
  uint32_t code = 0;
  String text(allocator_);
  Status s = ensure_connected(c);
  if (s != Status::Ok) [[unlikely]] return s;
  s = open_data(c, data);
  if (s == Status::Ok && rest > 0) {
    String offset(allocator_);
    if (!offset.append_uint(rest)) [[unlikely]] s = Status::OutOfMemory;
    if (s == Status::Ok) s = raw_command(c, "REST", offset.view(), &code, &text);
    if (s == Status::Ok && code != 350) s = Status::Unsupported;
  }
  if (s == Status::Ok) {
    s = path.empty() ? raw_command(c, verb, &code, &text) : raw_command(c, verb, path, &code, &text);
    if (s == Status::Ok && verb_unknown) *verb_unknown = code == 500 || code == 502;
    if (s == Status::Ok && code != 125 && code != 150) s = code == 501 ? Status::NotFound : map_reply(code);   // (501: a path the server cannot make sense of)
  }
  if (s != Status::Ok) [[unlikely]] {
    if (data->open()) data->socket->abort();
    if (data->listener) data->listener->abort();
    *data = Data();
    return s;
  }
  if (data->listener) {
    s = accept_data(c, data);
    if (s != Status::Ok) [[unlikely]] {   // (the server is left with a transfer nobody takes: start over)
      data->listener->abort();
      *data = Data();
      drop_connection(c);
      return s;
    }
  }
  if (c.settings->security == FtpSecurity::Plain) return Status::Ok;   // (the data goes as it is, like the commands)
  // TLS on the data connection, as a client whichever side opened it (RFC 4217, 7).
  SharedPointer<ITcpSocket> secured;
  SharedPointer<Mapped> mapped = util::move(data->mapped);   // (stays with the connection that came through it)
  TlsSocket* tls = nullptr;
  s = secure(c, util::move(data->socket), &secured, &tls);
  *data = Data();
  if (s != Status::Ok) [[unlikely]] {
    drop_connection(c);
    return s;
  }
  data->socket = util::move(secured);
  data->tls = tls;
  data->mapped = util::move(mapped);
  return Status::Ok;
}

void FtpFileSystem::keep_mapping(Connection& c, Data& data) {
  if (!data.mapped) return;
  Mapped& mapped = *data.mapped;
  const uint64_t lifetime_ms = static_cast<uint64_t>(mapped.mapping.lifetime_seconds) * 1000;
  if (lifetime_ms == 0) return;   // (a lease without end)
  const uint64_t now = c.stack->now_ms();
  if (now - mapped.checked_ms < lifetime_ms / 2) return;
  // Half of its time is over. A renewal that fails is tried again after an eighth of the time (the connection that is open usually
  // outlives its mapping anyway: routers track it by itself).
  const bool renewed = mapped.mapper.renew(&mapped.mapping, kMappingSeconds) == PortMapStatus::Ok;
  mapped.checked_ms = renewed ? now : now - lifetime_ms / 2 + lifetime_ms / 8;
}

Status FtpFileSystem::data_read(Connection& c, Data& data, ByteView out, uint32_t* got) {
  *got = 0;
  keep_mapping(c, data);
  uint64_t last = c.stack->now_ms();
  for (;;) {
    const uint32_t n = data.socket->receive(out);
    if (n > 0) {
      *got = n;
      return Status::Ok;
    }
    if (data.socket->peer_closed() && data.socket->available() == 0) return Status::Ok;
    if (data.socket->failed()) {
      if (data.tls && data.tls->error() == TlsError::Truncated) return Status::Ok;   // (a server that ends the data without close_notify)
      return Status::Network;
    }
    if (c.stack->now_ms() - last > kStallMs || c.cancelled()) return Status::Network;
    c.stack->poll();
    kernel::sleep_us(100);
  }
}

Status FtpFileSystem::data_write(Connection& c, Data& data, ConstByteView bytes) {
  keep_mapping(c, data);
  uint64_t last = c.stack->now_ms();
  while (!bytes.empty()) {
    if (data.socket->failed()) return Status::Network;
    const uint32_t n = data.socket->send(bytes);
    if (n > 0) {
      bytes = bytes.subview(n);
      last = c.stack->now_ms();
      continue;
    }
    if (c.stack->now_ms() - last > kStallMs || c.cancelled()) return Status::Network;
    c.stack->poll();
    kernel::sleep_us(100);
  }
  return Status::Ok;
}

Status FtpFileSystem::finish_transfer(Connection& c, Data& data, bool abort) {
  if (data.listener) data.listener->abort();
  if (data.open()) {
    if (abort) {
      data.socket->abort();
    } else {
      const uint64_t started = c.stack->now_ms();
      while (!data.socket->peer_closed() && data.socket->unsent_or_unacknowledged() > 0 && !data.socket->failed() && c.stack->now_ms() - started < kStallMs && !c.cancelled()) {
        c.stack->poll();
        kernel::sleep_us(100);
      }
      data.socket->close();
    }
  }
  data = Data();
  if (!c.control) return Status::Network;
  uint32_t code = 0;
  String text(allocator_);
  Status s = read_reply(c, &code, &text);
  if (s != Status::Ok) [[unlikely]] return s;
  if (code == 421) [[unlikely]] {
    drop_connection(c);
    return Status::Network;
  }
  if (abort) return Status::Ok;
  if (code == 226 || code == 250 || code == 200) return Status::Ok;
  return map_reply(code);
}

Status FtpFileSystem::list_remote(Connection& c, StringView path, List<DirectoryEntry>* entries) {
  Status s = ensure_connected(c);
  if (s != Status::Ok) [[unlikely]] return s;
  Data data;
  bool mlsd = c.features.mlst;
  bool unknown = false;
  s = start_transfer(c, mlsd ? "MLSD" : "LIST", path, 0, &data, &unknown);
  if (unknown && mlsd && c.control) {
    // A server whose FEAT promises MLST and that knows no MLSD (or not for this): LIST, for this connection.
    mlsd = false;
    s = start_transfer(c, "LIST", path, 0, &data);
    if (s == Status::Ok || s == Status::Busy) c.features.mlst = false;
  }
  if (s == Status::Busy && !mlsd) return Status::Ok;   // (some servers answer an empty folder with "no files found")
  if (s != Status::Ok) [[unlikely]] return s;
  ByteBuffer listing(allocator_);
  uint8_t chunk[4096];
  for (;;) {
    uint32_t got = 0;
    s = data_read(c, data, ByteView(chunk, sizeof chunk), &got);
    if (s != Status::Ok) [[unlikely]] {
      if (data.open()) data.socket->abort();
      drop_connection(c);   // (its reply to the listing would be taken for the next command's)
      return s;
    }
    if (got == 0) break;
    if (listing.size() + got > kMaxListing || !listing.append(ConstByteView(chunk, got))) [[unlikely]] {
      (void)finish_transfer(c, data, true);
      return Status::OutOfMemory;
    }
  }
  s = finish_transfer(c, data, false);
  if (s != Status::Ok) [[unlikely]] return s;
  StringView rest = text_of(listing.view());
  while (!rest.empty()) {
    const uint64_t nl = rest.find('\n');
    StringView line = nl == StringView::npos ? rest : rest.first(nl);
    rest = nl == StringView::npos ? StringView() : rest.substr(nl + 1);
    if (!line.empty() && line[line.size() - 1] == '\r') line = line.first(line.size() - 1);
    if (line.empty()) continue;
    DirectoryEntry e;
    if (mlsd ? parse_mlsx_line(line, &e) : parse_list_line(line, &e))
      if (!entries->push_back(e)) [[unlikely]] return Status::OutOfMemory;
  }
  return Status::Ok;
}

Status FtpFileSystem::stat_remote(Connection& c, const Parsed& where, DirectoryEntry* entry) {
  *entry = DirectoryEntry();
  if (where.at_root()) {
    entry->type = NodeType::Directory;
    entry->name.assign(where.server.view());
    return Status::Ok;
  }
  String text(allocator_);
  uint32_t code = 0;
  {
    // MLST asks for the one entry. (Servers that cannot say so fall back to listing the folder.)
    String line(allocator_);
    if (!line.assign("MLST ") || !line.append(where.remote.view())) [[unlikely]] return Status::OutOfMemory;
    Status s = command(c, line.view(), &code, &text);
    if (s != Status::Ok) return s;
    if (code == 250) {
      StringView rest = text.view();
      while (!rest.empty()) {
        const uint64_t nl = rest.find('\n');
        const StringView line_text = nl == StringView::npos ? rest : rest.first(nl);
        rest = nl == StringView::npos ? StringView() : rest.substr(nl + 1);
        if (line_text.empty() || line_text[0] != ' ') continue;
        DirectoryEntry e;
        // (the name in an MLST line is the path as given; the entry's name is its last component)
        if (parse_mlsx_line(line_text.substr(1), &e)) {
          *entry = e;
          entry->name.assign(where.last.view());
          return Status::Ok;
        }
      }
      return Status::NotFound;
    }
    if (code == 550 || code == 450) return Status::NotFound;
    if (code != 500 && code != 501 && code != 502 && code != 504) return map_reply(code);
  }
  // List the parent.
  String parent(allocator_);
  const uint64_t slash = where.remote.view().rfind('/');
  if (!parent.assign(slash == 0 || slash == StringView::npos ? StringView("/") : where.remote.view().first(slash))) [[unlikely]] return Status::OutOfMemory;
  List<DirectoryEntry> entries(allocator_);
  const Status s = list_remote(c, parent.view(), &entries);
  if (s != Status::Ok) return s;
  for (const DirectoryEntry& e : entries.view())
    if (e.name.view().equals(where.last.view())) {
      *entry = e;
      if (e.type == NodeType::File && c.features.mdtm) {
        // A listing's dates are to the minute or the day: MDTM (RFC 3659, 3) has the second.
        uint64_t seconds = 0;
        if (raw_command(c, "MDTM", where.remote.view(), &code, &text) == Status::Ok && code == 213 && parse_time_value(text.view().trimmed(), &seconds)) entry->modified = seconds;
        if (!c.control) [[unlikely]] return Status::Network;
      }
      return Status::Ok;
    }
  return Status::NotFound;
}

// ---------------------------------------------------------------------------------------------------------------------------------------- the filesystem

bool FtpFileSystem::parse(StringView path, Parsed* out) const {
  StringView rest = path, component;
  uint32_t depth = 0;
  out->remote.clear();
  while (next_component(&rest, &component)) {
    if (is_dot(component)) continue;
    if (component.equals("..") || component.size() > 255 || has_control_characters(component)) return false;
    if (depth == 0) {
      if (!out->server.assign(component)) [[unlikely]] return false;
    } else {
      if (!out->remote.push_back('/') || !out->remote.append(component)) [[unlikely]] return false;
      out->last.assign(component);
    }
    ++depth;
  }
  if (out->remote.empty() && !out->server.empty() && !out->remote.push_back('/')) [[unlikely]] return false;
  return true;
}

Status FtpFileSystem::open_directory(StringView path, UniquePointer<IDirectory>* directory) {
  Parsed where(allocator_);
  if (!parse(path, &where)) [[unlikely]] return Status::InvalidPath;
  UniquePointer<ListDirectory> list = UniquePointer<ListDirectory>::make(allocator_, allocator_);
  if (!list) [[unlikely]] return Status::OutOfMemory;
  if (where.server.empty()) {
    kernel::ScopedMutex lock(mutex_);
    for (const SharedPointer<Server>& v : servers_.view())
      if (!list->add_name(v->host.view())) [[unlikely]] return Status::OutOfMemory;
    *directory = UniquePointer<IDirectory>(util::move(list));
    return Status::Ok;
  }
  const SharedPointer<Server> server = server_for(where.server.view());
  if (!server) [[unlikely]] return Status::OutOfMemory;
  Lease lease;
  Status s = acquire(server, nullptr, &lease);
  if (s != Status::Ok) [[unlikely]] return s;
  Connection& c = lease.c();
  for (int attempt = 0; attempt < 2; ++attempt) {
    list->entries().clear();
    s = list_remote(c, where.remote.view(), &list->entries());
    if (s == Status::Network && attempt == 0 && !c.control && !c.cancelled()) continue;   // (a connection that had been dropped)
    if (s != Status::Ok) return s;
    break;
  }
  *directory = UniquePointer<IDirectory>(util::move(list));
  return Status::Ok;
}

Status FtpFileSystem::stat(StringView path, DirectoryEntry* entry) {
  Parsed where(allocator_);
  if (!parse(path, &where)) [[unlikely]] return Status::InvalidPath;
  if (where.server.empty()) {
    *entry = DirectoryEntry();
    entry->type = NodeType::Directory;
    return Status::Ok;
  }
  const SharedPointer<Server> server = server_for(where.server.view());
  if (!server) [[unlikely]] return Status::OutOfMemory;
  Lease lease;
  Status s = acquire(server, nullptr, &lease);
  if (s != Status::Ok) [[unlikely]] return s;
  s = ensure_connected(lease.c());
  if (s != Status::Ok) return s;
  return stat_remote(lease.c(), where, entry);
}

Status FtpFileSystem::set_unix_mode(Connection& c, const Parsed& where, uint16_t mode) {
  String line(allocator_), text(allocator_);
  uint32_t code = 0;
  Status s = Status::Ok;
  if (c.features.mff_unix_mode) {   // "MFF UNIX.mode=0644; path"
    if (!line.assign("MFF UNIX.mode=") || !append_octal(&line, mode, 4) || !line.append("; ") || !line.append(where.remote.view())) [[unlikely]] return Status::OutOfMemory;
    s = command(c, line.view(), &code, &text);
    if (s != Status::Ok) [[unlikely]] return s;
    if (code == 213 || code == 200 || code == 250) return Status::Ok;
  } else {   // "SITE CHMOD 644 path"
    if (!line.assign("SITE CHMOD ") || !append_octal(&line, mode, 3) || !line.push_back(' ') || !line.append(where.remote.view())) [[unlikely]] return Status::OutOfMemory;
    s = command(c, line.view(), &code, &text);
    if (s != Status::Ok) [[unlikely]] return s;
    if (code == 200 || code == 250) return Status::Ok;
    if (code == 500 || code == 502 || code == 504) {   // the server has no such command
      c.site_chmod = false;
      return Status::Unsupported;
    }
  }
  if (code == 550 || code == 450) {   // no such file, or not the user's to change
    DirectoryEntry existing;
    s = stat_remote(c, where, &existing);
    return s == Status::Ok ? Status::AccessDenied : s;
  }
  return map_reply(code);
}

Status FtpFileSystem::set_metadata(StringView path, const MetadataChange& change) {
  Parsed where(allocator_);
  if (!parse(path, &where)) [[unlikely]] return Status::InvalidPath;
  if (where.server.empty() || where.at_root()) [[unlikely]] return Status::Unsupported;
  if (!change.set_read_only && !change.set_modified && !change.set_created && !change.set_unix_mode) return Status::Ok;
  if (!change.set_modified && !change.set_unix_mode) return Status::Unsupported;   // (FTP has no command for the read-only flag or the time of creation)
  const SharedPointer<Server> server = server_for(where.server.view());
  if (!server) [[unlikely]] return Status::OutOfMemory;
  Lease lease;
  Status s = acquire(server, nullptr, &lease);
  if (s != Status::Ok) [[unlikely]] return s;
  Connection& c = lease.c();
  s = ensure_connected(c);
  if (s != Status::Ok) return s;
  // What the server cannot do is said before anything is changed.
  if (change.set_modified && !c.features.mfmt && !c.features.mff_modify) return Status::Unsupported;
  if (change.set_unix_mode && !c.features.mff_unix_mode && !c.site_chmod) return Status::Unsupported;
  if (change.set_modified) {
    String line(allocator_), text(allocator_);
    if (!line.assign(c.features.mfmt ? "MFMT " : "MFF modify=")) [[unlikely]] return Status::OutOfMemory;
    if (!append_time_value(&line, change.modified)) [[unlikely]] return Status::InvalidArgument;
    if (!line.append(c.features.mfmt ? " " : "; ") || !line.append(where.remote.view())) [[unlikely]] return Status::OutOfMemory;
    uint32_t code = 0;
    s = command(c, line.view(), &code, &text);
    if (s != Status::Ok) [[unlikely]] return s;
    if (code != 213 && code != 250 && code != 200) return map_reply(code);
  }
  if (change.set_unix_mode) return set_unix_mode(c, where, change.unix_mode & 07777);
  return Status::Ok;
}

Status FtpFileSystem::open_file(StringView path, OpenMode mode, UniquePointer<IFile>* file) {
  Parsed where(allocator_);
  if (!parse(path, &where)) [[unlikely]] return Status::InvalidPath;
  if (where.server.empty() || where.at_root()) [[unlikely]] return Status::IsADirectory;
  const SharedPointer<Server> server = server_for(where.server.view());
  if (!server) [[unlikely]] return Status::OutOfMemory;
  Lease lease;
  Status s = acquire(server, nullptr, &lease);
  if (s != Status::Ok) [[unlikely]] return s;
  Connection& c = lease.c();
  s = ensure_connected(c);
  if (s != Status::Ok) return s;
  DirectoryEntry found;
  s = stat_remote(c, where, &found);
  bool create = false;
  if (s == Status::NotFound && (mode == OpenMode::CreateOrOpen || mode == OpenMode::CreateTruncate)) {
    create = true;
    found = DirectoryEntry();
  } else if (s != Status::Ok) {
    return s;
  } else if (found.type == NodeType::Directory) [[unlikely]] {
    return Status::IsADirectory;
  } else if (mode == OpenMode::CreateTruncate) {
    create = true;   // (made empty: when it is written to, or flushed)
    found.size = 0;
  }
  UniquePointer<IFile> opened = UniquePointer<IFile>::make_as<File>(allocator_, *this, server, c.settings, where.remote.view(), found.size, mode != OpenMode::Read, create);
  if (!opened) [[unlikely]] return Status::OutOfMemory;
  *file = util::move(opened);
  return Status::Ok;
}

Status FtpFileSystem::create_directory(StringView path) {
  Parsed where(allocator_);
  if (!parse(path, &where)) [[unlikely]] return Status::InvalidPath;
  if (where.server.empty() || where.at_root()) return Status::AlreadyExists;
  const SharedPointer<Server> server = server_for(where.server.view());
  if (!server) [[unlikely]] return Status::OutOfMemory;
  Lease lease;
  Status s = acquire(server, nullptr, &lease);
  if (s != Status::Ok) [[unlikely]] return s;
  Connection& c = lease.c();
  String line(allocator_), text(allocator_);
  if (!line.assign("MKD ") || !line.append(where.remote.view())) [[unlikely]] return Status::OutOfMemory;
  uint32_t code = 0;
  s = command(c, line.view(), &code, &text);
  if (s != Status::Ok) [[unlikely]] return s;
  if (code == 257 || code == 250) return Status::Ok;
  DirectoryEntry existing;
  if (code == 550 && stat_remote(c, where, &existing) == Status::Ok) return Status::AlreadyExists;
  s = map_reply(code);
  return s == Status::NotFound ? Status::AccessDenied : s;
}

Status FtpFileSystem::remove(StringView path) {
  Parsed where(allocator_);
  if (!parse(path, &where)) [[unlikely]] return Status::InvalidPath;
  if (where.server.empty() || where.at_root()) [[unlikely]] return Status::AccessDenied;
  const SharedPointer<Server> server = server_for(where.server.view());
  if (!server) [[unlikely]] return Status::OutOfMemory;
  Lease lease;
  Status s = acquire(server, nullptr, &lease);
  if (s != Status::Ok) [[unlikely]] return s;
  Connection& c = lease.c();
  s = ensure_connected(c);
  if (s != Status::Ok) [[unlikely]] return s;
  DirectoryEntry entry;
  s = stat_remote(c, where, &entry);
  if (s != Status::Ok) [[unlikely]] return s;
  String line(allocator_), text(allocator_);
  if (!line.assign(entry.type == NodeType::Directory ? "RMD " : "DELE ") || !line.append(where.remote.view())) [[unlikely]] return Status::OutOfMemory;
  uint32_t code = 0;
  s = command(c, line.view(), &code, &text);
  if (s != Status::Ok) [[unlikely]] return s;
  if (code == 250 || code == 200) return Status::Ok;
  if (entry.type == NodeType::Directory && (code == 550 || code == 450)) {   // not empty?
    List<DirectoryEntry> entries(allocator_);
    if (list_remote(c, where.remote.view(), &entries) == Status::Ok && entries.count() > 0) return Status::NotEmpty;
  }
  s = map_reply(code);
  return s == Status::NotFound ? Status::AccessDenied : s;
}

Status FtpFileSystem::rename(StringView from, StringView to) {
  Parsed a(allocator_), b(allocator_);
  if (!parse(from, &a) || !parse(to, &b)) [[unlikely]] return Status::InvalidPath;
  if (a.server.empty() || b.server.empty() || a.at_root() || b.at_root()) [[unlikely]] return Status::AccessDenied;
  if (!a.server.view().equals_ignore_case(b.server.view())) [[unlikely]] return Status::Unsupported;
  const SharedPointer<Server> server = server_for(a.server.view());
  if (!server) [[unlikely]] return Status::OutOfMemory;
  Lease lease;
  Status s = acquire(server, nullptr, &lease);
  if (s != Status::Ok) [[unlikely]] return s;
  Connection& c = lease.c();
  s = ensure_connected(c);
  if (s != Status::Ok) [[unlikely]] return s;
  DirectoryEntry existing;
  const Status found = stat_remote(c, b, &existing);
  if (found == Status::Ok) return Status::AlreadyExists;
  if (found != Status::NotFound) return found;
  String line(allocator_), text(allocator_);
  if (!line.assign("RNFR ") || !line.append(a.remote.view())) [[unlikely]] return Status::OutOfMemory;
  uint32_t code = 0;
  s = command(c, line.view(), &code, &text);
  if (s != Status::Ok) [[unlikely]] return s;
  if (code != 350) return map_reply(code);
  // (RNTO must follow RNFR on the same connection: no reconnecting in between)
  s = raw_command(c, "RNTO", b.remote.view(), &code, &text);
  if (s != Status::Ok) [[unlikely]] return s;
  if (code == 250 || code == 200) return Status::Ok;
  s = map_reply(code);
  return s == Status::NotFound ? Status::AccessDenied : s;
}

}  // namespace network
