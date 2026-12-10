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

#include "Network/Vpn/OpenVpn/OpenVpnImport.hpp"
#include "Crypto/Pkcs12.hpp"
#include "Crypto/X509.hpp"
#include "Network/Dns/IDnsResolver.hpp"
#include "Network/Vpn/EthernetAdapter.hpp"
#include "Network/Vpn/OpenVpn/OpenVpnCompression.hpp"
#include "Network/Vpn/OpenVpn/OpenVpnCrypto.hpp"
#include "Network/Vpn/OpenVpn/OpenVpnProtocol.hpp"
#include "Network/Vpn/OpenVpn/OpenVpnPush.hpp"
#include "Network/Vpn/OpenVpn/OpenVpnSettings.hpp"
#include "Network/Vpn/OpenVpn/OpenVpnStaticKey.hpp"
#include "Network/Vpn/OpenVpn/OpenVpnTlsOptions.hpp"

namespace network::vpn::openvpn {

namespace {

constexpr uint64_t kUnset = ~0ull;
constexpr uint32_t kMaxConnections = 64;
constexpr uint64_t kMaxSecretBytes = 16 * 1024;   // (what the vault keeps of one secret)

void wipe(String& s) {
  for (uint64_t i = 0; i < s.size(); ++i) s.set(i, 0);
  s.clear();
}

// What one connection has of its own: OpenVPN's connection_entry (the configuration's, or a <connection> block's, which starts as a copy
// of the configuration's options given before it). Its control channel protection is its own only if the block gives one: otherwise the
// configuration's (wherever in the file that is) applies, as OpenVPN does.
struct Connection {
  explicit Connection(allocators::IAllocator& a) : host(a), proxy(a), fragment(a), mssfix(a), wrap_key(a), proxy_user(a), proxy_password(a) {}
  String host;
  uint64_t port = 0;           // 0: not given
  const char* proto = nullptr;
  const char* proxy_kind = nullptr;   // "http", "socks" or null
  String proxy;                       // "host port"
  uint64_t poll_timeout = kUnset, exit_notify = kUnset, mtu = kUnset, retry = kUnset, retry_max = kUnset;
  String fragment;   // "max [mtu]", empty: off
  String mssfix;     // "max [mtu|fixed]", empty: OpenVPN's default
  bool has_remote = false;
  // a block's own tls-auth / tls-crypt
  const char* wrap = nullptr;
  String wrap_key;
  const char* key_direction = nullptr;
  // its proxy's sign-in, as its http-proxy / socks-proxy line gives it: the HTTP auth method ("none", "basic", "ntlm", "ntlm2"; null: none
  // given) and auth-retry ("auto", "auto-nct" or null), and the user name and password its auth file holds
  const char* proxy_method = nullptr;
  const char* proxy_retry = nullptr;
  String proxy_user, proxy_password;
  uint64_t link_mtu = kUnset, mtu_extra = kUnset;

  // The HTTP proxy's openvpn_http_proxy_auth: what OpenVPN's http_proxy_new makes of the method and auth-retry ("" for auto).
  const char* proxy_auth_setting() const {
    if (proxy_method && StringView(proxy_method) != "none") return proxy_method;
    if (proxy_retry) return StringView(proxy_retry) == "auto" ? "" : proxy_retry;
    return "none";
  }

  [[nodiscard]] bool copy_options(const Connection& o) {
    port = o.port;
    proto = o.proto;
    proxy_kind = o.proxy_kind;
    poll_timeout = o.poll_timeout;
    exit_notify = o.exit_notify;
    mtu = o.mtu;
    retry = o.retry;
    retry_max = o.retry_max;
    proxy_method = o.proxy_method;
    proxy_retry = o.proxy_retry;
    link_mtu = o.link_mtu;
    mtu_extra = o.mtu_extra;
    return proxy.assign(o.proxy.view()) && fragment.assign(o.fragment.view()) && mssfix.assign(o.mssfix.view()) && proxy_user.assign(o.proxy_user.view()) &&
           proxy_password.assign(o.proxy_password.view());
  }
  ~Connection() {
    wipe(wrap_key);
    wipe(proxy_password);
  }
};

struct Importer {
  explicit Importer(allocators::IAllocator& a)
      : allocator(a), global(a), blocks(a), remotes(a), routes(a), excluded(a), dns(a), domains(a), pull_filter(a), ca(a), cert(a), key(a), pkcs12(a),
        key_password(a), user(a), password(a), up_user(a), up_password(a), data_ciphers(a), verify_name(a), verify_type(a),
        static_challenge(a), cipher(a), auth(a), fingerprints(a), verify_hash(a), crl(a), remote_cert_ku(a), remote_cert_eku(a), tls_cipher(a),
        tls_ciphersuites(a), setenv(a), ignore_unknown(a), notes_text(a), dir(a), static_key(a), lladdr(a), ifconfig(a), ifconfig6(a), topology(a),
        route_gateway(a), replay_window(a), crl_revoked(a), tls_groups(a) {}
  ~Importer() {
    String* secret_texts[] = {&key, &pkcs12, &key_password, &password, &up_password, &static_key};
    for (String* s : secret_texts) wipe(*s);
  }
  allocators::IAllocator& allocator;
  const IVpnImportFiles* files = nullptr;
  Connection global;                       // the configuration's own connection options
  List<UniquePointer<Connection>> blocks;  // the <connection> blocks
  String remotes;                          // remote lines outside the blocks: "host port|- proto|-"
  String routes, excluded, dns, domains, pull_filter;
  String ca, cert, key, pkcs12, key_password, user, password;
  String up_user, up_password;   // http-proxy-user-pass: the HTTP proxies' sign-in, whatever their auth files say (OpenVPN's auth_file_up)
  bool up_given = false;
  String data_ciphers, verify_name, verify_type, static_challenge, cipher, auth;
  String fingerprints, verify_hash, crl, remote_cert_ku, remote_cert_eku, tls_cipher, tls_ciphersuites, setenv, ignore_unknown;
  String notes_text, dir;
  String static_key, lladdr, ifconfig, ifconfig6, topology, route_gateway, replay_window;
  String crl_revoked;   // crl-verify dir: the serial numbers (decimal) the folder has a file for, a line each
  bool crl_dir = false;
  String tls_groups;
  CompressOptions comp;            // compress, comp-lzo, comp-noadapt and allow-compression, applied in order as OpenVPN does
  bool secret = false, tap = false, no_replay = false;
  const char* secret_direction = nullptr;
  const char* wrap = nullptr;              // the configuration's tls-auth / tls-crypt (and its key in global.wrap_key)
  const char* key_direction = nullptr;
  const char* remote_cert_tls = nullptr;
  const char* ns_cert_type = nullptr;
  const char* tls_min = nullptr;
  const char* tls_max = nullptr;
  const char* verify_hash_algorithm = nullptr;
  bool redirect = false, route_nopull = false, auth_user_pass = false, static_echo = false, auth_nocache = false, remote_random = false,
       random_hostname = false, push_peer_info = false;
  uint64_t reneg_sec = kUnset, reneg_bytes = kUnset, reneg_pkts = kUnset, hand_window = kUnset, tran_window = kUnset, ping = kUnset, ping_restart = kUnset,
           retry_rounds = kUnset;
  uint32_t outside_remotes = 0;
  bool outside_noted = false;
};

bool line_of(StringView text, uint64_t* cursor, StringView* line) {
  if (*cursor >= text.size()) return false;
  uint64_t end = *cursor;
  while (end < text.size() && text[end] != '\n') ++end;
  *line = text.substr(*cursor, end - *cursor);
  if (!line->empty() && (*line)[line->size() - 1] == '\r') *line = line->substr(0, line->size() - 1);
  *cursor = end + 1;
  return true;
}

bool fail(String* why, StringView reason) {
  if (why) (void)why->assign(reason);
  return false;
}

bool add_line(String* list, StringView line) { return (list->empty() || list->push_back('\n')) && list->append(line); }

bool number(StringView text, uint64_t* out) { return !text.empty() && text.size() <= 10 && text.parse_uint(out); }

bool proto_of(StringView word, const char** out) {
  if (word == "udp" || word == "udp4" || word == "udp6") *out = "udp";
  else if (word == "tcp" || word == "tcp4" || word == "tcp6" || word == "tcp-client" || word == "tcp4-client" || word == "tcp6-client") *out = "tcp";
  else return false;
  return true;
}

// A note for the user, one line each: what was left out and why.
bool note(Importer& in, StringView a, StringView b = StringView(), StringView c = StringView()) {
  String line(in.allocator);
  return line.append(a) && line.append(b) && line.append(c) && add_line(&in.notes_text, line.view());
}

// `name` (a file a directive names) as an absolute path: relative to the configuration's folder, "." and ".." taken out. False if it is
// relative and the folder is not known.
bool resolve_path(StringView dir, StringView name, String* out) {
  String joined(out->allocator());
  if (name.starts_with('/')) {
    if (!joined.append(name)) [[unlikely]] return false;
  } else {
    if (dir.empty() || !dir.starts_with('/')) return false;
    if (!joined.append(dir) || !joined.push_back('/') || !joined.append(name)) [[unlikely]] return false;
  }
  out->clear();
  // the segments, with "." dropped and ".." taking the one before it away
  StringView rest = joined.view(), segment;
  List<StringView> parts(out->allocator());
  while (rest.next_token('/', &segment)) {
    if (segment.empty() || segment == ".") continue;
    if (segment == "..") {
      if (parts.count()) (void)parts.remove_at(parts.count() - 1);
      continue;
    }
    if (!parts.push_back(segment)) [[unlikely]] return false;
  }
  for (const StringView& p : parts)
    if (!out->push_back('/') || !out->append(p)) [[unlikely]] return false;
  return !out->empty() || out->push_back('/');
}

// Reads the file `name` that `directive` names into *bytes. False with the reason (naming the file) when it cannot be read.
bool read_named_file(Importer& in, StringView directive, StringView name, ByteBuffer* bytes, String* why) {
  String path(in.allocator), reason(in.allocator);
  const auto refuse = [&](StringView what) {
    (void)(reason.append("the file \"") && reason.append(name) && reason.append("\" that ") && reason.append(directive) && reason.append(" names ") &&
           reason.append(what));
    return fail(why, reason.view());
  };
  if (!in.files) return refuse("cannot be read here: paste its contents into the configuration inline instead");
  if (!resolve_path(in.dir.view(), name, &path)) return refuse("cannot be found: the configuration's folder is not known");
  switch (in.files->read(path.view(), bytes)) {
    case IVpnImportFiles::Status::Ok: return true;
    case IVpnImportFiles::Status::NotFound: return refuse("is not there (it must be next to the configuration, or where the path says)");
    case IVpnImportFiles::Status::TooLarge: return refuse("is too large");
    case IVpnImportFiles::Status::Unreadable: break;
  }
  return refuse("could not be read");
}

bool read_named_text(Importer& in, StringView directive, StringView name, String* text, String* why) {
  ByteBuffer bytes(in.allocator);
  if (!read_named_file(in, directive, name, &bytes, why)) return false;
  const bool ok = text->append(StringView(bytes.view()));
  bytes.writable_view().fill(0);
  return ok || fail(why, "out of memory");
}

// "user\npassword\n": the first two lines of an auth file.
bool user_and_password(StringView body, String* user, String* password) {
  uint64_t c = 0;
  StringView u, p;
  (void)line_of(body, &c, &u);
  (void)line_of(body, &c, &p);
  return user->assign(u.trimmed()) && password->assign(p);
}

bool parse_lines(Importer& in, StringView text, Connection* ce, bool in_block, String* why);

// An inline file, <tag> ... </tag>, whose body is `body`.
bool take_inline(Importer& in, Connection* ce, bool in_block, StringView tag, StringView body, String* why) {
  bool ok = true;
  if (in_block && !(tag == "tls-auth" || tag == "tls-crypt" || tag == "connection")) {
    String reason(in.allocator);
    (void)(reason.append("<") && reason.append(tag) && reason.append("> cannot be used inside a <connection> block"));
    return fail(why, reason.view());
  }
  if (tag == "ca") ok = in.ca.append(body);
  else if (tag == "cert" || tag == "extra-certs") ok = in.cert.append(body);
  else if (tag == "key") ok = in.key.assign(body);
  else if (tag == "tls-auth" || tag == "tls-crypt" || tag == "tls-crypt-v2") {
    const char* mode = tag == "tls-auth" ? "tls-auth" : tag == "tls-crypt" ? "tls-crypt" : "tls-crypt-v2";
    ok = ce->wrap_key.assign(body);
    if (in_block) ce->wrap = mode;
    else in.wrap = mode;
  } else if (tag == "auth-user-pass") {
    in.auth_user_pass = true;
    ok = user_and_password(body, &in.user, &in.password);
  } else if (tag == "http-proxy-user-pass") {
    ok = user_and_password(body, &in.up_user, &in.up_password);
    in.up_given = true;
  } else if (tag == "pkcs12") {
    ok = in.pkcs12.assign(body);   // (base64, as OpenVPN takes it inline)
  } else if (tag == "crl-verify") {
    ok = in.crl.assign(body);   // (the last crl-verify is the one OpenVPN uses)
    in.crl_dir = false;
    in.crl_revoked.clear();
  } else if (tag == "peer-fingerprint") {
    uint64_t c = 0;
    StringView l;
    while (ok && line_of(body, &c, &l)) {
      l = l.trimmed();
      if (l.empty() || l[0] == '#' || l[0] == ';') continue;
      ok = add_line(&in.fingerprints, l);
    }
  } else if (tag == "secret") {
    ok = in.static_key.assign(body);   // static key mode: the shared key
    in.secret = true;
  } else if (tag == "connection") {
    if (in_block) [[unlikely]] return fail(why, "a <connection> block cannot hold another one");
    if (in.blocks.count() >= kMaxConnections) [[unlikely]] return fail(why, "the configuration has too many <connection> blocks");
    UniquePointer<Connection> block = UniquePointer<Connection>::make(in.allocator, in.allocator);
    if (!block || !block->copy_options(in.global)) [[unlikely]] return fail(why, "out of memory");
    if (!parse_lines(in, body, block.get(), true, why)) return false;
    if (!block->has_remote) [[unlikely]] return fail(why, "a <connection> block names no server (remote)");
    ok = in.blocks.push_back(static_cast<UniquePointer<Connection>&&>(block));
  } else if (tag == "dh") {
    // (a server's)
  } else {
    ok = note(in, "<", tag, "> was left out: it is not an inline file a client uses");
  }
  return ok || fail(why, "out of memory");
}

// A credentials file or "[inline]"/"stdin" (asked for) or nothing; reads user and password from a file.
bool auth_file(Importer& in, StringView directive, StringView name, String* user, String* password, String* why) {
  if (name.empty() || name == "stdin" || name == "[inline]") return true;
  String text(in.allocator);
  if (!read_named_text(in, directive, name, &text, why)) return false;
  const bool ok = user_and_password(text.view(), user, password);
  wipe(text);
  return ok || fail(why, "out of memory");
}

// A canonical decimal serial number, as OpenSSL's BN_bn2dec writes one ("0", "1234", "-5"): the only names crl-verify dir can match.
bool decimal_serial_name(StringView name) {
  const bool negative = name.starts_with('-');
  if (negative) name = name.substr(1);
  if (name.empty() || name.size() > 320 || (name[0] == '0' && (name.size() > 1 || negative))) return false;   // (no "-0", no leading zeros)
  bool digits = true;
  for (char ch : name) digits &= uint32_t(ch - '0') < 10;
  return digits;
}

// crl-verify folder dir: the server's certificate (and each one above it) is refused when the folder has a file named by its serial number
// in decimal (OpenVPN's verify_check_crl_dir). The names are read now and kept in the profile.
bool crl_folder(Importer& in, StringView name, String* why) {
  String path(in.allocator), reason(in.allocator);
  const auto refuse = [&](StringView what) {
    (void)(reason.append("the folder \"") && reason.append(name) && reason.append("\" that crl-verify names ") && reason.append(what));
    return fail(why, reason.view());
  };
  if (!in.files) return refuse("cannot be read here");
  if (!resolve_path(in.dir.view(), name, &path)) return refuse("cannot be found: the configuration's folder is not known");
  List<String> names(in.allocator);
  switch (in.files->list(path.view(), &names)) {
    case IVpnImportFiles::Status::Ok: break;
    case IVpnImportFiles::Status::NotFound: return refuse("is not there (it must be next to the configuration, or where the path says)");
    case IVpnImportFiles::Status::TooLarge: return refuse("holds too many files");
    case IVpnImportFiles::Status::Unreadable: return refuse("could not be read");
  }
  in.crl_revoked.clear();
  for (const String& entry : names) {
    if (!decimal_serial_name(entry.view())) continue;   // (a file that no serial number can name)
    if (in.crl_revoked.size() + entry.size() + 1 > VpnSettings::kMaxValueBytes) [[unlikely]]
      return refuse("names more revoked certificates than a profile can keep (64 KiB of serial numbers)");
    if (!add_line(&in.crl_revoked, entry.view())) [[unlikely]] return fail(why, "out of memory");
  }
  in.crl_dir = true;
  in.crl.clear();
  if (!note(in, "crl-verify dir: the revoked serial numbers were read from the folder now; use Import Again... when it changes")) [[unlikely]]
    return fail(why, "out of memory");
  return true;
}

// One directive (the words of its line), in the configuration (ce = &in.global) or in a <connection> block.
bool take_option(Importer& in, Connection* ce, bool in_block, StringView* w, int n, String* why) {
  StringView name = w[0];
  if (name.starts_with("--")) name = name.substr(2);
  uint64_t v = 0;
  bool ok = true;
  // what a <connection> block may hold (OpenVPN's OPT_P_CONNECTION options)
  static constexpr const char* kBlockOptions[] = {"bind", "connect-retry", "connect-retry-max", "connect-timeout", "server-poll-timeout", "explicit-exit-notify",
                                                  "float", "fragment", "http-proxy", "http-proxy-option", "key-direction", "link-mtu", "local", "lport", "mssfix",
                                                  "mtu-disc", "nobind", "port", "proto", "remote", "rport", "socks-proxy", "tls-auth", "tls-crypt", "tun-mtu",
                                                  "tun-mtu-extra"};
  if (in_block) {
    bool allowed = false;
    for (const char* o : kBlockOptions) allowed |= name == o;
    if (!allowed) {
      String reason(in.allocator);
      (void)(reason.append("\"") && reason.append(name) && reason.append("\" cannot be used inside a <connection> block"));
      return fail(why, reason.view());
    }
  }
  // a file argument: read it, unless it is "[inline]" (the <tag> block gives it)
  const auto file_text = [&](int index, String* out) { return n <= index || w[index] == "[inline]" || read_named_text(in, name, w[index], out, why); };
  if (name == "dev" || name == "dev-type") {
    if (n < 2) [[unlikely]] return fail(why, "dev needs a device");
    if (name == "dev-type" && w[1] != "tun" && w[1] != "tap") [[unlikely]] return fail(why, "dev-type must be tun or tap");
    if (name == "dev-type") in.tap = w[1] == "tap";
    else if (w[1].starts_with("tap")) in.tap = true;   // (dev tapN: an Ethernet bridge; dev tunN, or a name of its own with dev-type)
    else if (w[1].starts_with("tun")) in.tap = false;
  } else if (name == "remote") {
    if (n < 2) [[unlikely]] return fail(why, "remote needs a server");
    const char* p = nullptr;
    if (n >= 4 && !proto_of(w[3], &p)) [[unlikely]] return fail(why, "remote's protocol must be udp or tcp");
    if (n >= 3 && (!number(w[2], &v) || v == 0 || v > 65535)) [[unlikely]] return fail(why, "remote's port is not a port number");
    if (in_block) {
      if (ce->has_remote) [[unlikely]] return fail(why, "a <connection> block names more than one server (remote)");
      ok = ce->host.assign(w[1]);
      if (n >= 3) ce->port = v;
      if (p) ce->proto = p;
      ce->has_remote = true;
    } else {
      String entry(in.allocator);
      ok = entry.append(w[1]) && entry.push_back(' ') && (n >= 3 ? entry.append(w[2]) : entry.push_back('-')) && entry.push_back(' ') &&
           entry.append(p ? StringView(p) : StringView("-")) && add_line(&in.remotes, entry.view());
      ++in.outside_remotes;
    }
  } else if (name == "port" || name == "rport") {
    if (n < 2 || !number(w[1], &v) || v == 0 || v > 65535) [[unlikely]] return fail(why, "port is not a port number");
    ce->port = v;
  } else if (name == "proto") {
    if (n < 2 || !proto_of(w[1], &ce->proto)) [[unlikely]] return fail(why, "proto must be udp or tcp");
  } else if (name == "ca" || name == "cert" || name == "extra-certs") {
    if (n >= 2 && w[1] == "[inline]") return true;
    String text(in.allocator);
    if (!file_text(1, &text)) return false;
    ok = (name == "ca" ? in.ca : in.cert).append(text.view());
  } else if (name == "key") {
    if (n >= 2 && w[1] == "[inline]") return true;
    wipe(in.key);
    if (!file_text(1, &in.key)) return false;
  } else if (name == "tls-auth" || name == "tls-crypt" || name == "tls-crypt-v2") {
    const char* mode = name == "tls-auth" ? "tls-auth" : name == "tls-crypt" ? "tls-crypt" : "tls-crypt-v2";
    if (in_block) ce->wrap = mode;
    else in.wrap = mode;
    if (name == "tls-auth" && n >= 3) {
      const char* d = w[2] == "0" ? "0" : w[2] == "1" ? "1" : nullptr;
      if (in_block) ce->key_direction = d;
      else in.key_direction = d;
    }
    if (n >= 2 && w[1] != "[inline]") {
      wipe(ce->wrap_key);
      if (!file_text(1, &ce->wrap_key)) return false;
    }
  } else if (name == "pkcs12") {
    if (n < 2) [[unlikely]] return fail(why, "pkcs12 needs a file");
    if (w[1] != "[inline]") {
      ByteBuffer bytes(in.allocator);
      if (!read_named_file(in, name, w[1], &bytes, why)) return false;
      wipe(in.pkcs12);
      ok = append_base64(bytes.view(), &in.pkcs12);   // (kept as an inline <pkcs12> is: base64)
      bytes.writable_view().fill(0);
    }
  } else if (name == "key-direction") {
    if (n < 2 || (w[1] != "0" && w[1] != "1")) [[unlikely]] return fail(why, "key-direction must be 0 or 1");
    if (in_block) ce->key_direction = w[1] == "0" ? "0" : "1";
    else in.key_direction = w[1] == "0" ? "0" : "1";
  } else if (name == "cipher" && n >= 2 && w[1].equals_ignore_case("none")) {
    ok = in.cipher.assign("none");   // (static key mode only: the tunnel refuses it with TLS)
  } else if (name == "cipher" || name == "data-ciphers-fallback") {
    Cipher c;
    if (n < 2 || !parse_cipher(w[1], &c)) [[unlikely]] return fail(why, "the cipher is not supported (AES-GCM, ChaCha20-Poly1305, AES-CBC and BF-CBC are)");
    ok = in.cipher.assign(cipher_name(c));
    // OpenVPN 2.4/2.5 also offer the configured cipher for negotiation
    if (ok && name == "cipher" && in.data_ciphers.empty()) ok = in.data_ciphers.assign("AES-256-GCM:AES-128-GCM:CHACHA20-POLY1305");
    if (ok && name == "cipher" && cipher_is_aead(c) && in.data_ciphers.view().find(StringView(cipher_name(c))) == StringView::npos)
      ok = in.data_ciphers.push_back(':') && in.data_ciphers.append(cipher_name(c));
  } else if (name == "data-ciphers" || name == "ncp-ciphers") {
    if (n < 2) [[unlikely]] return fail(why, "data-ciphers needs a list");
    in.data_ciphers.clear();
    StringView rest = w[1], item;
    while (rest.next_token(':', &item)) {
      Cipher c;
      const bool optional = item.starts_with("?");
      if (!parse_cipher(optional ? item.substr(1) : item, &c)) {
        if (optional) continue;
        return fail(why, "data-ciphers names a cipher that is not supported");
      }
      ok = ok && (in.data_ciphers.empty() || in.data_ciphers.push_back(':')) && in.data_ciphers.append(cipher_name(c));
    }
  } else if (name == "auth") {
    Digest d;
    if (n < 2 || !parse_digest(w[1], &d)) [[unlikely]] return fail(why, "the auth digest is not supported");
    ok = in.auth.assign(digest_name(d));
  } else if (name == "auth-user-pass") {
    in.auth_user_pass = true;   // (no file, or stdin: the user is asked for what is not given)
    if (!auth_file(in, name, n >= 2 ? w[1] : StringView(), &in.user, &in.password, why)) return false;
  } else if (name == "askpass") {
    if (n >= 2 && w[1] != "stdin") {
      String text(in.allocator);
      if (!read_named_text(in, name, w[1], &text, why)) return false;
      uint64_t c = 0;
      StringView first;
      (void)line_of(text.view(), &c, &first);
      ok = in.key_password.assign(first);
      wipe(text);
    }
  } else if (name == "auth-nocache") {
    in.auth_nocache = true;
  } else if (name == "verify-x509-name") {
    if (n < 2) [[unlikely]] return fail(why, "verify-x509-name needs a name");
    ok = in.verify_name.assign(w[1]);
    if (n >= 3) {
      if (w[2] != "subject" && w[2] != "name" && w[2] != "name-prefix") [[unlikely]] return fail(why, "verify-x509-name's type must be subject, name or name-prefix");
      ok = ok && in.verify_type.assign(w[2]);
    }
  } else if (name == "remote-cert-tls") {
    if (n < 2 || w[1] != "server") [[unlikely]] return fail(why, "remote-cert-tls must be server in a client configuration");
    in.remote_cert_tls = "server";
  } else if (name == "ns-cert-type") {
    if (n < 2 || w[1] != "server") [[unlikely]] return fail(why, "ns-cert-type must be server in a client configuration");
    in.ns_cert_type = "server";
  } else if (name == "remote-cert-ku") {
    in.remote_cert_ku.clear();
    for (int i = 1; ok && i < n; ++i) ok = (in.remote_cert_ku.empty() || in.remote_cert_ku.push_back(' ')) && in.remote_cert_ku.append(w[i]);
    if (n < 2) ok = in.remote_cert_ku.assign("*");   // (no value: a key usage must be there)
  } else if (name == "remote-cert-eku") {
    if (n < 2) [[unlikely]] return fail(why, "remote-cert-eku needs an OID");
    ok = in.remote_cert_eku.assign(w[1]);
  } else if (name == "peer-fingerprint") {
    if (n < 2) [[unlikely]] return fail(why, "peer-fingerprint needs a fingerprint (or a <peer-fingerprint> block)");
    if (w[1] != "[inline]") ok = add_line(&in.fingerprints, w[1]);
  } else if (name == "verify-hash") {
    if (n < 2) [[unlikely]] return fail(why, "verify-hash needs a fingerprint");
    if (n >= 3 && !(w[2].equals_ignore_case("SHA1") || w[2].equals_ignore_case("SHA256"))) [[unlikely]] return fail(why, "verify-hash's hash must be SHA1 or SHA256");
    ok = in.verify_hash.assign(w[1]);
    in.verify_hash_algorithm = n >= 3 && w[2].equals_ignore_case("SHA256") ? "SHA256" : "SHA1";
  } else if (name == "crl-verify") {
    // crl-verify file|[inline] | crl-verify folder dir (the last one given is the one used)
    if (n < 2 || n > 3 || (n == 3 && w[2] != "dir")) [[unlikely]] return fail(why, "crl-verify must be \"file\" or \"folder dir\"");
    if (n == 3) {
      if (!crl_folder(in, w[1], why)) return false;
    } else {
      if (w[1] == "[inline]") return true;
      String text(in.allocator);
      if (!file_text(1, &text)) return false;
      ok = in.crl.assign(text.view());
      in.crl_dir = false;
      in.crl_revoked.clear();
    }
  } else if (name == "tls-cipher") {
    TlsCipherChoice check;
    const char* reason = "";
    if (n != 2) [[unlikely]] return fail(why, "tls-cipher needs one list");
    if (!parse_tls_cipher(w[1], &check, &reason)) [[unlikely]] return fail(why, reason);
    ok = in.tls_cipher.assign(w[1]);
  } else if (name == "tls-groups") {
    TlsGroupChoice check;
    const char* reason = "";
    if (n != 2) [[unlikely]] return fail(why, "tls-groups needs one list");
    if (!parse_tls_groups(w[1], &check, &reason)) [[unlikely]] return fail(why, reason);
    ok = in.tls_groups.assign(w[1]);
    if (ok && check.left_out) ok = note(in, "tls-groups names groups this system does not have (X448, finite-field, brainpool or other curves): they are not offered");
  } else if (name == "link-mtu" || name == "tun-mtu-extra") {
    if (n != 2 || !number(w[1], &v) || (name == "link-mtu" && v == 0)) [[unlikely]] return fail(why, "link-mtu / tun-mtu-extra needs a size");
    if (v > 65535) [[unlikely]] return fail(why, "link-mtu / tun-mtu-extra is too large");
    if (name == "link-mtu") ce->link_mtu = v;
    else ce->mtu_extra = v;
  } else if (name == "tls-ciphersuites") {
    ok = n >= 2 && in.tls_ciphersuites.assign(w[1]);
  } else if (name == "tls-version-min") {
    if (n < 2) [[unlikely]] return fail(why, "tls-version-min needs a version");
    if (w[1] == "1.3") in.tls_min = "1.3";
    else if (w[1] == "1.0" || w[1] == "1.1" || w[1] == "1.2") in.tls_min = "1.2";
    else return fail(why, "tls-version-min must be 1.0 to 1.3");
  } else if (name == "tls-version-max") {
    if (n < 2) [[unlikely]] return fail(why, "tls-version-max needs a version");
    if (w[1] == "1.2") in.tls_max = "1.2";
    else if (w[1] == "1.3") in.tls_max = nullptr;
    else return fail(why, "tls-version-max below 1.2 is not supported");
  } else if (name == "reneg-sec" || name == "reneg-bytes" || name == "reneg-pkts" || name == "hand-window" || name == "tran-window" || name == "tun-mtu" ||
             name == "ping" || name == "ping-restart" || name == "ping-exit" || name == "server-poll-timeout" || name == "connect-timeout" ||
             name == "connect-retry-max") {
    if (n < 2 || !number(w[1], &v)) [[unlikely]] return fail(why, "a timer or size is not a number");
    if (name == "reneg-sec") in.reneg_sec = v;
    else if (name == "reneg-bytes") in.reneg_bytes = v;
    else if (name == "reneg-pkts") in.reneg_pkts = v;
    else if (name == "hand-window") in.hand_window = v;
    else if (name == "tran-window") in.tran_window = v;
    else if (name == "tun-mtu") ce->mtu = v;
    else if (name == "server-poll-timeout" || name == "connect-timeout") ce->poll_timeout = v;
    else if (name == "connect-retry-max") in.retry_rounds = v;
    else if (name == "ping") in.ping = v;
    else in.ping_restart = v;
  } else if (name == "connect-retry") {
    if (n < 2 || !number(w[1], &v)) [[unlikely]] return fail(why, "connect-retry's time is not a number");
    ce->retry = v;
    if (n >= 3 && !number(w[2], &ce->retry_max)) [[unlikely]] return fail(why, "connect-retry's maximum is not a number");
  } else if (name == "keepalive") {
    uint64_t restart = 0;
    if (n < 3 || !number(w[1], &v) || !number(w[2], &restart)) [[unlikely]] return fail(why, "keepalive needs two numbers");
    in.ping = v;
    in.ping_restart = restart;
  } else if (name == "explicit-exit-notify") {
    v = 1;
    if (n >= 2 && !number(w[1], &v)) [[unlikely]] return fail(why, "explicit-exit-notify's count is not a number");
    ce->exit_notify = v;
  } else if (name == "remote-random") {
    in.remote_random = true;
  } else if (name == "remote-random-hostname") {
    in.random_hostname = true;
  } else if (name == "route") {
    if (n < 2) [[unlikely]] return fail(why, "route needs a network");
    Ipv4Address network, mask = Ipv4Address::make(255, 255, 255, 255);
    if (!parse_ipv4(w[1], &network)) [[unlikely]] return fail(why, "a route's network must be an IPv4 address (names are not resolved at import)");
    uint8_t length = 32;
    if (n >= 3 && w[2] != "default" && !parse_ipv4(w[2], &mask)) [[unlikely]] return fail(why, "a route's netmask is malformed");
    if (!netmask_length(mask, &length)) [[unlikely]] return fail(why, "a route's netmask is not contiguous");
    IpPrefix p;
    p.address = IpAddress(network);
    p.length = length;
    p.normalize();
    char out[64];
    const uint32_t len = format_prefix(p, ArrayView<char>(out));
    ok = len != 0;
    ok = ok && add_line(n >= 4 && w[3] == "net_gateway" ? &in.excluded : &in.routes, StringView(out, len));   // (net_gateway: kept off the tunnel)
  } else if (name == "route-ipv6") {
    IpPrefix p;
    if (n < 2 || !parse_prefix(w[1], &p)) [[unlikely]] return fail(why, "a route-ipv6 is malformed");
    ok = add_line(&in.routes, w[1]);
  } else if (name == "route-nopull") {
    in.route_nopull = true;
  } else if (name == "pull-filter") {
    if (n < 3 || (w[1] != "accept" && w[1] != "ignore" && w[1] != "reject")) [[unlikely]] return fail(why, "pull-filter must be accept, ignore or reject and a text");
    String rule(in.allocator);
    ok = rule.append(w[1]) && rule.append(" \"") && rule.append(w[2]) && rule.push_back('"') && add_line(&in.pull_filter, rule.view());
  } else if (name == "redirect-gateway" || name == "redirect-private") {
    in.redirect = name == "redirect-gateway";
  } else if (name == "dhcp-option") {
    if (n < 3) [[unlikely]] return fail(why, "dhcp-option needs a kind and a value");
    if (w[1] == "DNS" || w[1] == "DNS6") ok = add_line(&in.dns, w[2]);
    else if (w[1] == "DOMAIN" || w[1] == "DOMAIN-SEARCH" || w[1] == "ADAPTER_DOMAIN_SUFFIX") ok = add_line(&in.domains, w[2]);
  } else if (name == "http-proxy" || name == "socks-proxy") {
    if (n < 2) [[unlikely]] return fail(why, "the proxy needs a host");
    const bool http = name == "http-proxy";
    if (http && n < 3) [[unlikely]] return fail(why, "http-proxy port number not defined");
    if (n > (http ? 5 : 4)) [[unlikely]] return fail(why, "the proxy line has too many words");
    if (n >= 3 && (!number(w[2], &v) || v == 0 || v > 65535)) [[unlikely]] return fail(why, "the proxy's port is not a port number");
    ok = ce->proxy.assign(w[1]) && (n < 3 || (ce->proxy.push_back(' ') && ce->proxy.append(w[2])));
    ce->proxy_kind = http ? "http" : "socks";
    // http-proxy host port [authfile|auto|auto-nct] [none|basic|ntlm|ntlm2]; socks-proxy host [port] [authfile]
    const StringView third = n >= 4 ? w[3] : StringView();
    String user(in.allocator), password(in.allocator);
    if (!(http && (third == "auto" || third == "auto-nct")) && !auth_file(in, name, third, &user, &password, why)) return false;
    // (this connection's own: OpenVPN reads the auth file when it connects through the proxy; "stdin" or no file: asked for if needed)
    wipe(ce->proxy_password);
    ok = ok && ce->proxy_user.assign(user.view()) && ce->proxy_password.assign(password.view());
    wipe(password);
    if (http) {
      // OpenVPN 2.6's http-proxy: auto / auto-nct set auth-retry (what the proxy asks for, once it asks; auto-nct never Basic); an auth file
      // sets the method, Basic unless the next word names another; with neither the method is none: a proxy that asks for a sign-in
      // fails the attempt ("no support for proxy authentication method")
      if (third == "auto" || third == "auto-nct") {
        ce->proxy_retry = third == "auto" ? "auto" : "auto-nct";
      } else if (!third.empty()) {
        ce->proxy_method = "basic";
        if (n >= 5) {
          if (w[4] == "none") ce->proxy_method = "none";
          else if (w[4] == "basic") ce->proxy_method = "basic";
          else if (w[4] == "ntlm") ce->proxy_method = "ntlm";
          else if (w[4] == "ntlm2") ce->proxy_method = "ntlm2";
          else [[unlikely]] return fail(why, "unknown HTTP authentication method: the HTTP proxy's method must be none, basic, ntlm or ntlm2");
        }
      } else {
        ce->proxy_method = "none";
      }
    } else {
      // (SOCKS: with an auth file, even "stdin", the user name and password method is offered as well; without one only no authentication)
      ce->proxy_method = third.empty() ? "none" : nullptr;
      ce->proxy_retry = third.empty() ? nullptr : "auto";
    }
  } else if (name == "http-proxy-user-pass") {
    if (n != 2) [[unlikely]] return fail(why, "http-proxy-user-pass needs a file (or [inline] and a <http-proxy-user-pass> block)");
    if (w[1] != "[inline]") {
      wipe(in.up_password);
      in.up_user.clear();
      if (!auth_file(in, name, w[1], &in.up_user, &in.up_password, why)) return false;
      in.up_given = true;
    }
  } else if (name == "static-challenge") {
    if (n < 2) [[unlikely]] return fail(why, "static-challenge needs a text");
    ok = in.static_challenge.assign(w[1]);
    in.static_echo = n >= 3 && w[2] == "1";
  } else if (name == "compress" || name == "comp-lzo" || name == "comp-noadapt" || name == "allow-compression") {
    const char* reason = "";
    if (n > 2 || (name == "allow-compression" && n != 2)) [[unlikely]] return fail(why, "a compression option has too many or too few words");
    if (!apply_compress_option(name, n >= 2 ? w[1] : StringView(), &in.comp, &reason)) [[unlikely]] return fail(why, reason);
  } else if (name == "secret") {
    // static key mode: secret file|[inline] [direction]
    if (n < 2) [[unlikely]] return fail(why, "secret needs its key file (or [inline] and a <secret> block)");
    if (n >= 3 && w[2] != "0" && w[2] != "1") [[unlikely]] return fail(why, "secret's key direction must be 0 or 1");
    if (w[1] != "[inline]") {
      wipe(in.static_key);
      if (!file_text(1, &in.static_key)) return false;
    }
    if (n >= 3) in.secret_direction = w[2] == "0" ? "0" : "1";
    in.secret = true;
  } else if (name == "server" || name == "mode" || name == "tls-server" || name == "server-bridge" || name == "client-to-client") {
    if (!(name == "mode" && n >= 2 && w[1] == "p2p")) [[unlikely]] return fail(why, "this is a server configuration, not a client's");
  } else if (name == "fragment") {
    if (n < 2 || n > 3 || !number(w[1], &v) || v < 68 || v > 65535 || (n == 3 && w[2] != "mtu")) [[unlikely]]
      return fail(why, "fragment must be \"max [mtu]\" with max at least 68");
    ok = ce->fragment.assign(w[1]) && (n < 3 || ce->fragment.append(" mtu"));
  } else if (name == "mssfix") {
    if (n > 3 || (n >= 2 && !number(w[1], &v)) || (n == 3 && w[2] != "mtu" && w[2] != "fixed")) [[unlikely]] return fail(why, "mssfix must be \"[max] [mtu|fixed]\"");
    ce->mssfix.clear();   // (no size: OpenVPN's default)
    if (n >= 2) ok = ce->mssfix.assign(w[1]) && (n < 3 || (ce->mssfix.push_back(' ') && ce->mssfix.append(w[2])));
  } else if (name == "lladdr") {
    hardware::MacAddress mac;
    if (n < 2 || !parse_mac(w[1], &mac)) [[unlikely]] return fail(why, "lladdr must be a unicast MAC address");
    ok = in.lladdr.assign(w[1]);
  } else if (name == "ifconfig") {
    Ipv4Address x, y;
    if (n != 3 || !parse_ipv4(w[1], &x) || !parse_ipv4(w[2], &y)) [[unlikely]] return fail(why, "ifconfig must be two IPv4 addresses");
    ok = in.ifconfig.assign(w[1]) && in.ifconfig.push_back(' ') && in.ifconfig.append(w[2]);
  } else if (name == "ifconfig-ipv6") {
    IpPrefix p;
    Ipv6Address remote;
    if (n < 2 || n > 3 || !parse_prefix(w[1], &p) || !p.address.v6 || (n == 3 && !parse_ipv6(w[2], &remote))) [[unlikely]]
      return fail(why, "ifconfig-ipv6 must be \"address/bits [remote]\"");
    ok = in.ifconfig6.assign(w[1]) && (n < 3 || (in.ifconfig6.push_back(' ') && in.ifconfig6.append(w[2])));
  } else if (name == "topology") {
    if (n != 2 || (w[1] != "net30" && w[1] != "p2p" && w[1] != "subnet")) [[unlikely]] return fail(why, "topology must be net30, p2p or subnet");
    ok = in.topology.assign(w[1]);
  } else if (name == "route-gateway") {
    Ipv4Address g;
    if (n != 2 || (w[1] != "dhcp" && !parse_ipv4(w[1], &g))) [[unlikely]] return fail(why, "route-gateway must be an IPv4 address or dhcp");
    ok = in.route_gateway.assign(w[1]);
  } else if (name == "replay-window") {
    uint64_t t = 0;
    if (n < 2 || n > 3 || !number(w[1], &v) || v > kMaxReplayWindow || (n == 3 && (!number(w[2], &t) || t > kMaxReplayTime))) [[unlikely]]
      return fail(why, "replay-window must be \"n [t]\" with n at most 65536 and t at most 600");
    ok = in.replay_window.assign(w[1]) && (n < 3 || (in.replay_window.push_back(' ') && in.replay_window.append(w[2])));
  } else if (name == "no-replay") {
    in.no_replay = true;
  } else if (name == "cryptoapicert" || name == "pkcs11-providers" || name == "pkcs11-id" || name == "management-external-key" ||
             name == "management-external-cert") {
    return fail(why, "the private key must be given as <key> or <pkcs12> (the Windows certificate store, PKCS #11 and external keys are not supported)");
  } else if (name == "push-peer-info") {
    in.push_peer_info = true;
  } else if (name == "setenv") {
    if (n < 2) [[unlikely]] return fail(why, "setenv needs a name");
    if (w[1] == "opt" && n >= 3) {
      // "setenv opt <directive>": the directive, left out (with a note) when it is not known rather than failing, as OpenVPN does
      String saved(in.allocator);
      if (!saved.assign(in.ignore_unknown.view()) || !add_line(&in.ignore_unknown, w[2])) [[unlikely]] return fail(why, "out of memory");
      const bool good = take_option(in, ce, in_block, w + 2, n - 2, why);
      if (!in.ignore_unknown.assign(saved.view())) [[unlikely]] return fail(why, "out of memory");
      return good;
    }
    if (w[1] == "REMOTE_RANDOM_HOSTNAME") in.random_hostname = true;
    else if (w[1] == "IV_GUI_VER" || w[1].starts_with("UV_")) {
      String entry(in.allocator);
      ok = entry.append(w[1]) && entry.push_back('=') && (n < 3 || entry.append(w[2])) && add_line(&in.setenv, entry.view());
    }
    // (other variables are for scripts, which are not run; FORWARD_COMPATIBLE: unknown options are left out with a note anyway)
  } else if (name == "ignore-unknown-option") {
    for (int i = 1; ok && i < n; ++i) ok = add_line(&in.ignore_unknown, w[i].starts_with("--") ? w[i].substr(2) : w[i]);
  } else if (name == "up" || name == "down" || name == "route-up" || name == "route-pre-down" || name == "ipchange" || name == "tls-verify" ||
             name == "auth-user-pass-verify" || name == "client-connect" || name == "learn-address") {
    ok = note(in, name, " was left out: scripts are not run (the system sets the addresses, routes and DNS servers itself)");
  } else if (name == "ecdh-curve") {
    ok = note(in, name, " was left out: OpenVPN uses it only on a server (a client chooses its groups with tls-groups)");
  } else if (name == "http-proxy-option") {
    ok = note(in, name, " was left out: the HTTP proxy is sent the standard CONNECT request");
  } else if (name == "local" || name == "lport" || name == "bind") {
    ok = note(in, name, " was left out: the connection is made from the port the system picks");
  } else {
    // what a client has nothing to keep of (or does in any case)
    static constexpr const char* kQuiet[] = {
        "client", "pull", "tls-client", "nobind", "persist-key", "persist-tun", "persist-remote-ip", "persist-local-ip", "resolv-retry", "verb", "mute",
        "mute-replay-warnings", "float", "user", "group", "script-security", "sndbuf", "rcvbuf", "mtu-disc",
        "auth-retry", "route-delay", "route-method", "ip-win32", "dhcp-renew", "dhcp-release", "register-dns", "block-outside-dns", "windows-driver",
        "allow-recursive-routing", "machine-readable-output", "suppress-timestamps", "status", "status-version", "log", "log-append", "writepid",
        "daemon", "management", "management-hold", "management-query-passwords", "management-query-proxy", "management-query-remote", "tun-ipv6",
        "key-method", "ncp-disable", "tls-exit", "ping-timer-rem", "single-session", "allow-pull-fqdn", "route-metric", "http-proxy-retry",
        "http-proxy-timeout", "socks-proxy-retry", "fast-io", "txqueuelen", "dev-node", "mtu-test", "inactive", "tls-timeout",
        "setenv-safe", "pull-filter-ignore", "disable-dco", "dns-updown", "connect-freq", "show-net-up", "echo", "iproute", "nice", "chroot",
        "cd", "config", "auth-token-user", "x509-track", "x509-username-field", "providers", "engine", "tls-cert-profile", "push-continuation"};
    bool quiet = false;
    for (const char* q : kQuiet) quiet |= name == q;
    bool ignored = false;
    StringView rest = in.ignore_unknown.view(), item;
    while (rest.next_token('\n', &item)) ignored |= item == name;
    if (!quiet) ok = ignored || note(in, "\"", name, "\" was left out: it is not an option this client knows");
  }
  return ok || fail(why, "out of memory");
}

bool parse_lines(Importer& in, StringView text, Connection* ce, bool in_block, String* why) {
  uint64_t cursor = 0;
  StringView line;
  while (line_of(text, &cursor, &line)) {
    line = line.trimmed();
    if (line.empty() || line[0] == '#' || line[0] == ';') continue;
    // an inline file: <tag> ... </tag>
    if (line[0] == '<') {
      if (line.size() < 3 || line[line.size() - 1] != '>') [[unlikely]] return fail(why, "a line starting with '<' is not an inline file's tag");
      const StringView tag = line.substr(1, line.size() - 2);
      const uint64_t body_start = cursor;
      uint64_t body_end = body_start;
      bool closed = false;
      while (line_of(text, &cursor, &line)) {
        const StringView t = line.trimmed();
        if (t.size() == tag.size() + 3 && t.starts_with("</") && t.substr(2, tag.size()) == tag && t[t.size() - 1] == '>') {
          closed = true;
          break;
        }
        body_end = cursor;
      }
      if (!closed) [[unlikely]] return fail(why, "an inline file is not closed (</...> missing)");
      const StringView body = text.substr(body_start, body_end > body_start ? body_end - body_start : 0);
      if (!take_inline(in, ce, in_block, tag, body, why)) return false;
      continue;
    }
    StringView w[16];
    char scratch[4096];
    const int n = split_words(line, w, 16, ArrayView<char>(scratch));
    if (n <= 0) [[unlikely]] return fail(why, "a line could not be read (unbalanced quotes, or too long)");
    if (!take_option(in, ce, in_block, w, n, why)) return false;
  }
  return true;
}

bool append_quoted(String* line, StringView text);

// The options a server line in openvpn_remotes gives of its own: what `c` has that `first` (the profile's) does not.
bool spell_differences(Importer& in, const Connection& c, const Connection& first, uint32_t index, String* line, ImportSecretSink secret, void* context, String* why) {
  bool ok = true;
  // its proxy's own sign-in, when it is not the profile's (the first server's): its method, user name and the secret with its password
  const bool credentials_differ = c.proxy_kind && (!first.proxy_kind || StringView(c.proxy_auth_setting()) != StringView(first.proxy_auth_setting()) ||
                                                   c.proxy_user.view() != first.proxy_user.view() || c.proxy_password.view() != first.proxy_password.view());
  const bool proxy_differs = credentials_differ || (c.proxy_kind == nullptr) != (first.proxy_kind == nullptr) ||
                             (c.proxy_kind && (StringView(c.proxy_kind) != StringView(first.proxy_kind) || c.proxy.view() != first.proxy.view()));
  if (proxy_differs) {
    if (!c.proxy_kind) {
      ok = line->append(" direct");
    } else {
      StringView words[2];
      char scratch[512];
      const int n = split_words(c.proxy.view(), words, 2, ArrayView<char>(scratch));
      const bool http = StringView(c.proxy_kind) == "http";
      ok = n >= 1 && line->append(http ? " http-proxy " : " socks-proxy ") && line->append(words[0]) && line->push_back(' ') &&
           (n >= 2 ? line->append(words[1]) : line->append(http ? "8080" : "1080"));
    }
  }
  if (credentials_differ) {
    const StringView method = c.proxy_auth_setting();
    ok = ok && line->append(" proxy-auth ") && line->append(method.empty() ? StringView("auto") : method);
    if (ok && !c.proxy_user.empty()) ok = line->append(" proxy-user ") && append_quoted(line, c.proxy_user.view());
    if (ok && !c.proxy_password.empty()) {
      String secret_name(in.allocator);
      ok = secret_name.append(secrets::kProxyPassword) && secret_name.push_back('_') && secret_name.append_uint(index + 1) && line->append(" proxy-password ") &&
           line->append(secret_name.view());
      if (ok && secret) secret(context, secret_name.view(), c.proxy_password.view());
    }
  }
  if (c.link_mtu != first.link_mtu) ok = ok && line->append(" link-mtu ") && line->append_uint(c.link_mtu != kUnset ? c.link_mtu : 0);
  if (c.mtu_extra != first.mtu_extra && c.mtu_extra != kUnset) ok = ok && line->append(" tun-mtu-extra ") && line->append_uint(c.mtu_extra);
  if (c.mtu_extra != first.mtu_extra && c.mtu_extra == kUnset) ok = ok && line->append(" tun-mtu-extra -");
  const struct {
    const char* name;
    uint64_t mine, theirs;
  } numbers[] = {{"server-poll-timeout", c.poll_timeout, first.poll_timeout}, {"explicit-exit-notify", c.exit_notify, first.exit_notify}, {"tun-mtu", c.mtu, first.mtu}};
  static constexpr uint64_t kDefaults[] = {120, 1, 1500};   // (what the tunnel takes when the option is not given)
  for (uint32_t i = 0; i < 3; ++i) {
    if (numbers[i].mine == numbers[i].theirs) continue;
    const uint64_t value = numbers[i].mine != kUnset ? numbers[i].mine : kDefaults[i];
    ok = ok && line->push_back(' ') && line->append(numbers[i].name) && line->push_back(' ') && line->append_uint(value);
  }
  if (c.fragment.view() != first.fragment.view()) ok = ok && line->append(" fragment ") && line->append(c.fragment.empty() ? StringView("0") : c.fragment.view());
  if (c.mssfix.view() != first.mssfix.view()) ok = ok && line->append(" mssfix ") && line->append(c.mssfix.empty() ? StringView("-") : c.mssfix.view());
  if (c.retry != first.retry || c.retry_max != first.retry_max) {
    ok = ok && line->append(" connect-retry ") && line->append_uint(c.retry != kUnset ? c.retry : 1) && line->push_back(' ') &&
         line->append_uint(c.retry_max != kUnset ? c.retry_max : 300);
  }
  // the control channel's protection: a block's own, or the configuration's
  const char* mode = c.wrap ? c.wrap : in.wrap;
  const char* first_mode = first.wrap ? first.wrap : in.wrap;
  const StringView key = c.wrap ? c.wrap_key.view() : in.global.wrap_key.view();
  const StringView first_key = first.wrap ? first.wrap_key.view() : in.global.wrap_key.view();
  const char* direction = c.key_direction ? c.key_direction : in.key_direction;
  const char* first_direction = first.key_direction ? first.key_direction : in.key_direction;
  const auto same_text = [](const char* a, const char* b) { return (a == nullptr) == (b == nullptr) && (!a || StringView(a) == StringView(b)); };
  if (!same_text(mode, first_mode) || key != first_key || !same_text(direction, first_direction)) {
    String secret_name(in.allocator);
    ok = ok && secret_name.append(secrets::kTlsAuthKey) && secret_name.push_back('_') && secret_name.append_uint(index + 1);
    ok = ok && line->append(" tls-wrap ") && line->append(mode ? mode : "none") && line->push_back(' ') && line->append(direction ? direction : "-") &&
         line->push_back(' ') && line->append(mode ? secret_name.view() : StringView("-"));
    if (ok && mode) {
      if (key.empty()) [[unlikely]] return fail(why, "a <connection> block uses tls-auth / tls-crypt but has no key for it");
      if (secret) secret(context, secret_name.view(), key);
    }
  }
  return ok || fail(why, "out of memory");
}

// `text` as one word of a line split_words reads: in double quotes, with '\\' and '"' escaped.
bool append_quoted(String* line, StringView text) {
  bool ok = line->push_back('"');
  for (char ch : text) ok = ok && ((ch != '\\' && ch != '"') || line->push_back('\\')) && line->push_back(ch);
  return ok && line->push_back('"');
}

bool check_wrap_key(const char* mode, StringView key, allocators::IAllocator& a, String* why) {
  if (!mode) return true;
  if (key.empty()) [[unlikely]] return fail(why, "the configuration uses tls-auth / tls-crypt but has no key for it");
  Key2 check;
  ByteBuffer wkc(a);
  const bool v2 = StringView(mode) == "tls-crypt-v2";
  if (!(v2 ? parse_tls_crypt_v2_client_key(key, &check, &wkc) : parse_static_key(key, &check)))
    return fail(why, v2 ? "the tls-crypt-v2 client key is malformed" : "the tls-auth / tls-crypt key is not an OpenVPN static key");
  return true;
}

}  // namespace

bool import_openvpn_config(StringView text, StringView file_path, const IVpnImportFiles* files, VpnProfile* profile, ImportSecretSink secret, void* context,
                           String* why, String* notes) {
  allocators::IAllocator& a = profile->name.allocator();
  Importer in(a);
  in.files = files;
  const uint64_t slash = file_path.rfind('/');
  if (slash != StringView::npos && !in.dir.assign(slash == 0 ? StringView("/") : file_path.substr(0, slash))) [[unlikely]] return fail(why, "out of memory");
  if (!parse_lines(in, text, &in.global, false, why)) return false;

  // the servers, in order: the <connection> blocks, or (with none) the remote lines with the configuration's options
  List<UniquePointer<Connection>> servers(a);
  if (in.blocks.count()) {
    for (UniquePointer<Connection>& block : in.blocks)
      if (!servers.push_back(static_cast<UniquePointer<Connection>&&>(block))) [[unlikely]] return fail(why, "out of memory");
    if (in.outside_remotes && !note(in, "the remote lines outside the <connection> blocks were left out (OpenVPN ignores them too)")) [[unlikely]]
      return fail(why, "out of memory");
  } else {
    uint64_t c = 0;
    StringView r;
    while (VpnSettings::next_line(in.remotes.view(), &c, &r)) {
      StringView words[3];
      char scratch[512];
      if (split_words(r, words, 3, ArrayView<char>(scratch)) != 3) [[unlikely]] return fail(why, "out of memory");
      if (servers.count() >= kMaxConnections) [[unlikely]] return fail(why, "the configuration names too many servers");
      UniquePointer<Connection> one = UniquePointer<Connection>::make(a, a);
      uint64_t port = 0;
      if (!one || !one->copy_options(in.global) || !one->host.assign(words[0])) [[unlikely]] return fail(why, "out of memory");
      if (words[1] != "-" && number(words[1], &port)) one->port = port;
      if (words[2] != "-") (void)proto_of(words[2], &one->proto);
      if (!servers.push_back(static_cast<UniquePointer<Connection>&&>(one))) [[unlikely]] return fail(why, "out of memory");
    }
  }
  if (servers.count() == 0) [[unlikely]] return fail(why, "the configuration names no server (remote)");
  for (UniquePointer<Connection>& c : servers) {
    if (c->mtu != kUnset && c->link_mtu != kUnset) [[unlikely]] return fail(why, "only one of --tun-mtu or --link-mtu may be defined");
    // http-proxy-user-pass is what every HTTP proxy signs in with, whatever its own auth file says (OpenVPN's auth_file_up)
    if (in.up_given && c->proxy_kind && StringView(c->proxy_kind) == "http") {
      wipe(c->proxy_password);
      if (!c->proxy_user.assign(in.up_user.view()) || !c->proxy_password.assign(in.up_password.view())) [[unlikely]] return fail(why, "out of memory");
    }
  }

  // the credentials
  if (!in.pkcs12.empty()) {
    if (!in.cert.empty() || !in.key.empty()) [[unlikely]] return fail(why, "the configuration has both a PKCS #12 bundle (pkcs12) and a certificate or key (cert, key)");
    ByteBuffer der(a);
    if (!der.append_unwritten(in.pkcs12.size())) [[unlikely]] return fail(why, "out of memory");
    const int64_t n = crypto::base64_decode(in.pkcs12.view().data(), in.pkcs12.size(), der.writable_view().data(), der.size());
    const bool good = n > 0 && crypto::pkcs12_well_formed(der.view().first(static_cast<uint64_t>(n)));
    der.writable_view().fill(0);
    if (!good) [[unlikely]] return fail(why, "the PKCS #12 bundle (pkcs12) is malformed");
    // (kept as base64 without line breaks)
    String compact(a);
    for (char ch : in.pkcs12.view()) {
      if (ch != '\n' && ch != '\r' && ch != ' ' && ch != '\t' && !compact.push_back(ch)) [[unlikely]] {
        wipe(compact);
        return fail(why, "out of memory");
      }
    }
    if (compact.size() > kMaxSecretBytes) [[unlikely]] {
      wipe(compact);
      return fail(why, "the PKCS #12 bundle (pkcs12) is too large to keep (16 KiB of base64 at most)");
    }
    wipe(in.pkcs12);
    if (!in.pkcs12.assign(compact.view())) [[unlikely]] return fail(why, "out of memory");
    wipe(compact);
  }
  if (in.cert.empty() != in.key.empty()) [[unlikely]] return fail(why, in.cert.empty() ? "the configuration has a private key but no certificate" : "the configuration has a certificate but no <key>");
  if (in.secret) {
    // static key mode
    if (in.static_key.empty()) [[unlikely]] return fail(why, "the configuration uses secret (static key mode) but has no key for it (a file, or <secret>)");
    bool any_wrap = in.wrap != nullptr;
    for (const UniquePointer<Connection>& c : servers) any_wrap |= c->wrap != nullptr;
    if (any_wrap) [[unlikely]] return fail(why, "secret (static key mode) cannot be used with tls-auth / tls-crypt");
    Key2 check;
    if (!parse_static_key(in.static_key.view(), &check)) [[unlikely]] return fail(why, "the shared key (secret) is not an OpenVPN static key");
    if (in.cipher.view() != "none" && !in.cipher.empty()) {
      Cipher c;
      if (parse_cipher(in.cipher.view(), &c) && cipher_is_aead(c)) [[unlikely]] return fail(why, "static key mode cannot use an AEAD cipher: OpenVPN refuses it too");
    }
  } else if (in.cipher.view() == "none") [[unlikely]] {
    return fail(why, "cipher none is only spoken in static key mode (secret)");
  }
  for (const UniquePointer<Connection>& c : servers)
    if (!c->fragment.empty() && c->proto && StringView(c->proto) != "udp") [[unlikely]]
      return fail(why, "fragment can only be used with UDP (--fragment can only be used with --proto udp)");
  {
    const char* reason = "";
    if (!compress_options_valid(in.comp, &reason)) [[unlikely]] return fail(why, reason);
  }
  if (!check_wrap_key(in.wrap, in.global.wrap_key.view(), a, why)) return false;
  for (const UniquePointer<Connection>& s : servers)
    if (!check_wrap_key(s->wrap, s->wrap_key.view(), a, why)) return false;
  {
    uint64_t c = 0;
    StringView l;
    while (VpnSettings::next_line(in.fingerprints.view(), &c, &l)) {
      uint32_t digits = 0;
      bool hex = true;
      for (char ch : l) {
        if (ch == ':') continue;
        ++digits;
        hex &= uint32_t(ch - '0') < 10 || uint32_t((ch | 0x20) - 'a') < 6;
      }
      if (!hex || digits != 64) [[unlikely]] return fail(why, "peer-fingerprint holds something that is not a SHA-256 fingerprint");
    }
  }
  if (!in.crl_dir && !in.crl.empty()) {
    List<UniquePointer<ByteBuffer>> crls(a);
    if (!crypto::pem_crls(in.crl.view(), a, &crls) || crls.count() == 0) [[unlikely]] return fail(why, "the CRL (crl-verify) holds no valid X509 CRL block");
  }

  // the profile: the first server's options are the profile's, the others' own options are spelled out on their lines
  const Connection& first = *servers[0];
  profile->protocol = VpnProtocol::OpenVpn;
  if (!profile->server.assign(first.host.view())) [[unlikely]] return fail(why, "out of memory");
  profile->port = static_cast<uint16_t>(first.port ? first.port : 1194);
  VpnSettings& s = profile->settings;
  const char* proto = first.proto ? first.proto : "udp";
  bool ok = s.set(keys::kProto, proto);
  String remotes(a);
  for (uint32_t i = 1; ok && i < servers.count(); ++i) {
    const Connection& c = *servers[i];
    String line(a);
    ok = line.append(c.host.view()) && line.push_back(' ') && line.append_uint(c.port ? c.port : 1194) && line.push_back(' ') && line.append(c.proto ? c.proto : "udp");
    if (ok && !spell_differences(in, c, first, i, &line, secret, context, why)) return false;
    ok = ok && add_line(&remotes, line.view());
  }
  ok = ok && s.set(keys::kRemotes, remotes.view());
  if (first.wrap) {   // (the first block's own protection is the profile's)
    in.wrap = first.wrap;
    in.key_direction = first.key_direction ? first.key_direction : in.key_direction;
  }
  const StringView wrap_key = first.wrap ? first.wrap_key.view() : in.global.wrap_key.view();
  ok = ok && s.set(network::vpn::keys::kCaCertificate, in.ca.view()) && s.set(network::vpn::keys::kClientCertificate, in.cert.view());
  ok = ok && s.set(keys::kTlsWrap, in.wrap ? in.wrap : "");
  // (secret's direction argument and key-direction set the same thing: the one on the secret line is used when it is given)
  const char* direction = in.secret && in.secret_direction ? in.secret_direction : in.key_direction;
  ok = ok && s.set(keys::kKeyDirection, direction ? direction : "");
  ok = ok && s.set(keys::kMode, in.secret ? "static" : "") && s.set(keys::kDev, in.tap ? "tap" : "") && s.set(keys::kLladdr, in.lladdr.view());
  ok = ok && s.set(keys::kFragment, first.fragment.view()) && s.set(keys::kMssfix, first.mssfix.view());
  ok = ok && s.set(keys::kIfconfig, in.ifconfig.view()) && s.set(keys::kIfconfigIpv6, in.ifconfig6.view()) && s.set(keys::kTopology, in.topology.view()) &&
       s.set(keys::kRouteGateway, in.route_gateway.view());
  ok = ok && s.set(keys::kReplayWindow, in.replay_window.view()) && (!in.no_replay || s.set_bool(keys::kNoReplay, true));
  ok = ok && s.set(keys::kAllowCompression, allow_compression_setting(in.comp));
  ok = ok && s.set(keys::kCipher, in.cipher.view()) && s.set(keys::kDataCiphers, in.data_ciphers.view()) && s.set(keys::kAuth, in.auth.view());
  ok = ok && s.set(keys::kRemoteCertTls, in.remote_cert_tls ? in.remote_cert_tls : "") && s.set(keys::kVerifyX509Name, in.verify_name.view()) &&
       s.set(keys::kVerifyX509Type, in.verify_type.view());
  ok = ok && s.set(keys::kNsCertType, in.ns_cert_type ? in.ns_cert_type : "") && s.set(keys::kRemoteCertKu, in.remote_cert_ku.view()) &&
       s.set(keys::kRemoteCertEku, in.remote_cert_eku.view()) && s.set(keys::kPeerFingerprint, in.fingerprints.view()) &&
       s.set(keys::kVerifyHash, in.verify_hash.view()) && s.set(keys::kVerifyHashAlgorithm, in.verify_hash_algorithm ? in.verify_hash_algorithm : "") &&
       s.set(keys::kCrl, in.crl.view()) && s.set(keys::kCrlRevoked, in.crl_revoked.view()) && (!in.crl_dir || s.set_bool(keys::kCrlDir, true)) &&
       s.set(keys::kTlsCipher, in.tls_cipher.view()) && s.set(keys::kTlsCiphersuites, in.tls_ciphersuites.view()) && s.set(keys::kTlsGroups, in.tls_groups.view());
  ok = ok && s.set(keys::kTlsVersionMin, in.tls_min ? in.tls_min : "") && s.set(keys::kTlsVersionMax, in.tls_max ? in.tls_max : "");
  ok = ok && s.set_bool(keys::kAuthUserPass, in.auth_user_pass) && s.set(network::vpn::keys::kUser, in.user.view());
  ok = ok && s.set(keys::kStaticChallenge, in.static_challenge.view()) && (in.static_challenge.empty() || s.set_bool(keys::kStaticChallengeEcho, in.static_echo));
  ok = ok && s.set(keys::kPullFilter, in.pull_filter.view()) && s.set(keys::kCompress, compress_setting(in.comp));
  ok = ok && s.set(network::vpn::keys::kRoutes, in.routes.view()) && s.set(network::vpn::keys::kDns, in.dns.view()) &&
       s.set(network::vpn::keys::kDnsDomains, in.domains.view());
  ok = ok && s.set(network::vpn::keys::kExcludedRoutes, in.excluded.view()) && s.set_bool(network::vpn::keys::kFullTunnel, in.redirect);
  if (in.route_nopull) ok = ok && s.set_bool(network::vpn::keys::kIgnoreServerRoutes, true) && s.set_bool(network::vpn::keys::kIgnoreServerDns, true);
  if (first.mtu != kUnset && first.mtu) ok = ok && (first.mtu >= 576 && first.mtu <= 9000 ? s.set_uint(network::vpn::keys::kMtu, first.mtu) : true);
  if (in.auth_nocache) ok = ok && s.set_bool(keys::kAuthNoCache, true);
  if (in.remote_random) ok = ok && s.set_bool(keys::kRemoteRandom, true);
  if (in.random_hostname) ok = ok && s.set_bool(keys::kRemoteRandomHostname, true);
  if (in.push_peer_info) ok = ok && s.set_bool(keys::kPushPeerInfo, true);
  ok = ok && s.set(keys::kSetenv, in.setenv.view());
  if (first.retry != kUnset) {
    String retry(a);
    ok = ok && retry.append_uint(first.retry) && (first.retry_max == kUnset || (retry.push_back(' ') && retry.append_uint(first.retry_max))) &&
         s.set(keys::kConnectRetry, retry.view());
  }
  const struct {
    const char* key;
    uint64_t value;
  } numbers[] = {{keys::kRenegSeconds, in.reneg_sec}, {keys::kRenegBytes, in.reneg_bytes}, {keys::kRenegPackets, in.reneg_pkts},
                 {keys::kHandWindow, in.hand_window}, {keys::kTransitionWindow, in.tran_window}, {keys::kPing, in.ping},
                 {keys::kPingRestart, in.ping_restart}, {keys::kExplicitExitNotify, first.exit_notify}, {keys::kServerPollTimeout, first.poll_timeout},
                 {keys::kConnectRetryMax, in.retry_rounds}, {keys::kLinkMtu, first.link_mtu}, {keys::kTunMtuExtra, first.mtu_extra}};
  for (const auto& number_setting : numbers)
    if (number_setting.value != kUnset) ok = ok && s.set_uint(number_setting.key, number_setting.value);
  if (first.proxy_kind) ok = ok && s.set(StringView(first.proxy_kind) == "http" ? keys::kHttpProxy : keys::kSocksProxy, first.proxy.view());
  bool any_proxy = false;
  for (const UniquePointer<Connection>& c : servers) any_proxy |= c->proxy_kind != nullptr;
  if (any_proxy) ok = ok && s.set(keys::kHttpProxyUser, first.proxy_user.view()) && s.set(keys::kHttpProxyAuth, first.proxy_kind ? first.proxy_auth_setting() : "");
  if (!ok) [[unlikely]] return fail(why, "a setting could not be stored (too long, or out of memory)");
  // the secrets
  if (secret) {
    if (!in.key.empty()) secret(context, secrets::kPrivateKey, in.key.view());
    if (!in.pkcs12.empty()) secret(context, secrets::kPkcs12, in.pkcs12.view());
    if (!in.key_password.empty()) secret(context, secrets::kKeyPassword, in.key_password.view());
    if (!wrap_key.empty() && in.wrap) secret(context, secrets::kTlsAuthKey, wrap_key);
    if (in.secret) secret(context, secrets::kTlsAuthKey, in.static_key.view());   // (static key mode keeps its key where the tls-auth key would be)
    if (!in.password.empty()) secret(context, secrets::kPassword, in.password.view());
    if (first.proxy_kind && !first.proxy_password.empty()) secret(context, secrets::kProxyPassword, first.proxy_password.view());
  }
  if (notes && !notes->assign(in.notes_text.view())) [[unlikely]] return fail(why, "out of memory");
  return true;
}

}  // namespace network::vpn::openvpn
