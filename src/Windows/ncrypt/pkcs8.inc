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

/* PKCS #8 private key blobs (NCRYPT_PKCS8_PRIVATE_KEY_BLOB), included by ncrypt.c.
 *
 * A PrivateKeyInfo (RFC 5208; RFC 5958's OneAsymmetricKey, version 1 with a public key, is read too) holds:
 *   RSA    rsaEncryption, an RSAPrivateKey (two primes)
 *   EC     id-ecPublicKey on a named curve (every curve of bcrypt's but curve25519), an ECPrivateKey (RFC 5915; its public key is computed and,
 *          when the blob has one, compared). Such a key comes in as ECDSA (ECDSA_P256/P384/P521, or the generic ECDSA on another curve).
 *   DSA    id-dsa with its Dss-Parms, the private x (y is computed). Keys of up to 1024 bits with a 160-bit q become version 1 blobs, others
 *          version 2 (FIPS 186-3); the domain's seed is not in PKCS #8, so the blob's seed and counter are all ones ("none"), as Windows has them.
 * With an NCRYPTBUFFER_PKCS_SECRET (the password, UTF-16) the blob is an EncryptedPrivateKeyInfo. Export takes the scheme from
 * NCRYPTBUFFER_PKCS_ALG_OID (the dotted OID as text) and NCRYPTBUFFER_PKCS_ALG_PARAM (its parameters, DER); import from the blob. Schemes:
 *   PKCS #12 (RFC 7292 appendix C): pbeWithSHAAnd128BitRC4, 40BitRC4, 3-KeyTripleDES-CBC, 2-KeyTripleDES-CBC, 128BitRC2-CBC, 40BitRC2-CBC;
 *     the PKCS #12 key derivation with SHA-1 over the password as a BMPString (big-endian, two zero bytes at the end)
 *   PBES1 (RFC 8018 6.1): pbeWithMD5AndDES-CBC, MD5AndRC2-CBC, SHA1AndDES-CBC, SHA1AndRC2-CBC (PBKDF1, the password in UTF-8)
 *   PBES2 (RFC 8018 6.2): PBKDF2 with HMAC-SHA-1, -224, -256, -384 or -512, and AES-128/192/256-CBC, DES-EDE3-CBC, DES-CBC or RC2-CBC
 *     (the password in UTF-8)
 * Not here: DH and curve25519 keys (NTE_NOT_SUPPORTED, as Windows' provider has no PKCS #8 for them), explicit curve parameters
 * (NTE_NOT_SUPPORTED: bcrypt has only named curves), multi-prime RSA keys (NTE_NOT_SUPPORTED). */

/* ------------------------------------------------------------------------------------------------------------------------- DER */

/* A DER reader over bytes: each get takes one element off the front. */
typedef struct Der {
  const BYTE *p;
  DWORD n;
} Der;

/* The next element if it has `tag`: its content in `out`. */
static BOOL der_get(Der *d, BYTE tag, Der *out) {
  if (d->n < 2 || d->p[0] != tag) return FALSE;
  DWORD length = d->p[1], header = 2;
  if (length >= 0x80) {
    const DWORD bytes = length & 0x7F;
    if (!bytes || bytes > 3 || d->n - 2 < bytes) return FALSE;      /* (no indefinite lengths; nothing here is 16 MiB) */
    length = 0;
    for (DWORD i = 0; i < bytes; ++i) length = length << 8 | d->p[2 + i];
    header += bytes;
  }
  if (length > d->n - header) return FALSE;
  out->p = d->p + header;
  out->n = length;
  d->p += header + length;
  d->n -= header + length;
  return TRUE;
}
static BOOL der_peek(const Der *d, BYTE tag) { return d->n && d->p[0] == tag; }

/* A non-negative INTEGER, its leading zero bytes dropped (zero has none left). */
static BOOL der_uint(Der *d, Der *v) {
  if (!der_get(d, 0x02, v) || !v->n || (v->p[0] & 0x80)) return FALSE;
  while (v->n && !v->p[0]) { ++v->p; --v->n; }
  return TRUE;
}
static BOOL der_dword(Der *d, DWORD *out) {
  Der v;
  if (!der_uint(d, &v) || v.n > 4) return FALSE;
  DWORD x = 0;
  for (DWORD i = 0; i < v.n; ++i) x = x << 8 | v.p[i];
  *out = x;
  return TRUE;
}
static BOOL der_equal(Der v, const BYTE *bytes, DWORD n) {
  if (v.n != n) return FALSE;
  for (DWORD i = 0; i < n; ++i) if (v.p[i] != bytes[i]) return FALSE;
  return TRUE;
}
/* An integer's value right-aligned in `width` bytes (FALSE if it does not fit). */
static BOOL der_put_right(Der v, BYTE *out, DWORD width) {
  if (v.n > width) return FALSE;
  for (DWORD i = 0; i < width - v.n; ++i) out[i] = 0;
  copy(out + width - v.n, v.p, v.n);
  return TRUE;
}

/* A DER writer: a growing heap buffer (wiped when it moves or is freed: it holds private keys). */
typedef struct Out {
  BYTE *p;
  DWORD n, capacity;
  BOOL failed;
} Out;
#define OUT_LIMIT (1u << 22)

static void out_free(Out *o) {
  wipe_and_release(o->p, o->capacity);
  o->p = NULL;
  o->n = o->capacity = 0;
}
static void out_put(Out *o, const void *bytes, DWORD n) {
  if (o->failed) return;
  if (n > OUT_LIMIT - o->n) { o->failed = TRUE; return; }
  if (o->n + n > o->capacity) {
    DWORD capacity = o->capacity ? o->capacity : 64;
    while (capacity < o->n + n) capacity *= 2;
    BYTE *p = alloc(capacity);
    if (!p) { o->failed = TRUE; return; }
    if (o->n) copy(p, o->p, o->n);
    wipe_and_release(o->p, o->capacity);
    o->p = p;
    o->capacity = capacity;
  }
  copy(o->p + o->n, bytes, n);
  o->n += n;
}
static void out_tlv(Out *o, BYTE tag, const void *content, DWORD n) {
  BYTE header[5];
  DWORD h = 0;
  header[h++] = tag;
  if (n < 0x80) header[h++] = (BYTE)n;
  else if (n < 0x100) { header[h++] = 0x81; header[h++] = (BYTE)n; }
  else if (n < 0x10000) { header[h++] = 0x82; header[h++] = (BYTE)(n >> 8); header[h++] = (BYTE)n; }
  else { header[h++] = 0x83; header[h++] = (BYTE)(n >> 16); header[h++] = (BYTE)(n >> 8); header[h++] = (BYTE)n; }
  out_put(o, header, h);
  out_put(o, content, n);
}
/* An INTEGER of a big-endian unsigned number. */
static void out_uint(Out *o, const BYTE *be, DWORD n) {
  while (n && !*be) { ++be; --n; }
  const DWORD pad = !n || (be[0] & 0x80);
  BYTE header[5];
  DWORD h = 0, total = n + pad;
  header[h++] = 0x02;
  if (total < 0x80) header[h++] = (BYTE)total;
  else if (total < 0x100) { header[h++] = 0x81; header[h++] = (BYTE)total; }
  else { header[h++] = 0x82; header[h++] = (BYTE)(total >> 8); header[h++] = (BYTE)total; }
  if (pad) header[h++] = 0;
  out_put(o, header, h);
  out_put(o, be, n);
}
static void out_small(Out *o, BYTE v) { out_uint(o, &v, 1); }
/* `inner` as the content of an element of `tag` in `o`; `inner` is freed. */
static void out_wrap(Out *o, BYTE tag, Out *inner) {
  if (inner->failed) o->failed = TRUE;
  else out_tlv(o, tag, inner->p, inner->n);
  out_free(inner);
}

/* ------------------------------------------------------------------------------------------------------------------------- object identifiers */

static const BYTE kOidRsa[] = {0x2A, 0x86, 0x48, 0x86, 0xF7, 0x0D, 0x01, 0x01, 0x01};
static const BYTE kOidEc[] = {0x2A, 0x86, 0x48, 0xCE, 0x3D, 0x02, 0x01};
static const BYTE kOidDsa[] = {0x2A, 0x86, 0x48, 0xCE, 0x38, 0x04, 0x01};
static const BYTE kOidPbes2[] = {0x2A, 0x86, 0x48, 0x86, 0xF7, 0x0D, 0x01, 0x05, 0x0D};
static const BYTE kOidPbkdf2[] = {0x2A, 0x86, 0x48, 0x86, 0xF7, 0x0D, 0x01, 0x05, 0x0C};

/* The named curves: bcrypt's names (the first of a kernel number is the one given back), the kernel's number, the OID. */
static const struct NamedCurve {
  const WCHAR *name;
  BYTE kernel, oid_size;
  BYTE oid[9];
} kNamedCurves[] = {
    {L"nistP256", 0, 8, {0x2A, 0x86, 0x48, 0xCE, 0x3D, 0x03, 0x01, 0x07}},
    {L"secP256r1", 0, 8, {0x2A, 0x86, 0x48, 0xCE, 0x3D, 0x03, 0x01, 0x07}},
    {L"x962P256v1", 0, 8, {0x2A, 0x86, 0x48, 0xCE, 0x3D, 0x03, 0x01, 0x07}},
    {L"nistP384", 1, 5, {0x2B, 0x81, 0x04, 0x00, 0x22}},
    {L"secP384r1", 1, 5, {0x2B, 0x81, 0x04, 0x00, 0x22}},
    {L"nistP521", 2, 5, {0x2B, 0x81, 0x04, 0x00, 0x23}},
    {L"secP521r1", 2, 5, {0x2B, 0x81, 0x04, 0x00, 0x23}},
    {L"brainpoolP160r1", 4, 9, {0x2B, 0x24, 0x03, 0x03, 0x02, 0x08, 0x01, 0x01, 0x01}},
    {L"brainpoolP160t1", 5, 9, {0x2B, 0x24, 0x03, 0x03, 0x02, 0x08, 0x01, 0x01, 0x02}},
    {L"brainpoolP192r1", 6, 9, {0x2B, 0x24, 0x03, 0x03, 0x02, 0x08, 0x01, 0x01, 0x03}},
    {L"brainpoolP192t1", 7, 9, {0x2B, 0x24, 0x03, 0x03, 0x02, 0x08, 0x01, 0x01, 0x04}},
    {L"brainpoolP224r1", 8, 9, {0x2B, 0x24, 0x03, 0x03, 0x02, 0x08, 0x01, 0x01, 0x05}},
    {L"brainpoolP224t1", 9, 9, {0x2B, 0x24, 0x03, 0x03, 0x02, 0x08, 0x01, 0x01, 0x06}},
    {L"brainpoolP256r1", 10, 9, {0x2B, 0x24, 0x03, 0x03, 0x02, 0x08, 0x01, 0x01, 0x07}},
    {L"brainpoolP256t1", 11, 9, {0x2B, 0x24, 0x03, 0x03, 0x02, 0x08, 0x01, 0x01, 0x08}},
    {L"brainpoolP320r1", 12, 9, {0x2B, 0x24, 0x03, 0x03, 0x02, 0x08, 0x01, 0x01, 0x09}},
    {L"brainpoolP320t1", 13, 9, {0x2B, 0x24, 0x03, 0x03, 0x02, 0x08, 0x01, 0x01, 0x0A}},
    {L"brainpoolP384r1", 14, 9, {0x2B, 0x24, 0x03, 0x03, 0x02, 0x08, 0x01, 0x01, 0x0B}},
    {L"brainpoolP384t1", 15, 9, {0x2B, 0x24, 0x03, 0x03, 0x02, 0x08, 0x01, 0x01, 0x0C}},
    {L"brainpoolP512r1", 16, 9, {0x2B, 0x24, 0x03, 0x03, 0x02, 0x08, 0x01, 0x01, 0x0D}},
    {L"brainpoolP512t1", 17, 9, {0x2B, 0x24, 0x03, 0x03, 0x02, 0x08, 0x01, 0x01, 0x0E}},
    {L"nistP192", 18, 8, {0x2A, 0x86, 0x48, 0xCE, 0x3D, 0x03, 0x01, 0x01}},
    {L"secP192r1", 18, 8, {0x2A, 0x86, 0x48, 0xCE, 0x3D, 0x03, 0x01, 0x01}},
    {L"x962P192v1", 18, 8, {0x2A, 0x86, 0x48, 0xCE, 0x3D, 0x03, 0x01, 0x01}},
    {L"nistP224", 19, 5, {0x2B, 0x81, 0x04, 0x00, 0x21}},
    {L"secP224r1", 19, 5, {0x2B, 0x81, 0x04, 0x00, 0x21}},
    {L"secP192k1", 20, 5, {0x2B, 0x81, 0x04, 0x00, 0x1F}},
    {L"secP256k1", 21, 5, {0x2B, 0x81, 0x04, 0x00, 0x0A}},
    {L"x962P192v2", 22, 8, {0x2A, 0x86, 0x48, 0xCE, 0x3D, 0x03, 0x01, 0x02}},
    {L"x962P192v3", 23, 8, {0x2A, 0x86, 0x48, 0xCE, 0x3D, 0x03, 0x01, 0x03}},
    {L"x962P239v1", 24, 8, {0x2A, 0x86, 0x48, 0xCE, 0x3D, 0x03, 0x01, 0x04}},
    {L"x962P239v2", 25, 8, {0x2A, 0x86, 0x48, 0xCE, 0x3D, 0x03, 0x01, 0x05}},
    {L"x962P239v3", 26, 8, {0x2A, 0x86, 0x48, 0xCE, 0x3D, 0x03, 0x01, 0x06}},
};
#define NAMED_CURVES (sizeof kNamedCurves / sizeof kNamedCurves[0])

static const struct NamedCurve *curve_by_name(const WCHAR *name) {
  for (DWORD i = 0; i < NAMED_CURVES; ++i) if (wequal(name, kNamedCurves[i].name)) return &kNamedCurves[i];
  return NULL;
}
static const struct NamedCurve *curve_by_oid(Der oid) {
  for (DWORD i = 0; i < NAMED_CURVES; ++i) if (der_equal(oid, kNamedCurves[i].oid, kNamedCurves[i].oid_size)) return &kNamedCurves[i];
  return NULL;
}

/* A dotted OID ("1.2.840.113549.1.12.1.3") as DER content; FALSE if it is not one. */
static BOOL oid_from_text(const char *text, DWORD text_size, BYTE *out, DWORD capacity, DWORD *size) {
  ULONG64 arcs[32];
  DWORD count = 0, i = 0;
  while (i < text_size && text[i]) {
    if (count == 32 || (BYTE)(text[i] - '0') > 9) return FALSE;
    ULONG64 v = 0;
    while (i < text_size && (BYTE)(text[i] - '0') <= 9) {
      if (v > (0xFFFFFFFFull - 9) / 10) return FALSE;
      v = v * 10 + (DWORD)(text[i] - '0');
      ++i;
    }
    arcs[count++] = v;
    if (i < text_size && text[i] == '.') { ++i; if (i == text_size || !text[i]) return FALSE; }
    else if (i < text_size && text[i]) return FALSE;
  }
  if (count < 2 || arcs[0] > 2 || (arcs[0] < 2 && arcs[1] > 39)) return FALSE;
  DWORD n = 0;
  for (DWORD a = 1; a < count; ++a) {
    ULONG64 v = a == 1 ? arcs[0] * 40 + arcs[1] : arcs[a];
    BYTE bytes[10];
    DWORD k = 0;
    do { bytes[k++] = (BYTE)(v & 0x7F); v >>= 7; } while (v);
    if (n + k > capacity) return FALSE;
    while (k--) out[n++] = (BYTE)(bytes[k] | (k ? 0x80 : 0));
  }
  *size = n;
  return TRUE;
}

/* ------------------------------------------------------------------------------------------------------------------------- the keys */

/* RSA: BCRYPT_RSAFULLPRIVATE_BLOB <-> RSAPrivateKey. */
static void rsa_to_der(const BYTE *blob, DWORD size, Out *o, BOOL *ok) {
  const BCRYPT_RSAKEY_BLOB *hd = (const BCRYPT_RSAKEY_BLOB *)blob;
  *ok = FALSE;
  if (size < sizeof *hd) return;
  const DWORD e = hd->cbPublicExp, n = hd->cbModulus, p = hd->cbPrime1, q = hd->cbPrime2;
  if ((ULONG64)sizeof *hd + e + 2 * (ULONG64)n + 3 * (ULONG64)p + 2 * (ULONG64)q > size) return;
  const BYTE *at = blob + sizeof *hd;
  const BYTE *ve = at, *vn = ve + e, *vp = vn + n, *vq = vp + p, *vdp = vq + q, *vdq = vdp + p, *vqi = vdq + q, *vd = vqi + p;
  Out key = {0};
  out_small(&key, 0);
  out_uint(&key, vn, n);
  out_uint(&key, ve, e);
  out_uint(&key, vd, n);
  out_uint(&key, vp, p);
  out_uint(&key, vq, q);
  out_uint(&key, vdp, p);
  out_uint(&key, vdq, q);
  out_uint(&key, vqi, p);
  out_wrap(o, 0x30, &key);
  *ok = TRUE;
}

static SECURITY_STATUS rsa_from_der(Der key, BYTE **out, DWORD *out_size) {
  Der seq, version, n, e, d, p, q, dp, dq, qi;
  if (!der_get(&key, 0x30, &seq) || key.n || !der_uint(&seq, &version)) return (SECURITY_STATUS)NTE_BAD_DATA;
  if (version.n) return E_UNSUPPORTED;      /* (version 1: more than two primes) */
  if (!der_uint(&seq, &n) || !der_uint(&seq, &e) || !der_uint(&seq, &d) || !der_uint(&seq, &p) || !der_uint(&seq, &q) || !der_uint(&seq, &dp) ||
      !der_uint(&seq, &dq) || !der_uint(&seq, &qi) || seq.n || !n.n || !e.n || !p.n || !q.n || n.n > 2048 || e.n > 8)
    return (SECURITY_STATUS)NTE_BAD_DATA;
  DWORD bits = (n.n - 1) * 8;
  for (BYTE top = n.p[0]; top; top >>= 1) ++bits;
  const DWORD size = sizeof(BCRYPT_RSAKEY_BLOB) + e.n + 2 * n.n + 3 * p.n + 2 * q.n;
  BYTE *blob = alloc(size);
  if (!blob) return E_MEMORY;
  BCRYPT_RSAKEY_BLOB hd = {BCRYPT_RSAFULLPRIVATE_MAGIC, bits, e.n, n.n, p.n, q.n};
  copy(blob, &hd, sizeof hd);
  BYTE *at = blob + sizeof hd;
  BOOL ok = der_put_right(e, at, e.n);
  at += e.n;
  ok = ok && der_put_right(n, at, n.n);
  at += n.n;
  ok = ok && der_put_right(p, at, p.n);
  at += p.n;
  ok = ok && der_put_right(q, at, q.n);
  at += q.n;
  ok = ok && der_put_right(dp, at, p.n);
  at += p.n;
  ok = ok && der_put_right(dq, at, q.n);
  at += q.n;
  ok = ok && der_put_right(qi, at, p.n);
  at += p.n;
  ok = ok && der_put_right(d, at, n.n);
  if (!ok) { wipe_and_release(blob, size); return (SECURITY_STATUS)NTE_BAD_DATA; }
  *out = blob;
  *out_size = size;
  return ST_OK;
}

static DWORD curve_field(const struct NamedCurve *c, DWORD bits) { return c->kernel == 2 ? 66 : (bits + 7) / 8; }

/* The public point (04 || X || Y) of the private scalar `d` on a curve. */
static BOOL ec_public(const struct NamedCurve *c, const BYTE *d, DWORD field, BYTE *point) {
  ULONG64 w[14] = {6, 2, c->kernel, P(d), field, 0, 0, 0, 0, P(point), 0, 0, 0, 0};
  return NtTcosCrypto(w) >= 0;
}

/* EC: BCRYPT_ECCPRIVATE_BLOB -> the curve's OID (the algorithm's parameters) and an ECPrivateKey. */
static SECURITY_STATUS ec_to_der(Key *k, const BYTE *blob, DWORD size, Out *params, Out *o) {
  const struct NamedCurve *c = curve_by_name(k->curve ? k->curve : nist_curve(k->length) ? nist_curve(k->length) : L"");
  if (!c) return E_UNSUPPORTED;      /* (curve25519) */
  const BCRYPT_ECCKEY_BLOB *hd = (const BCRYPT_ECCKEY_BLOB *)blob;
  if (size < sizeof *hd || (ULONG64)sizeof *hd + 3 * (ULONG64)hd->cbKey > size || hd->cbKey > 66) return (SECURITY_STATUS)NTE_BAD_DATA;
  const DWORD f = hd->cbKey;
  const BYTE *x = blob + sizeof *hd;
  out_tlv(params, 0x06, c->oid, c->oid_size);
  Out key = {0}, pub = {0}, bits = {0};
  out_small(&key, 1);
  out_tlv(&key, 0x04, x + 2 * f, f);      /* (the scalar at the field's size, as RFC 5915 has it) */
  static const BYTE prefix[2] = {0x00, 0x04};      /* (no unused bits; an uncompressed point) */
  out_put(&bits, prefix, 2);
  out_put(&bits, x, 2 * f);
  out_wrap(&pub, 0x03, &bits);
  out_wrap(&key, 0xA1, &pub);
  out_wrap(o, 0x30, &key);
  return ST_OK;
}

static SECURITY_STATUS ec_from_der(Der params, Der key, int *alg, const WCHAR **curve, BYTE **out, DWORD *out_size) {
  Der oid, seq, version, d;
  if (der_peek(&params, 0x30)) return E_UNSUPPORTED;      /* (explicit curve parameters) */
  if (!der_get(&params, 0x06, &oid) || params.n) return (SECURITY_STATUS)NTE_BAD_DATA;
  const struct NamedCurve *c = curve_by_oid(oid);
  if (!c) return E_UNSUPPORTED;
  if (!der_get(&key, 0x30, &seq) || key.n || !der_uint(&seq, &version) || version.n != 1 || version.p[0] != 1 || !der_get(&seq, 0x04, &d)) return (SECURITY_STATUS)NTE_BAD_DATA;
  /* the curve's bits from bcrypt (the generic provider on it) */
  BCRYPT_ALG_HANDLE h = open_curve(ALG_ECDSA, c->name);
  const DWORD bits = h ? provider_bits(h) : 0;
  if (h) BCryptCloseAlgorithmProvider(h, 0);
  if (!bits) return E_UNSUPPORTED;
  const DWORD f = curve_field(c, bits);
  Der inner_params, public_key;
  BOOL has_public = FALSE;
  if (der_peek(&seq, 0xA0)) {      /* [0] the curve again: it must be the same */
    Der again;
    if (!der_get(&seq, 0xA0, &inner_params) || !der_get(&inner_params, 0x06, &again) || inner_params.n || !der_equal(again, oid.p, oid.n)) return (SECURITY_STATUS)NTE_BAD_DATA;
  }
  if (der_peek(&seq, 0xA1)) {
    Der wrapper;
    if (!der_get(&seq, 0xA1, &wrapper) || !der_get(&wrapper, 0x03, &public_key) || wrapper.n) return (SECURITY_STATUS)NTE_BAD_DATA;
    has_public = TRUE;
  }
  if (seq.n || d.n > f || !d.n) return (SECURITY_STATUS)NTE_BAD_DATA;
  const DWORD size = sizeof(BCRYPT_ECCKEY_BLOB) + 3 * f;
  BYTE *blob = alloc(size);
  if (!blob) return E_MEMORY;
  const BOOL nist = c->kernel <= 2;
  static const DWORD nist_magic[3] = {BCRYPT_ECDSA_PRIVATE_P256_MAGIC, BCRYPT_ECDSA_PRIVATE_P384_MAGIC, BCRYPT_ECDSA_PRIVATE_P521_MAGIC};
  BCRYPT_ECCKEY_BLOB hd = {nist ? nist_magic[c->kernel] : BCRYPT_ECDSA_PRIVATE_GENERIC_MAGIC, f};
  copy(blob, &hd, sizeof hd);
  BYTE *scalar = blob + sizeof hd + 2 * f;
  der_put_right(d, scalar, f);
  BYTE point[1 + 2 * 66];
  BOOL ok = ec_public(c, scalar, f, point);
  if (ok && has_public) ok = public_key.n == 2 + 2 * f && public_key.p[0] == 0 && public_key.p[1] == 4 && der_equal((Der){public_key.p + 2, 2 * f}, point + 1, 2 * f);
  if (!ok) { wipe_and_release(blob, size); return (SECURITY_STATUS)NTE_BAD_DATA; }
  copy(blob + sizeof hd, point + 1, 2 * f);
  *alg = nist ? (c->kernel == 0 ? ALG_ECDSA_P256 : c->kernel == 1 ? ALG_ECDSA_P384 : ALG_ECDSA_P521) : ALG_ECDSA;
  *curve = nist ? NULL : c->name;
  *out = blob;
  *out_size = size;
  return ST_OK;
}

/* DSA: BCRYPT_DSA_PRIVATE_BLOB (version 1 or 2) -> Dss-Parms (the algorithm's parameters) and the private x. */
static SECURITY_STATUS dsa_to_der(const BYTE *blob, DWORD size, Out *params, Out *o) {
  if (size < sizeof(BCRYPT_DSA_KEY_BLOB)) return (SECURITY_STATUS)NTE_BAD_DATA;
  const DWORD magic = get32(blob), n = get32(blob + 4);
  DWORD qs = 20, q_at = 32, data_at = sizeof(BCRYPT_DSA_KEY_BLOB);
  if (magic == BCRYPT_DSA_PRIVATE_MAGIC_V2) {
    const BCRYPT_DSA_KEY_BLOB_V2 *h2 = (const BCRYPT_DSA_KEY_BLOB_V2 *)blob;
    if (size < sizeof *h2 || h2->cbGroupSize > 32 || h2->cbSeedLength > 32) return (SECURITY_STATUS)NTE_BAD_DATA;
    qs = h2->cbGroupSize;
    q_at = sizeof *h2 + h2->cbSeedLength;
    data_at = q_at + qs;
  } else if (magic != BCRYPT_DSA_PRIVATE_MAGIC) {
    return (SECURITY_STATUS)NTE_BAD_DATA;
  }
  if (n > 384 || (ULONG64)data_at + 3 * (ULONG64)n + qs > size) return (SECURITY_STATUS)NTE_BAD_DATA;
  const BYTE *p = blob + data_at, *g = p + n, *x = g + 2 * n;
  Out seq = {0};
  out_uint(&seq, p, n);
  out_uint(&seq, blob + q_at, qs);
  out_uint(&seq, g, n);
  out_wrap(params, 0x30, &seq);
  out_uint(o, x, qs);
  return ST_OK;
}

static SECURITY_STATUS dsa_from_der(Der params, Der key, BYTE **out, DWORD *out_size) {
  Der seq, p, q, g, x;
  if (!der_get(&params, 0x30, &seq) || params.n || !der_uint(&seq, &p) || !der_uint(&seq, &q) || !der_uint(&seq, &g) || seq.n) return (SECURITY_STATUS)NTE_BAD_DATA;
  if (!der_uint(&key, &x) || key.n) return (SECURITY_STATUS)NTE_BAD_DATA;
  const DWORD n = p.n, qs = q.n;
  if (n % 8 || n < 64 || n > 384 || (qs != 20 && qs != 28 && qs != 32) || g.n > n || x.n > qs || !x.n) return (SECURITY_STATUS)NTE_BAD_DATA;
  const BOOL v2 = n > 128 || qs != 20;
  if (v2 && n < 128) return (SECURITY_STATUS)NTE_BAD_DATA;
  const DWORD header = v2 ? sizeof(BCRYPT_DSA_KEY_BLOB_V2) + qs : sizeof(BCRYPT_DSA_KEY_BLOB);
  const DWORD size = header + (v2 ? qs : 0) + 3 * n + qs;
  BYTE *blob = alloc(size);
  if (!blob) return E_MEMORY;
  BYTE *q_at;
  if (v2) {
    BCRYPT_DSA_KEY_BLOB_V2 h2;
    h2.dwMagic = BCRYPT_DSA_PRIVATE_MAGIC_V2;
    h2.cbKey = n;
    h2.hashAlgorithm = qs == 20 ? DSA_HASH_ALGORITHM_SHA1 : DSA_HASH_ALGORITHM_SHA256;
    h2.standardVersion = DSA_FIPS186_3;
    h2.cbSeedLength = qs;
    h2.cbGroupSize = qs;
    for (int i = 0; i < 4; ++i) h2.Count[i] = 0xFF;
    copy(blob, &h2, sizeof h2);
    for (DWORD i = 0; i < qs; ++i) blob[sizeof h2 + i] = 0xFF;      /* (no seed: PKCS #8 does not carry it) */
    q_at = blob + sizeof h2 + qs;
  } else {
    BCRYPT_DSA_KEY_BLOB h1;
    h1.dwMagic = BCRYPT_DSA_PRIVATE_MAGIC;
    h1.cbKey = n;
    for (int i = 0; i < 4; ++i) h1.Count[i] = 0xFF;
    for (int i = 0; i < 20; ++i) h1.Seed[i] = 0xFF;
    der_put_right(q, h1.q, 20);
    copy(blob, &h1, sizeof h1);
    q_at = blob + 32;
  }
  der_put_right(q, q_at, qs);
  BYTE *vp = q_at + qs, *vg = vp + n, *vy = vg + n, *vx = vy + n;
  der_put_right(p, vp, n);
  der_put_right(g, vg, n);
  der_put_right(x, vx, qs);
  /* y = g^x mod p (the kernel's constant-time power: x is secret) */
  ULONG64 w[14] = {13, P(vp), n, P(vg), n, P(vx), qs, P(vy), 1, 0, 0, 0, 0, 0};
  if (NtTcosCrypto(w) < 0) { wipe_and_release(blob, size); return (SECURITY_STATUS)NTE_BAD_DATA; }
  *out = blob;
  *out_size = size;
  return ST_OK;
}

/* ------------------------------------------------------------------------------------------------------------------------- password-based encryption */

/* The password of an NCRYPTBUFFER_PKCS_SECRET: UTF-16, with or without its terminating NUL. */
typedef struct Password {
  const WCHAR *text;
  DWORD chars;
} Password;
static BOOL password_of(const NCryptBuffer *b, Password *pw) {
  if (b->cbBuffer % 2) return FALSE;
  pw->text = b->pvBuffer;
  pw->chars = b->cbBuffer / 2;
  if (pw->chars && !pw->text[pw->chars - 1]) --pw->chars;
  return TRUE;
}
/* The password in UTF-8 (PBES1, PBES2); heap, wiped by the caller. */
static BYTE *password_utf8(const Password *pw, DWORD *size) {
  int n = pw->chars ? WideCharToMultiByte(CP_UTF8, 0, pw->text, (int)pw->chars, NULL, 0, NULL, NULL) : 0;
  if (pw->chars && n <= 0) return NULL;
  BYTE *s = alloc((SIZE_T)n);
  if (s && n && WideCharToMultiByte(CP_UTF8, 0, pw->text, (int)pw->chars, (LPSTR)s, n, NULL, NULL) != n) { release(s); return NULL; }
  *size = (DWORD)n;
  return s;
}

static BCRYPT_ALG_HANDLE pbe_handles[8];
enum { PH_SHA1, PH_MD5, PH_RC4, PH_DES, PH_3DES, PH_3DES_112, PH_RC2, PH_AES };
static BCRYPT_ALG_HANDLE pbe_alg(int which) {
  static const WCHAR *const names[8] = {L"SHA1", L"MD5", L"RC4", L"DES", L"3DES", L"3DES_112", L"RC2", L"AES"};
  return open_alg(&pbe_handles[which], names[which]);
}

/* What a scheme encrypts with. */
typedef struct Cipher {
  int alg;              /* PH_RC4 .. PH_AES */
  DWORD key_size, block, effective_bits;      /* (block 0: a stream cipher; effective_bits: RC2's) */
  BYTE key[32], iv[16];
} Cipher;

/* Encrypts or decrypts `in` with a scheme's key and IV (block padding for the block ciphers); `out` is heap, wiped by the caller. */
static SECURITY_STATUS pbe_crypt(Cipher *c, const BYTE *in, DWORD size, BOOL encrypt, BYTE **out, DWORD *out_size) {
  BCRYPT_ALG_HANDLE alg = pbe_alg(c->alg);
  BCRYPT_KEY_HANDLE key;
  if (!alg) return E_UNSUPPORTED;
  if (!encrypt && c->block && (!size || size % c->block)) return (SECURITY_STATUS)NTE_BAD_DATA;
  NTSTATUS s = BCryptGenerateSymmetricKey(alg, &key, NULL, 0, c->key, c->key_size, 0);
  if (s < 0) return from_nt(s);
  if (c->effective_bits) s = BCryptSetProperty(key, BCRYPT_EFFECTIVE_KEY_LENGTH, (PUCHAR)&c->effective_bits, sizeof(DWORD), 0);
  const DWORD capacity = size + (c->block ? c->block : 0);
  BYTE *buffer = s >= 0 ? alloc(capacity) : NULL;
  ULONG made = 0;
  if (s >= 0 && !buffer) s = (NTSTATUS)0xC0000017;
  if (s >= 0) {
    const ULONG flags = c->block ? BCRYPT_BLOCK_PADDING : 0;
    BYTE iv[16];
    copy(iv, c->iv, sizeof iv);
    s = encrypt ? BCryptEncrypt(key, (PUCHAR)in, size, NULL, c->block ? iv : NULL, c->block, buffer, capacity, &made, flags)
                : BCryptDecrypt(key, (PUCHAR)in, size, NULL, c->block ? iv : NULL, c->block, buffer, capacity, &made, flags);
  }
  BCryptDestroyKey(key);
  if (s < 0) {
    wipe_and_release(buffer, capacity);
    return encrypt ? from_nt(s) : (SECURITY_STATUS)NTE_BAD_DATA;      /* (a wrong password shows as bad padding) */
  }
  *out = buffer;
  *out_size = made;
  return ST_OK;
}

/* The PKCS #12 key derivation (RFC 7292 appendix B.2) with SHA-1: `n` bytes of material `id` (1 key, 2 IV) from the BMPString password. */
static BOOL pkcs12_derive(const BYTE *password, DWORD password_size, Der salt, DWORD iterations, BYTE id, BYTE *out, DWORD n) {
  enum { U = 20, V = 64 };
  BCRYPT_ALG_HANDLE sha1 = pbe_alg(PH_SHA1);
  if (!sha1 || !iterations) return FALSE;
  const DWORD s_len = salt.n ? V * ((salt.n + V - 1) / V) : 0, p_len = password_size ? V * ((password_size + V - 1) / V) : 0;
  const DWORD i_len = s_len + p_len;
  BYTE *block = alloc(V + i_len);      /* D || I */
  if (!block) return FALSE;
  BYTE *d = block, *i_ = block + V;
  for (DWORD k = 0; k < V; ++k) d[k] = id;
  for (DWORD k = 0; k < s_len; ++k) i_[k] = salt.p[k % salt.n];
  for (DWORD k = 0; k < p_len; ++k) i_[s_len + k] = password[k % password_size];
  BOOL ok = TRUE;
  for (DWORD done = 0; ok && done < n;) {
    BYTE a[U];
    ok = BCryptHash(sha1, NULL, 0, block, V + i_len, a, U) >= 0;
    for (DWORD r = 1; ok && r < iterations; ++r) ok = BCryptHash(sha1, NULL, 0, a, U, a, U) >= 0;
    if (!ok) break;
    const DWORD take = n - done < U ? n - done : U;
    copy(out + done, a, take);
    done += take;
    if (done == n) { wipe(a, sizeof a); break; }
    /* I_j = (I_j + B + 1) mod 2^(8v), B being A repeated to v bytes */
    for (DWORD j = 0; j < i_len; j += V) {
      unsigned carry = 1;
      for (int k = V - 1; k >= 0; --k) {
        carry += (unsigned)i_[j + (DWORD)k] + a[(DWORD)k % U];
        i_[j + (DWORD)k] = (BYTE)carry;
        carry >>= 8;
      }
    }
    wipe(a, sizeof a);
  }
  wipe_and_release(block, V + i_len);
  return ok;
}

/* PBKDF1 (RFC 8018 5.1) with MD5 or SHA-1, 16 bytes: the DES or RC2 key and the IV. */
static BOOL pbkdf1(int hash, const BYTE *password, DWORD password_size, Der salt, DWORD iterations, BYTE out[16]) {
  BCRYPT_ALG_HANDLE h = pbe_alg(hash);
  const DWORD hash_size = hash == PH_MD5 ? 16 : 20;
  if (!h || !iterations || salt.n != 8) return FALSE;
  BYTE *first = alloc(password_size + 8), t[20];
  if (!first) return FALSE;
  if (password_size) copy(first, password, password_size);
  copy(first + password_size, salt.p, 8);
  BOOL ok = BCryptHash(h, NULL, 0, first, password_size + 8, t, hash_size) >= 0;
  wipe_and_release(first, password_size + 8);
  for (DWORD r = 1; ok && r < iterations; ++r) ok = BCryptHash(h, NULL, 0, t, hash_size, t, hash_size) >= 0;
  if (ok) copy(out, t, 16);
  wipe(t, sizeof t);
  return ok;
}

/* PBKDF2 by the kernel (it has HMAC-SHA-224, which bcrypt does not): kernel hash codes 1 SHA-1, 2 SHA-256, 3 SHA-384, 4 SHA-512, 5 SHA-224. */
static BOOL pbkdf2(DWORD hash, const BYTE *password, DWORD password_size, Der salt, DWORD iterations, BYTE *out, DWORD n) {
  static const BYTE nothing = 0;
  ULONG64 w[14] = {2, hash, P(password_size ? password : &nothing), password_size, P(salt.n ? salt.p : &nothing), salt.n, iterations, P(out), n, 0, 0, 0, 0, 0};
  return iterations && NtTcosCrypto(w) >= 0;
}

/* The OIDs of the schemes (the last arc of a family where they share the rest). */
static const BYTE kOidPkcs12Pbe[] = {0x2A, 0x86, 0x48, 0x86, 0xF7, 0x0D, 0x01, 0x0C, 0x01};      /* 1.2.840.113549.1.12.1.n */
static const BYTE kOidPbes1[] = {0x2A, 0x86, 0x48, 0x86, 0xF7, 0x0D, 0x01, 0x05};            /* 1.2.840.113549.1.5.n */
static const BYTE kOidHmac[] = {0x2A, 0x86, 0x48, 0x86, 0xF7, 0x0D, 0x02};                   /* 1.2.840.113549.2.n: 7 SHA-1, 8 SHA-224, 9 SHA-256, ... */
static const BYTE kOidAesCbc[] = {0x60, 0x86, 0x48, 0x01, 0x65, 0x03, 0x04, 0x01};          /* 2.16.840.1.101.3.4.1.n: 2, 22, 42 */
static const BYTE kOidDesEde3Cbc[] = {0x2A, 0x86, 0x48, 0x86, 0xF7, 0x0D, 0x03, 0x07};
static const BYTE kOidRc2Cbc[] = {0x2A, 0x86, 0x48, 0x86, 0xF7, 0x0D, 0x03, 0x02};
static const BYTE kOidDesCbc[] = {0x2B, 0x0E, 0x03, 0x02, 0x07};

static BOOL oid_in(Der oid, const BYTE *family, DWORD family_size, BYTE *last) {
  if (oid.n != family_size + 1) return FALSE;
  for (DWORD i = 0; i < family_size; ++i) if (oid.p[i] != family[i]) return FALSE;
  *last = oid.p[family_size];
  return TRUE;
}

/* RC2-CBC's parameter version -> effective bits (RFC 8018 B.2.3; none: 32). */
static DWORD rc2_bits(DWORD version) { return version == 160 ? 40 : version == 120 ? 64 : version == 58 ? 128 : version >= 256 ? version : 0; }

/* A scheme's key and IV from its OID and parameters and the password. */
static SECURITY_STATUS pbe_setup(Der oid, Der params, const Password *pw, Cipher *c) {
  BYTE last;
  c->effective_bits = 0;
  for (int i = 0; i < 16; ++i) c->iv[i] = 0;
  if (oid_in(oid, kOidPkcs12Pbe, sizeof kOidPkcs12Pbe, &last)) {
    /* PKCS12PBEParams: salt, iterations */
    Der seq, salt;
    DWORD iterations;
    if (!der_get(&params, 0x30, &seq) || params.n || !der_get(&seq, 0x04, &salt) || !der_dword(&seq, &iterations) || seq.n || !iterations) return (SECURITY_STATUS)NTE_BAD_DATA;
    switch (last) {
      case 1: c->alg = PH_RC4; c->key_size = 16; c->block = 0; break;
      case 2: c->alg = PH_RC4; c->key_size = 5; c->block = 0; break;
      case 3: c->alg = PH_3DES; c->key_size = 24; c->block = 8; break;
      case 4: c->alg = PH_3DES_112; c->key_size = 16; c->block = 8; break;
      case 5: c->alg = PH_RC2; c->key_size = 16; c->block = 8; c->effective_bits = 128; break;
      case 6: c->alg = PH_RC2; c->key_size = 5; c->block = 8; c->effective_bits = 40; break;
      default: return E_UNSUPPORTED;
    }
    /* the password as a BMPString: big-endian UTF-16 and two zero bytes (none at all for no password) */
    const DWORD size = pw->text ? (pw->chars + 1) * 2 : 0;
    BYTE *bmp = alloc(size);
    if (!bmp) return E_MEMORY;
    for (DWORD i = 0; i < pw->chars; ++i) { bmp[2 * i] = (BYTE)(pw->text[i] >> 8); bmp[2 * i + 1] = (BYTE)pw->text[i]; }
    BOOL ok = pkcs12_derive(bmp, size, salt, iterations, 1, c->key, c->key_size) && (!c->block || pkcs12_derive(bmp, size, salt, iterations, 2, c->iv, c->block));
    wipe_and_release(bmp, size);
    return ok ? ST_OK : (SECURITY_STATUS)NTE_FAIL;
  }
  DWORD utf8_size = 0;
  if (oid_in(oid, kOidPbes1, sizeof kOidPbes1, &last) && last != 12 && last != 13) {
    /* PBEParameter: an 8-byte salt, iterations */
    int hash;
    switch (last) {
      case 3: hash = PH_MD5; c->alg = PH_DES; break;
      case 6: hash = PH_MD5; c->alg = PH_RC2; c->effective_bits = 64; break;
      case 10: hash = PH_SHA1; c->alg = PH_DES; break;
      case 11: hash = PH_SHA1; c->alg = PH_RC2; c->effective_bits = 64; break;
      default: return E_UNSUPPORTED;
    }
    Der seq, salt;
    DWORD iterations;
    if (!der_get(&params, 0x30, &seq) || params.n || !der_get(&seq, 0x04, &salt) || salt.n != 8 || !der_dword(&seq, &iterations) || seq.n || !iterations)
      return (SECURITY_STATUS)NTE_BAD_DATA;
    c->key_size = 8;
    c->block = 8;
    BYTE *utf8 = password_utf8(pw, &utf8_size), dk[16];
    if (!utf8) return E_MEMORY;
    BOOL ok = pbkdf1(hash, utf8, utf8_size, salt, iterations, dk);
    wipe_and_release(utf8, utf8_size);
    if (!ok) return (SECURITY_STATUS)NTE_FAIL;
    copy(c->key, dk, 8);
    copy(c->iv, dk + 8, 8);
    wipe(dk, sizeof dk);
    return ST_OK;
  }
  if (!der_equal(oid, kOidPbes2, sizeof kOidPbes2)) return E_UNSUPPORTED;
  /* PBES2-params: keyDerivationFunc (PBKDF2 and its parameters), encryptionScheme (a cipher and its IV) */
  Der seq, kdf, kdf_oid, kdf_params, scheme, scheme_oid, salt;
  DWORD iterations, key_length = 0, hash = 1;
  if (!der_get(&params, 0x30, &seq) || params.n || !der_get(&seq, 0x30, &kdf) || !der_get(&seq, 0x30, &scheme) || seq.n) return (SECURITY_STATUS)NTE_BAD_DATA;
  if (!der_get(&kdf, 0x06, &kdf_oid) || !der_equal(kdf_oid, kOidPbkdf2, sizeof kOidPbkdf2)) return E_UNSUPPORTED;
  if (!der_get(&kdf, 0x30, &kdf_params) || kdf.n || !der_get(&kdf_params, 0x04, &salt) || !der_dword(&kdf_params, &iterations) || !iterations)
    return (SECURITY_STATUS)NTE_BAD_DATA;
  if (der_peek(&kdf_params, 0x02) && (!der_dword(&kdf_params, &key_length) || !key_length || key_length > 32)) return (SECURITY_STATUS)NTE_BAD_DATA;
  if (der_peek(&kdf_params, 0x30)) {
    Der prf, prf_oid, null_;
    if (!der_get(&kdf_params, 0x30, &prf) || !der_get(&prf, 0x06, &prf_oid) || (prf.n && (!der_get(&prf, 0x05, &null_) || null_.n || prf.n)))
      return (SECURITY_STATUS)NTE_BAD_DATA;
    if (!oid_in(prf_oid, kOidHmac, sizeof kOidHmac, &last) || last < 7 || last > 11) return E_UNSUPPORTED;
    static const DWORD kernel_hash[5] = {1, 5, 2, 3, 4};      /* (SHA-1, SHA-224, SHA-256, SHA-384, SHA-512) */
    hash = kernel_hash[last - 7];
  }
  if (kdf_params.n) return (SECURITY_STATUS)NTE_BAD_DATA;
  if (!der_get(&scheme, 0x06, &scheme_oid)) return (SECURITY_STATUS)NTE_BAD_DATA;
  Der iv;
  if (oid_in(scheme_oid, kOidAesCbc, sizeof kOidAesCbc, &last) && (last == 2 || last == 22 || last == 42)) {
    c->alg = PH_AES;
    c->key_size = last == 2 ? 16 : last == 22 ? 24 : 32;
    c->block = 16;
    if (!der_get(&scheme, 0x04, &iv)) return (SECURITY_STATUS)NTE_BAD_DATA;
  } else if (der_equal(scheme_oid, kOidDesEde3Cbc, sizeof kOidDesEde3Cbc) || der_equal(scheme_oid, kOidDesCbc, sizeof kOidDesCbc)) {
    const BOOL triple = scheme_oid.n == sizeof kOidDesEde3Cbc;
    c->alg = triple ? PH_3DES : PH_DES;
    c->key_size = triple ? 24 : 8;
    c->block = 8;
    if (!der_get(&scheme, 0x04, &iv)) return (SECURITY_STATUS)NTE_BAD_DATA;
  } else if (der_equal(scheme_oid, kOidRc2Cbc, sizeof kOidRc2Cbc)) {
    /* RC2-CBC-Parameter: an optional version (the effective key bits), the IV; the key's length from PBKDF2's parameters (16 bytes if none) */
    Der rc2;
    DWORD version = 0;
    if (!der_get(&scheme, 0x30, &rc2)) return (SECURITY_STATUS)NTE_BAD_DATA;
    if (der_peek(&rc2, 0x02) && !der_dword(&rc2, &version)) return (SECURITY_STATUS)NTE_BAD_DATA;
    if (!der_get(&rc2, 0x04, &iv) || rc2.n) return (SECURITY_STATUS)NTE_BAD_DATA;
    c->alg = PH_RC2;
    c->key_size = key_length ? key_length : 16;
    c->block = 8;
    c->effective_bits = version ? rc2_bits(version) : 32;
    if (!c->effective_bits || c->key_size < 2 || c->key_size > 16) return E_UNSUPPORTED;
    key_length = c->key_size;
  } else {
    return E_UNSUPPORTED;
  }
  if (scheme.n || iv.n != c->block || (key_length && key_length != c->key_size)) return (SECURITY_STATUS)NTE_BAD_DATA;
  copy(c->iv, iv.p, iv.n);
  BYTE *utf8 = password_utf8(pw, &utf8_size);
  if (!utf8) return E_MEMORY;
  BOOL ok = pbkdf2(hash, utf8, utf8_size, salt, iterations, c->key, c->key_size);
  wipe_and_release(utf8, utf8_size);
  return ok ? ST_OK : (SECURITY_STATUS)NTE_FAIL;
}

/* ------------------------------------------------------------------------------------------------------------------------- import and export */

/* A PKCS #8 blob (encrypted with the secret's password if there is one) as one of bcrypt's private blobs: the algorithm, the curve of a generic
 * ECDSA key, bcrypt's blob type, and the blob (heap; wiped by the caller). */
static SECURITY_STATUS pkcs8_import(const BYTE *data, DWORD size, const NCryptBuffer *secret, int *alg, const WCHAR **curve, const WCHAR **type, BYTE **out,
                                    DWORD *out_size) {
  Der all = {data, size}, outer;
  BYTE *plain = NULL;
  DWORD plain_size = 0;
  if (!der_get(&all, 0x30, &outer) || all.n) return (SECURITY_STATUS)NTE_BAD_DATA;
  if (der_peek(&outer, 0x30)) {
    /* EncryptedPrivateKeyInfo: the scheme, then the encrypted PrivateKeyInfo */
    Der scheme, scheme_oid, encrypted;
    Password pw;
    if (!secret || !password_of(secret, &pw)) return (SECURITY_STATUS)NTE_BAD_DATA;      /* (an encrypted blob needs its password) */
    if (!der_get(&outer, 0x30, &scheme) || !der_get(&outer, 0x04, &encrypted) || outer.n || !der_get(&scheme, 0x06, &scheme_oid)) return (SECURITY_STATUS)NTE_BAD_DATA;
    Cipher c;
    SECURITY_STATUS r = pbe_setup(scheme_oid, scheme, &pw, &c);
    if (r == ST_OK) r = pbe_crypt(&c, encrypted.p, encrypted.n, FALSE, &plain, &plain_size);
    wipe(&c, sizeof c);
    if (r != ST_OK) return r;
    all.p = plain;
    all.n = plain_size;
    if (!der_get(&all, 0x30, &outer) || all.n) { wipe_and_release(plain, plain_size); return (SECURITY_STATUS)NTE_BAD_DATA; }
  }
  /* PrivateKeyInfo / OneAsymmetricKey: version, algorithm, the private key, [0] attributes, [1] the public key (version 1) */
  Der version, algorithm, oid, key;
  SECURITY_STATUS r = (SECURITY_STATUS)NTE_BAD_DATA;
  if (der_uint(&outer, &version) && version.n <= 1 && (!version.n || version.p[0] == 1) && der_get(&outer, 0x30, &algorithm) && der_get(&algorithm, 0x06, &oid) &&
      der_get(&outer, 0x04, &key)) {
    Der skipped;
    BOOL ok = TRUE;
    if (der_peek(&outer, 0xA0)) ok = der_get(&outer, 0xA0, &skipped);
    if (ok && der_peek(&outer, 0x81)) ok = version.n && der_get(&outer, 0x81, &skipped);
    if (ok && !outer.n) {
      if (der_equal(oid, kOidRsa, sizeof kOidRsa)) {
        Der null_;
        if (!algorithm.n || (der_get(&algorithm, 0x05, &null_) && !null_.n && !algorithm.n)) {
          r = rsa_from_der(key, out, out_size);
          *alg = ALG_RSA;
          *curve = NULL;
          *type = BCRYPT_RSAFULLPRIVATE_BLOB;
        }
      } else if (der_equal(oid, kOidEc, sizeof kOidEc)) {
        r = ec_from_der(algorithm, key, alg, curve, out, out_size);
        *type = BCRYPT_ECCPRIVATE_BLOB;
      } else if (der_equal(oid, kOidDsa, sizeof kOidDsa)) {
        r = dsa_from_der(algorithm, key, out, out_size);
        *alg = ALG_DSA;
        *curve = NULL;
        *type = BCRYPT_DSA_PRIVATE_BLOB;
      } else {
        r = E_UNSUPPORTED;      /* (DH, X25519 and other algorithms) */
      }
    }
  }
  if (plain) wipe_and_release(plain, plain_size);
  return r;
}

/* A key's PKCS #8 blob: a PrivateKeyInfo, or with an NCRYPTBUFFER_PKCS_SECRET an EncryptedPrivateKeyInfo in the scheme of NCRYPTBUFFER_PKCS_ALG_OID
 * and NCRYPTBUFFER_PKCS_ALG_PARAM. Heap; wiped by the caller. */
static SECURITY_STATUS pkcs8_export(Key *k, const NCryptBufferDesc *parameters, BYTE **out, DWORD *out_size) {
  const NCryptBuffer *secret = NULL, *alg_oid = NULL, *alg_param = NULL;
  for (ULONG i = 0; parameters && i < parameters->cBuffers; ++i) {
    const NCryptBuffer *b = &parameters->pBuffers[i];
    if (b->BufferType == NCRYPTBUFFER_PKCS_SECRET) secret = b;
    else if (b->BufferType == NCRYPTBUFFER_PKCS_ALG_OID) alg_oid = b;
    else if (b->BufferType == NCRYPTBUFFER_PKCS_ALG_PARAM) alg_param = b;
  }
  if (k->alg != ALG_RSA && !is_ec(k->alg) && k->alg != ALG_DSA) return E_UNSUPPORTED;      /* (DH: none in PKCS #8 here) */
  if (secret && (!alg_oid || !alg_oid->pvBuffer || !alg_oid->cbBuffer || (alg_param && alg_param->cbBuffer && !alg_param->pvBuffer))) return E_PARAM;
  BYTE *blob;
  DWORD blob_size;
  SECURITY_STATUS r = export_private(k, &blob, &blob_size);
  if (r != ST_OK) return r;
  Out info = {0}, algorithm = {0}, params = {0}, key = {0};
  out_small(&info, 0);
  if (k->alg == ALG_RSA) {
    BOOL ok;
    rsa_to_der(blob, blob_size, &key, &ok);
    if (!ok) r = (SECURITY_STATUS)NTE_BAD_DATA;
    out_tlv(&algorithm, 0x06, kOidRsa, sizeof kOidRsa);
    out_tlv(&algorithm, 0x05, NULL, 0);
  } else {
    r = is_ec(k->alg) ? ec_to_der(k, blob, blob_size, &params, &key) : dsa_to_der(blob, blob_size, &params, &key);
    out_tlv(&algorithm, 0x06, is_ec(k->alg) ? kOidEc : kOidDsa, is_ec(k->alg) ? sizeof kOidEc : sizeof kOidDsa);
    if (!params.failed) out_put(&algorithm, params.p, params.n);
    else algorithm.failed = TRUE;
    out_free(&params);
  }
  wipe_and_release(blob, blob_size);
  out_wrap(&info, 0x30, &algorithm);
  out_wrap(&info, 0x04, &key);
  Out whole = {0};
  out_wrap(&whole, 0x30, &info);
  if (r == ST_OK && whole.failed) r = E_MEMORY;
  if (r != ST_OK || !secret) {
    if (r != ST_OK) { out_free(&whole); return r; }
    *out = whole.p;
    *out_size = whole.n;
    return ST_OK;
  }
  /* encrypted: the scheme's OID (text) and parameters (DER) as the caller gave them, then the encrypted PrivateKeyInfo */
  BYTE oid[64];
  DWORD oid_size;
  Password pw;
  Der param_der = {alg_param ? alg_param->pvBuffer : NULL, alg_param ? alg_param->cbBuffer : 0};
  Cipher c;
  BYTE *encrypted = NULL;
  DWORD encrypted_size = 0;
  if (!oid_from_text(alg_oid->pvBuffer, alg_oid->cbBuffer, oid, sizeof oid, &oid_size) || !password_of(secret, &pw)) r = E_PARAM;
  if (r == ST_OK) {
    /* (the parameters must be one whole element) */
    Der check = param_der, element;
    if (param_der.n && (!(der_get(&check, 0x30, &element) || der_get(&check, 0x05, &element)) || check.n)) r = E_PARAM;
  }
  if (r == ST_OK) r = pbe_setup((Der){oid, oid_size}, param_der, &pw, &c);
  if (r == ST_OK) r = pbe_crypt(&c, whole.p, whole.n, TRUE, &encrypted, &encrypted_size);
  wipe(&c, sizeof c);
  out_free(&whole);
  if (r != ST_OK) return r == (SECURITY_STATUS)NTE_BAD_DATA ? E_PARAM : r;
  Out scheme = {0}, epki = {0}, result = {0};
  out_tlv(&scheme, 0x06, oid, oid_size);
  out_put(&scheme, param_der.p, param_der.n);
  out_wrap(&epki, 0x30, &scheme);
  out_tlv(&epki, 0x04, encrypted, encrypted_size);
  release(encrypted);
  out_wrap(&result, 0x30, &epki);
  if (result.failed) { out_free(&result); return E_MEMORY; }
  *out = result.p;
  *out_size = result.n;
  return ST_OK;
}
