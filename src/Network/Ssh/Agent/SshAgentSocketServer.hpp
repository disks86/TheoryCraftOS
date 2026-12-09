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

// The SSH agent's socket: the system's AF_UNIX sockets (src/Process/UnixSockets.hpp), carried by one kernel thread ("ssh-agent"), so that
// Linux programs (ssh, ssh-add, git, scp, anything that speaks the agent protocol) use the kernel's agent (SshAgent.hpp) as they would use
// OpenSSH's.
//
// It listens at $SSH_AUTH_SOCK as Linux programs see it - /run/user/0/ssh-agent.socket, in their environment (Process/ProgramEnvironment.cpp);
// on the system's disk /Linux/run/user/0/ssh-agent.socket - and under the same abstract name, which Windows programs reach through ws2_32's
// AF_UNIX too (filesystem::layout has the names). Every connection has an SshAgentStream: bytes go to it as they come, its answers go out as
// the socket takes them. A connection that lets kMaxPending bytes of answers wait is not read from until it has taken them; one that breaks
// the protocol's framing is closed, as OpenSSH's agent closes it. Descriptors a client sends along (SCM_RIGHTS) mean nothing here and are
// let go of.
//
// Who may connect: every process that can reach the socket, which today is every process - there is one user (uid 0, as for the D-Bus and
// PipeWire sockets). Such a program can list the keys, sign with them, add and remove keys and lock the agent; it can never read a private
// key. A key added with the "confirm" constraint asks the user before each signature, whoever asks for it.
//
// A signature with a key that asks for confirmation waits for the user on this thread: the other connections wait with it (OpenSSH's agent
// does the same while its askpass is open).
//
// Locking: sockets are moved under the system's lock (ISystemSync), the agent is called with it let go.
#pragma once
#include <stdint.h>
#include "FileSystem/IFileSystem.hpp"
#include "Kernel/Thread.hpp"
#include "Network/Ssh/SshAgent.hpp"
#include "ObjectContainer/List.hpp"
#include "Process/UnixSockets.hpp"
#include "Utility/UniquePointer.hpp"

namespace network {

class SshAgentSocketServer {
 public:
  static constexpr uint32_t kMaxListeners = 4;
  static constexpr uint32_t kMaxConnections = 256;           // one more is accepted and closed at once
  static constexpr uint64_t kReadChunk = 16 * 1024;
  static constexpr uint64_t kMaxReadPerRound = 2 * uint64_t{SshAgentStream::kMaxMessage};
  static constexpr uint64_t kMaxPending = 1024 * 1024;       // answers waiting to be taken: above it the connection is not read from

  SshAgentSocketServer(SshAgent& agent, process::UnixSocketManager& sockets, allocators::IAllocator& allocator);
  ~SshAgentSocketServer();
  SshAgentSocketServer(const SshAgentSocketServer&) = delete;
  SshAgentSocketServer& operator=(const SshAgentSocketServer&) = delete;

  // Listens at `linux_path` (as Linux programs see it): as the abstract name and, when `files` is given, as the socket file `host_path` of
  // the system's file system (its folders are made). False when neither could be bound.
  [[nodiscard]] bool listen(StringView linux_path, StringView host_path, filesystem::IFileSystem* files);
  // The same at the standard place: $XDG_RUNTIME_DIR/ssh-agent.socket (filesystem::layout::kSshAgentSocket).
  [[nodiscard]] bool listen_standard_socket(filesystem::IFileSystem* files);
  // One round: new connections, bytes in, the agent's answers, bytes out. True when anything moved.
  bool pump();
  void wait(uint64_t timeout_ns);
  [[nodiscard]] bool start();
  void stop();
  // The connections there are, as of the end of the last round (from any thread).
  uint32_t connections() const { return __atomic_load_n(&connection_count_, __ATOMIC_RELAXED); }

 private:
  struct Connection {
    Connection(SshAgent& agent, allocators::IAllocator& allocator) : stream(agent, allocator), inbox(allocator), pending(allocator) {}
    ~Connection();   // (the input may have held a private key that was being added: overwritten)
    uint32_t socket = 0;
    SshAgentStream stream;
    ByteBuffer inbox;        // bytes read under the lock, for the stream
    ByteBuffer pending;      // answers; `sent` bytes of them have gone
    uint64_t sent = 0;
    bool dead = false;       // the socket is gone or broken: closed at the end of the round
    bool closing = false;    // the stream is over (bad framing): closed once what is pending has gone
  };
  static void thread_main(void* self);
  bool ready_locked();
  [[nodiscard]] bool bind_one(process::UnixName::Kind kind, StringView name, StringView host_path);
  void send_owed_locked(Connection& c, bool* moved);

  SshAgent& agent_;
  process::UnixSocketManager& sockets_;
  allocators::IAllocator& allocator_;
  uint32_t listeners_[kMaxListeners] = {};
  uint32_t listener_count_ = 0;
  List<UniquePointer<Connection>> connections_;
  uint32_t connection_count_ = 0;   // connections_.count(), for connections()
  ByteBuffer chunk_;
  volatile bool stopping_ = false;
  kernel::Thread* thread_ = nullptr;
};

}  // namespace network
