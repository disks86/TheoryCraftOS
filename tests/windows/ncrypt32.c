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

/* ncrypt.dll's Microsoft Software Key Storage Provider (src/Windows/ncrypt), for tests/wow64_qemu.sh: as ncrypt32, a 32-bit program, and built for x86-64
 * as well (ncrypt64). First what Chrome's elevation service does for app-bound encryption: open the provider, open a machine key by name, find it is not
 * there (NTE_BAD_KEYSET), create it as an AES key, set its export policy, finalize it, and encrypt and decrypt 32 bytes with no padding information (AES-CBC,
 * a zero IV). A second process (this program started again with "reopen <ciphertext>") opens the key from disk and decrypts what the first one encrypted.
 * Then AES against the FIPS-197 vector, RSA (generation, PKCS#1 and PSS signatures checked by bcrypt.dll too, OAEP and PKCS#1 encryption), ECDSA P-256,
 * ECDH between two keys, the enumerations, and what must fail: a key that is not there, the export policy, a key used before it is finalized, wrong
 * signatures. Ends with exit code 42 if every check passed.
 *   i686-w64-mingw32-gcc -O1 -o ncrypt32.exe tests/windows/ncrypt32.c -lncrypt -lbcrypt */
#include <stdio.h>
#include <string.h>
#include <windows.h>
#include <bcrypt.h>
#include <ncrypt.h>

#ifdef _WIN64
#define NAME "ncrypt64"
#define KEY_NAME L"TheoryCraftOS ncrypt64 key1"
#else
#define NAME "ncrypt32"
#define KEY_NAME L"TheoryCraftOS ncrypt32 key1"
#endif
#ifndef STATUS_NOT_SUPPORTED
#define STATUS_NOT_SUPPORTED ((NTSTATUS)0xC00000BB)
#endif

static int g_passed, g_failed;
static void check(int ok, const char *what) {
  printf(ok ? NAME ": ok: %s\n" : NAME ": FAILED: %s\n", what);
  if (ok) ++g_passed; else ++g_failed;
}
static void check_status(SECURITY_STATUS got, SECURITY_STATUS wanted, const char *what) {
  char line[300];
  snprintf(line, sizeof line, "%s (0x%08lx, wanted 0x%08lx)", what, (unsigned long)got, (unsigned long)wanted);
  check(got == wanted, line);
}

static void to_hex(const BYTE *data, DWORD size, char *out) {
  static const char digits[] = "0123456789abcdef";
  for (DWORD i = 0; i < size; ++i) { out[2 * i] = digits[data[i] >> 4]; out[2 * i + 1] = digits[data[i] & 15]; }
  out[2 * size] = 0;
}
static DWORD from_hex(const char *text, BYTE *out, DWORD capacity) {
  DWORD n = 0;
  while (text[0] && text[1] && n < capacity) {
    unsigned v;
    if (sscanf(text, "%2x", &v) != 1) break;
    out[n++] = (BYTE)v;
    text += 2;
  }
  return n;
}

static const BYTE kSecret[32] = "app-bound key for TheoryCraftOS";      /* (31 characters and the terminator: two AES blocks) */

/* The second process: the key Chrome's flow made, opened from disk by name. */
static int reopen(const char *hex) {
  BYTE cipher[64];
  const DWORD cipher_size = from_hex(hex, cipher, sizeof cipher);
  NCRYPT_PROV_HANDLE provider = 0;
  NCRYPT_KEY_HANDLE key = 0;
  check_status(NCryptOpenStorageProvider(&provider, MS_KEY_STORAGE_PROVIDER, 0), ERROR_SUCCESS, "reopen: NCryptOpenStorageProvider");
  check_status(NCryptOpenKey(provider, &key, KEY_NAME, 0, NCRYPT_MACHINE_KEY_FLAG), ERROR_SUCCESS, "reopen: NCryptOpenKey of the machine key from disk");
  BYTE plain[64] = {0};
  DWORD plain_size = 0;
  check_status(NCryptDecrypt(key, cipher, cipher_size, NULL, plain, sizeof plain, &plain_size, NCRYPT_SILENT_FLAG), ERROR_SUCCESS, "reopen: NCryptDecrypt");
  check(cipher_size == 32 && plain_size == 32 && memcmp(plain, kSecret, 32) == 0, "reopen: what the first process encrypted comes back");
  WCHAR algorithm[32] = {0};
  DWORD size = 0;
  check(NCryptGetProperty(key, NCRYPT_ALGORITHM_PROPERTY, (BYTE *)algorithm, sizeof algorithm, &size, 0) == ERROR_SUCCESS && wcscmp(algorithm, L"AES") == 0,
        "reopen: the key is still an AES key");
  DWORD length = 0;
  check(NCryptGetProperty(key, NCRYPT_LENGTH_PROPERTY, (BYTE *)&length, sizeof length, &size, 0) == ERROR_SUCCESS && length == 256, "reopen: of 256 bits");
  NCryptFreeObject(key);
  NCryptFreeObject(provider);
  printf(g_failed == 0 ? NAME ": reopen: all %d checks passed\n" : NAME ": reopen: %d checks passed, some FAILED\n", g_passed);
  fflush(stdout);
  return g_failed == 0 ? 42 : 1;
}

static int run_reopen(const BYTE *cipher, DWORD size) {
  char hex[200], self[MAX_PATH], line[MAX_PATH + 220];
  to_hex(cipher, size, hex);
  GetModuleFileNameA(NULL, self, sizeof self);
  snprintf(line, sizeof line, "\"%s\" reopen %s", self, hex);
  STARTUPINFOA startup = {sizeof startup};
  PROCESS_INFORMATION info;
  if (!CreateProcessA(NULL, line, NULL, NULL, FALSE, 0, NULL, NULL, &startup, &info)) return -1;
  WaitForSingleObject(info.hProcess, 60000);
  DWORD code = 0;
  GetExitCodeProcess(info.hProcess, &code);
  CloseHandle(info.hThread);
  CloseHandle(info.hProcess);
  return (int)code;
}

static void chrome_flow(NCRYPT_PROV_HANDLE provider) {
  NCRYPT_KEY_HANDLE key = 0;
  /* (a key of an earlier run) */
  if (NCryptOpenKey(provider, &key, KEY_NAME, 0, NCRYPT_MACHINE_KEY_FLAG) == ERROR_SUCCESS) NCryptDeleteKey(key, 0);
  key = 0;
  check_status(NCryptOpenKey(provider, &key, KEY_NAME, 0, NCRYPT_MACHINE_KEY_FLAG), NTE_BAD_KEYSET, "NCryptOpenKey of a key that is not there: NTE_BAD_KEYSET");
  check_status(NCryptCreatePersistedKey(provider, &key, NCRYPT_AES_ALGORITHM, KEY_NAME, 0, NCRYPT_MACHINE_KEY_FLAG), ERROR_SUCCESS,
               "NCryptCreatePersistedKey: an AES machine key");
  BYTE plain[32], cipher[64];
  DWORD size = 0;
  check_status(NCryptEncrypt(key, (BYTE *)kSecret, 32, NULL, cipher, sizeof cipher, &size, NCRYPT_SILENT_FLAG), NTE_BAD_KEY_STATE,
               "NCryptEncrypt before NCryptFinalizeKey: NTE_BAD_KEY_STATE");
  DWORD policy = 0;
  check_status(NCryptSetProperty(key, NCRYPT_EXPORT_POLICY_PROPERTY, (BYTE *)&policy, sizeof policy, NCRYPT_PERSIST_FLAG), ERROR_SUCCESS,
               "NCryptSetProperty of the export policy (none)");
  check_status(NCryptFinalizeKey(key, NCRYPT_SILENT_FLAG), ERROR_SUCCESS, "NCryptFinalizeKey");
  check_status(NCryptEncrypt(key, (BYTE *)kSecret, 32, NULL, NULL, 0, &size, NCRYPT_SILENT_FLAG), ERROR_SUCCESS, "NCryptEncrypt's size query");
  check(size == 32, "is 32 bytes: no padding");
  check_status(NCryptEncrypt(key, (BYTE *)kSecret, 32, NULL, cipher, sizeof cipher, &size, NCRYPT_SILENT_FLAG), ERROR_SUCCESS, "NCryptEncrypt of 32 bytes");
  check(size == 32 && memcmp(cipher, kSecret, 32) != 0, "gives 32 bytes that are not the plaintext");
  DWORD odd = 0;
  check_status(NCryptEncrypt(key, (BYTE *)kSecret, 31, NULL, cipher + 32, 32, &odd, NCRYPT_SILENT_FLAG), NTE_INVALID_PARAMETER,
               "NCryptEncrypt of 31 bytes without padding: NTE_INVALID_PARAMETER");
  check_status(NCryptDecrypt(key, cipher, 32, NULL, plain, sizeof plain, &size, NCRYPT_SILENT_FLAG), ERROR_SUCCESS, "NCryptDecrypt");
  check(size == 32 && memcmp(plain, kSecret, 32) == 0, "gives the plaintext back");
  BYTE blob[128];
  check_status(NCryptExportKey(key, 0, NCRYPT_CIPHER_KEY_BLOB, NULL, blob, sizeof blob, &size, 0), NTE_NOT_SUPPORTED,
               "NCryptExportKey of a key whose policy forbids it: NTE_NOT_SUPPORTED");
  policy = NCRYPT_ALLOW_PLAINTEXT_EXPORT_FLAG;
  check_status(NCryptSetProperty(key, NCRYPT_EXPORT_POLICY_PROPERTY, (BYTE *)&policy, sizeof policy, 0), NTE_PERM,
               "the export policy of a finalized key does not widen: NTE_PERM");
  NCryptFreeObject(key);

  const int code = run_reopen(cipher, 32);
  char what[100];
  snprintf(what, sizeof what, "a second process opens the key from disk and decrypts (exit code %d)", code);
  check(code == 42, what);

  /* (and it is listed, then deleted) */
  NCryptKeyName *name = NULL;
  PVOID state = NULL;
  int found = 0;
  while (NCryptEnumKeys(provider, NULL, &name, &state, NCRYPT_MACHINE_KEY_FLAG | NCRYPT_SILENT_FLAG) == ERROR_SUCCESS) {
    found |= wcscmp(name->pszName, KEY_NAME) == 0 && wcscmp(name->pszAlgid, L"AES") == 0;
    NCryptFreeBuffer(name);
  }
  if (state) NCryptFreeBuffer(state);
  check(found, "NCryptEnumKeys lists the machine key, as AES");
  key = 0;
  check_status(NCryptOpenKey(provider, &key, KEY_NAME, 0, NCRYPT_MACHINE_KEY_FLAG), ERROR_SUCCESS, "NCryptOpenKey");
  check_status(NCryptDeleteKey(key, 0), ERROR_SUCCESS, "NCryptDeleteKey");
  key = 0;
  check_status(NCryptOpenKey(provider, &key, KEY_NAME, 0, NCRYPT_MACHINE_KEY_FLAG), NTE_BAD_KEYSET, "after which it is not there");
}

/* FIPS-197 C.1: AES-128. With a zero IV the first block of CBC is the block cipher itself. */
static void aes_vector(NCRYPT_PROV_HANDLE provider) {
  static const BYTE key_bytes[16] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15};
  static const BYTE plain[16] = {0x00, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88, 0x99, 0xaa, 0xbb, 0xcc, 0xdd, 0xee, 0xff};
  static const BYTE wanted[16] = {0x69, 0xc4, 0xe0, 0xd8, 0x6a, 0x7b, 0x04, 0x30, 0xd8, 0xcd, 0xb7, 0x80, 0x70, 0xb4, 0xc5, 0x5a};
  BYTE blob[sizeof(NCRYPT_KEY_BLOB_HEADER) + sizeof L"AES" + sizeof(BCRYPT_KEY_DATA_BLOB_HEADER) + 16];
  NCRYPT_KEY_BLOB_HEADER *header = (NCRYPT_KEY_BLOB_HEADER *)blob;
  header->cbSize = sizeof *header;
  header->dwMagic = NCRYPT_CIPHER_KEY_BLOB_MAGIC;
  header->cbAlgName = sizeof L"AES";
  header->cbKeyData = sizeof(BCRYPT_KEY_DATA_BLOB_HEADER) + 16;
  memcpy(blob + sizeof *header, L"AES", sizeof L"AES");
  BCRYPT_KEY_DATA_BLOB_HEADER data = {BCRYPT_KEY_DATA_BLOB_MAGIC, BCRYPT_KEY_DATA_BLOB_VERSION1, 16};
  memcpy(blob + sizeof *header + sizeof L"AES", &data, sizeof data);
  memcpy(blob + sizeof *header + sizeof L"AES" + sizeof data, key_bytes, 16);
  NCRYPT_KEY_HANDLE key = 0;
  SECURITY_STATUS s = NCryptImportKey(provider, 0, NCRYPT_CIPHER_KEY_BLOB, NULL, &key, blob, sizeof blob, 0);
  if (s != ERROR_SUCCESS) {      /* (the key data as the bare key, as some callers write it) */
    header->cbKeyData = 16;
    memcpy(blob + sizeof *header + sizeof L"AES", key_bytes, 16);
    s = NCryptImportKey(provider, 0, NCRYPT_CIPHER_KEY_BLOB, NULL, &key, blob, sizeof *header + sizeof L"AES" + 16, 0);
  }
  check_status(s, ERROR_SUCCESS, "NCryptImportKey of an AES-128 CipherKeyBlob");
  BYTE out[32];
  DWORD size = 0;
  check_status(NCryptEncrypt(key, (BYTE *)plain, 16, NULL, out, sizeof out, &size, 0), ERROR_SUCCESS, "NCryptEncrypt of the FIPS-197 block");
  check(size == 16 && memcmp(out, wanted, 16) == 0, "gives FIPS-197's ciphertext");

  /* NCRYPT_CIPHER_PADDING_INFO: CBC with an IV and PKCS#7 padding, compared with bcrypt.dll. */
  BYTE iv[16], iv2[16];
  for (int i = 0; i < 16; ++i) iv[i] = (BYTE)(0xA0 + i);
  memcpy(iv2, iv, 16);
  NCRYPT_CIPHER_PADDING_INFO info = {sizeof info, NCRYPT_CIPHER_BLOCK_PADDING_FLAG, iv, 16, NULL, 0};
  BYTE padded[64], reference[64];
  check_status(NCryptEncrypt(key, (BYTE *)kSecret, 20, &info, padded, sizeof padded, &size, NCRYPT_PAD_CIPHER_FLAG), ERROR_SUCCESS,
               "NCryptEncrypt with NCRYPT_PAD_CIPHER_FLAG: an IV and padding");
  BCRYPT_ALG_HANDLE aes = NULL;
  BCRYPT_KEY_HANDLE bkey = NULL;
  ULONG bsize = 0;
  BCryptOpenAlgorithmProvider(&aes, BCRYPT_AES_ALGORITHM, NULL, 0);
  BCryptSetProperty(aes, BCRYPT_CHAINING_MODE, (BYTE *)BCRYPT_CHAIN_MODE_CBC, sizeof BCRYPT_CHAIN_MODE_CBC, 0);
  BCryptGenerateSymmetricKey(aes, &bkey, NULL, 0, (BYTE *)key_bytes, 16, 0);
  BCryptEncrypt(bkey, (BYTE *)kSecret, 20, NULL, iv2, 16, reference, sizeof reference, &bsize, BCRYPT_BLOCK_PADDING);
  check(size == 32 && bsize == 32 && memcmp(padded, reference, 32) == 0, "32 bytes, the same as BCryptEncrypt's");
  for (int i = 0; i < 16; ++i) iv[i] = (BYTE)(0xA0 + i);
  BYTE back[64];
  check_status(NCryptDecrypt(key, padded, 32, &info, back, sizeof back, &size, NCRYPT_PAD_CIPHER_FLAG), ERROR_SUCCESS, "NCryptDecrypt with them");
  check(size == 20 && memcmp(back, kSecret, 20) == 0, "the 20 bytes come back");
  BCryptDestroyKey(bkey);
  BCryptCloseAlgorithmProvider(aes, 0);
  NCryptFreeObject(key);
}

/* The DES family: NIST SP 800-67's triple DES example through an imported key in ECB, a generated two-key key (odd parity, padding, the
 * IV), and bcrypt.dll's own handles (BCRYPT_3DES_CBC_ALG_HANDLE, BCRYPT_DES_ECB_ALG_HANDLE) against OpenSSL's answers. */
static const BYTE kTdesKey[24] = {0x01, 0x23, 0x45, 0x67, 0x89, 0xab, 0xcd, 0xef, 0x23, 0x45, 0x67, 0x89, 0xab, 0xcd, 0xef, 0x01,
                                  0x45, 0x67, 0x89, 0xab, 0xcd, 0xef, 0x01, 0x23};
static const BYTE kTdesPlain[24] = "The qufck brown fox jump";
static const BYTE kTdesIv[8] = {0xf0, 0xe1, 0xd2, 0xc3, 0xb4, 0xa5, 0x96, 0x87};
static int hex_is(const BYTE *data, DWORD size, const char *hex) {
  char text[200];
  to_hex(data, size, text);
  return strcmp(text, hex) == 0;
}
static void des_family(NCRYPT_PROV_HANDLE provider) {
  BYTE blob[sizeof(NCRYPT_KEY_BLOB_HEADER) + sizeof L"3DES" + sizeof(BCRYPT_KEY_DATA_BLOB_HEADER) + 24];
  NCRYPT_KEY_BLOB_HEADER *header = (NCRYPT_KEY_BLOB_HEADER *)blob;
  header->cbSize = sizeof *header;
  header->dwMagic = NCRYPT_CIPHER_KEY_BLOB_MAGIC;
  header->cbAlgName = sizeof L"3DES";
  header->cbKeyData = sizeof(BCRYPT_KEY_DATA_BLOB_HEADER) + 24;
  memcpy(blob + sizeof *header, L"3DES", sizeof L"3DES");
  BCRYPT_KEY_DATA_BLOB_HEADER data = {BCRYPT_KEY_DATA_BLOB_MAGIC, BCRYPT_KEY_DATA_BLOB_VERSION1, 24};
  memcpy(blob + sizeof *header + sizeof L"3DES", &data, sizeof data);
  memcpy(blob + sizeof *header + sizeof L"3DES" + sizeof data, kTdesKey, 24);
  NCRYPT_KEY_HANDLE key = 0;
  check_status(NCryptImportKey(provider, 0, NCRYPT_CIPHER_KEY_BLOB, NULL, &key, blob, sizeof blob, 0), ERROR_SUCCESS, "NCryptImportKey of a 3DES CipherKeyBlob");
  DWORD value = 0, size = 0;
  check(NCryptGetProperty(key, NCRYPT_BLOCK_LENGTH_PROPERTY, (BYTE *)&value, sizeof value, &size, 0) == ERROR_SUCCESS && value == 8, "3DES: 8-byte blocks");
  check(NCryptGetProperty(key, NCRYPT_LENGTH_PROPERTY, (BYTE *)&value, sizeof value, &size, 0) == ERROR_SUCCESS && value == 192, "and 192 bits");
  check_status(NCryptSetProperty(key, NCRYPT_CHAINING_MODE_PROPERTY, (BYTE *)BCRYPT_CHAIN_MODE_ECB, sizeof BCRYPT_CHAIN_MODE_ECB, 0), ERROR_SUCCESS, "ECB");
  BYTE out[48], back[48];
  check_status(NCryptEncrypt(key, (BYTE *)kTdesPlain, 24, NULL, out, sizeof out, &size, 0), ERROR_SUCCESS, "NCryptEncrypt, 3DES ECB");
  check(size == 24 && hex_is(out, 24, "a826fd8ce53b855fcce21c8112256fe668d5c05dd9b6b900"), "gives SP 800-67's ciphertext");
  check(NCryptDecrypt(key, out, 24, NULL, back, sizeof back, &size, 0) == ERROR_SUCCESS && size == 24 && memcmp(back, kTdesPlain, 24) == 0, "and decrypts it");
  BYTE exported[100];
  NCryptFreeObject(key);

  key = 0;
  check_status(NCryptCreatePersistedKey(provider, &key, L"3DES_112", NULL, 0, 0), ERROR_SUCCESS, "NCryptCreatePersistedKey: 3DES_112");
  DWORD policy = NCRYPT_ALLOW_EXPORT_FLAG | NCRYPT_ALLOW_PLAINTEXT_EXPORT_FLAG;
  NCryptSetProperty(key, NCRYPT_EXPORT_POLICY_PROPERTY, (BYTE *)&policy, sizeof policy, 0);
  check_status(NCryptFinalizeKey(key, 0), ERROR_SUCCESS, "NCryptFinalizeKey generates it");
  check(NCryptGetProperty(key, NCRYPT_LENGTH_PROPERTY, (BYTE *)&value, sizeof value, &size, 0) == ERROR_SUCCESS && value == 128, "of 128 bits");
  size = 0;
  check(NCryptExportKey(key, 0, NCRYPT_CIPHER_KEY_BLOB, NULL, exported, sizeof exported, &size, 0) == ERROR_SUCCESS, "NCryptExportKey of it");
  const NCRYPT_KEY_BLOB_HEADER *eh = (const NCRYPT_KEY_BLOB_HEADER *)exported;
  const DWORD at = sizeof *eh + sizeof L"3DES_112";
  const BCRYPT_KEY_DATA_BLOB_HEADER *kd = (const BCRYPT_KEY_DATA_BLOB_HEADER *)(exported + at);
  int parity = size == at + sizeof *kd + 16 && eh->cbAlgName == sizeof L"3DES_112" && eh->cbKeyData == sizeof *kd + 16 &&
               memcmp(exported + sizeof *eh, L"3DES_112", sizeof L"3DES_112") == 0 && kd->dwMagic == BCRYPT_KEY_DATA_BLOB_MAGIC && kd->cbKeyData == 16;
  for (DWORD i = 0; parity && i < 16; ++i) parity = __builtin_popcount(exported[at + sizeof *kd + i]) & 1;
  check(parity, "a CipherKeyBlob named 3DES_112 holding a 16-byte key data blob, each byte of odd parity");
  NCRYPT_KEY_HANDLE again = 0;
  check(NCryptImportKey(provider, 0, NCRYPT_CIPHER_KEY_BLOB, NULL, &again, exported, size, 0) == ERROR_SUCCESS, "which imports again");
  NCryptFreeObject(again);
  BYTE iv[8];
  memcpy(iv, kTdesIv, 8);
  NCRYPT_CIPHER_PADDING_INFO info = {sizeof info, NCRYPT_CIPHER_BLOCK_PADDING_FLAG, iv, 8, NULL, 0};
  check_status(NCryptEncrypt(key, (BYTE *)kTdesPlain, 21, &info, out, sizeof out, &size, NCRYPT_PAD_CIPHER_FLAG), ERROR_SUCCESS, "NCryptEncrypt of 21 bytes, padded");
  const DWORD csize = size;
  memcpy(iv, kTdesIv, 8);
  check(csize == 24 && NCryptDecrypt(key, out, csize, &info, back, sizeof back, &size, NCRYPT_PAD_CIPHER_FLAG) == ERROR_SUCCESS && size == 21 &&
        memcmp(back, kTdesPlain, 21) == 0, "24 bytes, which decrypt to the 21");
  info.cbIV = 16;
  check_status(NCryptEncrypt(key, (BYTE *)kTdesPlain, 21, &info, out, sizeof out, &size, NCRYPT_PAD_CIPHER_FLAG), NTE_INVALID_PARAMETER, "a 16-byte IV is not DES's");
  NCryptFreeObject(key);

  /* bcrypt.dll's handles */
  BCRYPT_KEY_HANDLE bkey = NULL;
  ULONG bsize = 0;
  BYTE ivb[8];
  memcpy(ivb, kTdesIv, 8);
  check(BCryptGenerateSymmetricKey(BCRYPT_3DES_CBC_ALG_HANDLE, &bkey, NULL, 0, (BYTE *)kTdesKey, 24, 0) == 0 &&
        BCryptEncrypt(bkey, (BYTE *)kTdesPlain, 24, NULL, ivb, 8, out, sizeof out, &bsize, 0) == 0 && bsize == 24 &&
        hex_is(out, 24, "ad7ff467a5ff0161ac76c53ab6e7df516eb0807b06690f67") && hex_is(ivb, 8, "6eb0807b06690f67"),
        "BCRYPT_3DES_CBC_ALG_HANDLE: OpenSSL's des-ede3-cbc, the IV left at the last block");
  BCryptDestroyKey(bkey);
  check(BCryptGenerateSymmetricKey(BCRYPT_3DES_112_ECB_ALG_HANDLE, &bkey, NULL, 0, (BYTE *)kTdesKey, 16, 0) == 0 &&
        BCryptEncrypt(bkey, (BYTE *)kTdesPlain, 24, NULL, NULL, 0, out, sizeof out, &bsize, 0) == 0 &&
        hex_is(out, 24, "c44862f70cf2fbdc9077d0909fa91b884cabd61fc58e0cbb"), "BCRYPT_3DES_112_ECB_ALG_HANDLE: des-ede-ecb");
  BCryptDestroyKey(bkey);
  check(BCryptGenerateSymmetricKey(BCRYPT_DES_ECB_ALG_HANDLE, &bkey, NULL, 0, (BYTE *)kTdesKey, 8, 0) == 0 &&
        BCryptEncrypt(bkey, (BYTE *)kTdesPlain, 24, NULL, NULL, 0, out, sizeof out, &bsize, 0) == 0 &&
        hex_is(out, 24, "a28e91724c4bba31167e47ec24f71d632c1a917234425365"), "BCRYPT_DES_ECB_ALG_HANDLE: des-ecb");
  BCryptDestroyKey(bkey);
  memcpy(ivb, kTdesIv, 8);
  check(BCryptGenerateSymmetricKey(BCRYPT_DES_CFB_ALG_HANDLE, &bkey, NULL, 0, (BYTE *)kTdesKey, 8, 0) == 0 &&
        BCryptEncrypt(bkey, (BYTE *)kTdesPlain, 24, NULL, ivb, 8, out, sizeof out, &bsize, 0) == 0 &&
        hex_is(out, 24, "08e0d51f1445c0f061ffbbaf1974705907bee89369c26df3"), "BCRYPT_DES_CFB_ALG_HANDLE: CFB-8 by default, des-cfb8");
  check(BCryptGenerateSymmetricKey(BCRYPT_DES_ECB_ALG_HANDLE, &bkey, NULL, 0, (BYTE *)kTdesKey, 16, 0) == STATUS_INVALID_PARAMETER &&
        BCryptGenerateSymmetricKey(BCRYPT_3DES_CBC_ALG_HANDLE, &bkey, NULL, 0, (BYTE *)kTdesKey, 16, 0) == STATUS_INVALID_PARAMETER,
        "a DES key is 8 bytes and a 3DES key 24");
  BCryptDestroyKey(bkey);
}

/* DESX and RC2: bcrypt.dll's handles against OpenSSL (desx-cbc, rc2-ecb/cbc/cfb, rc2-40-cbc, rc2-64-cbc) and RFC 2268, the effective key
 * length set on a provider and on a key, and ncrypt keys of both generated, exported and used. */
static void desx_rc2(NCRYPT_PROV_HANDLE provider) {
  BCRYPT_KEY_HANDLE bkey = NULL;
  BYTE out[48], back[48], ivb[8];
  ULONG bsize = 0;
  DWORD value = 0;
  memcpy(ivb, kTdesIv, 8);
  check(BCryptGenerateSymmetricKey(BCRYPT_DESX_CBC_ALG_HANDLE, &bkey, NULL, 0, (BYTE *)kTdesKey, 24, 0) == 0 &&
        BCryptEncrypt(bkey, (BYTE *)kTdesPlain, 24, NULL, ivb, 8, out, sizeof out, &bsize, 0) == 0 && bsize == 24 &&
        hex_is(out, 24, "5d8ca310632e279a8c5d82b0010fa087784b8a327c6ae74d"), "BCRYPT_DESX_CBC_ALG_HANDLE: OpenSSL's desx-cbc");
  memcpy(ivb, kTdesIv, 8);
  check(BCryptDecrypt(bkey, out, 24, NULL, ivb, 8, back, sizeof back, &bsize, 0) == 0 && bsize == 24 && memcmp(back, kTdesPlain, 24) == 0, "and back");
  check(BCryptGetProperty(bkey, BCRYPT_KEY_LENGTH, (BYTE *)&value, sizeof value, &bsize, 0) == 0 && value == 192, "a DESX key is 192 bits");
  BCryptDestroyKey(bkey);
  check(BCryptGenerateSymmetricKey(BCRYPT_DESX_ECB_ALG_HANDLE, &bkey, NULL, 0, (BYTE *)kTdesKey, 16, 0) == STATUS_INVALID_PARAMETER, "and no other length");

  check(BCryptGenerateSymmetricKey(BCRYPT_RC2_ECB_ALG_HANDLE, &bkey, NULL, 0, (BYTE *)kTdesKey, 16, 0) == 0 &&
        BCryptEncrypt(bkey, (BYTE *)kTdesPlain, 24, NULL, NULL, 0, out, sizeof out, &bsize, 0) == 0 &&
        hex_is(out, 24, "428e4f82ef4f85e83b1eaf84998224f3b360c3836da727ad"), "BCRYPT_RC2_ECB_ALG_HANDLE: rc2-ecb, 128 bits");
  check(BCryptGetProperty(bkey, BCRYPT_EFFECTIVE_KEY_LENGTH, (BYTE *)&value, sizeof value, &bsize, 0) == 0 && value == 128 && bsize == 4,
        "its effective key length is the key's own, 128");
  BCryptDestroyKey(bkey);
  memcpy(ivb, kTdesIv, 8);
  check(BCryptGenerateSymmetricKey(BCRYPT_RC2_CFB_ALG_HANDLE, &bkey, NULL, 0, (BYTE *)kTdesKey, 16, 0) == 0 &&
        BCryptSetProperty(bkey, L"MessageBlockLength", (BYTE *)&(DWORD){8}, 4, 0) == 0 &&
        BCryptEncrypt(bkey, (BYTE *)kTdesPlain, 24, NULL, ivb, 8, out, sizeof out, &bsize, 0) == 0 &&
        hex_is(out, 24, "382dace23807ced728be4220e34098a2a52fcb2ef2fab776"), "BCRYPT_RC2_CFB_ALG_HANDLE with 8-byte feedback: rc2-cfb");
  BCryptDestroyKey(bkey);

  BCRYPT_ALG_HANDLE rc2 = NULL;
  check(BCryptOpenAlgorithmProvider(&rc2, BCRYPT_RC2_ALGORITHM, NULL, 0) == 0, "BCryptOpenAlgorithmProvider: RC2");
  BCRYPT_KEY_LENGTHS_STRUCT lengths = {0};
  check(BCryptGetProperty(rc2, BCRYPT_KEY_LENGTHS, (BYTE *)&lengths, sizeof lengths, &bsize, 0) == 0 && lengths.dwMinLength == 16 &&
        lengths.dwMaxLength == 128 && lengths.dwIncrement == 8, "keys of 16 to 128 bits in steps of 8");
  check(BCryptGetProperty(rc2, BCRYPT_BLOCK_LENGTH, (BYTE *)&value, sizeof value, &bsize, 0) == 0 && value == 8, "8-byte blocks");
  memcpy(ivb, kTdesIv, 8);
  check(BCryptGenerateSymmetricKey(rc2, &bkey, NULL, 0, (BYTE *)kTdesKey, 5, 0) == 0 &&
        BCryptEncrypt(bkey, (BYTE *)kTdesPlain, 24, NULL, ivb, 8, out, sizeof out, &bsize, 0) == 0 &&
        hex_is(out, 24, "78c1b543810255222067af7a5c03d131d825198f3b6d02d3"), "a 40-bit key in CBC: rc2-40-cbc");
  BCryptDestroyKey(bkey);
  check(BCryptGenerateSymmetricKey(rc2, &bkey, NULL, 0, (BYTE *)kTdesKey, 1, 0) == STATUS_INVALID_PARAMETER &&
        BCryptGenerateSymmetricKey(rc2, &bkey, NULL, 0, (BYTE *)kTdesKey, 17, 0) == STATUS_INVALID_PARAMETER, "but not of 8 or 136 bits");
  /* RFC 2268's sixth and seventh vectors: the same 128-bit key with an effective length of 64 bits (set on the provider), then 128 (on the key) */
  static const BYTE rfc_key[16] = {0x88, 0xbc, 0xa9, 0x0e, 0x90, 0x87, 0x5a, 0x7f, 0x0f, 0x79, 0xc3, 0x84, 0x62, 0x7b, 0xaf, 0xb2};
  static const BYTE zero[8] = {0};
  value = 64;
  check(BCryptSetProperty(rc2, BCRYPT_CHAINING_MODE, (BYTE *)BCRYPT_CHAIN_MODE_ECB, sizeof BCRYPT_CHAIN_MODE_ECB, 0) == 0 &&
        BCryptSetProperty(rc2, BCRYPT_EFFECTIVE_KEY_LENGTH, (BYTE *)&value, sizeof value, 0) == 0, "BCRYPT_EFFECTIVE_KEY_LENGTH of 64 on the provider");
  check(BCryptGenerateSymmetricKey(rc2, &bkey, NULL, 0, (BYTE *)rfc_key, 16, 0) == 0 &&
        BCryptEncrypt(bkey, (BYTE *)zero, 8, NULL, NULL, 0, out, sizeof out, &bsize, 0) == 0 && hex_is(out, 8, "1a807d272bbe5db1"),
        "a key made after it has it: RFC 2268's vector 6");
  value = 128;
  check(BCryptSetProperty(bkey, BCRYPT_EFFECTIVE_KEY_LENGTH, (BYTE *)&value, sizeof value, 0) == 0 &&
        BCryptEncrypt(bkey, (BYTE *)zero, 8, NULL, NULL, 0, out, sizeof out, &bsize, 0) == 0 && hex_is(out, 8, "2269552ab0f85ca6"),
        "128 set on the key: vector 7");
  value = 0;
  check(BCryptSetProperty(bkey, BCRYPT_EFFECTIVE_KEY_LENGTH, (BYTE *)&value, sizeof value, 0) == STATUS_INVALID_PARAMETER, "0 bits is no length");
  check(BCryptGetProperty(bkey, BCRYPT_EFFECTIVE_KEY_LENGTH, (BYTE *)&value, sizeof value, &bsize, 0) == 0 && value == 128, "and leaves 128");
  BCryptDestroyKey(bkey);
  BCRYPT_ALG_HANDLE aes = NULL;
  BCryptOpenAlgorithmProvider(&aes, BCRYPT_AES_ALGORITHM, NULL, 0);
  check(BCryptGetProperty(aes, BCRYPT_EFFECTIVE_KEY_LENGTH, (BYTE *)&value, sizeof value, &bsize, 0) == STATUS_NOT_SUPPORTED, "AES has no effective key length");
  BCryptCloseAlgorithmProvider(aes, 0);
  BCryptCloseAlgorithmProvider(rc2, 0);

  /* ncrypt: a 64-bit RC2 key and a DESX key, generated, exported, imported again and used */
  NCRYPT_KEY_HANDLE key = 0, again = 0;
  DWORD size = 0, policy = NCRYPT_ALLOW_EXPORT_FLAG | NCRYPT_ALLOW_PLAINTEXT_EXPORT_FLAG, length = 64;
  BYTE exported[100];
  check_status(NCryptCreatePersistedKey(provider, &key, NCRYPT_RC2_ALGORITHM, NULL, 0, 0), ERROR_SUCCESS, "NCryptCreatePersistedKey: RC2");
  check_status(NCryptSetProperty(key, NCRYPT_LENGTH_PROPERTY, (BYTE *)&length, sizeof length, 0), ERROR_SUCCESS, "of 64 bits");
  length = 60;
  check_status(NCryptSetProperty(key, NCRYPT_LENGTH_PROPERTY, (BYTE *)&length, sizeof length, 0), NTE_INVALID_PARAMETER, "(not 60)");
  NCryptSetProperty(key, NCRYPT_EXPORT_POLICY_PROPERTY, (BYTE *)&policy, sizeof policy, 0);
  check_status(NCryptFinalizeKey(key, 0), ERROR_SUCCESS, "NCryptFinalizeKey generates it");
  check(NCryptGetProperty(key, NCRYPT_LENGTH_PROPERTY, (BYTE *)&value, sizeof value, &size, 0) == ERROR_SUCCESS && value == 64, "64 bits long");
  check(NCryptExportKey(key, 0, NCRYPT_CIPHER_KEY_BLOB, NULL, exported, sizeof exported, &size, 0) == ERROR_SUCCESS &&
        size == sizeof(NCRYPT_KEY_BLOB_HEADER) + sizeof L"RC2" + sizeof(BCRYPT_KEY_DATA_BLOB_HEADER) + 8, "exported as a CipherKeyBlob of 8 bytes");
  check(NCryptImportKey(provider, 0, NCRYPT_CIPHER_KEY_BLOB, NULL, &again, exported, size, 0) == ERROR_SUCCESS, "which imports again");
  check(NCryptEncrypt(key, (BYTE *)kTdesPlain, 24, NULL, out, sizeof out, &size, 0) == ERROR_SUCCESS && size == 24 &&
        NCryptDecrypt(again, out, 24, NULL, back, sizeof back, &size, 0) == ERROR_SUCCESS && memcmp(back, kTdesPlain, 24) == 0,
        "and the copy decrypts what the key encrypts");
  NCryptFreeObject(again);
  NCryptFreeObject(key);

  key = 0;
  check_status(NCryptCreatePersistedKey(provider, &key, NCRYPT_DESX_ALGORITHM, NULL, 0, 0), ERROR_SUCCESS, "NCryptCreatePersistedKey: DESX");
  NCryptSetProperty(key, NCRYPT_EXPORT_POLICY_PROPERTY, (BYTE *)&policy, sizeof policy, 0);
  check_status(NCryptFinalizeKey(key, 0), ERROR_SUCCESS, "NCryptFinalizeKey generates it");
  check(NCryptGetProperty(key, NCRYPT_LENGTH_PROPERTY, (BYTE *)&value, sizeof value, &size, 0) == ERROR_SUCCESS && value == 192, "192 bits long");
  const DWORD at = sizeof(NCRYPT_KEY_BLOB_HEADER) + sizeof L"DESX" + sizeof(BCRYPT_KEY_DATA_BLOB_HEADER);
  int parity = NCryptExportKey(key, 0, NCRYPT_CIPHER_KEY_BLOB, NULL, exported, sizeof exported, &size, 0) == ERROR_SUCCESS && size == at + 24;
  for (DWORD i = 0; parity && i < 8; ++i) parity = __builtin_popcount(exported[at + i]) & 1;
  check(parity, "exported: 24 bytes, the DES key's of odd parity");
  BYTE iv[8];
  memcpy(iv, kTdesIv, 8);
  NCRYPT_CIPHER_PADDING_INFO info = {sizeof info, NCRYPT_CIPHER_BLOCK_PADDING_FLAG, iv, 8, NULL, 0};
  check(NCryptEncrypt(key, (BYTE *)kTdesPlain, 21, &info, out, sizeof out, &size, NCRYPT_PAD_CIPHER_FLAG) == ERROR_SUCCESS && size == 24, "DESX, padded");
  memcpy(iv, kTdesIv, 8);
  check(NCryptDecrypt(key, out, 24, &info, back, sizeof back, &size, NCRYPT_PAD_CIPHER_FLAG) == ERROR_SUCCESS && size == 21 &&
        memcmp(back, kTdesPlain, 21) == 0, "decrypts to the 21 bytes");
  NCryptFreeObject(key);
}

static void rsa(NCRYPT_PROV_HANDLE provider) {
  NCRYPT_KEY_HANDLE key = 0;
  check_status(NCryptCreatePersistedKey(provider, &key, NCRYPT_RSA_ALGORITHM, NULL, 0, 0), ERROR_SUCCESS, "NCryptCreatePersistedKey: an ephemeral RSA key");
  DWORD length = 2048, size = 0;
  check_status(NCryptSetProperty(key, NCRYPT_LENGTH_PROPERTY, (BYTE *)&length, sizeof length, 0), ERROR_SUCCESS, "of 2048 bits");
  DWORD policy = NCRYPT_ALLOW_EXPORT_FLAG | NCRYPT_ALLOW_PLAINTEXT_EXPORT_FLAG;
  check_status(NCryptSetProperty(key, NCRYPT_EXPORT_POLICY_PROPERTY, (BYTE *)&policy, sizeof policy, 0), ERROR_SUCCESS, "exportable");
  const DWORD start = GetTickCount();
  check_status(NCryptFinalizeKey(key, 0), ERROR_SUCCESS, "NCryptFinalizeKey generates it");
  printf(NAME ": (2048-bit generation took %lu ms)\n", (unsigned long)(GetTickCount() - start));
  length = 0;
  NCryptGetProperty(key, NCRYPT_LENGTH_PROPERTY, (BYTE *)&length, sizeof length, &size, 0);
  check(length == 2048, "NCRYPT_LENGTH_PROPERTY: 2048");

  BYTE digest[32];
  for (int i = 0; i < 32; ++i) digest[i] = (BYTE)(i * 7 + 1);
  BCRYPT_PKCS1_PADDING_INFO pkcs1 = {BCRYPT_SHA256_ALGORITHM};
  BYTE signature[256];
  check_status(NCryptSignHash(key, &pkcs1, digest, 32, NULL, 0, &size, BCRYPT_PAD_PKCS1), ERROR_SUCCESS, "NCryptSignHash's size query");
  check(size == 256, "is 256 bytes");
  check_status(NCryptSignHash(key, &pkcs1, digest, 32, signature, sizeof signature, &size, BCRYPT_PAD_PKCS1), ERROR_SUCCESS, "NCryptSignHash, PKCS#1 SHA-256");
  check_status(NCryptVerifySignature(key, &pkcs1, digest, 32, signature, size, BCRYPT_PAD_PKCS1), ERROR_SUCCESS, "NCryptVerifySignature accepts it");
  signature[100] ^= 1;
  check_status(NCryptVerifySignature(key, &pkcs1, digest, 32, signature, size, BCRYPT_PAD_PKCS1), NTE_BAD_SIGNATURE, "and refuses it changed");
  signature[100] ^= 1;

  /* (the public key, exported, checks the signature in bcrypt.dll) */
  BYTE blob[1200];
  DWORD blob_size = 0;
  check_status(NCryptExportKey(key, 0, BCRYPT_RSAPUBLIC_BLOB, NULL, blob, sizeof blob, &blob_size, 0), ERROR_SUCCESS, "NCryptExportKey of the public key");
  BCRYPT_ALG_HANDLE alg = NULL;
  BCRYPT_KEY_HANDLE pub = NULL;
  BCryptOpenAlgorithmProvider(&alg, BCRYPT_RSA_ALGORITHM, NULL, 0);
  check(BCryptImportKeyPair(alg, NULL, BCRYPT_RSAPUBLIC_BLOB, &pub, blob, blob_size, 0) == 0, "BCryptImportKeyPair of it");
  check(BCryptVerifySignature(pub, &pkcs1, digest, 32, signature, size, BCRYPT_PAD_PKCS1) == 0, "BCryptVerifySignature accepts the signature");

  BCRYPT_PSS_PADDING_INFO pss = {BCRYPT_SHA256_ALGORITHM, 32};
  check_status(NCryptSignHash(key, &pss, digest, 32, signature, sizeof signature, &size, BCRYPT_PAD_PSS), ERROR_SUCCESS, "NCryptSignHash, PSS SHA-256");
  check(BCryptVerifySignature(pub, &pss, digest, 32, signature, size, BCRYPT_PAD_PSS) == 0, "BCryptVerifySignature accepts it");

  /* OAEP: bcrypt.dll encrypts with the public key, the provider decrypts */
  BCRYPT_OAEP_PADDING_INFO oaep = {BCRYPT_SHA1_ALGORITHM, NULL, 0};
  BYTE cipher[256], plain[256];
  ULONG csize = 0;
  check(BCryptEncrypt(pub, (BYTE *)kSecret, 32, &oaep, NULL, 0, cipher, sizeof cipher, &csize, BCRYPT_PAD_OAEP) == 0 && csize == 256,
        "BCryptEncrypt, OAEP SHA-1, with the public key");
  check_status(NCryptDecrypt(key, cipher, csize, &oaep, plain, sizeof plain, &size, NCRYPT_PAD_OAEP_FLAG), ERROR_SUCCESS, "NCryptDecrypt, OAEP");
  check(size == 32 && memcmp(plain, kSecret, 32) == 0, "gives the plaintext");
  cipher[0] ^= 0x40;
  check(NCryptDecrypt(key, cipher, csize, &oaep, plain, sizeof plain, &size, NCRYPT_PAD_OAEP_FLAG) != ERROR_SUCCESS, "and fails for a changed ciphertext");
  check_status(NCryptEncrypt(key, (BYTE *)kSecret, 32, NULL, cipher, sizeof cipher, &size, NCRYPT_PAD_PKCS1_FLAG), ERROR_SUCCESS, "NCryptEncrypt, PKCS#1");
  check_status(NCryptDecrypt(key, cipher, size, NULL, plain, sizeof plain, &size, NCRYPT_PAD_PKCS1_FLAG), ERROR_SUCCESS, "NCryptDecrypt, PKCS#1");
  check(size == 32 && memcmp(plain, kSecret, 32) == 0, "round trip");

  /* the full private blob into a second key: the same key */
  check_status(NCryptExportKey(key, 0, BCRYPT_RSAFULLPRIVATE_BLOB, NULL, blob, sizeof blob, &blob_size, 0), ERROR_SUCCESS, "NCryptExportKey, RSAFULLPRIVATE");
  NCRYPT_KEY_HANDLE copy = 0;
  check_status(NCryptImportKey(provider, 0, BCRYPT_RSAFULLPRIVATE_BLOB, NULL, &copy, blob, blob_size, 0), ERROR_SUCCESS, "NCryptImportKey of it");
  check_status(NCryptSignHash(copy, &pkcs1, digest, 32, signature, sizeof signature, &size, BCRYPT_PAD_PKCS1), ERROR_SUCCESS, "which signs");
  check(BCryptVerifySignature(pub, &pkcs1, digest, 32, signature, size, BCRYPT_PAD_PKCS1) == 0, "as the first key");
  NCryptFreeObject(copy);
  BCryptDestroyKey(pub);
  BCryptCloseAlgorithmProvider(alg, 0);
  NCryptFreeObject(key);
}

static void ecc(NCRYPT_PROV_HANDLE provider) {
  NCRYPT_KEY_HANDLE key = 0;
  check_status(NCryptCreatePersistedKey(provider, &key, NCRYPT_ECDSA_P256_ALGORITHM, NULL, 0, 0), ERROR_SUCCESS, "NCryptCreatePersistedKey: ECDSA P-256");
  check_status(NCryptFinalizeKey(key, 0), ERROR_SUCCESS, "NCryptFinalizeKey");
  BYTE digest[32], signature[64];
  for (int i = 0; i < 32; ++i) digest[i] = (BYTE)(255 - i);
  DWORD size = 0;
  check_status(NCryptSignHash(key, NULL, digest, 32, signature, sizeof signature, &size, 0), ERROR_SUCCESS, "NCryptSignHash");
  check(size == 64, "a 64-byte signature");
  check_status(NCryptVerifySignature(key, NULL, digest, 32, signature, size, 0), ERROR_SUCCESS, "NCryptVerifySignature accepts it");
  digest[0] ^= 1;
  check_status(NCryptVerifySignature(key, NULL, digest, 32, signature, size, 0), NTE_BAD_SIGNATURE, "and refuses it for another digest");
  NCryptFreeObject(key);

  NCRYPT_KEY_HANDLE a = 0, b = 0;
  NCryptCreatePersistedKey(provider, &a, NCRYPT_ECDH_P256_ALGORITHM, NULL, 0, 0);
  NCryptCreatePersistedKey(provider, &b, NCRYPT_ECDH_P256_ALGORITHM, NULL, 0, 0);
  check(NCryptFinalizeKey(a, 0) == ERROR_SUCCESS && NCryptFinalizeKey(b, 0) == ERROR_SUCCESS, "two ECDH P-256 keys");
  BYTE blob_a[200], blob_b[200];
  DWORD size_a = 0, size_b = 0;
  NCryptExportKey(a, 0, BCRYPT_ECCPUBLIC_BLOB, NULL, blob_a, sizeof blob_a, &size_a, 0);
  NCryptExportKey(b, 0, BCRYPT_ECCPUBLIC_BLOB, NULL, blob_b, sizeof blob_b, &size_b, 0);
  NCRYPT_KEY_HANDLE pub_a = 0, pub_b = 0;
  NCryptImportKey(provider, 0, BCRYPT_ECCPUBLIC_BLOB, NULL, &pub_a, blob_a, size_a, 0);
  NCryptImportKey(provider, 0, BCRYPT_ECCPUBLIC_BLOB, NULL, &pub_b, blob_b, size_b, 0);
  NCRYPT_SECRET_HANDLE s1 = 0, s2 = 0;
  check_status(NCryptSecretAgreement(a, pub_b, &s1, 0), ERROR_SUCCESS, "NCryptSecretAgreement, one way");
  check_status(NCryptSecretAgreement(b, pub_a, &s2, 0), ERROR_SUCCESS, "and the other");
  BYTE k1[32], k2[32];
  DWORD n1 = 0, n2 = 0;
  check(NCryptDeriveKey(s1, BCRYPT_KDF_RAW_SECRET, NULL, k1, sizeof k1, &n1, 0) == ERROR_SUCCESS &&
        NCryptDeriveKey(s2, BCRYPT_KDF_RAW_SECRET, NULL, k2, sizeof k2, &n2, 0) == ERROR_SUCCESS && n1 == 32 && n2 == 32 && memcmp(k1, k2, 32) == 0,
        "NCryptDeriveKey: both sides have the same secret");
  NCryptFreeObject(s1);
  NCryptFreeObject(s2);
  NCryptFreeObject(pub_a);
  NCryptFreeObject(pub_b);
  NCryptFreeObject(a);
  NCryptFreeObject(b);
}

static void enumerations(NCRYPT_PROV_HANDLE provider) {
  DWORD count = 0;
  NCryptProviderName *providers = NULL;
  check(NCryptEnumStorageProviders(&count, &providers, 0) == ERROR_SUCCESS && count >= 1 && wcscmp(providers[0].pszName, MS_KEY_STORAGE_PROVIDER) == 0,
        "NCryptEnumStorageProviders: the software provider");
  if (providers) NCryptFreeBuffer(providers);
  NCryptAlgorithmName *algorithms = NULL;
  count = 0;
  check(NCryptEnumAlgorithms(provider, NCRYPT_CIPHER_OPERATION, &count, &algorithms, 0) == ERROR_SUCCESS && count >= 1, "NCryptEnumAlgorithms: ciphers");
  int aes = 0;
  for (DWORD i = 0; i < count; ++i) aes |= wcscmp(algorithms[i].pszName, L"AES") == 0;
  check(aes, "AES among them");
  int des = 0;
  for (DWORD i = 0; i < count; ++i) des += wcscmp(algorithms[i].pszName, L"DES") == 0 || wcscmp(algorithms[i].pszName, L"3DES") == 0 ||
                                           wcscmp(algorithms[i].pszName, L"3DES_112") == 0 || wcscmp(algorithms[i].pszName, L"DESX") == 0 ||
                                           wcscmp(algorithms[i].pszName, L"RC2") == 0;
  check(des == 5, "and DES, 3DES, 3DES_112, DESX and RC2");
  if (algorithms) NCryptFreeBuffer(algorithms);
  check_status(NCryptIsAlgSupported(provider, BCRYPT_RSA_ALGORITHM, 0), ERROR_SUCCESS, "NCryptIsAlgSupported(RSA)");
  check_status(NCryptIsAlgSupported(provider, BCRYPT_3DES_ALGORITHM, 0), ERROR_SUCCESS, "NCryptIsAlgSupported(3DES)");
  check_status(NCryptIsAlgSupported(provider, L"NoSuchAlgorithm", 0), NTE_NOT_SUPPORTED, "NCryptIsAlgSupported of no algorithm: NTE_NOT_SUPPORTED");
  NCRYPT_PROV_HANDLE other = 0;
  check(NCryptOpenStorageProvider(&other, L"No Such Provider", 0) != ERROR_SUCCESS, "NCryptOpenStorageProvider of a provider that is not there fails");
  check_status(NCryptOpenStorageProvider(&other, NULL, 0), ERROR_SUCCESS, "NCryptOpenStorageProvider(NULL): the default");
  NCryptFreeObject(other);
}

int main(int argc, char **argv) {
  if (argc == 3 && strcmp(argv[1], "reopen") == 0) return reopen(argv[2]);
  printf(NAME ": started\n");
  NCRYPT_PROV_HANDLE provider = 0;
  check_status(NCryptOpenStorageProvider(&provider, MS_KEY_STORAGE_PROVIDER, 0), ERROR_SUCCESS, "NCryptOpenStorageProvider(MS_KEY_STORAGE_PROVIDER)");
  if (!provider) {
    printf(NAME ": %d checks passed, some FAILED\n", g_passed);
    return 1;
  }
  chrome_flow(provider);
  aes_vector(provider);
  des_family(provider);
  desx_rc2(provider);
  rsa(provider);
  ecc(provider);
  enumerations(provider);
  check_status(NCryptFreeObject(provider), ERROR_SUCCESS, "NCryptFreeObject of the provider");
  printf(g_failed == 0 ? NAME ": all %d checks passed\n" : NAME ": %d checks passed, some FAILED\n", g_passed);
  fflush(stdout);
  return g_failed == 0 ? 42 : 1;
}
