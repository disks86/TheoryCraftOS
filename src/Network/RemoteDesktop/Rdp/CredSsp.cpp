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

#include "Network/RemoteDesktop/Rdp/CredSsp.hpp"
#include "Crypto/Crypto.hpp"
#include "Network/Kerberos/Gss.hpp"
#include "Utility/ByteStream.hpp"
#include "Utility/Utf16.hpp"

namespace network::remote::rdp {

namespace {

// --- DER, as much as TSRequest needs (MS-CSSP 2.2.1) ---

bool put_length(ByteBuffer* out, uint64_t length) {
  if (length < 0x80) return out->put8(static_cast<uint8_t>(length));
  uint8_t bytes = length <= 0xFF ? 1 : length <= 0xFFFF ? 2 : length <= 0xFFFFFF ? 3 : 4;
  if (length > 0xFFFFFFFFu) [[unlikely]] return false;
  if (!out->put8(static_cast<uint8_t>(0x80 | bytes))) [[unlikely]] return false;
  for (int i = bytes - 1; i >= 0; --i)
    if (!out->put8(static_cast<uint8_t>(length >> (8 * i)))) [[unlikely]] return false;
  return true;
}

bool put_tlv(ByteBuffer* out, uint8_t tag, ConstByteView content) { return out->put8(tag) && put_length(out, content.size()) && out->append(content); }

// A non-negative INTEGER (the smallest two's-complement encoding).
bool put_integer(ByteBuffer* out, uint32_t value) {
  uint8_t bytes[5];
  uint32_t n = 0;
  for (int shift = 24; shift >= 0; shift -= 8) {
    const uint8_t b = static_cast<uint8_t>(value >> shift);
    if (n == 0 && b == 0 && shift > 0) continue;
    if (n == 0 && (b & 0x80)) bytes[n++] = 0;
    bytes[n++] = b;
  }
  return put_tlv(out, 0x02, ConstByteView(bytes, n));
}

// [n] EXPLICIT around what `inner` holds.
bool put_explicit(ByteBuffer* out, uint8_t n, ConstByteView inner) { return put_tlv(out, static_cast<uint8_t>(0xA0 | n), inner); }

// One TLV: its tag and contents; false if `in` does not hold one wholly.
bool get_tlv(ByteReader& in, uint8_t* tag, ConstByteView* content) {
  *tag = in.u8();
  const uint8_t first = in.u8();
  if (!in.ok()) [[unlikely]] return false;
  uint64_t length = first;
  if (first & 0x80) {
    const uint32_t bytes = first & 0x7F;
    if (bytes == 0 || bytes > 4) [[unlikely]] return false;   // (indefinite lengths are not DER)
    length = 0;
    for (uint32_t i = 0; i < bytes; ++i) length = (length << 8) | in.u8();
  }
  if (!in.ok() || length > in.remaining()) [[unlikely]] return false;
  *content = in.take(length);
  return in.ok();
}

// An INTEGER of at most 5 bytes as its low 32 bits (an NTSTATUS may come as a negative number or with a leading zero).
bool get_integer(ConstByteView tlv_inner, uint32_t* out) {
  ByteReader in(tlv_inner);
  uint8_t tag;
  ConstByteView content;
  if (!get_tlv(in, &tag, &content) || tag != 0x02 || content.empty() || content.size() > 5) [[unlikely]] return false;
  uint64_t value = (content[0] & 0x80) ? ~uint64_t{0} : 0;
  for (uint8_t b : content) value = (value << 8) | b;
  *out = static_cast<uint32_t>(value);
  return true;
}

bool get_octets(ConstByteView tlv_inner, ConstByteView* out) {
  ByteReader in(tlv_inner);
  uint8_t tag;
  return get_tlv(in, &tag, out) && tag == 0x04 && in.at_end();
}

struct TsRequest {
  uint32_t version = 0;
  bool has_version = false, has_error = false;
  uint32_t error_code = 0;
  ConstByteView nego_token, auth_info, pub_key_auth, client_nonce;
};

bool parse_ts_request(ConstByteView data, TsRequest* out) {
  ByteReader whole(data);
  uint8_t tag;
  ConstByteView body;
  if (!get_tlv(whole, &tag, &body) || tag != 0x30) [[unlikely]] return false;
  ByteReader in(body);
  while (!in.at_end()) {
    ConstByteView inner;
    if (!get_tlv(in, &tag, &inner)) [[unlikely]] return false;
    switch (tag) {
      case 0xA0:
        if (!get_integer(inner, &out->version)) [[unlikely]] return false;
        out->has_version = true;
        break;
      case 0xA1: {   // NegoData: SEQUENCE OF SEQUENCE { [0] OCTET STRING }; the first token is the one
        ByteReader nego(inner);
        ConstByteView items, item, token;
        if (!get_tlv(nego, &tag, &items) || tag != 0x30) [[unlikely]] return false;
        ByteReader list(items);
        if (!get_tlv(list, &tag, &item) || tag != 0x30) [[unlikely]] return false;
        ByteReader fields(item);
        if (!get_tlv(fields, &tag, &token) || tag != 0xA0 || !get_octets(token, &out->nego_token)) [[unlikely]] return false;
        break;
      }
      case 0xA2:
        if (!get_octets(inner, &out->auth_info)) [[unlikely]] return false;
        break;
      case 0xA3:
        if (!get_octets(inner, &out->pub_key_auth)) [[unlikely]] return false;
        break;
      case 0xA4:
        if (!get_integer(inner, &out->error_code)) [[unlikely]] return false;
        out->has_error = true;
        break;
      case 0xA5:
        if (!get_octets(inner, &out->client_nonce)) [[unlikely]] return false;
        break;
      default: break;   // (a later version's field)
    }
  }
  return out->has_version && whole.at_end();
}

// The NTSTATUS codes that mean the user's name or password was not accepted (or the account may not sign in now).
bool is_logon_failure(uint32_t status) {
  switch (status) {
    case 0xC000006D:   // STATUS_LOGON_FAILURE
    case 0xC000006A:   // STATUS_WRONG_PASSWORD
    case 0xC0000064:   // STATUS_NO_SUCH_USER
    case 0xC000006E:   // STATUS_ACCOUNT_RESTRICTION
    case 0xC000006F:   // STATUS_INVALID_LOGON_HOURS
    case 0xC0000070:   // STATUS_INVALID_WORKSTATION
    case 0xC0000071:   // STATUS_PASSWORD_EXPIRED
    case 0xC0000072:   // STATUS_ACCOUNT_DISABLED
    case 0xC0000193:   // STATUS_ACCOUNT_EXPIRED
    case 0xC0000224:   // STATUS_PASSWORD_MUST_CHANGE
    case 0xC0000234:   // STATUS_ACCOUNT_LOCKED_OUT
    case 0xC000015B:   // STATUS_LOGON_TYPE_NOT_GRANTED
    case 0xC0000413:   // STATUS_AUTHENTICATION_FIREWALL_FAILED
    case 0x8009030C:   // SEC_E_LOGON_DENIED (as some servers report it)
      return true;
    default: return false;
  }
}

constexpr char kClientMagic[] = "CredSSP Client-To-Server Binding Hash";
constexpr char kServerMagic[] = "CredSSP Server-To-Client Binding Hash";

void binding_hash(const char* magic, uint64_t magic_length, const uint8_t nonce[32], ConstByteView key, uint8_t out[32]) {
  crypto::Hasher sha(crypto::HashKind::Sha256);
  sha.update(ConstByteView(reinterpret_cast<const uint8_t*>(magic), magic_length + 1));   // (with its terminating zero)
  sha.update(ConstByteView(nonce, 32));
  sha.update(key);
  sha.finish(out);
}

void secure_zero(uint8_t* p, uint64_t n) {
  for (uint64_t i = 0; i < n; ++i) __atomic_store_n(&p[i], uint8_t{0}, __ATOMIC_RELAXED);
}

}  // namespace

struct CredSspClient::State {
  State(allocators::IAllocator& allocator, crypto::IRandom& random)
      : ntlm(allocator), user(allocator), domain(allocator), password(allocator), workstation(allocator), public_key(allocator), host(allocator),
        mech_list(allocator), gss(allocator, random) {}
  ~State() {
    password.wipe();
    secure_zero(nonce, sizeof nonce);
  }
  enum class Step : uint8_t { WaitChallenge, SpnegoWaitResponse, SpnegoWaitChallenge, WaitPublicKey, Done, Failed };
  NtlmClient ntlm;
  String user, domain, password, workstation;
  ByteBuffer public_key;
  String host;
  ByteBuffer mech_list;              // SPNEGO: the MechTypeList's DER, which the mechListMIC covers
  kerberos::GssKerberosInitiator gss;
  uint8_t nonce[32] = {};
  Step step = Step::WaitChallenge;
  bool version_known = false;
  bool spnego = false;               // the negoTokens are SPNEGO tokens
  bool kerberos = false;             // the messages are protected by the Kerberos context (else NTLM's)
  bool expect_server_mic = false;    // SPNEGO with NTLM (not the first mechanism offered): the server must send mechListMIC
  NtlmCredentials credentials() const {
    NtlmCredentials c;
    c.user = user.view();
    c.domain = domain.view();
    c.password = password.view();
    return c;
  }
};

CredSspClient::CredSspClient(allocators::IAllocator& allocator, crypto::IRandom& random, uint64_t (*filetime)(void* context), void* context)
    : allocator_(allocator), random_(random), filetime_(filetime), context_(context) {}

CredSspClient::~CredSspClient() = default;

CredSspResult CredSspClient::failed(CredSspError error) {
  error_ = error;
  if (state_) state_->step = State::Step::Failed;
  return CredSspResult::Failed;
}

void CredSspClient::set_kerberos(kerberos::IKdcTransport* transport, kerberos::TicketCache* cache, StringView host, uint64_t (*unix_now)(void*), void* context) {
  kdc_ = transport;
  tickets_ = cache;
  kerberos_host_ = host;
  unix_now_ = unix_now;
  unix_context_ = context;
}

namespace {

// A TSRequest with the fields given (empty ones are left out).
bool build_ts_request(ByteBuffer* out, uint32_t version, ConstByteView nego_token, ConstByteView auth_info, ConstByteView pub_key_auth, ConstByteView client_nonce,
                      allocators::IAllocator& allocator) {
  ByteBuffer body(allocator), scratch(allocator), field(allocator);
  bool ok = put_integer(&scratch, version) && put_explicit(&body, 0, scratch.view());
  if (ok && !nego_token.empty()) {
    ByteBuffer token(allocator), item(allocator), list(allocator);
    scratch.clear();
    ok = put_tlv(&scratch, 0x04, nego_token) && put_explicit(&token, 0, scratch.view()) && put_tlv(&item, 0x30, token.view()) && put_tlv(&list, 0x30, item.view()) &&
         put_explicit(&body, 1, list.view());
  }
  auto octets = [&](uint8_t n, ConstByteView value) {
    if (!ok || value.empty()) return;
    field.clear();
    ok = put_tlv(&field, 0x04, value) && put_explicit(&body, n, field.view());
  };
  octets(2, auth_info);
  octets(3, pub_key_auth);
  octets(5, client_nonce);
  ok = ok && put_tlv(out, 0x30, body.view());
  return ok;
}

bool is_address(StringView host) {
  if (host.empty() || host[0] == '[' || host.contains(':')) return true;
  for (char c : host)
    if (!((c >= '0' && c <= '9') || c == '.')) return false;
  return true;
}

// The NTSTATUS that stands for a Kerberos refusal when the KDC gave none.
uint32_t kerberos_ntstatus(kerberos::KrbStatus status, uint32_t from_kdc) {
  if (from_kdc) return from_kdc;
  switch (status) {
    case kerberos::KrbStatus::PasswordExpired: return 0xC0000071;     // STATUS_PASSWORD_EXPIRED
    case kerberos::KrbStatus::AccountRestricted: return 0xC000006E;   // STATUS_ACCOUNT_RESTRICTION
    default: return 0xC000006D;                                        // STATUS_LOGON_FAILURE
  }
}

}  // namespace

bool CredSspClient::start_kerberos(StringView user, StringView domain, StringView password, ByteBuffer* token, bool* fall_back) {
  State& s = *state_;
  *fall_back = true;
  StringView host = s.host.view();
  if (host.ends_with('.')) host = host.without_suffix(1);
  if (is_address(host)) return false;   // (a server given by its address has no service principal name to ask for)
  kerberos::KerberosIdentity identity{user, domain, password, host};
  kerberos::KerberosClient::ParsedIdentity parsed;
  if (!kerberos::KerberosClient::parse_identity(identity, &parsed)) {
    kerberos_status_ = kerberos::KrbStatus::NoRealm;
    return false;
  }
  String service(allocator_);
  if (!service.assign("TERMSRV/") || !service.append(host)) [[unlikely]] {
    *fall_back = false;
    error_ = CredSspError::OutOfMemory;
    return false;
  }
  kerberos::KerberosClient client(allocator_, *kdc_, random_, *tickets_, unix_now_, unix_context_);
  kerberos::Credential ticket(allocator_);
  kerberos_status_ = client.get_ticket(identity, service.view(), &ticket);
  kerberos_error_ = client.error_code();
  switch (kerberos_status_) {
    case kerberos::KrbStatus::Ok: break;
    case kerberos::KrbStatus::WrongPassword:
    case kerberos::KrbStatus::UnknownClient:
    case kerberos::KrbStatus::AccountRestricted:
    case kerberos::KrbStatus::PasswordExpired:
      // The domain refused the user. When the realm was only guessed from the server's name the user may be one of the server's own
      // accounts: NTLM then asks the server itself.
      if (parsed.from_host) return false;
      *fall_back = false;
      status_ = kerberos_ntstatus(kerberos_status_, client.ntstatus());
      error_ = is_logon_failure(status_) ? CredSspError::LogonFailed : CredSspError::ServerError;
      return false;
    case kerberos::KrbStatus::OutOfMemory:
      *fall_back = false;
      error_ = CredSspError::OutOfMemory;
      return false;
    default: return false;   // no KDC, the server unknown to it, nothing in common: NTLM
  }
  ByteBuffer ap_req(allocator_);
  const uint32_t flags = kerberos::gss_flag::kMutual | kerberos::gss_flag::kSequence | kerberos::gss_flag::kConfidentiality | kerberos::gss_flag::kIntegrity;
  const ConstByteView mechanisms[3] = {ConstByteView(kerberos::kOidMsKrb5), ConstByteView(kerberos::kOidKrb5), ConstByteView(kerberos::kOidNtlm)};
  s.mech_list.clear();
  if (!s.gss.init(ticket, client.now(), flags, &ap_req) ||
      !kerberos::encode_neg_token_init(ArrayView<const ConstByteView>(mechanisms), ap_req.view(), token, &s.mech_list)) [[unlikely]] {
    *fall_back = false;
    error_ = CredSspError::OutOfMemory;
    return false;
  }
  return true;
}

bool CredSspClient::start(const NtlmCredentials& credentials, StringView workstation, ConstByteView server_public_key, ByteBuffer* out) {
  state_ = UniquePointer<State>::make(allocator_, allocator_, random_);
  if (!state_) [[unlikely]] return false;
  error_ = CredSspError::None;
  status_ = 0;
  version_ = kVersion;
  mechanism_ = CredSspMechanism::None;
  kerberos_status_ = kerberos::KrbStatus::Ok;
  kerberos_error_ = 0;
  State& s = *state_;
  // "DOMAIN\user" with no domain of its own is split, as Windows' own client does; "user@domain" (a UPN) stays whole with an empty domain,
  // which NTLM and the server's logon accept as it is.
  StringView user = credentials.user, domain = credentials.domain;
  const uint64_t slash = user.find('\\');
  if (domain.empty() && slash != StringView::npos) {
    domain = user.first(slash);
    user = user.substr(slash + 1);
  }
  if (!s.user.assign(user) || !s.domain.assign(domain) || !s.password.assign(credentials.password) || !s.workstation.assign(workstation) ||
      !s.public_key.append(server_public_key) || !s.host.assign(kerberos_host_)) [[unlikely]]
    return false;
  s.ntlm.set_confidentiality(true);
  if (kdc_ && tickets_ && !credentials.anonymous()) {
    ByteBuffer token(allocator_);
    bool fall_back = false;
    if (start_kerberos(credentials.user, credentials.domain, credentials.password, &token, &fall_back)) {
      s.spnego = s.kerberos = true;
      s.step = State::Step::SpnegoWaitResponse;
      mechanism_ = CredSspMechanism::SpnegoKerberos;
      return build_ts_request(out, kVersion, token.view(), {}, {}, {}, allocator_);
    }
    if (!fall_back) return false;
  }
  mechanism_ = CredSspMechanism::Ntlm;
  ByteBuffer negotiate(allocator_);
  return s.ntlm.negotiate(&negotiate) && build_ts_request(out, kVersion, negotiate.view(), {}, {}, {}, allocator_);
}

// pubKeyAuth (the TLS key, or for version 5 and later its hash with the client nonce) protected by the context, sent with `nego_token` (the
// last NTLM or SPNEGO token, may be empty).
CredSspResult CredSspClient::send_binding(ConstByteView nego_token, ByteBuffer* out) {
  State& s = *state_;
  ByteBuffer binding(allocator_);
  bool ok;
  uint8_t hash[32];
  ConstByteView proof = s.public_key.view();
  if (version_ >= 5) {
    if (!random_.fill(ByteView(s.nonce, 32))) [[unlikely]] return failed(CredSspError::OutOfMemory);
    binding_hash(kClientMagic, sizeof kClientMagic - 1, s.nonce, s.public_key.view(), hash);
    proof = ConstByteView(hash, 32);
  }
  if (s.kerberos) {
    ok = s.gss.security().wrap(allocator_, random_, proof, true, &binding);
  } else {
    NtlmSecurity* security = s.ntlm.security();
    ok = security && security->seal(proof, &binding);
  }
  if (!ok) [[unlikely]] return failed(CredSspError::OutOfMemory);
  if (!build_ts_request(out, version_, nego_token, {}, binding.view(), version_ >= 5 ? ConstByteView(s.nonce, 32) : ConstByteView(), allocator_)) [[unlikely]]
    return failed(CredSspError::OutOfMemory);
  s.step = State::Step::WaitPublicKey;
  return CredSspResult::Continue;
}

CredSspResult CredSspClient::spnego_response(ConstByteView nego_token, ByteBuffer* out) {
  State& s = *state_;
  kerberos::NegTokenResp r;
  if (nego_token.empty() || !kerberos::parse_neg_token_resp(nego_token, &r)) [[unlikely]] return failed(CredSspError::Malformed);
  if (r.has_state && r.state == kerberos::neg_state::kReject) return failed(CredSspError::Kerberos);
  ConstByteView challenge;
  if (s.step == State::Step::SpnegoWaitResponse) {
    const ConstByteView mech = r.supported_mech;
    if (mech.equals(ConstByteView(kerberos::kOidMsKrb5)) || mech.equals(ConstByteView(kerberos::kOidKrb5))) {
      // The AP-REP (mutual authentication); then the mechListMIC where the server sent one or asks for one.
      if (r.response_token.empty() || s.gss.step(r.response_token) != kerberos::GssStatus::Complete) {
        kerberos_error_ = s.gss.error_code();
        return failed(CredSspError::Kerberos);
      }
      if (!r.mic.empty() && !s.gss.security().verify_mic(allocator_, s.mech_list.view(), r.mic)) return failed(CredSspError::Kerberos);
      const bool send_mic = !r.mic.empty() || (r.has_state && r.state == kerberos::neg_state::kRequestMic);
      ByteBuffer mic(allocator_), resp(allocator_);
      if (send_mic && (!s.gss.security().get_mic(allocator_, s.mech_list.view(), &mic) || !kerberos::encode_neg_token_resp(-1, {}, {}, mic.view(), &resp))) [[unlikely]]
        return failed(CredSspError::OutOfMemory);
      return send_binding(resp.view(), out);
    }
    if (!mech.equals(ConstByteView(kerberos::kOidNtlm))) return failed(CredSspError::Kerberos);
    // The server chose NTLM (it could not use the ticket): NTLM inside SPNEGO.
    s.kerberos = false;
    s.expect_server_mic = true;
    mechanism_ = CredSspMechanism::SpnegoNtlm;
    if (r.response_token.empty()) {
      ByteBuffer negotiate(allocator_), resp(allocator_);
      if (!s.ntlm.negotiate(&negotiate) || !kerberos::encode_neg_token_resp(-1, {}, negotiate.view(), {}, &resp) ||
          !build_ts_request(out, version_, resp.view(), {}, {}, {}, allocator_)) [[unlikely]]
        return failed(CredSspError::OutOfMemory);
      s.step = State::Step::SpnegoWaitChallenge;
      return CredSspResult::Continue;
    }
    challenge = r.response_token;   // (a CHALLENGE_MESSAGE without a NEGOTIATE_MESSAGE before it)
  } else {
    if (r.response_token.empty()) [[unlikely]] return failed(CredSspError::Malformed);
    challenge = r.response_token;
  }
  ByteBuffer authenticate(allocator_), mic(allocator_), resp(allocator_);
  const uint64_t now = filetime_ ? filetime_(context_) : 0;
  if (!s.ntlm.authenticate(challenge, s.credentials(), s.workstation.view(), now, random_, &authenticate)) return failed(CredSspError::Ntlm);
  NtlmSecurity* security = s.ntlm.security();
  if (!security) return failed(CredSspError::Ntlm);
  if (!security->sign(s.mech_list.view(), &mic) || !kerberos::encode_neg_token_resp(-1, {}, authenticate.view(), mic.view(), &resp)) [[unlikely]]
    return failed(CredSspError::OutOfMemory);
  return send_binding(resp.view(), out);
}

CredSspResult CredSspClient::receive(ConstByteView ts_request, ByteBuffer* out) {
  if (!state_ || state_->step == State::Step::Done || state_->step == State::Step::Failed) [[unlikely]] return failed(CredSspError::Malformed);
  State& s = *state_;
  TsRequest request;
  if (!parse_ts_request(ts_request, &request)) [[unlikely]] return failed(CredSspError::Malformed);
  if (request.has_error) {
    status_ = request.error_code;
    return failed(is_logon_failure(request.error_code) ? CredSspError::LogonFailed : CredSspError::ServerError);
  }
  if (!s.version_known) {
    if (request.version == 0) [[unlikely]] return failed(CredSspError::Malformed);
    version_ = request.version < kVersion ? request.version : kVersion;
    s.version_known = true;
  }

  if (s.step == State::Step::SpnegoWaitResponse || s.step == State::Step::SpnegoWaitChallenge) return spnego_response(request.nego_token, out);

  if (s.step == State::Step::WaitChallenge) {
    if (request.nego_token.empty()) [[unlikely]] return failed(CredSspError::Malformed);
    ByteBuffer authenticate(allocator_);
    const uint64_t now = filetime_ ? filetime_(context_) : 0;
    if (!s.ntlm.authenticate(request.nego_token, s.credentials(), s.workstation.view(), now, random_, &authenticate)) return failed(CredSspError::Ntlm);
    if (!s.ntlm.security()) return failed(CredSspError::Ntlm);   // (the server would not seal: CredSSP cannot hand over the password then)
    return send_binding(authenticate.view(), out);
  }

  // The server's proof that it holds the TLS key (and that nobody in between does), then the credentials. With SPNEGO its last token comes
  // along: the mechListMIC, checked before anything else it protects.
  if (s.spnego && !request.nego_token.empty()) {
    kerberos::NegTokenResp r;
    if (!kerberos::parse_neg_token_resp(request.nego_token, &r)) [[unlikely]] return failed(CredSspError::Malformed);
    if (r.has_state && r.state == kerberos::neg_state::kReject) return failed(CredSspError::Kerberos);
    if (!r.mic.empty()) {
      bool ok;
      if (s.kerberos) {
        ok = s.gss.security().verify_mic(allocator_, s.mech_list.view(), r.mic);
      } else {
        NtlmSecurity* security = s.ntlm.security();
        ok = security && security->verify(s.mech_list.view(), r.mic);
      }
      if (!ok) return failed(CredSspError::Kerberos);
      s.expect_server_mic = false;
    }
  }
  if (s.expect_server_mic) return failed(CredSspError::Kerberos);   // (RFC 4178 5: without it the choice of NTLM could have been forced)
  if (request.pub_key_auth.empty()) [[unlikely]] return failed(CredSspError::Malformed);
  ByteBuffer proof(allocator_);
  bool unsealed;
  NtlmSecurity* security = s.kerberos ? nullptr : s.ntlm.security();
  if (s.kerberos) unsealed = s.gss.security().unwrap(allocator_, request.pub_key_auth, &proof);
  else unsealed = security && security->unseal(request.pub_key_auth, &proof);
  if (!unsealed) return failed(CredSspError::BadServerKey);
  bool match;
  if (version_ >= 5) {
    uint8_t expected[32];
    binding_hash(kServerMagic, sizeof kServerMagic - 1, s.nonce, s.public_key.view(), expected);
    match = proof.size() == 32 && crypto::equal_constant_time(expected, proof.view().data(), 32);
  } else {   // the key with its first byte plus one
    ConstByteView key = s.public_key.view();
    match = proof.size() == key.size() && !key.empty() && proof.view()[0] == static_cast<uint8_t>(key[0] + 1) &&
            (key.size() == 1 || crypto::equal_constant_time(key.data() + 1, proof.view().data() + 1, static_cast<uint32_t>(key.size() - 1)));
  }
  if (!match) return failed(CredSspError::BadServerKey);

  // TSCredentials { credType 1 (password), credentials: TSPasswordCreds { domainName, userName, password } as UTF-16LE }.
  ByteBuffer domain(allocator_), user(allocator_), password(allocator_), fields(allocator_), field(allocator_), creds(allocator_), outer(allocator_), scratch(allocator_);
  bool ok = util::append_utf16le(&domain, s.domain.view()) && util::append_utf16le(&user, s.user.view()) && util::append_utf16le(&password, s.password.view());
  ok = ok && put_tlv(&field, 0x04, domain.view()) && put_explicit(&fields, 0, field.view());
  field.clear();
  ok = ok && put_tlv(&field, 0x04, user.view()) && put_explicit(&fields, 1, field.view());
  field.clear();
  ok = ok && put_tlv(&field, 0x04, password.view()) && put_explicit(&fields, 2, field.view());
  ok = ok && put_tlv(&creds, 0x30, fields.view());
  ok = ok && put_integer(&scratch, 1) && put_explicit(&outer, 0, scratch.view());
  field.clear();
  ok = ok && put_tlv(&field, 0x04, creds.view()) && put_explicit(&outer, 1, field.view());
  ByteBuffer ts_credentials(allocator_), sealed(allocator_);
  ok = ok && put_tlv(&ts_credentials, 0x30, outer.view());
  if (ok) ok = s.kerberos ? s.gss.security().wrap(allocator_, random_, ts_credentials.view(), true, &sealed) : security->seal(ts_credentials.view(), &sealed);
  ok = ok && build_ts_request(out, version_, {}, sealed.view(), {}, {}, allocator_);
  // (the password's copies: plain in these buffers, sealed in `sealed` and `out`)
  auto scrub = [](ByteBuffer& b) { secure_zero(b.writable_view().data(), b.size()); };
  scrub(password);
  scrub(field);
  scrub(fields);
  scrub(creds);
  scrub(outer);
  scrub(ts_credentials);
  if (!ok) [[unlikely]] return failed(CredSspError::OutOfMemory);
  s.password.wipe();
  s.step = State::Step::Done;
  return CredSspResult::Done;
}


uint64_t CredSspClient::tsrequest_size(ConstByteView prefix) {
  if (prefix.size() < 2) return 0;
  if (prefix[0] != 0x30) return ~uint64_t{0};
  const uint8_t first = prefix[1];
  uint64_t length, header;
  if (!(first & 0x80)) {
    length = first;
    header = 2;
  } else {
    const uint32_t bytes = first & 0x7F;
    if (bytes == 0 || bytes > 4) return ~uint64_t{0};
    if (prefix.size() < 2 + bytes) return 0;
    length = 0;
    for (uint32_t i = 0; i < bytes; ++i) length = (length << 8) | prefix[2 + i];
    header = 2 + bytes;
  }
  if (length > kMaxTsRequest) return ~uint64_t{0};
  return header + length;
}

ConstByteView CredSspClient::subject_public_key(ConstByteView certificate) {
  // Certificate ::= SEQUENCE { tbsCertificate SEQUENCE { [0] version OPTIONAL, serialNumber, signature, issuer, validity, subject,
  //                            subjectPublicKeyInfo SEQUENCE { algorithm, subjectPublicKey BIT STRING }, ... }, ... }
  ByteReader whole(certificate);
  uint8_t tag;
  ConstByteView cert, tbs, item;
  if (!get_tlv(whole, &tag, &cert) || tag != 0x30) return {};
  ByteReader c(cert);
  if (!get_tlv(c, &tag, &tbs) || tag != 0x30) return {};
  ByteReader t(tbs);
  if (!get_tlv(t, &tag, &item)) return {};
  if (tag == 0xA0 && !get_tlv(t, &tag, &item)) return {};   // (the version, then the serial number)
  for (int i = 0; i < 4; ++i)                               // signature, issuer, validity, subject
    if (!get_tlv(t, &tag, &item)) return {};
  ConstByteView spki, algorithm, key;
  if (!get_tlv(t, &tag, &spki) || tag != 0x30) return {};
  ByteReader k(spki);
  if (!get_tlv(k, &tag, &algorithm) || tag != 0x30 || !get_tlv(k, &tag, &key) || tag != 0x03 || key.empty() || key[0] != 0) return {};
  return key.subview(1);
}

}  // namespace network::remote::rdp
