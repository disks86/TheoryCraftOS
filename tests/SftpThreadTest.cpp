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

// SftpFileSystem used from several threads at once, against the fake SSH server (tests/FakeSshServer.hpp) on several connections: built
// with the address sanitizer and again with ThreadSanitizer. What it shows: an operation that waits for the server on one connection
// does not hold up operations on the others; the connection limit is kept; files, listings and changes from several threads stay whole;
// and forgetting a server or changing its login while others use it ends their operations with a status, never with a crash or a hang.
#include <atomic>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <thread>
#include "FakeSshServer.hpp"
#include "Network/HostTrust.hpp"
#include "Network/Sftp/SftpFileSystem.hpp"

using namespace network;
using filesystem::DirectoryEntry;
using filesystem::OpenMode;
using filesystem::Status;

struct TestAllocator final : allocators::IAllocator {
  std::atomic<int> live{0};
  void* allocate(uint64_t size) override { if (!size) return nullptr; ++live; return malloc(size); }
  void* allocate_aligned(uint64_t size, uint64_t) override { return allocate(size); }
  void deallocate(void* p) override { if (p) { --live; free(p); } }
};

static std::atomic<int> g_failed{0};
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

// (Not safe for several threads by itself: the filesystem has to see to that.)
struct PlainRandom final : crypto::IRandom {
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

struct Rig {
  explicit Rig(TestAllocator& a) : net(a), trust(a), fs(net, a, random, trust), store(std::make_shared<fakessh::Store>()) {
    auto shared = store;
    net.serve("sftp.test:22", [shared]() { return std::make_unique<fakessh::Server>(shared); });
  }
  fakenet::FakeNetwork net;
  PlainRandom random;
  HostTrust trust;
  SftpFileSystem fs;
  std::shared_ptr<fakessh::Store> store;
};

static std::string content_of(int who, size_t size) {
  std::string s(size, '\0');
  for (size_t i = 0; i < size; ++i) s[i] = static_cast<char>('A' + (i * (who + 3) + i / 977 + who) % 26);
  return s;
}
static StringView sv(const std::string& s) { return StringView(s.data(), s.size()); }

static Status read_all(SftpFileSystem& fs, const std::string& path, std::string* out) {
  UniquePointer<filesystem::IFile> f;
  Status s = fs.open_file(sv(path), OpenMode::Read, &f);
  if (s != Status::Ok) return s;
  out->assign(f->size() + 8, '\0');
  uint64_t got = 0;
  s = f->read(0, ByteView(reinterpret_cast<uint8_t*>(out->data()), out->size()), &got);
  out->resize(s == Status::Ok ? got : 0);
  return s;
}

// A read that the server does not answer holds up its own connection only.
static void test_no_waiting_behind_another_connection() {
  TestAllocator a;
  {
    Rig rig(a);
    rig.fs.set_credentials("sftp.test", "alice", "secret");
    rig.fs.set_connection_limit("sftp.test", 2);
    rig.store->put_file("/home/alice/slow", fakenet::octets_of(content_of(1, 50000)));
    rig.store->put_file("/home/alice/quick", fakenet::octets_of(content_of(2, 50000)));
    {
      std::lock_guard<std::mutex> hold(rig.store->m);
      rig.store->gate_path = "/home/alice/slow";
    }
    std::string slow;
    Status slow_status = Status::Network;
    std::thread reader([&] { slow_status = read_all(rig.fs, "/sftp.test/home/alice/slow", &slow); });
    CHECK(rig.store->wait_gate_reached(20000));   // the reader's request is at the server, which keeps it
    // Meanwhile, on this thread: everything else goes through (on a second connection).
    std::string quick;
    DirectoryEntry e;
    String home(a);
    CHECK(read_all(rig.fs, "/sftp.test/home/alice/quick", &quick) == Status::Ok && quick == content_of(2, 50000));
    CHECK(rig.fs.stat("/sftp.test/home/alice/slow", &e) == Status::Ok && e.size == 50000);
    CHECK(rig.fs.home_folder("sftp.test", &home) == Status::Ok);
    CHECK(rig.fs.create_directory("/sftp.test/home/alice/made-meanwhile") == Status::Ok);
    CHECK(rig.fs.connection_count("sftp.test") == 2);
    {
      std::lock_guard<std::mutex> hold(rig.store->m);
      CHECK(!rig.store->gate_open);   // (the reader was still held up while all of that happened)
    }
    rig.store->open_gate();
    reader.join();
    CHECK(slow_status == Status::Ok && slow == content_of(1, 50000));
    CHECK(rig.store->connections == 2);
  }
  CHECK(a.live == 0);
}

// Several threads, each with its own files, on fewer connections than threads.
static void test_many_threads() {
  TestAllocator a;
  {
    Rig rig(a);
    rig.fs.set_credentials("sftp.test", "alice", "secret");
    rig.fs.set_connection_limit("sftp.test", 3);
    constexpr int kThreads = 6, kRounds = 6;
    std::atomic<int> errors{0};
    std::vector<std::thread> threads;
    for (int t = 0; t < kThreads; ++t) {
      threads.emplace_back([&, t] {
        const std::string dir = "/sftp.test/home/alice/t" + std::to_string(t);
        if (rig.fs.create_directory(sv(dir)) != Status::Ok) ++errors;
        for (int round = 0; round < kRounds; ++round) {
          const std::string data = content_of(t * 10 + round, 90000 + 1000 * t);
          const std::string path = dir + "/file" + std::to_string(round), moved = path + ".done";
          {
            UniquePointer<filesystem::IFile> f;
            uint64_t wrote = 0;
            if (rig.fs.open_file(sv(path), OpenMode::CreateTruncate, &f) != Status::Ok) { ++errors; continue; }
            // (in two parts, with a listing of the folder in between, while the file is open)
            if (f->write(0, ConstByteView(reinterpret_cast<const uint8_t*>(data.data()), 40000), &wrote) != Status::Ok || wrote != 40000) ++errors;
            UniquePointer<filesystem::IDirectory> listing;
            if (rig.fs.open_directory(sv(dir), &listing) != Status::Ok) ++errors;
            DirectoryEntry e;
            int seen = 0;
            while (listing && listing->next(&e) == Status::Ok) ++seen;
            if (seen != 1) ++errors;
            if (f->write(40000, ConstByteView(reinterpret_cast<const uint8_t*>(data.data()) + 40000, data.size() - 40000), &wrote) != Status::Ok) ++errors;
          }
          std::string back;
          if (read_all(rig.fs, path, &back) != Status::Ok || back != data) ++errors;
          DirectoryEntry e;
          if (rig.fs.stat(sv(path), &e) != Status::Ok || e.size != data.size()) ++errors;
          filesystem::MetadataChange change;
          change.set_unix_mode = true;
          change.unix_mode = static_cast<uint16_t>(0600 + t);
          if (rig.fs.set_metadata(sv(path), change) != Status::Ok) ++errors;
          if (rig.fs.stat(sv(path), &e) != Status::Ok || e.unix_mode != 0600 + t) ++errors;
          if (rig.fs.rename(sv(path), sv(moved)) != Status::Ok) ++errors;
          if (rig.fs.remove(sv(moved)) != Status::Ok) ++errors;
          if (rig.fs.connection_count("sftp.test") > 3) ++errors;
        }
        if (rig.fs.remove(sv(dir)) != Status::Ok) ++errors;
      });
    }
    for (std::thread& t : threads) t.join();
    CHECK(errors == 0);
    CHECK(rig.store->connections >= 1 && rig.store->connections <= 3 && rig.store->logins == rig.store->connections);
    CHECK(rig.fs.connection_count("sftp.test") <= 3);
    std::lock_guard<std::mutex> hold(rig.store->m);
    CHECK(rig.store->nodes.size() == 3);   // "/", "/home", "/home/alice": everything the threads made is gone again
  }
  CHECK(a.live == 0);
}

// The server is forgotten, and its login changed, while threads use it.
static void test_forget_while_in_use() {
  TestAllocator a;
  {
    Rig rig(a);
    rig.fs.set_credentials("sftp.test", "alice", "secret");
    rig.fs.set_connection_limit("sftp.test", 4);
    rig.store->put_file("/home/alice/data", fakenet::octets_of(content_of(5, 120000)));
    std::atomic<bool> stop{false};
    std::atomic<int> wrong{0}, done{0};
    std::vector<std::thread> threads;
    for (int t = 0; t < 4; ++t) {
      threads.emplace_back([&, t] {
        while (!stop) {
          std::string back;
          const Status s = t % 2 ? read_all(rig.fs, "/sftp.test/home/alice/data", &back) : Status::Ok;
          DirectoryEntry e;
          const Status st = rig.fs.stat("/sftp.test/home/alice/data", &e);
          // Each ends well or with what a connection that was taken away gives; data that did arrive is right.
          const auto fine = [](Status v) { return v == Status::Ok || v == Status::Network || v == Status::LoginRequired || v == Status::LoginFailed; };
          if (!fine(s) || !fine(st)) ++wrong;
          if (t % 2 && s == Status::Ok && back != content_of(5, 120000)) ++wrong;
          if (st == Status::Ok && e.size != 120000) ++wrong;
          ++done;
        }
      });
    }
    for (int i = 0; i < 40; ++i) {
      std::this_thread::sleep_for(std::chrono::milliseconds(3));
      switch (i % 4) {
        case 0: rig.fs.forget("sftp.test"); break;
        case 1: rig.fs.set_credentials("sftp.test", "alice", "secret"); break;
        case 2: rig.fs.set_connection_limit("sftp.test", 1 + i % 5); break;
        case 3: rig.fs.set_credentials("sftp.test", "alice", i % 8 == 3 ? "wrong" : "secret"); break;
      }
    }
    rig.fs.set_credentials("sftp.test", "alice", "secret");
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    stop = true;
    for (std::thread& t : threads) t.join();
    CHECK(wrong == 0 && done > 0);
    DirectoryEntry e;
    CHECK(rig.fs.stat("/sftp.test/home/alice/data", &e) == Status::Ok && e.size == 120000);
  }
  CHECK(a.live == 0);
}

int main() {
  test_no_waiting_behind_another_connection();
  test_many_threads();
  test_forget_while_in_use();
  if (g_failed) {
    printf("%d checks failed\n", g_failed.load());
    return 1;
  }
  printf("SftpThreadTest: all passed\n");
  return 0;
}
