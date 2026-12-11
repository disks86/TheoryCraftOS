/* mf.dll: the sample copier. Included by mf.c. */

/* ---- MFCreateSampleCopierMFT: a transform that copies each input sample into the output sample it is given ----
 * What is copied: the sample's attributes, its time and duration, its flags, and its data - all of the input's buffers into the one first buffer of the
 * output sample. It is for a pipeline whose downstream part holds on to samples that the upstream part wants back (a tee in front of a renderer that
 * queues, a source with a fixed pool of samples).
 *
 * One input stream, one output stream, both numbered 0, and one media type for the two: audio or video, whichever is set first on either side; the other
 * side then takes that type only. The type says how large a buffer a sample needs (a video frame of the type's format and size, an audio block), which
 * is what the stream information reports. It holds one sample at a time: ProcessInput takes one, ProcessOutput gives it back. */
typedef struct Copier {
  IMFTransform iface;
  LONG ref;
  CRITICAL_SECTION cs;
  IMFAttributes *attributes;
  IMFMediaType *type;      /* the one type, a copy of what was set */
  BOOL input_set, output_set;
  DWORD buffer_size;
  IMFSample *sample;
} Copier;

static HRESULT WINAPI copier_QueryInterface(IMFTransform *iface, REFIID riid, void **out) {
  if (!out) return E_POINTER;
  if (guid_equal(riid, &IID_IMFTransform) || guid_equal(riid, &IID_IUnknown)) {
    *out = iface;
    IMFTransform_AddRef(iface);
    return S_OK;
  }
  *out = NULL;
  return E_NOINTERFACE;
}
static ULONG WINAPI copier_AddRef(IMFTransform *iface) { return (ULONG)InterlockedIncrement(&((Copier *)iface)->ref); }
static ULONG WINAPI copier_Release(IMFTransform *iface) {
  Copier *me = (Copier *)iface;
  const LONG ref = InterlockedDecrement(&me->ref);
  if (!ref) {
    if (me->sample) IMFSample_Release(me->sample);
    if (me->type) IMFMediaType_Release(me->type);
    if (me->attributes) IMFAttributes_Release(me->attributes);
    DeleteCriticalSection(&me->cs);
    mf_free(me);
  }
  return (ULONG)ref;
}
static HRESULT WINAPI copier_GetStreamLimits(IMFTransform *iface, DWORD *input_minimum, DWORD *input_maximum, DWORD *output_minimum, DWORD *output_maximum) {
  if (!input_minimum || !input_maximum || !output_minimum || !output_maximum) return E_POINTER;
  *input_minimum = *input_maximum = *output_minimum = *output_maximum = 1;
  return S_OK;
}
static HRESULT WINAPI copier_GetStreamCount(IMFTransform *iface, DWORD *inputs, DWORD *outputs) {
  if (!inputs || !outputs) return E_POINTER;
  *inputs = *outputs = 1;
  return S_OK;
}
/* (the streams are numbered from zero, which is what E_NOTIMPL says here) */
static HRESULT WINAPI copier_GetStreamIDs(IMFTransform *iface, DWORD input_size, DWORD *inputs, DWORD output_size, DWORD *outputs) { return E_NOTIMPL; }
/* Both streams: whole samples of a fixed size in, and the caller's own samples out (no flags for either). */
static HRESULT copier_stream_info_size(Copier *me, DWORD id, DWORD *size) {
  if (id) return MF_E_INVALIDSTREAMNUMBER;
  EnterCriticalSection(&me->cs);
  *size = me->buffer_size;
  LeaveCriticalSection(&me->cs);
  return S_OK;
}
static HRESULT WINAPI copier_GetInputStreamInfo(IMFTransform *iface, DWORD id, MFT_INPUT_STREAM_INFO *info) {
  if (!info) return E_POINTER;
  memset(info, 0, sizeof *info);
  return copier_stream_info_size((Copier *)iface, id, &info->cbSize);
}
static HRESULT WINAPI copier_GetOutputStreamInfo(IMFTransform *iface, DWORD id, MFT_OUTPUT_STREAM_INFO *info) {
  if (!info) return E_POINTER;
  memset(info, 0, sizeof *info);
  return copier_stream_info_size((Copier *)iface, id, &info->cbSize);
}
static HRESULT WINAPI copier_GetAttributes(IMFTransform *iface, IMFAttributes **attributes) {
  Copier *me = (Copier *)iface;
  if (!attributes) return E_POINTER;
  { *attributes = me->attributes; IMFAttributes_AddRef(*attributes); }
  return S_OK;
}
static HRESULT WINAPI copier_GetInputStreamAttributes(IMFTransform *iface, DWORD id, IMFAttributes **attributes) {
  CLEAR_OUT(attributes);
  return E_NOTIMPL;
}
static HRESULT WINAPI copier_GetOutputStreamAttributes(IMFTransform *iface, DWORD id, IMFAttributes **attributes) {
  CLEAR_OUT(attributes);
  return E_NOTIMPL;
}
/* (the number of streams is fixed) */
static HRESULT WINAPI copier_DeleteInputStream(IMFTransform *iface, DWORD id) { return E_NOTIMPL; }
static HRESULT WINAPI copier_AddInputStreams(IMFTransform *iface, DWORD count, DWORD *ids) { return E_NOTIMPL; }
/* What can come in: any audio and any video type, said as two types with a major type alone. */
static HRESULT WINAPI copier_GetInputAvailableType(IMFTransform *iface, DWORD id, DWORD index, IMFMediaType **type) {
  static const GUID *const majors[] = {&MFMediaType_Video, &MFMediaType_Audio};
  HRESULT hr;
  if (!type) return E_POINTER;
  *type = NULL;
  if (id) return MF_E_INVALIDSTREAMNUMBER;
  if (index >= sizeof majors / sizeof *majors) return MF_E_NO_MORE_TYPES;
  if (FAILED(hr = MFCreateMediaType(type))) return hr;
  if (FAILED(hr = IMFMediaType_SetGUID(*type, &MF_MT_MAJOR_TYPE, majors[index]))) {
    IMFMediaType_Release(*type);
    *type = NULL;
  }
  return hr;
}
/* What can go out: the type that was set, once one is. */
static HRESULT WINAPI copier_GetOutputAvailableType(IMFTransform *iface, DWORD id, DWORD index, IMFMediaType **type) {
  Copier *me = (Copier *)iface;
  HRESULT hr;
  if (!type) return E_POINTER;
  *type = NULL;
  if (id) return MF_E_INVALIDSTREAMNUMBER;
  EnterCriticalSection(&me->cs);
  if (!me->type) hr = index ? MF_E_NO_MORE_TYPES : MF_E_TRANSFORM_TYPE_NOT_SET;
  else if (index) hr = MF_E_NO_MORE_TYPES;
  else hr = media_type_clone(me->type, type);
  LeaveCriticalSection(&me->cs);
  return hr;
}
/* The size of the buffer a sample of a type needs: a frame of an uncompressed video type, a block of an audio type. A type that does not say enough
 * to know it is not one the copier can take. */
static HRESULT copier_buffer_size(IMFMediaType *type, DWORD *size) {
  GUID major, subtype;
  UINT64 frame;
  UINT32 bytes = 0;
  HRESULT hr;
  *size = 0;
  if (FAILED(hr = IMFMediaType_GetMajorType(type, &major))) return hr;
  if (guid_equal(&major, &MFMediaType_Video)) {
    if (FAILED(hr = IMFMediaType_GetGUID(type, &MF_MT_SUBTYPE, &subtype))) return hr;
    if (FAILED(hr = IMFMediaType_GetUINT64(type, &MF_MT_FRAME_SIZE, &frame))) return hr;
    if (FAILED(hr = MFCalculateImageSize(&subtype, (UINT32)(frame >> 32), (UINT32)frame, &bytes))) return hr;
  } else if (guid_equal(&major, &MFMediaType_Audio)) {
    if (FAILED(hr = IMFMediaType_GetUINT32(type, &MF_MT_AUDIO_BLOCK_ALIGNMENT, &bytes))) return hr;
  } else {
    return MF_E_INVALIDMEDIATYPE;
  }
  *size = bytes;
  return S_OK;
}
/* Setting a type on either side: it must say its buffer size, and be the type of the other side if that has one. A null type takes the side's type
 * away; the copier's type goes with the last side. */
static HRESULT copier_set_type(Copier *me, BOOL input, DWORD id, IMFMediaType *type, DWORD flags) {
  HRESULT hr = S_OK;
  DWORD size = 0;
  if (id) return MF_E_INVALIDSTREAMNUMBER;
  if (flags & ~(DWORD)MFT_SET_TYPE_TEST_ONLY) return E_INVALIDARG;
  EnterCriticalSection(&me->cs);
  BOOL *mine = input ? &me->input_set : &me->output_set;
  const BOOL other = input ? me->output_set : me->input_set;
  if (!type) {
    if (!(flags & MFT_SET_TYPE_TEST_ONLY)) {
      *mine = FALSE;
      if (!other && me->type) {
        IMFMediaType_Release(me->type);
        me->type = NULL;
        me->buffer_size = 0;
      }
    }
  } else if (SUCCEEDED(hr = copier_buffer_size(type, &size))) {
    if (other && !media_types_match(me->type, type)) hr = MF_E_INVALIDMEDIATYPE;
    else if (!(flags & MFT_SET_TYPE_TEST_ONLY)) {
      IMFMediaType *copy;
      if (SUCCEEDED(hr = media_type_clone(type, &copy))) {
        if (me->type) IMFMediaType_Release(me->type);
        me->type = copy;
        me->buffer_size = size;
        *mine = TRUE;
      }
    }
  }
  LeaveCriticalSection(&me->cs);
  return hr;
}
static HRESULT WINAPI copier_SetInputType(IMFTransform *iface, DWORD id, IMFMediaType *type, DWORD flags) {
  return copier_set_type((Copier *)iface, TRUE, id, type, flags);
}
static HRESULT WINAPI copier_SetOutputType(IMFTransform *iface, DWORD id, IMFMediaType *type, DWORD flags) {
  return copier_set_type((Copier *)iface, FALSE, id, type, flags);
}
static HRESULT copier_current_type(Copier *me, BOOL input, DWORD id, IMFMediaType **type) {
  HRESULT hr;
  if (!type) return E_POINTER;
  *type = NULL;
  if (id) return MF_E_INVALIDSTREAMNUMBER;
  EnterCriticalSection(&me->cs);
  if (!(input ? me->input_set : me->output_set)) hr = MF_E_TRANSFORM_TYPE_NOT_SET;
  else hr = media_type_clone(me->type, type);
  LeaveCriticalSection(&me->cs);
  return hr;
}
static HRESULT WINAPI copier_GetInputCurrentType(IMFTransform *iface, DWORD id, IMFMediaType **type) { return copier_current_type((Copier *)iface, TRUE, id, type); }
static HRESULT WINAPI copier_GetOutputCurrentType(IMFTransform *iface, DWORD id, IMFMediaType **type) { return copier_current_type((Copier *)iface, FALSE, id, type); }
static HRESULT WINAPI copier_GetInputStatus(IMFTransform *iface, DWORD id, DWORD *status) {
  Copier *me = (Copier *)iface;
  HRESULT hr = S_OK;
  if (!status) return E_POINTER;
  *status = 0;
  if (id) return MF_E_INVALIDSTREAMNUMBER;
  EnterCriticalSection(&me->cs);
  if (!me->input_set) hr = MF_E_TRANSFORM_TYPE_NOT_SET;
  else if (!me->sample) *status = MFT_INPUT_STATUS_ACCEPT_DATA;
  LeaveCriticalSection(&me->cs);
  return hr;
}
static HRESULT WINAPI copier_GetOutputStatus(IMFTransform *iface, DWORD *status) {
  Copier *me = (Copier *)iface;
  HRESULT hr = S_OK;
  if (!status) return E_POINTER;
  *status = 0;
  EnterCriticalSection(&me->cs);
  if (!me->output_set) hr = MF_E_TRANSFORM_TYPE_NOT_SET;
  else if (me->sample) *status = MFT_OUTPUT_STATUS_SAMPLE_READY;
  LeaveCriticalSection(&me->cs);
  return hr;
}
static HRESULT WINAPI copier_SetOutputBounds(IMFTransform *iface, LONGLONG lower, LONGLONG upper) { return E_NOTIMPL; }
static HRESULT WINAPI copier_ProcessEvent(IMFTransform *iface, DWORD id, IMFMediaEvent *event) { return E_NOTIMPL; }
/* A flush drops the sample that waits; no other message asks anything of a transform that keeps no state. */
static HRESULT WINAPI copier_ProcessMessage(IMFTransform *iface, MFT_MESSAGE_TYPE message, ULONG_PTR parameter) {
  Copier *me = (Copier *)iface;
  IMFSample *dropped = NULL;
  if (message != MFT_MESSAGE_COMMAND_FLUSH) return S_OK;
  EnterCriticalSection(&me->cs);
  dropped = me->sample;
  me->sample = NULL;
  LeaveCriticalSection(&me->cs);
  if (dropped) IMFSample_Release(dropped);
  return S_OK;
}
static HRESULT WINAPI copier_ProcessInput(IMFTransform *iface, DWORD id, IMFSample *sample, DWORD flags) {
  Copier *me = (Copier *)iface;
  HRESULT hr = S_OK;
  if (!sample) return E_POINTER;
  if (id) return MF_E_INVALIDSTREAMNUMBER;
  if (flags) return E_INVALIDARG;
  EnterCriticalSection(&me->cs);
  if (!me->input_set || !me->output_set) hr = MF_E_TRANSFORM_TYPE_NOT_SET;
  else if (me->sample) hr = MF_E_NOTACCEPTING;
  else { me->sample = sample; IMFSample_AddRef(me->sample); }
  LeaveCriticalSection(&me->cs);
  return hr;
}
/* Copies the waiting sample into the caller's: the attributes, the flags, the time and duration (each only if the input has one), and the data into
 * the output sample's first buffer, which must be large enough. The waiting sample stays if the copy fails. */
static HRESULT WINAPI copier_ProcessOutput(IMFTransform *iface, DWORD flags, DWORD count, MFT_OUTPUT_DATA_BUFFER *buffers, DWORD *status) {
  Copier *me = (Copier *)iface;
  IMFSample *source;
  IMFMediaBuffer *buffer = NULL;
  DWORD sample_flags = 0;
  LONGLONG time;
  HRESULT hr;
  if (!buffers || !status) return E_POINTER;
  *status = 0;
  if (flags || count != 1) return E_INVALIDARG;
  if (buffers[0].dwStreamID) return MF_E_INVALIDSTREAMNUMBER;
  EnterCriticalSection(&me->cs);
  if (!me->input_set || !me->output_set) hr = MF_E_TRANSFORM_TYPE_NOT_SET;
  else if (!(source = me->sample)) hr = MF_E_TRANSFORM_NEED_MORE_INPUT;
  else if (!buffers[0].pSample) hr = E_INVALIDARG;
  else {
    IMFSample *target = buffers[0].pSample;
    if (SUCCEEDED(hr = IMFSample_GetBufferByIndex(target, 0, &buffer)) && SUCCEEDED(hr = IMFSample_CopyToBuffer(source, buffer)) &&
        SUCCEEDED(hr = IMFSample_CopyAllItems(source, (IMFAttributes *)target))) {
      if (SUCCEEDED(IMFSample_GetSampleFlags(source, &sample_flags))) IMFSample_SetSampleFlags(target, sample_flags);
      if (SUCCEEDED(IMFSample_GetSampleTime(source, &time))) IMFSample_SetSampleTime(target, time);
      if (SUCCEEDED(IMFSample_GetSampleDuration(source, &time))) IMFSample_SetSampleDuration(target, time);
      me->sample = NULL;
      IMFSample_Release(source);
    }
    if (buffer) IMFMediaBuffer_Release(buffer);
  }
  buffers[0].dwStatus = 0;
  buffers[0].pEvents = NULL;
  LeaveCriticalSection(&me->cs);
  return hr;
}
static const IMFTransformVtbl copier_vtbl = {
  copier_QueryInterface, copier_AddRef, copier_Release, copier_GetStreamLimits, copier_GetStreamCount, copier_GetStreamIDs, copier_GetInputStreamInfo,
  copier_GetOutputStreamInfo, copier_GetAttributes, copier_GetInputStreamAttributes, copier_GetOutputStreamAttributes, copier_DeleteInputStream,
  copier_AddInputStreams, copier_GetInputAvailableType, copier_GetOutputAvailableType, copier_SetInputType, copier_SetOutputType, copier_GetInputCurrentType,
  copier_GetOutputCurrentType, copier_GetInputStatus, copier_GetOutputStatus, copier_SetOutputBounds, copier_ProcessEvent, copier_ProcessMessage,
  copier_ProcessInput, copier_ProcessOutput,
};
EXPORT HRESULT WINAPI MFCreateSampleCopierMFT(IMFTransform **transform) {
  HRESULT hr = E_OUTOFMEMORY;
  if (!transform) return E_POINTER;
  *transform = NULL;
  Copier *me = mf_calloc(sizeof *me);
  if (!me || FAILED(hr = MFCreateAttributes(&me->attributes, 0))) {
    mf_free(me);
    return hr;
  }
  me->iface.lpVtbl = (IMFTransformVtbl *)&copier_vtbl;
  me->ref = 1;
  InitializeCriticalSection(&me->cs);
  *transform = &me->iface;
  return S_OK;
}
