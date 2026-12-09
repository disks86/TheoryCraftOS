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

// The client side of the SSH transport (RFC 4253), user authentication (RFC 4252: "none", "publickey", "password"; RFC 4256
// "keyboard-interactive") and one session channel (RFC 4254) over a TCP connection, enough to run a subsystem such as SFTP on. Polled like the
// sockets underneath: every call waits for the network (polling the stack) and gives up when nothing has moved for 30 seconds. One thread at a time.
//   Key exchange: curve25519-sha256. Host keys: ssh-ed25519, ecdsa-sha2-nistp256, rsa-sha2-256 / -512. Ciphers: aes128-ctr, aes256-ctr.
//   MACs: hmac-sha2-256 / -512 (also the encrypt-then-MAC forms). No compression. The "strict key exchange" countermeasure is used when the
//   server offers it, and the server's extension list (RFC 8308, "server-sig-algs") is asked for and used to pick an RSA key's signature.
//   User keys: see SshKey.hpp (Ed25519, RSA with SHA-2 or - only for a server that knows nothing else - SHA-1, ECDSA on the NIST curves).
//   The keys of the system's authentication agent (SshAgent.hpp) are offered too when a login names it (SshLogin::agent).
// Not supported: agent forwarding (there are no shell sessions to forward it into), host based and GSSAPI logins, several channels,
// rekeying started by this side (a server's is answered), port forwarding.
#pragma once
#include "Crypto/Crypto.hpp"
#include "Crypto/Random.hpp"
#include "FileSystem/FileSystemTypes.hpp"
#include "Network/HostTrust.hpp"
#include "Network/INetworkStack.hpp"
#include "Network/Ssh/SshKey.hpp"
#include "ObjectContainer/List.hpp"
#include "Network/Ssh/SshWire.hpp"
#include "Utility/ByteBuffer.hpp"

namespace network {

class SshAgent;
struct SshAgentIdentity;

// One question of a keyboard-interactive login: its text, and whether what is typed may be shown.
struct SshPrompt {
  String text;
  bool echo;
};

// Whoever can ask the user during a login. Called on the thread that does the file operation (the one that made the connection), and may
// block for as long as the user takes.
class ISshPrompter {
 public:
  // The server asks `prompts` (possibly none: then `name` and `instruction` are only to be shown), under the title `name` with the
  // explanation `instruction` (either may be empty). One answer per prompt goes to *answers, in order. False: the user gave up - the
  // login ends and the operation returns Status::LoginRequired.
  virtual bool answer(StringView host, StringView name, StringView instruction, const List<SshPrompt>& prompts, List<String>* answers) = 0;
  // A message the server wants shown before the login (SSH_MSG_USERAUTH_BANNER): a legal notice, say.
  virtual void banner(StringView host, StringView text) = 0;

 protected:
  ISshPrompter() = default;
  ~ISshPrompter() = default;
};

// How a login ended, beyond its status.
enum class SshLoginDetail : uint8_t {
  None,             // no login was tried
  Success,
  Refused,          // the server turned down what was offered (LoginFailed)
  NothingToOffer,   // the server wants a method for which nothing is there: a key, a password, or somebody to ask (LoginRequired)
  Cancelled,        // the prompter's user gave up (LoginRequired)
  PasswordExpired,  // the server wants the password changed and there was nobody to ask for a new one (LoginFailed)
  NoCommonMethod,   // the server offers only methods that are not implemented (Unsupported)
};

// What a login may use.
struct SshLogin {
  StringView host;                          // the server as the user names it (for the prompter)
  StringView user;
  StringView password;                      // empty: none
  SharedPointer<SshPrivateKey> identity;    // null: none
  SshAgent* agent = nullptr;                // null: none. Its keys are offered after `identity`; it must outlive the login.
  ISshPrompter* prompter = nullptr;         // null: nobody to ask
  String* changed_password = nullptr;       // set to the new password when the server had it changed during the login (and took it)
};

class SshSession {
 public:
  SshSession(INetworkStack& stack, SharedPointer<ITcpSocket> socket, allocators::IAllocator& allocator, crypto::IRandom& random);
  ~SshSession();
  SshSession(const SshSession&) = delete;
  SshSession& operator=(const SshSession&) = delete;

  // Exchanges versions and keys, and checks the server's host key signature. The key's fingerprint is looked up in `trust` under `trust_key`:
  // a key that is not the one seen before, or one that waits for the user's word (HostTrust::ask_first), gives Status::UntrustedHost and is
  // left pending there. Network for a connection that failed, Unsupported if no algorithms are shared (or the server is not SSH 2).
  filesystem::Status handshake(HostTrust& trust, StringView trust_key);
  // Logs in. The server is first asked which methods it takes (the "none" request); then, as far as it lists them: public keys - the
  // identity's, then each key the agent holds, in its order (every key is asked about first without a signature, and only a key the
  // server says it takes is signed with, over the session identifier; the agent signs its own, and a key it will not sign with - one
  // whose confirmation was refused, one that expired meanwhile - is passed over; a locked agent has no keys). Servers count the keys they
  // turn down and close the connection after a few (OpenSSH's sshd at the sixth failure): after kMaxKeyRefusals keys were turned down no
  // more are offered, so that the methods after it still get their turn. Then keyboard-interactive (any number of rounds and
  // prompts; one single hidden prompt is answered with the password if there is one - once -, everything else goes to the prompter) and the
  // password. A server that wants several of them in a row ("partial success") is given the next one. Its banners go to the prompter (and
  // are kept: banner()). A server that wants an expired password changed has the prompter asked for a new one.
  //   Ok
  //   LoginFailed     something that was offered was refused (or the password has expired and nobody can be asked for a new one)
  //   LoginRequired   nothing was refused, but the server wants what is not there (see SshLoginDetail), or the user gave up at a prompt
  //   Unsupported     the server takes no method that is implemented here
  //   Network         the connection broke, or the server does not keep to the protocol
  filesystem::Status login(const SshLogin& login);
  // Password login alone (as login() with only a user and a password).
  filesystem::Status login_password(StringView user, StringView password);
  // How many public key offers a server may turn down before no more keys are offered in this login (see login()).
  static constexpr uint32_t kMaxKeyRefusals = 5;
  SshLoginDetail login_detail() const { return login_detail_; }
  // The methods the server said can continue, at its last refusal ("publickey,password").
  StringView methods_offered() const { return methods_.view(); }
  // Every banner the server sent during the login, control characters taken out (empty if none).
  StringView banner() const { return banner_.view(); }
  // The signature algorithms the server said it takes for user keys (RFC 8308 "server-sig-algs"); empty if it did not say.
  StringView server_signature_algorithms() const { return server_sig_algs_.view(); }
  // Opens a session channel and starts the subsystem (such as "sftp") in it; then send() and receive() move its data.
  filesystem::Status open_subsystem(StringView name);

  // The channel's data: send() waits for the server's window; receive() waits for exactly `count` bytes.
  filesystem::Status send(ConstByteView data);
  filesystem::Status receive(uint8_t* out, uint32_t count);

  bool alive() const { return alive_; }
  // What was agreed, for tests and logs.
  const char* host_key_algorithm() const { return host_key_name_; }
  const char* cipher_name() const { return cipher_name_; }
  const char* mac_name() const { return mac_name_; }

 private:
  struct Direction {
    bool active = false;
    bool etm = false;
    uint32_t block = 8;
    uint32_t mac_length = 0;
    crypto::HashKind mac_hash = crypto::HashKind::Sha256;
    uint8_t mac_key[64] = {};
    crypto::Aes aes;
    uint8_t counter[16] = {};
    uint8_t stream[16] = {};
    uint32_t stream_used = 16;
    uint32_t sequence = 0;
    void crypt(ByteView data);
  };

  filesystem::Status write_all(ConstByteView data);
  filesystem::Status read_exact(uint8_t* out, uint32_t count);
  filesystem::Status send_packet(ConstByteView payload);
  filesystem::Status receive_packet(ByteBuffer* payload);
  // The next message that is for the caller: IGNORE, DEBUG and global requests are dealt with here.
  filesystem::Status next_message(ByteBuffer* message);
  // The next message that is not about the channel's data and window (those are taken in); with `return_after_handled` it also returns after
  // each one that was taken in (the caller looks at what has arrived).
  filesystem::Status next_channel_message(ByteBuffer* message, bool return_after_handled = false);
  filesystem::Status take_channel_message(ConstByteView message, bool* handled);
  void fail();
  bool derive(const uint8_t* shared_mpint, uint32_t shared_length, const uint8_t* exchange_hash, char letter, ByteView out);
  bool verify_host_key(StringView algorithm, ConstByteView host_key, ConstByteView signature, const uint8_t* exchange_hash);
  filesystem::Status adjust_window();
  // Authentication (see login()).
  enum class AuthStep : uint8_t { Success, Refused, Partial, Unavailable, Stop };
  filesystem::Status next_auth_message(const SshLogin& login, ByteBuffer* message);
  AuthStep auth_result(ConstByteView message, filesystem::Status* stop);
  AuthStep try_public_key(const SshLogin& login, filesystem::Status* stop);
  // The same with a key the agent holds (it signs). Unavailable: the agent would not sign, or the key has no algorithm the server takes.
  AuthStep try_agent_key(const SshLogin& login, const SshAgentIdentity& identity, filesystem::Status* stop);
  // The identity, then the agent's keys. *lacking is set when there was no key to give: no identity, and nothing the agent would sign with.
  AuthStep try_public_keys(const SshLogin& login, bool* lacking, filesystem::Status* stop);
  AuthStep try_keyboard_interactive(const SshLogin& login, bool* password_used, bool* lacking, filesystem::Status* stop);
  AuthStep try_password(const SshLogin& login, filesystem::Status* stop);
  bool method_listed(StringView method) const { return ssh_list_has(methods_.view(), method); }

  INetworkStack& stack_;
  SharedPointer<ITcpSocket> socket_;
  allocators::IAllocator& allocator_;
  crypto::IRandom& random_;
  bool alive_ = true;
  uint64_t last_progress_ms_ = 0;
  Direction out_, in_;
  uint8_t session_id_[32] = {};
  bool have_session_id_ = false;
  bool strict_ = false;
  char host_key_name_[32] = {}, cipher_name_[32] = {}, mac_name_[48] = {};

  // the channel
  uint32_t remote_channel_ = 0, remote_window_ = 0, remote_max_packet_ = 0;
  uint32_t local_window_ = 0;
  bool channel_open_ = false, channel_closed_ = false;
  ByteBuffer rx_;
  uint64_t rx_at_ = 0;

  // the login
  SshLoginDetail login_detail_ = SshLoginDetail::None;
  String methods_, banner_, server_sig_algs_;
  bool have_ext_info_ = false;
  uint32_t key_refusals_ = 0;   // public key offers the server turned down in this login
};

}  // namespace network
