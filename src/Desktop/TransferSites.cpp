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
  static const char* const kNames[kSiteLogonCount] = {"Anonymous", "Ask for the password"};
  const uint8_t index = static_cast<uint8_t>(logon);
  return index < kSiteLogonCount ? kNames[index] : "";
}

bool Site::assign(const Site& other) {
  id = other.id;
  protocol = other.protocol;
  logon = other.logon;
  port = other.port;
  return name.assign(other.name.view()) && host.assign(other.host.view()) && user.assign(other.user.view()) && remote_folder.assign(other.remote_folder.view()) &&
         local_folder.assign(other.local_folder.view());
}

// --- what a site may be

bool TransferSites::valid_host(StringView host) {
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

bool TransferSites::valid(const Site& site) {
  const StringView name = site.name.view();
  return !name.trimmed().empty() && name.size() <= kMaxNameBytes && !has_control(name) && static_cast<uint8_t>(site.protocol) < kSiteProtocolCount &&
         static_cast<uint8_t>(site.logon) < kSiteLogonCount && valid_host(site.host.view()) && valid_user(site.user.view()) && valid_folder(site.remote_folder.view()) &&
         valid_folder(site.local_folder.view()) && (site.logon == SiteLogon::Anonymous || !site.user.empty());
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
  const uint64_t colon = text.rfind(':');
  if (colon != StringView::npos) {
    if (!parse_port(text.substr(colon + 1), &port)) return false;
    text = text.first(colon);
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
  if (!out->assign(site.host.view())) [[unlikely]] return false;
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
  if (!out->append(site.host.view())) [[unlikely]] return false;
  return site.port == 0 || site.port == site_default_port(site.protocol) || (out->push_back(':') && out->append_uint(site.port));
}

// --- the store

TransferSites::TransferSites(allocators::IAllocator& allocator, filesystem::IFileSystem* files)
    : allocator_(allocator), database_(allocator, files, filesystem::layout::kFileTransferDatabase), connection_(allocator, database_), sites_(allocator) {
  database_.open();   // (memory only if the file cannot be used: the sites still work for this session)
  const bool sites = run("CREATE TABLE IF NOT EXISTS sites (site_id INTEGER PRIMARY KEY, name TEXT NOT NULL, protocol INTEGER, host TEXT NOT NULL, port INTEGER, logon INTEGER, "
                         "user_name TEXT, remote_folder TEXT, local_folder TEXT)", ArrayView<const DbParam>());
  run("CREATE TABLE IF NOT EXISTS known_hosts (host_key TEXT NOT NULL, fingerprint TEXT NOT NULL)", ArrayView<const DbParam>());
  if (sites) load();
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
    if (!valid(site) || name_taken(site.name.view(), 0) || !sites_.push_back(util::move(site))) continue;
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
  if (!run("INSERT INTO sites VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?)", ArrayView<const DbParam>(params, 9))) return 0;
  if (!sites_.push_back(util::move(copy))) [[unlikely]] {
    const DbParam gone[] = {DbParam::from_int(next_id_)};
    run("DELETE FROM sites WHERE site_id = ?", ArrayView<const DbParam>(gone, 1));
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
  if (!run("UPDATE sites SET name = ?, protocol = ?, host = ?, port = ?, logon = ?, user_name = ?, remote_folder = ?, local_folder = ? WHERE site_id = ?", ArrayView<const DbParam>(params, 9)))
    return false;
  *mine = util::move(copy);
  ++version_;
  return true;
}

bool TransferSites::remove(uint32_t id) {
  kernel::ScopedMutex lock(mutex_);
  for (uint64_t i = 0; i < sites_.count(); ++i) {
    if (sites_[i].id != id) continue;
    const DbParam params[] = {DbParam::from_int(id)};
    if (!run("DELETE FROM sites WHERE site_id = ?", ArrayView<const DbParam>(params, 1))) return false;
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
