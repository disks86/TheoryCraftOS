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

#include "Database/SqlServer/WindowsSignIn.hpp"

namespace database::sqlserver {

using namespace network::kerberos;

namespace {

constexpr const char* kWorkstation = "THEORYCRAFTOS";

DbStatus fail(DbError* error, DbStatus status, StringView text) {
  error->set(status, text);
  return status;
}
DbStatus no_memory(DbError* error) { return fail(error, DbStatus::OutOfMemory, "out of memory"); }

bool is_address(StringView host) {
  if (host.empty() || host[0] == '[' || host.contains(':')) return true;
  for (const char c : host)
    if (static_cast<uint32_t>(c - '0') > 9 && c != '.') return false;
  return true;
}

char lower(char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : c; }

// Why the domain refuses the user, or nullptr when it is something that NTLM may get around.
const char* refusal(KrbStatus status) {
  switch (status) {
    case KrbStatus::WrongPassword: return "the Windows domain refused the password";
    case KrbStatus::UnknownClient: return "the Windows domain does not know this user";
    case KrbStatus::AccountRestricted: return "the Windows account is locked, disabled, expired or may not sign in now";
    case KrbStatus::PasswordExpired: return "the password of the Windows account has expired and must be changed";
    default: return nullptr;
  }
}

}  // namespace

uint64_t WindowsSignIn::unix_now(void* self) {
  const WindowsServices& s = static_cast<WindowsSignIn*>(self)->services_;
  constexpr uint64_t kEpoch = 11644473600ull;   // 1970 in seconds since 1601
  const uint64_t seconds = s.filetime ? s.filetime(s.context) / 10000000ull : 0;
  return seconds > kEpoch ? seconds - kEpoch : 0;
}

network::NtlmCredentials WindowsSignIn::credentials() const {
  network::NtlmCredentials c;
  c.user = user_.view();
  c.domain = domain_.view();
  c.password = password_.view();
  return c;
}

bool WindowsSignIn::set_service(StringView host, uint16_t port) {
  return service_.assign("MSSQLSvc/") && service_.append(host) && (port == 0 || (service_.push_back(':') && service_.append_uint(port)));
}

DbStatus WindowsSignIn::start(StringView user, StringView password, StringView host, uint16_t port, ConstByteView tls_unique, ByteBuffer* token, DbError* error) {
  if (host.ends_with('.')) host = host.without_suffix(1);
  StringView domain, name = user;
  (void)user.split_once('\\', &domain, &name);
  if (name.empty()) [[unlikely]] return fail(error, DbStatus::InvalidArgument, "a Windows login needs a user name: DOMAIN\\user or user@domain");
  if (domain == ".") domain = StringView();   // (the server's own machine)
  if (!user_.assign(name) || !domain_.assign(domain) || !password_.assign(password) || !set_service(host, port)) [[unlikely]] return no_memory(error);
  bound_ = !tls_unique.empty();
  if (bound_ && !network::channel_binding_hash(allocator_, "tls-unique", tls_unique, binding_)) [[unlikely]] return no_memory(error);
  DbStatus status = DbStatus::Ok;
  if (services_.kdc && start_kerberos(host, port, token, &status, error)) return DbStatus::Ok;
  return status == DbStatus::Ok ? start_ntlm(token, error) : status;
}

bool WindowsSignIn::start_kerberos(StringView host, uint16_t port, ByteBuffer* token, DbStatus* status, DbError* error) {
  if (is_address(host)) return false;   // (there is no service to ask for)
  const uint64_t dot = host.find('.');
  const StringView machine = dot == StringView::npos ? host : host.first(dot);
  if (domain_.view().equals_ignore_case(machine)) return false;   // MACHINE\user: no domain knows it

  // The names the server may go by, the likeliest first. A short name gets the domain of the user, as the resolver of a Windows machine would have it.
  const KerberosIdentity identity{user_.view(), domain_.view(), password_.view(), host};
  KerberosClient::ParsedIdentity parsed;
  String full(allocator_);
  const bool known_realm = KerberosClient::parse_identity(identity, &parsed);
  if (dot == StringView::npos && known_realm && parsed.realm_text.contains('.')) {
    bool ok = full.assign(host) && full.push_back('.');
    for (const char c : parsed.realm_text) ok = ok && full.push_back(lower(c));
    if (!ok) [[unlikely]] {
      *status = no_memory(error);
      return false;
    }
  }
  if (!known_realm) return false;
  struct Name {
    StringView host;
    uint16_t port;
  };
  const Name names[] = {{full.view(), port}, {host, port}, {full.view(), 0}, {host, 0}};
  KerberosClient client(allocator_, *services_.kdc, *services_.random, tickets_, &unix_now, this);
  Credential ticket(allocator_);
  KrbStatus got = KrbStatus::UnknownService;
  for (const Name& n : names) {
    if (n.host.empty()) continue;
    if (!set_service(n.host, n.port)) [[unlikely]] {
      *status = no_memory(error);
      return false;
    }
    got = client.get_ticket(identity, service_.view(), &ticket);
    if (got != KrbStatus::UnknownService) break;
  }
  if (got == KrbStatus::OutOfMemory) [[unlikely]] {
    *status = no_memory(error);
    return false;
  }
  if (got != KrbStatus::Ok) {
    const char* why = refusal(got);
    if (why && !parsed.from_host) {   // (when the domain was only guessed from the server's name, the account may be the server's own)
      *status = fail(error, DbStatus::AuthFailed, why);
      return false;
    }
    if (!set_service(host, port)) [[unlikely]] *status = no_memory(error);
    return false;
  }
  ByteBuffer request(allocator_);
  constexpr uint32_t kFlags = gss_flag::kMutual | gss_flag::kSequence | gss_flag::kConfidentiality | gss_flag::kIntegrity;
  const ConstByteView offered[] = {ConstByteView(kOidMsKrb5), ConstByteView(kOidKrb5), ConstByteView(kOidNtlm)};
  if (!gss_.init(ticket, client.now(), kFlags, &request, bound_ ? ConstByteView(binding_) : ConstByteView()) ||
      !encode_neg_token_init(ArrayView<const ConstByteView>(offered), request.view(), token, &mechanisms_)) [[unlikely]] {
    *status = no_memory(error);
    return false;
  }
  step_ = Step::SpnegoAnswer;
  return true;
}

DbStatus WindowsSignIn::start_ntlm(ByteBuffer* token, DbError* error) {
  if (!ntlm_.negotiate(token)) [[unlikely]] return no_memory(error);
  step_ = Step::NtlmChallenge;
  return DbStatus::Ok;
}

DbStatus WindowsSignIn::answer_challenge(ConstByteView challenge, ByteBuffer* token, DbError* error) {
  ntlm_.set_binding(service_.view(), bound_ ? ConstByteView(binding_) : ConstByteView());
  const uint64_t now = services_.filetime ? services_.filetime(services_.context) : 0;
  if (!ntlm_.authenticate(challenge, credentials(), kWorkstation, now, *services_.random, token)) [[unlikely]]
    return fail(error, DbStatus::Protocol, "the server's part of the Windows login cannot be read");
  return DbStatus::Ok;
}

DbStatus WindowsSignIn::receive(ConstByteView from_server, ByteBuffer* token, DbError* error) {
  if (step_ == Step::NtlmChallenge) {
    step_ = Step::NtlmDone;
    return answer_challenge(from_server, token, error);
  }
  if (step_ != Step::SpnegoAnswer && step_ != Step::SpnegoNtlmChallenge && step_ != Step::SpnegoNtlmEnd) [[unlikely]]
    return fail(error, DbStatus::Protocol, "the server goes on with a Windows login that is over");
  NegTokenResp r;
  if (!parse_neg_token_resp(from_server, &r)) [[unlikely]] return fail(error, DbStatus::Protocol, "the server's part of the Windows login cannot be read");
  if (r.has_state && r.state == neg_state::kReject) [[unlikely]] return fail(error, DbStatus::AuthFailed, "the server refused the Windows login");

  if (step_ == Step::SpnegoNtlmEnd) {   // its signature of the list of mechanisms: nobody took the better ones out on the way
    network::NtlmSecurity* security = ntlm_.security();
    if (r.mic.empty() || !security || !security->verify(mechanisms_.view(), r.mic)) [[unlikely]] return fail(error, DbStatus::AuthFailed, "the server's part of the Windows login is not genuine");
    step_ = Step::NtlmDone;
    return DbStatus::Ok;
  }
  if (step_ == Step::SpnegoAnswer) {
    if (r.supported_mech.equals(ConstByteView(kOidMsKrb5)) || r.supported_mech.equals(ConstByteView(kOidKrb5)) || r.supported_mech.empty()) {
      if (r.response_token.empty() || gss_.step(r.response_token) != GssStatus::Complete || (!r.mic.empty() && !gss_.security().verify_mic(allocator_, mechanisms_.view(), r.mic))) [[unlikely]]
        return fail(error, DbStatus::AuthFailed, gss_.error_code() ? "the server could not use the Kerberos ticket (is its service principal name right?)" : "the server could not prove that it is the right one");
      step_ = Step::KerberosDone;
      if (r.mic.empty() && !(r.has_state && r.state == neg_state::kRequestMic)) return DbStatus::Ok;
      ByteBuffer mic(allocator_);
      if (!gss_.security().get_mic(allocator_, mechanisms_.view(), &mic) || !encode_neg_token_resp(-1, {}, {}, mic.view(), token)) [[unlikely]] return no_memory(error);
      return DbStatus::Ok;
    }
    if (!r.supported_mech.equals(ConstByteView(kOidNtlm))) [[unlikely]] return fail(error, DbStatus::Protocol, "the server wants a kind of Windows login that was not offered");
    ntlm_.set_confidentiality(true);   // (the signature of the list needs its keys)
    ByteBuffer negotiate(allocator_);
    if (!ntlm_.negotiate(&negotiate)) [[unlikely]] return no_memory(error);
    if (r.response_token.empty()) {
      step_ = Step::SpnegoNtlmChallenge;
      return encode_neg_token_resp(-1, {}, negotiate.view(), {}, token) ? DbStatus::Ok : no_memory(error);
    }
  }
  ByteBuffer authenticate(allocator_), mic(allocator_);
  const DbStatus status = answer_challenge(r.response_token, &authenticate, error);
  if (status != DbStatus::Ok) [[unlikely]] return status;
  network::NtlmSecurity* security = ntlm_.security();
  if (!security) [[unlikely]] return fail(error, DbStatus::NotSupported, "the server does not do the signatures that this Windows login needs");
  if (!security->sign(mechanisms_.view(), &mic) || !encode_neg_token_resp(-1, {}, authenticate.view(), mic.view(), token)) [[unlikely]] return no_memory(error);
  step_ = Step::SpnegoNtlmEnd;
  return DbStatus::Ok;
}

}  // namespace database::sqlserver
