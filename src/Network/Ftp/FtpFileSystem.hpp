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

// The files of FTP servers, reached over TLS (FTPS, RFC 4217) unless told otherwise, as one filesystem, laid out like the other network filesystems:
//   /                      the servers that have been visited
//   /server                the server's root folder; "server:port" names another port than 21, "[2001:db8::1]" or "[2001:db8::1]:port" a
//                          server by its IPv6 address
//   /server/dir/file       the files and folders on the server, with the server's own absolute paths
// The control connection is encrypted: "explicit" FTPS (AUTH TLS on the usual port 21) or, on port 990, "implicit" FTPS (TLS from the first
// byte), and the data connections are encrypted too (PROT P). A server that does not offer TLS is refused (Status::Unsupported), and never
// talked to in the clear unless the caller chose FtpSecurity::Plain for that server (set_security): then it is ordinary FTP (RFC 959), with the
// password and the files readable by anyone on the way. set_security() can also force explicit or implicit TLS on any port. The server's
// certificate is checked against a trust store when the environment has one; without it the first certificate a server shows is remembered
// (HostTrust) and a different one later, or a first one the HostTrust was told to ask about, gives Status::UntrustedHost. The log-in is
// anonymous until set_credentials() has been called for the server; a server that refuses it answers Status::LoginRequired, and a refused user
// name or password gives LoginFailed. Files are read as streams (a sequential reader keeps one data connection open; a read elsewhere starts a
// new one with REST) and written as streams (writes must follow each other; a write at the end of an existing file appends). Listings and
// stat() report modification times (exactly from MLSD and MLST, and from MDTM where the server has it; else from LIST as far as its lines say,
// taken as UTC) and Unix permissions (the UNIX.mode fact, or the mode column of a Unix listing); set_metadata() sets the time on servers with
// MFMT (or MFF) and the permissions on servers with MFF or SITE CHMOD.
//
// Data connections are passive (EPSV, then PASV; RFC 2428) unless set_data_mode() chose active (PORT, or EPRT over IPv6): then the server
// connects back to a port this machine listens on. A server that refuses the chosen way with a 5xx reply is tried the other way once, and that
// is kept for the connection. Servers are reached over IPv4, or over IPv6 when the path names an IPv6 address or the name has no IPv4 address,
// and directly or through a proxy (set_proxy(): SOCKS5, SOCKS4a or HTTP CONNECT, for the control
// and the passive data connections alike).
//
// Active mode from behind a NAT router: the server must be told an address it can reach, which the interface's own is not then. With a
// port mapper (set_port_mapper()) and FtpActiveAddress::Automatic, a machine whose own IPv4 address is a private one (RFC 1918, 100.64/10,
// 169.254/16) while the server's is a public one asks its router for a port that leads to the listening port (PCP, NAT-PMP or UPnP: see
// PortMapper.hpp) and tells the server the router's outer address and that port; the mapping is given back when the data connection is
// over, however it ends. A router that gives no mapping makes the connection use passive mode instead, as a server that refuses PORT
// does. FtpActiveAddress::Fixed tells the server an address the user names (with the router forwarding the ports of set_active_ports()
// by hand), Mapped asks the router whatever the addresses look like, Interface never does. Over IPv6 there is no NAT to get through.
//
// One connection is kept per server unless set_connection_limit() allows more. With more, calls from different threads use different
// connections and do not wait for each other; a file in the middle of a transfer keeps its connection (and its data connection) for itself
// as long as there are others. When every connection is in the middle of a call, the next call waits; when the only ones left are held by
// files between two calls, one of those transfers is ended (an upload is completed, a download dropped) and the file starts again where it
// was, with REST or APPE, at its next read or write: that is all that ever happens with one connection. Every connection of a server logs
// in the same way, and must show the certificate the first one showed. A connection that drops is made again by the next call. Names are
// case sensitive. Safe from any thread.
// Not supported: servers that insist on TLS session reuse for data connections (vsftpd's require_ssl_reuse), active mode through a proxy.
#pragma once
#include "Crypto/Random.hpp"
#include "Crypto/X509.hpp"
#include "FileSystem/IDirectory.hpp"
#include "FileSystem/IFile.hpp"
#include "FileSystem/IFileSystem.hpp"
#include "Kernel/Sync.hpp"
#include "Network/HostTrust.hpp"
#include "Network/PortMapping/IPortMapper.hpp"
#include "Network/Proxy/ProxyConnector.hpp"
#include "Network/ServerNetwork.hpp"
#include "Network/Tls/TlsSocket.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/Move.hpp"
#include "Utility/SharedPointer.hpp"
#include "Utility/String.hpp"

namespace network {

// How a server is talked to (FtpFileSystem::set_security).
enum class FtpSecurity : uint8_t {
  Auto,          // implicit TLS on port 990, explicit TLS (AUTH TLS) on any other; a server without TLS is refused
  ExplicitTls,   // AUTH TLS, whatever the port
  ImplicitTls,   // TLS from the first byte, whatever the port
  Plain,         // no encryption at all: the password and the files cross the network in the clear
};

// How the data connections of a server are made (FtpFileSystem::set_data_mode).
enum class FtpDataMode : uint8_t {
  Passive,       // this machine connects to a port the server names (EPSV, PASV)
  Active,        // the server connects to a port this machine names (PORT, EPRT)
};

// Which address a server is told to connect to in active mode (FtpFileSystem::set_active_address).
enum class FtpActiveAddress : uint8_t {
  Automatic,     // the interface's own, or (behind a NAT router, with a port mapper) the router's outer address and a port mapped there
  Interface,     // the interface's own, always
  Mapped,        // the router's outer address and a mapped port, always (for a NAT that the addresses do not give away); IPv4 only
  Fixed,         // the address given, with the listening port as it is: the user has the router forward the ports of set_active_ports()
};

// What a server's FEAT reply (RFC 2389) says it can do, as far as it matters here.
struct FtpFeatures {
  bool mlst = false;          // MLSD and MLST (RFC 3659)
  bool mlst_unix_mode = false;      // ... which can tell the UNIX.mode fact
  bool mlst_unix_mode_on = false;   // ... and do so without being asked ("UNIX.mode*")
  bool mdtm = false;          // MDTM: the exact modification time of a file
  bool mfmt = false;          // MFMT: sets the modification time
  bool mff_modify = false;    // MFF with the "modify" fact
  bool mff_unix_mode = false; // MFF with the "UNIX.mode" fact
  bool rest_stream = false;   // REST in stream mode
  bool utf8 = false;
  bool epsv = false;
  bool eprt = false;
  bool auth_tls = false;
};

struct FtpEnvironment {
  crypto::IRandom* random = nullptr;            // required
  HostTrust* trust = nullptr;                   // required unless `roots` is given: where the certificates seen first are remembered
  const crypto::TrustStore* roots = nullptr;    // certificates must chain to these (and name the host) when given
  uint64_t (*clock)(void* context) = nullptr;   // seconds since 1970, for the certificate dates (none: not checked)
  void* clock_context = nullptr;
};

class FtpFileSystem final : public filesystem::IFileSystem {
 public:
  FtpFileSystem(IServerNetwork& network, allocators::IAllocator& allocator, const FtpEnvironment& environment);
  ~FtpFileSystem();
  FtpFileSystem(const FtpFileSystem&) = delete;
  FtpFileSystem& operator=(const FtpFileSystem&) = delete;

  // The login for `host` from now on; the connection, if there is one, is dropped so that the next call logs in again.
  void set_credentials(StringView host, StringView user, StringView password);
  // How `host` ("name" or "name:port") is talked to from now on (Auto until this is called); the connection, if there is one, is dropped so
  // that the next call connects that way.
  void set_security(StringView host, FtpSecurity security);
  // What set_security() chose for `host`; Auto for a server it was not called for.
  FtpSecurity security(StringView host);
  // Passive or active data connections for `host` from now on (passive until this is called); its connections are dropped. Active is not
  // possible through a proxy: transfers then fail with Status::Unsupported.
  void set_data_mode(StringView host, FtpDataMode mode);
  FtpDataMode data_mode(StringView host);
  // Where the mappings of active mode behind a NAT router come from (see above), for every server; null (as before this is called): there
  // are none, and Automatic is Interface. The mapper must outlive the filesystem and the files opened through it.
  void set_port_mapper(IPortMapper* mapper);
  // The address `host` is told to connect to in active mode, from now on (Automatic until this is called); its connections are dropped.
  // `fixed` is for Fixed: an IPv4 address for a server reached over IPv4, an IPv6 one for a server reached over IPv6 (a server reached
  // the other way is told the interface's address). False, and nothing changed, for Fixed without an address.
  [[nodiscard]] bool set_active_address(StringView host, FtpActiveAddress mode, const IpAddress& fixed = IpAddress());
  // What set_active_address() chose for `host` (*fixed, if given: the address of Fixed, else unspecified).
  FtpActiveAddress active_address(StringView host, IpAddress* fixed = nullptr);
  // The ports `host`'s active mode listens on, `first` to `last` (49152 to 65535 until this is called): one of them, picked at random, for
  // each data connection. Its connections are dropped. False, and nothing changed, for first 0 or first above last.
  [[nodiscard]] bool set_active_ports(StringView host, uint16_t first, uint16_t last);
  void active_ports(StringView host, uint16_t* first, uint16_t* last);
  // How many connections `host` may have at once, 1 to 10 (values outside are brought into that range; 1 until this is called). With more than
  // one, transfers and other calls made from different threads run side by side. Connections above a lowered limit close as they fall idle.
  void set_connection_limit(StringView host, uint32_t limit);
  uint32_t connection_limit(StringView host);
  // The proxy `host` is reached through from now on (kind None: directly, as before this is called); its connections are dropped.
  void set_proxy(StringView host, const ProxySettings& proxy);
  // The folder the server puts the user in at login (the reply to PWD right after it), as an absolute path on the server. Connects and
  // logs in if there is no connection, with what a listing would answer when that fails (Network, UntrustedHost, LoginRequired,
  // LoginFailed, Unsupported). Unsupported also for a server that does not answer PWD with a path.
  [[nodiscard]] filesystem::Status home_folder(StringView host, String* path);
  // Forgets the server: its login, its security choice, its other settings and its connections.
  void forget(StringView host);
  // The key HostTrust files a server's certificate under.
  static bool trust_key(StringView host, String* key);

  // --- IFileSystem
  filesystem::FileSystemInfo info() const override;
  filesystem::Status open_file(StringView path, filesystem::OpenMode mode, UniquePointer<filesystem::IFile>* file) override;
  filesystem::Status open_directory(StringView path, UniquePointer<filesystem::IDirectory>* directory) override;
  filesystem::Status stat(StringView path, filesystem::DirectoryEntry* entry) override;
  filesystem::Status create_directory(StringView path) override;
  filesystem::Status remove(StringView path) override;
  filesystem::Status rename(StringView from, StringView to) override;
  // The modification time, on a server that has MFMT (or MFF with the modify fact), and the Unix permissions, on one that has MFF with the
  // UNIX.mode fact or SITE CHMOD. Unsupported on a server that cannot do what is asked (nothing is changed then, when FEAT told so before),
  // and for a change that asks only for what FTP cannot change (the read-only flag, the time of creation).
  filesystem::Status set_metadata(StringView path, const filesystem::MetadataChange& change) override;
  filesystem::Status flush() override { return filesystem::Status::Ok; }

  // For the tests.
  // A machine with the address `local` that talks to `peer` is behind a NAT router: `local` is a private IPv4 address (10/8, 172.16/12,
  // 192.168/16, 100.64/10, 169.254/16) and `peer` a public one (none of those, nor loopback, multicast, broadcast or unspecified).
  [[nodiscard]] static bool behind_nat(const IpAddress& local, const IpAddress& peer);
  // What a failed command's reply code means for a file operation.
  static filesystem::Status map_reply(uint32_t code);
  // One line of a "LIST" answer (Unix "ls -l" style or Windows style) or of an "MLSD" answer; false for a line that is not an entry (or is "." / "..").
  // `modified` is 0 when the line has no date that makes sense. A LIST date is taken as UTC; a Unix one without a year ("Jan  2 12:34") is the
  // latest such date that is not after now (filesystem::unix_time_now(), with a day's allowance for servers that list their local time),
  // and unknown while there is no clock.
  static bool parse_list_line(StringView line, filesystem::DirectoryEntry* entry);
  static bool parse_mlsx_line(StringView line, filesystem::DirectoryEntry* entry);
  // The port in a "229 ... (|||port|)" or "227 ... (h1,h2,h3,h4,p1,p2)" reply (a 227 reply without brackets is taken too).
  static bool parse_passive_reply(uint32_t code, StringView text, uint16_t* port);
  // A server as paths name it: "name", "name:port", "[ipv6]", "[ipv6]:port" or a bare IPv6 address. *name is the name or the address without
  // brackets, *ipv6 says (and gives) the address when it is an IPv6 one. A port that is not a number from 1 to 65535 belongs to the name, as
  // split_host_port() has it. False for an empty name, and for brackets that do not hold an IPv6 address or are followed by anything but ":port".
  [[nodiscard]] static bool parse_host(StringView host, uint16_t default_port, StringView* name, uint16_t* port, bool* ipv6, Ipv6Address* address);
  // The argument of a PORT command, "h1,h2,h3,h4,p1,p2" (appended to `out`). False for port 0, or when memory ran out.
  [[nodiscard]] static bool append_port_argument(String* out, Ipv4Address address, uint16_t port);
  // The argument of an EPRT command (RFC 2428), "|1|192.0.2.1|port|" or "|2|2001:db8:0:0:0:0:0:1|port|" (appended to `out`). False for port 0, or
  // when memory ran out.
  [[nodiscard]] static bool append_eprt_argument(String* out, const IpAddress& address, uint16_t port);
  // The folder in a "257" reply to PWD (or MKD): `"/a ""quoted"" name" is the current directory` gives `/a "quoted" name` (RFC 959, appendix II);
  // a reply without quotes gives its first word. False for an empty path, an unfinished quote, or one that is not absolute.
  [[nodiscard]] static bool parse_pwd_reply(StringView text, String* path);
  // The permission bits of the mode column of a Unix listing ("drwxr-sr-t": the type, then rwx three times, with s, S, t and T for the
  // setuid, setgid and sticky bits; one more character, an ACL mark, may follow). False for anything else.
  [[nodiscard]] static bool parse_unix_mode_string(StringView text, uint16_t* mode);
  // The text of a 211 reply to FEAT, one feature a line.
  static FtpFeatures parse_features(StringView text);
  // The time in an MLSD "modify" fact or an MFMT command, "YYYYMMDDHHMMSS[.sss]" (UTC), as seconds since 1970; false for anything else.
  static bool parse_time_value(StringView text, uint64_t* seconds);
  // The same the other way, appended to `out`; false for a time past the year 9999 (or when memory ran out).
  static bool append_time_value(String* out, uint64_t seconds);

 private:
  struct Connection;
  class Transfer {   // the user of a connection's data connection, told to let go of it when another call needs the connection
   public:
    // Ends the transfer in good order (an upload is completed). Called by whoever has taken the connection.
    virtual void stop(Connection& connection) = 0;
    // The connection is gone: forget the transfer.
    virtual void lost() = 0;

   protected:
    ~Transfer() = default;
  };
  // A port of the NAT router that leads to a listening port of this machine: given back to the router when the last holder lets go of it.
  struct Mapped {
    Mapped(IPortMapper& m, const PortMapping& p, uint64_t now_ms) : mapper(m), mapping(p), checked_ms(now_ms) {}
    ~Mapped() { (void)mapper.unmap(mapping); }
    Mapped(const Mapped&) = delete;
    Mapped& operator=(const Mapped&) = delete;
    IPortMapper& mapper;
    PortMapping mapping;
    uint64_t checked_ms;          // when it was made or last renewed (or that was last tried)
  };
  struct Data {
    SharedPointer<ITcpSocket> socket;
    TlsSocket* tls = nullptr;     // the same object when the connection is encrypted
    SharedPointer<ITcpSocket> listener;   // active mode: where the server connects to, until it has
    SharedPointer<Mapped> mapped;         // active mode behind NAT: the router's port for it, for as long as the data connection lives
    bool open() const { return socket.get() != nullptr; }
  };
  // What is set for a server. Never changed once a Server points to it: a setter puts a changed copy in its place, so that a call that is
  // under way goes on with what it started with.
  struct Settings {
    explicit Settings(allocators::IAllocator& a) : name(a), user(a), password(a), proxy(a) {}
    [[nodiscard]] bool copy_from(const Settings& other);
    String name;                  // the host name or address, without port and brackets
    uint16_t port = 21;
    bool ipv6 = false;            // `name` is an IPv6 address: address6
    Ipv6Address address6 = kIpv6Any;
    String user, password;
    bool has_login = false;
    FtpSecurity security = FtpSecurity::Auto;
    FtpDataMode data_mode = FtpDataMode::Passive;
    FtpActiveAddress active_address = FtpActiveAddress::Automatic;
    IpAddress fixed_address;      // for FtpActiveAddress::Fixed
    uint16_t active_first = 49152, active_last = 65535;   // the ports active mode listens on
    ProxySettings proxy;
  };
  struct Server;
  // One control connection. The thread that has it `busy` (FtpFileSystem::acquire) is the only one that touches anything else in it.
  struct Connection {
    Connection(allocators::IAllocator& a, Server& s, SharedPointer<Settings> with) : server(s), settings(util::move(with)), home(a) {}
    Server& server;               // (outlives the connection: whoever holds a connection holds its server)
    const SharedPointer<Settings> settings;
    // Under FtpFileSystem::mutex_:
    bool busy = false;            // a call is using it
    bool parked = false;          // not busy, but a file has a transfer under way on it (`owner`)
    bool retired = false;         // no longer one of the server's connections
    // Set (under mutex_) by a setter while the connection is busy, read by the thread that has it: give up.
    bool doomed = false;
    bool cancelled() const { return __atomic_load_n(&doomed, __ATOMIC_ACQUIRE); }
    // The busy thread's:
    SharedPointer<ITcpSocket> control;
    TlsSocket* control_tls = nullptr;
    INetworkStack* stack = nullptr;
    IpAddress peer;               // the server's address (has_peer: not through a proxy)
    bool has_peer = false;
    uint64_t last_progress_ms = 0;
    FtpFeatures features;
    bool epsv = true;             // EPSV has not been refused
    bool site_chmod = true;       // SITE CHMOD has not been refused
    FtpDataMode mode = FtpDataMode::Passive;
    bool fell_back = false;       // `mode` is the other one than the settings', because the server refused that
    String home;                  // the PWD reply after login
    filesystem::Status home_status = filesystem::Status::Network;
    Transfer* owner = nullptr;    // the file whose transfer runs on the data connection
  };
  struct Server {
    explicit Server(allocators::IAllocator& a) : host(a), connections(a) {}
    String host;                  // as typed, the key
    // Under FtpFileSystem::mutex_:
    SharedPointer<Settings> settings;   // null once forgotten
    uint32_t limit = 1;
    List<SharedPointer<Connection>> connections;
    bool has_certificate = false; // the certificate the first of the connections showed (SHA-256), which the others must show too
    uint8_t certificate[32] = {};
  };
  struct Parsed {
    explicit Parsed(allocators::IAllocator& a) : server(a), remote(a), last(a) {}
    String server;
    String remote;                // the absolute path on the server; "/" for the root
    String last;
    bool at_root() const { return remote.view().equals("/"); }
  };
  class Lease;
  class File;
  class ListDirectory;
  friend class File;
  friend class Lease;

  bool parse(StringView path, Parsed* out) const;
  SharedPointer<Server> find_server(StringView host, bool create);            // (mutex_ held)
  SharedPointer<Server> server_for(StringView host);                          // takes mutex_
  // Puts a copy of the server's settings, changed by `change`, in their place and closes the server's connections.
  template <typename Change> void change_settings(StringView host, Change change);
  void retire_connections(Server& server, List<SharedPointer<Connection>>* idle);   // (mutex_ held)
  void close_retired(List<SharedPointer<Connection>>& idle);
  // A connection of the server for the caller alone, until the lease ends: an idle one, a new one (not connected yet) while the limit
  // allows, else one a file holds between calls; waits while there is none. `expected`, when given, must still be the server's settings.
  // Network for a server that was forgotten (or whose settings are no longer `expected`).
  [[nodiscard]] filesystem::Status acquire(const SharedPointer<Server>& server, const Settings* expected, Lease* lease);
  // This very connection, once nobody uses it. False if it is no longer one of the server's.
  [[nodiscard]] bool acquire_exact(const SharedPointer<Server>& server, const SharedPointer<Connection>& connection, Lease* lease);
  void release(const SharedPointer<Server>& server, const SharedPointer<Connection>& connection);

  filesystem::Status ensure_connected(Connection& c);
  filesystem::Status connect_control(Connection& c, SharedPointer<ITcpSocket>* socket);
  filesystem::Status connect_address(Connection& c, INetworkStack& stack, const IpAddress& address, uint16_t port, uint32_t timeout_ms, SharedPointer<ITcpSocket>* socket);
  filesystem::Status log_in(Connection& c);
  void drop_connection(Connection& c);
  // TLS over `inner`: waits for the handshake and checks (or remembers) the certificate.
  filesystem::Status secure(Connection& c, SharedPointer<ITcpSocket> inner, SharedPointer<ITcpSocket>* out, TlsSocket** tls);
  filesystem::Status read_reply(Connection& c, uint32_t* code, String* text);
  filesystem::Status send_line(Connection& c, StringView line);
  // A command and its reply, on a connection that is made (again) if need be.
  filesystem::Status command(Connection& c, StringView text, uint32_t* code, String* reply);
  filesystem::Status raw_command(Connection& c, StringView text, uint32_t* code, String* reply);
  // `verb` and `argument` as one command.
  filesystem::Status raw_command(Connection& c, StringView verb, StringView argument, uint32_t* code, String* reply);
  filesystem::Status open_data(Connection& c, Data* data);
  filesystem::Status open_passive(Connection& c, Data* data, bool* refused);
  filesystem::Status open_active(Connection& c, Data* data, bool* refused);
  filesystem::Status accept_data(Connection& c, Data* data);
  // Asks for more time for the data connection's mapping when half of it is over (transfers that take longer than a mapping lasts).
  void keep_mapping(Connection& c, Data& data);
  // Opens a data connection and starts `verb path` on it (after REST `rest` if that is above 0); the transfer is then under way.
  // *verb_unknown: the server does not know the verb (500 or 502 to it).
  filesystem::Status start_transfer(Connection& c, StringView verb, StringView path, uint64_t rest, Data* data, bool* verb_unknown = nullptr);
  filesystem::Status data_read(Connection& c, Data& data, ByteView out, uint32_t* got);
  filesystem::Status data_write(Connection& c, Data& data, ConstByteView bytes);
  // Ends a transfer: closes the data connection (after sending what is queued, unless `abort`) and reads the server's last reply.
  filesystem::Status finish_transfer(Connection& c, Data& data, bool abort);
  filesystem::Status list_remote(Connection& c, StringView path, List<filesystem::DirectoryEntry>* entries);
  filesystem::Status stat_remote(Connection& c, const Parsed& where, filesystem::DirectoryEntry* entry);
  filesystem::Status set_unix_mode(Connection& c, const Parsed& where, uint16_t mode);

  IServerNetwork& network_;
  allocators::IAllocator& allocator_;
  FtpEnvironment environment_;
  IPortMapper* mapper_ = nullptr;           // (read and written atomically)
  mutable kernel::Mutex mutex_;             // the servers, their settings, and which connection is whose; never held while the network is waited for
  kernel::ConditionVariable idle_;          // a connection was released
  List<SharedPointer<Server>> servers_;
};

}  // namespace network
