/* mfplat.dll: documented functions outside the platform core that are not implemented. Included by mfplat.c.
 *
 * Each fails with E_NOTIMPL and leaves its out-parameters empty, so that a program that checks the result takes its error path and one that does not finds a
 * null pointer rather than whatever was on its stack. They need parts of Media Foundation this library does not have yet: byte streams and the file and
 * network layer under them, the source resolver and its scheme and byte-stream handlers, presentation and stream descriptors, the presentation clock's time
 * source, the plug-in control list, WIC bitmaps, and the multiplexed-stream helpers. The exports that are not listed here either (undocumented or internal
 * ones, content protection, sockets, tracing) come from the generated stubs, which fail with E_NOTIMPL as well. */

#define CLEAR_OUT(p) do { if (p) *(p) = NULL; } while (0)

EXPORT HRESULT WINAPI MFCreatePresentationDescriptor(DWORD count, IMFStreamDescriptor **streams, IMFPresentationDescriptor **descriptor) {
  CLEAR_OUT(descriptor);
  return E_NOTIMPL;
}
EXPORT HRESULT WINAPI MFCreateStreamDescriptor(DWORD id, DWORD count, IMFMediaType **types, IMFStreamDescriptor **descriptor) {
  CLEAR_OUT(descriptor);
  return E_NOTIMPL;
}
EXPORT HRESULT WINAPI MFSerializePresentationDescriptor(IMFPresentationDescriptor *descriptor, DWORD *size, BYTE **data) {
  if (size) *size = 0;
  CLEAR_OUT(data);
  return E_NOTIMPL;
}
EXPORT HRESULT WINAPI MFDeserializePresentationDescriptor(DWORD size, BYTE *data, IMFPresentationDescriptor **descriptor) {
  CLEAR_OUT(descriptor);
  return E_NOTIMPL;
}
EXPORT HRESULT WINAPI MFCreateSourceResolver(IMFSourceResolver **resolver) {
  CLEAR_OUT(resolver);
  return E_NOTIMPL;
}
EXPORT HRESULT WINAPI MFCreateSystemTimeSource(IMFPresentationTimeSource **source) {
  CLEAR_OUT(source);
  return E_NOTIMPL;
}
EXPORT HRESULT WINAPI MFGetPluginControl(IMFPluginControl **control) {
  CLEAR_OUT(control);
  return E_NOTIMPL;
}
EXPORT HRESULT WINAPI MFGetSupportedMimeTypes(PROPVARIANT *types) {
  if (types) PropVariantInit(types);
  return E_NOTIMPL;
}
EXPORT HRESULT WINAPI MFGetSupportedSchemes(PROPVARIANT *schemes) {
  if (schemes) PropVariantInit(schemes);
  return E_NOTIMPL;
}

/* Byte streams */
EXPORT HRESULT WINAPI MFCreateFile(MF_FILE_ACCESSMODE access, MF_FILE_OPENMODE open, MF_FILE_FLAGS flags, LPCWSTR url, IMFByteStream **stream) {
  CLEAR_OUT(stream);
  return E_NOTIMPL;
}
EXPORT HRESULT WINAPI MFCreateTempFile(MF_FILE_ACCESSMODE access, MF_FILE_OPENMODE open, MF_FILE_FLAGS flags, IMFByteStream **stream) {
  CLEAR_OUT(stream);
  return E_NOTIMPL;
}
EXPORT HRESULT WINAPI MFBeginCreateFile(MF_FILE_ACCESSMODE access, MF_FILE_OPENMODE open, MF_FILE_FLAGS flags, LPCWSTR url, IMFAsyncCallback *callback, IUnknown *state,
                                        IUnknown **cancel) {
  CLEAR_OUT(cancel);
  return E_NOTIMPL;
}
EXPORT HRESULT WINAPI MFEndCreateFile(IMFAsyncResult *result, IMFByteStream **stream) {
  CLEAR_OUT(stream);
  return E_NOTIMPL;
}
EXPORT HRESULT WINAPI MFCancelCreateFile(IUnknown *cancel) { return E_NOTIMPL; }
EXPORT HRESULT WINAPI MFCreateMFByteStreamOnStream(IStream *stream, IMFByteStream **bytestream) {
  CLEAR_OUT(bytestream);
  return E_NOTIMPL;
}
EXPORT HRESULT WINAPI MFCreateMFByteStreamOnStreamEx(IUnknown *stream, IMFByteStream **bytestream) {
  CLEAR_OUT(bytestream);
  return E_NOTIMPL;
}
EXPORT HRESULT WINAPI MFCreateStreamOnMFByteStream(IMFByteStream *bytestream, IStream **stream) {
  CLEAR_OUT(stream);
  return E_NOTIMPL;
}
EXPORT HRESULT WINAPI MFCreateStreamOnMFByteStreamEx(IMFByteStream *bytestream, REFIID riid, void **stream) {
  CLEAR_OUT(stream);
  return E_NOTIMPL;
}
EXPORT HRESULT WINAPI MFCreateMFByteStreamWrapper(IMFByteStream *bytestream, IMFByteStream **wrapper) {
  CLEAR_OUT(wrapper);
  return E_NOTIMPL;
}

/* Buffers over objects of other libraries */
EXPORT HRESULT WINAPI MFCreateWICBitmapBuffer(REFGUID riid, IUnknown *bitmap, IMFMediaBuffer **buffer) {
  CLEAR_OUT(buffer);
  return E_NOTIMPL;
}

/* Samples: the two below keep several samples in one (and take them apart again) in a form Windows does not document, so there is nothing to match. */
EXPORT HRESULT WINAPI MFCombineSamples(IMFSample *sample, IMFSample *added, DWORD max_duration_ms, BOOL *merged) {
  if (merged) *merged = FALSE;
  return E_NOTIMPL;
}
EXPORT HRESULT WINAPI MFSplitSample(IMFSample *sample, IMFSample **samples, DWORD count, DWORD *written) {
  if (written) *written = 0;
  return E_NOTIMPL;
}

/* Multiplexed streams */
EXPORT HRESULT WINAPI MFCreateMuxStreamAttributes(IMFCollection *attributes, IMFAttributes **mux) {
  CLEAR_OUT(mux);
  return E_NOTIMPL;
}
EXPORT HRESULT WINAPI MFCreateMuxStreamMediaType(IMFCollection *types, IMFMediaType **mux) {
  CLEAR_OUT(mux);
  return E_NOTIMPL;
}
EXPORT HRESULT WINAPI MFCreateMuxStreamSample(IMFCollection *samples, IMFSample **mux) {
  CLEAR_OUT(mux);
  return E_NOTIMPL;
}

/* MFInitVideoFormat fills a structure for one of the named standard formats (MFStandardVideoFormat: NTSC, PAL, the DVD and ATSC ones): their table is not here. */
EXPORT HRESULT WINAPI MFInitVideoFormat(MFVIDEOFORMAT *format, MFStandardVideoFormat type) { return E_NOTIMPL; }
/* The merit of a hardware transform comes from its signed certificate, which nothing here can check. */
EXPORT HRESULT WINAPI MFGetMFTMerit(IUnknown *transform, UINT32 verifier_size, const BYTE *verifier, DWORD *merit) {
  if (merit) *merit = 0;
  return E_NOTIMPL;
}
/* Work queues bound to a file's I/O completion port. */
EXPORT HRESULT WINAPI MFJoinWorkQueue(DWORD queue, HANDLE file, HANDLE *cookie) {
  CLEAR_OUT(cookie);
  return E_NOTIMPL;
}
EXPORT HRESULT WINAPI MFUnjoinWorkQueue(DWORD queue, HANDLE cookie) { return E_NOTIMPL; }
