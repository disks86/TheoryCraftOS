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
/* bcrypt.dll's configuration (included by bcrypt.c): the contexts with their functions, providers and properties, the provider registrations,
 * BCryptEnumProviders, BCryptResolveProviders, the change notification, and the multi-hash objects.
 *
 * The configuration is kept where Windows keeps it, below HKLM\SYSTEM\CurrentControlSet\Control\Cryptography:
 *   Configuration\Local\<context>                              Flags (REG_DWORD)
 *   Configuration\Local\<context>\<interface, 8 hex digits>     Functions (REG_MULTI_SZ, highest priority first)
 *   Configuration\Local\<context>\<interface>\<function>        Flags (REG_DWORD), Providers (REG_MULTI_SZ), and below Properties the properties
 *                                                              (REG_BINARY values)
 *   Providers\<provider>                                       Aliases (REG_MULTI_SZ)
 *   Providers\<provider>\UM and \KM                            Image (REG_SZ)
 *   Providers\<provider>\UM\<interface>                        Flags (REG_DWORD), Functions (REG_MULTI_SZ)
 * The first use makes the defaults when Configuration\Local is not there (Windows has them from its setup): the Default context with the algorithms of
 * this bcrypt.dll, the SSL context with the TLS cipher suites of the OS's TLS (secur32's Schannel), and the two providers that implement them. Only
 * the local table exists: domain tables come from Group Policy on a domain, which there is none of (CRYPT_DOMAIN answers STATUS_NOT_SUPPORTED). */

typedef struct {
  ULONG TitleIndex, Type, DataLength;
  UCHAR Data[1];
} TcosKeyValuePartial;      /* KEY_VALUE_PARTIAL_INFORMATION */
typedef struct {
  LARGE_INTEGER LastWriteTime;
  ULONG TitleIndex, NameLength;
  WCHAR Name[1];
} TcosKeyBasic;      /* KEY_BASIC_INFORMATION */

__declspec(dllimport) NTSTATUS NTAPI NtCreateKey(PHANDLE, ACCESS_MASK, POBJECT_ATTRIBUTES, ULONG, PUNICODE_STRING, ULONG, PULONG);
__declspec(dllimport) NTSTATUS NTAPI NtOpenKey(PHANDLE, ACCESS_MASK, POBJECT_ATTRIBUTES);
__declspec(dllimport) NTSTATUS NTAPI NtSetValueKey(HANDLE, PUNICODE_STRING, ULONG, ULONG, PVOID, ULONG);
__declspec(dllimport) NTSTATUS NTAPI NtQueryValueKey(HANDLE, PUNICODE_STRING, ULONG, PVOID, ULONG, PULONG);
__declspec(dllimport) NTSTATUS NTAPI NtDeleteValueKey(HANDLE, PUNICODE_STRING);
__declspec(dllimport) NTSTATUS NTAPI NtEnumerateKey(HANDLE, ULONG, ULONG, PVOID, ULONG, PULONG);
__declspec(dllimport) NTSTATUS NTAPI NtDeleteKey(HANDLE);
__declspec(dllimport) NTSTATUS NTAPI NtEnumerateValueKey(HANDLE, ULONG, ULONG, PVOID, ULONG, PULONG);
__declspec(dllimport) NTSTATUS NTAPI NtNotifyChangeKey(HANDLE, HANDLE, PVOID, PVOID, PIO_STATUS_BLOCK, ULONG, BOOLEAN, PVOID, ULONG, BOOLEAN);

#define ST_OBJECT_NAME_NOT_FOUND ((NTSTATUS)0xC0000034)
#define ST_OBJECT_NAME_COLLISION ((NTSTATUS)0xC0000035)
#define ST_OBJECT_PATH_NOT_FOUND ((NTSTATUS)0xC000003A)
#define ST_NO_MORE_ENTRIES ((NTSTATUS)0x8000001A)
#define ST_BUFFER_OVERFLOW_ ((NTSTATUS)0x80000005)
#define ST_PENDING_ ((NTSTATUS)0x00000103)
#define CFG_REG_SZ 1
#define CFG_REG_BINARY 3
#define CFG_REG_DWORD 4
#define CFG_REG_MULTI_SZ 7
#define CFG_KEY_ALL 0xF003F      /* KEY_ALL_ACCESS */
#define CFG_KEY_READ 0x20019      /* KEY_READ */
#define CFG_NAME_MAX 255      /* (a registry key name's limit, in characters) */

#define CFG_ROOT L"\\Registry\\Machine\\SYSTEM\\CurrentControlSet\\Control\\Cryptography"
#define CFG_LOCAL L"Configuration\\Local"
#define CFG_PROVIDERS L"Providers"
#define CFG_SSL_PROVIDER L"Microsoft SSL Protocol Provider"
#define CFG_SCHANNEL_INTERFACE 0x00010002      /* NCRYPT_SCHANNEL_INTERFACE */
#define CFG_SCHANNEL_SIGNATURE_INTERFACE 0x00010003
#define CFG_KEY_PROTECTION_INTERFACE 0x00010004

/* ---------------------------------------------------------------------------------------------------------------- registry paths */

typedef struct {
  WCHAR text[1024];
  ULONG length;      /* characters */
  BOOL bad;      /* too long */
} CfgPath;

static void path_add(CfgPath *p, const WCHAR *part) {
  ULONG n = 0;
  while (part[n]) ++n;
  if (p->bad || p->length + 1 + n >= sizeof p->text / sizeof p->text[0]) { p->bad = TRUE; return; }
  if (p->length) p->text[p->length++] = '\\';
  xmemcpy(p->text + p->length, part, n * 2);
  p->length += n;
  p->text[p->length] = 0;
}
static void path_hex(CfgPath *p, DWORD v) {
  WCHAR text[9];
  for (int i = 0; i < 8; ++i) text[i] = L"0123456789ABCDEF"[(v >> (28 - 4 * i)) & 15];
  text[8] = 0;
  path_add(p, text);
}
static void path_root(CfgPath *p, const WCHAR *below) {
  p->length = 0;
  p->bad = FALSE;
  p->text[0] = 0;
  path_add(p, CFG_ROOT);
  path_add(p, below);
}

/* A name that can be a key of its own: 1 to 255 characters and no backslash (STATUS_INVALID_PARAMETER otherwise) */
static BOOL valid_name(const WCHAR *name) {
  if (!name || !name[0]) return FALSE;
  ULONG n = 0;
  for (; name[n]; ++n) if (name[n] == '\\' || n >= CFG_NAME_MAX) return FALSE;
  return TRUE;
}

static void unicode_of(UNICODE_STRING *u, const WCHAR *text) {
  ULONG n = 0;
  while (text[n]) ++n;
  u->Buffer = (PWSTR)text;
  u->Length = (USHORT)(n * 2);
  u->MaximumLength = (USHORT)(n * 2 + 2);
}

/* Opens (or with `create` makes, with every key above it) the key of a path */
static NTSTATUS reg_open(const CfgPath *p, BOOL create, HANDLE *out) {
  if (p->bad) return ST_INVALID_PARAMETER;
  UNICODE_STRING name;
  unicode_of(&name, p->text);
  OBJECT_ATTRIBUTES attributes;
  xmemset(&attributes, 0, sizeof attributes);
  attributes.Length = sizeof attributes;
  attributes.ObjectName = &name;
  attributes.Attributes = OBJ_CASE_INSENSITIVE;
  if (!create) return NtOpenKey(out, CFG_KEY_ALL, &attributes);
  NTSTATUS s = NtCreateKey(out, CFG_KEY_ALL, &attributes, 0, 0, 0, 0);
  if (s != ST_OBJECT_NAME_NOT_FOUND && s != ST_OBJECT_PATH_NOT_FOUND) return s;
  /* the parent is missing: make it first */
  CfgPath parent = *p;
  while (parent.length && parent.text[parent.length - 1] != '\\') --parent.length;
  if (parent.length <= 1) return s;
  parent.text[--parent.length] = 0;
  HANDLE h;
  NTSTATUS ps = reg_open(&parent, TRUE, &h);
  if (ps < 0) return ps;
  NtClose(h);
  return NtCreateKey(out, CFG_KEY_ALL, &attributes, 0, 0, 0, 0);
}

/* A value, allocated (with two extra zero characters, so that strings and lists always end) */
static NTSTATUS reg_read(HANDLE key, const WCHAR *value, ULONG *type, BYTE **data, ULONG *size) {
  UNICODE_STRING name;
  unicode_of(&name, value);
  ULONG need = 0;
  NTSTATUS s = NtQueryValueKey(key, &name, 2 /* KeyValuePartialInformation */, 0, 0, &need);
  if (s != ST_BUFFER_TOO_SMALL && s != ST_BUFFER_OVERFLOW_) return s < 0 ? s : ST_UNSUCCESSFUL;
  if (need > 0x1000000) return ST_NO_MEMORY;
  TcosKeyValuePartial *info = alloc(need);
  if (!info) return ST_NO_MEMORY;
  s = NtQueryValueKey(key, &name, 2, info, need, &need);
  if (s < 0) { release(info); return s; }
  BYTE *copy = alloc((ULONG64)info->DataLength + 4);
  if (!copy) { release(info); return ST_NO_MEMORY; }
  xmemcpy(copy, info->Data, info->DataLength);
  *type = info->Type;
  *size = info->DataLength;
  *data = copy;
  release(info);
  return ST_SUCCESS;
}
static NTSTATUS reg_write(HANDLE key, const WCHAR *value, ULONG type, const void *data, ULONG size) {
  UNICODE_STRING name;
  unicode_of(&name, value);
  return NtSetValueKey(key, &name, 0, type, (PVOID)data, size);
}
static NTSTATUS reg_read_dword(HANDLE key, const WCHAR *value, DWORD *out) {
  ULONG type, size;
  BYTE *data;
  NTSTATUS s = reg_read(key, value, &type, &data, &size);
  if (s < 0) return s;
  if (type != CFG_REG_DWORD || size != 4) { release(data); return ST_UNSUCCESSFUL; }
  xmemcpy(out, data, 4);
  release(data);
  return ST_SUCCESS;
}

/* The name of the index-th subkey (ST_NO_MORE_ENTRIES past the last) */
static NTSTATUS reg_subkey(HANDLE key, ULONG index, WCHAR name[CFG_NAME_MAX + 1]) {
  BYTE buffer[sizeof(TcosKeyBasic) + (CFG_NAME_MAX + 1) * 2];
  ULONG need = 0;
  NTSTATUS s = NtEnumerateKey(key, index, 0 /* KeyBasicInformation */, buffer, sizeof buffer, &need);
  if (s < 0 || s == ST_NO_MORE_ENTRIES) return s == ST_NO_MORE_ENTRIES ? ST_NO_MORE_ENTRIES : s;
  TcosKeyBasic *info = (TcosKeyBasic *)buffer;
  ULONG n = info->NameLength / 2;
  if (n > CFG_NAME_MAX) n = CFG_NAME_MAX;
  xmemcpy(name, info->Name, n * 2);
  name[n] = 0;
  return ST_SUCCESS;
}

/* Deletes a key and everything below it */
static NTSTATUS reg_delete_tree(const CfgPath *p) {
  HANDLE key;
  NTSTATUS s = reg_open(p, FALSE, &key);
  if (s < 0) return s;
  WCHAR child[CFG_NAME_MAX + 1];
  while (reg_subkey(key, 0, child) == ST_SUCCESS) {
    CfgPath below = *p;
    path_add(&below, child);
    s = reg_delete_tree(&below);
    if (s < 0) { NtClose(key); return s; }
  }
  s = NtDeleteKey(key);
  NtClose(key);
  return s;
}

/* ---------------------------------------------------------------------------------------------------------------- name lists */

/* A REG_MULTI_SZ list of names: each one ends with a zero, and an empty one ends the list */
typedef struct {
  WCHAR *text;
  ULONG chars;      /* characters used, the final zero included */
} CfgList;

static void list_free(CfgList *l) { release(l->text); l->text = 0; l->chars = 0; }
static ULONG list_count(const CfgList *l) {
  ULONG n = 0;
  for (const WCHAR *s = l->text; s && *s; s += (wide_size(s) / 2)) ++n;
  return n;
}
static const WCHAR *list_at(const CfgList *l, ULONG index) {
  for (const WCHAR *s = l->text; s && *s; s += (wide_size(s) / 2)) if (index-- == 0) return s;
  return 0;
}
static int list_find(const CfgList *l, const WCHAR *name) {
  int i = 0;
  for (const WCHAR *s = l->text; s && *s; s += (wide_size(s) / 2), ++i) if (wide_equal(s, name)) return i;
  return -1;
}
/* Reads a list value; a missing value is an empty list */
static NTSTATUS list_read(HANDLE key, const WCHAR *value, CfgList *out) {
  ULONG type, size;
  BYTE *data;
  out->text = 0;
  out->chars = 0;
  NTSTATUS s = reg_read(key, value, &type, &data, &size);
  if (s == ST_OBJECT_NAME_NOT_FOUND) return ST_SUCCESS;
  if (s < 0) return s;
  if (type != CFG_REG_MULTI_SZ && type != CFG_REG_SZ) { release(data); return ST_SUCCESS; }
  out->text = (WCHAR *)data;      /* (two zero characters follow the data: reg_read adds them) */
  /* the characters up to and with the empty name that ends the list */
  ULONG n = 0;
  while (out->text[n]) n += wide_size(out->text + n) / 2;
  out->chars = n + 1;
  return ST_SUCCESS;
}
static NTSTATUS list_write(HANDLE key, const WCHAR *value, const CfgList *l) {
  static const WCHAR empty[2] = {0, 0};
  if (!l->text || !l->text[0]) return reg_write(key, value, CFG_REG_MULTI_SZ, empty, 4);
  return reg_write(key, value, CFG_REG_MULTI_SZ, l->text, l->chars * 2);
}
/* Inserts a name at a position (CRYPT_PRIORITY_TOP 0 ... CRYPT_PRIORITY_BOTTOM past the end); a name already there moves */
static NTSTATUS list_insert(CfgList *l, const WCHAR *name, ULONG position) {
  const ULONG count = list_count(l), add = wide_size(name) / 2;
  const int at_now = list_find(l, name);
  WCHAR *text = alloc(((ULONG64)l->chars + add + 2) * 2);
  if (!text) return ST_NO_MEMORY;
  ULONG n = 0, kept = 0;
  const ULONG place = position > count - (at_now >= 0) ? count - (at_now >= 0) : position;
  for (ULONG i = 0; i < count; ++i) {
    if ((int)i == at_now) continue;
    if (kept == place) { xmemcpy(text + n, name, add * 2); n += add; }
    const WCHAR *s = list_at(l, i);
    const ULONG len = wide_size(s) / 2;
    xmemcpy(text + n, s, len * 2);
    n += len;
    ++kept;
  }
  if (kept == place) { xmemcpy(text + n, name, add * 2); n += add; }
  text[n++] = 0;
  list_free(l);
  l->text = text;
  l->chars = n;
  return ST_SUCCESS;
}
/* Takes a name out (FALSE if it is not there) */
static BOOL list_remove(CfgList *l, const WCHAR *name) {
  const int at = list_find(l, name);
  if (at < 0) return FALSE;
  const WCHAR *s = list_at(l, (ULONG)at);
  const ULONG len = wide_size(s) / 2, offset = (ULONG)(s - l->text);
  xmemcpy(l->text + offset, s + len, (l->chars - offset - len) * 2);
  l->chars -= len;
  return TRUE;
}

/* ---------------------------------------------------------------------------------------------------------------- the defaults */

/* The functions of each interface of the Default context: this bcrypt.dll's algorithms (BCryptEnumAlgorithms' table, by operation) */
static const WCHAR *const kCfgFunctions[7][16] = {
    {L"AES", L"RC4", L"DES", L"3DES", L"3DES_112", L"DESX", L"RC2", 0},
    {L"SHA256", L"SHA384", L"SHA512", L"SHA1", L"MD5", L"MD4", L"MD2", L"AES-CMAC", L"AES-GMAC", 0},
    {L"RSA", 0},
    {L"ECDH_P256", L"ECDH_P384", L"ECDH_P521", L"ECDH", L"DH", 0},
    {L"ECDSA_P256", L"ECDSA_P384", L"ECDSA_P521", L"ECDSA", L"RSA", L"DSA", 0},
    {L"RNG", 0},
    {L"PBKDF2", L"HKDF", L"SP800_108_CTR_HMAC", L"SP800_56A_CONCAT", L"CAPI_KDF", L"TLS1_1_KDF", L"TLS1_2_KDF", 0}};
/* The SSL context's cipher suites: those the OS's TLS has (src/Network/Tls/TlsKeys.cpp), in its order of preference */
static const WCHAR *const kCfgSuites[] = {L"TLS_AES_256_GCM_SHA384", L"TLS_AES_128_GCM_SHA256", L"TLS_CHACHA20_POLY1305_SHA256",
                                          L"TLS_ECDHE_ECDSA_WITH_AES_256_GCM_SHA384", L"TLS_ECDHE_ECDSA_WITH_AES_128_GCM_SHA256",
                                          L"TLS_ECDHE_RSA_WITH_AES_256_GCM_SHA384", L"TLS_ECDHE_RSA_WITH_AES_128_GCM_SHA256",
                                          L"TLS_ECDHE_ECDSA_WITH_CHACHA20_POLY1305_SHA256", L"TLS_ECDHE_RSA_WITH_CHACHA20_POLY1305_SHA256",
                                          L"TLS_ECDHE_ECDSA_WITH_AES_256_CBC_SHA384", L"TLS_ECDHE_ECDSA_WITH_AES_128_CBC_SHA256",
                                          L"TLS_ECDHE_RSA_WITH_AES_256_CBC_SHA384", L"TLS_ECDHE_RSA_WITH_AES_128_CBC_SHA256",
                                          L"TLS_ECDHE_ECDSA_WITH_AES_256_CBC_SHA", L"TLS_ECDHE_ECDSA_WITH_AES_128_CBC_SHA",
                                          L"TLS_ECDHE_RSA_WITH_AES_256_CBC_SHA", L"TLS_ECDHE_RSA_WITH_AES_128_CBC_SHA", 0};

static NTSTATUS list_of(const WCHAR *const *names, CfgList *out) {
  out->text = 0;
  out->chars = 0;
  for (ULONG i = 0; names[i]; ++i) {
    NTSTATUS s = list_insert(out, names[i], CRYPT_PRIORITY_BOTTOM);
    if (s < 0) { list_free(out); return s; }
  }
  return ST_SUCCESS;
}

/* Writes a provider's user-mode registration: its image and one interface with its functions */
static NTSTATUS seed_provider(const WCHAR *provider, const WCHAR *image, DWORD interface, const WCHAR *const *functions) {
  CfgPath p;
  path_root(&p, CFG_PROVIDERS);
  path_add(&p, provider);
  path_add(&p, L"UM");
  HANDLE um;
  NTSTATUS s = reg_open(&p, TRUE, &um);
  if (s < 0) return s;
  s = reg_write(um, L"Image", CFG_REG_SZ, image, wide_size(image));
  NtClose(um);
  if (s < 0) return s;
  path_hex(&p, interface);
  HANDLE key;
  s = reg_open(&p, TRUE, &key);
  if (s < 0) return s;
  CfgList l;
  s = list_of(functions, &l);
  if (s >= 0) s = list_write(key, L"Functions", &l);
  const DWORD flags = CRYPT_LOCAL;
  if (s >= 0) s = reg_write(key, L"Flags", CFG_REG_DWORD, &flags, 4);
  list_free(&l);
  NtClose(key);
  return s;
}

/* A context's interface with its functions, each of them with one provider */
static NTSTATUS seed_interface(const WCHAR *context, DWORD interface, const WCHAR *const *functions, const WCHAR *provider) {
  CfgPath p;
  path_root(&p, CFG_LOCAL);
  path_add(&p, context);
  path_hex(&p, interface);
  HANDLE key;
  NTSTATUS s = reg_open(&p, TRUE, &key);
  if (s < 0) return s;
  CfgList l;
  s = list_of(functions, &l);
  if (s >= 0) s = list_write(key, L"Functions", &l);
  list_free(&l);
  NtClose(key);
  const WCHAR *const one[2] = {provider, 0};
  for (ULONG i = 0; s >= 0 && functions[i]; ++i) {
    CfgPath f = p;
    path_add(&f, functions[i]);
    s = reg_open(&f, TRUE, &key);
    if (s < 0) break;
    s = list_of(one, &l);
    if (s >= 0) s = list_write(key, L"Providers", &l);
    list_free(&l);
    NtClose(key);
  }
  return s;
}

/* Makes the defaults the first time (Configuration\Local missing). Every call of the configuration functions begins here. */
static NTSTATUS config_ready(void) {
  CfgPath p;
  path_root(&p, CFG_LOCAL);
  HANDLE key;
  NTSTATUS s = reg_open(&p, FALSE, &key);
  if (s >= 0) { NtClose(key); return ST_SUCCESS; }
  if (s != ST_OBJECT_NAME_NOT_FOUND && s != ST_OBJECT_PATH_NOT_FOUND) return s;
  s = ST_SUCCESS;
  for (DWORD i = 0; i < 7 && s >= 0; ++i) {
    s = seed_provider(MS_PRIMITIVE_PROVIDER, L"bcrypt.dll", i + 1, kCfgFunctions[i]);
    if (s >= 0) s = seed_interface(L"Default", i + 1, kCfgFunctions[i], MS_PRIMITIVE_PROVIDER);
  }
  if (s >= 0) s = seed_provider(CFG_SSL_PROVIDER, L"secur32.dll", CFG_SCHANNEL_INTERFACE, kCfgSuites);
  if (s >= 0) s = seed_interface(L"SSL", CFG_SCHANNEL_INTERFACE, kCfgSuites, CFG_SSL_PROVIDER);
  /* Configuration\Local itself last: until it is there, the next call makes the defaults again */
  if (s >= 0) s = reg_open(&p, TRUE, &key);
  if (s >= 0) NtClose(key);
  return s;
}

/* ---------------------------------------------------------------------------------------------------------------- answers */

/* An answer is laid out twice: once to measure it (base 0), once to write it. */
typedef struct {
  BYTE *base;
  ULONG64 at;
} CfgOut;

static void *out_take(CfgOut *o, ULONG64 size, ULONG align) {
  o->at = (o->at + align - 1) & ~(ULONG64)(align - 1);
  void *p = o->base ? o->base + o->at : 0;
  o->at += size;
  return p;
}
static WCHAR *out_string(CfgOut *o, const WCHAR *s) {
  const DWORD size = wide_size(s);
  WCHAR *p = out_take(o, size, 2);
  if (p) xmemcpy(p, s, size);
  return p;
}
static void *out_bytes(CfgOut *o, const void *data, ULONG size) {
  void *p = out_take(o, size ? size : 1, 8);
  if (p && size) xmemcpy(p, data, size);
  return size ? p : 0;
}

typedef void (*CfgBuild)(CfgOut *o, void *context);

/* The answer convention of the configuration functions: *buffer NULL allocates it (BCryptFreeBuffer frees it); otherwise *size says how large it
 * is, STATUS_BUFFER_TOO_SMALL (and the size wanted) if too small. The size written is the answer's. */
static NTSTATUS deliver(CfgBuild build, void *context, ULONG *size, void **buffer) {
  CfgOut measure = {0, 0};
  build(&measure, context);
  if (measure.at > 0x7fffffff) return ST_NO_MEMORY;
  const ULONG need = (ULONG)(measure.at ? measure.at : 1);
  BYTE *target = *buffer;
  if (!target) {
    target = alloc(need);
    if (!target) return ST_NO_MEMORY;
  } else if (*size < need) {
    *size = need;
    return ST_BUFFER_TOO_SMALL;
  } else {
    xmemset(target, 0, need);
  }
  CfgOut write = {target, 0};
  build(&write, context);
  *buffer = target;
  *size = need;
  return ST_SUCCESS;
}

/* A list of names as { ULONG count; PWSTR *names; } with the names after it (CRYPT_CONTEXTS, CRYPT_CONTEXT_FUNCTIONS, CRYPT_PROVIDERS, ...) */
static void build_names(CfgOut *o, void *context) {
  const CfgList *l = context;
  const ULONG count = list_count(l);
  struct { ULONG count; PWSTR *names; } *head = out_take(o, sizeof *head, sizeof(void *));
  PWSTR *names = out_take(o, (ULONG64)count * sizeof(PWSTR), sizeof(void *));
  if (head) { head->count = count; head->names = count ? names : 0; }
  for (ULONG i = 0; i < count; ++i) {
    WCHAR *s = out_string(o, list_at(l, i));
    if (names) names[i] = s;
  }
}

/* The subkeys of a key as a list (an interface's 8 hex digits are not names: `skip_hex`) */
static NTSTATUS subkeys(const CfgPath *p, BOOL skip_hex, CfgList *out) {
  out->text = 0;
  out->chars = 0;
  HANDLE key;
  NTSTATUS s = reg_open(p, FALSE, &key);
  if (s < 0) return s;
  WCHAR name[CFG_NAME_MAX + 1];
  for (ULONG i = 0; s >= 0 && reg_subkey(key, i, name) == ST_SUCCESS; ++i) {
    if (skip_hex) {
      ULONG n = 0;
      BOOL hex = TRUE;
      for (; name[n]; ++n) hex &= (name[n] >= '0' && name[n] <= '9') || (name[n] >= 'A' && name[n] <= 'F') || (name[n] >= 'a' && name[n] <= 'f');
      if (hex && n == 8) continue;
    }
    s = list_insert(out, name, CRYPT_PRIORITY_BOTTOM);
  }
  NtClose(key);
  if (s < 0) list_free(out);
  return s;
}

/* ---------------------------------------------------------------------------------------------------------------- contexts */

static NTSTATUS check_table(ULONG table) {
  if (table == CRYPT_LOCAL) return ST_SUCCESS;
  if (table == CRYPT_DOMAIN) return ST_NOT_SUPPORTED;      /* (Group Policy's table: there is no domain) */
  return ST_INVALID_PARAMETER;
}

/* The key of a context, or of one of its interfaces (interface 0: none) or functions (function 0: none) */
static void context_path(CfgPath *p, const WCHAR *context, ULONG interface, const WCHAR *function) {
  path_root(p, CFG_LOCAL);
  path_add(p, context);
  if (interface) path_hex(p, interface);
  if (function) path_add(p, function);
}
static NTSTATUS open_context(const WCHAR *context, ULONG interface, const WCHAR *function, BOOL create_below, HANDLE *out) {
  CfgPath p;
  context_path(&p, context, 0, 0);
  HANDLE key;
  NTSTATUS s = reg_open(&p, FALSE, &key);      /* the context must be there */
  if (s < 0) return s == ST_OBJECT_NAME_NOT_FOUND || s == ST_OBJECT_PATH_NOT_FOUND ? ST_NOT_FOUND : s;
  if (!interface) { *out = key; return ST_SUCCESS; }
  NtClose(key);
  context_path(&p, context, interface, function);
  s = reg_open(&p, create_below, out);
  return s == ST_OBJECT_NAME_NOT_FOUND || s == ST_OBJECT_PATH_NOT_FOUND ? ST_NOT_FOUND : s;
}

EXPORT NTSTATUS WINAPI BCryptCreateContext(ULONG table, LPCWSTR context, PCRYPT_CONTEXT_CONFIG config) {
  NTSTATUS s = check_table(table);
  if (s < 0) return s;
  if (!valid_name(context)) return ST_INVALID_PARAMETER;
  if ((s = config_ready()) < 0) return s;
  HANDLE key;
  if (open_context(context, 0, 0, FALSE, &key) >= 0) { NtClose(key); return ST_OBJECT_NAME_COLLISION; }
  CfgPath p;
  context_path(&p, context, 0, 0);
  if ((s = reg_open(&p, TRUE, &key)) < 0) return s;
  const DWORD flags = config ? config->dwFlags : 0;
  s = reg_write(key, L"Flags", CFG_REG_DWORD, &flags, 4);
  NtClose(key);
  return s;
}

EXPORT NTSTATUS WINAPI BCryptDeleteContext(ULONG table, LPCWSTR context) {
  NTSTATUS s = check_table(table);
  if (s < 0) return s;
  if (!valid_name(context)) return ST_INVALID_PARAMETER;
  if ((s = config_ready()) < 0) return s;
  CfgPath p;
  context_path(&p, context, 0, 0);
  s = reg_delete_tree(&p);
  return s == ST_OBJECT_NAME_NOT_FOUND || s == ST_OBJECT_PATH_NOT_FOUND ? ST_NOT_FOUND : s;
}

EXPORT NTSTATUS WINAPI BCryptEnumContexts(ULONG table, ULONG *size, PCRYPT_CONTEXTS *buffer) {
  NTSTATUS s = check_table(table);
  if (s < 0) return s;
  if (!size || !buffer) return ST_INVALID_PARAMETER;
  if ((s = config_ready()) < 0) return s;
  CfgPath p;
  path_root(&p, CFG_LOCAL);
  CfgList l;
  if ((s = subkeys(&p, FALSE, &l)) < 0) return s;
  s = deliver(build_names, &l, size, (void **)buffer);
  list_free(&l);
  return s;
}

EXPORT NTSTATUS WINAPI BCryptConfigureContext(ULONG table, LPCWSTR context, PCRYPT_CONTEXT_CONFIG config) {
  NTSTATUS s = check_table(table);
  if (s < 0) return s;
  if (!valid_name(context) || !config) return ST_INVALID_PARAMETER;
  if ((s = config_ready()) < 0) return s;
  HANDLE key;
  if ((s = open_context(context, 0, 0, FALSE, &key)) < 0) return s;
  s = reg_write(key, L"Flags", CFG_REG_DWORD, &config->dwFlags, 4);
  NtClose(key);
  return s;
}

static void build_dword_pair(CfgOut *o, void *context) {
  const DWORD *v = context;
  DWORD *p = out_take(o, 8, 4);
  if (p) { p[0] = v[0]; p[1] = 0; }
}

EXPORT NTSTATUS WINAPI BCryptQueryContextConfiguration(ULONG table, LPCWSTR context, ULONG *size, PCRYPT_CONTEXT_CONFIG *buffer) {
  NTSTATUS s = check_table(table);
  if (s < 0) return s;
  if (!valid_name(context) || !size || !buffer) return ST_INVALID_PARAMETER;
  if ((s = config_ready()) < 0) return s;
  HANDLE key;
  if ((s = open_context(context, 0, 0, FALSE, &key)) < 0) return s;
  DWORD flags = 0;
  if (reg_read_dword(key, L"Flags", &flags) < 0) flags = 0;      /* (a context made without a configuration has none) */
  NtClose(key);
  return deliver(build_dword_pair, &flags, size, (void **)buffer);
}

/* ---------------------------------------------------------------------------------------------------------------- context functions */

static NTSTATUS check_function_args(ULONG table, LPCWSTR context, ULONG interface, LPCWSTR function) {
  NTSTATUS s = check_table(table);
  if (s < 0) return s;
  if (!valid_name(context) || !interface || (function && !valid_name(function))) return ST_INVALID_PARAMETER;
  return config_ready();
}

EXPORT NTSTATUS WINAPI BCryptAddContextFunction(ULONG table, LPCWSTR context, ULONG interface, LPCWSTR function, ULONG position) {
  NTSTATUS s = check_function_args(table, context, interface, function);
  if (s < 0) return s;
  if (!function) return ST_INVALID_PARAMETER;
  HANDLE key;
  if ((s = open_context(context, interface, 0, TRUE, &key)) < 0) return s;
  CfgList l;
  s = list_read(key, L"Functions", &l);
  if (s >= 0) s = list_insert(&l, function, position);
  if (s >= 0) s = list_write(key, L"Functions", &l);
  list_free(&l);
  NtClose(key);
  if (s < 0) return s;
  if ((s = open_context(context, interface, function, TRUE, &key)) < 0) return s;      /* (the function's own key, for its providers) */
  NtClose(key);
  return ST_SUCCESS;
}

EXPORT NTSTATUS WINAPI BCryptRemoveContextFunction(ULONG table, LPCWSTR context, ULONG interface, LPCWSTR function) {
  NTSTATUS s = check_function_args(table, context, interface, function);
  if (s < 0) return s;
  if (!function) return ST_INVALID_PARAMETER;
  HANDLE key;
  if ((s = open_context(context, interface, 0, FALSE, &key)) < 0) return s;
  CfgList l;
  s = list_read(key, L"Functions", &l);
  if (s >= 0 && !list_remove(&l, function)) s = ST_NOT_FOUND;
  if (s >= 0) s = list_write(key, L"Functions", &l);
  list_free(&l);
  NtClose(key);
  if (s < 0) return s;
  CfgPath p;
  context_path(&p, context, interface, function);
  NTSTATUS d = reg_delete_tree(&p);
  return d < 0 && d != ST_OBJECT_NAME_NOT_FOUND && d != ST_OBJECT_PATH_NOT_FOUND ? d : ST_SUCCESS;
}

/* The functions of a context's interface, in priority order (an interface it does not have: none) */
static NTSTATUS context_functions(LPCWSTR context, ULONG interface, CfgList *out) {
  out->text = 0;
  out->chars = 0;
  HANDLE key;
  NTSTATUS s = open_context(context, interface, 0, FALSE, &key);
  if (s == ST_NOT_FOUND) {
    HANDLE c;
    if ((s = open_context(context, 0, 0, FALSE, &c)) < 0) return s;      /* (no context at all) */
    NtClose(c);
    return ST_SUCCESS;
  }
  if (s < 0) return s;
  s = list_read(key, L"Functions", out);
  NtClose(key);
  return s;
}

EXPORT NTSTATUS WINAPI BCryptEnumContextFunctions(ULONG table, LPCWSTR context, ULONG interface, ULONG *size, PCRYPT_CONTEXT_FUNCTIONS *buffer) {
  NTSTATUS s = check_function_args(table, context, interface, 0);
  if (s < 0) return s;
  if (!size || !buffer) return ST_INVALID_PARAMETER;
  CfgList l;
  if ((s = context_functions(context, interface, &l)) < 0) return s;
  if (!list_count(&l)) { list_free(&l); return ST_NOT_FOUND; }
  s = deliver(build_names, &l, size, (void **)buffer);
  list_free(&l);
  return s;
}

/* A function of a context must be in its interface's list */
static NTSTATUS open_function(LPCWSTR context, ULONG interface, LPCWSTR function, HANDLE *out) {
  CfgList l;
  NTSTATUS s = context_functions(context, interface, &l);
  if (s < 0) return s;
  const BOOL there = list_find(&l, function) >= 0;
  list_free(&l);
  if (!there) return ST_NOT_FOUND;
  return open_context(context, interface, function, TRUE, out);
}

EXPORT NTSTATUS WINAPI BCryptConfigureContextFunction(ULONG table, LPCWSTR context, ULONG interface, LPCWSTR function, PCRYPT_CONTEXT_FUNCTION_CONFIG config) {
  NTSTATUS s = check_function_args(table, context, interface, function);
  if (s < 0) return s;
  if (!function || !config) return ST_INVALID_PARAMETER;
  HANDLE key;
  if ((s = open_function(context, interface, function, &key)) < 0) return s;
  s = reg_write(key, L"Flags", CFG_REG_DWORD, &config->dwFlags, 4);
  NtClose(key);
  return s;
}

EXPORT NTSTATUS WINAPI BCryptQueryContextFunctionConfiguration(ULONG table, LPCWSTR context, ULONG interface, LPCWSTR function, ULONG *size,
                                                              PCRYPT_CONTEXT_FUNCTION_CONFIG *buffer) {
  NTSTATUS s = check_function_args(table, context, interface, function);
  if (s < 0) return s;
  if (!function || !size || !buffer) return ST_INVALID_PARAMETER;
  HANDLE key;
  if ((s = open_function(context, interface, function, &key)) < 0) return s;
  DWORD flags = 0;
  if (reg_read_dword(key, L"Flags", &flags) < 0) flags = 0;
  NtClose(key);
  return deliver(build_dword_pair, &flags, size, (void **)buffer);
}

EXPORT NTSTATUS WINAPI BCryptAddContextFunctionProvider(ULONG table, LPCWSTR context, ULONG interface, LPCWSTR function, LPCWSTR provider, ULONG position) {
  NTSTATUS s = check_function_args(table, context, interface, function);
  if (s < 0) return s;
  if (!function || !valid_name(provider)) return ST_INVALID_PARAMETER;
  HANDLE key;
  if ((s = open_function(context, interface, function, &key)) < 0) return s;
  CfgList l;
  s = list_read(key, L"Providers", &l);
  if (s >= 0) s = list_insert(&l, provider, position);
  if (s >= 0) s = list_write(key, L"Providers", &l);
  list_free(&l);
  NtClose(key);
  return s;
}

EXPORT NTSTATUS WINAPI BCryptRemoveContextFunctionProvider(ULONG table, LPCWSTR context, ULONG interface, LPCWSTR function, LPCWSTR provider) {
  NTSTATUS s = check_function_args(table, context, interface, function);
  if (s < 0) return s;
  if (!function || !valid_name(provider)) return ST_INVALID_PARAMETER;
  HANDLE key;
  if ((s = open_function(context, interface, function, &key)) < 0) return s;
  CfgList l;
  s = list_read(key, L"Providers", &l);
  if (s >= 0 && !list_remove(&l, provider)) s = ST_NOT_FOUND;
  if (s >= 0) s = list_write(key, L"Providers", &l);
  list_free(&l);
  NtClose(key);
  return s;
}

EXPORT NTSTATUS WINAPI BCryptEnumContextFunctionProviders(ULONG table, LPCWSTR context, ULONG interface, LPCWSTR function, ULONG *size,
                                                         PCRYPT_CONTEXT_FUNCTION_PROVIDERS *buffer) {
  NTSTATUS s = check_function_args(table, context, interface, function);
  if (s < 0) return s;
  if (!function || !size || !buffer) return ST_INVALID_PARAMETER;
  HANDLE key;
  if ((s = open_function(context, interface, function, &key)) < 0) return s;
  CfgList l;
  s = list_read(key, L"Providers", &l);
  NtClose(key);
  if (s < 0) return s;
  if (!list_count(&l)) { list_free(&l); return ST_NOT_FOUND; }
  s = deliver(build_names, &l, size, (void **)buffer);
  list_free(&l);
  return s;
}

/* The properties of a context function: values below its Properties key */
EXPORT NTSTATUS WINAPI BCryptSetContextFunctionProperty(ULONG table, LPCWSTR context, ULONG interface, LPCWSTR function, LPCWSTR property, ULONG value_size,
                                                       PUCHAR value) {
  NTSTATUS s = check_function_args(table, context, interface, function);
  if (s < 0) return s;
  if (!function || !valid_name(property) || (value_size && !value)) return ST_INVALID_PARAMETER;
  HANDLE key;
  if ((s = open_function(context, interface, function, &key)) < 0) return s;
  NtClose(key);
  CfgPath p;
  context_path(&p, context, interface, function);
  path_add(&p, L"Properties");
  if ((s = reg_open(&p, TRUE, &key)) < 0) return s;
  if (value_size) {
    s = reg_write(key, property, CFG_REG_BINARY, value, value_size);
  } else {
    /* no value: the property is taken away */
    UNICODE_STRING name;
    unicode_of(&name, property);
    s = NtDeleteValueKey(key, &name);
    if (s == ST_OBJECT_NAME_NOT_FOUND) s = ST_SUCCESS;
  }
  NtClose(key);
  return s;
}

/* A value answered alone: its bytes (the size written is theirs) */
typedef struct { const BYTE *data; ULONG size; } CfgBytes;
static void build_bytes(CfgOut *o, void *context) {
  const CfgBytes *b = context;
  BYTE *p = out_take(o, b->size, 1);
  if (p) xmemcpy(p, b->data, b->size);
}

EXPORT NTSTATUS WINAPI BCryptQueryContextFunctionProperty(ULONG table, LPCWSTR context, ULONG interface, LPCWSTR function, LPCWSTR property, ULONG *size,
                                                         PUCHAR *buffer) {
  NTSTATUS s = check_function_args(table, context, interface, function);
  if (s < 0) return s;
  if (!function || !valid_name(property) || !size || !buffer) return ST_INVALID_PARAMETER;
  HANDLE key;
  if ((s = open_function(context, interface, function, &key)) < 0) return s;
  NtClose(key);
  CfgPath p;
  context_path(&p, context, interface, function);
  path_add(&p, L"Properties");
  if ((s = reg_open(&p, FALSE, &key)) < 0) return ST_NOT_FOUND;
  ULONG type, value_size;
  BYTE *data;
  s = reg_read(key, property, &type, &data, &value_size);
  NtClose(key);
  if (s < 0) return s == ST_OBJECT_NAME_NOT_FOUND ? ST_NOT_FOUND : s;
  CfgBytes b = {data, value_size};
  s = deliver(build_bytes, &b, size, (void **)buffer);
  release(data);
  return s;
}

/* ---------------------------------------------------------------------------------------------------------------- providers */

static void provider_path(CfgPath *p, const WCHAR *provider) {
  path_root(p, CFG_PROVIDERS);
  path_add(p, provider);
}

/* Writes one image's registration (UM or KM) */
static NTSTATUS write_image(const WCHAR *provider, const WCHAR *mode, const CRYPT_IMAGE_REG *image) {
  CfgPath p;
  provider_path(&p, provider);
  path_add(&p, mode);
  HANDLE key;
  NTSTATUS s = reg_open(&p, TRUE, &key);
  if (s < 0) return s;
  s = image->pszImage ? reg_write(key, L"Image", CFG_REG_SZ, image->pszImage, wide_size(image->pszImage)) : ST_SUCCESS;
  NtClose(key);
  for (ULONG i = 0; s >= 0 && i < image->cInterfaces; ++i) {
    const CRYPT_INTERFACE_REG *r = image->rgpInterfaces[i];
    CfgPath ip = p;
    path_hex(&ip, r->dwInterface);
    if ((s = reg_open(&ip, TRUE, &key)) < 0) break;
    CfgList l = {0, 0};
    for (ULONG f = 0; s >= 0 && f < r->cFunctions; ++f) s = valid_name(r->rgpszFunctions[f]) ? list_insert(&l, r->rgpszFunctions[f], CRYPT_PRIORITY_BOTTOM) : ST_INVALID_PARAMETER;
    if (s >= 0) s = list_write(key, L"Functions", &l);
    if (s >= 0) s = reg_write(key, L"Flags", CFG_REG_DWORD, &r->dwFlags, 4);
    list_free(&l);
    NtClose(key);
  }
  return s;
}

static BOOL valid_image(const CRYPT_IMAGE_REG *image) {
  if (!image) return TRUE;
  if (image->cInterfaces && !image->rgpInterfaces) return FALSE;
  for (ULONG i = 0; i < image->cInterfaces; ++i) {
    const CRYPT_INTERFACE_REG *r = image->rgpInterfaces[i];
    if (!r || !r->dwInterface || (r->cFunctions && !r->rgpszFunctions)) return FALSE;
  }
  return TRUE;
}

EXPORT NTSTATUS WINAPI BCryptRegisterProvider(LPCWSTR provider, ULONG flags, PCRYPT_PROVIDER_REG registration) {
  if (!valid_name(provider) || !registration || (flags & ~(ULONG)CRYPT_OVERWRITE)) return ST_INVALID_PARAMETER;
  if ((registration->cAliases && !registration->rgpszAliases) || !valid_image(registration->pUM) || !valid_image(registration->pKM)) return ST_INVALID_PARAMETER;
  NTSTATUS s = config_ready();
  if (s < 0) return s;
  CfgPath p;
  provider_path(&p, provider);
  HANDLE key;
  if (reg_open(&p, FALSE, &key) >= 0) {
    NtClose(key);
    if (!(flags & CRYPT_OVERWRITE)) return ST_OBJECT_NAME_COLLISION;
    if ((s = reg_delete_tree(&p)) < 0) return s;
  }
  if ((s = reg_open(&p, TRUE, &key)) < 0) return s;
  CfgList aliases = {0, 0};
  for (ULONG i = 0; s >= 0 && i < registration->cAliases; ++i)
    s = valid_name(registration->rgpszAliases[i]) ? list_insert(&aliases, registration->rgpszAliases[i], CRYPT_PRIORITY_BOTTOM) : ST_INVALID_PARAMETER;
  if (s >= 0 && registration->cAliases) s = list_write(key, L"Aliases", &aliases);
  list_free(&aliases);
  NtClose(key);
  if (s >= 0 && registration->pUM) s = write_image(provider, L"UM", registration->pUM);
  if (s >= 0 && registration->pKM) s = write_image(provider, L"KM", registration->pKM);
  if (s < 0) reg_delete_tree(&p);      /* (no half registration is left) */
  return s;
}

EXPORT NTSTATUS WINAPI BCryptUnregisterProvider(LPCWSTR provider) {
  if (!valid_name(provider)) return ST_INVALID_PARAMETER;
  NTSTATUS s = config_ready();
  if (s < 0) return s;
  CfgPath p;
  provider_path(&p, provider);
  s = reg_delete_tree(&p);
  return s == ST_OBJECT_NAME_NOT_FOUND || s == ST_OBJECT_PATH_NOT_FOUND ? ST_NOT_FOUND : s;
}

EXPORT NTSTATUS WINAPI BCryptEnumRegisteredProviders(ULONG *size, PCRYPT_PROVIDERS *buffer) {
  if (!size || !buffer) return ST_INVALID_PARAMETER;
  NTSTATUS s = config_ready();
  if (s < 0) return s;
  CfgPath p;
  path_root(&p, CFG_PROVIDERS);
  CfgList l;
  if ((s = subkeys(&p, FALSE, &l)) < 0) return s;
  s = deliver(build_names, &l, size, (void **)buffer);
  list_free(&l);
  return s;
}

/* One image of a provider as read from the registry: its file and the interfaces with their functions */
typedef struct {
  BOOL present;
  WCHAR image[CFG_NAME_MAX + 1];
  ULONG count;
  DWORD interfaces[16];
  DWORD flags[16];
  CfgList functions[16];
} CfgImage;

static void image_free(CfgImage *m) { for (ULONG i = 0; i < m->count; ++i) list_free(&m->functions[i]); m->count = 0; }

/* Reads a provider's UM or KM image; `interface` 0 keeps every interface, another value only that one */
static NTSTATUS read_image(const WCHAR *provider, const WCHAR *mode, DWORD interface, CfgImage *out) {
  xmemset(out, 0, sizeof *out);
  CfgPath p;
  provider_path(&p, provider);
  path_add(&p, mode);
  HANDLE key;
  if (reg_open(&p, FALSE, &key) < 0) return ST_SUCCESS;      /* (no such image) */
  out->present = TRUE;
  ULONG type, size;
  BYTE *data;
  if (reg_read(key, L"Image", &type, &data, &size) >= 0) {
    if (type == CFG_REG_SZ) {
      ULONG n = 0;
      const WCHAR *w = (const WCHAR *)data;
      while (n < CFG_NAME_MAX && n < size / 2 && w[n]) { out->image[n] = w[n]; ++n; }
      out->image[n] = 0;
    }
    release(data);
  }
  WCHAR name[CFG_NAME_MAX + 1];
  NTSTATUS s = ST_SUCCESS;
  for (ULONG i = 0; s >= 0 && out->count < 16 && reg_subkey(key, i, name) == ST_SUCCESS; ++i) {
    DWORD v = 0;
    ULONG n = 0;
    BOOL hex = TRUE;
    for (; name[n]; ++n) {
      const WCHAR c = name[n];
      const DWORD d = c >= '0' && c <= '9' ? (DWORD)(c - '0') : c >= 'A' && c <= 'F' ? (DWORD)(c - 'A' + 10) : c >= 'a' && c <= 'f' ? (DWORD)(c - 'a' + 10) : 16;
      hex &= d < 16;
      v = (v << 4) | (d & 15);
    }
    if (!hex || n != 8 || (interface && v != interface)) continue;
    CfgPath ip = p;
    path_add(&ip, name);
    HANDLE ik;
    if (reg_open(&ip, FALSE, &ik) < 0) continue;
    out->interfaces[out->count] = v;
    if (reg_read_dword(ik, L"Flags", &out->flags[out->count]) < 0) out->flags[out->count] = 0;
    s = list_read(ik, L"Functions", &out->functions[out->count]);
    NtClose(ik);
    if (s >= 0) ++out->count;
  }
  NtClose(key);
  if (s < 0) image_free(out);
  return s;
}

/* A CRYPT_PROVIDER_REG laid out from the registry */
typedef struct {
  CfgList aliases;
  CfgImage um, km;
  BOOL want_um, want_km;
} CfgRegistration;

static CRYPT_IMAGE_REG *build_image(CfgOut *o, const CfgImage *m) {
  CRYPT_IMAGE_REG *image = out_take(o, sizeof *image, sizeof(void *));
  PCRYPT_INTERFACE_REG *list = out_take(o, (ULONG64)m->count * sizeof(void *), sizeof(void *));
  if (image) {
    image->cInterfaces = m->count;
    image->rgpInterfaces = m->count ? list : 0;
  }
  WCHAR *file = out_string(o, m->image);
  if (image) image->pszImage = file;
  for (ULONG i = 0; i < m->count; ++i) {
    CRYPT_INTERFACE_REG *r = out_take(o, sizeof *r, sizeof(void *));
    const ULONG n = list_count(&m->functions[i]);
    PWSTR *names = out_take(o, (ULONG64)n * sizeof(void *), sizeof(void *));
    if (r) {
      r->dwInterface = m->interfaces[i];
      r->dwFlags = m->flags[i];
      r->cFunctions = n;
      r->rgpszFunctions = n ? names : 0;
      list[i] = r;
    }
    for (ULONG f = 0; f < n; ++f) {
      WCHAR *s = out_string(o, list_at(&m->functions[i], f));
      if (names) names[f] = s;
    }
  }
  return image;
}
static void build_registration(CfgOut *o, void *context) {
  const CfgRegistration *r = context;
  CRYPT_PROVIDER_REG *reg = out_take(o, sizeof *reg, sizeof(void *));
  const ULONG aliases = list_count(&r->aliases);
  PWSTR *names = out_take(o, (ULONG64)aliases * sizeof(void *), sizeof(void *));
  if (reg) {
    reg->cAliases = aliases;
    reg->rgpszAliases = aliases ? names : 0;
  }
  for (ULONG i = 0; i < aliases; ++i) {
    WCHAR *s = out_string(o, list_at(&r->aliases, i));
    if (names) names[i] = s;
  }
  CRYPT_IMAGE_REG *um = r->want_um && r->um.present ? build_image(o, &r->um) : 0;
  CRYPT_IMAGE_REG *km = r->want_km && r->km.present ? build_image(o, &r->km) : 0;
  if (reg) { reg->pUM = um; reg->pKM = km; }
}

EXPORT NTSTATUS WINAPI BCryptQueryProviderRegistration(LPCWSTR provider, ULONG mode, ULONG interface, ULONG *size, PCRYPT_PROVIDER_REG *buffer) {
  if (!valid_name(provider) || !size || !buffer || mode < CRYPT_UM || mode > CRYPT_ANY) return ST_INVALID_PARAMETER;
  NTSTATUS s = config_ready();
  if (s < 0) return s;
  CfgPath p;
  provider_path(&p, provider);
  HANDLE key;
  if ((s = reg_open(&p, FALSE, &key)) < 0) return ST_NOT_FOUND;
  CfgRegistration r;
  xmemset(&r, 0, sizeof r);
  s = list_read(key, L"Aliases", &r.aliases);
  NtClose(key);
  r.want_um = mode == CRYPT_UM || mode == CRYPT_MM || mode == CRYPT_ANY;
  r.want_km = mode == CRYPT_KM || mode == CRYPT_MM || mode == CRYPT_ANY;
  if (s >= 0 && r.want_um) s = read_image(provider, L"UM", interface, &r.um);
  if (s >= 0 && r.want_km) s = read_image(provider, L"KM", interface, &r.km);
  /* an interface asked for that no image has: not found */
  if (s >= 0 && interface && !r.um.count && !r.km.count) s = ST_NOT_FOUND;
  if (s >= 0) s = deliver(build_registration, &r, size, (void **)buffer);
  list_free(&r.aliases);
  image_free(&r.um);
  image_free(&r.km);
  return s;
}

/* Whether a registered provider's user-mode image implements a function of an interface (interface 0: of any) */
static BOOL provider_implements(const WCHAR *provider, DWORD interface, const WCHAR *function, WCHAR image[CFG_NAME_MAX + 1]) {
  CfgImage m;
  if (read_image(provider, L"UM", interface, &m) < 0) return FALSE;
  BOOL found = FALSE;
  for (ULONG i = 0; i < m.count && !found; ++i) found = list_find(&m.functions[i], function) >= 0;
  if (found && image) xmemcpy(image, m.image, sizeof m.image);
  image_free(&m);
  return found;
}

static void build_provider_names(CfgOut *o, void *context) {
  const CfgList *l = context;
  const ULONG count = list_count(l);
  BCRYPT_PROVIDER_NAME *names = out_take(o, (ULONG64)(count ? count : 1) * sizeof *names, sizeof(void *));
  for (ULONG i = 0; i < count; ++i) {
    WCHAR *s = out_string(o, list_at(l, i));
    if (names) names[i].pszProviderName = s;
  }
}

EXPORT NTSTATUS WINAPI BCryptEnumProviders(LPCWSTR algorithm, ULONG *count, BCRYPT_PROVIDER_NAME **list, ULONG flags) {
  if (!algorithm || !count || !list || flags) return ST_INVALID_PARAMETER;
  NTSTATUS s = config_ready();
  if (s < 0) return s;
  CfgPath p;
  path_root(&p, CFG_PROVIDERS);
  CfgList providers, found = {0, 0};
  if ((s = subkeys(&p, FALSE, &providers)) < 0) return s;
  for (ULONG i = 0; s >= 0 && i < list_count(&providers); ++i)
    if (provider_implements(list_at(&providers, i), 0, algorithm, 0)) s = list_insert(&found, list_at(&providers, i), CRYPT_PRIORITY_BOTTOM);
  list_free(&providers);
  const ULONG n = list_count(&found);
  if (s >= 0 && !n) s = ST_NOT_FOUND;
  if (s >= 0) {
    ULONG size = 0;
    *list = 0;
    s = deliver(build_provider_names, &found, &size, (void **)list);
    if (s >= 0) *count = n;
  }
  list_free(&found);
  return s;
}

/* ---------------------------------------------------------------------------------------------------------------- resolving */

/* One provider a context function resolves to */
typedef struct {
  DWORD interface;
  WCHAR function[CFG_NAME_MAX + 1];
  WCHAR provider[CFG_NAME_MAX + 1];
  WCHAR image[CFG_NAME_MAX + 1];
  BOOL has_image;
  ULONG properties;
  WCHAR (*property_names)[CFG_NAME_MAX + 1];
  BYTE **property_values;
  ULONG *property_sizes;
} CfgRef;
typedef struct {
  CfgRef *refs;
  ULONG count, capacity;
  ULONG mode;
} CfgRefs;

static void refs_free(CfgRefs *r) {
  for (ULONG i = 0; i < r->count; ++i) {
    for (ULONG p = 0; p < r->refs[i].properties; ++p) release(r->refs[i].property_values[p]);
    release(r->refs[i].property_names);
    release(r->refs[i].property_values);
    release(r->refs[i].property_sizes);
  }
  release(r->refs);
  xmemset(r, 0, sizeof *r);
}

/* The properties of a context function, read into a reference */
static NTSTATUS read_properties(const WCHAR *context, DWORD interface, const WCHAR *function, CfgRef *ref) {
  CfgPath p;
  context_path(&p, context, interface, function);
  path_add(&p, L"Properties");
  HANDLE key;
  if (reg_open(&p, FALSE, &key) < 0) return ST_SUCCESS;
  /* values are enumerated with NtEnumerateValueKey's basic information */
  ULONG capacity = 0;
  NTSTATUS s = ST_SUCCESS;
  for (ULONG i = 0;; ++i) {
    BYTE buffer[sizeof(ULONG) * 3 + (CFG_NAME_MAX + 1) * 2];
    ULONG need = 0;
    NTSTATUS e = NtEnumerateValueKey(key, i, 0 /* KeyValueBasicInformation */, buffer, sizeof buffer, &need);
    if (e < 0 || e == ST_NO_MORE_ENTRIES) break;
    const ULONG name_bytes = ((ULONG *)buffer)[2];
    WCHAR name[CFG_NAME_MAX + 1];
    const ULONG n = name_bytes / 2 > CFG_NAME_MAX ? CFG_NAME_MAX : name_bytes / 2;
    xmemcpy(name, buffer + 12, n * 2);
    name[n] = 0;
    ULONG type, size;
    BYTE *data;
    if (reg_read(key, name, &type, &data, &size) < 0) continue;
    if (ref->properties == capacity) {
      const ULONG grown = capacity ? capacity * 2 : 4;
      WCHAR (*names)[CFG_NAME_MAX + 1] = alloc((ULONG64)grown * sizeof *names);
      BYTE **values = alloc((ULONG64)grown * sizeof *values);
      ULONG *sizes = alloc((ULONG64)grown * sizeof *sizes);
      if (!names || !values || !sizes) { release(names); release(values); release(sizes); release(data); s = ST_NO_MEMORY; break; }
      if (capacity) {
        xmemcpy(names, ref->property_names, (ULONG64)capacity * sizeof *names);
        xmemcpy(values, ref->property_values, (ULONG64)capacity * sizeof *values);
        xmemcpy(sizes, ref->property_sizes, (ULONG64)capacity * sizeof *sizes);
      }
      release(ref->property_names);
      release(ref->property_values);
      release(ref->property_sizes);
      ref->property_names = names;
      ref->property_values = values;
      ref->property_sizes = sizes;
      capacity = grown;
    }
    xmemcpy(ref->property_names[ref->properties], name, sizeof name);
    ref->property_values[ref->properties] = data;
    ref->property_sizes[ref->properties] = size;
    ++ref->properties;
  }
  NtClose(key);
  return s;
}

static NTSTATUS refs_add(CfgRefs *r, const WCHAR *context, DWORD interface, const WCHAR *function, const WCHAR *provider, const WCHAR *image) {
  if (r->count == r->capacity) {
    const ULONG grown = r->capacity ? r->capacity * 2 : 8;
    CfgRef *refs = alloc((ULONG64)grown * sizeof *refs);
    if (!refs) return ST_NO_MEMORY;
    if (r->count) xmemcpy(refs, r->refs, (ULONG64)r->count * sizeof *refs);
    release(r->refs);
    r->refs = refs;
    r->capacity = grown;
  }
  CfgRef *ref = &r->refs[r->count];
  xmemset(ref, 0, sizeof *ref);
  ref->interface = interface;
  xmemcpy(ref->function, function, wide_size(function));
  xmemcpy(ref->provider, provider, wide_size(provider));
  ref->has_image = image != 0;
  if (image) xmemcpy(ref->image, image, wide_size(image));
  ++r->count;
  return read_properties(context, interface, function, ref);
}

static void build_refs(CfgOut *o, void *context) {
  const CfgRefs *r = context;
  CRYPT_PROVIDER_REFS *head = out_take(o, sizeof *head, sizeof(void *));
  PCRYPT_PROVIDER_REF *list = out_take(o, (ULONG64)r->count * sizeof(void *), sizeof(void *));
  if (head) { head->cProviders = r->count; head->rgpProviders = r->count ? list : 0; }
  for (ULONG i = 0; i < r->count; ++i) {
    const CfgRef *ref = &r->refs[i];
    CRYPT_PROVIDER_REF *out = out_take(o, sizeof *out, sizeof(void *));
    PCRYPT_PROPERTY_REF *props = out_take(o, (ULONG64)ref->properties * sizeof(void *), sizeof(void *));
    WCHAR *function = out_string(o, ref->function), *provider = out_string(o, ref->provider);
    if (out) {
      out->dwInterface = ref->interface;
      out->pszFunction = function;
      out->pszProvider = provider;
      out->cProperties = ref->properties;
      out->rgpProperties = ref->properties ? props : 0;
      out->pUM = 0;
      out->pKM = 0;
      list[i] = out;
    }
    for (ULONG p = 0; p < ref->properties; ++p) {
      CRYPT_PROPERTY_REF *prop = out_take(o, sizeof *prop, sizeof(void *));
      WCHAR *name = out_string(o, ref->property_names[p]);
      BYTE *value = out_bytes(o, ref->property_values[p], ref->property_sizes[p]);
      if (prop) {
        prop->pszProperty = name;
        prop->cbValue = ref->property_sizes[p];
        prop->pbValue = value;
        props[p] = prop;
      }
    }
    if (ref->has_image && (r->mode == CRYPT_UM || r->mode == CRYPT_MM || r->mode == CRYPT_ANY)) {
      CRYPT_IMAGE_REF *image = out_take(o, sizeof *image, sizeof(void *));
      WCHAR *file = out_string(o, ref->image);
      if (image) { image->pszImage = file; image->dwFlags = 0; }
      if (out) out->pUM = image;
    }
  }
}

/* BCryptResolveProviders: the providers of a context's functions, in priority order. A function's providers are those configured for it in the context,
 * or, when it has none, the registered providers that implement it; a provider that is not registered (or whose image cannot run in the mode asked
 * for: there are no kernel-mode images) is left out. Without CRYPT_ALL_FUNCTIONS only the first function that has a provider is answered, without
 * CRYPT_ALL_PROVIDERS only the first provider of each. */
EXPORT NTSTATUS WINAPI BCryptResolveProviders(LPCWSTR context, ULONG interface, LPCWSTR function, LPCWSTR provider, ULONG mode, ULONG flags, ULONG *size,
                                             PCRYPT_PROVIDER_REFS *buffer) {
  if (!size || !buffer || mode < CRYPT_UM || mode > CRYPT_ANY || (flags & ~(ULONG)(CRYPT_ALL_FUNCTIONS | CRYPT_ALL_PROVIDERS))) return ST_INVALID_PARAMETER;
  if ((context && !valid_name(context)) || (function && !valid_name(function)) || (provider && !valid_name(provider))) return ST_INVALID_PARAMETER;
  NTSTATUS s = config_ready();
  if (s < 0) return s;
  if (!context) context = L"Default";
  CfgRefs refs;
  xmemset(&refs, 0, sizeof refs);
  refs.mode = mode;
  CfgPath p;
  path_root(&p, CFG_PROVIDERS);
  CfgList registered;
  if ((s = subkeys(&p, FALSE, &registered)) < 0) return s;
  /* the interfaces to look at: one, or every one the context has */
  DWORD interfaces[16];
  ULONG interface_count = 0;
  if (interface) {
    interfaces[interface_count++] = interface;
  } else {
    static const DWORD kAll[] = {1, 2, 3, 4, 5, 6, 7, CFG_SCHANNEL_INTERFACE, CFG_SCHANNEL_SIGNATURE_INTERFACE, CFG_KEY_PROTECTION_INTERFACE};
    for (ULONG i = 0; i < sizeof kAll / sizeof kAll[0]; ++i) interfaces[interface_count++] = kAll[i];
  }
  BOOL done = FALSE;
  for (ULONG n = 0; s >= 0 && n < interface_count && !done; ++n) {
    CfgList functions;
    s = context_functions(context, interfaces[n], &functions);
    for (ULONG f = 0; s >= 0 && f < list_count(&functions) && !done; ++f) {
      const WCHAR *fn = list_at(&functions, f);
      if (function && !wide_equal(fn, function)) continue;
      CfgList configured = {0, 0};
      HANDLE key;
      if (open_context(context, interfaces[n], fn, FALSE, &key) >= 0) {
        s = list_read(key, L"Providers", &configured);
        NtClose(key);
      }
      const CfgList *candidates = list_count(&configured) ? &configured : &registered;
      BOOL any = FALSE;
      for (ULONG c = 0; s >= 0 && c < list_count(candidates); ++c) {
        const WCHAR *name = list_at(candidates, c);
        if (provider && !wide_equal(name, provider)) continue;
        if (list_find(&registered, name) < 0) continue;
        WCHAR image[CFG_NAME_MAX + 1];
        if (!provider_implements(name, interfaces[n], fn, image)) continue;
        if (mode == CRYPT_KM) continue;      /* (no kernel-mode images) */
        s = refs_add(&refs, context, interfaces[n], fn, name, image);
        any = TRUE;
        if (!(flags & CRYPT_ALL_PROVIDERS)) break;
      }
      list_free(&configured);
      if (any && !(flags & CRYPT_ALL_FUNCTIONS)) done = TRUE;
    }
    list_free(&functions);
  }
  list_free(&registered);
  if (s >= 0 && !refs.count) s = ST_NOT_FOUND;
  if (s >= 0) s = deliver(build_refs, &refs, size, (void **)buffer);
  refs_free(&refs);
  return s;
}

/* ---------------------------------------------------------------------------------------------------------------- change notification */

/* A registration: the caller's event, set whenever the configuration or the provider registrations change. A thread waits for the registry's own
 * notifications on the two keys and arms them again after each one. */
typedef struct CfgWatch {
  struct CfgWatch *next;
  HANDLE event, stop, thread;
  HANDLE keys[2], fired[2];
  IO_STATUS_BLOCK io[2];
} CfgWatch;
static CfgWatch *g_watches;
static SRWLOCK g_watch_lock = SRWLOCK_INIT;

static NTSTATUS watch_arm(CfgWatch *w, int i) {
  return NtNotifyChangeKey(w->keys[i], w->fired[i], 0, 0, &w->io[i], 0x1 | 0x4 /* REG_NOTIFY_CHANGE_NAME | LAST_SET */, TRUE, 0, 0, TRUE);
}

static DWORD WINAPI watch_thread(void *parameter) {
  CfgWatch *w = parameter;
  HANDLE wait[3] = {w->stop, w->fired[0], w->fired[1]};
  for (;;) {
    const DWORD r = WaitForMultipleObjects(3, wait, FALSE, INFINITE);
    if (r == WAIT_OBJECT_0 || r >= WAIT_OBJECT_0 + 3) return 0;
    SetEvent(w->event);
    const int i = (int)(r - WAIT_OBJECT_0 - 1);
    if (watch_arm(w, i) < 0) return 0;
  }
}

static void watch_free(CfgWatch *w) {
  if (w->thread) {
    SetEvent(w->stop);
    WaitForSingleObject(w->thread, INFINITE);
    CloseHandle(w->thread);
  }
  for (int i = 0; i < 2; ++i) {
    if (w->keys[i]) NtClose(w->keys[i]);      /* (closing the key ends its notification) */
    if (w->fired[i]) CloseHandle(w->fired[i]);
  }
  if (w->stop) CloseHandle(w->stop);
  release(w);
}

EXPORT NTSTATUS WINAPI BCryptRegisterConfigChangeNotify(HANDLE *event) {
  if (!event) return ST_INVALID_PARAMETER;
  NTSTATUS s = config_ready();
  if (s < 0) return s;
  CfgWatch *w = alloc(sizeof *w);
  if (!w) return ST_NO_MEMORY;
  static const WCHAR *const kWatched[2] = {L"Configuration", CFG_PROVIDERS};
  for (int i = 0; i < 2 && s >= 0; ++i) {
    CfgPath p;
    path_root(&p, kWatched[i]);
    s = reg_open(&p, TRUE, &w->keys[i]);
    if (s < 0) { w->keys[i] = 0; break; }
    w->fired[i] = CreateEventW(0, FALSE, FALSE, 0);
    if (!w->fired[i]) { s = ST_NO_MEMORY; break; }
    s = watch_arm(w, i);
    if (s == ST_PENDING_) s = ST_SUCCESS;
  }
  if (s >= 0) {
    w->event = CreateEventW(0, FALSE, FALSE, 0);      /* (auto-reset: each wait sees the next change) */
    w->stop = CreateEventW(0, TRUE, FALSE, 0);
    if (!w->event || !w->stop) s = ST_NO_MEMORY;
  }
  if (s >= 0) {
    w->thread = CreateThread(0, 0, watch_thread, w, 0, 0);
    if (!w->thread) s = ST_NO_MEMORY;
  }
  if (s < 0) {
    if (w->event) CloseHandle(w->event);
    watch_free(w);
    return s;
  }
  AcquireSRWLockExclusive(&g_watch_lock);
  w->next = g_watches;
  g_watches = w;
  ReleaseSRWLockExclusive(&g_watch_lock);
  *event = w->event;
  return ST_SUCCESS;
}

EXPORT NTSTATUS WINAPI BCryptUnregisterConfigChangeNotify(HANDLE event) {
  if (!event) return ST_INVALID_PARAMETER;
  AcquireSRWLockExclusive(&g_watch_lock);
  CfgWatch **at = &g_watches;
  while (*at && (*at)->event != event) at = &(*at)->next;
  CfgWatch *w = *at;
  if (w) *at = w->next;
  ReleaseSRWLockExclusive(&g_watch_lock);
  if (!w) return ST_INVALID_HANDLE;
  watch_free(w);
  CloseHandle(event);
  return ST_SUCCESS;
}

/* The FIPS policy, where Windows keeps it: HKLM\SYSTEM\CurrentControlSet\Control\Lsa\FIPSAlgorithmPolicy, Enabled (Vista and later), or the older
 * Lsa value FIPSAlgorithmPolicy. Not set is not enabled. */
EXPORT NTSTATUS WINAPI BCryptGetFipsAlgorithmMode(BOOLEAN *enabled) {
  if (!enabled) return ST_INVALID_PARAMETER;
  *enabled = FALSE;
  static const WCHAR *const keys[2] = {L"\\Registry\\Machine\\SYSTEM\\CurrentControlSet\\Control\\Lsa\\FIPSAlgorithmPolicy",
                                       L"\\Registry\\Machine\\SYSTEM\\CurrentControlSet\\Control\\Lsa"};
  static const WCHAR *const values[2] = {L"Enabled", L"FIPSAlgorithmPolicy"};
  for (int i = 0; i < 2; ++i) {
    UNICODE_STRING name;
    unicode_of(&name, keys[i]);
    OBJECT_ATTRIBUTES attributes;
    xmemset(&attributes, 0, sizeof attributes);
    attributes.Length = sizeof attributes;
    attributes.ObjectName = &name;
    attributes.Attributes = OBJ_CASE_INSENSITIVE;
    HANDLE key;
    if (NtOpenKey(&key, CFG_KEY_READ, &attributes) < 0) continue;
    DWORD value = 0;
    NTSTATUS s = reg_read_dword(key, values[i], &value);
    NtClose(key);
    if (s >= 0) { *enabled = value != 0; break; }
  }
  return ST_SUCCESS;
}
