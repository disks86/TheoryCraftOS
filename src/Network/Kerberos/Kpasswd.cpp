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

#include "Network/Kerberos/Kpasswd.hpp"

namespace network::kerberos {

namespace {

constexpr int64_t kMsgPriv = 21;

bool put_be16(ByteBuffer* out, uint32_t v) { return out->put8(uint8_t(v >> 8)) && out->put8(uint8_t(v)); }
uint32_t be16(ConstByteView v, uint64_t at) { return (uint32_t(v[at]) << 8) | v[at + 1]; }
uint32_t be32(ConstByteView v, uint64_t at) { return (be16(v, at) << 16) | be16(v, at + 2); }
uint64_t be64(ConstByteView v, uint64_t at) { return (uint64_t(be32(v, at)) << 32) | be32(v, at + 4); }

bool uint32_of(DerReader& r, uint8_t n, uint32_t* out) {
  int64_t v;
  if (!r.explicit_integer(n, &v)) [[unlikely]] return false;
  if (v < INT32_MIN || v > int64_t{UINT32_MAX}) [[unlikely]] return r.fail();
  *out = static_cast<uint32_t>(v);
  return true;
}

}  // namespace

bool encode_change_passwd_data(StringView password, const PrincipalName* target, StringView target_realm, ByteBuffer* out) {
  DerWriter w(*out);
  const uint64_t seq = w.begin(der::kSequence);
  w.explicit_octets(0, password.bytes());
  if (target) {
    const uint64_t m = w.begin_explicit(1);
    write_principal(w, *target);
    w.end(m);
  }
  if (!target_realm.empty()) w.explicit_string(2, target_realm);
  w.end(seq);
  return w.ok();
}

bool encode_enc_krb_priv_part(const PrivFields& f, ByteBuffer* out) {
  DerWriter w(*out);
  const uint64_t app = w.begin(der::application(28));
  const uint64_t seq = w.begin(der::kSequence);
  w.explicit_octets(0, f.user_data);
  w.explicit_time(1, f.timestamp);
  w.explicit_integer(2, f.usec);
  if (f.has_seq) w.explicit_integer(3, f.seq);
  // s-address [4] HostAddress { addr-type [0], address [1] }
  const uint64_t addr = w.begin_explicit(4);
  const uint64_t host = w.begin(der::kSequence);
  w.explicit_integer(0, f.address_type);
  w.explicit_octets(1, f.address);
  w.end(host);
  w.end(addr);
  w.end(seq);
  w.end(app);
  return w.ok();
}

bool encode_krb_priv(const EncryptedData& enc_part, ByteBuffer* out) {
  DerWriter w(*out);
  const uint64_t app = w.begin(der::application(21));
  const uint64_t seq = w.begin(der::kSequence);
  w.explicit_integer(0, kPvno);
  w.explicit_integer(1, kMsgPriv);
  const uint64_t m = w.begin_explicit(3);
  write_encrypted(w, enc_part);
  w.end(m);
  w.end(seq);
  w.end(app);
  return w.ok();
}

bool encode_kpasswd_request(uint16_t version, ConstByteView ap_req, ConstByteView krb_priv, ByteBuffer* out) {
  const uint64_t total = 6 + ap_req.size() + krb_priv.size();
  if (ap_req.size() > 0xFFFF || total > 0xFFFF) [[unlikely]] return false;
  return put_be16(out, uint32_t(total)) && put_be16(out, version) && put_be16(out, uint32_t(ap_req.size())) && out->append(ap_req) && out->append(krb_priv);
}

bool parse_kpasswd_reply(ConstByteView m, KpasswdReply* out) {
  if (m.size() < 6) [[unlikely]] return false;
  const uint32_t length = be16(m, 0), ap_length = be16(m, 4);
  out->version = static_cast<uint16_t>(be16(m, 2));
  if (length != m.size() || ap_length > m.size() - 6) [[unlikely]] return false;
  out->ap_rep = m.subview(6, ap_length);
  out->body = m.subview(6 + ap_length);
  return !out->body.empty();
}

bool parse_krb_priv(ConstByteView message, EncryptedData* out) {
  DerReader whole(message), app, seq;
  if (!whole.enter(der::application(21), &app) || !whole.at_end() || !app.enter(der::kSequence, &seq) || !app.at_end()) [[unlikely]] return false;
  int64_t pvno, type;
  if (!seq.explicit_integer(0, &pvno) || !seq.explicit_integer(1, &type) || pvno != kPvno || type != kMsgPriv) [[unlikely]] return false;
  DerReader outer, enc;
  if (!seq.explicit_(3, &outer) || !outer.enter(der::kSequence, &enc) || !outer.at_end() || !seq.at_end()) [[unlikely]] return false;
  int64_t etype;
  if (!enc.explicit_integer(0, &etype) || etype < INT32_MIN || etype > INT32_MAX) [[unlikely]] return false;
  out->etype = static_cast<int32_t>(etype);
  out->has_kvno = enc.peek() == der::context(1);
  if (out->has_kvno && !uint32_of(enc, 1, &out->kvno)) [[unlikely]] return false;
  return enc.explicit_octets(2, &out->cipher) && enc.at_end();
}

bool parse_enc_krb_priv_part(ConstByteView plain, EncKrbPrivPart* out) {
  DerReader whole(plain), app, seq;
  if (!whole.enter(der::application(28), &app) || !app.enter(der::kSequence, &seq) || !app.at_end()) [[unlikely]] return false;
  // (what follows the value, padding some encoders leave, is not looked at)
  if (!seq.explicit_octets(0, &out->user_data)) [[unlikely]] return false;
  out->has_timestamp = seq.peek() == der::context(1);
  if (out->has_timestamp && !seq.explicit_time(1, &out->timestamp)) [[unlikely]] return false;
  out->usec = 0;
  if (seq.peek() == der::context(2) && !uint32_of(seq, 2, &out->usec)) [[unlikely]] return false;
  out->has_seq = seq.peek() == der::context(3);
  if (out->has_seq && !uint32_of(seq, 3, &out->seq)) [[unlikely]] return false;
  // s-address [4] and r-address [5]: not used (behind NAT they name other addresses).
  return seq.skip_optional(4) && seq.skip_optional(5) && seq.at_end() && seq.ok();
}

bool parse_password_policy(ConstByteView d, PasswordPolicy* out) {
  if (d.size() != 30 || d[0] != 0 || d[1] != 0) return false;
  out->min_length = be32(d, 2);
  out->history = be32(d, 6);
  out->properties = be32(d, 10);
  out->max_age = be64(d, 14);
  out->min_age = be64(d, 22);
  return true;
}

bool parse_kpasswd_result(ConstByteView data, KpasswdResult* out) {
  if (data.size() < 2) [[unlikely]] return false;
  out->code = static_cast<uint16_t>(be16(data, 0));
  out->text = data.subview(2);
  out->has_policy = parse_password_policy(out->text, &out->policy);
  return true;
}

namespace {

// The server's string, when it is text worth showing (printable UTF-8, not too long); empty otherwise.
StringView printable(ConstByteView text) {
  if (text.empty() || text.size() > 240) return StringView();
  for (uint8_t c : text)
    if (c < 0x20 && c != '\n') return StringView();
  StringView s(text);
  while (s.ends_with('\n') || s.ends_with(' ')) s = s.without_suffix(1);
  return s;
}

}  // namespace

bool describe_kpasswd_result(const KpasswdResult& r, String* out) {
  bool ok = true;
  switch (r.code) {
    case kpasswd::kSuccess: ok = out->append("The password was changed."); break;
    case kpasswd::kMalformed: ok = out->append("The password service could not read the request."); break;
    case kpasswd::kHardError: ok = out->append("The password service could not change the password. Try again later, or ask the administrator."); break;
    case kpasswd::kAuthError: ok = out->append("The password service did not accept the sign-in for the change."); break;
    case kpasswd::kSoftError: ok = out->append("The domain did not accept the new password."); break;
    case kpasswd::kAccessDenied: ok = out->append("This account may not change its password. Ask the administrator."); break;
    case kpasswd::kBadVersion: ok = out->append("The password service does not support this way of changing a password."); break;
    case kpasswd::kInitialFlagNeeded: ok = out->append("The password service wants a fresh sign-in for the change."); break;
    default: ok = out->append("The password service refused the change (code ") && out->append_uint(r.code) && out->append(")."); break;
  }
  if (!ok) [[unlikely]] return false;
  if (r.code == kpasswd::kSoftError && r.has_policy) {
    // Active Directory's rules, one whole sentence each.
    const PasswordPolicy& p = r.policy;
    if (p.min_length > 0 && !(out->append(" Use at least ") && out->append_uint(p.min_length) && out->append(" characters."))) [[unlikely]] return false;
    if (p.history > 1 && !(out->append(" Do not use any of your last ") && out->append_uint(p.history) && out->append(" passwords."))) [[unlikely]] return false;
    if (p.history == 1 && !out->append(" Do not use your current password.")) [[unlikely]] return false;
    if ((p.properties & kDomainPasswordComplex) && !out->append(" Mix three of: capital letters, small letters, digits, symbols; leave out your name."))
        [[unlikely]]
      return false;
    constexpr uint64_t kTicksPerDay = 864000000000ull, kTicksPerHour = 36000000000ull;
    if (p.min_age >= kTicksPerDay) {
      const uint64_t days = p.min_age / kTicksPerDay;
      const bool written = days == 1 ? out->append(" A password can be changed only once a day.")
                                     : out->append(" A password can be changed only once every ") && out->append_uint(days) && out->append(" days.");
      if (!written) [[unlikely]] return false;
    } else if (p.min_age >= kTicksPerHour) {
      const uint64_t hours = p.min_age / kTicksPerHour;
      if (!(out->append(" A password can be changed only once every ") && out->append_uint(hours) && out->append(hours == 1 ? " hour." : " hours.")))
          [[unlikely]]
        return false;
    }
    return true;
  }
  const StringView said = r.has_policy ? StringView() : printable(r.text);
  if (!said.empty() && r.code != kpasswd::kSuccess && !(out->append(" The server says: ") && out->append(said))) [[unlikely]] return false;
  return true;
}

}  // namespace network::kerberos
