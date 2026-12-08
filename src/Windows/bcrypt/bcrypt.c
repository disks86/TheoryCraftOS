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
 * Algorithms: MD2, MD4, MD5, SHA-1/256/384/512 (and HMAC of each), AES-CMAC and AES-GMAC, AES (ECB, CBC, CFB 8 and 128 bit feedback, CCM, GCM; padding PKCS #7),
 * DES, two- and three-key triple DES, DESX and RC2 (ECB, CBC, CFB 8 and 64 bit feedback), RC4, RNG, the KDFs of BCryptKeyDerivation (PBKDF2, HKDF, TLS1_1_KDF,
 * TLS1_2_KDF, SP800_108_CTR_HMAC, SP800_56A_CONCAT, CAPI_KDF), BCryptDeriveKeyCapi, AES key wrap (BCRYPT_AES_WRAP_KEY_BLOB),
 * ECDSA and ECDH on P-256, P-384 and P-521, by name or through the generic providers and BCRYPT_ECC_CURVE_NAME (key pairs, the ECC blobs, sign, verify, secret agreement),
 * ECDH on Curve25519 and ECDH and ECDSA on the Brainpool, P-192, P-224, secp k1 and X9.62 curves through the generic providers, multi-hash objects, the CNG configuration in the registry (config.inc),
 * DSA (FIPS 186-2 keys of 512 to 1024 bits, FIPS 186-3 keys of 2048 and 3072; the V1, V2 and CryptoAPI blobs, BCRYPT_DSA_PARAMETERS), Diffie-Hellman (512 to 4096 bits;
 * the RFC 2409/3526 groups or a new domain, BCRYPT_DH_PARAMETERS, the DH and CryptoAPI blobs), BCryptDeriveKey with RAW_SECRET, HASH, HMAC, TLS_PRF,
 * SP800_56A_CONCAT and HKDF, RSA keys (PKCS #1 v1.5, PSS and OAEP; RSA1, RSA3 and the CAPI blobs; public exponents of up to 64 bits). Not here: the curves whose order is longer than their field,
 * the WTLS/NUMS/WAPI curves and explicit ones (BCRYPT_ECC_PARAMETERS), and BCryptSetAuditingInterface (undocumented; STATUS_NOT_SUPPORTED). The
 * provider-side tables (GetCipherInterface and the others) hand out this DLL's own functions. Built freestanding over kernel32.dll and ntdll.dll with the OS's
 * mingw compiler. */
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
#define ST_UNSUCCESSFUL ((NTSTATUS)0xC0000001)
#define BCRYPT_MULTI_FLAG_ 0x00000040      /* BCRYPT_MULTI_FLAG */
#ifndef BCRYPT_ECC_CURVE_NAME_LIST
#define BCRYPT_ECC_CURVE_NAME_LIST L"ECCCurveNameList"
#endif
#ifndef BCRYPT_ECC_CURVE_NAME
#define BCRYPT_ECC_CURVE_NAME L"ECCCurveName"
#endif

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
#define OP_GCM_STEP 10
#define OP_CCM 11
#define K_MD5 0
#define K_SHA1 1
#define K_SHA256 2
#define K_SHA384 3
#define K_SHA512 4
#define K_MD4 6
#define K_MD2 7
#define K_AES_CMAC 8

enum { A_MD4 = 1, A_MD5, A_SHA1, A_SHA256, A_SHA384, A_SHA512, A_AES, A_RC4, A_RNG, A_ECDSA, A_ECDH, A_RSA, A_PBKDF2, A_HKDF, A_DES, A_3DES, A_3DES_112, A_DESX, A_RC2, A_MD2, A_AES_CMAC, A_AES_GMAC,
       A_DSA, A_DH, A_CAPI_KDF, A_SP800108, A_SP80056A, A_TLS11_KDF, A_TLS12_KDF, A_LAST = A_TLS12_KDF };
enum { M_ECB = 0, M_CBC = 1, M_CFB = 2, M_CCM = 3, M_GCM = 4 };

#define MAGIC_ALG 0x41474342u      /* 'BCGA' */
#define MAGIC_HASH 0x48474342u
#define MAGIC_KEY 0x4B474342u
#define MAGIC_SECRET 0x53474342u

typedef struct Alg {
  DWORD magic;
  int id;
  int curve;            /* ECDSA/ECDH: 0 P-256, 1 P-384, 2 P-521; the generic providers ("ECDSA", "ECDH") -1 until BCRYPT_ECC_CURVE_NAME sets one */
  int mode;
  DWORD message_block;  /* CFB: bytes of feedback (1, or the block: 16 for AES, 8 for the DES family and RC2) */
  DWORD effective_bits; /* RC2: the effective key length set on the provider (BCRYPT_EFFECTIVE_KEY_LENGTH); 0 until set */
  BOOL hmac;
  BOOL pseudo;
  BOOL multi;           /* opened with BCRYPT_MULTI_FLAG: BCryptCreateMultiHash may use it */
} Alg;

typedef struct Hash {
  DWORD magic;
  Alg *alg;
  BYTE *key;            /* HMAC's key, or the AES key of AES-CMAC and AES-GMAC */
  DWORD key_size;
  BYTE iv[12];          /* AES-GMAC: the nonce, set by BCRYPT_INITIALIZATION_VECTOR */
  BOOL has_iv;
  BOOL spent;            /* finished by BCryptDeriveKeyCapi: no more use */
  ULONG parts;           /* a multi-hash object (BCryptCreateMultiHash): its hashes, used through BCryptProcessMultiOperations only */
  struct Hash **part;
  BYTE *data;
  ULONG64 size, capacity;
} Hash;

enum { KEY_SYMMETRIC = 1, KEY_EC, KEY_RSA, KEY_DSA, KEY_DH };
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
  BYTE vector[16];      /* block ciphers: the chaining value the last call left, which a call without an IV goes on from (zeros at first) */
  int curve;            /* ECC keys: the curve (as Alg's) */
  BYTE priv[66];
  BOOL has_priv, finalized;
  BYTE pub[133];
  BYTE *rsa;            /* RSA: the key as a BCRYPT_RSAKEY_BLOB (RSA1 public, RSA3 full private; heap) */
  DWORD rsa_size;
  const BYTE *modulus, *exponent;   /* (into rsa) */
  DWORD modulus_size, exponent_size;
  DWORD rsa_bits;       /* the key's length (BitLength), or for a pair not finalized yet the length asked for */
  BOOL rsa_private;
  BYTE *ffc;            /* DSA and DH: p | q | g | y | x, big-endian (heap; see "DSA and Diffie-Hellman") */
  DWORD ffc_size, p_size, q_size;
  DWORD ffc_bits;       /* the length asked for, until there is a domain */
  BOOL has_params;      /* the domain is set (BCRYPT_DSA_PARAMETERS / BCRYPT_DH_PARAMETERS, finalized or imported) */
  BYTE dsa_seed[32];    /* DSA: the domain's seed, its counter (big-endian, as the blobs have it) and how it was made */
  DWORD dsa_seed_size, dsa_hash, dsa_standard;
  BYTE dsa_count[4];
  BOOL dsa_v2;          /* a FIPS 186-3 key (the V2 blobs) */
  BYTE *ccm;            /* AES-CCM in chained calls: B0's place, the formatted AAD and the plaintext so far (heap; see ccm_chain) */
  DWORD ccm_size, ccm_capacity;
} Key;

typedef struct Secret {
  DWORD magic;
  int alg;              /* A_ECDH or A_DH */
  BYTE bytes[512];      /* the shared secret, big-endian (an ECDH x coordinate, or a DH value of p's size) */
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

/* (DSA and DH, defined with the key pairs) */
static NTSTATUS ffc_get_parameters(Key *k, PUCHAR out, ULONG capacity, ULONG *result);
static NTSTATUS ffc_set_parameters(Key *k, const BYTE *in, ULONG size);

/* ----------------------------------------------------------------------------------------------------------------------------- algorithms */

static const WCHAR *const names[] = {0, L"MD4", L"MD5", L"SHA1", L"SHA256", L"SHA384", L"SHA512", L"AES", L"RC4", L"RNG", L"ECDSA", L"ECDH", L"RSA", L"PBKDF2", L"HKDF", L"DES", L"3DES", L"3DES_112", L"DESX", L"RC2",
                                      L"MD2", L"AES-CMAC", L"AES-GMAC", L"DSA", L"DH", L"CAPI_KDF", L"SP800_108_CTR_HMAC", L"SP800_56A_CONCAT",
                                      L"TLS1_1_KDF", L"TLS1_2_KDF"};

static int kernel_hash_of(int id) {
  switch (id) {
    case A_MD2: return K_MD2;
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
    case A_MD2: case A_MD4: case A_MD5: case A_AES_CMAC: case A_AES_GMAC: return 16;
    case A_SHA1: return 20;
    case A_SHA256: return 32;
    case A_SHA384: return 48;
    case A_SHA512: return 64;
  }
  return 0;
}
static DWORD hash_block(int id) { return id == A_SHA384 || id == A_SHA512 ? 128 : id == A_MD2 || id == A_AES_CMAC || id == A_AES_GMAC ? 16 : 64; }
/* The keyed hashes that are MACs of their own (a hash provider whose secret is an AES key), not HMAC */
static BOOL is_mac(int id) { return id == A_AES_CMAC || id == A_AES_GMAC; }
/* The hashes HMAC can be made of */
static BOOL is_plain_hash(int id) { return (id >= A_MD4 && id <= A_SHA512) || id == A_MD2; }
static int hash_by_name(const WCHAR *name) {
  for (int id = A_MD4; id <= A_SHA512; ++id) if (wide_equal(name, names[id])) return id;
  return wide_equal(name, names[A_MD2]) ? A_MD2 : 0;
}

/* The key derivation algorithms: their keys hold a secret that BCryptKeyDerivation derives from */
static BOOL is_kdf(int id) { return id == A_PBKDF2 || id == A_HKDF || (id >= A_CAPI_KDF && id <= A_TLS12_KDF); }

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

/* The elliptic curves, with their bits, the bytes of a coordinate and their names (BCRYPT_ECC_CURVE_NAME): 0 P-256, 1 P-384, 2 P-521, 3 Curve25519
 * (ECDH only, through the generic provider; its key is laid out as the others are, its point u and 32 zero bytes), and from 4 the other named curves
 * of the generic providers, for ECDH and ECDSA both: the Brainpool curves (RFC 5639), P-192 and P-224, secp192k1 and secp256k1, and the X9.62
 * prime curves (the kernel numbers them so too: src/Crypto/Ecc.hpp, after P-521). From 3 on, their blobs are the generic ones. */
#define CURVE_25519 3
#define CURVE_COUNT 27
/* the bits of each curve's p */
static const WORD kCurveBits[CURVE_COUNT] = {256, 384, 521, 255, 160, 160, 192, 192, 224, 224, 256, 256, 320, 320, 384, 384, 512, 512, 192, 224, 192, 256,
                                             192, 192, 239, 239, 239};
static DWORD curve_bits(int curve) { return curve >= 0 && curve < CURVE_COUNT ? kCurveBits[curve] : 0; }
static DWORD curve_strength(int curve) { return curve == CURVE_25519 ? 253 : curve_bits(curve); }      /* (2^252 + ...: the group's order) */
static DWORD field_size(int curve) { return curve == 2 ? 66 : (curve_bits(curve) + 7) / 8; }
/* Each curve's names, the first the one it answers with. Windows names a curve once per standard that defines it. */
static const struct { const WCHAR *name; BYTE curve; } kCurveNames[] = {
    {L"nistP256", 0}, {L"secP256r1", 0}, {L"x962P256v1", 0}, {L"nistP384", 1}, {L"secP384r1", 1}, {L"nistP521", 2}, {L"secP521r1", 2}, {L"curve25519", 3},
    {L"brainpoolP160r1", 4}, {L"brainpoolP160t1", 5}, {L"brainpoolP192r1", 6}, {L"brainpoolP192t1", 7}, {L"brainpoolP224r1", 8}, {L"brainpoolP224t1", 9},
    {L"brainpoolP256r1", 10}, {L"brainpoolP256t1", 11}, {L"brainpoolP320r1", 12}, {L"brainpoolP320t1", 13}, {L"brainpoolP384r1", 14}, {L"brainpoolP384t1", 15},
    {L"brainpoolP512r1", 16}, {L"brainpoolP512t1", 17}, {L"nistP192", 18}, {L"secP192r1", 18}, {L"x962P192v1", 18}, {L"nistP224", 19}, {L"secP224r1", 19},
    {L"secP192k1", 20}, {L"secP256k1", 21}, {L"x962P192v2", 22}, {L"x962P192v3", 23}, {L"x962P239v1", 24}, {L"x962P239v2", 25}, {L"x962P239v3", 26}};
static const WCHAR *curve_name(int curve) {
  for (DWORD i = 0; i < sizeof kCurveNames / sizeof kCurveNames[0]; ++i) if (kCurveNames[i].curve == curve) return kCurveNames[i].name;
  return L"";
}
#define MAGIC_ECDSA_PUB_GENERIC 0x50444345u      /* BCRYPT_ECDSA_PUBLIC_GENERIC_MAGIC */
#define MAGIC_ECDSA_PRIV_GENERIC 0x56444345u
/* BCRYPT_OPAQUE_KEY_BLOB of a symmetric key: its format is the provider's own, meant only for the same provider (Windows' changes between versions).
 * Here it is laid out as a key data blob with a magic of its own ("TCOK"), so that one is not taken for the other. */
#define MAGIC_OPAQUE_KEY 0x4B4F4354u
#define MAGIC_ECDH_PUB_GENERIC 0x504B4345u      /* BCRYPT_ECDH_PUBLIC_GENERIC_MAGIC */
#define MAGIC_ECDH_PRIV_GENERIC 0x564B4345u

/* The algorithms that have a handle of their own value (BCRYPT_SHA256_ALG_HANDLE ...): a few static objects. */
static Alg g_pseudo[64];      /* (indexed by the handle's value >> 4: 0x01 .. 0x391) */
static Alg *pseudo_alg(ULONG_PTR h) {
  int id = 0, mode = M_CBC, curve = 0;
  BOOL hmac = FALSE;
  switch (h) {
    case 0x01: id = A_MD2; break;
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
    case 0xf1: id = A_ECDSA; curve = -1; break;
    case 0x291: id = A_ECDH; curve = -1; break;
    case 0x2a1: id = A_ECDH; curve = 0; break;
    case 0x2b1: id = A_ECDH; curve = 1; break;
    case 0x2c1: id = A_ECDH; curve = 2; break;
    case 0x281: id = A_DH; break;
    case 0x2d1: id = A_DSA; break;
    case 0x2e1: id = A_ECDSA; curve = 0; break;
    case 0x2f1: id = A_ECDSA; curve = 1; break;
    case 0x301: id = A_ECDSA; curve = 2; break;
    case 0x311: id = A_RSA; break;
    case 0x101: id = A_AES_CMAC; break;
    case 0x111: id = A_AES_GMAC; break;
    case 0x121: id = A_MD2; hmac = TRUE; break;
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
    case 0x1d1: id = A_AES; mode = M_CCM; break;
    case 0x1e1: id = A_AES; mode = M_GCM; break;
    case 0x321: id = A_CAPI_KDF; break;
    case 0x331: id = A_PBKDF2; break;
    case 0x341: id = A_SP800108; break;
    case 0x351: id = A_SP80056A; break;
    case 0x361: id = A_TLS11_KDF; break;
    case 0x371: id = A_TLS12_KDF; break;
    case 0x391: id = A_HKDF; break;
    default: return 0;
  }
  Alg *a = &g_pseudo[(h >> 4) & 63];
  if (a->magic != MAGIC_ALG) {
    a->id = id; a->mode = mode; a->hmac = hmac; a->pseudo = TRUE; a->curve = curve;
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
  if (!out || !id) return ST_INVALID_PARAMETER;
  if (flags & ~(ULONG)(BCRYPT_PROV_DISPATCH | BCRYPT_ALG_HANDLE_HMAC_FLAG | BCRYPT_CAPI_AES_FLAG | BCRYPT_HASH_REUSABLE_FLAG | BCRYPT_MULTI_FLAG_)) return ST_INVALID_PARAMETER;
  /* every algorithm here is the Microsoft Primitive Provider's: another provider is not found (no other provider's image is loaded) */
  if (implementation && !wide_equal(implementation, MS_PRIMITIVE_PROVIDER)) return ST_NOT_FOUND;
  int found = 0, curve = 0;
  for (int i = A_MD4; i <= A_LAST; ++i) if (wide_equal(id, names[i])) { found = i; break; }
  if (found == A_ECDSA || found == A_ECDH) curve = -1;      /* (the generic providers: the curve comes from BCRYPT_ECC_CURVE_NAME) */
  if (!found && wide_equal(id, L"RSA_SIGN")) found = A_RSA;
  static const WCHAR *const curve_suffix[3] = {L"_P256", L"_P384", L"_P521"};
  for (int c = 0; c < 3 && !found; ++c) {
    WCHAR ecdsa[16], ecdh[16];
    int n = 0;
    for (const WCHAR *t = L"ECDSA"; *t; ++t) ecdsa[n++] = *t;
    for (const WCHAR *t = curve_suffix[c]; *t; ++t) ecdsa[n++] = *t;
    ecdsa[n] = 0;
    n = 0;
    for (const WCHAR *t = L"ECDH"; *t; ++t) ecdh[n++] = *t;
    for (const WCHAR *t = curve_suffix[c]; *t; ++t) ecdh[n++] = *t;
    ecdh[n] = 0;
    if (wide_equal(id, ecdsa)) { found = A_ECDSA; curve = c; }
    else if (wide_equal(id, ecdh)) { found = A_ECDH; curve = c; }
  }
  if (!found) return ST_NOT_FOUND;
  if ((flags & BCRYPT_ALG_HANDLE_HMAC_FLAG) && !is_plain_hash(found)) return ST_INVALID_PARAMETER;
  Alg *a = alloc(sizeof(Alg));
  if (!a) return ST_NO_MEMORY;
  a->magic = MAGIC_ALG;
  a->id = found;
  a->curve = curve;
  a->mode = M_CBC;
  a->message_block = is_block_cipher(found) ? 1 : 16;
  a->hmac = (flags & BCRYPT_ALG_HANDLE_HMAC_FLAG) != 0;
  a->multi = (flags & BCRYPT_MULTI_FLAG_) != 0;
  *out = a;
  return ST_SUCCESS;
}

EXPORT NTSTATUS WINAPI BCryptCloseAlgorithmProvider(BCRYPT_ALG_HANDLE h, ULONG flags) {
  (void)flags;
  Alg *a = alg_of(h);
  if (!a || a->pseudo) return ST_INVALID_HANDLE;      /* (a pseudo-handle is not opened, so it is not closed either) */
  a->magic = 0;
  release(a);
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
  return mode == M_ECB ? BCRYPT_CHAIN_MODE_ECB : mode == M_CFB ? BCRYPT_CHAIN_MODE_CFB : mode == M_GCM ? BCRYPT_CHAIN_MODE_GCM : mode == M_CCM ? BCRYPT_CHAIN_MODE_CCM
                                                                                                                                     : BCRYPT_CHAIN_MODE_CBC;
}
static int mode_by_name(const WCHAR *name) {
  if (wide_equal(name, BCRYPT_CHAIN_MODE_ECB)) return M_ECB;
  if (wide_equal(name, BCRYPT_CHAIN_MODE_CBC)) return M_CBC;
  if (wide_equal(name, BCRYPT_CHAIN_MODE_CFB)) return M_CFB;
  if (wide_equal(name, BCRYPT_CHAIN_MODE_GCM)) return M_GCM;
  if (wide_equal(name, BCRYPT_CHAIN_MODE_CCM)) return M_CCM;
  return -1;
}

EXPORT NTSTATUS WINAPI BCryptGetProperty(BCRYPT_HANDLE handle, LPCWSTR property, PUCHAR out, ULONG capacity, ULONG *result, ULONG flags) {
  (void)flags;
  if (!handle) return ST_INVALID_HANDLE;
  if (!property || !result) return ST_INVALID_PARAMETER;
  Alg *alg = alg_of(handle);
  Key *key = alg ? 0 : key_of(handle);
  Hash *hash = alg || key ? 0 : hash_of(handle);
  Secret *secret = (Secret *)handle;
  if (!alg && !key && !hash) {
    if ((ULONG_PTR)handle < 0x10000 || secret->magic != MAGIC_SECRET) return ST_INVALID_HANDLE;
    if (wide_equal(property, BCRYPT_ALGORITHM_NAME)) return secret->alg == A_DH ? give(L"DH", 6, out, capacity, result) : give(L"ECDH", 10, out, capacity, result);
    return ST_NOT_SUPPORTED;
  }
  Alg *a = alg ? alg : key ? key->alg : hash->alg;
  if (wide_equal(property, BCRYPT_ALGORITHM_NAME)) {
    const WCHAR *n = names[a->id];
    WCHAR text[16];
    DWORD len = 0;
    for (; n[len]; ++len) text[len] = n[len];
    const int curve = key && key->kind == KEY_EC ? key->curve : a->curve;
    if ((a->id == A_ECDSA || a->id == A_ECDH) && curve >= 0 && curve != CURVE_25519 && !(alg && a->curve < 0)) {
      const WCHAR *s = curve == 0 ? L"_P256" : curve == 1 ? L"_P384" : L"_P521";
      for (int i = 0; s[i]; ++i) text[len++] = s[i];
    }
    text[len] = 0;
    return give(text, (len + 1) * 2, out, capacity, result);
  }
  if (wide_equal(property, BCRYPT_OBJECT_LENGTH)) {
    if (a->id == A_RNG) return ST_NOT_SUPPORTED;      /* (a random number generator has no objects) */
    return give_dword(a->id == A_AES ? 0x200 : 0x100, out, capacity, result);
  }
  if (wide_equal(property, BCRYPT_MULTI_OBJECT_LENGTH)) {
    /* a multi-hash object's size: the object, and each hash in it */
    if (!hash_length(a->id)) return ST_NOT_SUPPORTED;
    BCRYPT_MULTI_OBJECT_LENGTH_STRUCT m = {0x100, 0x100};
    return give(&m, sizeof m, out, capacity, result);
  }
  if (wide_equal(property, BCRYPT_HASH_LENGTH)) { if (!hash_length(a->id)) return ST_NOT_SUPPORTED; return give_dword(hash_length(a->id), out, capacity, result); }
  if (wide_equal(property, BCRYPT_HASH_BLOCK_LENGTH)) { if (!hash_length(a->id)) return ST_NOT_SUPPORTED; return give_dword(hash_block(a->id), out, capacity, result); }
  if (wide_equal(property, L"IsKeyedHash")) return give_dword(a->hmac || is_mac(a->id), out, capacity, result);
  /* RC4, a stream cipher, works a byte at a time: its block is 1 and its chaining mode BCRYPT_CHAIN_MODE_NA */
  if (wide_equal(property, BCRYPT_BLOCK_LENGTH)) {
    if (a->id == A_RC4) return give_dword(1, out, capacity, result);
    if (!is_block_cipher(a->id)) return ST_NOT_SUPPORTED;
    return give_dword(cipher_block(a->id), out, capacity, result);
  }
  if (wide_equal(property, BCRYPT_CHAINING_MODE)) {
    if (a->id == A_RC4) {
      WCHAR name[32];
      xmemset(name, 0, sizeof name);
      xmemcpy(name, BCRYPT_CHAIN_MODE_NA, sizeof BCRYPT_CHAIN_MODE_NA);
      return give(name, sizeof name, out, capacity, result);
    }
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
  if (wide_equal(property, BCRYPT_KEY_STRENGTH) && key && key->kind == KEY_EC && key->curve >= 0) return give_dword(curve_strength(key->curve), out, capacity, result);
  if (wide_equal(property, BCRYPT_KEY_LENGTH) || wide_equal(property, BCRYPT_KEY_STRENGTH)) {
    if (key && key->kind == KEY_SYMMETRIC) return give_dword(key->secret_size * 8, out, capacity, result);
    if (key && key->kind == KEY_RSA) return give_dword(key->rsa_bits, out, capacity, result);
    if (key && (key->kind == KEY_DSA || key->kind == KEY_DH)) return give_dword(key->has_params ? key->p_size * 8 : key->ffc_bits, out, capacity, result);
    if (key && key->kind == KEY_EC && key->curve >= 0) return give_dword(curve_bits(key->curve), out, capacity, result);
    if ((a->id == A_ECDSA || a->id == A_ECDH) && a->curve >= 0) return give_dword(curve_bits(a->curve), out, capacity, result);
    if (a->id == A_AES) return give_dword(256, out, capacity, result);
    return ST_NOT_SUPPORTED;
  }
  if (wide_equal(property, BCRYPT_KEY_LENGTHS)) {
    BCRYPT_KEY_LENGTHS_STRUCT s;
    if (a->id == A_AES || is_mac(a->id)) { s.dwMinLength = 128; s.dwMaxLength = 256; s.dwIncrement = 64; }
    else if (a->id == A_RC4) { s.dwMinLength = 40; s.dwMaxLength = 2048; s.dwIncrement = 8; }
    else if (fixed_key(a->id)) { s.dwMinLength = s.dwMaxLength = des_key_bytes(a->id) * 8; s.dwIncrement = 0; }
    else if (a->id == A_RC2) { s.dwMinLength = RC2_MIN_BYTES * 8; s.dwMaxLength = RC2_MAX_BYTES * 8; s.dwIncrement = 8; }
    else if ((a->id == A_ECDSA || a->id == A_ECDH) && a->curve >= 0) { s.dwMinLength = s.dwMaxLength = curve_bits(a->curve); s.dwIncrement = 0; }
    else if (a->id == A_ECDSA || a->id == A_ECDH) { s.dwMinLength = 256; s.dwMaxLength = 521; s.dwIncrement = 0; }
    else if (a->id == A_RSA) { s.dwMinLength = 512; s.dwMaxLength = 16384; s.dwIncrement = 64; }
    else if (a->id == A_DSA) { s.dwMinLength = 512; s.dwMaxLength = 3072; s.dwIncrement = 64; }
    else if (a->id == A_DH) { s.dwMinLength = 512; s.dwMaxLength = 4096; s.dwIncrement = 64; }
    else if (is_kdf(a->id)) { s.dwMinLength = 0; s.dwMaxLength = 16384; s.dwIncrement = 8; }
    else return ST_NOT_SUPPORTED;
    return give(&s, sizeof s, out, capacity, result);
  }
  if (wide_equal(property, BCRYPT_AUTH_TAG_LENGTH)) {
    /* a provider's, in an authenticated mode (Windows answers no key, and no other mode) */
    BCRYPT_AUTH_TAG_LENGTHS_STRUCT s;
    if (!alg || a->id != A_AES || (a->mode != M_GCM && a->mode != M_CCM)) return ST_NOT_SUPPORTED;
    if (a->mode == M_GCM) { s.dwMinLength = 12; s.dwMaxLength = 16; s.dwIncrement = 1; }
    else { s.dwMinLength = 4; s.dwMaxLength = 16; s.dwIncrement = 2; }
    return give(&s, sizeof s, out, capacity, result);
  }
  if (wide_equal(property, BCRYPT_SIGNATURE_LENGTH)) {
    if (key && key->kind == KEY_EC && a->id == A_ECDSA && key->curve >= 0) return give_dword(2 * field_size(key->curve), out, capacity, result);
    if (a->id == A_ECDSA && a->curve >= 0) return give_dword(2 * field_size(a->curve), out, capacity, result);
    if (key && key->kind == KEY_RSA) return give_dword((key->rsa_bits + 7) / 8, out, capacity, result);
    if (key && key->kind == KEY_DSA) return give_dword(key->has_params ? 2 * key->q_size : key->ffc_bits > 1024 ? 64 : 40, out, capacity, result);
    return ST_NOT_SUPPORTED;
  }
  if (wide_equal(property, BCRYPT_DH_PARAMETERS) || wide_equal(property, BCRYPT_DSA_PARAMETERS)) {
    const int kind = wide_equal(property, BCRYPT_DH_PARAMETERS) ? KEY_DH : KEY_DSA;
    if (!key) return a->id == (kind == KEY_DH ? A_DH : A_DSA) ? ST_INVALID_HANDLE : ST_NOT_SUPPORTED;
    if (key->kind != kind) return ST_NOT_SUPPORTED;
    return ffc_get_parameters(key, out, capacity, result);
  }
  if (wide_equal(property, BCRYPT_ECC_CURVE_NAME_LIST)) {
    /* every name the provider takes: a BCRYPT_ECC_CURVE_NAMES, then its array of pointers, then the names (one buffer: the pointers point into it) */
    if (a->id != A_ECDSA && a->id != A_ECDH) return ST_NOT_SUPPORTED;
    const DWORD total = sizeof kCurveNames / sizeof kCurveNames[0];
    DWORD count = 0, chars = 0;
    for (DWORD i = 0; i < total; ++i) {
      if (kCurveNames[i].curve == CURVE_25519 && a->id != A_ECDH) continue;
      ++count;
      chars += wide_size(kCurveNames[i].name) / 2;
    }
    const ULONG need = sizeof(BCRYPT_ECC_CURVE_NAMES) + count * sizeof(LPWSTR) + chars * 2;
    *result = need;
    if (!out) return ST_SUCCESS;
    if (capacity < need) return ST_BUFFER_TOO_SMALL;
    BCRYPT_ECC_CURVE_NAMES head;
    head.dwEccCurveNames = count;
    head.pEccCurveNames = (LPWSTR *)(out + sizeof head);
    xmemcpy(out, &head, sizeof head);
    WCHAR *text = (WCHAR *)(out + sizeof head + count * sizeof(LPWSTR));
    DWORD n = 0;
    for (DWORD i = 0; i < total; ++i) {
      if (kCurveNames[i].curve == CURVE_25519 && a->id != A_ECDH) continue;
      LPWSTR at = text;
      xmemcpy(out + sizeof head + n * sizeof(LPWSTR), &at, sizeof at);
      const DWORD size = wide_size(kCurveNames[i].name);
      xmemcpy(text, kCurveNames[i].name, size);
      text += size / 2;
      ++n;
    }
    return ST_SUCCESS;
  }
  if (wide_equal(property, BCRYPT_ECC_CURVE_NAME)) {
    const int curve = key && key->kind == KEY_EC ? key->curve : a->curve;
    if ((a->id != A_ECDSA && a->id != A_ECDH) || curve < 0) return ST_NOT_SUPPORTED;
    const WCHAR *n = curve_name(curve);
    return give(n, wide_size(n), out, capacity, result);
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
  Hash *hash = alg || key ? 0 : hash_of(handle);
  if (hash) {
    /* AES-GMAC's nonce: 12 bytes (GCM's), on the hash object, for this and the later hashes it makes */
    if (!wide_equal(property, BCRYPT_INITIALIZATION_VECTOR) || hash->alg->id != A_AES_GMAC) return ST_NOT_SUPPORTED;
    if (size != sizeof hash->iv) return ST_INVALID_PARAMETER;
    xmemcpy(hash->iv, input, sizeof hash->iv);
    hash->has_iv = TRUE;
    return ST_SUCCESS;
  }
  if (!alg && !key) return ST_INVALID_HANDLE;
  Alg *a = alg ? alg : key->alg;
  if (wide_equal(property, BCRYPT_CHAINING_MODE)) {
    if (a->id == A_RC4 && input) {      /* (the one mode a stream cipher has) */
      if (a->pseudo) return ST_ACCESS_DENIED_;
      return wide_equal((const WCHAR *)input, BCRYPT_CHAIN_MODE_NA) ? ST_SUCCESS : ST_NOT_SUPPORTED;
    }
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
    if (m < 0 || ((m == M_GCM || m == M_CCM) && a->id != A_AES)) return ST_NOT_SUPPORTED;
    if (key) key->mode = m; else a->mode = m;
    return ST_SUCCESS;
  }
  if (wide_equal(property, BCRYPT_ECC_CURVE_NAME)) {
    /* the generic providers' curve, by any of its names; Curve25519 for ECDH only (it has no ECDSA: Windows answers STATUS_NOT_SUPPORTED).
     * Not here: the curves whose order is longer than their field (secP160r1, secP160r2, secP224k1), the WTLS, NUMS and WAPI curves, and
     * explicit curves (BCRYPT_ECC_PARAMETERS) - Windows' generic providers have those too, and here they answer STATUS_NOT_SUPPORTED. */
    if (key || (a->id != A_ECDSA && a->id != A_ECDH)) return ST_NOT_SUPPORTED;
    if (a->pseudo) return ST_ACCESS_DENIED_;
    if (!input || size < 2) return ST_INVALID_PARAMETER;
    WCHAR text[32];
    DWORD n = 0;
    const WCHAR *given = (const WCHAR *)input;
    while (n < 31 && n < size / 2 && given[n]) { text[n] = given[n]; ++n; }
    text[n] = 0;
    for (DWORD i = 0; i < sizeof kCurveNames / sizeof kCurveNames[0]; ++i) {
      if (!wide_equal(text, kCurveNames[i].name)) continue;
      if (kCurveNames[i].curve == CURVE_25519 && a->id != A_ECDH) return ST_NOT_SUPPORTED;
      a->curve = kCurveNames[i].curve;
      return ST_SUCCESS;
    }
    return ST_NOT_SUPPORTED;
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
  if (wide_equal(property, BCRYPT_INITIALIZATION_VECTOR)) {
    /* a key's chaining value, which the next call without an IV starts from; setting it again restarts the chain (a block cipher's key only, of
     * exactly one block) */
    if (!key || key->kind != KEY_SYMMETRIC || !is_block_cipher(a->id)) return ST_NOT_SUPPORTED;
    if (!input || size != cipher_block(a->id)) return ST_INVALID_PARAMETER;
    xmemcpy(key->vector, input, size);
    return ST_SUCCESS;
  }
  if (wide_equal(property, L"MessageBlockLength")) {
    if (size != 4 || !is_block_cipher(a->id)) return ST_INVALID_PARAMETER;
    DWORD v = *(DWORD *)input;
    if (v != 1 && v != cipher_block(a->id)) return ST_INVALID_PARAMETER;
    if (key) key->message_block = v; else a->message_block = v;
    return ST_SUCCESS;
  }
  if (wide_equal(property, BCRYPT_DH_PARAMETERS) || wide_equal(property, BCRYPT_DSA_PARAMETERS)) {
    const int kind = wide_equal(property, BCRYPT_DH_PARAMETERS) ? KEY_DH : KEY_DSA;
    if (!key || key->kind != kind) return ST_NOT_SUPPORTED;
    return ffc_set_parameters(key, input, size);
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

/* AES-GMAC: GCM with the message as its AAD and no data, the tag its value. The message goes to the kernel in pieces of whole blocks. */
static NTSTATUS gmac(const BYTE *key, DWORD key_size, const BYTE iv[12], const BYTE *data, ULONG64 size, BYTE *out) {
  static const BYTE nothing = 0;
  BYTE state[16];
  xmemset(state, 0, sizeof state);
  ULONG64 done = 0;
  do {
    const ULONG64 piece = size - done > (16u << 20) ? (16u << 20) : size - done;
    const BOOL last = done + piece == size;
    ULONG64 w[14] = {OP_GCM_STEP, 1, P(key), key_size, P(iv), P(data ? data + done : &nothing), piece, P(&nothing), 0, P(&nothing), P(state), P(out),
                     done, last ? 1 | (16 << 8) : 0};
    NTSTATUS s = NtTcosCrypto(w);
    if (s < 0) return s;
    done += piece;
  } while (done < size);
  return ST_SUCCESS;
}

/* A hash, HMAC or MAC of a whole message. `iv` is AES-GMAC's nonce (0: not set). */
static NTSTATUS hash_buffer(int id, const BYTE *key, DWORD key_size, BOOL hmac, const BYTE *data, ULONG64 size, BYTE *out, const BYTE *iv) {
  static const BYTE nothing = 0;
  if (id == A_AES_GMAC) {
    if (!iv) return ST_INVALID_PARAMETER;      /* (no nonce was set) */
    return gmac(key, key_size, iv, data, size, out);
  }
  if (id == A_AES_CMAC) return call(OP_HASH, K_AES_CMAC, 0, P(data ? data : &nothing), size, P(key), key_size, P(out), 0, 0, 0, 0);
  int k = kernel_hash_of(id);
  if (k < 0) return ST_NOT_SUPPORTED;
  return call(OP_HASH, k, hmac ? 1 : 0, P(data ? data : &nothing), size, P(key ? key : &nothing), key_size, P(out), 0, 0, 0, 0);
}
static BOOL aes_key_size(ULONG size) { return size == 16 || size == 24 || size == 32; }

/* A new hash object (with its own copy of the secret of HMAC, AES-CMAC and AES-GMAC) */
static Hash *hash_new(Alg *a, const BYTE *secret, ULONG secret_size) {
  Hash *x = alloc(sizeof(Hash));
  if (!x) return 0;
  x->magic = MAGIC_HASH;
  x->alg = a;
  if (a->hmac || is_mac(a->id)) {
    x->key = alloc(secret_size ? secret_size : 1);
    if (!x->key) { release(x); return 0; }
    if (secret_size) xmemcpy(x->key, secret, secret_size);
    x->key_size = secret_size;
  }
  return x;
}

EXPORT NTSTATUS WINAPI BCryptCreateHash(BCRYPT_ALG_HANDLE h, BCRYPT_HASH_HANDLE *out, PUCHAR object, ULONG object_size, PUCHAR secret, ULONG secret_size, ULONG flags) {
  (void)object;
  (void)object_size;
  Alg *a = alg_of(h);
  if (!a) return ST_INVALID_HANDLE;
  if (!out || (flags & ~(ULONG)BCRYPT_HASH_REUSABLE_FLAG) || (!secret && secret_size)) return ST_INVALID_PARAMETER;
  if (!hash_length(a->id)) return ST_NOT_SUPPORTED;
  if (secret_size && !a->hmac && !is_mac(a->id)) return ST_INVALID_PARAMETER;
  if (is_mac(a->id) && !aes_key_size(secret_size)) return ST_INVALID_PARAMETER;      /* (an AES key) */
  Hash *x = hash_new(a, secret, secret_size);
  if (!x) return ST_NO_MEMORY;
  *out = x;
  return ST_SUCCESS;
}

/* BCryptCreateMultiHash: n hashes of one algorithm in one object (the provider must be opened with BCRYPT_MULTI_FLAG), each with the same secret,
 * used through BCryptProcessMultiOperations */
EXPORT NTSTATUS WINAPI BCryptCreateMultiHash(BCRYPT_ALG_HANDLE h, BCRYPT_HASH_HANDLE *out, ULONG count, PUCHAR object, ULONG object_size, PUCHAR secret,
                                             ULONG secret_size, ULONG flags) {
  (void)object;
  (void)object_size;
  Alg *a = alg_of(h);
  if (!a) return ST_INVALID_HANDLE;
  if (!out || !count || (flags & ~(ULONG)BCRYPT_HASH_REUSABLE_FLAG) || (!secret && secret_size)) return ST_INVALID_PARAMETER;
  if (!hash_length(a->id)) return ST_NOT_SUPPORTED;
  if (!a->multi) return ST_INVALID_PARAMETER;
  if (secret_size && !a->hmac && !is_mac(a->id)) return ST_INVALID_PARAMETER;
  if (is_mac(a->id) && !aes_key_size(secret_size)) return ST_INVALID_PARAMETER;
  if (count > 0x100000) return ST_NO_MEMORY;
  Hash *x = hash_new(a, 0, 0);
  if (!x) return ST_NO_MEMORY;
  x->part = alloc((ULONG64)count * sizeof *x->part);
  if (!x->part) { BCryptDestroyHash(x); return ST_NO_MEMORY; }
  for (ULONG i = 0; i < count; ++i) {
    x->part[i] = hash_new(a, secret, secret_size);
    if (!x->part[i]) { x->parts = i; BCryptDestroyHash(x); return ST_NO_MEMORY; }
  }
  x->parts = count;
  *out = x;
  return ST_SUCCESS;
}

/* BCryptProcessMultiOperations: the operations on a multi-hash object's hashes, in order (BCRYPT_MULTI_HASH_OPERATION: hash data, or finish into
 * a buffer of the hash's length). The first that fails ends the call with its status. */
EXPORT NTSTATUS WINAPI BCryptProcessMultiOperations(BCRYPT_HANDLE h, BCRYPT_MULTI_OPERATION_TYPE type, PVOID operations, ULONG size, ULONG flags) {
  Hash *x = hash_of(h);
  if (!x) return ST_INVALID_HANDLE;
  if (!x->parts || type != BCRYPT_OPERATION_TYPE_HASH || flags || !operations || !size || size % sizeof(BCRYPT_MULTI_HASH_OPERATION)) return ST_INVALID_PARAMETER;
  const BCRYPT_MULTI_HASH_OPERATION *op = operations;
  const ULONG n = size / sizeof *op;
  for (ULONG i = 0; i < n; ++i) if (op[i].iHash >= x->parts) return ST_INVALID_PARAMETER;
  for (ULONG i = 0; i < n; ++i) {
    NTSTATUS s;
    if (op[i].hashOperation == BCRYPT_HASH_OPERATION_HASH_DATA) s = BCryptHashData(x->part[op[i].iHash], op[i].pbBuffer, op[i].cbBuffer, 0);
    else if (op[i].hashOperation == BCRYPT_HASH_OPERATION_FINISH_HASH) s = BCryptFinishHash(x->part[op[i].iHash], op[i].pbBuffer, op[i].cbBuffer, 0);
    else s = ST_INVALID_PARAMETER;
    if (s < 0) return s;
  }
  return ST_SUCCESS;
}

EXPORT NTSTATUS WINAPI BCryptHashData(BCRYPT_HASH_HANDLE h, PUCHAR input, ULONG size, ULONG flags) {
  Hash *x = hash_of(h);
  if (!x || x->spent) return ST_INVALID_HANDLE;
  if (x->parts) return ST_INVALID_PARAMETER;      /* (a multi-hash object: BCryptProcessMultiOperations) */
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
  if (!x || x->spent) return ST_INVALID_HANDLE;
  if (x->parts) return ST_INVALID_PARAMETER;
  if (flags || !out || size != hash_length(x->alg->id)) return ST_INVALID_PARAMETER;
  NTSTATUS s = hash_buffer(x->alg->id, x->key, x->key_size, x->alg->hmac, x->data, x->size, out, x->has_iv ? x->iv : 0);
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
  c->parts = 0;
  c->part = 0;
  if (x->parts) {      /* (a multi-hash object: each of its hashes too) */
    c->part = alloc((ULONG64)x->parts * sizeof *c->part);
    if (!c->part) { BCryptDestroyHash(c); return ST_NO_MEMORY; }
    for (ULONG i = 0; i < x->parts; ++i) {
      NTSTATUS st = BCryptDuplicateHash(x->part[i], (BCRYPT_HASH_HANDLE *)&c->part[i], 0, 0, 0);
      if (st < 0) { BCryptDestroyHash(c); return st; }
      c->parts = i + 1;
    }
  }
  *out = c;
  return ST_SUCCESS;
}

EXPORT NTSTATUS WINAPI BCryptDestroyHash(BCRYPT_HASH_HANDLE h) {
  Hash *x = hash_of(h);
  if (!x) return ST_INVALID_PARAMETER;      /* (Windows' answer for a handle that is no hash, NULL included) */
  x->magic = 0;
  for (ULONG i = 0; i < x->parts; ++i) BCryptDestroyHash(x->part[i]);
  release(x->part);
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
  if (is_mac(a->id) ? !aes_key_size(secret_size) : secret_size && !a->hmac) return ST_INVALID_PARAMETER;
  return hash_buffer(a->id, secret, secret_size, a->hmac, input, size, out, 0);      /* (AES-GMAC has no nonce here: it needs a hash object) */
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
    case A_AES:
      if (size > 32) size = 32;      /* (a longer secret gives a key of the largest length, from its first 32 bytes, as on Windows) */
      if (size != 16 && size != 24 && size != 32) return ST_INVALID_PARAMETER;
      break;
    case A_RC4: if (size < 5 || size > 64) return ST_INVALID_PARAMETER; break;
    case A_DES: case A_3DES: case A_3DES_112: case A_DESX: if (size != des_key_bytes(a->id)) return ST_INVALID_PARAMETER; break;
    case A_RC2: if (size < RC2_MIN_BYTES || size > RC2_MAX_BYTES) return ST_INVALID_PARAMETER; break;
    default: if (is_kdf(a->id)) break;
      if (!(a->hmac && hash_length(a->id))) return ST_NOT_SUPPORTED;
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
  wipe_and_release(k->ffc, k->ffc_size);
  wipe_and_release(k->ccm, k->ccm_capacity);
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
  c->ffc = k->ffc ? alloc(k->ffc_size) : 0;
  if (!c->secret || !c->salt || (k->rsa && !c->rsa) || (k->ffc && !c->ffc)) {
    release(c->secret); release(c->salt); release(c->rsa); release(c->ffc); release(c);
    return ST_NO_MEMORY;
  }
  if (k->ffc) xmemcpy(c->ffc, k->ffc, k->ffc_size);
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
/* 'ECS1'/'ECS2' (P-256 public, private), 'ECS3'/'ECS4' (P-384), 'ECS5'/'ECS6' (P-521); 'ECK1' ... for ECDH */
#define MAGIC_ECDSA_PUB(c) (0x31534345u + ((DWORD)(2 * (c)) << 24))
#define MAGIC_ECDSA_PRIV(c) (0x32534345u + ((DWORD)(2 * (c)) << 24))
#define MAGIC_ECDH_PUB(c) (0x314b4345u + ((DWORD)(2 * (c)) << 24))
#define MAGIC_ECDH_PRIV(c) (0x324b4345u + ((DWORD)(2 * (c)) << 24))
#define MAGIC_RSA_PUB 0x31415352u


static NTSTATUS key_from_secret(Alg *a, const BYTE *secret, DWORD size, Key **out) { return new_symmetric(a, secret, size, out); }
static NTSTATUS aes_key_wrap(Key *kek, const BYTE *in, ULONG size, BYTE *out);
static NTSTATUS aes_key_unwrap(Key *kek, const BYTE *in, ULONG size, BYTE *out);

EXPORT NTSTATUS WINAPI BCryptImportKey(BCRYPT_ALG_HANDLE h, BCRYPT_KEY_HANDLE import_key, LPCWSTR type, BCRYPT_KEY_HANDLE *out, PUCHAR object, ULONG object_size, PUCHAR input,
                                       ULONG size, ULONG flags) {
  (void)object;
  (void)object_size;
  Alg *a = alg_of(h);
  if (!a) return ST_INVALID_HANDLE;
  if (!type || !out || !input || flags) return ST_INVALID_PARAMETER;
  if (wide_equal(type, BCRYPT_AES_WRAP_KEY_BLOB)) {
    /* the key's bytes wrapped by import_key, an AES key (RFC 3394): eight bytes longer than the key */
    Key *kek = key_of(import_key);
    if (!kek) return ST_INVALID_HANDLE;
    if (kek->kind != KEY_SYMMETRIC || kek->alg->id != A_AES) return ST_INVALID_PARAMETER;
    if (size < 24 || size % 8) return ST_INVALID_PARAMETER;
    BYTE *plain = alloc(size);
    if (!plain) return ST_NO_MEMORY;
    NTSTATUS s = aes_key_unwrap(kek, input, size, plain);
    Key *k = 0;
    if (s >= 0) s = key_from_secret(a, plain, size - 8, &k);
    wipe_and_release(plain, size);
    if (s >= 0) *out = k;
    return s;
  }
  if (import_key) return ST_NOT_SUPPORTED;      /* (no other blob is wrapped) */
  const BOOL opaque = wide_equal(type, BCRYPT_OPAQUE_KEY_BLOB);
  if (!opaque && !wide_equal(type, BCRYPT_KEY_DATA_BLOB)) return ST_NOT_SUPPORTED;
  BCRYPT_KEY_DATA_BLOB_HEADER *hd = (BCRYPT_KEY_DATA_BLOB_HEADER *)input;
  if (size < sizeof *hd || hd->dwMagic != (opaque ? MAGIC_OPAQUE_KEY : BCRYPT_KEY_DATA_BLOB_MAGIC) || hd->dwVersion != 1 || hd->cbKeyData > size - sizeof *hd)
    return ST_INVALID_PARAMETER;
  Key *k;
  NTSTATUS s = key_from_secret(a, input + sizeof *hd, hd->cbKeyData, &k);
  if (s >= 0) *out = k;
  return s;
}

/* The curve of an ECC blob's magic for the algorithm (-1 if it is not one of its blobs): a named curve's provider takes its own curve's, a generic
 * provider any curve's. */
static int ec_blob_curve(Alg *a, DWORD magic, BOOL private_blob) {
  /* a generic blob is of the provider's curve (Curve25519 has only these) */
  if (a->curve >= 0 && magic == (a->id == A_ECDH ? (private_blob ? MAGIC_ECDH_PRIV_GENERIC : MAGIC_ECDH_PUB_GENERIC)
                                                  : (private_blob ? MAGIC_ECDSA_PRIV_GENERIC : MAGIC_ECDSA_PUB_GENERIC)))
    return a->curve;
  /* and Windows takes a Curve25519 private blob as a public one: its leading u is read (Wine's test_ECDH imports an exported private blob so) */
  if (!private_blob && a->id == A_ECDH && a->curve == CURVE_25519 && magic == MAGIC_ECDH_PRIV_GENERIC) return a->curve;
  for (int c = 0; c < 3; ++c) {
    if (a->curve >= 0 && c != a->curve) continue;
    const DWORD want = a->id == A_ECDSA ? (private_blob ? MAGIC_ECDSA_PRIV(c) : MAGIC_ECDSA_PUB(c)) : (private_blob ? MAGIC_ECDH_PRIV(c) : MAGIC_ECDH_PUB(c));
    if (magic == want) return c;
  }
  return -1;
}

static NTSTATUS import_ec(Alg *a, const BYTE *input, ULONG size, BOOL private_blob, Key **out) {
  BCRYPT_ECCKEY_BLOB *hd = (BCRYPT_ECCKEY_BLOB *)input;
  if (size < sizeof *hd) return ST_INVALID_PARAMETER;
  const int curve = ec_blob_curve(a, hd->dwMagic, private_blob);
  if (curve < 0) return ST_INVALID_PARAMETER;
  DWORD fs = field_size(curve);
  if (hd->cbKey != fs) return ST_INVALID_PARAMETER;
  ULONG need = sizeof *hd + 2 * fs + (private_blob ? fs : 0);
  if (size < need) return ST_INVALID_PARAMETER;
  Key *k = alloc(sizeof(Key));
  if (!k) return ST_NO_MEMORY;
  k->magic = MAGIC_KEY;
  k->alg = a;
  k->kind = KEY_EC;
  k->curve = curve;
  k->pub[0] = 4;
  xmemcpy(k->pub + 1, input + sizeof *hd, 2 * fs);
  if (private_blob) { xmemcpy(k->priv, input + sizeof *hd + 2 * fs, fs); k->has_priv = TRUE; }
  k->finalized = TRUE;
  /* The point must be on the curve: an ECDH with the scalar 1 rejects points that are not (every u is a Curve25519 point; it has no y, and the
   * blob's second half is not read but kept as zeros). A private key's scalar must give its point. */
  BYTE one[66], shared[66];
  xmemset(one, 0, sizeof one);
  one[fs - 1] = 1;
  if (curve == CURVE_25519) {
    xmemset(k->pub + 1 + fs, 0, fs);
  } else if (call(OP_EC, 3, curve, P(one), fs, P(k->pub), 1 + 2 * fs, 0, 0, P(shared), 0, 0) < 0) {
    key_free(k);
    return ST_INVALID_PARAMETER;
  }
  if (private_blob) {
    BYTE derived[133];
    if (call(OP_EC, 2, curve, P(k->priv), fs, 0, 0, 0, 0, P(derived), 0, 0) < 0) { key_free(k); return ST_INVALID_PARAMETER; }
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

/* ----------------------------------------------------------------------------------------------------------------------------- DSA and Diffie-Hellman */

/* DSA and DH keys keep their numbers big-endian in one heap block, p | q | g | y | x: q is DSA's alone, x a private key's (q's size for DSA,
 * p's for DH). DSA keys of 512 to 1024 bits are FIPS 186-2 keys (SHA-1, a 160-bit q: the V1 blobs); 2048 and 3072-bit keys are FIPS 186-3
 * keys (SHA-256, a 256-bit q: the V2 blobs). The arithmetic and the domain generation are the kernel's (operations 12 and 13). */
#define OP_DSA 12
#define OP_FFC_POW 13
#define CALG_DSS_SIGN_ 0x2200u
#define CALG_DH_EPHEM_ 0xaa02u
#define CALG_DH_SF_ 0xaa01u
#define CAPI_DSS1 0x31535344u      /* 'DSS1': CryptoAPI's DSS public key (DSSPUBKEY) */
#define CAPI_DSS2 0x32535344u      /* 'DSS2': its private key */
#define CAPI_DH2 0x32484400u       /* "\0DH2": CryptoAPI's DH private key, version 2 (DHPUBKEY): p, g, x */
#define CAPI_DH3 0x33484400u       /* "\0DH3": its public key, version 3 (DHPUBKEY_VER3): p, q, g, j, y */

static BYTE *ffc_p(Key *k) { return k->ffc; }
static BYTE *ffc_q(Key *k) { return k->ffc + k->p_size; }
static BYTE *ffc_g(Key *k) { return k->ffc + k->p_size + k->q_size; }
static BYTE *ffc_y(Key *k) { return k->ffc + 2 * k->p_size + k->q_size; }
static BYTE *ffc_x(Key *k) { return k->ffc + 3 * k->p_size + k->q_size; }
static DWORD rd32(const BYTE *p) { return p[0] | (DWORD)p[1] << 8 | (DWORD)p[2] << 16 | (DWORD)p[3] << 24; }
static void wr32(BYTE *p, DWORD v) { p[0] = (BYTE)v; p[1] = (BYTE)(v >> 8); p[2] = (BYTE)(v >> 16); p[3] = (BYTE)(v >> 24); }
static int bytes_equal(const BYTE *a, const BYTE *b, DWORD n) { BYTE d = 0; for (DWORD i = 0; i < n; ++i) d |= a[i] ^ b[i]; return d == 0; }
static int be_less(const BYTE *a, const BYTE *b, DWORD n) { for (DWORD i = 0; i < n; ++i) if (a[i] != b[i]) return a[i] < b[i]; return 0; }
static int be_zero(const BYTE *a, DWORD n) { BYTE d = 0; for (DWORD i = 0; i < n; ++i) d |= a[i]; return d == 0; }

/* the lengths GenerateKeyPair takes: DSA 512 to 1024 bits in steps of 64, 2048 and 3072; DH 512 to 4096 in steps of 64 */
static BOOL dsa_length_ok(ULONG bits) { return (bits >= 512 && bits <= 1024 && bits % 64 == 0) || bits == 2048 || bits == 3072; }
static BOOL dh_length_ok(ULONG bits) { return bits >= 512 && bits <= 4096 && bits % 64 == 0; }

static Key *ffc_key(Alg *a) {
  Key *k = alloc(sizeof(Key));
  if (!k) return 0;
  k->magic = MAGIC_KEY;
  k->alg = a;
  k->kind = a->id == A_DSA ? KEY_DSA : KEY_DH;
  xmemset(k->dsa_count, 0xff, 4);      /* (no seed and counter until a domain has them) */
  return k;
}

/* room for a domain with p_size and q_size bytes, zeroed */
static NTSTATUS ffc_room(Key *k, DWORD p_size, DWORD q_size) {
  wipe_and_release(k->ffc, k->ffc_size);
  k->p_size = p_size;
  k->q_size = q_size;
  k->ffc_size = 3 * p_size + q_size + (k->kind == KEY_DSA ? q_size : p_size);
  k->ffc = alloc(k->ffc_size);
  if (!k->ffc) { k->ffc_size = 0; return ST_NO_MEMORY; }
  return ST_SUCCESS;
}

/* 1 < v < p - 1 (p is odd, so p - 1 differs from it in the last byte only) */
static BOOL ffc_in_range(Key *k, const BYTE *v) {
  const DWORD n = k->p_size;
  BYTE last = (BYTE)(ffc_p(k)[n - 1] - 1);
  BOOL below = FALSE, decided = FALSE;
  for (DWORD i = 0; i < n && !decided; ++i) {
    const BYTE b = i == n - 1 ? last : ffc_p(k)[i];
    if (v[i] != b) { below = v[i] < b; decided = TRUE; }
  }
  return below && !(be_zero(v, n - 1) && v[n - 1] <= 1);
}

/* y = g^x mod p for the key's x */
static NTSTATUS ffc_public_from_private(Key *k, BYTE *y) {
  if (k->kind == KEY_DSA) {
    ULONG64 w[14] = {OP_DSA, 3, P(ffc_p(k)), k->p_size, P(ffc_q(k)), k->q_size, P(ffc_g(k)), P(ffc_x(k)), P(y), 0, 0, 0, 0, 0};
    return NtTcosCrypto(w);
  }
  return call(OP_FFC_POW, P(ffc_p(k)), k->p_size, P(ffc_g(k)), k->p_size, P(ffc_x(k)), k->p_size, P(y), 1, 0, 0, 0);
}

/* The checks of a domain and key that came from outside: p (and DSA's q) odd with no leading zero byte, g and y in range, a private key's
 * x in range and giving y. */
static NTSTATUS ffc_check(Key *k, BOOL check_y) {
  const BYTE *p = ffc_p(k);
  if (!(p[k->p_size - 1] & 1) || !p[0]) return ST_INVALID_PARAMETER;
  if (k->kind == KEY_DSA && (!(ffc_q(k)[k->q_size - 1] & 1) || !ffc_q(k)[0])) return ST_INVALID_PARAMETER;
  if (!ffc_in_range(k, ffc_g(k))) return ST_INVALID_PARAMETER;
  if (!check_y) return ST_SUCCESS;
  if (!ffc_in_range(k, ffc_y(k))) return ST_INVALID_PARAMETER;
  if (!k->has_priv) return ST_SUCCESS;
  if (k->kind == KEY_DSA ? be_zero(ffc_x(k), k->q_size) || !be_less(ffc_x(k), ffc_q(k), k->q_size) : !ffc_in_range(k, ffc_x(k))) return ST_INVALID_PARAMETER;
  BYTE *y = alloc(k->p_size);
  if (!y) return ST_NO_MEMORY;
  NTSTATUS s = ffc_public_from_private(k, y);
  if (s >= 0 && !bytes_equal(y, ffc_y(k), k->p_size)) s = ST_INVALID_PARAMETER;
  release(y);
  return s < 0 ? ST_INVALID_PARAMETER : ST_SUCCESS;
}

/* an imported key: checked, then finalized */
static NTSTATUS ffc_adopt(Key *k, BOOL priv, Key **out) {
  k->has_params = TRUE;
  k->has_priv = priv;
  k->ffc_bits = k->p_size * 8;
  NTSTATUS s = ffc_check(k, TRUE);
  if (s < 0) { key_free(k); return s; }
  k->finalized = TRUE;
  *out = k;
  return ST_SUCCESS;
}

/* A new DSA domain from the kernel: FIPS 186-2 up to 1024 bits, FIPS 186-3 with SHA-256 and a 256-bit q above. */
static NTSTATUS dsa_new_domain(Key *k, DWORD bits) {
  const BOOL v2 = bits > 1024;
  const DWORD qs = v2 ? 32 : 20;
  NTSTATUS s = ffc_room(k, bits / 8, qs);
  if (s < 0) return s;
  BYTE count[4];
  ULONG64 w[14] = {OP_DSA, 1, v2 ? 4 : 2, P(ffc_p(k)), k->p_size, P(ffc_q(k)), qs, P(ffc_g(k)), P(k->dsa_seed), qs, P(count), 0, 0, 0};
  s = NtTcosCrypto(w);
  if (s < 0) return s;
  for (int i = 0; i < 4; ++i) k->dsa_count[i] = count[3 - i];      /* (the blobs keep the counter big-endian) */
  k->dsa_seed_size = qs;
  k->dsa_v2 = v2;
  k->dsa_hash = v2 ? DSA_HASH_ALGORITHM_SHA256 : DSA_HASH_ALGORITHM_SHA1;
  k->dsa_standard = v2 ? DSA_FIPS186_3 : DSA_FIPS186_2;
  k->has_params = TRUE;
  return ST_SUCCESS;
}

/* The MODP groups of RFC 2409 (768 and 1024 bits: Oakley groups 1 and 2) and RFC 3526 (1536 to 4096 bits): safe primes with g = 2, the
 * parameters a DH key gets when it is finalized at one of these lengths without BCRYPT_DH_PARAMETERS (other lengths get a new FIPS 186
 * domain from the kernel). Hexadecimal, most significant digit first. */
static const struct { DWORD bits; const char *p; } modp_groups[] = {
    {768,
     "ffffffffffffffffc90fdaa22168c234c4c6628b80dc1cd129024e088a67cc74020bbea63b139b22514a08798e3404ddef9519b3cd3a431b302b0a6df25f1437"
     "4fe1356d6d51c245e485b576625e7ec6f44c42e9a63a3620ffffffffffffffff"},
    {1024,
     "ffffffffffffffffc90fdaa22168c234c4c6628b80dc1cd129024e088a67cc74020bbea63b139b22514a08798e3404ddef9519b3cd3a431b302b0a6df25f1437"
     "4fe1356d6d51c245e485b576625e7ec6f44c42e9a637ed6b0bff5cb6f406b7edee386bfb5a899fa5ae9f24117c4b1fe649286651ece65381ffffffffffffffff"},
    {1536,
     "ffffffffffffffffc90fdaa22168c234c4c6628b80dc1cd129024e088a67cc74020bbea63b139b22514a08798e3404ddef9519b3cd3a431b302b0a6df25f1437"
     "4fe1356d6d51c245e485b576625e7ec6f44c42e9a637ed6b0bff5cb6f406b7edee386bfb5a899fa5ae9f24117c4b1fe649286651ece45b3dc2007cb8a163bf05"
     "98da48361c55d39a69163fa8fd24cf5f83655d23dca3ad961c62f356208552bb9ed529077096966d670c354e4abc9804f1746c08ca237327ffffffffffffffff"},
    {2048,
     "ffffffffffffffffc90fdaa22168c234c4c6628b80dc1cd129024e088a67cc74020bbea63b139b22514a08798e3404ddef9519b3cd3a431b302b0a6df25f1437"
     "4fe1356d6d51c245e485b576625e7ec6f44c42e9a637ed6b0bff5cb6f406b7edee386bfb5a899fa5ae9f24117c4b1fe649286651ece45b3dc2007cb8a163bf05"
     "98da48361c55d39a69163fa8fd24cf5f83655d23dca3ad961c62f356208552bb9ed529077096966d670c354e4abc9804f1746c08ca18217c32905e462e36ce3b"
     "e39e772c180e86039b2783a2ec07a28fb5c55df06f4c52c9de2bcbf6955817183995497cea956ae515d2261898fa051015728e5a8aacaa68ffffffffffffffff"},
    {3072,
     "ffffffffffffffffc90fdaa22168c234c4c6628b80dc1cd129024e088a67cc74020bbea63b139b22514a08798e3404ddef9519b3cd3a431b302b0a6df25f1437"
     "4fe1356d6d51c245e485b576625e7ec6f44c42e9a637ed6b0bff5cb6f406b7edee386bfb5a899fa5ae9f24117c4b1fe649286651ece45b3dc2007cb8a163bf05"
     "98da48361c55d39a69163fa8fd24cf5f83655d23dca3ad961c62f356208552bb9ed529077096966d670c354e4abc9804f1746c08ca18217c32905e462e36ce3b"
     "e39e772c180e86039b2783a2ec07a28fb5c55df06f4c52c9de2bcbf6955817183995497cea956ae515d2261898fa051015728e5a8aaac42dad33170d04507a33"
     "a85521abdf1cba64ecfb850458dbef0a8aea71575d060c7db3970f85a6e1e4c7abf5ae8cdb0933d71e8c94e04a25619dcee3d2261ad2ee6bf12ffa06d98a0864"
     "d87602733ec86a64521f2b18177b200cbbe117577a615d6c770988c0bad946e208e24fa074e5ab3143db5bfce0fd108e4b82d120a93ad2caffffffffffffffff"},
    {4096,
     "ffffffffffffffffc90fdaa22168c234c4c6628b80dc1cd129024e088a67cc74020bbea63b139b22514a08798e3404ddef9519b3cd3a431b302b0a6df25f1437"
     "4fe1356d6d51c245e485b576625e7ec6f44c42e9a637ed6b0bff5cb6f406b7edee386bfb5a899fa5ae9f24117c4b1fe649286651ece45b3dc2007cb8a163bf05"
     "98da48361c55d39a69163fa8fd24cf5f83655d23dca3ad961c62f356208552bb9ed529077096966d670c354e4abc9804f1746c08ca18217c32905e462e36ce3b"
     "e39e772c180e86039b2783a2ec07a28fb5c55df06f4c52c9de2bcbf6955817183995497cea956ae515d2261898fa051015728e5a8aaac42dad33170d04507a33"
     "a85521abdf1cba64ecfb850458dbef0a8aea71575d060c7db3970f85a6e1e4c7abf5ae8cdb0933d71e8c94e04a25619dcee3d2261ad2ee6bf12ffa06d98a0864"
     "d87602733ec86a64521f2b18177b200cbbe117577a615d6c770988c0bad946e208e24fa074e5ab3143db5bfce0fd108e4b82d120a92108011a723c12a787e6d7"
     "88719a10bdba5b2699c327186af4e23c1a946834b6150bda2583e9ca2ad44ce8dbbbc2db04de8ef92e8efc141fbecaa6287c59474e6bc05d99b2964fa090c3a2"
     "233ba186515be7ed1f612970cee2d7afb81bdd762170481cd0069127d5b05aa993b4ea988d8fddc186ffb7dc90a6c08f4df435c934063199ffffffffffffffff"},
};

static int hex_value(char c) { return c <= '9' ? c - '0' : (c | 0x20) - 'a' + 10; }

/* A DH domain for a key finalized without BCRYPT_DH_PARAMETERS: the MODP group of its length, or a new FIPS 186 domain. */
static NTSTATUS dh_new_domain(Key *k, DWORD bits) {
  NTSTATUS s = ffc_room(k, bits / 8, 0);
  if (s < 0) return s;
  for (DWORD i = 0; i < sizeof modp_groups / sizeof modp_groups[0]; ++i) {
    if (modp_groups[i].bits != bits) continue;
    const char *h = modp_groups[i].p;
    for (DWORD j = 0; j < k->p_size; ++j) ffc_p(k)[j] = (BYTE)(hex_value(h[2 * j]) << 4 | hex_value(h[2 * j + 1]));
    ffc_g(k)[k->p_size - 1] = 2;
    k->has_params = TRUE;
    return ST_SUCCESS;
  }
  const BOOL fips186_4 = bits > 1024;
  const DWORD qs = fips186_4 ? 32 : 20;
  BYTE q[32], seed[32], count[4];
  ULONG64 w[14] = {OP_DSA, 1, fips186_4 ? 4 : 2, P(ffc_p(k)), k->p_size, P(q), qs, P(ffc_g(k)), P(seed), qs, P(count), 0, 0, 0};
  s = NtTcosCrypto(w);
  if (s < 0) return s;
  k->has_params = TRUE;
  return ST_SUCCESS;
}

/* A DH private value uniform in [2, p - 2]: random bytes with p's bit length, kept when in range. */
static NTSTATUS dh_new_private(Key *k) {
  const DWORD n = k->p_size;
  BYTE *x = ffc_x(k), mask = ffc_p(k)[0];
  mask |= mask >> 1; mask |= mask >> 2; mask |= mask >> 4;
  for (int attempt = 0; attempt < 1000; ++attempt) {
    NTSTATUS s = BCryptGenRandom(NULL, x, n, BCRYPT_USE_SYSTEM_PREFERRED_RNG);
    if (s < 0) return s;
    x[0] &= mask;
    if (ffc_in_range(k, x)) return ST_SUCCESS;
  }
  return ST_INVALID_PARAMETER;
}

static NTSTATUS ffc_finalize(Key *k) {
  NTSTATUS s;
  if (!k->has_params) {
    s = k->kind == KEY_DSA ? dsa_new_domain(k, k->ffc_bits) : dh_new_domain(k, k->ffc_bits);
    if (s < 0) return s;
  }
  if (k->kind == KEY_DSA) {
    ULONG64 w[14] = {OP_DSA, 2, P(ffc_p(k)), k->p_size, P(ffc_q(k)), k->q_size, P(ffc_g(k)), P(ffc_x(k)), P(ffc_y(k)), 0, 0, 0, 0, 0};
    s = NtTcosCrypto(w);
  } else {
    s = dh_new_private(k);
    if (s >= 0) s = ffc_public_from_private(k, ffc_y(k));
  }
  if (s < 0) return s;
  k->has_priv = TRUE;
  k->finalized = TRUE;
  return ST_SUCCESS;
}

/* which blob a name asks for: 0 public, 1 private, 2 either (the generic names, where the magic decides), -1 not this kind's */
static int blob_want(LPCWSTR type, const WCHAR *public_name, const WCHAR *private_name) {
  if (wide_equal(type, public_name)) return 0;
  if (wide_equal(type, private_name)) return 1;
  if (wide_equal(type, BCRYPT_PUBLIC_KEY_BLOB) || wide_equal(type, BCRYPT_PRIVATE_KEY_BLOB)) return 2;
  return -1;
}

/* BCRYPT_DSA_KEY_BLOB (V1: Count, Seed and q in the header, then p, g, y and a private key's x) and BCRYPT_DSA_KEY_BLOB_V2 (the header,
 * then the seed, q, p, g, y and x). */
static NTSTATUS import_dsa(Alg *a, const BYTE *in, ULONG size, int want, Key **out) {
  if (size < sizeof(BCRYPT_DSA_KEY_BLOB)) return ST_INVALID_PARAMETER;
  const DWORD magic = rd32(in), n = rd32(in + 4);
  const BOOL v2 = magic == BCRYPT_DSA_PUBLIC_MAGIC_V2 || magic == BCRYPT_DSA_PRIVATE_MAGIC_V2;
  const BOOL priv = magic == BCRYPT_DSA_PRIVATE_MAGIC || magic == BCRYPT_DSA_PRIVATE_MAGIC_V2;
  if (!v2 && magic != BCRYPT_DSA_PUBLIC_MAGIC && magic != BCRYPT_DSA_PRIVATE_MAGIC) return ST_INVALID_PARAMETER;
  if ((want == 0 && priv) || (want == 1 && !priv)) return ST_INVALID_PARAMETER;
  DWORD qs = 20, seed_size = 20, seed_at = 12, q_at = 32, data_at = sizeof(BCRYPT_DSA_KEY_BLOB), hash = DSA_HASH_ALGORITHM_SHA1, standard = DSA_FIPS186_2;
  const BYTE *count = in + 8;
  if (!v2) {
    if (n < 64 || n > 128 || n % 8) return ST_INVALID_PARAMETER;
  } else {
    const BCRYPT_DSA_KEY_BLOB_V2 *h2 = (const BCRYPT_DSA_KEY_BLOB_V2 *)in;
    if (size < sizeof *h2) return ST_INVALID_PARAMETER;
    qs = h2->cbGroupSize;
    seed_size = h2->cbSeedLength;
    hash = h2->hashAlgorithm;
    standard = h2->standardVersion;
    if (n < 128 || n > 384 || n % 8 || qs < 20 || qs > 32 || seed_size > 32 || hash > DSA_HASH_ALGORITHM_SHA512 || standard > DSA_FIPS186_3) return ST_INVALID_PARAMETER;
    count = h2->Count;
    seed_at = sizeof *h2;
    q_at = seed_at + seed_size;
    data_at = q_at + qs;
  }
  if (size < data_at + 3 * n + (priv ? qs : 0)) return ST_INVALID_PARAMETER;
  Key *k = ffc_key(a);
  if (!k) return ST_NO_MEMORY;
  if (ffc_room(k, n, qs) < 0) { key_free(k); return ST_NO_MEMORY; }
  xmemcpy(ffc_q(k), in + q_at, qs);
  xmemcpy(ffc_p(k), in + data_at, n);
  xmemcpy(ffc_g(k), in + data_at + n, n);
  xmemcpy(ffc_y(k), in + data_at + 2 * n, n);
  if (priv) xmemcpy(ffc_x(k), in + data_at + 3 * n, qs);
  xmemcpy(k->dsa_seed, in + seed_at, seed_size);
  k->dsa_seed_size = seed_size;
  xmemcpy(k->dsa_count, count, 4);
  k->dsa_v2 = v2;
  k->dsa_hash = hash;
  k->dsa_standard = standard;
  return ffc_adopt(k, priv, out);
}

/* CryptoAPI's DSS blobs, version 2 (PUBLICKEYSTRUC, DSSPUBKEY, then p, q, g and y or x, little-endian, and DSSSEED): keys with a 160-bit q of
 * up to 1024 bits, which is all CryptoAPI has. A private blob has no y: it is computed. */
static NTSTATUS import_dsa_capi(Alg *a, const BYTE *in, ULONG size, BOOL priv, Key **out) {
  if (size < 16 || in[0] != (priv ? 7 : 6) || in[1] != 2 || rd32(in + 4) != CALG_DSS_SIGN_ || rd32(in + 8) != (priv ? CAPI_DSS2 : CAPI_DSS1))
    return ST_INVALID_PARAMETER;
  const DWORD bits = rd32(in + 12), n = bits / 8;
  if (bits % 64 || n < 64 || n > 128) return ST_INVALID_PARAMETER;
  if (size < 16 + 2 * n + 20 + (priv ? 20 : n) + 24) return ST_INVALID_PARAMETER;
  Key *k = ffc_key(a);
  if (!k) return ST_NO_MEMORY;
  if (ffc_room(k, n, 20) < 0) { key_free(k); return ST_NO_MEMORY; }
  const BYTE *at = in + 16;
  reverse_into(ffc_p(k), at, n); at += n;
  reverse_into(ffc_q(k), at, 20); at += 20;
  reverse_into(ffc_g(k), at, n); at += n;
  if (priv) { reverse_into(ffc_x(k), at, 20); at += 20; }
  else { reverse_into(ffc_y(k), at, n); at += n; }
  const DWORD counter = rd32(at);
  for (int i = 0; i < 4; ++i) k->dsa_count[i] = (BYTE)(counter >> (24 - 8 * i));
  reverse_into(k->dsa_seed, at + 4, 20);
  k->dsa_seed_size = 20;
  k->dsa_hash = DSA_HASH_ALGORITHM_SHA1;
  k->dsa_standard = DSA_FIPS186_2;
  if (priv) {
    k->has_priv = TRUE;
    if (be_zero(ffc_x(k), 20) || !be_less(ffc_x(k), ffc_q(k), 20) || ffc_check(k, FALSE) < 0 || ffc_public_from_private(k, ffc_y(k)) < 0) {
      key_free(k);
      return ST_INVALID_PARAMETER;
    }
  }
  return ffc_adopt(k, priv, out);
}

static NTSTATUS export_dsa(Key *k, LPCWSTR type, PUCHAR out, ULONG capacity, ULONG *result) {
  BOOL priv, capi = FALSE;
  if (wide_equal(type, BCRYPT_DSA_PUBLIC_BLOB) || wide_equal(type, BCRYPT_PUBLIC_KEY_BLOB)) priv = FALSE;
  else if (wide_equal(type, BCRYPT_DSA_PRIVATE_BLOB) || wide_equal(type, BCRYPT_PRIVATE_KEY_BLOB)) priv = TRUE;
  else if (wide_equal(type, LEGACY_DSA_PUBLIC_BLOB) || wide_equal(type, LEGACY_DSA_V2_PUBLIC_BLOB)) { priv = FALSE; capi = TRUE; }
  else if (wide_equal(type, LEGACY_DSA_PRIVATE_BLOB) || wide_equal(type, LEGACY_DSA_V2_PRIVATE_BLOB)) { priv = TRUE; capi = TRUE; }
  else return ST_NOT_SUPPORTED;
  if (priv && !k->has_priv) return ST_INVALID_PARAMETER;
  const DWORD n = k->p_size, qs = k->q_size;
  if (capi) {
    if (qs != 20 || n > 128) return ST_NOT_SUPPORTED;      /* (CryptoAPI's DSS keys have a 160-bit q and at most 1024 bits) */
    const ULONG need = 16 + 2 * n + 20 + (priv ? 20 : n) + 24;
    *result = need;
    if (!out) return ST_SUCCESS;
    if (capacity < need) return ST_BUFFER_TOO_SMALL;
    out[0] = priv ? 7 : 6; out[1] = 2; out[2] = 0; out[3] = 0;
    wr32(out + 4, CALG_DSS_SIGN_);
    wr32(out + 8, priv ? CAPI_DSS2 : CAPI_DSS1);
    wr32(out + 12, n * 8);
    BYTE *at = out + 16;
    reverse_into(at, ffc_p(k), n); at += n;
    reverse_into(at, ffc_q(k), 20); at += 20;
    reverse_into(at, ffc_g(k), n); at += n;
    if (priv) { reverse_into(at, ffc_x(k), 20); at += 20; }
    else { reverse_into(at, ffc_y(k), n); at += n; }
    wr32(at, (DWORD)k->dsa_count[0] << 24 | (DWORD)k->dsa_count[1] << 16 | (DWORD)k->dsa_count[2] << 8 | k->dsa_count[3]);
    if (k->dsa_seed_size == 20) reverse_into(at + 4, k->dsa_seed, 20);
    else xmemset(at + 4, 0xff, 20);
    return ST_SUCCESS;
  }
  if (!k->dsa_v2) {
    const ULONG need = sizeof(BCRYPT_DSA_KEY_BLOB) + 3 * n + (priv ? 20 : 0);
    *result = need;
    if (!out) return ST_SUCCESS;
    if (capacity < need) return ST_BUFFER_TOO_SMALL;
    BCRYPT_DSA_KEY_BLOB hd;
    hd.dwMagic = priv ? BCRYPT_DSA_PRIVATE_MAGIC : BCRYPT_DSA_PUBLIC_MAGIC;
    hd.cbKey = n;
    xmemcpy(hd.Count, k->dsa_count, 4);
    if (k->dsa_seed_size == 20) xmemcpy(hd.Seed, k->dsa_seed, 20);
    else xmemset(hd.Seed, 0xff, 20);
    xmemcpy(hd.q, ffc_q(k), 20);
    xmemcpy(out, &hd, sizeof hd);
    xmemcpy(out + sizeof hd, ffc_p(k), n);
    xmemcpy(out + sizeof hd + n, ffc_g(k), n);
    xmemcpy(out + sizeof hd + 2 * n, ffc_y(k), n);
    if (priv) xmemcpy(out + sizeof hd + 3 * n, ffc_x(k), 20);
    return ST_SUCCESS;
  }
  const ULONG need = sizeof(BCRYPT_DSA_KEY_BLOB_V2) + k->dsa_seed_size + qs + 3 * n + (priv ? qs : 0);
  *result = need;
  if (!out) return ST_SUCCESS;
  if (capacity < need) return ST_BUFFER_TOO_SMALL;
  BCRYPT_DSA_KEY_BLOB_V2 hd;
  hd.dwMagic = priv ? BCRYPT_DSA_PRIVATE_MAGIC_V2 : BCRYPT_DSA_PUBLIC_MAGIC_V2;
  hd.cbKey = n;
  hd.hashAlgorithm = (HASHALGORITHM_ENUM)k->dsa_hash;
  hd.standardVersion = (DSAFIPSVERSION_ENUM)k->dsa_standard;
  hd.cbSeedLength = k->dsa_seed_size;
  hd.cbGroupSize = qs;
  xmemcpy(hd.Count, k->dsa_count, 4);
  BYTE *at = out;
  xmemcpy(at, &hd, sizeof hd); at += sizeof hd;
  xmemcpy(at, k->dsa_seed, k->dsa_seed_size); at += k->dsa_seed_size;
  xmemcpy(at, ffc_q(k), qs); at += qs;
  xmemcpy(at, ffc_p(k), n); at += n;
  xmemcpy(at, ffc_g(k), n); at += n;
  xmemcpy(at, ffc_y(k), n); at += n;
  if (priv) xmemcpy(at, ffc_x(k), qs);
  return ST_SUCCESS;
}

/* BCRYPT_DH_KEY_BLOB: the header, then p, g, y and a private key's x, each cbKey bytes. The size must be exact. */
static NTSTATUS import_dh(Alg *a, const BYTE *in, ULONG size, int want, Key **out) {
  if (size < sizeof(BCRYPT_DH_KEY_BLOB)) return ST_INVALID_PARAMETER;
  const BCRYPT_DH_KEY_BLOB *hd = (const BCRYPT_DH_KEY_BLOB *)in;
  const BOOL priv = hd->dwMagic == BCRYPT_DH_PRIVATE_MAGIC;
  if (!priv && hd->dwMagic != BCRYPT_DH_PUBLIC_MAGIC) return ST_INVALID_PARAMETER;
  if ((want == 0 && priv) || (want == 1 && !priv)) return ST_INVALID_PARAMETER;
  const DWORD n = hd->cbKey;
  if (!dh_length_ok(n * 8) || size != sizeof *hd + (priv ? 4 : 3) * n) return ST_INVALID_PARAMETER;
  Key *k = ffc_key(a);
  if (!k) return ST_NO_MEMORY;
  if (ffc_room(k, n, 0) < 0) { key_free(k); return ST_NO_MEMORY; }
  const BYTE *at = in + sizeof *hd;
  xmemcpy(ffc_p(k), at, n);
  xmemcpy(ffc_g(k), at + n, n);
  xmemcpy(ffc_y(k), at + 2 * n, n);
  if (priv) xmemcpy(ffc_x(k), at + 3 * n, n);
  return ffc_adopt(k, priv, out);
}

/* CryptoAPI's DH blobs: a private key in version 2 (DHPUBKEY "\0DH2", then p, g and x, little-endian; y is computed), a public key in
 * version 3 (DHPUBKEY_VER3 "\0DH3" with its DSSSEED, then p, q, g, j and y), since version 2's public blob holds y alone and no domain. */
static NTSTATUS import_dh_capi(Alg *a, const BYTE *in, ULONG size, BOOL priv, Key **out) {
  if (size < 16 || in[0] != (priv ? 7 : 6) || (rd32(in + 4) != CALG_DH_EPHEM_ && rd32(in + 4) != CALG_DH_SF_)) return ST_INVALID_PARAMETER;
  Key *k = ffc_key(a);
  if (!k) return ST_NO_MEMORY;
  if (priv) {
    const DWORD bits = rd32(in + 12), n = bits / 8;
    if (in[1] != 2 || rd32(in + 8) != CAPI_DH2 || !dh_length_ok(bits) || size < 16 + 3 * n || ffc_room(k, n, 0) < 0) { key_free(k); return ST_INVALID_PARAMETER; }
    reverse_into(ffc_p(k), in + 16, n);
    reverse_into(ffc_g(k), in + 16 + n, n);
    reverse_into(ffc_x(k), in + 16 + 2 * n, n);
    k->has_priv = TRUE;
    if (ffc_check(k, FALSE) < 0 || !ffc_in_range(k, ffc_x(k)) || ffc_public_from_private(k, ffc_y(k)) < 0) { key_free(k); return ST_INVALID_PARAMETER; }
    return ffc_adopt(k, TRUE, out);
  }
  if (size < 48 || in[1] != 3 || rd32(in + 8) != CAPI_DH3) { key_free(k); return ST_INVALID_PARAMETER; }
  const DWORD bits = rd32(in + 12), n = bits / 8, q_bytes = (rd32(in + 16) + 7) / 8, j_bytes = (rd32(in + 20) + 7) / 8;
  if (!dh_length_ok(bits) || q_bytes > 512 || j_bytes > 512 || size < 48 + 3 * n + q_bytes + j_bytes || ffc_room(k, n, 0) < 0) { key_free(k); return ST_INVALID_PARAMETER; }
  const BYTE *at = in + 48;
  reverse_into(ffc_p(k), at, n); at += n + q_bytes;
  reverse_into(ffc_g(k), at, n); at += n + j_bytes;
  reverse_into(ffc_y(k), at, n);
  return ffc_adopt(k, FALSE, out);
}

static NTSTATUS export_dh(Key *k, LPCWSTR type, PUCHAR out, ULONG capacity, ULONG *result) {
  BOOL priv, capi = FALSE;
  if (wide_equal(type, BCRYPT_DH_PUBLIC_BLOB) || wide_equal(type, BCRYPT_PUBLIC_KEY_BLOB)) priv = FALSE;
  else if (wide_equal(type, BCRYPT_DH_PRIVATE_BLOB) || wide_equal(type, BCRYPT_PRIVATE_KEY_BLOB)) priv = TRUE;
  else if (wide_equal(type, LEGACY_DH_PUBLIC_BLOB)) { priv = FALSE; capi = TRUE; }
  else if (wide_equal(type, LEGACY_DH_PRIVATE_BLOB)) { priv = TRUE; capi = TRUE; }
  else return ST_NOT_SUPPORTED;
  if (priv && !k->has_priv) return ST_INVALID_PARAMETER;
  const DWORD n = k->p_size;
  if (capi) {
    const ULONG need = priv ? 16 + 3 * n : 48 + 3 * n;
    *result = need;
    if (!out) return ST_SUCCESS;
    if (capacity < need) return ST_BUFFER_TOO_SMALL;
    xmemset(out, 0, need);
    out[0] = priv ? 7 : 6;
    out[1] = priv ? 2 : 3;
    wr32(out + 4, CALG_DH_EPHEM_);
    wr32(out + 8, priv ? CAPI_DH2 : CAPI_DH3);
    wr32(out + 12, n * 8);
    if (priv) {
      reverse_into(out + 16, ffc_p(k), n);
      reverse_into(out + 16 + n, ffc_g(k), n);
      reverse_into(out + 16 + 2 * n, ffc_x(k), n);
    } else {
      xmemset(out + 24, 0xff, 24);      /* (bitlenQ and bitlenJ 0, and no seed: a counter of 0xffffffff) */
      reverse_into(out + 48, ffc_p(k), n);
      reverse_into(out + 48 + n, ffc_g(k), n);
      reverse_into(out + 48 + 2 * n, ffc_y(k), n);
    }
    return ST_SUCCESS;
  }
  const ULONG need = sizeof(BCRYPT_DH_KEY_BLOB) + (priv ? 4 : 3) * n;
  *result = need;
  if (!out) return ST_SUCCESS;
  if (capacity < need) return ST_BUFFER_TOO_SMALL;
  BCRYPT_DH_KEY_BLOB hd = {priv ? BCRYPT_DH_PRIVATE_MAGIC : BCRYPT_DH_PUBLIC_MAGIC, n};
  xmemcpy(out, &hd, sizeof hd);
  xmemcpy(out + sizeof hd, ffc_p(k), n);
  xmemcpy(out + sizeof hd + n, ffc_g(k), n);
  xmemcpy(out + sizeof hd + 2 * n, ffc_y(k), n);
  if (priv) xmemcpy(out + sizeof hd + 3 * n, ffc_x(k), n);
  return ST_SUCCESS;
}

/* BCRYPT_DH_PARAMETERS and BCRYPT_DSA_PARAMETERS: read from a key that has a domain, set on one that is not finalized yet. */
static NTSTATUS ffc_get_parameters(Key *k, PUCHAR out, ULONG capacity, ULONG *result) {
  if (!k->has_params) return ST_INVALID_HANDLE;
  const DWORD n = k->p_size, qs = k->q_size;
  ULONG need;
  if (k->kind == KEY_DH) need = sizeof(BCRYPT_DH_PARAMETER_HEADER) + 2 * n;
  else if (!k->dsa_v2) need = sizeof(BCRYPT_DSA_PARAMETER_HEADER) + 2 * n;
  else need = sizeof(BCRYPT_DSA_PARAMETER_HEADER_V2) + k->dsa_seed_size + qs + 2 * n;
  *result = need;
  if (!out) return ST_SUCCESS;
  if (capacity < need) return ST_BUFFER_TOO_SMALL;
  BYTE *at = out;
  if (k->kind == KEY_DH) {
    BCRYPT_DH_PARAMETER_HEADER hd = {need, BCRYPT_DH_PARAMETERS_MAGIC, n};
    xmemcpy(at, &hd, sizeof hd); at += sizeof hd;
  } else if (!k->dsa_v2) {
    BCRYPT_DSA_PARAMETER_HEADER hd;
    hd.cbLength = need;
    hd.dwMagic = BCRYPT_DSA_PARAMETERS_MAGIC;
    hd.cbKeyLength = n;
    xmemcpy(hd.Count, k->dsa_count, 4);
    if (k->dsa_seed_size == 20) xmemcpy(hd.Seed, k->dsa_seed, 20);
    else xmemset(hd.Seed, 0xff, 20);
    xmemcpy(hd.q, ffc_q(k), 20);
    xmemcpy(at, &hd, sizeof hd); at += sizeof hd;
  } else {
    BCRYPT_DSA_PARAMETER_HEADER_V2 hd;
    hd.cbLength = need;
    hd.dwMagic = BCRYPT_DSA_PARAMETERS_MAGIC_V2;
    hd.cbKeyLength = n;
    hd.hashAlgorithm = (HASHALGORITHM_ENUM)k->dsa_hash;
    hd.standardVersion = (DSAFIPSVERSION_ENUM)k->dsa_standard;
    hd.cbSeedLength = k->dsa_seed_size;
    hd.cbGroupSize = qs;
    xmemcpy(hd.Count, k->dsa_count, 4);
    xmemcpy(at, &hd, sizeof hd); at += sizeof hd;
    xmemcpy(at, k->dsa_seed, k->dsa_seed_size); at += k->dsa_seed_size;
    xmemcpy(at, ffc_q(k), qs); at += qs;
  }
  xmemcpy(at, ffc_p(k), n);
  xmemcpy(at + n, ffc_g(k), n);
  return ST_SUCCESS;
}

static NTSTATUS ffc_set_parameters(Key *k, const BYTE *in, ULONG size) {
  if (k->finalized) return ST_INVALID_HANDLE;
  if (!in || size < 12 || rd32(in) != size) return ST_INVALID_PARAMETER;
  const DWORD magic = rd32(in + 4), n = rd32(in + 8);
  if (n * 8 != k->ffc_bits) return ST_INVALID_PARAMETER;
  DWORD qs = 0, seed_size = 0, header, hash = DSA_HASH_ALGORITHM_SHA1, standard = DSA_FIPS186_2;
  const BYTE *seed = 0, *q = 0, *count = 0;
  BOOL v2 = FALSE;
  if (k->kind == KEY_DH) {
    if (magic != BCRYPT_DH_PARAMETERS_MAGIC) return ST_INVALID_PARAMETER;
    header = sizeof(BCRYPT_DH_PARAMETER_HEADER);
  } else if (magic == BCRYPT_DSA_PARAMETERS_MAGIC) {
    if (n > 128 || size < sizeof(BCRYPT_DSA_PARAMETER_HEADER)) return ST_INVALID_PARAMETER;
    const BCRYPT_DSA_PARAMETER_HEADER *hd = (const BCRYPT_DSA_PARAMETER_HEADER *)in;
    header = sizeof *hd;
    qs = 20; seed_size = 20; seed = hd->Seed; q = hd->q; count = hd->Count;
  } else if (magic == BCRYPT_DSA_PARAMETERS_MAGIC_V2) {
    if (n <= 128 || size < sizeof(BCRYPT_DSA_PARAMETER_HEADER_V2)) return ST_INVALID_PARAMETER;
    const BCRYPT_DSA_PARAMETER_HEADER_V2 *hd = (const BCRYPT_DSA_PARAMETER_HEADER_V2 *)in;
    qs = hd->cbGroupSize; seed_size = hd->cbSeedLength; hash = hd->hashAlgorithm; standard = hd->standardVersion; count = hd->Count;
    if (qs < 20 || qs > 32 || seed_size > 32 || hash > DSA_HASH_ALGORITHM_SHA512 || standard > DSA_FIPS186_3) return ST_INVALID_PARAMETER;
    seed = in + sizeof *hd;
    q = seed + seed_size;
    header = sizeof *hd + seed_size + qs;
    v2 = TRUE;
  } else {
    return ST_INVALID_PARAMETER;
  }
  if (size != header + 2 * n) return ST_INVALID_PARAMETER;
  NTSTATUS s = ffc_room(k, n, qs);
  if (s < 0) return s;
  xmemcpy(ffc_p(k), in + header, n);
  xmemcpy(ffc_g(k), in + header + n, n);
  if (q) xmemcpy(ffc_q(k), q, qs);
  if (seed) xmemcpy(k->dsa_seed, seed, seed_size);
  k->dsa_seed_size = seed_size;
  if (count) xmemcpy(k->dsa_count, count, 4);
  k->dsa_v2 = v2;
  k->dsa_hash = hash;
  k->dsa_standard = standard;
  if (ffc_check(k, FALSE) < 0) { wipe_and_release(k->ffc, k->ffc_size); k->ffc = 0; k->ffc_size = 0; return ST_INVALID_PARAMETER; }
  k->has_params = TRUE;
  return ST_SUCCESS;
}

/* DSA signatures: r || s, each q's size. A FIPS 186-2 key signs a 20-byte (SHA-1) digest; a FIPS 186-3 key any digest of 20 to 64 bytes,
 * of which the leftmost bits as wide as q are used. */
static BOOL dsa_digest_ok(const Key *k, ULONG size) { return k->dsa_v2 ? size >= 20 && size <= 64 : size == 20; }

static NTSTATUS dsa_sign(Key *k, PUCHAR digest, ULONG digest_size, PUCHAR out, ULONG capacity, ULONG *result, ULONG flags) {
  if (flags) return ST_INVALID_PARAMETER;
  if (!k->finalized || !k->has_priv) return ST_INVALID_HANDLE;
  *result = 2 * k->q_size;
  if (!out) return ST_SUCCESS;
  if (capacity < 2 * k->q_size) return ST_BUFFER_TOO_SMALL;
  if (!dsa_digest_ok(k, digest_size)) return ST_INVALID_PARAMETER;
  ULONG64 w[14] = {OP_DSA, 4, P(ffc_p(k)), k->p_size, P(ffc_q(k)), k->q_size, P(ffc_g(k)), P(ffc_x(k)), P(digest), digest_size, P(out), 0, 0, 0};
  return NtTcosCrypto(w);
}

static NTSTATUS dsa_verify(Key *k, PUCHAR digest, ULONG digest_size, PUCHAR signature, ULONG signature_size, ULONG flags) {
  if (flags) return ST_INVALID_PARAMETER;
  if (!k->finalized) return ST_INVALID_HANDLE;
  if (!dsa_digest_ok(k, digest_size)) return ST_INVALID_PARAMETER;
  if (signature_size != 2 * k->q_size) return ST_INVALID_SIGNATURE;
  ULONG64 w[14] = {OP_DSA, 5, P(ffc_p(k)), k->p_size, P(ffc_q(k)), k->q_size, P(ffc_g(k)), P(ffc_y(k)), P(digest), digest_size, P(signature), 0, 0, 0};
  return NtTcosCrypto(w);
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
  } else if (a->id == A_DSA) {
    const int want = blob_want(type, BCRYPT_DSA_PUBLIC_BLOB, BCRYPT_DSA_PRIVATE_BLOB);
    if (want >= 0) s = import_dsa(a, input, size, want, &k);
    else if (wide_equal(type, LEGACY_DSA_PUBLIC_BLOB) || wide_equal(type, LEGACY_DSA_V2_PUBLIC_BLOB)) s = import_dsa_capi(a, input, size, FALSE, &k);
    else if (wide_equal(type, LEGACY_DSA_PRIVATE_BLOB) || wide_equal(type, LEGACY_DSA_V2_PRIVATE_BLOB)) s = import_dsa_capi(a, input, size, TRUE, &k);
    else return ST_NOT_SUPPORTED;
  } else if (a->id == A_DH) {
    const int want = blob_want(type, BCRYPT_DH_PUBLIC_BLOB, BCRYPT_DH_PRIVATE_BLOB);
    if (want >= 0) s = import_dh(a, input, size, want, &k);
    else if (wide_equal(type, LEGACY_DH_PUBLIC_BLOB)) s = import_dh_capi(a, input, size, FALSE, &k);
    else if (wide_equal(type, LEGACY_DH_PRIVATE_BLOB)) s = import_dh_capi(a, input, size, TRUE, &k);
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
  if (wide_equal(type, BCRYPT_AES_WRAP_KEY_BLOB)) {
    /* a symmetric key's bytes wrapped by export_key, an AES key (RFC 3394) */
    Key *kek = key_of(export_key);
    if (!kek) return ST_INVALID_HANDLE;
    if (kek->kind != KEY_SYMMETRIC || kek->alg->id != A_AES) return ST_INVALID_PARAMETER;
    if (k->kind != KEY_SYMMETRIC || is_kdf(k->alg->id)) return ST_NOT_SUPPORTED;
    if (k->secret_size < 16 || k->secret_size % 8) return ST_INVALID_PARAMETER;      /* (RFC 3394 wraps two or more 64-bit blocks) */
    const ULONG need = k->secret_size + 8;
    *result = need;
    if (!out) return ST_SUCCESS;
    if (capacity < need) return ST_BUFFER_TOO_SMALL;
    return aes_key_wrap(kek, k->secret, k->secret_size, out);
  }
  if (export_key) return ST_NOT_SUPPORTED;      /* (no other blob is wrapped) */
  if (k->kind == KEY_SYMMETRIC) {
    const BOOL opaque = wide_equal(type, BCRYPT_OPAQUE_KEY_BLOB);
    if (!opaque && !wide_equal(type, BCRYPT_KEY_DATA_BLOB)) return ST_NOT_SUPPORTED;
    if (is_kdf(k->alg->id)) return ST_NOT_SUPPORTED;
    ULONG need = sizeof(BCRYPT_KEY_DATA_BLOB_HEADER) + k->secret_size;
    *result = need;
    if (!out) return ST_SUCCESS;
    if (capacity < need) return ST_BUFFER_TOO_SMALL;
    BCRYPT_KEY_DATA_BLOB_HEADER hd = {opaque ? MAGIC_OPAQUE_KEY : BCRYPT_KEY_DATA_BLOB_MAGIC, 1, k->secret_size};
    xmemcpy(out, &hd, sizeof hd);
    xmemcpy(out + sizeof hd, k->secret, k->secret_size);
    return ST_SUCCESS;
  }
  if (k->kind == KEY_EC) {
    BOOL priv = wide_equal(type, BCRYPT_ECCPRIVATE_BLOB) || wide_equal(type, BCRYPT_PRIVATE_KEY_BLOB);
    if (!priv && !wide_equal(type, BCRYPT_ECCPUBLIC_BLOB) && !wide_equal(type, BCRYPT_PUBLIC_KEY_BLOB)) return ST_NOT_SUPPORTED;
    if (priv && !k->has_priv) return ST_INVALID_PARAMETER;
    if (!k->finalized) return ST_INVALID_HANDLE;
    DWORD fs = field_size(k->curve);
    ULONG need = sizeof(BCRYPT_ECCKEY_BLOB) + 2 * fs + (priv ? fs : 0);
    *result = need;
    if (!out) return ST_SUCCESS;
    if (capacity < need) return ST_BUFFER_TOO_SMALL;
    BCRYPT_ECCKEY_BLOB hd;
    int c = k->curve;
    if (c >= CURVE_25519) {      /* (the generic blobs: these curves have no magic of their own) */
      hd.dwMagic = k->alg->id == A_ECDSA ? (priv ? MAGIC_ECDSA_PRIV_GENERIC : MAGIC_ECDSA_PUB_GENERIC) : (priv ? MAGIC_ECDH_PRIV_GENERIC : MAGIC_ECDH_PUB_GENERIC);
    } else hd.dwMagic = k->alg->id == A_ECDSA ? (priv ? MAGIC_ECDSA_PRIV(c) : MAGIC_ECDSA_PUB(c)) : (priv ? MAGIC_ECDH_PRIV(c) : MAGIC_ECDH_PUB(c));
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
      ULONG e_skip = 0;      /* (an exponent field wider than its value: only the value must fit the DWORD) */
      while (e_skip + 1 < e && !k->exponent[e_skip]) ++e_skip;
      if (bits % 16 || e - e_skip > 4 || n > ln || p1 > lh || p2 > lh) return ST_NOT_SUPPORTED;
      const BOOL priv = magic != MAGIC_RSA_PUB;
      ULONG need = 20 + ln + (priv ? 5 * lh + ln : 0);
      *result = need;
      if (!out) return ST_SUCCESS;
      if (capacity < need) return ST_BUFFER_TOO_SMALL;
      xmemset(out, 0, need);
      out[0] = priv ? 7 : 6;
      out[1] = 2;
      DWORD alg = 0xa400, pubexp = 0;      /* CALG_RSA_KEYX */
      for (ULONG i = e_skip; i < e; ++i) pubexp = (pubexp << 8) | k->exponent[i];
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
  if (k->kind == KEY_DSA || k->kind == KEY_DH) {
    if (!k->finalized) return ST_INVALID_HANDLE;
    return k->kind == KEY_DSA ? export_dsa(k, type, out, capacity, result) : export_dh(k, type, out, capacity, result);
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
  if (a->id == A_DSA || a->id == A_DH) {
    if (a->id == A_DSA ? !dsa_length_ok(length) : !dh_length_ok(length)) return ST_INVALID_PARAMETER;
    Key *k = ffc_key(a);
    if (!k) return ST_NO_MEMORY;
    k->ffc_bits = length;
    *out = k;
    return ST_SUCCESS;
  }
  if (a->id != A_ECDSA && a->id != A_ECDH) return ST_NOT_SUPPORTED;
  /* a named curve's length, or none; a generic provider with no curve set makes a key that cannot be finalized, unless the length names a curve */
  int curve = a->curve;
  if (curve < 0) { for (int c = 0; c < 3; ++c) if (length == curve_bits(c)) curve = c; if (curve < 0 && length) return ST_INVALID_PARAMETER; }
  else if (length && length != curve_bits(curve)) return ST_INVALID_PARAMETER;
  Key *k = alloc(sizeof(Key));
  if (!k) return ST_NO_MEMORY;
  k->magic = MAGIC_KEY;
  k->alg = a;
  k->kind = KEY_EC;
  k->curve = curve;
  *out = k;
  return ST_SUCCESS;
}

EXPORT NTSTATUS WINAPI BCryptFinalizeKeyPair(BCRYPT_KEY_HANDLE h, ULONG flags) {
  Key *k = key_of(h);
  if (!k) return ST_INVALID_HANDLE;
  if (flags) return ST_INVALID_PARAMETER;
  if (k->finalized || (k->kind != KEY_EC && k->kind != KEY_RSA && k->kind != KEY_DSA && k->kind != KEY_DH)) return ST_INVALID_HANDLE;
  if (k->kind == KEY_DSA || k->kind == KEY_DH) return ffc_finalize(k);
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
  if (k->curve < 0) return ST_INVALID_PARAMETER;      /* (a generic provider's key with no curve) */
  DWORD fs = field_size(k->curve);
  NTSTATUS s = call(OP_EC, 1, k->curve, 0, 0, 0, 0, 0, 0, P(k->priv), 0, 0);
  if (s < 0) return s;
  s = call(OP_EC, 2, k->curve, P(k->priv), fs, 0, 0, 0, 0, P(k->pub), 0, 0);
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
  if (wide_equal(name, L"MD2")) return pkcs1 ? 7 : -1;      /* (PSS and OAEP are not defined over MD2 here) */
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

/* RFC 3394's AES key wrap with the default IV A6A6A6A6A6A6A6A6, of `size` bytes (a multiple of 8, at least 16) into size + 8 */
static const BYTE kWrapIv[8] = {0xa6, 0xa6, 0xa6, 0xa6, 0xa6, 0xa6, 0xa6, 0xa6};
static NTSTATUS block_run(Key *k, int mode, BOOL encrypt, BYTE *iv, const BYTE *in, BYTE *out, ULONG size);
static NTSTATUS aes_key_wrap(Key *kek, const BYTE *in, ULONG size, BYTE *out) {
  const ULONG n = size / 8;
  BYTE b[16];
  xmemcpy(out, kWrapIv, 8);      /* A */
  xmemcpy(out + 8, in, size);      /* R[1..n] */
  NTSTATUS s = ST_SUCCESS;
  for (ULONG j = 0; j < 6 && s >= 0; ++j) {
    for (ULONG i = 1; i <= n && s >= 0; ++i) {
      xmemcpy(b, out, 8);
      xmemcpy(b + 8, out + 8 * i, 8);
      s = block_run(kek, M_ECB, TRUE, 0, b, b, 16);
      const ULONG64 t = (ULONG64)n * j + i;
      for (int x = 0; x < 8; ++x) out[x] = (BYTE)(b[x] ^ (BYTE)(t >> (8 * (7 - x))));
      xmemcpy(out + 8 * i, b + 8, 8);
    }
  }
  xmemset(b, 0, sizeof b);
  if (s < 0) xmemset(out, 0, size + 8);
  return s;
}
/* Its inverse: `size` bytes (a multiple of 8, at least 24) into size - 8; the integrity check failing is STATUS_UNSUCCESSFUL */
static NTSTATUS aes_key_unwrap(Key *kek, const BYTE *in, ULONG size, BYTE *out) {
  const ULONG n = size / 8 - 1;
  BYTE a[8], b[16];
  xmemcpy(a, in, 8);
  xmemcpy(out, in + 8, size - 8);
  NTSTATUS s = ST_SUCCESS;
  for (ULONG j = 6; j-- > 0 && s >= 0;) {
    for (ULONG i = n; i >= 1 && s >= 0; --i) {
      const ULONG64 t = (ULONG64)n * j + i;
      for (int x = 0; x < 8; ++x) b[x] = (BYTE)(a[x] ^ (BYTE)(t >> (8 * (7 - x))));
      xmemcpy(b + 8, out + 8 * (i - 1), 8);
      s = block_run(kek, M_ECB, FALSE, 0, b, b, 16);
      xmemcpy(a, b, 8);
      xmemcpy(out + 8 * (i - 1), b + 8, 8);
    }
  }
  BYTE diff = 0;      /* (compared in constant time) */
  for (int x = 0; x < 8; ++x) diff |= (BYTE)(a[x] ^ kWrapIv[x]);
  if (s >= 0 && diff) s = ST_UNSUCCESSFUL;
  xmemset(a, 0, sizeof a);
  xmemset(b, 0, sizeof b);
  if (s < 0) xmemset(out, 0, size - 8);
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

/* AES-CCM in chained calls (BCRYPT_AUTH_MODE_CHAIN_CALLS_FLAG). CCM's CBC-MAC begins with B0, which holds the whole message's length, so it can be
 * computed only when the last call shows how long the message was: until then the key keeps a place for B0, the AAD as CCM formats it (its
 * length, then the data, padded to blocks; given on the first call) and the plaintext of the chain. The CTR keystream does not depend on the
 * length, so each call's data is encrypted or decrypted as it comes; every call but the last must be whole blocks (as for GCM), and the last
 * (the flag cleared) writes or checks the tag. cbAAD and cbData count what the chain has taken. As in any chained AEAD, a decryption gives its
 * plaintext out before the tag is checked. */
static NTSTATUS ccm_keep(Key *k, const BYTE *data, ULONG size) {
  if (size > 0x7FFFFFF0u - k->ccm_size) return ST_INVALID_PARAMETER;
  const ULONG need = k->ccm_size + size;
  if (need > k->ccm_capacity) {
    ULONG capacity = k->ccm_capacity ? k->ccm_capacity : 256;
    while (capacity < need) capacity = capacity > 0x3FFFFFFFu ? 0x7FFFFFF0u : capacity * 2;
    BYTE *p = alloc(capacity);
    if (!p) return ST_NO_MEMORY;
    xmemcpy(p, k->ccm, k->ccm_size);
    wipe_and_release(k->ccm, k->ccm_capacity);
    k->ccm = p;
    k->ccm_capacity = capacity;
  }
  if (data) xmemcpy(k->ccm + k->ccm_size, data, size);
  else xmemset(k->ccm + k->ccm_size, 0, size);
  k->ccm_size = need;
  return ST_SUCCESS;
}
static void ccm_forget(Key *k) {
  wipe_and_release(k->ccm, k->ccm_capacity);
  k->ccm = NULL;
  k->ccm_size = k->ccm_capacity = 0;
}
/* A CCM counter block: the flags (q - 1), the nonce, the counter in the last q bytes. */
static void ccm_counter(BYTE *block, const BYTE *nonce, ULONG nonce_size, ULONG64 counter) {
  const ULONG q = 15 - nonce_size;
  block[0] = (BYTE)(q - 1);
  xmemcpy(block + 1, nonce, nonce_size);
  for (ULONG i = 0; i < q; ++i) block[15 - i] = i < 8 ? (BYTE)(counter >> (8 * i)) : 0;
}

static NTSTATUS ccm_chain(Key *k, BCRYPT_AUTHENTICATED_CIPHER_MODE_INFO *ai, PUCHAR in, ULONG size, PUCHAR out, BOOL encrypt) {
  const BOOL first = !(ai->dwFlags & BCRYPT_AUTH_MODE_IN_PROGRESS_FLAG), last = !(ai->dwFlags & BCRYPT_AUTH_MODE_CHAIN_CALLS_FLAG);
  const ULONG q = 15 - ai->cbNonce;
  NTSTATUS s;
  if (!last && size % 16) return ST_INVALID_BUFFER_SIZE;
  if (first) {
    ccm_forget(k);
    ai->cbAAD = 0;
    ai->cbData = 0;
    if ((s = ccm_keep(k, NULL, 16)) < 0) return s;
    if (ai->cbAuthData) {
      BYTE length[6];
      const ULONG a = ai->cbAuthData, n = a < 0xFF00u ? 2 : 6;
      if (n == 2) { length[0] = (BYTE)(a >> 8); length[1] = (BYTE)a; }
      else { length[0] = 0xFF; length[1] = 0xFE; length[2] = (BYTE)(a >> 24); length[3] = (BYTE)(a >> 16); length[4] = (BYTE)(a >> 8); length[5] = (BYTE)a; }
      s = ccm_keep(k, length, n);
      if (s >= 0) s = ccm_keep(k, ai->pbAuthData, a);
      if (s >= 0 && k->ccm_size % 16) s = ccm_keep(k, NULL, 16 - k->ccm_size % 16);
      if (s < 0) { ccm_forget(k); return s; }
    }
    ai->cbAAD = ai->cbAuthData;
  } else if (!k->ccm) {
    return ST_INVALID_PARAMETER;      /* (a chain this key did not start) */
  }
  /* the whole length must fit B0's q bytes */
  const ULONG64 total = ai->cbData + size;
  if (total > 0xFFFFFFFFu || (q < 4 && (total >> (8 * q)))) { ccm_forget(k); return ST_INVALID_PARAMETER; }
  if (size) {
    /* this call's keystream: E(A_i) from the block after what the chain has done (counter 1 for the first data block) */
    const ULONG blocks = (size + 15) / 16;
    BYTE *stream = alloc((ULONG64)blocks * 16);
    if (!stream) return ST_NO_MEMORY;
    for (ULONG b = 0; b < blocks; ++b) ccm_counter(stream + 16 * b, ai->pbNonce, ai->cbNonce, ai->cbData / 16 + 1 + b);
    s = call(OP_AES, 0, 1, P(k->secret), k->secret_size, 0, P(stream), P(stream), (ULONG64)blocks * 16, 0, 0, 0);
    /* the plaintext is kept before the output is written (in and out may be the same buffer) */
    if (s >= 0 && encrypt) s = ccm_keep(k, in, size);
    if (s >= 0) for (ULONG i = 0; i < size; ++i) out[i] = (BYTE)(in[i] ^ stream[i]);
    if (s >= 0 && !encrypt) s = ccm_keep(k, out, size);
    wipe_and_release(stream, (ULONG64)blocks * 16);
    if (s < 0) { ccm_forget(k); return s; }
  }
  ai->cbData = total;
  if (!last) {
    ai->dwFlags |= BCRYPT_AUTH_MODE_IN_PROGRESS_FLAG;
    return ST_SUCCESS;
  }
  /* the end: B0 (flags, the nonce, the length), the plaintext padded to blocks, the CBC-MAC (the last block of AES-CBC from a zero IV, in
   * pieces the kernel takes), and the tag: the MAC under S0 = E(A_0) */
  ai->dwFlags &= ~(ULONG)BCRYPT_AUTH_MODE_IN_PROGRESS_FLAG;
  if (k->ccm_size % 16 && (s = ccm_keep(k, NULL, 16 - k->ccm_size % 16)) < 0) { ccm_forget(k); return s; }
  BYTE *b0 = k->ccm;
  b0[0] = (BYTE)((ai->cbAuthData ? 0x40 : 0) | ((ai->cbTag - 2) / 2) << 3 | (q - 1));
  xmemcpy(b0 + 1, ai->pbNonce, ai->cbNonce);
  for (ULONG i = 0; i < q; ++i) b0[15 - i] = i < 8 ? (BYTE)(total >> (8 * i)) : 0;
  BYTE mac[16], s0[16];
  xmemset(mac, 0, sizeof mac);
  s = ST_SUCCESS;
  for (ULONG at = 0; s >= 0 && at < k->ccm_size;) {
    const ULONG piece = k->ccm_size - at < (16u << 20) ? k->ccm_size - at : (16u << 20);
    s = call(OP_AES, 1, 1, P(k->secret), k->secret_size, P(mac), P(k->ccm + at), P(k->ccm + at), piece, 0, 0, 0);      /* (mac: the chaining value) */
    at += piece;
  }
  ccm_counter(s0, ai->pbNonce, ai->cbNonce, 0);
  if (s >= 0) s = call(OP_AES, 0, 1, P(k->secret), k->secret_size, 0, P(s0), P(s0), 16, 0, 0, 0);
  ccm_forget(k);
  if (s < 0) return s;
  for (ULONG i = 0; i < 16; ++i) mac[i] ^= s0[i];
  if (encrypt) xmemcpy(ai->pbTag, mac, ai->cbTag);
  else if (!bytes_equal(mac, ai->pbTag, ai->cbTag)) s = ST_AUTH_TAG_MISMATCH;
  xmemset(mac, 0, sizeof mac);
  xmemset(s0, 0, sizeof s0);
  return s;
}

/* AES-GCM and AES-CCM with BCRYPT_AUTHENTICATED_CIPHER_MODE_INFO. GCM takes a 12-byte nonce and tags of 12 to 16 bytes, CCM nonces of 7 to 13
 * bytes and even tags of 4 to 16 (BCRYPT_AUTH_TAG_LENGTH); the IV argument is not used. Output NULL with input is a size query; both NULL
 * is a message with no data, whose tag is made. GCM chains calls (BCRYPT_AUTH_MODE_CHAIN_CALLS_FLAG): the GHASH value is kept in pbMacContext
 * (at least 16 bytes), the AAD is taken on the first call, every call but the last gives whole blocks, and the last (the flag cleared)
 * writes or checks the tag. A decryption in one call gives out no data unless the tag is right. */
static NTSTATUS aead_crypt(Key *k, PUCHAR in, ULONG size, VOID *info, PUCHAR out, ULONG capacity, ULONG *result, ULONG flags, BOOL encrypt) {
  static BYTE nothing[16];
  BCRYPT_AUTHENTICATED_CIPHER_MODE_INFO *ai = info;
  const BOOL gcm = k->mode == M_GCM;
  if (flags & ~(ULONG)BCRYPT_BLOCK_PADDING) return ST_INVALID_PARAMETER;
  if (flags & BCRYPT_BLOCK_PADDING) {
    /* (no padding in these modes: Windows answers the padded size first, then refuses) */
    const ULONG padded = (size / 16 + 1) * 16;
    *result = padded;
    return out && capacity < padded ? ST_BUFFER_TOO_SMALL : ST_INVALID_PARAMETER;
  }
  if (!ai || ai->cbSize != sizeof *ai || ai->dwInfoVersion != 1) return ST_INVALID_PARAMETER;
  if (!ai->pbNonce || (gcm ? ai->cbNonce != 12 : ai->cbNonce < 7 || ai->cbNonce > 13)) return ST_INVALID_PARAMETER;
  if (!ai->pbTag || (gcm ? ai->cbTag < 12 || ai->cbTag > 16 : ai->cbTag < 4 || ai->cbTag > 16 || (ai->cbTag & 1))) return ST_INVALID_PARAMETER;
  if (!ai->pbAuthData && ai->cbAuthData) return ST_INVALID_PARAMETER;
  *result = size;
  if (!out && in) return ST_SUCCESS;
  if (out && capacity < size) return ST_BUFFER_TOO_SMALL;
  if (!out && size) return ST_INVALID_PARAMETER;
  const BOOL chained = (ai->dwFlags & (BCRYPT_AUTH_MODE_CHAIN_CALLS_FLAG | BCRYPT_AUTH_MODE_IN_PROGRESS_FLAG)) != 0;
  if (!gcm) {
    if (chained) return ccm_chain(k, ai, in, size, out, encrypt);
    ULONG64 w[14] = {OP_CCM, encrypt, P(k->secret), k->secret_size, P(ai->pbNonce), ai->cbNonce, P(ai->pbAuthData ? ai->pbAuthData : nothing), ai->cbAuthData,
                     P(in ? in : nothing), size, P(out ? out : nothing), P(ai->pbTag), ai->cbTag, 0};
    return NtTcosCrypto(w);
  }
  if (!chained) {
    BYTE state[16];
    xmemset(state, 0, sizeof state);
    ULONG64 w[14] = {OP_GCM_STEP, encrypt, P(k->secret), k->secret_size, P(ai->pbNonce), P(ai->pbAuthData ? ai->pbAuthData : nothing), ai->cbAuthData,
                     P(in ? in : nothing), size, P(out ? out : nothing), P(state), P(ai->pbTag), 0, 1 | ((ULONG64)ai->cbTag << 8)};
    return NtTcosCrypto(w);
  }
  if (!ai->pbMacContext || ai->cbMacContext < 16) return ST_INVALID_PARAMETER;
  const BOOL first = !(ai->dwFlags & BCRYPT_AUTH_MODE_IN_PROGRESS_FLAG), last = !(ai->dwFlags & BCRYPT_AUTH_MODE_CHAIN_CALLS_FLAG);
  if (first) { xmemset(ai->pbMacContext, 0, 16); ai->cbAAD = 0; ai->cbData = 0; }
  if (!last && size % 16) return ST_INVALID_BUFFER_SIZE;
  if (ai->cbData > 0xFFFFFFFFu - size) return ST_INVALID_PARAMETER;
  const ULONG aad = first ? ai->cbAuthData : 0;
  ULONG64 w[14] = {OP_GCM_STEP, encrypt, P(k->secret), k->secret_size, P(ai->pbNonce), P(aad ? ai->pbAuthData : nothing), aad, P(in ? in : nothing), size,
                   P(out ? out : nothing), P(ai->pbMacContext), P(ai->pbTag), (ULONG64)ai->cbAAD | ((ULONG64)ai->cbData << 32),
                   last ? 1 | ((ULONG64)ai->cbTag << 8) : 0};
  NTSTATUS s = NtTcosCrypto(w);
  if (s < 0) return s;
  ai->cbAAD += aad;
  ai->cbData += size;
  if (last) ai->dwFlags &= ~(ULONG)BCRYPT_AUTH_MODE_IN_PROGRESS_FLAG;
  else ai->dwFlags |= BCRYPT_AUTH_MODE_IN_PROGRESS_FLAG;
  return ST_SUCCESS;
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
  if (mode == M_GCM || mode == M_CCM) return aead_crypt(k, in, size, info, out, capacity, result, flags, encrypt);
  if (info) return ST_INVALID_PARAMETER;
  if (flags & ~(ULONG)BCRYPT_BLOCK_PADDING) return ST_INVALID_PARAMETER;
  BOOL pad = (flags & BCRYPT_BLOCK_PADDING) != 0;
  /* a chained mode takes its IV, or without one goes on from where the key's last call left off (Windows keeps the chaining value in the key) */
  if (mode != M_ECB && iv && iv_size < bs) return ST_INVALID_PARAMETER;
  /* ECB takes no IV: Windows still does the work with one given (and writes the output), then answers STATUS_INVALID_PARAMETER */
  const BOOL ecb_iv = mode == M_ECB && iv != 0;
  if (ecb_iv) iv = 0;
  /* CFB takes any length, but with BCRYPT_BLOCK_PADDING it is padded to whole blocks as the other modes are (Windows does so) */
  BOOL whole = mode != M_CFB || pad;
  ULONG padded = size;
  if (encrypt) {
    if (pad) padded = (size / bs + 1) * bs;
    else if (whole && size % bs) { *result = size; return ST_INVALID_BUFFER_SIZE; }
    *result = padded;
  } else {
    if (whole && (size % bs || (pad && size == 0))) { *result = size; return ST_INVALID_BUFFER_SIZE; }
    *result = size;      /* (shortened by the padding once the data is decrypted) */
  }
  if (!out) return ST_SUCCESS;
  BYTE *plain = alloc((encrypt ? padded : size) + 16);
  if (!plain) return ST_NO_MEMORY;
  NTSTATUS s;
  BYTE chain[16];
  xmemcpy(chain, iv ? iv : k->vector, bs);
  if (encrypt) {
    if (capacity < padded) { release(plain); return ST_BUFFER_TOO_SMALL; }
    if (size) xmemcpy(plain, in, size);
    for (ULONG i = size; i < padded; ++i) plain[i] = (BYTE)(padded - size);
    s = block_run(k, mode, TRUE, chain, plain, plain, padded);
    if (s >= 0) { xmemcpy(out, plain, padded); xmemcpy(k->vector, chain, bs); if (iv) xmemcpy(iv, chain, bs); }
  } else {
    /* too small for the whole input, or with padding for all of it but the last block: the input's length (Windows decrypts no further to say more) */
    if (capacity < (pad ? size - bs : size)) { release(plain); return ST_BUFFER_TOO_SMALL; }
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
        else { xmemcpy(out, plain, n); xmemcpy(k->vector, chain, bs); if (iv) xmemcpy(iv, chain, bs); }
      }
    }
  }
  wipe_and_release(plain, (encrypt ? padded : size) + 16);
  return s >= 0 && ecb_iv ? ST_INVALID_PARAMETER : s;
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
  if (k->kind == KEY_DSA) return dsa_sign(k, digest, digest_size, out, capacity, result, flags);
  if (flags) return ST_INVALID_PARAMETER;
  if (k->kind != KEY_EC || k->alg->id != A_ECDSA) return ST_NOT_SUPPORTED;
  if (!k->finalized || !k->has_priv) return ST_INVALID_HANDLE;
  DWORD fs = field_size(k->curve);
  *result = 2 * fs;
  if (!out) return ST_SUCCESS;
  if (capacity < 2 * fs) return ST_BUFFER_TOO_SMALL;
  return call(OP_EC, 4, k->curve, P(k->priv), fs, P(digest), digest_size, 0, 0, P(out), 0, 0);
}

EXPORT NTSTATUS WINAPI BCryptVerifySignature(BCRYPT_KEY_HANDLE h, VOID *padding, PUCHAR digest, ULONG digest_size, PUCHAR signature, ULONG signature_size, ULONG flags) {
  Key *k = key_of(h);
  if (!k) return ST_INVALID_HANDLE;
  if (!digest || !digest_size || !signature) return ST_INVALID_PARAMETER;
  if (k->kind == KEY_DSA) return dsa_verify(k, digest, digest_size, signature, signature_size, flags);
  if (k->kind == KEY_EC && k->alg->id == A_ECDSA) {
    if (flags) return ST_INVALID_PARAMETER;
    if (!k->finalized) return ST_INVALID_HANDLE;
    return call(OP_EC, 5, k->curve, P(k->pub), 1 + 2 * field_size(k->curve), P(digest), digest_size, P(signature), signature_size, 0, 0, 0);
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
  if (a->kind == KEY_DH || b->kind == KEY_DH) {
    /* Z = y'^x mod p, of p's size; both keys in the same group */
    if (a->kind != KEY_DH || b->kind != KEY_DH || !a->has_priv || !a->finalized || !b->finalized) return ST_INVALID_HANDLE;
    const DWORD n = a->p_size;
    if (b->p_size != n || !bytes_equal(ffc_p(a), ffc_p(b), n)) return ST_INVALID_PARAMETER;
    Secret *sd = alloc(sizeof(Secret));
    if (!sd) return ST_NO_MEMORY;
    NTSTATUS st = call(OP_FFC_POW, P(ffc_p(a)), n, P(ffc_y(b)), n, P(ffc_x(a)), n, P(sd->bytes), 1, 0, 0, 0);
    if (st < 0) { wipe_and_release(sd, sizeof *sd); return st; }
    sd->magic = MAGIC_SECRET;
    sd->alg = A_DH;
    sd->size = n;
    *out = sd;
    return ST_SUCCESS;
  }
  if (a->kind != KEY_EC || b->kind != KEY_EC || a->alg->id != A_ECDH || b->alg->id != A_ECDH || a->curve != b->curve) return ST_INVALID_HANDLE;
  if (!a->has_priv || !a->finalized || !b->finalized) return ST_INVALID_HANDLE;
  DWORD fs = field_size(a->curve);
  Secret *s = alloc(sizeof(Secret));
  if (!s) return ST_NO_MEMORY;
  NTSTATUS st = call(OP_EC, 3, a->curve, P(a->priv), fs, P(b->pub), 1 + 2 * fs, 0, 0, P(s->bytes), 0, 0);
  if (st < 0) { release(s); return st; }
  s->magic = MAGIC_SECRET;
  s->alg = A_ECDH;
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

/* ---------------------------------------------------------------------------------------------------------- key derivation functions */

/* The protocol versions of KDF_TLS_PRF_PROTOCOL (sslprovider.h) */
#define KDF_SSL2 0x0002
#define KDF_SSL3 0x0300
#define KDF_TLS1_0 0x0301
#define KDF_TLS1_1 0x0302
#define KDF_TLS1_2 0x0303
#define KDF_DTLS1_0 0xfeff
#define KDF_DTLS1_2 0xfefd

static const BYTE kNothing = 0;
/* A parameter buffer's bytes and size: none when the buffer is absent or has no data */
static const BYTE *buffer_bytes(const BCryptBuffer *b) { return b && b->pvBuffer && b->cbBuffer ? (const BYTE *)b->pvBuffer : &kNothing; }
static ULONG buffer_size(const BCryptBuffer *b) { return b && b->pvBuffer ? b->cbBuffer : 0; }
/* Every buffer of a type, one after another in the list's order (KDF_SECRET_PREPEND and KDF_SECRET_APPEND may come more than once: Windows hashes
 * them all). The total, or ~0 when it is too large; copy_buffers writes them to `to`. */
static ULONG buffers_total(BCryptBufferDesc *list, ULONG type) {
  ULONG64 n = 0;
  for (ULONG i = 0; list && i < list->cBuffers; ++i) if (list->pBuffers[i].BufferType == type) n += buffer_size(&list->pBuffers[i]);
  return n > 0x10000000u ? ~0u : (ULONG)n;
}
static BYTE *copy_buffers(BCryptBufferDesc *list, ULONG type, BYTE *to) {
  for (ULONG i = 0; list && i < list->cBuffers; ++i) {
    if (list->pBuffers[i].BufferType != type) continue;
    xmemcpy(to, buffer_bytes(&list->pBuffers[i]), buffer_size(&list->pBuffers[i]));
    to += buffer_size(&list->pBuffers[i]);
  }
  return to;
}
static void put_be32(BYTE *p, ULONG v) { p[0] = (BYTE)(v >> 24); p[1] = (BYTE)(v >> 16); p[2] = (BYTE)(v >> 8); p[3] = (BYTE)v; }
/* The hashes the HMAC- and hash-based KDFs may use (not MD2 or MD4, nor the AES MACs) */
static BOOL kdf_hash(int id) { return id >= A_MD5 && id <= A_SHA512; }

/* TLS's P_hash (RFC 5246 section 5): HMAC-hash expanded over a seed, written to out, or XORed into it when `mix` (TLS 1.0's two halves) */
static NTSTATUS p_hash(int id, const BYTE *secret, ULONG secret_size, const BYTE *seed, ULONG seed_size, BYTE *out, ULONG out_size, BOOL mix) {
  const DWORD hl = hash_length(id);
  if (seed_size > 0x7fffffffu - hl) return ST_INVALID_PARAMETER;
  BYTE *m = alloc(hl + seed_size);
  if (!m) return ST_NO_MEMORY;
  BYTE a[64], block[64];
  NTSTATUS s = hash_buffer(id, secret, secret_size, TRUE, seed, seed_size, a, 0);      /* A(1) = HMAC(secret, seed) */
  for (ULONG done = 0; s >= 0 && done < out_size;) {
    xmemcpy(m, a, hl);
    xmemcpy(m + hl, seed, seed_size);
    s = hash_buffer(id, secret, secret_size, TRUE, m, hl + seed_size, block, 0);      /* HMAC(secret, A(i) || seed) */
    if (s < 0) break;
    const ULONG n = out_size - done < hl ? out_size - done : hl;
    for (ULONG i = 0; i < n; ++i) out[done + i] = mix ? (BYTE)(out[done + i] ^ block[i]) : block[i];
    done += n;
    if (done < out_size) s = hash_buffer(id, secret, secret_size, TRUE, m, hl, a, 0);      /* A(i+1) = HMAC(secret, A(i)): m begins with A(i) */
  }
  wipe_and_release(m, hl + seed_size);
  xmemset(a, 0, sizeof a);
  xmemset(block, 0, sizeof block);
  return s;
}

/* The TLS PRF of label || seed: TLS 1.2's P_hash of one hash (RFC 5246 section 5), or TLS 1.0 and 1.1's P_MD5 of the secret's first half
 * XOR P_SHA-1 of its second half (RFC 2246 section 5; the halves share a byte when the length is odd) */
static NTSTATUS tls_prf(BOOL tls12, int id, const BYTE *secret, ULONG secret_size, const BYTE *label, ULONG label_size, const BYTE *seed, ULONG seed_size,
                        BYTE *out, ULONG out_size) {
  if (label_size > 0x10000000u || seed_size > 0x10000000u) return ST_INVALID_PARAMETER;
  const ULONG n = label_size + seed_size;
  BYTE *ls = alloc(n + 1);
  if (!ls) return ST_NO_MEMORY;
  xmemcpy(ls, label, label_size);
  xmemcpy(ls + label_size, seed, seed_size);
  NTSTATUS s;
  if (tls12) {
    s = p_hash(id, secret, secret_size, ls, n, out, out_size, FALSE);
  } else {
    const ULONG half = (secret_size + 1) / 2;
    xmemset(out, 0, out_size);
    s = p_hash(A_MD5, secret, half, ls, n, out, out_size, TRUE);
    if (s >= 0) s = p_hash(A_SHA1, secret + (secret_size - half), half, ls, n, out, out_size, TRUE);
  }
  wipe_and_release(ls, n + 1);
  if (s < 0) xmemset(out, 0, out_size);
  return s;
}

/* SSL 3.0's master secret (RFC 6101 6.1): MD5(secret || SHA-1("A" || secret || seed)) || MD5(secret || SHA-1("BB" || secret || seed)) || ... */
static NTSTATUS ssl3_prf(const BYTE *secret, ULONG secret_size, const BYTE *seed, ULONG seed_size, BYTE *out, ULONG out_size) {
  if (out_size > 26 * 16 || secret_size > 0x10000000u || seed_size > 0x10000000u) return ST_INVALID_PARAMETER;      /* ("A" to 26 Zs) */
  const ULONG cap = 26 + secret_size + seed_size + 20;
  BYTE *m = alloc(cap);
  if (!m) return ST_NO_MEMORY;
  BYTE inner[20], block[16];
  NTSTATUS s = ST_SUCCESS;
  for (ULONG round = 0, done = 0; s >= 0 && done < out_size; ++round) {
    xmemset(m, 'A' + (int)round, round + 1);
    xmemcpy(m + round + 1, secret, secret_size);
    xmemcpy(m + round + 1 + secret_size, seed, seed_size);
    s = hash_buffer(A_SHA1, 0, 0, FALSE, m, round + 1 + secret_size + seed_size, inner, 0);
    if (s < 0) break;
    xmemcpy(m, secret, secret_size);
    xmemcpy(m + secret_size, inner, sizeof inner);
    s = hash_buffer(A_MD5, 0, 0, FALSE, m, secret_size + sizeof inner, block, 0);
    if (s < 0) break;
    const ULONG n = out_size - done < 16 ? out_size - done : 16;
    xmemcpy(out + done, block, n);
    done += n;
  }
  wipe_and_release(m, cap);
  xmemset(inner, 0, sizeof inner);
  xmemset(block, 0, sizeof block);
  if (s < 0) xmemset(out, 0, out_size);
  return s;
}

/* SP 800-108's KDF in counter mode with HMAC: K(i) = HMAC(key, [i]32 || fixed), the fixed input data being Label || 0x00 || Context || [L]32 */
static NTSTATUS sp800_108_ctr_hmac(int id, const BYTE *key, ULONG key_size, const BYTE *fixed, ULONG fixed_size, BYTE *out, ULONG out_size) {
  const DWORD hl = hash_length(id);
  if (fixed_size > 0x7fffffffu - 4) return ST_INVALID_PARAMETER;
  BYTE *m = alloc(4 + fixed_size);
  if (!m) return ST_NO_MEMORY;
  xmemcpy(m + 4, fixed, fixed_size);
  BYTE block[64];
  NTSTATUS s = ST_SUCCESS;
  for (ULONG i = 1, done = 0; s >= 0 && done < out_size; ++i) {
    put_be32(m, i);
    s = hash_buffer(id, key, key_size, TRUE, m, 4 + fixed_size, block, 0);
    if (s < 0) break;
    const ULONG n = out_size - done < hl ? out_size - done : hl;
    xmemcpy(out + done, block, n);
    done += n;
  }
  wipe_and_release(m, 4 + fixed_size);
  xmemset(block, 0, sizeof block);
  if (s < 0) xmemset(out, 0, out_size);
  return s;
}

/* SP 800-56A's concatenation KDF (5.8.1): H([i]32 || Z || OtherInfo) for i = 1, 2, ... */
static NTSTATUS sp800_56a_concat(int id, const BYTE *z, ULONG z_size, const BYTE *other, ULONG other_size, BYTE *out, ULONG out_size) {
  const DWORD hl = hash_length(id);
  if (z_size > 0x10000000u || other_size > 0x10000000u) return ST_INVALID_PARAMETER;
  const ULONG n = 4 + z_size + other_size;
  BYTE *m = alloc(n);
  if (!m) return ST_NO_MEMORY;
  xmemcpy(m + 4, z, z_size);
  xmemcpy(m + 4 + z_size, other, other_size);
  BYTE block[64];
  NTSTATUS s = ST_SUCCESS;
  for (ULONG i = 1, done = 0; s >= 0 && done < out_size; ++i) {
    put_be32(m, i);
    s = hash_buffer(id, 0, 0, FALSE, m, n, block, 0);
    if (s < 0) break;
    const ULONG c = out_size - done < hl ? out_size - done : hl;
    xmemcpy(out + done, block, c);
    done += c;
  }
  wipe_and_release(m, n);
  xmemset(block, 0, sizeof block);
  if (s < 0) xmemset(out, 0, out_size);
  return s;
}

/* SP 800-56A's OtherInfo from the parameters: AlgorithmID || PartyUInfo || PartyVInfo (all three required) || SuppPubInfo || SuppPrivInfo */
static NTSTATUS concat_other_info(BCryptBufferDesc *params, BYTE **out, ULONG *size) {
  static const ULONG types[] = {KDF_ALGORITHMID, KDF_PARTYUINFO, KDF_PARTYVINFO, KDF_SUPPPUBINFO, KDF_SUPPPRIVINFO};
  BCryptBuffer *b[5];
  ULONG total = 0;
  for (int i = 0; i < 5; ++i) {
    b[i] = find_buffer(params, types[i]);
    if (i < 3 && !b[i]) return ST_INVALID_PARAMETER;
    if (buffer_size(b[i]) > 0x10000000u - total) return ST_INVALID_PARAMETER;
    total += buffer_size(b[i]);
  }
  BYTE *m = alloc(total + 1);
  if (!m) return ST_NO_MEMORY;
  ULONG at = 0;
  for (int i = 0; i < 5; ++i) {
    xmemcpy(m + at, buffer_bytes(b[i]), buffer_size(b[i]));
    at += buffer_size(b[i]);
  }
  *out = m;
  *size = total;
  return ST_SUCCESS;
}

/* CryptDeriveKey's key from a digest (CryptoAPI): the digest itself, or, when more is wanted than it holds (or `expand`: an AES or triple DES
 * key from a hash outside SHA-2), the hash of the digest XORed into 64 bytes of 0x36 followed by the hash of it XORed into 64 bytes of 0x5c */
static NTSTATUS capi_key(int id, const BYTE *digest, BOOL expand, BYTE *out, ULONG out_size) {
  const DWORD hl = hash_length(id);
  if (out_size > 2 * hl) return ST_INVALID_PARAMETER;
  if (!expand && out_size <= hl) {
    xmemcpy(out, digest, out_size);
    return ST_SUCCESS;
  }
  BYTE pad[64], both[128];
  NTSTATUS s = ST_SUCCESS;
  for (int half = 0; half < 2 && s >= 0; ++half) {
    for (DWORD i = 0; i < sizeof pad; ++i) pad[i] = (BYTE)((half ? 0x5c : 0x36) ^ (i < hl ? digest[i] : 0));
    s = hash_buffer(id, 0, 0, FALSE, pad, sizeof pad, both + half * hl, 0);
  }
  if (s >= 0) xmemcpy(out, both, out_size);
  xmemset(pad, 0, sizeof pad);
  xmemset(both, 0, sizeof both);
  return s;
}

EXPORT NTSTATUS WINAPI BCryptDeriveKey(BCRYPT_SECRET_HANDLE h, LPCWSTR kdf, BCryptBufferDesc *params, PUCHAR out, ULONG capacity, ULONG *result, ULONG flags) {
  Secret *sec = (Secret *)h;
  if (!sec || (ULONG_PTR)h < 0x10000 || sec->magic != MAGIC_SECRET) return ST_INVALID_HANDLE;
  if (!kdf || !result || (flags & ~(ULONG)KDF_USE_SECRET_AS_HMAC_KEY_FLAG)) return ST_INVALID_PARAMETER;
  if (wide_equal(kdf, BCRYPT_KDF_RAW_SECRET)) {
    *result = sec->size;
    if (!out) return ST_SUCCESS;
    if (capacity < sec->size) return ST_BUFFER_TOO_SMALL;
    for (DWORD i = 0; i < sec->size; ++i) out[i] = sec->bytes[sec->size - 1 - i];      /* (the raw secret is little endian) */
    return ST_SUCCESS;
  }
  /* (every other KDF takes the secret big-endian, as it is kept) */
  if (wide_equal(kdf, BCRYPT_KDF_HASH) || wide_equal(kdf, BCRYPT_KDF_HMAC)) {
    const BOOL is_hmac = wide_equal(kdf, BCRYPT_KDF_HMAC);
    int id = hash_from_buffer(find_buffer(params, KDF_HASH_ALGORITHM), A_SHA1);
    if (!id) return ST_NOT_SUPPORTED;      /* (a name that is not a hash, RNG included) */
    BCryptBuffer *hk = find_buffer(params, KDF_HMAC_KEY);
    /* KDF_USE_SECRET_AS_HMAC_KEY_FLAG: the secret is HMAC's key as well as its message, in place of a KDF_HMAC_KEY */
    if ((flags & KDF_USE_SECRET_AS_HMAC_KEY_FLAG) && (!is_hmac || hk)) return ST_INVALID_PARAMETER;
    DWORD hl = hash_length(id);
    *result = hl;
    if (!out) return ST_SUCCESS;
    /* a smaller buffer takes the digest's first bytes (Windows truncates, and reports the length written) */
    const DWORD give_n = capacity < hl ? capacity : hl;
    BYTE digest[64];
    ULONG pre_n = buffers_total(params, KDF_SECRET_PREPEND), app_n = buffers_total(params, KDF_SECRET_APPEND);
    if (pre_n == ~0u || app_n == ~0u) return ST_INVALID_PARAMETER;
    BYTE *m = alloc(pre_n + sec->size + app_n + 1);
    if (!m) return ST_NO_MEMORY;
    BYTE *at = copy_buffers(params, KDF_SECRET_PREPEND, m);
    xmemcpy(at, sec->bytes, sec->size);
    copy_buffers(params, KDF_SECRET_APPEND, at + sec->size);
    NTSTATUS s;
    if (!is_hmac) s = hash_buffer(id, 0, 0, FALSE, m, pre_n + sec->size + app_n, digest, 0);
    else if (flags & KDF_USE_SECRET_AS_HMAC_KEY_FLAG) s = hash_buffer(id, sec->bytes, sec->size, TRUE, m, pre_n + sec->size + app_n, digest, 0);
    else s = hash_buffer(id, buffer_bytes(hk), buffer_size(hk), TRUE, m, pre_n + sec->size + app_n, digest, 0);
    wipe_and_release(m, pre_n + sec->size + app_n + 1);
    if (s >= 0) {
      xmemcpy(out, digest, give_n);
      *result = give_n;
    }
    xmemset(digest, 0, sizeof digest);
    return s;
  }
  if (flags) return ST_INVALID_PARAMETER;      /* (the flag belongs to BCRYPT_KDF_HMAC) */
  if (wide_equal(kdf, BCRYPT_KDF_TLS_PRF)) {
    /* the 48-byte master secret from the pre-master secret, the label and the 64 bytes of client and server random */
    BCryptBuffer *label = find_buffer(params, KDF_TLS_PRF_LABEL), *seed = find_buffer(params, KDF_TLS_PRF_SEED), *proto = find_buffer(params, KDF_TLS_PRF_PROTOCOL);
    if (!label || !seed || buffer_size(seed) != 64) return ST_INVALID_PARAMETER;
    DWORD version = KDF_TLS1_0;      /* (the PRF bcrypt had before it took a protocol) */
    if (proto) {
      if (buffer_size(proto) != sizeof(DWORD)) return ST_INVALID_PARAMETER;
      xmemcpy(&version, proto->pvBuffer, sizeof version);
    }
    int id = A_SHA256;
    if (version == KDF_TLS1_2 || version == KDF_DTLS1_2) {
      id = hash_from_buffer(find_buffer(params, KDF_HASH_ALGORITHM), A_SHA256);
      if (id != A_SHA256 && id != A_SHA384 && id != A_SHA512) return ST_NOT_SUPPORTED;
    } else if (version == KDF_SSL2) {
      return ST_NOT_SUPPORTED;      /* (SSL 2.0 has no PRF: its keys are MD5 hashes of the master key, made by the protocol itself) */
    } else if (version != KDF_SSL3 && version != KDF_TLS1_0 && version != KDF_TLS1_1 && version != KDF_DTLS1_0) {
      return ST_INVALID_PARAMETER;
    }
    *result = 48;
    if (!out) return ST_SUCCESS;
    if (capacity < 48) return ST_BUFFER_TOO_SMALL;
    if (version == KDF_SSL3) return ssl3_prf(sec->bytes, sec->size, buffer_bytes(seed), 64, out, 48);
    return tls_prf(version == KDF_TLS1_2 || version == KDF_DTLS1_2, id, sec->bytes, sec->size, buffer_bytes(label), buffer_size(label), buffer_bytes(seed), 64, out, 48);
  }
  if (wide_equal(kdf, BCRYPT_KDF_SP80056A_CONCAT)) {
    int id = hash_from_buffer(find_buffer(params, KDF_HASH_ALGORITHM), A_SHA1);
    if (!kdf_hash(id)) return ST_NOT_SUPPORTED;
    BYTE *other;
    ULONG other_size;
    NTSTATUS s = concat_other_info(params, &other, &other_size);
    if (s < 0) return s;
    if (!out || !capacity) s = ST_INVALID_PARAMETER;      /* (the caller chooses the length: there is none to report) */
    else s = sp800_56a_concat(id, sec->bytes, sec->size, other, other_size, out, capacity);
    wipe_and_release(other, other_size + 1);
    if (s >= 0) *result = capacity;
    return s;
  }
  if (wide_equal(kdf, BCRYPT_KDF_HKDF)) {
    int id = hash_from_buffer(find_buffer(params, KDF_HASH_ALGORITHM), A_SHA1);
    if (!kdf_hash(id)) return ST_NOT_SUPPORTED;
    if (!out || !capacity) return ST_INVALID_PARAMETER;
    if (capacity > 255 * hash_length(id)) return ST_INVALID_PARAMETER;      /* (RFC 5869: at most 255 blocks) */
    BCryptBuffer *salt = find_buffer(params, KDF_HKDF_SALT), *info = find_buffer(params, KDF_HKDF_INFO);
    NTSTATUS s = call(OP_HKDF, kernel_hash_of(id), 0, P(sec->bytes), sec->size, P(buffer_bytes(salt)), buffer_size(salt), P(buffer_bytes(info)), buffer_size(info), capacity,
                      P(out), 0);
    if (s >= 0) *result = capacity;
    return s;
  }
  return ST_NOT_SUPPORTED;
}

/* BCryptDeriveKeyCapi: CryptDeriveKey's key from a hash object, which it finishes. hTargetAlg says what the key is for: AES and triple DES
 * keys from a hash outside SHA-2 always take the expansion, as in CryptoAPI. */
EXPORT NTSTATUS WINAPI BCryptDeriveKeyCapi(BCRYPT_HASH_HANDLE h, BCRYPT_ALG_HANDLE target, PUCHAR out, ULONG size, ULONG flags) {
  if (!h) return ST_INVALID_PARAMETER;
  Hash *x = hash_of(h);
  if (!x || x->spent) return ST_INVALID_HANDLE;
  if (!out || !size || flags) return ST_INVALID_PARAMETER;
  Alg *t = 0;
  if (target) {
    t = alg_of(target);
    if (!t) return ST_INVALID_HANDLE;
  }
  const int id = x->alg->id;
  const DWORD hl = hash_length(id);
  if (!hl || is_mac(id)) return ST_NOT_SUPPORTED;
  if (size > 2 * hl) return ST_INVALID_PARAMETER;
  BYTE digest[64];
  NTSTATUS s = BCryptFinishHash(h, digest, hl, 0);
  if (s < 0) return s;
  x->spent = TRUE;      /* (the hash is used up: Windows answers STATUS_INVALID_HANDLE from then on) */
  const BOOL sha2 = id == A_SHA256 || id == A_SHA384 || id == A_SHA512;
  const BOOL expand = t && !sha2 && (t->id == A_AES || t->id == A_3DES || t->id == A_3DES_112);
  s = capi_key(id, digest, expand, out, size);
  xmemset(digest, 0, sizeof digest);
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
  const int alg = k->alg->id;
  if (alg == A_PBKDF2) {
    BCryptBuffer *it = find_buffer(params, KDF_ITERATION_COUNT), *salt = find_buffer(params, KDF_SALT);
    int id = hash_from_buffer(find_buffer(params, KDF_HASH_ALGORITHM), A_SHA1);
    if (!it || it->cbBuffer != 8 || !id || id == A_MD4) return ST_INVALID_PARAMETER;
    *result = out_size;
    return call(OP_PBKDF2, kernel_hash_of(id), P(k->secret), k->secret_size, salt ? P(salt->pvBuffer) : P(&nothing), salt ? salt->cbBuffer : 0, *(ULONGLONG *)it->pvBuffer, P(out), out_size, 0, 0, 0);
  }
  if (alg == A_HKDF) {
    BCryptBuffer *info = find_buffer(params, KDF_HKDF_INFO);
    int id = k->hash > 0 ? k->hash : A_SHA256;
    if (!k->finalized) return ST_INVALID_PARAMETER;
    *result = out_size;
    return call(OP_HKDF, kernel_hash_of(id), k->prk, P(k->secret), k->secret_size, k->salt ? P(k->salt) : P(&nothing), k->salt_size, info ? P(info->pvBuffer) : P(&nothing), info ? info->cbBuffer : 0, out_size,
                P(out), 0);
  }
  if (alg == A_TLS11_KDF || alg == A_TLS12_KDF) {
    /* the TLS PRF of the key's secret over KDF_TLS_PRF_LABEL (optional) and KDF_TLS_PRF_SEED, as long as asked for */
    BCryptBuffer *label = find_buffer(params, KDF_TLS_PRF_LABEL), *seed = find_buffer(params, KDF_TLS_PRF_SEED);
    if (!seed) return ST_INVALID_PARAMETER;
    int id = A_SHA256;
    if (alg == A_TLS12_KDF) {
      id = hash_from_buffer(find_buffer(params, KDF_HASH_ALGORITHM), A_SHA256);
      if (!kdf_hash(id)) return ST_INVALID_PARAMETER;
    }
    NTSTATUS s = tls_prf(alg == A_TLS12_KDF, id, k->secret, k->secret_size, buffer_bytes(label), buffer_size(label), buffer_bytes(seed), buffer_size(seed), out, out_size);
    if (s >= 0) *result = out_size;
    return s;
  }
  if (alg == A_SP800108) {
    /* KDF_HASH_ALGORITHM is required; the fixed data is KDF_GENERIC_PARAMETER, or Label || 0x00 || Context || [L]32 made of KDF_LABEL and KDF_CONTEXT */
    int id = hash_from_buffer(find_buffer(params, KDF_HASH_ALGORITHM), 0);
    if (!kdf_hash(id)) return ST_INVALID_PARAMETER;
    if (out_size > 0x1fffffffu) return ST_INVALID_PARAMETER;      /* (L, the length in bits, is 32 bits) */
    BCryptBuffer *generic = find_buffer(params, KDF_GENERIC_PARAMETER), *label = find_buffer(params, KDF_LABEL), *context = find_buffer(params, KDF_CONTEXT);
    NTSTATUS s;
    if (generic) {
      if (label || context) return ST_INVALID_PARAMETER;
      s = sp800_108_ctr_hmac(id, k->secret, k->secret_size, buffer_bytes(generic), buffer_size(generic), out, out_size);
    } else {
      const ULONG ln = buffer_size(label), cn = buffer_size(context);
      if (ln > 0x10000000u || cn > 0x10000000u) return ST_INVALID_PARAMETER;
      const ULONG n = ln + 1 + cn + 4;
      BYTE *fixed = alloc(n);
      if (!fixed) return ST_NO_MEMORY;
      xmemcpy(fixed, buffer_bytes(label), ln);
      fixed[ln] = 0;
      xmemcpy(fixed + ln + 1, buffer_bytes(context), cn);
      put_be32(fixed + ln + 1 + cn, out_size * 8);
      s = sp800_108_ctr_hmac(id, k->secret, k->secret_size, fixed, n, out, out_size);
      wipe_and_release(fixed, n);
    }
    if (s >= 0) *result = out_size;
    return s;
  }
  if (alg == A_SP80056A) {
    int id = hash_from_buffer(find_buffer(params, KDF_HASH_ALGORITHM), 0);
    if (!kdf_hash(id)) return ST_INVALID_PARAMETER;
    BYTE *other;
    ULONG other_size;
    NTSTATUS s = concat_other_info(params, &other, &other_size);
    if (s < 0) return s;
    s = sp800_56a_concat(id, k->secret, k->secret_size, other, other_size, out, out_size);
    wipe_and_release(other, other_size + 1);
    if (s >= 0) *result = out_size;
    return s;
  }
  if (alg == A_CAPI_KDF) {
    /* CryptDeriveKey's key from the hash of the key's secret: at most twice the hash's length */
    int id = hash_from_buffer(find_buffer(params, KDF_HASH_ALGORITHM), A_SHA1);
    if (!kdf_hash(id)) return ST_INVALID_PARAMETER;
    if (out_size > 2 * hash_length(id)) return ST_INVALID_PARAMETER;
    BYTE digest[64];
    NTSTATUS s = hash_buffer(id, 0, 0, FALSE, k->secret, k->secret_size, digest, 0);
    if (s >= 0) s = capi_key(id, digest, FALSE, out, out_size);
    xmemset(digest, 0, sizeof digest);
    if (s >= 0) *result = out_size;
    return s;
  }
  return ST_NOT_SUPPORTED;
}

/* ----------------------------------------------------------------------------------------------------------------------------- the rest */

EXPORT VOID WINAPI BCryptFreeBuffer(PVOID buffer) { release(buffer); }

/* The algorithms: their names, their interface class (BCRYPT_*_INTERFACE: cipher 1, hash 2, asymmetric encryption 3, secret agreement 4,
 * signature 5, rng 6, key derivation 7) and operations (BCRYPT_*_OPERATION: cipher 1, hash 2, asymmetric encryption 4, secret agreement 8,
 * signature 16, rng 32, key derivation 64). */
static const struct { const WCHAR *name; ULONG cls, ops; } kAlgorithms[] = {
    {L"AES", 1, 1}, {L"RC4", 1, 1}, {L"DES", 1, 1}, {L"3DES", 1, 1}, {L"3DES_112", 1, 1}, {L"DESX", 1, 1}, {L"RC2", 1, 1}, {L"MD2", 2, 2}, {L"MD4", 2, 2}, {L"MD5", 2, 2},
    {L"SHA1", 2, 2}, {L"SHA256", 2, 2}, {L"SHA384", 2, 2}, {L"SHA512", 2, 2}, {L"AES-CMAC", 2, 2}, {L"AES-GMAC", 2, 2}, {L"RSA", 3, 4 | 16}, {L"ECDH_P256", 4, 8},
    {L"ECDH_P384", 4, 8}, {L"ECDH_P521", 4, 8}, {L"ECDH", 4, 8}, {L"DH", 4, 8}, {L"DSA", 5, 16}, {L"ECDSA_P256", 5, 16}, {L"ECDSA_P384", 5, 16}, {L"ECDSA_P521", 5, 16},
    {L"ECDSA", 5, 16}, {L"RNG", 6, 32}, {L"PBKDF2", 7, 64}, {L"HKDF", 7, 64}, {L"CAPI_KDF", 7, 64}, {L"SP800_108_CTR_HMAC", 7, 64}, {L"SP800_56A_CONCAT", 7, 64},
    {L"TLS1_1_KDF", 7, 64}, {L"TLS1_2_KDF", 7, 64}};

/* BCryptEnumAlgorithms: the algorithms that have any of the operations asked for (all of them for 0). */
EXPORT NTSTATUS WINAPI BCryptEnumAlgorithms(ULONG operations, ULONG *count, BCRYPT_ALGORITHM_IDENTIFIER **list, ULONG flags) {
  if (!count || !list || flags || (operations & ~(ULONG)0x7f)) return ST_INVALID_PARAMETER;      /* (the seven BCRYPT_*_OPERATION bits) */
  ULONG n = 0, chars = 0;
  for (ULONG i = 0; i < sizeof kAlgorithms / sizeof kAlgorithms[0]; ++i) if (!operations || (kAlgorithms[i].ops & operations)) { ++n; chars += wide_size(kAlgorithms[i].name); }
  BYTE *block = alloc(n * sizeof(BCRYPT_ALGORITHM_IDENTIFIER) + chars + 1);
  if (!block) return ST_NO_MEMORY;
  BCRYPT_ALGORITHM_IDENTIFIER *id = (BCRYPT_ALGORITHM_IDENTIFIER *)block;
  WCHAR *text = (WCHAR *)(block + n * sizeof(BCRYPT_ALGORITHM_IDENTIFIER));
  ULONG at = 0;
  for (ULONG i = 0; i < sizeof kAlgorithms / sizeof kAlgorithms[0]; ++i) {
    if (operations && !(kAlgorithms[i].ops & operations)) continue;
    DWORD sz = wide_size(kAlgorithms[i].name);
    xmemcpy(text, kAlgorithms[i].name, sz);
    id[at].pszName = text;
    id[at].dwClass = kAlgorithms[i].cls;
    id[at].dwFlags = 0;
    text += sz / 2;
    ++at;
  }
  *count = n;
  *list = id;
  return ST_SUCCESS;
}

/* ------------------------------------------------------------------------------------------------------------------------- provider interfaces */

/* The function tables of the CNG provider interface (bcrypt_provider.h of the Cryptographic Provider Development Kit), which bcrypt.dll hands out
 * for the Microsoft Primitive Provider: GetCipherInterface and the others give a provider's table for an algorithm of that interface class, and
 * its functions are this DLL's own, called the way a provider's are (OpenAlgorithmProvider takes no implementation name). The layouts are the
 * kit's: a BCRYPT_INTERFACE_VERSION, then the functions in its order. The hash table is version 2 (it has the multi-hash functions). */
typedef NTSTATUS(WINAPI *OpenFn)(BCRYPT_ALG_HANDLE *, LPCWSTR, ULONG);
typedef struct { BCRYPT_INTERFACE_VERSION version; OpenFn open; void *get_property, *set_property, *close, *generate_key, *encrypt, *decrypt, *import_key, *export_key,
                 *duplicate_key, *destroy_key; } CipherTable;
typedef struct { BCRYPT_INTERFACE_VERSION version; OpenFn open; void *get_property, *set_property, *close, *create_hash, *hash_data, *finish_hash, *duplicate_hash,
                 *destroy_hash, *create_multi_hash, *process_multi_operations; } HashTable;
typedef struct { BCRYPT_INTERFACE_VERSION version; OpenFn open; void *get_property, *set_property, *close, *generate_key_pair, *finalize_key_pair, *encrypt, *decrypt,
                 *import_key_pair, *export_key, *destroy_key, *sign_hash, *verify_signature; } AsymmetricTable;
typedef struct { BCRYPT_INTERFACE_VERSION version; OpenFn open; void *get_property, *set_property, *close, *gen_random; } RngTable;
typedef struct { BCRYPT_INTERFACE_VERSION version; OpenFn open; void *get_property, *set_property, *close, *secret_agreement, *derive_key, *destroy_secret,
                 *generate_key_pair, *finalize_key_pair, *import_key_pair, *export_key, *destroy_key; } SecretAgreementTable;
typedef struct { BCRYPT_INTERFACE_VERSION version; OpenFn open; void *get_property, *set_property, *close, *generate_key_pair, *finalize_key_pair, *sign_hash,
                 *verify_signature, *import_key_pair, *export_key, *destroy_key; } SignatureTable;

static NTSTATUS WINAPI provider_open(BCRYPT_ALG_HANDLE *out, LPCWSTR id, ULONG flags) { return BCryptOpenAlgorithmProvider(out, id, MS_PRIMITIVE_PROVIDER, flags); }

static CipherTable g_cipher_table = {{1, 0}, provider_open, (void *)BCryptGetProperty, (void *)BCryptSetProperty, (void *)BCryptCloseAlgorithmProvider,
                                     (void *)BCryptGenerateSymmetricKey, (void *)BCryptEncrypt, (void *)BCryptDecrypt, (void *)BCryptImportKey, (void *)BCryptExportKey,
                                     (void *)BCryptDuplicateKey, (void *)BCryptDestroyKey};
static HashTable g_hash_table = {{2, 0}, provider_open, (void *)BCryptGetProperty, (void *)BCryptSetProperty, (void *)BCryptCloseAlgorithmProvider, (void *)BCryptCreateHash,
                                 (void *)BCryptHashData, (void *)BCryptFinishHash, (void *)BCryptDuplicateHash, (void *)BCryptDestroyHash, (void *)BCryptCreateMultiHash,
                                 (void *)BCryptProcessMultiOperations};
static AsymmetricTable g_asymmetric_table = {{1, 0}, provider_open, (void *)BCryptGetProperty, (void *)BCryptSetProperty, (void *)BCryptCloseAlgorithmProvider,
                                             (void *)BCryptGenerateKeyPair, (void *)BCryptFinalizeKeyPair, (void *)BCryptEncrypt, (void *)BCryptDecrypt,
                                             (void *)BCryptImportKeyPair, (void *)BCryptExportKey, (void *)BCryptDestroyKey, (void *)BCryptSignHash, (void *)BCryptVerifySignature};
static RngTable g_rng_table = {{1, 0}, provider_open, (void *)BCryptGetProperty, (void *)BCryptSetProperty, (void *)BCryptCloseAlgorithmProvider, (void *)BCryptGenRandom};
static SecretAgreementTable g_secret_table = {{1, 0}, provider_open, (void *)BCryptGetProperty, (void *)BCryptSetProperty, (void *)BCryptCloseAlgorithmProvider,
                                              (void *)BCryptSecretAgreement, (void *)BCryptDeriveKey, (void *)BCryptDestroySecret, (void *)BCryptGenerateKeyPair,
                                              (void *)BCryptFinalizeKeyPair, (void *)BCryptImportKeyPair, (void *)BCryptExportKey, (void *)BCryptDestroyKey};
static SignatureTable g_signature_table = {{1, 0}, provider_open, (void *)BCryptGetProperty, (void *)BCryptSetProperty, (void *)BCryptCloseAlgorithmProvider,
                                           (void *)BCryptGenerateKeyPair, (void *)BCryptFinalizeKeyPair, (void *)BCryptSignHash, (void *)BCryptVerifySignature,
                                           (void *)BCryptImportKeyPair, (void *)BCryptExportKey, (void *)BCryptDestroyKey};

/* The checks every Get*Interface makes: the provider is the primitive one (or none named), the algorithm one of the class's (RSA_SIGN is the
 * signature interface's RSA), no flags. */
static NTSTATUS interface_for(LPCWSTR provider, LPCWSTR id, void *out, ULONG flags, ULONG cls) {
  if (!out || flags) return ST_INVALID_PARAMETER;
  if (provider && !wide_equal(provider, MS_PRIMITIVE_PROVIDER)) return ST_NOT_FOUND;
  if (cls == BCRYPT_RNG_INTERFACE) return ST_SUCCESS;
  if (!id) return ST_INVALID_PARAMETER;
  if (cls == BCRYPT_SIGNATURE_INTERFACE && wide_equal(id, L"RSA_SIGN")) return ST_SUCCESS;
  for (ULONG i = 0; i < sizeof kAlgorithms / sizeof kAlgorithms[0]; ++i)
    if (wide_equal(id, kAlgorithms[i].name)) return kAlgorithms[i].cls == cls ? ST_SUCCESS : ST_NOT_SUPPORTED;
  return ST_NOT_FOUND;
}

EXPORT NTSTATUS WINAPI GetCipherInterface(LPCWSTR provider, LPCWSTR id, CipherTable **out, ULONG flags) {
  NTSTATUS s = interface_for(provider, id, out, flags, BCRYPT_CIPHER_INTERFACE);
  if (s >= 0) *out = &g_cipher_table;
  return s;
}
EXPORT NTSTATUS WINAPI GetHashInterface(LPCWSTR provider, LPCWSTR id, HashTable **out, ULONG flags) {
  NTSTATUS s = interface_for(provider, id, out, flags, BCRYPT_HASH_INTERFACE);
  if (s >= 0) *out = &g_hash_table;
  return s;
}
EXPORT NTSTATUS WINAPI GetAsymmetricEncryptionInterface(LPCWSTR provider, LPCWSTR id, AsymmetricTable **out, ULONG flags) {
  NTSTATUS s = interface_for(provider, id, out, flags, BCRYPT_ASYMMETRIC_ENCRYPTION_INTERFACE);
  if (s >= 0) *out = &g_asymmetric_table;
  return s;
}
EXPORT NTSTATUS WINAPI GetRngInterface(LPCWSTR provider, RngTable **out, ULONG flags) {
  NTSTATUS s = interface_for(provider, NULL, out, flags, BCRYPT_RNG_INTERFACE);
  if (s >= 0) *out = &g_rng_table;
  return s;
}
EXPORT NTSTATUS WINAPI GetSecretAgreementInterface(LPCWSTR provider, LPCWSTR id, SecretAgreementTable **out, ULONG flags) {
  NTSTATUS s = interface_for(provider, id, out, flags, BCRYPT_SECRET_AGREEMENT_INTERFACE);
  if (s >= 0) *out = &g_secret_table;
  return s;
}
EXPORT NTSTATUS WINAPI GetSignatureInterface(LPCWSTR provider, LPCWSTR id, SignatureTable **out, ULONG flags) {
  NTSTATUS s = interface_for(provider, id, out, flags, BCRYPT_SIGNATURE_INTERFACE);
  if (s >= 0) *out = &g_signature_table;
  return s;
}

/* LSA's registration of its auditing callbacks (lsass calls it at start). The function and its table are not documented in any SDK or the
 * provider kit, and nothing here audits cryptographic operations (there is no LSA audit log to send events to): it refuses with
 * STATUS_NOT_SUPPORTED rather than take a table it could not call correctly. An open gap, listed in docs/WindowsUserMode.md. */
EXPORT NTSTATUS WINAPI BCryptSetAuditingInterface(void *table) {
  (void)table;
  return ST_NOT_SUPPORTED;
}

#include "config.inc"

BOOL WINAPI DllMain(HINSTANCE module, DWORD reason, LPVOID reserved) { (void)module; (void)reason; (void)reserved; return TRUE; }
