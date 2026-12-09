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

// What the File Transfer application keeps between sessions, in its own storage (one database file, /AppStore/FileTransfer/sites.db,
// filesystem::layout::kFileTransferDatabase):
//
//   sites (site_id INTEGER PRIMARY KEY, name TEXT, protocol INTEGER, host TEXT, port INTEGER, logon INTEGER, user_name TEXT,
//          remote_folder TEXT, local_folder TEXT)
//   site_options (site_id INTEGER PRIMARY KEY, key_file TEXT, active_mode INTEGER, connections INTEGER, proxy_kind INTEGER, proxy_host TEXT,
//                 proxy_port INTEGER, proxy_user TEXT)
//   secrets (site_id INTEGER, kind INTEGER, secret TEXT) passwords, encrypted (see below), as hex
//   settings (name TEXT, value TEXT)                     numbers the window keeps (how many transfers at once, speed limits), and the vault's salt
//   known_hosts (host_key TEXT, fingerprint TEXT)        the servers whose identity was accepted (network::HostTrust), as hex
//
// A site is a server the user gave a name to: where it is, how to talk to it and who to sign in as.
//
// Passwords are kept only encrypted, under a master password the user chooses (the vault): the key is PBKDF2-HMAC-SHA256 of the master
// password and a random salt, each password is sealed with AES-256-GCM under a nonce of its own (the site's number and what the password is
// for are authenticated with it, so a sealed password cannot be moved to another site), and padded so that its length does not show. The
// master password itself is not stored; a sealed constant says whether one that is typed is right. Without the master password the saved
// passwords cannot be read, by this program or by anyone who has the file; reset_vault() throws them away to start over.
// Every change is on disk when the call returns. Safe to use from any thread.
#pragma once
#include "Crypto/Random.hpp"
#include "Database/Local/LocalDatabase.hpp"
#include "Network/HostTrust.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/String.hpp"

namespace desktop {

// How a server is talked to. The three kinds of FTP differ in what protects the connection: TLS asked for on the usual port ("explicit",
// RFC 4217), TLS from the first byte ("implicit", port 990), or nothing at all - the password and the files are then readable by anyone on the way.
enum class SiteProtocol : uint8_t { Sftp, FtpExplicitTls, FtpImplicitTls, FtpPlain };
constexpr uint32_t kSiteProtocolCount = 4;
// The name of a protocol as the windows show it, and the port its servers usually listen on.
const char* site_protocol_name(SiteProtocol protocol);
uint16_t site_default_port(SiteProtocol protocol);
inline bool site_is_encrypted(SiteProtocol protocol) { return protocol != SiteProtocol::FtpPlain; }

// Who signs in and how: nobody in particular; a user whose password is asked for every time; a user whose password is kept in the vault;
// a user with a private key in a file on this computer (SFTP); a user who answers whatever the server asks (SFTP: one-time codes and the like).
enum class SiteLogon : uint8_t { Anonymous, AskPassword, SavedPassword, KeyFile, Interactive, Agent };
constexpr uint32_t kSiteLogonCount = 6;
const char* site_logon_name(SiteLogon logon);
inline bool site_logon_needs_sftp(SiteLogon logon) { return logon == SiteLogon::KeyFile || logon == SiteLogon::Interactive || logon == SiteLogon::Agent; }

// A server in between that makes the connection for this computer.
enum class SiteProxy : uint8_t { None, Socks5, Socks4a, HttpConnect };
constexpr uint32_t kSiteProxyCount = 4;
const char* site_proxy_name(SiteProxy proxy);
uint16_t site_proxy_default_port(SiteProxy proxy);

// What a kept password is for.
enum class SecretKind : uint8_t { Password, ProxyPassword };
constexpr uint32_t kSecretKindCount = 2;

struct Site {
  explicit Site(allocators::IAllocator& allocator)
      : name(allocator), host(allocator), user(allocator), remote_folder(allocator), local_folder(allocator), key_file(allocator), proxy_host(allocator), proxy_user(allocator) {}
  uint32_t id = 0;
  SiteProtocol protocol = SiteProtocol::Sftp;
  SiteLogon logon = SiteLogon::AskPassword;
  uint16_t port = 0;        // 0: the protocol's usual one
  String name;              // what the user calls it
  String host;              // a DNS name or an IPv4 address
  String user;
  String remote_folder;     // where to start on the server ("" or "/dir/sub": the server's own absolute path)
  String local_folder;      // and on this computer ("": where the window is)
  String key_file;          // SiteLogon::KeyFile: the private key, a file on this computer
  SiteProxy proxy = SiteProxy::None;
  uint16_t proxy_port = 0;  // 0: the usual one of that kind of proxy
  bool active_mode = false; // FTP: the server connects back for the data (else this computer connects: passive mode)
  uint8_t connections = 0;  // how many connections to this server at once, at the most (0: as many as transfers may run)
  String proxy_host, proxy_user;
  uint16_t effective_proxy_port() const { return proxy_port ? proxy_port : site_proxy_default_port(proxy); }
  uint16_t effective_port() const { return port ? port : site_default_port(protocol); }
  bool assign(const Site& other);
};

class TransferSites {
 public:
  static constexpr uint32_t kMaxSites = 500, kMaxNameBytes = 80, kMaxHostBytes = 200, kMaxUserBytes = 120, kMaxFolderBytes = 1024, kMaxKnownHosts = 2000;
  static constexpr uint32_t kMaxSecretBytes = 1024;        // a password
  static constexpr uint32_t kMaxConnections = 10;
  static constexpr uint32_t kVaultRounds = 600000;         // PBKDF2 rounds for a new master password
  static constexpr uint32_t kVaultKeyBytes = 32, kVaultSaltBytes = 16;
  // The names of the settings the window keeps.
  static constexpr const char* kSettingMaxTransfers = "max_transfers";
  static constexpr const char* kSettingDownloadLimit = "download_limit";   // bytes a second, 0: none
  static constexpr const char* kSettingUploadLimit = "upload_limit";
  // FTP active mode: the address the server is told to connect to (text; empty: found automatically) and the ports listened on (0: any).
  static constexpr const char* kSettingActiveAddress = "active_address";
  static constexpr const char* kSettingActiveFirstPort = "active_first_port";
  static constexpr const char* kSettingActiveLastPort = "active_last_port";
  // The folders of the mount table the servers are under (the file explorer shows the same ones).
  static constexpr const char* kSftpFolder = "/SFTP";
  static constexpr const char* kFtpFolder = "/FTPS";

  // `files` is the filesystem the database lives on (nullptr: everything is only kept in memory). It must outlive the store.
  TransferSites(allocators::IAllocator& allocator, filesystem::IFileSystem* files);

  // True while the sites are kept in the file.
  bool persistent() const { return database_.persistent(); }
  uint32_t count() const;
  // Counts changes to the sites (for a window that shows them).
  uint64_t version() const;

  // Adds a site (site.id is ignored); returns its number, 0 if it was refused: valid() says no, a site has that name already, too many
  // sites, or the database could not be written.
  uint32_t add(const Site& site);
  // Changes the site with site.id. False if there is none, valid() says no, another site has the name, or on failure (nothing changes then).
  bool update(const Site& site);
  bool remove(uint32_t id);
  bool get(uint32_t id, Site* out) const;
  // The site called `name` (not case sensitive); 0 if there is none.
  uint32_t find(StringView name) const;
  // The sites in the order of their names, without regard to case. (*out is added to.)
  void sites(List<Site>* out) const;

  // The identities HostTrust accepted: load_known_hosts() hands the saved ones to `trust`; save_known_hosts() replaces the saved ones by
  // what `trust` holds now (false if the database could not be written).
  void load_known_hosts(network::HostTrust& trust) const;
  bool save_known_hosts(const network::HostTrust& trust);
  uint32_t known_host_count() const;

  // --- Settings: whole numbers by name. setting() gives `fallback` for one that was never set.
  int64_t setting(StringView name, int64_t fallback) const;
  bool set_setting(StringView name, int64_t value);
  // A setting that is text. False if there is none (or memory ran out).
  bool text(StringView name, String* out) const;
  bool set_text(StringView name, StringView value);

  // --- The vault (see the top of the file).
  // Where nonces and salts come from. Without one nothing can be sealed (set_master() and store_secret() are false). It must outlive the store.
  void set_random(crypto::IRandom* random);
  // The rounds a master password set from now on is stretched with (tests use few; at least 1).
  void set_vault_rounds(uint32_t rounds);
  bool has_master() const;
  bool unlocked() const;
  // Chooses the master password, or changes it: `current` must be the one there is (it is not looked at when there is none), `fresh` must
  // not be empty. Every kept password is sealed again under the new one, and the vault is left unlocked. False if `current` is wrong, on
  // failure (nothing changes then) or without a random source.
  bool set_master(StringView current, StringView fresh);
  // Opens the vault for this session. False if the password is wrong or there is no master password.
  bool unlock(StringView master);
  void lock();
  // Forgets the master password and every kept password (the way out when the master password is lost).
  bool reset_vault();
  // Whether a password is kept for the site (also while the vault is locked).
  bool has_secret(uint32_t site_id, SecretKind kind) const;
  // Keeps `secret` (at most kMaxSecretBytes) for a site that exists. False while the vault is locked, and on failure.
  bool store_secret(uint32_t site_id, SecretKind kind, StringView secret);
  // The kept password. False while the vault is locked, if there is none, or if it does not open (the file was damaged or tampered with).
  bool secret(uint32_t site_id, SecretKind kind, String* out) const;
  bool forget_secret(uint32_t site_id, SecretKind kind);
  // PBKDF2 (RFC 8018) with HMAC-SHA-256: 32 bytes into `out` from a salt of at most 64 bytes (what stretches the master password).
  static void pbkdf2_sha256(ConstByteView password, ConstByteView salt, uint32_t rounds, uint8_t* out);

  // --- What a site may be.
  // A host is a DNS name or an IPv4 address: letters, digits, '.', '-' and '_'.
  static bool valid_host(StringView host);
  // "" or the absolute path of a file on this computer, without control characters and ".." steps.
  static bool valid_key_file(StringView path);
  // No control characters, and none of the characters a path or an address is cut at ('/', '@', ':').
  static bool valid_user(StringView user);
  // "" or an absolute path without control characters and without ".." steps.
  static bool valid_folder(StringView folder);
  // All of the above, and a name.
  static bool valid(const Site& site);
  // Reads what is typed into a host field into site->protocol, host, port, user and remote_folder: "host", "host:port", "user@host", or an
  // address "sftp://user:password@host:port/folder" (schemes sftp, ftpes: FTP with explicit TLS, ftps: FTP with implicit TLS, ftp: FTP
  // without encryption; %XX escapes are decoded). What the text does not say is left as it is in *site, except that a scheme sets the
  // port to the scheme's usual one. *password gets a password written into the address (else it is left alone). False if it cannot be read.
  static bool parse_address(StringView text, Site* site, String* password);
  // The server as the network file systems name it, "host" or "host:port" (the port is left out when it is the one they assume: 22 for
  // SFTP, 21 for every kind of FTP), and its folder in the mount table: "/SFTP/host:2222".
  static bool server_name(const Site& site, String* out);
  static bool server_folder(const Site& site, String* out);
  // The address of a site as text: "sftp://user@host:2222".
  static bool describe_address(const Site& site, String* out);

 private:
  bool run(StringView sql, ArrayView<const database::DbParam> params);
  void load();
  Site* find_site(uint32_t id);
  const Site* find_site(uint32_t id) const;
  bool name_taken(StringView name, uint32_t except) const;
  struct Secret {
    explicit Secret(allocators::IAllocator& allocator) : sealed(allocator) {}
    uint32_t site_id = 0;
    SecretKind kind = SecretKind::Password;
    String sealed;       // nonce | ciphertext | tag, as hex
  };
  bool write_options(const Site& site);                    // (with mutex_ held)
  void load_options();
  void load_secrets();
  bool text_setting(StringView name, String* out) const;   // (with mutex_ held)
  bool set_text_setting(StringView name, StringView value);
  int64_t find_secret(uint32_t site_id, SecretKind kind) const;
  bool derive_key(StringView master, ConstByteView salt, uint32_t rounds, uint8_t* key) const;
  bool seal(const uint8_t* key, uint32_t site_id, SecretKind kind, StringView plain, String* hex) const;
  bool open(const uint8_t* key, uint32_t site_id, SecretKind kind, StringView hex, String* out) const;
  bool write_secret(uint32_t site_id, SecretKind kind, StringView hex);   // (with mutex_ held; replaces the row)
  bool check_master(StringView master, uint8_t* key) const;                     // (with mutex_ held)

  allocators::IAllocator& allocator_;
  database::local::LocalDatabase database_;
  mutable database::local::LocalConnection connection_;
  mutable kernel::Mutex mutex_;
  List<Site> sites_;   // in order of number
  uint32_t next_id_ = 1;
  uint64_t version_ = 0;
  List<Secret> secrets_;
  crypto::IRandom* random_ = nullptr;
  uint32_t vault_rounds_ = kVaultRounds;
  bool unlocked_ = false;
  uint8_t key_[kVaultKeyBytes] = {};   // (while unlocked_)
};

}  // namespace desktop
