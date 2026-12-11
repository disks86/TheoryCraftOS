/* mfplat.dll: the standard video formats (MFInitVideoFormat), a hardware transform's merit (MFGetMFTMerit), and work queues that run a file's I/O
 * completions (MFJoinWorkQueue, MFUnjoinWorkQueue). Included by mfplat.c. */

/* ---- MFInitVideoFormat ----
 * Windows documents the standard formats by name and frame size only. The other fields are those of the standards the names stand for: ITU-R BT.601 sampling
 * (pixel aspect ratios 10:11 for the 525-line and 12:11 for the 625-line systems, studio range, the BT.601 matrix) with the SMPTE 170M or BT.470 System B/G
 * primaries, and BT.709 with square pixels for the high-definition ATSC formats; DV is lower field first, ATSC upper field first, a DVD carries both
 * interlaced and progressive pictures. The subtype (guidFormat) and the surface format are left zero for the caller to choose. */
typedef struct StandardVideoFormat {
  WORD width, height;
  DWORD rate_numerator, rate_denominator;
  BYTE aspect_x, aspect_y;
  BYTE interlace, primaries, matrix, chroma;
} StandardVideoFormat;
static const StandardVideoFormat kStandardVideoFormats[] = {
  [MFStdVideoFormat_NTSC] = {720, 480, 30000, 1001, 10, 11, MFVideoInterlace_FieldInterleavedLowerFirst, MFVideoPrimaries_SMPTE170M, MFVideoTransferMatrix_BT601,
                             MFVideoChromaSubsampling_MPEG2},
  [MFStdVideoFormat_PAL] = {720, 576, 25, 1, 12, 11, MFVideoInterlace_FieldInterleavedUpperFirst, MFVideoPrimaries_BT470_2_SysBG, MFVideoTransferMatrix_BT601,
                            MFVideoChromaSubsampling_MPEG2},
  [MFStdVideoFormat_DVD_NTSC] = {720, 480, 30000, 1001, 10, 11, MFVideoInterlace_MixedInterlaceOrProgressive, MFVideoPrimaries_SMPTE170M, MFVideoTransferMatrix_BT601,
                                 MFVideoChromaSubsampling_MPEG2},
  [MFStdVideoFormat_DVD_PAL] = {720, 576, 25, 1, 12, 11, MFVideoInterlace_MixedInterlaceOrProgressive, MFVideoPrimaries_BT470_2_SysBG, MFVideoTransferMatrix_BT601,
                                MFVideoChromaSubsampling_MPEG2},
  [MFStdVideoFormat_DV_PAL] = {720, 576, 25, 1, 12, 11, MFVideoInterlace_FieldInterleavedLowerFirst, MFVideoPrimaries_BT470_2_SysBG, MFVideoTransferMatrix_BT601,
                               MFVideoChromaSubsampling_DV_PAL},
  [MFStdVideoFormat_DV_NTSC] = {720, 480, 30000, 1001, 10, 11, MFVideoInterlace_FieldInterleavedLowerFirst, MFVideoPrimaries_SMPTE170M, MFVideoTransferMatrix_BT601,
                                MFVideoChromaSubsampling_Cosited},
  [MFStdVideoFormat_ATSC_SD480i] = {704, 480, 30000, 1001, 10, 11, MFVideoInterlace_FieldInterleavedUpperFirst, MFVideoPrimaries_SMPTE170M, MFVideoTransferMatrix_BT601,
                                    MFVideoChromaSubsampling_MPEG2},
  [MFStdVideoFormat_ATSC_HD1080i] = {1920, 1080, 30000, 1001, 1, 1, MFVideoInterlace_FieldInterleavedUpperFirst, MFVideoPrimaries_BT709, MFVideoTransferMatrix_BT709,
                                     MFVideoChromaSubsampling_MPEG2},
  [MFStdVideoFormat_ATSC_HD720p] = {1280, 720, 60000, 1001, 1, 1, MFVideoInterlace_Progressive, MFVideoPrimaries_BT709, MFVideoTransferMatrix_BT709,
                                    MFVideoChromaSubsampling_MPEG2},
};

EXPORT HRESULT WINAPI MFInitVideoFormat(MFVIDEOFORMAT *format, MFStandardVideoFormat type) {
  if (!format) return E_INVALIDARG;
  if ((DWORD)type == MFStdVideoFormat_reserved || (DWORD)type >= sizeof kStandardVideoFormats / sizeof kStandardVideoFormats[0]) return E_INVALIDARG;
  const StandardVideoFormat *standard = &kStandardVideoFormats[type];
  memset(format, 0, sizeof *format);
  format->dwSize = sizeof *format;
  MFVideoInfo *info = &format->videoInfo;
  info->dwWidth = standard->width;
  info->dwHeight = standard->height;
  info->PixelAspectRatio.Numerator = standard->aspect_x;
  info->PixelAspectRatio.Denominator = standard->aspect_y;
  info->SourceChromaSubsampling = (MFVideoChromaSubsampling)standard->chroma;
  info->InterlaceMode = (MFVideoInterlaceMode)standard->interlace;
  info->TransferFunction = MFVideoTransFunc_709;
  info->ColorPrimaries = (MFVideoPrimaries)standard->primaries;
  info->TransferMatrix = (MFVideoTransferMatrix)standard->matrix;
  info->SourceLighting = MFVideoLighting_dim;
  info->FramesPerSecond.Numerator = standard->rate_numerator;
  info->FramesPerSecond.Denominator = standard->rate_denominator;
  info->NominalRange = MFNominalRange_16_235;
  /* (the whole picture is shown: both apertures are the frame, and there is no pan and scan rectangle) */
  info->GeometricAperture.Area.cx = info->MinimumDisplayAperture.Area.cx = standard->width;
  info->GeometricAperture.Area.cy = info->MinimumDisplayAperture.Area.cy = standard->height;
  if (standard->interlace == MFVideoInterlace_FieldInterleavedLowerFirst) info->VideoFlags |= MFVideoFlag_LowerFieldFirst;
  if (standard->interlace == MFVideoInterlace_Progressive) info->VideoFlags |= MFVideoFlag_ProgressiveContent;
  return S_OK;
}

/* ---- MFGetMFTMerit ----
 * The merit of a hardware codec is in the Output Protection Manager certificate of its device, which Windows reads through the transform's
 * IOPMVideoOutput and checks against Microsoft's root before it believes the number. Nothing in this system can check such a certificate chain (there is no
 * OPM, and no trusted root for it), so no transform's merit can be confirmed here: a transform without the interface is refused as Windows refuses it
 * (E_NOINTERFACE), and one that has it with the error of a certificate that cannot be verified (TRUST_E_FAIL). An open gap, not a stub: MFTEnumEx still orders
 * hardware transforms by the merit they were registered with (MFT_CODEC_MERIT_Attribute). */
DEFINE_GUID(kIID_IOPMVideoOutput, 0x0a15159d, 0x41c7, 0x4456, 0x93, 0xe1, 0x28, 0x4c, 0xd6, 0x1d, 0x4e, 0x8d);
#ifndef TRUST_E_FAIL
#define TRUST_E_FAIL ((HRESULT)0x800b010bl)
#endif
EXPORT HRESULT WINAPI MFGetMFTMerit(IUnknown *transform, UINT32 verifier_size, const BYTE *verifier, DWORD *merit) {
  IUnknown *output = NULL;
  if (merit) *merit = 0;
  if (!transform || !merit || !verifier || !verifier_size) return E_INVALIDARG;
  const HRESULT hr = IUnknown_QueryInterface(transform, &kIID_IOPMVideoOutput, (void **)&output);
  if (FAILED(hr) || !output) return FAILED(hr) ? hr : E_NOINTERFACE;
  IUnknown_Release(output);
  return TRUST_E_FAIL;
}

/* ---- MFJoinWorkQueue, MFUnjoinWorkQueue ----
 * A file (or socket) opened for overlapped use is tied to the platform's completion port. Its overlapped calls are made with the OVERLAPPED of an
 * asynchronous result (MFASYNCRESULT::overlapped: the result begins with that structure, see event.inc); when one completes, a thread here puts its outcome
 * into the result (hrStatusResult, dwBytesTransferred) and the result on the work queue the file was joined to, whose thread invokes the callback. The
 * result's references are the caller's: it holds one for as long as the call is under way, and the queue holds its own while the item waits and runs.
 * A joined queue is locked (MFLockWorkQueue) until the file is taken out again. A file cannot be untied from a port: after MFUnjoinWorkQueue its
 * completions, should the program still start calls, go to the standard queue. */
typedef struct JoinedFile {
  struct JoinedFile *next;
  HANDLE file;
  DWORD queue;
  BOOL joined;
} JoinedFile;
static struct {
  CRITICAL_SECTION cs;
  HANDLE port;
  JoinedFile *files;      /* kept for the process's life: a completion may arrive with a record's address as its key at any time */
} g_io;

static void io_module_init(void) { InitializeCriticalSection(&g_io.cs); }

static DWORD WINAPI io_completion_thread(void *context) {
  HANDLE port = context;
  for (;;) {
    DWORD bytes = 0;
    ULONG_PTR key = 0;
    OVERLAPPED *overlapped = NULL;
    const BOOL ok = GetQueuedCompletionStatus(port, &bytes, &key, &overlapped, INFINITE);
    const DWORD error = ok ? ERROR_SUCCESS : GetLastError();
    if (!overlapped) {
      if (!ok && error == ERROR_ABANDONED_WAIT_0) break;      /* (the port is gone) */
      continue;
    }
    if (!key) continue;
    MFASYNCRESULT *result = CONTAINING_RECORD(overlapped, MFASYNCRESULT, overlapped);
    DWORD queue = MFASYNC_CALLBACK_QUEUE_STANDARD;
    EnterCriticalSection(&g_io.cs);
    for (const JoinedFile *f = g_io.files; f; f = f->next)
      if (f == (const JoinedFile *)key && f->joined) queue = f->queue;
    LeaveCriticalSection(&g_io.cs);
    result->hrStatusResult = ok ? S_OK : HRESULT_FROM_WIN32(error);
    result->dwBytesTransferred = bytes;
    if (queue_put(queue, 0, &result->AsyncResult) == MF_E_INVALID_WORKQUEUE) queue_put(MFASYNC_CALLBACK_QUEUE_STANDARD, 0, &result->AsyncResult);
  }
  return 0;
}
/* The platform's port, made with its thread when the first file is joined. The lock is held. */
static HRESULT io_port_locked(HANDLE *port) {
  if (!g_io.port) {
    HANDLE made = CreateIoCompletionPort(INVALID_HANDLE_VALUE, NULL, 0, 0);
    if (!made) return HRESULT_FROM_WIN32(GetLastError());
    HANDLE thread = CreateThread(NULL, 0, io_completion_thread, made, 0, NULL);
    if (!thread) {
      const HRESULT hr = HRESULT_FROM_WIN32(GetLastError());
      CloseHandle(made);
      return hr;
    }
    CloseHandle(thread);
    g_io.port = made;
  }
  *port = g_io.port;
  return S_OK;
}

EXPORT HRESULT WINAPI MFJoinWorkQueue(DWORD queue, HANDLE file, HANDLE *cookie) {
  Queue *q = NULL;
  HANDLE port = NULL;
  HRESULT hr;
  if (cookie) *cookie = NULL;
  if (!file || file == INVALID_HANDLE_VALUE) return E_HANDLE;
  /* (the queue must be one there is; a program's queue is held by a lock of its own for as long as the file is joined) */
  if (FAILED(hr = queue_grab(queue, &q))) return hr;
  queue_release(q);
  if (FAILED(hr = user_queue_lock(queue))) return hr;
  EnterCriticalSection(&g_io.cs);
  JoinedFile *record = NULL;
  for (JoinedFile *f = g_io.files; f; f = f->next)
    if (f->file == file && !f->joined) record = f;      /* (a handle joined before: its record, and with it its key, is used again) */
  const BOOL fresh = !record;
  if (fresh && !(record = mf_calloc(sizeof *record))) hr = E_OUTOFMEMORY;
  if (SUCCEEDED(hr) && SUCCEEDED(hr = io_port_locked(&port)) && !CreateIoCompletionPort(file, port, (ULONG_PTR)record, 0)) hr = HRESULT_FROM_WIN32(GetLastError());
  if (SUCCEEDED(hr)) {
    record->file = file;
    record->queue = queue;
    record->joined = TRUE;
    if (fresh) {
      record->next = g_io.files;
      g_io.files = record;
    }
  } else if (fresh) mf_free(record);
  LeaveCriticalSection(&g_io.cs);
  if (FAILED(hr)) {
    user_queue_unlock(queue);
    return hr;
  }
  if (cookie) *cookie = (HANDLE)record;
  return S_OK;
}
/* The cookie is what MFJoinWorkQueue gave for this queue. */
EXPORT HRESULT WINAPI MFUnjoinWorkQueue(DWORD queue, HANDLE cookie) {
  HRESULT hr = E_INVALIDARG;
  if (!cookie) return E_INVALIDARG;
  EnterCriticalSection(&g_io.cs);
  for (JoinedFile *f = g_io.files; f; f = f->next) {
    if ((HANDLE)f != cookie || !f->joined || f->queue != queue) continue;
    f->joined = FALSE;
    hr = S_OK;
  }
  LeaveCriticalSection(&g_io.cs);
  if (SUCCEEDED(hr)) user_queue_unlock(queue);
  return hr;
}
