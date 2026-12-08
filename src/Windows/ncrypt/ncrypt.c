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

/* ncrypt.dll for TheoryCraftOS: the CNG key storage router with one provider, the Microsoft Software Key Storage Provider (MS_KEY_STORAGE_PROVIDER,
 * also what a NULL name opens). Its keys:
 *   RSA          512..16384 bits (step 8, default 1024): PKCS #1 v1.5 and PSS signatures, encryption with no padding, PKCS #1 v1.5 and OAEP
 *   ECDSA_P256/P384/P521, ECDH_P256/P384/P521: signatures, secret agreement (NCryptSecretAgreement, NCryptDeriveKey)
 *   AES          128/192/256 bits (default 256): NCryptEncrypt / NCryptDecrypt in the key's chaining mode (CBC by default, ECB, CFB), with no padding
 *                and a zero IV unless an NCRYPT_CIPHER_PADDING_INFO (NCRYPT_PAD_CIPHER_FLAG) brings an IV and block padding
 *   DES (64 bits), 3DES (192: three keys), 3DES_112 (128: two keys), DESX (192: the DES key and two whitening keys): the same as AES with
 *                8-byte blocks; generated keys have odd parity in their DES keys
 *   RC2          16..128 bits (step 8, default 128), 8-byte blocks, its effective key length the key's own
 *   DSA          512..1024 bits (step 64) and 2048, 3072 (default 1024): signatures; the domain from BCRYPT_DSA_PARAMETERS or a new one
 *   DH           512..4096 bits (step 64, default 1024): secret agreement; the domain from BCRYPT_DH_PARAMETERS or a well-known group
 *   ECDSA, ECDH  any curve of bcrypt's (NCRYPT_ECC_CURVE_NAME_PROPERTY, or nistP256/384/521 from the length); ECDH also on curve25519
 *   SP800_108_CTR_HMAC, SP800_56A_CONCAT, PBKDF2, CAPI_KDF: key derivation keys (NCryptKeyDerivation), 8..16384 bits (default 256)
 * The cryptography is bcrypt.dll's (and, under it, the kernel's). A key with a name is persisted: a file per key in %APPDATA%\Microsoft\Crypto\Keys
 * (%ALLUSERSPROFILE%\Microsoft\Crypto\Keys for NCRYPT_MACHINE_KEY_FLAG) named after the MD5 of the lower-case name, holding the key's properties
 * and its private blob protected with DPAPI (the machine's key for machine keys), as Windows keeps them. Export follows the export policy
 * (NCRYPT_ALLOW_PLAINTEXT_EXPORT_FLAG for private blobs) and every operation the key usage property.
 * Not here (they answer NTE_NOT_SUPPORTED, as Windows does for a provider without them): wrapped (export / import key) blobs, PKCS #8 of DH and curve25519 keys (pkcs8.inc has the rest), per-key security descriptors (there are no access checks), key attestation
 * claims (TPM keys only) and CAPI handle translation. Other providers (smart cards, the TPM's Platform Crypto Provider) are not installed:
 * NTE_PROV_DLL_NOT_FOUND. The protection descriptor, stream and Ssl* exports stay stubs (src/Windows/stubs/ncrypt.inc); the BCrypt* exports are
 * forwarders to bcrypt.dll (ncrypt.def). */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <wincrypt.h>
#include <bcrypt.h>
#include <ncrypt.h>

#define EXPORT __declspec(dllexport)

#include "../tcos_chkstk.h"      /* (the compiler's stack probe: the stack grows through its guard page) */

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID reserved) {
  (void)instance;
  (void)reason;
  (void)reserved;
  return TRUE;
}

__declspec(dllimport) NTSTATUS NTAPI NtTcosCrypto(ULONG64 *arguments);

#define ST_OK ((SECURITY_STATUS)0)
#define E_HANDLE_ ((SECURITY_STATUS)NTE_INVALID_HANDLE)
#define E_PARAM ((SECURITY_STATUS)NTE_INVALID_PARAMETER)
#define E_FLAGS ((SECURITY_STATUS)NTE_BAD_FLAGS)
#define E_UNSUPPORTED ((SECURITY_STATUS)NTE_NOT_SUPPORTED)
#define E_MEMORY ((SECURITY_STATUS)NTE_NO_MEMORY)
#define E_SMALL ((SECURITY_STATUS)NTE_BUFFER_TOO_SMALL)
#define E_NOT_FOUND ((SECURITY_STATUS)NTE_NOT_FOUND)
#define E_KEY_STATE ((SECURITY_STATUS)NTE_BAD_KEY_STATE)
#define E_NULL_REF ((SECURITY_STATUS)0x800706F4)      /* HRESULT_FROM_WIN32(RPC_X_NULL_REF_POINTER): a required pointer is NULL */

#define P(x) ((ULONG64)(ULONG_PTR)(x))

#ifndef NCRYPT_ECC_CURVE_NAME_PROPERTY
#define NCRYPT_ECC_CURVE_NAME_PROPERTY L"ECCCurveName"
#endif
#ifndef BCRYPT_ECC_CURVE_NAME
#define BCRYPT_ECC_CURVE_NAME L"ECCCurveName"
#endif
#ifndef NCRYPTBUFFER_ECC_CURVE_NAME
#define NCRYPTBUFFER_ECC_CURVE_NAME 60
#endif
#ifndef BCRYPT_ECC_CURVE_NISTP256
#define BCRYPT_ECC_CURVE_NISTP256 L"nistP256"
#define BCRYPT_ECC_CURVE_NISTP384 L"nistP384"
#define BCRYPT_ECC_CURVE_NISTP521 L"nistP521"
#endif

/* ------------------------------------------------------------------------------------------------------------------------- memory, text */

static void *alloc(SIZE_T size) { return HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, size ? size : 1); }
static void release(void *p) { if (p) HeapFree(GetProcessHeap(), 0, p); }
static void wipe(void *p, SIZE_T size) { volatile BYTE *b = p; while (size--) *b++ = 0; }
static void wipe_and_release(void *p, SIZE_T size) { if (p) { wipe(p, size); release(p); } }
static void copy(void *d, const void *s, SIZE_T n) { BYTE *p = d; const BYTE *q = s; while (n--) *p++ = *q++; }
static SIZE_T wlen(const WCHAR *s) { SIZE_T n = 0; while (s[n]) ++n; return n; }
static WCHAR lower(WCHAR c) { return c >= 'A' && c <= 'Z' ? (WCHAR)(c + 32) : c; }
static BOOL wequal(const WCHAR *a, const WCHAR *b) {      /* (case-insensitive, as property and algorithm names are) */
  for (;; ++a, ++b) {
    if (lower(*a) != lower(*b)) return FALSE;
    if (!*a) return TRUE;
  }
}
static WCHAR *wdup(const WCHAR *s) {
  SIZE_T n = (wlen(s) + 1) * sizeof(WCHAR);
  WCHAR *d = alloc(n);
  if (d) copy(d, s, n);
  return d;
}
/* Appends `s` to the string in `buffer` (of `capacity` characters); FALSE if it does not fit. */
static BOOL wappend(WCHAR *buffer, SIZE_T capacity, const WCHAR *s) {
  SIZE_T at = wlen(buffer), n = wlen(s);
  if (at + n + 1 > capacity) return FALSE;
  copy(buffer + at, s, (n + 1) * sizeof(WCHAR));
  return TRUE;
}

/* Gives `size` bytes of `value` the CNG way: the size always, the bytes if there is an output and room. */
static SECURITY_STATUS give(const void *value, DWORD size, PBYTE out, DWORD capacity, DWORD *result) {
  *result = size;
  if (!out) return ST_OK;
  if (capacity < size) return E_SMALL;
  copy(out, value, size);
  return ST_OK;
}
static SECURITY_STATUS give_dword(DWORD v, PBYTE out, DWORD capacity, DWORD *result) { return give(&v, sizeof v, out, capacity, result); }
static SECURITY_STATUS give_text(const WCHAR *s, PBYTE out, DWORD capacity, DWORD *result) { return give(s, (DWORD)((wlen(s) + 1) * sizeof(WCHAR)), out, capacity, result); }

/* bcrypt's NTSTATUS as the SECURITY_STATUS NCrypt answers. */
static SECURITY_STATUS from_nt(NTSTATUS s) {
  if (s >= 0) return ST_OK;
  if (((DWORD)s & 0xFFFF0000u) == 0x80090000u) return s;      /* (already an NTE_ code: bcrypt's NTE_BAD_DATA) */
  switch ((DWORD)s) {
    case 0xC0000008u: return E_HANDLE_;
    case 0xC000000Du: case 0xC0000206u: return E_PARAM;
    case 0xC0000017u: return E_MEMORY;
    case 0xC0000023u: return E_SMALL;
    case 0xC00000BBu: case 0xC0000225u: return E_UNSUPPORTED;
    case 0xC000A000u: return (SECURITY_STATUS)NTE_BAD_SIGNATURE;
    case 0xC000A002u: return (SECURITY_STATUS)NTE_BAD_DATA;
    case 0xC0000022u: return (SECURITY_STATUS)NTE_PERM;
  }
  return (SECURITY_STATUS)NTE_FAIL;
}

/* ------------------------------------------------------------------------------------------------------------------------- algorithms */

enum { ALG_RSA = 1, ALG_ECDSA_P256, ALG_ECDSA_P384, ALG_ECDH_P256, ALG_ECDH_P384, ALG_AES, ALG_DES, ALG_3DES, ALG_3DES_112, ALG_DESX, ALG_RC2, ALG_ECDSA_P521,
       ALG_ECDH_P521, ALG_DSA, ALG_DH, ALG_ECDSA, ALG_ECDH, ALG_SP800108, ALG_SP80056A, ALG_PBKDF2, ALG_CAPI_KDF, ALG_COUNT };      /* (a key file holds the number: new algorithms go at the end) */

static const struct Algorithm {
  const WCHAR *name, *group;
  DWORD interface_class, operations;
  NCRYPT_SUPPORTED_LENGTHS lengths;
} algorithms[ALG_COUNT] = {
    {0},
    {L"RSA", L"RSA", NCRYPT_ASYMMETRIC_ENCRYPTION_INTERFACE, NCRYPT_ASYMMETRIC_ENCRYPTION_OPERATION | NCRYPT_SIGNATURE_OPERATION, {512, 16384, 8, 1024}},
    {L"ECDSA_P256", L"ECDSA", NCRYPT_SIGNATURE_INTERFACE, NCRYPT_SIGNATURE_OPERATION, {256, 256, 0, 256}},
    {L"ECDSA_P384", L"ECDSA", NCRYPT_SIGNATURE_INTERFACE, NCRYPT_SIGNATURE_OPERATION, {384, 384, 0, 384}},
    {L"ECDH_P256", L"ECDH", NCRYPT_SECRET_AGREEMENT_INTERFACE, NCRYPT_SECRET_AGREEMENT_OPERATION, {256, 256, 0, 256}},
    {L"ECDH_P384", L"ECDH", NCRYPT_SECRET_AGREEMENT_INTERFACE, NCRYPT_SECRET_AGREEMENT_OPERATION, {384, 384, 0, 384}},
    {L"AES", L"AES", NCRYPT_CIPHER_INTERFACE, NCRYPT_CIPHER_OPERATION, {128, 256, 64, 256}},
    {L"DES", L"DES", NCRYPT_CIPHER_INTERFACE, NCRYPT_CIPHER_OPERATION, {64, 64, 0, 64}},
    {L"3DES", L"3DES", NCRYPT_CIPHER_INTERFACE, NCRYPT_CIPHER_OPERATION, {192, 192, 0, 192}},
    {L"3DES_112", L"3DES_112", NCRYPT_CIPHER_INTERFACE, NCRYPT_CIPHER_OPERATION, {128, 128, 0, 128}},
    {L"DESX", L"DESX", NCRYPT_CIPHER_INTERFACE, NCRYPT_CIPHER_OPERATION, {192, 192, 0, 192}},
    {L"RC2", L"RC2", NCRYPT_CIPHER_INTERFACE, NCRYPT_CIPHER_OPERATION, {16, 128, 8, 128}},
    {L"ECDSA_P521", L"ECDSA", NCRYPT_SIGNATURE_INTERFACE, NCRYPT_SIGNATURE_OPERATION, {521, 521, 0, 521}},
    {L"ECDH_P521", L"ECDH", NCRYPT_SECRET_AGREEMENT_INTERFACE, NCRYPT_SECRET_AGREEMENT_OPERATION, {521, 521, 0, 521}},
    {L"DSA", L"DSA", NCRYPT_SIGNATURE_INTERFACE, NCRYPT_SIGNATURE_OPERATION, {512, 3072, 64, 1024}},
    {L"DH", L"DH", NCRYPT_SECRET_AGREEMENT_INTERFACE, NCRYPT_SECRET_AGREEMENT_OPERATION, {512, 4096, 64, 1024}},
    {L"ECDSA", L"ECDSA", NCRYPT_SIGNATURE_INTERFACE, NCRYPT_SIGNATURE_OPERATION, {160, 521, 0, 256}},
    {L"ECDH", L"ECDH", NCRYPT_SECRET_AGREEMENT_INTERFACE, NCRYPT_SECRET_AGREEMENT_OPERATION, {160, 521, 0, 256}},
    {L"SP800_108_CTR_HMAC", L"KEY_DERIVATION", NCRYPT_KEY_DERIVATION_INTERFACE, NCRYPT_KEY_DERIVATION_OPERATION, {8, 16384, 8, 256}},
    {L"SP800_56A_CONCAT", L"KEY_DERIVATION", NCRYPT_KEY_DERIVATION_INTERFACE, NCRYPT_KEY_DERIVATION_OPERATION, {8, 16384, 8, 256}},
    {L"PBKDF2", L"KEY_DERIVATION", NCRYPT_KEY_DERIVATION_INTERFACE, NCRYPT_KEY_DERIVATION_OPERATION, {8, 16384, 8, 256}},
    {L"CAPI_KDF", L"KEY_DERIVATION", NCRYPT_KEY_DERIVATION_INTERFACE, NCRYPT_KEY_DERIVATION_OPERATION, {8, 16384, 8, 256}},
};

static int algorithm_by_name(const WCHAR *name) {
  for (int i = 1; i < ALG_COUNT; ++i) if (wequal(name, algorithms[i].name)) return i;
  return 0;
}
static BOOL is_ecdsa(int alg) { return alg == ALG_ECDSA_P256 || alg == ALG_ECDSA_P384 || alg == ALG_ECDSA_P521 || alg == ALG_ECDSA; }
static BOOL is_ecdh(int alg) { return alg == ALG_ECDH_P256 || alg == ALG_ECDH_P384 || alg == ALG_ECDH_P521 || alg == ALG_ECDH; }
static BOOL is_ec(int alg) { return is_ecdsa(alg) || is_ecdh(alg); }
/* The generic ECDSA and ECDH: the curve is a property of the key, and bcrypt gets a provider of its own for it. */
static BOOL is_generic_ec(int alg) { return alg == ALG_ECDSA || alg == ALG_ECDH; }
/* The finite field algorithms, whose keys have a domain (p, q, g). */
static BOOL is_ffc(int alg) { return alg == ALG_DSA || alg == ALG_DH; }
/* The block ciphers (AES, the DES family, DESX and RC2): key data blobs, chaining modes, an IV. */
static BOOL is_cipher(int alg) { return alg >= ALG_AES && alg <= ALG_RC2; }
/* The key derivation keys: a secret that NCryptKeyDerivation derives from (bcrypt does not export them, so the key keeps a copy to persist). */
static BOOL is_kdf(int alg) { return alg >= ALG_SP800108 && alg <= ALG_CAPI_KDF; }
static BOOL is_symmetric(int alg) { return is_cipher(alg) || is_kdf(alg); }
static DWORD cipher_block(int alg) { return alg == ALG_AES ? 16 : 8; }

/* bcrypt.dll's algorithm handles, opened once. */
static BCRYPT_ALG_HANDLE alg_handles[ALG_COUNT];
static BCRYPT_ALG_HANDLE md5_handle;
static BCRYPT_ALG_HANDLE open_alg(BCRYPT_ALG_HANDLE *slot, const WCHAR *name) {
  BCRYPT_ALG_HANDLE h = *(BCRYPT_ALG_HANDLE volatile *)slot;
  if (h) return h;
  if (BCryptOpenAlgorithmProvider(&h, name, NULL, 0) < 0) return NULL;
  BCRYPT_ALG_HANDLE before = InterlockedCompareExchangePointer(slot, h, NULL);
  if (before) { BCryptCloseAlgorithmProvider(h, 0); return before; }
  return h;
}
static BCRYPT_ALG_HANDLE bcrypt_alg(int alg) { return open_alg(&alg_handles[alg], algorithms[alg].name); }

/* ------------------------------------------------------------------------------------------------------------------------- handles */

/* Every handle given out is an object in this list, so that a handle that is not one (freed, or any other number) is refused instead of
 * being followed. */
enum { OBJ_PROVIDER = 1, OBJ_KEY, OBJ_SECRET };
#define OBJECT_MAGIC 0x4B53504Eu      /* 'NPSK' */

typedef struct Object {
  DWORD magic;
  int kind;
  LONG refs;
  struct Object *next;
} Object;

typedef struct Provider {
  Object obj;
} Provider;

typedef struct Key {
  Object obj;
  Provider *provider;
  int alg;
  WCHAR *name;                 /* NULL for an ephemeral key */
  BOOL machine;
  DWORD key_spec;
  BOOL finalized;
  BCRYPT_KEY_HANDLE handle;    /* once finalized */
  DWORD length, export_policy, key_usage, chaining;      /* chaining: 0 CBC, 1 ECB, 2 CFB */
  HWND window;
  BOOL has_window;
  WCHAR *use_context;
  BYTE *certificate;
  DWORD certificate_size;
  BOOL has_ui_policy;
  DWORD ui_version, ui_flags;
  WCHAR *ui_title, *ui_friendly, *ui_description;
  WCHAR *curve;                /* generic ECDSA / ECDH: the curve's name (NULL: the NIST curve of the key's length) */
  BCRYPT_ALG_HANDLE own_alg;   /* generic ECDSA / ECDH: bcrypt's provider for that curve */
  BYTE *params;                /* DSA / DH before finalizing: the BCRYPT_DSA_PARAMETERS / BCRYPT_DH_PARAMETERS set */
  DWORD params_size;
  BYTE *kdf_secret;            /* key derivation keys: the secret (bcrypt keeps it too, but does not give it back) */
  DWORD kdf_size;
} Key;

typedef struct Secret {
  Object obj;
  BCRYPT_SECRET_HANDLE handle;
} Secret;

static SRWLOCK objects_lock = SRWLOCK_INIT;
static Object *objects;

static void object_add(Object *o, int kind) {
  o->magic = OBJECT_MAGIC;
  o->kind = kind;
  o->refs = 1;
  AcquireSRWLockExclusive(&objects_lock);
  o->next = objects;
  objects = o;
  ReleaseSRWLockExclusive(&objects_lock);
}
static void object_remove(Object *o) {
  AcquireSRWLockExclusive(&objects_lock);
  for (Object **at = &objects; *at; at = &(*at)->next)
    if (*at == o) { *at = o->next; break; }
  ReleaseSRWLockExclusive(&objects_lock);
  o->magic = 0;
}
/* The object a handle names, if it is one of this kind (0: any). */
static Object *object_of(ULONG_PTR handle, int kind) {
  Object *found = NULL;
  if (!handle) return NULL;
  AcquireSRWLockShared(&objects_lock);
  for (Object *o = objects; o; o = o->next)
    if ((ULONG_PTR)o == handle && (!kind || o->kind == kind)) { found = o; break; }
  ReleaseSRWLockShared(&objects_lock);
  return found;
}
static Provider *provider_of(NCRYPT_PROV_HANDLE h) { return (Provider *)object_of(h, OBJ_PROVIDER); }
static Key *key_of(NCRYPT_KEY_HANDLE h) { return (Key *)object_of(h, OBJ_KEY); }

static void provider_release(Provider *p) {
  if (InterlockedDecrement(&p->obj.refs) == 0) { object_remove(&p->obj); release(p); }
}

static void key_free(Key *k) {
  object_remove(&k->obj);
  if (k->handle) BCryptDestroyKey(k->handle);
  release(k->name);
  release(k->use_context);
  release(k->certificate);
  release(k->ui_title);
  release(k->ui_friendly);
  release(k->ui_description);
  release(k->curve);
  if (k->own_alg) BCryptCloseAlgorithmProvider(k->own_alg, 0);
  release(k->params);
  wipe_and_release(k->kdf_secret, k->kdf_size);
  Provider *p = k->provider;
  wipe(k, sizeof *k);
  release(k);
  provider_release(p);
}

static Key *key_new(Provider *p, int alg) {
  Key *k = alloc(sizeof(Key));
  if (!k) return NULL;
  k->provider = p;
  InterlockedIncrement(&p->obj.refs);
  k->alg = alg;
  k->length = algorithms[alg].lengths.dwDefaultLength;
  k->key_usage = NCRYPT_ALLOW_ALL_USAGES;
  object_add(&k->obj, OBJ_KEY);
  return k;
}

/* ------------------------------------------------------------------------------------------------------------------------- key blobs */

static const WCHAR *private_blob_type(int alg) {
  return alg == ALG_RSA ? BCRYPT_RSAFULLPRIVATE_BLOB : is_ec(alg) ? BCRYPT_ECCPRIVATE_BLOB : alg == ALG_DSA ? BCRYPT_DSA_PRIVATE_BLOB : alg == ALG_DH ? BCRYPT_DH_PRIVATE_BLOB : BCRYPT_KEY_DATA_BLOB;
}

/* The NIST curve a generic ECDSA / ECDH key of `bits` has when no curve name was set (NULL: no such curve). */
static const WCHAR *nist_curve(DWORD bits) { return bits == 256 ? BCRYPT_ECC_CURVE_NISTP256 : bits == 384 ? BCRYPT_ECC_CURVE_NISTP384 : bits == 521 ? BCRYPT_ECC_CURVE_NISTP521 : NULL; }

/* A new bcrypt provider of the generic ECDSA or ECDH on `curve` (NULL if bcrypt has no such curve for it). */
static BCRYPT_ALG_HANDLE open_curve(int alg, const WCHAR *curve) {
  BCRYPT_ALG_HANDLE h;
  if (!curve || BCryptOpenAlgorithmProvider(&h, alg == ALG_ECDSA ? L"ECDSA" : L"ECDH", NULL, 0) < 0) return NULL;
  if (BCryptSetProperty(h, BCRYPT_ECC_CURVE_NAME, (PUCHAR)curve, (ULONG)((wlen(curve) + 1) * sizeof(WCHAR)), 0) < 0) { BCryptCloseAlgorithmProvider(h, 0); return NULL; }
  return h;
}

/* The bits of a bcrypt provider's keys (a generic one's curve). */
static DWORD provider_bits(BCRYPT_ALG_HANDLE h) {
  DWORD bits = 0, size = 0;
  return BCryptGetProperty(h, BCRYPT_KEY_LENGTH, (PUCHAR)&bits, sizeof bits, &size, 0) >= 0 ? bits : 0;
}

/* The bcrypt provider a key's material goes to: the algorithm's, or for a generic ECDSA / ECDH key, one of its own on its curve. */
static BCRYPT_ALG_HANDLE key_alg(Key *k) {
  if (!is_generic_ec(k->alg)) return bcrypt_alg(k->alg);
  if (!k->own_alg) k->own_alg = open_curve(k->alg, k->curve ? k->curve : nist_curve(k->length));
  return k->own_alg;
}

/* The bcrypt key of a key derivation key's secret; the key keeps the secret too. */
static SECURITY_STATUS kdf_key(Key *k, const BYTE *secret, DWORD size, BCRYPT_KEY_HANDLE *out) {
  BCRYPT_ALG_HANDLE alg = bcrypt_alg(k->alg);
  if (!alg) return E_UNSUPPORTED;
  if (!size) return E_PARAM;
  BYTE *copy_ = alloc(size);
  if (!copy_) return E_MEMORY;
  copy(copy_, secret, size);
  NTSTATUS s = BCryptGenerateSymmetricKey(alg, out, NULL, 0, (PUCHAR)secret, size, 0);
  if (s < 0) { wipe_and_release(copy_, size); return from_nt(s); }
  wipe_and_release(k->kdf_secret, k->kdf_size);
  k->kdf_secret = copy_;
  k->kdf_size = size;
  return ST_OK;
}

static const WCHAR *const chaining_modes[3] = {BCRYPT_CHAIN_MODE_CBC, BCRYPT_CHAIN_MODE_ECB, BCRYPT_CHAIN_MODE_CFB};

/* The key's length from what bcrypt holds: the modulus' bits for RSA (whatever the blob's BitLength says), the key data's for the ciphers. */
static DWORD measured_length(Key *k) {
  if (k->alg == ALG_RSA) {
    DWORD size = 0;
    if (BCryptExportKey(k->handle, NULL, BCRYPT_RSAPUBLIC_BLOB, NULL, 0, &size, 0) < 0 || size < sizeof(BCRYPT_RSAKEY_BLOB)) return k->length;
    BYTE *blob = alloc(size);
    if (!blob) return k->length;
    DWORD bits = k->length;
    if (BCryptExportKey(k->handle, NULL, BCRYPT_RSAPUBLIC_BLOB, blob, size, &size, 0) >= 0) {
      const BCRYPT_RSAKEY_BLOB *hd = (const BCRYPT_RSAKEY_BLOB *)blob;
      const BYTE *n = blob + sizeof *hd + hd->cbPublicExp;
      DWORD i = 0;
      while (i < hd->cbModulus && !n[i]) ++i;
      if (i < hd->cbModulus) {
        bits = (hd->cbModulus - i - 1) * 8;
        for (BYTE top = n[i]; top; top >>= 1) ++bits;
      }
    }
    release(blob);
    return bits;
  }
  if (is_kdf(k->alg)) return k->kdf_size * 8;
  if (is_cipher(k->alg) || is_ffc(k->alg) || is_generic_ec(k->alg)) {
    DWORD bits = 0, size = 0;
    if (BCryptGetProperty(k->handle, BCRYPT_KEY_LENGTH, (PUCHAR)&bits, sizeof bits, &size, 0) >= 0) return bits;
  }
  return algorithms[k->alg].lengths.dwDefaultLength;
}

/* The key takes a bcrypt key (finalized from now on). */
static SECURITY_STATUS key_take(Key *k, BCRYPT_KEY_HANDLE handle) {
  k->handle = handle;
  k->finalized = TRUE;
  if (is_cipher(k->alg)) {
    const WCHAR *mode = chaining_modes[k->chaining];
    NTSTATUS s = BCryptSetProperty(handle, BCRYPT_CHAINING_MODE, (PUCHAR)mode, (ULONG)((wlen(mode) + 1) * sizeof(WCHAR)), 0);
    if (s < 0) return from_nt(s);
  }
  k->length = measured_length(k);
  return ST_OK;
}

/* A bcrypt key from a private blob of the key's algorithm. */
static SECURITY_STATUS import_private(Key *k, const BYTE *blob, DWORD size) {
  BCRYPT_KEY_HANDLE h;
  if (is_kdf(k->alg)) {
    const BCRYPT_KEY_DATA_BLOB_HEADER *hd = (const BCRYPT_KEY_DATA_BLOB_HEADER *)blob;
    if (size < sizeof *hd || hd->dwMagic != BCRYPT_KEY_DATA_BLOB_MAGIC || hd->cbKeyData != size - sizeof *hd) return (SECURITY_STATUS)NTE_BAD_DATA;
    SECURITY_STATUS r = kdf_key(k, blob + sizeof *hd, hd->cbKeyData, &h);
    if (r != ST_OK) return r;
  } else {
    BCRYPT_ALG_HANDLE alg = key_alg(k);
    if (!alg) return E_UNSUPPORTED;
    NTSTATUS s = is_cipher(k->alg) ? BCryptImportKey(alg, NULL, BCRYPT_KEY_DATA_BLOB, &h, NULL, 0, (PUCHAR)blob, size, 0)
                                   : BCryptImportKeyPair(alg, NULL, private_blob_type(k->alg), &h, (PUCHAR)blob, size, 0);
    if (s < 0) return from_nt(s);
  }
  SECURITY_STATUS r = key_take(k, h);
  if (r != ST_OK) { BCryptDestroyKey(h); k->handle = NULL; k->finalized = FALSE; }
  return r;
}

/* The private blob of a finalized key (heap; wipe_and_release it). */
static SECURITY_STATUS export_private(Key *k, BYTE **out, DWORD *out_size) {
  if (is_kdf(k->alg)) {
    const DWORD size = sizeof(BCRYPT_KEY_DATA_BLOB_HEADER) + k->kdf_size;
    BYTE *blob = alloc(size);
    if (!blob) return E_MEMORY;
    const BCRYPT_KEY_DATA_BLOB_HEADER hd = {BCRYPT_KEY_DATA_BLOB_MAGIC, BCRYPT_KEY_DATA_BLOB_VERSION1, k->kdf_size};
    copy(blob, &hd, sizeof hd);
    copy(blob + sizeof hd, k->kdf_secret, k->kdf_size);
    *out = blob;
    *out_size = size;
    return ST_OK;
  }
  DWORD size = 0;
  NTSTATUS s = BCryptExportKey(k->handle, NULL, private_blob_type(k->alg), NULL, 0, &size, 0);
  if (s < 0) return from_nt(s);
  BYTE *blob = alloc(size);
  if (!blob) return E_MEMORY;
  s = BCryptExportKey(k->handle, NULL, private_blob_type(k->alg), blob, size, &size, 0);
  if (s < 0) { wipe_and_release(blob, size); return from_nt(s); }
  *out = blob;
  *out_size = size;
  return ST_OK;
}

/* ------------------------------------------------------------------------------------------------------------------------- the key store */

/* Key files: "TCNK", version, algorithm, length, export policy, key usage, legacy key spec, chaining mode, name length (characters), curve
 * name length (characters; version 2), name (UTF-16), curve name (UTF-16; a generic ECDSA / ECDH key's), protected blob length, the
 * private blob protected with DPAPI. All little-endian 32-bit numbers. Version 1 files (no curve name) are read too. */
#define FILE_MAGIC 0x4B4E4354u
#define FILE_VERSION 2u
#define FILE_HEADER_WORDS 10u
#define FILE_HEADER_WORDS_V1 9u
#define MAX_CURVE_NAME 64u
#define MAX_KEY_NAME 512u

static BOOL key_directory(BOOL machine, WCHAR *out, DWORD capacity) {
  DWORD n = GetEnvironmentVariableW(machine ? L"ALLUSERSPROFILE" : L"APPDATA", out, capacity);
  if (!n || n >= capacity) {
    out[0] = 0;
    if (machine) {
      if (!wappend(out, capacity, L"C:\\ProgramData")) return FALSE;
    } else {
      n = GetEnvironmentVariableW(L"USERPROFILE", out, capacity);
      if (!n || n >= capacity || !wappend(out, capacity, L"\\AppData\\Roaming")) return FALSE;
    }
  }
  return wappend(out, capacity, L"\\Microsoft\\Crypto\\Keys");
}

/* The key's file: the directory, then the MD5 of the lower-case name (UTF-16) in hex. */
static BOOL key_path(const WCHAR *name, BOOL machine, WCHAR *out, DWORD capacity, WCHAR *unique, DWORD unique_capacity) {
  SIZE_T n = wlen(name);
  if (!n || n > MAX_KEY_NAME) return FALSE;
  WCHAR folded[MAX_KEY_NAME];
  for (SIZE_T i = 0; i < n; ++i) folded[i] = lower(name[i]);
  BCRYPT_ALG_HANDLE md5 = open_alg(&md5_handle, BCRYPT_MD5_ALGORITHM);
  BYTE digest[16];
  if (!md5 || BCryptHash(md5, NULL, 0, (PUCHAR)folded, (ULONG)(n * sizeof(WCHAR)), digest, 16) < 0) return FALSE;
  WCHAR hex[33];
  for (int i = 0; i < 16; ++i) {
    hex[2 * i] = L"0123456789abcdef"[digest[i] >> 4];
    hex[2 * i + 1] = L"0123456789abcdef"[digest[i] & 15];
  }
  hex[32] = 0;
  if (unique) { unique[0] = 0; if (!wappend(unique, unique_capacity, hex)) return FALSE; }
  if (!key_directory(machine, out, capacity)) return FALSE;
  return wappend(out, capacity, L"\\") && wappend(out, capacity, hex);
}

static BOOL make_directories(const WCHAR *path) {
  WCHAR partial[MAX_PATH];
  SIZE_T n = wlen(path);
  if (n >= MAX_PATH) return FALSE;
  for (SIZE_T i = 0; i <= n; ++i) {
    if (path[i] == '\\' || path[i] == 0) {
      if (i > 2) {      /* (not "C:" itself) */
        copy(partial, path, i * sizeof(WCHAR));
        partial[i] = 0;
        if (!CreateDirectoryW(partial, NULL) && GetLastError() != ERROR_ALREADY_EXISTS) return FALSE;
      }
    }
    partial[i] = path[i];
  }
  return TRUE;
}

static void put32(BYTE *p, DWORD v) { p[0] = (BYTE)v; p[1] = (BYTE)(v >> 8); p[2] = (BYTE)(v >> 16); p[3] = (BYTE)(v >> 24); }
static DWORD get32(const BYTE *p) { return (DWORD)p[0] | (DWORD)p[1] << 8 | (DWORD)p[2] << 16 | (DWORD)p[3] << 24; }

/* Writes the key's file (a new file put in place of the old in one move). */
static SECURITY_STATUS key_save(Key *k) {
  WCHAR path[MAX_PATH], directory[MAX_PATH], temporary[MAX_PATH + 8];
  if (!key_path(k->name, k->machine, path, MAX_PATH, NULL, 0) || !key_directory(k->machine, directory, MAX_PATH)) return E_PARAM;
  if (!make_directories(directory)) return (SECURITY_STATUS)NTE_PERM;
  BYTE *blob;
  DWORD blob_size;
  SECURITY_STATUS r = export_private(k, &blob, &blob_size);
  if (r != ST_OK) return r;
  DATA_BLOB in = {blob_size, blob}, protected_blob = {0, NULL};
  BOOL sealed = CryptProtectData(&in, L"Private Key", NULL, NULL, NULL, CRYPTPROTECT_UI_FORBIDDEN | (k->machine ? CRYPTPROTECT_LOCAL_MACHINE : 0), &protected_blob);
  wipe_and_release(blob, blob_size);
  if (!sealed) return (SECURITY_STATUS)NTE_FAIL;
  const DWORD name_chars = (DWORD)wlen(k->name), curve_chars = k->curve ? (DWORD)wlen(k->curve) : 0;
  const DWORD text = (name_chars + curve_chars) * 2;
  const DWORD size = FILE_HEADER_WORDS * 4 + text + 4 + protected_blob.cbData;
  BYTE *file = alloc(size);
  if (!file) { LocalFree(protected_blob.pbData); return E_MEMORY; }
  const DWORD header[FILE_HEADER_WORDS] = {FILE_MAGIC, FILE_VERSION, (DWORD)k->alg, k->length, k->export_policy, k->key_usage, k->key_spec, k->chaining, name_chars,
                                           curve_chars};
  for (DWORD i = 0; i < FILE_HEADER_WORDS; ++i) put32(file + 4 * i, header[i]);
  copy(file + FILE_HEADER_WORDS * 4, k->name, name_chars * 2);
  if (curve_chars) copy(file + FILE_HEADER_WORDS * 4 + name_chars * 2, k->curve, curve_chars * 2);
  put32(file + FILE_HEADER_WORDS * 4 + text, protected_blob.cbData);
  copy(file + FILE_HEADER_WORDS * 4 + text + 4, protected_blob.pbData, protected_blob.cbData);
  LocalFree(protected_blob.pbData);
  temporary[0] = 0;
  wappend(temporary, MAX_PATH + 8, path);
  wappend(temporary, MAX_PATH + 8, L".new");
  r = (SECURITY_STATUS)NTE_FAIL;
  HANDLE h = CreateFileW(temporary, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
  if (h != INVALID_HANDLE_VALUE) {
    DWORD written = 0;
    BOOL ok = WriteFile(h, file, size, &written, NULL) && written == size && FlushFileBuffers(h);
    CloseHandle(h);
    if (ok && MoveFileExW(temporary, path, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) r = ST_OK;
    else DeleteFileW(temporary);
  } else if (GetLastError() == ERROR_ACCESS_DENIED) {
    r = (SECURITY_STATUS)NTE_PERM;
  }
  release(file);
  return r;
}

static BOOL key_exists(const WCHAR *name, BOOL machine) {
  WCHAR path[MAX_PATH];
  return key_path(name, machine, path, MAX_PATH, NULL, 0) && GetFileAttributesW(path) != INVALID_FILE_ATTRIBUTES;
}

/* Reads a key file (heap; release it). */
static SECURITY_STATUS read_file(const WCHAR *path, BYTE **out, DWORD *out_size) {
  HANDLE h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
  if (h == INVALID_HANDLE_VALUE) return GetLastError() == ERROR_ACCESS_DENIED ? (SECURITY_STATUS)NTE_PERM : (SECURITY_STATUS)NTE_BAD_KEYSET;
  LARGE_INTEGER size;
  SECURITY_STATUS r = (SECURITY_STATUS)NTE_BAD_KEYSET;
  if (GetFileSizeEx(h, &size) && size.QuadPart >= FILE_HEADER_WORDS_V1 * 4 + 4 && size.QuadPart <= (1 << 20)) {
    BYTE *file = alloc((SIZE_T)size.QuadPart);
    DWORD got = 0;
    if (!file) r = E_MEMORY;
    else if (ReadFile(h, file, (DWORD)size.QuadPart, &got, NULL) && got == (DWORD)size.QuadPart) { *out = file; *out_size = got; r = ST_OK; }
    else release(file);
  }
  CloseHandle(h);
  return r;
}

/* The parts of a key file; FALSE if it is not one (or is cut short). */
typedef struct KeyFile {
  DWORD alg, length, export_policy, key_usage, key_spec, chaining, name_chars, curve_chars, protected_size;
  const WCHAR *name, *curve;
  const BYTE *protected_blob;
} KeyFile;
static BOOL parse_file(const BYTE *file, DWORD size, KeyFile *f) {
  if (size < FILE_HEADER_WORDS_V1 * 4 + 4 || get32(file) != FILE_MAGIC) return FALSE;
  const DWORD version = get32(file + 4), words = version == 1 ? FILE_HEADER_WORDS_V1 : FILE_HEADER_WORDS;
  if ((version != 1 && version != FILE_VERSION) || size < words * 4 + 4) return FALSE;
  f->alg = get32(file + 8);
  f->length = get32(file + 12);
  f->export_policy = get32(file + 16);
  f->key_usage = get32(file + 20);
  f->key_spec = get32(file + 24);
  f->chaining = get32(file + 28);
  f->name_chars = get32(file + 32);
  f->curve_chars = version == 1 ? 0 : get32(file + 36);
  if (!f->alg || f->alg >= ALG_COUNT || f->chaining > 2 || !f->name_chars || f->name_chars > MAX_KEY_NAME || f->curve_chars > MAX_CURVE_NAME) return FALSE;
  if (f->curve_chars && !is_generic_ec((int)f->alg)) return FALSE;
  DWORD at = words * 4;
  if (size - at - 4 < (f->name_chars + f->curve_chars) * 2) return FALSE;
  f->name = (const WCHAR *)(file + at);      /* (2-byte aligned: the header is 36 or 40 bytes into a heap block) */
  at += f->name_chars * 2;
  f->curve = f->curve_chars ? (const WCHAR *)(file + at) : NULL;
  at += f->curve_chars * 2;
  f->protected_size = get32(file + at);
  at += 4;
  if (f->protected_size != size - at) return FALSE;
  f->protected_blob = file + at;
  return TRUE;
}

/* Opens a persisted key into `k` (its name and scope set). */
static SECURITY_STATUS key_load(Key *k) {
  WCHAR path[MAX_PATH];
  if (!key_path(k->name, k->machine, path, MAX_PATH, NULL, 0)) return (SECURITY_STATUS)NTE_BAD_KEYSET;
  BYTE *file;
  DWORD size;
  SECURITY_STATUS r = read_file(path, &file, &size);
  if (r != ST_OK) return r;
  KeyFile f;
  if (!parse_file(file, size, &f)) { release(file); return (SECURITY_STATUS)NTE_BAD_KEYSET; }
  k->alg = (int)f.alg;
  k->length = f.length;
  k->export_policy = f.export_policy;
  k->key_usage = f.key_usage;
  k->key_spec = f.key_spec;
  k->chaining = f.chaining;
  if (f.curve) {
    k->curve = alloc((f.curve_chars + 1) * sizeof(WCHAR));
    if (!k->curve) { release(file); return E_MEMORY; }
    copy(k->curve, f.curve, f.curve_chars * sizeof(WCHAR));
  }
  DATA_BLOB in = {f.protected_size, (BYTE *)f.protected_blob}, out = {0, NULL};
  BOOL opened = CryptUnprotectData(&in, NULL, NULL, NULL, NULL, CRYPTPROTECT_UI_FORBIDDEN, &out);
  release(file);
  if (!opened) return (SECURITY_STATUS)NTE_BAD_KEYSET;
  r = import_private(k, out.pbData, out.cbData);
  wipe(out.pbData, out.cbData);
  LocalFree(out.pbData);
  return r;
}

/* ------------------------------------------------------------------------------------------------------------------------- providers */

EXPORT SECURITY_STATUS WINAPI NCryptOpenStorageProvider(NCRYPT_PROV_HANDLE *provider, LPCWSTR name, DWORD flags) {
  if (!provider) return E_PARAM;
  *provider = 0;
  if (flags & ~(DWORD)NCRYPT_SILENT_FLAG) return E_FLAGS;
  if (name && !wequal(name, MS_KEY_STORAGE_PROVIDER)) return (SECURITY_STATUS)NTE_PROV_DLL_NOT_FOUND;      /* (no other provider is installed) */
  Provider *p = alloc(sizeof(Provider));
  if (!p) return E_MEMORY;
  object_add(&p->obj, OBJ_PROVIDER);
  *provider = (NCRYPT_PROV_HANDLE)p;
  return ST_OK;
}

EXPORT SECURITY_STATUS WINAPI NCryptEnumStorageProviders(DWORD *count, NCryptProviderName **list, DWORD flags) {
  if (!count || !list) return E_PARAM;
  if (flags & ~(DWORD)NCRYPT_SILENT_FLAG) return E_FLAGS;
  static const WCHAR comment[] = L"Microsoft Software Key Storage Provider";
  const SIZE_T name_size = (wlen(MS_KEY_STORAGE_PROVIDER) + 1) * sizeof(WCHAR);
  BYTE *block = alloc(sizeof(NCryptProviderName) + name_size + sizeof comment);
  if (!block) return E_MEMORY;
  NCryptProviderName *entry = (NCryptProviderName *)block;
  entry->pszName = (LPWSTR)(block + sizeof *entry);
  entry->pszComment = (LPWSTR)(block + sizeof *entry + name_size);
  copy(entry->pszName, MS_KEY_STORAGE_PROVIDER, name_size);
  copy(entry->pszComment, comment, sizeof comment);
  *count = 1;
  *list = entry;
  return ST_OK;
}

/* Every buffer this DLL hands out is one heap block. */
EXPORT SECURITY_STATUS WINAPI NCryptFreeBuffer(PVOID buffer) {
  if (!buffer) return E_PARAM;
  return HeapFree(GetProcessHeap(), 0, buffer) ? ST_OK : E_PARAM;
}

EXPORT SECURITY_STATUS WINAPI NCryptFreeObject(NCRYPT_HANDLE handle) {
  Object *o = object_of(handle, 0);
  if (!o) return E_HANDLE_;
  if (o->kind == OBJ_PROVIDER) provider_release((Provider *)o);
  else if (o->kind == OBJ_KEY) key_free((Key *)o);
  else {
    Secret *s = (Secret *)o;
    object_remove(o);
    BCryptDestroySecret(s->handle);
    release(s);
  }
  return ST_OK;
}

EXPORT WINBOOL WINAPI NCryptIsKeyHandle(NCRYPT_KEY_HANDLE key) { return key_of(key) != NULL; }

EXPORT SECURITY_STATUS WINAPI NCryptIsAlgSupported(NCRYPT_PROV_HANDLE provider, LPCWSTR algorithm, DWORD flags) {
  if (!provider_of(provider)) return E_HANDLE_;
  if (!algorithm) return E_NULL_REF;
  if (flags & ~(DWORD)NCRYPT_SILENT_FLAG) return E_FLAGS;
  return algorithm_by_name(algorithm) ? ST_OK : E_UNSUPPORTED;
}

EXPORT SECURITY_STATUS WINAPI NCryptEnumAlgorithms(NCRYPT_PROV_HANDLE provider, DWORD operations, DWORD *count, NCryptAlgorithmName **list, DWORD flags) {
  if (!provider_of(provider)) return E_HANDLE_;
  if (!count || !list) return E_NULL_REF;
  if (flags & ~(DWORD)NCRYPT_SILENT_FLAG) return E_FLAGS;
  const DWORD known = NCRYPT_CIPHER_OPERATION | NCRYPT_HASH_OPERATION | NCRYPT_ASYMMETRIC_ENCRYPTION_OPERATION | NCRYPT_SECRET_AGREEMENT_OPERATION | NCRYPT_SIGNATURE_OPERATION;
  if (operations & ~known) return E_PARAM;
  DWORD n = 0;
  SIZE_T text = 0;
  for (int i = 1; i < ALG_COUNT; ++i)
    if (!operations || (algorithms[i].operations & operations)) { ++n; text += (wlen(algorithms[i].name) + 1) * sizeof(WCHAR); }
  BYTE *block = alloc(n * sizeof(NCryptAlgorithmName) + text);
  if (!block) return E_MEMORY;
  NCryptAlgorithmName *entry = (NCryptAlgorithmName *)block;
  WCHAR *strings = (WCHAR *)(block + n * sizeof(NCryptAlgorithmName));
  for (int i = 1; i < ALG_COUNT; ++i) {
    if (operations && !(algorithms[i].operations & operations)) continue;
    const SIZE_T chars = wlen(algorithms[i].name) + 1;
    copy(strings, algorithms[i].name, chars * sizeof(WCHAR));
    entry->pszName = strings;
    entry->dwClass = algorithms[i].interface_class;
    entry->dwAlgOperations = algorithms[i].operations;
    entry->dwFlags = 0;
    strings += chars;
    ++entry;
  }
  *count = n;
  *list = (NCryptAlgorithmName *)block;
  return ST_OK;
}

/* The state of NCryptEnumKeys: the directory's files, read one by one. */
typedef struct EnumState {
  DWORD magic;
  HANDLE find;
  BOOL done;
  WCHAR directory[MAX_PATH];
} EnumState;
#define ENUM_MAGIC 0x4D554E45u

EXPORT SECURITY_STATUS WINAPI NCryptEnumKeys(NCRYPT_PROV_HANDLE provider, LPCWSTR scope, NCryptKeyName **name, PVOID *state, DWORD flags) {
  if (!provider_of(provider)) return E_HANDLE_;
  if (!name || !state) return E_NULL_REF;
  if (flags & ~(DWORD)(NCRYPT_MACHINE_KEY_FLAG | NCRYPT_SILENT_FLAG)) return E_FLAGS;
  if (scope) return E_PARAM;      /* (scopes are smart card readers) */
  *name = NULL;
  EnumState *s = *state;
  WIN32_FIND_DATAW found;
  if (!s) {
    s = alloc(sizeof(EnumState));
    if (!s) return E_MEMORY;
    s->magic = ENUM_MAGIC;
    s->find = INVALID_HANDLE_VALUE;
    if (!key_directory((flags & NCRYPT_MACHINE_KEY_FLAG) != 0, s->directory, MAX_PATH)) { release(s); return E_PARAM; }
    *state = s;
    WCHAR pattern[MAX_PATH + 4];
    pattern[0] = 0;
    wappend(pattern, MAX_PATH + 4, s->directory);
    wappend(pattern, MAX_PATH + 4, L"\\*");
    s->find = FindFirstFileW(pattern, &found);
    if (s->find == INVALID_HANDLE_VALUE) { s->done = TRUE; return (SECURITY_STATUS)NTE_NO_MORE_ITEMS; }
  } else {
    if (s->magic != ENUM_MAGIC) return E_PARAM;
    if (s->done || !FindNextFileW(s->find, &found)) goto finished;
  }
  for (;;) {
    if (!(found.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && wlen(found.cFileName) == 32) {
      WCHAR path[MAX_PATH];
      path[0] = 0;
      BYTE *file;
      DWORD size;
      KeyFile f;
      if (wappend(path, MAX_PATH, s->directory) && wappend(path, MAX_PATH, L"\\") && wappend(path, MAX_PATH, found.cFileName) &&
          read_file(path, &file, &size) == ST_OK) {
        if (parse_file(file, size, &f)) {
          const SIZE_T alg_chars = wlen(algorithms[f.alg].name) + 1;
          BYTE *block = alloc(sizeof(NCryptKeyName) + (f.name_chars + 1 + alg_chars) * sizeof(WCHAR));
          if (!block) { release(file); return E_MEMORY; }
          NCryptKeyName *entry = (NCryptKeyName *)block;
          entry->pszName = (LPWSTR)(block + sizeof *entry);
          copy(entry->pszName, f.name, f.name_chars * sizeof(WCHAR));
          entry->pszName[f.name_chars] = 0;
          entry->pszAlgid = entry->pszName + f.name_chars + 1;
          copy(entry->pszAlgid, algorithms[f.alg].name, alg_chars * sizeof(WCHAR));
          entry->dwLegacyKeySpec = f.key_spec;
          entry->dwFlags = flags & NCRYPT_MACHINE_KEY_FLAG;
          release(file);
          *name = entry;
          return ST_OK;
        }
        release(file);
      }
    }
    if (!FindNextFileW(s->find, &found)) break;
  }
finished:
  s->done = TRUE;
  if (s->find != INVALID_HANDLE_VALUE) { FindClose(s->find); s->find = INVALID_HANDLE_VALUE; }
  return (SECURITY_STATUS)NTE_NO_MORE_ITEMS;
}

/* A change notification on the key directory: the event is signalled when a key file is created, changed or deleted. */
EXPORT SECURITY_STATUS WINAPI NCryptNotifyChangeKey(NCRYPT_PROV_HANDLE provider, HANDLE *event, DWORD flags) {
  if (!provider_of(provider)) return E_HANDLE_;
  if (!event) return E_NULL_REF;
  const DWORD known = NCRYPT_REGISTER_NOTIFY_FLAG | NCRYPT_UNREGISTER_NOTIFY_FLAG | NCRYPT_MACHINE_KEY_FLAG | NCRYPT_SILENT_FLAG;
  if ((flags & ~known) || !(flags & (NCRYPT_REGISTER_NOTIFY_FLAG | NCRYPT_UNREGISTER_NOTIFY_FLAG)) ||
      (flags & (NCRYPT_REGISTER_NOTIFY_FLAG | NCRYPT_UNREGISTER_NOTIFY_FLAG)) == (NCRYPT_REGISTER_NOTIFY_FLAG | NCRYPT_UNREGISTER_NOTIFY_FLAG))
    return E_FLAGS;
  if (flags & NCRYPT_UNREGISTER_NOTIFY_FLAG) {
    if (!*event || !FindCloseChangeNotification(*event)) return E_PARAM;
    *event = NULL;
    return ST_OK;
  }
  WCHAR directory[MAX_PATH];
  if (!key_directory((flags & NCRYPT_MACHINE_KEY_FLAG) != 0, directory, MAX_PATH) || !make_directories(directory)) return (SECURITY_STATUS)NTE_FAIL;
  HANDLE h = FindFirstChangeNotificationW(directory, FALSE, FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_LAST_WRITE | FILE_NOTIFY_CHANGE_SIZE);
  if (h == INVALID_HANDLE_VALUE) return (SECURITY_STATUS)NTE_FAIL;
  *event = h;
  return ST_OK;
}

/* CAPI keys (HCRYPTPROV / HCRYPTKEY of advapi32's providers) cannot be carried over: this OS's advapi32 has no CAPI key containers. */
EXPORT SECURITY_STATUS WINAPI NCryptTranslateHandle(NCRYPT_PROV_HANDLE *provider, NCRYPT_KEY_HANDLE *key, HCRYPTPROV legacy_provider, HCRYPTKEY legacy_key,
                                                   DWORD key_spec, DWORD flags) {
  (void)legacy_key; (void)key_spec; (void)flags;
  if (provider) *provider = 0;
  if (key) *key = 0;
  if (!provider || !legacy_provider) return E_PARAM;
  return E_UNSUPPORTED;
}

/* ------------------------------------------------------------------------------------------------------------------------- keys */

#define CREATE_FLAGS (NCRYPT_MACHINE_KEY_FLAG | NCRYPT_OVERWRITE_KEY_FLAG | NCRYPT_SILENT_FLAG)

EXPORT SECURITY_STATUS WINAPI NCryptCreatePersistedKey(NCRYPT_PROV_HANDLE provider, NCRYPT_KEY_HANDLE *key, LPCWSTR algorithm, LPCWSTR name, DWORD key_spec,
                                                      DWORD flags) {
  Provider *p = provider_of(provider);
  if (!p) return E_HANDLE_;
  if (!key || !algorithm) return E_NULL_REF;
  *key = 0;
  if (flags & ~(DWORD)CREATE_FLAGS) return E_FLAGS;
  if (key_spec > AT_SIGNATURE) return E_PARAM;
  int alg = algorithm_by_name(algorithm);
  if (!alg) return E_UNSUPPORTED;
  if (name && (!*name || wlen(name) > MAX_KEY_NAME)) return E_PARAM;
  const BOOL machine = (flags & NCRYPT_MACHINE_KEY_FLAG) != 0;
  if (name && !(flags & NCRYPT_OVERWRITE_KEY_FLAG) && key_exists(name, machine)) return (SECURITY_STATUS)NTE_EXISTS;
  Key *k = key_new(p, alg);
  if (!k) return E_MEMORY;
  k->machine = machine;
  k->key_spec = key_spec;
  if (name && !(k->name = wdup(name))) { key_free(k); return E_MEMORY; }
  *key = (NCRYPT_KEY_HANDLE)k;
  return ST_OK;
}

EXPORT SECURITY_STATUS WINAPI NCryptOpenKey(NCRYPT_PROV_HANDLE provider, NCRYPT_KEY_HANDLE *key, LPCWSTR name, DWORD key_spec, DWORD flags) {
  Provider *p = provider_of(provider);
  if (!p) return E_HANDLE_;
  if (!key || !name) return E_NULL_REF;
  *key = 0;
  if (flags & ~(DWORD)(NCRYPT_MACHINE_KEY_FLAG | NCRYPT_SILENT_FLAG)) return E_FLAGS;
  if (key_spec > AT_SIGNATURE) return E_PARAM;
  if (!*name || wlen(name) > MAX_KEY_NAME) return (SECURITY_STATUS)NTE_BAD_KEYSET;
  Key *k = key_new(p, ALG_RSA);
  if (!k) return E_MEMORY;
  k->machine = (flags & NCRYPT_MACHINE_KEY_FLAG) != 0;
  if (!(k->name = wdup(name))) { key_free(k); return E_MEMORY; }
  SECURITY_STATUS r = key_load(k);
  if (r != ST_OK) { key_free(k); return r; }
  if (key_spec && k->key_spec && key_spec != k->key_spec) { key_free(k); return (SECURITY_STATUS)NTE_BAD_KEYSET; }
  *key = (NCRYPT_KEY_HANDLE)k;
  return ST_OK;
}

EXPORT SECURITY_STATUS WINAPI NCryptFinalizeKey(NCRYPT_KEY_HANDLE key, DWORD flags) {
  Key *k = key_of(key);
  if (!k || k->finalized) return E_HANDLE_;
  if (flags & ~(DWORD)(NCRYPT_NO_KEY_VALIDATION | NCRYPT_SILENT_FLAG | NCRYPT_WRITE_KEY_TO_LEGACY_STORE_FLAG)) return E_FLAGS;
  if (flags & NCRYPT_WRITE_KEY_TO_LEGACY_STORE_FLAG) return E_UNSUPPORTED;      /* (no CAPI key containers) */
  if (k->handle) {      /* imported with NCRYPT_DO_NOT_FINALIZE_FLAG: the material is there, only the file is missing */
    SECURITY_STATUS r = k->name ? key_save(k) : ST_OK;
    if (r == ST_OK) k->finalized = TRUE;
    return r;
  }
  if (is_kdf(k->alg)) {
    /* a random secret of the key's length */
    const DWORD bytes = k->length / 8;
    BYTE *secret = alloc(bytes);
    if (!secret) return E_MEMORY;
    BCRYPT_KEY_HANDLE h = NULL;
    NTSTATUS s = BCryptGenRandom(NULL, secret, bytes, BCRYPT_USE_SYSTEM_PREFERRED_RNG);
    SECURITY_STATUS r = s < 0 ? from_nt(s) : kdf_key(k, secret, bytes, &h);
    wipe_and_release(secret, bytes);
    if (r != ST_OK) return r;
    r = key_take(k, h);
    if (r == ST_OK && k->name) r = key_save(k);
    if (r != ST_OK) { BCryptDestroyKey(h); k->handle = NULL; k->finalized = FALSE; }
    return r;
  }
  BCRYPT_ALG_HANDLE alg = key_alg(k);
  if (!alg) return is_generic_ec(k->alg) ? E_PARAM : E_UNSUPPORTED;      /* (a generic curve key with neither a curve nor a NIST length) */
  BCRYPT_KEY_HANDLE h = NULL;
  NTSTATUS s;
  if (k->alg == ALG_RSA) {
    /* the key's length in steps of 8 (bcrypt's own pairs go in steps of 64): the kernel makes the full private blob, bcrypt takes it */
    const DWORD bits = k->length, n = (bits + 7) / 8, p1 = ((bits + 1) / 2 + 7) / 8, p2 = (bits / 2 + 7) / 8;
    const DWORD size = sizeof(BCRYPT_RSAKEY_BLOB) + 3 + 2 * n + 3 * p1 + 2 * p2;
    BYTE *blob = alloc(size);
    if (!blob) return E_MEMORY;
    ULONG64 w[14] = {8, 1, 0, 0, 0, 0, P(blob), size, 0, 0, 0, 0, bits, 65537};
    s = NtTcosCrypto(w);
    if (s >= 0) s = BCryptImportKeyPair(alg, NULL, BCRYPT_RSAFULLPRIVATE_BLOB, &h, blob, size, 0);
    wipe_and_release(blob, size);
  } else if (is_ec(k->alg) || is_ffc(k->alg)) {
    /* (DSA and DH: the domain set as a property, or bcrypt makes or picks one of the length) */
    s = BCryptGenerateKeyPair(alg, &h, is_generic_ec(k->alg) ? provider_bits(alg) : k->length, 0);
    if (s >= 0 && k->params) s = BCryptSetProperty(h, k->alg == ALG_DSA ? BCRYPT_DSA_PARAMETERS : BCRYPT_DH_PARAMETERS, k->params, k->params_size, 0);
    if (s >= 0) s = BCryptFinalizeKeyPair(h, 0);
    if (s < 0 && h) { BCryptDestroyKey(h); h = NULL; }
  } else {
    BYTE secret[32];
    s = BCryptGenRandom(NULL, secret, k->length / 8, BCRYPT_USE_SYSTEM_PREFERRED_RNG);
    if (s >= 0 && k->alg != ALG_AES && k->alg != ALG_RC2) {
      /* DES keys get odd parity in each byte's low bit, as CryptoAPI's providers make them (the cipher ignores those bits); DESX's
       * whitening keys are not DES keys and keep all their bits */
      const DWORD des_bytes = k->alg == ALG_DESX ? 8 : k->length / 8;
      for (DWORD i = 0; i < des_bytes; ++i) {
        BYTE b = (BYTE)(secret[i] & 0xFE), ones = 0;
        for (BYTE v = b; v; v &= (BYTE)(v - 1)) ++ones;
        secret[i] = (BYTE)(b | ((ones & 1) ^ 1));
      }
    }
    if (s >= 0) s = BCryptGenerateSymmetricKey(alg, &h, NULL, 0, secret, k->length / 8, 0);
    wipe(secret, sizeof secret);
  }
  if (s < 0) return from_nt(s);
  SECURITY_STATUS r = key_take(k, h);
  if (r == ST_OK && k->name) r = key_save(k);
  if (r != ST_OK) { BCryptDestroyKey(h); k->handle = NULL; k->finalized = FALSE; }
  return r;
}

EXPORT SECURITY_STATUS WINAPI NCryptDeleteKey(NCRYPT_KEY_HANDLE key, DWORD flags) {
  Key *k = key_of(key);
  if (!k) return E_HANDLE_;
  if (flags & ~(DWORD)NCRYPT_SILENT_FLAG) return E_FLAGS;
  if (k->name && k->finalized) {
    WCHAR path[MAX_PATH];
    if (key_path(k->name, k->machine, path, MAX_PATH, NULL, 0) && !DeleteFileW(path) && GetLastError() != ERROR_FILE_NOT_FOUND)
      return GetLastError() == ERROR_ACCESS_DENIED ? (SECURITY_STATUS)NTE_PERM : (SECURITY_STATUS)NTE_FAIL;
  }
  key_free(k);      /* (NCryptDeleteKey frees the handle too) */
  return ST_OK;
}

#include "pkcs8.inc"      /* (PKCS #8 blobs: pkcs8_import, pkcs8_export) */

/* The algorithm a key blob is of, from its magic; 0 if none here. */
static int algorithm_of_magic(DWORD magic) {
  switch (magic) {
    case BCRYPT_RSAPUBLIC_MAGIC: case BCRYPT_RSAPRIVATE_MAGIC: case BCRYPT_RSAFULLPRIVATE_MAGIC: return ALG_RSA;
    case BCRYPT_ECDSA_PUBLIC_P256_MAGIC: case BCRYPT_ECDSA_PRIVATE_P256_MAGIC: return ALG_ECDSA_P256;
    case BCRYPT_ECDSA_PUBLIC_P384_MAGIC: case BCRYPT_ECDSA_PRIVATE_P384_MAGIC: return ALG_ECDSA_P384;
    case BCRYPT_ECDH_PUBLIC_P256_MAGIC: case BCRYPT_ECDH_PRIVATE_P256_MAGIC: return ALG_ECDH_P256;
    case BCRYPT_ECDH_PUBLIC_P384_MAGIC: case BCRYPT_ECDH_PRIVATE_P384_MAGIC: return ALG_ECDH_P384;
    case BCRYPT_ECDSA_PUBLIC_P521_MAGIC: case BCRYPT_ECDSA_PRIVATE_P521_MAGIC: return ALG_ECDSA_P521;
    case BCRYPT_ECDH_PUBLIC_P521_MAGIC: case BCRYPT_ECDH_PRIVATE_P521_MAGIC: return ALG_ECDH_P521;
    case BCRYPT_ECDSA_PUBLIC_GENERIC_MAGIC: case BCRYPT_ECDSA_PRIVATE_GENERIC_MAGIC: return ALG_ECDSA;
    case BCRYPT_ECDH_PUBLIC_GENERIC_MAGIC: case BCRYPT_ECDH_PRIVATE_GENERIC_MAGIC: return ALG_ECDH;
    case BCRYPT_DSA_PUBLIC_MAGIC: case BCRYPT_DSA_PRIVATE_MAGIC: case BCRYPT_DSA_PUBLIC_MAGIC_V2: case BCRYPT_DSA_PRIVATE_MAGIC_V2: return ALG_DSA;
    case BCRYPT_DH_PUBLIC_MAGIC: case BCRYPT_DH_PRIVATE_MAGIC: return ALG_DH;
  }
  return 0;
}

/* A UTF-16 string in a buffer: NUL-terminated within it. */
static BOOL buffer_text(const NCryptBuffer *b) { return b->pvBuffer && b->cbBuffer >= 2 && b->cbBuffer % 2 == 0 && !((const WCHAR *)b->pvBuffer)[b->cbBuffer / 2 - 1]; }

/* The blob types of each family, as NCryptImportKey and NCryptExportKey take them. */
static BOOL is_dsa_type(const WCHAR *t) {
  return wequal(t, BCRYPT_DSA_PUBLIC_BLOB) || wequal(t, BCRYPT_DSA_PRIVATE_BLOB) || wequal(t, LEGACY_DSA_PUBLIC_BLOB) || wequal(t, LEGACY_DSA_PRIVATE_BLOB) ||
         wequal(t, LEGACY_DSA_V2_PUBLIC_BLOB) || wequal(t, LEGACY_DSA_V2_PRIVATE_BLOB);
}
static BOOL is_dh_type(const WCHAR *t) {
  return wequal(t, BCRYPT_DH_PUBLIC_BLOB) || wequal(t, BCRYPT_DH_PRIVATE_BLOB) || wequal(t, LEGACY_DH_PUBLIC_BLOB) || wequal(t, LEGACY_DH_PRIVATE_BLOB);
}
static BOOL is_rsa_type(const WCHAR *t) {
  return wequal(t, BCRYPT_RSAPUBLIC_BLOB) || wequal(t, BCRYPT_RSAPRIVATE_BLOB) || wequal(t, BCRYPT_RSAFULLPRIVATE_BLOB) || wequal(t, LEGACY_RSAPUBLIC_BLOB) ||
         wequal(t, LEGACY_RSAPRIVATE_BLOB);
}
static BOOL is_ecc_type(const WCHAR *t) { return wequal(t, BCRYPT_ECCPUBLIC_BLOB) || wequal(t, BCRYPT_ECCPRIVATE_BLOB); }
static BOOL is_public_type(const WCHAR *t) {
  return wequal(t, BCRYPT_PUBLIC_KEY_BLOB) || wequal(t, BCRYPT_RSAPUBLIC_BLOB) || wequal(t, BCRYPT_ECCPUBLIC_BLOB) || wequal(t, LEGACY_RSAPUBLIC_BLOB) ||
         wequal(t, BCRYPT_DSA_PUBLIC_BLOB) || wequal(t, LEGACY_DSA_PUBLIC_BLOB) || wequal(t, LEGACY_DSA_V2_PUBLIC_BLOB) || wequal(t, BCRYPT_DH_PUBLIC_BLOB) ||
         wequal(t, LEGACY_DH_PUBLIC_BLOB);
}
static BOOL is_private_type(const WCHAR *t) {
  return wequal(t, BCRYPT_PRIVATE_KEY_BLOB) || wequal(t, BCRYPT_RSAPRIVATE_BLOB) || wequal(t, BCRYPT_RSAFULLPRIVATE_BLOB) || wequal(t, BCRYPT_ECCPRIVATE_BLOB) ||
         wequal(t, LEGACY_RSAPRIVATE_BLOB) || wequal(t, BCRYPT_DSA_PRIVATE_BLOB) || wequal(t, LEGACY_DSA_PRIVATE_BLOB) || wequal(t, LEGACY_DSA_V2_PRIVATE_BLOB) ||
         wequal(t, BCRYPT_DH_PRIVATE_BLOB) || wequal(t, LEGACY_DH_PRIVATE_BLOB);
}

#define IMPORT_FLAGS (NCRYPT_NO_KEY_VALIDATION | NCRYPT_MACHINE_KEY_FLAG | NCRYPT_SILENT_FLAG | NCRYPT_OVERWRITE_KEY_FLAG | NCRYPT_DO_NOT_FINALIZE_FLAG)

EXPORT SECURITY_STATUS WINAPI NCryptImportKey(NCRYPT_PROV_HANDLE provider, NCRYPT_KEY_HANDLE import_key, LPCWSTR blob_type, NCryptBufferDesc *parameters,
                                             NCRYPT_KEY_HANDLE *key, PBYTE data, DWORD size, DWORD flags) {
  Provider *p = provider_of(provider);
  if (!p) return E_HANDLE_;
  if (!key || !blob_type) return E_NULL_REF;
  *key = 0;
  if (flags & ~(DWORD)IMPORT_FLAGS) return E_FLAGS;
  if (!data || !size) return E_PARAM;
  if (import_key) return key_of(import_key) ? E_UNSUPPORTED : E_HANDLE_;      /* (wrapped blobs) */
  /* a name in the parameters makes the key a persisted one; a curve name says what a generic ECC blob's curve is; a secret opens an
   * encrypted PKCS #8 blob */
  const WCHAR *name = NULL, *curve = NULL;
  const NCryptBuffer *secret = NULL;
  if (parameters) {
    if (parameters->ulVersion != NCRYPTBUFFER_VERSION || (parameters->cBuffers && !parameters->pBuffers)) return E_PARAM;
    for (ULONG i = 0; i < parameters->cBuffers; ++i) {
      const NCryptBuffer *b = &parameters->pBuffers[i];
      if (b->BufferType == NCRYPTBUFFER_PKCS_KEY_NAME) {
        if (b->cbBuffer < 4 || !buffer_text(b)) return E_PARAM;
        name = b->pvBuffer;
      } else if (b->BufferType == NCRYPTBUFFER_ECC_CURVE_NAME) {
        if (b->cbBuffer < 4 || !buffer_text(b)) return E_PARAM;
        curve = b->pvBuffer;
      } else if (b->BufferType == NCRYPTBUFFER_PKCS_SECRET) {
        if (b->cbBuffer && !b->pvBuffer) return E_PARAM;
        secret = b;
      }
    }
  }
  int alg = 0;
  const WCHAR *bcrypt_type = blob_type;      /* (what bcrypt is given) */
  const BYTE *material = data;
  DWORD material_size = size;
  BYTE *owned = NULL;
  DWORD owned_size = 0;
  SECURITY_STATUS r;
  if (wequal(blob_type, NCRYPT_CIPHER_KEY_BLOB)) {
    const NCRYPT_KEY_BLOB_HEADER *hd = (const NCRYPT_KEY_BLOB_HEADER *)data;
    if (size < sizeof *hd || hd->cbSize != sizeof *hd || hd->dwMagic != NCRYPT_CIPHER_KEY_BLOB_MAGIC || hd->cbAlgName < 4 || hd->cbAlgName % 2 ||
        (ULONG64)sizeof *hd + hd->cbAlgName + hd->cbKeyData != size)
      return (SECURITY_STATUS)NTE_BAD_DATA;
    const WCHAR *alg_name = (const WCHAR *)(data + sizeof *hd);
    if (alg_name[hd->cbAlgName / 2 - 1]) return (SECURITY_STATUS)NTE_BAD_DATA;
    alg = algorithm_by_name(alg_name);
    if (!is_symmetric(alg)) return E_UNSUPPORTED;
    /* The key data is a BCRYPT_KEY_DATA_BLOB (header and key), as Windows writes it; the bare key bytes are taken too. bcrypt takes the former. */
    const BYTE *key_data = data + sizeof *hd + hd->cbAlgName;
    const BCRYPT_KEY_DATA_BLOB_HEADER *inner = (const BCRYPT_KEY_DATA_BLOB_HEADER *)key_data;
    const BOOL has_header = hd->cbKeyData >= sizeof *inner && inner->dwMagic == BCRYPT_KEY_DATA_BLOB_MAGIC &&
                            inner->dwVersion == BCRYPT_KEY_DATA_BLOB_VERSION1 && inner->cbKeyData == hd->cbKeyData - sizeof *inner;
    const DWORD key_bytes = has_header ? inner->cbKeyData : hd->cbKeyData;
    owned_size = sizeof(BCRYPT_KEY_DATA_BLOB_HEADER) + key_bytes;
    if (!(owned = alloc(owned_size))) return E_MEMORY;
    BCRYPT_KEY_DATA_BLOB_HEADER kd = {BCRYPT_KEY_DATA_BLOB_MAGIC, BCRYPT_KEY_DATA_BLOB_VERSION1, key_bytes};
    copy(owned, &kd, sizeof kd);
    copy(owned + sizeof kd, key_data + (has_header ? sizeof *inner : 0), key_bytes);
    bcrypt_type = BCRYPT_KEY_DATA_BLOB;
  } else if (wequal(blob_type, NCRYPT_PKCS8_PRIVATE_KEY_BLOB)) {
    /* PrivateKeyInfo or EncryptedPrivateKeyInfo: the key as one of bcrypt's private blobs */
    r = pkcs8_import(data, size, secret, &alg, &curve, &bcrypt_type, &owned, &owned_size);
    if (r != ST_OK) return r;
  } else if (wequal(blob_type, LEGACY_RSAPRIVATE_BLOB) || wequal(blob_type, LEGACY_RSAPUBLIC_BLOB)) {
    alg = ALG_RSA;
  } else if (wequal(blob_type, LEGACY_DSA_PUBLIC_BLOB) || wequal(blob_type, LEGACY_DSA_PRIVATE_BLOB) || wequal(blob_type, LEGACY_DSA_V2_PUBLIC_BLOB) ||
             wequal(blob_type, LEGACY_DSA_V2_PRIVATE_BLOB)) {
    alg = ALG_DSA;
  } else if (wequal(blob_type, LEGACY_DH_PUBLIC_BLOB) || wequal(blob_type, LEGACY_DH_PRIVATE_BLOB)) {
    alg = ALG_DH;
  } else if (is_public_type(blob_type) || is_private_type(blob_type)) {
    if (size < 8) return (SECURITY_STATUS)NTE_BAD_DATA;
    alg = algorithm_of_magic(*(const DWORD *)data);
    if (!alg || (is_rsa_type(blob_type) && alg != ALG_RSA) || (is_ecc_type(blob_type) && !is_ec(alg)) || (is_dsa_type(blob_type) && alg != ALG_DSA) ||
        (is_dh_type(blob_type) && alg != ALG_DH))
      return E_PARAM;
    if (is_generic_ec(alg) && !curve) return E_PARAM;      /* (a generic blob does not say its curve) */
  } else {
    return E_UNSUPPORTED;      /* (opaque and protected blobs) */
  }
  if (owned) { material = owned; material_size = owned_size; }
  const BOOL machine = (flags & NCRYPT_MACHINE_KEY_FLAG) != 0;
  r = ST_OK;
  if (name && !(flags & NCRYPT_OVERWRITE_KEY_FLAG) && key_exists(name, machine)) r = (SECURITY_STATUS)NTE_EXISTS;
  Key *k = r == ST_OK ? key_new(p, alg) : NULL;
  if (r == ST_OK && !k) r = E_MEMORY;
  if (r == ST_OK) {
    k->machine = machine;
    if ((name && !(k->name = wdup(name))) || (is_generic_ec(alg) && curve && !(k->curve = wdup(curve)))) r = E_MEMORY;
  }
  BCRYPT_KEY_HANDLE h = NULL;
  if (r == ST_OK) {
    if (is_kdf(alg)) {
      r = kdf_key(k, material + sizeof(BCRYPT_KEY_DATA_BLOB_HEADER), material_size - sizeof(BCRYPT_KEY_DATA_BLOB_HEADER), &h);
    } else {
      BCRYPT_ALG_HANDLE bcrypt = key_alg(k);
      if (!bcrypt) r = is_generic_ec(alg) ? E_PARAM : E_UNSUPPORTED;      /* (a curve bcrypt does not have) */
      else r = from_nt(is_cipher(alg) ? BCryptImportKey(bcrypt, NULL, BCRYPT_KEY_DATA_BLOB, &h, NULL, 0, (PUCHAR)material, material_size, 0)
                                       : BCryptImportKeyPair(bcrypt, NULL, bcrypt_type, &h, (PUCHAR)material, material_size, 0));
    }
  }
  if (owned) wipe_and_release(owned, owned_size);
  if (r == ST_OK && (r = key_take(k, h)) != ST_OK) { BCryptDestroyKey(h); k->handle = NULL; }
  if (r != ST_OK) {
    if (k) key_free(k);
    return r;
  }
  /* a named key is written now, unless the caller sets properties first (the export policy, the key usage) and finalizes: then
   * NCryptFinalizeKey writes it, and until then the key is not usable (an ephemeral key as much as a named one) */
  if (flags & NCRYPT_DO_NOT_FINALIZE_FLAG) {
    k->finalized = FALSE;      /* (the material is there: NCryptFinalizeKey only stores it) */
  } else if (name && (r = key_save(k)) != ST_OK) {
    key_free(k);
    return r;
  }
  *key = (NCRYPT_KEY_HANDLE)k;
  return ST_OK;
}

EXPORT SECURITY_STATUS WINAPI NCryptExportKey(NCRYPT_KEY_HANDLE key, NCRYPT_KEY_HANDLE export_key, LPCWSTR blob_type, NCryptBufferDesc *parameters, PBYTE output,
                                             DWORD capacity, DWORD *result, DWORD flags) {
  Key *k = key_of(key);
  if (!k) return E_HANDLE_;
  if (!blob_type || !result) return E_NULL_REF;
  if (flags & ~(DWORD)NCRYPT_SILENT_FLAG) return E_FLAGS;
  if (export_key) return key_of(export_key) ? E_UNSUPPORTED : E_HANDLE_;      /* (wrapped blobs) */
  if (!k->finalized) return E_KEY_STATE;
  if (parameters && (parameters->ulVersion != NCRYPTBUFFER_VERSION || (parameters->cBuffers && !parameters->pBuffers))) return E_PARAM;
  const BOOL plaintext = (k->export_policy & NCRYPT_ALLOW_PLAINTEXT_EXPORT_FLAG) != 0;
  if (is_kdf(k->alg)) return E_UNSUPPORTED;      /* (as bcrypt: a key derivation key's secret is not given out) */
  if (is_cipher(k->alg)) {
    const BOOL cipher_blob = wequal(blob_type, NCRYPT_CIPHER_KEY_BLOB);
    if (!cipher_blob && !wequal(blob_type, BCRYPT_KEY_DATA_BLOB)) return E_UNSUPPORTED;
    if (!plaintext) return E_UNSUPPORTED;      /* (the export policy) */
    BYTE *blob;
    DWORD blob_size;
    SECURITY_STATUS r = export_private(k, &blob, &blob_size);
    if (r != ST_OK) return r;
    if (!cipher_blob) { r = give(blob, blob_size, output, capacity, result); wipe_and_release(blob, blob_size); return r; }
    /* the header, the algorithm's name, then the key as a BCRYPT_KEY_DATA_BLOB */
    const WCHAR *alg_name = algorithms[k->alg].name;
    const DWORD name_size = (DWORD)((wlen(alg_name) + 1) * sizeof(WCHAR));
    const DWORD need = sizeof(NCRYPT_KEY_BLOB_HEADER) + name_size + blob_size;
    *result = need;
    if (output) {
      if (capacity < need) r = E_SMALL;
      else {
        NCRYPT_KEY_BLOB_HEADER hd = {sizeof hd, NCRYPT_CIPHER_KEY_BLOB_MAGIC, name_size, blob_size};
        copy(output, &hd, sizeof hd);
        copy(output + sizeof hd, alg_name, name_size);
        copy(output + sizeof hd + name_size, blob, blob_size);
      }
    }
    wipe_and_release(blob, blob_size);
    return r;
  }
  if (wequal(blob_type, NCRYPT_PKCS8_PRIVATE_KEY_BLOB)) {
    /* an encrypted PKCS #8 blob (a secret in the parameters) needs only the export flag, a plain one the plaintext export flag */
    const NCryptBuffer *secret = NULL;
    for (ULONG i = 0; parameters && i < parameters->cBuffers; ++i)
      if (parameters->pBuffers[i].BufferType == NCRYPTBUFFER_PKCS_SECRET) secret = &parameters->pBuffers[i];
    if (!(secret ? (k->export_policy & (NCRYPT_ALLOW_EXPORT_FLAG | NCRYPT_ALLOW_PLAINTEXT_EXPORT_FLAG)) != 0 : plaintext)) return E_UNSUPPORTED;
    BYTE *der;
    DWORD der_size;
    SECURITY_STATUS r = pkcs8_export(k, parameters, &der, &der_size);
    if (r != ST_OK) return r;
    r = give(der, der_size, output, capacity, result);
    wipe_and_release(der, der_size);
    return r;
  }
  const BOOL is_public = is_public_type(blob_type), is_private = is_private_type(blob_type);
  if (!is_public && !is_private) return E_UNSUPPORTED;
  if (is_private && !plaintext) return E_UNSUPPORTED;      /* (the export policy) */
  if ((is_rsa_type(blob_type) && k->alg != ALG_RSA) || (is_ecc_type(blob_type) && !is_ec(k->alg)) || (is_dsa_type(blob_type) && k->alg != ALG_DSA) ||
      (is_dh_type(blob_type) && k->alg != ALG_DH))
    return E_PARAM;
  DWORD size = 0;
  NTSTATUS s = BCryptExportKey(k->handle, NULL, blob_type, output, capacity, &size, 0);
  *result = size;
  return from_nt(s);
}

/* ------------------------------------------------------------------------------------------------------------------------- properties */

static SECURITY_STATUS provider_property(Provider *p, LPCWSTR property, PBYTE out, DWORD capacity, DWORD *result) {
  (void)p;
  if (wequal(property, NCRYPT_NAME_PROPERTY)) return give_text(MS_KEY_STORAGE_PROVIDER, out, capacity, result);
  if (wequal(property, NCRYPT_IMPL_TYPE_PROPERTY)) return give_dword(NCRYPT_IMPL_SOFTWARE_FLAG, out, capacity, result);
  if (wequal(property, NCRYPT_VERSION_PROPERTY)) return give_dword(0x00010000, out, capacity, result);
  if (wequal(property, NCRYPT_MAX_NAME_LENGTH_PROPERTY)) return give_dword(MAX_KEY_NAME, out, capacity, result);
  if (wequal(property, NCRYPT_SECURITY_DESCR_SUPPORT_PROPERTY)) return give_dword(0, out, capacity, result);      /* (no access checks on keys) */
  if (wequal(property, NCRYPT_USE_CONTEXT_PROPERTY) || wequal(property, NCRYPT_WINDOW_HANDLE_PROPERTY)) return E_NOT_FOUND;
  return E_UNSUPPORTED;
}

static SECURITY_STATUS key_property(Key *k, LPCWSTR property, PBYTE out, DWORD capacity, DWORD *result, DWORD flags) {
  const struct Algorithm *a = &algorithms[k->alg];
  if (wequal(property, NCRYPT_NAME_PROPERTY)) return k->name ? give_text(k->name, out, capacity, result) : E_UNSUPPORTED;
  if (wequal(property, NCRYPT_UNIQUE_NAME_PROPERTY)) {
    WCHAR path[MAX_PATH], unique[40];
    if (!k->name || !key_path(k->name, k->machine, path, MAX_PATH, unique, 40)) return E_UNSUPPORTED;
    return give_text(unique, out, capacity, result);
  }
  if (wequal(property, NCRYPT_ALGORITHM_PROPERTY)) return give_text(a->name, out, capacity, result);
  if (wequal(property, NCRYPT_ALGORITHM_GROUP_PROPERTY)) return give_text(a->group, out, capacity, result);
  if (wequal(property, NCRYPT_LENGTH_PROPERTY) || wequal(property, BCRYPT_PUBLIC_KEY_LENGTH)) {
    if (is_symmetric(k->alg) && wequal(property, BCRYPT_PUBLIC_KEY_LENGTH)) return E_UNSUPPORTED;
    return give_dword(k->length, out, capacity, result);
  }
  if (wequal(property, NCRYPT_LENGTHS_PROPERTY)) return give(&a->lengths, sizeof a->lengths, out, capacity, result);
  if (wequal(property, NCRYPT_BLOCK_LENGTH_PROPERTY)) {
    if (k->alg == ALG_RSA) return give_dword((k->length + 7) / 8, out, capacity, result);
    if (is_cipher(k->alg)) return give_dword(cipher_block(k->alg), out, capacity, result);
    return E_UNSUPPORTED;
  }
  if (wequal(property, BCRYPT_SIGNATURE_LENGTH)) {
    if (k->alg == ALG_RSA) return give_dword((k->length + 7) / 8, out, capacity, result);
    if (k->alg == ALG_DSA || is_generic_ec(k->alg)) {
      /* bcrypt's key knows (a DSA key's q); before it exists, from the length */
      DWORD v = 0, size = 0;
      if (k->finalized && BCryptGetProperty(k->handle, BCRYPT_SIGNATURE_LENGTH, (PUCHAR)&v, sizeof v, &size, 0) >= 0) return give_dword(v, out, capacity, result);
      if (k->alg == ALG_ECDH) return E_UNSUPPORTED;
      if (k->alg == ALG_DSA) return give_dword(k->length > 1024 ? 64 : 40, out, capacity, result);
    }
    if (is_ecdsa(k->alg)) return give_dword(2 * ((k->length + 7) / 8), out, capacity, result);      /* (r and s, P-521's 66 bytes each) */
    return E_UNSUPPORTED;
  }
  if (wequal(property, BCRYPT_DSA_PARAMETERS) || wequal(property, BCRYPT_DH_PARAMETERS)) {
    if (k->alg != (wequal(property, BCRYPT_DSA_PARAMETERS) ? ALG_DSA : ALG_DH)) return E_UNSUPPORTED;
    if (!k->finalized) return k->params ? give(k->params, k->params_size, out, capacity, result) : E_NOT_FOUND;
    ULONG size = 0;
    NTSTATUS s = BCryptGetProperty(k->handle, property, out, capacity, &size, 0);
    *result = size;
    return from_nt(s);
  }
  if (wequal(property, NCRYPT_CHAINING_MODE_PROPERTY)) return is_cipher(k->alg) ? give_text(chaining_modes[k->chaining], out, capacity, result) : E_UNSUPPORTED;
  if (wequal(property, BCRYPT_AUTH_TAG_LENGTH)) {
    if (k->alg != ALG_AES) return E_UNSUPPORTED;
    BCRYPT_AUTH_TAG_LENGTHS_STRUCT tags = {12, 16, 1};
    return give(&tags, sizeof tags, out, capacity, result);
  }
  if (wequal(property, NCRYPT_ECC_CURVE_NAME_PROPERTY)) {
    if (!is_ec(k->alg)) return E_UNSUPPORTED;
    if (k->curve) return give_text(k->curve, out, capacity, result);
    const WCHAR *nist = nist_curve(k->length);
    return nist ? give_text(nist, out, capacity, result) : E_NOT_FOUND;
  }
  if (wequal(property, NCRYPT_EXPORT_POLICY_PROPERTY)) return give_dword(k->export_policy, out, capacity, result);
  if (wequal(property, NCRYPT_KEY_USAGE_PROPERTY)) return give_dword(k->key_usage, out, capacity, result);
  if (wequal(property, NCRYPT_KEY_TYPE_PROPERTY)) return give_dword(k->machine ? NCRYPT_MACHINE_KEY_FLAG : 0, out, capacity, result);
  if (wequal(property, NCRYPT_PROVIDER_HANDLE_PROPERTY)) {
    /* a handle of the provider of its own (the caller frees it) */
    *result = sizeof(NCRYPT_PROV_HANDLE);
    if (!out) return ST_OK;
    if (capacity < sizeof(NCRYPT_PROV_HANDLE)) return E_SMALL;
    InterlockedIncrement(&k->provider->obj.refs);
    NCRYPT_PROV_HANDLE h = (NCRYPT_PROV_HANDLE)k->provider;
    copy(out, &h, sizeof h);
    return ST_OK;
  }
  if (wequal(property, NCRYPT_UI_POLICY_PROPERTY)) {
    if (!k->has_ui_policy) return E_NOT_FOUND;
    const WCHAR *texts[3] = {k->ui_title, k->ui_friendly, k->ui_description};
    DWORD need = sizeof(NCRYPT_UI_POLICY);
    for (int i = 0; i < 3; ++i) if (texts[i]) need += (DWORD)((wlen(texts[i]) + 1) * sizeof(WCHAR));
    *result = need;
    if (!out) return ST_OK;
    if (capacity < need) return E_SMALL;
    NCRYPT_UI_POLICY policy = {k->ui_version, k->ui_flags, NULL, NULL, NULL};
    LPCWSTR *slots[3] = {&policy.pszCreationTitle, &policy.pszFriendlyName, &policy.pszDescription};
    BYTE *at = out + sizeof policy;
    for (int i = 0; i < 3; ++i) {
      if (!texts[i]) continue;
      const SIZE_T n = (wlen(texts[i]) + 1) * sizeof(WCHAR);
      copy(at, texts[i], n);
      *slots[i] = (LPCWSTR)at;
      at += n;
    }
    copy(out, &policy, sizeof policy);
    return ST_OK;
  }
  if (wequal(property, NCRYPT_WINDOW_HANDLE_PROPERTY)) return k->has_window ? give(&k->window, sizeof k->window, out, capacity, result) : E_NOT_FOUND;
  if (wequal(property, NCRYPT_USE_CONTEXT_PROPERTY)) return k->use_context ? give_text(k->use_context, out, capacity, result) : E_NOT_FOUND;
  if (wequal(property, NCRYPT_CERTIFICATE_PROPERTY)) return k->certificate ? give(k->certificate, k->certificate_size, out, capacity, result) : E_NOT_FOUND;
  if (wequal(property, NCRYPT_LAST_MODIFIED_PROPERTY)) {
    WCHAR path[MAX_PATH];
    WIN32_FILE_ATTRIBUTE_DATA data;
    if (!k->name || !k->finalized || !key_path(k->name, k->machine, path, MAX_PATH, NULL, 0) || !GetFileAttributesExW(path, GetFileExInfoStandard, &data))
      return E_NOT_FOUND;
    return give(&data.ftLastWriteTime, sizeof(FILETIME), out, capacity, result);
  }
  if (wequal(property, NCRYPT_SECURITY_DESCR_PROPERTY)) {
    const DWORD info = OWNER_SECURITY_INFORMATION | GROUP_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION | SACL_SECURITY_INFORMATION;
    if (!(flags & info)) return E_FLAGS;
    return E_UNSUPPORTED;      /* (keys have no access control here) */
  }
  return E_UNSUPPORTED;
}

EXPORT SECURITY_STATUS WINAPI NCryptGetProperty(NCRYPT_HANDLE object, LPCWSTR property, PBYTE output, DWORD capacity, DWORD *result, DWORD flags) {
  Object *o = object_of(object, 0);
  if (!o || o->kind == OBJ_SECRET) return E_HANDLE_;
  if (!property || !result) return E_NULL_REF;
  *result = 0;
  const DWORD security = OWNER_SECURITY_INFORMATION | GROUP_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION | SACL_SECURITY_INFORMATION | LABEL_SECURITY_INFORMATION;
  if (flags & ~(DWORD)(NCRYPT_SILENT_FLAG | NCRYPT_PERSIST_ONLY_FLAG | security)) return E_FLAGS;
  if (o->kind == OBJ_PROVIDER) return provider_property((Provider *)o, property, output, capacity, result);
  return key_property((Key *)o, property, output, capacity, result, flags);
}

static SECURITY_STATUS set_text(WCHAR **slot, const BYTE *input, DWORD size) {
  if (!input || size < 2 || size % 2 || ((const WCHAR *)input)[size / 2 - 1]) return E_PARAM;
  WCHAR *copy_ = alloc(size);
  if (!copy_) return E_MEMORY;
  copy(copy_, input, size);
  release(*slot);
  *slot = copy_;
  return ST_OK;
}

EXPORT SECURITY_STATUS WINAPI NCryptSetProperty(NCRYPT_HANDLE object, LPCWSTR property, PBYTE input, DWORD size, DWORD flags) {
  Object *o = object_of(object, 0);
  if (!o || o->kind == OBJ_SECRET) return E_HANDLE_;
  if (!property) return E_NULL_REF;
  if (flags & ~(DWORD)(NCRYPT_SILENT_FLAG | NCRYPT_PERSIST_FLAG | NCRYPT_PERSIST_ONLY_FLAG)) return E_FLAGS;
  if (!input && size) return E_PARAM;
  if (o->kind == OBJ_PROVIDER) {
    if (wequal(property, NCRYPT_WINDOW_HANDLE_PROPERTY) || wequal(property, NCRYPT_USE_CONTEXT_PROPERTY)) return ST_OK;      /* (nothing asks the user anything) */
    return E_UNSUPPORTED;
  }
  Key *k = (Key *)o;
  SECURITY_STATUS r;
  BOOL persisted_change = FALSE;
  if (wequal(property, NCRYPT_LENGTH_PROPERTY)) {
    if (size != sizeof(DWORD)) return E_PARAM;
    const DWORD v = *(const DWORD *)input;
    const NCRYPT_SUPPORTED_LENGTHS *l = &algorithms[k->alg].lengths;
    if (v < l->dwMinLength || v > l->dwMaxLength || (l->dwIncrement && (v - l->dwMinLength) % l->dwIncrement)) return E_PARAM;
    if (k->alg == ALG_DSA && v > 1024 && v != 2048 && v != 3072) return E_PARAM;      /* (FIPS 186-2 up to 1024 bits, then 186-3's lengths) */
    if (is_generic_ec(k->alg) && (k->curve ? v != k->length : !nist_curve(v))) return E_PARAM;      /* (the length names a NIST curve, or is the curve's) */
    if (k->finalized) return ST_OK;      /* (Windows takes it on a finalized key too; the key keeps its length) */
    if (k->length != v && k->own_alg) { BCryptCloseAlgorithmProvider(k->own_alg, 0); k->own_alg = NULL; }
    k->length = v;
    return ST_OK;
  }
  if (wequal(property, NCRYPT_ECC_CURVE_NAME_PROPERTY)) {
    if (!is_generic_ec(k->alg)) return E_UNSUPPORTED;      /* (the named algorithms' curves are fixed) */
    if (!input || size < 4 || size % 2 || ((const WCHAR *)input)[size / 2 - 1] || size / 2 - 1 > MAX_CURVE_NAME) return E_PARAM;
    if (k->finalized) return E_KEY_STATE;
    BCRYPT_ALG_HANDLE h = open_curve(k->alg, (const WCHAR *)input);
    if (!h) return E_PARAM;      /* (a curve bcrypt does not have for this algorithm) */
    WCHAR *name = wdup((const WCHAR *)input);
    if (!name) { BCryptCloseAlgorithmProvider(h, 0); return E_MEMORY; }
    if (k->own_alg) BCryptCloseAlgorithmProvider(k->own_alg, 0);
    release(k->curve);
    k->own_alg = h;
    k->curve = name;
    k->length = provider_bits(h);
    return ST_OK;
  }
  if (wequal(property, BCRYPT_DSA_PARAMETERS) || wequal(property, BCRYPT_DH_PARAMETERS)) {
    /* the domain the key is made in: kept until NCryptFinalizeKey gives it to bcrypt (which checks it), and the key's length from now on */
    const BOOL dsa = wequal(property, BCRYPT_DSA_PARAMETERS);
    if (k->alg != (dsa ? ALG_DSA : ALG_DH)) return E_UNSUPPORTED;
    if (k->finalized) return E_KEY_STATE;
    DWORD bits;
    if (dsa) {
      const BCRYPT_DSA_PARAMETER_HEADER *hd = (const BCRYPT_DSA_PARAMETER_HEADER *)input;
      if (!input || size < sizeof(DWORD) * 3 || hd->cbLength != size) return E_PARAM;
      if (hd->dwMagic == BCRYPT_DSA_PARAMETERS_MAGIC) {
        if (size < sizeof *hd || hd->cbKeyLength > 128) return E_PARAM;
      } else if (hd->dwMagic == BCRYPT_DSA_PARAMETERS_MAGIC_V2) {
        if (size < sizeof(BCRYPT_DSA_PARAMETER_HEADER_V2)) return E_PARAM;
      } else {
        return E_PARAM;
      }
      bits = hd->cbKeyLength * 8;
      if (bits < 512 || (bits > 1024 && bits != 2048 && bits != 3072) || bits % 64) return E_PARAM;
    } else {
      const BCRYPT_DH_PARAMETER_HEADER *hd = (const BCRYPT_DH_PARAMETER_HEADER *)input;
      if (!input || size < sizeof *hd || hd->cbLength != size || hd->dwMagic != BCRYPT_DH_PARAMETERS_MAGIC || size != sizeof *hd + 2 * hd->cbKeyLength) return E_PARAM;
      bits = hd->cbKeyLength * 8;
      if (bits < 512 || bits > 4096 || bits % 64) return E_PARAM;
    }
    BYTE *params = alloc(size);
    if (!params) return E_MEMORY;
    copy(params, input, size);
    release(k->params);
    k->params = params;
    k->params_size = size;
    k->length = bits;
    return ST_OK;
  }
  if (wequal(property, NCRYPT_EXPORT_POLICY_PROPERTY)) {
    if (size != sizeof(DWORD)) return E_PARAM;
    const DWORD v = *(const DWORD *)input;
    if (v & ~(DWORD)(NCRYPT_ALLOW_EXPORT_FLAG | NCRYPT_ALLOW_PLAINTEXT_EXPORT_FLAG | NCRYPT_ALLOW_ARCHIVING_FLAG | NCRYPT_ALLOW_PLAINTEXT_ARCHIVING_FLAG)) return E_PARAM;
    if (k->finalized && (v & ~k->export_policy)) return (SECURITY_STATUS)NTE_PERM;      /* (a finalized key's policy only narrows) */
    k->export_policy = v;
    persisted_change = TRUE;
  } else if (wequal(property, NCRYPT_KEY_USAGE_PROPERTY)) {
    if (size != sizeof(DWORD)) return E_PARAM;
    const DWORD v = *(const DWORD *)input;
    if (v & ~(DWORD)NCRYPT_ALLOW_ALL_USAGES) return E_PARAM;
    if (k->finalized && (v & ~k->key_usage)) return (SECURITY_STATUS)NTE_PERM;
    k->key_usage = v;
    persisted_change = TRUE;
  } else if (wequal(property, NCRYPT_CHAINING_MODE_PROPERTY)) {
    if (!is_cipher(k->alg)) return E_UNSUPPORTED;
    if (!input || size < 2 || size % 2 || ((const WCHAR *)input)[size / 2 - 1]) return E_PARAM;
    DWORD mode = 3;
    for (DWORD i = 0; i < 3; ++i) if (wequal((const WCHAR *)input, chaining_modes[i])) mode = i;
    if (mode == 3) return E_UNSUPPORTED;
    if (k->finalized) {
      NTSTATUS s = BCryptSetProperty(k->handle, BCRYPT_CHAINING_MODE, input, size, 0);
      if (s < 0) return from_nt(s);
    }
    k->chaining = mode;
    persisted_change = TRUE;
  } else if (wequal(property, NCRYPT_UI_POLICY_PROPERTY)) {
    if (size != sizeof(NCRYPT_UI_POLICY)) return E_PARAM;
    const NCRYPT_UI_POLICY *policy = (const NCRYPT_UI_POLICY *)input;
    if (policy->dwFlags & ~(DWORD)(NCRYPT_UI_PROTECT_KEY_FLAG | NCRYPT_UI_FORCE_HIGH_PROTECTION_FLAG)) return E_PARAM;
    if (policy->dwFlags) return E_UNSUPPORTED;      /* (strong key protection asks the user for a password on every use: no secure desktop here) */
    WCHAR *texts[3] = {NULL, NULL, NULL};
    const LPCWSTR given[3] = {policy->pszCreationTitle, policy->pszFriendlyName, policy->pszDescription};
    for (int i = 0; i < 3; ++i)
      if (given[i] && !(texts[i] = wdup(given[i]))) { for (int j = 0; j < i; ++j) release(texts[j]); return E_MEMORY; }
    release(k->ui_title); release(k->ui_friendly); release(k->ui_description);
    k->ui_title = texts[0]; k->ui_friendly = texts[1]; k->ui_description = texts[2];
    k->ui_version = policy->dwVersion;
    k->ui_flags = policy->dwFlags;
    k->has_ui_policy = TRUE;
    return ST_OK;
  } else if (wequal(property, NCRYPT_WINDOW_HANDLE_PROPERTY)) {
    if (size != sizeof(HWND)) return E_PARAM;
    copy(&k->window, input, sizeof(HWND));
    k->has_window = TRUE;
    return ST_OK;
  } else if (wequal(property, NCRYPT_USE_CONTEXT_PROPERTY)) {
    return set_text(&k->use_context, input, size);
  } else if (wequal(property, NCRYPT_CERTIFICATE_PROPERTY)) {
    BYTE *certificate = size ? alloc(size) : NULL;
    if (size && !certificate) return E_MEMORY;
    if (size) copy(certificate, input, size);
    release(k->certificate);
    k->certificate = certificate;
    k->certificate_size = size;
    return ST_OK;
  } else {
    return E_UNSUPPORTED;      /* (Name, Provider Handle, read-only and unknown properties) */
  }
  /* a persisted key's stored properties are written again once it exists */
  if (persisted_change && k->finalized && k->name && (flags & (NCRYPT_PERSIST_FLAG | NCRYPT_PERSIST_ONLY_FLAG)) && (r = key_save(k)) != ST_OK) return r;
  return ST_OK;
}

/* ------------------------------------------------------------------------------------------------------------------------- operations */

/* The key, finalized and allowed `usage`. */
static SECURITY_STATUS usable(NCRYPT_KEY_HANDLE key, DWORD usage, Key **out) {
  Key *k = key_of(key);
  if (!k) return E_HANDLE_;
  if (!k->finalized) return E_KEY_STATE;
  if (!(k->key_usage & usage)) return (SECURITY_STATUS)NTE_PERM;
  *out = k;
  return ST_OK;
}

#define CRYPT_FLAGS (NCRYPT_NO_PADDING_FLAG | NCRYPT_PAD_PKCS1_FLAG | NCRYPT_PAD_OAEP_FLAG | NCRYPT_PAD_CIPHER_FLAG | NCRYPT_SILENT_FLAG)

static SECURITY_STATUS crypt(NCRYPT_KEY_HANDLE key, PBYTE input, DWORD size, VOID *padding, PBYTE output, DWORD capacity, DWORD *result, DWORD flags, BOOL encrypt) {
  Key *k = key_of(key);
  if (!k) return E_HANDLE_;
  if (!result) return E_NULL_REF;
  if (flags & ~(DWORD)CRYPT_FLAGS) return E_FLAGS;
  SECURITY_STATUS r = usable(key, NCRYPT_ALLOW_DECRYPT_FLAG, &k);
  if (r != ST_OK) return r;
  if (!input && size) return E_PARAM;
  flags &= ~(DWORD)NCRYPT_SILENT_FLAG;
  ULONG made = 0;
  NTSTATUS s;
  if (k->alg == ALG_RSA) {
    if (flags & NCRYPT_PAD_CIPHER_FLAG) return E_PARAM;
    s = encrypt ? BCryptEncrypt(k->handle, input, size, padding, NULL, 0, output, capacity, &made, flags)
                : BCryptDecrypt(k->handle, input, size, padding, NULL, 0, output, capacity, &made, flags);
  } else if (is_cipher(k->alg)) {
    /* the IV and padding come from an NCRYPT_CIPHER_PADDING_INFO; without one, no padding and a zero IV */
    BYTE zero_iv[16] = {0};
    const ULONG block = cipher_block(k->alg);
    PBYTE iv = k->chaining == 1 ? NULL : zero_iv;
    ULONG iv_size = k->chaining == 1 ? 0 : block, bcrypt_flags = 0;
    if (flags & ~(DWORD)NCRYPT_PAD_CIPHER_FLAG) return E_PARAM;
    if (flags & NCRYPT_PAD_CIPHER_FLAG) {
      const NCRYPT_CIPHER_PADDING_INFO *info = padding;
      if (!info || info->cbSize != sizeof *info || (info->dwFlags & ~(DWORD)NCRYPT_CIPHER_BLOCK_PADDING_FLAG)) return E_PARAM;
      if (info->dwFlags & NCRYPT_CIPHER_BLOCK_PADDING_FLAG) bcrypt_flags = BCRYPT_BLOCK_PADDING;
      if (k->chaining != 1) {
        if (info->pbIV) {
          if (info->cbIV != block) return E_PARAM;
          iv = info->pbIV;      /* (updated with the chain, as bcrypt does) */
        }
      } else if (info->pbIV || info->cbIV) {
        return E_PARAM;
      }
    } else if (padding) {
      return E_PARAM;
    }
    s = encrypt ? BCryptEncrypt(k->handle, input, size, NULL, iv, iv_size, output, capacity, &made, bcrypt_flags)
                : BCryptDecrypt(k->handle, input, size, NULL, iv, iv_size, output, capacity, &made, bcrypt_flags);
    wipe(zero_iv, sizeof zero_iv);
  } else {
    return E_UNSUPPORTED;      /* (ECDSA and ECDH keys do not encrypt) */
  }
  *result = made;
  return from_nt(s);
}

EXPORT SECURITY_STATUS WINAPI NCryptEncrypt(NCRYPT_KEY_HANDLE key, PBYTE input, DWORD size, VOID *padding, PBYTE output, DWORD capacity, DWORD *result, DWORD flags) {
  return crypt(key, input, size, padding, output, capacity, result, flags, TRUE);
}

EXPORT SECURITY_STATUS WINAPI NCryptDecrypt(NCRYPT_KEY_HANDLE key, PBYTE input, DWORD size, VOID *padding, PBYTE output, DWORD capacity, DWORD *result, DWORD flags) {
  return crypt(key, input, size, padding, output, capacity, result, flags, FALSE);
}

#define SIGN_FLAGS (BCRYPT_PAD_PKCS1 | BCRYPT_PAD_PSS | NCRYPT_SILENT_FLAG)

EXPORT SECURITY_STATUS WINAPI NCryptSignHash(NCRYPT_KEY_HANDLE key, VOID *padding, PBYTE hash, DWORD hash_size, PBYTE signature, DWORD capacity, DWORD *result,
                                            DWORD flags) {
  Key *k = key_of(key);
  if (!k) return E_HANDLE_;
  if (!hash || !result) return E_NULL_REF;
  if (flags & ~(DWORD)SIGN_FLAGS) return E_FLAGS;
  SECURITY_STATUS r = usable(key, NCRYPT_ALLOW_SIGNING_FLAG, &k);
  if (r != ST_OK) return r;
  if (k->alg != ALG_RSA && k->alg != ALG_DSA && !is_ecdsa(k->alg)) return E_UNSUPPORTED;
  flags &= ~(DWORD)NCRYPT_SILENT_FLAG;
  if (k->alg != ALG_RSA && flags) return E_PARAM;
  ULONG made = 0;
  NTSTATUS s = BCryptSignHash(k->handle, padding, hash, hash_size, signature, capacity, &made, flags);
  *result = made;
  return from_nt(s);
}

EXPORT SECURITY_STATUS WINAPI NCryptVerifySignature(NCRYPT_KEY_HANDLE key, VOID *padding, PBYTE hash, DWORD hash_size, PBYTE signature, DWORD size, DWORD flags) {
  Key *k = key_of(key);
  if (!k) return E_HANDLE_;
  if (!hash || !signature) return E_NULL_REF;
  if (flags & ~(DWORD)SIGN_FLAGS) return E_FLAGS;
  SECURITY_STATUS r = usable(key, NCRYPT_ALLOW_SIGNING_FLAG, &k);
  if (r != ST_OK) return r;
  if (k->alg != ALG_RSA && k->alg != ALG_DSA && !is_ecdsa(k->alg)) return E_UNSUPPORTED;
  flags &= ~(DWORD)NCRYPT_SILENT_FLAG;
  if (k->alg == ALG_RSA ? size != (k->length + 7) / 8 : flags != 0) return E_PARAM;
  return from_nt(BCryptVerifySignature(k->handle, padding, hash, hash_size, signature, size, flags));
}

EXPORT SECURITY_STATUS WINAPI NCryptSecretAgreement(NCRYPT_KEY_HANDLE private_key, NCRYPT_KEY_HANDLE public_key, NCRYPT_SECRET_HANDLE *secret, DWORD flags) {
  Key *a, *b;
  if (!key_of(private_key) || !key_of(public_key)) return E_HANDLE_;
  if (!secret) return E_NULL_REF;
  *secret = 0;
  if (flags & ~(DWORD)NCRYPT_SILENT_FLAG) return E_FLAGS;
  SECURITY_STATUS r = usable(private_key, NCRYPT_ALLOW_KEY_AGREEMENT_FLAG, &a);
  if (r != ST_OK) return r;
  if ((r = usable(public_key, NCRYPT_ALLOW_KEY_AGREEMENT_FLAG, &b)) != ST_OK) return r;
  if (!(is_ecdh(a->alg) && is_ecdh(b->alg)) && !(a->alg == ALG_DH && b->alg == ALG_DH)) return E_PARAM;      /* (bcrypt checks the curves and domains match) */
  Secret *s = alloc(sizeof(Secret));
  if (!s) return E_MEMORY;
  NTSTATUS st = BCryptSecretAgreement(a->handle, b->handle, &s->handle, 0);
  if (st < 0) { release(s); return from_nt(st); }
  object_add(&s->obj, OBJ_SECRET);
  *secret = (NCRYPT_SECRET_HANDLE)s;
  return ST_OK;
}

EXPORT SECURITY_STATUS WINAPI NCryptDeriveKey(NCRYPT_SECRET_HANDLE secret, LPCWSTR kdf, NCryptBufferDesc *parameters, PBYTE output, DWORD capacity, DWORD *result,
                                             ULONG flags) {
  Secret *s = (Secret *)object_of(secret, OBJ_SECRET);
  if (!s) return E_HANDLE_;
  if (!kdf || !result) return E_NULL_REF;
  if (flags & ~(ULONG)(KDF_USE_SECRET_AS_HMAC_KEY_FLAG | NCRYPT_SILENT_FLAG)) return E_FLAGS;
  ULONG made = 0;
  NTSTATUS st = BCryptDeriveKey(s->handle, kdf, parameters, output, capacity, &made, flags & KDF_USE_SECRET_AS_HMAC_KEY_FLAG);
  *result = made;
  return from_nt(st);
}

/* Derives `capacity` bytes from a key derivation key (SP800_108_CTR_HMAC, SP800_56A_CONCAT, PBKDF2, CAPI_KDF), the parameters as
 * BCryptKeyDerivation takes them (KDF_HASH_ALGORITHM, KDF_LABEL, KDF_CONTEXT, KDF_SALT, KDF_ITERATION_COUNT, ...). */
EXPORT SECURITY_STATUS WINAPI NCryptKeyDerivation(NCRYPT_KEY_HANDLE key, NCryptBufferDesc *parameters, PUCHAR output, DWORD capacity, DWORD *result, ULONG flags) {
  Key *k = key_of(key);
  if (!k) return E_HANDLE_;
  if (!result) return E_NULL_REF;
  *result = 0;
  if (flags & ~(ULONG)NCRYPT_SILENT_FLAG) return E_FLAGS;
  if (!k->finalized) return E_KEY_STATE;
  if (!is_kdf(k->alg)) return E_UNSUPPORTED;
  if (!output || !capacity) return E_PARAM;
  ULONG made = 0;
  NTSTATUS s = BCryptKeyDerivation(k->handle, (BCryptBufferDesc *)parameters, output, capacity, &made, 0);
  *result = made;
  return from_nt(s);
}

/* Key attestation claims are made by the TPM's provider; a software key has none. */
EXPORT SECURITY_STATUS WINAPI NCryptCreateClaim(NCRYPT_KEY_HANDLE subject, NCRYPT_KEY_HANDLE authority, DWORD type, NCryptBufferDesc *parameters, PBYTE claim,
                                               DWORD capacity, DWORD *result, DWORD flags) {
  (void)authority; (void)type; (void)parameters; (void)claim; (void)capacity; (void)flags;
  if (result) *result = 0;
  if (!key_of(subject)) return E_HANDLE_;
  return E_UNSUPPORTED;
}

EXPORT SECURITY_STATUS WINAPI NCryptVerifyClaim(NCRYPT_KEY_HANDLE subject, NCRYPT_KEY_HANDLE authority, DWORD type, NCryptBufferDesc *parameters, PBYTE claim,
                                               DWORD size, NCryptBufferDesc *output, DWORD flags) {
  (void)authority; (void)type; (void)parameters; (void)claim; (void)size; (void)output; (void)flags;
  if (!key_of(subject)) return E_HANDLE_;
  return E_UNSUPPORTED;
}
