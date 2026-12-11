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

#include "Network/Kerberos/KerberosMessages.hpp"

namespace network::kerberos {

namespace {

bool int32_field(DerReader& r, uint8_t n, int32_t* out) {
  int64_t v;
  if (!r.explicit_integer(n, &v)) [[unlikely]] return false;
  if (v < INT32_MIN || v > INT32_MAX) [[unlikely]] return r.fail();
  *out = static_cast<int32_t>(v);
  return true;
}

// UInt32 (nonces, sequence numbers, microseconds). Some encoders write values with the top bit set as negative numbers; they are taken
// modulo 2^32, as MIT and Windows do.
bool uint32_field(DerReader& r, uint8_t n, uint32_t* out) {
  int64_t v;
  if (!r.explicit_integer(n, &v)) [[unlikely]] return false;
  if (v < INT32_MIN || v > int64_t{UINT32_MAX}) [[unlikely]] return r.fail();
  *out = static_cast<uint32_t>(v);
  return true;
}

bool read_principal(DerReader& r, PrincipalName* out) {
  DerReader seq, names, inner;
  if (!r.enter(der::kSequence, &seq) || !int32_field(seq, 0, &out->type) || !seq.explicit_(1, &inner) || !inner.enter(der::kSequence, &names) || !inner.at_end()) [[unlikely]]
    return r.fail();
  out->count = 0;
  while (!names.at_end()) {
    StringView s;
    if (!names.string(&s) || out->count >= PrincipalName::kMaxComponents) [[unlikely]] return r.fail();
    out->components[out->count++] = s;
  }
  return seq.at_end() || r.fail();
}

bool explicit_principal(DerReader& r, uint8_t n, PrincipalName* out) {
  DerReader inner;
  if (!r.explicit_(n, &inner) || !read_principal(inner, out) || !inner.at_end()) [[unlikely]] return r.fail();
  return true;
}

bool read_encrypted(DerReader& r, EncryptedData* out) {
  DerReader seq;
  if (!r.enter(der::kSequence, &seq) || !int32_field(seq, 0, &out->etype)) [[unlikely]] return r.fail();
  DerReader kvno;
  bool present;
  if (!seq.optional_explicit(1, &kvno, &present)) [[unlikely]] return r.fail();
  out->has_kvno = present;
  if (present) {
    int64_t v;
    if (!kvno.integer(&v) || !kvno.at_end() || v < INT32_MIN || v > int64_t{UINT32_MAX}) [[unlikely]] return r.fail();
    out->kvno = static_cast<uint32_t>(v);
  }
  if (!seq.explicit_octets(2, &out->cipher) || !seq.at_end()) [[unlikely]] return r.fail();
  return true;
}

bool explicit_encrypted(DerReader& r, uint8_t n, EncryptedData* out) {
  DerReader inner;
  if (!r.explicit_(n, &inner) || !read_encrypted(inner, out) || !inner.at_end()) [[unlikely]] return r.fail();
  return true;
}

bool read_padata(DerReader& r, PaData* out) {
  DerReader seq;
  if (!r.enter(der::kSequence, &seq) || !int32_field(seq, 1, &out->type) || !seq.explicit_octets(2, &out->value) || !seq.at_end()) [[unlikely]]
    return r.fail();
  return true;
}

// The whole of `message` is one value with the application tag `n`: a reader over the SEQUENCE inside.
bool open_application(ConstByteView message, uint8_t n, DerReader* seq) {
  DerReader whole(message), app;
  if (!whole.enter(der::application(n), &app) || !whole.at_end() || !app.enter(der::kSequence, seq) || !app.at_end()) [[unlikely]] return false;
  return true;
}

bool expect_int(DerReader& r, uint8_t n, int64_t want) {
  int64_t v;
  if (!r.explicit_integer(n, &v)) [[unlikely]] return false;
  if (v != want) [[unlikely]] return r.fail();
  return true;
}

bool read_key(DerReader& r, int32_t* type, ConstByteView* value) {
  DerReader seq;
  if (!r.enter(der::kSequence, &seq) || !int32_field(seq, 0, type) || !seq.explicit_octets(1, value) || !seq.at_end()) [[unlikely]] return r.fail();
  return true;
}

bool explicit_key(DerReader& r, uint8_t n, int32_t* type, ConstByteView* value) {
  DerReader inner;
  if (!r.explicit_(n, &inner) || !read_key(inner, type, value) || !inner.at_end()) [[unlikely]] return r.fail();
  return true;
}

}  // namespace

// --- Principal names ---

bool PrincipalName::join(String* out) const {
  for (uint32_t i = 0; i < count; ++i)
    if ((i && !out->append("/")) || !out->append(components[i])) [[unlikely]] return false;
  return true;
}

bool PrincipalName::equals(const PrincipalName& other) const {
  if (count != other.count) return false;
  for (uint32_t i = 0; i < count; ++i)
    if (components[i] != other.components[i]) return false;
  return true;
}

bool split_principal(int32_t type, StringView text, PrincipalName* out) {
  out->type = type;
  out->count = 0;
  if (text.empty()) [[unlikely]] return false;
  if (type == name_type::kEnterprise) {
    out->components[out->count++] = text;
    return true;
  }
  StringView rest = text, part;
  while (rest.next_token('/', &part)) {
    if (part.empty() || out->count >= PrincipalName::kMaxComponents) [[unlikely]] return false;
    out->components[out->count++] = part;
  }
  return out->count > 0;
}

// --- Encoders ---

void write_principal(DerWriter& w, const PrincipalName& name) {
  const uint64_t seq = w.begin(der::kSequence);
  w.explicit_integer(0, name.type);
  const uint64_t list = w.begin_explicit(1);
  const uint64_t names = w.begin(der::kSequence);
  for (uint32_t i = 0; i < name.count; ++i) w.general_string(name.components[i]);
  w.end(names);
  w.end(list);
  w.end(seq);
}

void write_encrypted(DerWriter& w, const EncryptedData& data) {
  const uint64_t seq = w.begin(der::kSequence);
  w.explicit_integer(0, data.etype);
  if (data.has_kvno) w.explicit_integer(1, data.kvno);
  w.explicit_octets(2, data.cipher);
  w.end(seq);
}

void write_key(DerWriter& w, const Key& key) {
  const uint64_t seq = w.begin(der::kSequence);
  w.explicit_integer(0, key.etype);
  w.explicit_octets(1, key.view());
  w.end(seq);
}

void write_checksum(DerWriter& w, int32_t type, ConstByteView value) {
  const uint64_t seq = w.begin(der::kSequence);
  w.explicit_integer(0, type);
  w.explicit_octets(1, value);
  w.end(seq);
}

bool encode_kdc_req_body(const KdcRequestBody& body, ByteBuffer* out) {
  DerWriter w(*out);
  const uint64_t seq = w.begin(der::kSequence);
  w.explicit_flags(0, body.options);
  if (body.cname) {
    const uint64_t m = w.begin_explicit(1);
    write_principal(w, *body.cname);
    w.end(m);
  }
  w.explicit_string(2, body.realm);
  if (body.sname) {
    const uint64_t m = w.begin_explicit(3);
    write_principal(w, *body.sname);
    w.end(m);
  }
  w.explicit_time(5, body.till);
  w.explicit_integer(7, body.nonce);
  const uint64_t et = w.begin_explicit(8);
  const uint64_t list = w.begin(der::kSequence);
  for (int32_t e : body.etypes) w.integer(e);
  w.end(list);
  w.end(et);
  w.end(seq);
  return w.ok();
}

bool encode_kdc_req(bool tgs, ArrayView<const PaData> padata, ConstByteView body, ByteBuffer* out) {
  DerWriter w(*out);
  const uint64_t app = w.begin(der::application(tgs ? 12 : 10));
  const uint64_t seq = w.begin(der::kSequence);
  w.explicit_integer(1, kPvno);
  w.explicit_integer(2, tgs ? msg::kTgsReq : msg::kAsReq);
  if (!padata.empty()) {
    const uint64_t m = w.begin_explicit(3);
    const uint64_t list = w.begin(der::kSequence);
    for (const PaData& p : padata) {
      const uint64_t item = w.begin(der::kSequence);
      w.explicit_integer(1, p.type);
      w.explicit_octets(2, p.value);
      w.end(item);
    }
    w.end(list);
    w.end(m);
  }
  w.explicit_raw(4, body);
  w.end(seq);
  w.end(app);
  return w.ok();
}

bool encode_pa_enc_ts(uint64_t seconds, uint32_t usec, ByteBuffer* out) {
  DerWriter w(*out);
  const uint64_t seq = w.begin(der::kSequence);
  w.explicit_time(0, seconds);
  w.explicit_integer(1, usec);
  w.end(seq);
  return w.ok();
}

bool encode_pac_request(bool include, ByteBuffer* out) {
  DerWriter w(*out);
  const uint64_t seq = w.begin(der::kSequence);
  const uint64_t m = w.begin_explicit(0);
  w.boolean(include);
  w.end(m);
  w.end(seq);
  return w.ok();
}

bool encode_encrypted_data(const EncryptedData& data, ByteBuffer* out) {
  DerWriter w(*out);
  write_encrypted(w, data);
  return w.ok();
}

bool encode_authenticator(const AuthenticatorFields& f, ByteBuffer* out) {
  if (!f.cname) [[unlikely]] return false;
  DerWriter w(*out);
  const uint64_t app = w.begin(der::application(2));
  const uint64_t seq = w.begin(der::kSequence);
  w.explicit_integer(0, kPvno);
  w.explicit_string(1, f.crealm);
  const uint64_t cn = w.begin_explicit(2);
  write_principal(w, *f.cname);
  w.end(cn);
  if (f.checksum_type != 0) {
    const uint64_t m = w.begin_explicit(3);
    write_checksum(w, f.checksum_type, f.checksum);
    w.end(m);
  }
  w.explicit_integer(4, f.cusec);
  w.explicit_time(5, f.ctime);
  if (f.subkey) {
    const uint64_t m = w.begin_explicit(6);
    write_key(w, *f.subkey);
    w.end(m);
  }
  if (f.has_seq) w.explicit_integer(7, f.seq);
  w.end(seq);
  w.end(app);
  return w.ok();
}

bool encode_ap_req(uint32_t ap_options, ConstByteView ticket, const EncryptedData& authenticator, ByteBuffer* out) {
  DerWriter w(*out);
  const uint64_t app = w.begin(der::application(14));
  const uint64_t seq = w.begin(der::kSequence);
  w.explicit_integer(0, kPvno);
  w.explicit_integer(1, msg::kApReq);
  w.explicit_flags(2, ap_options);
  w.explicit_raw(3, ticket);
  const uint64_t m = w.begin_explicit(4);
  write_encrypted(w, authenticator);
  w.end(m);
  w.end(seq);
  w.end(app);
  return w.ok();
}

// --- Parsers ---

bool parse_ticket(ConstByteView encoded, Ticket* out) {
  DerReader seq;
  if (!open_application(encoded, 1, &seq)) [[unlikely]] return false;
  return expect_int(seq, 0, kPvno) && seq.explicit_string(1, &out->realm) && explicit_principal(seq, 2, &out->sname) &&
         explicit_encrypted(seq, 3, &out->enc_part) && seq.at_end();
}

int32_t message_type(ConstByteView message) {
  uint8_t tag = 0;
  if (!message.try_get(0, &tag)) return 0;
  switch (tag) {
    case der::application(11): return msg::kAsRep;
    case der::application(13): return msg::kTgsRep;
    case der::application(14): return msg::kApReq;
    case der::application(15): return msg::kApRep;
    case der::application(30): return msg::kError;
    case der::application(10): return msg::kAsReq;
    case der::application(12): return msg::kTgsReq;
    default: return 0;
  }
}

bool parse_kdc_rep(ConstByteView message, KdcReply* out) {
  const int32_t type = message_type(message);
  if (type != msg::kAsRep && type != msg::kTgsRep) [[unlikely]] return false;
  DerReader seq;
  if (!open_application(message, type == msg::kAsRep ? 11 : 13, &seq)) [[unlikely]] return false;
  out->msg_type = type;
  if (!expect_int(seq, 0, kPvno) || !expect_int(seq, 1, type)) [[unlikely]] return false;
  DerReader pa;
  bool present;
  out->padata_count = 0;
  if (!seq.optional_explicit(2, &pa, &present)) [[unlikely]] return false;
  if (present) {
    DerReader list;
    if (!pa.enter(der::kSequence, &list) || !pa.at_end()) [[unlikely]] return false;
    while (!list.at_end()) {
      PaData p;
      if (!read_padata(list, &p)) [[unlikely]] return false;
      if (out->padata_count < KdcReply::kMaxPadata) out->padata[out->padata_count++] = p;
    }
  }
  if (!seq.explicit_string(3, &out->crealm) || !explicit_principal(seq, 4, &out->cname) || !seq.explicit_raw(5, &out->ticket) ||
      !explicit_encrypted(seq, 6, &out->enc_part) || !seq.at_end()) [[unlikely]]
    return false;
  Ticket check;
  return parse_ticket(out->ticket, &check);
}

bool parse_enc_kdc_rep_part(ConstByteView plain, EncKdcRepPart* out) {
  DerReader whole(plain), app, seq;
  const uint8_t tag = whole.peek();
  if (tag != der::application(25) && tag != der::application(26)) [[unlikely]] return false;
  if (!whole.enter(tag, &app) || !app.enter(der::kSequence, &seq) || !app.at_end()) [[unlikely]] return false;
  // (some encoders pad the plaintext to the cipher's block size after the value: what follows it is not looked at)
  if (!explicit_key(seq, 0, &out->key_type, &out->key_value) || !seq.skip_optional(1) || !uint32_field(seq, 2, &out->nonce) || !seq.skip_optional(3) ||
      !seq.explicit_flags(4, &out->flags) || !seq.explicit_time(5, &out->authtime)) [[unlikely]]
    return false;
  out->has_starttime = seq.peek() == der::context(6);
  if (out->has_starttime && !seq.explicit_time(6, &out->starttime)) [[unlikely]] return false;
  if (!seq.explicit_time(7, &out->endtime)) [[unlikely]] return false;
  out->has_renew_till = seq.peek() == der::context(8);
  if (out->has_renew_till && !seq.explicit_time(8, &out->renew_till)) [[unlikely]] return false;
  if (!seq.explicit_string(9, &out->srealm) || !explicit_principal(seq, 10, &out->sname)) [[unlikely]] return false;
  // caddr [11], encrypted-pa-data [12]: not used
  return seq.skip_optional(11) && seq.skip_optional(12) && seq.ok();
}

bool parse_krb_error(ConstByteView message, KrbError* out) {
  DerReader seq;
  if (!open_application(message, 30, &seq)) [[unlikely]] return false;
  if (!expect_int(seq, 0, kPvno) || !expect_int(seq, 1, msg::kError)) [[unlikely]] return false;
  uint64_t ctime;
  out->has_ctime = seq.peek() == der::context(2);
  if (out->has_ctime && !seq.explicit_time(2, &ctime)) [[unlikely]] return false;
  if (!seq.skip_optional(3) || !seq.explicit_time(4, &out->stime) || !uint32_field(seq, 5, &out->susec) || !int32_field(seq, 6, &out->error_code)) [[unlikely]]
    return false;
  out->has_crealm = seq.peek() == der::context(7);
  if (out->has_crealm && !seq.explicit_string(7, &out->crealm)) [[unlikely]] return false;
  if (seq.peek() == der::context(8) && !explicit_principal(seq, 8, &out->cname)) [[unlikely]] return false;
  if (!seq.explicit_string(9, &out->realm) || !explicit_principal(seq, 10, &out->sname)) [[unlikely]] return false;
  if (seq.peek() == der::context(11) && !seq.explicit_string(11, &out->etext)) [[unlikely]] return false;
  out->has_edata = seq.peek() == der::context(12);
  if (out->has_edata && !seq.explicit_octets(12, &out->edata)) [[unlikely]] return false;
  return seq.at_end() && seq.ok();
}

bool parse_method_data(ConstByteView data, ArrayView<PaData> out, uint32_t* count) {
  DerReader whole(data), list;
  *count = 0;
  if (!whole.enter(der::kSequence, &list) || !whole.at_end()) [[unlikely]] return false;
  while (!list.at_end()) {
    PaData p;
    if (!read_padata(list, &p)) [[unlikely]] return false;
    if (*count < out.size()) out[(*count)++] = p;
  }
  return true;
}

bool parse_etype_info(ConstByteView data, bool old_form, ArrayView<EtypeInfoEntry> out, uint32_t* count) {
  DerReader whole(data), list;
  *count = 0;
  if (!whole.enter(der::kSequence, &list) || !whole.at_end()) [[unlikely]] return false;
  while (!list.at_end()) {
    DerReader entry;
    EtypeInfoEntry e;
    if (!list.enter(der::kSequence, &entry) || !int32_field(entry, 0, &e.etype)) [[unlikely]] return false;
    e.has_salt = entry.peek() == der::context(1);
    if (e.has_salt) {
      if (old_form) {
        ConstByteView salt;
        if (!entry.explicit_octets(1, &salt)) [[unlikely]] return false;
        e.salt = StringView(salt);
      } else if (!entry.explicit_string(1, &e.salt)) [[unlikely]] {
        return false;
      }
    }
    if (!old_form && entry.peek() == der::context(2) && !entry.explicit_octets(2, &e.s2kparams)) [[unlikely]] return false;
    if (!entry.at_end()) [[unlikely]] return false;
    if (*count < out.size()) out[(*count)++] = e;
  }
  return true;
}

uint32_t windows_status(const KrbError& error) {
  if (!error.has_edata) return 0;
  // KERB-ERROR-DATA ::= SEQUENCE { data-type [1] INTEGER, data-value [2] OCTET STRING } with data-type 3 (KERB_ERR_TYPE_EXTENDED) and
  // KERB-EXT-ERROR { NTSTATUS, reserved, flags } (12 bytes, little-endian) as the value (MS-KILE 2.2.1).
  auto ext_status = [](ConstByteView v) -> uint32_t {
    if (v.size() < 4) return 0;
    return uint32_t(v[0]) | (uint32_t(v[1]) << 8) | (uint32_t(v[2]) << 16) | (uint32_t(v[3]) << 24);
  };
  {
    DerReader whole(error.edata), seq;
    int32_t type;
    ConstByteView value;
    if (whole.enter(der::kSequence, &seq) && int32_field(seq, 1, &type) && seq.explicit_octets(2, &value) && seq.at_end() && type == 3 && value.size() == 12)
      return ext_status(value);
  }
  // METHOD-DATA with a PA-PW-SALT (3) that holds the same 12 bytes (as Windows sends with KDC_ERR_PREAUTH_FAILED and the like).
  PaData items[8];
  uint32_t n = 0;
  if (!parse_method_data(error.edata, ArrayView<PaData>(items), &n)) return 0;
  for (uint32_t i = 0; i < n; ++i)
    if (items[i].type == padata::kPwSalt && items[i].value.size() == 12) return ext_status(items[i].value);
  return 0;
}

bool parse_ap_rep(ConstByteView message, EncryptedData* out) {
  DerReader seq;
  if (!open_application(message, 15, &seq)) [[unlikely]] return false;
  return expect_int(seq, 0, kPvno) && expect_int(seq, 1, msg::kApRep) && explicit_encrypted(seq, 2, out) && seq.at_end();
}

bool parse_enc_ap_rep_part(ConstByteView plain, EncApRepPart* out) {
  DerReader whole(plain), app, seq;
  if (!whole.enter(der::application(27), &app) || !app.enter(der::kSequence, &seq) || !app.at_end()) [[unlikely]] return false;
  if (!seq.explicit_time(0, &out->ctime) || !uint32_field(seq, 1, &out->cusec)) [[unlikely]] return false;
  out->has_subkey = seq.peek() == der::context(2);
  if (out->has_subkey && !explicit_key(seq, 2, &out->subkey_type, &out->subkey_value)) [[unlikely]] return false;
  out->has_seq = seq.peek() == der::context(3);
  if (out->has_seq && !uint32_field(seq, 3, &out->seq)) [[unlikely]] return false;
  return seq.at_end() && seq.ok();
}

}  // namespace network::kerberos
