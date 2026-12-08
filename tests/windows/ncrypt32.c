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
#include <stdlib.h>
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
#ifndef STATUS_AUTH_TAG_MISMATCH
#define STATUS_AUTH_TAG_MISMATCH ((NTSTATUS)0xC000A002)
#endif
#ifndef STATUS_INVALID_BUFFER_SIZE
#define STATUS_INVALID_BUFFER_SIZE ((NTSTATUS)0xC0000206)
#endif
#ifndef STATUS_UNSUCCESSFUL
#define STATUS_UNSUCCESSFUL ((NTSTATUS)0xC0000001)
#endif
#ifndef STATUS_BUFFER_TOO_SMALL
#define STATUS_BUFFER_TOO_SMALL ((NTSTATUS)0xC0000023)
#endif
#ifndef STATUS_INVALID_SIGNATURE
#define STATUS_INVALID_SIGNATURE ((NTSTATUS)0xC000A000)
#endif

#ifndef BCRYPT_ECDH_PUBLIC_GENERIC_MAGIC
#define BCRYPT_ECDH_PUBLIC_GENERIC_MAGIC 0x504B4345
#define BCRYPT_ECDH_PRIVATE_GENERIC_MAGIC 0x564B4345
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
  char text[600];
  if (size * 2 >= sizeof text) return 0;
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

/* bcrypt's MD2 (RFC 1319), HMAC-MD2 and HMAC-MD4, AES-CMAC, AES-GMAC, AES-GCM in chained calls and with AES-192 and short tags, and AES-CCM, against
 * OpenSSL (HMAC-MD2: an independent MD2). The key is 00..1f, the nonce a0.., the AAD 40.. (20 bytes), the data 10.. (37 bytes). */
static void macs_and_aead(void) {
  BYTE key[32], m[64], nonce[13], aad[20], pt[37], out[64], back[64], tag[16], digest[16], context[16];
  for (int i = 0; i < 32; ++i) key[i] = (BYTE)i;
  for (int i = 0; i < 64; ++i) m[i] = (BYTE)(i * 7 + 1);
  for (int i = 0; i < 13; ++i) nonce[i] = (BYTE)(0xa0 + i);
  for (int i = 0; i < 20; ++i) aad[i] = (BYTE)(0x40 + i);
  for (int i = 0; i < 37; ++i) pt[i] = (BYTE)(0x10 + i);
  ULONG size = 0;
  DWORD value = 0;

  check(BCryptHash(BCRYPT_MD2_ALG_HANDLE, NULL, 0, (BYTE *)"abc", 3, digest, 16) == 0 && hex_is(digest, 16, "da853b0d3f88d99b30283a69e6ded6bb"), "MD2(abc)");
  const char *fox = "The quick brown fox jumps over the lazy dog";
  check(BCryptHash(BCRYPT_HMAC_MD2_ALG_HANDLE, (BYTE *)"key", 3, (BYTE *)fox, 43, digest, 16) == 0 && hex_is(digest, 16, "13758b9534bfb38d850457814613b0c1"),
        "HMAC-MD2");
  check(BCryptHash(BCRYPT_HMAC_MD4_ALG_HANDLE, (BYTE *)"key", 3, (BYTE *)fox, 43, digest, 16) == 0 && hex_is(digest, 16, "8d3366c440a9c65124ab0b5f4ca27338"),
        "HMAC-MD4");
  BCRYPT_ALG_HANDLE md2 = NULL;
  BCRYPT_HASH_HANDLE hash = NULL;
  check(BCryptOpenAlgorithmProvider(&md2, BCRYPT_MD2_ALGORITHM, NULL, 0) == 0 && BCryptGetProperty(md2, BCRYPT_HASH_LENGTH, (BYTE *)&value, 4, &size, 0) == 0 &&
        value == 16 && BCryptGetProperty(md2, BCRYPT_HASH_BLOCK_LENGTH, (BYTE *)&value, 4, &size, 0) == 0 && value == 16, "MD2 by name: 16 bytes, blocks of 16");
  check(BCryptCreateHash(md2, &hash, NULL, 0, NULL, 0, 0) == 0 && BCryptHashData(hash, (BYTE *)"message ", 8, 0) == 0 &&
        BCryptHashData(hash, (BYTE *)"digest", 6, 0) == 0 && BCryptFinishHash(hash, digest, 16, 0) == 0 && hex_is(digest, 16, "ab4f496bfb2a530b219ff33031fe06b0"),
        "MD2 in pieces");
  BCryptDestroyHash(hash);
  BCryptCloseAlgorithmProvider(md2, 0);

  static const BYTE cmac_key[16] = {0x2b, 0x7e, 0x15, 0x16, 0x28, 0xae, 0xd2, 0xa6, 0xab, 0xf7, 0x15, 0x88, 0x09, 0xcf, 0x4f, 0x3c};
  static const BYTE cmac_msg[16] = {0x6b, 0xc1, 0xbe, 0xe2, 0x2e, 0x40, 0x9f, 0x96, 0xe9, 0x3d, 0x7e, 0x11, 0x73, 0x93, 0x17, 0x2a};
  check(BCryptHash(BCRYPT_AES_CMAC_ALG_HANDLE, (BYTE *)cmac_key, 16, (BYTE *)cmac_msg, 16, digest, 16) == 0 && hex_is(digest, 16, "070a16b46b4d4144f79bdd9dd04a287c"),
        "AES-CMAC: RFC 4493's example 2");
  BCRYPT_ALG_HANDLE cmac = NULL;
  check(BCryptOpenAlgorithmProvider(&cmac, BCRYPT_AES_CMAC_ALGORITHM, NULL, 0) == 0 && BCryptCreateHash(cmac, &hash, NULL, 0, key, 32, 0) == 0 &&
        BCryptHashData(hash, m, 40, 0) == 0 && BCryptFinishHash(hash, digest, 16, 0) == 0 && hex_is(digest, 16, "ec245fd6101e7c47ba8b1bedb2e1d53f"),
        "AES-CMAC with a 256-bit key: OpenSSL's");
  BCryptDestroyHash(hash);
  check(BCryptCreateHash(cmac, &hash, NULL, 0, key, 20, 0) == STATUS_INVALID_PARAMETER, "and no key that is not AES's");
  BCryptCloseAlgorithmProvider(cmac, 0);

  BCRYPT_ALG_HANDLE gmac = NULL;
  check(BCryptOpenAlgorithmProvider(&gmac, BCRYPT_AES_GMAC_ALGORITHM, NULL, 0) == 0 && BCryptCreateHash(gmac, &hash, NULL, 0, key, 32, 0) == 0, "AES-GMAC");
  check(BCryptHashData(hash, m, 64, 0) == 0 && BCryptFinishHash(hash, digest, 16, 0) == STATUS_INVALID_PARAMETER, "a GMAC wants its nonce");
  check(BCryptSetProperty(hash, BCRYPT_INITIALIZATION_VECTOR, nonce, 8, 0) == STATUS_INVALID_PARAMETER, "of 12 bytes");
  check(BCryptSetProperty(hash, BCRYPT_INITIALIZATION_VECTOR, nonce, 12, 0) == 0 && BCryptHashData(hash, m, 64, 0) == 0 &&
        BCryptFinishHash(hash, digest, 16, 0) == 0 && hex_is(digest, 16, "1eb169f0af188c18359360bb7c5838f3"), "AES-GMAC with a 256-bit key: OpenSSL's");
  BCryptDestroyHash(hash);
  BCryptCloseAlgorithmProvider(gmac, 0);

  BCRYPT_AUTHENTICATED_CIPHER_MODE_INFO info;
  BCRYPT_KEY_HANDLE k = NULL;
  BCRYPT_INIT_AUTH_MODE_INFO(info);
  info.pbNonce = nonce; info.cbNonce = 12; info.pbAuthData = aad; info.cbAuthData = 20; info.pbTag = tag; info.cbTag = 16;
  check(BCryptGenerateSymmetricKey(BCRYPT_AES_GCM_ALG_HANDLE, &k, NULL, 0, key, 24, 0) == 0 &&
        BCryptEncrypt(k, pt, 37, &info, NULL, 0, out, sizeof out, &size, 0) == 0 && size == 37 &&
        hex_is(out, 37, "2b73ac71ed460e64e62ca5daf3c0ea66b4360931b91768febaa500c05a9f9614bb6ff69fec") && hex_is(tag, 16, "81a713278d8efb9d207d28788020f2f4"),
        "AES-192 GCM: OpenSSL's");
  BCryptDestroyKey(k);
  const char *gcm_ct = "ba972aa86a9c251d9261af1b5a0fae7f73cf012ba7321b880d395bb06ea0a187aa9277023b";
  check(BCryptGenerateSymmetricKey(BCRYPT_AES_GCM_ALG_HANDLE, &k, NULL, 0, key, 16, 0) == 0, "an AES-128 GCM key");
  /* chained: 32 bytes, then the last 5 with a 12-byte tag */
  BCRYPT_INIT_AUTH_MODE_INFO(info);
  info.pbNonce = nonce; info.cbNonce = 12; info.pbAuthData = aad; info.cbAuthData = 20; info.pbTag = tag; info.cbTag = 12;
  info.pbMacContext = context; info.cbMacContext = sizeof context; info.dwFlags = BCRYPT_AUTH_MODE_CHAIN_CALLS_FLAG;
  NTSTATUS first = BCryptEncrypt(k, pt, 32, &info, NULL, 0, out, sizeof out, &size, 0);
  check(first == 0 && (info.dwFlags & BCRYPT_AUTH_MODE_IN_PROGRESS_FLAG) && info.cbAAD == 20 && info.cbData == 32, "GCM in chained calls: the first");
  check(BCryptEncrypt(k, pt + 32, 3, &info, NULL, 0, out + 32, 16, &size, 0) == STATUS_INVALID_BUFFER_SIZE, "a call in the chain takes whole blocks");
  info.dwFlags &= ~BCRYPT_AUTH_MODE_CHAIN_CALLS_FLAG;
  check(BCryptEncrypt(k, pt + 32, 5, &info, NULL, 0, out + 32, 16, &size, 0) == 0 && size == 5 && hex_is(out, 37, gcm_ct) &&
        hex_is(tag, 12, "835eec4fbfed930b59455e81") && !(info.dwFlags & BCRYPT_AUTH_MODE_IN_PROGRESS_FLAG), "and the last: OpenSSL's data and tag");
  BCRYPT_INIT_AUTH_MODE_INFO(info);
  info.pbNonce = nonce; info.cbNonce = 12; info.pbAuthData = aad; info.cbAuthData = 20; info.pbTag = tag; info.cbTag = 12;
  check(BCryptDecrypt(k, out, 37, &info, NULL, 0, back, sizeof back, &size, 0) == 0 && size == 37 && memcmp(back, pt, 37) == 0, "decrypted in one call with the 12-byte tag");
  info.cbTag = 8;
  check(BCryptDecrypt(k, out, 37, &info, NULL, 0, back, sizeof back, &size, 0) == STATUS_INVALID_PARAMETER, "GCM tags are 12 to 16 bytes");
  info.cbTag = 12;
  tag[3] ^= 1;
  memset(back, 0, sizeof back);
  check(BCryptDecrypt(k, out, 37, &info, NULL, 0, back, sizeof back, &size, 0) == STATUS_AUTH_TAG_MISMATCH && back[0] == 0, "a changed tag: no data comes out");
  BCryptDestroyKey(k);

  BCRYPT_ALG_HANDLE aes = NULL;
  BCRYPT_AUTH_TAG_LENGTHS_STRUCT tags = {0};
  check(BCryptOpenAlgorithmProvider(&aes, BCRYPT_AES_ALGORITHM, NULL, 0) == 0 &&
        BCryptGetProperty(aes, BCRYPT_AUTH_TAG_LENGTH, (BYTE *)&tags, sizeof tags, &size, 0) == STATUS_NOT_SUPPORTED, "no tag lengths in CBC mode");
  check(BCryptSetProperty(aes, BCRYPT_CHAINING_MODE, (BYTE *)BCRYPT_CHAIN_MODE_CCM, sizeof BCRYPT_CHAIN_MODE_CCM, 0) == 0 &&
        BCryptGetProperty(aes, BCRYPT_AUTH_TAG_LENGTH, (BYTE *)&tags, sizeof tags, &size, 0) == 0 && tags.dwMinLength == 4 && tags.dwMaxLength == 16 &&
        tags.dwIncrement == 2, "CCM: tags of 4 to 16 bytes in steps of 2");
  BCRYPT_INIT_AUTH_MODE_INFO(info);
  info.pbNonce = nonce; info.cbNonce = 13; info.pbAuthData = aad; info.cbAuthData = 20; info.pbTag = tag; info.cbTag = 16;
  check(BCryptGenerateSymmetricKey(aes, &k, NULL, 0, key, 16, 0) == 0 && BCryptEncrypt(k, pt, 37, &info, NULL, 0, out, sizeof out, &size, 0) == 0 &&
        size == 37 && hex_is(out, 37, "49bc52c763bb0af75c8c8f63a8a40cf314abaef7afcbfbb53da0857fa3bda5f2fba5e90c62") && hex_is(tag, 16, "5fd336005bffbc133c1f171620203ae9"),
        "AES-CCM, a 13-byte nonce and a 16-byte tag: OpenSSL's");
  check(BCryptDecrypt(k, out, 37, &info, NULL, 0, back, sizeof back, &size, 0) == 0 && memcmp(back, pt, 37) == 0, "and back");
  out[36] ^= 0x40;
  memset(back, 0, sizeof back);
  check(BCryptDecrypt(k, out, 37, &info, NULL, 0, back, sizeof back, &size, 0) == STATUS_AUTH_TAG_MISMATCH && back[0] == 0, "changed data: no data comes out");
  info.cbTag = 5;
  check(BCryptEncrypt(k, pt, 37, &info, NULL, 0, out, sizeof out, &size, 0) == STATUS_INVALID_PARAMETER, "odd tags are refused");
  info.cbTag = 16; info.cbNonce = 6;
  check(BCryptEncrypt(k, pt, 37, &info, NULL, 0, out, sizeof out, &size, 0) == STATUS_INVALID_PARAMETER, "and nonces under 7 bytes");
  BCryptDestroyKey(k);
  BCryptCloseAlgorithmProvider(aes, 0);
  BCRYPT_INIT_AUTH_MODE_INFO(info);
  info.pbNonce = nonce; info.cbNonce = 12; info.pbAuthData = aad; info.cbAuthData = 20; info.pbTag = tag; info.cbTag = 8;
  check(BCryptGenerateSymmetricKey(BCRYPT_AES_CCM_ALG_HANDLE, &k, NULL, 0, key, 24, 0) == 0 && BCryptEncrypt(k, pt, 37, &info, NULL, 0, out, sizeof out, &size, 0) == 0 &&
        hex_is(out, 37, "0b4f7968de491cd91f1dd4423ec26ab848ed9691d1330d6cb6b5e99541b3f526a319328758") && hex_is(tag, 8, "769e252c64990a46"),
        "BCRYPT_AES_CCM_ALG_HANDLE, AES-192, a 12-byte nonce and an 8-byte tag: OpenSSL's");
  /* the same message in chained calls (16 + 16 + 5 bytes, then 32 + 5, then everything in the last call), and back the same way */
  static const ULONG splits[3][3] = {{16, 16, 5}, {32, 5, 0}, {37, 0, 0}};
  for (int n = 0; n < 3; ++n) {
    BYTE chained[64], mac[16], context[16], tag2[16];
    BCRYPT_INIT_AUTH_MODE_INFO(info);
    info.pbNonce = nonce; info.cbNonce = 12; info.pbAuthData = aad; info.cbAuthData = 20; info.pbTag = tag2; info.cbTag = 8;
    info.pbMacContext = mac; info.cbMacContext = sizeof mac;
    ULONG at = 0, parts = splits[n][2] ? 3 : splits[n][1] ? 2 : 1;
    int ok = 1;
    for (ULONG part = 0; part < parts; ++part) {
      if (part + 1 < parts) info.dwFlags |= BCRYPT_AUTH_MODE_CHAIN_CALLS_FLAG; else info.dwFlags &= ~BCRYPT_AUTH_MODE_CHAIN_CALLS_FLAG;
      ok &= BCryptEncrypt(k, pt + at, splits[n][part], &info, NULL, 0, chained + at, splits[n][part], &size, 0) == 0 && size == splits[n][part];
      at += splits[n][part];
    }
    char line[120];
    snprintf(line, sizeof line, "AES-CCM chained (%lu parts): the same ciphertext and tag as in one call", (unsigned long)parts);
    check(ok && hex_is(chained, 37, "0b4f7968de491cd91f1dd4423ec26ab848ed9691d1330d6cb6b5e99541b3f526a319328758") && hex_is(tag2, 8, "769e252c64990a46") && (parts == 1 || (info.cbData == 37 &&
              info.cbAAD == 20)) && !(info.dwFlags & BCRYPT_AUTH_MODE_IN_PROGRESS_FLAG),
          line);
    info.dwFlags = 0;
    info.pbMacContext = context;
    at = 0;
    ok = 1;
    memset(back, 0, sizeof back);
    for (ULONG part = 0; part < parts; ++part) {
      if (part + 1 < parts) info.dwFlags |= BCRYPT_AUTH_MODE_CHAIN_CALLS_FLAG; else info.dwFlags &= ~BCRYPT_AUTH_MODE_CHAIN_CALLS_FLAG;
      ok &= BCryptDecrypt(k, chained + at, splits[n][part], &info, NULL, 0, back + at, splits[n][part], &size, 0) == 0;
      at += splits[n][part];
    }
    check(ok && memcmp(back, pt, 37) == 0, "and decrypted in the same parts");
  }
  {
    BYTE chained[64], mac[16], tag2[16];
    BCRYPT_INIT_AUTH_MODE_INFO(info);
    info.pbNonce = nonce; info.cbNonce = 13; info.pbTag = tag2; info.cbTag = 16; info.pbMacContext = mac; info.cbMacContext = sizeof mac;
    info.dwFlags = BCRYPT_AUTH_MODE_CHAIN_CALLS_FLAG;
    check(BCryptEncrypt(k, pt, 10, &info, NULL, 0, chained, sizeof chained, &size, 0) == STATUS_INVALID_BUFFER_SIZE, "AES-CCM chained: a part that is not whole blocks");
    check(BCryptEncrypt(k, pt, 32, &info, NULL, 0, chained, sizeof chained, &size, 0) == 0, "AES-CCM chained without AAD: the first part");
    info.dwFlags &= ~BCRYPT_AUTH_MODE_CHAIN_CALLS_FLAG;
    check(BCryptEncrypt(k, pt + 32, 5, &info, NULL, 0, chained + 32, 5, &size, 0) == 0, "and the last");
    BYTE single[64], tag3[16];
    BCRYPT_INIT_AUTH_MODE_INFO(info);
    info.pbNonce = nonce; info.cbNonce = 13; info.pbTag = tag3; info.cbTag = 16;
    check(BCryptEncrypt(k, pt, 37, &info, NULL, 0, single, sizeof single, &size, 0) == 0 && memcmp(single, chained, 37) == 0 && memcmp(tag2, tag3, 16) == 0,
          "the same as one call");
    tag2[0] ^= 1;
    BCRYPT_INIT_AUTH_MODE_INFO(info);
    info.pbNonce = nonce; info.cbNonce = 13; info.pbTag = tag2; info.cbTag = 16; info.pbMacContext = mac; info.cbMacContext = sizeof mac;
    info.dwFlags = BCRYPT_AUTH_MODE_CHAIN_CALLS_FLAG;
    BCryptDecrypt(k, chained, 32, &info, NULL, 0, back, sizeof back, &size, 0);
    info.dwFlags &= ~BCRYPT_AUTH_MODE_CHAIN_CALLS_FLAG;
    check(BCryptDecrypt(k, chained + 32, 5, &info, NULL, 0, back + 32, 5, &size, 0) == STATUS_AUTH_TAG_MISMATCH, "AES-CCM chained: a changed tag: STATUS_AUTH_TAG_MISMATCH");
  }
  BCryptDestroyKey(k);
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

/* P-521 against keys, a shared secret and signatures made by OpenSSL (the signatures with the key d1 over digest[i] = i*3+9, the
 * whole 64 bytes and its first 32), and the generic ECDSA and ECDH providers that take their curve as a property */
static const char kP521D1[] = "012a4f7499bee3082d52779cc1e60b30557a9fc4e90e33587da2c7ec11365b80a5caef14395e83a8cdf2173c6186abd0f51a3f6489aed3f81d42678cb1d6fb20456a";
static const char kP521D2[] = "00d3dee9f4ff0a15202b36414c57626d78838e99a4afbac5d0dbe6f1fc07121d28333e49545f6a75808b96a1acb7c2cdd8e3eef9040f1a25303b46515c67727d8893";
static const char kP521Q1[] = "00f349e5e5f6d1fcdd936c8b8f4c93059cfb9802b86c3634af92ada2d3905af859b544ddeeb85c0220e573a41e854201c448aceb253efb5c5bf3845acaf2510477"
                              "07003eb04f23f985db5dcb986687cad90378bd588c00a01f9af534e74f6303e4a33469776717da6f7759d44ab11842cf56b6b4817fc17c9af99d0ae0df978e86d8bc3f";
static const char kP521Q2[] = "0070de0a68375c5f4c21d7141be6c5112ab1f3365156314170276c978ed1a35cb013e0933ea6317ed56b0b2fb8cb8ec7c6c8b0935c42b387943e93be066f7f09d8bc"
                              "00814ee6e8ff4f1b62f885f73f14b8976117b4de208549b713043d9d6bc425df0a07ba3300b9eae63f1fb2164d0755c2c06d8f200b832683c6e94a956e729f57cb79";
static const char kP521Shared[] = "007f8de4dcf6310ead2b7204c6fce8a0160b02ef1e85638a7c4575f898d59d7684b5da12ad8e519f47ed3fe040a9d19f3144ad5f5843c8f379d47d9dcc7044a07c06";
static const char kP521Sig64[] = "0139b1cb1b22077751f03ffb690849741e9992453b62dcb50a652fd94b2b04dedc9cc6fc267ab9c7ef0a2fed940ac7d15bdffb5eacae4d21bedc417e27345a1ad8c9"
                                 "01b54453cb7098558236840c391afbf6ab61939eb40678b7c307e08bf0760d0294eeb763bf971c81bc74e5782908d3247f16d1e919f9d63e10632d84fd6e28b2db53";
static const char kP521Sig32[] = "00d9238f06191dc6c4aeb307034d4b05c8233bcd24f8d26edd07620900f9f2d94279a786421ce56fbaee5983db5640323dae590888995cabd1aaba0919140d88eb5f"
                                 "014c31fc755628ff6e06992db4e7010a4c87a6fa870c08cd34a5ef2b0f90f4288dddf9b5202f4adbcaf656191b8b27c5b341f762a7d658a37d05b6d3cde40cc59e74";

/* a BCRYPT_ECCKEY_BLOB for P-521: the header, X and Y, and (with d) the private value */
static DWORD p521_blob(BYTE *blob, ULONG magic, const char *q, const char *d) {
  BCRYPT_ECCKEY_BLOB header = {magic, 66};
  memcpy(blob, &header, sizeof header);
  DWORD size = sizeof header + from_hex(q, blob + sizeof header, 132);
  if (d) size += from_hex(d, blob + size, 66);
  return size;
}

static void p521(NCRYPT_PROV_HANDLE provider) {
  BCRYPT_ALG_HANDLE ecdh = NULL, ecdsa = NULL;
  check_status(BCryptOpenAlgorithmProvider(&ecdh, BCRYPT_ECDH_P521_ALGORITHM, NULL, 0), 0, "BCryptOpenAlgorithmProvider(ECDH_P521)");
  check_status(BCryptOpenAlgorithmProvider(&ecdsa, BCRYPT_ECDSA_P521_ALGORITHM, NULL, 0), 0, "BCryptOpenAlgorithmProvider(ECDSA_P521)");
  BYTE blob[sizeof(BCRYPT_ECCKEY_BLOB) + 3 * 66], out[200];
  DWORD size = p521_blob(blob, BCRYPT_ECDH_PRIVATE_P521_MAGIC, kP521Q1, kP521D1);
  BCRYPT_KEY_HANDLE k1 = NULL, p2 = NULL;
  check_status(BCryptImportKeyPair(ecdh, NULL, BCRYPT_ECCPRIVATE_BLOB, &k1, blob, size, 0), 0, "BCryptImportKeyPair: a P-521 ECDH private key");
  size = p521_blob(blob, BCRYPT_ECDH_PUBLIC_P521_MAGIC, kP521Q2, NULL);
  check_status(BCryptImportKeyPair(ecdh, NULL, BCRYPT_ECCPUBLIC_BLOB, &p2, blob, size, 0), 0, "and the other side's public key");
  BCRYPT_SECRET_HANDLE secret = NULL;
  check_status(BCryptSecretAgreement(k1, p2, &secret, 0), 0, "BCryptSecretAgreement on P-521");
  DWORD n = 0;
  check_status(BCryptDeriveKey(secret, BCRYPT_KDF_RAW_SECRET, NULL, out, sizeof out, &n, 0), 0, "BCryptDeriveKey(RAW_SECRET)");
  BYTE shared[66];
  from_hex(kP521Shared, shared, sizeof shared);
  int same = n == 66;
  for (DWORD i = 0; same && i < 66; ++i) same = out[i] == shared[65 - i];
  check(same, "the 66-byte secret is OpenSSL's, least significant byte first");
  if (secret) BCryptDestroySecret(secret);
  size = 0;
  check(BCryptExportKey(k1, NULL, BCRYPT_ECCPUBLIC_BLOB, out, sizeof out, &size, 0) == 0 && size == sizeof(BCRYPT_ECCKEY_BLOB) + 132 &&
        ((BCRYPT_ECCKEY_BLOB *)out)->dwMagic == BCRYPT_ECDH_PUBLIC_P521_MAGIC && ((BCRYPT_ECCKEY_BLOB *)out)->cbKey == 66 &&
        hex_is(out + sizeof(BCRYPT_ECCKEY_BLOB), 132, kP521Q1),
        "BCryptExportKey(ECCPUBLIC_BLOB) gives the public point back");
  BCryptDestroyKey(k1);
  BCryptDestroyKey(p2);

  /* OpenSSL's signatures verify with the public key, and a signature of ours with the private one */
  size = p521_blob(blob, BCRYPT_ECDSA_PUBLIC_P521_MAGIC, kP521Q1, NULL);
  BCRYPT_KEY_HANDLE pub = NULL, priv = NULL;
  check_status(BCryptImportKeyPair(ecdsa, NULL, BCRYPT_ECCPUBLIC_BLOB, &pub, blob, size, 0), 0, "BCryptImportKeyPair: a P-521 ECDSA public key");
  BYTE digest[64], sig[132];
  for (int i = 0; i < 64; ++i) digest[i] = (BYTE)(i * 3 + 9);
  from_hex(kP521Sig64, sig, sizeof sig);
  check_status(BCryptVerifySignature(pub, NULL, digest, 64, sig, 132, 0), 0, "BCryptVerifySignature: OpenSSL's signature of a 64-byte digest");
  from_hex(kP521Sig32, sig, sizeof sig);
  check_status(BCryptVerifySignature(pub, NULL, digest, 32, sig, 132, 0), 0, "and of a 32-byte digest");
  check_status(BCryptVerifySignature(pub, NULL, digest, 64, sig, 132, 0), STATUS_INVALID_SIGNATURE, "which does not verify for the other digest");
  check_status(BCryptVerifySignature(pub, NULL, digest, 32, sig, 130, 0), STATUS_INVALID_SIGNATURE, "nor at a wrong length");
  size = p521_blob(blob, BCRYPT_ECDSA_PRIVATE_P521_MAGIC, kP521Q1, kP521D1);
  check_status(BCryptImportKeyPair(ecdsa, NULL, BCRYPT_ECCPRIVATE_BLOB, &priv, blob, size, 0), 0, "BCryptImportKeyPair: the private key");
  n = 0;
  check(BCryptSignHash(priv, NULL, digest, 64, NULL, 0, &n, 0) == 0 && n == 132, "BCryptSignHash: a 132-byte signature");
  check_status(BCryptSignHash(priv, NULL, digest, 64, sig, sizeof sig, &n, 0), 0, "BCryptSignHash on P-521");
  check_status(BCryptVerifySignature(pub, NULL, digest, 64, sig, n, 0), 0, "which the public key verifies");
  DWORD bits = 0;
  check(BCryptGetProperty(priv, BCRYPT_KEY_LENGTH, (BYTE *)&bits, sizeof bits, &n, 0) == 0 && bits == 521, "BCRYPT_KEY_LENGTH: 521");
  /* a private value that is the order or above is refused */
  size = p521_blob(blob, BCRYPT_ECDSA_PRIVATE_P521_MAGIC, kP521Q1, kP521D1);
  memset(blob + size - 66, 0xff, 66);
  BCRYPT_KEY_HANDLE bad = NULL;
  check(BCryptImportKeyPair(ecdsa, NULL, BCRYPT_ECCPRIVATE_BLOB, &bad, blob, size, 0) != 0, "a private value above the order is refused");
  if (bad) BCryptDestroyKey(bad);
  BCryptDestroyKey(pub);
  BCryptDestroyKey(priv);
  BCRYPT_KEY_HANDLE gen = NULL;
  check(BCryptGenerateKeyPair(ecdsa, &gen, 521, 0) == 0 && BCryptFinalizeKeyPair(gen, 0) == 0, "BCryptGenerateKeyPair(521) and finalize");
  check(BCryptSignHash(gen, NULL, digest, 48, sig, sizeof sig, &n, 0) == 0 && n == 132 && BCryptVerifySignature(gen, NULL, digest, 48, sig, n, 0) == 0,
        "a generated P-521 key signs and verifies");
  if (gen) BCryptDestroyKey(gen);
  gen = NULL;
  check_status(BCryptGenerateKeyPair(ecdsa, &gen, 384, 0), STATUS_INVALID_PARAMETER, "BCryptGenerateKeyPair(ECDSA_P521, 384): INVALID_PARAMETER");
  BCryptCloseAlgorithmProvider(ecdh, 0);
  BCryptCloseAlgorithmProvider(ecdsa, 0);

  /* the generic providers: a curve is needed before a key is finalized, and the curve sets the key's size */
  BCRYPT_ALG_HANDLE generic = NULL;
  check_status(BCryptOpenAlgorithmProvider(&generic, L"ECDSA", NULL, 0), 0, "BCryptOpenAlgorithmProvider(ECDSA)");
  gen = NULL;
  check_status(BCryptGenerateKeyPair(generic, &gen, 0, 0), 0, "BCryptGenerateKeyPair with no curve");
  check_status(BCryptFinalizeKeyPair(gen, 0), STATUS_INVALID_PARAMETER, "BCryptFinalizeKeyPair with no curve: INVALID_PARAMETER");
  if (gen) BCryptDestroyKey(gen);
  check_status(BCryptSetProperty(generic, L"ECCCurveName", (BYTE *)L"nistP521", sizeof L"nistP521", 0), 0, "BCRYPT_ECC_CURVE_NAME nistP521");
  check_status(BCryptSetProperty(generic, L"ECCCurveName", (BYTE *)L"nistP521", 4, 0), STATUS_NOT_SUPPORTED, "a cut-off curve name (\"ni\"): NOT_SUPPORTED");
  WCHAR curve[32];
  check(BCryptGetProperty(generic, L"ECCCurveName", (BYTE *)curve, sizeof curve, &n, 0) == 0 && wcscmp(curve, L"nistP521") == 0, "which reads back");
  gen = NULL;
  check(BCryptGenerateKeyPair(generic, &gen, 0, 0) == 0 && BCryptFinalizeKeyPair(gen, 0) == 0, "a generic ECDSA key on nistP521");
  check(BCryptSignHash(gen, NULL, digest, 64, sig, sizeof sig, &n, 0) == 0 && n == 132 && BCryptVerifySignature(gen, NULL, digest, 64, sig, n, 0) == 0,
        "signs a 132-byte signature");
  size = 0;
  check(BCryptExportKey(gen, NULL, BCRYPT_ECCPUBLIC_BLOB, out, sizeof out, &size, 0) == 0 && ((BCRYPT_ECCKEY_BLOB *)out)->dwMagic == BCRYPT_ECDSA_PUBLIC_P521_MAGIC,
        "and exports with the P-521 magic");
  if (gen) BCryptDestroyKey(gen);
  check_status(BCryptSetProperty(generic, L"ECCCurveName", (BYTE *)L"secP256r1", sizeof L"secP256r1", 0), 0, "secP256r1, the other name for P-256");
  gen = NULL;
  check(BCryptGenerateKeyPair(generic, &gen, 0, 0) == 0 && BCryptFinalizeKeyPair(gen, 0) == 0 &&
        BCryptSignHash(gen, NULL, digest, 32, sig, sizeof sig, &n, 0) == 0 && n == 64, "gives 64-byte signatures");
  if (gen) BCryptDestroyKey(gen);
  BCryptCloseAlgorithmProvider(generic, 0);

  /* ncrypt: a P-521 key in the software provider, and one imported from OpenSSL's values */
  NCRYPT_KEY_HANDLE key = 0;
  check_status(NCryptCreatePersistedKey(provider, &key, NCRYPT_ECDSA_P521_ALGORITHM, NULL, 0, 0), ERROR_SUCCESS, "NCryptCreatePersistedKey: ECDSA P-521");
  check_status(NCryptFinalizeKey(key, 0), ERROR_SUCCESS, "NCryptFinalizeKey");
  size = 0;
  check(NCryptSignHash(key, NULL, digest, 64, sig, sizeof sig, &size, 0) == ERROR_SUCCESS && size == 132, "NCryptSignHash: a 132-byte signature");
  check_status(NCryptVerifySignature(key, NULL, digest, 64, sig, size, 0), ERROR_SUCCESS, "NCryptVerifySignature accepts it");
  NCryptFreeObject(key);
  size = p521_blob(blob, BCRYPT_ECDH_PRIVATE_P521_MAGIC, kP521Q2, kP521D2);
  NCRYPT_KEY_HANDLE a = 0, b = 0;
  check_status(NCryptImportKey(provider, 0, BCRYPT_ECCPRIVATE_BLOB, NULL, &a, blob, size, 0), ERROR_SUCCESS, "NCryptImportKey: a P-521 ECDH private key");
  size = p521_blob(blob, BCRYPT_ECDH_PUBLIC_P521_MAGIC, kP521Q1, NULL);
  check_status(NCryptImportKey(provider, 0, BCRYPT_ECCPUBLIC_BLOB, NULL, &b, blob, size, 0), ERROR_SUCCESS, "and the other side's public key");
  NCRYPT_SECRET_HANDLE s = 0;
  check_status(NCryptSecretAgreement(a, b, &s, 0), ERROR_SUCCESS, "NCryptSecretAgreement on P-521");
  n = 0;
  check(NCryptDeriveKey(s, BCRYPT_KDF_RAW_SECRET, NULL, out, sizeof out, &n, 0) == ERROR_SUCCESS && n == 66, "NCryptDeriveKey: 66 bytes");
  same = n == 66;
  for (DWORD i = 0; same && i < 66; ++i) same = out[i] == shared[65 - i];
  check(same, "the same secret as OpenSSL's from the other side");
  WCHAR name[32];
  check(NCryptGetProperty(a, NCRYPT_ALGORITHM_PROPERTY, (BYTE *)name, sizeof name, &n, 0) == ERROR_SUCCESS && wcscmp(name, L"ECDH_P521") == 0,
        "NCRYPT_ALGORITHM_PROPERTY: ECDH_P521");
  if (s) NCryptFreeObject(s);
  NCryptFreeObject(a);
  NCryptFreeObject(b);
}

/* DSA and DH: Wine's vectors (tests/windows/wine/bcrypt/bcrypt.c, which pass on Windows): a 512-bit DSA public key with a signature, a
 * CryptoAPI DSS private key, and a 1024-bit DH private key with the secret it makes with itself (raw, then hashed with SHA-1 and SHA-256)
 * and with a peer. */
static const BYTE kDsaHash[20] = {
    0x7e, 0xe3, 0x74, 0xe7, 0xc5, 0x0b, 0x6b, 0x70, 0xdb, 0xab, 0x32, 0x6d, 0x1d, 0x51, 0xd6, 0x74, 0x79, 0x8e, 0x5b, 0x4b,
};
static const BYTE kDsaSignature[40] = {
    0x5f, 0x95, 0x1f, 0x08, 0x19, 0x44, 0xa5, 0xab, 0x28, 0x11, 0x51, 0x68, 0x82, 0x9b, 0xe4, 0xc3, 0x04, 0x1b, 0xc9, 0xdc, 0x41, 0x2a, 0x89, 0xd4,
    0x4a, 0x8b, 0x86, 0xaf, 0x98, 0x2c, 0x59, 0x0b, 0xd2, 0x88, 0xf6, 0xe8, 0x29, 0x13, 0x84, 0x49,
};
static const BYTE kDsaPublicBlob[244] = {
    0x44, 0x53, 0x50, 0x42, 0x40, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x8f, 0xd2, 0x92, 0xbb, 0x92, 0xb9, 0x00, 0xc5, 0xed, 0x52, 0xcc, 0x48, 0x4a,
    0x44, 0x1d, 0xd3, 0x74, 0xfb, 0x75, 0xd1, 0x7e, 0xb6, 0x24, 0x9b, 0x5d, 0x57, 0x0a, 0x8a, 0xc4, 0x5d, 0xab, 0x9c, 0x26, 0x86, 0xc6, 0x25, 0x16,
    0x20, 0xf9, 0xa9, 0x71, 0xbc, 0x1d, 0x30, 0xc4, 0xef, 0x8c, 0xc4, 0xdf, 0x1a, 0xaf, 0x96, 0xdf, 0x90, 0xd8, 0x85, 0x9d, 0xf9, 0x2c, 0x86, 0x8c,
    0x91, 0x39, 0x6c, 0x6d, 0x11, 0x4e, 0x53, 0x63, 0x2a, 0x2b, 0x26, 0xa7, 0xf9, 0x76, 0x74, 0x51, 0xbf, 0x08, 0x87, 0x6f, 0xe0, 0x71, 0x91, 0x24,
    0x8a, 0xc2, 0x84, 0x2d, 0x84, 0x9c, 0x5f, 0x94, 0xaa, 0x38, 0x53, 0x77, 0x84, 0xba, 0xbc, 0xff, 0x49, 0x3a, 0x08, 0x0f, 0x38, 0xb5, 0x91, 0x5c,
    0x06, 0x15, 0xa4, 0x27, 0xf4, 0xa5, 0x59, 0xaa, 0x1c, 0x41, 0xa3, 0xa0, 0xbb, 0xf7, 0x32, 0x86, 0xfb, 0x94, 0x41, 0xff, 0xcd, 0xed, 0x69, 0xeb,
    0xc6, 0x5e, 0xb6, 0xa8, 0x15, 0x82, 0x3b, 0x60, 0x1e, 0x91, 0x55, 0xd5, 0x2c, 0xa5, 0x74, 0x5a, 0x65, 0x8f, 0xc6, 0x56, 0xc4, 0x3f, 0x4e, 0xe3,
    0x3a, 0x71, 0xb2, 0x63, 0x66, 0xa4, 0x0d, 0x0d, 0xf9, 0xdd, 0x1e, 0x48, 0x81, 0xe9, 0xbf, 0x8f, 0xbb, 0x85, 0x47, 0x81, 0x68, 0x11, 0xb5, 0x91,
    0x6b, 0xc4, 0x05, 0xef, 0xa3, 0xc7, 0xbf, 0x26, 0x53, 0x4f, 0xc4, 0x10, 0xfd, 0xfa, 0xed, 0x61, 0x64, 0xd6, 0x2e, 0xad, 0x04, 0x3e, 0x82, 0xed,
    0xb2, 0x22, 0x76, 0xd0, 0x44, 0xad, 0xc1, 0x4c, 0xde, 0x33, 0xa3, 0x61, 0x55, 0xec, 0x24, 0xe5, 0x79, 0x45, 0xcf, 0x94, 0x39, 0x92, 0x9f, 0xd8,
    0x24, 0xce, 0x85, 0xb9,
};
static const BYTE kDssKey[336] = {
    0x07, 0x02, 0x00, 0x00, 0x00, 0x22, 0x00, 0x00, 0x44, 0x53, 0x53, 0x32, 0x00, 0x04, 0x00, 0x00, 0x01, 0xd1, 0xfc, 0x7a, 0x70, 0x53, 0xb2, 0x48,
    0x70, 0x23, 0x19, 0x1f, 0x3c, 0xe1, 0x26, 0x14, 0x7e, 0x9f, 0x0f, 0x7f, 0x33, 0x5e, 0x2b, 0xf7, 0xca, 0x01, 0x74, 0x8c, 0xb4, 0xfd, 0xf6, 0x44,
    0x95, 0x35, 0x56, 0xaa, 0x4d, 0x62, 0x48, 0xe2, 0xd1, 0xa2, 0x7e, 0x6e, 0xeb, 0xd6, 0xcc, 0x7c, 0xe8, 0xfd, 0x21, 0x9a, 0xa2, 0xfd, 0x7a, 0x9d,
    0x1a, 0x38, 0x69, 0x87, 0x39, 0x5a, 0x91, 0xc0, 0x52, 0x2b, 0x9f, 0x2a, 0x54, 0x78, 0x37, 0x82, 0x9a, 0x70, 0x57, 0xab, 0xec, 0x93, 0x8e, 0xac,
    0x73, 0x04, 0xe8, 0x53, 0x72, 0x72, 0x32, 0xc6, 0xcb, 0xef, 0x47, 0x98, 0x3c, 0x56, 0x49, 0x62, 0xcb, 0xbb, 0xe7, 0x34, 0x84, 0xa6, 0x72, 0x3a,
    0xbe, 0x26, 0x46, 0x86, 0xca, 0xcb, 0x35, 0x62, 0x4f, 0x19, 0x18, 0x0b, 0xb0, 0x78, 0xae, 0xd5, 0x42, 0xdf, 0x26, 0xdb, 0x85, 0x63, 0x77, 0x85,
    0x01, 0x3b, 0x32, 0xbe, 0x5c, 0xf8, 0x05, 0xc8, 0xde, 0x17, 0x7f, 0xb9, 0x03, 0x82, 0xfa, 0xf1, 0x9e, 0x32, 0x73, 0xfa, 0x8d, 0xea, 0xa3, 0x30,
    0x48, 0xe2, 0xdf, 0x5a, 0xcb, 0x83, 0x3d, 0xff, 0x56, 0xe9, 0xc0, 0x94, 0xf8, 0x6d, 0xb3, 0xaf, 0x4a, 0x97, 0xb9, 0x43, 0x0e, 0xd4, 0x28, 0x98,
    0x57, 0x2e, 0x3a, 0xca, 0xde, 0x6f, 0x45, 0x0d, 0xfb, 0x58, 0xec, 0x78, 0x34, 0x2e, 0x46, 0x4d, 0xfe, 0x98, 0x02, 0xbb, 0xef, 0x07, 0x1a, 0x13,
    0xb6, 0xc2, 0x2c, 0x06, 0xd9, 0x0c, 0xc4, 0xb0, 0x4c, 0x3a, 0xfc, 0x01, 0x63, 0xb5, 0x5a, 0x5d, 0x2d, 0x9c, 0x47, 0x04, 0x67, 0x51, 0xf2, 0x52,
    0xf5, 0x82, 0x36, 0xeb, 0x6e, 0x66, 0x58, 0x4c, 0x10, 0x2c, 0x29, 0x72, 0x4a, 0x6f, 0x6b, 0x6c, 0xe0, 0x93, 0x31, 0x42, 0xf6, 0xda, 0xfa, 0x5b,
    0x22, 0x43, 0x9b, 0x1a, 0x98, 0x71, 0xe7, 0x41, 0x74, 0xe9, 0x12, 0xa4, 0x1f, 0x27, 0x0a, 0x63, 0x94, 0x49, 0xd7, 0xad, 0xa5, 0xc4, 0x5c, 0xc3,
    0xc9, 0x70, 0xb3, 0x7b, 0x16, 0xb6, 0x1d, 0xd4, 0x09, 0xc4, 0x9a, 0x46, 0x2d, 0x0e, 0x75, 0x07, 0x31, 0x7b, 0xed, 0x45, 0xcd, 0x99, 0x84, 0x14,
    0xf1, 0x01, 0x00, 0x00, 0x93, 0xd5, 0xa3, 0xe4, 0x34, 0x05, 0xeb, 0x98, 0x3b, 0x5f, 0x2f, 0x11, 0xa4, 0xa5, 0xc4, 0xff, 0xfb, 0x22, 0x7c, 0x54,
};
static const BYTE kDhPrivate[512] = {
    0x9c, 0xf6, 0xca, 0xc4, 0x27, 0xdb, 0xb4, 0x57, 0x5f, 0x13, 0xf7, 0x36, 0x86, 0xa6, 0xcb, 0x5c, 0x19, 0x88, 0x7b, 0xc3, 0xb2, 0xc9, 0x35, 0x1d,
    0xcf, 0xa1, 0x07, 0xbb, 0x1b, 0x1c, 0x5d, 0x0c, 0x10, 0xcb, 0x9a, 0xc7, 0xbb, 0xda, 0xdf, 0x31, 0xb9, 0x02, 0x2e, 0x70, 0x45, 0xb3, 0xfa, 0x1e,
    0x74, 0x80, 0x2a, 0x26, 0x98, 0x76, 0xdf, 0x5e, 0x30, 0xc6, 0x9d, 0x9b, 0x93, 0x4b, 0xc3, 0x13, 0x8b, 0x92, 0xbc, 0xac, 0x8c, 0xed, 0x9e, 0xb7,
    0xe9, 0xdc, 0x13, 0x74, 0x80, 0x12, 0x52, 0xa5, 0x95, 0xe6, 0xd8, 0x88, 0x9f, 0x26, 0x10, 0xa3, 0x19, 0x57, 0x7c, 0xca, 0x5b, 0x77, 0x0c, 0xcd,
    0xf2, 0x2c, 0x6e, 0x9a, 0x51, 0x5c, 0x23, 0x9e, 0x2d, 0xb6, 0x9d, 0xf4, 0x24, 0x24, 0xe7, 0x28, 0x5a, 0xda, 0x44, 0x4a, 0x8d, 0x26, 0x98, 0x3d,
    0xe3, 0x2b, 0x4d, 0x8e, 0xe6, 0x44, 0x4e, 0x25, 0x55, 0x7e, 0xa6, 0x18, 0xa1, 0x13, 0x2e, 0x57, 0xa8, 0x1c, 0xf8, 0x46, 0xb9, 0xc9, 0x31, 0xc3,
    0xd4, 0x3d, 0xfe, 0xf8, 0x5a, 0x9e, 0x88, 0x8a, 0xfd, 0x05, 0x05, 0x6c, 0x21, 0xa1, 0x97, 0xbd, 0x67, 0xbd, 0x2d, 0xed, 0x8e, 0xfa, 0x9e, 0xf3,
    0x87, 0xc2, 0xf9, 0x36, 0x6c, 0xfa, 0xbb, 0xf6, 0xad, 0x42, 0x1e, 0x46, 0x0e, 0x17, 0xdc, 0x17, 0x2e, 0xdc, 0x02, 0xc0, 0xa4, 0xd9, 0x13, 0x48,
    0xb8, 0xab, 0x6f, 0x0b, 0x60, 0x18, 0x9e, 0x6a, 0xd9, 0xcb, 0xa8, 0xa8, 0x5d, 0x6b, 0xed, 0xb7, 0x23, 0x4d, 0xb3, 0xab, 0xfd, 0xe1, 0xfb, 0xf2,
    0x1e, 0xdf, 0x70, 0x86, 0xe6, 0xa4, 0x7f, 0xba, 0x12, 0x97, 0x03, 0xf7, 0x30, 0x8f, 0x44, 0x94, 0x2e, 0x81, 0x0c, 0xe1, 0x76, 0x19, 0x31, 0x3e,
    0xc4, 0x72, 0xdd, 0xcf, 0x8f, 0xa9, 0xbe, 0xbd, 0xd6, 0x40, 0xa5, 0xc9, 0x57, 0x6d, 0x64, 0x89, 0x33, 0x3b, 0xb6, 0x7a, 0xb6, 0xe9, 0xa1, 0x03,
    0x9b, 0x7a, 0x7f, 0x94, 0xeb, 0x9e, 0xe5, 0x5a, 0x05, 0xeb, 0x12, 0x1d, 0x92, 0x5d, 0x42, 0x3f, 0xba, 0xc6, 0x28, 0xe0, 0xc9, 0xdd, 0x90, 0xbf,
    0x5a, 0xf5, 0x54, 0xb5, 0xb6, 0x88, 0xeb, 0x7a, 0x5f, 0x3a, 0x44, 0x4a, 0x11, 0x51, 0xb3, 0xba, 0x0c, 0x8a, 0xc7, 0x82, 0x82, 0xd4, 0x8d, 0x29,
    0xb1, 0x7c, 0x93, 0x02, 0x2e, 0xdc, 0x4c, 0xc9, 0xeb, 0x10, 0xb0, 0x59, 0x2b, 0x0a, 0xbc, 0x3b, 0xe0, 0xfe, 0x45, 0xd8, 0xdb, 0xd0, 0xc1, 0x04,
    0x24, 0x94, 0x8c, 0x0c, 0xb2, 0xd4, 0xaf, 0x1c, 0xd9, 0xae, 0xa7, 0x9a, 0x86, 0x84, 0x47, 0x6a, 0xd7, 0x1f, 0x84, 0xa8, 0x0a, 0xf4, 0xef, 0xbf,
    0xc5, 0xbc, 0xd7, 0x8f, 0x77, 0x89, 0xb2, 0x3b, 0x55, 0x79, 0x9a, 0x2b, 0xe4, 0xd2, 0x5c, 0xa5, 0x57, 0xd6, 0x6a, 0x1b, 0x21, 0xdf, 0x7c, 0x06,
    0x20, 0x69, 0xf3, 0x06, 0x1b, 0x0e, 0x28, 0x63, 0x0f, 0x93, 0x7d, 0xf1, 0xa8, 0x74, 0x6e, 0xa0, 0x6f, 0x3a, 0x3b, 0x46, 0x07, 0x45, 0x46, 0x2a,
    0x82, 0xa9, 0xf8, 0x93, 0x7d, 0x0a, 0x62, 0x8f, 0x11, 0x2d, 0xa3, 0xed, 0xd4, 0xa6, 0x06, 0x97, 0x88, 0xe5, 0xdc, 0x33, 0x46, 0xc4, 0xa1, 0x75,
    0x67, 0xb5, 0x8a, 0x04, 0xfa, 0xaa, 0x35, 0xd7, 0x1c, 0x7c, 0x6f, 0x80, 0x1a, 0x65, 0xb9, 0xdc, 0xb4, 0xf3, 0xac, 0x26, 0xc9, 0x1c, 0xf9, 0x45,
    0xfc, 0xe6, 0x0d, 0x2a, 0x0c, 0x3d, 0xc0, 0xf3, 0xaa, 0xe0, 0xae, 0xf5, 0x36, 0xaf, 0xea, 0x3e, 0x61, 0xee, 0xcc, 0x18, 0x83, 0xa7, 0xfa, 0x83,
    0x50, 0x52, 0x2b, 0x4b, 0x22, 0xea, 0xcc, 0xf4, 0x4b, 0x71, 0xc0, 0x5a, 0xc6, 0x2b, 0x0b, 0x3f, 0xce, 0x13, 0x1b, 0x48, 0xa7, 0x0e, 0x04, 0x12,
    0xed, 0xbb, 0xe0, 0x66, 0x67, 0x1a, 0x8e, 0x15,
};
static const BYTE kDhSecretRaw[128] = {
    0xb5, 0x89, 0x5d, 0x37, 0x70, 0xc2, 0xa9, 0x35, 0x82, 0xba, 0xc5, 0xfb, 0x69, 0x30, 0xeb, 0x09, 0xb0, 0x65, 0x09, 0xd5, 0xf7, 0x10, 0xe5, 0xac,
    0x31, 0x87, 0x1e, 0x98, 0x15, 0x61, 0xa7, 0x80, 0x48, 0xd3, 0x86, 0xf3, 0xdf, 0xb8, 0x17, 0xca, 0xec, 0x84, 0x0e, 0x0b, 0x6e, 0x75, 0x1f, 0xf8,
    0x20, 0xfa, 0x30, 0x50, 0x71, 0x3b, 0x11, 0x03, 0x79, 0xe8, 0xb7, 0x97, 0xae, 0x5f, 0x9b, 0x89, 0x99, 0x32, 0x91, 0xe6, 0x76, 0x00, 0x27, 0x09,
    0x3a, 0x81, 0xbc, 0x39, 0x70, 0xf0, 0x3e, 0xde, 0x3a, 0x5b, 0xad, 0x65, 0xa4, 0x4b, 0x7c, 0x2b, 0xf9, 0x8e, 0xc9, 0x86, 0xaf, 0xfe, 0x36, 0x32,
    0xf7, 0x53, 0x02, 0x3e, 0xdd, 0xd2, 0x89, 0x04, 0x3d, 0x9a, 0x66, 0x97, 0xca, 0x2f, 0x24, 0x50, 0xb1, 0xec, 0x4a, 0x5d, 0x5f, 0x80, 0x2d, 0xcf,
    0xff, 0xaf, 0x58, 0x22, 0xcd, 0x92, 0x0e, 0x75,
};
static const BYTE kDhSecretSha1[20] = {
    0x9c, 0xba, 0xab, 0x0b, 0xbd, 0xac, 0xde, 0x0b, 0x74, 0x65, 0xe3, 0x04, 0xcd, 0x4d, 0x50, 0xdd, 0xb0, 0x8d, 0xd8, 0x0c,
};
static const BYTE kDhSecretSha256[32] = {
    0x5b, 0xdb, 0x13, 0x32, 0x0b, 0x25, 0xc8, 0x8c, 0xab, 0xea, 0x29, 0xc8, 0x09, 0x37, 0x93, 0x00, 0xa9, 0x0a, 0x16, 0x68, 0x20, 0x1e, 0x9f, 0xfb,
    0xe6, 0x68, 0x23, 0xf9, 0xeb, 0x18, 0x8e, 0x2b,
};
static const BYTE kDhPrivate2[512] = {
    0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xc9, 0x0f, 0xda, 0xa2, 0x21, 0x68, 0xc2, 0x34, 0xc4, 0xc6, 0x62, 0x8b, 0x80, 0xdc, 0x1c, 0xd1,
    0x29, 0x02, 0x4e, 0x08, 0x8a, 0x67, 0xcc, 0x74, 0x02, 0x0b, 0xbe, 0xa6, 0x3b, 0x13, 0x9b, 0x22, 0x51, 0x4a, 0x08, 0x79, 0x8e, 0x34, 0x04, 0xdd,
    0xef, 0x95, 0x19, 0xb3, 0xcd, 0x3a, 0x43, 0x1b, 0x30, 0x2b, 0x0a, 0x6d, 0xf2, 0x5f, 0x14, 0x37, 0x4f, 0xe1, 0x35, 0x6d, 0x6d, 0x51, 0xc2, 0x45,
    0xe4, 0x85, 0xb5, 0x76, 0x62, 0x5e, 0x7e, 0xc6, 0xf4, 0x4c, 0x42, 0xe9, 0xa6, 0x37, 0xed, 0x6b, 0x0b, 0xff, 0x5c, 0xb6, 0xf4, 0x06, 0xb7, 0xed,
    0xee, 0x38, 0x6b, 0xfb, 0x5a, 0x89, 0x9f, 0xa5, 0xae, 0x9f, 0x24, 0x11, 0x7c, 0x4b, 0x1f, 0xe6, 0x49, 0x28, 0x66, 0x51, 0xec, 0xe6, 0x53, 0x81,
    0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x02, 0x34, 0xc7, 0xc3, 0xa0, 0x2d, 0xc9, 0x30, 0xc1,
    0xf8, 0xab, 0x65, 0x52, 0x17, 0x9f, 0x40, 0xff, 0x87, 0xe1, 0xdc, 0xbc, 0xe3, 0xda, 0x64, 0xff, 0xaa, 0x60, 0x05, 0x17, 0xd8, 0x3e, 0x42, 0xb2,
    0xb9, 0xa8, 0xe5, 0x9e, 0x30, 0x80, 0x54, 0x92, 0xf9, 0xa1, 0xbb, 0x02, 0xa4, 0x39, 0x3e, 0x82, 0xf5, 0x38, 0xc4, 0x69, 0xac, 0x16, 0x10, 0xf9,
    0x66, 0xd1, 0xbf, 0x89, 0x46, 0x64, 0x99, 0x7f, 0x03, 0x42, 0x22, 0x86, 0x9c, 0x68, 0xbf, 0x15, 0xa4, 0x54, 0x93, 0x61, 0x1f, 0x3a, 0x1d, 0x0c,
    0xd2, 0xf3, 0xbc, 0x11, 0x29, 0xe0, 0xaa, 0x58, 0x24, 0x98, 0xc6, 0x41, 0x79, 0xc1, 0xaf, 0x3f, 0x7c, 0x74, 0x42, 0xa7, 0x7a, 0x8c, 0x65, 0x60,
    0xe4, 0xbd, 0xb0, 0xd3, 0x8b, 0xf0, 0xd3, 0x78, 0x61, 0xa0, 0xef, 0x6c, 0x36, 0x25, 0x75, 0x33, 0x01, 0x49, 0x4d, 0xe8, 0xf4, 0x73, 0xcd, 0x48,
    0x00, 0x97, 0x44, 0x8d, 0x0e, 0x12, 0x95, 0x1f, 0x45, 0x17, 0xb3, 0xce, 0x7b, 0x17, 0x63, 0x36, 0xd5, 0xb2, 0x9b, 0xbd, 0xd9, 0xc0, 0x23, 0x9c,
    0xf8, 0x34, 0x4d, 0x81, 0xb0, 0xed, 0x54, 0xbc, 0x9a, 0x65, 0x74, 0xb8, 0x30, 0x8a, 0xac, 0x3b, 0x46, 0xdd, 0xf3, 0xa1, 0x00, 0xc9, 0x05, 0x17,
    0xfe, 0xfe, 0x46, 0xbc, 0x5b, 0x87, 0x13, 0x7d, 0x1a, 0x35, 0x64, 0x30, 0x1c, 0x9a, 0xd8, 0x4b, 0x61, 0x87, 0x93, 0x9e, 0xdb, 0x49, 0x19, 0x93,
    0x19, 0x07, 0x49, 0x34, 0xca, 0x08, 0xfb, 0x84, 0x5a, 0x35, 0xdd, 0xa9, 0x61, 0x50, 0x3f, 0x5b, 0x63, 0x66, 0xc9, 0x2a, 0x9e, 0x42, 0x94, 0xc5,
    0x5d, 0x39, 0x58, 0xbe, 0x2a, 0x87, 0x7d, 0x2f, 0xb3, 0x37, 0x3d, 0x30, 0x06, 0xb6, 0xa9, 0xa3, 0x32, 0x67, 0x5a, 0x73, 0x95, 0xbd, 0x95, 0xa0,
    0xc3, 0xa7, 0x55, 0x3d, 0x35, 0x46, 0xe5, 0x00,
};
static const BYTE kDhPeer[384] = {
    0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xc9, 0x0f, 0xda, 0xa2, 0x21, 0x68, 0xc2, 0x34, 0xc4, 0xc6, 0x62, 0x8b, 0x80, 0xdc, 0x1c, 0xd1,
    0x29, 0x02, 0x4e, 0x08, 0x8a, 0x67, 0xcc, 0x74, 0x02, 0x0b, 0xbe, 0xa6, 0x3b, 0x13, 0x9b, 0x22, 0x51, 0x4a, 0x08, 0x79, 0x8e, 0x34, 0x04, 0xdd,
    0xef, 0x95, 0x19, 0xb3, 0xcd, 0x3a, 0x43, 0x1b, 0x30, 0x2b, 0x0a, 0x6d, 0xf2, 0x5f, 0x14, 0x37, 0x4f, 0xe1, 0x35, 0x6d, 0x6d, 0x51, 0xc2, 0x45,
    0xe4, 0x85, 0xb5, 0x76, 0x62, 0x5e, 0x7e, 0xc6, 0xf4, 0x4c, 0x42, 0xe9, 0xa6, 0x37, 0xed, 0x6b, 0x0b, 0xff, 0x5c, 0xb6, 0xf4, 0x06, 0xb7, 0xed,
    0xee, 0x38, 0x6b, 0xfb, 0x5a, 0x89, 0x9f, 0xa5, 0xae, 0x9f, 0x24, 0x11, 0x7c, 0x4b, 0x1f, 0xe6, 0x49, 0x28, 0x66, 0x51, 0xec, 0xe6, 0x53, 0x81,
    0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x02, 0x4b, 0x40, 0xf7, 0x3b, 0xfe, 0xff, 0x84, 0x62,
    0x65, 0xd5, 0xc0, 0x97, 0x58, 0xc6, 0x30, 0xd8, 0x39, 0xbf, 0x21, 0xcc, 0xb6, 0x5b, 0xe4, 0xca, 0xdf, 0xf7, 0x9d, 0x01, 0x93, 0xd2, 0x4c, 0xbf,
    0x9d, 0x98, 0xf1, 0x6b, 0x52, 0x1f, 0xa8, 0x78, 0x1c, 0x86, 0xed, 0xa4, 0x93, 0xf4, 0xac, 0x6b, 0xd1, 0x00, 0xe7, 0xa3, 0x06, 0xc2, 0x6c, 0xd0,
    0x27, 0x97, 0x1b, 0x41, 0xab, 0xc9, 0xe9, 0x01, 0xfa, 0x6e, 0x7e, 0x9b, 0x5d, 0xb2, 0x6b, 0xf4, 0x42, 0x72, 0x02, 0xd1, 0x7c, 0x78, 0x30, 0x61,
    0x8b, 0x7d, 0xb8, 0xa7, 0x92, 0x14, 0xe4, 0xfe, 0x13, 0x62, 0xdb, 0x50, 0xb6, 0x99, 0x11, 0x32, 0x3a, 0xe5, 0xac, 0x7d, 0x51, 0xec, 0xb1, 0xe8,
    0x13, 0xb1, 0x81, 0x21, 0xc0, 0xe3, 0x33, 0x3b, 0x67, 0x2d, 0x3a, 0x5b, 0xc1, 0xf0, 0x34, 0xbd, 0x42, 0xc5, 0x37, 0x70, 0x40, 0x55, 0x8d, 0x4a,
};
static const BYTE kDhSecretRaw2[128] = {
    0x7d, 0xf3, 0x15, 0x08, 0xab, 0x74, 0xee, 0x19, 0x23, 0xf1, 0x63, 0x9f, 0x0c, 0xf1, 0xb3, 0xe1, 0x83, 0xbe, 0xc9, 0xbc, 0x9d, 0x5b, 0xdf, 0xad,
    0x72, 0x4e, 0x17, 0x28, 0x25, 0x38, 0xa3, 0xf8, 0x7d, 0xe4, 0x74, 0xfc, 0x88, 0x08, 0x95, 0x2c, 0xd9, 0x76, 0xb7, 0xf5, 0xef, 0x2f, 0x71, 0xfc,
    0x32, 0x3b, 0x21, 0x5b, 0x29, 0x98, 0x9a, 0x48, 0x1d, 0x4d, 0x0a, 0xfc, 0x3b, 0x1d, 0x64, 0x6e, 0x57, 0xff, 0xb2, 0x3b, 0x18, 0x03, 0x50, 0x63,
    0x4f, 0xe5, 0x1e, 0x08, 0x05, 0x28, 0x3a, 0xf3, 0x98, 0x9e, 0x75, 0xb3, 0xfe, 0x4a, 0xa6, 0xa9, 0x97, 0x88, 0x4b, 0x96, 0xbc, 0x1b, 0x69, 0x04,
    0xe1, 0xaa, 0xf4, 0x80, 0xee, 0x05, 0x74, 0x61, 0x4d, 0x72, 0x71, 0xab, 0x14, 0xc2, 0x10, 0x6c, 0x6f, 0xb9, 0x60, 0x6f, 0x0b, 0x7b, 0x77, 0xdc,
    0x4f, 0x0d, 0xf4, 0x22, 0xb5, 0x4e, 0x1c, 0x8a,
};

static BCryptBuffer kSha256Buffer = {sizeof BCRYPT_SHA256_ALGORITHM, KDF_HASH_ALGORITHM, (void *)BCRYPT_SHA256_ALGORITHM};
static BCryptBufferDesc kSha256Params = {BCRYPTBUFFER_VERSION, 1, &kSha256Buffer};

static void dsa(void) {
  BCRYPT_ALG_HANDLE alg = NULL;
  check_status(BCryptOpenAlgorithmProvider(&alg, BCRYPT_DSA_ALGORITHM, NULL, 0), 0, "BCryptOpenAlgorithmProvider(DSA)");
  DWORD schemes = 0, n = 0;
  check_status(BCryptGetProperty(alg, BCRYPT_PADDING_SCHEMES, (BYTE *)&schemes, sizeof schemes, &n, 0), STATUS_NOT_SUPPORTED, "DSA has no padding schemes");
  BCRYPT_KEY_LENGTHS_STRUCT lengths;
  check(BCryptGetProperty(alg, BCRYPT_KEY_LENGTHS, (BYTE *)&lengths, sizeof lengths, &n, 0) == 0 && lengths.dwMinLength == 512 &&
        lengths.dwMaxLength == 3072 && lengths.dwIncrement == 64, "BCRYPT_KEY_LENGTHS: 512 to 3072 by 64");
  /* Wine's public key and signature */
  BCRYPT_KEY_HANDLE key = NULL;
  BYTE blob[1200], blob2[1200], sig[64];
  check_status(BCryptImportKeyPair(alg, NULL, BCRYPT_PUBLIC_KEY_BLOB, &key, (BYTE *)kDsaPublicBlob, sizeof kDsaPublicBlob, 0), 0, "BCryptImportKeyPair: a DSA public key");
  check_status(BCryptVerifySignature(key, NULL, (BYTE *)kDsaHash, 20, (BYTE *)kDsaSignature, 40, 0), 0, "BCryptVerifySignature: Windows' DSA signature");
  memcpy(sig, kDsaSignature, 40);
  sig[39] ^= 1;
  check_status(BCryptVerifySignature(key, NULL, (BYTE *)kDsaHash, 20, sig, 40, 0), STATUS_INVALID_SIGNATURE, "and not a changed one");
  check_status(BCryptVerifySignature(key, NULL, (BYTE *)kDsaHash, 20, (BYTE *)kDsaSignature, 39, 0), STATUS_INVALID_SIGNATURE, "nor a short one");
  check(BCryptExportKey(key, NULL, BCRYPT_DSA_PUBLIC_BLOB, blob, sizeof blob, &n, 0) == 0 && n == sizeof kDsaPublicBlob && memcmp(blob, kDsaPublicBlob, n) == 0,
        "BCryptExportKey(DSA_PUBLIC_BLOB) gives the blob back");
  check_status(BCryptExportKey(key, NULL, BCRYPT_DSA_PRIVATE_BLOB, blob, sizeof blob, &n, 0), STATUS_INVALID_PARAMETER, "and no private blob");
  check_status(BCryptSignHash(key, NULL, (BYTE *)kDsaHash, 20, sig, 40, &n, 0), STATUS_INVALID_HANDLE, "a public key does not sign");
  BCryptDestroyKey(key);
  /* a new 512-bit key: FIPS 186-2 */
  key = NULL;
  check_status(BCryptGenerateKeyPair(alg, &key, 1088, 0), STATUS_INVALID_PARAMETER, "BCryptGenerateKeyPair(DSA, 1088): INVALID_PARAMETER");
  check_status(BCryptGenerateKeyPair(alg, &key, 512, 0), 0, "BCryptGenerateKeyPair(DSA, 512)");
  check_status(BCryptExportKey(key, NULL, BCRYPT_DSA_PUBLIC_BLOB, blob, sizeof blob, &n, 0), STATUS_INVALID_HANDLE, "no export before it is finalized");
  check_status(BCryptFinalizeKeyPair(key, 0), 0, "BCryptFinalizeKeyPair");
  check_status(BCryptFinalizeKeyPair(key, 0), STATUS_INVALID_HANDLE, "only once");
  DWORD v = 0;
  check(BCryptGetProperty(key, BCRYPT_SIGNATURE_LENGTH, (BYTE *)&v, 4, &n, 0) == 0 && v == 40, "BCRYPT_SIGNATURE_LENGTH: 40");
  check(BCryptSignHash(key, NULL, (BYTE *)kDsaHash, 20, NULL, 0, &n, 0) == 0 && n == 40, "BCryptSignHash: 40 bytes");
  check_status(BCryptSignHash(key, NULL, (BYTE *)kDsaHash, 20, sig, sizeof sig, &n, 0), 0, "BCryptSignHash");
  check_status(BCryptSignHash(key, NULL, (BYTE *)kDsaHash, 32, sig, sizeof sig, &n, 0), STATUS_INVALID_PARAMETER, "a FIPS 186-2 key signs 20-byte digests only");
  check_status(BCryptVerifySignature(key, NULL, (BYTE *)kDsaHash, 20, sig, 40, 0), 0, "BCryptVerifySignature");
  DWORD size = 0;
  check(BCryptExportKey(key, NULL, BCRYPT_DSA_PUBLIC_BLOB, blob, sizeof blob, &size, 0) == 0 && size == sizeof(BCRYPT_DSA_KEY_BLOB) + 3 * 64 &&
        ((BCRYPT_DSA_KEY_BLOB *)blob)->dwMagic == BCRYPT_DSA_PUBLIC_MAGIC && ((BCRYPT_DSA_KEY_BLOB *)blob)->cbKey == 64, "a V1 public blob");
  BCRYPT_KEY_HANDLE pub = NULL;
  check(BCryptImportKeyPair(alg, NULL, BCRYPT_DSA_PUBLIC_BLOB, &pub, blob, size, 0) == 0 && BCryptVerifySignature(pub, NULL, (BYTE *)kDsaHash, 20, sig, 40, 0) == 0,
        "which imports and verifies the signature");
  if (pub) BCryptDestroyKey(pub);
  DWORD psize = 0;
  check(BCryptExportKey(key, NULL, BCRYPT_DSA_PRIVATE_BLOB, blob2, sizeof blob2, &psize, 0) == 0 && psize == size + 20, "a V1 private blob");
  blob2[psize - 1] ^= 1;      /* x no longer gives y */
  pub = NULL;
  check_status(BCryptImportKeyPair(alg, NULL, BCRYPT_DSA_PRIVATE_BLOB, &pub, blob2, psize, 0), STATUS_INVALID_PARAMETER, "a private blob whose x does not give y is refused");
  /* the domain, as BCRYPT_DSA_PARAMETERS, given to another key */
  BYTE params[600];
  DWORD pn = 0;
  check(BCryptGetProperty(key, BCRYPT_DSA_PARAMETERS, params, sizeof params, &pn, 0) == 0 && pn == sizeof(BCRYPT_DSA_PARAMETER_HEADER) + 128 &&
        ((BCRYPT_DSA_PARAMETER_HEADER *)params)->dwMagic == BCRYPT_DSA_PARAMETERS_MAGIC, "BCRYPT_DSA_PARAMETERS");
  BCRYPT_KEY_HANDLE key2 = NULL;
  BCryptGenerateKeyPair(alg, &key2, 512, 0);
  check_status(BCryptSetProperty(key2, BCRYPT_DSA_PARAMETERS, params, pn, 0), 0, "set on a new key");
  check_status(BCryptFinalizeKeyPair(key2, 0), 0, "which is finalized in that domain");
  DWORD size2 = 0;
  check(BCryptExportKey(key2, NULL, BCRYPT_DSA_PUBLIC_BLOB, blob2, sizeof blob2, &size2, 0) == 0 && size2 == size &&
        memcmp(blob2, blob, sizeof(BCRYPT_DSA_KEY_BLOB) + 128) == 0 && memcmp(blob2 + size - 64, blob + size - 64, 64) != 0,
        "same seed, counter, q, p and g, another y");
  check_status(BCryptSetProperty(key2, BCRYPT_DSA_PARAMETERS, params, pn, 0), STATUS_INVALID_HANDLE, "not once it is finalized");
  BCryptDestroyKey(key2);
  BCryptDestroyKey(key);
  /* CryptoAPI's DSS private key */
  key = NULL;
  check_status(BCryptImportKeyPair(alg, NULL, LEGACY_DSA_V2_PRIVATE_BLOB, &key, (BYTE *)kDssKey, sizeof kDssKey, 0), 0, "BCryptImportKeyPair: a CryptoAPI DSS private key");
  check(BCryptExportKey(key, NULL, LEGACY_DSA_V2_PRIVATE_BLOB, blob, sizeof blob, &n, 0) == 0 && n == sizeof kDssKey && memcmp(blob, kDssKey, n) == 0,
        "which exports as it came");
  check(BCryptSignHash(key, NULL, (BYTE *)kDsaHash, 20, sig, sizeof sig, &n, 0) == 0 && n == 40 && BCryptVerifySignature(key, NULL, (BYTE *)kDsaHash, 20, sig, 40, 0) == 0,
        "and signs with its 1024-bit domain");
  check(BCryptExportKey(key, NULL, LEGACY_DSA_PUBLIC_BLOB, blob, sizeof blob, &n, 0) == 0 && n == 16 + 3 * 128 + 20 + 24 && blob[0] == 6, "a CryptoAPI DSS public key");
  pub = NULL;
  check(BCryptImportKeyPair(alg, NULL, LEGACY_DSA_PUBLIC_BLOB, &pub, blob, n, 0) == 0 && BCryptVerifySignature(pub, NULL, (BYTE *)kDsaHash, 20, sig, 40, 0) == 0,
        "which imports and verifies");
  if (pub) BCryptDestroyKey(pub);
  BCryptDestroyKey(key);
  /* a 2048-bit key: FIPS 186-3, SHA-256, a 256-bit q */
  key = NULL;
  check(BCryptGenerateKeyPair(BCRYPT_DSA_ALG_HANDLE, &key, 2048, 0) == 0 && BCryptFinalizeKeyPair(key, 0) == 0, "a 2048-bit DSA key");
  BYTE digest[32];
  for (int i = 0; i < 32; ++i) digest[i] = (BYTE)(i * 11);
  check(BCryptSignHash(key, NULL, digest, 32, sig, sizeof sig, &n, 0) == 0 && n == 64 && BCryptVerifySignature(key, NULL, digest, 32, sig, 64, 0) == 0,
        "signs 64-byte signatures of a SHA-256 digest");
  digest[31] ^= 1;
  check_status(BCryptVerifySignature(key, NULL, digest, 32, sig, 64, 0), STATUS_INVALID_SIGNATURE, "which do not verify for another digest");
  const BCRYPT_DSA_KEY_BLOB_V2 *v2 = (const BCRYPT_DSA_KEY_BLOB_V2 *)blob;
  check(BCryptExportKey(key, NULL, BCRYPT_DSA_PRIVATE_BLOB, blob, sizeof blob, &size, 0) == 0 && v2->dwMagic == BCRYPT_DSA_PRIVATE_MAGIC_V2 && v2->cbKey == 256 &&
        v2->cbGroupSize == 32 && v2->cbSeedLength == 32 && v2->hashAlgorithm == DSA_HASH_ALGORITHM_SHA256 && v2->standardVersion == DSA_FIPS186_3 &&
        size == sizeof *v2 + 32 + 32 + 3 * 256 + 32, "a V2 private blob");
  BCryptDestroyKey(key);
  key = NULL;
  check(BCryptImportKeyPair(alg, NULL, BCRYPT_PRIVATE_KEY_BLOB, &key, blob, size, 0) == 0 && BCryptSignHash(key, NULL, digest, 32, sig, sizeof sig, &n, 0) == 0 &&
        BCryptVerifySignature(key, NULL, digest, 32, sig, 64, 0) == 0, "which imports and signs");
  check_status(BCryptExportKey(key, NULL, LEGACY_DSA_PRIVATE_BLOB, blob, sizeof blob, &n, 0), STATUS_NOT_SUPPORTED, "CryptoAPI has no such DSS key");
  if (key) BCryptDestroyKey(key);
  BCryptCloseAlgorithmProvider(alg, 0);
}

static void dh(void) {
  BCRYPT_KEY_HANDLE key = NULL, key2 = NULL;
  BYTE blob[1200], blob2[1200];
  DWORD n = 0, size = 0;
  check_status(BCryptGenerateKeyPair(BCRYPT_DH_ALG_HANDLE, &key, 256, 0), STATUS_INVALID_PARAMETER, "BCryptGenerateKeyPair(DH, 256): INVALID_PARAMETER");
  check_status(BCryptGenerateKeyPair(BCRYPT_DH_ALG_HANDLE, &key, 512, 0), 0, "BCryptGenerateKeyPair(DH, 512)");
  check_status(BCryptGetProperty(key, BCRYPT_DH_PARAMETERS, blob, sizeof blob, &n, 0), STATUS_INVALID_HANDLE, "no BCRYPT_DH_PARAMETERS before it is finalized");
  check_status(BCryptExportKey(key, NULL, BCRYPT_DH_PUBLIC_BLOB, blob, sizeof blob, &n, 0), STATUS_INVALID_HANDLE, "and no export");
  check_status(BCryptFinalizeKeyPair(key, 0), 0, "BCryptFinalizeKeyPair: a new 512-bit domain");
  check(BCryptExportKey(key, NULL, BCRYPT_DH_PUBLIC_BLOB, NULL, 0, &n, 0) == 0 && n == sizeof(BCRYPT_DH_KEY_BLOB) + 3 * 64, "a 200-byte public blob");
  check(BCryptExportKey(key, NULL, BCRYPT_DH_PRIVATE_BLOB, NULL, 0, &n, 0) == 0 && n == sizeof(BCRYPT_DH_KEY_BLOB) + 4 * 64, "a 264-byte private blob");
  check(BCryptGetProperty(key, BCRYPT_DH_PARAMETERS, blob, 28, &n, 0) == STATUS_BUFFER_TOO_SMALL && n == sizeof(BCRYPT_DH_PARAMETER_HEADER) + 128,
        "BCRYPT_DH_PARAMETERS: BUFFER_TOO_SMALL and the size");
  BCryptDestroyKey(key);
  /* Wine's 1024-bit key: the secret with itself, raw and hashed */
  BYTE in[8 + 512];
  BCRYPT_DH_KEY_BLOB *hd = (BCRYPT_DH_KEY_BLOB *)in;
  hd->dwMagic = BCRYPT_DH_PRIVATE_MAGIC;
  hd->cbKey = 128;
  memcpy(in + 8, kDhPrivate, 512);
  key = NULL;
  check_status(BCryptImportKeyPair(BCRYPT_DH_ALG_HANDLE, NULL, BCRYPT_DH_PRIVATE_BLOB, &key, in, sizeof in + 0, 0), 0, "BCryptImportKeyPair: a DH private key");
  check(BCryptExportKey(key, NULL, BCRYPT_DH_PRIVATE_BLOB, blob, sizeof blob, &n, 0) == 0 && n == sizeof in && memcmp(blob, in, n) == 0, "which exports as it came");
  BCRYPT_SECRET_HANDLE secret = NULL;
  check_status(BCryptSecretAgreement(key, key, &secret, 0), 0, "BCryptSecretAgreement of the key with itself");
  check(BCryptDeriveKey(secret, BCRYPT_KDF_RAW_SECRET, NULL, blob, sizeof blob, &n, 0) == 0 && n == 128 && memcmp(blob, kDhSecretRaw, 128) == 0,
        "the raw secret is Windows' (least significant byte first)");
  check(BCryptDeriveKey(secret, BCRYPT_KDF_HASH, NULL, blob, sizeof blob, &n, 0) == 0 && n == 20 && memcmp(blob, kDhSecretSha1, 20) == 0,
        "BCRYPT_KDF_HASH with no parameters: SHA-1 of it, Windows' value");
  check(BCryptDeriveKey(secret, BCRYPT_KDF_HASH, &kSha256Params, blob, sizeof blob, &n, 0) == 0 && n == 32 && memcmp(blob, kDhSecretSha256, 32) == 0,
        "and SHA-256 of it");
  WCHAR name[8];
  check(BCryptGetProperty(secret, BCRYPT_ALGORITHM_NAME, (BYTE *)name, sizeof name, &n, 0) == 0 && wcscmp(name, L"DH") == 0, "the secret's algorithm: DH");
  BCryptDestroySecret(secret);
  key2 = NULL;
  check_status(BCryptImportKeyPair(BCRYPT_DH_ALG_HANDLE, NULL, BCRYPT_DH_PRIVATE_BLOB, &key2, in, sizeof in - 1, 0), STATUS_INVALID_PARAMETER, "a blob of the wrong size is refused");
  check_status(BCryptSignHash(key, NULL, (BYTE *)kDsaHash, 20, NULL, 0, &n, 0), STATUS_NOT_SUPPORTED, "DH does not sign");
  check_status(BCryptEncrypt(key, NULL, 0, NULL, NULL, 0, NULL, 0, &n, 0), STATUS_NOT_SUPPORTED, "nor encrypt");
  /* its domain given to a new key */
  BCRYPT_DH_PARAMETER_HEADER *ph = (BCRYPT_DH_PARAMETER_HEADER *)blob2;
  ph->cbLength = sizeof *ph + 256;
  ph->dwMagic = BCRYPT_DH_PARAMETERS_MAGIC;
  ph->cbKeyLength = 128;
  memcpy(ph + 1, kDhPrivate, 256);
  check(BCryptGenerateKeyPair(BCRYPT_DH_ALG_HANDLE, &key2, 1024, 0) == 0 && BCryptSetProperty(key2, BCRYPT_DH_PARAMETERS, blob2, ph->cbLength, 0) == 0 &&
        BCryptFinalizeKeyPair(key2, 0) == 0, "BCRYPT_DH_PARAMETERS set on a new key");
  check(BCryptExportKey(key2, NULL, BCRYPT_DH_PUBLIC_BLOB, blob, sizeof blob, &n, 0) == 0 && memcmp(blob + 8, kDhPrivate, 256) == 0 && memcmp(blob + 8 + 256, kDhPrivate + 256, 128) != 0,
        "its p and g, another y");
  BCRYPT_SECRET_HANDLE s1 = NULL, s2 = NULL;
  BYTE r1[128], r2[128];
  check(BCryptSecretAgreement(key, key2, &s1, 0) == 0 && BCryptSecretAgreement(key2, key, &s2, 0) == 0 &&
        BCryptDeriveKey(s1, BCRYPT_KDF_RAW_SECRET, NULL, r1, 128, &n, 0) == 0 && BCryptDeriveKey(s2, BCRYPT_KDF_RAW_SECRET, NULL, r2, 128, &size, 0) == 0 &&
        n == 128 && size == 128 && memcmp(r1, r2, 128) == 0, "both sides agree");
  if (s1) BCryptDestroySecret(s1);
  if (s2) BCryptDestroySecret(s2);
  /* CryptoAPI's blobs */
  check(BCryptExportKey(key, NULL, LEGACY_DH_PRIVATE_BLOB, blob, sizeof blob, &n, 0) == 0 && n == 16 + 3 * 128 && blob[0] == 7, "a CryptoAPI DH private blob");
  BCRYPT_KEY_HANDLE key3 = NULL;
  check(BCryptImportKeyPair(BCRYPT_DH_ALG_HANDLE, NULL, LEGACY_DH_PRIVATE_BLOB, &key3, blob, n, 0) == 0 &&
        BCryptExportKey(key3, NULL, BCRYPT_DH_PRIVATE_BLOB, blob2, sizeof blob2, &n, 0) == 0 && memcmp(blob2, in, sizeof in) == 0, "which imports as the same key");
  if (key3) BCryptDestroyKey(key3);
  BCryptDestroyKey(key);
  BCryptDestroyKey(key2);
  /* Wine's second key and its peer */
  memcpy(in + 8, kDhPrivate2, 512);
  key = key2 = NULL;
  BYTE peer[8 + 384];
  hd = (BCRYPT_DH_KEY_BLOB *)peer;
  hd->dwMagic = BCRYPT_DH_PUBLIC_MAGIC;
  hd->cbKey = 128;
  memcpy(peer + 8, kDhPeer, 384);
  check(BCryptImportKeyPair(BCRYPT_DH_ALG_HANDLE, NULL, BCRYPT_DH_PRIVATE_BLOB, &key, in, sizeof in, 0) == 0 &&
        BCryptImportKeyPair(BCRYPT_DH_ALG_HANDLE, NULL, BCRYPT_DH_PUBLIC_BLOB, &key2, peer, sizeof peer, 0) == 0, "another key and a peer's public key");
  secret = NULL;
  check(BCryptSecretAgreement(key, key2, &secret, 0) == 0 && BCryptDeriveKey(secret, BCRYPT_KDF_RAW_SECRET, NULL, blob, 128, &n, 0) == 0 &&
        memcmp(blob, kDhSecretRaw2, 128) == 0, "agree on Windows' secret");
  if (secret) BCryptDestroySecret(secret);
  BCryptDestroyKey(key);
  BCryptDestroyKey(key2);
  /* 2048 bits: RFC 3526's group 14 */
  key = key2 = NULL;
  check(BCryptGenerateKeyPair(BCRYPT_DH_ALG_HANDLE, &key, 2048, 0) == 0 && BCryptFinalizeKeyPair(key, 0) == 0 &&
        BCryptGenerateKeyPair(BCRYPT_DH_ALG_HANDLE, &key2, 2048, 0) == 0 && BCryptFinalizeKeyPair(key2, 0) == 0, "two 2048-bit DH keys");
  check(BCryptExportKey(key, NULL, BCRYPT_DH_PUBLIC_BLOB, blob, sizeof blob, &n, 0) == 0 && n == 8 + 3 * 256 &&
        hex_is(blob + 8, 12, "ffffffffffffffffc90fdaa2") && hex_is(blob + 8 + 244, 12, "8aacaa68ffffffffffffffff") && blob[8 + 511] == 2,
        "in the MODP group of RFC 3526");
  s1 = s2 = NULL;
  BYTE big1[256], big2[256];
  check(BCryptSecretAgreement(key, key2, &s1, 0) == 0 && BCryptSecretAgreement(key2, key, &s2, 0) == 0 &&
        BCryptDeriveKey(s1, BCRYPT_KDF_RAW_SECRET, NULL, big1, 256, &n, 0) == 0 && BCryptDeriveKey(s2, BCRYPT_KDF_RAW_SECRET, NULL, big2, 256, &size, 0) == 0 &&
        n == 256 && memcmp(big1, big2, 256) == 0, "which agree");
  if (s1) BCryptDestroySecret(s1);
  if (s2) BCryptDestroySecret(s2);
  BCryptDestroyKey(key);
  BCryptDestroyKey(key2);
}

/* KDF vectors (see kdf()) */
static const char kTls10[] = "edf84ec740374e6bc5b86eb97ad586f19d3f1488ae5cf6630d4c8f699453689840538d51bcf20d5f807cccb3da2875c5";
static const char kTls12Sha384[] = "80c6037e176eff470780455c0ba4987f1da514547e4eda28778db860518c680fb010af1395200fd4859d7bbf46214281";
static const char kSsl3[] = "9a6e65b7b72c74b8fe9a8962121e1b70e761d17241cd3eff7723c6f2b6fac492a6f8b8a84c9e7d5b3668bf42172e6e5f";
static const char kConcat[] = "3afb898f9ed855091335b4ae03d08e17abe948235557c139a4c89ce2e5614baff96de1da36f3276a";
static const char kHkdf[] = "bc88e9717b765066fd7053eb208e667afc4f03e529a9c8024f6f5074f74c93a3215ef5f2537473fed041";
static const char kHmacSelf[] = "dfeee46b9e9d1b8712aece3064280e6875d760e09d318ab3c9c4a4f86b8400b9";
static const char kSp800108[] = "229dfdbc77ced22771f251b79f4c08886a482859e1cab9b77837f1eb267078d9393c34ea4e445aaf557f";
static const char kSp800108Generic[] = "04645afe6b216ee5a69852e412986f17dbaa6047b329babc84a34b2b2d7ea685a7aeb373e984cae3eb7d";
static const char kConcatKey[] = "102d92d489da61348cd56206c9bf2cbb1d63b764acefaa926979113b4563655e344fa30df5cf103a";
static const char kCapiTest[] = "9b031741f47511acff22ee40bbe8f9741726b6f2f8c788029adc0dd78358ea652e8b85c6dbb7ed1c";
/* The key derivation functions. The DH secret is Wine's key with itself (above); the expected values were computed apart from the OS, from the
 * definitions (RFC 2246, RFC 5246, RFC 6101, RFC 5869, SP 800-108, SP 800-56A, CryptDeriveKey), and the TLS KDF and CryptoAPI ones are Wine's
 * Windows values. */
static BCryptBuffer buffer(ULONG type, const void *data, ULONG size) {
  BCryptBuffer b = {size, type, (void *)data};
  return b;
}
static void kdf(void) {
  BYTE in[8 + 512], out[64];
  DWORD n = 0;
  BCRYPT_DH_KEY_BLOB *hd = (BCRYPT_DH_KEY_BLOB *)in;
  hd->dwMagic = BCRYPT_DH_PRIVATE_MAGIC;
  hd->cbKey = 128;
  memcpy(in + 8, kDhPrivate, 512);
  BCRYPT_KEY_HANDLE key = NULL;
  BCRYPT_SECRET_HANDLE secret = NULL;
  check(BCryptImportKeyPair(BCRYPT_DH_ALG_HANDLE, NULL, BCRYPT_DH_PRIVATE_BLOB, &key, in, sizeof in, 0) == 0 && BCryptSecretAgreement(key, key, &secret, 0) == 0,
        "a DH secret for the KDFs");
  BYTE seed[64];
  for (int i = 0; i < 64; ++i) seed[i] = (BYTE)i;
  DWORD ssl3 = 0x0300, tls12 = 0x0303, ssl2 = 0x0002;
  BCryptBuffer b[6];
  BCryptBufferDesc d = {BCRYPTBUFFER_VERSION, 2, b};
  b[0] = buffer(KDF_TLS_PRF_LABEL, "master secret", 13);
  b[1] = buffer(KDF_TLS_PRF_SEED, seed, 64);
  check(BCryptDeriveKey(secret, BCRYPT_KDF_TLS_PRF, &d, NULL, 0, &n, 0) == 0 && n == 48, "BCRYPT_KDF_TLS_PRF: 48 bytes");
  check_status(BCryptDeriveKey(secret, BCRYPT_KDF_TLS_PRF, &d, out, 47, &n, 0), STATUS_BUFFER_TOO_SMALL, "BCRYPT_KDF_TLS_PRF into 47 bytes: BUFFER_TOO_SMALL");
  check(BCryptDeriveKey(secret, BCRYPT_KDF_TLS_PRF, &d, out, sizeof out, &n, 0) == 0 && n == 48 && hex_is(out, 48, kTls10),
        "BCRYPT_KDF_TLS_PRF with no protocol: TLS 1.0's MD5 and SHA-1 PRF");
  b[1].cbBuffer = 32;
  check_status(BCryptDeriveKey(secret, BCRYPT_KDF_TLS_PRF, &d, out, sizeof out, &n, 0), STATUS_INVALID_PARAMETER, "BCRYPT_KDF_TLS_PRF with a 32-byte seed: INVALID_PARAMETER");
  b[1].cbBuffer = 64;
  b[2] = buffer(KDF_TLS_PRF_PROTOCOL, &tls12, 4);
  b[3] = buffer(KDF_HASH_ALGORITHM, BCRYPT_SHA384_ALGORITHM, sizeof BCRYPT_SHA384_ALGORITHM);
  d.cBuffers = 4;
  check(BCryptDeriveKey(secret, BCRYPT_KDF_TLS_PRF, &d, out, sizeof out, &n, 0) == 0 && n == 48 && hex_is(out, 48, kTls12Sha384), "BCRYPT_KDF_TLS_PRF: TLS 1.2 with SHA-384");
  b[2] = buffer(KDF_TLS_PRF_PROTOCOL, &ssl3, 4);
  d.cBuffers = 3;
  check(BCryptDeriveKey(secret, BCRYPT_KDF_TLS_PRF, &d, out, sizeof out, &n, 0) == 0 && n == 48 && hex_is(out, 48, kSsl3), "BCRYPT_KDF_TLS_PRF: SSL 3.0's master secret");
  b[2] = buffer(KDF_TLS_PRF_PROTOCOL, &ssl2, 4);
  check_status(BCryptDeriveKey(secret, BCRYPT_KDF_TLS_PRF, &d, out, sizeof out, &n, 0), STATUS_NOT_SUPPORTED, "BCRYPT_KDF_TLS_PRF: SSL 2.0 has none");
  b[0] = buffer(KDF_HASH_ALGORITHM, BCRYPT_SHA256_ALGORITHM, sizeof BCRYPT_SHA256_ALGORITHM);
  b[1] = buffer(KDF_ALGORITHMID, "AES", 3);
  b[2] = buffer(KDF_PARTYUINFO, "alice", 5);
  b[3] = buffer(KDF_PARTYVINFO, "bob", 3);
  d.cBuffers = 4;
  check(BCryptDeriveKey(secret, BCRYPT_KDF_SP80056A_CONCAT, &d, out, 40, &n, 0) == 0 && n == 40 && hex_is(out, 40, kConcat), "BCRYPT_KDF_SP80056A_CONCAT with SHA-256, 40 bytes");
  d.cBuffers = 3;
  check_status(BCryptDeriveKey(secret, BCRYPT_KDF_SP80056A_CONCAT, &d, out, 40, &n, 0), STATUS_INVALID_PARAMETER, "BCRYPT_KDF_SP80056A_CONCAT without PartyVInfo: INVALID_PARAMETER");
  b[1] = buffer(KDF_HKDF_SALT, "salt", 4);
  b[2] = buffer(KDF_HKDF_INFO, "info", 4);
  check(BCryptDeriveKey(secret, BCRYPT_KDF_HKDF, &d, out, 42, &n, 0) == 0 && n == 42 && hex_is(out, 42, kHkdf), "BCRYPT_KDF_HKDF with SHA-256, a salt and info");
  d.cBuffers = 1;
  check(BCryptDeriveKey(secret, BCRYPT_KDF_HMAC, &d, out, sizeof out, &n, KDF_USE_SECRET_AS_HMAC_KEY_FLAG) == 0 && n == 32 && hex_is(out, 32, kHmacSelf),
        "BCRYPT_KDF_HMAC with KDF_USE_SECRET_AS_HMAC_KEY_FLAG: the secret is the key");
  check_status(BCryptDeriveKey(secret, BCRYPT_KDF_HASH, &d, out, sizeof out, &n, KDF_USE_SECRET_AS_HMAC_KEY_FLAG), STATUS_INVALID_PARAMETER,
               "but not with BCRYPT_KDF_HASH");
  BCryptDestroySecret(secret);
  BCryptDestroyKey(key);

  /* BCryptKeyDerivation: Wine's TLS 1.1 and 1.2 KDF values */
  static const BYTE kTls11Kdf[32] = {0x28, 0xd2, 0xfd, 0xb7, 0x19, 0x56, 0x47, 0x9d, 0x88, 0xd1, 0x13, 0x50, 0x01, 0x08, 0x40, 0x8e,
                                     0xfa, 0xb3, 0x92, 0x80, 0xe4, 0xe2, 0x6a, 0x2a, 0xd0, 0xe6, 0xac, 0x39, 0x80, 0x18, 0xeb, 0x30};
  static const BYTE kTls12Kdf[32] = {0x33, 0x63, 0x83, 0x14, 0x8c, 0x50, 0x48, 0x99, 0x63, 0x7b, 0xc0, 0x33, 0x81, 0xb1, 0x0e, 0x4f,
                                     0x5c, 0x27, 0xe3, 0xe8, 0x23, 0xa8, 0xb3, 0xe8, 0x52, 0x96, 0x47, 0xa5, 0xf8, 0xca, 0x17, 0x24};
  BYTE label[32] = "label", tseed[32] = "seed";
  b[0] = buffer(KDF_HASH_ALGORITHM, BCRYPT_SHA256_ALGORITHM, sizeof BCRYPT_SHA256_ALGORITHM);
  b[1] = buffer(KDF_TLS_PRF_LABEL, label, 32);
  b[2] = buffer(KDF_TLS_PRF_SEED, tseed, 32);
  d.cBuffers = 3;
  BCRYPT_ALG_HANDLE alg = NULL;
  check_status(BCryptOpenAlgorithmProvider(&alg, L"TLS1_1_KDF", NULL, 0), 0, "BCryptOpenAlgorithmProvider(TLS1_1_KDF)");
  BCRYPT_KEY_LENGTHS_STRUCT lengths;
  check(BCryptGetProperty(alg, BCRYPT_KEY_LENGTHS, (BYTE *)&lengths, sizeof lengths, &n, 0) == 0 && lengths.dwMinLength == 0 && lengths.dwMaxLength == 16384 &&
            lengths.dwIncrement == 8,
        "the KDFs' key lengths: 0 to 16384 bits");
  key = NULL;
  check(BCryptGenerateSymmetricKey(alg, &key, NULL, 0, (BYTE *)"test", 4, 0) == 0, "a TLS 1.1 KDF key");
  check_status(BCryptKeyDerivation(key, &d, NULL, 0, &n, 0), STATUS_INVALID_PARAMETER, "BCryptKeyDerivation into nothing: INVALID_PARAMETER");
  memset(out, 'x', sizeof out);
  check(BCryptKeyDerivation(key, &d, out, 32, &n, 0) == 0 && n == 32 && memcmp(out, kTls11Kdf, 32) == 0, "TLS1_1_KDF: Windows' value");
  check(BCryptKeyDerivation(key, &d, out, 1, &n, 0) == 0 && n == 1 && out[0] == kTls11Kdf[0] && out[1] == kTls11Kdf[1], "and one byte of it");
  BCryptDestroyKey(key);
  BCryptCloseAlgorithmProvider(alg, 0);
  key = NULL;
  check(BCryptGenerateSymmetricKey(BCRYPT_TLS1_2_KDF_ALG_HANDLE, &key, NULL, 0, (BYTE *)"test", 4, 0) == 0 && BCryptKeyDerivation(key, &d, out, 32, &n, 0) == 0 &&
            n == 32 && memcmp(out, kTls12Kdf, 32) == 0,
        "TLS1_2_KDF from its pseudo-handle: Windows' value");
  b[1] = buffer(KDF_TLS_PRF_LABEL, NULL, 0);
  check_status(BCryptKeyDerivation(key, &d, out, 32, &n, 0), 0, "the label is optional");
  d.cBuffers = 2;
  check_status(BCryptKeyDerivation(key, &d, out, 32, &n, 0), STATUS_INVALID_PARAMETER, "the seed is not");
  BCryptDestroyKey(key);

  key = NULL;
  check(BCryptGenerateSymmetricKey(BCRYPT_SP800108_CTR_HMAC_ALG_HANDLE, &key, NULL, 0, (BYTE *)"secretkey", 9, 0) == 0, "an SP800_108_CTR_HMAC key");
  b[1] = buffer(KDF_LABEL, "label", 5);
  b[2] = buffer(KDF_CONTEXT, "context", 7);
  d.cBuffers = 3;
  check(BCryptKeyDerivation(key, &d, out, 42, &n, 0) == 0 && n == 42 && hex_is(out, 42, kSp800108), "SP800_108_CTR_HMAC: label and context, 42 bytes");
  b[1] = buffer(KDF_GENERIC_PARAMETER, "generic", 7);
  d.cBuffers = 2;
  check(BCryptKeyDerivation(key, &d, out, 42, &n, 0) == 0 && n == 42 && hex_is(out, 42, kSp800108Generic), "SP800_108_CTR_HMAC: KDF_GENERIC_PARAMETER as the fixed data");
  d.pBuffers = b + 1;
  d.cBuffers = 1;
  check_status(BCryptKeyDerivation(key, &d, out, 42, &n, 0), STATUS_INVALID_PARAMETER, "SP800_108_CTR_HMAC without a hash: INVALID_PARAMETER");
  d.pBuffers = b;
  BCryptDestroyKey(key);

  key = NULL;
  check(BCryptGenerateSymmetricKey(BCRYPT_SP80056A_CONCAT_ALG_HANDLE, &key, NULL, 0, (BYTE *)"secretkey", 9, 0) == 0, "an SP800_56A_CONCAT key");
  b[1] = buffer(KDF_ALGORITHMID, "AES", 3);
  b[2] = buffer(KDF_PARTYUINFO, "alice", 5);
  b[3] = buffer(KDF_PARTYVINFO, "bob", 3);
  d.cBuffers = 4;
  check(BCryptKeyDerivation(key, &d, out, 40, &n, 0) == 0 && n == 40 && hex_is(out, 40, kConcatKey), "SP800_56A_CONCAT: 40 bytes");
  BCryptDestroyKey(key);

  key = NULL;
  b[0] = buffer(KDF_HASH_ALGORITHM, BCRYPT_SHA1_ALGORITHM, sizeof BCRYPT_SHA1_ALGORITHM);
  d.cBuffers = 1;
  check(BCryptGenerateSymmetricKey(BCRYPT_CAPI_KDF_ALG_HANDLE, &key, NULL, 0, (BYTE *)"test", 4, 0) == 0 && BCryptKeyDerivation(key, &d, out, 40, &n, 0) == 0 &&
            n == 40 && hex_is(out, 40, kCapiTest),
        "CAPI_KDF: 40 bytes from SHA-1, Windows' value");
  check_status(BCryptKeyDerivation(key, &d, out, 41, &n, 0), STATUS_INVALID_PARAMETER, "CAPI_KDF: no more than twice the hash");
  BCryptDestroyKey(key);

  /* BCryptDeriveKeyCapi (Wine's cases) */
  BCRYPT_HASH_HANDLE hash = NULL;
  check(BCryptCreateHash(BCRYPT_SHA1_ALG_HANDLE, &hash, NULL, 0, NULL, 0, 0) == 0, "a SHA-1 hash");
  check_status(BCryptDeriveKeyCapi(NULL, NULL, NULL, 0, 0), STATUS_INVALID_PARAMETER, "BCryptDeriveKeyCapi of no hash: INVALID_PARAMETER");
  check_status(BCryptDeriveKeyCapi(hash, NULL, out, 41, 0), STATUS_INVALID_PARAMETER, "BCryptDeriveKeyCapi of 41 bytes from SHA-1: INVALID_PARAMETER");
  check(BCryptDeriveKeyCapi(hash, NULL, out, 20, 0) == 0 && hex_is(out, 20, "da39a3ee5e6b4b0d3255bfef95601890afd80709"), "BCryptDeriveKeyCapi: the hash of nothing");
  check_status(BCryptDeriveKeyCapi(hash, NULL, out, 20, 0), STATUS_INVALID_HANDLE, "and the hash is used up");
  check_status(BCryptHashData(hash, NULL, 0, 0), STATUS_INVALID_HANDLE, "for BCryptHashData too");
  BCryptDestroyHash(hash);
  hash = NULL;
  check(BCryptCreateHash(BCRYPT_SHA1_ALG_HANDLE, &hash, NULL, 0, NULL, 0, 0) == 0 && BCryptHashData(hash, (BYTE *)"test", 4, 0) == 0 &&
            BCryptDeriveKeyCapi(hash, NULL, out, 40, 0) == 0 && hex_is(out, 40, kCapiTest),
        "BCryptDeriveKeyCapi: 40 bytes, padded");
  BCryptDestroyHash(hash);
  hash = NULL;
  char want[33];
  memcpy(want, kCapiTest, 32);
  want[32] = 0;
  check(BCryptCreateHash(BCRYPT_SHA1_ALG_HANDLE, &hash, NULL, 0, NULL, 0, 0) == 0 && BCryptHashData(hash, (BYTE *)"test", 4, 0) == 0 &&
            BCryptDeriveKeyCapi(hash, BCRYPT_AES_CBC_ALG_HANDLE, out, 16, 0) == 0 && hex_is(out, 16, want),
        "BCryptDeriveKeyCapi for AES from SHA-1: always expanded");
  BCryptDestroyHash(hash);
}

/* AES key wrap (RFC 3394 4.1's vector) and an RSA key with a 64-bit public exponent */
static void wrap_and_exponent(void) {
  BYTE kek_blob[sizeof(BCRYPT_KEY_DATA_BLOB_HEADER) + 16], key_blob[sizeof(BCRYPT_KEY_DATA_BLOB_HEADER) + 16], wrapped[24], back[64];
  BCRYPT_KEY_DATA_BLOB_HEADER hd = {BCRYPT_KEY_DATA_BLOB_MAGIC, BCRYPT_KEY_DATA_BLOB_VERSION1, 16};
  memcpy(kek_blob, &hd, sizeof hd);
  memcpy(key_blob, &hd, sizeof hd);
  for (int i = 0; i < 16; ++i) {
    kek_blob[sizeof hd + i] = (BYTE)i;
    key_blob[sizeof hd + i] = (BYTE)(i * 0x11);
  }
  BCRYPT_KEY_HANDLE kek = NULL, key = NULL, key2 = NULL;
  DWORD n = 0;
  check(BCryptImportKey(BCRYPT_AES_ECB_ALG_HANDLE, NULL, BCRYPT_KEY_DATA_BLOB, &kek, NULL, 0, kek_blob, sizeof kek_blob, 0) == 0 &&
            BCryptImportKey(BCRYPT_AES_ECB_ALG_HANDLE, NULL, BCRYPT_KEY_DATA_BLOB, &key, NULL, 0, key_blob, sizeof key_blob, 0) == 0,
        "two AES keys");
  check(BCryptExportKey(key, kek, BCRYPT_AES_WRAP_KEY_BLOB, NULL, 0, &n, 0) == 0 && n == 24, "BCRYPT_AES_WRAP_KEY_BLOB: 24 bytes");
  check(BCryptExportKey(key, kek, BCRYPT_AES_WRAP_KEY_BLOB, wrapped, sizeof wrapped, &n, 0) == 0 && n == 24 &&
            hex_is(wrapped, 24, "1fa68b0a8112b447aef34bd8fb5a7b829d3e862371d2cfe5"),
        "the key wrapped: RFC 3394's value");
  check(BCryptImportKey(BCRYPT_AES_ECB_ALG_HANDLE, kek, BCRYPT_AES_WRAP_KEY_BLOB, &key2, NULL, 0, wrapped, 24, 0) == 0 &&
            BCryptExportKey(key2, NULL, BCRYPT_KEY_DATA_BLOB, back, sizeof back, &n, 0) == 0 && n == sizeof key_blob && memcmp(back, key_blob, n) == 0,
        "and unwrapped again");
  BCryptDestroyKey(key2);
  wrapped[3] ^= 1;
  key2 = NULL;
  check_status(BCryptImportKey(BCRYPT_AES_ECB_ALG_HANDLE, kek, BCRYPT_AES_WRAP_KEY_BLOB, &key2, NULL, 0, wrapped, 24, 0), STATUS_UNSUCCESSFUL,
               "a damaged wrapped key fails its check");
  check_status(BCryptImportKey(BCRYPT_AES_ECB_ALG_HANDLE, kek, BCRYPT_AES_WRAP_KEY_BLOB, &key2, NULL, 0, wrapped, 20, 0), STATUS_INVALID_PARAMETER,
               "a wrapped key not a multiple of 8 bytes: INVALID_PARAMETER");
  BCryptDestroyKey(key);
  BCryptDestroyKey(kek);

  /* e = 2^64 - 5 (an 8-byte exponent) with OpenSSL's primes: the key is completed, signs, and its signature checks out */
  static const char n_hex[] = "b3cb414789caa03cdb2e4dff09a04cc41038f2085b24f09c40aeecfd9a1828280c8f9a0553674d9c78da7d7d076b24fbe702180262729cc161bdfda0fd0e56032cfdaa24a9018015c5d54d7a722f2f2554f98167800857a88384b54c9602d9457b6b6cdca785c0583eea5c4cf200d388805cfbd3fe89b8ff5f27e250207f140d";
  static const char p_hex[] = "dcda0f7469aaa764b640ac140c36c92b83240898b6ff9309ca0892c272b8032096204707179a7060ba1515bd7c5cb591e9be025082ca0c8f2aecd04b95dd3a93";
  static const char q_hex[] = "d0686acc747838fd3bc1503dd63651a25c973f392ca4b74cf3004753abe4d1041d948a0fa2aa309f5ff6ac8f0d95b404ae72d351bc308ff32ff51b2036057adf";
  BYTE blob[sizeof(BCRYPT_RSAKEY_BLOB) + 8 + 128 + 64 + 64];
  BCRYPT_RSAKEY_BLOB *rh = (BCRYPT_RSAKEY_BLOB *)blob;
  rh->Magic = BCRYPT_RSAPRIVATE_MAGIC;
  rh->BitLength = 1024;
  rh->cbPublicExp = 8;
  rh->cbModulus = 128;
  rh->cbPrime1 = rh->cbPrime2 = 64;
  BYTE *at = blob + sizeof *rh;
  static const BYTE e[8] = {0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xfb};
  memcpy(at, e, 8);
  for (int i = 0; i < 128; ++i) sscanf(n_hex + 2 * i, "%2hhx", at + 8 + i);
  for (int i = 0; i < 64; ++i) sscanf(p_hex + 2 * i, "%2hhx", at + 8 + 128 + i);
  for (int i = 0; i < 64; ++i) sscanf(q_hex + 2 * i, "%2hhx", at + 8 + 128 + 64 + i);
  key = NULL;
  check_status(BCryptImportKeyPair(BCRYPT_RSA_ALG_HANDLE, NULL, BCRYPT_RSAPRIVATE_BLOB, &key, blob, sizeof blob, 0), 0, "an RSA private key with a 64-bit exponent");
  BYTE digest[32], signature[128];
  memset(digest, 0x5a, sizeof digest);
  BCRYPT_PKCS1_PADDING_INFO pad = {BCRYPT_SHA256_ALGORITHM};
  check(BCryptSignHash(key, &pad, digest, 32, signature, sizeof signature, &n, BCRYPT_PAD_PKCS1) == 0 && n == 128 &&
            BCryptVerifySignature(key, &pad, digest, 32, signature, 128, BCRYPT_PAD_PKCS1) == 0,
        "it signs, and the signature checks out");
  BYTE full[1024];
  check(BCryptExportKey(key, NULL, BCRYPT_RSAFULLPRIVATE_BLOB, full, sizeof full, &n, 0) == 0 && ((BCRYPT_RSAKEY_BLOB *)full)->cbPublicExp == 8 &&
            memcmp(full + sizeof(BCRYPT_RSAKEY_BLOB), e, 8) == 0,
        "its full private blob keeps the exponent");
  check_status(BCryptExportKey(key, NULL, LEGACY_RSAPUBLIC_BLOB, full, sizeof full, &n, 0), STATUS_NOT_SUPPORTED, "but a CryptoAPI blob cannot hold it");
  BCryptDestroyKey(key);
}

/* The configuration: contexts, their functions, providers and properties, provider registrations, resolving, the change notification; the multi-hash
 * objects; the provider name of BCryptOpenAlgorithmProvider */
/* (Windows' bcrypt.h has these; mingw's does not) */
NTSTATUS WINAPI BCryptAddContextFunctionProvider(ULONG, LPCWSTR, ULONG, LPCWSTR, LPCWSTR, ULONG);
NTSTATUS WINAPI BCryptRegisterProvider(LPCWSTR, ULONG, PCRYPT_PROVIDER_REG);
NTSTATUS WINAPI BCryptUnregisterProvider(LPCWSTR);
#ifndef STATUS_NOT_FOUND
#define STATUS_NOT_FOUND ((NTSTATUS)0xC0000225)
#endif
/* Curve25519 through the generic ECDH provider: RFC 7748's vector (6.1), a generated pair, the generic blobs, and no ECDSA */
static void curve25519(void) {
  static const char kAlicePriv[] = "77076d0a7318a57d3c16c17251b26645df4c2f87ebc0992ab177fba51db92c2a";
  static const char kAlicePub[] = "8520f0098930a754748b7ddcb43ef75a0dbf3a0d26381af4eba4a98eaa9b4e6a";
  static const char kBobPub[] = "de9edb7d7b7dc1b4d35b61c2ece435373f8343c85b78674dadfc7e146f882b4f";
  static const char kShared[] = "4a5d9d5ba4ce2de1728e3bf480350f25e07e21c947d19e3376f09b3c1e161742";
  BCRYPT_ALG_HANDLE ecdh = NULL, ecdsa = NULL;
  check_status(BCryptOpenAlgorithmProvider(&ecdh, L"ECDH", NULL, 0), 0, "BCryptOpenAlgorithmProvider(ECDH)");
  check_status(BCryptSetProperty(ecdh, L"ECCCurveName", (BYTE *)L"curve25519", sizeof L"curve25519", 0), 0, "BCRYPT_ECC_CURVE_NAME: curve25519");
  WCHAR name[32];
  DWORD n = 0, value = 0;
  check(BCryptGetProperty(ecdh, L"ECCCurveName", (BYTE *)name, sizeof name, &n, 0) == 0 && wcscmp(name, L"curve25519") == 0, "which it answers");
  check(BCryptGetProperty(ecdh, BCRYPT_KEY_LENGTH, (BYTE *)&value, sizeof value, &n, 0) == 0 && value == 255, "keys of 255 bits");
  check_status(BCryptOpenAlgorithmProvider(&ecdsa, L"ECDSA", NULL, 0), 0, "BCryptOpenAlgorithmProvider(ECDSA)");
  check_status(BCryptSetProperty(ecdsa, L"ECCCurveName", (BYTE *)L"curve25519", sizeof L"curve25519", 0), STATUS_NOT_SUPPORTED, "ECDSA has no curve25519");
  BCryptCloseAlgorithmProvider(ecdsa, 0);

  /* the private blob: the generic magic, cbKey 32, u, 32 zero bytes, the scalar */
  BYTE blob[sizeof(BCRYPT_ECCKEY_BLOB) + 96], out[200];
  memset(blob, 0, sizeof blob);
  BCRYPT_ECCKEY_BLOB *header = (BCRYPT_ECCKEY_BLOB *)blob;
  header->dwMagic = BCRYPT_ECDH_PRIVATE_GENERIC_MAGIC;
  header->cbKey = 32;
  from_hex(kAlicePub, blob + sizeof *header, 32);
  from_hex(kAlicePriv, blob + sizeof *header + 64, 32);
  BCRYPT_KEY_HANDLE alice = NULL, bob = NULL;
  check_status(BCryptImportKeyPair(ecdh, NULL, BCRYPT_ECCPRIVATE_BLOB, &alice, blob, sizeof blob, 0), 0, "BCryptImportKeyPair: RFC 7748's private key");
  BYTE damaged[sizeof blob];
  memcpy(damaged, blob, sizeof blob);
  damaged[sizeof *header] ^= 1;      /* (u changed: the scalar no longer gives it) */
  BCRYPT_KEY_HANDLE bad = NULL;
  check_status(BCryptImportKeyPair(ecdh, NULL, BCRYPT_ECCPRIVATE_BLOB, &bad, damaged, sizeof damaged, 0), STATUS_INVALID_PARAMETER, "not with another public key");
  if (bad) BCryptDestroyKey(bad);
  bad = NULL;
  check_status(BCryptImportKeyPair(ecdh, NULL, BCRYPT_ECCPUBLIC_BLOB, &bad, blob, sizeof blob, 0), 0, "a private blob imports as a public key, as on Windows");
  if (bad) BCryptDestroyKey(bad);
  bad = NULL;
  header->dwMagic = BCRYPT_ECDH_PUBLIC_GENERIC_MAGIC;
  from_hex(kBobPub, blob + sizeof *header, 32);
  check_status(BCryptImportKeyPair(ecdh, NULL, BCRYPT_ECCPUBLIC_BLOB, &bob, blob, sizeof *header + 64, 0), 0, "and the peer's public key");
  BCRYPT_SECRET_HANDLE secret = NULL;
  check_status(BCryptSecretAgreement(alice, bob, &secret, 0), 0, "BCryptSecretAgreement on Curve25519");
  n = 0;
  check(BCryptDeriveKey(secret, BCRYPT_KDF_RAW_SECRET, NULL, out, sizeof out, &n, 0) == 0 && n == 32 && hex_is(out, 32, kShared),
        "BCryptDeriveKey(RAW_SECRET) gives RFC 7748's shared secret");
  if (secret) BCryptDestroySecret(secret);
  n = 0;
  check(BCryptExportKey(alice, NULL, BCRYPT_ECCPUBLIC_BLOB, out, sizeof out, &n, 0) == 0 && n == sizeof *header + 64 &&
        ((BCRYPT_ECCKEY_BLOB *)out)->dwMagic == BCRYPT_ECDH_PUBLIC_GENERIC_MAGIC && ((BCRYPT_ECCKEY_BLOB *)out)->cbKey == 32 &&
        hex_is(out + sizeof *header, 32, kAlicePub),
        "BCryptExportKey(ECCPUBLIC_BLOB): the generic magic and u");
  check(BCryptGetProperty(alice, BCRYPT_KEY_STRENGTH, (BYTE *)&value, sizeof value, &n, 0) == 0 && value == 253, "BCRYPT_KEY_STRENGTH: 253");
  BCryptDestroyKey(alice);
  BCryptDestroyKey(bob);

  /* two generated pairs agree */
  BCRYPT_KEY_HANDLE k1 = NULL, k2 = NULL, p1 = NULL, p2 = NULL;
  check(BCryptGenerateKeyPair(ecdh, &k1, 255, 0) == 0 && BCryptFinalizeKeyPair(k1, 0) == 0 && BCryptGenerateKeyPair(ecdh, &k2, 0, 0) == 0 &&
        BCryptFinalizeKeyPair(k2, 0) == 0, "BCryptGenerateKeyPair: two Curve25519 pairs");
  check_status(BCryptGenerateKeyPair(ecdh, &bad, 256, 0), STATUS_INVALID_PARAMETER, "not of 256 bits");
  BYTE pub1[sizeof(BCRYPT_ECCKEY_BLOB) + 64], pub2[sizeof pub1], s1[32], s2[32];
  DWORD n1 = 0, n2 = 0;
  BCryptExportKey(k1, NULL, BCRYPT_ECCPUBLIC_BLOB, pub1, sizeof pub1, &n1, 0);
  BCryptExportKey(k2, NULL, BCRYPT_ECCPUBLIC_BLOB, pub2, sizeof pub2, &n2, 0);
  check(BCryptImportKeyPair(ecdh, NULL, BCRYPT_ECCPUBLIC_BLOB, &p1, pub1, n1, 0) == 0 && BCryptImportKeyPair(ecdh, NULL, BCRYPT_ECCPUBLIC_BLOB, &p2, pub2, n2, 0) == 0,
        "their public keys export and import");
  BCRYPT_SECRET_HANDLE a = NULL, b = NULL;
  n1 = n2 = 0;
  check(BCryptSecretAgreement(k1, p2, &a, 0) == 0 && BCryptSecretAgreement(k2, p1, &b, 0) == 0 &&
        BCryptDeriveKey(a, BCRYPT_KDF_RAW_SECRET, NULL, s1, 32, &n1, 0) == 0 && BCryptDeriveKey(b, BCRYPT_KDF_RAW_SECRET, NULL, s2, 32, &n2, 0) == 0 &&
        n1 == 32 && n2 == 32 && memcmp(s1, s2, 32) == 0, "and both sides reach the same secret");
  if (a) BCryptDestroySecret(a);
  if (b) BCryptDestroySecret(b);
  BCryptDestroyKey(k1); BCryptDestroyKey(k2); BCryptDestroyKey(p1); BCryptDestroyKey(p2);
  BCryptCloseAlgorithmProvider(ecdh, 0);
}

/* The other named curves of the generic providers, against OpenSSL: Brainpool and secp256k1 keys in the generic blobs, the ECDH secret,
 * OpenSSL's ECDSA signature, pairs made here, and the list of curve names */
static int curve_blob(BYTE *blob, DWORD magic, DWORD fs, const char *q, const char *d) {
  BCRYPT_ECCKEY_BLOB header = {magic, fs};
  memcpy(blob, &header, sizeof header);
  DWORD size = sizeof header + from_hex(q, blob + sizeof header, 2 * fs);
  if (d) size += from_hex(d, blob + size, fs);
  return (int)size;
}
static void other_curves(void) {
  static const struct { const WCHAR *name; DWORD fs; const char *d_a, *q_a, *q_b, *shared, *signature; } kCurves[] = {
      {L"brainpoolP256r1", 32,
       "7ffa3a35a38225f2b0abc21f4d62c4b39018354bd66add23cdeb0b4516b2f80e",
       "4ffc30d1417c05c68f7d54f03def0551673661b723ca9454081d12469fa3099333e768c378bf54d634b228e1f4221987ae0e0d4c1d95c31d926b99564122b2cb",
       "6baaa20e5f0b3c10831986f258a1be6f87a254908255379336c324fd9c497c336487b5f36aec3fda181bb5b8f07453dd7d8a823103d266a4b6d78fbd5fdab691",
       "20283ec48bc9c93f2f7f497261c374ed43277b4969fe3fcd582ec59d887ebc2b",
       "0703676a1f0d72e19f6a09a206a6fd9627e9914d0fcbe318f73b569d6c4024c988428330a7d6b93800b9ff3505aabe4c8a201ecba516d7b841e35c88be10dc6e"},
      {L"brainpoolP512t1", 64,
       "5eeadda9d6fd8dafd51a62df6d7d2b72e4cc4793f37d4dd146de9f14a38fa2a48e033ebb461dc85e9c8c1c11b23434262f13f4384252767e4bf8e8e50d29732c",
       "9d4bd53bd18b47313bacb98d93ed778b5ea5fe70fd2f192b95e3973786ddfa2ac0282a02e8d044e7d617c466ea17c62c4699876d815a47c9bfd58a4856cdfda9485ff2c7635fc6379239845dc03b7630a43b6ffed2280d89152e7960aae5ed440182cb1fe2e6812155ae3e6fbbc176ad0d006d99285d1bb9616f732a03ecb68f",
       "8a83898973b9886109e86fada4dbaffb73c81dacf46c6da7e2e150c0a33fb893528af7aedf26dac3e56278fb4d02485a393161216f33122f749cfae850757ac779888c05d9b0e3df9e5dcc6acb6e6d9880908f1e2816a42335738201f340e41038e3fa468f0066034ce42899fc6f99b8ce68d1358742421289a743855c1e262d",
       "697134b0dfb5b58ab474015fbac994a884923b41bfc24389e7f8bdfb32468a7bd995ef7877b54bfd6a4967ddfaed101938387af9c7f7c36c40bc810762ce1678",
       "715d9fc8413048b72842f2feef1913d6467701772ea6d221c65f8edde491432012622168b9d026401510cc483e6d68be024dc9f7027ecb17036b759aaaca6042a5ccc243cee4d9cdc0a23370bcdde6aad5fefe4977aa34c2cf08923bb0df15b6a17b0a32517bbc1059249fac7da1660bafbc9b30369574d10f5c03423c4a3608"},
      {L"secP256k1", 32,
       "69306742e82357d694427491e0bbcc97040fdd485c104283f29af80d886617cc",
       "cde4b4e543235757ab718c4ba63de10f146509e703e72d5b495728c8d89925f164ced6ba8658d9c70726f30861b9e7d36d952093ca0be822f434b1f23176ad4f",
       "18bdd0a86dcc60b9c0c89ab1c887111f76beec553c2328e04f4446a0c297dbcd1538a1bf6853e4e39b43c2933ddad92ef6d67877069be2227742c8bfbf7e58f3",
       "4ba1d682cf0c4585b7a06e233b26fdebce6ad6a5f9a55a3f36b80b45ff29106e",
       "cadbf5fbd49b05180f441d19aa7a3714af93196c75dadcfbe5b74bd73eb9b2cb1059b65fe0cd91e000a19c7a1981cb49664d13da4b809c68ef4046a793f14931"},
  };
  BYTE digest[32];
  for (int i = 0; i < 32; ++i) digest[i] = (BYTE)(i * 7 + 3);
  for (int c = 0; c < 3; ++c) {
    char what[160];
    const DWORD fs = kCurves[c].fs;
    BCRYPT_ALG_HANDLE ecdh = NULL, ecdsa = NULL;
    BCryptOpenAlgorithmProvider(&ecdh, L"ECDH", NULL, 0);
    BCryptOpenAlgorithmProvider(&ecdsa, L"ECDSA", NULL, 0);
    const DWORD name_size = (DWORD)(wcslen(kCurves[c].name) + 1) * 2;
    snprintf(what, sizeof what, "%ls: BCRYPT_ECC_CURVE_NAME on the generic ECDH and ECDSA providers", kCurves[c].name);
    check(BCryptSetProperty(ecdh, L"ECCCurveName", (BYTE *)kCurves[c].name, name_size, 0) == 0 &&
          BCryptSetProperty(ecdsa, L"ECCCurveName", (BYTE *)kCurves[c].name, name_size, 0) == 0, what);
    BYTE blob[sizeof(BCRYPT_ECCKEY_BLOB) + 3 * 66], out[300], secret_bytes[66];
    BCRYPT_KEY_HANDLE a = NULL, b = NULL;
    int size = curve_blob(blob, BCRYPT_ECDH_PRIVATE_GENERIC_MAGIC, fs, kCurves[c].q_a, kCurves[c].d_a);
    check(BCryptImportKeyPair(ecdh, NULL, BCRYPT_ECCPRIVATE_BLOB, &a, blob, size, 0) == 0, "  OpenSSL's private key imports (generic blob)");
    size = curve_blob(blob, BCRYPT_ECDH_PUBLIC_GENERIC_MAGIC, fs, kCurves[c].q_b, NULL);
    check(BCryptImportKeyPair(ecdh, NULL, BCRYPT_ECCPUBLIC_BLOB, &b, blob, size, 0) == 0, "  and the other side's public key");
    blob[sizeof(BCRYPT_ECCKEY_BLOB) + 3] ^= 1;
    BCRYPT_KEY_HANDLE bad = NULL;
    check(BCryptImportKeyPair(ecdh, NULL, BCRYPT_ECCPUBLIC_BLOB, &bad, blob, size, 0) == STATUS_INVALID_PARAMETER, "  a point off the curve does not");
    if (bad) BCryptDestroyKey(bad);
    BCRYPT_SECRET_HANDLE secret = NULL;
    ULONG n = 0;
    from_hex(kCurves[c].shared, secret_bytes, sizeof secret_bytes);
    int same = BCryptSecretAgreement(a, b, &secret, 0) == 0 && BCryptDeriveKey(secret, BCRYPT_KDF_RAW_SECRET, NULL, out, sizeof out, &n, 0) == 0 && n == fs;
    for (DWORD i = 0; same && i < fs; ++i) same = out[i] == secret_bytes[fs - 1 - i];
    check(same, "  the ECDH secret is OpenSSL's");
    if (secret) BCryptDestroySecret(secret);
    n = 0;
    check(BCryptExportKey(a, NULL, BCRYPT_ECCPUBLIC_BLOB, out, sizeof out, &n, 0) == 0 && n == sizeof(BCRYPT_ECCKEY_BLOB) + 2 * fs &&
          ((BCRYPT_ECCKEY_BLOB *)out)->dwMagic == BCRYPT_ECDH_PUBLIC_GENERIC_MAGIC && hex_is(out + sizeof(BCRYPT_ECCKEY_BLOB), 2 * fs, kCurves[c].q_a),
          "  BCryptExportKey: the generic public blob");
    BCryptDestroyKey(a);
    BCryptDestroyKey(b);
    /* OpenSSL's signature with the ECDSA public key; and one made here */
    BCRYPT_KEY_HANDLE pub = NULL, pair = NULL;
    BYTE sig[132];
    size = curve_blob(blob, BCRYPT_ECDSA_PUBLIC_GENERIC_MAGIC, fs, kCurves[c].q_a, NULL);
    from_hex(kCurves[c].signature, sig, sizeof sig);
    check(BCryptImportKeyPair(ecdsa, NULL, BCRYPT_ECCPUBLIC_BLOB, &pub, blob, size, 0) == 0 &&
          BCryptVerifySignature(pub, NULL, digest, 32, sig, 2 * fs, 0) == 0, "  OpenSSL's ECDSA signature verifies");
    digest[0] ^= 1;
    check(BCryptVerifySignature(pub, NULL, digest, 32, sig, 2 * fs, 0) == STATUS_INVALID_SIGNATURE, "  not for another digest");
    digest[0] ^= 1;
    n = 0;
    check(BCryptGenerateKeyPair(ecdsa, &pair, 0, 0) == 0 && BCryptFinalizeKeyPair(pair, 0) == 0 &&
          BCryptSignHash(pair, NULL, digest, 32, sig, sizeof sig, &n, 0) == 0 && n == 2 * fs && BCryptVerifySignature(pair, NULL, digest, 32, sig, n, 0) == 0,
          "  a key pair made here signs, and its signature verifies");
    DWORD bits = 0;
    check(BCryptGetProperty(pair, BCRYPT_KEY_LENGTH, (BYTE *)&bits, sizeof bits, &n, 0) == 0 && bits == fs * 8, "  BCRYPT_KEY_LENGTH: the field's bits");
    WCHAR name[32];
    check(BCryptGetProperty(pair, L"ECCCurveName", (BYTE *)name, sizeof name, &n, 0) == 0 && wcscmp(name, kCurves[c].name) == 0, "  and its curve's name");
    BCryptDestroyKey(pub);
    BCryptDestroyKey(pair);
    BCryptCloseAlgorithmProvider(ecdh, 0);
    BCryptCloseAlgorithmProvider(ecdsa, 0);
  }
  BCRYPT_ALG_HANDLE ecdsa = NULL;
  BCryptOpenAlgorithmProvider(&ecdsa, L"ECDSA", NULL, 0);
  ULONG size = 0;
  check(BCryptGetProperty(ecdsa, L"ECCCurveNameList", NULL, 0, &size, 0) == 0 && size > sizeof(BCRYPT_ECC_CURVE_NAMES), "BCRYPT_ECC_CURVE_NAME_LIST: its size");
  BYTE *list = malloc(size);
  int brainpool = 0, x25519 = 0;
  if (list && BCryptGetProperty(ecdsa, L"ECCCurveNameList", list, size, &size, 0) == 0) {
    BCRYPT_ECC_CURVE_NAMES *names = (BCRYPT_ECC_CURVE_NAMES *)list;
    for (ULONG i = 0; i < names->dwEccCurveNames; ++i) {
      brainpool |= wcscmp(names->pEccCurveNames[i], L"brainpoolP384t1") == 0;
      x25519 |= wcscmp(names->pEccCurveNames[i], L"curve25519") == 0;
    }
  }
  check(brainpool && !x25519, "  the names: brainpoolP384t1 among them, and for ECDSA not curve25519");
  free(list);
  BCryptCloseAlgorithmProvider(ecdsa, 0);
}

static void configuration(void) {
  ULONG size = 0;
  PCRYPT_CONTEXTS contexts = NULL;
  check(BCryptEnumContexts(CRYPT_LOCAL, &size, &contexts) == 0 && contexts && contexts->cContexts >= 2, "BCryptEnumContexts: the local table");
  int def = 0, ssl = 0;
  for (ULONG i = 0; contexts && i < contexts->cContexts; ++i) {
    def |= wcscmp(contexts->rgpszContexts[i], L"Default") == 0;
    ssl |= wcscmp(contexts->rgpszContexts[i], L"SSL") == 0;
  }
  check(def && ssl, "the Default and SSL contexts are there");
  BCryptFreeBuffer(contexts);
  check_status(BCryptEnumContexts(CRYPT_DOMAIN, &size, &contexts), STATUS_NOT_SUPPORTED, "no domain table");
  PCRYPT_CONTEXT_FUNCTIONS functions = NULL;
  size = 0;
  check(BCryptEnumContextFunctions(CRYPT_LOCAL, L"SSL", 0x00010002, &size, &functions) == 0 && functions && functions->cFunctions >= 10 &&
            wcscmp(functions->rgpszFunctions[0], L"TLS_AES_256_GCM_SHA384") == 0,
        "BCryptEnumContextFunctions(SSL, NCRYPT_SCHANNEL_INTERFACE): the cipher suites");
  BCryptFreeBuffer(functions);

  BCryptDeleteContext(CRYPT_LOCAL, L"TcosTest");      /* (left over from an earlier run) */
  CRYPT_CONTEXT_CONFIG config = {1, 0};
  check_status(BCryptCreateContext(CRYPT_LOCAL, L"TcosTest", &config), 0, "BCryptCreateContext");
  check_status(BCryptCreateContext(CRYPT_LOCAL, L"TcosTest", NULL), 0xC0000035, "again: OBJECT_NAME_COLLISION");
  PCRYPT_CONTEXT_CONFIG got = NULL;
  size = 0;
  check(BCryptQueryContextConfiguration(CRYPT_LOCAL, L"TcosTest", &size, &got) == 0 && got && got->dwFlags == 1 && size == sizeof *got,
        "BCryptQueryContextConfiguration: its flags");
  BCryptFreeBuffer(got);
  HANDLE event = NULL;
  check_status(BCryptRegisterConfigChangeNotify(&event), 0, "BCryptRegisterConfigChangeNotify");
  check_status(BCryptAddContextFunction(CRYPT_LOCAL, L"TcosTest", BCRYPT_CIPHER_INTERFACE, L"AES", CRYPT_PRIORITY_BOTTOM), 0, "BCryptAddContextFunction(AES)");
  check(event && WaitForSingleObject(event, 5000) == WAIT_OBJECT_0, "the change is notified");
  check_status(BCryptAddContextFunction(CRYPT_LOCAL, L"TcosTest", BCRYPT_CIPHER_INTERFACE, L"RC4", CRYPT_PRIORITY_TOP), 0, "and RC4 at the top");
  functions = NULL;
  size = 0;
  check(BCryptEnumContextFunctions(CRYPT_LOCAL, L"TcosTest", BCRYPT_CIPHER_INTERFACE, &size, &functions) == 0 && functions->cFunctions == 2 &&
            wcscmp(functions->rgpszFunctions[0], L"RC4") == 0 && wcscmp(functions->rgpszFunctions[1], L"AES") == 0,
        "the functions in priority order");
  BCryptFreeBuffer(functions);
  BYTE small[8];
  functions = (PCRYPT_CONTEXT_FUNCTIONS)small;
  ULONG want = sizeof small;
  check(BCryptEnumContextFunctions(CRYPT_LOCAL, L"TcosTest", BCRYPT_CIPHER_INTERFACE, &want, &functions) == STATUS_BUFFER_TOO_SMALL && want > sizeof small,
        "into a buffer too small: BUFFER_TOO_SMALL and the size");
  check_status(BCryptAddContextFunctionProvider(CRYPT_LOCAL, L"TcosTest", BCRYPT_CIPHER_INTERFACE, L"AES", MS_PRIMITIVE_PROVIDER, CRYPT_PRIORITY_TOP), 0,
               "BCryptAddContextFunctionProvider");
  PCRYPT_CONTEXT_FUNCTION_PROVIDERS providers = NULL;
  size = 0;
  check(BCryptEnumContextFunctionProviders(CRYPT_LOCAL, L"TcosTest", BCRYPT_CIPHER_INTERFACE, L"AES", &size, &providers) == 0 && providers->cProviders == 1 &&
            wcscmp(providers->rgpszProviders[0], MS_PRIMITIVE_PROVIDER) == 0,
        "BCryptEnumContextFunctionProviders");
  BCryptFreeBuffer(providers);
  check_status(BCryptSetContextFunctionProperty(CRYPT_LOCAL, L"TcosTest", BCRYPT_CIPHER_INTERFACE, L"AES", L"Mode", 4, (PUCHAR) "CBC"), 0,
               "BCryptSetContextFunctionProperty");
  PUCHAR value = NULL;
  size = 0;
  check(BCryptQueryContextFunctionProperty(CRYPT_LOCAL, L"TcosTest", BCRYPT_CIPHER_INTERFACE, L"AES", L"Mode", &size, &value) == 0 && size == 4 &&
            memcmp(value, "CBC", 4) == 0,
        "BCryptQueryContextFunctionProperty");
  BCryptFreeBuffer(value);
  CRYPT_CONTEXT_FUNCTION_CONFIG fconfig = {CRYPT_EXCLUSIVE, 0};
  PCRYPT_CONTEXT_FUNCTION_CONFIG fgot = NULL;
  size = 0;
  check(BCryptConfigureContextFunction(CRYPT_LOCAL, L"TcosTest", BCRYPT_CIPHER_INTERFACE, L"AES", &fconfig) == 0 &&
            BCryptQueryContextFunctionConfiguration(CRYPT_LOCAL, L"TcosTest", BCRYPT_CIPHER_INTERFACE, L"AES", &size, &fgot) == 0 && fgot->dwFlags == CRYPT_EXCLUSIVE,
        "a function's configuration");
  BCryptFreeBuffer(fgot);
  check_status(BCryptConfigureContextFunction(CRYPT_LOCAL, L"TcosTest", BCRYPT_CIPHER_INTERFACE, L"DES", &fconfig), STATUS_NOT_FOUND, "of a function it does not have: NOT_FOUND");
  PCRYPT_PROVIDER_REFS refs = NULL;
  size = 0;
  check(BCryptResolveProviders(L"TcosTest", BCRYPT_CIPHER_INTERFACE, L"AES", NULL, CRYPT_UM, 0, &size, &refs) == 0 && refs->cProviders == 1 &&
            wcscmp(refs->rgpProviders[0]->pszProvider, MS_PRIMITIVE_PROVIDER) == 0 && refs->rgpProviders[0]->pUM &&
            wcscmp(refs->rgpProviders[0]->pUM->pszImage, L"bcrypt.dll") == 0 && refs->rgpProviders[0]->cProperties == 1 &&
            wcscmp(refs->rgpProviders[0]->rgpProperties[0]->pszProperty, L"Mode") == 0,
        "BCryptResolveProviders: the provider, its image and the function's property");
  BCryptFreeBuffer(refs);
  refs = NULL;
  check(BCryptResolveProviders(L"TcosTest", BCRYPT_CIPHER_INTERFACE, NULL, NULL, CRYPT_UM, CRYPT_ALL_FUNCTIONS, &size, &refs) == 0 && refs->cProviders == 2,
        "and with CRYPT_ALL_FUNCTIONS, RC4's too");
  BCryptFreeBuffer(refs);
  check_status(BCryptRemoveContextFunction(CRYPT_LOCAL, L"TcosTest", BCRYPT_CIPHER_INTERFACE, L"RC4"), 0, "BCryptRemoveContextFunction");
  check_status(BCryptRemoveContextFunction(CRYPT_LOCAL, L"TcosTest", BCRYPT_CIPHER_INTERFACE, L"RC4"), STATUS_NOT_FOUND, "again: NOT_FOUND");
  check_status(BCryptUnregisterConfigChangeNotify(event), 0, "BCryptUnregisterConfigChangeNotify");
  check_status(BCryptDeleteContext(CRYPT_LOCAL, L"TcosTest"), 0, "BCryptDeleteContext");
  check_status(BCryptDeleteContext(CRYPT_LOCAL, L"TcosTest"), STATUS_NOT_FOUND, "again: NOT_FOUND");

  BCryptUnregisterProvider(L"TcosTest Provider");
  PWSTR fns[1] = {L"TCOSCIPHER"};
  CRYPT_INTERFACE_REG iface = {BCRYPT_CIPHER_INTERFACE, CRYPT_LOCAL, 1, fns};
  PCRYPT_INTERFACE_REG ifaces[1] = {&iface};
  CRYPT_IMAGE_REG image = {L"tcostest.dll", 1, ifaces};
  PWSTR aliases[1] = {L"TcosAlias"};
  CRYPT_PROVIDER_REG reg = {1, aliases, &image, NULL};
  check_status(BCryptRegisterProvider(L"TcosTest Provider", 0, &reg), 0, "BCryptRegisterProvider");
  check_status(BCryptRegisterProvider(L"TcosTest Provider", 0, &reg), 0xC0000035, "again: OBJECT_NAME_COLLISION");
  check_status(BCryptRegisterProvider(L"TcosTest Provider", CRYPT_OVERWRITE, &reg), 0, "with CRYPT_OVERWRITE");
  PCRYPT_PROVIDER_REG got_reg = NULL;
  size = 0;
  check(BCryptQueryProviderRegistration(L"TcosTest Provider", CRYPT_UM, 0, &size, &got_reg) == 0 && got_reg->cAliases == 1 &&
            wcscmp(got_reg->rgpszAliases[0], L"TcosAlias") == 0 && got_reg->pUM && !got_reg->pKM && wcscmp(got_reg->pUM->pszImage, L"tcostest.dll") == 0 &&
            got_reg->pUM->cInterfaces == 1 && got_reg->pUM->rgpInterfaces[0]->dwInterface == BCRYPT_CIPHER_INTERFACE &&
            got_reg->pUM->rgpInterfaces[0]->cFunctions == 1 && wcscmp(got_reg->pUM->rgpInterfaces[0]->rgpszFunctions[0], L"TCOSCIPHER") == 0,
        "BCryptQueryProviderRegistration: what was registered");
  BCryptFreeBuffer(got_reg);
  PCRYPT_PROVIDERS registered = NULL;
  size = 0;
  int mine = 0, primitive = 0;
  check(BCryptEnumRegisteredProviders(&size, &registered) == 0, "BCryptEnumRegisteredProviders");
  for (ULONG i = 0; registered && i < registered->cProviders; ++i) {
    mine |= wcscmp(registered->rgpszProviders[i], L"TcosTest Provider") == 0;
    primitive |= wcscmp(registered->rgpszProviders[i], MS_PRIMITIVE_PROVIDER) == 0;
  }
  check(mine && primitive, "the new provider and the primitive provider among them");
  BCryptFreeBuffer(registered);
  BCRYPT_PROVIDER_NAME *names = NULL;
  ULONG count = 0;
  check(BCryptEnumProviders(L"TCOSCIPHER", &count, &names, 0) == 0 && count == 1 && wcscmp(names[0].pszProviderName, L"TcosTest Provider") == 0,
        "BCryptEnumProviders of its function");
  BCryptFreeBuffer(names);
  names = NULL;
  check(BCryptEnumProviders(BCRYPT_AES_ALGORITHM, &count, &names, 0) == 0 && count >= 1 && wcscmp(names[0].pszProviderName, MS_PRIMITIVE_PROVIDER) == 0,
        "BCryptEnumProviders(AES): the primitive provider");
  BCryptFreeBuffer(names);
  check_status(BCryptUnregisterProvider(L"TcosTest Provider"), 0, "BCryptUnregisterProvider");
  check_status(BCryptUnregisterProvider(L"TcosTest Provider"), STATUS_NOT_FOUND, "again: NOT_FOUND");
  check_status(BCryptEnumProviders(L"TCOSCIPHER", &count, &names, 0), STATUS_NOT_FOUND, "and its function has no provider");

  BCRYPT_ALG_HANDLE alg = NULL;
  check_status(BCryptOpenAlgorithmProvider(&alg, BCRYPT_AES_ALGORITHM, L"No Such Provider", 0), STATUS_NOT_FOUND, "an algorithm of another provider: NOT_FOUND");
  check_status(BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, MS_PRIMITIVE_PROVIDER, 0x40 /* BCRYPT_MULTI_FLAG */), 0,
               "SHA256 of the primitive provider with BCRYPT_MULTI_FLAG");
  BCRYPT_HASH_HANDLE multi = NULL;
  check_status(BCryptCreateMultiHash(alg, &multi, 3, NULL, 0, NULL, 0, 0), 0, "BCryptCreateMultiHash of three");
  BYTE d0[32], d1[32], d2[32];
  BCRYPT_MULTI_HASH_OPERATION ops[] = {{0, BCRYPT_HASH_OPERATION_HASH_DATA, (PUCHAR) "abc", 3}, {2, BCRYPT_HASH_OPERATION_HASH_DATA, (PUCHAR) "a", 1},
                                       {2, BCRYPT_HASH_OPERATION_HASH_DATA, (PUCHAR) "bc", 2},  {0, BCRYPT_HASH_OPERATION_FINISH_HASH, d0, 32},
                                       {1, BCRYPT_HASH_OPERATION_FINISH_HASH, d1, 32},          {2, BCRYPT_HASH_OPERATION_FINISH_HASH, d2, 32}};
  check(BCryptProcessMultiOperations(multi, BCRYPT_OPERATION_TYPE_HASH, ops, sizeof ops, 0) == 0 &&
            hex_is(d0, 32, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad") && memcmp(d0, d2, 32) == 0 &&
            hex_is(d1, 32, "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"),
        "BCryptProcessMultiOperations: SHA-256 of abc, of nothing, of abc in two pieces");
  ops[0].iHash = 3;
  check_status(BCryptProcessMultiOperations(multi, BCRYPT_OPERATION_TYPE_HASH, ops, sizeof ops, 0), STATUS_INVALID_PARAMETER, "a hash it does not have: INVALID_PARAMETER");
  BCryptDestroyHash(multi);
  BCryptCloseAlgorithmProvider(alg, 0);
  multi = NULL;
  check_status(BCryptCreateMultiHash(BCRYPT_SHA256_ALG_HANDLE, &multi, 2, NULL, 0, NULL, 0, 0), STATUS_INVALID_PARAMETER, "without BCRYPT_MULTI_FLAG: INVALID_PARAMETER");
}

/* ------------------------------------------------------------------------------------------------------------------------- DSA, DH, curves, KDF keys, PKCS #8 */

#include "ncrypt_pkcs8_vectors.h"
#ifndef NCRYPTBUFFER_ECC_CURVE_NAME
#define NCRYPTBUFFER_ECC_CURVE_NAME 60
#endif
#ifndef NCRYPT_ECC_CURVE_NAME_PROPERTY
#define NCRYPT_ECC_CURVE_NAME_PROPERTY L"ECCCurveName"
#endif
#ifndef BCRYPT_ECDSA_ALGORITHM
#define BCRYPT_ECDSA_ALGORITHM L"ECDSA"
#endif
#ifndef BCRYPT_ECDH_ALGORITHM
#define BCRYPT_ECDH_ALGORITHM L"ECDH"
#endif

static int wide_property_is(NCRYPT_HANDLE h, const WCHAR *property, const WCHAR *want) {
  WCHAR text[64];
  DWORD size = 0;
  return NCryptGetProperty(h, property, (PBYTE)text, sizeof text, &size, 0) == ERROR_SUCCESS && wcscmp(text, want) == 0;
}
static DWORD dword_property(NCRYPT_HANDLE h, const WCHAR *property) {
  DWORD v = 0, size = 0;
  return NCryptGetProperty(h, property, (PBYTE)&v, sizeof v, &size, 0) == ERROR_SUCCESS ? v : 0xFFFFFFFF;
}

/* A key signs a digest and verifies it; a changed digest does not verify. */
static int signs(NCRYPT_KEY_HANDLE key, DWORD digest_size) {
  BYTE digest[64], signature[512];
  DWORD size = 0;
  for (DWORD i = 0; i < digest_size; ++i) digest[i] = (BYTE)(i * 7 + 1);
  if (NCryptSignHash(key, NULL, digest, digest_size, signature, sizeof signature, &size, 0) != ERROR_SUCCESS) return 0;
  if (NCryptVerifySignature(key, NULL, digest, digest_size, signature, size, 0) != ERROR_SUCCESS) return 0;
  digest[0] ^= 1;
  return NCryptVerifySignature(key, NULL, digest, digest_size, signature, size, 0) == NTE_BAD_SIGNATURE;
}

/* The secret two keys agree on, as raw bytes. */
static DWORD agree(NCRYPT_KEY_HANDLE a, NCRYPT_KEY_HANDLE b, BYTE *out, DWORD capacity) {
  NCRYPT_SECRET_HANDLE secret = 0;
  DWORD size = 0;
  if (NCryptSecretAgreement(a, b, &secret, 0) != ERROR_SUCCESS) return 0;
  if (NCryptDeriveKey(secret, BCRYPT_KDF_RAW_SECRET, NULL, out, capacity, &size, 0) != ERROR_SUCCESS) size = 0;
  NCryptFreeObject(secret);
  return size;
}

static NCRYPT_KEY_HANDLE new_key(NCRYPT_PROV_HANDLE provider, const WCHAR *algorithm, const WCHAR *curve, DWORD length) {
  NCRYPT_KEY_HANDLE key = 0;
  if (NCryptCreatePersistedKey(provider, &key, algorithm, NULL, 0, 0) != ERROR_SUCCESS) return 0;
  if (curve && NCryptSetProperty(key, NCRYPT_ECC_CURVE_NAME_PROPERTY, (PBYTE)curve, (DWORD)(wcslen(curve) + 1) * 2, 0) != ERROR_SUCCESS) { NCryptFreeObject(key); return 0; }
  if (length && NCryptSetProperty(key, NCRYPT_LENGTH_PROPERTY, (PBYTE)&length, sizeof length, 0) != ERROR_SUCCESS) { NCryptFreeObject(key); return 0; }
  if (NCryptFinalizeKey(key, 0) != ERROR_SUCCESS) { NCryptFreeObject(key); return 0; }
  return key;
}

static void dsa_dh_keys(NCRYPT_PROV_HANDLE provider) {
  check_status(NCryptIsAlgSupported(provider, BCRYPT_DSA_ALGORITHM, 0), ERROR_SUCCESS, "NCryptIsAlgSupported(DSA)");
  check_status(NCryptIsAlgSupported(provider, BCRYPT_DH_ALGORITHM, 0), ERROR_SUCCESS, "NCryptIsAlgSupported(DH)");
  check_status(NCryptIsAlgSupported(provider, BCRYPT_ECDSA_ALGORITHM, 0), ERROR_SUCCESS, "NCryptIsAlgSupported(ECDSA)");
  check_status(NCryptIsAlgSupported(provider, BCRYPT_PBKDF2_ALGORITHM, 0), ERROR_SUCCESS, "NCryptIsAlgSupported(PBKDF2)");
  /* DSA: a new 1024-bit key and domain, a second key in the same domain */
  NCRYPT_KEY_HANDLE dsa = new_key(provider, BCRYPT_DSA_ALGORITHM, NULL, 0);
  check(dsa != 0, "DSA: a new key (1024 bits by default)");
  if (dsa) {
    check(dword_property(dsa, NCRYPT_LENGTH_PROPERTY) == 1024 && dword_property(dsa, BCRYPT_SIGNATURE_LENGTH) == 40, "DSA: 1024 bits, 40-byte signatures");
    check(wide_property_is(dsa, NCRYPT_ALGORITHM_GROUP_PROPERTY, L"DSA"), "DSA: the algorithm group");
    check(signs(dsa, 20), "DSA: signs and verifies a SHA-1 digest");
    BYTE params[1024], params2[1024];
    DWORD size = 0, size2 = 0;
    check_status(NCryptGetProperty(dsa, BCRYPT_DSA_PARAMETERS, params, sizeof params, &size, 0), ERROR_SUCCESS, "DSA: the key's BCRYPT_DSA_PARAMETERS");
    NCRYPT_KEY_HANDLE second = 0;
    if (NCryptCreatePersistedKey(provider, &second, BCRYPT_DSA_ALGORITHM, NULL, 0, 0) == ERROR_SUCCESS) {
      check_status(NCryptSetProperty(second, BCRYPT_DSA_PARAMETERS, params, size, 0), ERROR_SUCCESS, "DSA: the domain set on a second key");
      check_status(NCryptFinalizeKey(second, 0), ERROR_SUCCESS, "DSA: the second key finalized in it");
      check(NCryptGetProperty(second, BCRYPT_DSA_PARAMETERS, params2, sizeof params2, &size2, 0) == ERROR_SUCCESS && size2 == size && memcmp(params, params2, size) == 0,
            "DSA: both keys have the same domain");
      check_status(NCryptSetProperty(second, BCRYPT_DSA_PARAMETERS, params, size, 0), NTE_BAD_KEY_STATE, "DSA: no new domain once finalized");
      BYTE blob[1024];
      DWORD blob_size = 0;
      check_status(NCryptExportKey(second, 0, BCRYPT_DSA_PUBLIC_BLOB, NULL, blob, sizeof blob, &blob_size, 0), ERROR_SUCCESS, "DSA: the public blob");
      check_status(NCryptExportKey(second, 0, BCRYPT_ECCPUBLIC_BLOB, NULL, blob, sizeof blob, &blob_size, 0), NTE_INVALID_PARAMETER, "DSA: no ECC blob of it");
      NCryptFreeObject(second);
    }
    NCryptFreeObject(dsa);
  }
  DWORD bad = 1536;
  NCRYPT_KEY_HANDLE k = 0;
  if (NCryptCreatePersistedKey(provider, &k, BCRYPT_DSA_ALGORITHM, NULL, 0, 0) == ERROR_SUCCESS) {
    check_status(NCryptSetProperty(k, NCRYPT_LENGTH_PROPERTY, (PBYTE)&bad, sizeof bad, 0), NTE_INVALID_PARAMETER, "DSA: no 1536-bit keys");
    NCryptFreeObject(k);
  }
  /* DH: two keys of one group agree on a secret */
  NCRYPT_KEY_HANDLE a = new_key(provider, BCRYPT_DH_ALGORITHM, NULL, 0), b = 0;
  check(a != 0, "DH: a new key (1024 bits)");
  if (a) {
    BYTE params[1100];
    DWORD size = 0;
    check_status(NCryptGetProperty(a, BCRYPT_DH_PARAMETERS, params, sizeof params, &size, 0), ERROR_SUCCESS, "DH: the key's BCRYPT_DH_PARAMETERS");
    if (NCryptCreatePersistedKey(provider, &b, BCRYPT_DH_ALGORITHM, NULL, 0, 0) == ERROR_SUCCESS) {
      check_status(NCryptSetProperty(b, BCRYPT_DH_PARAMETERS, params, size, 0), ERROR_SUCCESS, "DH: the group set on a second key");
      check_status(NCryptFinalizeKey(b, 0), ERROR_SUCCESS, "DH: the second key finalized");
      BYTE ab[512], ba[512];
      const DWORD n1 = agree(a, b, ab, sizeof ab), n2 = agree(b, a, ba, sizeof ba);
      check(n1 == 128 && n2 == 128 && memcmp(ab, ba, n1) == 0, "DH: both sides agree on the same 128-byte secret");
      check_status(NCryptSignHash(a, NULL, ab, 20, ba, sizeof ba, &size, 0), NTE_NOT_SUPPORTED, "DH: does not sign");
      NCryptFreeObject(b);
    }
    NCryptFreeObject(a);
  }
}

static void curve_keys(NCRYPT_PROV_HANDLE provider) {
  /* the generic ECDSA on a named curve */
  NCRYPT_KEY_HANDLE key = new_key(provider, BCRYPT_ECDSA_ALGORITHM, L"brainpoolP384r1", 0);
  check(key != 0, "ECDSA on brainpoolP384r1: a new key");
  if (key) {
    check(wide_property_is(key, NCRYPT_ECC_CURVE_NAME_PROPERTY, L"brainpoolP384r1") && dword_property(key, NCRYPT_LENGTH_PROPERTY) == 384 &&
              dword_property(key, BCRYPT_SIGNATURE_LENGTH) == 96,
          "ECDSA on brainpoolP384r1: its curve, 384 bits, 96-byte signatures");
    check(signs(key, 48), "ECDSA on brainpoolP384r1: signs and verifies");
    /* its public blob comes back in with the curve named in the parameters, and verifies what the key signed */
    BYTE blob[256], digest[32], signature[128];
    DWORD size = 0, signature_size = 0;
    memset(digest, 0x5a, sizeof digest);
    NCryptSignHash(key, NULL, digest, sizeof digest, signature, sizeof signature, &signature_size, 0);
    check_status(NCryptExportKey(key, 0, BCRYPT_ECCPUBLIC_BLOB, NULL, blob, sizeof blob, &size, 0), ERROR_SUCCESS, "ECDSA on brainpoolP384r1: the public blob");
    check(*(DWORD *)blob == BCRYPT_ECDSA_PUBLIC_GENERIC_MAGIC, "the generic ECDSA magic");
    NCryptBuffer curve = {sizeof L"brainpoolP384r1", NCRYPTBUFFER_ECC_CURVE_NAME, (void *)L"brainpoolP384r1"};
    NCryptBufferDesc desc = {NCRYPTBUFFER_VERSION, 1, &curve};
    NCRYPT_KEY_HANDLE pub = 0;
    check_status(NCryptImportKey(provider, 0, BCRYPT_ECCPUBLIC_BLOB, NULL, &pub, blob, size, 0), NTE_INVALID_PARAMETER, "a generic blob without its curve: NTE_INVALID_PARAMETER");
    check_status(NCryptImportKey(provider, 0, BCRYPT_ECCPUBLIC_BLOB, &desc, &pub, blob, size, 0), ERROR_SUCCESS, "a generic blob with NCRYPTBUFFER_ECC_CURVE_NAME");
    if (pub) {
      check(NCryptVerifySignature(pub, NULL, digest, sizeof digest, signature, signature_size, 0) == ERROR_SUCCESS, "the imported public key verifies the signature");
      check(wide_property_is(pub, NCRYPT_ALGORITHM_PROPERTY, L"ECDSA") && wide_property_is(pub, NCRYPT_ECC_CURVE_NAME_PROPERTY, L"brainpoolP384r1"), "and is ECDSA on brainpoolP384r1");
      NCryptFreeObject(pub);
    }
    NCryptFreeObject(key);
  }
  key = new_key(provider, BCRYPT_ECDSA_ALGORITHM, NULL, 384);
  check(key && wide_property_is(key, NCRYPT_ECC_CURVE_NAME_PROPERTY, L"nistP384") && signs(key, 48), "ECDSA with only a length of 384: nistP384");
  if (key) NCryptFreeObject(key);
  if (NCryptCreatePersistedKey(provider, &key, BCRYPT_ECDSA_ALGORITHM, NULL, 0, 0) == ERROR_SUCCESS) {
    DWORD odd = 300;
    check_status(NCryptSetProperty(key, NCRYPT_LENGTH_PROPERTY, (PBYTE)&odd, sizeof odd, 0), NTE_INVALID_PARAMETER, "ECDSA: a length that names no curve");
    check_status(NCryptSetProperty(key, NCRYPT_ECC_CURVE_NAME_PROPERTY, (PBYTE)L"noSuchCurve", sizeof L"noSuchCurve", 0), NTE_INVALID_PARAMETER, "ECDSA: a curve that is not there");
    check_status(NCryptSetProperty(key, NCRYPT_ECC_CURVE_NAME_PROPERTY, (PBYTE)L"curve25519", sizeof L"curve25519", 0), NTE_INVALID_PARAMETER, "ECDSA: not on curve25519");
    NCryptFreeObject(key);
  }
  if (NCryptCreatePersistedKey(provider, &key, BCRYPT_ECDSA_P256_ALGORITHM, NULL, 0, 0) == ERROR_SUCCESS) {
    check_status(NCryptSetProperty(key, NCRYPT_ECC_CURVE_NAME_PROPERTY, (PBYTE)L"nistP384", sizeof L"nistP384", 0), NTE_NOT_SUPPORTED, "ECDSA_P256: its curve is fixed");
    NCryptFreeObject(key);
  }
  /* a persisted key on secP256k1 keeps its curve */
  static const WCHAR name[] = L"TheoryCraftOS " NAME L" curve key";
  key = 0;
  if (NCryptCreatePersistedKey(provider, &key, BCRYPT_ECDSA_ALGORITHM, name, 0, NCRYPT_OVERWRITE_KEY_FLAG) == ERROR_SUCCESS) {
    check_status(NCryptSetProperty(key, NCRYPT_ECC_CURVE_NAME_PROPERTY, (PBYTE)L"secP256k1", sizeof L"secP256k1", 0), ERROR_SUCCESS, "a named key on secP256k1");
    check_status(NCryptFinalizeKey(key, 0), ERROR_SUCCESS, "finalized (written)");
    NCryptFreeObject(key);
    key = 0;
    check_status(NCryptOpenKey(provider, &key, name, 0, 0), ERROR_SUCCESS, "opened again");
    if (key) {
      check(wide_property_is(key, NCRYPT_ECC_CURVE_NAME_PROPERTY, L"secP256k1") && wide_property_is(key, NCRYPT_ALGORITHM_PROPERTY, L"ECDSA") && signs(key, 32),
            "it is ECDSA on secP256k1 and signs");
      check_status(NCryptDeleteKey(key, 0), ERROR_SUCCESS, "deleted");
    }
  }
  /* the generic ECDH on curve25519 and on brainpoolP256r1 */
  static const WCHAR *const curves[2] = {L"curve25519", L"brainpoolP256r1"};
  for (int i = 0; i < 2; ++i) {
    NCRYPT_KEY_HANDLE a = new_key(provider, BCRYPT_ECDH_ALGORITHM, curves[i], 0), b = new_key(provider, BCRYPT_ECDH_ALGORITHM, curves[i], 0);
    BYTE ab[64], ba[64];
    const DWORD n1 = a && b ? agree(a, b, ab, sizeof ab) : 0, n2 = a && b ? agree(b, a, ba, sizeof ba) : 0;
    char line[120];
    snprintf(line, sizeof line, "ECDH on %ls: both sides agree", curves[i]);
    check(n1 == 32 && n2 == 32 && memcmp(ab, ba, 32) == 0, line);
    if (a) NCryptFreeObject(a);
    if (b) NCryptFreeObject(b);
  }
}

static void kdf_keys(NCRYPT_PROV_HANDLE provider) {
  /* PBKDF2 key from a cipher key blob: RFC 6070's first vector */
  BYTE blob[sizeof(NCRYPT_KEY_BLOB_HEADER) + sizeof L"PBKDF2" + 8];
  NCRYPT_KEY_BLOB_HEADER hd = {sizeof hd, NCRYPT_CIPHER_KEY_BLOB_MAGIC, sizeof L"PBKDF2", 8};
  memcpy(blob, &hd, sizeof hd);
  memcpy(blob + sizeof hd, L"PBKDF2", sizeof L"PBKDF2");
  memcpy(blob + sizeof hd + sizeof L"PBKDF2", "password", 8);
  NCRYPT_KEY_HANDLE key = 0;
  check_status(NCryptImportKey(provider, 0, NCRYPT_CIPHER_KEY_BLOB, NULL, &key, blob, sizeof blob, 0), ERROR_SUCCESS, "PBKDF2: a key from a cipher key blob");
  if (key) {
    ULONGLONG iterations = 1;
    NCryptBuffer buffers[3] = {{sizeof BCRYPT_SHA1_ALGORITHM, KDF_HASH_ALGORITHM, (void *)BCRYPT_SHA1_ALGORITHM}, {4, KDF_SALT, (void *)"salt"},
                               {sizeof iterations, KDF_ITERATION_COUNT, &iterations}};
    NCryptBufferDesc desc = {NCRYPTBUFFER_VERSION, 3, buffers};
    BYTE out[20];
    DWORD size = 0;
    check(NCryptKeyDerivation(key, &desc, out, sizeof out, &size, 0) == ERROR_SUCCESS && size == 20 && hex_is(out, 20, "0c60c80f961f0e71f3a9b524af6012062fe037a6"),
          "NCryptKeyDerivation: PBKDF2-HMAC-SHA1 gives RFC 6070's answer");
    check(wide_property_is(key, NCRYPT_ALGORITHM_GROUP_PROPERTY, L"KEY_DERIVATION") && dword_property(key, NCRYPT_LENGTH_PROPERTY) == 64, "PBKDF2: its group and length");
    check_status(NCryptExportKey(key, 0, NCRYPT_CIPHER_KEY_BLOB, NULL, blob, sizeof blob, &size, 0), NTE_NOT_SUPPORTED, "PBKDF2: its secret is not exported");
    check_status(NCryptKeyDerivation(key, &desc, NULL, 0, &size, 0), NTE_INVALID_PARAMETER, "NCryptKeyDerivation with no output");
    NCryptFreeObject(key);
  }
  /* a persisted SP800-108 key derives the same after being opened again */
  static const WCHAR name[] = L"TheoryCraftOS " NAME L" kdf key";
  NCryptBuffer label[2] = {{sizeof BCRYPT_SHA256_ALGORITHM, KDF_HASH_ALGORITHM, (void *)BCRYPT_SHA256_ALGORITHM}, {5, KDF_LABEL, (void *)"label"}};
  NCryptBufferDesc desc = {NCRYPTBUFFER_VERSION, 2, label};
  BYTE first[40], again[40];
  DWORD size = 0;
  key = 0;
  if (NCryptCreatePersistedKey(provider, &key, BCRYPT_SP800108_CTR_HMAC_ALGORITHM, name, 0, NCRYPT_OVERWRITE_KEY_FLAG) == ERROR_SUCCESS) {
    check_status(NCryptFinalizeKey(key, 0), ERROR_SUCCESS, "SP800_108_CTR_HMAC: a named key (256 random bits)");
    check(NCryptKeyDerivation(key, &desc, first, sizeof first, &size, 0) == ERROR_SUCCESS && size == 40, "SP800_108_CTR_HMAC: 40 bytes derived");
    NCryptFreeObject(key);
    key = 0;
    check_status(NCryptOpenKey(provider, &key, name, 0, 0), ERROR_SUCCESS, "SP800_108_CTR_HMAC: opened again");
    if (key) {
      check(NCryptKeyDerivation(key, &desc, again, sizeof again, &size, 0) == ERROR_SUCCESS && memcmp(first, again, 40) == 0, "and derives the same bytes");
      NCryptDeleteKey(key, 0);
    }
  }
  key = new_key(provider, BCRYPT_AES_ALGORITHM, NULL, 0);
  if (key) {
    check_status(NCryptKeyDerivation(key, &desc, first, sizeof first, &size, 0), NTE_NOT_SUPPORTED, "NCryptKeyDerivation of an AES key: NTE_NOT_SUPPORTED");
    NCryptFreeObject(key);
  }
}

/* A PKCS #8 blob imported (with its password if it has one), exportable; 0 if that fails. */
static NCRYPT_KEY_HANDLE import_p8(NCRYPT_PROV_HANDLE provider, const BYTE *blob, DWORD size, const WCHAR *password, DWORD policy, SECURITY_STATUS *status) {
  NCryptBuffer secret = {password ? (DWORD)(wcslen(password) + 1) * 2 : 0, NCRYPTBUFFER_PKCS_SECRET, (void *)password};
  NCryptBufferDesc desc = {NCRYPTBUFFER_VERSION, 1, &secret};
  NCRYPT_KEY_HANDLE key = 0;
  *status = NCryptImportKey(provider, 0, NCRYPT_PKCS8_PRIVATE_KEY_BLOB, password ? &desc : NULL, &key, (PBYTE)blob, size, NCRYPT_DO_NOT_FINALIZE_FLAG);
  if (*status != ERROR_SUCCESS) return 0;
  if ((*status = NCryptSetProperty(key, NCRYPT_EXPORT_POLICY_PROPERTY, (PBYTE)&policy, sizeof policy, 0)) != ERROR_SUCCESS ||
      (*status = NCryptFinalizeKey(key, 0)) != ERROR_SUCCESS) {
    NCryptFreeObject(key);
    return 0;
  }
  return key;
}
/* The key's plain PKCS #8 blob is `want`. */
static int exports_as(NCRYPT_KEY_HANDLE key, const BYTE *want, DWORD want_size) {
  BYTE out[1024];
  DWORD size = 0;
  return NCryptExportKey(key, 0, NCRYPT_PKCS8_PRIVATE_KEY_BLOB, NULL, out, sizeof out, &size, 0) == ERROR_SUCCESS && size == want_size && memcmp(out, want, size) == 0;
}

static void pkcs8(NCRYPT_PROV_HANDLE provider) {
  static const struct {
    const char *what;
    const BYTE *blob;
    DWORD size;
    const WCHAR *algorithm, *curve;
    DWORD bits;
  } plain[] = {
      {"RSA 1024", kP8_rsa, sizeof kP8_rsa, L"RSA", NULL, 1024},
      {"P-256", kP8_p256, sizeof kP8_p256, L"ECDSA_P256", NULL, 256},
      {"brainpoolP256r1", kP8_bp256, sizeof kP8_bp256, L"ECDSA", L"brainpoolP256r1", 256},
      {"P-521", kP8_p521, sizeof kP8_p521, L"ECDSA_P521", NULL, 521},
      {"DSA 1024/160", kP8_dsa1, sizeof kP8_dsa1, L"DSA", NULL, 1024},
      {"DSA 2048/256", kP8_dsa2, sizeof kP8_dsa2, L"DSA", NULL, 2048},
  };
  const DWORD plaintext = NCRYPT_ALLOW_EXPORT_FLAG | NCRYPT_ALLOW_PLAINTEXT_EXPORT_FLAG;
  SECURITY_STATUS status;
  char line[200];
  for (size_t i = 0; i < sizeof plain / sizeof plain[0]; ++i) {
    NCRYPT_KEY_HANDLE key = import_p8(provider, plain[i].blob, plain[i].size, NULL, plaintext, &status);
    snprintf(line, sizeof line, "PKCS #8 %s: imported (0x%08lx)", plain[i].what, (unsigned long)status);
    check(key != 0, line);
    if (!key) continue;
    snprintf(line, sizeof line, "PKCS #8 %s: %ls of %lu bits", plain[i].what, plain[i].algorithm, (unsigned long)plain[i].bits);
    check(wide_property_is(key, NCRYPT_ALGORITHM_PROPERTY, plain[i].algorithm) && dword_property(key, NCRYPT_LENGTH_PROPERTY) == plain[i].bits &&
              (!plain[i].curve || wide_property_is(key, NCRYPT_ECC_CURVE_NAME_PROPERTY, plain[i].curve)),
          line);
    snprintf(line, sizeof line, "PKCS #8 %s: exported again, the same bytes as OpenSSL's", plain[i].what);
    check(exports_as(key, plain[i].blob, plain[i].size), line);
    if (wcscmp(plain[i].algorithm, L"RSA") != 0) {
      snprintf(line, sizeof line, "PKCS #8 %s: signs", plain[i].what);
      check(signs(key, plain[i].blob == kP8_dsa1 ? 20 : 32), line);      /* (a FIPS 186-2 DSA key signs SHA-1 digests) */
    }
    NCryptFreeObject(key);
  }
  /* encrypted blobs: every scheme opened, the key the same as the plain one */
  static const struct {
    const char *what;
    const BYTE *blob;
    DWORD size;
    const WCHAR *password;
    const BYTE *plain;
    DWORD plain_size;
  } encrypted[] = {
      {"PBES2 AES-256-CBC, HMAC-SHA-256 (a non-ASCII password)", kP8_pbes2_aes256_sha256, sizeof kP8_pbes2_aes256_sha256, L"pässwörd", kP8_p256, sizeof kP8_p256},
      {"PKCS #12 3-key triple DES", kP8_p12_3des, sizeof kP8_p12_3des, L"test", kP8_rsa, sizeof kP8_rsa},
      {"PKCS #12 2-key triple DES", kP8_p12_2des, sizeof kP8_p12_2des, L"test", kP8_rsa, sizeof kP8_rsa},
      {"PKCS #12 40-bit RC2", kP8_p12_rc2_40, sizeof kP8_p12_rc2_40, L"test", kP8_bp256, sizeof kP8_bp256},
      {"PKCS #12 128-bit RC2", kP8_p12_rc2_128, sizeof kP8_p12_rc2_128, L"test", kP8_bp256, sizeof kP8_bp256},
      {"PKCS #12 128-bit RC4", kP8_p12_rc4_128, sizeof kP8_p12_rc4_128, L"test", kP8_dsa1, sizeof kP8_dsa1},
      {"PKCS #12 40-bit RC4", kP8_p12_rc4_40, sizeof kP8_p12_rc4_40, L"test", kP8_dsa1, sizeof kP8_dsa1},
      {"PBES1 MD5 and DES", kP8_pbes1_md5_des, sizeof kP8_pbes1_md5_des, L"secret", kP8_p521, sizeof kP8_p521},
      {"PBES1 SHA-1 and RC2", kP8_pbes1_sha1_rc2, sizeof kP8_pbes1_sha1_rc2, L"secret", kP8_p521, sizeof kP8_p521},
      {"PBES2 DES-EDE3-CBC, HMAC-SHA-1", kP8_pbes2_3des_sha1, sizeof kP8_pbes2_3des_sha1, L"secret", kP8_dsa2, sizeof kP8_dsa2},
      {"PBES2 AES-128-CBC, HMAC-SHA-224", kP8_pbes2_aes128_sha224, sizeof kP8_pbes2_aes128_sha224, L"secret", kP8_dsa2, sizeof kP8_dsa2},
      {"PBES2 AES-192-CBC, HMAC-SHA-512", kP8_pbes2_aes192_sha512, sizeof kP8_pbes2_aes192_sha512, L"secret", kP8_rsa, sizeof kP8_rsa},
      {"PBES2 RC2-CBC, HMAC-SHA-384", kP8_pbes2_rc2_sha384, sizeof kP8_pbes2_rc2_sha384, L"secret", kP8_rsa, sizeof kP8_rsa},
      {"PBES2 DES-CBC, HMAC-SHA-1", kP8_pbes2_des_sha1, sizeof kP8_pbes2_des_sha1, L"secret", kP8_rsa, sizeof kP8_rsa},
  };
  for (size_t i = 0; i < sizeof encrypted / sizeof encrypted[0]; ++i) {
    NCRYPT_KEY_HANDLE key = import_p8(provider, encrypted[i].blob, encrypted[i].size, encrypted[i].password, plaintext, &status);
    snprintf(line, sizeof line, "PKCS #8 %s: opened (0x%08lx) and the same key", encrypted[i].what, (unsigned long)status);
    check(key && exports_as(key, encrypted[i].plain, encrypted[i].plain_size), line);
    if (key) NCryptFreeObject(key);
  }
  NCRYPT_KEY_HANDLE key = import_p8(provider, kP8_pbes2_aes256_sha256, sizeof kP8_pbes2_aes256_sha256, L"wrong", plaintext, &status);
  check_status(status, NTE_BAD_DATA, "PKCS #8: the wrong password: NTE_BAD_DATA");
  key = import_p8(provider, kP8_pbes2_aes256_sha256, sizeof kP8_pbes2_aes256_sha256, NULL, plaintext, &status);
  check_status(status, NTE_BAD_DATA, "PKCS #8: an encrypted blob without a password: NTE_BAD_DATA");
  BYTE cut[sizeof kP8_p256];
  memcpy(cut, kP8_p256, sizeof cut);
  key = import_p8(provider, cut, sizeof cut - 1, NULL, plaintext, &status);
  check_status(status, NTE_BAD_DATA, "PKCS #8: a blob cut short: NTE_BAD_DATA");
  int flips_refused = 1;
  for (DWORD at = 0; at < sizeof cut; ++at) {
    /* a flipped bit in the structure is refused, or in the scalar gives another valid key; never a crash */
    cut[at] ^= 0x10;
    key = import_p8(provider, cut, sizeof cut, NULL, plaintext, &status);
    if (key) NCryptFreeObject(key);
    if (at < 36 && status == ERROR_SUCCESS) flips_refused = 0;
    cut[at] ^= 0x10;
  }
  check(flips_refused, "PKCS #8: a flipped bit in the header or algorithm is refused");
  /* encrypted export: deterministic with the parameters given, as computed apart (Python and OpenSSL) */
  key = import_p8(provider, kP8_p256, sizeof kP8_p256, NULL, NCRYPT_ALLOW_EXPORT_FLAG, &status);
  if (key) {
    BYTE out[1024];
    DWORD size = 0;
    check_status(NCryptExportKey(key, 0, NCRYPT_PKCS8_PRIVATE_KEY_BLOB, NULL, out, sizeof out, &size, 0), NTE_NOT_SUPPORTED,
                 "PKCS #8: no plain export without NCRYPT_ALLOW_PLAINTEXT_EXPORT_FLAG");
    static const WCHAR password[] = L"pässwörd";
    static char oid[] = "1.2.840.113549.1.5.13";
    NCryptBuffer buffers[3] = {{sizeof password, NCRYPTBUFFER_PKCS_SECRET, (void *)password}, {sizeof oid, NCRYPTBUFFER_PKCS_ALG_OID, oid},
                               {sizeof kPbes2Params, NCRYPTBUFFER_PKCS_ALG_PARAM, (void *)kPbes2Params}};
    NCryptBufferDesc desc = {NCRYPTBUFFER_VERSION, 3, buffers};
    check(NCryptExportKey(key, 0, NCRYPT_PKCS8_PRIVATE_KEY_BLOB, &desc, out, sizeof out, &size, 0) == ERROR_SUCCESS && size == sizeof kPbes2Out &&
              memcmp(out, kPbes2Out, size) == 0,
          "PKCS #8: exported with PBES2 (PBKDF2-HMAC-SHA-256, AES-256-CBC): the expected bytes");
    desc.cBuffers = 1;
    check_status(NCryptExportKey(key, 0, NCRYPT_PKCS8_PRIVATE_KEY_BLOB, &desc, out, sizeof out, &size, 0), NTE_INVALID_PARAMETER, "PKCS #8: a password without a scheme");
    NCryptFreeObject(key);
  }
  key = import_p8(provider, kP8_rsa, sizeof kP8_rsa, NULL, NCRYPT_ALLOW_EXPORT_FLAG, &status);
  if (key) {
    BYTE out[1024];
    DWORD size = 0;
    static char oid[] = "1.2.840.113549.1.12.1.3";
    NCryptBuffer buffers[3] = {{sizeof L"test", NCRYPTBUFFER_PKCS_SECRET, (void *)L"test"}, {sizeof oid, NCRYPTBUFFER_PKCS_ALG_OID, oid},
                               {sizeof kP12Params, NCRYPTBUFFER_PKCS_ALG_PARAM, (void *)kP12Params}};
    NCryptBufferDesc desc = {NCRYPTBUFFER_VERSION, 3, buffers};
    check(NCryptExportKey(key, 0, NCRYPT_PKCS8_PRIVATE_KEY_BLOB, &desc, out, sizeof out, &size, 0) == ERROR_SUCCESS && size == sizeof kP12Out &&
              memcmp(out, kP12Out, size) == 0,
          "PKCS #8: exported with pbeWithSHAAnd3-KeyTripleDES-CBC: the expected bytes");
    NCRYPT_KEY_HANDLE back = import_p8(provider, out, size, L"test", NCRYPT_ALLOW_PLAINTEXT_EXPORT_FLAG, &status);
    check(back && exports_as(back, kP8_rsa, sizeof kP8_rsa), "and imported again, the same key");
    if (back) NCryptFreeObject(back);
    NCryptFreeObject(key);
  }
  /* DH keys have no PKCS #8 here */
  key = new_key(provider, BCRYPT_DH_ALGORITHM, NULL, 0);
  if (key) {
    DWORD policy = NCRYPT_ALLOW_PLAINTEXT_EXPORT_FLAG, size = 0;
    BYTE out[16];
    NCryptFreeObject(key);
    key = 0;
    if (NCryptCreatePersistedKey(provider, &key, BCRYPT_DH_ALGORITHM, NULL, 0, 0) == ERROR_SUCCESS) {
      NCryptSetProperty(key, NCRYPT_EXPORT_POLICY_PROPERTY, (PBYTE)&policy, sizeof policy, 0);
      NCryptFinalizeKey(key, 0);
      check_status(NCryptExportKey(key, 0, NCRYPT_PKCS8_PRIVATE_KEY_BLOB, NULL, out, sizeof out, &size, 0), NTE_NOT_SUPPORTED, "PKCS #8 of a DH key: NTE_NOT_SUPPORTED");
      NCryptFreeObject(key);
    }
  }
}

/* bcrypt.dll's provider interface: the function tables of the primitive provider, used the way the CNG router uses a provider's */
typedef NTSTATUS(WINAPI *OpenFn)(BCRYPT_ALG_HANDLE *, LPCWSTR, ULONG);
typedef NTSTATUS(WINAPI *GenKeyFn)(BCRYPT_ALG_HANDLE, BCRYPT_KEY_HANDLE *, PUCHAR, ULONG, PUCHAR, ULONG, ULONG);
typedef NTSTATUS(WINAPI *CryptFn)(BCRYPT_KEY_HANDLE, PUCHAR, ULONG, VOID *, PUCHAR, ULONG, PUCHAR, ULONG, ULONG *, ULONG);
typedef NTSTATUS(WINAPI *CloseFn)(BCRYPT_ALG_HANDLE, ULONG);
typedef NTSTATUS(WINAPI *DestroyFn)(BCRYPT_KEY_HANDLE);
typedef NTSTATUS(WINAPI *CreateHashFn)(BCRYPT_ALG_HANDLE, BCRYPT_HASH_HANDLE *, PUCHAR, ULONG, PUCHAR, ULONG, ULONG);
typedef NTSTATUS(WINAPI *HashDataFn)(BCRYPT_HASH_HANDLE, PUCHAR, ULONG, ULONG);
typedef NTSTATUS(WINAPI *GenRandomFn)(BCRYPT_ALG_HANDLE, PUCHAR, ULONG, ULONG);
typedef struct { BCRYPT_INTERFACE_VERSION version; OpenFn open; void *get_property, *set_property; CloseFn close; GenKeyFn generate_key; CryptFn encrypt, decrypt;
                 void *import_key, *export_key, *duplicate_key; DestroyFn destroy_key; } CipherTable;
typedef struct { BCRYPT_INTERFACE_VERSION version; OpenFn open; void *get_property, *set_property; CloseFn close; CreateHashFn create_hash; HashDataFn hash_data,
                 finish_hash; void *duplicate_hash; DestroyFn destroy_hash; void *create_multi_hash, *process_multi_operations; } HashTable;
typedef struct { BCRYPT_INTERFACE_VERSION version; OpenFn open; void *get_property, *set_property; CloseFn close; GenRandomFn gen_random; } RngTable;
typedef NTSTATUS(WINAPI *GetInterfaceFn)(LPCWSTR, LPCWSTR, void **, ULONG);
typedef NTSTATUS(WINAPI *GetRngInterfaceFn)(LPCWSTR, void **, ULONG);

static void provider_interfaces(void) {
  HMODULE bcrypt = GetModuleHandleA("bcrypt.dll");
  GetInterfaceFn get_cipher = (GetInterfaceFn)(void *)GetProcAddress(bcrypt, "GetCipherInterface"), get_hash = (GetInterfaceFn)(void *)GetProcAddress(bcrypt, "GetHashInterface"),
                 get_signature = (GetInterfaceFn)(void *)GetProcAddress(bcrypt, "GetSignatureInterface"),
                 get_secret = (GetInterfaceFn)(void *)GetProcAddress(bcrypt, "GetSecretAgreementInterface"),
                 get_asymmetric = (GetInterfaceFn)(void *)GetProcAddress(bcrypt, "GetAsymmetricEncryptionInterface");
  GetRngInterfaceFn get_rng = (GetRngInterfaceFn)(void *)GetProcAddress(bcrypt, "GetRngInterface");
  check(get_cipher && get_hash && get_signature && get_secret && get_asymmetric && get_rng, "bcrypt.dll exports the Get*Interface functions");
  if (!get_cipher || !get_hash || !get_signature || !get_secret || !get_asymmetric || !get_rng) return;
  CipherTable *cipher = NULL;
  check_status(get_cipher(MS_PRIMITIVE_PROVIDER, L"AES", (void **)&cipher, 0), 0, "GetCipherInterface(AES)");
  if (cipher) {
    /* FIPS-197 C.1 through the table */
    static const BYTE key[16] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15};
    BYTE block[16] = {0x00, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88, 0x99, 0xaa, 0xbb, 0xcc, 0xdd, 0xee, 0xff}, out[16];
    BCRYPT_ALG_HANDLE alg = NULL;
    BCRYPT_KEY_HANDLE k = NULL;
    ULONG size = 0;
    check(cipher->version.MajorVersion == 1 && cipher->open(&alg, L"AES", 0) == 0 &&
              BCryptSetProperty(alg, BCRYPT_CHAINING_MODE, (PUCHAR)BCRYPT_CHAIN_MODE_ECB, sizeof BCRYPT_CHAIN_MODE_ECB, 0) == 0 &&
              cipher->generate_key(alg, &k, NULL, 0, (PUCHAR)key, 16, 0) == 0 && cipher->encrypt(k, block, 16, NULL, NULL, 0, out, 16, &size, 0) == 0 &&
              hex_is(out, 16, "69c4e0d86a7b0430d8cdb78070b4c55a"),
          "the cipher table: AES gives FIPS-197's answer");
    if (k) cipher->destroy_key(k);
    if (alg) cipher->close(alg, 0);
  }
  HashTable *hash = NULL;
  check_status(get_hash(NULL, L"SHA256", (void **)&hash, 0), 0, "GetHashInterface(SHA256), no provider named");
  if (hash) {
    BCRYPT_ALG_HANDLE alg = NULL;
    BCRYPT_HASH_HANDLE h = NULL;
    BYTE digest[32];
    check(hash->version.MajorVersion == 2 && hash->open(&alg, L"SHA256", 0) == 0 && hash->create_hash(alg, &h, NULL, 0, NULL, 0, 0) == 0 &&
              hash->hash_data(h, (PUCHAR)"abc", 3, 0) == 0 && hash->finish_hash(h, digest, 32, 0) == 0 &&
              hex_is(digest, 32, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"),
          "the hash table (version 2): SHA-256 of \"abc\"");
    if (h) hash->destroy_hash(h);
    if (alg) hash->close(alg, 0);
  }
  RngTable *rng = NULL;
  check_status(get_rng(MS_PRIMITIVE_PROVIDER, (void **)&rng, 0), 0, "GetRngInterface");
  if (rng) {
    BCRYPT_ALG_HANDLE alg = NULL;
    BYTE random[32] = {0}, zero[32] = {0};
    check(rng->open(&alg, L"RNG", 0) == 0 && rng->gen_random(alg, random, 32, 0) == 0 && memcmp(random, zero, 32) != 0, "the rng table makes random bytes");
    if (alg) rng->close(alg, 0);
  }
  void *table = NULL;
  check_status(get_signature(NULL, L"ECDSA_P256", &table, 0), 0, "GetSignatureInterface(ECDSA_P256)");
  check_status(get_signature(NULL, L"RSA_SIGN", &table, 0), 0, "GetSignatureInterface(RSA_SIGN)");
  check_status(get_secret(NULL, L"DH", &table, 0), 0, "GetSecretAgreementInterface(DH)");
  check_status(get_asymmetric(NULL, L"RSA", &table, 0), 0, "GetAsymmetricEncryptionInterface(RSA)");
  check_status(get_signature(NULL, L"AES", &table, 0), STATUS_NOT_SUPPORTED, "GetSignatureInterface(AES): not that interface's");
  check_status(get_cipher(NULL, L"NoSuchAlgorithm", &table, 0), (SECURITY_STATUS)0xC0000225, "GetCipherInterface of no algorithm: STATUS_NOT_FOUND");
  check_status(get_cipher(L"Some Other Provider", L"AES", &table, 0), (SECURITY_STATUS)0xC0000225, "another provider: STATUS_NOT_FOUND");
  check_status(get_cipher(NULL, L"AES", NULL, 0), STATUS_INVALID_PARAMETER, "no table pointer: STATUS_INVALID_PARAMETER");
  /* BCryptEnumAlgorithms reports each algorithm's interface class */
  ULONG count = 0;
  BCRYPT_ALGORITHM_IDENTIFIER *list = NULL;
  int classes = 0;
  if (BCryptEnumAlgorithms(0, &count, &list, 0) == 0) {
    for (ULONG i = 0; i < count; ++i) {
      classes += wcscmp(list[i].pszName, L"DSA") == 0 && list[i].dwClass == BCRYPT_SIGNATURE_INTERFACE;
      classes += wcscmp(list[i].pszName, L"ECDSA_P256") == 0 && list[i].dwClass == BCRYPT_SIGNATURE_INTERFACE;
      classes += wcscmp(list[i].pszName, L"PBKDF2") == 0 && list[i].dwClass == BCRYPT_KEY_DERIVATION_INTERFACE;
      classes += wcscmp(list[i].pszName, L"RSA") == 0 && list[i].dwClass == BCRYPT_ASYMMETRIC_ENCRYPTION_INTERFACE;
    }
    BCryptFreeBuffer(list);
  }
  check(classes == 4, "BCryptEnumAlgorithms: DSA and ECDSA signature, PBKDF2 key derivation, RSA asymmetric encryption");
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
  macs_and_aead();
  rsa(provider);
  ecc(provider);
  p521(provider);
  dsa();
  dh();
  kdf();
  wrap_and_exponent();
  configuration();
  curve25519();
  other_curves();
  dsa_dh_keys(provider);
  curve_keys(provider);
  kdf_keys(provider);
  pkcs8(provider);
  provider_interfaces();
  enumerations(provider);
  check_status(NCryptFreeObject(provider), ERROR_SUCCESS, "NCryptFreeObject of the provider");
  printf(g_failed == 0 ? NAME ": all %d checks passed\n" : NAME ": %d checks passed, some FAILED\n", g_passed);
  fflush(stdout);
  return g_failed == 0 ? 42 : 1;
}
