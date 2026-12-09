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

// The SSH agent's socket (src/Network/Ssh/Agent/SshAgentSocketServer.hpp) on the system's AF_UNIX sockets: clients that connect the way the
// Linux layer does (by the path Linux programs get in SSH_AUTH_SOCK, and by the abstract name), add keys, list them and have data signed;
// requests sent in one piece, a byte at a time and many at once; a client that breaks the framing; clients on several threads; and the
// server going away with connections open.
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <thread>
#include <vector>
#include "FileSystem/Ram/RamFileSystem.hpp"
#include "FileSystem/SystemLayout.hpp"
#include "Network/Ssh/Agent/SshAgentSocketServer.hpp"
#include "Network/Ssh/SshWire.hpp"
#include "Process/ProgramEnvironment.hpp"
#include "Process/UnixSockets.hpp"
#include "SshKeyVectors.inc"

using namespace network;
using Bytes = std::vector<uint8_t>;

struct TestAllocator final : allocators::IAllocator {
  std::atomic<int> live{0};
  void* allocate(uint64_t size) override { if (!size) return nullptr; ++live; return malloc(size); }
  void* allocate_aligned(uint64_t size, uint64_t) override { return allocate(size); }
  void deallocate(void* p) override { if (p) { --live; free(p); } }
};
static TestAllocator A;

static std::atomic<int> g_failed{0};
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

struct LockedRandom final : crypto::IRandom {
  uint64_t state = 0x9E3779B97F4A7C15ull;
  bool fill(ByteView out) override {
    for (uint8_t& b : out) {
      state ^= state << 13;
      state ^= state >> 7;
      state ^= state << 17;
      b = static_cast<uint8_t>(state >> 24);
    }
    return true;
  }
};

static uint64_t clock_ms(void*) {
  return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
}

struct SystemSync final : process::ISystemSync {
  std::mutex m;
  std::condition_variable cv;
  static thread_local std::unique_lock<std::mutex>* mine;
  void lock() override { mine = new std::unique_lock<std::mutex>(m); }
  void unlock() override { delete mine; mine = nullptr; }
  bool wait(uint64_t ns) override {
    if (ns == ~uint64_t{0}) { cv.wait(*mine); return true; }
    return cv.wait_for(*mine, std::chrono::nanoseconds(ns)) == std::cv_status::no_timeout;
  }
  void notify_all() override { cv.notify_all(); }
};
thread_local std::unique_lock<std::mutex>* SystemSync::mine = nullptr;

static const char* const kLinuxPath = "/run/user/0/ssh-agent.socket";
static const char* const kHostPath = "/Linux/run/user/0/ssh-agent.socket";

static Bytes bytes_of(ConstByteView v) { return Bytes(v.data(), v.data() + v.size()); }
static ConstByteView view(const Bytes& b) { return ConstByteView(b.data(), b.size()); }

static Bytes framed(const Bytes& message) {
  Bytes out = {static_cast<uint8_t>(message.size() >> 24), static_cast<uint8_t>(message.size() >> 16), static_cast<uint8_t>(message.size() >> 8), static_cast<uint8_t>(message.size())};
  out.insert(out.end(), message.begin(), message.end());
  return out;
}

// A client on the system's sockets: blocking sends and receives done the way the Linux layer does them (under the lock, waiting on it).
struct Client {
  SystemSync& sync;
  process::UnixSocketManager& sockets;
  uint32_t sock = 0;
  Bytes rx;
  bool ended = false;

  Client(SystemSync& s, process::UnixSocketManager& m) : sync(s), sockets(m) {}
  ~Client() { if (sock) sockets.release(sock); }
  bool connect(bool abstract) {
    if (sockets.create(process::UnixType::Stream, 77, &sock) != process::UnixStatus::Ok) return false;
    sync.lock();
    const auto st = sockets.connect_locked(sock, process::UnixName::from(abstract ? process::UnixName::Kind::Abstract : process::UnixName::Kind::Path, StringView(kLinuxPath).bytes()),
                                           abstract ? StringView() : StringView(kHostPath), 77);
    sync.unlock();
    return st == process::UnixStatus::Ok;
  }
  bool send(const Bytes& bytes) {
    uint64_t done = 0;
    sync.lock();
    while (done < bytes.size()) {
      uint32_t sent = 0;
      const auto st = sockets.send_locked(sock, view(bytes).subview(done), nullptr, 77, nullptr, &sent);
      if (st == process::UnixStatus::WouldBlock) { sync.wait(10000000); continue; }
      if (st != process::UnixStatus::Ok) { sync.unlock(); return false; }
      done += sent;
    }
    sync.unlock();
    return true;
  }
  // More bytes into rx; false at the end of the connection or after `timeout_ms` without any.
  bool more(int timeout_ms) {
    const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    for (;;) {
      uint8_t buffer[4096];
      process::UnixSocketManager::Received got;
      Queue<process::UnixInFlight> in(A);
      sync.lock();
      auto st = sockets.receive_locked(sock, ByteView(buffer, sizeof buffer), false, &got, &in);
      if (st == process::UnixStatus::WouldBlock) {
        sync.wait(5000000);
        st = sockets.receive_locked(sock, ByteView(buffer, sizeof buffer), false, &got, &in);
      }
      sync.unlock();
      if (st == process::UnixStatus::Ok) {
        if (got.end_of_file) { ended = true; return false; }
        if (got.got) { rx.insert(rx.end(), buffer, buffer + got.got); return true; }
      } else if (st != process::UnixStatus::WouldBlock) {
        ended = true;
        return false;
      }
      if (std::chrono::steady_clock::now() > until) return false;
    }
  }
  // The next answer (without its length); empty when none came.
  Bytes answer(int timeout_ms = 10000) {
    for (;;) {
      if (rx.size() >= 4) {
        const uint32_t length = (uint32_t{rx[0]} << 24) | (uint32_t{rx[1]} << 16) | (uint32_t{rx[2]} << 8) | rx[3];
        if (rx.size() - 4 >= length) {
          Bytes out(rx.begin() + 4, rx.begin() + 4 + length);
          rx.erase(rx.begin(), rx.begin() + 4 + length);
          return out;
        }
      }
      if (!more(timeout_ms)) return Bytes();
    }
  }
  Bytes ask(const Bytes& message) { return send(framed(message)) ? answer() : Bytes(); }
};

struct TestKey {
  SharedPointer<SshPrivateKey> key;
  Bytes blob;
  Bytes add;    // SSH_AGENTC_ADD_IDENTITY for it
};

static TestKey vector_key(const char* name, const char* comment) {
  TestKey out;
  for (const SshKeyVector& v : kSshKeyVectors) {
    if (strcmp(v.name, name) != 0) continue;
    if (SshPrivateKey::parse(ConstByteView(reinterpret_cast<const uint8_t*>(v.file), v.file_size), v.passphrase, A, &out.key) != filesystem::Status::Ok) break;
    out.blob.assign(v.public_blob, v.public_blob + v.public_size);
    ByteBuffer message(A);
    SshWriter w(&message);
    w.u8(SshAgent::kAddIdentity);
    CHECK(w.ok() && out.key->serialize_agent(&message));
    w.string(comment);
    CHECK(w.ok());
    out.add = bytes_of(message.view());
    return out;
  }
  printf("FAILED: no key vector \"%s\"\n", name);
  ++g_failed;
  return out;
}

static Bytes sign_message(const Bytes& blob, const Bytes& data, uint32_t flags) {
  ByteBuffer message(A);
  SshWriter w(&message);
  w.u8(SshAgent::kSignRequest);
  w.string(view(blob));
  w.string(view(data));
  w.u32(flags);
  CHECK(w.ok());
  return bytes_of(message.view());
}

// Whether `reply` is SSH_AGENT_SIGN_RESPONSE with a signature of `data` that verifies under `blob`.
static bool signed_well(const Bytes& reply, const Bytes& blob, const Bytes& data) {
  SshReader r(view(reply));
  if (r.u8() != SshAgent::kSignResponse) return false;
  const ConstByteView signature = r.string();
  return r.ok() && r.remaining() == 0 && ssh_signature_valid(view(blob), signature, view(data));
}

static bool is(const Bytes& reply, uint8_t code) { return reply.size() == 1 && reply[0] == code; }

struct Pumper {
  explicit Pumper(SshAgentSocketServer& s) : server(s), thread([this] {
    while (!stop) {
      for (int i = 0; i < 16 && server.pump(); ++i) {}
      server.wait(2000000);
    }
  }) {}
  ~Pumper() {
    stop = true;
    thread.join();
  }
  SshAgentSocketServer& server;
  std::atomic<bool> stop{false};
  std::thread thread;
};

static void test_environment() {
  // What Linux programs are told is where the server listens.
  std::string expect = std::string("SSH_AUTH_SOCK=") + filesystem::layout::kLinuxRuntimeFolder + "/" + filesystem::layout::kSshAgentSocket;
  CHECK(expect == std::string("SSH_AUTH_SOCK=") + kLinuxPath);
  CHECK(std::string(filesystem::layout::kRuntimeFolder) + "/" + filesystem::layout::kSshAgentSocket == kHostPath);
  int found = 0;
  for (const StringView& entry : process::default_environment(process::SyscallAbi::Linux)) found += std::string(entry.data(), entry.size()) == expect;
  CHECK(found == 1);
  for (const StringView& entry : process::default_environment(process::SyscallAbi::Windows)) CHECK(!entry.starts_with("SSH_AUTH_SOCK="));
}

static void test_socket() {
  SystemSync sync;
  process::UnixSocketManager sockets(sync, A);
  filesystem::RamFileSystem fs(A);
  CHECK(fs.create_directory("/Linux") == filesystem::Status::Ok);
  LockedRandom random;
  SshAgent agent(A, random, &clock_ms, nullptr);
  const TestKey ed = vector_key("ed25519 openssh", "ed"), rsa = vector_key("rsa2048 openssh", "rsa"), p256 = vector_key("p256 openssh", "p256");
  const Bytes data = {'o', 'v', 'e', 'r', ' ', 'a', ' ', 's', 'o', 'c', 'k', 'e', 't'};
  {
    auto server = std::make_unique<SshAgentSocketServer>(agent, sockets, A);
    CHECK(server->listen_standard_socket(&fs));
    {   // the socket file is there, for programs that look before they connect
      UniquePointer<filesystem::IFile> file;
      CHECK(fs.open_file(kHostPath, filesystem::OpenMode::Read, &file) == filesystem::Status::Ok);
      CHECK(sockets.path_bound(kHostPath));
    }
    auto pumper = std::make_unique<Pumper>(*server);
    {   // by the path in SSH_AUTH_SOCK: what `ssh-add key`, `ssh-add -l` and a login do
      Client c(sync, sockets);
      CHECK(c.connect(false));
      CHECK(c.ask(Bytes{SshAgent::kRequestIdentities}) == (Bytes{SshAgent::kIdentitiesAnswer, 0, 0, 0, 0}));
      CHECK(is(c.ask(ed.add), SshAgent::kSuccess) && is(c.ask(rsa.add), SshAgent::kSuccess));
      CHECK(agent.count() == 2);
      const Bytes list = c.ask(Bytes{SshAgent::kRequestIdentities});
      SshReader r(view(list));
      CHECK(r.u8() == SshAgent::kIdentitiesAnswer && r.u32() == 2);
      CHECK(bytes_of(r.string()) == ed.blob && r.text().equals("ed") && bytes_of(r.string()) == rsa.blob && r.text().equals("rsa") && r.ok() && r.remaining() == 0);
      CHECK(signed_well(c.ask(sign_message(ed.blob, data, 0)), ed.blob, data));
      CHECK(signed_well(c.ask(sign_message(rsa.blob, data, SshAgent::kRsaSha512)), rsa.blob, data));
      CHECK(is(c.ask(sign_message(p256.blob, data, 0)), SshAgent::kFailure));   // not held
      CHECK(is(c.ask(Bytes{SshAgent::kAddSmartcardKey}), SshAgent::kFailure) && is(c.ask(Bytes{222}), SshAgent::kFailure));
    }
    {   // by the abstract name; a request a byte at a time, and several requests in one write, answered in order
      Client c(sync, sockets);
      CHECK(c.connect(true));
      const Bytes request = framed(sign_message(ed.blob, data, 0));
      for (const uint8_t byte : request) CHECK(c.send(Bytes{byte}));
      CHECK(signed_well(c.answer(), ed.blob, data));
      Bytes many;
      constexpr int kMany = 300;
      for (int i = 0; i < kMany; ++i) {
        const Bytes one = framed(i % 3 == 0 ? Bytes{SshAgent::kRequestIdentities} : i % 3 == 1 ? sign_message(ed.blob, data, 0) : Bytes{250});
        many.insert(many.end(), one.begin(), one.end());
      }
      CHECK(c.send(many));
      int right = 0;
      for (int i = 0; i < kMany; ++i) {
        const Bytes reply = c.answer();
        right += i % 3 == 0 ? (!reply.empty() && reply[0] == SshAgent::kIdentitiesAnswer) : i % 3 == 1 ? signed_well(reply, ed.blob, data) : is(reply, SshAgent::kFailure);
      }
      CHECK(right == kMany);
    }
    {   // the framing broken: a message of no bytes, and one too long - the server closes the connection (after the answers it owed)
      Client c(sync, sockets);
      CHECK(c.connect(false));
      Bytes bytes = framed(Bytes{SshAgent::kRequestIdentities});
      bytes.insert(bytes.end(), {0, 0, 0, 0});
      CHECK(c.send(bytes));
      CHECK(!c.answer().empty());
      CHECK(c.answer(3000).empty() && c.ended);
      Client d(sync, sockets);
      CHECK(d.connect(false));
      CHECK(d.send(Bytes{0x7F, 0xFF, 0xFF, 0xFF, SshAgent::kRequestIdentities}));
      CHECK(d.answer(3000).empty() && d.ended);
      // ... and the others are none the worse.
      Client e(sync, sockets);
      CHECK(e.connect(false) && !e.ask(Bytes{SshAgent::kRequestIdentities}).empty());
    }
    {   // a client that goes away in the middle of a message: forgotten
      for (int i = 0; i < 400 && server->connections() != 0; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(5));   // (the clients above have gone)
      const uint32_t before = server->connections();
      CHECK(before == 0);
      {
        Client c(sync, sockets);
        CHECK(c.connect(false));
        CHECK(c.send(Bytes{0, 0, 1, 0, SshAgent::kAddIdentity, 0, 0}));
        for (int i = 0; i < 200 && server->connections() == before; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(5));
        CHECK(server->connections() == before + 1);
      }
      for (int i = 0; i < 400 && server->connections() != before; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(5));
      CHECK(server->connections() == before);
    }
    {   // several clients at once, each with a connection of its own: one adds and removes a key, all sign with the keys that stay
      constexpr int kClients = 6, kRounds = 25;
      std::atomic<int> good{0}, bad{0};
      std::vector<std::thread> threads;
      for (int t = 0; t < kClients; ++t)
        threads.emplace_back([&, t] {
          Client c(sync, sockets);
          if (!c.connect(t % 2 == 0)) { ++bad; return; }
          for (int round = 0; round < kRounds; ++round) {
            const Bytes mine = {static_cast<uint8_t>(t), static_cast<uint8_t>(round)};
            const TestKey& k = (t + round) % 2 ? ed : rsa;
            if (signed_well(c.ask(sign_message(k.blob, mine, SshAgent::kRsaSha256)), k.blob, mine)) ++good; else ++bad;
            if (t == 0) {
              if (!is(c.ask(p256.add), SshAgent::kSuccess)) ++bad;
              ByteBuffer remove(A);
              SshWriter w(&remove);
              w.u8(SshAgent::kRemoveIdentity);
              w.string(view(p256.blob));
              if (!is(c.ask(bytes_of(remove.view())), SshAgent::kSuccess)) ++bad;
            }
            const Bytes list = c.ask(Bytes{SshAgent::kRequestIdentities});
            if (list.size() < 5 || list[0] != SshAgent::kIdentitiesAnswer) ++bad;
          }
        });
      for (std::thread& th : threads) th.join();
      CHECK(bad == 0 && good == kClients * kRounds);
      CHECK(agent.count() == 2);
    }
    {   // the server goes with connections open: their clients see the end
      Client c(sync, sockets);
      CHECK(c.connect(false) && !c.ask(Bytes{SshAgent::kRequestIdentities}).empty());
      pumper.reset();
      server.reset();
      CHECK(c.answer(1000).empty() && c.ended);
      // The name is free again: a new server can take it.
      server = std::make_unique<SshAgentSocketServer>(agent, sockets, A);
      CHECK(server->listen_standard_socket(&fs));
    }
  }
  CHECK(agent.remove_all() == SshAgentResult::Ok);
}

// The kernel thread itself (start/stop), through the host's stand-in for kernel::spawn.
static void test_thread() {
  SystemSync sync;
  process::UnixSocketManager sockets(sync, A);
  LockedRandom random;
  SshAgent agent(A, random, &clock_ms, nullptr);
  SshAgentSocketServer server(agent, sockets, A);
  CHECK(server.listen(kLinuxPath, StringView(), nullptr));   // (the abstract name alone)
  CHECK(!server.listen("", StringView(), nullptr));
  if (!server.start()) {
    printf("(no kernel threads in this build of the test: the server's own thread is not run)\n");
    return;
  }
  CHECK(server.start());   // (again: nothing)
  {
    Client c(sync, sockets);
    CHECK(c.connect(true));
    CHECK(c.ask(Bytes{SshAgent::kRequestIdentities}) == (Bytes{SshAgent::kIdentitiesAnswer, 0, 0, 0, 0}));
  }
  server.stop();
  server.stop();
}

int main() {
  test_environment();
  test_socket();
  test_thread();
  if (A.live != 0) {
    printf("FAILED: %d allocations left\n", A.live.load());
    ++g_failed;
  }
  if (g_failed) {
    printf("%d checks failed\n", g_failed.load());
    return 1;
  }
  printf("SshAgentSocketTest: all passed\n");
  return 0;
}
