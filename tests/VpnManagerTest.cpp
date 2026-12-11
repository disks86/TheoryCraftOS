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

// The VPN's profile store (profiles, the vault of secrets, accepted server identities, kept in a file) and the manager that runs a
// connection: secrets and questions through the prompter, the tunnel's addresses on the tunnel's stack, routing while it is up, reconnecting
// after a drop, the kill switch, and giving up after a refused password. The tunnels are scripted (each protocol has its own tests).
#include <chrono>
#include <cstdio>
#include <string>
#include <vector>
#include "FileSystem/Ram/RamFileSystem.hpp"
#include "FileSystem/SystemLayout.hpp"
#include "Network/NetworkStackSet.hpp"
#include "Network/Vpn/VpnManager.hpp"
#include "Network/Vpn/VpnService.hpp"
#include "NetworkHarness.hpp"
#include "VpnDhcpServer.hpp"
#include "Utility/Move.hpp"

using namespace network;
using namespace network::vpn;

static int g_failures = 0;
#define CHECK(cond)                                                          \
  do {                                                                       \
    if (!(cond)) {                                                           \
      std::fprintf(stderr, "FAILED %s:%d: %s\n", __FILE__, __LINE__, #cond); \
      ++g_failures;                                                          \
    }                                                                        \
  } while (0)

static std::string str(StringView v) { return std::string(v.data(), v.size()); }

struct CountingRandom final : crypto::IRandom {
  uint32_t state = 12345;
  bool fill(ByteView out) override {
    for (uint8_t& b : out) {
      state ^= state << 13;
      state ^= state >> 17;
      state ^= state << 5;
      b = static_cast<uint8_t>(state);
    }
    return true;
  }
};

static void make_profile(VpnProfile* p, const char* name, const char* server) {
  CHECK(p->name.assign(name));
  CHECK(p->server.assign(server));
}

// ---------------------------------------------------------------- the store

static void test_store() {
  TestAllocator a;
  CountingRandom random;
  filesystem::RamFileSystem files(a);
  uint32_t office = 0, home = 0;
  {
    VpnProfiles store(a, &files);
    store.set_random(&random);
    store.set_vault_rounds(10);
    CHECK(store.persistent() && store.count() == 0);
    VpnProfile p(a);
    make_profile(&p, "Office", "vpn.example.com");
    p.protocol = VpnProtocol::OpenVpn;
    p.port = 1195;
    CHECK(p.settings.set(keys::kUser, "alice"));
    CHECK(p.settings.set(keys::kRoutes, "10.0.0.0/8\n172.16.0.0/12"));
    office = store.add(p);
    CHECK(office != 0);
    const char* why = nullptr;
    CHECK(store.add(p, &why) == 0 && why);              // (the name is taken, whatever its case)
    CHECK(p.name.assign("OFFICE ") && store.add(p) == 0);
    make_profile(&p, "Home", "203.0.113.9");
    p.protocol = VpnProtocol::WireGuard;
    p.port = 0;
    p.settings.clear();
    CHECK(p.settings.set_bool(keys::kAutoConnect, true));
    home = store.add(p);
    CHECK(home != 0 && home != office);
    make_profile(&p, "Broken", "not a host");
    CHECK(store.add(p, &why) == 0);
    List<uint32_t> ids(a);
    store.ids(&ids);
    CHECK(ids.count() == 2 && ids[0] == home && ids[1] == office);   // (by name)
    String name(a);
    CHECK(store.unique_name("Office", &name) && str(name.view()) == "Office 2");
    CHECK(store.find("office") == office);
    List<uint32_t> autos(a);
    store.auto_connect_ids(&autos);
    CHECK(autos.count() == 1 && autos[0] == home);

    // The vault: nothing can be kept before there is a master password.
    CHECK(!store.has_master() && !store.unlocked());
    CHECK(!store.store_secret(office, secrets::kPassword, "hunter2"));
    CHECK(store.set_master("", "correct horse"));
    CHECK(store.unlocked());
    CHECK(store.store_secret(office, secrets::kPassword, "hunter2"));
    CHECK(store.store_secret(office, secrets::kTlsAuthKey, std::string(3000, 'k').c_str()));
    CHECK(!store.store_secret(office, "bad name", "x"));
    CHECK(!store.store_secret(999, secrets::kPassword, "x"));
    String secret(a);
    CHECK(store.secret(office, secrets::kPassword, &secret) && str(secret.view()) == "hunter2");
    CHECK(store.secret(office, secrets::kTlsAuthKey, &secret) && secret.size() == 3000);
    CHECK(!store.secret(home, secrets::kPassword, &secret));
    store.lock();
    CHECK(!store.secret(office, secrets::kPassword, &secret) && store.has_secret(office, secrets::kPassword));
    CHECK(!store.unlock("wrong"));
    CHECK(store.unlock("correct horse"));
    // The master password changes: the secrets follow.
    CHECK(!store.set_master("wrong", "new one"));
    CHECK(store.set_master("correct horse", "new one"));
    CHECK(store.secret(office, secrets::kPassword, &secret) && str(secret.view()) == "hunter2");

    // An accepted server identity.
    HostTrust trust(a);
    uint8_t fp[32];
    for (int i = 0; i < 32; ++i) fp[i] = static_cast<uint8_t>(i);
    CHECK(trust.check("openvpn:vpn.example.com:1195", fp) == HostTrust::Result::New);
    CHECK(store.save_known_servers(trust));
  }
  // Everything is in the file.
  {
    VpnProfiles store(a, &files);
    store.set_random(&random);
    CHECK(store.count() == 2);
    VpnProfile p(a);
    CHECK(store.get(office, &p) && str(p.name.view()) == "Office" && p.protocol == VpnProtocol::OpenVpn && p.port == 1195 &&
          str(p.settings.get(keys::kRoutes)) == "10.0.0.0/8\n172.16.0.0/12");
    CHECK(store.has_master() && !store.unlocked() && store.has_secret(office, secrets::kPassword));
    CHECK(store.unlock("new one"));
    String secret(a);
    CHECK(store.secret(office, secrets::kPassword, &secret) && str(secret.view()) == "hunter2");
    HostTrust trust(a);
    store.load_known_servers(trust);
    uint8_t fp[32];
    CHECK(trust.known("openvpn:vpn.example.com:1195", fp) && fp[31] == 31);
    // Update and remove.
    CHECK(p.name.assign("Head office") && store.update(p));
    CHECK(store.find("Office") == 0 && store.find("Head Office") == office);
    CHECK(store.remove(office));
    CHECK(!store.has_secret(office, secrets::kPassword) && store.count() == 1);
    CHECK(store.reset_vault() && !store.has_master());
  }
}

// The binding of a secret to its profile and name, checked through the file: a row copied to another profile does not open.
static void test_vault_binding() {
  TestAllocator a;
  CountingRandom random;
  filesystem::RamFileSystem files(a);
  uint32_t first = 0, second = 0;
  {
    VpnProfiles store(a, &files);
    store.set_random(&random);
    store.set_vault_rounds(10);
    VpnProfile p(a);
    make_profile(&p, "A", "a.example");
    first = store.add(p);
    make_profile(&p, "B", "b.example");
    second = store.add(p);
    CHECK(store.set_master("", "m") && store.store_secret(first, secrets::kPassword, "one"));
  }
  {
    database::local::LocalDatabase db(a, &files, filesystem::layout::kVpnDatabase);
    CHECK(db.open() == database::DbStatus::Ok);
    database::local::LocalConnection c(a, db);
    // (copies of the first profile's sealed password: as the second profile's password, and as the first profile's pre-shared key)
    UniquePointer<database::IResultSet> rows;
    CHECK(c.execute("SELECT secret FROM secrets", &rows) == database::DbStatus::Ok && rows && rows->row_count() == 1);
    String sealed(a);
    CHECK(rows && sealed.assign(rows->text(0, 0)));
    const database::DbParam moved[] = {database::DbParam::from_int(second), database::DbParam::from_text("password"), database::DbParam::from_text(sealed.view())};
    const database::DbParam renamed[] = {database::DbParam::from_int(first), database::DbParam::from_text("psk"), database::DbParam::from_text(sealed.view())};
    CHECK(c.execute("INSERT INTO secrets VALUES (?, ?, ?)", ArrayView<const database::DbParam>(moved, 3), nullptr) == database::DbStatus::Ok);
    CHECK(c.execute("INSERT INTO secrets VALUES (?, ?, ?)", ArrayView<const database::DbParam>(renamed, 3), nullptr) == database::DbStatus::Ok);
  }
  {
    VpnProfiles store(a, &files);
    CHECK(store.unlock("m"));
    String s(a);
    CHECK(store.secret(first, secrets::kPassword, &s) && str(s.view()) == "one");
    CHECK(store.has_secret(second, secrets::kPassword) && !store.secret(second, secrets::kPassword, &s));
    CHECK(store.has_secret(first, secrets::kPresharedKey) && !store.secret(first, secrets::kPresharedKey, &s));
  }
}

// ---------------------------------------------------------------- the manager

// A tunnel that does what the test says.
struct ScriptTunnel final : IVpnTunnel {
  TunnelEnvironment env;
  TunnelAddresses given;
  TunnelState state_ = TunnelState::Idle;
  TunnelError error_ = TunnelError::None;
  std::string error_text_;
  std::vector<std::vector<uint8_t>>* sent;
  bool need_password = false;
  std::string expected_password;
  bool check_identity = false;
  bool* drop;   // set by the test: the server goes away
  bool movable = false;   // network_changed() carries on over the new network (as IKEv2 with MOBIKE does)
  std::vector<INetworkStack*>* moves = nullptr;
  bool* grow = nullptr;       // set by the test: the server assigns one more address while the tunnel is up
  bool* redirect = nullptr;   // set by the test: the server sends the tunnel to 198.51.100.7 (by name), which gives another address
  INetworkStack* redirected_over = nullptr;
  bool retries = false;   // retries_by_itself(), as OpenVPN's tunnel (connect-retry-max) does
  bool inside = false;    // the handshake finds this computer inside the corporate network: TunnelState::Inside, no tunnel
  vpntest::DhcpInformServer* dhcp = nullptr;   // the server behind answers DHCPINFORM (as RRAS's relay agent does)
  std::vector<std::vector<uint8_t>> answers;   // its answers, delivered at the next poll
  explicit ScriptTunnel(const TunnelEnvironment& e) : env(e), sent(nullptr), drop(nullptr) {}
  bool retries_by_itself() const override { return retries; }
  bool network_changed(INetworkStack& transport) override {
    if (moves) moves->push_back(&transport);
    if (!movable) return false;
    env.transport = &transport;
    return true;
  }
  bool start() override {
    if (need_password) {
      String pw(*env.allocator);
      if (!env.secrets->secret(secrets::kPassword, &pw)) return failed(TunnelError::Cancelled, "No password was given.");
      if (str(pw.view()) != expected_password) {
        state_ = TunnelState::Connecting;   // (the server says no a moment later)
        error_ = TunnelError::Authentication;
        return true;
      }
    }
    if (check_identity) {
      uint8_t fp[32] = {7};
      if (!env.secrets->confirm_identity("test:server", fp, "a test certificate")) return failed(TunnelError::ServerIdentity, "The server's identity was refused.");
    }
    state_ = TunnelState::Connecting;
    return true;
  }
  bool failed(TunnelError e, const char* text) {
    state_ = TunnelState::Failed;
    error_ = e;
    error_text_ = text;
    return false;
  }
  void poll() override {
    if (state_ == TunnelState::Up && !answers.empty()) {
      std::vector<std::vector<uint8_t>> now;
      now.swap(answers);
      for (const auto& p : now) env.sink->deliver(ConstByteView(p.data(), p.size()));
    }
    if (state_ == TunnelState::Connecting) {
      if (drop && *drop) {
        state_ = TunnelState::Failed;
        error_ = TunnelError::Timeout;
        error_text_ = "The server does not answer.";
        return;
      }
      if (error_ == TunnelError::Authentication) {
        state_ = TunnelState::Failed;
        error_text_ = "The server refused the password.";
        return;
      }
      env.sink->log("handshake done");
      state_ = inside ? TunnelState::Inside : TunnelState::Up;
    } else if (state_ == TunnelState::Inside && drop && *drop) {
      state_ = TunnelState::Failed;
      error_ = TunnelError::Timeout;
      error_text_ = "The internal gateway ended the session.";
    } else if (state_ == TunnelState::Up && grow && *grow) {
      *grow = false;
      (void)given.add_address(IpAddress(Ipv4Address::make(172, 31, 9, 2)), 24);
    } else if (state_ == TunnelState::Up && redirect && *redirect) {
      *redirect = false;
      IpAddress target;
      if (!env.locator || !env.locator->resolve("198.51.100.7", &target)) {
        failed(TunnelError::Unreachable, "The new server's name was not found.");
        return;
      }
      redirected_over = env.locator->move_server(target);
      if (!redirected_over) {
        failed(TunnelError::Unreachable, "No network reaches the new server.");
        return;
      }
      env.transport = redirected_over;
      given.ipv4 = Ipv4Address::make(10, 99, 0, 3);
    } else if (state_ == TunnelState::Up && drop && *drop) {
      state_ = TunnelState::Failed;
      error_ = TunnelError::Timeout;
      error_text_ = "The server stopped answering.";
    }
  }
  bool send_packet(ConstByteView p) override {
    if (state_ != TunnelState::Up) return false;
    sent->emplace_back(p.data(), p.data() + p.size());
    std::vector<uint8_t> answer;
    if (dhcp && dhcp->handle(p.data(), p.size(), &answer) && !answer.empty()) answers.push_back(answer);
    return true;
  }
  void stop() override { state_ = TunnelState::Closed; }
  TunnelState state() const override { return state_; }
  TunnelError error() const override { return error_; }
  StringView error_text() const override { return StringView(error_text_.data(), error_text_.size()); }
  const TunnelAddresses& addresses() const override { return given; }
  TunnelStatistics statistics() const override { return TunnelStatistics{}; }
  StringView description() const override { return inside ? "inside the corporate network" : "Script cipher"; }
};

struct Prompter final : IVpnPrompter {
  std::string master = "vault pw", password = "s3cret";
  bool remember = true, trust = true, cancel = false;
  int unlocks = 0, secrets_asked = 0, identities = 0;
  bool last_changed = false;
  VpnProfiles* vault = nullptr;
  bool unlock_vault(bool create) override {
    VpnProfiles& profiles = *vault;
    ++unlocks;
    if (cancel) return false;
    return create ? profiles.set_master("", StringView(master.data(), master.size())) : profiles.unlock(StringView(master.data(), master.size()));
  }
  bool ask_secret(StringView, StringView, String* value, bool* remember_it) override {
    ++secrets_asked;
    if (cancel) return false;
    *remember_it = remember;
    return value->assign(StringView(password.data(), password.size()));
  }
  bool ask(StringView, StringView, StringView, bool, String* answer) override { return !cancel && answer->assign("123456"); }
  bool confirm_identity(StringView, StringView, const uint8_t (&)[32], StringView, bool changed) override {
    ++identities;
    last_changed = changed;
    return trust;
  }
};

struct Bed {
  TestAllocator a;
  FakeClock clock;
  Wire wire;
  FakeNic eth{&wire, 0, 1}, other{&wire, 1, 2};
#ifdef VPN_THREAD_TEST
  // (the stacks' and the manager's threads read the clock at once: a real one, not the test's stepped one)
  struct RealClock final : hardware::IClock {
    const char* name() const override { return "steady clock"; }
    bool initialize() override { return true; }
    void shutdown() override {}
    uint64_t now_us() const override {
      return uint64_t(std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
    }
  } real_clock;
  NetworkStackSet stacks{real_clock, a};
#else
  NetworkStackSet stacks{clock, a};
#endif
  CountingRandom random;
  VpnProfiles profiles{a, nullptr};
  HostTrust known{a};
  VpnManager manager{a, stacks, profiles, random, nullptr, known};
  Prompter prompter;
  std::vector<std::vector<uint8_t>> sent;
  bool drop = false, redirect = false;
  bool self_retrying = false;
  bool need_password = false, check_identity = false;
  bool full_tunnel_from_server = true;
  bool several_addresses = false;   // the server assigns 172.31.5.2/24 beside 10.99.0.2, and fd31::2/64 and fd31::3/64
  bool grow = false;
  bool split_dns_rule = false;   // the server sends "lab.example" (and a name under it) to a server of its own, 10.99.0.77
  bool movable = false;
  bool inside = false;
  VpnProtocol protocol = VpnProtocol::WireGuard;   // the profiles add() makes
  vpntest::DhcpInformServer* dhcp = nullptr;
  int tunnels_made = 0;
  std::vector<INetworkStack*> moves, transports;

  Bed() {
    wire.clock = &clock;
    eth.peer = &other;
    other.peer = &eth;
    profiles.set_random(&random);
    profiles.set_vault_rounds(10);
    assert(stacks.add(eth));
    IpConfiguration lan;
    lan.address = Ipv4Address::make(192, 168, 1, 10);
    lan.netmask = Ipv4Address::make(255, 255, 255, 0);
    lan.gateway = Ipv4Address::make(192, 168, 1, 1);
    lan.dns = Ipv4Address::make(192, 168, 1, 1);
    stacks.at(0)->configure(lan);
    prompter.vault = &profiles;
    manager.set_prompter(&prompter);
    manager.set_tunnel_factory(&Bed::make, this);
  }
  ~Bed() {
    manager.stop();
    stacks.clear();
  }
  static UniquePointer<IVpnTunnel> make(const TunnelEnvironment& env, void* self) {
    Bed& bed = *static_cast<Bed*>(self);
    ++bed.tunnels_made;
    UniquePointer<ScriptTunnel> t = UniquePointer<ScriptTunnel>::make(*env.allocator, env);
    t->sent = &bed.sent;
    t->drop = &bed.drop;
    t->redirect = &bed.redirect;
    t->grow = &bed.grow;
    t->movable = bed.movable;
    t->retries = bed.self_retrying;
    t->inside = bed.inside;
    t->dhcp = bed.dhcp;
    t->moves = &bed.moves;
    bed.transports.push_back(env.transport);
    t->need_password = bed.need_password;
    t->expected_password = "s3cret";
    t->check_identity = bed.check_identity;
    t->given.ipv4 = Ipv4Address::make(10, 99, 0, 2);
    t->given.ipv4_prefix = 24;
    if (bed.several_addresses) {
      Ipv6Address first, second;
      (void)parse_ipv6("fd31::2", &first);
      (void)parse_ipv6("fd31::3", &second);
      CHECK(t->given.add_address(IpAddress(Ipv4Address::make(172, 31, 5, 2)), 24) && t->given.add_address(IpAddress(first), 64) &&
            t->given.add_address(IpAddress(second), 64));
    }
    (void)t->given.add_dns(IpAddress(Ipv4Address::make(10, 99, 0, 1)));
    (void)t->given.set_domain("corp.example");
    if (bed.split_dns_rule) {
      const IpAddress lab_dns[] = {IpAddress(Ipv4Address::make(10, 99, 0, 77))};
      (void)t->given.add_dns_rule("lab.example, *.build.example", ArrayView<const IpAddress>(lab_dns, 1));
    }
    if (bed.full_tunnel_from_server) {
      t->given.default_route = true;
    } else {
      IpPrefix ten;
      (void)parse_prefix("10.0.0.0/8", &ten);
      (void)t->given.add_route(ten);
    }
    return UniquePointer<IVpnTunnel>(util::move(t));
  }
  // Runs the manager (no thread) until `done`, the clock moving a millisecond a step.
  bool run_until(const std::function<bool()>& done, int max_ms = 5000) {
    for (int i = 0; i < max_ms; ++i) {
      manager.step();
      stacks.poll();
      if (done()) return true;
      clock.us += 1000;
    }
    return done();
  }
  VpnState state() { return manager.status().state; }
  uint32_t add(const char* name, std::initializer_list<std::pair<const char*, const char*>> settings) {
    VpnProfile p(a);
    make_profile(&p, name, "203.0.113.5");
    p.protocol = protocol;
    for (auto& kv : settings) CHECK(p.settings.set(kv.first, kv.second));
    const uint32_t id = profiles.add(p);
    CHECK(id != 0);
    return id;
  }
};

static const IpAddress kInternet(Ipv4Address::make(93, 184, 216, 34));
static const IpAddress kServer(Ipv4Address::make(203, 0, 113, 5));
static const IpAddress kPrinter(Ipv4Address::make(192, 168, 1, 50));

static void test_connect_and_route() {
  Bed bed;
  const uint32_t id = bed.add("Office", {});
  CHECK(bed.manager.connect(id) == false);   // (not started: the request waits for the thread, which the test runs itself)
  CHECK(bed.run_until([&] { return bed.state() == VpnState::Connected; }));
  const VpnStatus s = bed.manager.status();
  CHECK(s.profile_id == id && std::string(s.profile_name) == "Office" && std::string(s.description) == "Script cipher" && s.full_tunnel);
  CHECK(s.addresses.ipv4 == Ipv4Address::make(10, 99, 0, 2));
  const int32_t index = bed.manager.tunnel_stack_index();
  CHECK(index == 1 && bed.stacks.count() == 2 && bed.stacks.kind(1) == NetworkStackSet::StackKind::Tunnel);
  NetworkStack* vpn = bed.stacks.at(1);
  NetworkStack* phys = bed.stacks.at(0);
  CHECK(bed.stacks.route(kInternet) == vpn && bed.stacks.route(kServer) == phys && bed.stacks.route(kPrinter) == phys);
  CHECK(bed.stacks.dns_stack("example.com") == vpn && bed.stacks.default_stack() == vpn);
  // A UDP datagram to the internet comes out of the tunnel as an IPv4 packet from the tunnel's address.
  auto socket = bed.stacks.default_stack()->udp_open(0);
  CHECK(socket);
  const char hello[] = "hello through the tunnel";
  CHECK(socket->send_to(Ipv4Address::make(93, 184, 216, 34), 9999, ConstByteView(reinterpret_cast<const uint8_t*>(hello), sizeof hello)));
  CHECK(bed.run_until([&] { return !bed.sent.empty(); }, 2000));
  CHECK(!bed.sent.empty() && bed.sent[0].size() == 20 + 8 + sizeof hello && bed.sent[0][12] == 10 && bed.sent[0][15] == 2 && bed.sent[0][16] == 93);
  // Disconnect: all back to the physical network.
  bed.manager.disconnect();
  CHECK(bed.run_until([&] { return bed.state() == VpnState::Disconnected; }));
  CHECK(bed.stacks.route(kInternet) == phys && bed.stacks.default_stack() == phys && bed.manager.status().profile_id == 0);
  List<String> log(bed.a);
  bed.manager.log_lines(&log);
  bool saw = false;
  for (const String& line : log) saw |= str(line.view()) == "handshake done";
  CHECK(saw);
  // Connecting again reuses the same tunnel stack.
  bed.manager.connect(id);
  CHECK(bed.run_until([&] { return bed.state() == VpnState::Connected; }));
  CHECK(bed.stacks.count() == 2 && bed.manager.tunnel_stack_index() == 1);
}

// Inside the corporate network (TunnelState::Inside): no interface, no route, no kill switch; the state says so; a session the gateway
// ends is made again, and finds the computer outside this time.
static void test_inside() {
  Bed bed;
  bed.inside = true;
  const uint32_t id = bed.add("Office", {{keys::kKillSwitch, "1"}});
  bed.manager.connect(id);
  CHECK(bed.run_until([&] { return bed.state() == VpnState::Inside; }));
  VpnStatus s = bed.manager.status();
  CHECK(s.profile_id == id && std::string(s.description) == "inside the corporate network" && s.error == TunnelError::None);
  CHECK(s.addresses.ipv4.is_unspecified() && !s.full_tunnel && !s.kill_switch_blocking && s.connected_ms != 0);
  NetworkStack* phys = bed.stacks.at(0);
  CHECK(bed.stacks.route(kInternet) == phys && bed.stacks.default_stack() == phys && bed.stacks.dns_stack("example.com") == phys);
  CHECK(bed.stacks.route(IpAddress(Ipv4Address::make(10, 99, 0, 7))) == phys);
  CHECK(std::string(vpn_state_name(VpnState::Inside)) == "Inside the corporate network");
  bed.run_until([] { return false; }, 3000);
  CHECK(bed.state() == VpnState::Inside);
  // The internal gateway ends the session: connected again from the start; now outside, a tunnel.
  const int made = bed.tunnels_made;
  bed.inside = false;
  bed.drop = true;
  CHECK(bed.run_until([&] { return bed.tunnels_made > made; }, 5000));
  CHECK(!bed.manager.status().kill_switch_blocking && bed.stacks.route(kInternet) == phys);   // (nothing went through a VPN: nothing to hold back)
  bed.drop = false;
  CHECK(bed.run_until([&] { return bed.state() == VpnState::Connected; }, 5000));
  CHECK(bed.stacks.route(kInternet) != phys);
  bed.manager.disconnect();
  CHECK(bed.run_until([&] { return bed.state() == VpnState::Disconnected; }));
  // Inside, then disconnected by the user: nothing left behind.
  bed.inside = true;
  bed.manager.connect(id);
  CHECK(bed.run_until([&] { return bed.state() == VpnState::Inside; }));
  bed.manager.disconnect();
  CHECK(bed.run_until([&] { return bed.state() == VpnState::Disconnected; }));
  CHECK(bed.stacks.route(kInternet) == phys && !bed.manager.status().kill_switch_blocking);
}

static void test_split_tunnel() {
  Bed bed;
  bed.full_tunnel_from_server = false;
  const uint32_t id = bed.add("Split", {{keys::kRoutes, "172.16.0.0/12"}, {keys::kDnsDomains, "intranet.example"}});
  bed.manager.connect(id);
  CHECK(bed.run_until([&] { return bed.state() == VpnState::Connected; }));
  NetworkStack* vpn = bed.stacks.at(1);
  NetworkStack* phys = bed.stacks.at(0);
  CHECK(!bed.manager.status().full_tunnel);
  CHECK(bed.stacks.route(IpAddress(Ipv4Address::make(10, 1, 2, 3))) == vpn);         // the server's route
  CHECK(bed.stacks.route(IpAddress(Ipv4Address::make(172, 20, 0, 1))) == vpn);       // the profile's
  CHECK(bed.stacks.route(kInternet) == phys);
  CHECK(bed.stacks.dns_stack("a.corp.example") == vpn && bed.stacks.dns_stack("x.intranet.example") == vpn && bed.stacks.dns_stack("example.com") == phys);
  bed.manager.disconnect();
  CHECK(bed.run_until([&] { return bed.state() == VpnState::Disconnected; }));
  // The profile says full tunnel: the server's split routes do not make it a split one.
  const uint32_t full = bed.add("Forced full", {{keys::kFullTunnel, "1"}, {keys::kIgnoreServerDns, "1"}, {keys::kDns, "9.9.9.9"}});
  bed.manager.connect(full);
  CHECK(bed.run_until([&] { return bed.state() == VpnState::Connected; }));
  CHECK(bed.manager.status().full_tunnel && bed.stacks.route(kInternet) == vpn);
  CHECK(bed.manager.status().addresses.dns_count == 1 && bed.manager.status().addresses.dns[0] == IpAddress(Ipv4Address::make(9, 9, 9, 9)));
}

// A tunnel with several addresses: each goes on the tunnel's stack, its subnets go through the tunnel even in a split tunnel, the status
// has them all, and an address the server adds later is put on too.
static void test_several_addresses() {
  Bed bed;
  bed.full_tunnel_from_server = false;
  bed.several_addresses = true;
  const uint32_t id = bed.add("Several", {});
  bed.manager.connect(id);
  CHECK(bed.run_until([&] { return bed.state() == VpnState::Connected; }));
  NetworkStack* vpn = bed.stacks.at(1);
  NetworkStack* phys = bed.stacks.at(0);
  const VpnStatus s = bed.manager.status();
  CHECK(s.addresses.address_count() == 4 && s.addresses.has_address(IpAddress(Ipv4Address::make(172, 31, 5, 2))));
  Ipv6Address second;
  CHECK(parse_ipv6("fd31::3", &second));
  CHECK(vpn->has_address(IpAddress(Ipv4Address::make(172, 31, 5, 2))) && vpn->has_address(IpAddress(second)));
  CHECK(vpn->has_address(IpAddress(Ipv4Address::make(10, 99, 0, 2))) && !phys->has_address(IpAddress(Ipv4Address::make(172, 31, 5, 2))));
  CHECK(bed.stacks.route(IpAddress(Ipv4Address::make(172, 31, 5, 77))) == vpn);   // (on a tunnel address's subnet: no route needed)
  CHECK(bed.stacks.route(IpAddress(Ipv4Address::make(172, 31, 6, 77))) == phys);
  CHECK(bed.stacks.route(kInternet) == phys);
  // A packet from the secondary address goes out of the tunnel with it as its source.
  auto socket = vpn->udp_open_at(IpAddress(Ipv4Address::make(172, 31, 5, 2)), 0, IpFamilies::V4);
  CHECK(socket);
  bed.sent.clear();
  const uint8_t hello[4] = {1, 2, 3, 4};
  CHECK(socket && socket->send_to(Ipv4Address::make(10, 1, 2, 3), 9999, ConstByteView(hello)));
  CHECK(bed.run_until([&] { return !bed.sent.empty(); }, 2000));
  CHECK(!bed.sent.empty() && bed.sent[0][12] == 172 && bed.sent[0][13] == 31 && bed.sent[0][14] == 5 && bed.sent[0][15] == 2);
  // The server adds an address: the manager sees the change and puts it on.
  bed.grow = true;
  CHECK(bed.run_until([&] { return vpn->has_address(IpAddress(Ipv4Address::make(172, 31, 9, 2))); }, 3000));
  CHECK(bed.manager.status().addresses.address_count() == 5 && bed.stacks.route(IpAddress(Ipv4Address::make(172, 31, 9, 1))) == vpn);
  bed.manager.disconnect();
  CHECK(bed.run_until([&] { return bed.state() == VpnState::Disconnected; }));
  CHECK(!vpn->has_address(IpAddress(Ipv4Address::make(172, 31, 5, 2))) && !vpn->has_address(IpAddress(second)));
  CHECK(bed.stacks.route(IpAddress(Ipv4Address::make(172, 31, 5, 77))) == phys);
}

// Split DNS by domain: the server's rule's domains are resolved inside the tunnel, by the rule's own server; the profile's
// ignore_server_dns drops the rules with the rest of the server's DNS.
static void test_split_dns_rules() {
  Bed bed;
  bed.full_tunnel_from_server = false;
  bed.split_dns_rule = true;
  const uint32_t id = bed.add("Split DNS", {});
  bed.manager.connect(id);
  CHECK(bed.run_until([&] { return bed.state() == VpnState::Connected; }));
  NetworkStack* vpn = bed.stacks.at(1);
  NetworkStack* phys = bed.stacks.at(0);
  CHECK(bed.manager.status().addresses.dns_rule_count == 1 && vpn->dns_resolver().domain_server_rules() == 2);
  CHECK(bed.stacks.dns_stack("x.lab.example") == vpn && bed.stacks.dns_stack("a.build.example") == vpn && bed.stacks.dns_stack("a.corp.example") == vpn);
  CHECK(bed.stacks.dns_stack("example.com") == phys);
  // the query goes into the tunnel, to the rule's server
  bed.sent.clear();
  SharedPointer<IDnsQuery> q = vpn->dns().query("x.lab.example");
  CHECK(q && q->status() == DnsStatus::Pending);
  CHECK(bed.run_until([&] { return !bed.sent.empty(); }, 2000));
  CHECK(!bed.sent.empty() && bed.sent[0].size() > 28 && bed.sent[0][9] == 17 && bed.sent[0][16] == 10 && bed.sent[0][17] == 99 && bed.sent[0][18] == 0 &&
        bed.sent[0][19] == 77 && bed.sent[0][22] == 0 && bed.sent[0][23] == 53);
  // a name under the server's general domain goes to its general server
  bed.sent.clear();
  SharedPointer<IDnsQuery> general = vpn->dns().query("host.corp.example");
  CHECK(bed.run_until([&] { return !bed.sent.empty(); }, 2000));
  CHECK(!bed.sent.empty() && bed.sent[0][19] == 1 && bed.sent[0][23] == 53);
  bed.manager.disconnect();
  CHECK(bed.run_until([&] { return bed.state() == VpnState::Disconnected; }));
  CHECK(vpn->dns_resolver().domain_server_rules() == 0);
  // ignore_server_dns: no rules
  const uint32_t own = bed.add("Own DNS", {{keys::kIgnoreServerDns, "1"}, {keys::kDns, "9.9.9.9"}});
  bed.manager.connect(own);
  CHECK(bed.run_until([&] { return bed.state() == VpnState::Connected; }));
  CHECK(bed.manager.status().addresses.dns_rule_count == 0 && vpn->dns_resolver().domain_server_rules() == 0);
  CHECK(bed.stacks.dns_stack("x.lab.example") == phys);
}

static void test_reconnect_and_kill_switch() {
  Bed bed;
  const uint32_t id = bed.add("Guarded", {{keys::kKillSwitch, "1"}, {keys::kAllowLan, "1"}});
  bed.manager.connect(id);
  CHECK(bed.run_until([&] { return bed.state() == VpnState::Connected; }));
  NetworkStack* phys = bed.stacks.at(0);
  // The server goes away: reconnecting, and meanwhile nothing leaks.
  bed.drop = true;
  CHECK(bed.run_until([&] { return bed.state() == VpnState::Reconnecting; }));
  VpnStatus s = bed.manager.status();
  CHECK(s.kill_switch_blocking && s.error == TunnelError::Timeout && s.retry_in_ms == 1000);
  CHECK(bed.stacks.route(kInternet) == nullptr && bed.stacks.default_stack() == nullptr && bed.stacks.dns_stack("example.com") == nullptr);
  CHECK(bed.stacks.route(kServer) == phys && bed.stacks.route(kPrinter) == phys);
  // It tries again after a second (and fails again while the server is away, waiting longer).
  const int before = bed.tunnels_made;
  CHECK(bed.run_until([&] { return bed.tunnels_made > before && bed.state() == VpnState::Reconnecting && bed.manager.status().retry_in_ms > 1000; }, 3000));
  CHECK(bed.manager.status().retry_in_ms == 2000);
  bed.drop = false;
  CHECK(bed.run_until([&] { return bed.state() == VpnState::Connected; }, 5000));
  CHECK(!bed.manager.status().kill_switch_blocking && bed.stacks.route(kInternet) == bed.stacks.at(1));
  // Without the kill switch a drop leaves the physical network usable while reconnecting.
  bed.manager.disconnect();
  CHECK(bed.run_until([&] { return bed.state() == VpnState::Disconnected; }));
  CHECK(bed.stacks.route(kInternet) == phys);
  const uint32_t open = bed.add("Open", {{keys::kReconnect, "1"}});
  bed.manager.connect(open);
  CHECK(bed.run_until([&] { return bed.state() == VpnState::Connected; }));
  bed.drop = true;
  CHECK(bed.run_until([&] { return bed.state() == VpnState::Reconnecting; }));
  CHECK(!bed.manager.status().kill_switch_blocking && bed.stacks.route(kInternet) == phys);
  // No reconnecting: a drop is a failure, and the kill switch stays until the user disconnects.
  bed.drop = false;
  bed.manager.disconnect();
  CHECK(bed.run_until([&] { return bed.state() == VpnState::Disconnected; }));
  const uint32_t once = bed.add("Once", {{keys::kReconnect, "0"}, {keys::kKillSwitch, "1"}});
  bed.manager.connect(once);
  CHECK(bed.run_until([&] { return bed.state() == VpnState::Connected; }));
  bed.drop = true;
  CHECK(bed.run_until([&] { return bed.state() == VpnState::Failed; }));
  CHECK(bed.manager.status().kill_switch_blocking && bed.stacks.route(kInternet) == nullptr);
  bed.manager.disconnect();
  CHECK(bed.run_until([&] { return bed.state() == VpnState::Disconnected; }));
  CHECK(!bed.manager.status().kill_switch_blocking && bed.stacks.route(kInternet) == phys);
}

// A tunnel that does its own retrying (OpenVPN: connect-retry-max rounds through its servers, or for ever) is not tried again by the
// manager when it could not reach a server before it was up; one that does not is, three times. A drop once up is reconnected either way.
static void test_tunnel_that_retries_by_itself() {
  for (const bool self : {false, true}) {
    Bed bed;
    bed.self_retrying = self;
    bed.drop = true;
    const uint32_t id = bed.add(self ? "Self" : "Managed", {{keys::kReconnect, "1"}});
    bed.manager.connect(id);
    CHECK(bed.run_until([&] { return bed.state() == VpnState::Failed; }, 20000));
    CHECK(bed.tunnels_made == (self ? 1 : 3));
    if (bed.tunnels_made != (self ? 1 : 3)) std::fprintf(stderr, "  %d tunnels made\n", bed.tunnels_made);
    CHECK(bed.manager.status().error == TunnelError::Timeout);
    bed.manager.disconnect();
    CHECK(bed.run_until([&] { return bed.state() == VpnState::Disconnected; }));
    bed.drop = false;
    bed.manager.connect(id);
    CHECK(bed.run_until([&] { return bed.state() == VpnState::Connected; }));
    const int before = bed.tunnels_made;
    bed.drop = true;
    CHECK(bed.run_until([&] { return bed.state() == VpnState::Reconnecting; }));
    bed.drop = false;
    CHECK(bed.run_until([&] { return bed.state() == VpnState::Connected; }, 5000));
    CHECK(bed.tunnels_made == before + 1);
  }
}

// Another physical network reaches the server (the Ethernet cable came out, Wi-Fi took over): the tunnel is told, and one that cannot
// move with it is connected again at once over the new network.
static void test_network_change() {
  for (const bool movable : {true, false}) {
    Bed bed;
    bed.movable = movable;
    const uint32_t id = bed.add("Roaming", {{keys::kKillSwitch, "1"}});
    bed.manager.connect(id);
    CHECK(bed.run_until([&] { return bed.state() == VpnState::Connected; }));
    NetworkStack* ethernet = bed.stacks.at(0);
    CHECK(bed.transports.size() == 1 && bed.transports[0] == ethernet);
    // Stays put while nothing changes.
    CHECK(!bed.run_until([&] { return !bed.moves.empty(); }, 3000));
    CHECK(bed.stacks.add(bed.other));
    NetworkStack* wifi = bed.stacks.at(bed.stacks.count() - 1);
    IpConfiguration c;
    c.address = Ipv4Address::make(172, 20, 1, 7);
    c.netmask = Ipv4Address::make(255, 255, 0, 0);
    c.gateway = Ipv4Address::make(172, 20, 0, 1);
    wifi->configure(c);
    ethernet->configure(IpConfiguration());
    CHECK(bed.run_until([&] { return !bed.moves.empty(); }, 3000));
    CHECK(!bed.moves.empty() && bed.moves[0] == wifi);
    List<String> log(bed.a);
    if (movable) {
      CHECK(bed.state() == VpnState::Connected && bed.tunnels_made == 1);
      CHECK(!bed.run_until([&] { return bed.moves.size() > 1 || bed.state() != VpnState::Connected; }, 3000));   // (told once)
      bed.manager.log_lines(&log);
      bool saw = false;
      for (const String& line : log) saw |= str(line.view()) == "The network changed; the connection moved to it.";
      CHECK(saw);
    } else {
      // Connected again over the new network, without waiting for a retry delay; the kill switch held meanwhile.
      CHECK(bed.run_until([&] { return bed.tunnels_made == 2 && bed.state() == VpnState::Connected; }, 3000));
      CHECK(bed.transports.size() == 2 && bed.transports[1] == wifi);
      bed.manager.log_lines(&log);
      bool saw = false;
      for (const String& line : log) saw |= str(line.view()) == "The network changed; connecting again.";
      CHECK(saw);
    }
    CHECK(bed.stacks.route(kServer) == wifi);
    bed.manager.disconnect();
    CHECK(bed.run_until([&] { return bed.state() == VpnState::Disconnected; }));
  }
}

static void test_redirected_server() {
  // A tunnel the server sends to another server (IKEv2 redirects): the name is looked up over the physical network, the new server is kept
  // out of the tunnel (also by the kill switch), the old one no longer, and the new addresses the tunnel was given are applied.
  Bed bed;
  const uint32_t id = bed.add("Redirected", {{keys::kKillSwitch, "1"}});
  bed.manager.connect(id);
  CHECK(bed.run_until([&] { return bed.state() == VpnState::Connected; }));
  NetworkStack* phys = bed.stacks.at(0);
  const int32_t index = bed.manager.tunnel_stack_index();
  CHECK(index >= 0);
  NetworkStack* vpn = bed.stacks.at(static_cast<uint32_t>(index));
  const IpAddress moved_to(Ipv4Address::make(198, 51, 100, 7));
  CHECK(bed.stacks.route(kServer) == phys && bed.stacks.route(moved_to) == vpn);
  bed.redirect = true;
  CHECK(bed.run_until([&] { return bed.manager.status().addresses.ipv4 == Ipv4Address::make(10, 99, 0, 3); }, 3000));
  CHECK(bed.stacks.route(moved_to) == phys && bed.stacks.route(kServer) == vpn);
  CHECK(bed.state() == VpnState::Connected && bed.tunnels_made == 1);
  List<String> log(bed.a);
  bed.manager.log_lines(&log);
  bool sent = false, changed = false;
  for (const String& line : log) {
    sent |= str(line.view()) == "The server sent the connection to another server.";
    changed |= str(line.view()) == "The connection's addresses changed.";
  }
  CHECK(sent && changed);
  // The connection drops: connecting again starts from the configured server.
  bed.drop = true;
  CHECK(bed.run_until([&] { return bed.state() == VpnState::Reconnecting; }, 3000));
  bed.drop = false;
  CHECK(bed.run_until([&] { return bed.state() == VpnState::Connected && bed.tunnels_made == 2; }, 10000));
  CHECK(bed.stacks.route(kServer) == phys);
  bed.manager.disconnect();
  CHECK(bed.run_until([&] { return bed.state() == VpnState::Disconnected; }));
}

static void test_secrets() {
  Bed bed;
  bed.need_password = true;
  const uint32_t id = bed.add("Password", {});
  // First time: asked, remembered (the vault is created with the master password).
  bed.manager.connect(id);
  CHECK(bed.run_until([&] { return bed.state() == VpnState::Connected; }));
  CHECK(bed.prompter.secrets_asked == 1 && bed.prompter.unlocks == 1 && bed.profiles.has_secret(id, secrets::kPassword));
  bed.manager.disconnect();
  CHECK(bed.run_until([&] { return bed.state() == VpnState::Disconnected; }));
  // Again with the vault locked: the master password is asked, not the secret.
  bed.profiles.lock();
  bed.manager.connect(id);
  CHECK(bed.run_until([&] { return bed.state() == VpnState::Connected; }));
  CHECK(bed.prompter.secrets_asked == 1 && bed.prompter.unlocks == 2);
  bed.manager.disconnect();
  CHECK(bed.run_until([&] { return bed.state() == VpnState::Disconnected; }));
  // A wrong password: failed, not retried.
  CHECK(bed.profiles.store_secret(id, secrets::kPassword, "wrong"));
  const int made = bed.tunnels_made;
  bed.manager.connect(id);
  CHECK(bed.run_until([&] { return bed.state() == VpnState::Failed; }));
  CHECK(bed.manager.status().error == TunnelError::Authentication && std::string(bed.manager.status().error_text) == "The server refused the password.");
  CHECK(!bed.run_until([&] { return bed.tunnels_made > made + 1; }, 3000));
  // Cancelled: failed, not retried.
  CHECK(bed.profiles.forget_secret(id, secrets::kPassword));
  bed.prompter.cancel = true;
  bed.manager.connect(id);
  CHECK(bed.run_until([&] { return bed.state() == VpnState::Failed; }));
  CHECK(bed.manager.status().error == TunnelError::Cancelled);
  CHECK(bed.stacks.route(kInternet) == bed.stacks.at(0));
}

static void test_identity() {
  Bed bed;
  bed.check_identity = true;
  const uint32_t id = bed.add("Self-signed", {});
  bed.manager.connect(id);
  CHECK(bed.run_until([&] { return bed.state() == VpnState::Connected; }));
  CHECK(bed.prompter.identities == 1 && !bed.prompter.last_changed);
  bed.manager.disconnect();
  CHECK(bed.run_until([&] { return bed.state() == VpnState::Disconnected; }));
  // Accepted once: not asked again (and it was saved).
  bed.manager.connect(id);
  CHECK(bed.run_until([&] { return bed.state() == VpnState::Connected; }));
  CHECK(bed.prompter.identities == 1);
  HostTrust loaded(bed.a);
  bed.profiles.load_known_servers(loaded);
  CHECK(loaded.known("test:server", nullptr));
  bed.manager.disconnect();
  CHECK(bed.run_until([&] { return bed.state() == VpnState::Disconnected; }));
  // Refused: failed.
  bed.known.forget("test:server");
  bed.prompter.trust = false;
  bed.manager.connect(id);
  CHECK(bed.run_until([&] { return bed.state() == VpnState::Failed; }));
  CHECK(bed.manager.status().error == TunnelError::ServerIdentity && bed.prompter.identities == 2);
}

// The manager on its own thread, as in the kernel.

// ---------------------------------------------------------------- DHCPINFORM (as Windows' VPN client sends it)

static bool logged(Bed& bed, const char* text) {
  List<String> log(bed.a);
  bed.manager.log_lines(&log);
  for (const String& line : log)
    if (str(line.view()).find(text) != std::string::npos) return true;
  return false;
}
static int count_logged(Bed& bed, const char* text) {
  List<String> log(bed.a);
  bed.manager.log_lines(&log);
  int n = 0;
  for (const String& line : log) n += str(line.view()).find(text) != std::string::npos;
  return n;
}
static int informs_sent(const std::vector<std::vector<uint8_t>>& sent) {
  int n = 0;
  for (const auto& p : sent) n += p.size() > 28 && p[9] == 17 && p[22] == 0 && p[23] == 67 && p[16] == 255;
  return n;
}

// An IKEv2 connection's routes, DNS server and suffix from the DHCPACK, added while it is up: routing, the resolver and the status follow,
// traffic to the new routes goes through the tunnel, and the connection's time and state stay.
static void test_dhcp_inform() {
  {
    Bed bed;
    vpntest::DhcpInformServer server;
    server.routes = {{172, 20, 0, 0, 16}, {192, 0, 2, 0, 24, 10, 99, 0, 1}};
    server.dns = {{10, 99, 0, 53}};
    server.domain = "ad.corp.example";
    server.search = {"lab.example"};
    bed.dhcp = &server;
    bed.protocol = VpnProtocol::Ikev2;
    bed.full_tunnel_from_server = false;
    const uint32_t id = bed.add("RRAS", {});
    bed.manager.connect(id);
    CHECK(bed.run_until([&] { return bed.state() == VpnState::Connected; }));
    NetworkStack* vpn = bed.stacks.at(1);
    NetworkStack* phys = bed.stacks.at(0);
    const uint64_t connected_at = bed.manager.status().connected_ms;
    CHECK(bed.run_until([&] { return logged(bed, "DHCPINFORM answered"); }, 3000));
    CHECK(server.informs == 1 && server.last_ciaddr[0] == 10 && server.last_ciaddr[3] == 2);
    CHECK(logged(bed, "DHCPINFORM answered by 10.99.0.1: 2 routes (option 249), 1 DNS server, DNS suffix ad.corp.example, a search list."));
    const VpnStatus s = bed.manager.status();
    CHECK(s.state == VpnState::Connected && s.connected_ms == connected_at && count_logged(bed, "Connected.") == 1);
    CHECK(!s.full_tunnel && s.addresses.route_count == 3);
    CHECK(s.addresses.dns_count == 1 && s.addresses.dns[0] == IpAddress(Ipv4Address::make(10, 99, 0, 53)));
    CHECK(s.addresses.domain_count() == 3 && str(s.addresses.domain_at(0)) == "ad.corp.example" && str(s.addresses.domain_at(1)) == "corp.example" &&
          str(s.addresses.domain_at(2)) == "lab.example");
    CHECK(bed.stacks.route(IpAddress(Ipv4Address::make(172, 20, 4, 4))) == vpn && bed.stacks.route(IpAddress(Ipv4Address::make(192, 0, 2, 80))) == vpn);
    CHECK(bed.stacks.route(IpAddress(Ipv4Address::make(10, 1, 2, 3))) == vpn && bed.stacks.route(kInternet) == phys);
    CHECK(bed.stacks.dns_stack("dc1.ad.corp.example") == vpn && bed.stacks.dns_stack("build.lab.example") == vpn && bed.stacks.dns_stack("example.com") == phys);
    CHECK(vpn->configuration().dns == Ipv4Address::make(10, 99, 0, 53));
    // Traffic to a DHCP route goes out of the tunnel from the tunnel's address.
    bed.sent.clear();
    auto socket = bed.stacks.route(IpAddress(Ipv4Address::make(172, 20, 4, 4)))->udp_open(0);
    const uint8_t hello[4] = {1, 2, 3, 4};
    CHECK(socket && socket->send_to(Ipv4Address::make(172, 20, 4, 4), 9999, ConstByteView(hello)));
    CHECK(bed.run_until([&] { return !bed.sent.empty(); }, 2000));
    CHECK(!bed.sent.empty() && bed.sent[0][12] == 10 && bed.sent[0][15] == 2 && bed.sent[0][16] == 172 && bed.sent[0][17] == 20);
    // No more informs once answered; after a reconnection, one again (Windows asks after every connection).
    CHECK(bed.run_until([&] { return false; }, 20000) == false && server.informs == 1);
    bed.drop = true;
    CHECK(bed.run_until([&] { return bed.state() == VpnState::Reconnecting; }, 3000));
    bed.drop = false;
    CHECK(bed.run_until([&] { return bed.state() == VpnState::Connected && server.informs == 2 && bed.manager.status().addresses.route_count == 3; }, 10000));
    bed.manager.disconnect();
    CHECK(bed.run_until([&] { return bed.state() == VpnState::Disconnected; }));
    CHECK(bed.stacks.route(IpAddress(Ipv4Address::make(172, 20, 4, 4))) == phys);
  }
  {   // A route of length 0 asks for everything: the split tunnel becomes a full one. Lost answers: the retransmission is answered.
    Bed bed;
    vpntest::DhcpInformServer server;
    server.routes = {{0, 0, 0, 0, 0, 10, 99, 0, 1}};
    server.answer_after = 2;
    bed.dhcp = &server;
    bed.protocol = VpnProtocol::Sstp;
    bed.full_tunnel_from_server = false;
    bed.manager.connect(bed.add("Everything", {}));
    CHECK(bed.run_until([&] { return bed.state() == VpnState::Connected; }));
    CHECK(!bed.manager.status().full_tunnel && bed.stacks.route(kInternet) == bed.stacks.at(0));
    CHECK(bed.run_until([&] { return logged(bed, "DHCPINFORM answered"); }, 20000));
    CHECK(server.informs == 3 && informs_sent(bed.sent) == 3);
    CHECK(bed.manager.status().full_tunnel && bed.stacks.route(kInternet) == bed.stacks.at(1));
  }
  {   // No answer: five DHCPINFORMs about 4, 8, 16, 32 s apart, then the tunnel keeps what it was given; the log says so.
    Bed bed;
    vpntest::DhcpInformServer server;
    server.answer = false;
    bed.dhcp = &server;
    bed.protocol = VpnProtocol::L2tpIpsec;
    bed.full_tunnel_from_server = false;
    bed.manager.connect(bed.add("Silent", {}));
    CHECK(bed.run_until([&] { return bed.state() == VpnState::Connected; }));
    CHECK(bed.run_until([&] { return logged(bed, "No answer to the DHCPINFORM"); }, 130000));
    CHECK(server.informs == 5 && bed.state() == VpnState::Connected);
    const VpnStatus s = bed.manager.status();
    CHECK(s.addresses.route_count == 1 && s.addresses.dns_count == 1 && str(s.addresses.domain_at(0)) == "corp.example");
    CHECK(bed.run_until([&] { return false; }, 70000) == false && server.informs == 5);
  }
  {   // Turned off in the profile; and never for a protocol Windows' client does not speak (WireGuard).
    Bed bed;
    vpntest::DhcpInformServer server;
    bed.dhcp = &server;
    bed.protocol = VpnProtocol::Pptp;
    bed.full_tunnel_from_server = false;
    const uint32_t off = bed.add("Off", {{keys::kDhcpInform, "0"}});
    bed.manager.connect(off);
    CHECK(bed.run_until([&] { return bed.state() == VpnState::Connected; }));
    CHECK(bed.run_until([&] { return false; }, 10000) == false && server.informs == 0 && informs_sent(bed.sent) == 0 && !logged(bed, "DHCPINFORM"));
    bed.manager.disconnect();
    CHECK(bed.run_until([&] { return bed.state() == VpnState::Disconnected; }));
    bed.protocol = VpnProtocol::WireGuard;
    bed.manager.connect(bed.add("WireGuard", {}));
    CHECK(bed.run_until([&] { return bed.state() == VpnState::Connected; }));
    CHECK(bed.run_until([&] { return false; }, 10000) == false && server.informs == 0);
  }
  {   // ignore_server_routes and ignore_server_dns leave the DHCP server's out, as the tunnel's own.
    Bed bed;
    vpntest::DhcpInformServer server;
    server.routes = {{172, 20, 0, 0, 16}};
    server.dns = {{10, 99, 0, 53}};
    bed.dhcp = &server;
    bed.protocol = VpnProtocol::Ikev2;
    bed.full_tunnel_from_server = false;
    bed.manager.connect(bed.add("Ignoring", {{keys::kIgnoreServerRoutes, "1"}, {keys::kIgnoreServerDns, "1"}, {keys::kFullTunnel, "0"}}));
    CHECK(bed.run_until([&] { return logged(bed, "DHCPINFORM answered"); }, 3000));
    CHECK(bed.stacks.route(IpAddress(Ipv4Address::make(172, 20, 4, 4))) == bed.stacks.at(0) && bed.manager.status().addresses.dns_count == 0);
  }
}

[[maybe_unused]] static void test_thread() {
  Bed bed;
  const uint32_t id = bed.add("Threaded", {});
  CHECK(bed.stacks.start_service());
  CHECK(bed.manager.start());
  CHECK(bed.manager.connect(id));
  uint64_t seen = 0;
  for (int i = 0; i < 2000 && bed.state() != VpnState::Connected; ++i) {
    seen = bed.manager.version();
    bed.manager.wait_for_change(seen, 1000);
  }
  CHECK(bed.state() == VpnState::Connected);
  bed.manager.disconnect();
  for (int i = 0; i < 2000 && bed.state() != VpnState::Disconnected; ++i) {
    bed.manager.wait_for_change(bed.manager.version(), 1000);
  }
  CHECK(bed.state() == VpnState::Disconnected);
  // An IKEv2 connection whose routes come by DHCPINFORM while it is up, read from this thread as the manager's thread changes them.
  vpntest::DhcpInformServer server;
  server.routes = {{172, 20, 0, 0, 16}};
  server.domain = "ad.corp.example";
  bed.dhcp = &server;
  bed.protocol = VpnProtocol::Ikev2;
  bed.full_tunnel_from_server = false;
  CHECK(bed.manager.connect(bed.add("Threaded RRAS", {})));
  for (int i = 0; i < 4000 && bed.manager.status().addresses.route_count < 2; ++i) {
    (void)bed.stacks.route(IpAddress(Ipv4Address::make(172, 20, 1, 1)));
    (void)bed.stacks.dns_stack("dc.ad.corp.example");
    bed.manager.wait_for_change(bed.manager.version(), 5);
  }
  CHECK(bed.manager.status().addresses.route_count == 2 && bed.state() == VpnState::Connected);
  CHECK(bed.stacks.route(IpAddress(Ipv4Address::make(172, 20, 1, 1))) == bed.stacks.at(1) && bed.stacks.dns_stack("dc.ad.corp.example") == bed.stacks.at(1));
  bed.manager.disconnect();
  for (int i = 0; i < 2000 && bed.state() != VpnState::Disconnected; ++i) bed.manager.wait_for_change(bed.manager.version(), 1000);
  CHECK(bed.state() == VpnState::Disconnected);
  bed.manager.stop();
  bed.stacks.stop_service();
}

// The service the desktop sees (IVpnControl): the connection chosen at start-up, deleting the connection in use, and keys.
static void test_service() {
  Bed bed;   // (its stacks and scripted tunnels; its own manager is never used)
  VpnService service(bed.a, nullptr, bed.stacks, bed.random, nullptr);
  service.profiles().set_vault_rounds(10);
  service.manager().set_tunnel_factory(&Bed::make, &bed);
  IVpnControl& vpn = service;
  auto add = [&](const char* name, bool automatic) {
    VpnProfile p(bed.a);
    make_profile(&p, name, "203.0.113.5");
    CHECK(p.settings.set_bool(keys::kAutoConnect, automatic));
    const char* why = nullptr;
    const uint32_t id = vpn.add_profile(p, &why);
    CHECK(id != 0 && why == nullptr);
    return id;
  };
  CHECK(service.startup_profile() == 0);
  const uint32_t plain = add("Plain", false);
  CHECK(service.startup_profile() == 0);
  const uint32_t first = add("First", true);
  const uint32_t second = add("Second", true);
  CHECK(service.startup_profile() == first);
  CHECK(service.profiles().set_text(VpnProfiles::kSettingLastProfile, "3") && second == 3);
  CHECK(service.startup_profile() == second);
  CHECK(service.profiles().set_text(VpnProfiles::kSettingLastProfile, std::to_string(plain).c_str()));
  CHECK(service.startup_profile() == first);   // (the last one used does not connect at start-up)
  CHECK(service.profiles().set_text(VpnProfiles::kSettingLastProfile, "99999999999999999999"));
  CHECK(service.startup_profile() == first);
  // Names: a taken one gets a number.
  String name(bed.a);
  CHECK(vpn.unique_profile_name("First", &name) && str(name.view()) != "First");
  // Deleting the connection in use ends it first.
  static_cast<void>(service.manager().connect(second));
  auto run = [&](VpnState want) {
    for (int i = 0; i < 5000 && service.manager().status().state != want; ++i) {
      service.manager().step();
      bed.stacks.poll();
      bed.clock.us += 1000;
    }
    return service.manager().status().state == want;
  };
  CHECK(run(VpnState::Connected));
  CHECK(vpn.status().profile_id == second && vpn.status().now_ms != 0);
  CHECK(vpn.remove_profile(second));
  CHECK(run(VpnState::Disconnected));
  List<uint32_t> ids(bed.a);
  vpn.profile_ids(&ids);
  CHECK(ids.count() == 2);
  // WireGuard keys: a new pair, and the public key derived again from the private one.
  String priv(bed.a), pub(bed.a), again(bed.a);
  CHECK(vpn.generate_key_pair(VpnProtocol::WireGuard, &priv, &pub) && priv.size() == 44 && pub.size() == 44);
  CHECK(vpn.public_key(VpnProtocol::WireGuard, priv.view(), &again) && again.view().equals(pub.view()));
  CHECK(!vpn.public_key(VpnProtocol::WireGuard, "not a key", &again));
  CHECK(vpn.public_key(VpnProtocol::WireGuard, "OD55f7cI4wOPGINy6cZny3eh2XiIb3P6xhskRXRfLFU=", &again) &&
        str(again.view()) == "wr2ZQeTr9R3jg1WicHOVNYcEjbEox4DOIE6OnpTci1A=");
  // Importing a wg-quick file: the profile, and its secrets apart from the settings.
  const char* conf =
      "[Interface]\nPrivateKey = OD55f7cI4wOPGINy6cZny3eh2XiIb3P6xhskRXRfLFU=\nAddress = 10.66.0.2/32\nDNS = 10.66.0.1\n\n"
      "[Peer]\nPublicKey = uvnl8CMKWpUklym1ObfBcOaXFUZ6D1ECQUA4o/UYu3w=\nEndpoint = vpn.example.com:51820\nAllowedIPs = 0.0.0.0/0\n";
  VpnProfile imported(bed.a);
  List<VpnImportedSecret> found(bed.a);
  String why(bed.a), notes(bed.a);
  CHECK(vpn.import_profile("office.conf", conf, nullptr, &imported, &found, &why, &notes));
  CHECK(imported.protocol == VpnProtocol::WireGuard && str(imported.server.view()) == "vpn.example.com" && imported.port == 51820);
  CHECK(found.count() == 1 && str(found[0].name.view()) == "private_key" && str(found[0].value.view()) == "OD55f7cI4wOPGINy6cZny3eh2XiIb3P6xhskRXRfLFU=");
  bool secret_in_settings = false;
  for (uint32_t i = 0; i < imported.settings.count(); ++i) secret_in_settings |= str(imported.settings.value(i)).find("OD55f7") != std::string::npos;
  CHECK(!secret_in_settings);
  // Not a configuration: refused with a reason; an OpenVPN one is recognised.
  CHECK(!vpn.import_profile("notes.txt", "hello\n", nullptr, &imported, &found, &why, &notes) && !why.empty() && found.count() == 0);
  CHECK(!vpn.import_profile("x.conf", "[Interface]\nAddress = nonsense\n", nullptr, &imported, &found, &why, &notes) && !why.empty() && found.count() == 0);
}

int main() {
#ifdef VPN_THREAD_TEST
  test_thread();
#else
  test_store();
  test_vault_binding();
  test_connect_and_route();
  test_inside();
  test_split_tunnel();
  test_several_addresses();
  test_split_dns_rules();
  test_reconnect_and_kill_switch();
  test_tunnel_that_retries_by_itself();
  test_network_change();
  test_redirected_server();
  test_dhcp_inform();
  test_secrets();
  test_identity();
  test_service();
#endif
  if (g_failures) {
    std::fprintf(stderr, "VpnManagerTest: %d failure(s)\n", g_failures);
    return 1;
  }
  std::printf("VpnManagerTest: all passed\n");
  return 0;
}
