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

#include "Network/Mail/MailTransport.hpp"
#include "Crypto/Crypto.hpp"
#include "Kernel/Thread.hpp"
#include "Media/Dash.hpp"
#include "Network/Tls/TlsSocket.hpp"
#include "Utility/Move.hpp"

namespace network {
namespace mail {

namespace {

constexpr uint32_t kConnectMs = 15000, kStallMs = 30000;
constexpr uint64_t kMaxReplyBytes = 256 * 1024, kMaxMessageBytes = 16 * 1024 * 1024, kMaxHeaderLine = 8192;

char lower_char(char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : c; }
bool parse_uint(StringView text, uint32_t* out) {
  if (text.empty()) return false;
  uint64_t value = 0;
  for (char c : text) {
    if (c < '0' || c > '9') return false;
    value = value * 10 + static_cast<uint32_t>(c - '0');
    if (value > 0xFFFFFFFFull) return false;
  }
  *out = static_cast<uint32_t>(value);
  return true;
}

StringView trim(StringView text) {
  uint64_t start = 0, end = text.size();
  while (start < end && (text[start] == ' ' || text[start] == '\t' || text[start] == '\r' || text[start] == '\n')) ++start;
  while (end > start && (text[end - 1] == ' ' || text[end - 1] == '\t' || text[end - 1] == '\r' || text[end - 1] == '\n')) --end;
  return text.substr(start, end - start);
}

bool starts_ignore_case(StringView text, StringView prefix) {
  return prefix.size() <= text.size() && text.first(prefix.size()).equals_ignore_case(prefix);
}

uint64_t find_ignore_case(StringView text, StringView needle, uint64_t from = 0) {
  if (needle.empty()) return from <= text.size() ? from : StringView::npos;
  if (needle.size() > text.size()) return StringView::npos;
  for (uint64_t i = from; i + needle.size() <= text.size(); ++i) {
    bool same = true;
    for (uint64_t j = 0; j < needle.size(); ++j)
      if (lower_char(text[i + j]) != lower_char(needle[j])) {
        same = false;
        break;
      }
    if (same) return i;
  }
  return StringView::npos;
}

bool contains_ignore_case(StringView text, StringView needle) { return find_ignore_case(text, needle) != StringView::npos; }

bool has_control(StringView text) {
  for (char c : text)
    if (c == '\r' || c == '\n' || c == 0) return true;
  return false;
}

bool fail(String* error, StringView first, StringView second = StringView()) {
  if (!error) return false;
  error->clear();
  error->append(first);
  if (!second.empty()) error->append(second);
  return false;
}

void append_base64(ConstByteView bytes, String* out) {
  static const char kAlphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  for (uint64_t i = 0; i < bytes.size(); i += 3) {
    const uint32_t b0 = bytes[i], b1 = i + 1 < bytes.size() ? bytes[i + 1] : 0, b2 = i + 2 < bytes.size() ? bytes[i + 2] : 0;
    const uint32_t v = (b0 << 16) | (b1 << 8) | b2;
    out->push_back(kAlphabet[(v >> 18) & 63]);
    out->push_back(kAlphabet[(v >> 12) & 63]);
    out->push_back(i + 1 < bytes.size() ? kAlphabet[(v >> 6) & 63] : '=');
    out->push_back(i + 2 < bytes.size() ? kAlphabet[v & 63] : '=');
  }
}

int base64_value(char c) {
  if (c >= 'A' && c <= 'Z') return c - 'A';
  if (c >= 'a' && c <= 'z') return c - 'a' + 26;
  if (c >= '0' && c <= '9') return c - '0' + 52;
  if (c == '+') return 62;
  if (c == '/') return 63;
  return -1;
}

bool decode_base64_text(StringView text, String* out) {
  uint32_t bits = 0, count = 0;
  for (char c : text) {
    if (c == ' ' || c == '\t' || c == '\r' || c == '\n') continue;
    if (c == '=') break;
    const int v = base64_value(c);
    if (v < 0) continue;
    bits = (bits << 6) | static_cast<uint32_t>(v);
    if (++count == 4) {
      if (!out->push_back(static_cast<char>((bits >> 16) & 0xFF)) || !out->push_back(static_cast<char>((bits >> 8) & 0xFF)) ||
          !out->push_back(static_cast<char>(bits & 0xFF)))
        return false;
      bits = 0;
      count = 0;
    }
  }
  if (count == 2) out->push_back(static_cast<char>((bits >> 4) & 0xFF));
  else if (count == 3) {
    out->push_back(static_cast<char>((bits >> 10) & 0xFF));
    out->push_back(static_cast<char>((bits >> 2) & 0xFF));
  }
  return true;
}

int hex_value(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  return -1;
}

bool decode_quoted_printable(StringView text, String* out) {
  for (uint64_t i = 0; i < text.size(); ++i) {
    const char c = text[i];
    if (c == '=') {
      if (i + 1 < text.size() && text[i + 1] == '\n') {
        ++i;
        continue;
      }
      if (i + 2 < text.size() && text[i + 1] == '\r' && text[i + 2] == '\n') {
        i += 2;
        continue;
      }
      if (i + 2 < text.size()) {
        const int hi = hex_value(text[i + 1]), lo = hex_value(text[i + 2]);
        if (hi >= 0 && lo >= 0) {
          if (!out->push_back(static_cast<char>((hi << 4) | lo))) return false;
          i += 2;
          continue;
        }
      }
    }
    if (!out->push_back(c)) return false;
  }
  return true;
}

bool decode_header_words(StringView text, String* out) {
  out->clear();
  uint64_t i = 0;
  while (i < text.size()) {
    if (i + 1 < text.size() && text[i] == '=' && text[i + 1] == '?') {
      const uint64_t charset_end = find_ignore_case(text, "?", i + 2);
      const uint64_t enc_end = charset_end == StringView::npos ? StringView::npos : find_ignore_case(text, "?", charset_end + 1);
      const uint64_t end = enc_end == StringView::npos ? StringView::npos : find_ignore_case(text, "?=", enc_end + 1);
      if (charset_end != StringView::npos && enc_end != StringView::npos && end != StringView::npos && enc_end == charset_end + 2) {
        const char encoding = lower_char(text[charset_end + 1]);
        const StringView payload = text.substr(enc_end + 1, end - enc_end - 1);
        if (encoding == 'b') {
          if (!decode_base64_text(payload, out)) return false;
          i = end + 2;
          continue;
        }
        if (encoding == 'q') {
          for (uint64_t k = 0; k < payload.size(); ++k) {
            const char c = payload[k];
            if (c == '_') out->push_back(' ');
            else if (c == '=' && k + 2 < payload.size()) {
              const int hi = hex_value(payload[k + 1]), lo = hex_value(payload[k + 2]);
              if (hi >= 0 && lo >= 0) {
                out->push_back(static_cast<char>((hi << 4) | lo));
                k += 2;
              } else out->push_back(c);
            } else out->push_back(c);
          }
          i = end + 2;
          continue;
        }
      }
    }
    if (!out->push_back(text[i])) return false;
    ++i;
  }
  return true;
}

// The header block of a message: the part before the first empty line.
StringView header_block(StringView raw) {
  const uint64_t crlf = raw.find("\r\n\r\n");
  const uint64_t lf = raw.find("\n\n");
  uint64_t at = StringView::npos;
  if (crlf != StringView::npos) at = crlf;
  if (lf != StringView::npos && (at == StringView::npos || lf < at)) at = lf;
  return at == StringView::npos ? raw : raw.first(at);
}

StringView body_block(StringView raw, StringView headers) {
  if (headers.size() == raw.size()) return StringView();
  return raw.substr(headers.size() + (raw.size() > headers.size() + 3 && raw[headers.size()] == '\r' ? 4 : 2));
}

// One header of `headers`, unfolded. False when there is none.
bool get_header(StringView headers, const char* name, String* out) {
  out->clear();
  const StringView wanted(name);
  bool collecting = false;
  uint64_t at = 0;
  while (at <= headers.size()) {
    const uint64_t end = headers.find('\n', at);
    StringView line = end == StringView::npos ? headers.substr(at) : headers.substr(at, end - at);
    if (!line.empty() && line[line.size() - 1] == '\r') line = line.first(line.size() - 1);
    if (collecting) {
      if (!line.empty() && (line[0] == ' ' || line[0] == '\t')) {
        out->append(" ");
        out->append(trim(line));
        if (end == StringView::npos) break;
        at = end + 1;
        continue;
      }
      break;
    }
    if (line.size() > wanted.size() && line[wanted.size()] == ':' && line.first(wanted.size()).equals_ignore_case(wanted)) {
      out->append(trim(line.substr(wanted.size() + 1)));
      collecting = true;
    }
    if (end == StringView::npos) break;
    at = end + 1;
  }
  return collecting;
}

bool header_has_plain(StringView part, allocators::IAllocator& allocator) {
  const StringView headers = header_block(part);
  String type(allocator);
  if (!get_header(headers, "Content-Type", &type) || type.empty()) return true;
  return starts_ignore_case(trim(type.view()), "text/plain");
}

bool extract_boundary(StringView content_type, String* boundary) {
  const uint64_t at = find_ignore_case(content_type, "boundary=");
  if (at == StringView::npos) return false;
  StringView value = content_type.substr(at + 9);
  const uint64_t semi = value.find(';');
  if (semi != StringView::npos) value = value.first(semi);
  value = trim(value);
  if (value.size() >= 2 && value[0] == '"' && value[value.size() - 1] == '"') value = value.substr(1, value.size() - 2);
  boundary->clear();
  return boundary->append(value);
}

void decode_body_value(StringView body, StringView encoding, String* out, allocators::IAllocator& allocator) {
  out->clear();
  String enc(allocator);
  enc.assign(trim(encoding));
  if (enc.view().equals_ignore_case("base64")) decode_base64_text(body, out);
  else if (enc.view().equals_ignore_case("quoted-printable")) decode_quoted_printable(body, out);
  else out->assign(body);
}

bool parse_mime(StringView raw, String* from, String* to, String* cc, String* subject, String* message_id, String* body, uint32_t depth,
                allocators::IAllocator& allocator, bool* found_plain) {
  if (depth > 6) return true;
  const StringView headers = header_block(raw);
  const StringView content = body_block(raw, headers);
  if (depth == 0) {
    String value(allocator);
    if (get_header(headers, "From", &value)) decode_header_words(value.view(), from);
    if (get_header(headers, "To", &value)) decode_header_words(value.view(), to);
    if (get_header(headers, "Cc", &value)) decode_header_words(value.view(), cc);
    if (get_header(headers, "Subject", &value)) decode_header_words(value.view(), subject);
    if (get_header(headers, "Message-ID", &value)) message_id->assign(trim(value.view()));
  }
  String type(allocator), encoding(allocator), boundary(allocator);
  if (!get_header(headers, "Content-Type", &type)) type.assign("text/plain");
  get_header(headers, "Content-Transfer-Encoding", &encoding);
  const StringView tview = trim(type.view());
  if (starts_ignore_case(tview, "multipart/") && extract_boundary(tview, &boundary) && !boundary.empty()) {
    String delim(allocator);
    delim.assign("--");
    delim.append(boundary.view());
    // Find every boundary line. The text between one boundary line and the next is a part.
    bool have_body = false, have_plain = false;
    uint64_t search = 0;
    uint64_t part_start = StringView::npos;
    while (search <= content.size()) {
      const uint64_t end = content.find('\n', search);
      const StringView raw_line = end == StringView::npos ? content.substr(search) : content.substr(search, end - search);
      StringView line = raw_line;
      if (!line.empty() && line[line.size() - 1] == '\r') line = line.first(line.size() - 1);
      const StringView line_trim = trim(line);
      const bool is_delim = line_trim.size() >= delim.size() && line_trim.first(delim.size()).equals(delim.view());
      if (is_delim) {
        if (part_start != StringView::npos) {
          uint64_t part_end = search;
          if (part_end > 0 && content[part_end - 1] == '\n') --part_end;
          if (part_end > 0 && content[part_end - 1] == '\r') --part_end;
          if (part_end > part_start) {
            const StringView part = content.substr(part_start, part_end - part_start);
            const bool plain = header_has_plain(part, allocator);
            String part_body(allocator);
            bool part_plain = false;
            if (parse_mime(part, from, to, cc, subject, message_id, &part_body, depth + 1, allocator, &part_plain) && !part_body.empty()) {
              if (!have_body || (part_plain && !have_plain)) {
                body->assign(part_body.view());
                have_body = true;
                have_plain = part_plain && plain;
              }
            }
          }
        }
        const bool closing = line_trim.size() >= delim.size() + 2 && line_trim.substr(delim.size(), 2).equals("--");
        if (closing) break;
        part_start = end == StringView::npos ? content.size() : end + 1;
      }
      if (end == StringView::npos) break;
      search = end + 1;
    }
    *found_plain = have_plain;
    return true;
  }
  // A single part: text/plain (or HTML as a fallback when there is no plain part).
  if (depth == 0 || starts_ignore_case(tview, "text/plain") || starts_ignore_case(tview, "text/html")) {
    String decoded(allocator);
    decode_body_value(content, encoding.view(), &decoded, allocator);
    if (!*found_plain && (depth == 0 || starts_ignore_case(tview, "text/plain"))) {
      body->assign(decoded.view());
      if (starts_ignore_case(tview, "text/plain")) *found_plain = true;
      else if (depth == 0) *found_plain = true;
    }
  }
  return true;
}

// ---------------------------------------------------------------------------------------------------------------------------------------- a socket with line reads

struct Channel {
  INetworkStack* stack = nullptr;
  SharedPointer<ITcpSocket> socket;
  MailCancelCheck cancelled = nullptr;
  void* cancel_context = nullptr;
  uint64_t started_ms = 0, progress_ms = 0;

  bool stop_requested() const { return cancelled && cancelled(cancel_context); }
  bool write_all(ConstByteView data, String* error) {
    if (!socket || !stack) return fail(error, "The connection is not open.");
    progress_ms = stack->now_ms();
    while (!data.empty()) {
      if (stop_requested()) return fail(error, "The mail operation was cancelled.");
      if (socket->failed()) return fail(error, "The connection was closed.");
      const uint32_t n = socket->send(data);
      if (n > 0) {
        data = data.subview(n);
        progress_ms = stack->now_ms();
        continue;
      }
      if (stack->now_ms() - progress_ms > kStallMs) return fail(error, "The server stopped taking data.");
      stack->poll();
      kernel::sleep_us(100);
    }
    return true;
  }
  bool read_byte(uint8_t* out, String* error) {
    if (!socket || !stack) return fail(error, "The connection is not open.");
    progress_ms = stack->now_ms();
    for (;;) {
      if (stop_requested()) return fail(error, "The mail operation was cancelled.");
      if (socket->receive(ByteView(out, 1)) == 1) {
        progress_ms = stack->now_ms();
        return true;
      }
      if (socket->failed() || (socket->peer_closed() && socket->available() == 0)) return fail(error, "The server closed the connection.");
      if (stack->now_ms() - progress_ms > kStallMs) return fail(error, "The server did not answer in time.");
      stack->poll();
      kernel::sleep_us(100);
    }
  }
  bool read_line(String* line, String* error) {
    line->clear();
    for (;;) {
      uint8_t b = 0;
      if (!read_byte(&b, error)) return false;
      if (b == '\n') return true;
      if (b == '\r') continue;
      if (line->size() >= kMaxHeaderLine || !line->push_back(static_cast<char>(b))) return fail(error, "The server reply is too long.");
    }
  }
  bool read_exact(uint64_t count, String* out, String* error) {
    if (!socket || !stack) return fail(error, "The connection is not open.");
    out->clear();
    if (count > kMaxMessageBytes) return fail(error, "The message is too large.");
    uint8_t buffer[2048];
    while (count > 0) {
      const uint32_t ask = count < sizeof buffer ? static_cast<uint32_t>(count) : static_cast<uint32_t>(sizeof buffer);
      uint32_t got = 0;
      progress_ms = stack->now_ms();
      while (got < ask) {
        if (stop_requested()) return fail(error, "The mail operation was cancelled.");
        const uint32_t n = socket->receive(ByteView(buffer + got, ask - got));
        if (n > 0) {
          got += n;
          progress_ms = stack->now_ms();
          continue;
        }
        if (socket->failed() || (socket->peer_closed() && socket->available() == 0)) return fail(error, "The server closed the connection.");
        if (stack->now_ms() - progress_ms > kStallMs) return fail(error, "The server did not answer in time.");
        stack->poll();
        kernel::sleep_us(100);
      }
      for (uint32_t i = 0; i < got; ++i)
        if (!out->push_back(static_cast<char>(buffer[i]))) return fail(error, "Out of memory.");
      count -= got;
    }
    return true;
  }
  void close() {
    if (socket) socket->close();
    socket = SharedPointer<ITcpSocket>();
    stack = nullptr;
  }
  void abort() {
    if (socket) socket->abort();
    socket = SharedPointer<ITcpSocket>();
    stack = nullptr;
  }
};

bool secure_channel(Channel& ch, allocators::IAllocator& allocator, const MailEnvironment& environment, StringView host, uint16_t port, String* error) {
  if (!environment.random) return fail(error, "TLS is not ready: no random source.");
  if (!environment.roots && !environment.trust) return fail(error, "TLS is not ready: no certificate trust store.");
  String host_name(allocator);
  host_name.assign(host);
  TlsConfig config;
  Ipv4Address literal4;
  Ipv6Address literal6;
  StringView ipv6_host = host;
  if (ipv6_host.size() >= 2 && ipv6_host[0] == '[' && ipv6_host[ipv6_host.size() - 1] == ']') ipv6_host = ipv6_host.substr(1, ipv6_host.size() - 2);
  if (parse_ipv4(host, &literal4)) config.server_ipv4 = literal4.value();
  else if (parse_ipv6(ipv6_host, &literal6)) {
    config.has_server_ipv6 = true;
    config.server_ipv6 = literal6;
  } else config.server_name = host_name.c_str();
  config.trust = environment.roots;
  config.verify_certificates = environment.roots != nullptr;
  config.clock = environment.unix_seconds;
  config.clock_context = environment.clock_context;
  config.random = environment.random;
  SharedPointer<ITcpSocket> tls = SharedPointer<ITcpSocket>::make_as<TlsSocket>(allocator, *ch.stack, allocator, config, util::move(ch.socket));
  if (!tls) return fail(error, "Out of memory.");
  TlsSocket* socket = static_cast<TlsSocket*>(tls.get());
  const uint64_t started = ch.stack->now_ms();
  while (!socket->handshake_complete()) {
    if (ch.stop_requested()) {
      tls->abort();
      return fail(error, "The mail operation was cancelled.");
    }
    if (socket->failed() || socket->error() != TlsError::None) {
      const bool certificate = socket->error() == TlsError::Certificate;
      tls->abort();
      return fail(error, certificate ? "The server's certificate is not trusted." : "The TLS connection could not be made.");
    }
    if (ch.stack->now_ms() - started > kStallMs) {
      tls->abort();
      return fail(error, "The TLS connection took too long.");
    }
    ch.stack->poll();
    kernel::sleep_us(100);
  }
  if (!environment.roots) {
    uint8_t fingerprint[32];
    crypto::hash(crypto::HashKind::Sha256, socket->server_certificate(), fingerprint);
    String key(allocator);
    key.assign("mail:");
    for (char c : host) key.push_back(c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : c);
    key.push_back(':');
    key.append_uint(port);
    const HostTrust::Result trusted = environment.trust->check(key.view(), fingerprint);
    if (trusted == HostTrust::Result::Changed || trusted == HostTrust::Result::Unconfirmed) {
      tls->abort();
      return fail(error, "The server's certificate does not match the one remembered for it.");
    }
    if (trusted == HostTrust::Result::OutOfMemory) {
      tls->abort();
      return fail(error, "Out of memory.");
    }
  }
  ch.socket = util::move(tls);
  return true;
}

bool open_channel(IServerNetwork& network, allocators::IAllocator& allocator, const MailEnvironment& environment, StringView host, uint16_t port,
                  MailSecurity security, Channel* ch, String* error, MailCancelCheck cancelled, void* cancel_context) {
  ch->stack = nullptr;
  ch->socket = SharedPointer<ITcpSocket>();
  ch->cancelled = cancelled;
  ch->cancel_context = cancel_context;
  if (host.empty() || port == 0) return fail(error, "The mail server is not set.");
  if (ch->stop_requested()) return fail(error, "The mail operation was cancelled.");
  SharedPointer<ITcpSocket> socket;
  INetworkStack* stack = nullptr;
  const filesystem::Status status = network.connect(host, port, kConnectMs, &socket, &stack, cancelled, cancel_context);
  if (status != filesystem::Status::Ok || !socket || !stack) {
    if (ch->stop_requested()) return fail(error, "The mail operation was cancelled.");
    return fail(error, "The mail server could not be reached.");
  }
  if (ch->stop_requested()) {
    socket->abort();
    return fail(error, "The mail operation was cancelled.");
  }
  ch->stack = stack;
  ch->socket = util::move(socket);
  ch->started_ms = stack->now_ms();
  if (security == MailSecurity::ImplicitTls) return secure_channel(*ch, allocator, environment, host, port, error);
  return true;
}

// ---------------------------------------------------------------------------------------------------------------------------------------- SMTP

bool smtp_read_reply(Channel& ch, allocators::IAllocator& allocator, uint32_t* code, String* text, String* error) {
  text->clear();
  *code = 0;
  uint64_t total = 0;
  for (;;) {
    String line(allocator);
    if (!ch.read_line(&line, error)) return false;
    if (line.size() < 3) return fail(error, "The SMTP server sent an invalid reply.");
    uint32_t value = 0;
    if (!parse_uint(line.view().first(3), &value)) return fail(error, "The SMTP server sent an invalid reply.");
    if (*code == 0) *code = value;
    else if (value != *code) return fail(error, "The SMTP server sent an invalid reply.");
    total += line.size();
    if (total > kMaxReplyBytes) return fail(error, "The SMTP server reply is too long.");
    const StringView rest = line.size() > 4 ? line.view().substr(4) : StringView();
    if (!text->empty()) text->push_back('\n');
    text->append(rest);
    if (line.size() == 3 || line[3] == ' ') return true;
    if (line[3] != '-') return fail(error, "The SMTP server sent an invalid reply.");
  }
}

bool smtp_command(Channel& ch, allocators::IAllocator& allocator, StringView command, uint32_t* code, String* text, String* error) {
  String line(allocator);
  line.assign(command);
  line.append("\r\n");
  if (!ch.write_all(ConstByteView(reinterpret_cast<const uint8_t*>(line.data()), line.size()), error)) return false;
  return smtp_read_reply(ch, allocator, code, text, error);
}

StringView without_angle(StringView text) {
  text = trim(text);
  const uint64_t open = text.find('<'), close = text.find('>');
  if (open != StringView::npos && close != StringView::npos && close > open) return trim(text.substr(open + 1, close - open - 1));
  return text;
}

void collect_addresses(StringView list, List<String>* out, allocators::IAllocator& allocator) {
  uint64_t at = 0;
  while (at <= list.size()) {
    const uint64_t comma = list.find(',', at);
    const StringView item = trim(comma == StringView::npos ? list.substr(at) : list.substr(at, comma - at));
    const StringView address = without_angle(item);
    if (!address.empty()) {
      String copy(allocator);
      if (copy.assign(address)) out->push_back(util::move(copy));
    }
    if (comma == StringView::npos) break;
    at = comma + 1;
  }
}

void compose_message(const OutgoingMail& message, StringView from, const List<String>& recipients, const List<String>& copies, String* raw) {
  raw->clear();
  raw->append("From: ");
  raw->append(from);
  raw->append("\r\nTo: ");
  raw->append(message.to.view());
  if (!message.cc.empty()) {
    raw->append("\r\nCc: ");
    raw->append(message.cc.view());
  }
  raw->append("\r\nSubject: ");
  raw->append(message.subject.view());
  raw->append("\r\nMIME-Version: 1.0\r\nContent-Type: text/plain; charset=UTF-8\r\nContent-Transfer-Encoding: 8bit\r\n\r\n");
  raw->append(message.body.view());
  (void)recipients;
  (void)copies;
}

bool send_data(Channel& ch, const OutgoingMail& message, StringView from, const List<String>& recipients, const List<String>& copies,
               allocators::IAllocator& allocator, String* error) {
  String raw(allocator);
  compose_message(message, from, recipients, copies, &raw);
  String wire(allocator);
  // CRLF line endings and SMTP dot-stuffing.
  bool line_start = true;
  for (uint64_t i = 0; i < raw.size(); ++i) {
    char c = raw[i];
    if (c == '\r') {
      if (i + 1 < raw.size() && raw[i + 1] == '\n') ++i;
      wire.append("\r\n");
      line_start = true;
      continue;
    }
    if (c == '\n') {
      wire.append("\r\n");
      line_start = true;
      continue;
    }
    if (line_start && c == '.') wire.push_back('.');
    wire.push_back(c);
    line_start = false;
  }
  if (!line_start) wire.append("\r\n");
  wire.append(".\r\n");
  return ch.write_all(ConstByteView(reinterpret_cast<const uint8_t*>(wire.data()), wire.size()), error);
}

bool smtp_send(const MailAccount& account, const OutgoingMail& message, IServerNetwork& network, allocators::IAllocator& allocator,
               const MailEnvironment& environment, String* error, MailCancelCheck cancelled, void* cancel_context) {
  if (!account.has_smtp()) return fail(error, "The SMTP server is not set.");
  const StringView from_text = message.from.empty() ? account.address.view() : message.from.view();
  if (has_control(from_text) || has_control(message.to.view()) || has_control(message.cc.view()) || has_control(message.subject.view()))
    return fail(error, "A header has a line break in it.");
  const StringView from = without_angle(from_text);
  if (from.empty()) return fail(error, "The sender address is empty.");
  List<String> recipients(allocator), copies(allocator);
  collect_addresses(message.to.view(), &recipients, allocator);
  collect_addresses(message.cc.view(), &copies, allocator);
  if (recipients.count() == 0) return fail(error, "No recipient address.");

  Channel ch;
  if (!open_channel(network, allocator, environment, account.smtp_host.view(), account.smtp_port, account.smtp_security, &ch, error, cancelled,
                    cancel_context))
    return false;
  uint32_t code = 0;
  String reply(allocator);
  const auto stop = [&](bool result) { ch.abort(); return result; };
  if (!smtp_read_reply(ch, allocator, &code, &reply, error)) return stop(false);
  if (code != 220) return stop(fail(error, "The SMTP server refused the connection: ", reply.view()));

  String capabilities(allocator);
  String command(allocator);
  command.assign("EHLO localhost");
  if (!smtp_command(ch, allocator, command.view(), &code, &reply, error)) return stop(false);
  if (code / 100 == 2) capabilities.assign(reply.view());
  else {
    command.assign("HELO localhost");
    if (!smtp_command(ch, allocator, command.view(), &code, &reply, error)) return stop(false);
    if (code / 100 != 2) return stop(fail(error, "The SMTP server refused the greeting: ", reply.view()));
    capabilities.clear();
  }

  if (account.smtp_security == MailSecurity::StartTls) {
    bool offered = false;
    uint64_t at = 0;
    while (at <= capabilities.size()) {
      const uint64_t end = capabilities.view().find('\n', at);
      const StringView line = end == StringView::npos ? capabilities.view().substr(at) : capabilities.view().substr(at, end - at);
      if (starts_ignore_case(line, "STARTTLS")) offered = true;
      if (end == StringView::npos) break;
      at = end + 1;
    }
    if (!offered) return stop(fail(error, "The SMTP server does not support STARTTLS."));
    command.assign("STARTTLS");
    if (!smtp_command(ch, allocator, command.view(), &code, &reply, error)) return stop(false);
    if (code != 220) return stop(fail(error, "The SMTP server refused STARTTLS: ", reply.view()));
    if (!secure_channel(ch, allocator, environment, account.smtp_host.view(), account.smtp_port, error)) return stop(false);
    command.assign("EHLO localhost");
    if (!smtp_command(ch, allocator, command.view(), &code, &reply, error)) return stop(false);
    if (code / 100 != 2) return stop(fail(error, "The SMTP server refused the greeting: ", reply.view()));
    capabilities.assign(reply.view());
  }

  bool plain = false, login = false, advertised = false;
  {
    uint64_t at = 0;
    while (at <= capabilities.size()) {
      const uint64_t end = capabilities.view().find('\n', at);
      const StringView line = trim(end == StringView::npos ? capabilities.view().substr(at) : capabilities.view().substr(at, end - at));
      if (starts_ignore_case(line, "AUTH ") || starts_ignore_case(line, "AUTH=")) {
        advertised = true;
        const uint64_t start = line.size() > 5 && line[4] == '=' ? 5 : 5;
        StringView methods = trim(line.substr(start));
        uint64_t m = 0;
        while (m <= methods.size()) {
          const uint64_t space = methods.find(' ', m);
          const StringView method = space == StringView::npos ? methods.substr(m) : methods.substr(m, space - m);
          if (method.equals_ignore_case("PLAIN")) plain = true;
          else if (method.equals_ignore_case("LOGIN")) login = true;
          if (space == StringView::npos) break;
          m = space + 1;
        }
      }
      if (end == StringView::npos) break;
      at = end + 1;
    }
  }
  if (!account.user.empty()) {
    if (plain || (!login && !advertised)) {
      String token(allocator);
      token.push_back(0);
      token.append(account.user.view());
      token.push_back(0);
      token.append(account.password.view());
      String encoded(allocator);
      append_base64(ConstByteView(reinterpret_cast<const uint8_t*>(token.data()), token.size()), &encoded);
      command.assign("AUTH PLAIN ");
      command.append(encoded.view());
      if (!smtp_command(ch, allocator, command.view(), &code, &reply, error)) return stop(false);
      if (code / 100 != 2) return stop(fail(error, "The SMTP server refused the login: ", reply.view()));
    } else if (login) {
      command.assign("AUTH LOGIN");
      if (!smtp_command(ch, allocator, command.view(), &code, &reply, error)) return stop(false);
      if (code != 334) return stop(fail(error, "The SMTP server refused the login: ", reply.view()));
      String encoded(allocator);
      append_base64(ConstByteView(reinterpret_cast<const uint8_t*>(account.user.data()), account.user.size()), &encoded);
      if (!smtp_command(ch, allocator, encoded.view(), &code, &reply, error)) return stop(false);
      if (code != 334) return stop(fail(error, "The SMTP server refused the user name: ", reply.view()));
      encoded.clear();
      append_base64(ConstByteView(reinterpret_cast<const uint8_t*>(account.password.data()), account.password.size()), &encoded);
      if (!smtp_command(ch, allocator, encoded.view(), &code, &reply, error)) return stop(false);
      if (code / 100 != 2) return stop(fail(error, "The SMTP server refused the password: ", reply.view()));
    } else {
      return stop(fail(error, "The SMTP server offers no supported login method."));
    }
  }

  command.assign("MAIL FROM:<");
  command.append(from);
  command.push_back('>');
  if (!smtp_command(ch, allocator, command.view(), &code, &reply, error)) return stop(false);
  if (code / 100 != 2) return stop(fail(error, "The SMTP server refused the sender: ", reply.view()));
  for (const String& recipient : recipients) {
    command.assign("RCPT TO:<");
    command.append(recipient.view());
    command.push_back('>');
    if (!smtp_command(ch, allocator, command.view(), &code, &reply, error)) return stop(false);
    if (code / 100 != 2) return stop(fail(error, "The SMTP server refused a recipient: ", reply.view()));
  }
  for (const String& copy : copies) {
    command.assign("RCPT TO:<");
    command.append(copy.view());
    command.push_back('>');
    if (!smtp_command(ch, allocator, command.view(), &code, &reply, error)) return stop(false);
    if (code / 100 != 2) return stop(fail(error, "The SMTP server refused a recipient: ", reply.view()));
  }
  command.assign("DATA");
  if (!smtp_command(ch, allocator, command.view(), &code, &reply, error)) return stop(false);
  if (code != 354) return stop(fail(error, "The SMTP server refused the message data: ", reply.view()));
  if (!send_data(ch, message, from_text, recipients, copies, allocator, error)) return stop(false);
  if (!smtp_read_reply(ch, allocator, &code, &reply, error)) return stop(false);
  if (code / 100 != 2) return stop(fail(error, "The SMTP server refused the message: ", reply.view()));
  command.assign("QUIT");
  String ignored(allocator);
  uint32_t ignored_code = 0;
  smtp_command(ch, allocator, command.view(), &ignored_code, &ignored, nullptr);
  ch.close();
  return true;
}

// ---------------------------------------------------------------------------------------------------------------------------------------- IMAP

struct ImapResponse {
  explicit ImapResponse(allocators::IAllocator& allocator) : line(allocator), literals(allocator) {}
  ImapResponse(ImapResponse&& other) : line(static_cast<String&&>(other.line)), literals(other.line.allocator()) {
    for (String& literal : other.literals) literals.push_back(util::move(literal));
  }
  ImapResponse& operator=(ImapResponse&& other) {
    if (this != &other) {
      line = static_cast<String&&>(other.line);
      literals.clear();
      for (String& literal : other.literals) literals.push_back(util::move(literal));
    }
    return *this;
  }
  ImapResponse(const ImapResponse&) = delete;
  ImapResponse& operator=(const ImapResponse&) = delete;
  String line;
  List<String> literals;
};

bool imap_read_response(Channel& ch, ImapResponse* out, String* error) {
  out->line.clear();
  out->literals.clear();
  uint64_t total = 0;
  allocators::IAllocator& allocator = out->line.allocator();
  for (;;) {
    String line(allocator);
    if (!ch.read_line(&line, error)) return false;
    total += line.size();
    if (total > kMaxMessageBytes) return fail(error, "The IMAP server reply is too large.");
    const StringView view = line.view();
    uint64_t literal_size = 0;
    bool has_literal = false;
    uint64_t digit_end = 0;
    if (!view.empty() && view[view.size() - 1] == '}') {
      const uint64_t open = view.find('{');
      if (open != StringView::npos) {
        uint64_t end = view.size() - 1;
        bool plus = false;
        if (end > open + 1 && view[end - 1] == '+') {
          plus = true;
          --end;
        }
        StringView digits = view.substr(open + 1, end - open - 1);
        (void)plus;
        uint32_t length = 0;
        if (!digits.empty() && parse_uint(digits, &length) && length <= kMaxMessageBytes) {
          literal_size = length;
          has_literal = true;
          digit_end = open;
        }
      }
    }
    if (has_literal) {
      out->line.append(view.first(digit_end));
      String literal(allocator);
      if (!ch.read_exact(literal_size, &literal, error)) return false;
      if (!out->literals.push_back(util::move(literal))) return fail(error, "Out of memory.");
      // The rest of the response (usually ")") follows directly after the literal and ends the response line.
      String rest(allocator);
      if (!ch.read_line(&rest, error)) return false;
      out->line.append(rest.view());
      return true;
    }
    out->line.append(view);
    return true;
  }
}

bool imap_command(Channel& ch, allocators::IAllocator& allocator, uint32_t* tag_number, StringView command, List<ImapResponse>* untagged,
                  String* error) {
  const uint32_t number = ++*tag_number;
  String tag(allocator);
  tag.assign("a");
  if (number < 10) tag.push_back('0');
  tag.append_uint(number);
  String line(allocator);
  line.assign(tag.view());
  line.push_back(' ');
  line.append(command);
  line.append("\r\n");
  if (!ch.write_all(ConstByteView(reinterpret_cast<const uint8_t*>(line.data()), line.size()), error)) return false;
  for (;;) {
    ImapResponse response(allocator);
    if (!imap_read_response(ch, &response, error)) return false;
    const StringView view = response.line.view();
    if (view.size() > tag.size() && view.first(tag.size()).equals(tag.view()) && view[tag.size()] == ' ') {
      const StringView rest = trim(view.substr(tag.size() + 1));
      if (starts_ignore_case(rest, "OK")) return true;
      return fail(error, "The IMAP server refused the command: ", rest);
    }
    if (view.size() > 0 && view[0] == '+') continue;
    if (view.size() > 0 && view[0] == '*') {
      if (contains_ignore_case(view, " BYE")) return fail(error, "The IMAP server closed the connection: ", trim(view));
      if (untagged) untagged->push_back(util::move(response));
      continue;
    }
    return fail(error, "The IMAP server sent an invalid reply.");
  }
}

bool imap_receive(const MailAccount& account, List<IncomingMail>* out, IServerNetwork& network, allocators::IAllocator& allocator,
                  const MailEnvironment& environment, String* error, MailCancelCheck cancelled, void* cancel_context) {
  out->clear();
  if (!account.has_imap()) return fail(error, "The IMAP server is not set.");
  Channel ch;
  if (!open_channel(network, allocator, environment, account.imap_host.view(), account.imap_port, account.imap_security, &ch, error, cancelled,
                    cancel_context))
    return false;
  const auto stop = [&](bool result) { ch.abort(); return result; };
  uint32_t tag = 0;
  ImapResponse greeting(allocator);
  if (!imap_read_response(ch, &greeting, error)) return stop(false);
  const StringView greet = trim(greeting.line.view());
  const bool preauth = starts_ignore_case(greet, "* PREAUTH");
  if (!starts_ignore_case(greet, "* OK") && !preauth) return stop(fail(error, "The IMAP server refused the connection: ", greet));

  if (account.imap_security == MailSecurity::StartTls) {
    if (preauth) return stop(fail(error, "The IMAP server does not allow STARTTLS after a pre-authenticated greeting."));
    if (!imap_command(ch, allocator, &tag, "STARTTLS", nullptr, error)) return stop(false);
    if (!secure_channel(ch, allocator, environment, account.imap_host.view(), account.imap_port, error)) return stop(false);
  }
  // CAPABILITY is not required before login, but it lets the server tell us about errors before the mailbox is touched.
  List<ImapResponse> ignored(allocator);
  if (!imap_command(ch, allocator, &tag, "CAPABILITY", &ignored, error)) return stop(false);
  if (!account.user.empty() && !preauth) {
    String escaped_user(allocator), escaped_password(allocator);
    const auto quote = [](StringView in, String* quoted) {
      if (has_control(in)) return false;
      quoted->clear();
      quoted->push_back('"');
      for (char c : in) {
        if (c == '"' || c == '\\') quoted->push_back('\\');
        quoted->push_back(c);
      }
      quoted->push_back('"');
      return true;
    };
    if (!quote(account.user.view(), &escaped_user) || !quote(account.password.view(), &escaped_password))
      return stop(fail(error, "The user name or password has a line break in it."));
    String command(allocator);
    command.assign("LOGIN ");
    command.append(escaped_user.view());
    command.push_back(' ');
    command.append(escaped_password.view());
    ignored.clear();
    if (!imap_command(ch, allocator, &tag, command.view(), &ignored, error)) return stop(false);
  }
  ignored.clear();
  if (!imap_command(ch, allocator, &tag, "SELECT \"INBOX\"", &ignored, error)) return stop(false);
  List<ImapResponse> responses(allocator);
  if (!imap_command(ch, allocator, &tag, "UID FETCH 1:* (UID FLAGS BODY.PEEK[])", &responses, error)) return stop(false);

  for (const ImapResponse& response : responses) {
    if (response.literals.count() == 0) continue;
    const StringView line = response.line.view();
    if (find_ignore_case(line, "FETCH") == StringView::npos) continue;
    const uint64_t uid_at = find_ignore_case(line, "UID ");
    if (uid_at == StringView::npos) continue;
    uint64_t start = uid_at + 4;
    while (start < line.size() && line[start] == ' ') ++start;
    uint64_t end = start;
    while (end < line.size() && line[end] >= '0' && line[end] <= '9') ++end;
    if (end == start) continue;
    IncomingMail mail(allocator);
    if (!mail.remote_id.assign(line.substr(start, end - start))) return stop(fail(error, "Out of memory."));
    const uint64_t flags_at = find_ignore_case(line, "FLAGS (");
    if (flags_at != StringView::npos) {
      const uint64_t close = line.find(')', flags_at + 7);
      const StringView flags = close == StringView::npos ? line.substr(flags_at + 7) : line.substr(flags_at + 7, close - flags_at - 7);
      mail.read = contains_ignore_case(flags, "\\Seen");
    }
    const String& raw = response.literals[0];
    bool found_plain = false;
    if (!parse_mime(raw.view(), &mail.from, &mail.to, &mail.cc, &mail.subject, &mail.message_id, &mail.body, 0, allocator, &found_plain))
      return stop(fail(error, "Out of memory."));
    if (!out->push_back(util::move(mail))) return stop(fail(error, "Out of memory."));
  }
  ignored.clear();
  String logout(allocator);
  if (imap_command(ch, allocator, &tag, "LOGOUT", &ignored, nullptr)) {
  } else {
    // The server normally closes right after answering LOGOUT; a missing answer does not undo what was fetched.
  }
  ch.close();
  return true;
}

// ---------------------------------------------------------------------------------------------------------------------------------------- POP3

enum class PopStatus : uint8_t { Ok, Refused, Error };

PopStatus pop3_command(Channel& ch, allocators::IAllocator& allocator, StringView command, String* reply, String* error) {
  if (has_control(command)) {
    fail(error, "The mail account has a line break in it.");
    return PopStatus::Error;
  }
  String line(allocator);
  line.assign(command);
  line.append("\r\n");
  if (!ch.write_all(ConstByteView(reinterpret_cast<const uint8_t*>(line.data()), line.size()), error)) return PopStatus::Error;
  String status(allocator);
  if (!ch.read_line(&status, error)) return PopStatus::Error;
  if (starts_ignore_case(status.view(), "+OK")) {
    if (reply) reply->assign(status.size() > 3 ? trim(status.view().substr(3)) : StringView());
    return PopStatus::Ok;
  }
  if (starts_ignore_case(status.view(), "-ERR")) {
    if (reply) reply->assign(status.size() > 4 ? trim(status.view().substr(4)) : StringView());
    return PopStatus::Refused;
  }
  fail(error, "The POP3 server sent an invalid reply.");
  return PopStatus::Error;
}

bool pop3_read_multiline(Channel& ch, allocators::IAllocator& allocator, List<String>* lines, String* error) {
  lines->clear();
  uint64_t total = 0;
  for (;;) {
    String line(allocator);
    if (!ch.read_line(&line, error)) return false;
    total += line.size();
    if (total > kMaxMessageBytes) return fail(error, "The POP3 server reply is too large.");
    if (line.view().equals(".")) return true;
    if (!lines->push_back(util::move(line))) return fail(error, "Out of memory.");
  }
}

bool pop3_read_message(Channel& ch, allocators::IAllocator& allocator, String* raw, String* error) {
  raw->clear();
  uint64_t total = 0;
  for (;;) {
    String line(allocator);
    if (!ch.read_line(&line, error)) return false;
    if (line.view().equals(".")) return true;
    StringView content = line.view();
    if (content.size() > 1 && content[0] == '.' && content[1] == '.') content = content.substr(1);
    total += content.size() + 2;
    if (total > kMaxMessageBytes) return fail(error, "The message is too large.");
    if (!raw->append(content) || !raw->append("\r\n")) return fail(error, "Out of memory.");
  }
}

void append_sha256_hex(ConstByteView bytes, String* out) {
  static const char kHex[] = "0123456789abcdef";
  uint8_t digest[32];
  crypto::hash(crypto::HashKind::Sha256, bytes, digest);
  for (uint8_t b : digest) {
    out->push_back(kHex[b >> 4]);
    out->push_back(kHex[b & 15]);
  }
}

struct Pop3Entry {
  explicit Pop3Entry(allocators::IAllocator& a) : uid(a) {}
  uint32_t number = 0;
  String uid;
};

bool pop3_receive(const MailAccount& account, List<IncomingMail>* out, IServerNetwork& network, allocators::IAllocator& allocator,
                  const MailEnvironment& environment, String* error, MailCancelCheck cancelled, void* cancel_context) {
  out->clear();
  if (!account.has_pop3()) return fail(error, "The POP3 server is not set.");
  Channel ch;
  if (!open_channel(network, allocator, environment, account.imap_host.view(), account.imap_port, account.imap_security, &ch, error, cancelled,
                    cancel_context))
    return false;
  const auto stop = [&](bool result) {
    ch.abort();
    if (!result) out->clear();
    return result;
  };
  String greeting(allocator);
  if (!ch.read_line(&greeting, error)) return stop(false);
  if (!starts_ignore_case(greeting.view(), "+OK")) return stop(fail(error, "The POP3 server refused the connection: ", trim(greeting.view())));

  // CAPA is optional: a server without it may still support USER/PASS, UIDL and RETR.
  String reply(allocator);
  List<String> lines(allocator);
  const PopStatus capa = pop3_command(ch, allocator, "CAPA", &reply, error);
  if (capa == PopStatus::Error) return stop(false);
  if (capa == PopStatus::Ok && !pop3_read_multiline(ch, allocator, &lines, error)) return stop(false);
  if (account.imap_security == MailSecurity::StartTls) {
    const PopStatus stls = pop3_command(ch, allocator, "STLS", &reply, error);
    if (stls == PopStatus::Error) return stop(false);
    if (stls == PopStatus::Refused) return stop(fail(error, "The POP3 server does not support STARTTLS: ", reply.view()));
    if (!secure_channel(ch, allocator, environment, account.imap_host.view(), account.imap_port, error)) return stop(false);
  }

  if (!account.user.empty()) {
    if (has_control(account.user.view()) || has_control(account.password.view()))
      return stop(fail(error, "The user name or password has a line break in it."));
    String command(allocator);
    command.assign("USER ");
    command.append(account.user.view());
    PopStatus status = pop3_command(ch, allocator, command.view(), &reply, error);
    if (status == PopStatus::Error) return stop(false);
    if (status == PopStatus::Refused) return stop(fail(error, "The POP3 server refused the user name: ", reply.view()));
    command.assign("PASS ");
    command.append(account.password.view());
    status = pop3_command(ch, allocator, command.view(), &reply, error);
    if (status == PopStatus::Error) return stop(false);
    if (status == PopStatus::Refused) return stop(fail(error, "The POP3 server refused the password: ", reply.view()));
  }

  List<Pop3Entry> entries(allocator);
  const PopStatus uidl = pop3_command(ch, allocator, "UIDL", &reply, error);
  if (uidl == PopStatus::Error) return stop(false);
  if (uidl == PopStatus::Ok) {
    if (!pop3_read_multiline(ch, allocator, &lines, error)) return stop(false);
    for (const String& line : lines) {
      const StringView text = trim(line.view());
      const uint64_t space = text.find(' ');
      if (space == StringView::npos) continue;
      uint32_t number = 0;
      if (!parse_uint(text.first(space), &number) || number == 0) continue;
      Pop3Entry entry(allocator);
      entry.number = number;
      if (!entry.uid.assign(trim(text.substr(space + 1)))) return stop(fail(error, "Out of memory."));
      if (!entries.push_back(util::move(entry))) return stop(fail(error, "Out of memory."));
    }
  } else {
    const PopStatus list = pop3_command(ch, allocator, "LIST", &reply, error);
    if (list == PopStatus::Error) return stop(false);
    if (list == PopStatus::Refused) return stop(fail(error, "The POP3 server did not list its messages: ", reply.view()));
    if (!pop3_read_multiline(ch, allocator, &lines, error)) return stop(false);
    for (const String& line : lines) {
      const StringView text = trim(line.view());
      const uint64_t space = text.find(' ');
      uint32_t number = 0;
      if (!parse_uint(space == StringView::npos ? text : text.first(space), &number) || number == 0) continue;
      Pop3Entry entry(allocator);
      entry.number = number;
      if (!entries.push_back(util::move(entry))) return stop(fail(error, "Out of memory."));
    }
  }

  for (const Pop3Entry& entry : entries) {
    if (ch.stop_requested()) return stop(fail(error, "The mail operation was cancelled."));
    String command(allocator);
    command.assign("RETR ");
    command.append_uint(entry.number);
    const PopStatus status = pop3_command(ch, allocator, command.view(), &reply, error);
    if (status == PopStatus::Error) return stop(false);
    if (status == PopStatus::Refused) return stop(fail(error, "The POP3 server refused a message: ", reply.view()));
    String raw(allocator);
    if (!pop3_read_message(ch, allocator, &raw, error)) return stop(false);
    IncomingMail mail(allocator);
    bool found_plain = false;
    if (!parse_mime(raw.view(), &mail.from, &mail.to, &mail.cc, &mail.subject, &mail.message_id, &mail.body, 0, allocator, &found_plain))
      return stop(fail(error, "Out of memory."));
    if (!mail.remote_id.assign("pop3:")) return stop(fail(error, "Out of memory."));
    if (!entry.uid.empty()) {
      if (!mail.remote_id.append(entry.uid.view())) return stop(fail(error, "Out of memory."));
    } else {
      if (!mail.remote_id.append("hash:")) return stop(fail(error, "Out of memory."));
      append_sha256_hex(ConstByteView(reinterpret_cast<const uint8_t*>(raw.data()), raw.size()), &mail.remote_id);
    }
    if (!out->push_back(util::move(mail))) return stop(fail(error, "Out of memory."));
  }
  if (ch.stop_requested()) return stop(fail(error, "The mail operation was cancelled."));
  const PopStatus quit = pop3_command(ch, allocator, "QUIT", &reply, nullptr);
  (void)quit;   // (the messages are already fetched; a closed connection at QUIT does not undo them)
  ch.close();
  return true;
}

// ---------------------------------------------------------------------------------------------------------------------------------------- Exchange EWS

constexpr const char* kEwsPath = "/EWS/Exchange.asmx";
constexpr uint64_t kMaxEwsBody = 16 * 1024 * 1024;
constexpr uint32_t kEwsPage = 100;
constexpr uint32_t kEwsBatch = 100;

bool valid_xml_text(StringView text) {
  for (unsigned char c : text)
    if (c < 0x20 && c != '\t' && c != '\n' && c != '\r') return false;
  return true;
}

bool append_xml_escaped(StringView text, String* out) {
  for (char c : text) {
    switch (c) {
      case '&': if (!out->append("&amp;")) return false; break;
      case '<': if (!out->append("&lt;")) return false; break;
      case '>': if (!out->append("&gt;")) return false; break;
      case '"': if (!out->append("&quot;")) return false; break;
      case '\'': if (!out->append("&apos;")) return false; break;
      default: if (!out->push_back(c)) return false; break;
    }
  }
  return true;
}

bool valid_host_text(StringView host) {
  if (host.empty()) return false;
  for (unsigned char c : host)
    if (c <= 0x20 || c >= 0x7F) return false;
  return true;
}

bool exchange_endpoint(StringView server, String* host, String* path, String* error) {
  const StringView text = trim(server);
  if (text.empty()) return fail(error, "The Exchange server is not set.");
  if (text.starts_with("http://") || text.starts_with("https://")) return fail(error, "Write the Exchange server as a host name, not a URL.");
  const uint64_t slash = text.find('/');
  const StringView host_part = slash == StringView::npos ? text : text.first(slash);
  if (!valid_host_text(host_part) || has_control(text)) return fail(error, "The Exchange server name is not valid.");
  if (!host->assign(host_part)) return fail(error, "Out of memory.");
  if (slash == StringView::npos) {
    if (!path->assign(kEwsPath)) return fail(error, "Out of memory.");
  } else if (!path->assign(text.substr(slash))) {
    return fail(error, "Out of memory.");
  }
  return true;
}

bool http_read_response(Channel& ch, allocators::IAllocator& allocator, uint32_t* status, String* body, String* error) {
  body->clear();
  *status = 0;
  for (uint32_t interim = 0; interim < 8; ++interim) {
    String line(allocator);
    do {
      if (!ch.read_line(&line, error)) return false;
    } while (line.empty());
    if (!line.view().starts_with("HTTP/")) return fail(error, "The Exchange server sent an invalid HTTP reply.");
    const uint64_t space = line.view().find(' ');
    if (space == StringView::npos) return fail(error, "The Exchange server sent an invalid HTTP reply.");
    const StringView rest = line.view().substr(space + 1);
    uint32_t code = 0;
    if (rest.size() < 3 || !parse_uint(rest.first(3), &code) || code < 100 || code > 999) return fail(error, "The Exchange server sent an invalid HTTP reply.");
    bool chunked = false, has_length = false;
    uint64_t length = 0, header_total = 0;
    for (;;) {
      String header(allocator);
      if (!ch.read_line(&header, error)) return false;
      if (header.empty()) break;
      header_total += header.size() + 2;
      if (header_total > kMaxReplyBytes) return fail(error, "The Exchange server reply is too large.");
      if (starts_ignore_case(header.view(), "Content-Length:")) {
        uint32_t value = 0;
        if (!parse_uint(trim(header.view().substr(15)), &value)) return fail(error, "The Exchange server sent an invalid HTTP reply.");
        has_length = true;
        length = value;
      } else if (starts_ignore_case(header.view(), "Transfer-Encoding:") && contains_ignore_case(header.view(), "chunked")) {
        chunked = true;
      }
    }
    if (code / 100 == 1) continue;
    *status = code;
    if (code == 204 || code == 304) return true;
    if (chunked) {
      for (;;) {
        String size_line(allocator);
        if (!ch.read_line(&size_line, error)) return false;
        const StringView text = trim(size_line.view());
        uint64_t size = 0;
        uint32_t digits = 0;
        for (char c : text) {
          int v = -1;
          if (c >= '0' && c <= '9') v = c - '0';
          else if (c >= 'a' && c <= 'f') v = c - 'a' + 10;
          else if (c >= 'A' && c <= 'F') v = c - 'A' + 10;
          if (v < 0) break;
          if (size > (kMaxEwsBody >> 4)) return fail(error, "The Exchange server reply is too large.");
          size = (size << 4) | static_cast<uint64_t>(v);
          ++digits;
        }
        if (digits == 0 && !text.empty()) return fail(error, "The Exchange server sent an invalid HTTP reply.");
        if (size == 0) {
          for (uint32_t trailers = 0; trailers < 100; ++trailers) {
            String trailer(allocator);
            if (!ch.read_line(&trailer, error)) return false;
            if (trailer.empty()) return true;
          }
          return fail(error, "The Exchange server reply is too large.");
        }
        if (size > kMaxEwsBody - body->size()) return fail(error, "The Exchange server reply is too large.");
        String chunk(allocator);
        if (!ch.read_exact(size, &chunk, error)) return false;
        if (!body->append(chunk.view())) return fail(error, "Out of memory.");
        String ending(allocator);
        if (!ch.read_line(&ending, error)) return false;
        if (!ending.empty()) return fail(error, "The Exchange server sent an invalid HTTP reply.");
      }
    }
    if (has_length) {
      if (length > kMaxEwsBody) return fail(error, "The Exchange server reply is too large.");
      if (length == 0) return true;
      String content(allocator);
      if (!ch.read_exact(length, &content, error)) return false;
      if (!body->assign(content.view())) return fail(error, "Out of memory.");
      return true;
    }
    // No length: the body ends when the server closes the connection.
    uint64_t total = 0;
    uint8_t buffer[2048];
    ch.progress_ms = ch.stack->now_ms();
    for (;;) {
      if (ch.stop_requested()) return fail(error, "The mail operation was cancelled.");
      const uint32_t n = ch.socket->receive(ByteView(buffer, sizeof buffer));
      if (n > 0) {
        total += n;
        if (total > kMaxEwsBody) return fail(error, "The Exchange server reply is too large.");
        for (uint32_t i = 0; i < n; ++i)
          if (!body->push_back(static_cast<char>(buffer[i]))) return fail(error, "Out of memory.");
        ch.progress_ms = ch.stack->now_ms();
        continue;
      }
      if (ch.socket->failed()) return fail(error, "The connection was closed.");
      if (ch.socket->peer_closed() && ch.socket->available() == 0) return true;
      if (ch.stack->now_ms() - ch.progress_ms > kStallMs) return fail(error, "The Exchange server did not answer in time.");
      ch.stack->poll();
      kernel::sleep_us(100);
    }
  }
  return fail(error, "The Exchange server sent too many interim HTTP replies.");
}

const media::XmlNode* find_descendant(const media::XmlNode* node, StringView name) {
  if (!node) return nullptr;
  for (const auto& child : node->children.view()) {
    if (child->name.view().equals(name)) return child.get();
    if (const media::XmlNode* found = find_descendant(child.get(), name)) return found;
  }
  return nullptr;
}

void collect_descendants(const media::XmlNode* node, StringView name, List<const media::XmlNode*>* out, uint64_t limit = 10000) {
  if (!node) return;
  for (const auto& child : node->children.view()) {
    if (out->count() >= limit) return;
    if (child->name.view().equals(name)) out->push_back(child.get());
    collect_descendants(child.get(), name, out, limit);
  }
}

StringView xml_text(const media::XmlNode* node) { return node ? trim(node->text.view()) : StringView(); }

bool ews_fault_text(const media::XmlNode* root, String* out) {
  const media::XmlNode* fault = find_descendant(root, "Fault");
  if (!fault) return false;
  StringView text = xml_text(find_descendant(fault, "faultstring"));
  if (text.empty()) text = xml_text(find_descendant(fault, "Text"));
  if (text.empty()) text = xml_text(find_descendant(fault, "Message"));
  if (!out->assign(text.empty() ? StringView("The Exchange server refused the request.") : text)) return false;
  return true;
}

StringView ews_response_detail(const media::XmlNode* response) {
  const media::XmlNode* text = find_descendant(response, "MessageText");
  if (text && !xml_text(text).empty()) return xml_text(text);
  const media::XmlNode* code = find_descendant(response, "ResponseCode");
  if (code && !xml_text(code).empty()) return xml_text(code);
  return StringView("the Exchange server refused the request.");
}

bool ews_soap(IServerNetwork& network, allocators::IAllocator& allocator, const MailEnvironment& environment, const MailAccount& account,
              StringView host, StringView path, StringView request_body, UniquePointer<media::XmlNode>* root, String* error,
              MailCancelCheck cancelled, void* cancel_context) {
  if (account.imap_security == MailSecurity::StartTls) return fail(error, "Exchange uses Plain or TLS, not STARTTLS.");
  if (!account.oauth_token.empty() && !valid_host_text(account.oauth_token.view())) return fail(error, "The OAuth2 token is not valid.");
  Channel ch;
  if (!open_channel(network, allocator, environment, host, account.imap_port, account.imap_security, &ch, error, cancelled, cancel_context)) return false;
  const auto stop = [&](bool result) {
    ch.abort();
    return result;
  };
  String head(allocator);
  if (!head.assign("POST ") || !head.append(path) || !head.append(" HTTP/1.1\r\nHost: ") || !head.append(host)) return stop(fail(error, "Out of memory."));
  const bool default_port = (account.imap_security == MailSecurity::ImplicitTls && account.imap_port == 443) ||
                            (account.imap_security == MailSecurity::Plain && account.imap_port == 80);
  if (!default_port) {
    if (!head.push_back(':') || !head.append_uint(account.imap_port)) return stop(fail(error, "Out of memory."));
  }
  if (!account.oauth_token.empty()) {
    // OAuth2 for Exchange Online: an OAuth2 access token as an HTTP Bearer token (XOAUTH2).
    if (!head.append("\r\nAuthorization: Bearer ") || !head.append(account.oauth_token.view())) return stop(fail(error, "Out of memory."));
  } else if (!account.user.empty() || !account.password.empty()) {
    String token(allocator);
    if (!token.append(account.user.view()) || !token.push_back(':') || !token.append(account.password.view())) return stop(fail(error, "Out of memory."));
    String credentials(allocator);
    append_base64(ConstByteView(reinterpret_cast<const uint8_t*>(token.data()), token.size()), &credentials);
    if (!head.append("\r\nAuthorization: Basic ") || !head.append(credentials.view())) return stop(fail(error, "Out of memory."));
  }
  if (!head.append("\r\nContent-Type: text/xml; charset=utf-8\r\nContent-Length: ") || !head.append_uint(request_body.size()) ||
      !head.append("\r\nConnection: close\r\n\r\n") || !head.append(request_body))
    return stop(fail(error, "Out of memory."));
  if (!ch.write_all(ConstByteView(reinterpret_cast<const uint8_t*>(head.data()), head.size()), error)) return stop(false);
  uint32_t status = 0;
  String response(allocator);
  if (!http_read_response(ch, allocator, &status, &response, error)) return stop(false);
  ch.close();
  if (status == 401) return fail(error, "The Exchange server refused the login (HTTP 401).");
  if (status != 200 && status != 500) {
    String line(allocator);
    line.assign("The Exchange server answered with HTTP status ");
    line.append_uint(status);
    line.push_back('.');
    return fail(error, line.view());
  }
  UniquePointer<media::XmlNode> parsed = media::parse_xml(allocator, response.view());
  if (!parsed) return fail(error, "The Exchange server sent an invalid reply.");
  String fault(allocator);
  if (ews_fault_text(parsed.get(), &fault)) return fail(error, fault.view());
  if (status != 200) {
    String line(allocator);
    line.assign("The Exchange server answered with HTTP status ");
    line.append_uint(status);
    line.push_back('.');
    return fail(error, line.view());
  }
  *root = util::move(parsed);
  return true;
}

struct EwsItemId {
  explicit EwsItemId(allocators::IAllocator& a) : id(a) {}
  String id;
};

bool ews_find_ids(IServerNetwork& network, allocators::IAllocator& allocator, const MailEnvironment& environment, const MailAccount& account,
                  StringView host, StringView path, List<EwsItemId>* ids, String* error, MailCancelCheck cancelled, void* cancel_context) {
  uint64_t offset = 0;
  for (uint32_t page = 0; page < 100; ++page) {
    String request(allocator);
    request.assign(
        "<?xml version=\"1.0\" encoding=\"utf-8\"?>"
        "<soap:Envelope xmlns:soap=\"http://schemas.xmlsoap.org/soap/envelope/\" "
        "xmlns:m=\"http://schemas.microsoft.com/exchange/services/2006/messages\" "
        "xmlns:t=\"http://schemas.microsoft.com/exchange/services/2006/types\">"
        "<soap:Header><t:RequestServerVersion Version=\"Exchange2013\"/></soap:Header><soap:Body>"
        "<m:FindItem Traversal=\"Shallow\"><m:ItemShape><t:BaseShape>IdOnly</t:BaseShape></m:ItemShape>"
        "<m:IndexedPageItemView MaxEntriesReturned=\"");
    request.append_uint(kEwsPage);
    request.append("\" Offset=\"");
    if (offset > 0xFFFFFFFFull) return fail(error, "The Exchange mailbox has too many messages.");
    request.append_uint(offset);
    request.append(
        "\" BasePoint=\"Beginning\"/><m:SortOrder><t:FieldOrder Order=\"Descending\"><t:FieldURI FieldURI=\"item:DateTimeReceived\"/>"
        "</t:FieldOrder></m:SortOrder><m:ParentFolderIds><t:DistinguishedFolderId Id=\"inbox\"/></m:ParentFolderIds>"
        "</m:FindItem></soap:Body></soap:Envelope>");
    UniquePointer<media::XmlNode> root;
    if (!ews_soap(network, allocator, environment, account, host, path, request.view(), &root, error, cancelled, cancel_context)) return false;
    List<const media::XmlNode*> messages(allocator);
    collect_descendants(root.get(), "FindItemResponseMessage", &messages);
    if (messages.count() == 0) return fail(error, "The Exchange server sent an invalid reply.");
    for (const media::XmlNode* message : messages) {
      if (!message->attribute("ResponseClass").equals_ignore_case("Success"))
        return fail(error, "The Exchange server refused the request: ", ews_response_detail(message));
    }
    const media::XmlNode* root_folder = find_descendant(messages[0], "RootFolder");
    const media::XmlNode* items = root_folder ? root_folder->child("Items") : nullptr;
    uint64_t found = 0;
    if (items) {
      for (const auto& item : items->children.view()) {
        const media::XmlNode* id_node = find_descendant(item.get(), "ItemId");
        if (!id_node && item->name.view().equals("ItemId")) id_node = item.get();
        if (!id_node) continue;
        const StringView id_text = id_node->attribute("Id");
        if (id_text.empty()) continue;
        EwsItemId id(allocator);
        if (!id.id.assign(id_text)) return fail(error, "Out of memory.");
        if (!ids->push_back(util::move(id))) return fail(error, "Out of memory.");
        ++found;
        if (ids->count() > 20000) return fail(error, "The Exchange mailbox has too many messages.");
      }
    }
    bool last = true;
    if (root_folder) {
      const StringView range = root_folder->attribute("IncludesLastItemInRange");
      if (range.equals_ignore_case("false")) last = false;
    }
    if (last || found == 0) return true;
    offset += found;
  }
  return fail(error, "The Exchange mailbox has too many messages.");
}

void append_mailboxes(const media::XmlNode* container, String* out) {
  if (!container) return;
  for (const auto& mailbox_child : container->children.view()) {
    if (!mailbox_child->name.view().equals("Mailbox")) continue;
    StringView address = xml_text(find_descendant(mailbox_child.get(), "EmailAddress"));
    const StringView name = xml_text(find_descendant(mailbox_child.get(), "Name"));
    if (address.empty()) continue;
    if (!out->empty()) out->append(", ");
    if (!name.empty()) {
      out->append(name);
      out->append(" <");
      out->append(address);
      out->push_back('>');
    } else {
      out->append(address);
    }
  }
}

bool ews_read_one(const media::XmlNode* item, StringView fallback_id, allocators::IAllocator& allocator, IncomingMail* mail) {
  const media::XmlNode* id_node = find_descendant(item, "ItemId");
  if (!id_node && item->name.view().equals("ItemId")) id_node = item;
  const StringView id_text = id_node ? id_node->attribute("Id") : StringView();
  if (!mail->remote_id.assign(id_text.empty() ? fallback_id : id_text)) return false;
  if (const media::XmlNode* subject = find_descendant(item, "Subject"); subject && !mail->subject.assign(xml_text(subject))) return false;
  if (const media::XmlNode* body = find_descendant(item, "Body"); body && !mail->body.assign(body->text.view())) return false;
  if (const media::XmlNode* from = find_descendant(item, "From")) {
    const media::XmlNode* mailbox = find_descendant(from, "Mailbox");
    const StringView address = xml_text(find_descendant(mailbox, "EmailAddress"));
    const StringView name = xml_text(find_descendant(mailbox, "Name"));
    if (!address.empty()) {
      if (!name.empty()) {
        if (!mail->from.append(name) || !mail->from.append(" <") || !mail->from.append(address) || !mail->from.push_back('>')) return false;
      } else if (!mail->from.assign(address)) return false;
    }
  }
  append_mailboxes(find_descendant(item, "ToRecipients"), &mail->to);
  append_mailboxes(find_descendant(item, "CcRecipients"), &mail->cc);
  const StringView read = xml_text(find_descendant(item, "IsRead"));
  mail->read = read.equals_ignore_case("true") || read.equals("1");
  const media::XmlNode* message_id = find_descendant(item, "InternetMessageId");
  if (message_id && !mail->message_id.assign(xml_text(message_id))) return false;
  return true;
}

bool exchange_receive(const MailAccount& account, List<IncomingMail>* out, IServerNetwork& network, allocators::IAllocator& allocator,
                      const MailEnvironment& environment, String* error, MailCancelCheck cancelled, void* cancel_context) {
  out->clear();
  if (!account.has_exchange()) return fail(error, "The Exchange server is not set.");
  if (account.imap_security == MailSecurity::StartTls) return fail(error, "Exchange uses Plain or TLS, not STARTTLS.");
  String host(allocator), path(allocator);
  if (!exchange_endpoint(account.imap_host.view(), &host, &path, error)) return false;
  List<EwsItemId> ids(allocator);
  if (!ews_find_ids(network, allocator, environment, account, host.view(), path.view(), &ids, error, cancelled, cancel_context)) return false;
  for (uint64_t start = 0; start < ids.count(); start += kEwsBatch) {
    if (cancelled && cancelled(cancel_context)) return fail(error, "The mail operation was cancelled.");
    const uint64_t end = start + kEwsBatch < ids.count() ? start + kEwsBatch : ids.count();
    String request(allocator);
    request.assign(
        "<?xml version=\"1.0\" encoding=\"utf-8\"?>"
        "<soap:Envelope xmlns:soap=\"http://schemas.xmlsoap.org/soap/envelope/\" "
        "xmlns:m=\"http://schemas.microsoft.com/exchange/services/2006/messages\" "
        "xmlns:t=\"http://schemas.microsoft.com/exchange/services/2006/types\">"
        "<soap:Header><t:RequestServerVersion Version=\"Exchange2013\"/></soap:Header><soap:Body>"
        "<m:GetItem><m:ItemShape><t:BaseShape>IdOnly</t:BaseShape><t:AdditionalProperties>"
        "<t:FieldURI FieldURI=\"item:Subject\"/><t:FieldURI FieldURI=\"item:Body\"/><t:FieldURI FieldURI=\"item:DateTimeReceived\"/>"
        "<t:FieldURI FieldURI=\"message:From\"/><t:FieldURI FieldURI=\"message:ToRecipients\"/>"
        "<t:FieldURI FieldURI=\"message:CcRecipients\"/><t:FieldURI FieldURI=\"message:IsRead\"/>"
        "<t:FieldURI FieldURI=\"message:InternetMessageId\"/></t:AdditionalProperties></m:ItemShape><m:ItemIds>");
    for (uint64_t i = start; i < end; ++i) {
      if (!request.append("<t:ItemId Id=\"") || !append_xml_escaped(ids[i].id.view(), &request) || !request.append("\"/>"))
        return fail(error, "Out of memory.");
    }
    request.append("</m:ItemIds></m:GetItem></soap:Body></soap:Envelope>");
    UniquePointer<media::XmlNode> root;
    if (!ews_soap(network, allocator, environment, account, host.view(), path.view(), request.view(), &root, error, cancelled, cancel_context)) return false;
    List<const media::XmlNode*> messages(allocator);
    collect_descendants(root.get(), "GetItemResponseMessage", &messages);
    if (messages.count() == 0) return fail(error, "The Exchange server sent an invalid reply.");
    for (uint64_t i = 0; i < messages.count(); ++i) {
      const media::XmlNode* message = messages[i];
      if (!message->attribute("ResponseClass").equals_ignore_case("Success"))
        return fail(error, "The Exchange server refused the request: ", ews_response_detail(message));
      const media::XmlNode* items = message->child("Items");
      if (!items && (items = find_descendant(message, "Items")) == nullptr) continue;
      for (const auto& item : items->children.view()) {
        IncomingMail mail(allocator);
        const uint64_t position = start + i;
        const StringView fallback = position < ids.count() ? ids[position].id.view() : StringView();
        if (!ews_read_one(item.get(), fallback, allocator, &mail))
          return fail(error, "The Exchange server sent an invalid reply.");
        if (!out->push_back(util::move(mail))) return fail(error, "Out of memory.");
      }
    }
  }
  return true;
}

bool exchange_send(const MailAccount& account, const OutgoingMail& message, IServerNetwork& network, allocators::IAllocator& allocator,
                   const MailEnvironment& environment, String* error, MailCancelCheck cancelled, void* cancel_context) {
  if (!account.has_exchange()) return fail(error, "The Exchange server is not set.");
  if (account.imap_security == MailSecurity::StartTls) return fail(error, "Exchange uses Plain or TLS, not STARTTLS.");
  const StringView from_text = message.from.empty() ? account.address.view() : message.from.view();
  if (has_control(from_text) || has_control(message.to.view()) || has_control(message.cc.view()) || has_control(message.subject.view()))
    return fail(error, "A header has a line break in it.");
  const StringView from = without_angle(from_text);
  if (from.empty()) return fail(error, "The sender address is empty.");
  if (!valid_xml_text(from) || !valid_xml_text(message.to.view()) || !valid_xml_text(message.cc.view()) || !valid_xml_text(message.subject.view()) ||
      !valid_xml_text(message.body.view()))
    return fail(error, "The message has a character that Exchange cannot take.");
  List<String> recipients(allocator), copies(allocator);
  collect_addresses(message.to.view(), &recipients, allocator);
  collect_addresses(message.cc.view(), &copies, allocator);
  if (recipients.count() == 0) return fail(error, "No recipient address.");
  String host(allocator), path(allocator);
  if (!exchange_endpoint(account.imap_host.view(), &host, &path, error)) return false;
  String request(allocator);
  request.assign(
      "<?xml version=\"1.0\" encoding=\"utf-8\"?>"
      "<soap:Envelope xmlns:soap=\"http://schemas.xmlsoap.org/soap/envelope/\" "
      "xmlns:m=\"http://schemas.microsoft.com/exchange/services/2006/messages\" "
      "xmlns:t=\"http://schemas.microsoft.com/exchange/services/2006/types\">"
      "<soap:Header><t:RequestServerVersion Version=\"Exchange2013\"/></soap:Header><soap:Body>"
      "<m:CreateItem MessageDisposition=\"SendOnly\"><m:Items><t:Message><t:Subject>");
  if (!append_xml_escaped(message.subject.view(), &request)) return fail(error, "Out of memory.");
  request.append("</t:Subject><t:Body BodyType=\"Text\">");
  if (!append_xml_escaped(message.body.view(), &request)) return fail(error, "Out of memory.");
  request.append("</t:Body><t:From><t:Mailbox><t:EmailAddress>");
  if (!append_xml_escaped(from, &request)) return fail(error, "Out of memory.");
  request.append("</t:EmailAddress></t:Mailbox></t:From><t:ToRecipients>");
  for (const String& recipient : recipients) {
    request.append("<t:Mailbox><t:EmailAddress>");
    if (!append_xml_escaped(recipient.view(), &request)) return fail(error, "Out of memory.");
    request.append("</t:EmailAddress></t:Mailbox>");
  }
  request.append("</t:ToRecipients>");
  if (copies.count() != 0) {
    request.append("<t:CcRecipients>");
    for (const String& copy : copies) {
      request.append("<t:Mailbox><t:EmailAddress>");
      if (!append_xml_escaped(copy.view(), &request)) return fail(error, "Out of memory.");
      request.append("</t:EmailAddress></t:Mailbox>");
    }
    request.append("</t:CcRecipients>");
  }
  request.append("</t:Message></m:Items></m:CreateItem></soap:Body></soap:Envelope>");
  UniquePointer<media::XmlNode> root;
  if (!ews_soap(network, allocator, environment, account, host.view(), path.view(), request.view(), &root, error, cancelled, cancel_context)) return false;
  List<const media::XmlNode*> messages(allocator);
  collect_descendants(root.get(), "CreateItemResponseMessage", &messages);
  if (messages.count() == 0) return fail(error, "The Exchange server sent an invalid reply.");
  for (const media::XmlNode* message : messages) {
    if (!message->attribute("ResponseClass").equals_ignore_case("Success"))
      return fail(error, "The Exchange server refused the message: ", ews_response_detail(message));
  }
  return true;
}

}  // namespace

const char* mail_protocol_name(MailProtocol protocol) {
  switch (protocol) {
    case MailProtocol::Imap: return "IMAP";
    case MailProtocol::Pop3: return "POP3";
    case MailProtocol::Exchange: return "Exchange";
  }
  return "IMAP";
}

const char* mail_security_name(MailSecurity security) {
  switch (security) {
    case MailSecurity::Plain: return "Plain";
    case MailSecurity::StartTls: return "STARTTLS";
    case MailSecurity::ImplicitTls: return "TLS";
  }
  return "Plain";
}

MailTransport::MailTransport(IServerNetwork& network, allocators::IAllocator& allocator, const MailEnvironment& environment)
    : network_(network), allocator_(allocator), environment_(environment) {}

bool MailTransport::send(const MailAccount& account, const OutgoingMail& message, String* error) {
  return send(account, message, error, nullptr, nullptr);
}

bool MailTransport::send(const MailAccount& account, const OutgoingMail& message, String* error, MailCancelCheck cancelled, void* cancel_context) {
  if (error) error->clear();
  if (account.incoming_protocol == MailProtocol::Exchange)
    return exchange_send(account, message, network_, allocator_, environment_, error, cancelled, cancel_context);
  return smtp_send(account, message, network_, allocator_, environment_, error, cancelled, cancel_context);
}

bool MailTransport::receive(const MailAccount& account, List<IncomingMail>* out, String* error) {
  return receive(account, out, error, nullptr, nullptr);
}

bool MailTransport::receive(const MailAccount& account, List<IncomingMail>* out, String* error, MailCancelCheck cancelled, void* cancel_context) {
  if (error) error->clear();
  if (!out) return fail(error, "No place for the messages.");
  if (account.incoming_protocol == MailProtocol::Pop3)
    return pop3_receive(account, out, network_, allocator_, environment_, error, cancelled, cancel_context);
  if (account.incoming_protocol == MailProtocol::Exchange)
    return exchange_receive(account, out, network_, allocator_, environment_, error, cancelled, cancel_context);
  return imap_receive(account, out, network_, allocator_, environment_, error, cancelled, cancel_context);
}

}  // namespace mail
}  // namespace network
