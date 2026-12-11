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

#include "Network/Kerberos/KerberosFast.hpp"

namespace network::kerberos {

namespace {

void write_padata_list(DerWriter& w, ArrayView<const PaData> items) {
  const uint64_t list = w.begin(der::kSequence);
  for (const PaData& p : items) {
    const uint64_t item = w.begin(der::kSequence);
    w.explicit_integer(1, p.type);
    w.explicit_octets(2, p.value);
    w.end(item);
  }
  w.end(list);
}

bool int32_of(DerReader& r, uint8_t n, int32_t* out) {
  int64_t v;
  if (!r.explicit_integer(n, &v)) [[unlikely]] return false;
  if (v < INT32_MIN || v > INT32_MAX) [[unlikely]] return r.fail();
  *out = static_cast<int32_t>(v);
  return true;
}

bool uint32_of(DerReader& r, uint8_t n, uint32_t* out) {
  int64_t v;
  if (!r.explicit_integer(n, &v)) [[unlikely]] return false;
  if (v < INT32_MIN || v > int64_t{UINT32_MAX}) [[unlikely]] return r.fail();
  *out = static_cast<uint32_t>(v);
  return true;
}

// PrincipalName (as KerberosMessages reads it; repeated here to keep that file's helpers private).
bool principal_of(DerReader& r, uint8_t n, PrincipalName* out) {
  DerReader outer, seq, inner, names;
  if (!r.explicit_(n, &outer) || !outer.enter(der::kSequence, &seq) || !outer.at_end() || !int32_of(seq, 0, &out->type) || !seq.explicit_(1, &inner) ||
      !inner.enter(der::kSequence, &names) || !inner.at_end() || !seq.at_end()) [[unlikely]]
    return r.fail();
  out->count = 0;
  while (!names.at_end()) {
    StringView s;
    if (!names.string(&s) || out->count >= PrincipalName::kMaxComponents) [[unlikely]] return r.fail();
    out->components[out->count++] = s;
  }
  return true;
}

bool encrypted_of(DerReader& r, uint8_t n, EncryptedData* out) {
  DerReader outer, seq;
  if (!r.explicit_(n, &outer) || !outer.enter(der::kSequence, &seq) || !outer.at_end() || !int32_of(seq, 0, &out->etype)) [[unlikely]] return r.fail();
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

}  // namespace

bool encode_fast_req(uint32_t fast_options, ArrayView<const PaData> padata, ConstByteView body, ByteBuffer* out) {
  DerWriter w(*out);
  const uint64_t seq = w.begin(der::kSequence);
  w.explicit_flags(0, fast_options);
  const uint64_t pa = w.begin_explicit(1);
  write_padata_list(w, padata);
  w.end(pa);
  w.explicit_raw(2, body);
  w.end(seq);
  return w.ok();
}

bool encode_fast_armor(int32_t type, ConstByteView value, ByteBuffer* out) {
  DerWriter w(*out);
  const uint64_t seq = w.begin(der::kSequence);
  w.explicit_integer(0, type);
  w.explicit_octets(1, value);
  w.end(seq);
  return w.ok();
}

bool encode_fx_fast_request(ConstByteView armor, int32_t checksum_type, ConstByteView checksum, const EncryptedData& enc_fast_req, ByteBuffer* out) {
  DerWriter w(*out);
  const uint64_t choice = w.begin_explicit(0);
  const uint64_t seq = w.begin(der::kSequence);
  if (!armor.empty()) w.explicit_raw(0, armor);
  const uint64_t ck = w.begin_explicit(1);
  write_checksum(w, checksum_type, checksum);
  w.end(ck);
  const uint64_t enc = w.begin_explicit(2);
  write_encrypted(w, enc_fast_req);
  w.end(enc);
  w.end(seq);
  w.end(choice);
  return w.ok();
}

bool encode_pac_options(uint32_t flags, ByteBuffer* out) {
  DerWriter w(*out);
  const uint64_t seq = w.begin(der::kSequence);
  w.explicit_flags(0, flags);
  w.end(seq);
  return w.ok();
}

bool encode_method_data(ArrayView<const PaData> items, ByteBuffer* out) {
  DerWriter w(*out);
  write_padata_list(w, items);
  return w.ok();
}

bool parse_fx_fast_reply(ConstByteView value, EncryptedData* out) {
  DerReader whole(value), choice, seq;
  if (!whole.explicit_(0, &choice) || !whole.at_end() || !choice.enter(der::kSequence, &seq) || !choice.at_end()) [[unlikely]] return false;
  return encrypted_of(seq, 0, out) && seq.at_end();
}

bool parse_encrypted_data(ConstByteView value, EncryptedData* out) {
  DerReader whole(value), seq;
  if (!whole.enter(der::kSequence, &seq) || !whole.at_end() || !int32_of(seq, 0, &out->etype)) [[unlikely]] return false;
  DerReader kvno;
  bool present;
  if (!seq.optional_explicit(1, &kvno, &present)) [[unlikely]] return false;
  out->has_kvno = present;
  if (present) {
    int64_t v;
    if (!kvno.integer(&v) || !kvno.at_end() || v < INT32_MIN || v > int64_t{UINT32_MAX}) [[unlikely]] return false;
    out->kvno = static_cast<uint32_t>(v);
  }
  return seq.explicit_octets(2, &out->cipher) && seq.at_end();
}

const PaData* find_padata(ArrayView<const PaData> items, int32_t type) {
  for (const PaData& p : items)
    if (p.type == type) return &p;
  return nullptr;
}

const PaData* FastResponse::find(int32_t type) const { return find_padata(ArrayView<const PaData>(padata, padata_count), type); }

bool parse_fast_response(ConstByteView plain, FastResponse* out) {
  DerReader whole(plain), seq, pa, list;
  if (!whole.enter(der::kSequence, &seq) || !whole.at_end()) [[unlikely]] return false;
  out->padata_count = 0;
  if (!seq.explicit_(0, &pa) || !pa.enter(der::kSequence, &list) || !pa.at_end()) [[unlikely]] return false;
  while (!list.at_end()) {
    DerReader item;
    PaData p;
    if (!list.enter(der::kSequence, &item) || !int32_of(item, 1, &p.type) || !item.explicit_octets(2, &p.value) || !item.at_end()) [[unlikely]] return false;
    if (out->padata_count >= FastResponse::kMaxPadata) [[unlikely]] return false;
    out->padata[out->padata_count++] = p;
  }
  out->has_strengthen_key = seq.peek() == der::context(1);
  if (out->has_strengthen_key) {
    DerReader outer, key;
    if (!seq.explicit_(1, &outer) || !outer.enter(der::kSequence, &key) || !outer.at_end() || !int32_of(key, 0, &out->strengthen_type) ||
        !key.explicit_octets(1, &out->strengthen_value) || !key.at_end()) [[unlikely]]
      return false;
  }
  out->has_finished = seq.peek() == der::context(2);
  if (out->has_finished) {
    DerReader outer, fin, ckout, ck;
    FastFinished& f = out->finished;
    if (!seq.explicit_(2, &outer) || !outer.enter(der::kSequence, &fin) || !outer.at_end() || !fin.explicit_time(0, &f.timestamp) || !uint32_of(fin, 1, &f.usec) ||
        !fin.explicit_string(2, &f.crealm) || !principal_of(fin, 3, &f.cname) || !fin.explicit_(4, &ckout) || !ckout.enter(der::kSequence, &ck) || !ckout.at_end() ||
        !int32_of(ck, 0, &f.checksum_type) || !ck.explicit_octets(1, &f.checksum) || !ck.at_end() || !fin.at_end()) [[unlikely]]
      return false;
  }
  return uint32_of(seq, 3, &out->nonce) && seq.at_end() && seq.ok();
}

bool parse_pa_enc_ts(ConstByteView plain, uint64_t* seconds, uint32_t* usec) {
  DerReader whole(plain), seq;
  if (!whole.enter(der::kSequence, &seq) || !whole.at_end() || !seq.explicit_time(0, seconds)) [[unlikely]] return false;
  *usec = 0;
  if (seq.peek() == der::context(1) && !uint32_of(seq, 1, usec)) [[unlikely]] return false;
  return seq.at_end() && seq.ok();
}

}  // namespace network::kerberos
