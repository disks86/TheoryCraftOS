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
  }
  return "?";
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
  if (!out->session_key.set(part.key_type, part.key_value)) [[unlikely]] return false;
  out->client_name_type = reply.cname.type;
  out->endtime = part.endtime;
  out->flags = part.flags;
  return out->ticket.append(reply.ticket) && out->client_realm.assign(reply.crealm) && reply.cname.join(&out->client_name) && part.sname.join(&out->server) &&
         out->server_realm.assign(part.srealm);
}

}  // namespace

KrbStatus KerberosClient::as_exchange(String& realm, const PrincipalName& cname, StringView password, StringView host, Credential* tgt) {
  Key key;
  String salt(allocator_), krbtgt(allocator_);
  bool preauth = false, skew_retried = false;
  uint32_t realm_hops = 0;
  ByteBuffer body(allocator_), request(allocator_), reply(allocator_), pac(allocator_), ts(allocator_), enc_ts(allocator_), enc_ts_data(allocator_), plain(allocator_);
  if (!encode_pac_request(true, &pac)) [[unlikely]] return KrbStatus::OutOfMemory;
  for (uint32_t attempt = 0; attempt < 6; ++attempt) {
    if (!krbtgt.assign("krbtgt/") || !krbtgt.append(realm.view())) [[unlikely]] return KrbStatus::OutOfMemory;
    PrincipalName sname;
    if (!split_principal(name_type::kSrvInst, krbtgt.view(), &sname)) [[unlikely]] return KrbStatus::NoRealm;
    const uint32_t n = nonce();
    KdcRequestBody fields;
    fields.options = kdc_option::kForwardable | kdc_option::kRenewable | kdc_option::kCanonicalize | kdc_option::kRenewableOk;
    fields.cname = &cname;
    fields.realm = realm.view();
    fields.sname = &sname;
    fields.till = now() + kTicketLifetime;
    fields.nonce = n;
    fields.etypes = ArrayView<const int32_t>(kSupportedEtypes);
    PaData pa[2];
    uint32_t pa_count = 0;
    if (preauth) {
      // PA-ENC-TIMESTAMP: the time, encrypted with the password's key (usage 1).
      ts.clear();
      enc_ts.clear();
      enc_ts_data.clear();
      uint8_t usec_bytes[4] = {};
      (void)random_.fill(ByteView(usec_bytes));
      const uint32_t usec = ((uint32_t(usec_bytes[0]) << 16) | (uint32_t(usec_bytes[1]) << 8) | usec_bytes[2]) % 1000000;
      if (!encode_pa_enc_ts(now(), usec, &ts) || !encrypt(allocator_, key, usage::kPaEncTimestamp, ts.view(), random_, &enc_ts)) [[unlikely]] return KrbStatus::OutOfMemory;
      EncryptedData ed;
      ed.etype = key.etype;
      ed.cipher = enc_ts.view();
      if (!encode_encrypted_data(ed, &enc_ts_data)) [[unlikely]] return KrbStatus::OutOfMemory;
      pa[pa_count++] = PaData{padata::kEncTimestamp, enc_ts_data.view()};
    }
    pa[pa_count++] = PaData{padata::kPacRequest, pac.view()};
    body.clear();
    request.clear();
    if (!encode_kdc_req_body(fields, &body) || !encode_kdc_req(false, ArrayView<const PaData>(pa, pa_count), body.view(), &request)) [[unlikely]] return KrbStatus::OutOfMemory;
    const KrbStatus sent = send(realm.view(), host, request.view(), &reply);
    if (sent != KrbStatus::Ok) return sent;

    const int32_t type = message_type(reply.view());
    if (type == msg::kError) {
      KrbError e;
      if (!parse_krb_error(reply.view(), &e)) [[unlikely]] return KrbStatus::Malformed;
      if (e.error_code == err::kPreauthRequired && !preauth) {
        // The salt and the iteration count come with the error (METHOD-DATA in e-data).
        PaData items[16];
        uint32_t count = 0;
        if (!e.has_edata || !parse_method_data(e.edata, ArrayView<PaData>(items), &count)) [[unlikely]] return KrbStatus::Malformed;
        bool timestamp_offered = false;
        for (uint32_t i = 0; i < count && i < 16; ++i) timestamp_offered |= items[i].type == padata::kEncTimestamp;
        EtypeInfoEntry chosen;
        if (!timestamp_offered || !choose_etype(ArrayView<const PaData>(items, count < 16 ? count : 16), &chosen)) {
          error_code_ = e.error_code;
          return KrbStatus::NotSupported;   // (only PKINIT or FAST: smart cards and armored requests are not supported)
        }
        if (chosen.has_salt) {
          if (!salt.assign(chosen.salt)) [[unlikely]] return KrbStatus::OutOfMemory;
        } else if (!default_salt(realm.view(), cname, &salt)) [[unlikely]] {
          return KrbStatus::OutOfMemory;
        }
        if (!string_to_key(allocator_, chosen.etype, password, salt.view(), chosen.s2kparams, &key)) return KrbStatus::NotSupported;
        preauth = true;
        continue;
      }
      if (e.error_code == err::kSkew && !skew_retried) {
        // Correct the clock by the KDC's and try once more.
        skew_retried = true;
        const int64_t local = unix_now_ ? int64_t(unix_now_(context_)) : 0;
        cache_.set_clock_offset(int64_t(e.stime) - local);
        continue;
      }
      if (e.error_code == err::kWrongRealm && e.has_crealm && !e.crealm.empty() && realm_hops < 2 && !e.crealm.equals_ignore_case(realm.view())) {
        // A referral of the client's realm (RFC 6806 7): ask the realm the KDC names.
        ++realm_hops;
        if (!realm.assign(e.crealm)) [[unlikely]] return KrbStatus::OutOfMemory;
        preauth = false;
        key.wipe();
        continue;
      }
      return from_error(e);
    }
    if (type != msg::kAsRep) [[unlikely]] return KrbStatus::Malformed;
    KdcReply rep;
    if (!parse_kdc_rep(reply.view(), &rep)) [[unlikely]] return KrbStatus::Malformed;
    if (!key.valid() || key.etype != rep.enc_part.etype) {
      // No pre-authentication was asked for: the key for the reply's type, with the salt the reply names (or the default one).
      EtypeInfoEntry chosen;
      chosen.etype = rep.enc_part.etype;
      EtypeInfoEntry from_reply;
      if (choose_etype(ArrayView<const PaData>(rep.padata, rep.padata_count), &from_reply) && from_reply.etype == rep.enc_part.etype) chosen = from_reply;
      if (chosen.has_salt) {
        if (!salt.assign(chosen.salt)) [[unlikely]] return KrbStatus::OutOfMemory;
      } else if (!preauth && !default_salt(realm.view(), cname, &salt)) [[unlikely]] {
        return KrbStatus::OutOfMemory;
      }
      if (!string_to_key(allocator_, chosen.etype, password, salt.view(), chosen.s2kparams, &key)) return KrbStatus::NotSupported;
    }
    plain.clear();
    if (!decrypt(allocator_, key, usage::kAsRep, rep.enc_part.cipher, &plain)) return KrbStatus::WrongPassword;
    EncKdcRepPart part;
    const bool parsed = parse_enc_kdc_rep_part(plain.view(), &part);
    bool ok = parsed && part.nonce == n && part.sname.count == 2 && part.sname.components[0] == "krbtgt";
    ok = ok && set_credential(rep, part, tgt);
    secure_zero(plain.writable_view());
    key.wipe();
    if (!parsed || !ok) [[unlikely]] return KrbStatus::Malformed;
    return KrbStatus::Ok;
  }
  return KrbStatus::KdcError;
}

KrbStatus KerberosClient::tgs_exchange(const Credential& tgt, const PrincipalName& sname, StringView host, Credential* out, bool* referral) {
  *referral = false;
  // The realm the TGT is for: its server is krbtgt/REALM.
  PrincipalName tgs;
  if (!split_principal(name_type::kSrvInst, tgt.server.view(), &tgs) || tgs.count != 2 || tgs.components[0] != "krbtgt") [[unlikely]] return KrbStatus::Malformed;
  const StringView realm = tgs.components[1];
  PrincipalName cname;
  if (!split_principal(tgt.client_name_type == name_type::kEnterprise ? name_type::kEnterprise : tgt.client_name_type, tgt.client_name.view(), &cname)) [[unlikely]]
    return KrbStatus::Malformed;
  ByteBuffer body(allocator_), authenticator(allocator_), sealed(allocator_), ap_req(allocator_), request(allocator_), reply(allocator_), plain(allocator_);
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
    uint8_t usec_bytes[4] = {};
    (void)random_.fill(ByteView(usec_bytes));
    AuthenticatorFields a;
    a.crealm = tgt.client_realm.view();
    a.cname = &cname;
    a.checksum_type = sum_type;
    a.checksum = ConstByteView(sum).first(checksum_size(sum_type));
    a.cusec = ((uint32_t(usec_bytes[0]) << 16) | (uint32_t(usec_bytes[1]) << 8) | usec_bytes[2]) % 1000000;
    a.ctime = now();
    authenticator.clear();
    sealed.clear();
    ap_req.clear();
    request.clear();
    if (!encode_authenticator(a, &authenticator) || !encrypt(allocator_, tgt.session_key, usage::kTgsReqAuthenticator, authenticator.view(), random_, &sealed)) [[unlikely]]
      return KrbStatus::OutOfMemory;
    EncryptedData ed;
    ed.etype = tgt.session_key.etype;
    ed.cipher = sealed.view();
    if (!encode_ap_req(0, tgt.ticket.view(), ed, &ap_req)) [[unlikely]] return KrbStatus::OutOfMemory;
    const PaData pa[1] = {PaData{padata::kTgsReq, ap_req.view()}};
    if (!encode_kdc_req(true, ArrayView<const PaData>(pa), body.view(), &request)) [[unlikely]] return KrbStatus::OutOfMemory;
    const KrbStatus sent = send(realm, host, request.view(), &reply);
    if (sent != KrbStatus::Ok) return sent;
    const int32_t type = message_type(reply.view());
    if (type == msg::kError) {
      KrbError e;
      if (!parse_krb_error(reply.view(), &e)) [[unlikely]] return KrbStatus::Malformed;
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
    plain.clear();
    if (rep.enc_part.etype != tgt.session_key.etype || !decrypt(allocator_, tgt.session_key, usage::kTgsRepSessionKey, rep.enc_part.cipher, &plain)) [[unlikely]]
      return KrbStatus::Malformed;
    EncKdcRepPart part;
    const bool ok = parse_enc_kdc_rep_part(plain.view(), &part) && part.nonce == n && set_credential(rep, part, out);
    // A referral: a TGT for another realm instead of the ticket asked for. (Read before the plaintext the names point into is wiped.)
    const bool asked_tgs = sname.count == 2 && sname.components[0] == "krbtgt";
    const bool to_tgs = ok && part.sname.count == 2 && part.sname.components[0] == "krbtgt";
    const bool to_itself = to_tgs && part.sname.components[1].equals_ignore_case(realm);
    secure_zero(plain.writable_view());
    if (!ok) [[unlikely]] return KrbStatus::Malformed;
    if (!asked_tgs && to_tgs) {
      if (to_itself) [[unlikely]] return KrbStatus::Malformed;   // (a referral to itself would loop)
      *referral = true;
    }
    return KrbStatus::Ok;
  }
  return KrbStatus::ClockSkew;
}

KrbStatus KerberosClient::get_ticket(const KerberosIdentity& identity, StringView service, Credential* out) {
  error_code_ = 0;
  ntstatus_ = 0;
  ParsedIdentity parsed;
  if (!parse_identity(identity, &parsed)) return KrbStatus::NoRealm;
  String realm(allocator_), key(allocator_);
  if (!assign_case(&realm, parsed.realm_text, true)) [[unlikely]] return KrbStatus::OutOfMemory;
  // The cache knows the user by what was typed.
  if (!key.assign(identity.user) || !key.append("|") || !key.append(identity.domain)) [[unlikely]] return KrbStatus::OutOfMemory;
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
    const KrbStatus s = as_exchange(realm, cname, identity.password, identity.host, &tgt);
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
    if (!tgt.assign(got)) [[unlikely]] return KrbStatus::OutOfMemory;
  }
  return KrbStatus::KdcError;
}

}  // namespace network::kerberos
