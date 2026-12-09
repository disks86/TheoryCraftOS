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

// The files of SFTP (SSH File Transfer Protocol, version 3) servers as one filesystem, laid out like the other network filesystems:
//   /                      the servers that have been visited
//   /server                the server's root folder ("/" there); "server:port" names another port than 22
//   /server/dir/file       the files and folders on the server, with the server's own absolute paths
// A server is connected to - directly or through a proxy (set_proxy), SSH key exchange, host key check, login - when it is first used. The
// first host key a server shows is remembered (HostTrust); a different one later, or a first one the HostTrust was told to ask about,
// gives Status::UntrustedHost. There is no log-in until set_credentials() has named the user: calls answer Status::LoginRequired (a
// program asks the user and tries again). The login uses, as far as the server takes them: the private key of set_identity(), then the
// keys of the authentication agent (set_agent(); a host can be told not to use it: set_agent_use()), then keyboard-interactive
// questions (answered by the password, or put to the prompter of set_prompter()), then the password; what was refused gives
// LoginFailed, what is missing LoginRequired (login_detail() says more).
// Names are case sensitive. Listings and stat() report the modification time and the Unix permission bits, and set_metadata() changes them
// (and the read-only flag, through the permissions).
//
// Safe from any thread. A server has up to set_connection_limit() connections (one unless told otherwise), each an SSH session of its
// own. A call uses one connection for as long as it takes and gives it back; calls on different connections run side by side, and a call
// that finds every connection in use opens another one, or - at the limit - waits for one. An open file stays with the connection it was
// opened on (a file is opened on a connection without open files when there is one, so that several transfers each get their own); a
// connection that drops is replaced by the next call, and the handles that were open on it answer Status::Network.
#pragma once
#include "Crypto/Random.hpp"
#include "FileSystem/IDirectory.hpp"
#include "FileSystem/IFile.hpp"
#include "FileSystem/IFileSystem.hpp"
#include "Kernel/Sync.hpp"
#include "Network/HostTrust.hpp"
#include "Network/Proxy/ProxyConnector.hpp"
#include "Network/ServerNetwork.hpp"
#include "Network/Ssh/SshSession.hpp"
#include "Network/Ssh/SshWire.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/SharedPointer.hpp"
#include "Utility/String.hpp"

namespace network {

class SftpFileSystem final : public filesystem::IFileSystem {
 public:
  SftpFileSystem(IServerNetwork& network, allocators::IAllocator& allocator, crypto::IRandom& random, HostTrust& trust);
  ~SftpFileSystem();
  SftpFileSystem(const SftpFileSystem&) = delete;
  SftpFileSystem& operator=(const SftpFileSystem&) = delete;

  // The user (and password; empty for none) for `host` from now on; its connections are dropped so that the next call logs in again.
  void set_credentials(StringView host, StringView user, StringView password);
  // The private key to log in with at `host` (null: none any more). Its connections are dropped. The user's name still comes from
  // set_credentials().
  void set_identity(StringView host, SharedPointer<SshPrivateKey> key);
  // The authentication agent whose keys every host's login may use (null: none any more). Connections that are there stay; logins from
  // now on use it. It is called on the thread whose call makes the connection, without any lock of this filesystem held, and must
  // outlive this filesystem or be taken back with set_agent(nullptr), which waits for no login in progress.
  void set_agent(SshAgent* agent);
  // Whether logins at `host` use the agent (they do unless told otherwise). Its connections are dropped.
  void set_agent_use(StringView host, bool use);
  // Connections to `host` go through this proxy from now on (kind None: directly again). Its connections are dropped.
  void set_proxy(StringView host, const ProxySettings& proxy);
  // Who is asked the questions of keyboard-interactive logins and for a new password when one has expired, and shown the servers'
  // banners (null: nobody). It is called on the thread whose call made the connection, without any lock of this filesystem held, and
  // must outlive this filesystem or be taken back with set_prompter(nullptr), which waits for no call in progress.
  void set_prompter(ISshPrompter* prompter);
  // How many connections `host` may have at once: 1 to 10 (clamped); 1 unless set.
  void set_connection_limit(StringView host, uint32_t limit);
  // Forgets the server: its login, identity, proxy, and all its connections (open files on them answer Network from then on). Its host
  // key stays in the HostTrust until that is told to forget it.
  void forget(StringView host);
  // The key HostTrust files a server's host key under.
  static bool trust_key(StringView host, String* key);
  // The folder the server puts the user in after the login (SSH_FXP_REALPATH of "."), as an absolute path on the server ("/home/alice").
  // Connects if needed, with the statuses a listing would give (UntrustedHost, LoginRequired, LoginFailed, Network, ...).
  filesystem::Status home_folder(StringView host, String* path);
  // How the last login at `host` ended (None before the first one): tells an expired password from a wrong one, a missing key from a
  // cancelled prompt.
  SshLoginDetail login_detail(StringView host);
  // The banner `host` sent at the last login (also given to the prompter). False if there was none.
  bool banner(StringView host, String* text);
  // The connections `host` has now (for the tests).
  uint32_t connection_count(StringView host);

  // --- IFileSystem
  filesystem::FileSystemInfo info() const override;
  filesystem::Status open_file(StringView path, filesystem::OpenMode mode, UniquePointer<filesystem::IFile>* file) override;
  filesystem::Status open_directory(StringView path, UniquePointer<filesystem::IDirectory>* directory) override;
  filesystem::Status stat(StringView path, filesystem::DirectoryEntry* entry) override;
  filesystem::Status create_directory(StringView path) override;
  filesystem::Status remove(StringView path) override;
  filesystem::Status rename(StringView from, StringView to) override;
  // The modification time (the access time is set to the same), the Unix permission bits (the low twelve bits of the mode) and the read-only
  // flag (the write bits of the permissions: taken away from everybody, or given back to the owner; with set_unix_mode in the same change
  // it is applied to those bits). Times and permissions go to the server in one request. Unsupported when the change asks for nothing
  // that can be kept: only the time of creation, which version 3 of the protocol does not have, or only the read-only flag on a server
  // that does not tell permissions. (A time of creation next to other changes is left out: the others are made.)
  filesystem::Status set_metadata(StringView path, const filesystem::MetadataChange& change) override;
  filesystem::Status flush() override { return filesystem::Status::Ok; }

  // For the tests: maps an SSH_FXP_STATUS code to a filesystem status (EOF is EndOfDirectory).
  static filesystem::Status map_status(uint32_t code);
  // For the tests: a file's attributes as the protocol sends them (ATTRS), and their reader; false for a structure that is cut short.
  struct Attributes {
    uint32_t flags = 0;
    uint64_t size = 0;
    uint32_t permissions = 0;
    uint32_t accessed = 0, modified = 0;   // seconds since 1970 UTC
    bool has_size() const { return flags & 1; }
    bool has_permissions() const { return flags & 4; }
    bool has_times() const { return flags & 8; }
    bool directory() const { return has_permissions() && (permissions & 0170000) == 0040000; }
    bool link() const { return has_permissions() && (permissions & 0170000) == 0120000; }
    bool read_only() const { return has_permissions() && (permissions & 0222) == 0; }
    // The type, size, read-only flag, modification time and permission bits of `entry` (the name is left alone).
    void fill(filesystem::DirectoryEntry* entry) const;
  };
  static bool read_attributes(SshReader& r, Attributes* out);

 private:
  struct Server;
  struct Connection;
  struct LoginSnapshot;
  class Lease;
  class LockedRandom;
  struct Parsed {
    explicit Parsed(allocators::IAllocator& a) : server(a), remote(a), last(a) {}
    String server;
    String remote;                // the absolute path on the server; "/" for the root
    String last;                  // (the last component)
    bool at_root() const { return remote.view().equals("/"); }
  };
  class File;
  class Directory;
  class ListDirectory;
  friend class File;
  friend class Directory;

  enum class Want : uint8_t { Borrow, ForFile };

  bool parse(StringView path, Parsed* out) const;
  // (mutex_ held)
  SharedPointer<Server> find_server(StringView host, bool create);
  // Takes every connection away from `server` (mutex_ held): idle ones go to `closed` for the caller to destroy after unlocking, ones
  // in use are closed by whoever has them when it is done.
  void doom_connections(Server& server, List<SharedPointer<Connection>>* closed);
  // Idle connections without open files that are over the server's limit are taken out and handed to the caller (mutex_ held).
  void trim_connections(Server& server, List<SharedPointer<Connection>>* closed);
  // A connection of `server` for the caller alone, until the lease is released: an idle one, a new one if the limit allows, else the
  // next one that becomes idle.
  filesystem::Status acquire(const SharedPointer<Server>& server, Want want, Lease* lease);
  // The connection a handle lives on, once it is idle. Network if it has dropped or was taken away.
  filesystem::Status acquire_bound(const SharedPointer<Server>& server, const SharedPointer<Connection>& connection, Lease* lease);
  void release(Lease* lease);
  // Connects and logs in (no lock held).
  filesystem::Status connect(const LoginSnapshot& login, SharedPointer<Connection>* out, String* changed_password, SshLoginDetail* detail, String* banner);
  // Runs `operation(lease)` on a borrowed connection; once more on a new one if the connection turned out to have dropped.
  template <typename Operation>
  filesystem::Status run(const SharedPointer<Server>& server, Want want, Operation&& operation);
  // One request and its answer on a leased connection. type/reply: the answer's type and its contents after the request number.
  filesystem::Status call(Lease& lease, uint8_t type, ConstByteView body, uint8_t* reply_type, ByteBuffer* reply);
  filesystem::Status send_request(Lease& lease, uint8_t type, uint32_t id, ConstByteView body);
  filesystem::Status read_reply(Lease& lease, uint32_t* id, uint8_t* type, ByteBuffer* reply);
  // The status in an answer that is not the one expected: Ok for a STATUS that says OK, else what it says.
  static filesystem::Status status_of(uint8_t reply_type, ConstByteView reply);
  filesystem::Status stat_remote(Lease& lease, StringView remote, bool follow, Attributes* out);
  filesystem::Status close_handle(Lease& lease, ConstByteView handle);
  filesystem::Status open_handle(Lease& lease, StringView remote, ByteBuffer* handle);

  IServerNetwork& network_;
  allocators::IAllocator& allocator_;
  SharedPointer<LockedRandom> random_;   // the caller's random source, one caller at a time
  HostTrust& trust_;
  // Guards the list of servers, everything in a Server, and which connections are in use. Never held across the network: a connection
  // in use belongs to the call that leased it. idle_ is signalled whenever a connection, or room for one, becomes free.
  mutable kernel::Mutex mutex_;
  kernel::ConditionVariable idle_;
  List<SharedPointer<Server>> servers_;
  ISshPrompter* prompter_ = nullptr;
  SshAgent* agent_ = nullptr;
};

}  // namespace network
