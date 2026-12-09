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
//   known_hosts (host_key TEXT, fingerprint TEXT)        the servers whose identity was accepted (network::HostTrust), as hex
//
// A site is a server the user gave a name to: where it is, how to talk to it and who to sign in as. Passwords are not kept: there is no
// place on the disk that would keep them secret, so a site either signs in without one (Anonymous) or asks every time (AskPassword).
// Every change is on disk when the call returns. Safe to use from any thread.
#pragma once
#include "Database/Local/LocalDatabase.hpp"
#include "Network/HostTrust.hpp"
#include "ObjectContainer/List.hpp"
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

enum class SiteLogon : uint8_t { Anonymous, AskPassword };
constexpr uint32_t kSiteLogonCount = 2;
const char* site_logon_name(SiteLogon logon);

struct Site {
  explicit Site(allocators::IAllocator& allocator) : name(allocator), host(allocator), user(allocator), remote_folder(allocator), local_folder(allocator) {}
  uint32_t id = 0;
  SiteProtocol protocol = SiteProtocol::Sftp;
  SiteLogon logon = SiteLogon::AskPassword;
  uint16_t port = 0;        // 0: the protocol's usual one
  String name;              // what the user calls it
  String host;              // a DNS name or an IPv4 address
  String user;
  String remote_folder;     // where to start on the server ("" or "/dir/sub": the server's own absolute path)
  String local_folder;      // and on this computer ("": where the window is)
  uint16_t effective_port() const { return port ? port : site_default_port(protocol); }
  bool assign(const Site& other);
};

class TransferSites {
 public:
  static constexpr uint32_t kMaxSites = 500, kMaxNameBytes = 80, kMaxHostBytes = 200, kMaxUserBytes = 120, kMaxFolderBytes = 1024, kMaxKnownHosts = 2000;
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

  // --- What a site may be.
  // A host is a DNS name or an IPv4 address: letters, digits, '.', '-' and '_' (IPv6 addresses are not supported by the network file systems).
  static bool valid_host(StringView host);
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

  allocators::IAllocator& allocator_;
  database::local::LocalDatabase database_;
  mutable database::local::LocalConnection connection_;
  mutable kernel::Mutex mutex_;
  List<Site> sites_;   // in order of number
  uint32_t next_id_ = 1;
  uint64_t version_ = 0;
};

}  // namespace desktop
