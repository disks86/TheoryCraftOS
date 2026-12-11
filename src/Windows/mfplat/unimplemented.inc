/* mfplat.dll: documented functions that cannot be implemented in this system. Included by mfplat.c.
 *
 * Each fails with E_NOTIMPL and leaves its out-parameters empty, so that a program that checks the result takes its error path and one that does not finds a
 * null pointer rather than whatever was on its stack. The exports that are not listed here either (undocumented or internal ones, content protection,
 * sockets, tracing) come from the generated stubs, which fail with E_NOTIMPL as well. */

#define CLEAR_OUT(p) do { if (p) *(p) = NULL; } while (0)

/* A buffer over a Windows Imaging Component bitmap: there is no windowscodecs.dll in this system, so no program can have an IWICBitmap to give. */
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

/* Multiplexed streams: an attribute store, a media type and a sample that stand for those of several substreams. Windows documents the manager interfaces
 * they answer for (IMFMuxStreamAttributesManager, IMFMuxStreamMediaTypeManager, IMFMuxStreamSampleManager) but not what the objects themselves hold - the
 * attributes of the combined store and type, the buffers and times of the combined sample, which stream masks a type accepts, the errors of a bad index -
 * and a multiplexed source's consumers read exactly those. Rather than guess them, the three fail. */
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
