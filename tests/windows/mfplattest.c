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

/* Media Foundation's platform (mfplat.dll) on the real kernel: the platform's lifetime, attribute stores and their blobs, media types and the conversions
 * to and from the older format structures, memory, 2D and Direct3D 11 buffers, samples and the video sample allocator, collections, events and event
 * queues, asynchronous results, the work queues (their threads, scheduled, waiting and periodic items, serial queues, the class scheduler), the DXGI
 * device manager, and the registry of transforms. The values expected are the ones Windows documents (and Wine's tests of Windows confirm).
 * Built for both widths; ends with exit code 42 if every check passed. tests/mfplat_qemu.sh builds and runs it.
 *   x86_64-w64-mingw32-gcc -O1 -o mfplattest.exe tests/windows/mfplattest.c -lmfplat -lmfuuid -ld3d11 -lole32 -luuid -ldxguid -lstrmiids */
#define COBJMACROS
#define INITGUID
#include <windows.h>
#include <stdio.h>
#include <string.h>
#include <wchar.h>
#include <objbase.h>
#include <propidl.h>
#include <mmreg.h>
#include <d3d9.h>
#include <d3d11.h>
#include <strmif.h>
#include <amvideo.h>
#include <dvdmedia.h>
#include <uuids.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfobjects.h>
#include <mftransform.h>
#include <mferror.h>
#include <evr.h>

/* (not declared by this mingw-w64's headers) */
HRESULT WINAPI MFCreateTrackedSample(IMFTrackedSample **sample);
HRESULT WINAPI MFTEnum2(GUID category, UINT32 flags, const MFT_REGISTER_TYPE_INFO *input, const MFT_REGISTER_TYPE_INFO *output, IMFAttributes *attributes,
                        IMFActivate ***activate, UINT32 *count);
HRESULT WINAPI MFLockDXGIDeviceManager(UINT *token, IMFDXGIDeviceManager **manager);
HRESULT WINAPI MFUnlockDXGIDeviceManager(void);
HRESULT WINAPI MFCreateCollection(IMFCollection **collection);
static const GUID kNullGuid;

static int g_passed, g_failed;
static void check(int ok, const char *what) {
  printf(ok ? "mfplattest: ok: %s\n" : "mfplattest: FAILED: %s\n", what);
  fflush(stdout);
  if (ok) ++g_passed; else ++g_failed;
}
/* A result that must be one value: says what it was when it is another. */
static void check_hr(HRESULT hr, HRESULT expected, const char *what) {
  if (hr != expected) printf("mfplattest:   (%s: got 0x%08lx, expected 0x%08lx)\n", what, (unsigned long)hr, (unsigned long)expected);
  check(hr == expected, what);
}
#define FOURCC4(a, b, c, d) ((DWORD)(a) | (DWORD)(b) << 8 | (DWORD)(c) << 16 | (DWORD)(d) << 24)
#define E_WAS_UNLOCKED HRESULT_FROM_WIN32(ERROR_WAS_UNLOCKED)

/* ---- A callback for everything asynchronous ---- */

typedef struct Callback {
  IMFAsyncCallback iface;
  LONG ref;
  DWORD queue;      /* what GetParameters names (0: it says E_NOTIMPL) */
  void (*invoke)(struct Callback *, IMFAsyncResult *);
  HANDLE event;      /* set after each Invoke */
  LONG invoked;
  DWORD thread;      /* the thread of the last Invoke */
  IMFAsyncResult *last;      /* the last result, with a reference */
  void *context;
  LONG value;
} Callback;
static HRESULT WINAPI callback_QueryInterface(IMFAsyncCallback *iface, REFIID riid, void **out) {
  if (IsEqualGUID(riid, &IID_IMFAsyncCallback) || IsEqualGUID(riid, &IID_IUnknown)) {
    *out = iface;
    IMFAsyncCallback_AddRef(iface);
    return S_OK;
  }
  *out = NULL;
  return E_NOINTERFACE;
}
static ULONG WINAPI callback_AddRef(IMFAsyncCallback *iface) { return (ULONG)InterlockedIncrement(&((Callback *)iface)->ref); }
static ULONG WINAPI callback_Release(IMFAsyncCallback *iface) { return (ULONG)InterlockedDecrement(&((Callback *)iface)->ref); }
static HRESULT WINAPI callback_GetParameters(IMFAsyncCallback *iface, DWORD *flags, DWORD *queue) {
  Callback *me = (Callback *)iface;
  if (!me->queue) return E_NOTIMPL;
  *flags = 0;
  *queue = me->queue;
  return S_OK;
}
static HRESULT WINAPI callback_Invoke(IMFAsyncCallback *iface, IMFAsyncResult *result) {
  Callback *me = (Callback *)iface;
  me->thread = GetCurrentThreadId();
  if (me->invoke) me->invoke(me, result);
  InterlockedIncrement(&me->invoked);
  SetEvent(me->event);
  return S_OK;
}
static const IMFAsyncCallbackVtbl callback_vtbl = {callback_QueryInterface, callback_AddRef, callback_Release, callback_GetParameters, callback_Invoke};
static void callback_init(Callback *c, void (*invoke)(Callback *, IMFAsyncResult *)) {
  memset(c, 0, sizeof *c);
  c->iface.lpVtbl = (IMFAsyncCallbackVtbl *)&callback_vtbl;
  c->ref = 1;
  c->invoke = invoke;
  c->event = CreateEventW(NULL, FALSE, FALSE, NULL);
}
static BOOL callback_wait(Callback *c, DWORD ms) { return WaitForSingleObject(c->event, ms) == WAIT_OBJECT_0; }
static void keep_result(Callback *c, IMFAsyncResult *result) {
  if (c->last) IMFAsyncResult_Release(c->last);
  c->last = result;
  IMFAsyncResult_AddRef(result);
}

/* A plain object to hand around. */
typedef struct Thing {
  IUnknown iface;
  LONG ref;
} Thing;
static HRESULT WINAPI thing_QueryInterface(IUnknown *iface, REFIID riid, void **out) {
  /* (it also answers for IMFTransform: the class factory below gives it out as one, and nothing calls a method of it) */
  if (IsEqualGUID(riid, &IID_IUnknown) || IsEqualGUID(riid, &IID_IMFTransform)) {
    *out = iface;
    IUnknown_AddRef(iface);
    return S_OK;
  }
  *out = NULL;
  return E_NOINTERFACE;
}
static ULONG WINAPI thing_AddRef(IUnknown *iface) { return (ULONG)InterlockedIncrement(&((Thing *)iface)->ref); }
static ULONG WINAPI thing_Release(IUnknown *iface) { return (ULONG)InterlockedDecrement(&((Thing *)iface)->ref); }
static const IUnknownVtbl thing_vtbl = {thing_QueryInterface, thing_AddRef, thing_Release};
static void thing_init(Thing *t) {
  t->iface.lpVtbl = (IUnknownVtbl *)&thing_vtbl;
  t->ref = 1;
}

/* ---- 1. The platform ---- */

static void test_platform(void) {
  Callback cb;
  DWORD queue = 0;
  callback_init(&cb, NULL);
  check_hr(MFStartup(MAKELONG(MF_API_VERSION, 0xdead), MFSTARTUP_FULL), MF_E_BAD_STARTUP_VERSION, "MFStartup refuses a version it does not know");
  check_hr(MFPutWorkItem(MFASYNC_CALLBACK_QUEUE_STANDARD, &cb.iface, NULL), MF_E_SHUTDOWN, "MFPutWorkItem before MFStartup is MF_E_SHUTDOWN");
  check_hr(MFAllocateWorkQueue(&queue), MF_E_SHUTDOWN, "MFAllocateWorkQueue before MFStartup is MF_E_SHUTDOWN");
  check_hr(MFShutdown(), S_OK, "MFShutdown with nothing started succeeds");
  check_hr(MFStartup(MF_VERSION, MFSTARTUP_FULL), S_OK, "MFStartup(MF_VERSION, MFSTARTUP_FULL)");
  check_hr(MFStartup(MAKELONG(MF_API_VERSION, 1), MFSTARTUP_LITE), S_OK, "MFStartup again, with the Vista version and MFSTARTUP_LITE");
  check_hr(MFStartup(MF_VERSION, MFSTARTUP_NOSOCKET), S_OK, "MFStartup a third time with MFSTARTUP_NOSOCKET");
  check_hr(MFShutdown(), S_OK, "MFShutdown (two starts left)");
  check_hr(MFShutdown(), S_OK, "MFShutdown (one start left)");
  check_hr(MFPutWorkItem(MFASYNC_CALLBACK_QUEUE_STANDARD, &cb.iface, NULL), S_OK, "the platform still runs after two of three shutdowns");
  check(callback_wait(&cb, 5000), "... and the item's callback is invoked");
  /* A platform lock keeps the queues alive across the last shutdown. */
  check_hr(MFLockPlatform(), S_OK, "MFLockPlatform");
  check_hr(MFShutdown(), S_OK, "MFShutdown (the last start)");
  check_hr(MFPutWorkItem(MFASYNC_CALLBACK_QUEUE_STANDARD, &cb.iface, NULL), S_OK, "a locked platform keeps running after the last MFShutdown");
  check(callback_wait(&cb, 5000), "... and still invokes callbacks");
  check_hr(MFUnlockPlatform(), S_OK, "MFUnlockPlatform");
  /* (a work item's result holds a platform lock of its own until the queue's thread has let go of it) */
  HRESULT after = S_OK;
  for (int i = 0; i < 200 && (after = MFPutWorkItem(MFASYNC_CALLBACK_QUEUE_STANDARD, &cb.iface, NULL)) != MF_E_SHUTDOWN; ++i) Sleep(10);
  check_hr(after, MF_E_SHUTDOWN, "after the unlock the platform is shut down");

  const LONGLONG t0 = MFGetSystemTime();
  Sleep(30);
  const LONGLONG t1 = MFGetSystemTime();
  check(t1 - t0 >= 200000 && t1 - t0 < 20000000, "MFGetSystemTime counts 100 ns units");

  BYTE *block = MFHeapAlloc(256, HEAP_ZERO_MEMORY, NULL, 0, eAllocationTypeDynamic);
  check(block && block[0] == 0 && block[255] == 0, "MFHeapAlloc gives zeroed memory with HEAP_ZERO_MEMORY");
  if (block) {
    memset(block, 0xa5, 256);
    MFHeapFree(block);
  }
  check(MFllMulDiv(10, 20, 7, 3) == 29, "MFllMulDiv(10, 20, 7, 3) is (10 * 20 + 3) / 7");
  check(MFllMulDiv(0x100000000ll, 0x100000000ll, 0x10000, 0) == 0x1000000000000ll, "MFllMulDiv keeps a product that needs more than 64 bits");
  check(MFllMulDiv(0x7fffffffffffffffll, 4, 2, 0) == 0x7fffffffffffffffll, "MFllMulDiv saturates when the quotient does not fit");
  check(MFllMulDiv(-10, 20, 7, 0) == -28, "MFllMulDiv with a negative factor");
  CloseHandle(cb.event);
}

/* ---- 2. Attributes ---- */

static void test_attributes(void) {
  static const GUID key1 = {0x11111111, 1, 1, {1, 1, 1, 1, 1, 1, 1, 1}}, key2 = {0x22222222, 2, 2, {2, 2, 2, 2, 2, 2, 2, 2}};
  static const GUID key3 = {0x33333333, 3, 3, {3, 3, 3, 3, 3, 3, 3, 3}}, key4 = {0x44444444, 4, 4, {4, 4, 4, 4, 4, 4, 4, 4}};
  static const GUID key5 = {0x55555555, 5, 5, {5, 5, 5, 5, 5, 5, 5, 5}}, key6 = {0x66666666, 6, 6, {6, 6, 6, 6, 6, 6, 6, 6}};
  static const GUID key7 = {0x77777777, 7, 7, {7, 7, 7, 7, 7, 7, 7, 7}};
  static const UINT8 blob[] = {1, 2, 3, 4, 5, 6, 7};
  IMFAttributes *a = NULL, *b = NULL;
  UINT32 u32 = 0, count = 99, length = 0;
  UINT64 u64 = 0;
  double d = 0;
  GUID guid;
  WCHAR text[32];
  UINT8 bytes[16];
  MF_ATTRIBUTE_TYPE type;
  PROPVARIANT value;
  BOOL same = FALSE;
  Thing thing;
  thing_init(&thing);

  check_hr(MFCreateAttributes(&a, 3), S_OK, "MFCreateAttributes");
  if (!a) return;
  check(IMFAttributes_GetCount(a, &count) == S_OK && count == 0, "a new store is empty");
  check_hr(IMFAttributes_GetUINT32(a, &key1, &u32), MF_E_ATTRIBUTENOTFOUND, "GetUINT32 of a missing key is MF_E_ATTRIBUTENOTFOUND");
  check_hr(IMFAttributes_SetUINT32(a, &key1, 0x12345678), S_OK, "SetUINT32");
  check(IMFAttributes_GetUINT32(a, &key1, &u32) == S_OK && u32 == 0x12345678, "GetUINT32 gives it back");
  check_hr(IMFAttributes_GetUINT64(a, &key1, &u64), MF_E_INVALIDTYPE, "GetUINT64 of a UINT32 is MF_E_INVALIDTYPE");
  check(IMFAttributes_GetItemType(a, &key1, &type) == S_OK && type == MF_ATTRIBUTE_UINT32, "GetItemType says MF_ATTRIBUTE_UINT32");
  check_hr(IMFAttributes_GetItemType(a, &key2, &type), MF_E_ATTRIBUTENOTFOUND, "GetItemType of a missing key");
  check_hr(IMFAttributes_SetUINT64(a, &key2, 0x123456789abcdef0ull), S_OK, "SetUINT64");
  check(IMFAttributes_GetUINT64(a, &key2, &u64) == S_OK && u64 == 0x123456789abcdef0ull, "GetUINT64");
  check_hr(IMFAttributes_SetDouble(a, &key3, 2.5), S_OK, "SetDouble");
  check(IMFAttributes_GetDouble(a, &key3, &d) == S_OK && d == 2.5, "GetDouble");
  check_hr(IMFAttributes_SetGUID(a, &key4, &MFMediaType_Video), S_OK, "SetGUID");
  check(IMFAttributes_GetGUID(a, &key4, &guid) == S_OK && IsEqualGUID(&guid, &MFMediaType_Video), "GetGUID");
  check_hr(IMFAttributes_SetString(a, &key5, L"hello"), S_OK, "SetString");
  check(IMFAttributes_GetStringLength(a, &key5, &length) == S_OK && length == 5, "GetStringLength counts the characters");
  length = 99;
  check(IMFAttributes_GetString(a, &key5, text, 32, &length) == S_OK && length == 5 && !wcscmp(text, L"hello"), "GetString");
  check_hr(IMFAttributes_GetString(a, &key5, text, 5, &length), HRESULT_FROM_WIN32(ERROR_INSUFFICIENT_BUFFER), "GetString into a buffer with no room for the terminator");
  WCHAR *allocated = NULL;
  check(IMFAttributes_GetAllocatedString(a, &key5, &allocated, &length) == S_OK && allocated && !wcscmp(allocated, L"hello") && length == 5, "GetAllocatedString");
  CoTaskMemFree(allocated);
  check_hr(IMFAttributes_SetBlob(a, &key6, blob, sizeof blob), S_OK, "SetBlob");
  check(IMFAttributes_GetBlobSize(a, &key6, &length) == S_OK && length == sizeof blob, "GetBlobSize");
  length = 0;
  check(IMFAttributes_GetBlob(a, &key6, bytes, sizeof bytes, &length) == S_OK && length == sizeof blob && !memcmp(bytes, blob, sizeof blob), "GetBlob");
  check_hr(IMFAttributes_GetBlob(a, &key6, bytes, 3, &length), HRESULT_FROM_WIN32(ERROR_INSUFFICIENT_BUFFER), "GetBlob into a buffer that is too small");
  UINT8 *allocated_blob = NULL;
  check(IMFAttributes_GetAllocatedBlob(a, &key6, &allocated_blob, &length) == S_OK && allocated_blob && length == sizeof blob && !memcmp(allocated_blob, blob, sizeof blob),
        "GetAllocatedBlob");
  CoTaskMemFree(allocated_blob);
  check_hr(IMFAttributes_SetUnknown(a, &key7, &thing.iface), S_OK, "SetUnknown");
  check(thing.ref == 2, "... holds a reference to the object");
  IUnknown *unknown = NULL;
  check(IMFAttributes_GetUnknown(a, &key7, &IID_IUnknown, (void **)&unknown) == S_OK && unknown == &thing.iface, "GetUnknown");
  if (unknown) IUnknown_Release(unknown);
  check_hr(IMFAttributes_GetUnknown(a, &key7, &IID_IMFAttributes, (void **)&unknown), E_NOINTERFACE, "GetUnknown for an interface the object has not");
  check(IMFAttributes_GetCount(a, &count) == S_OK && count == 7, "GetCount counts seven items");

  PropVariantInit(&value);
  check(IMFAttributes_GetItem(a, &key1, &value) == S_OK && value.vt == VT_UI4 && value.ulVal == 0x12345678, "GetItem gives a VT_UI4");
  check(IMFAttributes_CompareItem(a, &key1, &value, &same) == S_OK && same, "CompareItem with the same value");
  value.ulVal = 1;
  check(IMFAttributes_CompareItem(a, &key1, &value, &same) == S_OK && !same, "CompareItem with another value");
  value.vt = VT_I4;
  check_hr(IMFAttributes_SetItem(a, &key1, &value), MF_E_INVALIDTYPE, "SetItem refuses a type that is no attribute type");
  /* (every item is found by index, whatever the order) */
  int seen = 0;
  for (UINT32 i = 0; i < count; ++i) {
    PropVariantInit(&value);
    if (IMFAttributes_GetItemByIndex(a, i, &guid, &value) == S_OK) {
      seen += IsEqualGUID(&guid, &key1) || IsEqualGUID(&guid, &key2) || IsEqualGUID(&guid, &key3) || IsEqualGUID(&guid, &key4) || IsEqualGUID(&guid, &key5) ||
              IsEqualGUID(&guid, &key6) || IsEqualGUID(&guid, &key7);
      PropVariantClear(&value);
    }
  }
  check(seen == 7, "GetItemByIndex reaches every item");
  check_hr(IMFAttributes_GetItemByIndex(a, 7, &guid, NULL), E_INVALIDARG, "GetItemByIndex past the end is E_INVALIDARG");
  check(IMFAttributes_LockStore(a) == S_OK && IMFAttributes_UnlockStore(a) == S_OK, "LockStore and UnlockStore");

  /* Compare and CopyAllItems */
  check_hr(MFCreateAttributes(&b, 0), S_OK, "a second store");
  check(IMFAttributes_CopyAllItems(a, b) == S_OK && IMFAttributes_GetCount(b, &count) == S_OK && count == 7, "CopyAllItems copies seven items");
  check(IMFAttributes_Compare(a, b, MF_ATTRIBUTES_MATCH_ALL_ITEMS, &same) == S_OK && same, "Compare ALL_ITEMS of a copy is a match");
  check_hr(IMFAttributes_DeleteItem(b, &key1), S_OK, "DeleteItem");
  check_hr(IMFAttributes_DeleteItem(b, &key1), S_OK, "DeleteItem of a missing key succeeds too");
  check(IMFAttributes_Compare(a, b, MF_ATTRIBUTES_MATCH_ALL_ITEMS, &same) == S_OK && !same, "Compare ALL_ITEMS with one item fewer is no match");
  check(IMFAttributes_Compare(a, b, MF_ATTRIBUTES_MATCH_THEIR_ITEMS, &same) == S_OK && same, "Compare THEIR_ITEMS: all of theirs are in ours");
  check(IMFAttributes_Compare(a, b, MF_ATTRIBUTES_MATCH_OUR_ITEMS, &same) == S_OK && !same, "Compare OUR_ITEMS: one of ours is not in theirs");
  check(IMFAttributes_Compare(a, b, MF_ATTRIBUTES_MATCH_INTERSECTION, &same) == S_OK && same, "Compare INTERSECTION: the shared ones agree");
  check(IMFAttributes_Compare(a, b, MF_ATTRIBUTES_MATCH_SMALLER, &same) == S_OK && same, "Compare SMALLER: the smaller store's items are in the larger");
  IMFAttributes_SetUINT32(b, &key2, 5);      /* (now of another type than in `a`) */
  check(IMFAttributes_Compare(a, b, MF_ATTRIBUTES_MATCH_INTERSECTION, &same) == S_OK && !same, "Compare INTERSECTION with a differing item");
  IMFAttributes_Release(b);
  b = NULL;

  /* The blob: everything but the object survives. */
  UINT32 size = 0;
  check(MFGetAttributesAsBlobSize(a, &size) == S_OK && size > 8, "MFGetAttributesAsBlobSize");
  UINT8 *data = malloc(size + 16);
  check_hr(MFGetAttributesAsBlob(a, data, size - 1), MF_E_BUFFERTOOSMALL, "MFGetAttributesAsBlob into a buffer that is too small");
  check_hr(MFGetAttributesAsBlob(a, data, size), S_OK, "MFGetAttributesAsBlob");
  MFCreateAttributes(&b, 0);
  IMFAttributes_SetUINT32(b, &MF_MT_INTERLACE_MODE, 1);      /* (an item the blob replaces) */
  check_hr(MFInitAttributesFromBlob(b, data, size), S_OK, "MFInitAttributesFromBlob");
  check(IMFAttributes_GetCount(b, &count) == S_OK && count == 6, "the store holds the blob's six items (the object is not serialized) and nothing else");
  check(IMFAttributes_GetUINT32(b, &key1, &u32) == S_OK && u32 == 0x12345678 && IMFAttributes_GetUINT64(b, &key2, &u64) == S_OK && u64 == 0x123456789abcdef0ull &&
          IMFAttributes_GetDouble(b, &key3, &d) == S_OK && d == 2.5 && IMFAttributes_GetGUID(b, &key4, &guid) == S_OK && IsEqualGUID(&guid, &MFMediaType_Video),
        "the numbers and the GUID come back from the blob");
  length = 0;
  check(IMFAttributes_GetString(b, &key5, text, 32, &length) == S_OK && !wcscmp(text, L"hello") &&
          IMFAttributes_GetBlob(b, &key6, bytes, sizeof bytes, &length) == S_OK && length == sizeof blob && !memcmp(bytes, blob, sizeof blob),
        "the string and the byte array come back from the blob");
  check(FAILED(MFInitAttributesFromBlob(b, data, 4)), "MFInitAttributesFromBlob refuses a blob shorter than its header");
  check(FAILED(MFInitAttributesFromBlob(b, data, size / 2)), "MFInitAttributesFromBlob refuses a truncated blob");
  IMFAttributes_Release(b);
  b = NULL;
  free(data);

  /* The stream */
  IStream *stream = NULL;
  if (SUCCEEDED(CreateStreamOnHGlobal(NULL, TRUE, &stream))) {
    const LARGE_INTEGER zero = {{0, 0}};
    check_hr(MFSerializeAttributesToStream(a, 0, stream), S_OK, "MFSerializeAttributesToStream");
    IStream_Seek(stream, zero, STREAM_SEEK_SET, NULL);
    MFCreateAttributes(&b, 0);
    check_hr(MFDeserializeAttributesFromStream(b, 0, stream), S_OK, "MFDeserializeAttributesFromStream");
    check(IMFAttributes_GetCount(b, &count) == S_OK && count == 6 && IMFAttributes_GetUINT32(b, &key1, &u32) == S_OK && u32 == 0x12345678, "the stream gives the items back");
    IMFAttributes_Release(b);
    IStream_Release(stream);
  } else check(0, "CreateStreamOnHGlobal");

  check(IMFAttributes_DeleteAllItems(a) == S_OK && IMFAttributes_GetCount(a, &count) == S_OK && count == 0, "DeleteAllItems");
  check(thing.ref == 1, "... releases the object");
  check(IMFAttributes_Release(a) == 0, "the store's last reference");
}

/* ---- 3. Media types ---- */

static void test_media_types(void) {
  IMFMediaType *type = NULL, *other = NULL, *wrapped = NULL, *unwrapped = NULL;
  GUID guid;
  BOOL flag = FALSE;
  DWORD flags = 0;
  UINT32 size = 0, u32 = 0, numerator = 0, denominator = 0;
  UINT64 u64 = 0;
  LONG stride = 0;
  DWORD plane = 0;

  check_hr(MFCreateMediaType(&type), S_OK, "MFCreateMediaType");
  if (!type) return;
  check_hr(IMFMediaType_GetMajorType(type, &guid), MF_E_ATTRIBUTENOTFOUND, "GetMajorType of an empty type is MF_E_ATTRIBUTENOTFOUND");
  IMFMediaType_SetGUID(type, &MF_MT_MAJOR_TYPE, &MFMediaType_Video);
  IMFMediaType_SetGUID(type, &MF_MT_SUBTYPE, &MFVideoFormat_NV12);
  IMFMediaType_SetUINT64(type, &MF_MT_FRAME_SIZE, (UINT64)320 << 32 | 240);
  check(IMFMediaType_GetMajorType(type, &guid) == S_OK && IsEqualGUID(&guid, &MFMediaType_Video), "GetMajorType");
  check(IMFMediaType_IsCompressedFormat(type, &flag) == S_OK && flag, "a type that does not say its samples are independent counts as compressed");
  IMFMediaType_SetUINT32(type, &MF_MT_ALL_SAMPLES_INDEPENDENT, 1);
  check(IMFMediaType_IsCompressedFormat(type, &flag) == S_OK && !flag, "... and as uncompressed once it does");

  MFCreateMediaType(&other);
  IMFMediaType_CopyAllItems(type, (IMFAttributes *)other);
  check(IMFMediaType_IsEqual(type, other, &flags) == S_OK &&
          flags == (MF_MEDIATYPE_EQUAL_MAJOR_TYPES | MF_MEDIATYPE_EQUAL_FORMAT_TYPES | MF_MEDIATYPE_EQUAL_FORMAT_DATA | MF_MEDIATYPE_EQUAL_FORMAT_USER_DATA),
        "IsEqual of a copy: S_OK and all four flags");
  IMFMediaType_SetGUID(other, &MF_MT_SUBTYPE, &MFVideoFormat_YUY2);
  flags = 0;
  check(IMFMediaType_IsEqual(type, other, &flags) == S_FALSE && (flags & MF_MEDIATYPE_EQUAL_MAJOR_TYPES) && !(flags & MF_MEDIATYPE_EQUAL_FORMAT_TYPES),
        "IsEqual with another subtype: S_FALSE, the major types still equal");
  IMFMediaType_SetGUID(other, &MF_MT_MAJOR_TYPE, &MFMediaType_Audio);
  check(IMFMediaType_IsEqual(type, other, &flags) == S_FALSE && !(flags & MF_MEDIATYPE_EQUAL_MAJOR_TYPES), "IsEqual with another major type");
  IMFMediaType_Release(other);

  /* A partial type */
  MFCreateMediaType(&other);
  IMFMediaType_SetGUID(other, &MF_MT_MAJOR_TYPE, &MFMediaType_Video);
  IMFMediaType_SetGUID(other, &MF_MT_SUBTYPE, &MFVideoFormat_NV12);
  check(MFCompareFullToPartialMediaType(type, other) == TRUE, "MFCompareFullToPartialMediaType: the partial type's items are in the full one");
  IMFMediaType_SetGUID(other, &MF_MT_SUBTYPE, &MFVideoFormat_RGB32);
  check(MFCompareFullToPartialMediaType(type, other) == FALSE, "MFCompareFullToPartialMediaType with another subtype");
  IMFMediaType_Release(other);

  /* Wrapping */
  check_hr(MFWrapMediaType(type, &MFMediaType_Protected, &MFVideoFormat_H264, &wrapped), S_OK, "MFWrapMediaType");
  if (wrapped) {
    check(IMFMediaType_GetMajorType(wrapped, &guid) == S_OK && IsEqualGUID(&guid, &MFMediaType_Protected) &&
            IMFMediaType_GetGUID(wrapped, &MF_MT_SUBTYPE, &guid) == S_OK && IsEqualGUID(&guid, &MFVideoFormat_H264),
          "the wrapping type has the major type and subtype it was given");
    check_hr(MFUnwrapMediaType(wrapped, &unwrapped), S_OK, "MFUnwrapMediaType");
    check(unwrapped && IMFMediaType_IsEqual(type, unwrapped, &flags) == S_OK, "... gives a type equal to the original");
    if (unwrapped) IMFMediaType_Release(unwrapped);
    IMFMediaType_Release(wrapped);
  }

  /* A representation */
  AM_MEDIA_TYPE *am = NULL;
  check(IMFMediaType_GetRepresentation(type, AM_MEDIA_TYPE_REPRESENTATION, (void **)&am) == S_OK && am && IsEqualGUID(&am->majortype, &MEDIATYPE_Video),
        "GetRepresentation(AM_MEDIA_TYPE_REPRESENTATION) of a video type");
  if (am) check_hr(IMFMediaType_FreeRepresentation(type, AM_MEDIA_TYPE_REPRESENTATION, am), S_OK, "FreeRepresentation");
  am = NULL;
  check_hr(IMFMediaType_GetRepresentation(type, MFMediaType_Audio, (void **)&am), MF_E_UNSUPPORTED_REPRESENTATION, "GetRepresentation of a GUID that names none");
  check(IMFMediaType_Release(type) == 0, "the type's last reference");

  /* Sizes */
  check(MFCalculateImageSize(&MFVideoFormat_RGB32, 320, 240, &size) == S_OK && size == 307200, "MFCalculateImageSize RGB32 320x240");
  check(MFCalculateImageSize(&MFVideoFormat_RGB24, 320, 240, &size) == S_OK && size == 230400, "MFCalculateImageSize RGB24 320x240");
  check(MFCalculateImageSize(&MFVideoFormat_NV12, 320, 240, &size) == S_OK && size == 115200, "MFCalculateImageSize NV12 320x240");
  check(MFCalculateImageSize(&MFVideoFormat_YUY2, 320, 240, &size) == S_OK && size == 153600, "MFCalculateImageSize YUY2 320x240");
  check(MFCalculateImageSize(&MFVideoFormat_I420, 320, 240, &size) == S_OK && size == 115200, "MFCalculateImageSize I420 320x240");
  check_hr(MFCalculateImageSize(&MFVideoFormat_H264, 320, 240, &size), E_INVALIDARG, "MFCalculateImageSize of a compressed format is E_INVALIDARG");
  check(MFGetStrideForBitmapInfoHeader(D3DFMT_X8R8G8B8, 320, &stride) == S_OK && stride == -1280, "MFGetStrideForBitmapInfoHeader RGB32: bottom-up");
  check(MFGetStrideForBitmapInfoHeader(D3DFMT_R8G8B8, 321, &stride) == S_OK && stride == -964, "MFGetStrideForBitmapInfoHeader RGB24: rows are a multiple of four bytes");
  check(MFGetStrideForBitmapInfoHeader(FOURCC4('N', 'V', '1', '2'), 320, &stride) == S_OK && stride == 320, "MFGetStrideForBitmapInfoHeader NV12");
  check(MFGetStrideForBitmapInfoHeader(FOURCC4('Y', 'U', 'Y', '2'), 320, &stride) == S_OK && stride == 640, "MFGetStrideForBitmapInfoHeader YUY2");
  check(MFGetPlaneSize(FOURCC4('N', 'V', '1', '2'), 320, 240, &plane) == S_OK && plane == 115200, "MFGetPlaneSize NV12 320x240");
  check(MFGetPlaneSize(D3DFMT_X8R8G8B8, 320, 240, &plane) == S_OK && plane == 307200, "MFGetPlaneSize RGB32 320x240");
  BITMAPINFOHEADER bih;
  memset(&bih, 0, sizeof bih);
  bih.biSize = sizeof bih;
  bih.biWidth = 320;
  bih.biHeight = 240;
  bih.biPlanes = 1;
  bih.biBitCount = 32;
  flag = FALSE;
  check(MFCalculateBitmapImageSize(&bih, sizeof bih, &size, &flag) == S_OK && size == 307200, "MFCalculateBitmapImageSize of a 32-bit bitmap");

  /* Frame rates */
  check(MFFrameRateToAverageTimePerFrame(30000, 1001, &u64) == S_OK && u64 == 333667, "MFFrameRateToAverageTimePerFrame 30000/1001 is 333667");
  check(MFFrameRateToAverageTimePerFrame(60, 1, &u64) == S_OK && u64 == 166667, "MFFrameRateToAverageTimePerFrame 60/1 is 166667");
  check(MFFrameRateToAverageTimePerFrame(25, 1, &u64) == S_OK && u64 == 400000, "MFFrameRateToAverageTimePerFrame 25/1 is 400000");
  check(MFFrameRateToAverageTimePerFrame(24000, 1001, &u64) == S_OK && u64 == 417188, "MFFrameRateToAverageTimePerFrame 24000/1001 is 417188");
  check(MFFrameRateToAverageTimePerFrame(10, 1, &u64) == S_OK && u64 == 1000000, "MFFrameRateToAverageTimePerFrame 10/1 is 1000000");
  check(MFAverageTimePerFrameToFrameRate(333667, &numerator, &denominator) == S_OK && numerator == 30000 && denominator == 1001, "MFAverageTimePerFrameToFrameRate 333667 is 30000/1001");
  check(MFAverageTimePerFrameToFrameRate(166667, &numerator, &denominator) == S_OK && numerator == 60 && denominator == 1, "MFAverageTimePerFrameToFrameRate 166667 is 60/1");
  check(MFAverageTimePerFrameToFrameRate(400000, &numerator, &denominator) == S_OK && numerator == 25 && denominator == 1, "MFAverageTimePerFrameToFrameRate 400000 is 25/1");
  check(MFAverageTimePerFrameToFrameRate(0, &numerator, &denominator) == S_OK && numerator == 0 && denominator == 0, "MFAverageTimePerFrameToFrameRate 0 is 0/0");

  /* Formats */
  check(MFMapDX9FormatToDXGIFormat(D3DFMT_A8R8G8B8) == DXGI_FORMAT_B8G8R8A8_UNORM && MFMapDX9FormatToDXGIFormat(FOURCC4('N', 'V', '1', '2')) == DXGI_FORMAT_NV12 &&
          MFMapDX9FormatToDXGIFormat(D3DFMT_X8R8G8B8) == DXGI_FORMAT_B8G8R8X8_UNORM && MFMapDX9FormatToDXGIFormat(0x12345) == DXGI_FORMAT_UNKNOWN,
        "MFMapDX9FormatToDXGIFormat");
  check(MFMapDXGIFormatToDX9Format(DXGI_FORMAT_B8G8R8A8_UNORM) == D3DFMT_A8R8G8B8 && MFMapDXGIFormatToDX9Format(DXGI_FORMAT_NV12) == FOURCC4('N', 'V', '1', '2') &&
          MFMapDXGIFormatToDX9Format(DXGI_FORMAT_YUY2) == FOURCC4('Y', 'U', 'Y', '2'),
        "MFMapDXGIFormatToDX9Format");

  /* Audio: WAVEFORMATEX there and back */
  WAVEFORMATEX wave = {WAVE_FORMAT_PCM, 2, 44100, 176400, 4, 16, 0}, *wave_out = NULL;
  MFCreateMediaType(&type);
  check_hr(MFInitMediaTypeFromWaveFormatEx(type, &wave, sizeof wave), S_OK, "MFInitMediaTypeFromWaveFormatEx");
  check(IMFMediaType_GetMajorType(type, &guid) == S_OK && IsEqualGUID(&guid, &MFMediaType_Audio) && IMFMediaType_GetGUID(type, &MF_MT_SUBTYPE, &guid) == S_OK &&
          IsEqualGUID(&guid, &MFAudioFormat_PCM),
        "the type is PCM audio");
  check(IMFMediaType_GetUINT32(type, &MF_MT_AUDIO_NUM_CHANNELS, &u32) == S_OK && u32 == 2 && IMFMediaType_GetUINT32(type, &MF_MT_AUDIO_SAMPLES_PER_SECOND, &u32) == S_OK &&
          u32 == 44100 && IMFMediaType_GetUINT32(type, &MF_MT_AUDIO_BITS_PER_SAMPLE, &u32) == S_OK && u32 == 16 &&
          IMFMediaType_GetUINT32(type, &MF_MT_AUDIO_BLOCK_ALIGNMENT, &u32) == S_OK && u32 == 4 &&
          IMFMediaType_GetUINT32(type, &MF_MT_AUDIO_AVG_BYTES_PER_SECOND, &u32) == S_OK && u32 == 176400,
        "... with the channels, rate, bits, block size and byte rate of the structure");
  check(IMFMediaType_GetUINT32(type, &MF_MT_ALL_SAMPLES_INDEPENDENT, &u32) == S_OK && u32 == 1, "... and independent samples");
  size = 0;
  check(MFCreateWaveFormatExFromMFMediaType(type, &wave_out, &size, MFWaveFormatExConvertFlag_Normal) == S_OK && wave_out && size == sizeof(WAVEFORMATEX) &&
          wave_out->wFormatTag == WAVE_FORMAT_PCM && wave_out->nChannels == 2 && wave_out->nSamplesPerSec == 44100 && wave_out->nAvgBytesPerSec == 176400 &&
          wave_out->nBlockAlign == 4 && wave_out->wBitsPerSample == 16 && wave_out->cbSize == 0,
        "MFCreateWaveFormatExFromMFMediaType gives the structure back");
  CoTaskMemFree(wave_out);
  wave_out = NULL;
  check(MFCreateWaveFormatExFromMFMediaType(type, &wave_out, &size, MFWaveFormatExConvertFlag_ForceExtensible) == S_OK && wave_out && size == sizeof(WAVEFORMATEXTENSIBLE) &&
          wave_out->wFormatTag == WAVE_FORMAT_EXTENSIBLE && wave_out->cbSize == 22 &&
          IsEqualGUID(&((WAVEFORMATEXTENSIBLE *)wave_out)->SubFormat, &MFAudioFormat_PCM),
        "... and as WAVEFORMATEXTENSIBLE when that is forced");
  CoTaskMemFree(wave_out);
  IMFMediaType_Release(type);
  IMFAudioMediaType *audio = NULL;
  check(MFCreateAudioMediaType(&wave, &audio) == S_OK && audio && IMFAudioMediaType_GetAudioFormat(audio) &&
          IMFAudioMediaType_GetAudioFormat(audio)->nSamplesPerSec == 44100,
        "MFCreateAudioMediaType and IMFAudioMediaType::GetAudioFormat");
  if (audio) IMFAudioMediaType_Release(audio);

  /* Video: VIDEOINFOHEADER there and back */
  VIDEOINFOHEADER vih;
  memset(&vih, 0, sizeof vih);
  vih.AvgTimePerFrame = 400000;
  vih.bmiHeader.biSize = sizeof vih.bmiHeader;
  vih.bmiHeader.biWidth = 320;
  vih.bmiHeader.biHeight = 240;
  vih.bmiHeader.biPlanes = 1;
  vih.bmiHeader.biBitCount = 32;
  vih.bmiHeader.biSizeImage = 307200;
  MFCreateMediaType(&type);
  check_hr(MFInitMediaTypeFromVideoInfoHeader(type, &vih, sizeof vih, &MFVideoFormat_RGB32), S_OK, "MFInitMediaTypeFromVideoInfoHeader");
  check(IMFMediaType_GetMajorType(type, &guid) == S_OK && IsEqualGUID(&guid, &MFMediaType_Video) && IMFMediaType_GetGUID(type, &MF_MT_SUBTYPE, &guid) == S_OK &&
          IsEqualGUID(&guid, &MFVideoFormat_RGB32) && IMFMediaType_GetUINT64(type, &MF_MT_FRAME_SIZE, &u64) == S_OK && u64 == ((UINT64)320 << 32 | 240),
        "the type is RGB32 video of 320 by 240");
  check(IMFMediaType_GetUINT64(type, &MF_MT_FRAME_RATE, &u64) == S_OK && u64 == ((UINT64)25 << 32 | 1), "... at 25 frames a second");
  check(IMFMediaType_GetUINT32(type, &MF_MT_DEFAULT_STRIDE, &u32) == S_OK && (LONG)u32 == -1280, "... whose rows run from the bottom (a positive bitmap height)");
  am = NULL;
  check(MFCreateAMMediaTypeFromMFMediaType(type, FORMAT_VideoInfo, &am) == S_OK && am && IsEqualGUID(&am->majortype, &MEDIATYPE_Video) &&
          IsEqualGUID(&am->formattype, &FORMAT_VideoInfo) && am->cbFormat >= sizeof(VIDEOINFOHEADER) && am->pbFormat &&
          ((VIDEOINFOHEADER *)am->pbFormat)->bmiHeader.biWidth == 320 && ((VIDEOINFOHEADER *)am->pbFormat)->bmiHeader.biHeight == 240 &&
          ((VIDEOINFOHEADER *)am->pbFormat)->AvgTimePerFrame == 400000,
        "MFCreateAMMediaTypeFromMFMediaType gives a VIDEOINFOHEADER with the same picture");
  if (am) {
    MFCreateMediaType(&other);
    check(MFInitMediaTypeFromAMMediaType(other, am) == S_OK && IMFMediaType_GetUINT64(other, &MF_MT_FRAME_SIZE, &u64) == S_OK && u64 == ((UINT64)320 << 32 | 240),
          "MFInitMediaTypeFromAMMediaType reads it back");
    IMFMediaType_Release(other);
    CoTaskMemFree(am->pbFormat);
    CoTaskMemFree(am);
  }
  MFVIDEOFORMAT *video_format = NULL;
  check(MFCreateMFVideoFormatFromMFMediaType(type, &video_format, &size) == S_OK && video_format && size >= sizeof(MFVIDEOFORMAT) && video_format->videoInfo.dwWidth == 320 &&
          video_format->videoInfo.dwHeight == 240 && IsEqualGUID(&video_format->guidFormat, &MFVideoFormat_RGB32),
        "MFCreateMFVideoFormatFromMFMediaType");
  if (video_format) {
    MFCreateMediaType(&other);
    check(MFInitMediaTypeFromMFVideoFormat(other, video_format, size) == S_OK && IMFMediaType_GetUINT64(other, &MF_MT_FRAME_SIZE, &u64) == S_OK &&
            u64 == ((UINT64)320 << 32 | 240) && IMFMediaType_GetGUID(other, &MF_MT_SUBTYPE, &guid) == S_OK && IsEqualGUID(&guid, &MFVideoFormat_RGB32),
          "MFInitMediaTypeFromMFVideoFormat reads it back");
    IMFMediaType_Release(other);
    CoTaskMemFree(video_format);
  }
  IMFMediaType_Release(type);
  IMFVideoMediaType *video = NULL;
  check(MFCreateVideoMediaTypeFromSubtype(&MFVideoFormat_NV12, &video) == S_OK && video && IMFVideoMediaType_GetGUID(video, &MF_MT_SUBTYPE, &guid) == S_OK &&
          IsEqualGUID(&guid, &MFVideoFormat_NV12) && IMFVideoMediaType_GetMajorType(video, &guid) == S_OK && IsEqualGUID(&guid, &MFMediaType_Video),
        "MFCreateVideoMediaTypeFromSubtype");
  if (video) IMFVideoMediaType_Release(video);
}

/* ---- 4. Buffers ---- */

static ID3D11Device *g_device;
static ID3D11DeviceContext *g_context;

static ID3D11Texture2D *make_texture(UINT width, UINT height) {
  D3D11_TEXTURE2D_DESC desc;
  ID3D11Texture2D *texture = NULL;
  memset(&desc, 0, sizeof desc);
  desc.Width = width;
  desc.Height = height;
  desc.MipLevels = desc.ArraySize = 1;
  desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
  desc.SampleDesc.Count = 1;
  desc.Usage = D3D11_USAGE_DEFAULT;
  desc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
  ID3D11Device_CreateTexture2D(g_device, &desc, NULL, &texture);
  return texture;
}

static void test_buffers(void) {
  IMFMediaBuffer *buffer = NULL, *wrapper = NULL;
  IMF2DBuffer *picture = NULL;
  IMF2DBuffer2 *picture2 = NULL;
  IMFGetService *service = NULL;
  BYTE *data = NULL, *data2 = NULL, *start = NULL;
  DWORD max_length = 0, length = 99;
  LONG pitch = 0;
  BOOL flag = TRUE;
  HRESULT hr;

  /* Memory */
  check_hr(MFCreateMemoryBuffer(1024, &buffer), S_OK, "MFCreateMemoryBuffer");
  if (!buffer) return;
  check(IMFMediaBuffer_GetMaxLength(buffer, &max_length) == S_OK && max_length == 1024, "GetMaxLength is the size asked for");
  check(IMFMediaBuffer_GetCurrentLength(buffer, &length) == S_OK && length == 0, "a new buffer's current length is zero");
  check_hr(IMFMediaBuffer_SetCurrentLength(buffer, 1025), E_INVALIDARG, "SetCurrentLength past the maximum is E_INVALIDARG");
  check_hr(IMFMediaBuffer_SetCurrentLength(buffer, 10), S_OK, "SetCurrentLength");
  check_hr(IMFMediaBuffer_Lock(buffer, NULL, &max_length, &length), E_INVALIDARG, "Lock with no place for the pointer is E_INVALIDARG");
  max_length = length = 0;
  check(IMFMediaBuffer_Lock(buffer, &data, &max_length, &length) == S_OK && data && max_length == 1024 && length == 10, "Lock gives the memory and both lengths");
  check(IMFMediaBuffer_Lock(buffer, &data2, NULL, NULL) == S_OK && data2 == data, "a second Lock gives the same memory");
  if (data) memset(data, 0x5a, 1024);
  check(IMFMediaBuffer_Unlock(buffer) == S_OK && IMFMediaBuffer_Unlock(buffer) == S_OK, "Unlock twice");
  check_hr(IMFMediaBuffer_QueryInterface(buffer, &IID_IMF2DBuffer, (void **)&picture), E_NOINTERFACE, "a memory buffer is no IMF2DBuffer");
  check(IMFMediaBuffer_Release(buffer) == 0, "the buffer's last reference");

  check_hr(MFCreateAlignedMemoryBuffer(200, MF_64_BYTE_ALIGNMENT, &buffer), S_OK, "MFCreateAlignedMemoryBuffer");
  if (buffer) {
    check(IMFMediaBuffer_Lock(buffer, &data, &max_length, NULL) == S_OK && !((ULONG_PTR)data & 63) && max_length == 200, "its memory is at a multiple of 64 bytes");
    IMFMediaBuffer_Unlock(buffer);
    IMFMediaBuffer_Release(buffer);
  }

  /* A wrapper */
  MFCreateMemoryBuffer(100, &buffer);
  IMFMediaBuffer_Lock(buffer, &data, NULL, NULL);
  for (int i = 0; i < 100; ++i) data[i] = (BYTE)i;
  IMFMediaBuffer_Unlock(buffer);
  IMFMediaBuffer_SetCurrentLength(buffer, 100);
  check_hr(MFCreateMediaBufferWrapper(buffer, 10, 20, &wrapper), S_OK, "MFCreateMediaBufferWrapper");
  if (wrapper) {
    check(IMFMediaBuffer_GetCurrentLength(wrapper, &length) == S_OK && length == 20, "the wrapper's current length is the length given");
    check(IMFMediaBuffer_GetMaxLength(wrapper, &max_length) == S_OK && max_length == 90, "its maximum is what the buffer has after the offset");
    check(IMFMediaBuffer_Lock(wrapper, &data2, &max_length, &length) == S_OK && data2 == data + 10 && data2[0] == 10 && data2[19] == 29 && length == 20,
          "Lock gives the buffer's memory from the offset on");
    if (data2) data2[0] = 0xee;
    IMFMediaBuffer_Unlock(wrapper);
    check(data[10] == 0xee, "what is written through the wrapper is in the buffer");
    IMFMediaBuffer_Release(wrapper);
  }
  check(IMFMediaBuffer_Release(buffer) == 0, "the wrapper let go of the buffer");

  /* A picture in memory: NV12 */
  check_hr(MFCreate2DMediaBuffer(64, 48, FOURCC4('N', 'V', '1', '2'), TRUE, &buffer), MF_E_INVALIDMEDIATYPE, "MFCreate2DMediaBuffer refuses a bottom-up YUV picture");
  check_hr(MFCreate2DMediaBuffer(64, 48, FOURCC4('Q', 'Q', 'Q', 'Q'), FALSE, &buffer), MF_E_INVALIDMEDIATYPE, "MFCreate2DMediaBuffer refuses a format it does not know");
  check_hr(MFCreate2DMediaBuffer(60, 48, FOURCC4('N', 'V', '1', '2'), FALSE, &buffer), S_OK, "MFCreate2DMediaBuffer NV12 60x48");
  if (buffer) {
    check(IMFMediaBuffer_QueryInterface(buffer, &IID_IMF2DBuffer, (void **)&picture) == S_OK && picture, "it is an IMF2DBuffer");
    check(IMFMediaBuffer_QueryInterface(buffer, &IID_IMF2DBuffer2, (void **)&picture2) == S_OK && picture2, "... and an IMF2DBuffer2");
    check(IMFMediaBuffer_QueryInterface(buffer, &IID_IMFGetService, (void **)&service) == S_OK && service, "... and an IMFGetService");
    if (service) IMFGetService_Release(service);
    check(IMFMediaBuffer_GetCurrentLength(buffer, &length) == S_OK && length == 0, "its current length starts at zero");
    check(IMFMediaBuffer_GetMaxLength(buffer, &max_length) == S_OK && max_length == 64 * 72, "its maximum length is the padded rows: 64 bytes by 72 rows");
    if (picture && picture2) {
      check(IMF2DBuffer_GetContiguousLength(picture, &length) == S_OK && length == 60 * 72, "GetContiguousLength is the unpadded picture: 60 by 72");
      check(IMF2DBuffer_IsContiguousFormat(picture, &flag) == S_OK && !flag, "IsContiguousFormat: no");
      check_hr(IMF2DBuffer_GetScanline0AndPitch(picture, &data, &pitch), E_WAS_UNLOCKED, "GetScanline0AndPitch of an unlocked buffer is ERROR_WAS_UNLOCKED");
      check_hr(IMF2DBuffer_Unlock2D(picture), E_WAS_UNLOCKED, "Unlock2D of an unlocked buffer is ERROR_WAS_UNLOCKED");
      check(IMF2DBuffer_Lock2D(picture, &data, &pitch) == S_OK && data && pitch == 64, "Lock2D: the pitch is the width padded to 64");
      check(IMF2DBuffer_GetScanline0AndPitch(picture, &data2, &pitch) == S_OK && data2 == data && pitch == 64, "GetScanline0AndPitch while locked");
      check_hr(IMFMediaBuffer_Lock(buffer, &data2, NULL, NULL), MF_E_INVALIDREQUEST, "Lock while the picture is locked as 2D is MF_E_INVALIDREQUEST");
      /* luma row r is r, chroma row r is 100 + r */
      if (data) {
        for (int row = 0; row < 48; ++row) memset(data + row * 64, row, 60);
        for (int row = 0; row < 24; ++row) memset(data + (48 + row) * 64, 100 + row, 60);
      }
      check_hr(IMF2DBuffer_Unlock2D(picture), S_OK, "Unlock2D");
      max_length = length = 0;
      hr = IMFMediaBuffer_Lock(buffer, &data2, &max_length, &length);
      check(hr == S_OK && data2 && max_length == 60 * 72 && length == 60 * 72, "Lock gives the contiguous picture");
      if (hr == S_OK) {
        check(data2[0] == 0 && data2[59] == 0 && data2[60] == 1 && data2[47 * 60 + 59] == 47 && data2[48 * 60] == 100 && data2[71 * 60 + 59] == 123,
              "... whose rows follow each other without the padding");
        check_hr(IMF2DBuffer_Lock2D(picture, &data, &pitch), MF_E_UNEXPECTED, "Lock2D while the contiguous copy is out is MF_E_UNEXPECTED");
        data2[61] = 0xcc;
        check_hr(IMFMediaBuffer_Unlock(buffer), S_OK, "Unlock");
      }
      IMF2DBuffer_Lock2D(picture, &data, &pitch);
      check(data && data[64 + 1] == 0xcc && data[64] == 1, "what was written to the contiguous copy is in the picture's rows after Unlock");
      IMF2DBuffer_Unlock2D(picture);
      BYTE *copy = malloc(60 * 72);
      check_hr(IMF2DBuffer_ContiguousCopyTo(picture, copy, 60 * 72 - 1), E_INVALIDARG, "ContiguousCopyTo a block that is too small is E_INVALIDARG");
      check(IMF2DBuffer_ContiguousCopyTo(picture, copy, 60 * 72) == S_OK && copy[61] == 0xcc && copy[47 * 60] == 47 && copy[48 * 60] == 100, "ContiguousCopyTo");
      memset(copy, 0x33, 60 * 72);
      check_hr(IMF2DBuffer_ContiguousCopyFrom(picture, copy, 60 * 72), S_OK, "ContiguousCopyFrom");
      IMF2DBuffer_Lock2D(picture, &data, &pitch);
      check(data && data[0] == 0x33 && data[59] == 0x33 && data[71 * 64 + 59] == 0x33, "... fills the rows");
      IMF2DBuffer_Unlock2D(picture);
      free(copy);
      check_hr(IMF2DBuffer2_Lock2DSize(picture2, MF2DBuffer_LockFlags_Read, &data, &pitch, &start, &length), S_OK, "Lock2DSize for reading");
      check(data == start && pitch == 64 && length == 64 * 72, "... gives the start and the size of the picture's memory");
      IMF2DBuffer2_Unlock2D(picture2);
    }
    if (picture) IMF2DBuffer_Release(picture);
    if (picture2) IMF2DBuffer2_Release(picture2);
    check(IMFMediaBuffer_Release(buffer) == 0, "the picture's last reference");
  }

  /* RGB32, top-down and bottom-up */
  picture2 = NULL;
  check_hr(MFCreate2DMediaBuffer(13, 7, D3DFMT_X8R8G8B8, FALSE, &buffer), S_OK, "MFCreate2DMediaBuffer RGB32 13x7, top-down");
  if (buffer) {
    IMFMediaBuffer_QueryInterface(buffer, &IID_IMF2DBuffer2, (void **)&picture2);
    check(picture2 && IMF2DBuffer2_Lock2DSize(picture2, MF2DBuffer_LockFlags_ReadWrite, &data, &pitch, &start, &length) == S_OK && pitch == 64 && data == start &&
            length == 64 * 7,
          "its 52-byte rows are padded to 64, the first row first");
    if (picture2) {
      IMF2DBuffer2_Unlock2D(picture2);
      check(IMF2DBuffer2_GetContiguousLength(picture2, &length) == S_OK && length == 13 * 4 * 7, "GetContiguousLength is 13 * 4 * 7");
      IMF2DBuffer2_Release(picture2);
    }
    IMFMediaBuffer_Release(buffer);
  }
  picture2 = NULL;
  check_hr(MFCreate2DMediaBuffer(13, 7, D3DFMT_X8R8G8B8, TRUE, &buffer), S_OK, "MFCreate2DMediaBuffer RGB32 13x7, bottom-up");
  if (buffer) {
    IMFMediaBuffer_QueryInterface(buffer, &IID_IMF2DBuffer2, (void **)&picture2);
    check(picture2 && IMF2DBuffer2_Lock2DSize(picture2, MF2DBuffer_LockFlags_ReadWrite, &data, &pitch, &start, &length) == S_OK && pitch == -64 &&
            data == start + 64 * 6,
          "the pitch is negative and the first row is the last in memory");
    if (picture2) {
      IMF2DBuffer2_Unlock2D(picture2);
      IMF2DBuffer2_Release(picture2);
    }
    IMFMediaBuffer_Release(buffer);
  }

  /* A buffer for a media type */
  IMFMediaType *type = NULL;
  WAVEFORMATEX wave = {WAVE_FORMAT_PCM, 2, 44100, 176400, 4, 16, 0};
  MFCreateMediaType(&type);
  MFInitMediaTypeFromWaveFormatEx(type, &wave, sizeof wave);
  check(MFCreateMediaBufferFromMediaType(type, 10000000, 0, 0, &buffer) == S_OK && buffer && IMFMediaBuffer_GetMaxLength(buffer, &max_length) == S_OK && max_length == 176400,
        "MFCreateMediaBufferFromMediaType: one second of 44.1 kHz stereo PCM is 176400 bytes");
  if (buffer) IMFMediaBuffer_Release(buffer);
  buffer = NULL;
  check(MFCreateMediaBufferFromMediaType(type, 0, 4000, 0, &buffer) == S_OK && buffer && IMFMediaBuffer_GetMaxLength(buffer, &max_length) == S_OK && max_length == 4000,
        "... and at least the minimum length asked for");
  if (buffer) IMFMediaBuffer_Release(buffer);
  IMFMediaType_Release(type);
  MFCreateMediaType(&type);
  IMFMediaType_SetGUID(type, &MF_MT_MAJOR_TYPE, &MFMediaType_Video);
  IMFMediaType_SetGUID(type, &MF_MT_SUBTYPE, &MFVideoFormat_RGB32);
  IMFMediaType_SetUINT64(type, &MF_MT_FRAME_SIZE, (UINT64)64 << 32 | 48);
  buffer = NULL;
  picture = NULL;
  check(MFCreateMediaBufferFromMediaType(type, 0, 0, 0, &buffer) == S_OK && buffer && IMFMediaBuffer_QueryInterface(buffer, &IID_IMF2DBuffer, (void **)&picture) == S_OK &&
          IMF2DBuffer_GetContiguousLength(picture, &length) == S_OK && length == 64 * 48 * 4,
        "MFCreateMediaBufferFromMediaType for a video type gives a picture of its frame size");
  if (picture) IMF2DBuffer_Release(picture);
  if (buffer) IMFMediaBuffer_Release(buffer);
  IMFMediaType_Release(type);

  /* A Direct3D 11 texture */
  if (!g_device) {
    check(0, "a Direct3D 11 device for the texture buffers");
    return;
  }
  ID3D11Texture2D *texture = make_texture(64, 32);
  check(texture != NULL, "a 64x32 B8G8R8A8 texture");
  if (!texture) return;
  buffer = NULL;
  check_hr(MFCreateDXGISurfaceBuffer(&IID_ID3D11Texture2D, (IUnknown *)texture, 0, FALSE, &buffer), S_OK, "MFCreateDXGISurfaceBuffer");
  if (buffer) {
    IMFDXGIBuffer *dxgi = NULL;
    Thing thing;
    thing_init(&thing);
    check(IMFMediaBuffer_GetMaxLength(buffer, &max_length) == S_OK && max_length == 64 * 32 * 4, "its maximum length is the picture's size");
    check(IMFMediaBuffer_QueryInterface(buffer, &IID_IMFDXGIBuffer, (void **)&dxgi) == S_OK && dxgi, "it is an IMFDXGIBuffer");
    if (dxgi) {
      ID3D11Texture2D *resource = NULL;
      UINT index = 99;
      IUnknown *unknown = NULL;
      check(IMFDXGIBuffer_GetResource(dxgi, &IID_ID3D11Texture2D, (void **)&resource) == S_OK && resource == texture, "GetResource gives the texture");
      if (resource) ID3D11Texture2D_Release(resource);
      check(IMFDXGIBuffer_GetSubresourceIndex(dxgi, &index) == S_OK && index == 0, "GetSubresourceIndex");
      check_hr(IMFDXGIBuffer_GetUnknown(dxgi, &IID_IMFDXGIBuffer, &IID_IUnknown, (void **)&unknown), MF_E_NOT_FOUND, "GetUnknown of a GUID nothing was set for is MF_E_NOT_FOUND");
      check_hr(IMFDXGIBuffer_SetUnknown(dxgi, &IID_IMFDXGIBuffer, &thing.iface), S_OK, "SetUnknown");
      check_hr(IMFDXGIBuffer_SetUnknown(dxgi, &IID_IMFDXGIBuffer, &thing.iface), HRESULT_FROM_WIN32(ERROR_OBJECT_ALREADY_EXISTS), "SetUnknown for a GUID that has an object");
      check(IMFDXGIBuffer_GetUnknown(dxgi, &IID_IMFDXGIBuffer, &IID_IUnknown, (void **)&unknown) == S_OK && unknown == &thing.iface, "GetUnknown");
      if (unknown) IUnknown_Release(unknown);
      check_hr(IMFDXGIBuffer_SetUnknown(dxgi, &IID_IMFDXGIBuffer, NULL), S_OK, "SetUnknown(NULL) takes the object away");
      check(thing.ref == 1, "... and releases it");
      check_hr(IMFDXGIBuffer_GetUnknown(dxgi, &IID_IMFDXGIBuffer, &IID_IUnknown, (void **)&unknown), MF_E_NOT_FOUND, "GetUnknown after that");
      IMFDXGIBuffer_Release(dxgi);
    }
    picture = NULL;
    IMFMediaBuffer_QueryInterface(buffer, &IID_IMF2DBuffer, (void **)&picture);
    check(picture && IMF2DBuffer_Lock2D(picture, &data, &pitch) == S_OK && data && pitch >= 64 * 4, "Lock2D of the texture buffer");
    if (picture && data) {
      for (int row = 0; row < 32; ++row)
        for (int x = 0; x < 64; ++x) ((UINT32 *)(data + row * pitch))[x] = 0xff000000u | (UINT32)row << 8 | (UINT32)x;
      check_hr(IMF2DBuffer_Unlock2D(picture), S_OK, "Unlock2D writes the pixels to the texture");
    }
    if (picture) IMF2DBuffer_Release(picture);
    IMFMediaBuffer_Release(buffer);
    /* (read back through a second buffer over the same texture, as a contiguous copy) */
    buffer = NULL;
    MFCreateDXGISurfaceBuffer(&IID_ID3D11Texture2D, (IUnknown *)texture, 0, FALSE, &buffer);
    if (buffer) {
      hr = IMFMediaBuffer_Lock(buffer, &data, &max_length, &length);
      check(hr == S_OK && data && length == 64 * 32 * 4, "Lock of another buffer over the same texture");
      if (hr == S_OK) {
        const UINT32 *pixels = (const UINT32 *)data;
        check(pixels[0] == 0xff000000u && pixels[63] == 0xff00003fu && pixels[64] == 0xff000100u && pixels[31 * 64 + 63] == 0xff001f3fu,
              "... reads the pixels the first buffer wrote");
        IMFMediaBuffer_Unlock(buffer);
      }
      IMFMediaBuffer_Release(buffer);
    }
    buffer = NULL;
    check_hr(MFCreateDXGISurfaceBuffer(&IID_ID3D11Texture2D, (IUnknown *)texture, 1, FALSE, &buffer), E_INVALIDARG, "MFCreateDXGISurfaceBuffer of a subresource the texture has not");
  }
  ID3D11Texture2D_Release(texture);
}

/* ---- 5. Samples ---- */

static void tracked_released(Callback *c, IMFAsyncResult *result) { keep_result(c, result); }

typedef struct Notify {
  IMFVideoSampleAllocatorNotify iface;
  LONG released;
  HANDLE event;
} Notify;
static HRESULT WINAPI notify_QueryInterface(IMFVideoSampleAllocatorNotify *iface, REFIID riid, void **out) {
  if (IsEqualGUID(riid, &IID_IMFVideoSampleAllocatorNotify) || IsEqualGUID(riid, &IID_IUnknown)) {
    *out = iface;
    return S_OK;
  }
  *out = NULL;
  return E_NOINTERFACE;
}
static ULONG WINAPI notify_AddRef(IMFVideoSampleAllocatorNotify *iface) { return 2; }
static ULONG WINAPI notify_Release(IMFVideoSampleAllocatorNotify *iface) { return 1; }
static HRESULT WINAPI notify_NotifyRelease(IMFVideoSampleAllocatorNotify *iface) {
  Notify *me = (Notify *)iface;
  InterlockedIncrement(&me->released);
  SetEvent(me->event);
  return S_OK;
}
static const IMFVideoSampleAllocatorNotifyVtbl notify_vtbl = {notify_QueryInterface, notify_AddRef, notify_Release, notify_NotifyRelease};

static void test_samples(void) {
  IMFSample *sample = NULL;
  IMFMediaBuffer *b1 = NULL, *b2 = NULL, *buffer = NULL, *small = NULL;
  LONGLONG time = 0;
  DWORD count = 99, length = 99, flags = 99;
  UINT32 u32 = 0;
  BYTE *data = NULL;

  check_hr(MFCreateSample(&sample), S_OK, "MFCreateSample");
  if (!sample) return;
  check_hr(IMFSample_GetSampleTime(sample, &time), MF_E_NO_SAMPLE_TIMESTAMP, "GetSampleTime of a sample with no time is MF_E_NO_SAMPLE_TIMESTAMP");
  check_hr(IMFSample_GetSampleDuration(sample, &time), MF_E_NO_SAMPLE_DURATION, "GetSampleDuration of a sample with no duration is MF_E_NO_SAMPLE_DURATION");
  check(IMFSample_SetSampleTime(sample, 12345) == S_OK && IMFSample_GetSampleTime(sample, &time) == S_OK && time == 12345, "SetSampleTime and GetSampleTime");
  check(IMFSample_SetSampleDuration(sample, 678) == S_OK && IMFSample_GetSampleDuration(sample, &time) == S_OK && time == 678, "SetSampleDuration and GetSampleDuration");
  check(IMFSample_GetSampleFlags(sample, &flags) == S_OK && flags == 0 && IMFSample_SetSampleFlags(sample, 0x123) == S_OK && IMFSample_GetSampleFlags(sample, &flags) == S_OK &&
          flags == 0x123,
        "the sample's flags");
  check(IMFSample_SetUINT32(sample, &MFSampleExtension_CleanPoint, 1) == S_OK && IMFSample_GetUINT32(sample, &MFSampleExtension_CleanPoint, &u32) == S_OK && u32 == 1,
        "a sample is an attribute store");
  check(IMFSample_GetBufferCount(sample, &count) == S_OK && count == 0, "a new sample has no buffers");
  check(IMFSample_GetTotalLength(sample, &length) == S_OK && length == 0, "... and a total length of zero");
  check_hr(IMFSample_ConvertToContiguousBuffer(sample, &buffer), E_UNEXPECTED, "ConvertToContiguousBuffer with no buffer is E_UNEXPECTED");
  check_hr(IMFSample_AddBuffer(sample, NULL), E_INVALIDARG, "AddBuffer(NULL) is E_INVALIDARG");
  check_hr(IMFSample_GetBufferByIndex(sample, 0, &buffer), E_INVALIDARG, "GetBufferByIndex past the end is E_INVALIDARG");

  MFCreateMemoryBuffer(16, &b1);
  MFCreateMemoryBuffer(16, &b2);
  IMFMediaBuffer_Lock(b1, &data, NULL, NULL);
  memcpy(data, "abc", 3);
  IMFMediaBuffer_Unlock(b1);
  IMFMediaBuffer_SetCurrentLength(b1, 3);
  IMFMediaBuffer_Lock(b2, &data, NULL, NULL);
  memcpy(data, "defgh", 5);
  IMFMediaBuffer_Unlock(b2);
  IMFMediaBuffer_SetCurrentLength(b2, 5);
  check(IMFSample_AddBuffer(sample, b1) == S_OK && IMFSample_AddBuffer(sample, b2) == S_OK && IMFSample_GetBufferCount(sample, &count) == S_OK && count == 2, "AddBuffer twice");
  check(IMFSample_GetTotalLength(sample, &length) == S_OK && length == 8, "GetTotalLength adds the current lengths");
  check(IMFSample_GetBufferByIndex(sample, 1, &buffer) == S_OK && buffer == b2, "GetBufferByIndex");
  if (buffer) IMFMediaBuffer_Release(buffer);
  MFCreateMemoryBuffer(7, &small);
  check_hr(IMFSample_CopyToBuffer(sample, small), MF_E_BUFFERTOOSMALL, "CopyToBuffer into a buffer that is too small is MF_E_BUFFERTOOSMALL");
  IMFMediaBuffer_Release(small);
  MFCreateMemoryBuffer(32, &small);
  check(IMFSample_CopyToBuffer(sample, small) == S_OK && IMFMediaBuffer_GetCurrentLength(small, &length) == S_OK && length == 8 &&
          IMFMediaBuffer_Lock(small, &data, NULL, NULL) == S_OK && !memcmp(data, "abcdefgh", 8),
        "CopyToBuffer copies every buffer in order and sets the length");
  IMFMediaBuffer_Unlock(small);
  IMFMediaBuffer_Release(small);
  buffer = NULL;
  check(IMFSample_ConvertToContiguousBuffer(sample, &buffer) == S_OK && buffer && buffer != b1 && buffer != b2, "ConvertToContiguousBuffer of two buffers makes a new one");
  if (buffer) {
    check(IMFMediaBuffer_GetCurrentLength(buffer, &length) == S_OK && length == 8 && IMFMediaBuffer_Lock(buffer, &data, NULL, NULL) == S_OK && !memcmp(data, "abcdefgh", 8),
          "... that holds the data of both");
    IMFMediaBuffer_Unlock(buffer);
    IMFMediaBuffer *again = NULL;
    check(IMFSample_GetBufferCount(sample, &count) == S_OK && count == 1 && IMFSample_ConvertToContiguousBuffer(sample, &again) == S_OK && again == buffer,
          "the sample now has that one buffer, and converting again returns it");
    if (again) IMFMediaBuffer_Release(again);
    IMFMediaBuffer_Release(buffer);
  }
  check(IMFMediaBuffer_Release(b1) == 0 && IMFMediaBuffer_Release(b2) == 0, "the sample let go of the two it replaced");
  check_hr(IMFSample_RemoveBufferByIndex(sample, 5), E_INVALIDARG, "RemoveBufferByIndex past the end is E_INVALIDARG");
  check(IMFSample_RemoveBufferByIndex(sample, 0) == S_OK && IMFSample_GetBufferCount(sample, &count) == S_OK && count == 0, "RemoveBufferByIndex");
  MFCreateMemoryBuffer(4, &b1);
  IMFSample_AddBuffer(sample, b1);
  check(IMFSample_RemoveAllBuffers(sample) == S_OK && IMFSample_GetBufferCount(sample, &count) == S_OK && count == 0 && IMFMediaBuffer_Release(b1) == 0, "RemoveAllBuffers");
  check(IMFSample_Release(sample) == 0, "the sample's last reference");

  /* A tracked sample */
  IMFTrackedSample *tracked = NULL;
  Callback cb;
  callback_init(&cb, tracked_released);
  check_hr(MFCreateTrackedSample(&tracked), S_OK, "MFCreateTrackedSample");
  if (tracked) {
    sample = NULL;
    check(IMFTrackedSample_QueryInterface(tracked, &IID_IMFSample, (void **)&sample) == S_OK && sample, "a tracked sample is an IMFSample");
    check_hr(IMFTrackedSample_SetAllocator(tracked, &cb.iface, NULL), S_OK, "SetAllocator");
    check_hr(IMFTrackedSample_SetAllocator(tracked, &cb.iface, NULL), MF_E_NOTACCEPTING, "a second SetAllocator is MF_E_NOTACCEPTING");
    IMFTrackedSample_Release(tracked);
    check(cb.invoked == 0, "the callback is not invoked while a reference is out");
    if (sample) IMFSample_Release(sample);
    check(callback_wait(&cb, 5000), "releasing the last reference invokes the allocator's callback");
    if (cb.last) {
      IUnknown *object = NULL;
      check(IMFAsyncResult_GetObject(cb.last, &object) == S_OK && object == (IUnknown *)sample, "... with the sample as the result's object");
      if (object) IUnknown_Release(object);
      IMFAsyncResult_Release(cb.last);
      cb.last = NULL;
    }
  }
  CloseHandle(cb.event);

  /* The video sample allocator, in memory */
  IMFVideoSampleAllocatorEx *allocator = NULL;
  IMFVideoSampleAllocatorCallback *allocator_callback = NULL;
  IMFMediaType *type = NULL, *audio = NULL;
  IMFSample *s1 = NULL, *s2 = NULL, *s3 = NULL;
  LONG free_count = -1;
  Notify notify = {{(IMFVideoSampleAllocatorNotifyVtbl *)&notify_vtbl}, 0, CreateEventW(NULL, FALSE, FALSE, NULL)};
  WAVEFORMATEX wave = {WAVE_FORMAT_PCM, 2, 44100, 176400, 4, 16, 0};
  check_hr(MFCreateVideoSampleAllocatorEx(&IID_IMFVideoSampleAllocatorEx, (void **)&allocator), S_OK, "MFCreateVideoSampleAllocatorEx");
  if (!allocator) return;
  check(IMFVideoSampleAllocatorEx_QueryInterface(allocator, &IID_IMFVideoSampleAllocatorCallback, (void **)&allocator_callback) == S_OK && allocator_callback,
        "the allocator is an IMFVideoSampleAllocatorCallback");
  IMFVideoSampleAllocator *plain = NULL;
  check(IMFVideoSampleAllocatorEx_QueryInterface(allocator, &IID_IMFVideoSampleAllocator, (void **)&plain) == S_OK && plain, "... and an IMFVideoSampleAllocator");
  if (plain) IMFVideoSampleAllocator_Release(plain);
  check_hr(IMFVideoSampleAllocatorEx_AllocateSample(allocator, &s1), MF_E_NOT_INITIALIZED, "AllocateSample before the allocator is initialized is MF_E_NOT_INITIALIZED");
  MFCreateMediaType(&audio);
  MFInitMediaTypeFromWaveFormatEx(audio, &wave, sizeof wave);
  check_hr(IMFVideoSampleAllocatorEx_InitializeSampleAllocator(allocator, 2, audio), MF_E_INVALIDMEDIATYPE, "InitializeSampleAllocator with an audio type is MF_E_INVALIDMEDIATYPE");
  IMFMediaType_Release(audio);
  MFCreateMediaType(&type);
  IMFMediaType_SetGUID(type, &MF_MT_MAJOR_TYPE, &MFMediaType_Video);
  IMFMediaType_SetGUID(type, &MF_MT_SUBTYPE, &MFVideoFormat_NV12);
  IMFMediaType_SetUINT64(type, &MF_MT_FRAME_SIZE, (UINT64)64 << 32 | 48);
  check_hr(IMFVideoSampleAllocatorEx_InitializeSampleAllocatorEx(allocator, 3, 2, NULL, type), E_INVALIDARG, "InitializeSampleAllocatorEx with more initial samples than the maximum");
  check_hr(IMFVideoSampleAllocatorEx_InitializeSampleAllocator(allocator, 2, type), S_OK, "InitializeSampleAllocator for two NV12 pictures");
  if (allocator_callback) {
    check_hr(IMFVideoSampleAllocatorCallback_SetCallback(allocator_callback, &notify.iface), S_OK, "SetCallback");
    check(IMFVideoSampleAllocatorCallback_GetFreeSampleCount(allocator_callback, &free_count) == S_OK && free_count == 2, "GetFreeSampleCount: two");
  }
  check(IMFVideoSampleAllocatorEx_AllocateSample(allocator, &s1) == S_OK && s1 && IMFVideoSampleAllocatorEx_AllocateSample(allocator, &s2) == S_OK && s2 && s1 != s2,
        "AllocateSample twice gives two samples");
  check_hr(IMFVideoSampleAllocatorEx_AllocateSample(allocator, &s3), MF_E_SAMPLEALLOCATOR_EMPTY, "a third is MF_E_SAMPLEALLOCATOR_EMPTY");
  if (allocator_callback) check(IMFVideoSampleAllocatorCallback_GetFreeSampleCount(allocator_callback, &free_count) == S_OK && free_count == 0, "GetFreeSampleCount: none");
  if (s1) {
    IMF2DBuffer *picture = NULL;
    buffer = NULL;
    check(IMFSample_GetBufferCount(s1, &count) == S_OK && count == 1 && IMFSample_GetBufferByIndex(s1, 0, &buffer) == S_OK &&
            IMFMediaBuffer_QueryInterface(buffer, &IID_IMF2DBuffer, (void **)&picture) == S_OK && IMF2DBuffer_GetContiguousLength(picture, &length) == S_OK &&
            length == 64 * 72,
          "a sample holds one NV12 picture of the type's frame size");
    if (picture) IMF2DBuffer_Release(picture);
    if (buffer) IMFMediaBuffer_Release(buffer);
    IMFSample_Release(s1);
    check(WaitForSingleObject(notify.event, 5000) == WAIT_OBJECT_0 && notify.released == 1, "releasing a sample tells the IMFVideoSampleAllocatorNotify");
    if (allocator_callback) check(IMFVideoSampleAllocatorCallback_GetFreeSampleCount(allocator_callback, &free_count) == S_OK && free_count == 1, "GetFreeSampleCount: one again");
    s3 = NULL;
    check(IMFVideoSampleAllocatorEx_AllocateSample(allocator, &s3) == S_OK && s3 == s1, "AllocateSample gives the released sample out again");
    if (s3) IMFSample_Release(s3);
    WaitForSingleObject(notify.event, 5000);
  }
  if (s2) {
    IMFSample_Release(s2);
    WaitForSingleObject(notify.event, 5000);
  }
  if (allocator_callback) check(IMFVideoSampleAllocatorCallback_GetFreeSampleCount(allocator_callback, &free_count) == S_OK && free_count == 2, "all samples are back");
  check_hr(IMFVideoSampleAllocatorEx_UninitializeSampleAllocator(allocator), S_OK, "UninitializeSampleAllocator");
  check_hr(IMFVideoSampleAllocatorEx_AllocateSample(allocator, &s1), MF_E_NOT_INITIALIZED, "AllocateSample after that is MF_E_NOT_INITIALIZED");

  /* ... and on a Direct3D 11 device */
  if (g_device) {
    IMFDXGIDeviceManager *manager = NULL;
    Thing thing;
    UINT token = 0;
    thing_init(&thing);
    MFCreateDXGIDeviceManager(&token, &manager);
    IMFDXGIDeviceManager_ResetDevice(manager, (IUnknown *)g_device, token);
    check_hr(IMFVideoSampleAllocatorEx_SetDirectXManager(allocator, &thing.iface), E_NOINTERFACE, "SetDirectXManager refuses an object that is no device manager");
    check_hr(IMFVideoSampleAllocatorEx_SetDirectXManager(allocator, (IUnknown *)manager), S_OK, "SetDirectXManager with a DXGI device manager");
    IMFMediaType_SetGUID(type, &MF_MT_SUBTYPE, &MFVideoFormat_ARGB32);
    check_hr(IMFVideoSampleAllocatorEx_InitializeSampleAllocatorEx(allocator, 1, 2, NULL, type), S_OK, "InitializeSampleAllocatorEx: one sample now, two at most");
    if (allocator_callback) check(IMFVideoSampleAllocatorCallback_GetFreeSampleCount(allocator_callback, &free_count) == S_OK && free_count == 2, "GetFreeSampleCount counts the one not made yet");
    s1 = s2 = s3 = NULL;
    check(IMFVideoSampleAllocatorEx_AllocateSample(allocator, &s1) == S_OK && s1 && IMFVideoSampleAllocatorEx_AllocateSample(allocator, &s2) == S_OK && s2,
          "AllocateSample twice (the second sample is made on demand)");
    check_hr(IMFVideoSampleAllocatorEx_AllocateSample(allocator, &s3), MF_E_SAMPLEALLOCATOR_EMPTY, "a third is MF_E_SAMPLEALLOCATOR_EMPTY");
    if (s1) {
      IMFDXGIBuffer *dxgi = NULL;
      ID3D11Texture2D *texture = NULL;
      D3D11_TEXTURE2D_DESC desc;
      buffer = NULL;
      memset(&desc, 0, sizeof desc);
      check(IMFSample_GetBufferByIndex(s1, 0, &buffer) == S_OK && IMFMediaBuffer_QueryInterface(buffer, &IID_IMFDXGIBuffer, (void **)&dxgi) == S_OK &&
              IMFDXGIBuffer_GetResource(dxgi, &IID_ID3D11Texture2D, (void **)&texture) == S_OK && texture,
            "the sample's buffer is a texture of the manager's device");
      if (texture) {
        ID3D11Texture2D_GetDesc(texture, &desc);
        check(desc.Width == 64 && desc.Height == 48 && desc.Format == DXGI_FORMAT_B8G8R8A8_UNORM, "... 64 by 48, B8G8R8A8");
        ID3D11Texture2D_Release(texture);
      }
      if (dxgi) IMFDXGIBuffer_Release(dxgi);
      if (buffer) IMFMediaBuffer_Release(buffer);
      IMFSample_Release(s1);
      WaitForSingleObject(notify.event, 5000);
    }
    if (s2) {
      IMFSample_Release(s2);
      WaitForSingleObject(notify.event, 5000);
    }
    IMFVideoSampleAllocatorEx_UninitializeSampleAllocator(allocator);
    IMFVideoSampleAllocatorEx_SetDirectXManager(allocator, NULL);
    check(IMFDXGIDeviceManager_Release(manager) == 0, "the allocator let go of the device manager");
  }
  IMFMediaType_Release(type);
  if (allocator_callback) {
    IMFVideoSampleAllocatorCallback_SetCallback(allocator_callback, NULL);
    IMFVideoSampleAllocatorCallback_Release(allocator_callback);
  }
  for (int i = 0; i < 100; ++i) {      /* (the last tracking results are released by the work queue's thread) */
    IMFVideoSampleAllocatorEx_AddRef(allocator);
    if (IMFVideoSampleAllocatorEx_Release(allocator) == 1) break;
    Sleep(10);
  }
  check(IMFVideoSampleAllocatorEx_Release(allocator) == 0, "the allocator's last reference");
  CloseHandle(notify.event);
}

/* ---- 6. Collections, events, asynchronous results ---- */

static void got_event(Callback *c, IMFAsyncResult *result) {
  IMFMediaEventQueue *queue = c->context;
  IMFMediaEvent *event = NULL;
  MediaEventType type = 0;
  if (IMFMediaEventQueue_EndGetEvent(queue, result, &event) == S_OK && event) {
    IMFMediaEvent_GetType(event, &type);
    c->value = (LONG)type;
    IMFMediaEvent_Release(event);
  } else c->value = -1;
}
static DWORD WINAPI blocking_get_event(void *context) {
  IMFMediaEventQueue *queue = context;
  IMFMediaEvent *event = NULL;
  MediaEventType type = 0;
  const HRESULT hr = IMFMediaEventQueue_GetEvent(queue, 0, &event);
  if (hr != S_OK) return (DWORD)hr;
  IMFMediaEvent_GetType(event, &type);
  IMFMediaEvent_Release(event);
  return (DWORD)type;
}

static void test_events(void) {
  /* A collection */
  IMFCollection *collection = NULL;
  IUnknown *element = NULL;
  Thing t1, t2, t3;
  DWORD count = 99;
  thing_init(&t1);
  thing_init(&t2);
  thing_init(&t3);
  check_hr(MFCreateCollection(&collection), S_OK, "MFCreateCollection");
  if (collection) {
    check(IMFCollection_GetElementCount(collection, &count) == S_OK && count == 0, "a new collection is empty");
    check_hr(IMFCollection_GetElement(collection, 0, &element), E_INVALIDARG, "GetElement past the end is E_INVALIDARG");
    check(IMFCollection_AddElement(collection, &t1.iface) == S_OK && IMFCollection_AddElement(collection, &t2.iface) == S_OK && t1.ref == 2 && t2.ref == 2, "AddElement holds references");
    check(IMFCollection_InsertElementAt(collection, 1, &t3.iface) == S_OK && IMFCollection_GetElementCount(collection, &count) == S_OK && count == 3, "InsertElementAt in the middle");
    check(IMFCollection_GetElement(collection, 1, &element) == S_OK && element == &t3.iface, "... puts the element there");
    if (element) IUnknown_Release(element);
    check(IMFCollection_GetElement(collection, 2, &element) == S_OK && element == &t2.iface, "... and moves the later ones up");
    if (element) IUnknown_Release(element);
    check(IMFCollection_RemoveElement(collection, 0, &element) == S_OK && element == &t1.iface && t1.ref == 2, "RemoveElement hands the element over with its reference");
    if (element) IUnknown_Release(element);
    check(IMFCollection_InsertElementAt(collection, 4, &t1.iface) == S_OK && IMFCollection_GetElementCount(collection, &count) == S_OK && count == 5,
          "InsertElementAt past the end lengthens the collection");
    element = &t1.iface;
    check(IMFCollection_GetElement(collection, 3, &element) == S_OK && element == NULL, "... with null elements between");
    check(IMFCollection_AddElement(collection, NULL) == S_OK && IMFCollection_GetElementCount(collection, &count) == S_OK && count == 6, "a null element can be added");
    check_hr(IMFCollection_RemoveElement(collection, 9, &element), E_INVALIDARG, "RemoveElement past the end is E_INVALIDARG");
    check(IMFCollection_RemoveAllElements(collection) == S_OK && IMFCollection_GetElementCount(collection, &count) == S_OK && count == 0 && t1.ref == 1 && t2.ref == 1 &&
            t3.ref == 1,
          "RemoveAllElements releases everything");
    check(IMFCollection_Release(collection) == 0, "the collection's last reference");
  }

  /* An event */
  static const GUID extended = {0xabcdef01, 2, 3, {4, 5, 6, 7, 8, 9, 10, 11}};
  IMFMediaEvent *event = NULL;
  PROPVARIANT value, got;
  MediaEventType type = 0;
  HRESULT status = S_OK;
  GUID guid;
  PropVariantInit(&value);
  value.vt = VT_UI4;
  value.ulVal = 77;
  check_hr(MFCreateMediaEvent(MEError, &extended, E_FAIL, &value, &event), S_OK, "MFCreateMediaEvent");
  if (event) {
    check(IMFMediaEvent_GetType(event, &type) == S_OK && type == MEError, "GetType");
    check(IMFMediaEvent_GetExtendedType(event, &guid) == S_OK && IsEqualGUID(&guid, &extended), "GetExtendedType");
    check(IMFMediaEvent_GetStatus(event, &status) == S_OK && status == E_FAIL, "GetStatus");
    PropVariantInit(&got);
    check(IMFMediaEvent_GetValue(event, &got) == S_OK && got.vt == VT_UI4 && got.ulVal == 77, "GetValue");
    check(IMFMediaEvent_SetUINT32(event, &extended, 5) == S_OK, "an event is an attribute store");
    check(IMFMediaEvent_Release(event) == 0, "the event's last reference");
  }
  event = NULL;
  check(MFCreateMediaEvent(MESessionEnded, &kNullGuid, S_OK, NULL, &event) == S_OK && event && IMFMediaEvent_GetValue(event, &got) == S_OK && got.vt == VT_EMPTY,
        "an event made without a value has an empty one");
  if (event) IMFMediaEvent_Release(event);

  /* An event queue */
  IMFMediaEventQueue *queue = NULL;
  Callback cb, other_cb;
  Thing state;
  thing_init(&state);
  callback_init(&cb, got_event);
  callback_init(&other_cb, NULL);
  check_hr(MFCreateEventQueue(&queue), S_OK, "MFCreateEventQueue");
  if (!queue) return;
  cb.context = queue;
  check_hr(IMFMediaEventQueue_GetEvent(queue, MF_EVENT_FLAG_NO_WAIT, &event), MF_E_NO_EVENTS_AVAILABLE, "GetEvent(NO_WAIT) on an empty queue is MF_E_NO_EVENTS_AVAILABLE");
  int in_order = 1;
  for (int i = 1; i <= 3; ++i) check_hr(IMFMediaEventQueue_QueueEventParamVar(queue, MEExtendedType + i, &kNullGuid, S_OK, NULL), S_OK, "QueueEventParamVar");
  for (int i = 1; i <= 3; ++i) {
    event = NULL;
    if (IMFMediaEventQueue_GetEvent(queue, i == 2 ? 0 : MF_EVENT_FLAG_NO_WAIT, &event) != S_OK || !event || IMFMediaEvent_GetType(event, &type) != S_OK ||
        type != (MediaEventType)(MEExtendedType + i))
      in_order = 0;
    if (event) IMFMediaEvent_Release(event);
  }
  check(in_order, "GetEvent gives the events in the order they were queued");
  check_hr(IMFMediaEventQueue_QueueEventParamUnk(queue, MEUnknown + 1, &kNullGuid, S_OK, &state.iface), S_OK, "QueueEventParamUnk");
  event = NULL;
  PropVariantInit(&got);
  check(IMFMediaEventQueue_GetEvent(queue, MF_EVENT_FLAG_NO_WAIT, &event) == S_OK && event && IMFMediaEvent_GetValue(event, &got) == S_OK && got.vt == VT_UNKNOWN &&
          got.punkVal == &state.iface,
        "... the event's value is the object");
  PropVariantClear(&got);
  if (event) IMFMediaEvent_Release(event);
  check(state.ref == 1, "... which the event released with its last reference");

  /* a thread that waits */
  HANDLE thread = CreateThread(NULL, 0, blocking_get_event, queue, 0, NULL);
  Sleep(50);
  check(WaitForSingleObject(thread, 0) == WAIT_TIMEOUT, "GetEvent without NO_WAIT waits on an empty queue");
  IMFMediaEventQueue_QueueEventParamVar(queue, MEExtendedType + 9, &kNullGuid, S_OK, NULL);
  DWORD exit_code = 0;
  check(WaitForSingleObject(thread, 5000) == WAIT_OBJECT_0 && GetExitCodeThread(thread, &exit_code) && exit_code == (DWORD)(MEExtendedType + 9), "... until an event is queued");
  CloseHandle(thread);

  /* a subscriber */
  check_hr(IMFMediaEventQueue_BeginGetEvent(queue, NULL, NULL), E_INVALIDARG, "BeginGetEvent with no callback is E_INVALIDARG");
  check_hr(IMFMediaEventQueue_BeginGetEvent(queue, &cb.iface, &state.iface), S_OK, "BeginGetEvent");
  check_hr(IMFMediaEventQueue_BeginGetEvent(queue, &cb.iface, &state.iface), MF_S_MULTIPLE_BEGIN, "BeginGetEvent again with the same callback and state is MF_S_MULTIPLE_BEGIN");
  check_hr(IMFMediaEventQueue_BeginGetEvent(queue, &cb.iface, NULL), MF_E_MULTIPLE_BEGIN, "... with the same callback and another state MF_E_MULTIPLE_BEGIN");
  check_hr(IMFMediaEventQueue_BeginGetEvent(queue, &other_cb.iface, NULL), MF_E_MULTIPLE_SUBSCRIBERS, "... with another callback MF_E_MULTIPLE_SUBSCRIBERS");
  check_hr(IMFMediaEventQueue_GetEvent(queue, MF_EVENT_FLAG_NO_WAIT, &event), MF_E_MULTIPLE_SUBSCRIBERS, "GetEvent while a callback is subscribed is MF_E_MULTIPLE_SUBSCRIBERS");
  check(cb.invoked == 0, "the callback is not invoked while the queue is empty");
  IMFMediaEventQueue_QueueEventParamVar(queue, MEExtendedType + 20, &kNullGuid, S_OK, NULL);
  check(callback_wait(&cb, 5000) && cb.value == MEExtendedType + 20, "queueing an event invokes the callback, whose EndGetEvent gives the event");
  check(cb.thread != GetCurrentThreadId(), "... on a work queue's thread");
  IMFMediaEventQueue_QueueEventParamVar(queue, MEExtendedType + 21, &kNullGuid, S_OK, NULL);
  Sleep(50);
  check(cb.invoked == 1, "one BeginGetEvent is one callback");
  check_hr(IMFMediaEventQueue_BeginGetEvent(queue, &cb.iface, NULL), S_OK, "BeginGetEvent with an event already waiting");
  check(callback_wait(&cb, 5000) && cb.value == MEExtendedType + 21, "... invokes the callback at once");

  /* shutdown */
  IMFMediaEventQueue_QueueEventParamVar(queue, MEExtendedType + 22, &kNullGuid, S_OK, NULL);
  check_hr(IMFMediaEventQueue_Shutdown(queue), S_OK, "Shutdown");
  check_hr(IMFMediaEventQueue_GetEvent(queue, MF_EVENT_FLAG_NO_WAIT, &event), MF_E_SHUTDOWN, "GetEvent after Shutdown is MF_E_SHUTDOWN");
  check_hr(IMFMediaEventQueue_QueueEventParamVar(queue, MEError, &kNullGuid, S_OK, NULL), MF_E_SHUTDOWN, "QueueEventParamVar after Shutdown is MF_E_SHUTDOWN");
  check_hr(IMFMediaEventQueue_BeginGetEvent(queue, &cb.iface, NULL), MF_E_SHUTDOWN, "BeginGetEvent after Shutdown is MF_E_SHUTDOWN");
  check_hr(IMFMediaEventQueue_Shutdown(queue), S_OK, "Shutdown twice");
  check(IMFMediaEventQueue_Release(queue) == 0, "the queue's last reference");
  /* a waiting thread is released by Shutdown */
  MFCreateEventQueue(&queue);
  thread = CreateThread(NULL, 0, blocking_get_event, queue, 0, NULL);
  Sleep(50);
  IMFMediaEventQueue_Shutdown(queue);
  check(WaitForSingleObject(thread, 5000) == WAIT_OBJECT_0 && GetExitCodeThread(thread, &exit_code) && exit_code == (DWORD)MF_E_SHUTDOWN, "Shutdown ends a GetEvent that waits, with MF_E_SHUTDOWN");
  CloseHandle(thread);
  IMFMediaEventQueue_Release(queue);

  /* An asynchronous result */
  IMFAsyncResult *result = NULL;
  IUnknown *unknown = NULL;
  Callback plain;
  callback_init(&plain, tracked_released);
  check_hr(MFCreateAsyncResult(&t1.iface, &plain.iface, &state.iface, &result), S_OK, "MFCreateAsyncResult");
  if (result) {
    const MFASYNCRESULT *layout = (const MFASYNCRESULT *)result;
    check(layout->pCallback == &plain.iface && layout->hrStatusResult == S_OK, "the result begins with an MFASYNCRESULT that names the callback");
    check(IMFAsyncResult_GetObject(result, &unknown) == S_OK && unknown == &t1.iface, "GetObject");
    if (unknown) IUnknown_Release(unknown);
    check(IMFAsyncResult_GetState(result, &unknown) == S_OK && unknown == &state.iface, "GetState");
    if (unknown) IUnknown_Release(unknown);
    check(IMFAsyncResult_GetStateNoAddRef(result) == &state.iface && state.ref == 2, "GetStateNoAddRef");
    check(IMFAsyncResult_GetStatus(result) == S_OK && IMFAsyncResult_SetStatus(result, E_ABORT) == S_OK && IMFAsyncResult_GetStatus(result) == E_ABORT &&
            layout->hrStatusResult == E_ABORT,
          "SetStatus and GetStatus");
    check_hr(MFInvokeCallback(result), S_OK, "MFInvokeCallback");
    check(callback_wait(&plain, 5000) && plain.last == result && plain.thread != GetCurrentThreadId(), "... invokes the callback with the result on a work queue's thread");
    if (plain.last) IMFAsyncResult_Release(plain.last);
    plain.last = NULL;
    for (int i = 0; i < 100; ++i) {      /* (the work queue's thread lets go of the result after the callback returns) */
      IMFAsyncResult_AddRef(result);
      if (IMFAsyncResult_Release(result) == 1) break;
      Sleep(10);
    }
    check(IMFAsyncResult_Release(result) == 0 && t1.ref == 1 && state.ref == 1 && plain.ref == 1, "the result's last reference releases the object, the state and the callback");
  }
  result = NULL;
  check_hr(MFCreateAsyncResult(NULL, &plain.iface, NULL, &result), S_OK, "MFCreateAsyncResult with neither object nor state");
  if (result) {
    unknown = &t1.iface;
    check(IMFAsyncResult_GetObject(result, &unknown) == E_POINTER && unknown == NULL, "GetObject without an object is E_POINTER");
    unknown = &t1.iface;
    check(IMFAsyncResult_GetState(result, &unknown) == E_POINTER && unknown == NULL, "GetState without a state is E_POINTER");
    IMFAsyncResult_Release(result);
  }
  CloseHandle(cb.event);
  CloseHandle(other_cb.event);
  CloseHandle(plain.event);
}

/* ---- 7. Work queues ---- */

static LONG g_counter, g_running, g_overlap, g_order_errors, g_next_expected;
static void count_item(Callback *c, IMFAsyncResult *result) { InterlockedIncrement(&g_counter); }
/* An item of a queue that must run one at a time and in order: its state is a Thing whose reference count says which one it is. */
typedef struct Numbered {
  Thing thing;
  LONG number;
} Numbered;
static void serial_item(Callback *c, IMFAsyncResult *result) {
  Numbered *numbered = (Numbered *)IMFAsyncResult_GetStateNoAddRef(result);
  if (InterlockedIncrement(&g_running) != 1) InterlockedIncrement(&g_overlap);
  if (numbered->number != g_next_expected) InterlockedIncrement(&g_order_errors);
  ++g_next_expected;
  Sleep(1);
  InterlockedDecrement(&g_running);
  InterlockedIncrement(&g_counter);
}
static LONG g_ticks;
static Thing g_tick_context;
static void periodic_tick(IUnknown *context) {      /* (MFPERIODICCALLBACK has the C calling convention) */
  if (context == &g_tick_context.iface) InterlockedIncrement(&g_ticks);
}
static void wait_for_count(LONG wanted, DWORD ms) {
  for (DWORD waited = 0; waited < ms && g_counter < wanted; waited += 5) Sleep(5);
}

static void test_work_queues(void) {
  Callback cb, counting, serial;
  DWORD queue = 0, queue2 = 0, pool = 0, serial_queue = 0, period = 0;
  MFWORKITEM_KEY key = 0, key2 = 0;
  callback_init(&cb, NULL);
  callback_init(&counting, count_item);
  callback_init(&serial, serial_item);

  /* the platform's queues */
  static const DWORD system_queues[] = {MFASYNC_CALLBACK_QUEUE_STANDARD, MFASYNC_CALLBACK_QUEUE_RT, MFASYNC_CALLBACK_QUEUE_IO, MFASYNC_CALLBACK_QUEUE_TIMER,
                                        MFASYNC_CALLBACK_QUEUE_MULTITHREADED, MFASYNC_CALLBACK_QUEUE_LONG_FUNCTION};
  int all_ran = 1;
  for (unsigned i = 0; i < sizeof system_queues / sizeof system_queues[0]; ++i) {
    if (MFPutWorkItem(system_queues[i], &cb.iface, NULL) != S_OK || !callback_wait(&cb, 5000) || cb.thread == GetCurrentThreadId()) all_ran = 0;
  }
  check(all_ran, "each of the platform's six work queues invokes a callback on a thread of its own");
  check_hr(MFPutWorkItem(MFASYNC_CALLBACK_QUEUE_UNDEFINED, &cb.iface, NULL), MF_E_INVALID_WORKQUEUE, "MFPutWorkItem on MFASYNC_CALLBACK_QUEUE_UNDEFINED is MF_E_INVALID_WORKQUEUE");
  check_hr(MFPutWorkItem(0x12340000, &cb.iface, NULL), MF_E_INVALID_WORKQUEUE, "MFPutWorkItem on an identifier that is no queue is MF_E_INVALID_WORKQUEUE");
  check(MFLockWorkQueue(MFASYNC_CALLBACK_QUEUE_STANDARD) == S_OK && MFUnlockWorkQueue(MFASYNC_CALLBACK_QUEUE_STANDARD) == S_OK, "the platform's queues can be locked and unlocked");

  /* a queue of the program's: one thread, in order */
  check(MFAllocateWorkQueue(&queue) == S_OK && (queue & MFASYNC_CALLBACK_QUEUE_PRIVATE_MASK), "MFAllocateWorkQueue gives an identifier above 0xFFFF");
  check(MFAllocateWorkQueue(&queue2) == S_OK && queue2 != queue, "a second queue has another identifier");
  Numbered numbers[50];
  g_counter = g_overlap = g_order_errors = g_next_expected = 0;
  int put_ok = 1;
  for (int i = 0; i < 50; ++i) {
    thing_init(&numbers[i].thing);
    numbers[i].number = i;
    if (MFPutWorkItem(queue, &serial.iface, &numbers[i].thing.iface) != S_OK) put_ok = 0;
  }
  wait_for_count(50, 10000);
  check(put_ok && g_counter == 50 && !g_overlap && !g_order_errors, "fifty items on a standard queue run one at a time, in the order they were put");

  /* priorities: the queue's thread is held by a first item while three more are put */
  IMFAsyncResult *result = NULL;
  MFCreateAsyncResult(NULL, &cb.iface, NULL, &result);
  check_hr(MFPutWorkItemEx(queue, result), S_OK, "MFPutWorkItemEx");
  check(callback_wait(&cb, 5000), "... invokes the result's callback");
  check_hr(MFPutWorkItemEx2(queue, 1, result), S_OK, "MFPutWorkItemEx2 with a priority");
  check(callback_wait(&cb, 5000), "... invokes it too");
  check_hr(MFPutWorkItem2(queue, -1, &cb.iface, NULL), S_OK, "MFPutWorkItem2");
  check(callback_wait(&cb, 5000), "... and so does that");
  check_hr(MFPutWorkItemEx(queue, NULL), E_INVALIDARG, "MFPutWorkItemEx with no result is E_INVALIDARG");
  IMFAsyncResult_Release(result);

  /* lock counts */
  check_hr(MFLockWorkQueue(queue2), S_OK, "MFLockWorkQueue");
  check_hr(MFUnlockWorkQueue(queue2), S_OK, "MFUnlockWorkQueue (the lock)");
  check_hr(MFPutWorkItem(queue2, &cb.iface, NULL), S_OK, "the queue is still there");
  callback_wait(&cb, 5000);
  check_hr(MFUnlockWorkQueue(queue2), S_OK, "MFUnlockWorkQueue (the allocation)");
  check_hr(MFPutWorkItem(queue2, &cb.iface, NULL), MF_E_INVALID_WORKQUEUE, "after the last unlock the queue is gone");
  check(FAILED(MFUnlockWorkQueue(queue2)), "... and cannot be unlocked again");
  check_hr(MFAllocateWorkQueueEx((MFASYNC_WORKQUEUE_TYPE)99, &queue2), E_INVALIDARG, "MFAllocateWorkQueueEx with a type that is none is E_INVALIDARG");

  /* a multithreaded queue, fed from several threads at once (the platform's own puts come from this thread, the callbacks' from the pool's) */
  check(MFAllocateWorkQueueEx(MF_MULTITHREADED_WORKQUEUE, &pool) == S_OK && pool, "MFAllocateWorkQueueEx(MF_MULTITHREADED_WORKQUEUE)");
  g_counter = 0;
  put_ok = 1;
  for (int i = 0; i < 400; ++i)
    if (MFPutWorkItem(i & 1 ? pool : MFASYNC_CALLBACK_QUEUE_MULTITHREADED, &counting.iface, NULL) != S_OK) put_ok = 0;
  wait_for_count(400, 10000);
  check(put_ok && g_counter == 400, "four hundred items on two multithreaded queues are all invoked");

  /* a serial queue on the pool: one at a time and in order, though the pool has several threads */
  check(MFAllocateSerialWorkQueue(pool, &serial_queue) == S_OK && serial_queue && serial_queue != pool, "MFAllocateSerialWorkQueue on the multithreaded queue");
  g_counter = g_overlap = g_order_errors = g_next_expected = 0;
  put_ok = 1;
  for (int i = 0; i < 50; ++i)
    if (MFPutWorkItem(serial_queue, &serial.iface, &numbers[i].thing.iface) != S_OK) put_ok = 0;
  wait_for_count(50, 10000);
  check(put_ok && g_counter == 50 && !g_overlap && !g_order_errors, "fifty items on the serial queue run one at a time and in order");
  check_hr(MFAllocateSerialWorkQueue(0x12340000, &queue2), MF_E_INVALID_WORKQUEUE, "MFAllocateSerialWorkQueue on a queue that is none");
  check_hr(MFUnlockWorkQueue(serial_queue), S_OK, "the serial queue is unlocked");
  check_hr(MFPutWorkItem(pool, &cb.iface, NULL), S_OK, "the queue under it is still there");
  callback_wait(&cb, 5000);

  /* a window queue */
  check(MFAllocateWorkQueueEx(MF_WINDOW_WORKQUEUE, &queue2) == S_OK && MFPutWorkItem(queue2, &cb.iface, NULL) == S_OK && callback_wait(&cb, 5000),
        "MFAllocateWorkQueueEx(MF_WINDOW_WORKQUEUE) runs items too");
  MFUnlockWorkQueue(queue2);

  /* GetParameters names the queue MFInvokeCallback uses */
  MFPutWorkItem(queue, &cb.iface, NULL);
  callback_wait(&cb, 5000);
  const DWORD queue_thread = cb.thread;
  cb.queue = queue;
  MFCreateAsyncResult(NULL, &cb.iface, NULL, &result);
  check(MFInvokeCallback(result) == S_OK && callback_wait(&cb, 5000) && cb.thread == queue_thread, "MFInvokeCallback runs the callback on the queue its GetParameters names");
  cb.queue = MFASYNC_CALLBACK_QUEUE_STANDARD;
  check(MFInvokeCallback(result) == S_OK && callback_wait(&cb, 5000) && cb.thread != queue_thread, "... and on the standard queue when it names that");
  IMFAsyncResult_Release(result);
  cb.queue = 0;

  /* scheduled items */
  check(MFGetTimerPeriodicity(&period) == S_OK && period == 10, "MFGetTimerPeriodicity is 10 milliseconds");
  LONGLONG start = MFGetSystemTime();
  check(MFScheduleWorkItem(&cb.iface, NULL, -100, &key) == S_OK && key, "MFScheduleWorkItem in 100 milliseconds");
  check(WaitForSingleObject(cb.event, 60) == WAIT_TIMEOUT, "... is not invoked after 60");
  check(callback_wait(&cb, 5000) && MFGetSystemTime() - start >= 95 * 10000, "... and is invoked when the time has passed");
  check_hr(MFCancelWorkItem(key), MF_E_NOT_FOUND, "MFCancelWorkItem of an item that was invoked is MF_E_NOT_FOUND");
  check(MFScheduleWorkItem(&cb.iface, NULL, -300, &key) == S_OK && MFScheduleWorkItem(&cb.iface, NULL, -300, &key2) == S_OK && key != key2, "two scheduled items have two keys");
  check_hr(MFCancelWorkItem(key), S_OK, "MFCancelWorkItem");
  check_hr(MFCancelWorkItem(key), MF_E_NOT_FOUND, "cancelling it again is MF_E_NOT_FOUND");
  check(callback_wait(&cb, 5000), "the item that was not cancelled is invoked");
  check(WaitForSingleObject(cb.event, 200) == WAIT_TIMEOUT && cb.ref == 1, "the cancelled one never is, and its callback was released");
  MFCreateAsyncResult(NULL, &cb.iface, NULL, &result);
  check(MFScheduleWorkItemEx(result, 0, &key) == S_OK && callback_wait(&cb, 5000), "MFScheduleWorkItemEx with no delay is invoked at once");
  IMFAsyncResult_Release(result);

  /* waiting items */
  HANDLE event = CreateEventW(NULL, TRUE, FALSE, NULL);
  MFCreateAsyncResult(NULL, &cb.iface, NULL, &result);
  check(MFPutWaitingWorkItem(event, 0, result, &key) == S_OK && key, "MFPutWaitingWorkItem");
  check(WaitForSingleObject(cb.event, 100) == WAIT_TIMEOUT, "... is not invoked while the event is not signalled");
  SetEvent(event);
  check(callback_wait(&cb, 5000), "... and is invoked when it is");
  check_hr(MFCancelWorkItem(key), MF_E_NOT_FOUND, "its key is gone afterwards");
  ResetEvent(event);
  check(MFPutWaitingWorkItem(event, 0, result, &key) == S_OK && MFCancelWorkItem(key) == S_OK, "a waiting item can be cancelled");
  SetEvent(event);
  check(WaitForSingleObject(cb.event, 150) == WAIT_TIMEOUT, "... and is then not invoked when the event is signalled");
  IMFAsyncResult_Release(result);
  CloseHandle(event);

  /* periodic callbacks */
  DWORD periodic_key = 0;
  thing_init(&g_tick_context);
  g_ticks = 0;
  check(MFAddPeriodicCallback(periodic_tick, &g_tick_context.iface, &periodic_key) == S_OK && periodic_key && g_tick_context.ref == 2, "MFAddPeriodicCallback holds the context");
  Sleep(300);
  check(g_ticks >= 5 && g_ticks <= 45, "the callback is called about every 10 milliseconds");
  check_hr(MFRemovePeriodicCallback(periodic_key), S_OK, "MFRemovePeriodicCallback");
  Sleep(30);
  const LONG ticks = g_ticks;
  Sleep(100);
  check(g_ticks == ticks && g_tick_context.ref == 1, "... stops the calls and releases the context");
  check(FAILED(MFRemovePeriodicCallback(periodic_key)), "removing it again fails");

  /* the class scheduler */
  WCHAR class_name[64];
  DWORD task_id = 0, chars = 64;
  LONG priority = 99;
  cb.invoke = tracked_released;
  HRESULT hr = MFBeginRegisterWorkQueueWithMMCSS(queue, L"Audio", 0, &cb.iface, NULL);
  check_hr(hr, S_OK, "MFBeginRegisterWorkQueueWithMMCSS for the Audio class");
  if (hr == S_OK) {
    check(callback_wait(&cb, 5000) && cb.last && MFEndRegisterWorkQueueWithMMCSS(cb.last, &task_id) == S_OK && task_id, "its callback is invoked, and MFEndRegisterWorkQueueWithMMCSS gives a task identifier");
    check(MFGetWorkQueueMMCSSClass(queue, class_name, &chars) == S_OK && !wcscmp(class_name, L"Audio") && chars == 6, "MFGetWorkQueueMMCSSClass says Audio");
    chars = 2;
    check(MFGetWorkQueueMMCSSClass(queue, class_name, &chars) == MF_E_BUFFERTOOSMALL && chars == 6, "... and the size it needs when the buffer is too small");
    DWORD got_task = 0;
    check(MFGetWorkQueueMMCSSTaskId(queue, &got_task) == S_OK && got_task == task_id, "MFGetWorkQueueMMCSSTaskId");
    check(MFGetWorkQueueMMCSSPriority(queue, &priority) == S_OK && priority == 0, "MFGetWorkQueueMMCSSPriority");
    check(MFPutWorkItem(queue, &counting.iface, NULL) == S_OK, "the registered queue takes items");
    check(MFBeginUnregisterWorkQueueWithMMCSS(queue, &cb.iface, NULL) == S_OK && callback_wait(&cb, 5000) && cb.last && MFEndUnregisterWorkQueueWithMMCSS(cb.last) == S_OK,
          "MFBeginUnregisterWorkQueueWithMMCSS and MFEndUnregisterWorkQueueWithMMCSS");
    chars = 64;
    check(MFGetWorkQueueMMCSSClass(queue, class_name, &chars) == S_OK && class_name[0] == 0 && chars == 1, "the queue has no class afterwards");
  }
  if (cb.last) IMFAsyncResult_Release(cb.last);
  cb.last = NULL;
  cb.invoke = NULL;
  check(FAILED(MFBeginRegisterWorkQueueWithMMCSS(queue, L"No Such Class", 0, &cb.iface, NULL)), "a class the scheduler does not know is refused");
  DWORD shared1 = 0, shared2 = 0;
  task_id = 0;
  check(MFLockSharedWorkQueue(L"", 0, &task_id, &shared1) == S_OK && shared1 && MFLockSharedWorkQueue(L"", 0, &task_id, &shared2) == S_OK && shared2 == shared1,
        "MFLockSharedWorkQueue gives the same queue to everybody who asks for the same class");
  check(MFPutWorkItem(shared1, &cb.iface, NULL) == S_OK && callback_wait(&cb, 5000), "... and it runs items");
  check(MFUnlockWorkQueue(shared1) == S_OK && MFPutWorkItem(shared1, &cb.iface, NULL) == S_OK && callback_wait(&cb, 5000), "after one unlock it is still there");
  check(MFUnlockWorkQueue(shared1) == S_OK && MFPutWorkItem(shared1, &cb.iface, NULL) == MF_E_INVALID_WORKQUEUE, "after the second it is gone");

  check_hr(MFUnlockWorkQueue(pool), S_OK, "the multithreaded queue is unlocked");
  check_hr(MFUnlockWorkQueue(queue), S_OK, "the standard queue is unlocked");
  for (int i = 0; i < 200 && (cb.ref > 1 || counting.ref > 1 || serial.ref > 1); ++i) Sleep(10);
  check(cb.ref == 1 && counting.ref == 1 && serial.ref == 1, "every work item released its callback");
  CloseHandle(cb.event);
  CloseHandle(counting.event);
  CloseHandle(serial.event);
}

/* ---- 8. The DXGI device manager ---- */

typedef struct LockAttempt {
  IMFDXGIDeviceManager *manager;
  HANDLE handle;
  HRESULT nonblocking, blocking;
  HANDLE tried;
} LockAttempt;
static DWORD WINAPI lock_from_another_thread(void *context) {
  LockAttempt *attempt = context;
  ID3D11Device *device = NULL;
  attempt->nonblocking = IMFDXGIDeviceManager_LockDevice(attempt->manager, attempt->handle, &IID_ID3D11Device, (void **)&device, FALSE);
  SetEvent(attempt->tried);
  attempt->blocking = IMFDXGIDeviceManager_LockDevice(attempt->manager, attempt->handle, &IID_ID3D11Device, (void **)&device, TRUE);
  if (device) {
    ID3D11Device_Release(device);
    IMFDXGIDeviceManager_UnlockDevice(attempt->manager, attempt->handle, FALSE);
  }
  return 0;
}

static void test_device_manager(void) {
  IMFDXGIDeviceManager *manager = NULL, *manager2 = NULL;
  ID3D11Device *device = NULL;
  HANDLE handle = NULL, handle2 = NULL, stale = NULL;
  UINT token = 0, token2 = 0;
  Thing thing;
  thing_init(&thing);

  check_hr(MFCreateDXGIDeviceManager(NULL, &manager), E_POINTER, "MFCreateDXGIDeviceManager with no place for the token is E_POINTER");
  check_hr(MFCreateDXGIDeviceManager(&token, NULL), E_POINTER, "... or for the manager");
  check(MFCreateDXGIDeviceManager(&token, &manager) == S_OK && manager && token, "MFCreateDXGIDeviceManager gives a manager and a token");
  if (!manager) return;
  check(MFCreateDXGIDeviceManager(&token2, &manager2) == S_OK && manager2 && token2 != token, "a second manager has another token");
  if (manager2) IMFDXGIDeviceManager_Release(manager2);
  check_hr(IMFDXGIDeviceManager_OpenDeviceHandle(manager, &handle), MF_E_DXGI_DEVICE_NOT_INITIALIZED, "OpenDeviceHandle before a device is set is MF_E_DXGI_DEVICE_NOT_INITIALIZED");
  check_hr(IMFDXGIDeviceManager_LockDevice(manager, (HANDLE)1, &IID_ID3D11Device, (void **)&device, FALSE), MF_E_DXGI_DEVICE_NOT_INITIALIZED, "... and so is LockDevice");
  check_hr(IMFDXGIDeviceManager_CloseDeviceHandle(manager, (HANDLE)1), E_HANDLE, "CloseDeviceHandle of a handle that is none is E_HANDLE");
  check_hr(IMFDXGIDeviceManager_TestDevice(manager, (HANDLE)1), E_HANDLE, "... and so is TestDevice");
  check_hr(IMFDXGIDeviceManager_ResetDevice(manager, NULL, token), E_INVALIDARG, "ResetDevice with no device is E_INVALIDARG");
  check_hr(IMFDXGIDeviceManager_ResetDevice(manager, &thing.iface, token), E_INVALIDARG, "ResetDevice with an object that is no Direct3D 11 device is E_INVALIDARG");
  if (!g_device) {
    check(0, "a Direct3D 11 device for the device manager");
    IMFDXGIDeviceManager_Release(manager);
    return;
  }
  check_hr(IMFDXGIDeviceManager_ResetDevice(manager, (IUnknown *)g_device, token + 1), E_INVALIDARG, "ResetDevice with the wrong token is E_INVALIDARG");
  check_hr(IMFDXGIDeviceManager_ResetDevice(manager, (IUnknown *)g_device, token), S_OK, "ResetDevice");
  check(IMFDXGIDeviceManager_OpenDeviceHandle(manager, &handle) == S_OK && handle, "OpenDeviceHandle");
  check(IMFDXGIDeviceManager_OpenDeviceHandle(manager, &handle2) == S_OK && handle2 && handle2 != handle, "a second handle is another one");
  check_hr(IMFDXGIDeviceManager_TestDevice(manager, handle), S_OK, "TestDevice");
  check(IMFDXGIDeviceManager_GetVideoService(manager, handle, &IID_ID3D11Device, (void **)&device) == S_OK && device == g_device, "GetVideoService gives the device");
  if (device) ID3D11Device_Release(device);
  device = NULL;
  check_hr(IMFDXGIDeviceManager_GetVideoService(manager, handle, &IID_IMFAttributes, (void **)&device), E_NOINTERFACE, "GetVideoService for an interface the device has not");
  check_hr(IMFDXGIDeviceManager_UnlockDevice(manager, handle, FALSE), E_INVALIDARG, "UnlockDevice of a device that is not locked is E_INVALIDARG");

  /* the lock: this thread takes it twice; another thread cannot have it meanwhile */
  check(IMFDXGIDeviceManager_LockDevice(manager, handle, &IID_ID3D11Device, (void **)&device, FALSE) == S_OK && device == g_device, "LockDevice gives the device");
  if (device) ID3D11Device_Release(device);
  device = NULL;
  check(IMFDXGIDeviceManager_LockDevice(manager, handle, &IID_ID3D11Device, (void **)&device, FALSE) == S_OK && device, "the thread that holds the lock can take it again");
  if (device) ID3D11Device_Release(device);
  LockAttempt attempt = {manager, handle2, S_OK, E_FAIL, CreateEventW(NULL, FALSE, FALSE, NULL)};
  HANDLE thread = CreateThread(NULL, 0, lock_from_another_thread, &attempt, 0, NULL);
  check(WaitForSingleObject(attempt.tried, 5000) == WAIT_OBJECT_0 && attempt.nonblocking == MF_E_DXGI_VIDEO_DEVICE_LOCKED,
        "another thread's LockDevice without waiting is MF_E_DXGI_VIDEO_DEVICE_LOCKED");
  check_hr(IMFDXGIDeviceManager_UnlockDevice(manager, handle, FALSE), S_OK, "UnlockDevice (one of two)");
  check(WaitForSingleObject(thread, 100) == WAIT_TIMEOUT, "the other thread's waiting LockDevice still waits");
  check_hr(IMFDXGIDeviceManager_UnlockDevice(manager, handle, FALSE), S_OK, "UnlockDevice (the second)");
  check(WaitForSingleObject(thread, 5000) == WAIT_OBJECT_0 && attempt.blocking == S_OK, "... and gets the device once it is unlocked");
  CloseHandle(thread);
  CloseHandle(attempt.tried);
  check_hr(IMFDXGIDeviceManager_UnlockDevice(manager, handle, FALSE), E_INVALIDARG, "a third UnlockDevice is E_INVALIDARG");

  /* closing the handle that holds the lock gives the lock back */
  device = NULL;
  IMFDXGIDeviceManager_LockDevice(manager, handle2, &IID_ID3D11Device, (void **)&device, FALSE);
  if (device) ID3D11Device_Release(device);
  check_hr(IMFDXGIDeviceManager_CloseDeviceHandle(manager, handle2), S_OK, "CloseDeviceHandle of the handle that holds the lock");
  check_hr(IMFDXGIDeviceManager_TestDevice(manager, handle2), E_HANDLE, "the closed handle is E_HANDLE");
  check_hr(IMFDXGIDeviceManager_UnlockDevice(manager, handle, FALSE), E_INVALIDARG, "... and the device is no longer locked");

  /* a new device makes the open handles stale */
  stale = handle;
  check_hr(IMFDXGIDeviceManager_ResetDevice(manager, (IUnknown *)g_device, token), S_OK, "ResetDevice again");
  check_hr(IMFDXGIDeviceManager_TestDevice(manager, stale), MF_E_DXGI_NEW_VIDEO_DEVICE, "TestDevice of a handle opened before is MF_E_DXGI_NEW_VIDEO_DEVICE");
  check_hr(IMFDXGIDeviceManager_GetVideoService(manager, stale, &IID_ID3D11Device, (void **)&device), MF_E_DXGI_NEW_VIDEO_DEVICE, "... and so is GetVideoService");
  check_hr(IMFDXGIDeviceManager_LockDevice(manager, stale, &IID_ID3D11Device, (void **)&device, TRUE), MF_E_DXGI_NEW_VIDEO_DEVICE, "... and LockDevice");
  check(IMFDXGIDeviceManager_OpenDeviceHandle(manager, &handle) == S_OK && IMFDXGIDeviceManager_TestDevice(manager, handle) == S_OK, "a handle opened after it is good");
  check(IMFDXGIDeviceManager_CloseDeviceHandle(manager, stale) == S_OK && IMFDXGIDeviceManager_CloseDeviceHandle(manager, handle) == S_OK, "both close");
  check_hr(IMFDXGIDeviceManager_CloseDeviceHandle(manager, handle), E_HANDLE, "closing a handle twice is E_HANDLE");
  check(IMFDXGIDeviceManager_Release(manager) == 0, "the manager's last reference");

  /* the process's shared manager */
  manager = manager2 = NULL;
  token = token2 = 0;
  check(MFLockDXGIDeviceManager(&token, &manager) == S_OK && manager && token, "MFLockDXGIDeviceManager");
  check(MFLockDXGIDeviceManager(&token2, &manager2) == S_OK && manager2 == manager && token2 == token, "... gives everybody the same manager and token");
  if (manager2) IMFDXGIDeviceManager_Release(manager2);
  check(MFUnlockDXGIDeviceManager() == S_OK && MFUnlockDXGIDeviceManager() == S_OK, "MFUnlockDXGIDeviceManager");
  if (manager) check(IMFDXGIDeviceManager_Release(manager) == 0, "after the last unlock the caller's reference is the last");
}

/* ---- 9. Transforms ---- */

typedef struct Factory {
  IClassFactory iface;
  LONG ref, created;
  Thing product;
} Factory;
static HRESULT WINAPI factory_QueryInterface(IClassFactory *iface, REFIID riid, void **out) {
  if (IsEqualGUID(riid, &IID_IClassFactory) || IsEqualGUID(riid, &IID_IUnknown)) {
    *out = iface;
    IClassFactory_AddRef(iface);
    return S_OK;
  }
  *out = NULL;
  return E_NOINTERFACE;
}
static ULONG WINAPI factory_AddRef(IClassFactory *iface) { return (ULONG)InterlockedIncrement(&((Factory *)iface)->ref); }
static ULONG WINAPI factory_Release(IClassFactory *iface) { return (ULONG)InterlockedDecrement(&((Factory *)iface)->ref); }
static HRESULT WINAPI factory_CreateInstance(IClassFactory *iface, IUnknown *outer, REFIID riid, void **out) {
  Factory *me = (Factory *)iface;
  InterlockedIncrement(&me->created);
  return IUnknown_QueryInterface(&me->product.iface, riid, out);
}
static HRESULT WINAPI factory_LockServer(IClassFactory *iface, BOOL lock) { return S_OK; }
static const IClassFactoryVtbl factory_vtbl = {factory_QueryInterface, factory_AddRef, factory_Release, factory_CreateInstance, factory_LockServer};

static void release_activates(IMFActivate **activates, UINT32 count) {
  for (UINT32 i = 0; i < count; ++i) IMFActivate_Release(activates[i]);
  CoTaskMemFree(activates);
}

static void test_transforms(void) {
  static const GUID clsid = {0x7c1a5b01, 0x4d2e, 0x4f3a, {0x9b, 0x11, 0x54, 0x43, 0x4f, 0x53, 0x4d, 0x46}};
  static const GUID clsid2 = {0x7c1a5b02, 0x4d2e, 0x4f3a, {0x9b, 0x11, 0x54, 0x43, 0x4f, 0x53, 0x4d, 0x46}};
  static const GUID category = {0x7c1a5bff, 0x4d2e, 0x4f3a, {0x9b, 0x11, 0x54, 0x43, 0x4f, 0x53, 0x4d, 0x46}};
  static const GUID empty_category = {0x7c1a5bfe, 0x4d2e, 0x4f3a, {0x9b, 0x11, 0x54, 0x43, 0x4f, 0x53, 0x4d, 0x46}};
  static const GUID extra_key = {0x7c1a5b77, 0x4d2e, 0x4f3a, {0x9b, 0x11, 0x54, 0x43, 0x4f, 0x53, 0x4d, 0x46}};
  static WCHAR name[] = L"TheoryCraftOS test transform";
  MFT_REGISTER_TYPE_INFO inputs[2] = {{MFMediaType_Video, MFVideoFormat_NV12}, {MFMediaType_Video, MFVideoFormat_YUY2}};
  MFT_REGISTER_TYPE_INFO outputs[1] = {{MFMediaType_Video, MFVideoFormat_RGB32}};
  MFT_REGISTER_TYPE_INFO wrong = {MFMediaType_Audio, MFAudioFormat_PCM};
  IMFActivate **activates = (IMFActivate **)(ULONG_PTR)1;
  IMFAttributes *attributes = NULL;
  UINT32 count = 99, u32 = 0, input_count = 0, output_count = 0, length = 0;
  CLSID *clsids = NULL;
  GUID guid;
  WCHAR text[64];
  HRESULT hr;

  /* nothing registered: an empty list is a success */
  check(MFTEnumEx(empty_category, 0, NULL, NULL, &activates, &count) == S_OK && count == 0 && activates == NULL, "MFTEnumEx of a category with no transforms succeeds with none");
  activates = (IMFActivate **)(ULONG_PTR)1;
  count = 99;
  check(MFTEnumEx(empty_category, MFT_ENUM_FLAG_ALL, &inputs[0], &outputs[0], &activates, &count) == S_OK && count == 0 && activates == NULL, "... with MFT_ENUM_FLAG_ALL and types too");
  check(MFTEnum2(empty_category, 0, NULL, NULL, NULL, &activates, &count) == S_OK && count == 0, "MFTEnum2 of an empty category succeeds with none");
  check_hr(MFTEnumEx(empty_category, 0, NULL, NULL, NULL, &count), E_INVALIDARG, "MFTEnumEx with no place for the list is E_INVALIDARG");
  WCHAR *got_name = (WCHAR *)(ULONG_PTR)1;
  check(MFTGetInfo(clsid2, &got_name, NULL, NULL, NULL, NULL, NULL) == HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND) && got_name == NULL, "MFTGetInfo of a class that is not registered is ERROR_FILE_NOT_FOUND");

  /* a machine registration */
  MFCreateAttributes(&attributes, 1);
  IMFAttributes_SetUINT32(attributes, &extra_key, 4242);
  hr = MFTRegister(clsid, category, name, MFT_ENUM_FLAG_SYNCMFT, 2, inputs, 1, outputs, attributes);
  IMFAttributes_Release(attributes);
  attributes = NULL;
  check_hr(hr, S_OK, "MFTRegister");
  if (hr == S_OK) {
    MFT_REGISTER_TYPE_INFO *got_inputs = NULL, *got_outputs = NULL;
    got_name = NULL;
    check_hr(MFTGetInfo(clsid, &got_name, &got_inputs, &input_count, &got_outputs, &output_count, &attributes), S_OK, "MFTGetInfo");
    check(got_name && !wcscmp(got_name, name), "... gives the name");
    check(input_count == 2 && got_inputs && !memcmp(got_inputs, inputs, sizeof inputs) && output_count == 1 && got_outputs && !memcmp(got_outputs, outputs, sizeof outputs),
          "... the input and output types");
    check(attributes && IMFAttributes_GetUINT32(attributes, &extra_key, &u32) == S_OK && u32 == 4242, "... and the attributes it was registered with");
    CoTaskMemFree(got_name);
    CoTaskMemFree(got_inputs);
    CoTaskMemFree(got_outputs);
    if (attributes) IMFAttributes_Release(attributes);
    check_hr(MFTGetInfo(clsid, NULL, NULL, NULL, NULL, NULL, NULL), S_OK, "MFTGetInfo with nothing asked for");

    activates = NULL;
    count = 0;
    check(MFTEnumEx(category, 0, NULL, NULL, &activates, &count) == S_OK && count == 1 && activates, "MFTEnumEx finds the transform in its category");
    if (count == 1) {
      IMFActivate *activate = activates[0];
      IUnknown *object = NULL;
      check(IMFActivate_GetGUID(activate, &MFT_TRANSFORM_CLSID_Attribute, &guid) == S_OK && IsEqualGUID(&guid, &clsid), "the activation object has MFT_TRANSFORM_CLSID_Attribute");
      check(IMFActivate_GetGUID(activate, &MF_TRANSFORM_CATEGORY_Attribute, &guid) == S_OK && IsEqualGUID(&guid, &category), "... MF_TRANSFORM_CATEGORY_Attribute");
      check(IMFActivate_GetUINT32(activate, &MF_TRANSFORM_FLAGS_Attribute, &u32) == S_OK && u32 == MFT_ENUM_FLAG_SYNCMFT, "... MF_TRANSFORM_FLAGS_Attribute");
      check(IMFActivate_GetString(activate, &MFT_FRIENDLY_NAME_Attribute, text, 64, &length) == S_OK && !wcscmp(text, name), "... MFT_FRIENDLY_NAME_Attribute");
      MFT_REGISTER_TYPE_INFO types[2];
      check(IMFActivate_GetBlob(activate, &MFT_INPUT_TYPES_Attributes, (UINT8 *)types, sizeof types, &length) == S_OK && length == sizeof inputs && !memcmp(types, inputs, sizeof inputs),
            "... MFT_INPUT_TYPES_Attributes");
      check(IMFActivate_GetBlob(activate, &MFT_OUTPUT_TYPES_Attributes, (UINT8 *)types, sizeof types, &length) == S_OK && length == sizeof outputs &&
              !memcmp(types, outputs, sizeof outputs),
            "... MFT_OUTPUT_TYPES_Attributes");
      check(IMFActivate_GetUINT32(activate, &extra_key, &u32) == S_OK && u32 == 4242, "... and the registration's own attributes");
      check(FAILED(IMFActivate_ActivateObject(activate, &IID_IMFTransform, (void **)&object)) && object == NULL, "ActivateObject fails for a class no library implements");
    }
    if (activates) release_activates(activates, count);
    activates = NULL;
    check(MFTEnumEx(category, 0, &inputs[1], &outputs[0], &activates, &count) == S_OK && count == 1, "MFTEnumEx with an input and an output type the transform has");
    if (activates) release_activates(activates, count);
    activates = (IMFActivate **)(ULONG_PTR)1;
    check(MFTEnumEx(category, 0, &wrong, NULL, &activates, &count) == S_OK && count == 0 && activates == NULL, "MFTEnumEx with an input type it has not: none");
    check(MFTEnumEx(category, 0, NULL, &inputs[0], &activates, &count) == S_OK && count == 0, "MFTEnumEx with an output type it has not: none");
    check(MFTEnumEx(category, MFT_ENUM_FLAG_ASYNCMFT | MFT_ENUM_FLAG_HARDWARE, NULL, NULL, &activates, &count) == S_OK && count == 0, "MFTEnumEx for asynchronous and hardware transforms only: none");
    activates = NULL;
    check(MFTEnum2(category, MFT_ENUM_FLAG_SYNCMFT, &inputs[0], NULL, NULL, &activates, &count) == S_OK && count == 1, "MFTEnum2 finds it");
    if (activates) release_activates(activates, count);
    count = 0;
    check(MFTEnum(category, 0, &inputs[0], &outputs[0], NULL, &clsids, &count) == S_OK && count == 1 && clsids && IsEqualGUID(&clsids[0], &clsid), "MFTEnum gives its class identifier");
    CoTaskMemFree(clsids);

    /* registered again with other details: the registration is replaced */
    check_hr(MFTRegister(clsid, category, NULL, MFT_ENUM_FLAG_ASYNCMFT, 0, NULL, 1, outputs, NULL), S_OK, "MFTRegister again, without a name, inputs or attributes");
    got_name = (WCHAR *)(ULONG_PTR)1;
    got_inputs = (MFT_REGISTER_TYPE_INFO *)(ULONG_PTR)1;
    attributes = NULL;
    check(MFTGetInfo(clsid, &got_name, &got_inputs, &input_count, NULL, NULL, &attributes) == S_OK && got_name == NULL && got_inputs == NULL && input_count == 0 && attributes &&
            IMFAttributes_GetUINT32(attributes, &extra_key, &u32) == MF_E_ATTRIBUTENOTFOUND,
          "MFTGetInfo gives the new registration, with nothing left of the old");
    if (attributes) IMFAttributes_Release(attributes);
    activates = NULL;
    check(MFTEnumEx(category, 0, NULL, NULL, &activates, &count) == S_OK && count == 0, "an asynchronous transform is not in the default enumeration");
    check(MFTEnumEx(category, MFT_ENUM_FLAG_ASYNCMFT, NULL, NULL, &activates, &count) == S_OK && count == 1, "... and is in one that asks for asynchronous transforms");
    if (activates) release_activates(activates, count);

    check_hr(MFTUnregister(clsid), S_OK, "MFTUnregister");
    check_hr(MFTGetInfo(clsid, NULL, NULL, NULL, NULL, NULL, NULL), HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND), "MFTGetInfo after that is ERROR_FILE_NOT_FOUND");
    activates = (IMFActivate **)(ULONG_PTR)1;
    check(MFTEnumEx(category, MFT_ENUM_FLAG_ALL, NULL, NULL, &activates, &count) == S_OK && count == 0 && activates == NULL, "... and MFTEnumEx finds none");
  }

  /* local registrations */
  Factory factory;
  memset(&factory, 0, sizeof factory);
  factory.iface.lpVtbl = (IClassFactoryVtbl *)&factory_vtbl;
  factory.ref = 1;
  thing_init(&factory.product);
  check_hr(MFTRegisterLocal(&factory.iface, &category, L"local one", MFT_ENUM_FLAG_SYNCMFT, 1, inputs, 1, outputs), S_OK, "MFTRegisterLocal");
  check(factory.ref == 2, "... holds the class factory");
  check_hr(MFTRegisterLocalByCLSID(&clsid2, &category, L"local two", MFT_ENUM_FLAG_SYNCMFT, 1, inputs, 1, outputs), S_OK, "MFTRegisterLocalByCLSID");
  activates = NULL;
  check(MFTEnumEx(category, MFT_ENUM_FLAG_SYNCMFT, NULL, NULL, &activates, &count) == S_OK && count == 0, "an enumeration without MFT_ENUM_FLAG_LOCALMFT leaves the local ones out");
  check(MFTEnumEx(category, MFT_ENUM_FLAG_SYNCMFT | MFT_ENUM_FLAG_LOCALMFT, NULL, NULL, &activates, &count) == S_OK && count == 2 && activates, "... and one with it gives both");
  if (count == 2) {
    IUnknown *object = NULL, *object2 = NULL;
    check(IMFActivate_GetString(activates[0], &MFT_FRIENDLY_NAME_Attribute, text, 64, &length) == S_OK && !wcscmp(text, L"local one") &&
            IMFActivate_GetString(activates[1], &MFT_FRIENDLY_NAME_Attribute, text, 64, &length) == S_OK && !wcscmp(text, L"local two"),
          "... in the order they were registered");
    check(IMFActivate_GetGUID(activates[1], &MFT_TRANSFORM_CLSID_Attribute, &guid) == S_OK && IsEqualGUID(&guid, &clsid2), "the one registered by class has MFT_TRANSFORM_CLSID_Attribute");
    check(IMFActivate_ActivateObject(activates[0], &IID_IUnknown, (void **)&object) == S_OK && object == &factory.product.iface && factory.created == 1,
          "ActivateObject makes the transform with the class factory");
    check(IMFActivate_ActivateObject(activates[0], &IID_IUnknown, (void **)&object2) == S_OK && object2 == object && factory.created == 1, "... once: a second ActivateObject gives the same object");
    if (object) IUnknown_Release(object);
    if (object2) IUnknown_Release(object2);
    check(IMFActivate_ShutdownObject(activates[0]) == S_OK && factory.product.ref == 1, "ShutdownObject lets go of it");
    check(IMFActivate_ActivateObject(activates[0], &IID_IUnknown, (void **)&object) == S_OK && factory.created == 2, "... and the next ActivateObject makes a new one");
    if (object) IUnknown_Release(object);
    check(IMFActivate_DetachObject(activates[0]) == S_OK && factory.product.ref == 1, "DetachObject lets go of it too");
  }
  if (activates) release_activates(activates, count);
  activates = NULL;
  check(MFTEnumEx(category, 0, NULL, NULL, &activates, &count) == S_OK && count == 2, "the default flags include the local transforms");
  if (activates) release_activates(activates, count);
  check_hr(MFTUnregisterLocal(&factory.iface), S_OK, "MFTUnregisterLocal");
  check(factory.ref == 1, "... releases the class factory");
  check_hr(MFTUnregisterLocal(&factory.iface), HRESULT_FROM_WIN32(ERROR_NOT_FOUND), "MFTUnregisterLocal of a factory that is not registered is ERROR_NOT_FOUND");
  check_hr(MFTUnregisterLocalByCLSID(clsid2), S_OK, "MFTUnregisterLocalByCLSID");
  check_hr(MFTUnregisterLocalByCLSID(clsid2), HRESULT_FROM_WIN32(ERROR_NOT_FOUND), "... and again is ERROR_NOT_FOUND");
  MFTRegisterLocal(&factory.iface, &category, L"local one", MFT_ENUM_FLAG_SYNCMFT, 0, NULL, 0, NULL);
  check(MFTUnregisterLocal(NULL) == S_OK && factory.ref == 1, "MFTUnregisterLocal(NULL) takes every local registration out");
  activates = (IMFActivate **)(ULONG_PTR)1;
  check(MFTEnumEx(category, 0, NULL, NULL, &activates, &count) == S_OK && count == 0 && activates == NULL, "the category is empty again");

  IMFActivate *activate = NULL;
  check(MFCreateTransformActivate(&activate) == S_OK && activate && IMFActivate_GetCount(activate, &count) == S_OK && count == 0, "MFCreateTransformActivate gives an empty activation object");
  if (activate) IMFActivate_Release(activate);
}

/* ---- What is outside the platform core fails, and says so ---- */

static void test_unimplemented(void) {
  IMFSourceResolver *resolver = (IMFSourceResolver *)(ULONG_PTR)1;
  IMFByteStream *stream = (IMFByteStream *)(ULONG_PTR)1;
  IMFPresentationDescriptor *descriptor = (IMFPresentationDescriptor *)(ULONG_PTR)1;
  check(FAILED(MFCreateSourceResolver(&resolver)) && resolver == NULL, "MFCreateSourceResolver (not implemented) fails and gives no object");
  check(FAILED(MFCreateFile(MF_ACCESSMODE_READ, MF_OPENMODE_FAIL_IF_NOT_EXIST, MF_FILEFLAGS_NONE, L"C:\\nothing", &stream)) && stream == NULL,
        "MFCreateFile (not implemented) fails and gives no object");
  check(FAILED(MFCreatePresentationDescriptor(0, NULL, &descriptor)) && descriptor == NULL, "MFCreatePresentationDescriptor (not implemented) fails and gives no object");
}

int main(void) {
  CoInitializeEx(NULL, COINIT_MULTITHREADED);
  test_platform();
  check_hr(MFStartup(MF_VERSION, MFSTARTUP_FULL), S_OK, "MFStartup for the rest of the tests");
  static const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_0};
  D3D_FEATURE_LEVEL level;
  if (FAILED(D3D11CreateDevice(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, D3D11_CREATE_DEVICE_BGRA_SUPPORT, levels, 2, D3D11_SDK_VERSION, &g_device, &level, &g_context))) g_device = NULL;
  test_attributes();
  test_media_types();
  test_buffers();
  test_samples();
  test_events();
  test_work_queues();
  test_device_manager();
  test_transforms();
  test_unimplemented();
  if (g_context) ID3D11DeviceContext_Release(g_context);
  if (g_device) ID3D11Device_Release(g_device);
  check_hr(MFShutdown(), S_OK, "MFShutdown");
  Callback cb;
  callback_init(&cb, NULL);
  /* (every asynchronous result made above must be gone by now: one that leaked would keep the platform running) */
  HRESULT after = S_OK;
  for (int i = 0; i < 200 && (after = MFPutWorkItem(MFASYNC_CALLBACK_QUEUE_STANDARD, &cb.iface, NULL)) != MF_E_SHUTDOWN; ++i) Sleep(10);
  check_hr(after, MF_E_SHUTDOWN, "after the last MFShutdown the work queues are gone");
  printf("mfplattest: %d checks, %d failed\n", g_passed + g_failed, g_failed);
  fflush(stdout);
  return g_failed ? 1 : 42;
}
