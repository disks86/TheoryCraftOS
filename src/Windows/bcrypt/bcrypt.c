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

/* bcrypt.dll for TheoryCraftOS: Cryptography API: Next Generation, the primitives. The DLL keeps what CNG keeps in the objects of its callers - providers, hash objects, keys,
 * shared secrets - and the kernel does the arithmetic with src/Crypto, one call of NtTcosCrypto per operation (src/Process/WindowsCrypto.cpp); random bytes come from
 * NtQuerySystemInformation (class 0x1000, the system's source). Hashes keep their input until BCryptFinishHash, so a hash object is only as large as what is hashed.
 * Algorithms: MD4, MD5, SHA-1/256/384/512 (and HMAC of each), AES (ECB, CBC, CFB 8 and 128 bit feedback, GCM; padding PKCS #7), DES, two- and three-key triple DES, DESX
 * and RC2 (ECB, CBC, CFB 8 and 64 bit feedback), RC4, RNG, PBKDF2 and HKDF (BCryptKeyDerivation),
 * ECDSA and ECDH on P-256 and P-384 (key pairs, import/export of the ECC blobs, sign, verify, secret agreement and BCryptDeriveKey with HASH, HMAC and TRUNCATE),
 * RSA keys (PKCS #1 v1.5, PSS and OAEP; RSA1, RSA3 and the CAPI blobs). Not here: MD2, AES-CCM/CMAC/GMAC, P-521, DSA, DH, the
 * context/provider registration functions (they stay stubs: src/Windows/stubs/bcrypt.inc). Built freestanding over kernel32.dll and ntdll.dll with the OS's mingw compiler. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <winternl.h>
#undef DECLSPEC_IMPORT
#define DECLSPEC_IMPORT
#include <bcrypt.h>

#define EXPORT __declspec(dllexport)

#include "../tcos_chkstk.h"      /* (the compiler's stack probe: the stack grows through its guard page) */

__declspec(dllimport) NTSTATUS NTAPI NtTcosCrypto(ULONG64 *arguments);

#define ST_SUCCESS ((NTSTATUS)0)
#define ST_INVALID_HANDLE ((NTSTATUS)0xC0000008)
#define ST_INVALID_PARAMETER ((NTSTATUS)0xC000000D)
#define ST_NO_MEMORY ((NTSTATUS)0xC0000017)
#define ST_BUFFER_TOO_SMALL ((NTSTATUS)0xC0000023)
#define ST_NOT_SUPPORTED ((NTSTATUS)0xC00000BB)
#define ST_NOT_FOUND ((NTSTATUS)0xC0000225)
#define ST_INVALID_BUFFER_SIZE ((NTSTATUS)0xC0000206)
#define ST_AUTH_TAG_MISMATCH ((NTSTATUS)0xC000A002)
#define ST_INVALID_SIGNATURE ((NTSTATUS)0xC000A000)
#define ST_ACCESS_DENIED_ ((NTSTATUS)0xC0000022)

/* Operations of NtTcosCrypto, and the algorithm codes the kernel knows. */
#define OP_HASH 1
#define OP_PBKDF2 2
#define OP_HKDF 3
#define OP_AES 4
#define OP_GCM 5
#define OP_EC 6
#define OP_RSA 7
#define OP_RSA_KEY 8
#define OP_DES 9
#define K_MD5 0
#define K_SHA1 1
#define K_SHA256 2
#define K_SHA384 3
#define K_SHA512 4
#define K_MD4 6

enum { A_MD4 = 1, A_MD5, A_SHA1, A_SHA256, A_SHA384, A_SHA512, A_AES, A_RC4, A_RNG, A_ECDSA, A_ECDH, A_RSA, A_PBKDF2, A_HKDF, A_DES, A_3DES, A_3DES_112, A_DESX, A_RC2, A_LAST = A_RC2 };
enum { M_ECB = 0, M_CBC = 1, M_CFB = 2, M_GCM = 4 };

#define MAGIC_ALG 0x41474342u      /* 'BCGA' */
#define MAGIC_HASH 0x48474342u
#define MAGIC_KEY 0x4B474342u
#define MAGIC_SECRET 0x53474342u

typedef struct Alg {
  DWORD magic;
  int id;
  int curve;            /* ECDSA/ECDH: 0 P-256, 1 P-384 */
  int mode;
  DWORD message_block;  /* CFB: bytes of feedback (1, or the block: 16 for AES, 8 for the DES family and RC2) */
  DWORD effective_bits; /* RC2: the effective key length set on the provider (BCRYPT_EFFECTIVE_KEY_LENGTH); 0 until set */
  BOOL hmac;
  BOOL pseudo;
} Alg;

typedef struct Hash {
  DWORD magic;
  Alg *alg;
  BYTE *key;
  DWORD key_size;
  BYTE *data;
  ULONG64 size, capacity;
} Hash;

enum { KEY_SYMMETRIC = 1, KEY_EC, KEY_RSA };
typedef struct Key {
  DWORD magic;
  Alg *alg;
  int kind;
  int mode;
  DWORD message_block;
  DWORD effective_bits; /* RC2: the effective key length, by default the key's own length */
  BYTE *secret;         /* the key material (heap) */
  DWORD secret_size;
  int hash;             /* KDF keys: the hash set by BCRYPT_HKDF_HASH_ALGORITHM */
  BYTE *salt;           /* HKDF salt, set by HkdfSaltAndFinalize */
  DWORD salt_size;
  BOOL prk;
  BYTE rc4[258];        /* S[256], i, j */
  BYTE priv[48];
  BOOL has_priv, finalized;
  BYTE pub[97];
  BYTE *rsa;            /* RSA: the key as a BCRYPT_RSAKEY_BLOB (RSA1 public, RSA3 full private; heap) */
  DWORD rsa_size;
  const BYTE *modulus, *exponent;   /* (into rsa) */
  DWORD modulus_size, exponent_size;
  DWORD rsa_bits;       /* the key's length (BitLength), or for a pair not finalized yet the length asked for */
  BOOL rsa_private;
} Key;

typedef struct Secret {
  DWORD magic;
  BYTE bytes[48];
  DWORD size;
} Secret;

static void *xmemcpy(void *d, const void *s, ULONG64 n) { BYTE *p = d; const BYTE *q = s; while (n--) *p++ = *q++; return d; }
static void xmemset(void *d, int v, ULONG64 n) { BYTE *p = d; while (n--) *p++ = (BYTE)v; }
static int wide_equal(const WCHAR *a, const WCHAR *b) {
  for (;; ++a, ++b) {
    WCHAR x = *a, y = *b;
    if (x >= 'a' && x <= 'z') x -= 32;
    if (y >= 'a' && y <= 'z') y -= 32;
    if (x != y) return 0;
    if (!x) return 1;
  }
}
static DWORD wide_size(const WCHAR *s) { DWORD n = 0; while (s[n]) ++n; return (n + 1) * 2; }
static void *alloc(ULONG64 size) { return HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, size); }
static void release(void *p) { if (p) HeapFree(GetProcessHeap(), 0, p); }
/* The memory of keys is wiped before it goes back to the heap. */
static void wipe_and_release(void *p, ULONG64 size) { if (p) { volatile BYTE *b = p; while (size--) *b++ = 0; HeapFree(GetProcessHeap(), 0, p); } }

static NTSTATUS call(ULONG64 op, ULONG64 a1, ULONG64 a2, ULONG64 a3, ULONG64 a4, ULONG64 a5, ULONG64 a6, ULONG64 a7, ULONG64 a8, ULONG64 a9, ULONG64 a10, ULONG64 a11) {
  ULONG64 w[14] = {op, a1, a2, a3, a4, a5, a6, a7, a8, a9, a10, a11, 0, 0};
  return NtTcosCrypto(w);
}
#define P(x) ((ULONG64)(ULONG_PTR)(x))

/* ----------------------------------------------------------------------------------------------------------------------------- algorithms */

static const WCHAR *const names[] = {0, L"MD4", L"MD5", L"SHA1", L"SHA256", L"SHA384", L"SHA512", L"AES", L"RC4", L"RNG", L"ECDSA", L"ECDH", L"RSA", L"PBKDF2", L"HKDF", L"DES", L"3DES", L"3DES_112", L"DESX", L"RC2"};

static int kernel_hash_of(int id) {
  switch (id) {
    case A_MD4: return K_MD4;
    case A_MD5: return K_MD5;
    case A_SHA1: return K_SHA1;
    case A_SHA256: return K_SHA256;
    case A_SHA384: return K_SHA384;
    case A_SHA512: return K_SHA512;
  }
  return -1;
}
static DWORD hash_length(int id) {
  switch (id) {
    case A_MD4: case A_MD5: return 16;
    case A_SHA1: return 20;
    case A_SHA256: return 32;
    case A_SHA384: return 48;
    case A_SHA512: return 64;
  }
  return 0;
}
static DWORD hash_block(int id) { return id == A_SHA384 || id == A_SHA512 ? 128 : 64; }
static int hash_by_name(const WCHAR *name) {
  for (int id = A_MD4; id <= A_SHA512; ++id) if (wide_equal(name, names[id])) return id;
  return 0;
}

static BOOL is_des(int id) { return id == A_DES || id == A_3DES || id == A_3DES_112; }
/* The ciphers with 8-byte blocks, all run by OP_DES: the DES family, DESX and RC2 */
static BOOL is_block8(int id) { return is_des(id) || id == A_DESX || id == A_RC2; }
static BOOL is_block_cipher(int id) { return id == A_AES || is_block8(id); }
static DWORD cipher_block(int id) { return id == A_AES ? 16 : 8; }
/* The fixed key material of the DES family and DESX: DES 8 bytes, two-key triple DES (K1 K2 K1) 16, three-key 24, DESX 24 (the DES key and
 * the two whitening keys); and the bits of strength, which leave out the parity bits (DESX: 56 + 64 + 64). */
static BOOL fixed_key(int id) { return is_des(id) || id == A_DESX; }
static DWORD des_key_bytes(int id) { return id == A_DES ? 8 : id == A_3DES || id == A_DESX ? 24 : 16; }
static DWORD des_strength(int id) { return id == A_DES ? 56 : id == A_3DES ? 168 : id == A_DESX ? 184 : 112; }
/* RC2 keys are 16 to 128 bits in steps of 8 (BCRYPT_KEY_LENGTHS); the effective length may be 1 to 1024 bits (RFC 2268) */
#define RC2_MIN_BYTES 2
#define RC2_MAX_BYTES 16

/* The algorithms that have a handle of their own value (BCRYPT_SHA256_ALG_HANDLE ...): a few static objects. */
static Alg g_pseudo[64];      /* (indexed by the handle's value >> 4: 0x11 .. 0x391) */
static Alg *pseudo_alg(ULONG_PTR h) {
  int id = 0, mode = M_CBC;
  BOOL hmac = FALSE;
  switch (h) {
    case 0x11: id = A_MD4; break;
    case 0x21: id = A_MD5; break;
    case 0x31: id = A_SHA1; break;
    case 0x41: id = A_SHA256; break;
    case 0x51: id = A_SHA384; break;
    case 0x61: id = A_SHA512; break;
    case 0x71: id = A_RC4; break;
    case 0x81: id = A_RNG; break;
    case 0x91: id = A_MD5; hmac = TRUE; break;
    case 0xa1: id = A_SHA1; hmac = TRUE; break;
    case 0xb1: id = A_SHA256; hmac = TRUE; break;
    case 0xc1: id = A_SHA384; hmac = TRUE; break;
    case 0xd1: id = A_SHA512; hmac = TRUE; break;
    case 0xe1: id = A_RSA; break;
    case 0x131: id = A_MD4; hmac = TRUE; break;
    case 0x141: id = A_3DES; mode = M_CBC; break;
    case 0x151: id = A_3DES; mode = M_ECB; break;
    case 0x161: id = A_3DES; mode = M_CFB; break;
    case 0x171: id = A_3DES_112; mode = M_CBC; break;
    case 0x181: id = A_3DES_112; mode = M_ECB; break;
    case 0x191: id = A_3DES_112; mode = M_CFB; break;
    case 0x1f1: id = A_DES; mode = M_CBC; break;
    case 0x201: id = A_DES; mode = M_ECB; break;
    case 0x211: id = A_DES; mode = M_CFB; break;
    case 0x221: id = A_DESX; mode = M_CBC; break;
    case 0x231: id = A_DESX; mode = M_ECB; break;
    case 0x241: id = A_DESX; mode = M_CFB; break;
    case 0x251: id = A_RC2; mode = M_CBC; break;
    case 0x261: id = A_RC2; mode = M_ECB; break;
    case 0x271: id = A_RC2; mode = M_CFB; break;
    case 0x1a1: id = A_AES; mode = M_CBC; break;
    case 0x1b1: id = A_AES; mode = M_ECB; break;
    case 0x1c1: id = A_AES; mode = M_CFB; break;
    case 0x1e1: id = A_AES; mode = M_GCM; break;
    case 0x391: id = A_HKDF; break;
    default: return 0;
  }
  Alg *a = &g_pseudo[(h >> 4) & 63];
  if (a->magic != MAGIC_ALG) {
    a->id = id; a->mode = mode; a->hmac = hmac; a->pseudo = TRUE;
    a->message_block = is_block_cipher(id) && mode == M_CFB ? 1 : is_block_cipher(id) ? cipher_block(id) : 16;
    a->magic = MAGIC_ALG;
  }
  return a;
}
static Alg *alg_of(BCRYPT_ALG_HANDLE h) {
  if (!h) return 0;
  if ((ULONG_PTR)h < 0x10000) return pseudo_alg((ULONG_PTR)h);
  Alg *a = (Alg *)h;
  return a->magic == MAGIC_ALG ? a : 0;
}
static Key *key_of(BCRYPT_KEY_HANDLE h) { Key *k = (Key *)h; return k && (ULONG_PTR)h >= 0x10000 && k->magic == MAGIC_KEY ? k : 0; }
static Hash *hash_of(BCRYPT_HASH_HANDLE h) { Hash *k = (Hash *)h; return k && (ULONG_PTR)h >= 0x10000 && k->magic == MAGIC_HASH ? k : 0; }

EXPORT NTSTATUS WINAPI BCryptOpenAlgorithmProvider(BCRYPT_ALG_HANDLE *out, LPCWSTR id, LPCWSTR implementation, ULONG flags) {
  (void)implementation;
  if (!out || !id) return ST_INVALID_PARAMETER;
  if (flags & ~(ULONG)(BCRYPT_ALG_HANDLE_HMAC_FLAG | BCRYPT_HASH_REUSABLE_FLAG | 0x2 /* CAPI_AES_FLAG */ | 0x4 /* MULTI_FLAG */)) return ST_INVALID_PARAMETER;
  int found = 0, curve = 0;
  for (int i = A_MD4; i <= A_LAST; ++i) if (i != A_ECDSA && i != A_ECDH && wide_equal(id, names[i])) { found = i; break; }
  if (!found && wide_equal(id, L"RSA_SIGN")) found = A_RSA;
  if (!found && (wide_equal(id, L"ECDSA_P256") || wide_equal(id, L"ECDSA_P384"))) { found = A_ECDSA; curve = wide_equal(id, L"ECDSA_P384"); }
  if (!found && (wide_equal(id, L"ECDH_P256") || wide_equal(id, L"ECDH_P384"))) { found = A_ECDH; curve = wide_equal(id, L"ECDH_P384"); }
  if (!found) {
    if (wide_equal(id, L"MD2") || wide_equal(id, L"ECDSA_P521") || wide_equal(id, L"ECDH_P521") ||
        wide_equal(id, L"AES-CMAC") || wide_equal(id, L"AES-GMAC") || wide_equal(id, L"DSA") || wide_equal(id, L"DH")) return ST_NOT_SUPPORTED;
    return ST_NOT_FOUND;
  }
  if ((flags & BCRYPT_ALG_HANDLE_HMAC_FLAG) && (found < A_MD4 || found > A_SHA512)) return ST_INVALID_PARAMETER;
  Alg *a = alloc(sizeof(Alg));
  if (!a) return ST_NO_MEMORY;
  a->magic = MAGIC_ALG;
  a->id = found;
  a->curve = curve;
  a->mode = M_CBC;
  a->message_block = is_block_cipher(found) ? 1 : 16;
  a->hmac = (flags & BCRYPT_ALG_HANDLE_HMAC_FLAG) != 0;
  *out = a;
  return ST_SUCCESS;
}

EXPORT NTSTATUS WINAPI BCryptCloseAlgorithmProvider(BCRYPT_ALG_HANDLE h, ULONG flags) {
  (void)flags;
  Alg *a = alg_of(h);
  if (!a) return ST_INVALID_HANDLE;
  if (!a->pseudo) { a->magic = 0; release(a); }
  return ST_SUCCESS;
}

/* ----------------------------------------------------------------------------------------------------------------------------- properties */

static NTSTATUS give(const void *value, ULONG size, PUCHAR out, ULONG capacity, ULONG *result) {
  if (!result) return ST_INVALID_PARAMETER;
  *result = size;
  if (!out) return ST_SUCCESS;
  if (capacity < size) return ST_BUFFER_TOO_SMALL;
  xmemcpy(out, value, size);
  return ST_SUCCESS;
}
static NTSTATUS give_dword(DWORD v, PUCHAR out, ULONG capacity, ULONG *result) { return give(&v, 4, out, capacity, result); }
static const WCHAR *mode_name(int mode) {
  return mode == M_ECB ? BCRYPT_CHAIN_MODE_ECB : mode == M_CFB ? BCRYPT_CHAIN_MODE_CFB : mode == M_GCM ? BCRYPT_CHAIN_MODE_GCM : BCRYPT_CHAIN_MODE_CBC;
}
static int mode_by_name(const WCHAR *name) {
  if (wide_equal(name, BCRYPT_CHAIN_MODE_ECB)) return M_ECB;
  if (wide_equal(name, BCRYPT_CHAIN_MODE_CBC)) return M_CBC;
  if (wide_equal(name, BCRYPT_CHAIN_MODE_CFB)) return M_CFB;
  if (wide_equal(name, BCRYPT_CHAIN_MODE_GCM)) return M_GCM;
  return -1;
}

EXPORT NTSTATUS WINAPI BCryptGetProperty(BCRYPT_HANDLE handle, LPCWSTR property, PUCHAR out, ULONG capacity, ULONG *result, ULONG flags) {
  (void)flags;
  if (!handle || !property || !result) return ST_INVALID_PARAMETER;
  Alg *alg = alg_of(handle);
  Key *key = alg ? 0 : key_of(handle);
  Hash *hash = alg || key ? 0 : hash_of(handle);
  Secret *secret = (Secret *)handle;
  if (!alg && !key && !hash) {
    if ((ULONG_PTR)handle < 0x10000 || secret->magic != MAGIC_SECRET) return ST_INVALID_HANDLE;
    if (wide_equal(property, BCRYPT_ALGORITHM_NAME)) return give(L"ECDH", 10, out, capacity, result);
    return ST_NOT_SUPPORTED;
  }
  Alg *a = alg ? alg : key ? key->alg : hash->alg;
  if (wide_equal(property, BCRYPT_ALGORITHM_NAME)) {
    const WCHAR *n = names[a->id];
    WCHAR text[16];
    DWORD len = 0;
    for (; n[len]; ++len) text[len] = n[len];
    if (a->id == A_ECDSA || a->id == A_ECDH) { const WCHAR *s = a->curve ? L"_P384" : L"_P256"; for (int i = 0; s[i]; ++i) text[len++] = s[i]; }
    text[len] = 0;
    return give(text, (len + 1) * 2, out, capacity, result);
  }
  if (wide_equal(property, BCRYPT_OBJECT_LENGTH)) return give_dword(a->id == A_AES ? 0x200 : 0x100, out, capacity, result);
  if (wide_equal(property, BCRYPT_HASH_LENGTH)) { if (!hash_length(a->id)) return ST_NOT_SUPPORTED; return give_dword(hash_length(a->id), out, capacity, result); }
  if (wide_equal(property, BCRYPT_HASH_BLOCK_LENGTH)) { if (!hash_length(a->id)) return ST_NOT_SUPPORTED; return give_dword(hash_block(a->id), out, capacity, result); }
  if (wide_equal(property, L"IsKeyedHash")) return give_dword(a->hmac, out, capacity, result);
  if (wide_equal(property, BCRYPT_BLOCK_LENGTH)) { if (!is_block_cipher(a->id)) return ST_NOT_SUPPORTED; return give_dword(cipher_block(a->id), out, capacity, result); }
  if (wide_equal(property, BCRYPT_CHAINING_MODE)) {
    if (!is_block_cipher(a->id)) return ST_NOT_SUPPORTED;
    /* (Windows answers the buffer BCRYPT_CHAINING_MODE takes, 64 bytes, whatever the name's length) */
    WCHAR name[32];
    xmemset(name, 0, sizeof name);
    const WCHAR *n = mode_name(key ? key->mode : a->mode);
    xmemcpy(name, n, wide_size(n));
    return give(name, sizeof name, out, capacity, result);
  }
  if (wide_equal(property, L"MessageBlockLength")) { if (!is_block_cipher(a->id)) return ST_NOT_SUPPORTED; return give_dword(key ? key->message_block : a->message_block, out, capacity, result); }
  if (fixed_key(a->id) && (wide_equal(property, BCRYPT_KEY_LENGTH) || wide_equal(property, BCRYPT_KEY_STRENGTH))) {
    /* the key length counts the parity bits (64, 128, 192); the strength does not (56, 112, 168; DESX 184) */
    return give_dword(wide_equal(property, BCRYPT_KEY_STRENGTH) ? des_strength(a->id) : des_key_bytes(a->id) * 8, out, capacity, result);
  }
  if (wide_equal(property, BCRYPT_EFFECTIVE_KEY_LENGTH)) {
    if (a->id != A_RC2) return ST_NOT_SUPPORTED;
    /* a key's own; a provider answers what it was set to, or the length its largest key would have */
    return give_dword(key ? key->effective_bits : a->effective_bits ? a->effective_bits : RC2_MAX_BYTES * 8, out, capacity, result);
  }
  if (wide_equal(property, BCRYPT_KEY_LENGTH) || wide_equal(property, BCRYPT_KEY_STRENGTH)) {
    if (key && key->kind == KEY_SYMMETRIC) return give_dword(key->secret_size * 8, out, capacity, result);
    if (key && key->kind == KEY_RSA) return give_dword(key->rsa_bits, out, capacity, result);
    if (a->id == A_ECDSA || a->id == A_ECDH) return give_dword(a->curve ? 384 : 256, out, capacity, result);
    if (a->id == A_AES) return give_dword(256, out, capacity, result);
    return ST_NOT_SUPPORTED;
  }
  if (wide_equal(property, BCRYPT_KEY_LENGTHS)) {
    BCRYPT_KEY_LENGTHS_STRUCT s;
    if (a->id == A_AES) { s.dwMinLength = 128; s.dwMaxLength = 256; s.dwIncrement = 64; }
    else if (a->id == A_RC4) { s.dwMinLength = 40; s.dwMaxLength = 2048; s.dwIncrement = 8; }
    else if (fixed_key(a->id)) { s.dwMinLength = s.dwMaxLength = des_key_bytes(a->id) * 8; s.dwIncrement = 0; }
    else if (a->id == A_RC2) { s.dwMinLength = RC2_MIN_BYTES * 8; s.dwMaxLength = RC2_MAX_BYTES * 8; s.dwIncrement = 8; }
    else if (a->id == A_ECDSA || a->id == A_ECDH) { s.dwMinLength = 256; s.dwMaxLength = 384; s.dwIncrement = 128; }
    else if (a->id == A_RSA) { s.dwMinLength = 512; s.dwMaxLength = 16384; s.dwIncrement = 64; }
    else return ST_NOT_SUPPORTED;
    return give(&s, sizeof s, out, capacity, result);
  }
  if (wide_equal(property, BCRYPT_AUTH_TAG_LENGTH)) {
    BCRYPT_AUTH_TAG_LENGTHS_STRUCT s;
    if (a->id != A_AES) return ST_NOT_SUPPORTED;
    s.dwMinLength = 12; s.dwMaxLength = 16; s.dwIncrement = 1;
    return give(&s, sizeof s, out, capacity, result);
  }
  if (wide_equal(property, BCRYPT_SIGNATURE_LENGTH)) {
    if (a->id == A_ECDSA) return give_dword(a->curve ? 96 : 64, out, capacity, result);
    if (key && key->kind == KEY_RSA) return give_dword((key->rsa_bits + 7) / 8, out, capacity, result);
    return ST_NOT_SUPPORTED;
  }
  if (wide_equal(property, BCRYPT_PADDING_SCHEMES)) {
    if (a->id != A_RSA) return ST_NOT_SUPPORTED;
    return give_dword(BCRYPT_SUPPORTED_PAD_PKCS1_ENC | BCRYPT_SUPPORTED_PAD_PKCS1_SIG | BCRYPT_SUPPORTED_PAD_OAEP | BCRYPT_SUPPORTED_PAD_PSS, out, capacity, result);
  }
  if (wide_equal(property, L"ProviderHandle") || wide_equal(property, L"InitializationVector")) return ST_NOT_SUPPORTED;
  return ST_NOT_SUPPORTED;
}

EXPORT NTSTATUS WINAPI BCryptSetProperty(BCRYPT_HANDLE handle, LPCWSTR property, PUCHAR input, ULONG size, ULONG flags) {
  (void)flags;
  if (!handle || !property || (!input && size)) return ST_INVALID_PARAMETER;
  Alg *alg = alg_of(handle);
  Key *key = alg ? 0 : key_of(handle);
  if (!alg && !key) return ST_INVALID_HANDLE;
  Alg *a = alg ? alg : key->alg;
  if (wide_equal(property, BCRYPT_CHAINING_MODE)) {
    if (!is_block_cipher(a->id) || !input) return ST_INVALID_PARAMETER;
    if (a->pseudo) return ST_ACCESS_DENIED_;
    /* Windows reads the mode's name up to its terminator, whatever size is given (callers pass 0); a name longer than any mode is not one */
    WCHAR text[32];
    const WCHAR *given = (const WCHAR *)input;
    DWORD n = 0;
    while (n < 31 && given[n]) { text[n] = given[n]; ++n; }
    if (given[n]) return ST_NOT_SUPPORTED;
    text[n] = 0;
    int m = mode_by_name(text);
    if (m < 0 || (m == M_GCM && a->id != A_AES)) return ST_NOT_SUPPORTED;
    if (key) key->mode = m; else a->mode = m;
    return ST_SUCCESS;
  }
  if (wide_equal(property, BCRYPT_EFFECTIVE_KEY_LENGTH)) {
    if (a->id != A_RC2) return ST_NOT_SUPPORTED;
    if (size != sizeof(DWORD)) return ST_INVALID_PARAMETER;
    if (a->pseudo && !key) return ST_ACCESS_DENIED_;
    const DWORD bits = *(const DWORD *)input;
    if (bits < 1 || bits > 1024) return ST_INVALID_PARAMETER;
    if (key) key->effective_bits = bits; else a->effective_bits = bits;
    return ST_SUCCESS;
  }
  if (wide_equal(property, L"MessageBlockLength")) {
    if (size != 4 || !is_block_cipher(a->id)) return ST_INVALID_PARAMETER;
    DWORD v = *(DWORD *)input;
    if (v != 1 && v != cipher_block(a->id)) return ST_INVALID_PARAMETER;
    if (key) key->message_block = v; else a->message_block = v;
    return ST_SUCCESS;
  }
  if (key && key->kind == KEY_RSA && wide_equal(property, BCRYPT_KEY_LENGTH)) {
    if (size != sizeof(DWORD)) return ST_INVALID_PARAMETER;
    const DWORD bits = *(const DWORD *)input;
    if (key->finalized) return ST_SUCCESS;      /* (Windows takes it and keeps the key it has: the length is the key's own once it exists) */
    if (bits < 512 || bits > 16384 || bits % 64) return ST_INVALID_PARAMETER;
    key->rsa_bits = bits;
    return ST_SUCCESS;
  }
  if (key && key->alg->id == A_HKDF) {
    if (wide_equal(property, BCRYPT_HKDF_HASH_ALGORITHM)) {
      WCHAR text[16];
      if (size < 2 || size > sizeof text) return ST_INVALID_PARAMETER;
      xmemset(text, 0, sizeof text);
      xmemcpy(text, input, size > sizeof text - 2 ? sizeof text - 2 : size);
      int h = hash_by_name(text);
      if (!h || h == A_MD4) return ST_NOT_SUPPORTED;
      key->hash = h;
      return ST_SUCCESS;
    }
    if (wide_equal(property, BCRYPT_HKDF_SALT_AND_FINALIZE) || wide_equal(property, BCRYPT_HKDF_PRK_AND_FINALIZE)) {
      release(key->salt);
      key->salt = size ? alloc(size) : 0;
      if (size && !key->salt) return ST_NO_MEMORY;
      if (size) xmemcpy(key->salt, input, size);
      key->salt_size = size;
      key->prk = wide_equal(property, BCRYPT_HKDF_PRK_AND_FINALIZE);
      key->finalized = TRUE;
      return ST_SUCCESS;
    }
  }
  return ST_NOT_SUPPORTED;
}

/* ----------------------------------------------------------------------------------------------------------------------------- random */

EXPORT NTSTATUS WINAPI BCryptGenRandom(BCRYPT_ALG_HANDLE h, PUCHAR buffer, ULONG size, ULONG flags) {
  if (flags & ~(ULONG)(BCRYPT_USE_SYSTEM_PREFERRED_RNG | 1)) return ST_INVALID_PARAMETER;
  if (!buffer && size) return ST_INVALID_PARAMETER;
  if (h) {
    Alg *a = alg_of(h);
    if (!a || a->id != A_RNG) return ST_INVALID_HANDLE;
    if (flags & BCRYPT_USE_SYSTEM_PREFERRED_RNG) return ST_INVALID_PARAMETER;
  } else if (!(flags & BCRYPT_USE_SYSTEM_PREFERRED_RNG)) {
    return ST_INVALID_HANDLE;
  }
  while (size) {
    ULONG n = size > 0x10000 ? 0x10000 : size;
    NTSTATUS s = NtQuerySystemInformation((SYSTEM_INFORMATION_CLASS)0x1000, buffer, n, 0);
    if (s < 0) return s;
    buffer += n;
    size -= n;
  }
  return ST_SUCCESS;
}

/* ----------------------------------------------------------------------------------------------------------------------------- hashes */

static NTSTATUS hash_buffer(int id, const BYTE *key, DWORD key_size, BOOL hmac, const BYTE *data, ULONG64 size, BYTE *out) {
  int k = kernel_hash_of(id);
  if (k < 0) return ST_NOT_SUPPORTED;
  static const BYTE nothing = 0;
  return call(OP_HASH, k, hmac ? 1 : 0, P(data ? data : &nothing), size, P(key ? key : &nothing), key_size, P(out), 0, 0, 0, 0);
}

EXPORT NTSTATUS WINAPI BCryptCreateHash(BCRYPT_ALG_HANDLE h, BCRYPT_HASH_HANDLE *out, PUCHAR object, ULONG object_size, PUCHAR secret, ULONG secret_size, ULONG flags) {
  (void)object;
  (void)object_size;
  Alg *a = alg_of(h);
  if (!a) return ST_INVALID_HANDLE;
  if (!out || (flags & ~(ULONG)BCRYPT_HASH_REUSABLE_FLAG) || (!secret && secret_size)) return ST_INVALID_PARAMETER;
  if (!hash_length(a->id)) return ST_NOT_SUPPORTED;
  if (secret_size && !a->hmac) return ST_INVALID_PARAMETER;
  Hash *x = alloc(sizeof(Hash));
  if (!x) return ST_NO_MEMORY;
  x->magic = MAGIC_HASH;
  x->alg = a;
  if (a->hmac) {
    x->key = alloc(secret_size ? secret_size : 1);
    if (!x->key) { release(x); return ST_NO_MEMORY; }
    if (secret_size) xmemcpy(x->key, secret, secret_size);
    x->key_size = secret_size;
  }
  *out = x;
  return ST_SUCCESS;
}

EXPORT NTSTATUS WINAPI BCryptHashData(BCRYPT_HASH_HANDLE h, PUCHAR input, ULONG size, ULONG flags) {
  Hash *x = hash_of(h);
  if (!x) return ST_INVALID_HANDLE;
  if (flags || (!input && size)) return ST_INVALID_PARAMETER;
  if (x->size > 0x7FFFFFFFull - size) return ST_INVALID_PARAMETER;
  if (x->size + size > x->capacity) {
    ULONG64 cap = x->capacity ? x->capacity : 256;
    while (cap < x->size + size) cap *= 2;
    BYTE *n = alloc(cap);
    if (!n) return ST_NO_MEMORY;
    if (x->size) xmemcpy(n, x->data, x->size);
    release(x->data);
    x->data = n;
    x->capacity = cap;
  }
  if (size) xmemcpy(x->data + x->size, input, size);
  x->size += size;
  return ST_SUCCESS;
}

EXPORT NTSTATUS WINAPI BCryptFinishHash(BCRYPT_HASH_HANDLE h, PUCHAR out, ULONG size, ULONG flags) {
  Hash *x = hash_of(h);
  if (!x) return ST_INVALID_HANDLE;
  if (flags || !out || size != hash_length(x->alg->id)) return ST_INVALID_PARAMETER;
  NTSTATUS s = hash_buffer(x->alg->id, x->key, x->key_size, x->alg->hmac, x->data, x->size, out);
  x->size = 0;      /* (the object can be used again: the hash starts over) */
  return s;
}

EXPORT NTSTATUS WINAPI BCryptDuplicateHash(BCRYPT_HASH_HANDLE h, BCRYPT_HASH_HANDLE *out, PUCHAR object, ULONG object_size, ULONG flags) {
  (void)object;
  (void)object_size;
  Hash *x = hash_of(h);
  if (!x) return ST_INVALID_HANDLE;
  if (flags || !out) return ST_INVALID_PARAMETER;
  Hash *c = alloc(sizeof(Hash));
  if (!c) return ST_NO_MEMORY;
  *c = *x;
  c->key = alloc(x->key_size ? x->key_size : 1);
  c->data = alloc(x->capacity ? x->capacity : 1);
  if (!c->key || !c->data) { release(c->key); release(c->data); release(c); return ST_NO_MEMORY; }
  xmemcpy(c->key, x->key, x->key_size);
  xmemcpy(c->data, x->data, x->size);
  *out = c;
  return ST_SUCCESS;
}

EXPORT NTSTATUS WINAPI BCryptDestroyHash(BCRYPT_HASH_HANDLE h) {
  Hash *x = hash_of(h);
  if (!x) return ST_INVALID_HANDLE;
  x->magic = 0;
  wipe_and_release(x->key, x->key_size);
  release(x->data);
  release(x);
  return ST_SUCCESS;
}

EXPORT NTSTATUS WINAPI BCryptHash(BCRYPT_ALG_HANDLE h, PUCHAR secret, ULONG secret_size, PUCHAR input, ULONG size, PUCHAR out, ULONG out_size) {
  Alg *a = alg_of(h);
  if (!a) return ST_INVALID_HANDLE;
  if (!hash_length(a->id)) return ST_NOT_SUPPORTED;
  if (!out || out_size != hash_length(a->id) || (!input && size) || (!secret && secret_size)) return ST_INVALID_PARAMETER;
  return hash_buffer(a->id, secret, secret_size, a->hmac, input, size, out);
}

/* ----------------------------------------------------------------------------------------------------------------------------- symmetric keys */

static void rc4_setup(Key *k) {
  BYTE *s = k->rc4;
  for (int i = 0; i < 256; ++i) s[i] = (BYTE)i;
  int j = 0;
  for (int i = 0; i < 256; ++i) {
    j = (j + s[i] + k->secret[i % k->secret_size]) & 255;
    BYTE t = s[i]; s[i] = s[j]; s[j] = t;
  }
  s[256] = 0;
  s[257] = 0;
}

static NTSTATUS new_symmetric(Alg *a, const BYTE *secret, ULONG size, Key **out) {
  if (!secret || !size) return ST_INVALID_PARAMETER;
  switch (a->id) {
    case A_AES: if (size != 16 && size != 24 && size != 32) return ST_INVALID_PARAMETER; break;
    case A_RC4: if (size < 5 || size > 64) return ST_INVALID_PARAMETER; break;
    case A_DES: case A_3DES: case A_3DES_112: case A_DESX: if (size != des_key_bytes(a->id)) return ST_INVALID_PARAMETER; break;
    case A_RC2: if (size < RC2_MIN_BYTES || size > RC2_MAX_BYTES) return ST_INVALID_PARAMETER; break;
    case A_PBKDF2: case A_HKDF: break;
    default: if (!(a->hmac && hash_length(a->id))) return ST_NOT_SUPPORTED;
  }
  Key *k = alloc(sizeof(Key));
  if (!k) return ST_NO_MEMORY;
  k->secret = alloc(size);
  if (!k->secret) { release(k); return ST_NO_MEMORY; }
  k->magic = MAGIC_KEY;
  k->alg = a;
  k->kind = KEY_SYMMETRIC;
  k->mode = a->mode;
  k->message_block = a->message_block;
  k->effective_bits = a->effective_bits ? a->effective_bits : size * 8;
  xmemcpy(k->secret, secret, size);
  k->secret_size = size;
  if (a->id == A_RC4) rc4_setup(k);
  *out = k;
  return ST_SUCCESS;
}

EXPORT NTSTATUS WINAPI BCryptGenerateSymmetricKey(BCRYPT_ALG_HANDLE h, BCRYPT_KEY_HANDLE *out, PUCHAR object, ULONG object_size, PUCHAR secret, ULONG secret_size, ULONG flags) {
  (void)object;
  (void)object_size;
  Alg *a = alg_of(h);
  if (!a) return ST_INVALID_HANDLE;
  if (!out || flags) return ST_INVALID_PARAMETER;
  Key *k;
  NTSTATUS s = new_symmetric(a, secret, secret_size, &k);
  if (s >= 0) *out = k;
  return s;
}

static void key_free(Key *k) {
  k->magic = 0;
  wipe_and_release(k->secret, k->secret_size);
  wipe_and_release(k->salt, k->salt_size);
  wipe_and_release(k->rsa, k->rsa_size);
  xmemset(k, 0, sizeof *k);
  release(k);
}

EXPORT NTSTATUS WINAPI BCryptDestroyKey(BCRYPT_KEY_HANDLE h) {
  Key *k = key_of(h);
  if (!k) return ST_INVALID_HANDLE;
  key_free(k);
  return ST_SUCCESS;
}

EXPORT NTSTATUS WINAPI BCryptDuplicateKey(BCRYPT_KEY_HANDLE h, BCRYPT_KEY_HANDLE *out, PUCHAR object, ULONG object_size, ULONG flags) {
  (void)object;
  (void)object_size;
  Key *k = key_of(h);
  if (!k) return ST_INVALID_HANDLE;
  if (flags || !out) return ST_INVALID_PARAMETER;
  Key *c = alloc(sizeof(Key));
  if (!c) return ST_NO_MEMORY;
  *c = *k;
  c->secret = alloc(k->secret_size ? k->secret_size : 1);
  c->salt = alloc(k->salt_size ? k->salt_size : 1);
  c->rsa = k->rsa ? alloc(k->rsa_size) : 0;
  if (!c->secret || !c->salt || (k->rsa && !c->rsa)) { release(c->secret); release(c->salt); release(c->rsa); release(c); return ST_NO_MEMORY; }
  xmemcpy(c->secret, k->secret, k->secret_size);
  xmemcpy(c->salt, k->salt, k->salt_size);
  if (k->rsa) {
    xmemcpy(c->rsa, k->rsa, k->rsa_size);
    c->exponent = c->rsa + (k->exponent - k->rsa);
    c->modulus = c->rsa + (k->modulus - k->rsa);
  }
  *out = c;
  return ST_SUCCESS;
}

/* ----------------------------------------------------------------------------------------------------------------------------- blobs */

#define MAGIC_KEY_DATA 0x4d42444bu      /* 'KDBM' */
#define MAGIC_ECDSA_PUB(c) ((c) ? 0x33534345u : 0x31534345u)
#define MAGIC_ECDSA_PRIV(c) ((c) ? 0x34534345u : 0x32534345u)
#define MAGIC_ECDH_PUB(c) ((c) ? 0x334b4345u : 0x314b4345u)
#define MAGIC_ECDH_PRIV(c) ((c) ? 0x344b4345u : 0x324b4345u)
#define MAGIC_RSA_PUB 0x31415352u

static DWORD field_size(int curve) { return curve ? 48 : 32; }

static NTSTATUS key_from_secret(Alg *a, const BYTE *secret, DWORD size, Key **out) { return new_symmetric(a, secret, size, out); }

EXPORT NTSTATUS WINAPI BCryptImportKey(BCRYPT_ALG_HANDLE h, BCRYPT_KEY_HANDLE import_key, LPCWSTR type, BCRYPT_KEY_HANDLE *out, PUCHAR object, ULONG object_size, PUCHAR input,
                                       ULONG size, ULONG flags) {
  (void)object;
  (void)object_size;
  Alg *a = alg_of(h);
  if (!a) return ST_INVALID_HANDLE;
  if (!type || !out || !input || flags) return ST_INVALID_PARAMETER;
  if (import_key) return ST_NOT_SUPPORTED;      /* (wrapped keys) */
  if (!wide_equal(type, BCRYPT_KEY_DATA_BLOB)) return ST_NOT_SUPPORTED;
  BCRYPT_KEY_DATA_BLOB_HEADER *hd = (BCRYPT_KEY_DATA_BLOB_HEADER *)input;
  if (size < sizeof *hd || hd->dwMagic != BCRYPT_KEY_DATA_BLOB_MAGIC || hd->dwVersion != 1 || hd->cbKeyData > size - sizeof *hd) return ST_INVALID_PARAMETER;
  Key *k;
  NTSTATUS s = key_from_secret(a, input + sizeof *hd, hd->cbKeyData, &k);
  if (s >= 0) *out = k;
  return s;
}

static NTSTATUS import_ec(Alg *a, const BYTE *input, ULONG size, BOOL private_blob, Key **out) {
  BCRYPT_ECCKEY_BLOB *hd = (BCRYPT_ECCKEY_BLOB *)input;
  if (size < sizeof *hd) return ST_INVALID_PARAMETER;
  DWORD fs = field_size(a->curve);
  DWORD want = a->id == A_ECDSA ? (private_blob ? MAGIC_ECDSA_PRIV(a->curve) : MAGIC_ECDSA_PUB(a->curve)) : (private_blob ? MAGIC_ECDH_PRIV(a->curve) : MAGIC_ECDH_PUB(a->curve));
  if (hd->dwMagic != want || hd->cbKey != fs) return ST_INVALID_PARAMETER;
  ULONG need = sizeof *hd + 2 * fs + (private_blob ? fs : 0);
  if (size < need) return ST_INVALID_PARAMETER;
  Key *k = alloc(sizeof(Key));
  if (!k) return ST_NO_MEMORY;
  k->magic = MAGIC_KEY;
  k->alg = a;
  k->kind = KEY_EC;
  k->pub[0] = 4;
  xmemcpy(k->pub + 1, input + sizeof *hd, 2 * fs);
  if (private_blob) { xmemcpy(k->priv, input + sizeof *hd + 2 * fs, fs); k->has_priv = TRUE; }
  k->finalized = TRUE;
  ULONG64 w[14] = {OP_EC, 5 /* verify needs a valid point: ask for ECDH with a throw-away scalar */, 0};
  (void)w;
  /* The point must be on the curve: an ECDH with the key's own scalar (or any scalar) rejects points that are not. */
  BYTE one[48], shared[48];
  xmemset(one, 0, sizeof one);
  one[fs - 1] = 1;
  if (call(OP_EC, 3, a->curve, P(one), fs, P(k->pub), 1 + 2 * fs, 0, 0, P(shared), 0, 0) < 0) { key_free(k); return ST_INVALID_PARAMETER; }
  if (private_blob) {
    BYTE derived[97];
    if (call(OP_EC, 2, a->curve, P(k->priv), fs, 0, 0, 0, 0, P(derived), 0, 0) < 0) { key_free(k); return ST_INVALID_PARAMETER; }
    for (DWORD i = 0; i < 1 + 2 * fs; ++i) if (derived[i] != k->pub[i]) { key_free(k); return ST_INVALID_PARAMETER; }
  }
  *out = k;
  return ST_SUCCESS;
}

/* RSA keys keep their blob: RSA1 for a public key, RSA3 (every CRT value) for a private one. A private blob without them (RSA2, or a
 * legacy CAPI blob's primes) is completed by the kernel, which checks n = p q on the way. */
#define NTE_BAD_DATA_ ((NTSTATUS)0x80090005)
#define MAGIC_RSA_PRIV 0x32415352u
#define MAGIC_RSA_FULL 0x33415352u
#define RSA_MAX_BYTES 2048u      /* 16384-bit keys */

static ULONG rsa_full_size(ULONG e, ULONG n, ULONG p, ULONG q) { return sizeof(BCRYPT_RSAKEY_BLOB) + e + 2 * n + 3 * p + 2 * q; }

/* The key takes the blob (heap memory, owned from now on). */
static void rsa_adopt(Key *k, BYTE *blob, ULONG size) {
  const BCRYPT_RSAKEY_BLOB *hd = (const BCRYPT_RSAKEY_BLOB *)blob;
  k->rsa = blob;
  k->rsa_size = size;
  k->exponent = blob + sizeof *hd;
  k->exponent_size = hd->cbPublicExp;
  k->modulus = k->exponent + hd->cbPublicExp;
  k->modulus_size = hd->cbModulus;
  k->rsa_bits = hd->BitLength;
  k->rsa_private = hd->Magic == MAGIC_RSA_FULL;
  k->finalized = TRUE;
}

static Key *rsa_key(Alg *a) {
  Key *k = alloc(sizeof(Key));
  if (!k) return 0;
  k->magic = MAGIC_KEY;
  k->alg = a;
  k->kind = KEY_RSA;
  return k;
}

/* A blob's sizes must add up to exactly `size` (Windows answers NTE_BAD_DATA otherwise). */
static NTSTATUS rsa_check_blob(const BYTE *input, ULONG size, DWORD magic) {
  const BCRYPT_RSAKEY_BLOB *hd = (const BCRYPT_RSAKEY_BLOB *)input;
  if (size < sizeof *hd || hd->Magic != magic) return ST_INVALID_PARAMETER;
  if (!hd->cbPublicExp || !hd->cbModulus || hd->cbPublicExp > 8 || hd->cbModulus > RSA_MAX_BYTES || hd->cbPrime1 > RSA_MAX_BYTES || hd->cbPrime2 > RSA_MAX_BYTES) return NTE_BAD_DATA_;
  ULONG64 need = sizeof *hd + (ULONG64)hd->cbPublicExp + hd->cbModulus;
  if (magic != MAGIC_RSA_PUB) {
    if (!hd->cbPrime1 || !hd->cbPrime2) return NTE_BAD_DATA_;
    need += (ULONG64)hd->cbPrime1 + hd->cbPrime2;
    if (magic == MAGIC_RSA_FULL) need += 2ull * hd->cbPrime1 + hd->cbPrime2 + hd->cbModulus;
  }
  return size == need ? ST_SUCCESS : NTE_BAD_DATA_;
}

/* The full private blob of a private one (RSA2 or RSA3), from the kernel. */
static NTSTATUS rsa_complete(const BYTE *input, ULONG size, BYTE **out, ULONG *out_size) {
  const BCRYPT_RSAKEY_BLOB *hd = (const BCRYPT_RSAKEY_BLOB *)input;
  ULONG full = rsa_full_size(hd->cbPublicExp, hd->cbModulus, hd->cbPrime1, hd->cbPrime2), made = 0;
  BYTE *blob = alloc(full);
  if (!blob) return ST_NO_MEMORY;
  ULONG64 w[14] = {OP_RSA_KEY, 2, P(input), size, 0, 0, P(blob), full, 0, 0, 0, 0, 0, P(&made)};
  NTSTATUS s = NtTcosCrypto(w);
  if (s < 0 || made != full) { wipe_and_release(blob, full); return s < 0 ? ST_INVALID_PARAMETER : ST_INVALID_PARAMETER; }
  *out = blob;
  *out_size = full;
  return ST_SUCCESS;
}

static NTSTATUS import_rsa(Alg *a, const BYTE *input, ULONG size, DWORD magic, Key **out) {
  NTSTATUS s = rsa_check_blob(input, size, magic);
  if (s < 0) return s;
  BYTE *blob;
  ULONG blob_size;
  if (magic == MAGIC_RSA_PRIV) {
    s = rsa_complete(input, size, &blob, &blob_size);
    if (s < 0) return s;
  } else {
    if (magic == MAGIC_RSA_FULL) {      /* (checked like the others: n = p q, and the CRT values are what they must be for them) */
      BYTE *check;
      ULONG check_size;
      s = rsa_complete(input, size, &check, &check_size);
      if (s < 0) return s;
      wipe_and_release(check, check_size);
    }
    blob = alloc(size);
    if (!blob) return ST_NO_MEMORY;
    xmemcpy(blob, input, size);
    blob_size = size;
  }
  Key *k = rsa_key(a);
  if (!k) { wipe_and_release(blob, blob_size); return ST_NO_MEMORY; }
  rsa_adopt(k, blob, blob_size);
  *out = k;
  return ST_SUCCESS;
}

/* Legacy CAPI blobs: BLOBHEADER (bType 6 public / 7 private, bVersion 2, aiKeyAlg), RSAPUBKEY ('RSA1' / 'RSA2', bitlen, pubexp), then the
 * modulus and (private) p, q, dp, dq, qinv, d, all little-endian, n and d bitlen / 8 bytes, the others bitlen / 16. */
static void reverse_into(BYTE *out, const BYTE *in, ULONG n) { for (ULONG i = 0; i < n; ++i) out[i] = in[n - 1 - i]; }

static NTSTATUS import_rsa_legacy(Alg *a, const BYTE *input, ULONG size, BOOL private_blob, Key **out) {
  if (size < 20) return ST_INVALID_PARAMETER;
  const BYTE type = input[0], version = input[1];
  DWORD magic, bits, pubexp;
  xmemcpy(&magic, input + 8, 4);
  xmemcpy(&bits, input + 12, 4);
  xmemcpy(&pubexp, input + 16, 4);
  if (type != (private_blob ? 7 : 6) || version != 2 || magic != (private_blob ? MAGIC_RSA_PRIV : MAGIC_RSA_PUB) || !bits || bits % 16 || bits / 8 > RSA_MAX_BYTES || !pubexp)
    return ST_INVALID_PARAMETER;
  const ULONG n = bits / 8, h = bits / 16;
  if (size < 20 + n + (private_blob ? 5 * h + n : 0)) return ST_INVALID_PARAMETER;
  ULONG e = pubexp > 0xFFFFFF ? 4 : pubexp > 0xFFFF ? 3 : pubexp > 0xFF ? 2 : 1;
  ULONG blob_size = private_blob ? sizeof(BCRYPT_RSAKEY_BLOB) + e + n + 2 * h : sizeof(BCRYPT_RSAKEY_BLOB) + e + n;
  BYTE *blob = alloc(blob_size);
  if (!blob) return ST_NO_MEMORY;
  BCRYPT_RSAKEY_BLOB hd = {private_blob ? MAGIC_RSA_PRIV : MAGIC_RSA_PUB, bits, e, n, private_blob ? h : 0, private_blob ? h : 0};
  xmemcpy(blob, &hd, sizeof hd);
  for (ULONG i = 0; i < e; ++i) blob[sizeof hd + i] = (BYTE)(pubexp >> (8 * (e - 1 - i)));
  reverse_into(blob + sizeof hd + e, input + 20, n);
  if (private_blob) {
    reverse_into(blob + sizeof hd + e + n, input + 20 + n, h);
    reverse_into(blob + sizeof hd + e + n + h, input + 20 + n + h, h);
  }
  NTSTATUS s = import_rsa(a, blob, blob_size, hd.Magic, out);
  wipe_and_release(blob, blob_size);
  return s;
}

EXPORT NTSTATUS WINAPI BCryptImportKeyPair(BCRYPT_ALG_HANDLE h, BCRYPT_KEY_HANDLE import_key, LPCWSTR type, BCRYPT_KEY_HANDLE *out, PUCHAR input, ULONG size, ULONG flags) {
  Alg *a = alg_of(h);
  if (!a) return ST_INVALID_HANDLE;
  if (!type || !out || !input || flags) return ST_INVALID_PARAMETER;
  if (import_key) return ST_NOT_SUPPORTED;
  Key *k = 0;
  NTSTATUS s;
  if (a->id == A_ECDSA || a->id == A_ECDH) {
    if (wide_equal(type, BCRYPT_ECCPUBLIC_BLOB) || wide_equal(type, BCRYPT_PUBLIC_KEY_BLOB)) s = import_ec(a, input, size, FALSE, &k);
    else if (wide_equal(type, BCRYPT_ECCPRIVATE_BLOB) || wide_equal(type, BCRYPT_PRIVATE_KEY_BLOB)) s = import_ec(a, input, size, TRUE, &k);
    else return ST_NOT_SUPPORTED;
  } else if (a->id == A_RSA) {
    const DWORD magic = size >= 4 ? *(const DWORD *)input : 0;
    if (wide_equal(type, BCRYPT_RSAPUBLIC_BLOB)) s = import_rsa(a, input, size, MAGIC_RSA_PUB, &k);
    else if (wide_equal(type, BCRYPT_RSAPRIVATE_BLOB)) s = import_rsa(a, input, size, MAGIC_RSA_PRIV, &k);
    else if (wide_equal(type, BCRYPT_RSAFULLPRIVATE_BLOB)) s = import_rsa(a, input, size, MAGIC_RSA_FULL, &k);
    else if (wide_equal(type, BCRYPT_PUBLIC_KEY_BLOB) || wide_equal(type, BCRYPT_PRIVATE_KEY_BLOB))     /* (the magic says which) */
      s = magic == MAGIC_RSA_PUB || magic == MAGIC_RSA_PRIV || magic == MAGIC_RSA_FULL ? import_rsa(a, input, size, magic, &k) : ST_INVALID_PARAMETER;
    else if (wide_equal(type, LEGACY_RSAPRIVATE_BLOB)) s = import_rsa_legacy(a, input, size, TRUE, &k);
    else if (wide_equal(type, LEGACY_RSAPUBLIC_BLOB)) s = import_rsa_legacy(a, input, size, FALSE, &k);
    else return ST_NOT_SUPPORTED;
  } else {
    return ST_NOT_SUPPORTED;
  }
  if (s >= 0) *out = k;
  return s;
}

EXPORT NTSTATUS WINAPI BCryptExportKey(BCRYPT_KEY_HANDLE h, BCRYPT_KEY_HANDLE export_key, LPCWSTR type, PUCHAR out, ULONG capacity, ULONG *result, ULONG flags) {
  Key *k = key_of(h);
  if (!k) return ST_INVALID_HANDLE;
  if (!type || !result || flags) return ST_INVALID_PARAMETER;
  if (export_key) return ST_NOT_SUPPORTED;
  if (k->kind == KEY_SYMMETRIC) {
    if (!wide_equal(type, BCRYPT_KEY_DATA_BLOB)) return ST_NOT_SUPPORTED;
    if (k->alg->id == A_PBKDF2 || k->alg->id == A_HKDF) return ST_NOT_SUPPORTED;
    ULONG need = sizeof(BCRYPT_KEY_DATA_BLOB_HEADER) + k->secret_size;
    *result = need;
    if (!out) return ST_SUCCESS;
    if (capacity < need) return ST_BUFFER_TOO_SMALL;
    BCRYPT_KEY_DATA_BLOB_HEADER hd = {BCRYPT_KEY_DATA_BLOB_MAGIC, 1, k->secret_size};
    xmemcpy(out, &hd, sizeof hd);
    xmemcpy(out + sizeof hd, k->secret, k->secret_size);
    return ST_SUCCESS;
  }
  if (k->kind == KEY_EC) {
    BOOL priv = wide_equal(type, BCRYPT_ECCPRIVATE_BLOB) || wide_equal(type, BCRYPT_PRIVATE_KEY_BLOB);
    if (!priv && !wide_equal(type, BCRYPT_ECCPUBLIC_BLOB) && !wide_equal(type, BCRYPT_PUBLIC_KEY_BLOB)) return ST_NOT_SUPPORTED;
    if (priv && !k->has_priv) return ST_INVALID_PARAMETER;
    if (!k->finalized) return ST_INVALID_HANDLE;
    DWORD fs = field_size(k->alg->curve);
    ULONG need = sizeof(BCRYPT_ECCKEY_BLOB) + 2 * fs + (priv ? fs : 0);
    *result = need;
    if (!out) return ST_SUCCESS;
    if (capacity < need) return ST_BUFFER_TOO_SMALL;
    BCRYPT_ECCKEY_BLOB hd;
    int c = k->alg->curve;
    hd.dwMagic = k->alg->id == A_ECDSA ? (priv ? MAGIC_ECDSA_PRIV(c) : MAGIC_ECDSA_PUB(c)) : (priv ? MAGIC_ECDH_PRIV(c) : MAGIC_ECDH_PUB(c));
    hd.cbKey = fs;
    xmemcpy(out, &hd, sizeof hd);
    xmemcpy(out + sizeof hd, k->pub + 1, 2 * fs);
    if (priv) xmemcpy(out + sizeof hd + 2 * fs, k->priv, fs);
    return ST_SUCCESS;
  }
  if (k->kind == KEY_RSA) {
    if (!k->finalized) return ST_INVALID_HANDLE;
    const BCRYPT_RSAKEY_BLOB *kh = (const BCRYPT_RSAKEY_BLOB *)k->rsa;
    const ULONG e = kh->cbPublicExp, n = kh->cbModulus, p1 = kh->cbPrime1, p2 = kh->cbPrime2;
    const BOOL legacy = wide_equal(type, LEGACY_RSAPRIVATE_BLOB) || wide_equal(type, LEGACY_RSAPUBLIC_BLOB);
    DWORD magic;
    if (wide_equal(type, BCRYPT_RSAPUBLIC_BLOB) || wide_equal(type, BCRYPT_PUBLIC_KEY_BLOB) || wide_equal(type, LEGACY_RSAPUBLIC_BLOB)) magic = MAGIC_RSA_PUB;
    else if (wide_equal(type, BCRYPT_RSAPRIVATE_BLOB) || wide_equal(type, BCRYPT_PRIVATE_KEY_BLOB) || wide_equal(type, LEGACY_RSAPRIVATE_BLOB)) magic = MAGIC_RSA_PRIV;
    else if (wide_equal(type, BCRYPT_RSAFULLPRIVATE_BLOB)) magic = MAGIC_RSA_FULL;
    else return ST_NOT_SUPPORTED;
    if (magic != MAGIC_RSA_PUB && !k->rsa_private) return ST_INVALID_PARAMETER;
    if (legacy) {
      /* CAPI's layout: every part little-endian at bitlen / 8 (n, d) or bitlen / 16 bytes (the rest), the exponent a DWORD */
      const ULONG bits = k->rsa_bits, ln = bits / 8, lh = bits / 16;
      if (bits % 16 || e > 4 || n > ln || p1 > lh || p2 > lh) return ST_NOT_SUPPORTED;
      const BOOL priv = magic != MAGIC_RSA_PUB;
      ULONG need = 20 + ln + (priv ? 5 * lh + ln : 0);
      *result = need;
      if (!out) return ST_SUCCESS;
      if (capacity < need) return ST_BUFFER_TOO_SMALL;
      xmemset(out, 0, need);
      out[0] = priv ? 7 : 6;
      out[1] = 2;
      DWORD alg = 0xa400, pubexp = 0;      /* CALG_RSA_KEYX */
      for (ULONG i = 0; i < e; ++i) pubexp = (pubexp << 8) | k->exponent[i];
      DWORD m = priv ? MAGIC_RSA_PRIV : MAGIC_RSA_PUB;
      xmemcpy(out + 4, &alg, 4);
      xmemcpy(out + 8, &m, 4);
      xmemcpy(out + 12, &bits, 4);
      xmemcpy(out + 16, &pubexp, 4);
      const BYTE *part = k->modulus;
      reverse_into(out + 20, part, n);
      if (priv) {
        const ULONG sizes[6] = {p1, p2, p1, p2, p1, n}, room[6] = {lh, lh, lh, lh, lh, ln};
        BYTE *at = out + 20 + ln;
        part += n;
        for (int i = 0; i < 6; ++i) { reverse_into(at, part, sizes[i]); part += sizes[i]; at += room[i]; }
      }
      return ST_SUCCESS;
    }
    ULONG need = magic == MAGIC_RSA_PUB ? sizeof *kh + e + n : magic == MAGIC_RSA_PRIV ? sizeof *kh + e + n + p1 + p2 : k->rsa_size;
    *result = need;
    if (!out) return ST_SUCCESS;
    if (capacity < need) return ST_BUFFER_TOO_SMALL;
    BCRYPT_RSAKEY_BLOB hd = {magic, k->rsa_bits, e, n, magic == MAGIC_RSA_PUB ? 0 : p1, magic == MAGIC_RSA_PUB ? 0 : p2};
    xmemcpy(out, &hd, sizeof hd);
    xmemcpy(out + sizeof hd, k->rsa + sizeof hd, need - sizeof hd);
    return ST_SUCCESS;
  }
  return ST_INVALID_HANDLE;
}

/* ----------------------------------------------------------------------------------------------------------------------------- key pairs */

EXPORT NTSTATUS WINAPI BCryptGenerateKeyPair(BCRYPT_ALG_HANDLE h, BCRYPT_KEY_HANDLE *out, ULONG length, ULONG flags) {
  Alg *a = alg_of(h);
  if (!a) return ST_INVALID_HANDLE;
  if (!out || flags) return ST_INVALID_PARAMETER;
  if (a->id == A_RSA) {
    if (length < 512 || length > 16384 || length % 64) return ST_INVALID_PARAMETER;
    Key *k = rsa_key(a);
    if (!k) return ST_NO_MEMORY;
    k->rsa_bits = length;
    *out = k;
    return ST_SUCCESS;
  }
  if (a->id != A_ECDSA && a->id != A_ECDH) return ST_NOT_SUPPORTED;
  if (length && length != (a->curve ? 384u : 256u)) return ST_INVALID_PARAMETER;
  Key *k = alloc(sizeof(Key));
  if (!k) return ST_NO_MEMORY;
  k->magic = MAGIC_KEY;
  k->alg = a;
  k->kind = KEY_EC;
  *out = k;
  return ST_SUCCESS;
}

EXPORT NTSTATUS WINAPI BCryptFinalizeKeyPair(BCRYPT_KEY_HANDLE h, ULONG flags) {
  Key *k = key_of(h);
  if (!k) return ST_INVALID_HANDLE;
  if (flags) return ST_INVALID_PARAMETER;
  if (k->finalized || (k->kind != KEY_EC && k->kind != KEY_RSA)) return ST_INVALID_HANDLE;
  if (k->kind == KEY_RSA) {
    /* e = 65537; the blob's size follows from the length (two primes of half of it, the exponent in 3 bytes) */
    const ULONG bits = k->rsa_bits, n = (bits + 7) / 8, p1 = ((bits + 1) / 2 + 7) / 8, p2 = (bits / 2 + 7) / 8, size = rsa_full_size(3, n, p1, p2);
    BYTE *blob = alloc(size);
    if (!blob) return ST_NO_MEMORY;
    ULONG64 w[14] = {OP_RSA_KEY, 1, 0, 0, 0, 0, P(blob), size, 0, 0, 0, 0, bits, 65537};
    NTSTATUS s = NtTcosCrypto(w);
    if (s < 0) { wipe_and_release(blob, size); return s; }
    rsa_adopt(k, blob, size);
    return ST_SUCCESS;
  }
  DWORD fs = field_size(k->alg->curve);
  NTSTATUS s = call(OP_EC, 1, k->alg->curve, 0, 0, 0, 0, 0, 0, P(k->priv), 0, 0);
  if (s < 0) return s;
  s = call(OP_EC, 2, k->alg->curve, P(k->priv), fs, 0, 0, 0, 0, P(k->pub), 0, 0);
  if (s < 0) return s;
  k->has_priv = TRUE;
  k->finalized = TRUE;
  return ST_SUCCESS;
}

/* ----------------------------------------------------------------------------------------------------------------------------- encryption */

/* The kernel's code of a hash named in a padding info: for PKCS #1 signatures MD2 is 7 and no name 255 (the data signed as it is); -1 if
 * the name is not a hash. */
static int rsa_hash_code(const WCHAR *name, BOOL pkcs1) {
  if (!name) return pkcs1 ? 255 : -1;
  if (pkcs1 && wide_equal(name, L"MD2")) return 7;
  int id = hash_by_name(name);
  return id ? kernel_hash_of(id) : -1;
}
/* A padding info that names an algorithm that is not a hash (AES, RSA ...): Windows answers STATUS_NOT_SUPPORTED, and STATUS_INVALID_PARAMETER for
 * a name it does not know. */
static BOOL rsa_named_algorithm(const WCHAR *name) {
  if (!name) return FALSE;
  for (int id = 0; id < (int)(sizeof names / sizeof names[0]); ++id) if (names[id] && wide_equal(name, names[id])) return TRUE;
  return FALSE;
}
static DWORD rsa_bytes(Key *k) {
  DWORD i = 0;
  while (i < k->modulus_size && !k->modulus[i]) ++i;
  return k->modulus_size - i;
}

/* RSA encryption: BCRYPT_PAD_NONE (the input is the modulus' size), BCRYPT_PAD_PKCS1, BCRYPT_PAD_OAEP (BCRYPT_OAEP_PADDING_INFO). A size query
 * (no output) answers the modulus' size, or for decryption the plaintext's. */
static NTSTATUS rsa_crypt(Key *k, PUCHAR in, ULONG size, VOID *info, PUCHAR out, ULONG capacity, ULONG *result, ULONG flags, BOOL encrypt) {
  if (!k->finalized) return ST_INVALID_HANDLE;
  ULONG padding;
  if (flags == BCRYPT_PAD_NONE) padding = 0;
  else if (flags == BCRYPT_PAD_PKCS1) padding = 1;
  else if (flags == BCRYPT_PAD_OAEP) padding = 3;
  else return ST_INVALID_PARAMETER;
  const DWORD bytes = rsa_bytes(k);
  BCRYPT_OAEP_PADDING_INFO *oaep = info;
  int hash = 1;
  if (encrypt) {
    /* (Windows answers the size, and a buffer too small, before it looks at the padding information) */
    *result = bytes;
    if (!out) return ST_SUCCESS;
    if (capacity < bytes) return ST_BUFFER_TOO_SMALL;
  }
  if (padding == 3) {
    if (!oaep) return ST_INVALID_PARAMETER;      /* (only an encryption's size query goes without the padding info) */
    hash = rsa_hash_code(oaep->pszAlgId, FALSE);
    if (hash < 0 || hash == 6 || (!oaep->pbLabel && oaep->cbLabel)) return ST_INVALID_PARAMETER;
  }
  static const BYTE nothing = 0;
  if (encrypt) {
    ULONG made = 0;
    ULONG64 w[14] = {OP_RSA_KEY, 5, P(k->rsa), k->rsa_size, P(in ? in : &nothing), size, P(out), capacity, padding, hash,
                     P(oaep && oaep->pbLabel ? oaep->pbLabel : &nothing), oaep ? oaep->cbLabel : 0, 0, P(&made)};
    NTSTATUS s = NtTcosCrypto(w);
    if (s >= 0) *result = made;
    return s;
  }
  if (!k->rsa_private) return ST_INVALID_PARAMETER;
  if (size < bytes) return ST_INVALID_PARAMETER;
  BYTE *plain = alloc(bytes);
  if (!plain) return ST_NO_MEMORY;
  ULONG made = 0;
  ULONG64 w[14] = {OP_RSA_KEY, 4, P(k->rsa), k->rsa_size, P(in), bytes, P(plain), bytes, padding, hash, P(oaep && oaep->pbLabel ? oaep->pbLabel : &nothing),
                   oaep ? oaep->cbLabel : 0, 0, P(&made)};
  NTSTATUS s = NtTcosCrypto(w);
  if (s >= 0) {
    *result = made;
    if (out) {
      if (capacity < made) s = ST_BUFFER_TOO_SMALL;
      else xmemcpy(out, plain, made);
    }
  }
  wipe_and_release(plain, bytes);
  return s;
}

/* AES, the DES family, DESX and RC2 in the kernel: modes 0 ECB, 1 CBC, 2 CFB with the block as feedback, 3 CFB-8; the chaining value is written back to iv. */
static NTSTATUS block_run(Key *k, int mode, BOOL encrypt, BYTE *iv, const BYTE *in, BYTE *out, ULONG size) {
  int kernel_mode = mode == M_ECB ? 0 : mode == M_CBC ? 1 : (k->message_block == 1 ? 3 : 2);
  static const BYTE nothing = 0;
  const int id = k->alg->id;
  const ULONG64 cipher = id == A_DESX ? 1 : id == A_RC2 ? 2 : 0;      /* (OP_DES's word 9) */
  return call(is_block8(id) ? OP_DES : OP_AES, kernel_mode, encrypt, P(k->secret), k->secret_size, kernel_mode ? P(iv) : 0, P(in ? in : &nothing), P(out), size,
              cipher, id == A_RC2 ? k->effective_bits : 0, 0);
}

static NTSTATUS crypt(Key *k, PUCHAR in, ULONG size, VOID *info, PUCHAR iv, ULONG iv_size, PUCHAR out, ULONG capacity, ULONG *result, ULONG flags, BOOL encrypt) {
  if (!k) return ST_INVALID_HANDLE;
  if (!result || (!in && size)) return ST_INVALID_PARAMETER;
  if (k->kind == KEY_RSA) return iv || iv_size ? ST_INVALID_PARAMETER : rsa_crypt(k, in, size, info, out, capacity, result, flags, encrypt);
  if (k->kind != KEY_SYMMETRIC) return ST_NOT_SUPPORTED;
  if (k->alg->id == A_RC4) {
    if (flags || info) return ST_INVALID_PARAMETER;
    *result = size;
    if (!out) return ST_SUCCESS;
    if (capacity < size) return ST_BUFFER_TOO_SMALL;
    BYTE *s = k->rc4;
    int i = s[256], j = s[257];
    for (ULONG n = 0; n < size; ++n) {
      i = (i + 1) & 255;
      j = (j + s[i]) & 255;
      BYTE t = s[i]; s[i] = s[j]; s[j] = t;
      out[n] = in[n] ^ s[(BYTE)(s[i] + s[j])];
    }
    s[256] = (BYTE)i;
    s[257] = (BYTE)j;
    return ST_SUCCESS;
  }
  if (!is_block_cipher(k->alg->id)) return ST_NOT_SUPPORTED;
  int mode = k->mode;
  const ULONG bs = cipher_block(k->alg->id);
  if (mode == M_GCM) {
    BCRYPT_AUTHENTICATED_CIPHER_MODE_INFO *ai = info;
    if (flags || !ai || ai->cbSize != sizeof *ai || ai->dwInfoVersion != 1) return ST_INVALID_PARAMETER;
    if (!ai->pbNonce || ai->cbNonce != 12 || !ai->pbTag || ai->cbTag < 4 || ai->cbTag > 16 || (!ai->pbAuthData && ai->cbAuthData)) return ST_INVALID_PARAMETER;
    if (ai->dwFlags & (BCRYPT_AUTH_MODE_CHAIN_CALLS_FLAG | BCRYPT_AUTH_MODE_IN_PROGRESS_FLAG)) return ST_NOT_SUPPORTED;
    if (k->secret_size == 24) return ST_NOT_SUPPORTED;
    *result = size;
    if (!out) return ST_SUCCESS;
    if (capacity < size) return ST_BUFFER_TOO_SMALL;
    BYTE tag[16];
    static const BYTE nothing = 0;
    if (!encrypt) {
      if (ai->cbTag != 16) return ST_NOT_SUPPORTED;      /* (a shortened tag cannot be checked by the kernel's full-tag open) */
      xmemcpy(tag, ai->pbTag, 16);
    }
    NTSTATUS s = call(OP_GCM, encrypt, P(k->secret), k->secret_size, P(ai->pbNonce), 12, P(ai->pbAuthData ? ai->pbAuthData : &nothing), ai->cbAuthData, P(in ? in : &nothing), size, P(out), P(tag));
    if (s < 0) return s;
    if (encrypt) xmemcpy(ai->pbTag, tag, ai->cbTag);
    return ST_SUCCESS;
  }
  if (info) return ST_INVALID_PARAMETER;
  if (flags & ~(ULONG)BCRYPT_BLOCK_PADDING) return ST_INVALID_PARAMETER;
  BOOL pad = (flags & BCRYPT_BLOCK_PADDING) != 0;
  if (mode != M_ECB) { if (!iv || iv_size < bs) return ST_INVALID_PARAMETER; }
  else if (iv) return ST_INVALID_PARAMETER;
  if (mode == M_CFB && pad) return ST_INVALID_PARAMETER;
  BOOL whole = mode != M_CFB;
  ULONG padded = size;
  if (encrypt) {
    if (pad) padded = (size / bs + 1) * bs;
    else if (whole && size % bs) return ST_INVALID_BUFFER_SIZE;
    *result = padded;
  } else {
    if (whole && (size % bs || (pad && size == 0))) return ST_INVALID_BUFFER_SIZE;
    *result = size;      /* (shortened by the padding once the data is decrypted) */
  }
  if (!out) return ST_SUCCESS;
  BYTE *plain = alloc((encrypt ? padded : size) + 16);
  if (!plain) return ST_NO_MEMORY;
  NTSTATUS s;
  BYTE chain[16];
  if (iv) xmemcpy(chain, iv, bs);
  if (encrypt) {
    if (capacity < padded) { release(plain); return ST_BUFFER_TOO_SMALL; }
    if (size) xmemcpy(plain, in, size);
    for (ULONG i = size; i < padded; ++i) plain[i] = (BYTE)(padded - size);
    s = block_run(k, mode, TRUE, chain, plain, plain, padded);
    if (s >= 0) { xmemcpy(out, plain, padded); if (iv) xmemcpy(iv, chain, bs); }
  } else {
    if (capacity < size && pad == FALSE) { release(plain); return ST_BUFFER_TOO_SMALL; }
    s = block_run(k, mode, FALSE, chain, in, plain, size);
    if (s >= 0) {
      ULONG n = size;
      if (pad) {
        BYTE p = size ? plain[size - 1] : 0;
        if (p == 0 || p > bs || p > size) s = ST_INVALID_PARAMETER;
        else { for (ULONG i = size - p; i < size; ++i) if (plain[i] != p) s = ST_INVALID_PARAMETER; n = size - p; }
      }
      if (s >= 0) {
        *result = n;
        if (capacity < n) s = ST_BUFFER_TOO_SMALL;
        else { xmemcpy(out, plain, n); if (iv) xmemcpy(iv, chain, bs); }
      }
    }
  }
  wipe_and_release(plain, (encrypt ? padded : size) + 16);
  return s;
}

EXPORT NTSTATUS WINAPI BCryptEncrypt(BCRYPT_KEY_HANDLE h, PUCHAR in, ULONG size, VOID *info, PUCHAR iv, ULONG iv_size, PUCHAR out, ULONG capacity, ULONG *result, ULONG flags) {
  return crypt(key_of(h), in, size, info, iv, iv_size, out, capacity, result, flags, TRUE);
}
EXPORT NTSTATUS WINAPI BCryptDecrypt(BCRYPT_KEY_HANDLE h, PUCHAR in, ULONG size, VOID *info, PUCHAR iv, ULONG iv_size, PUCHAR out, ULONG capacity, ULONG *result, ULONG flags) {
  return crypt(key_of(h), in, size, info, iv, iv_size, out, capacity, result, flags, FALSE);
}

/* ----------------------------------------------------------------------------------------------------------------------------- signatures */


/* RSA signatures: BCRYPT_PAD_PKCS1 (BCRYPT_PKCS1_PADDING_INFO; no hash name signs the digest without a DigestInfo) or BCRYPT_PAD_PSS
 * (BCRYPT_PSS_PADDING_INFO with the salt's length). */
static NTSTATUS rsa_sign(Key *k, VOID *padding, PUCHAR digest, ULONG digest_size, PUCHAR out, ULONG capacity, ULONG *result, ULONG flags) {
  if (!k->finalized) return ST_INVALID_HANDLE;
  if ((flags != BCRYPT_PAD_PKCS1 && flags != BCRYPT_PAD_PSS) || !padding) return ST_INVALID_PARAMETER;
  const DWORD bytes = rsa_bytes(k);
  *result = bytes;      /* (a size query answers for a public key too, and needs no digest) */
  if (!out) return ST_SUCCESS;
  if (capacity < bytes) return ST_BUFFER_TOO_SMALL;
  if (!k->rsa_private || !digest || !digest_size) return ST_INVALID_PARAMETER;
  const BOOL pss = flags == BCRYPT_PAD_PSS;
  int hash = rsa_hash_code(*(const WCHAR **)padding, !pss);
  if (hash < 0) return rsa_named_algorithm(*(const WCHAR **)padding) ? ST_NOT_SUPPORTED : ST_INVALID_PARAMETER;
  if (pss && hash == 6) return ST_INVALID_PARAMETER;
  ULONG made = 0;
  ULONG64 w[14] = {OP_RSA_KEY, 3, P(k->rsa), k->rsa_size, P(digest), digest_size, P(out), capacity, pss ? 2 : 1, hash, 0, 0,
                   pss ? ((BCRYPT_PSS_PADDING_INFO *)padding)->cbSalt : 0, P(&made)};
  NTSTATUS s = NtTcosCrypto(w);
  return s < 0 ? ST_INVALID_PARAMETER : ST_SUCCESS;
}

EXPORT NTSTATUS WINAPI BCryptSignHash(BCRYPT_KEY_HANDLE h, VOID *padding, PUCHAR digest, ULONG digest_size, PUCHAR out, ULONG capacity, ULONG *result, ULONG flags) {
  Key *k = key_of(h);
  if (!k) return ST_INVALID_HANDLE;
  if (!result) return ST_INVALID_PARAMETER;
  if (k->kind == KEY_RSA) return rsa_sign(k, padding, digest, digest_size, out, capacity, result, flags);
  if (!digest || !digest_size) return ST_INVALID_PARAMETER;
  if (flags) return ST_INVALID_PARAMETER;
  if (k->kind != KEY_EC || k->alg->id != A_ECDSA) return ST_NOT_SUPPORTED;
  if (!k->finalized || !k->has_priv) return ST_INVALID_HANDLE;
  DWORD fs = field_size(k->alg->curve);
  *result = 2 * fs;
  if (!out) return ST_SUCCESS;
  if (capacity < 2 * fs) return ST_BUFFER_TOO_SMALL;
  return call(OP_EC, 4, k->alg->curve, P(k->priv), fs, P(digest), digest_size, 0, 0, P(out), 0, 0);
}

EXPORT NTSTATUS WINAPI BCryptVerifySignature(BCRYPT_KEY_HANDLE h, VOID *padding, PUCHAR digest, ULONG digest_size, PUCHAR signature, ULONG signature_size, ULONG flags) {
  Key *k = key_of(h);
  if (!k) return ST_INVALID_HANDLE;
  if (!digest || !digest_size || !signature) return ST_INVALID_PARAMETER;
  if (k->kind == KEY_EC && k->alg->id == A_ECDSA) {
    if (flags) return ST_INVALID_PARAMETER;
    if (!k->finalized) return ST_INVALID_HANDLE;
    return call(OP_EC, 5, k->alg->curve, P(k->pub), 1 + 2 * field_size(k->alg->curve), P(digest), digest_size, P(signature), signature_size, 0, 0, 0);
  }
  if (k->kind == KEY_RSA) {
    int pss = flags == BCRYPT_PAD_PSS;
    if (flags != BCRYPT_PAD_PKCS1 && !pss) return ST_INVALID_PARAMETER;
    if (!padding || !k->finalized) return ST_INVALID_PARAMETER;
    int hash = rsa_hash_code(*(const WCHAR **)padding, !pss);
    if (hash < 0) return rsa_named_algorithm(*(const WCHAR **)padding) ? ST_NOT_SUPPORTED : ST_INVALID_PARAMETER;
    if (pss && hash == 6) return ST_INVALID_PARAMETER;
    if (hash != 255 && digest_size != hash_length(hash == 7 ? A_MD5 : hash_by_name(*(const WCHAR **)padding))) return ST_INVALID_PARAMETER;
    if (signature_size != rsa_bytes(k)) return ST_INVALID_SIGNATURE;
    ULONG64 w[14] = {OP_RSA, pss, hash, P(k->modulus), k->modulus_size, P(k->exponent), k->exponent_size, P(digest), P(signature), signature_size, digest_size,
                     pss ? ((BCRYPT_PSS_PADDING_INFO *)padding)->cbSalt + 1ull : 0, 0, 0};
    return NtTcosCrypto(w);
  }
  return ST_NOT_SUPPORTED;
}

/* ----------------------------------------------------------------------------------------------------------------------------- secret agreement and key derivation */

EXPORT NTSTATUS WINAPI BCryptSecretAgreement(BCRYPT_KEY_HANDLE priv, BCRYPT_KEY_HANDLE pub, BCRYPT_SECRET_HANDLE *out, ULONG flags) {
  Key *a = key_of(priv), *b = key_of(pub);
  if (!a || !b) return ST_INVALID_HANDLE;
  if (!out || flags) return ST_INVALID_PARAMETER;
  if (a->kind != KEY_EC || b->kind != KEY_EC || a->alg->id != A_ECDH || b->alg->id != A_ECDH || a->alg->curve != b->alg->curve) return ST_INVALID_HANDLE;
  if (!a->has_priv || !a->finalized || !b->finalized) return ST_INVALID_HANDLE;
  DWORD fs = field_size(a->alg->curve);
  Secret *s = alloc(sizeof(Secret));
  if (!s) return ST_NO_MEMORY;
  NTSTATUS st = call(OP_EC, 3, a->alg->curve, P(a->priv), fs, P(b->pub), 1 + 2 * fs, 0, 0, P(s->bytes), 0, 0);
  if (st < 0) { release(s); return st; }
  s->magic = MAGIC_SECRET;
  s->size = fs;
  *out = s;
  return ST_SUCCESS;
}

EXPORT NTSTATUS WINAPI BCryptDestroySecret(BCRYPT_SECRET_HANDLE h) {
  Secret *s = (Secret *)h;
  if (!s || (ULONG_PTR)h < 0x10000 || s->magic != MAGIC_SECRET) return ST_INVALID_HANDLE;
  wipe_and_release(s, sizeof *s);
  return ST_SUCCESS;
}

static BCryptBuffer *find_buffer(BCryptBufferDesc *list, ULONG type) {
  if (!list) return 0;
  for (ULONG i = 0; i < list->cBuffers; ++i) if (list->pBuffers[i].BufferType == type) return &list->pBuffers[i];
  return 0;
}

static int hash_from_buffer(BCryptBuffer *b, int fallback) {
  if (!b) return fallback;
  WCHAR text[16];
  xmemset(text, 0, sizeof text);
  xmemcpy(text, b->pvBuffer, b->cbBuffer > sizeof text - 2 ? sizeof text - 2 : b->cbBuffer);
  return hash_by_name(text);
}

EXPORT NTSTATUS WINAPI BCryptDeriveKey(BCRYPT_SECRET_HANDLE h, LPCWSTR kdf, BCryptBufferDesc *params, PUCHAR out, ULONG capacity, ULONG *result, ULONG flags) {
  Secret *sec = (Secret *)h;
  if (!sec || (ULONG_PTR)h < 0x10000 || sec->magic != MAGIC_SECRET) return ST_INVALID_HANDLE;
  if (!kdf || !result || flags) return ST_INVALID_PARAMETER;
  if (wide_equal(kdf, BCRYPT_KDF_RAW_SECRET)) {
    *result = sec->size;
    if (!out) return ST_SUCCESS;
    if (capacity < sec->size) return ST_BUFFER_TOO_SMALL;
    for (DWORD i = 0; i < sec->size; ++i) out[i] = sec->bytes[sec->size - 1 - i];      /* (the raw secret is little endian) */
    return ST_SUCCESS;
  }
  BOOL is_hmac = wide_equal(kdf, BCRYPT_KDF_HMAC);
  if (!wide_equal(kdf, BCRYPT_KDF_HASH) && !is_hmac) return ST_NOT_SUPPORTED;
  int id = hash_from_buffer(find_buffer(params, KDF_HASH_ALGORITHM), A_SHA256);
  if (!id || id == A_MD4) return ST_INVALID_PARAMETER;
  DWORD hl = hash_length(id);
  *result = hl;
  if (!out) return ST_SUCCESS;
  if (capacity < hl) return ST_BUFFER_TOO_SMALL;
  BCryptBuffer *pre = find_buffer(params, KDF_SECRET_PREPEND), *app = find_buffer(params, KDF_SECRET_APPEND), *hk = find_buffer(params, KDF_HMAC_KEY);
  ULONG pre_n = pre ? pre->cbBuffer : 0, app_n = app ? app->cbBuffer : 0;
  BYTE *m = alloc(pre_n + sec->size + app_n + 1);
  if (!m) return ST_NO_MEMORY;
  if (pre_n) xmemcpy(m, pre->pvBuffer, pre_n);
  for (DWORD i = 0; i < sec->size; ++i) m[pre_n + i] = sec->bytes[sec->size - 1 - i];      /* (the secret is used little endian, as CNG does) */
  if (app_n) xmemcpy(m + pre_n + sec->size, app->pvBuffer, app_n);
  NTSTATUS s;
  if (is_hmac) s = hash_buffer(id, hk ? hk->pvBuffer : 0, hk ? hk->cbBuffer : 0, TRUE, m, pre_n + sec->size + app_n, out);
  else s = hash_buffer(id, 0, 0, FALSE, m, pre_n + sec->size + app_n, out);
  wipe_and_release(m, pre_n + sec->size + app_n + 1);
  return s;
}

EXPORT NTSTATUS WINAPI BCryptDeriveKeyPBKDF2(BCRYPT_ALG_HANDLE prf, PUCHAR password, ULONG password_size, PUCHAR salt, ULONG salt_size, ULONGLONG iterations, PUCHAR out,
                                             ULONG out_size, ULONG flags) {
  Alg *a = alg_of(prf);
  if (!a) return ST_INVALID_HANDLE;
  if (flags || !out || !out_size || !iterations || (!password && password_size) || (!salt && salt_size)) return ST_INVALID_PARAMETER;
  if (!a->hmac || kernel_hash_of(a->id) < 0 || a->id == A_MD4) return ST_NOT_SUPPORTED;
  static const BYTE nothing = 0;
  return call(OP_PBKDF2, kernel_hash_of(a->id), P(password ? password : &nothing), password_size, P(salt ? salt : &nothing), salt_size, iterations, P(out), out_size, 0, 0, 0);
}

EXPORT NTSTATUS WINAPI BCryptKeyDerivation(BCRYPT_KEY_HANDLE h, BCryptBufferDesc *params, PUCHAR out, ULONG out_size, ULONG *result, ULONG flags) {
  Key *k = key_of(h);
  if (!k) return ST_INVALID_HANDLE;
  if (!out || !out_size || !result || flags) return ST_INVALID_PARAMETER;
  static const BYTE nothing = 0;
  if (k->alg->id == A_PBKDF2) {
    BCryptBuffer *it = find_buffer(params, KDF_ITERATION_COUNT), *salt = find_buffer(params, KDF_SALT);
    int id = hash_from_buffer(find_buffer(params, KDF_HASH_ALGORITHM), A_SHA1);
    if (!it || it->cbBuffer != 8 || !id || id == A_MD4) return ST_INVALID_PARAMETER;
    *result = out_size;
    return call(OP_PBKDF2, kernel_hash_of(id), P(k->secret), k->secret_size, salt ? P(salt->pvBuffer) : P(&nothing), salt ? salt->cbBuffer : 0, *(ULONGLONG *)it->pvBuffer, P(out), out_size, 0, 0, 0);
  }
  if (k->alg->id == A_HKDF) {
    BCryptBuffer *info = find_buffer(params, KDF_HKDF_INFO);
    int id = k->hash > 0 ? k->hash : A_SHA256;
    if (!k->finalized) return ST_INVALID_PARAMETER;
    *result = out_size;
    return call(OP_HKDF, kernel_hash_of(id), k->prk, P(k->secret), k->secret_size, k->salt ? P(k->salt) : P(&nothing), k->salt_size, info ? P(info->pvBuffer) : P(&nothing), info ? info->cbBuffer : 0, out_size,
                P(out), 0);
  }
  return ST_NOT_SUPPORTED;
}

/* ----------------------------------------------------------------------------------------------------------------------------- the rest */

EXPORT VOID WINAPI BCryptFreeBuffer(PVOID buffer) { release(buffer); }

EXPORT NTSTATUS WINAPI BCryptGetFipsAlgorithmMode(BOOLEAN *enabled) {
  if (!enabled) return ST_INVALID_PARAMETER;
  *enabled = FALSE;
  return ST_SUCCESS;
}


/* BCryptEnumAlgorithms: the operations are the CRYPT_*_OPERATION flags (cipher 1, hash 2, asymmetric encryption 4, secret agreement 8, signature 16, rng 32). */
EXPORT NTSTATUS WINAPI BCryptEnumAlgorithms(ULONG operations, ULONG *count, BCRYPT_ALGORITHM_IDENTIFIER **list, ULONG flags) {
  static const struct { const WCHAR *name; ULONG cls, ops; } table[] = {
      {L"AES", 1, 1}, {L"RC4", 1, 1}, {L"DES", 1, 1}, {L"3DES", 1, 1}, {L"3DES_112", 1, 1}, {L"DESX", 1, 1}, {L"RC2", 1, 1}, {L"MD4", 2, 2}, {L"MD5", 2, 2}, {L"SHA1", 2, 2}, {L"SHA256", 2, 2}, {L"SHA384", 2, 2}, {L"SHA512", 2, 2},
      {L"RSA", 3, 4 | 16}, {L"ECDH_P256", 4, 8}, {L"ECDH_P384", 4, 8}, {L"ECDSA_P256", 3, 16}, {L"ECDSA_P384", 3, 16}, {L"RNG", 6, 32}, {L"PBKDF2", 5, 0}, {L"HKDF", 5, 0}};
  if (!count || !list || flags) return ST_INVALID_PARAMETER;
  ULONG n = 0, chars = 0;
  for (ULONG i = 0; i < sizeof table / sizeof table[0]; ++i) if (!operations || (table[i].ops & operations)) { ++n; chars += wide_size(table[i].name); }
  BYTE *block = alloc(n * sizeof(BCRYPT_ALGORITHM_IDENTIFIER) + chars + 1);
  if (!block) return ST_NO_MEMORY;
  BCRYPT_ALGORITHM_IDENTIFIER *id = (BCRYPT_ALGORITHM_IDENTIFIER *)block;
  WCHAR *text = (WCHAR *)(block + n * sizeof(BCRYPT_ALGORITHM_IDENTIFIER));
  ULONG at = 0;
  for (ULONG i = 0; i < sizeof table / sizeof table[0]; ++i) {
    if (operations && !(table[i].ops & operations)) continue;
    DWORD sz = wide_size(table[i].name);
    xmemcpy(text, table[i].name, sz);
    id[at].pszName = text;
    id[at].dwClass = table[i].cls;
    id[at].dwFlags = 0;
    text += sz / 2;
    ++at;
  }
  *count = n;
  *list = id;
  return ST_SUCCESS;
}

BOOL WINAPI DllMain(HINSTANCE module, DWORD reason, LPVOID reserved) { (void)module; (void)reason; (void)reserved; return TRUE; }
