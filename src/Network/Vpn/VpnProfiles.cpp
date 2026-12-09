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

#include "Network/Vpn/VpnProfiles.hpp"
#include "Crypto/Aead.hpp"
#include "Crypto/Crypto.hpp"
#include "Crypto/Kdf.hpp"
#include "FileSystem/SystemLayout.hpp"
#include "Utility/Move.hpp"

namespace network::vpn {

using database::DbParam;
using database::DbStatus;

namespace {

constexpr const char* kHex = "0123456789abcdef";
constexpr const char* kVaultSalt = "vault_salt";
constexpr const char* kVaultRoundsName = "vault_rounds";
constexpr const char* kVaultCheck = "vault_check";
constexpr const char* kVaultCheckText = "TheoryCraftOS VPN vault";
constexpr const char* kVaultCheckName = "vault";   // (with profile 0, which no profile has: the check cannot stand in for a secret)
constexpr uint64_t kSecretBlock = 64;              // sealed secrets are padded to a multiple of this

char lower(char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : c; }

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

void wipe(ByteView bytes) {
  volatile uint8_t* p = bytes.data();
  for (uint64_t i = 0; i < bytes.size(); ++i) p[i] = 0;
}

// What is authenticated with a sealed secret: the profile's number and the secret's name (at most VpnSettings::kMaxKeyBytes).
uint32_t secret_aad(uint32_t profile_id, StringView name, uint8_t (&aad)[4 + 1 + VpnSettings::kMaxKeyBytes]) {
  aad[0] = static_cast<uint8_t>(profile_id);
  aad[1] = static_cast<uint8_t>(profile_id >> 8);
  aad[2] = static_cast<uint8_t>(profile_id >> 16);
  aad[3] = static_cast<uint8_t>(profile_id >> 24);
  const uint64_t n = name.size() < VpnSettings::kMaxKeyBytes ? name.size() : VpnSettings::kMaxKeyBytes;
  aad[4] = static_cast<uint8_t>(n);
  ByteView(aad).subview(5, n).copy_from(name.bytes().first(n));
  return static_cast<uint32_t>(5 + n);
}

}  // namespace

VpnProfiles::VpnProfiles(allocators::IAllocator& allocator, filesystem::IFileSystem* files) : VpnProfiles(allocator, files, filesystem::layout::kVpnDatabase) {}

VpnProfiles::VpnProfiles(allocators::IAllocator& allocator, filesystem::IFileSystem* files, StringView path)
    : allocator_(allocator), database_(allocator, files, path), connection_(allocator, database_), profiles_(allocator), secrets_(allocator) {
  open_database();
}

void VpnProfiles::open_database() {
  database_.open();   // (memory only if the file cannot be used: the profiles still work for this session)
  const bool profiles = run("CREATE TABLE IF NOT EXISTS profiles (profile_id INTEGER PRIMARY KEY, name TEXT NOT NULL, protocol TEXT NOT NULL, server TEXT NOT NULL, "
                            "port INTEGER, settings TEXT)", ArrayView<const DbParam>());
  const bool secrets = run("CREATE TABLE IF NOT EXISTS secrets (profile_id INTEGER, name TEXT NOT NULL, secret TEXT NOT NULL)", ArrayView<const DbParam>());
  run("CREATE TABLE IF NOT EXISTS settings (name TEXT NOT NULL, value TEXT NOT NULL)", ArrayView<const DbParam>());
  run("CREATE TABLE IF NOT EXISTS known_servers (server_key TEXT NOT NULL, fingerprint TEXT NOT NULL)", ArrayView<const DbParam>());
  if (profiles) load();
  if (profiles && secrets) load_secrets();
}

bool VpnProfiles::run(StringView sql, ArrayView<const DbParam> params) { return connection_.execute(sql, params, nullptr) == DbStatus::Ok; }

void VpnProfiles::load() {
  UniquePointer<database::IResultSet> rows;
  if (connection_.execute("SELECT profile_id, name, protocol, server, port, settings FROM profiles ORDER BY profile_id", &rows) != DbStatus::Ok || !rows) return;
  for (uint64_t r = 0; r < rows->row_count() && profiles_.count() < kMaxProfiles; ++r) {
    int64_t id = 0, port = 0;
    if (!rows->get_int(r, 0, &id) || id <= 0 || id > 0x7FFFFFFF) continue;
    rows->get_int(r, 4, &port);
    VpnProtocol protocol;
    if (port < 0 || port > 65535 || !parse_protocol(rows->text(r, 2), &protocol)) continue;   // (a damaged row)
    if (profiles_.count() > 0 && profiles_[profiles_.count() - 1]->id >= id) continue;
    UniquePointer<VpnProfile> profile = UniquePointer<VpnProfile>::make(allocator_, allocator_);
    if (!profile) [[unlikely]] return;
    profile->id = static_cast<uint32_t>(id);
    profile->protocol = protocol;
    profile->port = static_cast<uint16_t>(port);
    if (!profile->name.assign(rows->text(r, 1)) || !profile->server.assign(rows->text(r, 3)) || !profile->settings.parse(rows->text(r, 5))) continue;
    if (!valid_profile(*profile, nullptr) || name_taken(profile->name.view(), 0)) continue;
    next_id_ = profile->id + 1;
    if (!profiles_.push_back(util::move(profile))) [[unlikely]] return;
  }
}

void VpnProfiles::load_secrets() {
  UniquePointer<database::IResultSet> rows;
  if (connection_.execute("SELECT profile_id, name, secret FROM secrets", &rows) != DbStatus::Ok || !rows) return;
  for (uint64_t r = 0; r < rows->row_count() && secrets_.count() < 16ull * kMaxProfiles; ++r) {
    int64_t id = 0;
    if (!rows->get_int(r, 0, &id) || id <= 0 || id > 0x7FFFFFFF) continue;
    const StringView name = rows->text(r, 1), hex = rows->text(r, 2);
    if (!VpnSettings::valid_key(name) || !find_profile(static_cast<uint32_t>(id)) || find_secret(static_cast<uint32_t>(id), name) >= 0 || (hex.size() & 1) != 0 ||
        hex.size() > 4ull * kMaxSecretBytes)
      continue;
    Secret secret(allocator_);
    secret.profile_id = static_cast<uint32_t>(id);
    if (!secret.name.assign(name) || !secret.sealed.assign(hex) || !secrets_.push_back(util::move(secret))) [[unlikely]] continue;
  }
}

VpnProfile* VpnProfiles::find_profile(uint32_t id) {
  for (UniquePointer<VpnProfile>& profile : profiles_)
    if (profile->id == id) return profile.get();
  return nullptr;
}

const VpnProfile* VpnProfiles::find_profile(uint32_t id) const {
  for (const UniquePointer<VpnProfile>& profile : profiles_)
    if (profile->id == id) return profile.get();
  return nullptr;
}

bool VpnProfiles::name_taken(StringView name, uint32_t except) const {
  for (const UniquePointer<VpnProfile>& profile : profiles_)
    if (profile->id != except && profile->name.view().trimmed().equals_ignore_case(name.trimmed())) return true;
  return false;
}

uint32_t VpnProfiles::count() const {
  kernel::ScopedMutex lock(mutex_);
  return static_cast<uint32_t>(profiles_.count());
}

uint64_t VpnProfiles::version() const {
  kernel::ScopedMutex lock(mutex_);
  return version_;
}

bool VpnProfiles::write_profile(const VpnProfile& profile, bool replace) {
  String settings(allocator_);
  if (!profile.settings.serialize(&settings)) [[unlikely]] return false;
  if (replace) {
    const DbParam gone[] = {DbParam::from_int(profile.id)};
    if (!run("DELETE FROM profiles WHERE profile_id = ?", ArrayView<const DbParam>(gone, 1))) [[unlikely]] return false;
  }
  const DbParam params[] = {DbParam::from_int(profile.id), DbParam::from_text(profile.name.view()), DbParam::from_text(protocol_key(profile.protocol)),
                            DbParam::from_text(profile.server.view()), DbParam::from_int(profile.port), DbParam::from_text(settings.view())};
  return run("INSERT INTO profiles VALUES (?, ?, ?, ?, ?, ?)", ArrayView<const DbParam>(params, 6));
}

uint32_t VpnProfiles::add(const VpnProfile& profile, const char** why) {
  kernel::ScopedMutex lock(mutex_);
  if (!valid_profile(profile, why)) return 0;
  if (name_taken(profile.name.view(), 0)) {
    if (why) *why = "Another connection already has this name.";
    return 0;
  }
  if (profiles_.count() >= kMaxProfiles || next_id_ >= 0x7FFFFFFF) {
    if (why) *why = "There are too many connections.";
    return 0;
  }
  UniquePointer<VpnProfile> copy = UniquePointer<VpnProfile>::make(allocator_, allocator_);
  if (!copy || !copy->assign(profile)) [[unlikely]] {
    if (why) *why = "Out of memory.";
    return 0;
  }
  copy->id = next_id_;
  if (!write_profile(*copy, false)) [[unlikely]] {
    if (why) *why = "The connection could not be saved.";
    return 0;
  }
  const uint32_t id = copy->id;
  if (!profiles_.push_back(util::move(copy))) [[unlikely]] {
    const DbParam gone[] = {DbParam::from_int(id)};
    run("DELETE FROM profiles WHERE profile_id = ?", ArrayView<const DbParam>(gone, 1));
    if (why) *why = "Out of memory.";
    return 0;
  }
  ++next_id_;
  ++version_;
  return id;
}

bool VpnProfiles::update(const VpnProfile& profile, const char** why) {
  kernel::ScopedMutex lock(mutex_);
  VpnProfile* mine = find_profile(profile.id);
  if (!mine) {
    if (why) *why = "The connection no longer exists.";
    return false;
  }
  if (!valid_profile(profile, why)) return false;
  if (name_taken(profile.name.view(), profile.id)) {
    if (why) *why = "Another connection already has this name.";
    return false;
  }
  UniquePointer<VpnProfile> copy = UniquePointer<VpnProfile>::make(allocator_, allocator_);
  if (!copy || !copy->assign(profile)) [[unlikely]] {
    if (why) *why = "Out of memory.";
    return false;
  }
  const bool transaction = connection_.begin() == DbStatus::Ok;
  bool good = write_profile(*copy, true);
  if (transaction) good = (good ? connection_.commit() : connection_.rollback()) == DbStatus::Ok && good;
  if (!good) [[unlikely]] {
    if (why) *why = "The connection could not be saved.";
    return false;
  }
  for (UniquePointer<VpnProfile>& p : profiles_)
    if (p->id == profile.id) p = util::move(copy);
  ++version_;
  return true;
}

bool VpnProfiles::remove(uint32_t id) {
  kernel::ScopedMutex lock(mutex_);
  if (!find_profile(id)) return false;
  const DbParam gone[] = {DbParam::from_int(id)};
  const bool transaction = connection_.begin() == DbStatus::Ok;
  bool good = run("DELETE FROM profiles WHERE profile_id = ?", ArrayView<const DbParam>(gone, 1)) && run("DELETE FROM secrets WHERE profile_id = ?", ArrayView<const DbParam>(gone, 1));
  if (transaction) good = (good ? connection_.commit() : connection_.rollback()) == DbStatus::Ok && good;
  if (!good) [[unlikely]] return false;
  for (uint64_t i = 0; i < profiles_.count(); ++i)
    if (profiles_[i]->id == id) {
      profiles_.remove_at(i);
      break;
    }
  for (uint64_t i = secrets_.count(); i-- > 0;)
    if (secrets_[i].profile_id == id) secrets_.remove_at(i);
  ++version_;
  return true;
}

bool VpnProfiles::get(uint32_t id, VpnProfile* out) const {
  kernel::ScopedMutex lock(mutex_);
  const VpnProfile* mine = find_profile(id);
  return mine && out->assign(*mine);
}

bool VpnProfiles::summary(uint32_t id, String* name, VpnProtocol* protocol) const {
  kernel::ScopedMutex lock(mutex_);
  const VpnProfile* mine = find_profile(id);
  if (!mine) return false;
  if (protocol) *protocol = mine->protocol;
  return !name || name->assign(mine->name.view());
}

uint32_t VpnProfiles::find(StringView name) const {
  kernel::ScopedMutex lock(mutex_);
  for (const UniquePointer<VpnProfile>& profile : profiles_)
    if (profile->name.view().trimmed().equals_ignore_case(name.trimmed())) return profile->id;
  return 0;
}

void VpnProfiles::ids(List<uint32_t>* out) const {
  kernel::ScopedMutex lock(mutex_);
  const uint64_t base = out->count();
  for (const UniquePointer<VpnProfile>& profile : profiles_) {
    uint64_t at = base;   // (insertion sort by name: there are few)
    while (at < out->count()) {
      const VpnProfile* there = find_profile((*out)[at]);
      if (!there || compare_names(there->name.view(), profile->name.view()) > 0) break;
      ++at;
    }
    if (!out->insert(at, profile->id)) [[unlikely]] return;
  }
}

bool VpnProfiles::unique_name(StringView base, String* out) const {
  kernel::ScopedMutex lock(mutex_);
  base = base.trimmed();
  if (base.empty()) base = "VPN";
  for (uint32_t n = 1; n < 1000; ++n) {
    if (!out->assign(base)) [[unlikely]] return false;
    if (n > 1 && (!out->push_back(' ') || !out->append_uint(n))) [[unlikely]] return false;
    if (out->size() <= VpnProfile::kMaxNameBytes && !name_taken(out->view(), 0)) return true;
  }
  return false;
}

void VpnProfiles::auto_connect_ids(List<uint32_t>* out) const {
  kernel::ScopedMutex lock(mutex_);
  for (const UniquePointer<VpnProfile>& profile : profiles_)
    if (profile->settings.get_bool(keys::kAutoConnect, false) && !out->push_back(profile->id)) [[unlikely]] return;
}

// --- settings

bool VpnProfiles::text_setting(StringView name, String* out) const {
  const DbParam params[] = {DbParam::from_text(name)};
  UniquePointer<database::IResultSet> rows;
  if (connection_.execute("SELECT value FROM settings WHERE name = ?", ArrayView<const DbParam>(params, 1), &rows) != DbStatus::Ok || !rows || rows->row_count() == 0) return false;
  return out->assign(rows->text(0, 0));
}

bool VpnProfiles::set_text_setting(StringView name, StringView value) {
  const DbParam gone[] = {DbParam::from_text(name)};
  const DbParam params[] = {DbParam::from_text(name), DbParam::from_text(value)};
  return run("DELETE FROM settings WHERE name = ?", ArrayView<const DbParam>(gone, 1)) && run("INSERT INTO settings VALUES (?, ?)", ArrayView<const DbParam>(params, 2));
}

bool VpnProfiles::text(StringView name, String* out) const {
  kernel::ScopedMutex lock(mutex_);
  return text_setting(name, out);
}

bool VpnProfiles::set_text(StringView name, StringView value) {
  kernel::ScopedMutex lock(mutex_);
  return set_text_setting(name, value);
}

// --- known servers

void VpnProfiles::load_known_servers(network::HostTrust& trust) const {
  kernel::ScopedMutex lock(mutex_);
  UniquePointer<database::IResultSet> rows;
  if (connection_.execute("SELECT server_key, fingerprint FROM known_servers", &rows) != DbStatus::Ok || !rows) return;
  for (uint64_t r = 0; r < rows->row_count() && r < kMaxKnownServers; ++r) {
    const StringView key = rows->text(r, 0), hex = rows->text(r, 1);
    uint8_t fingerprint[network::HostTrust::kFingerprintSize];
    if (key.empty() || key.size() > 300 || has_control(key) || hex.size() != 2 * sizeof fingerprint) continue;
    bool good = true;
    for (uint64_t i = 0; i < sizeof fingerprint; ++i) {
      const int high = hex_value(hex[2 * i]), low = hex_value(hex[2 * i + 1]);
      good &= (high >= 0) & (low >= 0);
      fingerprint[i] = static_cast<uint8_t>((high < 0 ? 0 : high) * 16 + (low < 0 ? 0 : low));
    }
    if (good && !trust.restore(key, fingerprint)) [[unlikely]] return;
  }
}

bool VpnProfiles::save_known_servers(const network::HostTrust& trust) {
  kernel::ScopedMutex lock(mutex_);
  const bool transaction = connection_.begin() == DbStatus::Ok;
  bool saved = run("DELETE FROM known_servers", ArrayView<const DbParam>());
  uint32_t count = 0;
  trust.for_each_trusted([&](StringView key, const uint8_t* fingerprint) {
    if (!saved || count >= kMaxKnownServers) return;
    char hex[2 * network::HostTrust::kFingerprintSize];
    for (uint32_t i = 0; i < network::HostTrust::kFingerprintSize; ++i) {
      hex[2 * i] = kHex[fingerprint[i] >> 4];
      hex[2 * i + 1] = kHex[fingerprint[i] & 15];
    }
    const DbParam params[] = {DbParam::from_text(key), DbParam::from_text(StringView(hex, sizeof hex))};
    saved = run("INSERT INTO known_servers VALUES (?, ?)", ArrayView<const DbParam>(params, 2));
    ++count;
  });
  if (transaction) saved = (saved ? connection_.commit() : connection_.rollback()) == DbStatus::Ok && saved;
  return saved;
}

// --- the vault

void VpnProfiles::set_random(crypto::IRandom* random) {
  kernel::ScopedMutex lock(mutex_);
  random_ = random;
}

void VpnProfiles::set_vault_rounds(uint32_t rounds) {
  kernel::ScopedMutex lock(mutex_);
  vault_rounds_ = rounds ? rounds : 1;
}

int64_t VpnProfiles::find_secret(uint32_t profile_id, StringView name) const {
  for (uint64_t i = 0; i < secrets_.count(); ++i)
    if (secrets_[i].profile_id == profile_id && secrets_[i].name.view().equals(name)) return static_cast<int64_t>(i);
  return -1;
}

// hex(nonce | AES-256-GCM(length (2 bytes, little-endian) | plain | zeros up to a multiple of kSecretBlock) | tag)
bool VpnProfiles::seal(const uint8_t* key, uint32_t profile_id, StringView name, StringView plain, String* hex) const {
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
  uint8_t aad[4 + 1 + VpnSettings::kMaxKeyBytes];
  const uint32_t aad_bytes = secret_aad(profile_id, name, aad);
  crypto::AesGcm gcm;
  if (!gcm.set_key(ConstByteView(key, kVaultKeyBytes))) [[unlikely]] return false;
  gcm.seal(all.data(), ConstByteView(aad, aad_bytes), data, all.subview(crypto::kAeadNonceSize + padded, crypto::kAeadTagSize).data());
  return hex_encode(sealed.view(), hex);
}

bool VpnProfiles::open(const uint8_t* key, uint32_t profile_id, StringView name, StringView hex, String* out) const {
  out->clear();
  ByteBuffer sealed(allocator_);
  if (!hex_decode(hex, &sealed)) return false;
  const uint64_t overhead = crypto::kAeadNonceSize + crypto::kAeadTagSize;
  if (sealed.size() < overhead + kSecretBlock || (sealed.size() - overhead) % kSecretBlock != 0) return false;
  const uint64_t padded = sealed.size() - overhead;
  ByteView all = sealed.writable_view();
  ByteView data = all.subview(crypto::kAeadNonceSize, padded);
  uint8_t aad[4 + 1 + VpnSettings::kMaxKeyBytes];
  const uint32_t aad_bytes = secret_aad(profile_id, name, aad);
  crypto::AesGcm gcm;
  if (!gcm.set_key(ConstByteView(key, kVaultKeyBytes))) [[unlikely]] return false;
  if (!gcm.open(all.data(), ConstByteView(aad, aad_bytes), data, all.subview(crypto::kAeadNonceSize + padded, crypto::kAeadTagSize).data())) return false;
  const uint64_t length = data[0] | (static_cast<uint64_t>(data[1]) << 8);
  const bool fits = length <= padded - 2;
  const bool good = fits && out->assign(StringView(ConstByteView(data).subview(2, fits ? length : 0)));
  wipe(data);
  return good;
}

bool VpnProfiles::write_secret(uint32_t profile_id, StringView name, StringView hex) {
  const DbParam gone[] = {DbParam::from_int(profile_id), DbParam::from_text(name)};
  const DbParam params[] = {DbParam::from_int(profile_id), DbParam::from_text(name), DbParam::from_text(hex)};
  return run("DELETE FROM secrets WHERE profile_id = ? AND name = ?", ArrayView<const DbParam>(gone, 2)) && run("INSERT INTO secrets VALUES (?, ?, ?)", ArrayView<const DbParam>(params, 3));
}

bool VpnProfiles::check_master(StringView master, uint8_t* key) const {
  String salt_hex(allocator_), check_hex(allocator_), rounds_text(allocator_), opened(allocator_);
  ByteBuffer salt(allocator_);
  uint64_t rounds = 0;
  if (master.empty() || !text_setting(kVaultSalt, &salt_hex) || !text_setting(kVaultCheck, &check_hex) || !text_setting(kVaultRoundsName, &rounds_text)) return false;
  if (!rounds_text.view().parse_uint(&rounds) || rounds == 0 || rounds > 100000000 || !hex_decode(salt_hex.view(), &salt) || salt.size() != kVaultSaltBytes) return false;
  uint8_t candidate[kVaultKeyBytes];
  if (!crypto::pbkdf2(crypto::HashKind::Sha256, master.bytes(), salt.view(), static_cast<uint32_t>(rounds), ByteView(candidate, sizeof candidate))) [[unlikely]] return false;
  // (the sealed constant's tag tells a right key from a wrong one, compared in constant time by AES-GCM's open)
  const bool right = open(candidate, 0, kVaultCheckName, check_hex.view(), &opened) && opened.view().equals(kVaultCheckText);
  if (right) ByteView(key, kVaultKeyBytes).copy_from(ConstByteView(candidate, kVaultKeyBytes));
  wipe(ByteView(candidate, sizeof candidate));
  return right;
}

bool VpnProfiles::has_master() const {
  kernel::ScopedMutex lock(mutex_);
  String check(allocator_);
  return text_setting(kVaultCheck, &check) && !check.empty();
}

bool VpnProfiles::unlocked() const {
  kernel::ScopedMutex lock(mutex_);
  return unlocked_;
}

bool VpnProfiles::unlock(StringView master) {
  kernel::ScopedMutex lock(mutex_);
  uint8_t key[kVaultKeyBytes];
  if (!check_master(master, key)) return false;
  ByteView(key_, kVaultKeyBytes).copy_from(ConstByteView(key, kVaultKeyBytes));
  wipe(ByteView(key, sizeof key));
  unlocked_ = true;
  return true;
}

void VpnProfiles::lock() {
  kernel::ScopedMutex lock(mutex_);
  wipe(ByteView(key_, kVaultKeyBytes));
  unlocked_ = false;
}

bool VpnProfiles::set_master(StringView current, StringView fresh) {
  kernel::ScopedMutex lock(mutex_);
  if (!random_ || fresh.empty() || fresh.size() > kMaxSecretBytes) return false;
  String existing(allocator_);
  const bool had = text_setting(kVaultCheck, &existing) && !existing.empty();
  uint8_t old_key[kVaultKeyBytes] = {}, new_key[kVaultKeyBytes] = {};
  if (had && !check_master(current, old_key)) return false;
  uint8_t salt[kVaultSaltBytes];
  if (!random_->fill(ByteView(salt, sizeof salt)) ||
      !crypto::pbkdf2(crypto::HashKind::Sha256, fresh.bytes(), ConstByteView(salt, sizeof salt), vault_rounds_, ByteView(new_key, sizeof new_key))) [[unlikely]]
    return false;

  // Everything is sealed again in memory first; the database changes in one transaction, and memory follows only when that is done.
  List<Secret> again(allocator_);
  bool good = true;
  for (const Secret& secret : secrets_) {
    String plain(allocator_);
    Secret next(allocator_);
    next.profile_id = secret.profile_id;
    // (one that does not open - the file was damaged - is dropped: it could not have been used anyway)
    if (!had || !open(old_key, secret.profile_id, secret.name.view(), secret.sealed.view(), &plain)) continue;
    good = good && next.name.assign(secret.name.view()) && seal(new_key, secret.profile_id, secret.name.view(), plain.view(), &next.sealed) && again.push_back(util::move(next));
    plain.wipe();
  }
  String salt_hex(allocator_), check_hex(allocator_), rounds(allocator_);
  good = good && seal(new_key, 0, kVaultCheckName, kVaultCheckText, &check_hex) && hex_encode(ConstByteView(salt, sizeof salt), &salt_hex) && rounds.append_uint(vault_rounds_);
  if (good) {
    const bool transaction = connection_.begin() == DbStatus::Ok;
    good = set_text_setting(kVaultSalt, salt_hex.view()) && set_text_setting(kVaultRoundsName, rounds.view()) && set_text_setting(kVaultCheck, check_hex.view()) &&
           run("DELETE FROM secrets", ArrayView<const DbParam>());
    for (uint64_t i = 0; good && i < again.count(); ++i) good = write_secret(again[i].profile_id, again[i].name.view(), again[i].sealed.view());
    if (transaction) good = (good ? connection_.commit() : connection_.rollback()) == DbStatus::Ok && good;
  }
  if (good) {
    secrets_.clear();
    for (Secret& secret : again) (void)secrets_.push_back(util::move(secret));   // (one that does not fit is in the file: the next start has it)
    ByteView(key_, kVaultKeyBytes).copy_from(ConstByteView(new_key, kVaultKeyBytes));
    unlocked_ = true;
    ++version_;
  }
  wipe(ByteView(old_key, sizeof old_key));
  wipe(ByteView(new_key, sizeof new_key));
  return good;
}

bool VpnProfiles::reset_vault() {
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

bool VpnProfiles::has_secret(uint32_t profile_id, StringView name) const {
  kernel::ScopedMutex lock(mutex_);
  return find_secret(profile_id, name) >= 0;
}

bool VpnProfiles::store_secret(uint32_t profile_id, StringView name, StringView secret) {
  kernel::ScopedMutex lock(mutex_);
  if (!unlocked_ || !find_profile(profile_id) || !VpnSettings::valid_key(name) || secret.size() > kMaxSecretBytes) return false;
  Secret next(allocator_);
  next.profile_id = profile_id;
  if (!next.name.assign(name) || !seal(key_, profile_id, name, secret, &next.sealed) || !write_secret(profile_id, name, next.sealed.view())) return false;
  const int64_t index = find_secret(profile_id, name);
  if (index >= 0) secrets_[static_cast<uint64_t>(index)] = util::move(next);
  else if (!secrets_.push_back(util::move(next))) [[unlikely]] return false;   // (it is in the file: the next start has it)
  ++version_;
  return true;
}

bool VpnProfiles::secret(uint32_t profile_id, StringView name, String* out) const {
  kernel::ScopedMutex lock(mutex_);
  const int64_t index = find_secret(profile_id, name);
  return unlocked_ && index >= 0 && open(key_, profile_id, name, secrets_[static_cast<uint64_t>(index)].sealed.view(), out);
}

bool VpnProfiles::forget_secret(uint32_t profile_id, StringView name) {
  kernel::ScopedMutex lock(mutex_);
  const int64_t index = find_secret(profile_id, name);
  if (index < 0) return true;
  const DbParam gone[] = {DbParam::from_int(profile_id), DbParam::from_text(name)};
  if (!run("DELETE FROM secrets WHERE profile_id = ? AND name = ?", ArrayView<const DbParam>(gone, 2))) return false;
  secrets_.remove_at(static_cast<uint64_t>(index));
  ++version_;
  return true;
}

void VpnProfiles::secret_names(uint32_t profile_id, List<String>* out) const {
  kernel::ScopedMutex lock(mutex_);
  for (const Secret& secret : secrets_) {
    if (secret.profile_id != profile_id) continue;
    String name(allocator_);
    if (!name.assign(secret.name.view()) || !out->push_back(util::move(name))) [[unlikely]] return;
  }
}

}  // namespace network::vpn
