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

#include "Desktop/TransferSites.hpp"
#include "Crypto/Aead.hpp"
#include "Crypto/Crypto.hpp"
#include "FileSystem/SystemLayout.hpp"
#include "Utility/Move.hpp"

namespace desktop {

using database::DbParam;
using database::DbStatus;

namespace {

constexpr const char* kHex = "0123456789abcdef";

char lower(char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : c; }

// -1, 0, 1 as `a` sorts before, with or after `b`, without regard to case.
int compare_names(StringView a, StringView b) {
  const uint64_t n = a.size() < b.size() ? a.size() : b.size();
  for (uint64_t i = 0; i < n; ++i)
    if (lower(a[i]) != lower(b[i])) return lower(a[i]) < lower(b[i]) ? -1 : 1;
  return a.size() == b.size() ? 0 : (a.size() < b.size() ? -1 : 1);
}

bool has_control(StringView text) {
  for (char c : text)
    if (static_cast<uint8_t>(c) < 0x20 || c == 0x7F) return true;
  return false;
}

int hex_value(char c) {
  if (static_cast<uint32_t>(c - '0') < 10) return c - '0';
  const char l = lower(c);
  return static_cast<uint32_t>(l - 'a') < 6 ? l - 'a' + 10 : -1;
}

// Decodes %XX escapes. False for a broken escape, one that makes a control character, or out of memory.
bool percent_decode(StringView text, String* out) {
  out->clear();
  for (uint64_t i = 0; i < text.size(); ++i) {
    char c = text[i];
    if (c == '%') {
      if (text.size() - i < 3) return false;
      const int high = hex_value(text[i + 1]), low = hex_value(text[i + 2]);
      if (high < 0 || low < 0) return false;
      c = static_cast<char>(high * 16 + low);
      i += 2;
    }
    if (static_cast<uint8_t>(c) < 0x20 || c == 0x7F) return false;
    if (!out->push_back(c)) [[unlikely]] return false;
  }
  return true;
}

bool hex_decode(StringView hex, ByteBuffer* out) {
  out->clear();
  if (hex.size() & 1) return false;
  for (uint64_t i = 0; i < hex.size(); i += 2) {
    const int high = hex_value(hex[i]), low = hex_value(hex[i + 1]);
    if (high < 0 || low < 0 || !out->put8(static_cast<uint8_t>(high * 16 + low))) return false;
  }
  return true;
}

bool hex_encode(ConstByteView bytes, String* out) {
  out->clear();
  for (uint8_t b : bytes)
    if (!out->push_back(kHex[b >> 4]) || !out->push_back(kHex[b & 15])) [[unlikely]] return false;
  return true;
}

// Overwrites memory that held a key or a password, in a way the compiler may not drop.
void wipe(ByteView bytes) {
  volatile uint8_t* p = bytes.data();
  for (uint64_t i = 0; i < bytes.size(); ++i) p[i] = 0;
}

constexpr const char* kVaultSalt = "vault_salt";
constexpr const char* kVaultRoundsName = "vault_rounds";
constexpr const char* kVaultCheck = "vault_check";
constexpr const char* kVaultCheckText = "TheoryCraftOS File Transfer vault";
constexpr uint32_t kCheckSite = 0;   // (no site has number 0: the check value cannot stand in for a password)
constexpr uint64_t kSecretBlock = 64;   // sealed passwords are padded to a multiple of this

bool parse_port(StringView text, uint16_t* out) {
  uint64_t value = 0;
  if (text.empty() || text.size() > 5 || !text.parse_uint(&value) || value == 0 || value > 65535) return false;
  *out = static_cast<uint16_t>(value);
  return true;
}

}  // namespace

const char* site_protocol_name(SiteProtocol protocol) {
  static const char* const kNames[kSiteProtocolCount] = {"SFTP (SSH)", "FTP over TLS (explicit)", "FTP over TLS (implicit)", "FTP (not encrypted)"};
  const uint8_t index = static_cast<uint8_t>(protocol);
  return index < kSiteProtocolCount ? kNames[index] : "";
}

uint16_t site_default_port(SiteProtocol protocol) {
  static constexpr uint16_t kPorts[kSiteProtocolCount] = {22, 21, 990, 21};
  const uint8_t index = static_cast<uint8_t>(protocol);
  return index < kSiteProtocolCount ? kPorts[index] : 0;
}

const char* site_logon_name(SiteLogon logon) {
  static const char* const kNames[kSiteLogonCount] = {"Anonymous", "Ask for the password", "Saved password", "Key file", "Interactive", "Key agent"};
  const uint8_t index = static_cast<uint8_t>(logon);
  return index < kSiteLogonCount ? kNames[index] : "";
}

const char* site_proxy_name(SiteProxy proxy) {
  static const char* const kNames[kSiteProxyCount] = {"None", "SOCKS 5", "SOCKS 4a", "HTTP (CONNECT)"};
  const uint8_t index = static_cast<uint8_t>(proxy);
  return index < kSiteProxyCount ? kNames[index] : "";
}

uint16_t site_proxy_default_port(SiteProxy proxy) {
  static constexpr uint16_t kPorts[kSiteProxyCount] = {0, 1080, 1080, 8080};
  const uint8_t index = static_cast<uint8_t>(proxy);
  return index < kSiteProxyCount ? kPorts[index] : 0;
}

bool Site::assign(const Site& other) {
  id = other.id;
  protocol = other.protocol;
  logon = other.logon;
  port = other.port;
  proxy = other.proxy;
  proxy_port = other.proxy_port;
  active_mode = other.active_mode;
  connections = other.connections;
  return name.assign(other.name.view()) && host.assign(other.host.view()) && user.assign(other.user.view()) && remote_folder.assign(other.remote_folder.view()) &&
         local_folder.assign(other.local_folder.view()) && key_file.assign(other.key_file.view()) && proxy_host.assign(other.proxy_host.view()) &&
         proxy_user.assign(other.proxy_user.view());
}

// --- what a site may be

// An IPv6 address as it is written without brackets: groups of up to four hex digits between colons, "::" at most once, and possibly an
// IPv4 address as its last part. (Whether the numbers make an address is the network's to say; this keeps out what is no address at all.)
static bool looks_like_ipv6(StringView host) {
  if (host.size() < 2 || host.size() > 45) return false;
  uint32_t colons = 0, doubles = 0, digits = 0, dots = 0;
  char before = 0;
  for (char c : host) {
    const char l = lower(c);
    const bool hex = static_cast<uint32_t>(c - '0') < 10 || static_cast<uint32_t>(l - 'a') < 6;
    if (c == ':') {
      if (dots) return false;   // (an IPv4 part is the last part)
      ++colons;
      doubles += before == ':';
      digits = 0;
    } else if (c == '.') {
      if (digits == 0) return false;
      ++dots;
      digits = 0;
    } else if (!hex || ++digits > 4) {
      return false;
    }
    before = c;
  }
  if (colons < 2 || colons > 7 || doubles > 1 || (dots != 0 && dots != 3)) return false;
  if (host.starts_with(':') && !host.starts_with("::")) return false;
  if (host.ends_with(':') && !host.ends_with("::")) return false;
  return doubles == 1 || colons == (dots ? 6u : 7u);
}

bool TransferSites::valid_host(StringView host) {
  if (host.contains(':')) return looks_like_ipv6(host);
  if (host.empty() || host.size() > kMaxHostBytes || host.starts_with('.') || host.starts_with('-') || host.ends_with('.')) return false;
  bool dot_before = false;
  for (char c : host) {
    const char l = lower(c);
    const bool letter_or_digit = static_cast<uint32_t>(l - 'a') < 26 || static_cast<uint32_t>(c - '0') < 10;
    if (!letter_or_digit && c != '.' && c != '-' && c != '_') return false;
    if (c == '.' && dot_before) return false;
    dot_before = c == '.';
  }
  return true;
}

bool TransferSites::valid_user(StringView user) {
  if (user.size() > kMaxUserBytes || has_control(user)) return false;
  for (char c : user)
    if (c == '/' || c == '@' || c == ':') return false;
  return true;
}

bool TransferSites::valid_folder(StringView folder) {
  if (folder.empty()) return true;
  if (folder.size() > kMaxFolderBytes || folder[0] != '/' || has_control(folder)) return false;
  StringView rest = folder;
  StringView step;
  while (rest.next_token('/', &step))
    if (step.equals("..")) return false;
  return true;
}

bool TransferSites::valid_key_file(StringView path) { return valid_folder(path) && !path.ends_with('/'); }

bool TransferSites::valid(const Site& site) {
  const StringView name = site.name.view();
  const bool basics = !name.trimmed().empty() && name.size() <= kMaxNameBytes && !has_control(name) && static_cast<uint8_t>(site.protocol) < kSiteProtocolCount &&
                      static_cast<uint8_t>(site.logon) < kSiteLogonCount && valid_host(site.host.view()) && valid_user(site.user.view()) &&
                      valid_folder(site.remote_folder.view()) && valid_folder(site.local_folder.view()) && (site.logon == SiteLogon::Anonymous || !site.user.empty());
  if (!basics) return false;
  // A key or the server's own questions are SSH's; a key needs its file.
  if (site_logon_needs_sftp(site.logon) && site.protocol != SiteProtocol::Sftp) return false;
  if (!valid_key_file(site.key_file.view()) || (site.logon == SiteLogon::KeyFile && site.key_file.empty())) return false;
  if (static_cast<uint8_t>(site.proxy) >= kSiteProxyCount || site.connections > kMaxConnections) return false;
  if (site.proxy == SiteProxy::None) return true;
  // (the proxy cannot carry the server's connection back to this computer: see FtpFileSystem::set_proxy)
  return valid_host(site.proxy_host.view()) && valid_user(site.proxy_user.view()) && !site.active_mode;
}

bool TransferSites::parse_address(StringView text, Site* site, String* password) {
  text = text.trimmed();
  if (text.empty() || has_control(text)) return false;
  static constexpr struct {
    const char* scheme;
    SiteProtocol protocol;
  } kSchemes[] = {{"sftp://", SiteProtocol::Sftp}, {"ftpes://", SiteProtocol::FtpExplicitTls}, {"ftps://", SiteProtocol::FtpImplicitTls}, {"ftp://", SiteProtocol::FtpPlain}};
  SiteProtocol protocol = site->protocol;
  uint16_t port = site->port;
  bool address = false;
  for (const auto& known : kSchemes) {
    const StringView scheme(known.scheme);
    if (text.size() < scheme.size() || !text.first(scheme.size()).equals_ignore_case(scheme)) continue;
    protocol = known.protocol;
    port = 0;
    text = text.substr(scheme.size());
    address = true;
    break;
  }
  if (!address && text.contains("://")) return false;   // (a scheme this program does not speak)
  // [user[:password]@]host[:port][/folder]
  StringView folder;
  const uint64_t slash = text.find('/');
  if (slash != StringView::npos) {
    if (!address) return false;   // (a bare host has no folder: "a/b" is a typing mistake, not an address)
    folder = text.substr(slash);
    text = text.first(slash);
  }
  String user(site->user.allocator()), secret(site->user.allocator()), remote(site->user.allocator());
  bool has_user = false, has_secret = false;
  const uint64_t at = text.rfind('@');
  if (at != StringView::npos) {
    StringView login = text.first(at), name = login, word;
    text = text.substr(at + 1);
    const uint64_t colon = login.find(':');
    if (colon != StringView::npos) {
      name = login.first(colon);
      word = login.substr(colon + 1);
      has_secret = true;
    }
    if (!percent_decode(name, &user) || !percent_decode(word, &secret) || user.empty() || !valid_user(user.view())) return false;
    has_user = true;
  }
  if (text.starts_with('[')) {
    // An IPv6 address stands in brackets, so that its colons are not taken for the port's: [2001:db8::5]:2222
    const uint64_t close = text.find(']');
    if (close == StringView::npos) return false;
    const StringView rest = text.substr(close + 1);
    if (!rest.empty() && (!rest.starts_with(':') || !parse_port(rest.substr(1), &port))) return false;
    text = text.substr(1, close - 1);
    if (!looks_like_ipv6(text)) return false;
  } else if (!looks_like_ipv6(text)) {   // (without brackets, an address with colons is all address)
    const uint64_t colon = text.rfind(':');
    if (colon != StringView::npos) {
      if (!parse_port(text.substr(colon + 1), &port)) return false;
      text = text.first(colon);
    }
  }
  if (!valid_host(text)) return false;
  if (!folder.empty() && (!percent_decode(folder, &remote) || !valid_folder(remote.view()))) return false;
  while (remote.size() > 1 && remote.view().ends_with('/')) remote.truncate(remote.size() - 1);
  if (!site->host.assign(text) || (has_user && !site->user.assign(user.view())) || (!folder.empty() && !site->remote_folder.assign(remote.view()))) [[unlikely]] return false;
  if (has_secret && password && !password->assign(secret.view())) [[unlikely]] return false;
  site->protocol = protocol;
  site->port = port == site_default_port(protocol) ? 0 : port;
  return true;
}

bool TransferSites::server_name(const Site& site, String* out) {
  // (an IPv6 address goes in brackets, as the file systems want it where a port may follow)
  const bool v6 = site.host.view().contains(':');
  out->clear();
  if ((v6 && !out->push_back('[')) || !out->append(site.host.view()) || (v6 && !out->push_back(']'))) [[unlikely]] return false;
  const uint16_t port = site.effective_port(), assumed = site.protocol == SiteProtocol::Sftp ? 22 : 21;
  return port == assumed || (out->push_back(':') && out->append_uint(port));
}

bool TransferSites::server_folder(const Site& site, String* out) {
  String name(out->allocator());
  return server_name(site, &name) && out->assign(site.protocol == SiteProtocol::Sftp ? kSftpFolder : kFtpFolder) && out->push_back('/') && out->append(name.view());
}

bool TransferSites::describe_address(const Site& site, String* out) {
  static const char* const kSchemes[kSiteProtocolCount] = {"sftp://", "ftpes://", "ftps://", "ftp://"};
  const uint8_t index = static_cast<uint8_t>(site.protocol);
  if (index >= kSiteProtocolCount || !out->assign(kSchemes[index])) [[unlikely]] return false;
  if (!site.user.empty() && (!out->append(site.user.view()) || !out->push_back('@'))) [[unlikely]] return false;
  const bool v6 = site.host.view().contains(':');
  if ((v6 && !out->push_back('[')) || !out->append(site.host.view()) || (v6 && !out->push_back(']'))) [[unlikely]] return false;
  return site.port == 0 || site.port == site_default_port(site.protocol) || (out->push_back(':') && out->append_uint(site.port));
}

// --- the store

TransferSites::TransferSites(allocators::IAllocator& allocator, filesystem::IFileSystem* files)
    : allocator_(allocator), database_(allocator, files, filesystem::layout::kFileTransferDatabase), connection_(allocator, database_), sites_(allocator), secrets_(allocator) {
  database_.open();   // (memory only if the file cannot be used: the sites still work for this session)
  const bool sites = run("CREATE TABLE IF NOT EXISTS sites (site_id INTEGER PRIMARY KEY, name TEXT NOT NULL, protocol INTEGER, host TEXT NOT NULL, port INTEGER, logon INTEGER, "
                         "user_name TEXT, remote_folder TEXT, local_folder TEXT)", ArrayView<const DbParam>());
  run("CREATE TABLE IF NOT EXISTS known_hosts (host_key TEXT NOT NULL, fingerprint TEXT NOT NULL)", ArrayView<const DbParam>());
  const bool options = run("CREATE TABLE IF NOT EXISTS site_options (site_id INTEGER PRIMARY KEY, key_file TEXT, active_mode INTEGER, connections INTEGER, proxy_kind INTEGER, "
                           "proxy_host TEXT, proxy_port INTEGER, proxy_user TEXT)", ArrayView<const DbParam>());
  const bool secrets = run("CREATE TABLE IF NOT EXISTS secrets (site_id INTEGER, kind INTEGER, secret TEXT NOT NULL)", ArrayView<const DbParam>());
  run("CREATE TABLE IF NOT EXISTS settings (name TEXT NOT NULL, value TEXT NOT NULL)", ArrayView<const DbParam>());
  if (sites) load();
  if (sites && options) load_options();
  if (sites && secrets) load_secrets();
}

// What the sites have beyond the first table (a database from before these existed has none: the sites keep the defaults).
void TransferSites::load_options() {
  UniquePointer<database::IResultSet> rows;
  if (connection_.execute("SELECT site_id, key_file, active_mode, connections, proxy_kind, proxy_host, proxy_port, proxy_user FROM site_options", &rows) != DbStatus::Ok || !rows) return;
  for (uint64_t r = 0; r < rows->row_count(); ++r) {
    int64_t id = 0, active = 0, connections = 0, kind = 0, port = 0;
    if (!rows->get_int(r, 0, &id) || id <= 0 || id > 0x7FFFFFFF) continue;
    Site* site = find_site(static_cast<uint32_t>(id));
    if (!site) continue;
    rows->get_int(r, 2, &active);
    rows->get_int(r, 3, &connections);
    rows->get_int(r, 4, &kind);
    rows->get_int(r, 6, &port);
    if (connections < 0 || connections > static_cast<int64_t>(kMaxConnections) || kind < 0 || kind >= static_cast<int64_t>(kSiteProxyCount) || port < 0 || port > 65535) continue;   // (a damaged row)
    Site changed(allocator_);
    if (!changed.assign(*site) || !changed.key_file.assign(rows->text(r, 1)) || !changed.proxy_host.assign(rows->text(r, 5)) || !changed.proxy_user.assign(rows->text(r, 7))) [[unlikely]] continue;
    changed.active_mode = active != 0;
    changed.connections = static_cast<uint8_t>(connections);
    changed.proxy = static_cast<SiteProxy>(kind);
    changed.proxy_port = static_cast<uint16_t>(port);
    if (valid(changed)) *site = util::move(changed);
  }
  // A site whose way to sign in needs what its options row would have said, and has none, cannot be used as it is: it asks for the password instead.
  for (Site& site : sites_)
    if (!valid(site)) site.logon = SiteLogon::AskPassword;
}

void TransferSites::load_secrets() {
  UniquePointer<database::IResultSet> rows;
  if (connection_.execute("SELECT site_id, kind, secret FROM secrets", &rows) != DbStatus::Ok || !rows) return;
  for (uint64_t r = 0; r < rows->row_count() && secrets_.count() < 2ull * kMaxSites; ++r) {
    int64_t id = 0, kind = 0;
    if (!rows->get_int(r, 0, &id) || id <= 0 || id > 0x7FFFFFFF || !rows->get_int(r, 1, &kind) || kind < 0 || kind >= static_cast<int64_t>(kSecretKindCount)) continue;
    const StringView hex = rows->text(r, 2);
    if (!find_site(static_cast<uint32_t>(id)) || find_secret(static_cast<uint32_t>(id), static_cast<SecretKind>(kind)) >= 0 || (hex.size() & 1) != 0 || hex.size() > 4 * kMaxSecretBytes) continue;
    Secret secret(allocator_);
    secret.site_id = static_cast<uint32_t>(id);
    secret.kind = static_cast<SecretKind>(kind);
    if (!secret.sealed.assign(hex) || !secrets_.push_back(util::move(secret))) continue;
  }
}

// Replaces the options row of a site.
bool TransferSites::write_options(const Site& site) {
  const DbParam gone[] = {DbParam::from_int(site.id)};
  const DbParam params[] = {DbParam::from_int(site.id), DbParam::from_text(site.key_file.view()), DbParam::from_int(site.active_mode), DbParam::from_int(site.connections),
                            DbParam::from_int(static_cast<int64_t>(site.proxy)), DbParam::from_text(site.proxy_host.view()), DbParam::from_int(site.proxy_port),
                            DbParam::from_text(site.proxy_user.view())};
  return run("DELETE FROM site_options WHERE site_id = ?", ArrayView<const DbParam>(gone, 1)) &&
         run("INSERT INTO site_options VALUES (?, ?, ?, ?, ?, ?, ?, ?)", ArrayView<const DbParam>(params, 8));
}

bool TransferSites::run(StringView sql, ArrayView<const DbParam> params) { return connection_.execute(sql, params, nullptr) == DbStatus::Ok; }

void TransferSites::load() {
  UniquePointer<database::IResultSet> rows;
  if (connection_.execute("SELECT site_id, name, protocol, host, port, logon, user_name, remote_folder, local_folder FROM sites ORDER BY site_id", &rows) != DbStatus::Ok || !rows) return;
  for (uint64_t r = 0; r < rows->row_count() && sites_.count() < kMaxSites; ++r) {
    int64_t id = 0, protocol = 0, port = 0, logon = 0;
    if (!rows->get_int(r, 0, &id) || id <= 0 || id > 0x7FFFFFFF) continue;
    rows->get_int(r, 2, &protocol);
    rows->get_int(r, 4, &port);
    rows->get_int(r, 5, &logon);
    if (protocol < 0 || protocol >= static_cast<int64_t>(kSiteProtocolCount) || logon < 0 || logon >= static_cast<int64_t>(kSiteLogonCount) || port < 0 || port > 65535) continue;   // (a damaged row)
    if (sites_.count() > 0 && sites_[sites_.count() - 1].id >= id) continue;   // (numbers are unique and ascending)
    Site site(allocator_);
    site.id = static_cast<uint32_t>(id);
    site.protocol = static_cast<SiteProtocol>(protocol);
    site.logon = static_cast<SiteLogon>(logon);
    site.port = static_cast<uint16_t>(port);
    if (!site.name.assign(rows->text(r, 1)) || !site.host.assign(rows->text(r, 3)) || !site.user.assign(rows->text(r, 6)) || !site.remote_folder.assign(rows->text(r, 7)) ||
        !site.local_folder.assign(rows->text(r, 8))) [[unlikely]] continue;
    // (the key file's name is in the options, which are read afterwards: load_options() has the last word on a site that needs one)
    const bool keyed = site.logon == SiteLogon::KeyFile;
    if (keyed && !site.key_file.assign("/-")) [[unlikely]] continue;
    const bool good = valid(site);
    site.key_file.clear();
    if (!good || name_taken(site.name.view(), 0) || !sites_.push_back(util::move(site))) continue;
    next_id_ = static_cast<uint32_t>(id) + 1;
  }
}

Site* TransferSites::find_site(uint32_t id) {
  for (Site& site : sites_)
    if (site.id == id) return &site;
  return nullptr;
}
const Site* TransferSites::find_site(uint32_t id) const {
  for (const Site& site : sites_)
    if (site.id == id) return &site;
  return nullptr;
}

bool TransferSites::name_taken(StringView name, uint32_t except) const {
  for (const Site& site : sites_)
    if (site.id != except && site.name.view().equals_ignore_case(name)) return true;
  return false;
}

uint32_t TransferSites::count() const {
  kernel::ScopedMutex lock(mutex_);
  return static_cast<uint32_t>(sites_.count());
}

uint64_t TransferSites::version() const {
  kernel::ScopedMutex lock(mutex_);
  return version_;
}

uint32_t TransferSites::add(const Site& site) {
  kernel::ScopedMutex lock(mutex_);
  if (!valid(site) || name_taken(site.name.view(), 0) || sites_.count() >= kMaxSites || next_id_ == 0x7FFFFFFF) return 0;
  Site copy(allocator_);
  if (!copy.assign(site)) [[unlikely]] return 0;
  copy.id = next_id_;
  const DbParam params[] = {DbParam::from_int(copy.id), DbParam::from_text(copy.name.view()), DbParam::from_int(static_cast<int64_t>(copy.protocol)), DbParam::from_text(copy.host.view()),
                            DbParam::from_int(copy.port), DbParam::from_int(static_cast<int64_t>(copy.logon)), DbParam::from_text(copy.user.view()),
                            DbParam::from_text(copy.remote_folder.view()), DbParam::from_text(copy.local_folder.view())};
  const bool transaction = connection_.begin() == DbStatus::Ok;
  const bool written = run("INSERT INTO sites VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?)", ArrayView<const DbParam>(params, 9)) && write_options(copy);
  if (!written || !sites_.push_back(util::move(copy))) [[unlikely]] {
    if (transaction) {
      connection_.rollback();
    } else {
      const DbParam gone[] = {DbParam::from_int(next_id_)};
      run("DELETE FROM sites WHERE site_id = ?", ArrayView<const DbParam>(gone, 1));
      run("DELETE FROM site_options WHERE site_id = ?", ArrayView<const DbParam>(gone, 1));
    }
    return 0;
  }
  if (transaction && connection_.commit() != DbStatus::Ok) [[unlikely]] {
    sites_.remove_at(sites_.count() - 1);
    return 0;
  }
  ++version_;
  return next_id_++;
}

bool TransferSites::update(const Site& site) {
  kernel::ScopedMutex lock(mutex_);
  Site* mine = find_site(site.id);
  if (!mine || !valid(site) || name_taken(site.name.view(), site.id)) return false;
  Site copy(allocator_);
  if (!copy.assign(site)) [[unlikely]] return false;
  const DbParam params[] = {DbParam::from_text(copy.name.view()), DbParam::from_int(static_cast<int64_t>(copy.protocol)), DbParam::from_text(copy.host.view()), DbParam::from_int(copy.port),
                            DbParam::from_int(static_cast<int64_t>(copy.logon)), DbParam::from_text(copy.user.view()), DbParam::from_text(copy.remote_folder.view()),
                            DbParam::from_text(copy.local_folder.view()), DbParam::from_int(copy.id)};
  const bool transaction = connection_.begin() == DbStatus::Ok;
  const bool written = run("UPDATE sites SET name = ?, protocol = ?, host = ?, port = ?, logon = ?, user_name = ?, remote_folder = ?, local_folder = ? WHERE site_id = ?",
                           ArrayView<const DbParam>(params, 9)) && write_options(copy);
  if (!written) {
    if (transaction) connection_.rollback();
    return false;
  }
  if (transaction && connection_.commit() != DbStatus::Ok) [[unlikely]] return false;
  *mine = util::move(copy);
  ++version_;
  return true;
}

bool TransferSites::remove(uint32_t id) {
  kernel::ScopedMutex lock(mutex_);
  for (uint64_t i = 0; i < sites_.count(); ++i) {
    if (sites_[i].id != id) continue;
    const DbParam params[] = {DbParam::from_int(id)};
    const bool transaction = connection_.begin() == DbStatus::Ok;
    const bool gone = run("DELETE FROM sites WHERE site_id = ?", ArrayView<const DbParam>(params, 1)) && run("DELETE FROM site_options WHERE site_id = ?", ArrayView<const DbParam>(params, 1)) &&
                      run("DELETE FROM secrets WHERE site_id = ?", ArrayView<const DbParam>(params, 1));
    if (!gone) {
      if (transaction) connection_.rollback();
      return false;
    }
    if (transaction && connection_.commit() != DbStatus::Ok) [[unlikely]] return false;
    for (uint64_t k = secrets_.count(); k-- > 0;)
      if (secrets_[k].site_id == id) secrets_.remove_at(k);
    sites_.remove_at(i);
    ++version_;
    return true;
  }
  return false;
}

bool TransferSites::get(uint32_t id, Site* out) const {
  kernel::ScopedMutex lock(mutex_);
  const Site* site = find_site(id);
  return site && out->assign(*site);
}

uint32_t TransferSites::find(StringView name) const {
  kernel::ScopedMutex lock(mutex_);
  for (const Site& site : sites_)
    if (site.name.view().equals_ignore_case(name)) return site.id;
  return 0;
}

void TransferSites::sites(List<Site>* out) const {
  kernel::ScopedMutex lock(mutex_);
  const uint64_t base = out->count();
  for (const Site& site : sites_) {
    Site copy(allocator_);
    if (!copy.assign(site)) [[unlikely]] continue;
    uint64_t at = base;   // (insertion sort by name: there are few sites)
    while (at < out->count() && compare_names((*out)[at].name.view(), copy.name.view()) <= 0) ++at;
    out->insert(at, util::move(copy));
  }
}

// PBKDF2 (RFC 8018 5.2) with HMAC-SHA-256, one block of output: 32 bytes.
void TransferSites::pbkdf2_sha256(ConstByteView password, ConstByteView salt, uint32_t rounds, uint8_t* out) {
  uint8_t first[64 + 4];
  const uint64_t salt_bytes = salt.size() < 64 ? salt.size() : 64;
  ByteView(first, sizeof first).first(salt_bytes).copy_from(salt.first(salt_bytes));
  first[salt_bytes] = 0;
  first[salt_bytes + 1] = 0;
  first[salt_bytes + 2] = 0;
  first[salt_bytes + 3] = 1;
  uint8_t u[32], next[32];
  crypto::hmac(crypto::HashKind::Sha256, password, ConstByteView(first, salt_bytes + 4), u);
  ByteView(out, 32).copy_from(ConstByteView(u, 32));
  for (uint32_t round = 1; round < rounds; ++round) {
    crypto::hmac(crypto::HashKind::Sha256, password, ConstByteView(u, 32), next);
    for (uint32_t i = 0; i < 32; ++i) {
      u[i] = next[i];
      out[i] ^= next[i];
    }
  }
  wipe(ByteView(u, sizeof u));
  wipe(ByteView(next, sizeof next));
}

// --- settings

bool TransferSites::text_setting(StringView name, String* out) const {
  const DbParam params[] = {DbParam::from_text(name)};
  UniquePointer<database::IResultSet> rows;
  if (connection_.execute("SELECT value FROM settings WHERE name = ?", ArrayView<const DbParam>(params, 1), &rows) != DbStatus::Ok || !rows || rows->row_count() == 0) return false;
  return out->assign(rows->text(0, 0));
}

bool TransferSites::set_text_setting(StringView name, StringView value) {
  const DbParam gone[] = {DbParam::from_text(name)};
  const DbParam params[] = {DbParam::from_text(name), DbParam::from_text(value)};
  return run("DELETE FROM settings WHERE name = ?", ArrayView<const DbParam>(gone, 1)) && run("INSERT INTO settings VALUES (?, ?)", ArrayView<const DbParam>(params, 2));
}

int64_t TransferSites::setting(StringView name, int64_t fallback) const {
  kernel::ScopedMutex lock(mutex_);
  String text(allocator_);
  if (!text_setting(name, &text) || text.empty()) return fallback;
  StringView digits = text.view();
  const bool negative = digits.starts_with('-');
  if (negative) digits = digits.substr(1);
  uint64_t value = 0;
  if (digits.empty() || digits.size() > 18 || !digits.parse_uint(&value)) return fallback;
  return negative ? -static_cast<int64_t>(value) : static_cast<int64_t>(value);
}

bool TransferSites::set_setting(StringView name, int64_t value) {
  kernel::ScopedMutex lock(mutex_);
  String text(allocator_);
  if (value < 0 && !text.push_back('-')) [[unlikely]] return false;
  if (!text.append_uint(value < 0 ? 0 - static_cast<uint64_t>(value) : static_cast<uint64_t>(value))) [[unlikely]] return false;
  return set_text_setting(name, text.view());
}

bool TransferSites::text(StringView name, String* out) const {
  kernel::ScopedMutex lock(mutex_);
  return text_setting(name, out);
}

bool TransferSites::set_text(StringView name, StringView value) {
  kernel::ScopedMutex lock(mutex_);
  return set_text_setting(name, value);
}

// --- the vault

void TransferSites::set_random(crypto::IRandom* random) {
  kernel::ScopedMutex lock(mutex_);
  random_ = random;
}

void TransferSites::set_vault_rounds(uint32_t rounds) {
  kernel::ScopedMutex lock(mutex_);
  vault_rounds_ = rounds ? rounds : 1;
}

int64_t TransferSites::find_secret(uint32_t site_id, SecretKind kind) const {
  for (uint64_t i = 0; i < secrets_.count(); ++i)
    if (secrets_[i].site_id == site_id && secrets_[i].kind == kind) return static_cast<int64_t>(i);
  return -1;
}

bool TransferSites::derive_key(StringView master, ConstByteView salt, uint32_t rounds, uint8_t* key) const {
  if (master.empty() || salt.size() != kVaultSaltBytes || rounds == 0) return false;
  pbkdf2_sha256(master.bytes(), salt, rounds, key);
  return true;
}

// hex(nonce | AES-256-GCM(length (2 bytes, little-endian) | plain | zeros up to a multiple of kSecretBlock) | tag)
bool TransferSites::seal(const uint8_t* key, uint32_t site_id, SecretKind kind, StringView plain, String* hex) const {
  hex->clear();
  if (!random_ || plain.size() > kMaxSecretBytes) return false;
  const uint64_t padded = (2 + plain.size() + kSecretBlock - 1) / kSecretBlock * kSecretBlock;
  ByteBuffer sealed(allocator_);
  if (!sealed.put_zeros(crypto::kAeadNonceSize + padded + crypto::kAeadTagSize)) [[unlikely]] return false;
  ByteView all = sealed.writable_view();
  if (!random_->fill(all.first(crypto::kAeadNonceSize))) [[unlikely]] return false;
  ByteView data = all.subview(crypto::kAeadNonceSize, padded);
  data[0] = static_cast<uint8_t>(plain.size() & 0xFF);
  data[1] = static_cast<uint8_t>(plain.size() >> 8);
  data.subview(2, plain.size()).copy_from(plain.bytes());
  const uint8_t aad[5] = {static_cast<uint8_t>(site_id), static_cast<uint8_t>(site_id >> 8), static_cast<uint8_t>(site_id >> 16), static_cast<uint8_t>(site_id >> 24), static_cast<uint8_t>(kind)};
  crypto::AesGcm gcm;
  if (!gcm.set_key(ConstByteView(key, kVaultKeyBytes))) [[unlikely]] return false;
  gcm.seal(all.data(), ConstByteView(aad, sizeof aad), data, all.subview(crypto::kAeadNonceSize + padded, crypto::kAeadTagSize).data());
  return hex_encode(sealed.view(), hex);
}

bool TransferSites::open(const uint8_t* key, uint32_t site_id, SecretKind kind, StringView hex, String* out) const {
  out->clear();
  ByteBuffer sealed(allocator_);
  if (!hex_decode(hex, &sealed)) return false;
  const uint64_t overhead = crypto::kAeadNonceSize + crypto::kAeadTagSize;
  if (sealed.size() < overhead + kSecretBlock || (sealed.size() - overhead) % kSecretBlock != 0) return false;
  const uint64_t padded = sealed.size() - overhead;
  ByteView all = sealed.writable_view();
  ByteView data = all.subview(crypto::kAeadNonceSize, padded);
  const uint8_t aad[5] = {static_cast<uint8_t>(site_id), static_cast<uint8_t>(site_id >> 8), static_cast<uint8_t>(site_id >> 16), static_cast<uint8_t>(site_id >> 24), static_cast<uint8_t>(kind)};
  crypto::AesGcm gcm;
  if (!gcm.set_key(ConstByteView(key, kVaultKeyBytes))) [[unlikely]] return false;
  if (!gcm.open(all.data(), ConstByteView(aad, sizeof aad), data, all.subview(crypto::kAeadNonceSize + padded, crypto::kAeadTagSize).data())) return false;
  const uint64_t length = data[0] | (static_cast<uint64_t>(data[1]) << 8);
  const bool good = length <= padded - 2 && out->assign(StringView(ConstByteView(data).subview(2, length <= padded - 2 ? length : 0)));
  wipe(data);
  return good;
}

bool TransferSites::write_secret(uint32_t site_id, SecretKind kind, StringView hex) {
  const DbParam gone[] = {DbParam::from_int(site_id), DbParam::from_int(static_cast<int64_t>(kind))};
  const DbParam params[] = {DbParam::from_int(site_id), DbParam::from_int(static_cast<int64_t>(kind)), DbParam::from_text(hex)};
  return run("DELETE FROM secrets WHERE site_id = ? AND kind = ?", ArrayView<const DbParam>(gone, 2)) && run("INSERT INTO secrets VALUES (?, ?, ?)", ArrayView<const DbParam>(params, 3));
}

// Whether `master` is the master password; *key gets the vault's key then.
bool TransferSites::check_master(StringView master, uint8_t* key) const {
  String salt_hex(allocator_), check_hex(allocator_), rounds_text(allocator_), opened(allocator_);
  ByteBuffer salt(allocator_);
  uint64_t rounds = 0;
  if (!text_setting(kVaultSalt, &salt_hex) || !text_setting(kVaultCheck, &check_hex) || !text_setting(kVaultRoundsName, &rounds_text)) return false;
  if (!rounds_text.view().parse_uint(&rounds) || rounds == 0 || rounds > 100000000 || !hex_decode(salt_hex.view(), &salt)) return false;
  uint8_t candidate[kVaultKeyBytes];
  if (!derive_key(master, salt.view(), static_cast<uint32_t>(rounds), candidate)) return false;
  // (the tag of the sealed constant is what tells a right key from a wrong one, compared in constant time by AES-GCM's open)
  const bool right = open(candidate, kCheckSite, SecretKind::Password, check_hex.view(), &opened) && opened.view().equals(kVaultCheckText);
  if (right) ByteView(key, kVaultKeyBytes).copy_from(ConstByteView(candidate, kVaultKeyBytes));
  wipe(ByteView(candidate, sizeof candidate));
  return right;
}

bool TransferSites::has_master() const {
  kernel::ScopedMutex lock(mutex_);
  String check(allocator_);
  return text_setting(kVaultCheck, &check) && !check.empty();
}

bool TransferSites::unlocked() const {
  kernel::ScopedMutex lock(mutex_);
  return unlocked_;
}

bool TransferSites::unlock(StringView master) {
  kernel::ScopedMutex lock(mutex_);
  uint8_t key[kVaultKeyBytes];
  if (!check_master(master, key)) return false;
  ByteView(key_, kVaultKeyBytes).copy_from(ConstByteView(key, kVaultKeyBytes));
  wipe(ByteView(key, sizeof key));
  unlocked_ = true;
  return true;
}

void TransferSites::lock() {
  kernel::ScopedMutex lock(mutex_);
  wipe(ByteView(key_, kVaultKeyBytes));
  unlocked_ = false;
}

bool TransferSites::set_master(StringView current, StringView fresh) {
  kernel::ScopedMutex lock(mutex_);
  if (!random_ || fresh.empty() || fresh.size() > kMaxSecretBytes) return false;
  String existing(allocator_);
  const bool had = text_setting(kVaultCheck, &existing) && !existing.empty();
  uint8_t old_key[kVaultKeyBytes] = {}, new_key[kVaultKeyBytes] = {};
  if (had && !check_master(current, old_key)) return false;
  uint8_t salt[kVaultSaltBytes];
  if (!random_->fill(ByteView(salt, sizeof salt)) || !derive_key(fresh, ConstByteView(salt, sizeof salt), vault_rounds_, new_key)) [[unlikely]] return false;

  // Everything is sealed again in memory first; the database changes in one transaction, and memory follows only when that is done.
  List<Secret> again(allocator_);
  bool good = true;
  for (const Secret& secret : secrets_) {
    String plain(allocator_);
    Secret next(allocator_);
    next.site_id = secret.site_id;
    next.kind = secret.kind;
    // (one that does not open - the file was damaged - is dropped: it could not have been used anyway)
    if (!had || !open(old_key, secret.site_id, secret.kind, secret.sealed.view(), &plain)) continue;
    good = good && seal(new_key, secret.site_id, secret.kind, plain.view(), &next.sealed) && again.push_back(util::move(next));
  }
  String salt_hex(allocator_), check_hex(allocator_), rounds(allocator_);
  good = good && seal(new_key, kCheckSite, SecretKind::Password, kVaultCheckText, &check_hex) && hex_encode(ConstByteView(salt, sizeof salt), &salt_hex) && rounds.append_uint(vault_rounds_);
  if (good) {
    const bool transaction = connection_.begin() == DbStatus::Ok;
    good = set_text_setting(kVaultSalt, salt_hex.view()) && set_text_setting(kVaultRoundsName, rounds.view()) && set_text_setting(kVaultCheck, check_hex.view()) &&
           run("DELETE FROM secrets", ArrayView<const DbParam>());
    for (uint64_t i = 0; good && i < again.count(); ++i) good = write_secret(again[i].site_id, again[i].kind, again[i].sealed.view());
    if (transaction) good = (good ? connection_.commit() : connection_.rollback()) == DbStatus::Ok && good;
  }
  if (good) {
    secrets_.clear();
    for (Secret& secret : again) (void)secrets_.push_back(util::move(secret));   // (one that does not fit is in the file: the next start has it)
    ByteView(key_, kVaultKeyBytes).copy_from(ConstByteView(new_key, kVaultKeyBytes));
    unlocked_ = true;
  }
  wipe(ByteView(old_key, sizeof old_key));
  wipe(ByteView(new_key, sizeof new_key));
  return good;
}

bool TransferSites::reset_vault() {
  kernel::ScopedMutex lock(mutex_);
  const bool transaction = connection_.begin() == DbStatus::Ok;
  const DbParam names[3][1] = {{DbParam::from_text(kVaultSalt)}, {DbParam::from_text(kVaultRoundsName)}, {DbParam::from_text(kVaultCheck)}};
  bool good = run("DELETE FROM secrets", ArrayView<const DbParam>());
  for (const auto& name : names) good = good && run("DELETE FROM settings WHERE name = ?", ArrayView<const DbParam>(name, 1));
  if (transaction) good = (good ? connection_.commit() : connection_.rollback()) == DbStatus::Ok && good;
  if (!good) return false;
  secrets_.clear();
  wipe(ByteView(key_, kVaultKeyBytes));
  unlocked_ = false;
  ++version_;
  return true;
}

bool TransferSites::has_secret(uint32_t site_id, SecretKind kind) const {
  kernel::ScopedMutex lock(mutex_);
  return find_secret(site_id, kind) >= 0;
}

bool TransferSites::store_secret(uint32_t site_id, SecretKind kind, StringView secret) {
  kernel::ScopedMutex lock(mutex_);
  if (!unlocked_ || !find_site(site_id) || static_cast<uint8_t>(kind) >= kSecretKindCount) return false;
  Secret next(allocator_);
  next.site_id = site_id;
  next.kind = kind;
  if (!seal(key_, site_id, kind, secret, &next.sealed) || !write_secret(site_id, kind, next.sealed.view())) return false;
  const int64_t index = find_secret(site_id, kind);
  if (index >= 0) secrets_[static_cast<uint64_t>(index)] = util::move(next);
  else if (!secrets_.push_back(util::move(next))) [[unlikely]] return false;   // (it is in the file: the next start has it)
  return true;
}

bool TransferSites::secret(uint32_t site_id, SecretKind kind, String* out) const {
  kernel::ScopedMutex lock(mutex_);
  const int64_t index = find_secret(site_id, kind);
  return unlocked_ && index >= 0 && open(key_, site_id, kind, secrets_[static_cast<uint64_t>(index)].sealed.view(), out);
}

bool TransferSites::forget_secret(uint32_t site_id, SecretKind kind) {
  kernel::ScopedMutex lock(mutex_);
  const int64_t index = find_secret(site_id, kind);
  if (index < 0) return true;
  const DbParam gone[] = {DbParam::from_int(site_id), DbParam::from_int(static_cast<int64_t>(kind))};
  if (!run("DELETE FROM secrets WHERE site_id = ? AND kind = ?", ArrayView<const DbParam>(gone, 2))) return false;
  secrets_.remove_at(static_cast<uint64_t>(index));
  return true;
}

// --- known hosts

uint32_t TransferSites::known_host_count() const {
  kernel::ScopedMutex lock(mutex_);
  UniquePointer<database::IResultSet> rows;
  if (connection_.execute("SELECT host_key FROM known_hosts", &rows) != DbStatus::Ok || !rows) return 0;
  return static_cast<uint32_t>(rows->row_count());
}

void TransferSites::load_known_hosts(network::HostTrust& trust) const {
  kernel::ScopedMutex lock(mutex_);
  UniquePointer<database::IResultSet> rows;
  if (connection_.execute("SELECT host_key, fingerprint FROM known_hosts", &rows) != DbStatus::Ok || !rows) return;
  for (uint64_t r = 0; r < rows->row_count() && r < kMaxKnownHosts; ++r) {
    const StringView key = rows->text(r, 0), hex = rows->text(r, 1);
    uint8_t fingerprint[network::HostTrust::kFingerprintSize];
    if (key.empty() || key.size() > 300 || has_control(key) || hex.size() != 2 * sizeof fingerprint) continue;   // (a damaged row)
    bool good = true;
    for (uint64_t i = 0; i < sizeof fingerprint; ++i) {
      const int high = hex_value(hex[2 * i]), low = hex_value(hex[2 * i + 1]);
      good &= (high >= 0) & (low >= 0);
      fingerprint[i] = static_cast<uint8_t>((high < 0 ? 0 : high) * 16 + (low < 0 ? 0 : low));
    }
    if (good && !trust.restore(key, fingerprint)) [[unlikely]] return;   // (out of memory: the rest are asked about again)
  }
}

bool TransferSites::save_known_hosts(const network::HostTrust& trust) {
  kernel::ScopedMutex lock(mutex_);
  if (!run("DELETE FROM known_hosts", ArrayView<const DbParam>())) return false;
  bool saved = true;
  uint32_t count = 0;
  trust.for_each_trusted([&](StringView key, const uint8_t* fingerprint) {
    if (count >= kMaxKnownHosts) return;
    char hex[2 * network::HostTrust::kFingerprintSize];
    for (uint32_t i = 0; i < network::HostTrust::kFingerprintSize; ++i) {
      hex[2 * i] = kHex[fingerprint[i] >> 4];
      hex[2 * i + 1] = kHex[fingerprint[i] & 15];
    }
    const DbParam params[] = {DbParam::from_text(key), DbParam::from_text(StringView(hex, sizeof hex))};
    saved &= run("INSERT INTO known_hosts VALUES (?, ?)", ArrayView<const DbParam>(params, 2));
    ++count;
  });
  return saved;
}

}  // namespace desktop
