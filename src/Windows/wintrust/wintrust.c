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

/* wintrust.dll for TheoryCraftOS: Authenticode. Signatures are not checked here (there is no PKCS #7 / certificate chain engine and no catalog database), so
 * WinVerifyTrust answers every verification with TRUST_E_NOSIGNATURE - "the file is not signed", the answer a caller treats as untrusted without being an error of
 * the call - and keeps no state: the WTD_STATEACTION_CLOSE that follows a verification succeeds, hWVTStateData stays NULL and WTHelperProvDataFromStateData gives
 * NULL. The catalog administrator functions fail (no catalog database): a caller that cannot look a file up in a catalog falls back to the embedded signature.
 * WTHelperCertIsSelfSigned is complete: it reads the certificate's authority key identifier the way Windows does, over crypt32.dll.
 * Built freestanding over kernel32.dll, ntdll.dll and crypt32.dll (which wintrust.dll imports on Windows too). */
#define WIN32_LEAN_AND_MEAN
#include <stddef.h>
#include <windows.h>
#include <wintrust.h>
#include <mscat.h>
#include <wincrypt.h>

#define EXPORT __declspec(dllexport)

#include "../tcos_chkstk.h"      /* (the compiler's stack probe: the stack grows through its guard page) */

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID reserved) {
  (void)instance;
  (void)reason;
  (void)reserved;
  return TRUE;
}

/* ------------------------------------------------------------------------------------------------------------------------- WinVerifyTrust */

/* The state action of a WINTRUST_DATA (only read when the structure is large enough to have it). */
static DWORD state_action(WINTRUST_DATA *data) {
  if (data->cbStruct < offsetof(WINTRUST_DATA, dwStateAction) + sizeof(DWORD)) return WTD_STATEACTION_IGNORE;
  return data->dwStateAction;
}

static LONG verify(GUID *action, WINTRUST_DATA *data) {
  if (!action || !data || data->cbStruct < offsetof(WINTRUST_DATA, dwUnionChoice) + sizeof(DWORD)) return ERROR_INVALID_PARAMETER;
  const DWORD state = state_action(data);
  if (data->cbStruct >= offsetof(WINTRUST_DATA, hWVTStateData) + sizeof(HANDLE)) data->hWVTStateData = NULL;
  if (state == WTD_STATEACTION_CLOSE || state == WTD_STATEACTION_AUTO_CACHE_FLUSH) return ERROR_SUCCESS;
  return (LONG)TRUST_E_NOSIGNATURE;
}

EXPORT LONG WINAPI WinVerifyTrust(HWND window, GUID *action, LPVOID data) {
  (void)window;
  const LONG r = verify(action, data);
  SetLastError((DWORD)r);
  return r;
}

EXPORT HRESULT WINAPI WinVerifyTrustEx(HWND window, GUID *action, WINTRUST_DATA *data) {
  (void)window;
  const LONG r = verify(action, data);
  SetLastError((DWORD)r);
  return (HRESULT)r;
}

/* No provider data is ever made. */
EXPORT CRYPT_PROVIDER_DATA *WINAPI WTHelperProvDataFromStateData(HANDLE state) {
  (void)state;
  SetLastError(ERROR_INVALID_PARAMETER);
  return NULL;
}
EXPORT CRYPT_PROVIDER_SGNR *WINAPI WTHelperGetProvSignerFromChain(CRYPT_PROVIDER_DATA *data, DWORD signer, WINBOOL counter_signer, DWORD counter_index) {
  (void)data; (void)signer; (void)counter_signer; (void)counter_index;
  SetLastError(ERROR_INVALID_PARAMETER);
  return NULL;
}
EXPORT CRYPT_PROVIDER_CERT *WINAPI WTHelperGetProvCertFromChain(CRYPT_PROVIDER_SGNR *signer, DWORD index) {
  (void)signer; (void)index;
  SetLastError(ERROR_INVALID_PARAMETER);
  return NULL;
}

/* ------------------------------------------------------------------------------------------------------------------------- catalogs */

EXPORT WINBOOL WINAPI CryptCATAdminAcquireContext(HCATADMIN *admin, const GUID *subsystem, DWORD flags) {
  (void)subsystem; (void)flags;
  if (admin) *admin = NULL;
  SetLastError(admin ? ERROR_NOT_SUPPORTED : ERROR_INVALID_PARAMETER);
  return FALSE;
}

EXPORT WINBOOL WINAPI CryptCATAdminAcquireContext2(HCATADMIN *admin, const GUID *subsystem, PCWSTR hash_algorithm, PCCERT_STRONG_SIGN_PARA policy, DWORD flags) {
  (void)hash_algorithm; (void)policy;
  return CryptCATAdminAcquireContext(admin, subsystem, flags);
}

EXPORT WINBOOL WINAPI CryptCATAdminReleaseContext(HCATADMIN admin, DWORD flags) {
  (void)admin; (void)flags;
  SetLastError(ERROR_INVALID_PARAMETER);
  return FALSE;
}

EXPORT WINBOOL WINAPI CryptCATAdminCalcHashFromFileHandle(HANDLE file, DWORD *size, BYTE *hash, DWORD flags) {
  (void)file; (void)hash; (void)flags;
  if (!size) { SetLastError(ERROR_INVALID_PARAMETER); return FALSE; }
  SetLastError(ERROR_NOT_SUPPORTED);
  return FALSE;
}

EXPORT WINBOOL WINAPI CryptCATAdminCalcHashFromFileHandle2(HCATADMIN admin, HANDLE file, DWORD *size, BYTE *hash, DWORD flags) {
  (void)admin;
  return CryptCATAdminCalcHashFromFileHandle(file, size, hash, flags);
}

EXPORT HCATINFO WINAPI CryptCATAdminEnumCatalogFromHash(HCATADMIN admin, BYTE *hash, DWORD size, DWORD flags, HCATINFO *previous) {
  (void)admin; (void)hash; (void)size; (void)flags;
  if (previous) *previous = NULL;
  SetLastError(ERROR_NOT_FOUND);
  return NULL;
}

EXPORT WINBOOL WINAPI CryptCATAdminReleaseCatalogContext(HCATADMIN admin, HCATINFO info, DWORD flags) {
  (void)admin; (void)info; (void)flags;
  SetLastError(ERROR_INVALID_PARAMETER);
  return FALSE;
}

EXPORT WINBOOL WINAPI CryptCATCatalogInfoFromContext(HCATINFO info, CATALOG_INFO *catalog, DWORD flags) {
  (void)info; (void)flags;
  if (catalog && catalog->cbStruct >= sizeof(DWORD) + sizeof(WCHAR)) catalog->wszCatalogFile[0] = 0;
  SetLastError(ERROR_INVALID_PARAMETER);
  return FALSE;
}

/* ------------------------------------------------------------------------------------------------------------------------- certificates */

/* A DER reader over one extension's value: every length is checked against what is left, so a damaged extension is refused, never read past. */
typedef struct { const BYTE *p; DWORD n; } Der;

/* One TLV from the front of *s (which moves past it): its tag, its contents and its whole encoding. Single-byte tags and definite lengths of up to 4 bytes. */
static BOOL der_next(Der *s, BYTE *tag, Der *value, Der *whole) {
  if (s->n < 2 || (s->p[0] & 0x1F) == 0x1F) return FALSE;
  DWORD header = 2, length = s->p[1];
  if (length & 0x80) {
    const DWORD k = length & 0x7F;
    if (k == 0 || k > 4 || s->n < 2 + k) return FALSE;
    length = 0;
    for (DWORD i = 0; i < k; ++i) {
      if (length > 0xFFFFFF) return FALSE;
      length = length << 8 | s->p[2 + i];
    }
    header += k;
  }
  if (length > s->n - header) return FALSE;
  *tag = s->p[0];
  if (value) { value->p = s->p + header; value->n = length; }
  if (whole) { whole->p = s->p; whole->n = header + length; }
  s->p += header;
  s->n -= header;
  s->p += length;
  s->n -= length;
  return TRUE;
}

static BOOL bytes_equal(const BYTE *a, const BYTE *b, DWORD n) {
  for (DWORD i = 0; i < n; ++i) if (a[i] != b[i]) return FALSE;
  return TRUE;
}

/* The parts of an authority key identifier (2.5.29.1 or 2.5.29.35) a self-signed test reads. The issuer is the encoded Name (a SEQUENCE), the serial number is
 * big-endian as DER keeps it. */
typedef struct {
  Der key_id;
  BYTE *issuer;      /* (a heap copy, re-tagged as SEQUENCE when the extension carries it under a context tag) */
  DWORD issuer_size;
  Der serial;
} AuthorityKeyId;

/* A Name copied with the SEQUENCE tag: the old extension keeps it as [1] IMPLICIT Name, whose contents are the Name's. */
static BOOL copy_name(Der whole, BYTE retag, AuthorityKeyId *out) {
  out->issuer = HeapAlloc(GetProcessHeap(), 0, whole.n ? whole.n : 1);
  if (!out->issuer) return FALSE;
  for (DWORD i = 0; i < whole.n; ++i) out->issuer[i] = whole.p[i];
  if (retag) out->issuer[0] = 0x30;
  out->issuer_size = whole.n;
  return TRUE;
}

/* Decodes the extension's value; FALSE (with the error crypt32 gives a damaged encoding) if it is not a well-formed authority key identifier. */
static BOOL decode_authority_key_id(const CERT_EXTENSION *ext, BOOL version2, AuthorityKeyId *out) {
  out->key_id.p = NULL; out->key_id.n = 0;
  out->issuer = NULL; out->issuer_size = 0;
  out->serial.p = NULL; out->serial.n = 0;
  Der all = { ext->Value.pbData, ext->Value.cbData }, body, value, whole;
  BYTE tag;
  if (!ext->Value.pbData || !der_next(&all, &tag, &body, NULL) || tag != 0x30 || all.n) { SetLastError((DWORD)CRYPT_E_ASN1_BADTAG); return FALSE; }
  while (body.n) {
    if (!der_next(&body, &tag, &value, &whole)) { SetLastError((DWORD)CRYPT_E_ASN1_EOD); return FALSE; }
    if (tag == 0x80) {
      out->key_id = value;      /* keyIdentifier [0] IMPLICIT OCTET STRING */
    } else if (tag == 0xA1 && !out->issuer) {
      if (version2) {
        /* authorityCertIssuer [1] IMPLICIT GeneralNames: the first directoryName ([4] EXPLICIT Name) is the issuer's. */
        Der names = value, name_value, name_whole;
        BYTE name_tag;
        while (names.n && !out->issuer) {
          if (!der_next(&names, &name_tag, &name_value, &name_whole)) { SetLastError((DWORD)CRYPT_E_ASN1_EOD); return FALSE; }
          if (name_tag != 0xA4) continue;
          Der inner = name_value, n_whole;
          BYTE n_tag;
          if (!der_next(&inner, &n_tag, NULL, &n_whole) || n_tag != 0x30) { SetLastError((DWORD)CRYPT_E_ASN1_BADTAG); return FALSE; }
          if (!copy_name(n_whole, 0, out)) { SetLastError(ERROR_OUTOFMEMORY); return FALSE; }
        }
      } else if (!copy_name(whole, 1, out)) {      /* certIssuer [1] IMPLICIT Name */
        SetLastError(ERROR_OUTOFMEMORY);
        return FALSE;
      }
    } else if (tag == 0x82) {
      out->serial = value;      /* certSerialNumber / authorityCertSerialNumber [2] IMPLICIT INTEGER */
    } else {
      HeapFree(GetProcessHeap(), 0, out->issuer);
      out->issuer = NULL;
      SetLastError((DWORD)CRYPT_E_ASN1_CORRUPT);
      return FALSE;
    }
  }
  return TRUE;
}

/* The certificate's subject key identifier (2.5.29.14, an OCTET STRING) equals key_id. */
static BOOL subject_key_id_is(const CERT_INFO *cert, Der key_id) {
  const CERT_EXTENSION *ext = CertFindExtension(szOID_SUBJECT_KEY_IDENTIFIER, cert->cExtension, cert->rgExtension);
  if (!ext || !ext->Value.pbData) return FALSE;
  Der all = { ext->Value.pbData, ext->Value.cbData }, value;
  BYTE tag;
  if (!der_next(&all, &tag, &value, NULL) || tag != 0x04) return FALSE;
  return value.n == key_id.n && bytes_equal(value.p, key_id.p, value.n);
}

/* Whether a certificate is its own issuer. With an authority key identifier (the newer 2.5.29.35 first, then 2.5.29.1) it says whose key signed the certificate: the
 * certificate is self-signed if that names this certificate's issuer and serial number, or else if its key identifier is this certificate's subject key identifier.
 * Without one, the subject and issuer names must be the same. */
EXPORT WINBOOL WINAPI WTHelperCertIsSelfSigned(DWORD encoding, CERT_INFO *cert) {
  if (!cert) { SetLastError(ERROR_INVALID_PARAMETER); return FALSE; }
  const CERT_EXTENSION *ext = CertFindExtension(szOID_AUTHORITY_KEY_IDENTIFIER2, cert->cExtension, cert->rgExtension);
  const BOOL version2 = ext != NULL;
  if (!ext) ext = CertFindExtension(szOID_AUTHORITY_KEY_IDENTIFIER, cert->cExtension, cert->rgExtension);
  if (!ext) return CertCompareCertificateName(encoding, &cert->Subject, &cert->Issuer);
  AuthorityKeyId id;
  if (!decode_authority_key_id(ext, version2, &id)) return FALSE;
  BOOL result = FALSE;
  if (id.issuer && id.serial.n) {
    /* (DER keeps the serial number big-endian, CERT_INFO little-endian) */
    BYTE *serial = HeapAlloc(GetProcessHeap(), 0, id.serial.n);
    if (serial) {
      for (DWORD i = 0; i < id.serial.n; ++i) serial[i] = id.serial.p[id.serial.n - 1 - i];
      CERT_NAME_BLOB issuer = { id.issuer_size, id.issuer };
      CRYPT_INTEGER_BLOB number = { id.serial.n, serial };
      result = CertCompareCertificateName(encoding, &issuer, &cert->Issuer) && CertCompareIntegerBlob(&number, &cert->SerialNumber);
      HeapFree(GetProcessHeap(), 0, serial);
    } else {
      SetLastError(ERROR_OUTOFMEMORY);
    }
  } else if (id.key_id.n) {
    result = subject_key_id_is(cert, id.key_id);
  }
  HeapFree(GetProcessHeap(), 0, id.issuer);
  return result;
}
