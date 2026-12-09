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

#include "Network/Ssh/Agent/SshAgentSocketServer.hpp"
#include "FileSystem/SystemLayout.hpp"
#include "Utility/Move.hpp"

namespace network {

using process::UnixInFlight;
using process::UnixName;
using process::UnixStatus;

SshAgentSocketServer::Connection::~Connection() {
  inbox.writable_view().fill(0);
  // (the stores must not be dropped as dead: the memory is about to be freed)
  __asm__ __volatile__("" : : "r"(inbox.writable_view().data()) : "memory");
}

SshAgentSocketServer::SshAgentSocketServer(SshAgent& agent, process::UnixSocketManager& sockets, allocators::IAllocator& allocator)
    : agent_(agent), sockets_(sockets), allocator_(allocator), connections_(allocator), chunk_(allocator) {
  (void)chunk_.put_zeros(kReadChunk);   // (without memory the chunk is empty and nothing is ever read: listen() says so)
}

SshAgentSocketServer::~SshAgentSocketServer() {
  stop();
  for (UniquePointer<Connection>& c : connections_.view()) sockets_.release(c->socket);
  connections_.clear();
  __atomic_store_n(&connection_count_, 0u, __ATOMIC_RELAXED);
  for (const uint32_t listener : ArrayView<const uint32_t>(listeners_, listener_count_)) sockets_.release(listener);
  listener_count_ = 0;
}

bool SshAgentSocketServer::bind_one(UnixName::Kind kind, StringView name, StringView host_path) {
  if (listener_count_ == kMaxListeners) [[unlikely]] return false;
  uint32_t id = 0;
  if (sockets_.create(process::UnixType::Stream, 0, &id) != UnixStatus::Ok) [[unlikely]] return false;
  const UnixName un = UnixName::from(kind, name.bytes());
  UnixStatus st;
  {
    process::ISystemSync& sync = sockets_.sync();
    sync.lock();
    st = sockets_.bind_locked(id, un, host_path);
    if (st == UnixStatus::Ok) st = sockets_.listen_locked(id, process::UnixSocketManager::kMaxBacklog);
    sync.unlock();
  }
  if (st != UnixStatus::Ok) [[unlikely]] {
    sockets_.release(id);
    return false;
  }
  listeners_[listener_count_++] = id;
  return true;
}

bool SshAgentSocketServer::listen(StringView linux_path, StringView host_path, filesystem::IFileSystem* files) {
  if (chunk_.size() != kReadChunk) [[unlikely]] return false;
  if (linux_path.empty() || linux_path.size() >= process::kUnixPathMax) [[unlikely]] return false;   // (a longer name would be cut: another socket's name)
  bool any = bind_one(UnixName::Kind::Abstract, linux_path, StringView());
  if (files && !host_path.empty()) {
    String folder(allocator_);
    for (uint64_t i = 1; i < host_path.size(); ++i) {
      if (host_path[i] != '/') continue;
      if (!folder.assign(host_path.first(i))) [[unlikely]] return any;
      (void)filesystem::layout::create_folder(*files, folder.c_str());   // (a folder that could not be made shows below: the file cannot be)
    }
    String path(allocator_);
    if (!path.assign(host_path)) [[unlikely]] return any;
    (void)files->remove(path.view());   // (one left from an earlier start would say "address in use")
    UniquePointer<filesystem::IFile> file;
    if (files->open_file(path.view(), filesystem::OpenMode::CreateOrOpen, &file) == filesystem::Status::Ok) {
      file.reset();
      any |= bind_one(UnixName::Kind::Path, linux_path, path.view());
    }
  }
  return any;
}

bool SshAgentSocketServer::listen_standard_socket(filesystem::IFileSystem* files) {
  namespace layout = filesystem::layout;
  String linux_path(allocator_), host_path(allocator_);
  if (!linux_path.append(layout::kLinuxRuntimeFolder) || !linux_path.push_back('/') || !linux_path.append(layout::kSshAgentSocket) ||
      !host_path.append(layout::kRuntimeFolder) || !host_path.push_back('/') || !host_path.append(layout::kSshAgentSocket)) [[unlikely]]
    return false;
  return listen(linux_path.view(), host_path.view(), files);
}

void SshAgentSocketServer::send_owed_locked(Connection& c, bool* moved) {
  while (!c.dead && c.sent < c.pending.size()) {
    uint32_t sent = 0;
    const UnixStatus st = sockets_.send_locked(c.socket, c.pending.view().subview(c.sent), nullptr, 0, nullptr, &sent);
    if (st == UnixStatus::WouldBlock) break;
    if (st != UnixStatus::Ok) {
      c.dead = true;
      break;
    }
    c.sent += sent;
    *moved = true;
    if (sent == 0) break;
  }
}

bool SshAgentSocketServer::pump() {
  bool moved = false;
  List<uint32_t> accepted(allocator_), refused(allocator_);
  Queue<UnixInFlight> rights(allocator_);   // descriptors clients sent along: nothing the protocol has a use for
  process::ISystemSync& sync = sockets_.sync();
  sync.lock();
  for (const uint32_t listener : ArrayView<const uint32_t>(listeners_, listener_count_)) {
    for (;;) {
      uint32_t id = 0;
      if (sockets_.accept_locked(listener, &id) != UnixStatus::Ok) break;
      moved = true;
      const bool room = connections_.count() + accepted.count() < kMaxConnections;
      if (room && accepted.push_back(id)) continue;
      if (!refused.push_back(id)) [[unlikely]] {   // (not even a note of it: let go of here, the lock given up for it)
        sync.unlock();
        sockets_.release(id);
        sync.lock();
      }
    }
  }
  for (UniquePointer<Connection>& p : connections_.view()) {
    Connection& c = *p;
    if (c.dead) continue;
    send_owed_locked(c, &moved);
    uint64_t taken = 0;
    // (a connection that does not take its answers is not asked for more requests; one whose stream is over is not read at all)
    while (!c.dead && !c.closing && taken < kMaxReadPerRound && c.pending.size() - c.sent < kMaxPending) {
      process::UnixSocketManager::Received got;
      const UnixStatus st = sockets_.receive_locked(c.socket, chunk_.writable_view(), false, &got, &rights);
      if (st == UnixStatus::WouldBlock) break;
      if (st != UnixStatus::Ok || got.end_of_file) {
        c.dead = true;
        break;
      }
      if (got.got == 0) break;
      if (!c.inbox.append(chunk_.view().first(got.got))) [[unlikely]] {
        c.dead = true;
        break;
      }
      taken += got.got;
      moved = true;
    }
  }
  sync.unlock();
  // (a chunk may have carried a private key on its way to the agent)
  chunk_.writable_view().fill(0);
  if (rights.count() != 0) sockets_.release_rights(rights);
  for (const uint32_t id : refused.view()) sockets_.release(id);
  for (const uint32_t id : accepted.view()) {
    UniquePointer<Connection> c = UniquePointer<Connection>::make(allocator_, agent_, allocator_);
    if (!c) [[unlikely]] {
      sockets_.release(id);
      continue;
    }
    c->socket = id;
    if (!connections_.push_back(util::move(c))) [[unlikely]] sockets_.release(id);
  }
  // The agent's turn, the system's lock let go: it may sign for a while, or wait for the user.
  for (UniquePointer<Connection>& p : connections_.view()) {
    Connection& c = *p;
    if (c.sent == c.pending.size()) {
      c.pending.clear();
      c.sent = 0;
    }
    if (c.inbox.size() == 0) continue;
    if (!c.dead && !c.stream.feed(c.inbox.view(), &c.pending)) c.closing = true;
    c.inbox.writable_view().fill(0);
    c.inbox.clear();
    moved = true;
  }
  sync.lock();
  for (UniquePointer<Connection>& p : connections_.view()) send_owed_locked(*p, &moved);
  sync.unlock();
  for (uint64_t i = 0; i < connections_.count();) {
    Connection& c = *connections_[i];
    if (c.dead || (c.closing && c.sent == c.pending.size())) {
      sockets_.release(c.socket);
      connections_.remove_at(i);
      moved = true;
    } else {
      ++i;
    }
  }
  __atomic_store_n(&connection_count_, static_cast<uint32_t>(connections_.count()), __ATOMIC_RELAXED);
  return moved;
}

bool SshAgentSocketServer::ready_locked() {
  for (const uint32_t listener : ArrayView<const uint32_t>(listeners_, listener_count_))
    if (sockets_.readiness_locked(listener).readable) return true;
  for (const UniquePointer<Connection>& p : connections_.view()) {
    const process::UnixReadiness r = sockets_.readiness_locked(p->socket);
    const bool owes = p->sent < p->pending.size();
    if (r.error || r.hangup) return true;
    if (r.readable && !p->closing && p->pending.size() - p->sent < kMaxPending) return true;
    if (owes && r.writable) return true;
  }
  return false;
}

void SshAgentSocketServer::wait(uint64_t timeout_ns) {
  process::ISystemSync& sync = sockets_.sync();
  sync.lock();
  if (!stopping_ && !ready_locked()) sync.wait(timeout_ns);
  sync.unlock();
}

void SshAgentSocketServer::thread_main(void* self) {
  SshAgentSocketServer& s = *static_cast<SshAgentSocketServer*>(self);
  while (!s.stopping_) {
    for (uint32_t rounds = 0; rounds < 16 && s.pump(); ++rounds) {}
    s.wait(1000ull * 1000 * 1000);   // (nothing here ticks: a second is only how long a missed wake-up could last)
  }
}

bool SshAgentSocketServer::start() {
  if (thread_) return true;
  stopping_ = false;
  thread_ = kernel::spawn(&SshAgentSocketServer::thread_main, this, "ssh-agent");
  return thread_ != nullptr;
}

void SshAgentSocketServer::stop() {
  if (!thread_) return;
  stopping_ = true;
  process::ISystemSync& sync = sockets_.sync();
  sync.lock();
  sync.notify_all();
  sync.unlock();
  kernel::join(thread_);
  thread_ = nullptr;
}

}  // namespace network
