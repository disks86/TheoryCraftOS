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

// An SSH server with an SFTP subsystem for host tests, as a fakenet::IPeer: it answers inside the client's send(), so it needs no thread.
// Transport: curve25519-sha256, an ssh-ed25519 host key, aes128-ctr with hmac-sha2-256-etm@openssh.com, the RFC 8308 extension list.
// Logins: "none", "publickey" (signatures are really checked: Ed25519, RSA with SHA-1/256/512, ECDSA on P-256/384/521, DSA, the security key
// kinds, and OpenSSH certificates of all of them: the authority's signature, its being trusted, the validity and the principals), "password" (with
// expiry and change), "keyboard-interactive" (scripted rounds), several methods in a row (partial success), banners. Files: a tree in
// memory shared by every connection of a Store (guarded by its mutex), with Unix modes and times. What the clients did is written to the
// Store's journal for the tests to look at.
#pragma once
#include <condition_variable>
#include <map>
#include <mutex>
#include <string>
#include <vector>
#include "Crypto/Aead.hpp"
#include "Crypto/Crypto.hpp"
#include "Crypto/Dsa.hpp"
#include "Crypto/Ecc.hpp"
#include "Crypto/Rsa.hpp"
#include "FakeNet.hpp"
#include "Network/Ssh/SshWire.hpp"

namespace fakessh {

using Bytes = std::vector<uint8_t>;

struct Writer {
  Bytes b;
  Writer& u8(uint8_t v) { b.push_back(v); return *this; }
  Writer& u32(uint32_t v) { for (int s = 24; s >= 0; s -= 8) b.push_back(static_cast<uint8_t>(v >> s)); return *this; }
  Writer& u64(uint64_t v) { u32(static_cast<uint32_t>(v >> 32)); return u32(static_cast<uint32_t>(v)); }
  Writer& raw(const Bytes& v) { b.insert(b.end(), v.begin(), v.end()); return *this; }
  Writer& str(const Bytes& v) { u32(static_cast<uint32_t>(v.size())); return raw(v); }
  Writer& str(const std::string& v) { u32(static_cast<uint32_t>(v.size())); b.insert(b.end(), v.begin(), v.end()); return *this; }
  Writer& str(const char* v) { return str(std::string(v)); }
  Writer& mpint(const uint8_t* p, size_t n) {
    while (n && *p == 0) { ++p; --n; }
    const bool pad = n && (*p & 0x80);
    u32(static_cast<uint32_t>(n + pad));
    if (pad) u8(0);
    b.insert(b.end(), p, p + n);
    return *this;
  }
};

struct Reader {
  const Bytes& b;
  size_t at = 0;
  bool ok = true;
  explicit Reader(const Bytes& bytes, size_t from = 0) : b(bytes), at(from) {}
  uint8_t u8() { if (!ok || at + 1 > b.size()) { ok = false; return 0; } return b[at++]; }
  uint32_t u32() { if (!ok || at + 4 > b.size()) { ok = false; return 0; } uint32_t v = 0; for (int i = 0; i < 4; ++i) v = (v << 8) | b[at++]; return v; }
  uint64_t u64() { const uint64_t h = u32(); return (h << 32) | u32(); }
  Bytes str() { const uint32_t n = u32(); if (!ok || n > b.size() - at) { ok = false; return {}; } Bytes v(b.begin() + at, b.begin() + at + n); at += n; return v; }
  std::string text() { const Bytes v = str(); return std::string(v.begin(), v.end()); }
  Bytes mpint() { Bytes v = str(); size_t skip = 0; while (skip < v.size() && v[skip] == 0) ++skip; return Bytes(v.begin() + skip, v.end()); }
};

inline ConstByteView view(const Bytes& v) { return ConstByteView(v.data(), v.size()); }
inline Bytes sha256(const Bytes& v) { Bytes d(32); crypto::hash(crypto::HashKind::Sha256, view(v), d.data()); return d; }

// Checks a user key's signature as a server does. `blob` is the public key, `algorithm` the signature algorithm of the request.
inline bool verify_user_signature(const std::string& algorithm, const Bytes& blob, const Bytes& signature, const Bytes& data) {
  using namespace crypto;
  Reader key(blob), sig(signature);
  const std::string key_type = key.text(), sig_type = sig.text();
  if (!key.ok || !sig.ok || sig_type != algorithm) return false;
  if (key_type == "ssh-ed25519") {
    const Bytes pk = key.str(), s = sig.str();
    return algorithm == "ssh-ed25519" && pk.size() == 32 && s.size() == 64 && sig.at == signature.size() && ed25519_verify(pk.data(), view(data), s.data());
  }
  if (key_type == "ssh-rsa") {
    const Bytes e = key.mpint(), n = key.mpint(), s = sig.str();
    const HashKind kind = algorithm == "rsa-sha2-512" ? HashKind::Sha512 : algorithm == "rsa-sha2-256" ? HashKind::Sha256 : HashKind::Sha1;
    if (algorithm != "rsa-sha2-512" && algorithm != "rsa-sha2-256" && algorithm != "ssh-rsa") return false;
    uint8_t digest[kMaxHashSize];
    hash(kind, view(data), digest);
    const RsaDigest info = kind == HashKind::Sha512 ? RsaDigest::Sha512 : kind == HashKind::Sha256 ? RsaDigest::Sha256 : RsaDigest::Sha1;
    return sig.at == signature.size() && rsa_verify_ex(RsaPadding::Pkcs1V15, info, kind, 0, view(n), view(e), ConstByteView(digest, hash_size(kind)), view(s));
  }
  struct { const char* name; EcCurve curve; HashKind hash; } const kCurves[] = {{"ecdsa-sha2-nistp256", EcCurve::P256, HashKind::Sha256},
                                                                                 {"ecdsa-sha2-nistp384", EcCurve::P384, HashKind::Sha384},
                                                                                 {"ecdsa-sha2-nistp521", EcCurve::P521, HashKind::Sha512}};
  for (const auto& c : kCurves) {
    if (key_type != c.name) continue;
    key.text();
    const Bytes point = key.str(), inner = sig.str();
    Reader rs(inner);
    const Bytes r = rs.mpint(), s = rs.mpint();
    const uint32_t size = ec_field_size(c.curve);
    if (algorithm != c.name || !key.ok || !sig.ok || !rs.ok || r.size() > size || s.size() > size || rs.at != inner.size()) return false;
    Bytes rp(size - r.size(), 0), sp(size - s.size(), 0);
    rp.insert(rp.end(), r.begin(), r.end());
    sp.insert(sp.end(), s.begin(), s.end());
    uint8_t digest[kMaxHashSize];
    hash(c.hash, view(data), digest);
    return ecdsa_verify(c.curve, view(point), digest, hash_size(c.hash), view(rp), view(sp));
  }
  if (key_type == "ssh-dss") {   // RFC 4253 6.6: SHA-1, r and s as 160 bit numbers one after the other
    const Bytes p = key.mpint(), q = key.mpint(), g = key.mpint(), y = key.mpint(), s = sig.str();
    if (algorithm != "ssh-dss" || !key.ok || !sig.ok || sig.at != signature.size() || s.size() != 40 || q.size() != 20 || g.size() > p.size() || p.size() < 64) return false;
    Bytes g_padded(p.size() - g.size(), 0);
    g_padded.insert(g_padded.end(), g.begin(), g.end());
    uint8_t digest[kMaxHashSize];
    hash(HashKind::Sha1, view(data), digest);
    return dsa_verify(DsaDomain{view(p), view(q), view(g_padded)}, view(y), ConstByteView(digest, 20), view(s));
  }
  if (key_type == "sk-ssh-ed25519@openssh.com" || key_type == "sk-ecdsa-sha2-nistp256@openssh.com") {
    // PROTOCOL.u2f: the authenticator signed SHA-256(application) || flags || counter || SHA-256(data); a touch is wanted (flags & 1).
    const bool ed = key_type[3] == 's';
    if (!ed) key.text();
    const Bytes pk = key.str();
    const std::string application = key.text();
    const Bytes inner = sig.str();
    const uint8_t flags = sig.u8();
    const uint32_t counter = sig.u32();
    if (algorithm != key_type || !key.ok || !sig.ok || sig.at != signature.size() || !(flags & 1)) return false;
    Bytes message = sha256(Bytes(application.begin(), application.end()));
    message.push_back(flags);
    for (int shift = 24; shift >= 0; shift -= 8) message.push_back(static_cast<uint8_t>(counter >> shift));
    const Bytes data_hash = sha256(data);
    message.insert(message.end(), data_hash.begin(), data_hash.end());
    if (ed) return pk.size() == 32 && inner.size() == 64 && ed25519_verify(pk.data(), view(message), inner.data());
    Reader rs(inner);
    const Bytes r = rs.mpint(), s = rs.mpint();
    if (!rs.ok || rs.at != inner.size() || r.size() > 32 || s.size() > 32) return false;
    Bytes rp(32 - r.size(), 0), sp(32 - s.size(), 0);
    rp.insert(rp.end(), r.begin(), r.end());
    sp.insert(sp.end(), s.begin(), s.end());
    const Bytes digest = sha256(message);
    return ecdsa_verify(EcCurve::P256, view(pk), digest.data(), 32, view(rp), view(sp));
  }
  return false;
}

// An OpenSSH certificate as a server checks it (PROTOCOL.certkeys), written apart from the client's own reader: the blob taken to pieces,
// the authority's signature over everything before it verified, and the certified key rebuilt as a plain public key blob.
struct Certificate {
  std::string type;                 // "ssh-ed25519-cert-v01@openssh.com"
  Bytes key;                        // the certified key as a plain public key blob
  uint64_t serial = 0, valid_after = 0, valid_before = 0;
  uint32_t kind = 0;                // 1 user, 2 host
  std::string key_id;
  std::vector<std::string> principals;
  Bytes authority;
  bool signature_good = false;
};
inline bool parse_certificate(const Bytes& blob, Certificate* out) {
  static const std::string kSuffix = "-cert-v01@openssh.com";
  Reader r(blob);
  out->type = r.text();
  if (!r.ok || out->type.size() <= kSuffix.size() || out->type.compare(out->type.size() - kSuffix.size(), kSuffix.size(), kSuffix) != 0) return false;
  std::string plain = out->type.substr(0, out->type.size() - kSuffix.size());
  if (plain.compare(0, 3, "sk-") == 0) plain += "@openssh.com";
  r.str();   // nonce
  Writer key;
  key.str(plain);
  // The key's own fields are copied as they are: so many strings (numbers are strings too).
  const int fields = plain == "ssh-ed25519" ? 1 : plain == "ssh-rsa" ? 2 : plain == "ssh-dss" ? 4 : plain == "sk-ssh-ed25519@openssh.com" ? 2 :
                     plain == "sk-ecdsa-sha2-nistp256@openssh.com" ? 3 : plain.compare(0, 11, "ecdsa-sha2-") == 0 ? 2 : -1;
  if (fields < 0) return false;
  for (int i = 0; i < fields; ++i) key.str(r.str());
  out->key = key.b;
  out->serial = r.u64();
  out->kind = r.u32();
  out->key_id = r.text();
  const Bytes principals = r.str();
  out->valid_after = r.u64();
  out->valid_before = r.u64();
  r.str();   // critical options
  r.str();   // extensions
  r.str();   // reserved
  out->authority = r.str();
  if (!r.ok) return false;
  const Bytes signed_part(blob.begin(), blob.begin() + r.at);
  const Bytes signature = r.str();
  if (!r.ok || r.at != blob.size()) return false;
  Reader names(principals);
  while (names.ok && names.at < principals.size()) out->principals.push_back(names.text());
  if (!names.ok) return false;
  Reader sig(signature);
  const std::string format = sig.text();
  out->signature_good = sig.ok && verify_user_signature(format, out->authority, signature, signed_part);
  return true;
}

struct InteractiveRound {
  std::string name, instruction;
  std::vector<std::pair<std::string, bool>> prompts;   // text, echo
  std::vector<std::string> answers;                    // what the server wants to hear
};

struct Node {
  bool directory = false;
  Bytes data;
  uint32_t mode = 0644;
  uint32_t mtime = 1700000000, atime = 1700000000;
  bool with_owner = false;   // its attributes also carry a uid and gid (which the client must skip)
  std::string link;          // a symbolic link's target
};

// What every connection of one server shares: its users, its files, and the journal.
struct Store {
  std::mutex m;
  // --- the login
  std::string user = "alice";
  std::string password = "secret";                // empty: no password method
  std::vector<Bytes> keys;                        // the public keys that may log in
  std::vector<Bytes> cert_authorities;            // the authorities whose user certificates may log in (public key blobs)
  uint64_t now = 1750000000;                      // the server's clock, for the certificates' validity (seconds since 1970)
  std::vector<InteractiveRound> interactive;      // empty: no keyboard-interactive method
  std::vector<std::string> sequence;              // methods wanted one after the other (partial success); empty: any one will do
  std::string methods_override;                   // what a refusal lists, if not what follows from the above
  std::string banner;
  bool none_ok = false;
  bool ext_info = true;
  std::string sig_algs = "ssh-ed25519,ecdsa-sha2-nistp256,ecdsa-sha2-nistp384,ecdsa-sha2-nistp521,rsa-sha2-512,rsa-sha2-256";
  bool password_expired = false;
  size_t min_new_password = 8;
  bool change_unsupported = false;                // a change request is refused (the server cannot change passwords)
  bool pk_ok_wrong_key = false;                   // fault: PK_OK names another key than was asked about
  bool endless_interactive = false;               // fault: keeps sending INFO_REQUESTs without prompts
  bool flip_session_id = false;                   // fault: signatures are checked against another session identifier (so they are bad)
  // fault: a message that is cut short or absurd - "failure-truncated", "info-truncated", "info-huge", "pkok-truncated",
  // "banner-truncated", "changereq-truncated", "success-to-query"
  std::string fault;
  // fault: one bit of the server's n-th encrypted message is flipped before it is encrypted (so it arrives with a good MAC)
  int flip_packet = -1;
  size_t flip_byte = 0;
  uint8_t flip_bit = 0;
  int drop_countdown = -1;                        // the connection that reads the SFTP request counted down to 0 closes instead of answering
  // --- the files
  std::map<std::string, Node> nodes;
  std::string home = "/home/alice";
  bool no_permissions = false;                    // attributes carry no permissions (some servers' do not)
  // --- what happened
  std::vector<std::string> journal;
  int connections = 0, logins = 0;
  std::map<int, int> opens_by_connection;         // files opened on each connection
  // --- a gate: a READ of this path waits until open_gate()
  std::string gate_path;
  bool gate_open = false, gate_reached = false;
  std::condition_variable gate;

  Store() {
    Node root;
    root.directory = true;
    root.mode = 0755;
    nodes["/"] = root;
    nodes["/home"] = root;
    nodes["/home/alice"] = root;
  }
  void note(const std::string& what) { journal.push_back(what); }   // (m held)
  std::vector<std::string> events() { std::lock_guard<std::mutex> hold(m); return journal; }
  bool happened(const std::string& what) { std::lock_guard<std::mutex> hold(m); for (auto& e : journal) if (e == what) return true; return false; }
  int count(const std::string& prefix) { std::lock_guard<std::mutex> hold(m); int n = 0; for (auto& e : journal) if (e.compare(0, prefix.size(), prefix) == 0) ++n; return n; }
  void put_file(const std::string& path, const Bytes& data, uint32_t mode = 0644) {
    std::lock_guard<std::mutex> hold(m);
    Node n;
    n.data = data;
    n.mode = mode;
    nodes[path] = n;
  }
  void put_dir(const std::string& path, uint32_t mode = 0755) {
    std::lock_guard<std::mutex> hold(m);
    Node n;
    n.directory = true;
    n.mode = mode;
    nodes[path] = n;
  }
  void open_gate() { { std::lock_guard<std::mutex> hold(m); gate_open = true; } gate.notify_all(); }
  bool wait_gate_reached(int ms) {
    std::unique_lock<std::mutex> hold(m);
    return gate.wait_for(hold, std::chrono::milliseconds(ms), [&] { return gate_reached; });
  }
};

class Server final : public fakenet::IPeer {
 public:
  explicit Server(std::shared_ptr<Store> store) : store_(std::move(store)) {
    for (int i = 0; i < 32; ++i) host_seed_[i] = static_cast<uint8_t>(0x40 + i);
    crypto::ed25519_public_key(host_seed_, host_public_);
    std::lock_guard<std::mutex> hold(store_->m);
    id_ = ++store_->connections;
  }
  // SHA-256 of the host key blob (what HostTrust is shown).
  static Bytes host_fingerprint() {
    uint8_t seed[32], pk[32];
    for (int i = 0; i < 32; ++i) seed[i] = static_cast<uint8_t>(0x40 + i);
    crypto::ed25519_public_key(seed, pk);
    return sha256(Writer().str("ssh-ed25519").str(Bytes(pk, pk + 32)).b);
  }

  void on_connect(Bytes& out) override {
    const std::string line = std::string(kVersion) + "\r\n";
    out.insert(out.end(), line.begin(), line.end());
  }

  bool on_data(const Bytes& data, Bytes& out) override {
    in_.insert(in_.end(), data.begin(), data.end());
    out_ = &out;
    bool keep = true;
    while (keep) {
      if (!have_version_) {
        size_t nl = 0;
        while (nl < in_.size() && in_[nl] != '\n') ++nl;
        if (nl == in_.size()) break;
        client_version_.assign(in_.begin(), in_.begin() + nl);
        if (!client_version_.empty() && client_version_.back() == '\r') client_version_.pop_back();
        in_.erase(in_.begin(), in_.begin() + nl + 1);
        have_version_ = true;
        send_kexinit();
        continue;
      }
      Bytes payload;
      const int got = take_packet(&payload);
      if (got < 0) { keep = false; break; }
      if (got == 0) break;
      keep = handle(payload);
    }
    out_ = nullptr;
    return keep && !closed_;
  }

 private:
  static constexpr const char* kVersion = "SSH-2.0-FakeSsh_1.0";

  // ------------------------------------------------------------------------------------------------------------------ packets
  struct Direction {
    bool active = false;
    crypto::Aes aes;
    uint8_t counter[16] = {}, stream[16] = {}, mac_key[32] = {};
    uint32_t used = 16, sequence = 0;
    void crypt(uint8_t* p, size_t n) {
      for (size_t i = 0; i < n; ++i) {
        if (used == 16) {
          aes.encrypt_block(counter, stream);
          for (int k = 15; k >= 0; --k) if (++counter[k] != 0) break;
          used = 0;
        }
        p[i] ^= stream[used++];
      }
    }
  };

  // 1: a packet was taken into *payload; 0: not all there yet; -1: bad (wrong MAC, nonsense length).
  int take_packet(Bytes* payload) {
    if (in_.size() < 4) return 0;
    const uint32_t length = (uint32_t{in_[0]} << 24) | (uint32_t{in_[1]} << 16) | (uint32_t{in_[2]} << 8) | in_[3];
    if (length < 2 || length > 300000) return -1;
    const size_t total = 4 + length + (rx_.active ? 32 : 0);
    if (in_.size() < total) return 0;
    Bytes body(in_.begin() + 4, in_.begin() + 4 + length);
    if (rx_.active) {   // encrypt-then-MAC: the MAC is over the sequence number, the clear length and the ciphertext
      Bytes mac_data = Writer().u32(rx_.sequence).u32(length).raw(body).b;
      uint8_t mac[32];
      crypto::hmac(crypto::HashKind::Sha256, ConstByteView(rx_.mac_key, 32), view(mac_data), mac);
      if (!crypto::equal_constant_time(mac, in_.data() + 4 + length, 32)) return -1;
      rx_.crypt(body.data(), body.size());
    }
    ++rx_.sequence;
    in_.erase(in_.begin(), in_.begin() + total);
    const uint8_t padding = body[0];
    if (size_t{padding} + 1 > body.size()) return -1;
    payload->assign(body.begin() + 1, body.end() - padding);
    return payload->empty() ? -1 : 1;
  }

  void send_packet(const Bytes& clear) {
    Bytes payload = clear;
    if (tx_.active && store_->flip_packet >= 0 && encrypted_sent_++ == store_->flip_packet) payload[store_->flip_byte % payload.size()] ^= static_cast<uint8_t>(1u << store_->flip_bit);
    const size_t block = tx_.active ? 16 : 8;
    const size_t base = tx_.active ? 1 + payload.size() : 5 + payload.size();
    size_t padding = block - base % block;
    if (padding < 4) padding += block;
    Bytes body;
    body.push_back(static_cast<uint8_t>(padding));
    body.insert(body.end(), payload.begin(), payload.end());
    body.insert(body.end(), padding, 0x5A);
    const uint32_t length = static_cast<uint32_t>(body.size());
    Bytes packet = Writer().u32(length).b;
    if (tx_.active) {
      tx_.crypt(body.data(), body.size());
      packet.insert(packet.end(), body.begin(), body.end());
      Bytes mac_data = Writer().u32(tx_.sequence).u32(length).raw(body).b;
      uint8_t mac[32];
      crypto::hmac(crypto::HashKind::Sha256, ConstByteView(tx_.mac_key, 32), view(mac_data), mac);
      packet.insert(packet.end(), mac, mac + 32);
    } else {
      packet.insert(packet.end(), body.begin(), body.end());
    }
    ++tx_.sequence;
    out_->insert(out_->end(), packet.begin(), packet.end());
  }

  // ------------------------------------------------------------------------------------------------------------------ key exchange
  void send_kexinit() {
    Writer w;
    w.u8(20);
    for (int i = 0; i < 16; ++i) w.u8(static_cast<uint8_t>(i));
    w.str("curve25519-sha256").str("ssh-ed25519").str("aes128-ctr").str("aes128-ctr").str("hmac-sha2-256-etm@openssh.com").str("hmac-sha2-256-etm@openssh.com");
    w.str("none").str("none").str("").str("").u8(0).u32(0);
    server_kexinit_ = w.b;
    send_packet(w.b);
  }

  Bytes derive(const Bytes& k_mpint, const Bytes& h, char letter, size_t size) {
    Bytes in = k_mpint;
    in.insert(in.end(), h.begin(), h.end());
    in.push_back(static_cast<uint8_t>(letter));
    in.insert(in.end(), session_id_.begin(), session_id_.end());
    Bytes d = sha256(in);
    d.resize(size);
    return d;
  }

  bool handle(const Bytes& p) {
    switch (p[0]) {
      case 1: closed_ = true; return false;   // DISCONNECT
      case 2: case 3: case 4: return true;    // IGNORE, UNIMPLEMENTED, DEBUG
      case 20: {   // KEXINIT
        client_kexinit_ = p;
        Reader r(p, 17);
        client_kex_list_ = r.text();
        return r.ok;
      }
      case 30: {   // ECDH_INIT
        Reader r(p, 1);
        const Bytes theirs = r.str();
        if (!r.ok || theirs.size() != 32) return false;
        uint8_t secret[32], mine[32], shared[32];
        for (int i = 0; i < 32; ++i) secret[i] = static_cast<uint8_t>(0x11 * (id_ & 0xF) + 3 * i + 1);
        crypto::x25519_public_key(secret, mine);
        if (!crypto::x25519_shared_secret(secret, theirs.data(), shared)) return false;
        const Bytes host_blob = Writer().str("ssh-ed25519").str(Bytes(host_public_, host_public_ + 32)).b;
        const Bytes k_mpint = Writer().mpint(shared, 32).b;
        Writer hashed;
        hashed.str(client_version_).str(kVersion).str(client_kexinit_).str(server_kexinit_).str(host_blob).str(theirs).str(Bytes(mine, mine + 32)).raw(k_mpint);
        const Bytes h = sha256(hashed.b);
        session_id_ = h;
        uint8_t signature[64];
        crypto::ed25519_sign(host_seed_, host_public_, view(h), signature);
        const Bytes sig_blob = Writer().str("ssh-ed25519").str(Bytes(signature, signature + 64)).b;
        send_packet(Writer().u8(31).str(host_blob).str(Bytes(mine, mine + 32)).str(sig_blob).b);
        send_packet(Bytes{21});
        // Keys: A/B the counters, C/D the cipher keys, E/F the MAC keys (client to server first).
        const Bytes iv_in = derive(k_mpint, h, 'A', 16), iv_out = derive(k_mpint, h, 'B', 16), key_in = derive(k_mpint, h, 'C', 16),
                    key_out = derive(k_mpint, h, 'D', 16), mac_in = derive(k_mpint, h, 'E', 32), mac_out = derive(k_mpint, h, 'F', 32);
        tx_.aes.set_key(view(key_out));
        memcpy(tx_.counter, iv_out.data(), 16);
        memcpy(tx_.mac_key, mac_out.data(), 32);
        tx_.active = true;
        pending_rx_key_ = key_in;
        pending_rx_iv_ = iv_in;
        pending_rx_mac_ = mac_in;
        // RFC 8308: the extension list is the server's first message after its NEWKEYS, if the client asked for it.
        bool ext = false;
        std::string algs;
        {
          std::lock_guard<std::mutex> hold(store_->m);
          ext = store_->ext_info && network::ssh_list_has(StringView(client_kex_list_.data(), client_kex_list_.size()), "ext-info-c");
          algs = store_->sig_algs;
          if (ext) store_->note("ext-info sent");
        }
        if (ext) send_packet(Writer().u8(7).u32(2).str("server-sig-algs").str(algs).str("ping@openssh.com").str("0").b);
        return true;
      }
      case 21:   // NEWKEYS
        if (pending_rx_key_.empty()) return false;
        rx_.aes.set_key(view(pending_rx_key_));
        memcpy(rx_.counter, pending_rx_iv_.data(), 16);
        memcpy(rx_.mac_key, pending_rx_mac_.data(), 32);
        rx_.active = true;
        return true;
      case 5: {   // SERVICE_REQUEST
        if (!rx_.active) return false;
        Reader r(p, 1);
        if (r.text() != "ssh-userauth") return false;
        send_packet(Writer().u8(6).str("ssh-userauth").b);
        return true;
      }
      case 50: return rx_.active && userauth(p);
      case 61: return rx_.active && interactive_response(p);
      case 90: case 93: case 94: case 96: case 97: case 98: return authenticated_ && channel(p);
      default: return false;
    }
  }

  // ------------------------------------------------------------------------------------------------------------------ logins
  std::string methods_now() {   // (m held)
    if (!store_->methods_override.empty()) return store_->methods_override;
    if (stage_ < store_->sequence.size()) return store_->sequence[stage_];
    std::string list;
    auto add = [&](const char* name) { if (!list.empty()) list += ","; list += name; };
    if (!store_->keys.empty() || !store_->cert_authorities.empty()) add("publickey");
    if (!store_->interactive.empty()) add("keyboard-interactive");
    if (!store_->password.empty()) add("password");
    return list;
  }
  void refuse() {   // (m held)
    if (store_->fault == "failure-truncated") { send_packet(Writer().u8(51).u32(100).u8('p').b); return; }
    send_packet(Writer().u8(51).str(methods_now()).u8(0).b);
  }
  // A method was passed: the login is done, or the next method of the sequence is wanted. (m held)
  void passed(const std::string& method) {
    if (!store_->sequence.empty()) {
      if (stage_ >= store_->sequence.size() || store_->sequence[stage_] != method) { refuse(); return; }
      if (++stage_ < store_->sequence.size()) {
        store_->note("partial " + method);
        send_packet(Writer().u8(51).str(methods_now()).u8(1).b);
        return;
      }
    }
    authenticated_ = true;
    ++store_->logins;
    store_->note("login " + method);
    send_packet(Bytes{52});
  }

  bool userauth(const Bytes& p) {
    Reader r(p, 1);
    const std::string user = r.text(), service = r.text(), method = r.text();
    if (!r.ok || service != "ssh-connection") return false;
    std::lock_guard<std::mutex> hold(store_->m);
    interactive_round_ = SIZE_MAX;   // (a new request ends a keyboard-interactive exchange)
    if (!store_->banner.empty() && !banner_sent_) {
      banner_sent_ = true;
      if (store_->fault == "banner-truncated") send_packet(Writer().u8(53).u32(5000).u8('W').b);
      else send_packet(Writer().u8(53).str(store_->banner).str("").b);
    }
    const bool known_user = user == store_->user;
    if (method == "none") {
      store_->note("none");
      if (store_->none_ok && known_user) passed("none");
      else refuse();
      return true;
    }
    if (method == "publickey") {
      const bool has_signature = r.u8() != 0;
      const std::string algorithm = r.text();
      const Bytes blob = r.str();
      if (!r.ok) return false;
      const size_t signed_end = r.at;
      bool listed = false;
      for (const Bytes& k : store_->keys) listed = listed || k == blob;
      bool algorithm_ok = network::ssh_list_has(StringView(store_->sig_algs.data(), store_->sig_algs.size()), StringView(algorithm.data(), algorithm.size()));
      // A certificate (TrustedUserCAKeys): the key is not listed; the authority that signed for it is. Everything a server looks at is
      // checked: the authority's signature, that it is a user certificate, valid now, and good for this user. The signature of the
      // request is then the plain kind, made with the certified key.
      static const std::string kCertSuffix = "-cert-v01@openssh.com";
      const bool certificate = algorithm.size() > kCertSuffix.size() && algorithm.compare(algorithm.size() - kCertSuffix.size(), kCertSuffix.size(), kCertSuffix) == 0;
      std::string signature_format = algorithm;
      Bytes signing_key = blob;
      if (certificate) {
        signature_format = algorithm.substr(0, algorithm.size() - kCertSuffix.size());
        if (signature_format.compare(0, 3, "sk-") == 0) signature_format += "@openssh.com";
        Certificate cert;
        bool good = parse_certificate(blob, &cert) && cert.signature_good && cert.kind == 1;
        bool trusted = false;
        for (const Bytes& authority : store_->cert_authorities) trusted = trusted || authority == cert.authority;
        bool principal = cert.principals.empty();
        for (const std::string& name : cert.principals) principal = principal || name == user;
        // (The algorithm names the certificate's type, but for RSA, whose three signature algorithms share one type.)
        const std::string expected_type = signature_format.compare(0, 9, "rsa-sha2-") == 0 ? "ssh-rsa" + kCertSuffix : algorithm;
        good = good && trusted && principal && cert.type == expected_type && store_->now >= cert.valid_after && store_->now < cert.valid_before;
        if (cert.signature_good && !good) store_->note("certificate refused");
        listed = good;
        signing_key = cert.key;
        algorithm_ok = network::ssh_list_has(StringView(store_->sig_algs.data(), store_->sig_algs.size()), StringView(signature_format.data(), signature_format.size()));
      }
      if (!has_signature) {
        store_->note("publickey-query " + algorithm);
        if (!known_user || !listed || !algorithm_ok) { refuse(); return true; }
        Bytes named = blob;
        if (store_->pk_ok_wrong_key) named[named.size() - 1] ^= 1;
        if (store_->fault == "pkok-truncated") send_packet(Writer().u8(60).str(algorithm).u32(static_cast<uint32_t>(named.size())).u8(0).b);
        else if (store_->fault == "success-to-query") send_packet(Bytes{52});
        else send_packet(Writer().u8(60).str(algorithm).str(named).b);
        return true;
      }
      const Bytes signature = r.str();
      if (!r.ok) return false;
      Bytes session = session_id_;
      if (store_->flip_session_id) session[0] ^= 1;
      Bytes data = Writer().str(session).b;
      data.insert(data.end(), p.begin(), p.begin() + signed_end);
      const bool good = known_user && listed && algorithm_ok && verify_user_signature(signature_format, signing_key, signature, data);
      store_->note(std::string("publickey-signed ") + algorithm + (good ? " ok" : " bad"));
      if (good) passed("publickey");
      else refuse();
      return true;
    }
    if (method == "password") {
      const bool change = r.u8() != 0;
      const std::string given = r.text();
      const std::string fresh = change ? r.text() : std::string();
      if (!r.ok) return false;
      const bool right = known_user && !store_->password.empty() && given == store_->password;
      if (!change) {
        store_->note(right ? (store_->password_expired ? "password expired" : "password ok") : "password bad");
        if (!right) { refuse(); return true; }
        if (store_->password_expired) {
          if (store_->fault == "changereq-truncated") send_packet(Writer().u8(60).u32(77).b);
          else send_packet(Writer().u8(60).str("Your password has expired.").str("").b);
          return true;
        }
        passed("password");
        return true;
      }
      if (!right || store_->change_unsupported) {
        store_->note("password-change refused");
        refuse();
        return true;
      }
      if (fresh.size() < store_->min_new_password) {
        store_->note("password-change too short");
        send_packet(Writer().u8(60).str("The new password is too short.").str("").b);
        return true;
      }
      store_->password = fresh;
      store_->password_expired = false;
      store_->note("password-change ok");
      passed("password");
      return true;
    }
    if (method == "keyboard-interactive") {
      r.text();
      r.text();
      if (!r.ok) return false;
      store_->note("keyboard-interactive");
      if (store_->interactive.empty() || !known_user) { refuse(); return true; }
      interactive_round_ = 0;
      interactive_good_ = true;
      send_round();
      return true;
    }
    store_->note("unknown method " + method);
    refuse();
    return true;
  }

  void send_round() {   // (m held)
    const InteractiveRound& round = store_->interactive[interactive_round_];
    Writer w;
    if (store_->fault == "info-huge") { send_packet(w.u8(60).str("").str("").str("").u32(0x7FFFFFFF).b); return; }
    w.u8(60).str(round.name).str(round.instruction).str("").u32(static_cast<uint32_t>(round.prompts.size()) + (store_->fault == "info-truncated" ? 2 : 0));
    for (const auto& prompt : round.prompts) w.str(prompt.first).u8(prompt.second ? 1 : 0);
    send_packet(w.b);
  }

  bool interactive_response(const Bytes& p) {
    std::lock_guard<std::mutex> hold(store_->m);
    if (interactive_round_ == SIZE_MAX) return false;   // nothing was asked
    Reader r(p, 1);
    const uint32_t count = r.u32();
    const InteractiveRound& round = store_->interactive[interactive_round_];
    if (!r.ok || count != round.prompts.size()) return false;
    for (uint32_t i = 0; i < count; ++i) {
      const std::string answer = r.text();
      if (!r.ok) return false;
      store_->note("answer " + answer);
      if (i >= round.answers.size() || answer != round.answers[i]) interactive_good_ = false;
    }
    if (store_->endless_interactive) {
      send_packet(Writer().u8(60).str("").str("").str("").u32(0).b);
      return true;
    }
    if (++interactive_round_ < store_->interactive.size()) {
      send_round();
      return true;
    }
    interactive_round_ = SIZE_MAX;
    if (interactive_good_) passed("keyboard-interactive");
    else refuse();
    return true;
  }

  // ------------------------------------------------------------------------------------------------------------------ the channel
  bool channel(const Bytes& p) {
    Reader r(p, 1);
    switch (p[0]) {
      case 90: {   // OPEN
        const std::string type = r.text();
        client_channel_ = r.u32();
        client_window_ = r.u32();
        client_max_packet_ = r.u32();
        if (!r.ok || type != "session" || client_max_packet_ == 0) return false;
        send_packet(Writer().u8(91).u32(client_channel_).u32(7).u32(kWindow).u32(32768).b);
        my_window_ = kWindow;
        return true;
      }
      case 93: {   // WINDOW_ADJUST
        r.u32();
        client_window_ += r.u32();
        flush_channel();
        return r.ok;
      }
      case 98: {   // REQUEST
        r.u32();
        const std::string what = r.text();
        const bool reply = r.u8() != 0;
        const std::string name = what == "subsystem" ? r.text() : std::string();
        if (!r.ok) return false;
        const bool ok = what == "subsystem" && name == "sftp";
        if (reply) send_packet(Writer().u8(ok ? 99 : 100).u32(client_channel_).b);
        return true;
      }
      case 94: {   // DATA
        r.u32();
        const Bytes data = r.str();
        if (!r.ok) return false;
        my_window_ -= static_cast<uint32_t>(data.size());
        if (my_window_ < kWindow / 2) {
          send_packet(Writer().u8(93).u32(client_channel_).u32(kWindow - my_window_).b);
          my_window_ = kWindow;
        }
        sftp_in_.insert(sftp_in_.end(), data.begin(), data.end());
        sftp_pump();
        flush_channel();
        return true;
      }
      default: return true;   // EOF, CLOSE
    }
  }

  // Sends as much of the queued channel data as the client's window allows.
  void flush_channel() {
    while (!channel_out_.empty() && client_window_ > 0) {
      size_t n = channel_out_.size();
      if (n > client_window_) n = client_window_;
      if (n > client_max_packet_) n = client_max_packet_;
      if (n > 30000) n = 30000;
      send_packet(Writer().u8(94).u32(client_channel_).str(Bytes(channel_out_.begin(), channel_out_.begin() + n)).b);
      channel_out_.erase(channel_out_.begin(), channel_out_.begin() + n);
      client_window_ -= static_cast<uint32_t>(n);
    }
  }

  // ------------------------------------------------------------------------------------------------------------------ SFTP
  struct Handle {
    std::string path;
    bool directory = false, listed = false;
  };

  static std::string normalize(const std::string& path, const std::string& home) {
    std::string full = !path.empty() && path[0] == '/' ? path : home + "/" + path;
    std::vector<std::string> parts;
    size_t i = 0;
    while (i < full.size()) {
      size_t j = full.find('/', i);
      if (j == std::string::npos) j = full.size();
      const std::string part = full.substr(i, j - i);
      if (part == "..") { if (!parts.empty()) parts.pop_back(); }
      else if (!part.empty() && part != ".") parts.push_back(part);
      i = j + 1;
    }
    std::string out;
    for (const std::string& part : parts) out += "/" + part;
    return out.empty() ? "/" : out;
  }
  static std::string parent(const std::string& path) {
    const size_t slash = path.rfind('/');
    return slash == 0 ? "/" : path.substr(0, slash);
  }
  void attrs(Writer& w, const Node& n) {   // (m held)
    uint32_t flags = 1 | 8;
    if (!store_->no_permissions) flags |= 4;
    if (n.with_owner) flags |= 2;
    w.u32(flags).u64(n.directory ? 4096 : n.data.size());
    if (n.with_owner) w.u32(1000).u32(1000);
    if (!store_->no_permissions) w.u32((n.directory ? 0040000u : !n.link.empty() ? 0120000u : 0100000u) | n.mode);
    w.u32(n.atime).u32(n.mtime);
  }
  // Follows links (a few times).
  Node* find(std::string path, bool follow) {   // (m held)
    for (int depth = 0; depth < 8; ++depth) {
      auto it = store_->nodes.find(path);
      if (it == store_->nodes.end()) return nullptr;
      if (!follow || it->second.link.empty()) return &it->second;
      path = normalize(it->second.link, parent(path));
    }
    return nullptr;
  }
  void reply(const Writer& w) {
    Writer framed;
    framed.u32(static_cast<uint32_t>(w.b.size())).raw(w.b);
    channel_out_.insert(channel_out_.end(), framed.b.begin(), framed.b.end());
  }
  void status(uint32_t id, uint32_t code) { reply(Writer().u8(101).u32(id).u32(code).str(code == 0 ? "ok" : "failed").str("")); }
  // Reads an ATTRS structure and applies it to *n.
  static bool apply_attrs(Reader& r, Node* n) {
    const uint32_t flags = r.u32();
    if (flags & 1) { const uint64_t size = r.u64(); if (r.ok && n && size < (64u << 20)) n->data.resize(size); }
    if (flags & 2) { r.u32(); r.u32(); }
    if (flags & 4) { const uint32_t mode = r.u32(); if (r.ok && n) n->mode = mode & 07777; }
    if (flags & 8) { const uint32_t atime = r.u32(), mtime = r.u32(); if (r.ok && n) { n->atime = atime; n->mtime = mtime; } }
    return r.ok;
  }

  void sftp_pump() {
    for (;;) {
      if (sftp_in_.size() < 4) return;
      const uint32_t length = (uint32_t{sftp_in_[0]} << 24) | (uint32_t{sftp_in_[1]} << 16) | (uint32_t{sftp_in_[2]} << 8) | sftp_in_[3];
      if (length < 1 || length > (1u << 20) || sftp_in_.size() < 4 + size_t{length}) return;
      const Bytes packet(sftp_in_.begin() + 4, sftp_in_.begin() + 4 + length);
      sftp_in_.erase(sftp_in_.begin(), sftp_in_.begin() + 4 + length);
      sftp(packet);
    }
  }

  void sftp(const Bytes& p) {
    Reader r(p, 1);
    const uint8_t type = p[0];
    if (type == 1) {   // INIT
      reply(Writer().u8(2).u32(3));
      return;
    }
    const uint32_t id = r.u32();
    std::unique_lock<std::mutex> hold(store_->m);
    if (store_->drop_countdown >= 0 && store_->drop_countdown-- == 0) {
      closed_ = true;
      return;
    }
    const std::string home = store_->home;
    switch (type) {
      case 3: {   // OPEN
        const std::string path = normalize(r.text(), home);
        const uint32_t flags = r.u32();
        Node fresh;
        if (!apply_attrs(r, &fresh)) return status(id, 5);
        Node* n = find(path, true);
        if (n && n->directory) return status(id, 4);
        if (!n) {
          if (!(flags & 8)) return status(id, 2);
          if (!find(parent(path), true)) return status(id, 2);
          fresh.data.clear();
          n = &(store_->nodes[path] = fresh);
        } else if (flags & 0x10) {
          n->data.clear();
        }
        if ((flags & 2) && (n->mode & 0222) == 0 && !(flags & 8)) return status(id, 3);
        handles_[next_handle_] = Handle{path, false, false};
        ++store_->opens_by_connection[id_];
        store_->note("open " + path + " on " + std::to_string(id_));
        return reply(Writer().u8(102).u32(id).str(Writer().u32(next_handle_++).b));
      }
      case 4: {   // CLOSE
        const Bytes hb = r.str();
        Reader h(hb);
        const uint32_t handle = h.u32();
        if (!handles_.erase(handle)) return status(id, 4);
        return status(id, 0);
      }
      case 5: {   // READ
        const Bytes hb = r.str();
        Reader h(hb);
        const uint32_t handle = h.u32();
        const uint64_t offset = r.u64();
        const uint32_t count = r.u32();
        auto it = handles_.find(handle);
        if (!r.ok || it == handles_.end() || it->second.directory) return status(id, 4);
        if (it->second.path == store_->gate_path && !store_->gate_open) {   // (holds this connection up, and nothing else)
          store_->gate_reached = true;
          store_->gate.notify_all();
          store_->gate.wait(hold, [&] { return store_->gate_open; });
        }
        Node* n = find(it->second.path, true);
        if (!n) return status(id, 2);
        if (offset >= n->data.size()) return status(id, 1);
        const size_t take = std::min<uint64_t>(count, n->data.size() - offset);
        return reply(Writer().u8(103).u32(id).str(Bytes(n->data.begin() + offset, n->data.begin() + offset + take)));
      }
      case 6: {   // WRITE
        const Bytes hb = r.str();
        Reader h(hb);
        const uint32_t handle = h.u32();
        const uint64_t offset = r.u64();
        const Bytes data = r.str();
        auto it = handles_.find(handle);
        if (!r.ok || it == handles_.end() || it->second.directory || offset > (64u << 20)) return status(id, 4);
        Node* n = find(it->second.path, true);
        if (!n) return status(id, 2);
        if (n->data.size() < offset + data.size()) n->data.resize(offset + data.size());
        std::copy(data.begin(), data.end(), n->data.begin() + offset);
        return status(id, 0);
      }
      case 7: case 17: {   // LSTAT, STAT
        const std::string path = normalize(r.text(), home);
        Node* n = find(path, type == 17);
        if (!r.ok || !n) return status(id, 2);
        Writer w;
        w.u8(105).u32(id);
        attrs(w, *n);
        return reply(w);
      }
      case 8: {   // FSTAT
        const Bytes hb = r.str();
        Reader h(hb);
        auto it = handles_.find(h.u32());
        Node* n = it == handles_.end() ? nullptr : find(it->second.path, true);
        if (!n) return status(id, 4);
        Writer w;
        w.u8(105).u32(id);
        attrs(w, *n);
        return reply(w);
      }
      case 9: {   // SETSTAT
        const std::string path = normalize(r.text(), home);
        Node* n = find(path, true);
        if (!n) return status(id, 2);
        const size_t flags_at = r.at;
        Reader peek(p, flags_at);
        const uint32_t flags = peek.u32();
        if (!apply_attrs(r, n) || r.at != p.size()) return status(id, 5);
        store_->note("setstat " + path + " flags " + std::to_string(flags));
        return status(id, 0);
      }
      case 10: {   // FSETSTAT
        const Bytes hb = r.str();
        Reader h(hb);
        auto it = handles_.find(h.u32());
        Node* n = it == handles_.end() ? nullptr : find(it->second.path, true);
        if (!n) return status(id, 4);
        return status(id, apply_attrs(r, n) ? 0 : 5);
      }
      case 11: {   // OPENDIR
        const std::string path = normalize(r.text(), home);
        Node* n = find(path, true);
        if (!r.ok || !n) return status(id, 2);
        if (!n->directory) return status(id, 4);
        handles_[next_handle_] = Handle{path, true, false};
        return reply(Writer().u8(102).u32(id).str(Writer().u32(next_handle_++).b));
      }
      case 12: {   // READDIR
        const Bytes hb = r.str();
        Reader h(hb);
        auto it = handles_.find(h.u32());
        if (it == handles_.end() || !it->second.directory) return status(id, 4);
        if (it->second.listed) return status(id, 1);
        it->second.listed = true;
        const std::string prefix = it->second.path == "/" ? "/" : it->second.path + "/";
        std::vector<std::pair<std::string, const Node*>> entries;
        entries.emplace_back(".", find(it->second.path, true));
        entries.emplace_back("..", find(parent(it->second.path), true));
        for (const auto& kv : store_->nodes)
          if (kv.first.size() > prefix.size() && kv.first.compare(0, prefix.size(), prefix) == 0 && kv.first.find('/', prefix.size()) == std::string::npos)
            entries.emplace_back(kv.first.substr(prefix.size()), &kv.second);
        Writer w;
        w.u8(104).u32(id).u32(static_cast<uint32_t>(entries.size()));
        for (const auto& e : entries) {
          w.str(e.first).str("-rw-r--r-- 1 alice alice 0 Jan 1 00:00 " + e.first);
          attrs(w, *e.second);
        }
        return reply(w);
      }
      case 13: {   // REMOVE
        const std::string path = normalize(r.text(), home);
        Node* n = find(path, false);
        if (!n) return status(id, 2);
        if (n->directory) return status(id, 4);
        store_->nodes.erase(path);
        return status(id, 0);
      }
      case 14: {   // MKDIR
        const std::string path = normalize(r.text(), home);
        Node fresh;
        fresh.directory = true;
        fresh.mode = 0755;
        if (!apply_attrs(r, &fresh)) return status(id, 5);
        fresh.data.clear();
        if (find(path, false)) return status(id, 4);
        if (!find(parent(path), true)) return status(id, 2);
        store_->nodes[path] = fresh;
        return status(id, 0);
      }
      case 15: {   // RMDIR
        const std::string path = normalize(r.text(), home);
        Node* n = find(path, false);
        if (!n) return status(id, 2);
        if (!n->directory) return status(id, 4);
        const std::string prefix = path + "/";
        for (const auto& kv : store_->nodes)
          if (kv.first.compare(0, prefix.size(), prefix) == 0) return status(id, 4);
        store_->nodes.erase(path);
        return status(id, 0);
      }
      case 16: {   // REALPATH
        const std::string path = normalize(r.text(), home);
        if (!r.ok) return status(id, 5);
        store_->note("realpath " + path);
        Writer w;
        w.u8(104).u32(id).u32(1).str(path).str(path).u32(0);
        return reply(w);
      }
      case 18: {   // RENAME
        const std::string from = normalize(r.text(), home), to = normalize(r.text(), home);
        Node* n = find(from, false);
        if (!r.ok || !n) return status(id, 2);
        if (find(to, false)) return status(id, 4);
        const Node moved = *n;
        store_->nodes.erase(from);
        store_->nodes[to] = moved;
        return status(id, 0);
      }
      default: return status(id, 8);
    }
  }

  static constexpr uint32_t kWindow = 4u << 20;
  std::shared_ptr<Store> store_;
  int id_ = 0;
  uint8_t host_seed_[32], host_public_[32];
  Bytes in_;
  Bytes* out_ = nullptr;
  bool have_version_ = false, closed_ = false, authenticated_ = false, banner_sent_ = false;
  std::string client_version_, client_kex_list_;
  Bytes client_kexinit_, server_kexinit_, session_id_, pending_rx_key_, pending_rx_iv_, pending_rx_mac_;
  Direction rx_, tx_;
  size_t stage_ = 0, interactive_round_ = SIZE_MAX;
  bool interactive_good_ = true;
  uint32_t client_channel_ = 0, client_window_ = 0, client_max_packet_ = 0, my_window_ = 0;
  Bytes channel_out_, sftp_in_;
  std::map<uint32_t, Handle> handles_;
  uint32_t next_handle_ = 1;
  int encrypted_sent_ = 0;
};

}  // namespace fakessh
