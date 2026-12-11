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

// A real protocol's tunnel run by VpnManager against a test server on a VpnBed (VpnHarness.hpp): the manager has stacks of its own (a LAN
// at 192.168.1.10, the tunnel's stack added when it is up), and its tunnels reach the server over the bed's LAN (10.0.0.1 to 10.0.0.2)
// through `make`, which builds the protocol's tunnel from the environment the manager gives (pointed at the bed). Secrets come from the
// prompter (`password` for every one asked, kept in the vault), server identities are trusted.
//
//   VpnBed bed; SomeServer server{bed}; ...
//   VpnManagerBed m(bed, [&](const TunnelEnvironment& e) { return make_pptp_tunnel(e); });
//   m.prompter.password = "correct horse";
//   m.manager.connect(m.add(profile));
//   m.run_until([&] { return m.state() == VpnState::Connected; }, 60000);
#pragma once
#include <functional>
#include <string>
#include "Network/NetworkStackSet.hpp"
#include "Network/Vpn/VpnManager.hpp"
#include "VpnHarness.hpp"

namespace vpntest {

struct ManagerBedPrompter final : IVpnPrompter {
  VpnProfiles* vault = nullptr;
  std::string password = "s3cret";
  int identities = 0, secrets_asked = 0;
  bool unlock_vault(bool create) override { return create ? vault->set_master("", "vault pw") : vault->unlock("vault pw"); }
  bool ask_secret(StringView, StringView, String* value, bool* remember) override {
    ++secrets_asked;
    *remember = true;
    return value->assign(StringView(password.data(), password.size()));
  }
  bool ask(StringView, StringView, StringView, bool, String* answer) override { return answer->assign("123456"); }
  bool confirm_identity(StringView, StringView, const uint8_t (&)[32], StringView, bool) override {
    ++identities;
    return true;
  }
};

struct VpnManagerBed {
  VpnBed& bed;
  std::function<UniquePointer<IVpnTunnel>(const TunnelEnvironment&)> make;
  TestAllocator a;
  FakeClock clock;
  Wire wire;
  FakeNic eth{&wire, 0, 1}, other{&wire, 1, 2};
  NetworkStackSet stacks{clock, a};
  TestRandom random{5};
  VpnProfiles profiles{a, nullptr};
  HostTrust known{a};
  VpnManager manager{a, stacks, profiles, random, nullptr, known};
  ManagerBedPrompter prompter;
  IVpnTunnel* tunnel = nullptr;
  const char* server_name = "vpn.example.test";

  VpnManagerBed(VpnBed& b, std::function<UniquePointer<IVpnTunnel>(const TunnelEnvironment&)> maker) : bed(b), make(std::move(maker)) {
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
    stacks.at(0)->configure(lan);
    prompter.vault = &profiles;
    manager.set_prompter(&prompter);
    manager.set_tunnel_factory(&VpnManagerBed::factory, this);
  }
  ~VpnManagerBed() {
    manager.stop();
    stacks.clear();
  }
  static UniquePointer<IVpnTunnel> factory(const TunnelEnvironment& env, void* self) {
    VpnManagerBed& m = *static_cast<VpnManagerBed*>(self);
    TunnelEnvironment e = env;
    e.transport = &m.bed.lan.a;
    e.server_address = IpAddress(Ipv4Address::make(10, 0, 0, 2));
    e.server_name = m.server_name;
    UniquePointer<IVpnTunnel> t = m.make(e);
    m.tunnel = t.get();
    return t;
  }
  // The profile, stored (its server stays as it is: the factory points the tunnel at the bed's server).
  uint32_t add(const VpnProfile& p) {
    const uint32_t id = profiles.add(p);
    assert(id != 0);
    return id;
  }
  bool run_until(const std::function<bool()>& done, int max_ms) {
    for (int i = 0; i < max_ms; ++i) {
      if (done()) return true;
      manager.step();
      stacks.poll();
      bed.step();
      clock.us += 1000;
    }
    return done();
  }
  VpnState state() { return manager.status().state; }
  bool logged(const char* text) {
    List<String> log(a);
    manager.log_lines(&log);
    for (const String& line : log)
      if (std::string(line.view().data(), line.view().size()).find(text) != std::string::npos) return true;
    return false;
  }
  void dump() {
    List<String> log(a);
    manager.log_lines(&log);
    for (const String& line : log) std::fprintf(stderr, "    manager: %.*s\n", int(line.view().size()), line.view().data());
  }
  // The manager's tunnel stack (null before the first connection).
  NetworkStack* vpn() {
    const int32_t index = manager.tunnel_stack_index();
    return index >= 0 ? stacks.at(static_cast<uint32_t>(index)) : nullptr;
  }
};

}  // namespace vpntest
