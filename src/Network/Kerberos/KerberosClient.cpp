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

#include "Network/Kerberos/KerberosClient.hpp"

namespace network::kerberos {

namespace {

constexpr uint64_t kTicketLifetime = 10 * 3600;     // asked for; the KDC's policy decides
constexpr uint64_t kUdpPreferenceLimit = 1465;      // larger requests go over TCP first (RFC 4120 7.2.1, MIT's udp_preference_limit)
constexpr uint32_t kMaxTargets = 8;

char upper(char c) { return c >= 'a' && c <= 'z' ? char(c - 32) : c; }
char lower(char c) { return c >= 'A' && c <= 'Z' ? char(c + 32) : c; }

bool assign_case(String* out, StringView text, bool up) {
  out->clear();
  if (!out->reserve(text.size())) [[unlikely]] return false;
  for (char c : text) {
    const char t = up ? upper(c) : lower(c);
    if (!out->append(StringView(&t, 1))) [[unlikely]] return false;
  }
  return true;
}

bool is_address(StringView host) {
  if (host.empty()) return true;
  if (host[0] == '[' || host.contains(':')) return true;   // IPv6
  for (char c : host)
    if (!((c >= '0' && c <= '9') || c == '.')) return false;
  return true;   // IPv4 (only digits and dots)
}

// The host's DNS domain: what follows its first label ("" for a single label).
StringView host_domain(StringView host) {
  const uint64_t dot = host.find('.');
  if (dot == StringView::npos) return StringView();
  StringView d = host.substr(dot + 1);
  if (d.ends_with('.')) d = d.without_suffix(1);
  return d;
}

void secure_zero(ByteView bytes) {
  for (uint8_t& b : bytes) __atomic_store_n(&b, uint8_t{0}, __ATOMIC_RELAXED);
}

}  // namespace

const char* krb_status_name(KrbStatus s) {
  switch (s) {
    case KrbStatus::Ok: return "ok";
    case KrbStatus::NoRealm: return "no realm";
    case KrbStatus::NoKdc: return "no KDC answered";
    case KrbStatus::WrongPassword: return "wrong password";
    case KrbStatus::UnknownClient: return "unknown user";
    case KrbStatus::UnknownService: return "unknown service";
    case KrbStatus::ClockSkew: return "clock skew";
    case KrbStatus::AccountRestricted: return "account restricted";
    case KrbStatus::PasswordExpired: return "password expired";
    case KrbStatus::NotSupported: return "not supported";
    case KrbStatus::KdcError: return "KDC error";
    case KrbStatus::Malformed: return "malformed answer";
    case KrbStatus::OutOfMemory: return "out of memory";
    case KrbStatus::ArmorRequired: return "armoring (FAST) required";
    case KrbStatus::PasswordRejected: return "new password refused";
    case KrbStatus::NoPasswordService: return "no password service answered";
  }
  return "?";
}

bool IKdcTransport::exchange_built(StringView host, uint16_t port, bool tcp, BuildRequest build, void* context, ByteBuffer* reply) {
  ByteBuffer request(reply->allocator());
  if (!build(context, ConstByteView(), &request)) [[unlikely]] return false;
  return exchange(host, port, tcp, request.view(), reply);
}

uint64_t tcp_message_size(ConstByteView prefix) {
  if (prefix.size() < 4) return 0;
  const uint32_t length = (uint32_t(prefix[0]) << 24) | (uint32_t(prefix[1]) << 16) | (uint32_t(prefix[2]) << 8) | prefix[3];
  if ((length & 0x80000000u) || length > kMaxKdcMessage) return ~uint64_t{0};
  return uint64_t{length} + 4;
}

// --- Credential and cache ---

bool Credential::assign(const Credential& o) {
  ticket.clear();
  session_key = o.session_key;
  client_name_type = o.client_name_type;
  endtime = o.endtime;
  flags = o.flags;
  fast = o.fast;
  return ticket.append(o.ticket.view()) && client_realm.assign(o.client_realm.view()) && client_name.assign(o.client_name.view()) && server.assign(o.server.view()) &&
         server_realm.assign(o.server_realm.view());
}

const Credential* TicketCache::find(StringView identity, StringView server, StringView server_realm, uint64_t now) const {
  for (const UniquePointer<Entry>& e : entries_) {
    const Credential& c = e->credential;
    if (e->identity.view() == identity && c.server.view().equals_ignore_case(server) && (server_realm.empty() || c.server_realm.view().equals_ignore_case(server_realm)) &&
        c.endtime > now + 60)
      return &c;
  }
  return nullptr;
}

const Credential* TicketCache::find_tgt(StringView identity, uint64_t now) const {
  // The identity's own TGT: krbtgt/REALM issued by REALM (not a cross-realm one from a referral).
  for (const UniquePointer<Entry>& e : entries_) {
    const Credential& c = e->credential;
    const StringView server = c.server.view();
    if (e->identity.view() == identity && server.starts_with("krbtgt/") && server.substr(7).equals_ignore_case(c.server_realm.view()) &&
        c.server_realm.view().equals_ignore_case(c.client_realm.view()) && c.endtime > now + 60)
      return &c;
  }
  return nullptr;
}

const Credential* TicketCache::find_realm_tgt(StringView realm, uint64_t now) const {
  for (const UniquePointer<Entry>& e : entries_) {
    const Credential& c = e->credential;
    const StringView server = c.server.view();
    if (server.starts_with("krbtgt/") && server.substr(7).equals_ignore_case(realm) && c.server_realm.view().equals_ignore_case(realm) && c.endtime > now + 60)
      return &c;
  }
  return nullptr;
}

bool TicketCache::store(StringView identity, const Credential& credential) {
  for (uint64_t i = entries_.count(); i > 0; --i) {
    const Entry& e = *entries_[i - 1];
    if (e.identity.view() == identity && e.credential.server.view().equals_ignore_case(credential.server.view()) &&
        e.credential.server_realm.view().equals_ignore_case(credential.server_realm.view()))
      entries_.remove_at(i - 1);
  }
  if (entries_.count() >= kMaxEntries) entries_.remove_at(0);   // the oldest
  UniquePointer<Entry> entry = UniquePointer<Entry>::make(allocator_, allocator_);
  if (!entry || !entry->identity.assign(identity) || !entry->credential.assign(credential)) [[unlikely]] return false;
  return entries_.push_back(static_cast<UniquePointer<Entry>&&>(entry));
}

void TicketCache::forget(StringView identity) {
  for (uint64_t i = entries_.count(); i > 0; --i)
    if (entries_[i - 1]->identity.view() == identity) {
      entries_[i - 1]->credential.session_key.wipe();
      secure_zero(entries_[i - 1]->credential.ticket.writable_view());
      entries_.remove_at(i - 1);
    }
}

void TicketCache::clear() {
  for (UniquePointer<Entry>& e : entries_) {
    e->credential.session_key.wipe();
    secure_zero(e->credential.ticket.writable_view());
  }
  entries_.clear();
}

// --- The client ---

uint64_t KerberosClient::now() const {
  const int64_t local = unix_now_ ? int64_t(unix_now_(context_)) : 0;
  const int64_t t = local + cache_.clock_offset();
  return t < 0 ? 0 : uint64_t(t);
}

uint32_t KerberosClient::nonce() {
  uint8_t b[4] = {};
  (void)random_.fill(ByteView(b));
  return ((uint32_t(b[0]) << 24) | (uint32_t(b[1]) << 16) | (uint32_t(b[2]) << 8) | b[3]) & 0x7FFFFFFF;   // (some KDCs read it as signed)
}

bool KerberosClient::parse_identity(const KerberosIdentity& id, ParsedIdentity* out) {
  StringView user = id.user, domain = id.domain;
  const uint64_t slash = user.find('\\');
  if (slash != StringView::npos) {
    if (domain.empty()) domain = user.first(slash);
    user = user.substr(slash + 1);
  }
  if (user.empty()) return false;
  out->from_host = false;
  const uint64_t at = user.rfind('@');
  if (at != StringView::npos && at + 1 < user.size() && at > 0) {
    // A user principal name: an enterprise name (RFC 6806 5) the KDC canonicalizes, asked of the realm its suffix names (or the domain
    // field's, which then knows better).
    out->name = user;
    out->name_type = name_type::kEnterprise;
    out->realm_text = domain.empty() ? user.substr(at + 1) : domain;
    return true;
  }
  out->name = user;
  out->name_type = name_type::kPrincipal;
  if (!domain.empty() && domain != ".") {
    out->realm_text = domain;
    return true;
  }
  if (is_address(id.host)) return false;
  out->realm_text = host_domain(id.host);
  out->from_host = true;
  return !out->realm_text.empty();
}

bool KerberosClient::kdc_domain(StringView realm, StringView host, String* out) {
  if (realm.contains('.') || is_address(host)) return assign_case(out, realm, false);
  // A NetBIOS domain name ("CORP"): Active Directory's KDCs take it as the realm, but DNS knows them by the DNS domain. Prefer the one of the
  // host's domains whose first label is that name ("corp.example.com" for a host "rdp.sales.corp.example.com"), else the host's domain.
  StringView d = host_domain(host);
  while (!d.empty()) {
    const uint64_t dot = d.find('.');
    const StringView label = dot == StringView::npos ? d : d.first(dot);
    if (label.equals_ignore_case(realm)) return assign_case(out, d, false);
    if (dot == StringView::npos) break;
    d = d.substr(dot + 1);
  }
  const StringView own = host_domain(host);
  return assign_case(out, own.empty() ? realm : own, false);
}

bool KerberosClient::try_kdc(StringView target, uint16_t port, bool tcp, ConstByteView request, ByteBuffer* reply) {
  reply->clear();
  if (!tcp) {
    if (!transport_.exchange(target, port, false, request, reply) || reply->size() == 0) return false;
    const int32_t type = message_type(reply->view());
    if (type == msg::kError) {
      KrbError e;
      if (parse_krb_error(reply->view(), &e) && e.error_code == err::kResponseTooBig) return try_kdc(target, port, true, request, reply);   // ask again over TCP
    }
    return type != 0;
  }
  ByteBuffer framed(allocator_);
  const uint64_t n = request.size();
  if (n > kMaxKdcMessage || !framed.put8(uint8_t(n >> 24)) || !framed.put8(uint8_t(n >> 16)) || !framed.put8(uint8_t(n >> 8)) || !framed.put8(uint8_t(n)) ||
      !framed.append(request)) [[unlikely]]
    return false;
  if (!transport_.exchange(target, port, true, framed.view(), reply)) return false;
  const uint64_t size = tcp_message_size(reply->view());
  if (size == 0 || size == ~uint64_t{0} || size != reply->size()) [[unlikely]] return false;
  ByteView all = reply->writable_view();
  (void)all.copy_from(ConstByteView(all).subview(4));
  reply->truncate(size - 4);
  return message_type(reply->view()) != 0;
}

KrbStatus KerberosClient::send(StringView realm, StringView host, ConstByteView request, ByteBuffer* reply) {
  String domain(allocator_), name(allocator_);
  if (!kdc_domain(realm, host, &domain)) [[unlikely]] return KrbStatus::OutOfMemory;
  // SRV records: TCP first (a ticket with a PAC seldom fits a datagram), then UDP.
  for (int pass = 0; pass < 2; ++pass) {
    const bool tcp = pass == 0;
    if (!name.assign(tcp ? "_kerberos._tcp." : "_kerberos._udp.") || !name.append(domain.view())) [[unlikely]] return KrbStatus::OutOfMemory;
    SrvRecord records[kMaxTargets];
    const uint32_t n = transport_.lookup_service(name.view(), ArrayView<SrvRecord>(records));
    for (uint32_t i = 0; i < n && i < kMaxTargets; ++i) {
      if (!tcp && request.size() > kUdpPreferenceLimit) continue;
      if (try_kdc(records[i].target_view(), records[i].port, tcp, request, reply)) return KrbStatus::Ok;
    }
  }
  // No SRV records (or none that answered): the domain's own name, as krb5.conf-less MIT clients and Windows' fallback do.
  if (try_kdc(domain.view(), kKdcPort, true, request, reply)) return KrbStatus::Ok;
  if (request.size() <= kUdpPreferenceLimit && try_kdc(domain.view(), kKdcPort, false, request, reply)) return KrbStatus::Ok;
  return KrbStatus::NoKdc;
}

KrbStatus KerberosClient::from_error(const KrbError& e) {
  error_code_ = e.error_code;
  ntstatus_ = windows_status(e);
  switch (e.error_code) {
    case err::kPreauthFailed:
    case err::kBadIntegrity:
    case err::kModified: return KrbStatus::WrongPassword;
    case err::kCPrincipalUnknown: return KrbStatus::UnknownClient;
    case err::kSPrincipalUnknown: return KrbStatus::UnknownService;
    case err::kSkew: return KrbStatus::ClockSkew;
    case err::kClientRevoked:
    case err::kPolicy: return KrbStatus::AccountRestricted;
    case err::kKeyExpired: return KrbStatus::PasswordExpired;
    case err::kEtypeNoSupp: return KrbStatus::NotSupported;
    default: return KrbStatus::KdcError;
  }
}

namespace {

// Picks the KDC's most preferred encryption type this end supports from ETYPE-INFO2 (or ETYPE-INFO) in METHOD-DATA or a reply's padata.
bool choose_etype(ArrayView<const PaData> items, EtypeInfoEntry* out) {
  for (int form = 0; form < 2; ++form) {
    const int32_t type = form == 0 ? padata::kEtypeInfo2 : padata::kEtypeInfo;
    for (const PaData& p : items) {
      if (p.type != type) continue;
      EtypeInfoEntry entries[8];
      uint32_t n = 0;
      if (!parse_etype_info(p.value, form == 1, ArrayView<EtypeInfoEntry>(entries), &n)) continue;
      for (uint32_t i = 0; i < n && i < 8; ++i)
        if (etype_supported(entries[i].etype)) {
          *out = entries[i];
          return true;
        }
    }
  }
  return false;
}

// The default salt (RFC 4120 4): the realm, then the name's components.
bool default_salt(StringView realm, const PrincipalName& name, String* out) {
  if (!out->assign(realm)) [[unlikely]] return false;
  for (uint32_t i = 0; i < name.count; ++i)
    if (!out->append(name.components[i])) [[unlikely]] return false;
  return true;
}

bool set_credential(const KdcReply& reply, const EncKdcRepPart& part, Credential* out) {
  out->ticket.clear();
  out->client_realm.clear();
  out->client_name.clear();
  out->server.clear();
  out->fast = false;
  if (!out->session_key.set(part.key_type, part.key_value)) [[unlikely]] return false;
  out->client_name_type = reply.cname.type;
  out->endtime = part.endtime;
  out->flags = part.flags;
  return out->ticket.append(reply.ticket) && out->client_realm.assign(reply.crealm) && reply.cname.join(&out->client_name) && part.sname.join(&out->server) &&
         out->server_realm.assign(part.srealm);
}

// The password's key for the type the KDC picked, with its salt (or the default one).
bool password_key(allocators::IAllocator& allocator, const EtypeInfoEntry& chosen, StringView password, StringView realm, const PrincipalName& cname, String* salt,
                  Key* key, bool* oom) {
  *oom = false;
  const bool salted = chosen.has_salt ? salt->assign(chosen.salt) : default_salt(realm, cname, salt);
  if (!salted) [[unlikely]] {
    *oom = true;
    return false;
  }
  return string_to_key(allocator, chosen.etype, password, salt->view(), chosen.s2kparams, key);
}

// The reply of a KDC in FAST (RFC 6113 5.4.3): the PA-FX-FAST among `items` (a KDC-REP's padata, or the METHOD-DATA of a KRB-ERROR) decrypted
// with the armor key into `plain` and read into `out`, its nonce the request's. 0: there is none; 1: read; -1: it is not valid.
int open_fast_reply(allocators::IAllocator& allocator, const Key& armor_key, ArrayView<const PaData> items, uint32_t nonce, ByteBuffer* plain, FastResponse* out) {
  const PaData* fx = find_padata(items, padata::kFxFast);
  if (!fx) return 0;
  EncryptedData ed;
  plain->clear();
  if (!parse_fx_fast_reply(fx->value, &ed) || ed.etype != armor_key.etype || !decrypt(allocator, armor_key, usage::kFastRep, ed.cipher, plain) ||
      !parse_fast_response(plain->view(), out) || out->nonce != nonce) [[unlikely]]
    return -1;
  return 1;
}

// The METHOD-DATA of an error's e-data (none if it has none or it is not METHOD-DATA: Windows sends KERB-ERROR-DATA with some errors).
uint32_t method_data(const KrbError& e, ArrayView<PaData> out) {
  uint32_t n = 0;
  if (!e.has_edata || !parse_method_data(e.edata, out, &n)) return 0;
  return n < out.size() ? n : static_cast<uint32_t>(out.size());
}

// Within five minutes of `now` (the KDC's challenge time).
bool near(uint64_t t, uint64_t now) { return t + 300 >= now && t <= now + 300; }

}  // namespace

uint32_t KerberosClient::usec() {
  uint8_t b[4] = {};
  (void)random_.fill(ByteView(b));
  return ((uint32_t(b[0]) << 16) | (uint32_t(b[1]) << 8) | b[2]) % 1000000;
}

// --- FAST ---

struct KerberosClient::FastArmor {
  explicit FastArmor(allocators::IAllocator& allocator) : armor(allocator) {}
  Key key;              // the armor key
  ByteBuffer armor;     // KrbFastArmor (an AS-REQ's); empty for a TGS-REQ, which the PA-TGS-REQ armors
  bool valid() const { return key.valid(); }
  // PA-FX-FAST around `inner` (the request's own padata) and `body`; `checksummed` is what req-checksum covers (the body for an AS-REQ, the
  // PA-TGS-REQ's AP-REQ for a TGS-REQ).
  bool wrap(allocators::IAllocator& allocator, crypto::IRandom& random, ArrayView<const PaData> inner, ConstByteView body, ConstByteView checksummed,
            ByteBuffer* out) const {
    ByteBuffer fast_req(allocator), sealed(allocator);
    const int32_t sum_type = checksum_type_for(key.etype);
    uint8_t sum[24];
    if (!encode_fast_req(0, inner, body, &fast_req) || !encrypt(allocator, key, usage::kFastEnc, fast_req.view(), random, &sealed) ||
        !make_checksum(allocator, key, sum_type, usage::kFastReqChecksum, checksummed, sum)) [[unlikely]]
      return false;
    EncryptedData ed;
    ed.etype = key.etype;
    ed.cipher = sealed.view();
    return encode_fx_fast_request(armor.view(), sum_type, ConstByteView(sum).first(checksum_size(sum_type)), ed, out);
  }
};

bool KerberosClient::make_armor(StringView realm, FastArmor* out) {
  // The armor ticket: the source's (a machine's TGT, PKINIT's anonymous one), else any TGT of the realm in the cache.
  Credential tgt(allocator_);
  if (!(armor_source_ && armor_source_->armor_ticket(realm, &tgt) && tgt.session_key.valid())) {
    const Credential* cached = cache_.find_realm_tgt(realm, now());
    if (!cached || !tgt.assign(*cached)) return false;
  }
  PrincipalName cname;
  if (!split_principal(tgt.client_name_type, tgt.client_name.view(), &cname)) [[unlikely]] return false;
  // An AP-REQ whose authenticator carries a subkey; armor key = KRB-FX-CF2(subkey, ticket session key, "subkeyarmor", "ticketarmor").
  Key subkey;
  if (!random_key(tgt.session_key.etype, random_, &subkey)) [[unlikely]] return false;
  AuthenticatorFields a;
  a.crealm = tgt.client_realm.view();
  a.cname = &cname;
  a.cusec = usec();
  a.ctime = now();
  a.subkey = &subkey;
  ByteBuffer authenticator(allocator_), sealed(allocator_), ap_req(allocator_);
  if (!encode_authenticator(a, &authenticator) || !encrypt(allocator_, tgt.session_key, usage::kApReqAuthenticator, authenticator.view(), random_, &sealed))
      [[unlikely]]
    return false;
  EncryptedData ed;
  ed.etype = tgt.session_key.etype;
  ed.cipher = sealed.view();
  out->armor.clear();
  return encode_ap_req(0, tgt.ticket.view(), ed, &ap_req) && encode_fast_armor(kFastArmorApRequest, ap_req.view(), &out->armor) &&
         fx_cf2(subkey, tgt.session_key, kPepperSubkeyArmor, kPepperTicketArmor, &out->key);
}

// --- The AS exchange ---

// The realm to look an armor ticket up by: the KDC's own name for itself in its error (Active Directory takes the NetBIOS name "CORP" for
// CORP.EXAMPLE.COM, and a TGT is for the full name), else the realm as asked.
static bool note_realm(const KrbError& e, StringView asked, String* out) { return out->assign(e.realm.empty() ? asked : e.realm); }

KrbStatus KerberosClient::as_exchange(String& realm, const PrincipalName& cname, StringView password, StringView host, StringView service, Credential* out) {
  enum class Method : uint8_t { None, Timestamp, Challenge };
  Key key;   // the password's
  String salt(allocator_), server(allocator_), armor_realm(allocator_);   // armor_realm: the realm as the KDC names itself ("CORP" asked)
  Method method = Method::None;
  bool skew_retried = false, expired_retried = false, policy_retried = false, fast = false, kdc_fast = false;
  uint32_t realm_hops = 0;
  FastArmor armor(allocator_);
  ByteBuffer body(allocator_), request(allocator_), reply(allocator_), pac(allocator_), pac_options(allocator_), cookie(allocator_), ts(allocator_),
      enc_ts(allocator_), enc_ts_data(allocator_), fx(allocator_), fast_plain(allocator_), plain(allocator_);
  if (!encode_pac_request(true, &pac) || !encode_pac_options(pac_option::kClaims, &pac_options)) [[unlikely]] return KrbStatus::OutOfMemory;
  for (uint32_t attempt = 0; attempt < 10; ++attempt) {
    if (service.empty() ? !(server.assign("krbtgt/") && server.append(realm.view())) : !server.assign(service)) [[unlikely]] return KrbStatus::OutOfMemory;
    PrincipalName sname;
    if (!split_principal(name_type::kSrvInst, server.view(), &sname)) [[unlikely]] return KrbStatus::NoRealm;
    const uint32_t n = nonce();
    KdcRequestBody fields;
    fields.options = kdc_option::kForwardable | kdc_option::kRenewable | kdc_option::kCanonicalize | kdc_option::kRenewableOk;
    if (!service.empty()) fields.options = 0;   // (a kadmin/changepw ticket: short-lived and initial, nothing more)
    fields.cname = &cname;
    fields.realm = realm.view();
    fields.sname = &sname;
    fields.till = now() + (service.empty() ? kTicketLifetime : 300);
    fields.nonce = n;
    fields.etypes = ArrayView<const int32_t>(kSupportedEtypes);
    PaData pa[4];
    uint32_t pa_count = 0;
    if (method != Method::None) {
      // The time, encrypted with the password's key (PA-ENC-TIMESTAMP, usage 1) or with the client challenge key KRB-FX-CF2(armor key, the
      // password's key, "clientchallengearmor", "challengelongterm") (PA-ENCRYPTED-CHALLENGE, usage 54).
      ts.clear();
      enc_ts.clear();
      enc_ts_data.clear();
      Key challenge;
      const bool challenged = method == Method::Challenge;
      if (challenged && !fx_cf2(armor.key, key, kPepperClientChallenge, kPepperChallengeLongTerm, &challenge)) [[unlikely]] return KrbStatus::NotSupported;
      const Key& with = challenged ? challenge : key;
      if (!encode_pa_enc_ts(now(), usec(), &ts) ||
          !encrypt(allocator_, with, challenged ? usage::kEncChallengeClient : usage::kPaEncTimestamp, ts.view(), random_, &enc_ts)) [[unlikely]]
        return KrbStatus::OutOfMemory;
      EncryptedData ed;
      ed.etype = with.etype;
      ed.cipher = enc_ts.view();
      if (!encode_encrypted_data(ed, &enc_ts_data)) [[unlikely]] return KrbStatus::OutOfMemory;
      pa[pa_count++] = PaData{challenged ? padata::kEncryptedChallenge : padata::kEncTimestamp, enc_ts_data.view()};
    }
    pa[pa_count++] = PaData{padata::kPacRequest, pac.view()};
    if (fast) {
      pa[pa_count++] = PaData{padata::kPacOptions, pac_options.view()};
      if (cookie.size() != 0) pa[pa_count++] = PaData{padata::kFxCookie, cookie.view()};
    }
    body.clear();
    request.clear();
    fx.clear();
    if (!encode_kdc_req_body(fields, &body)) [[unlikely]] return KrbStatus::OutOfMemory;
    if (fast) {
      // Everything inside the armor; outside only PA-FX-FAST (RFC 6113 5.4.2), the body the same (no names hidden).
      if (!armor.wrap(allocator_, random_, ArrayView<const PaData>(pa, pa_count), body.view(), body.view(), &fx)) [[unlikely]] return KrbStatus::OutOfMemory;
      const PaData outer[1] = {PaData{padata::kFxFast, fx.view()}};
      if (!encode_kdc_req(false, ArrayView<const PaData>(outer), body.view(), &request)) [[unlikely]] return KrbStatus::OutOfMemory;
    } else if (!encode_kdc_req(false, ArrayView<const PaData>(pa, pa_count), body.view(), &request)) [[unlikely]] {
      return KrbStatus::OutOfMemory;
    }
    const KrbStatus sent = send(realm.view(), host, request.view(), &reply);
    if (sent != KrbStatus::Ok) return sent;

    const int32_t type = message_type(reply.view());
    if (type == msg::kError) {
      KrbError e;
      if (!parse_krb_error(reply.view(), &e)) [[unlikely]] return KrbStatus::Malformed;
      PaData items[16];
      uint32_t count = 0;
      if (fast) {
        // The error inside the armor (PA-FX-ERROR in the KrbFastResponse); its METHOD-DATA is the response's padata. An error outside the
        // armor is not to be trusted to steer the exchange: it ends it.
        FastResponse response;
        PaData edata_items[16];
        const uint32_t edata_count = method_data(e, ArrayView<PaData>(edata_items));
        const int opened = open_fast_reply(allocator_, armor.key, ArrayView<const PaData>(edata_items, edata_count), n, &fast_plain, &response);
        if (opened < 0) [[unlikely]] return KrbStatus::Malformed;
        if (opened == 0) return from_error(e);
        const PaData* inner = response.find(padata::kFxError);
        if (!inner || !parse_krb_error(inner->value, &e)) [[unlikely]] return KrbStatus::Malformed;
        for (uint32_t i = 0; i < response.padata_count && count < 16; ++i) items[count++] = response.padata[i];
      } else {
        count = method_data(e, ArrayView<PaData>(items));
      }
      const ArrayView<const PaData> offered(items, count);
      if ((e.error_code == err::kPreauthRequired || e.error_code == err::kMorePreauthDataRequired) && method == Method::None) {
        if (!fast) {
          if (count == 0) [[unlikely]] return KrbStatus::Malformed;
          kdc_fast = find_padata(offered, padata::kFxFast) != nullptr;
          if (kdc_fast && note_realm(e, realm.view(), &armor_realm) && make_armor(armor_realm.view(), &armor)) {
            // The KDC does FAST and there is a ticket to armor with: ask again inside the armor (RFC 6113 5.4.2), where the KDC says which
            // pre-authentication it wants.
            fast = true;
            continue;
          }
          if (!find_padata(offered, padata::kEncTimestamp)) {
            error_code_ = e.error_code;
            return kdc_fast ? KrbStatus::ArmorRequired : KrbStatus::NotSupported;   // (only FAST, or only PKINIT: smart cards are not supported)
          }
        }
        // The cookie goes back unchanged in the next request (RFC 6113 5.2).
        cookie.clear();
        if (const PaData* c = find_padata(offered, padata::kFxCookie); c && !cookie.append(c->value)) [[unlikely]] return KrbStatus::OutOfMemory;
        const bool challenge = fast && find_padata(offered, padata::kEncryptedChallenge);
        const bool timestamp = find_padata(offered, padata::kEncTimestamp) != nullptr;
        EtypeInfoEntry chosen;
        if ((!challenge && !timestamp) || !choose_etype(offered, &chosen)) {
          error_code_ = e.error_code;
          return KrbStatus::NotSupported;
        }
        bool oom;
        if (!password_key(allocator_, chosen, password, realm.view(), cname, &salt, &key, &oom)) return oom ? KrbStatus::OutOfMemory : KrbStatus::NotSupported;
        method = challenge ? Method::Challenge : Method::Timestamp;
        continue;
      }
      if (e.error_code == err::kSkew && !skew_retried) {
        // Correct the clock by the KDC's and try once more (with a new armor: its authenticator has the time too).
        skew_retried = true;
        const int64_t local = unix_now_ ? int64_t(unix_now_(context_)) : 0;
        cache_.set_clock_offset(int64_t(e.stime) - local);
        if (fast && !make_armor(armor_realm.view(), &armor)) [[unlikely]] return KrbStatus::ArmorRequired;
        continue;
      }
      if (e.error_code == err::kPreauthExpired && fast && !expired_retried) {
        // The conversation's cookie expired (RFC 6113 5.2): start it again.
        expired_retried = true;
        method = Method::None;
        cookie.clear();
        continue;
      }
      if (e.error_code == err::kPolicy && !fast && !policy_retried && note_realm(e, realm.view(), &armor_realm) && make_armor(armor_realm.view(), &armor)) {
        // (a KDC set to refuse unarmored requests may say so with KDC_ERR_POLICY: once more inside the armor)
        policy_retried = true;
        fast = true;
        method = Method::None;
        continue;
      }
      if (e.error_code == err::kWrongRealm && e.has_crealm && !e.crealm.empty() && realm_hops < 2 && !e.crealm.equals_ignore_case(realm.view())) {
        // A referral of the client's realm (RFC 6806 7): ask the realm the KDC names.
        ++realm_hops;
        if (!realm.assign(e.crealm)) [[unlikely]] return KrbStatus::OutOfMemory;
        method = Method::None;
        fast = kdc_fast = false;
        cookie.clear();
        key.wipe();
        continue;
      }
      return from_error(e);
    }
    if (type != msg::kAsRep) [[unlikely]] return KrbStatus::Malformed;
    KdcReply rep;
    if (!parse_kdc_rep(reply.view(), &rep)) [[unlikely]] return KrbStatus::Malformed;
    FastResponse response;
    ArrayView<const PaData> rep_padata(rep.padata, rep.padata_count);
    if (fast) {
      // The KrbFastResponse: its finished checksum over the ticket (usage 53) proves the reply is the armored request's; the names in it are
      // the ones that count.
      if (open_fast_reply(allocator_, armor.key, rep_padata, n, &fast_plain, &response) != 1 || !response.has_finished) [[unlikely]] return KrbStatus::Malformed;
      const FastFinished& f = response.finished;
      if (!verify_checksum(allocator_, armor.key, f.checksum_type, usage::kFastFinished, rep.ticket, f.checksum)) [[unlikely]] return KrbStatus::Malformed;
      rep.crealm = f.crealm;
      rep.cname = f.cname;
      rep_padata = ArrayView<const PaData>(response.padata, response.padata_count);
    }
    if (!key.valid() || key.etype != rep.enc_part.etype) {
      // No pre-authentication was asked for: the key for the reply's type, with the salt the reply names (or the default one).
      if (method == Method::Challenge) [[unlikely]] return KrbStatus::Malformed;
      EtypeInfoEntry chosen;
      chosen.etype = rep.enc_part.etype;
      EtypeInfoEntry from_reply;
      if (choose_etype(rep_padata, &from_reply) && from_reply.etype == rep.enc_part.etype) chosen = from_reply;
      bool oom;
      if (!chosen.has_salt && method != Method::None) {
        if (!string_to_key(allocator_, chosen.etype, password, salt.view(), chosen.s2kparams, &key)) return KrbStatus::NotSupported;
      } else if (!password_key(allocator_, chosen, password, realm.view(), cname, &salt, &key, &oom)) {
        return oom ? KrbStatus::OutOfMemory : KrbStatus::NotSupported;
      }
    }
    if (method == Method::Challenge) {
      // The KDC's own challenge (RFC 6113 5.4.6): its time under KRB-FX-CF2(armor key, the password's key, "kdcchallengearmor",
      // "challengelongterm"), usage 55. Without it, or with a wrong one, the reply is not the KDC's. The reply key must be strengthened.
      const PaData* kdc = response.find(padata::kEncryptedChallenge);
      EncryptedData ed;
      Key kdc_key;
      uint64_t t = 0;
      uint32_t us = 0;
      plain.clear();
      const bool proven = kdc && parse_encrypted_data(kdc->value, &ed) && fx_cf2(armor.key, key, kPepperKdcChallenge, kPepperChallengeLongTerm, &kdc_key) &&
                          ed.etype == kdc_key.etype && decrypt(allocator_, kdc_key, usage::kEncChallengeKdc, ed.cipher, &plain) &&
                          parse_pa_enc_ts(plain.view(), &t, &us) && near(t, now());
      if (!proven || !response.has_strengthen_key) [[unlikely]] return KrbStatus::Malformed;
    }
    Key reply_key = key;
    if (fast && response.has_strengthen_key) {
      // reply key = KRB-FX-CF2(strengthen-key, reply key, "strengthenkey", "replykey") (RFC 6113 5.4.3).
      Key strengthen;
      if (!strengthen.set(response.strengthen_type, response.strengthen_value) || !fx_cf2(strengthen, key, kPepperStrengthenKey, kPepperReplyKey, &reply_key))
          [[unlikely]]
        return KrbStatus::Malformed;
    }
    plain.clear();
    if (reply_key.etype != rep.enc_part.etype || !decrypt(allocator_, reply_key, usage::kAsRep, rep.enc_part.cipher, &plain)) return KrbStatus::WrongPassword;
    EncKdcRepPart part;
    const bool parsed = parse_enc_kdc_rep_part(plain.view(), &part);
    // (a TGT of the realm as the KDC canonicalized it: "CORP" asked, "CORP.EXAMPLE.COM" given)
    const bool right_server = service.empty() ? part.sname.count == 2 && part.sname.components[0] == "krbtgt" : part.sname.equals(sname);
    bool ok = parsed && part.nonce == n && right_server;
    ok = ok && set_credential(rep, part, out);
    out->fast = fast || kdc_fast;
    secure_zero(plain.writable_view());
    secure_zero(fast_plain.writable_view());
    key.wipe();
    reply_key.wipe();
    if (!parsed || !ok) [[unlikely]] return KrbStatus::Malformed;
    return KrbStatus::Ok;
  }
  return KrbStatus::KdcError;
}

// --- The TGS exchange ---

KrbStatus KerberosClient::tgs_exchange(const Credential& tgt, const PrincipalName& sname, StringView host, Credential* out, bool* referral) {
  *referral = false;
  // The realm the TGT is for: its server is krbtgt/REALM.
  PrincipalName tgs;
  if (!split_principal(name_type::kSrvInst, tgt.server.view(), &tgs) || tgs.count != 2 || tgs.components[0] != "krbtgt") [[unlikely]] return KrbStatus::Malformed;
  const StringView realm = tgs.components[1];
  PrincipalName cname;
  if (!split_principal(tgt.client_name_type == name_type::kEnterprise ? name_type::kEnterprise : tgt.client_name_type, tgt.client_name.view(), &cname)) [[unlikely]]
    return KrbStatus::Malformed;
  // A TGT of a KDC that does FAST armors its own requests (RFC 6113 5.4.1.1): the authenticator carries a subkey and the armor key is
  // KRB-FX-CF2(subkey, TGT session key, "subkeyarmor", "ticketarmor").
  const bool fast = tgt.fast;
  FastArmor armor(allocator_);
  ByteBuffer body(allocator_), authenticator(allocator_), sealed(allocator_), ap_req(allocator_), request(allocator_), reply(allocator_), plain(allocator_),
      pac_options(allocator_), fx(allocator_), fast_plain(allocator_);
  if (fast && !encode_pac_options(pac_option::kClaims, &pac_options)) [[unlikely]] return KrbStatus::OutOfMemory;
  for (int attempt = 0; attempt < 2; ++attempt) {
    const uint32_t n = nonce();
    KdcRequestBody fields;
    fields.options = kdc_option::kForwardable | kdc_option::kRenewable | kdc_option::kCanonicalize;
    fields.realm = realm;
    fields.sname = &sname;
    fields.till = now() + kTicketLifetime;
    fields.nonce = n;
    fields.etypes = ArrayView<const int32_t>(kSupportedEtypes);
    body.clear();
    if (!encode_kdc_req_body(fields, &body)) [[unlikely]] return KrbStatus::OutOfMemory;
    // PA-TGS-REQ: an AP-REQ with the TGT whose authenticator carries the checksum of the request body (usage 6) and is encrypted under the
    // TGT's session key (usage 7).
    uint8_t sum[24];
    const int32_t sum_type = checksum_type_for(tgt.session_key.etype);
    if (!make_checksum(allocator_, tgt.session_key, sum_type, usage::kTgsReqChecksum, body.view(), sum)) [[unlikely]] return KrbStatus::NotSupported;
    Key subkey;
    if (fast && (!random_key(tgt.session_key.etype, random_, &subkey) || !fx_cf2(subkey, tgt.session_key, kPepperSubkeyArmor, kPepperTicketArmor, &armor.key)))
        [[unlikely]]
      return KrbStatus::NotSupported;
    AuthenticatorFields a;
    a.crealm = tgt.client_realm.view();
    a.cname = &cname;
    a.checksum_type = sum_type;
    a.checksum = ConstByteView(sum).first(checksum_size(sum_type));
    a.cusec = usec();
    a.ctime = now();
    a.subkey = fast ? &subkey : nullptr;
    authenticator.clear();
    sealed.clear();
    ap_req.clear();
    request.clear();
    fx.clear();
    if (!encode_authenticator(a, &authenticator) || !encrypt(allocator_, tgt.session_key, usage::kTgsReqAuthenticator, authenticator.view(), random_, &sealed)) [[unlikely]]
      return KrbStatus::OutOfMemory;
    EncryptedData ed;
    ed.etype = tgt.session_key.etype;
    ed.cipher = sealed.view();
    if (!encode_ap_req(0, tgt.ticket.view(), ed, &ap_req)) [[unlikely]] return KrbStatus::OutOfMemory;
    if (fast) {
      const PaData inner[1] = {PaData{padata::kPacOptions, pac_options.view()}};
      if (!armor.wrap(allocator_, random_, ArrayView<const PaData>(inner), body.view(), ap_req.view(), &fx)) [[unlikely]] return KrbStatus::OutOfMemory;
    }
    const PaData pa[2] = {PaData{padata::kTgsReq, ap_req.view()}, PaData{padata::kFxFast, fx.view()}};
    if (!encode_kdc_req(true, ArrayView<const PaData>(pa, fast ? 2 : 1), body.view(), &request)) [[unlikely]] return KrbStatus::OutOfMemory;
    const KrbStatus sent = send(realm, host, request.view(), &reply);
    if (sent != KrbStatus::Ok) return sent;
    const int32_t type = message_type(reply.view());
    if (type == msg::kError) {
      KrbError e;
      if (!parse_krb_error(reply.view(), &e)) [[unlikely]] return KrbStatus::Malformed;
      if (fast) {
        PaData items[16];
        const uint32_t count = method_data(e, ArrayView<PaData>(items));
        FastResponse response;
        const int opened = open_fast_reply(allocator_, armor.key, ArrayView<const PaData>(items, count), n, &fast_plain, &response);
        if (opened < 0) [[unlikely]] return KrbStatus::Malformed;
        if (opened > 0) {
          const PaData* inner = response.find(padata::kFxError);
          if (!inner || !parse_krb_error(inner->value, &e)) [[unlikely]] return KrbStatus::Malformed;
        } else {
          return from_error(e);   // (outside the armor: not trusted to steer the exchange)
        }
      }
      if (e.error_code == err::kSkew && attempt == 0) {
        const int64_t local = unix_now_ ? int64_t(unix_now_(context_)) : 0;
        cache_.set_clock_offset(int64_t(e.stime) - local);
        continue;
      }
      return from_error(e);
    }
    if (type != msg::kTgsRep) [[unlikely]] return KrbStatus::Malformed;
    KdcReply rep;
    if (!parse_kdc_rep(reply.view(), &rep)) [[unlikely]] return KrbStatus::Malformed;
    Key reply_key = tgt.session_key;
    uint32_t reply_usage = usage::kTgsRepSessionKey;
    if (fast) {
      // The reply key is the subkey strengthened (RFC 6113 5.4.3: the strengthen key must be there for a TGS-REP), and the finished checksum
      // covers the ticket.
      FastResponse response;
      Key strengthen;
      if (open_fast_reply(allocator_, armor.key, ArrayView<const PaData>(rep.padata, rep.padata_count), n, &fast_plain, &response) != 1 || !response.has_finished ||
          !response.has_strengthen_key || !strengthen.set(response.strengthen_type, response.strengthen_value) ||
          !verify_checksum(allocator_, armor.key, response.finished.checksum_type, usage::kFastFinished, rep.ticket, response.finished.checksum) ||
          !fx_cf2(strengthen, subkey, kPepperStrengthenKey, kPepperReplyKey, &reply_key)) [[unlikely]]
        return KrbStatus::Malformed;
      reply_usage = usage::kTgsRepSubkey;
    }
    plain.clear();
    if (rep.enc_part.etype != reply_key.etype || !decrypt(allocator_, reply_key, reply_usage, rep.enc_part.cipher, &plain)) [[unlikely]] return KrbStatus::Malformed;
    EncKdcRepPart part;
    const bool ok = parse_enc_kdc_rep_part(plain.view(), &part) && part.nonce == n && set_credential(rep, part, out);
    // A referral: a TGT for another realm instead of the ticket asked for. (Read before the plaintext the names point into is wiped.)
    const bool asked_tgs = sname.count == 2 && sname.components[0] == "krbtgt";
    const bool to_tgs = ok && part.sname.count == 2 && part.sname.components[0] == "krbtgt";
    const bool to_itself = to_tgs && part.sname.components[1].equals_ignore_case(realm);
    secure_zero(plain.writable_view());
    secure_zero(fast_plain.writable_view());
    if (!ok) [[unlikely]] return KrbStatus::Malformed;
    if (!asked_tgs && to_tgs) {
      if (to_itself) [[unlikely]] return KrbStatus::Malformed;   // (a referral to itself would loop)
      *referral = true;
    }
    return KrbStatus::Ok;
  }
  return KrbStatus::ClockSkew;
}

namespace {

// The cache knows a user by what was typed.
bool cache_key(const KerberosIdentity& identity, String* out) { return out->assign(identity.user) && out->append("|") && out->append(identity.domain); }

}  // namespace

KrbStatus KerberosClient::get_ticket(const KerberosIdentity& identity, StringView service, Credential* out) {
  error_code_ = 0;
  ntstatus_ = 0;
  ParsedIdentity parsed;
  if (!parse_identity(identity, &parsed)) return KrbStatus::NoRealm;
  String realm(allocator_), key(allocator_);
  if (!assign_case(&realm, parsed.realm_text, true) || !cache_key(identity, &key)) [[unlikely]] return KrbStatus::OutOfMemory;
  PrincipalName sname;
  if (!split_principal(name_type::kSrvInst, service, &sname)) [[unlikely]] return KrbStatus::NoRealm;

  // A service ticket from before (in whatever realm the referrals led to).
  if (const Credential* cached = cache_.find(key.view(), service, StringView(), now())) {
    if (!out->assign(*cached)) [[unlikely]] return KrbStatus::OutOfMemory;
    return KrbStatus::Ok;
  }
  // The TGT: cached, else from the AS exchange.
  Credential tgt(allocator_);
  if (const Credential* cached = cache_.find_tgt(key.view(), now())) {
    if (!tgt.assign(*cached)) [[unlikely]] return KrbStatus::OutOfMemory;
  } else {
    PrincipalName cname;
    if (!split_principal(parsed.name_type, parsed.name, &cname)) [[unlikely]] return KrbStatus::NoRealm;
    const KrbStatus s = as_exchange(realm, cname, identity.password, identity.host, StringView(), &tgt);
    if (s != KrbStatus::Ok) return s;
    if (!cache_.store(key.view(), tgt)) [[unlikely]] return KrbStatus::OutOfMemory;
  }
  // The service ticket, asked of the TGT's realm, following referral TGTs to other realms.
  for (uint32_t hop = 0; hop <= kMaxReferrals; ++hop) {
    Credential got(allocator_);
    bool referral = false;
    const KrbStatus s = tgs_exchange(tgt, sname, identity.host, &got, &referral);
    if (s != KrbStatus::Ok) return s;
    if (!referral) {
      if (!out->assign(got) || !cache_.store(key.view(), got)) [[unlikely]] return KrbStatus::OutOfMemory;
      return KrbStatus::Ok;
    }
    // (another realm's KDC: whether it does FAST is not known, so its requests go unarmored)
    if (!tgt.assign(got)) [[unlikely]] return KrbStatus::OutOfMemory;
  }
  return KrbStatus::KdcError;
}

// --- Changing a password (kpasswd) ---

struct KerberosClient::KpasswdRequest {
  KpasswdRequest(allocators::IAllocator& a, crypto::IRandom& r) : allocator(a), random(r), ap_req(a) {}
  allocators::IAllocator& allocator;
  crypto::IRandom& random;
  uint16_t version = kpasswd::kVersionChange;
  StringView password;
  ByteBuffer ap_req;
  Key subkey;
  uint32_t seq = 0, usec = 0;
  uint64_t ctime = 0;
  bool tcp = false;

  // IKdcTransport::BuildRequest: the KRB-PRIV with the password (sealed with the subkey, usage 13) from the address the request leaves from
  // (the directional address of RFC 4120 8.1 when it is not known), after the AP-REQ.
  static bool build(void* context, ConstByteView local, ByteBuffer* out) {
    KpasswdRequest& r = *static_cast<KpasswdRequest*>(context);
    ByteBuffer user_data(r.allocator), part(r.allocator), sealed(r.allocator), priv(r.allocator), message(r.allocator);
    const bool data_ok = r.version == kpasswd::kVersionSet ? encode_change_passwd_data(r.password, nullptr, StringView(), &user_data)
                                                           : user_data.append(r.password.bytes());
    static constexpr uint8_t kFromInitiator[4] = {0, 0, 0, 0};
    PrivFields f;
    f.user_data = user_data.view();
    f.timestamp = r.ctime;
    f.usec = r.usec;
    f.has_seq = true;
    f.seq = r.seq;
    f.address_type = local.size() == 4 ? addr_type::kIpv4 : local.size() == 16 ? addr_type::kIpv6 : addr_type::kDirectional;
    f.address = local.size() == 4 || local.size() == 16 ? local : ConstByteView(kFromInitiator);
    bool ok = data_ok && encode_enc_krb_priv_part(f, &part) && encrypt(r.allocator, r.subkey, usage::kKrbPriv, part.view(), r.random, &sealed);
    EncryptedData ed;
    ed.etype = r.subkey.etype;
    ed.cipher = sealed.view();
    ok = ok && encode_krb_priv(ed, &priv) && encode_kpasswd_request(r.version, r.ap_req.view(), priv.view(), &message);
    secure_zero(user_data.writable_view());
    secure_zero(part.writable_view());
    if (!ok) [[unlikely]] return false;
    if (r.tcp) {
      const uint64_t n = message.size();
      if (!out->put8(uint8_t(n >> 24)) || !out->put8(uint8_t(n >> 16)) || !out->put8(uint8_t(n >> 8)) || !out->put8(uint8_t(n))) [[unlikely]] return false;
    }
    return out->append(message.view());
  }
};

KrbStatus KerberosClient::send_kpasswd(StringView realm, StringView host, KpasswdRequest& request, ByteBuffer* reply) {
  String domain(allocator_), name(allocator_);
  if (!kdc_domain(realm, host, &domain)) [[unlikely]] return KrbStatus::OutOfMemory;
  auto attempt = [&](StringView target, uint16_t port, bool tcp) {
    reply->clear();
    request.tcp = tcp;
    if (!transport_.exchange_built(target, port, tcp, &KpasswdRequest::build, &request, reply) || reply->size() == 0) return false;
    if (!tcp) return true;
    const uint64_t size = tcp_message_size(reply->view());
    if (size == 0 || size == ~uint64_t{0} || size != reply->size()) [[unlikely]] return false;
    ByteView all = reply->writable_view();
    (void)all.copy_from(ConstByteView(all).subview(4));
    reply->truncate(size - 4);
    return true;
  };
  for (int pass = 0; pass < 2; ++pass) {
    const bool tcp = pass == 0;
    if (!name.assign(tcp ? "_kpasswd._tcp." : "_kpasswd._udp.") || !name.append(domain.view())) [[unlikely]] return KrbStatus::OutOfMemory;
    SrvRecord records[kMaxTargets];
    const uint32_t n = transport_.lookup_service(name.view(), ArrayView<SrvRecord>(records));
    for (uint32_t i = 0; i < n && i < kMaxTargets; ++i)
      if (attempt(records[i].target_view(), records[i].port, tcp)) return KrbStatus::Ok;
  }
  if (attempt(domain.view(), kKpasswdPort, true) || attempt(domain.view(), kKpasswdPort, false)) return KrbStatus::Ok;
  return KrbStatus::NoPasswordService;
}

KrbStatus KerberosClient::change_password(const KerberosIdentity& identity, StringView new_password, PasswordChangeOutcome* outcome) {
  error_code_ = 0;
  ntstatus_ = 0;
  outcome->answered = false;
  outcome->code = 0;
  outcome->version = 0;
  outcome->has_policy = false;
  outcome->message.clear();
  ParsedIdentity parsed;
  if (!parse_identity(identity, &parsed)) return KrbStatus::NoRealm;
  String realm(allocator_), key(allocator_);
  PrincipalName cname;
  if (!assign_case(&realm, parsed.realm_text, true) || !cache_key(identity, &key)) [[unlikely]] return KrbStatus::OutOfMemory;
  if (!split_principal(parsed.name_type, parsed.name, &cname)) [[unlikely]] return KrbStatus::NoRealm;
  // A ticket for kadmin/changepw, from the old password (a KDC gives one for a password that has expired).
  Credential changepw(allocator_);
  const KrbStatus got = as_exchange(realm, cname, identity.password, identity.host, "kadmin/changepw", &changepw);
  if (got != KrbStatus::Ok) return got;
  PrincipalName client;
  if (!split_principal(changepw.client_name_type, changepw.client_name.view(), &client)) [[unlikely]] return KrbStatus::Malformed;

  ByteBuffer reply(allocator_), plain(allocator_), authenticator(allocator_), sealed(allocator_);
  // Version 1 first (what Windows and MIT send to change one's own password), RFC 3244's when the server does not know it.
  static constexpr uint16_t kVersions[2] = {kpasswd::kVersionChange, kpasswd::kVersionSet};
  for (const uint16_t version : kVersions) {
    KpasswdRequest request(allocator_, random_);
    request.version = version;
    request.password = new_password;
    request.seq = nonce();
    request.usec = usec();
    request.ctime = now();
    // The AP-REQ for kadmin/changepw: a subkey (which seals the KRB-PRIV) and the sequence number in its authenticator; a fresh one for each
    // request (a server keeps a replay cache).
    if (!random_key(changepw.session_key.etype, random_, &request.subkey)) [[unlikely]] return KrbStatus::NotSupported;
    AuthenticatorFields a;
    a.crealm = changepw.client_realm.view();
    a.cname = &client;
    a.cusec = request.usec;
    a.ctime = request.ctime;
    a.subkey = &request.subkey;
    a.has_seq = true;
    a.seq = request.seq;
    authenticator.clear();
    sealed.clear();
    if (!encode_authenticator(a, &authenticator) ||
        !encrypt(allocator_, changepw.session_key, usage::kApReqAuthenticator, authenticator.view(), random_, &sealed)) [[unlikely]]
      return KrbStatus::OutOfMemory;
    EncryptedData ed;
    ed.etype = changepw.session_key.etype;
    ed.cipher = sealed.view();
    if (!encode_ap_req(0, changepw.ticket.view(), ed, &request.ap_req)) [[unlikely]] return KrbStatus::OutOfMemory;
    const KrbStatus sent = send_kpasswd(realm.view(), identity.host, request, &reply);
    if (sent != KrbStatus::Ok) return sent;

    KpasswdReply r;
    if (!parse_kpasswd_reply(reply.view(), &r)) [[unlikely]] return KrbStatus::Malformed;
    KpasswdResult result;
    if (r.ap_rep.empty()) {
      // A KRB-ERROR: the result code and string in its e-data when the server put them there.
      KrbError e;
      if (!parse_krb_error(r.body, &e)) [[unlikely]] return KrbStatus::Malformed;
      if (!e.has_edata || !parse_kpasswd_result(e.edata, &result)) return from_error(e);
      error_code_ = e.error_code;
    } else {
      // The AP-REP (under the ticket's session key, usage 12) answers this authenticator; the KRB-PRIV is sealed with its subkey, else ours.
      EncryptedData rep_ed, priv_ed;
      EncApRepPart rep;
      plain.clear();
      if (!parse_ap_rep(r.ap_rep, &rep_ed) || rep_ed.etype != changepw.session_key.etype ||
          !decrypt(allocator_, changepw.session_key, usage::kApRepPart, rep_ed.cipher, &plain) || !parse_enc_ap_rep_part(plain.view(), &rep) ||
          rep.ctime != request.ctime || rep.cusec != request.usec) [[unlikely]]
        return KrbStatus::Malformed;
      Key reply_key = request.subkey;
      if (rep.has_subkey && !reply_key.set(rep.subkey_type, rep.subkey_value)) [[unlikely]] return KrbStatus::Malformed;
      secure_zero(plain.writable_view());
      plain.clear();
      EncKrbPrivPart priv;
      if (!parse_krb_priv(r.body, &priv_ed) || priv_ed.etype != reply_key.etype || !decrypt(allocator_, reply_key, usage::kKrbPriv, priv_ed.cipher, &plain) ||
          !parse_enc_krb_priv_part(plain.view(), &priv) || !parse_kpasswd_result(priv.user_data, &result)) [[unlikely]]
        return KrbStatus::Malformed;
    }
    outcome->answered = true;
    outcome->code = result.code;
    outcome->version = version;
    outcome->has_policy = result.has_policy;
    outcome->policy = result.policy;
    outcome->message.clear();
    if (!describe_kpasswd_result(result, &outcome->message)) [[unlikely]] return KrbStatus::OutOfMemory;
    if (result.code == kpasswd::kBadVersion && version == kpasswd::kVersionChange) continue;
    if (result.code != kpasswd::kSuccess) return KrbStatus::PasswordRejected;
    cache_.forget(key.view());   // (the tickets of the old password)
    return KrbStatus::Ok;
  }
  return KrbStatus::PasswordRejected;
}

}  // namespace network::kerberos
