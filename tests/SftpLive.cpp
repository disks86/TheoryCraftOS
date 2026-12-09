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

// Command-line SFTP client for trying SftpFileSystem against real servers (and tests/sftp_test_server.py) on the machine's own sockets:
//   SftpLive [--user U] [--password P] [--pin HEX] [--ask | --confirm] [--identity KEYFILE] [--passphrase P] [--answer TEXT]... [--give-up]
//            [--proxy socks5|socks4a|http HOST:PORT] [--proxy-user U] [--proxy-password P] [--limit N]
//            [--agent-key KEYFILE]... [--agent-confirm yes|no] [--agent-locked] COMMAND ARGS...
//   ls PATH | stat PATH | cat PATH | put PATH LOCALFILE | write PATH TEXT | append PATH TEXT | rm PATH | mkdir PATH | mv FROM TO | truncate PATH SIZE
//   touch PATH SECONDS | readonly PATH 0|1 | created PATH SECONDS | mode PATH | chmod PATH OCTAL | chmodtouch PATH OCTAL SECONDS | home PATH
//   together PATH PATH...
// --identity: a private key file to log in with (--passphrase: what it is protected with; --certificate: its OpenSSH certificate file). --answer: what to answer the server's questions
// with, one per question in the order they are asked (keyboard-interactive, a new password); each question is printed as
// "prompt NAME|INSTRUCTION|TEXT:ECHO", a banner as "banner TEXT". --give-up: the questions are not answered. --proxy: through that proxy.
// --limit: how many connections the server may have. mode prints the Unix permissions ("mode 644", or "mode unknown"), chmod sets them,
// chmodtouch sets them and the modification time at once. home prints the folder the login starts in (of the server in PATH). together
// opens all the files, reads them in turns and prints "together SIZE SIZE... connections N".
// PATH is a path in the SFTP filesystem: /server[:port]/dir/file. `info` connects and says what was agreed. --pin: the host key fingerprint
// (SHA-256, hex) to expect from the first server in the path. --ask: the server's host key is not trusted until confirmed (the command then
// fails with "untrusted host"); --confirm: the same, and the key the server showed is printed and confirmed before the command runs. touch
// sets the modification time (seconds since 1970).
// --agent-key: the key file (not protected, or protected with --passphrase) goes into an SSH agent (SshAgent) the login then uses; with
// --agent-confirm its keys ask before each signature and are told yes or no ("confirm FINGERPRINT COMMENT" is printed); --agent-locked locks
// the agent once the keys are in. `agent-serve SOCKET` (in place of a command and a path) serves that agent on the Unix socket SOCKET, for
// any program that speaks the agent protocol (ssh-add, paramiko), until it is killed; it prints "agent listening" when it is ready.
// Exit 0 on success; 1 with the status on failure; 2 for bad arguments.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <time.h>
#include <vector>
#include "PosixNetwork.hpp"
#include "Crypto/Random.hpp"
#include "Network/Sftp/SftpFileSystem.hpp"
#include "Network/Ssh/SshAgent.hpp"
#include "Network/Ssh/SshKey.hpp"
#include <poll.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#include <memory>

using namespace network;
using namespace filesystem;

struct HeapAllocator final : allocators::IAllocator {
  void* allocate(uint64_t size) override { return size ? malloc(size) : nullptr; }
  void* allocate_aligned(uint64_t size, uint64_t) override { return size ? malloc(size) : nullptr; }
  void deallocate(void* p) override { free(p); }
};

struct UrandomEntropy final : crypto::IEntropySource {
  bool read(ByteView out) override {
    FILE* f = fopen("/dev/urandom", "rb");
    if (!f) return false;
    const bool ok = fread(out.data(), 1, out.size(), f) == out.size();
    fclose(f);
    return ok;
  }
};

// Answers the server's questions from the command line, and prints what was asked.
struct LinePrompter final : ISshPrompter {
  explicit LinePrompter(allocators::IAllocator& a) : allocator(a) {}
  allocators::IAllocator& allocator;
  std::vector<std::string> answers;
  size_t next = 0;
  bool give_up = false;
  bool answer(StringView, StringView name, StringView instruction, const List<SshPrompt>& prompts, List<String>* out) override {
    for (const SshPrompt& p : prompts.view())
      printf("prompt %.*s|%.*s|%.*s:%d\n", (int)name.size(), name.data(), (int)instruction.size(), instruction.data(), (int)p.text.size(), p.text.view().data(), p.echo ? 1 : 0);
    if (prompts.count() == 0) printf("prompt %.*s|%.*s|\n", (int)name.size(), name.data(), (int)instruction.size(), instruction.data());
    if (give_up) return false;
    for (uint64_t i = 0; i < prompts.count(); ++i) {
      String text(allocator);
      if (next < answers.size() && !text.assign(StringView(answers[next].data(), answers[next].size()))) return false;
      ++next;
      if (!out->push_back(util::move(text))) return false;
    }
    return true;
  }
  void banner(StringView, StringView text) override { printf("banner %.*s\n", (int)text.size(), text.data()); }
};

static const char* detail_name(SshLoginDetail d) {
  switch (d) {
    case SshLoginDetail::None: return "none";
    case SshLoginDetail::Success: return "success";
    case SshLoginDetail::Refused: return "refused";
    case SshLoginDetail::NothingToOffer: return "nothing to offer";
    case SshLoginDetail::Cancelled: return "cancelled";
    case SshLoginDetail::PasswordExpired: return "password expired";
    case SshLoginDetail::NoCommonMethod: return "no common method";
  }
  return "?";
}

static uint64_t host_clock(void*) { return static_cast<uint64_t>(time(nullptr)); }

static uint64_t agent_clock(void*) {
  timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return static_cast<uint64_t>(ts.tv_sec) * 1000 + static_cast<uint64_t>(ts.tv_nsec) / 1000000;
}

// Says yes or no to the agent's keys that ask, and prints what was asked.
struct LineConfirmer final : ISshAgentConfirmer {
  bool say = false;
  bool confirm(StringView fingerprint, StringView comment) override {
    printf("confirm %.*s %.*s\n", (int)fingerprint.size(), fingerprint.data(), (int)comment.size(), comment.data());
    return say;
  }
};

static bool read_file(const std::string& path, std::string* out) {
  FILE* in = fopen(path.c_str(), "rb");
  if (!in) return false;
  char buf[4096];
  size_t n;
  while ((n = fread(buf, 1, sizeof buf, in)) > 0) out->append(buf, n);
  fclose(in);
  return true;
}

// The agent on a Unix socket of this machine: every connection's bytes go through an SshAgentStream, as the kernel's socket server
// (src/Network/Ssh/Agent) does it on the system's own sockets.
static int serve_agent(SshAgent& agent, allocators::IAllocator& alloc, const std::string& path) {
  sockaddr_un address = {};
  address.sun_family = AF_UNIX;
  if (path.size() >= sizeof address.sun_path) { fprintf(stderr, "socket path too long\n"); return 2; }
  memcpy(address.sun_path, path.c_str(), path.size() + 1);
  unlink(path.c_str());
  const int listener = socket(AF_UNIX, SOCK_STREAM, 0);
  if (listener < 0 || bind(listener, reinterpret_cast<const sockaddr*>(&address), sizeof address) != 0 || listen(listener, 16) != 0) { perror("agent socket"); return 2; }
  printf("agent listening\n");
  fflush(stdout);
  struct Peer {
    int fd;
    std::unique_ptr<SshAgentStream> stream;
  };
  std::vector<Peer> peers;
  for (;;) {
    std::vector<pollfd> fds;
    fds.push_back({listener, POLLIN, 0});
    for (const Peer& p : peers) fds.push_back({p.fd, POLLIN, 0});
    if (poll(fds.data(), fds.size(), -1) < 0) return 0;
    if (fds[0].revents & POLLIN) {
      const int fd = accept(listener, nullptr, nullptr);
      if (fd >= 0) peers.push_back({fd, std::make_unique<SshAgentStream>(agent, alloc)});
    }
    for (size_t k = 1; k < fds.size(); ++k) {
      if (!fds[k].revents) continue;
      Peer& p = peers[k - 1];
      uint8_t buffer[8192];
      const ssize_t got = read(p.fd, buffer, sizeof buffer);
      bool on = got > 0;
      ByteBuffer out(alloc);
      if (on) on = p.stream->feed(ConstByteView(buffer, static_cast<uint64_t>(got)), &out);
      for (uint64_t sent = 0; sent < out.size();) {   // (what was answered before a broken message still goes out)
        const ssize_t n = write(p.fd, out.view().data() + sent, out.size() - sent);
        if (n <= 0) { on = false; break; }
        sent += static_cast<uint64_t>(n);
      }
      if (!on) {
        close(p.fd);
        p.fd = -1;
      }
    }
    for (size_t k = peers.size(); k-- > 0;)
      if (peers[k].fd < 0) peers.erase(peers.begin() + static_cast<long>(k));
  }
}

static SftpFileSystem* g_fs = nullptr;
static std::string g_host;
static int fail(const char* what, Status s) {
  printf("FAILED %s: %s", what, status_name(s));
  if (g_fs && (s == Status::LoginFailed || s == Status::LoginRequired || s == Status::Unsupported))   // (how the login ended)
    printf(" (login: %s)", detail_name(g_fs->login_detail(StringView(g_host.data(), g_host.size()))));
  printf("\n");
  return 1;
}

int main(int argc, char** argv) {
  HeapAllocator alloc;
  PosixNetworkStack stack(alloc);
  SingleStackNetwork net(stack);
  UrandomEntropy urandom;
  crypto::DrbgRandom rng(urandom);
  if (!rng.initialize()) { fprintf(stderr, "no entropy\n"); return 2; }
  HostTrust trust(alloc);
  SftpFileSystem fs(net, alloc, rng, trust);
  set_unix_clock(host_clock, nullptr);   // (the year of a listing's "Jan  2 12:34" is told from it)
  std::string user, password, pin, identity, passphrase, certificate, proxy_kind, proxy_host, proxy_user, proxy_password;
  bool have_user = false, ask = false, confirm = false;
  uint32_t limit = 0;
  LinePrompter prompter(alloc);
  bool use_prompter = false;
  SshAgent agent(alloc, rng, agent_clock, nullptr);
  LineConfirmer confirmer;
  std::vector<std::string> agent_keys;
  bool agent_confirm = false, agent_locked = false;
  g_fs = &fs;
  int i = 1;
  for (; i < argc; ++i) {
    const std::string a = argv[i];
    if (a == "--user" && i + 1 < argc) { user = argv[++i]; have_user = true; }
    else if (a == "--password" && i + 1 < argc) { password = argv[++i]; have_user = true; }
    else if (a == "--pin" && i + 1 < argc) { pin = argv[++i]; }
    else if (a == "--ask") { ask = true; }
    else if (a == "--confirm") { ask = confirm = true; }
    else if (a == "--identity" && i + 1 < argc) { identity = argv[++i]; }
    else if (a == "--passphrase" && i + 1 < argc) { passphrase = argv[++i]; }
    else if (a == "--certificate" && i + 1 < argc) { certificate = argv[++i]; }
    else if (a == "--answer" && i + 1 < argc) { prompter.answers.push_back(argv[++i]); use_prompter = true; }
    else if (a == "--give-up") { prompter.give_up = use_prompter = true; }
    else if (a == "--proxy" && i + 2 < argc) { proxy_kind = argv[++i]; proxy_host = argv[++i]; }
    else if (a == "--proxy-user" && i + 1 < argc) { proxy_user = argv[++i]; }
    else if (a == "--proxy-password" && i + 1 < argc) { proxy_password = argv[++i]; }
    else if (a == "--limit" && i + 1 < argc) { limit = static_cast<uint32_t>(strtoul(argv[++i], nullptr, 10)); }
    else if (a == "--agent-key" && i + 1 < argc) { agent_keys.push_back(argv[++i]); }
    else if (a == "--agent-confirm" && i + 1 < argc) { agent_confirm = true; confirmer.say = strcmp(argv[++i], "yes") == 0; }
    else if (a == "--agent-locked") { agent_locked = true; }
    else break;
  }
  if (i >= argc) {
    fprintf(stderr, "usage: SftpLive [--user U] [--password P] [--pin HEX] [--ask | --confirm] [--identity KEYFILE] [--passphrase P] [--certificate FILE] [--answer TEXT]... [--give-up] "
                    "[--proxy socks5|socks4a|http HOST:PORT] [--proxy-user U] [--proxy-password P] [--limit N] "
                    "[--agent-key KEYFILE]... [--agent-confirm yes|no] [--agent-locked] COMMAND ARGS...\n");
    return 2;
  }
  const bool serving = strcmp(argv[i], "agent-serve") == 0;
  if (!agent_keys.empty() || agent_locked || serving) {
    for (const std::string& file_name : agent_keys) {
      std::string file;
      if (!read_file(file_name, &file)) { fprintf(stderr, "cannot read %s\n", file_name.c_str()); return 2; }
      SharedPointer<SshPrivateKey> key;
      const Status parsed = SshPrivateKey::parse(ConstByteView(reinterpret_cast<const uint8_t*>(file.data()), file.size()), StringView(passphrase.data(), passphrase.size()), alloc, &key);
      if (parsed != Status::Ok) { printf("FAILED agent key file: %s\n", status_name(parsed)); return 1; }
      SshAgentConstraints constraints;
      constraints.confirm = agent_confirm;
      const StringView comment = key->comment().empty() ? StringView(file_name.data(), file_name.size()) : key->comment();
      if (agent.add(key, comment, constraints) != SshAgentResult::Ok) { printf("FAILED agent add\n"); return 1; }
    }
    if (agent_confirm) agent.set_confirmer(&confirmer);
    if (agent_locked && agent.lock("locked for the test") != SshAgentResult::Ok) { printf("FAILED agent lock\n"); return 1; }
    fs.set_agent(&agent);
  }
  if (serving) {
    if (i + 1 >= argc) { fprintf(stderr, "agent-serve SOCKET\n"); return 2; }
    return serve_agent(agent, alloc, argv[i + 1]);
  }
  if (use_prompter) fs.set_prompter(&prompter);
  const std::string cmd = argv[i++];
  auto arg = [&](int k) { return k < argc ? std::string(argv[k]) : std::string(); };
  const std::string path = arg(i);
  if (path.size() > 1) {   // the login is for the server named first in the path
    const size_t slash = path.find('/', 1);
    const StringView host(path.data() + 1, (slash == std::string::npos ? path.size() : slash) - 1);
    g_host.assign(host.data(), host.size());
    if (have_user) fs.set_credentials(host, StringView(user.data(), user.size()), StringView(password.data(), password.size()));
    if (!identity.empty()) {
      std::string file;
      FILE* in = fopen(identity.c_str(), "rb");
      if (!in) { fprintf(stderr, "cannot read %s\n", identity.c_str()); return 2; }
      char buf[4096];
      size_t n;
      while ((n = fread(buf, 1, sizeof buf, in)) > 0) file.append(buf, n);
      fclose(in);
      const ConstByteView bytes(reinterpret_cast<const uint8_t*>(file.data()), file.size());
      SharedPointer<SshPrivateKey> key;
      const Status parsed = SshPrivateKey::parse(bytes, StringView(passphrase.data(), passphrase.size()), alloc, &key);
      if (parsed != Status::Ok) {
        printf("FAILED key file: %s%s\n", status_name(parsed), SshPrivateKey::is_encrypted(bytes) ? " (protected with a passphrase)" : "");
        return 1;
      }
      if (!certificate.empty()) {   // the key's certificate (the "-cert.pub" file an authority made for it)
        std::string cert_file;
        FILE* cert_in = fopen(certificate.c_str(), "rb");
        if (!cert_in) { fprintf(stderr, "cannot read %s\n", certificate.c_str()); return 2; }
        while ((n = fread(buf, 1, sizeof buf, cert_in)) > 0) cert_file.append(buf, n);
        fclose(cert_in);
        const Status attached = key->set_certificate(ConstByteView(reinterpret_cast<const uint8_t*>(cert_file.data()), cert_file.size()));
        if (attached != Status::Ok) {
          printf("FAILED certificate: %s\n", status_name(attached));
          return 1;
        }
      }
      fs.set_identity(host, key);
    }
    if (!proxy_kind.empty()) {
      ProxySettings proxy(alloc);
      proxy.kind = proxy_kind == "socks5" ? ProxyKind::Socks5 : proxy_kind == "socks4a" ? ProxyKind::Socks4a : proxy_kind == "http" ? ProxyKind::HttpConnect : ProxyKind::None;
      const size_t colon = proxy_host.rfind(':');
      if (proxy.kind == ProxyKind::None || colon == std::string::npos) { fprintf(stderr, "bad proxy\n"); return 2; }
      proxy.port = static_cast<uint16_t>(strtoul(proxy_host.c_str() + colon + 1, nullptr, 10));
      if (!proxy.host.assign(StringView(proxy_host.data(), colon)) || !proxy.user.assign(StringView(proxy_user.data(), proxy_user.size())) ||
          !proxy.password.assign(StringView(proxy_password.data(), proxy_password.size()))) { fprintf(stderr, "out of memory\n"); return 2; }
      fs.set_proxy(host, proxy);
    }
    if (limit) fs.set_connection_limit(host, limit);
    if (!pin.empty() && pin.size() == 64) {
      uint8_t fp[32];
      for (int k = 0; k < 32; ++k) fp[k] = static_cast<uint8_t>(strtoul(pin.substr(k * 2, 2).c_str(), nullptr, 16));
      String key(alloc);
      SftpFileSystem::trust_key(host, &key);
      trust.check(key.view(), fp);
    }
    if (ask) {
      String key(alloc);
      if (!SftpFileSystem::trust_key(host, &key) || !trust.ask_first(key.view())) { fprintf(stderr, "out of memory\n"); return 2; }
      if (confirm) {   // what a program does that asks its user: connect, show what the server offered, take the answer, connect again
        const std::string top = path.substr(0, slash == std::string::npos ? path.size() : slash);
        DirectoryEntry e;
        const Status first = fs.stat(StringView(top.data(), top.size()), &e);
        uint8_t offered[32];
        bool changed = false;
        if (first == Status::UntrustedHost && trust.pending(key.view(), offered, &changed)) {
          printf("pending ");
          for (uint8_t b : offered) printf("%02x", b);
          printf(" changed=%d\n", changed ? 1 : 0);
          if (!trust.confirm(key.view())) return fail("confirm", first);
        }
      }
    }
  }
  auto sv = [](const std::string& s) { return StringView(s.data(), s.size()); };
  if (cmd == "info") {
    UniquePointer<IDirectory> dir;
    const Status st = fs.open_directory(sv(path), &dir);
    return st == Status::Ok ? (printf("connected\n"), 0) : fail("connect", st);
  }
  if (cmd == "ls") {
    UniquePointer<IDirectory> dir;
    Status s = fs.open_directory(sv(path), &dir);
    if (s != Status::Ok) return fail("open_directory", s);
    DirectoryEntry e;
    while ((s = dir->next(&e)) == Status::Ok)
      printf("%s%s %llu mtime=%llu\n", e.name.c_str(), e.type == NodeType::Directory ? "/" : "", (unsigned long long)e.size, (unsigned long long)e.modified);
    return s == Status::EndOfDirectory ? 0 : fail("next", s);
  }
  if (cmd == "stat") {
    DirectoryEntry e;
    const Status s = fs.stat(sv(path), &e);
    if (s != Status::Ok) return fail("stat", s);
    printf("%s %s %llu mtime=%llu%s\n", e.name.c_str(), e.type == NodeType::Directory ? "directory" : "file", (unsigned long long)e.size, (unsigned long long)e.modified,
           e.read_only ? " read-only" : "");
    return 0;
  }
  if (cmd == "cat") {
    UniquePointer<IFile> f;
    Status s = fs.open_file(sv(path), OpenMode::Read, &f);
    if (s != Status::Ok) return fail("open_file", s);
    uint64_t offset = 0;
    uint8_t buf[100000];
    for (;;) {
      uint64_t got = 0;
      s = f->read(offset, ByteView(buf, sizeof buf), &got);
      if (s != Status::Ok) return fail("read", s);
      if (got == 0) break;
      fwrite(buf, 1, got, stdout);
      offset += got;
    }
    return 0;
  }
  if (cmd == "put" || cmd == "write" || cmd == "append") {
    std::string data;
    if (cmd == "put") {
      FILE* in = fopen(arg(i + 1).c_str(), "rb");
      if (!in) { fprintf(stderr, "cannot read %s\n", arg(i + 1).c_str()); return 2; }
      char buf[65536];
      size_t n;
      while ((n = fread(buf, 1, sizeof buf, in)) > 0) data.append(buf, n);
      fclose(in);
    } else {
      data = arg(i + 1);
    }
    UniquePointer<IFile> f;
    Status s = fs.open_file(sv(path), cmd == "append" ? OpenMode::CreateOrOpen : OpenMode::CreateTruncate, &f);
    if (s != Status::Ok) return fail("open_file", s);
    uint64_t wrote = 0;
    s = f->write(cmd == "append" ? f->size() : 0, ConstByteView(reinterpret_cast<const uint8_t*>(data.data()), data.size()), &wrote);
    if (s != Status::Ok || wrote != data.size()) return fail("write", s);
    s = f->flush();
    if (s != Status::Ok) return fail("flush", s);
    printf("wrote %llu bytes\n", (unsigned long long)wrote);
    return 0;
  }
  if (cmd == "truncate") {
    UniquePointer<IFile> f;
    Status s = fs.open_file(sv(path), OpenMode::ReadWrite, &f);
    if (s != Status::Ok) return fail("open_file", s);
    s = f->resize(strtoull(arg(i + 1).c_str(), nullptr, 10));
    return s == Status::Ok ? 0 : fail("resize", s);
  }
  if (cmd == "touch" || cmd == "readonly" || cmd == "created") {
    MetadataChange change;
    const uint64_t value = strtoull(arg(i + 1).c_str(), nullptr, 10);
    if (cmd == "touch") { change.set_modified = true; change.modified = value; }
    else if (cmd == "readonly") { change.set_read_only = true; change.read_only = value != 0; }
    else { change.set_created = true; change.created = value; }
    const Status s = fs.set_metadata(sv(path), change);
    return s == Status::Ok ? 0 : fail("set_metadata", s);
  }
  if (cmd == "mode") {
    DirectoryEntry e;
    const Status s = fs.stat(sv(path), &e);
    if (s != Status::Ok) return fail("stat", s);
    if (e.unix_mode_known) printf("mode %o\n", e.unix_mode);
    else printf("mode unknown\n");
    return 0;
  }
  if (cmd == "chmod" || cmd == "chmodtouch") {
    MetadataChange change;
    change.set_unix_mode = true;
    change.unix_mode = static_cast<uint16_t>(strtoul(arg(i + 1).c_str(), nullptr, 8));
    if (cmd == "chmodtouch") { change.set_modified = true; change.modified = strtoull(arg(i + 2).c_str(), nullptr, 10); }
    const Status s = fs.set_metadata(sv(path), change);
    return s == Status::Ok ? 0 : fail("set_metadata", s);
  }
  if (cmd == "home") {
    String home(alloc);
    const Status s = fs.home_folder(StringView(g_host.data(), g_host.size()), &home);
    if (s != Status::Ok) return fail("home_folder", s);
    printf("home %s\n", home.c_str());
    return 0;
  }
  if (cmd == "together") {   // every file open at once, read in turns
    std::vector<UniquePointer<IFile>> files;
    std::vector<uint64_t> sizes;
    for (int k = i; k < argc; ++k) {
      UniquePointer<IFile> f;
      const Status s = fs.open_file(sv(arg(k)), OpenMode::Read, &f);
      if (s != Status::Ok) return fail("open_file", s);
      files.push_back(util::move(f));
      sizes.push_back(0);
    }
    static uint8_t buf[50000];
    for (bool more = true; more;) {
      more = false;
      for (size_t k = 0; k < files.size(); ++k) {
        uint64_t got = 0;
        const Status s = files[k]->read(sizes[k], ByteView(buf, sizeof buf), &got);
        if (s != Status::Ok) return fail("read", s);
        sizes[k] += got;
        more = more || got > 0;
      }
    }
    DirectoryEntry e;   // (something else while they are all open)
    const Status s = fs.stat(sv(path), &e);
    if (s != Status::Ok) return fail("stat", s);
    printf("together");
    for (uint64_t size : sizes) printf(" %llu", (unsigned long long)size);
    printf(" connections %u\n", fs.connection_count(StringView(g_host.data(), g_host.size())));
    return 0;
  }
  if (cmd == "rm") { const Status s = fs.remove(sv(path)); return s == Status::Ok ? 0 : fail("remove", s); }
  if (cmd == "mkdir") { const Status s = fs.create_directory(sv(path)); return s == Status::Ok ? 0 : fail("create_directory", s); }
  if (cmd == "mv") { const Status s = fs.rename(sv(path), sv(arg(i + 1))); return s == Status::Ok ? 0 : fail("rename", s); }
  fprintf(stderr, "unknown command %s\n", cmd.c_str());
  return 2;
}
