/* mf.dll: documented functions that are not implemented. Included by mf.c.
 *
 * Each fails with E_NOTIMPL and leaves its out-parameters empty, so that a program that checks the result takes its error path and one that does not finds a
 * null pointer rather than whatever was on its stack. They are the parts of the pipeline this library does not have yet: the media session and the
 * sequencer source, the audio and video renderers, ASF, the media sinks that write files, transcoding, the aggregate source, and the network and
 * protected-path objects (which need a credential store, a proxy configuration, signed binaries and a protected process). The exports that are not listed
 * here either (undocumented or internal ones: the scheme and byte stream plug-ins, the cache, the PROPVARIANT helpers) come from the generated stubs,
 * which fail with E_NOTIMPL as well.
 * (Interfaces this mingw-w64 does not declare are passed as untyped pointers: only their out-parameters matter here.) */

/* The media session and what feeds it */
EXPORT HRESULT WINAPI MFCreateMediaSession(IMFAttributes *configuration, IMFMediaSession **session) {
  CLEAR_OUT(session);
  return E_NOTIMPL;
}
EXPORT HRESULT WINAPI MFCreatePMPMediaSession(DWORD flags, IMFAttributes *configuration, IMFMediaSession **session, IMFActivate **enabler) {
  CLEAR_OUT(session);
  CLEAR_OUT(enabler);
  return E_NOTIMPL;
}
EXPORT HRESULT WINAPI MFCreateSequencerSource(IUnknown *reserved, IMFSequencerSource **source) {
  CLEAR_OUT(source);
  return E_NOTIMPL;
}
EXPORT HRESULT WINAPI MFCreateAggregateSource(IMFCollection *sources, IMFMediaSource **source) {
  CLEAR_OUT(source);
  return E_NOTIMPL;
}

/* The renderers */
EXPORT HRESULT WINAPI MFCreateAudioRenderer(IMFAttributes *attributes, IMFMediaSink **sink) {
  CLEAR_OUT(sink);
  return E_NOTIMPL;
}
EXPORT HRESULT WINAPI MFCreateAudioRendererActivate(IMFActivate **activate) {
  CLEAR_OUT(activate);
  return E_NOTIMPL;
}
EXPORT HRESULT WINAPI MFCreateVideoRenderer(REFIID riid, void **renderer) {
  CLEAR_OUT(renderer);
  return E_NOTIMPL;
}
EXPORT HRESULT WINAPI MFCreateVideoRendererActivate(HWND window, IMFActivate **activate) {
  CLEAR_OUT(activate);
  return E_NOTIMPL;
}

/* ASF */
EXPORT HRESULT WINAPI MFCreateASFContentInfo(IMFASFContentInfo **info) {
  CLEAR_OUT(info);
  return E_NOTIMPL;
}
EXPORT HRESULT WINAPI MFCreateASFIndexer(IMFASFIndexer **indexer) {
  CLEAR_OUT(indexer);
  return E_NOTIMPL;
}
EXPORT HRESULT WINAPI MFCreateASFIndexerByteStream(IMFByteStream *content, QWORD index_start, IMFByteStream **index) {
  CLEAR_OUT(index);
  return E_NOTIMPL;
}
EXPORT HRESULT WINAPI MFCreateASFMediaSink(IMFByteStream *stream, IMFMediaSink **sink) {
  CLEAR_OUT(sink);
  return E_NOTIMPL;
}
EXPORT HRESULT WINAPI MFCreateASFMediaSinkActivate(LPCWSTR file, IMFASFContentInfo *info, IMFActivate **activate) {
  CLEAR_OUT(activate);
  return E_NOTIMPL;
}
EXPORT HRESULT WINAPI MFCreateASFMultiplexer(IMFASFMultiplexer **multiplexer) {
  CLEAR_OUT(multiplexer);
  return E_NOTIMPL;
}
EXPORT HRESULT WINAPI MFCreateASFProfile(IMFASFProfile **profile) {
  CLEAR_OUT(profile);
  return E_NOTIMPL;
}
EXPORT HRESULT WINAPI MFCreateASFProfileFromPresentationDescriptor(IMFPresentationDescriptor *descriptor, IMFASFProfile **profile) {
  CLEAR_OUT(profile);
  return E_NOTIMPL;
}
EXPORT HRESULT WINAPI MFCreatePresentationDescriptorFromASFProfile(IMFASFProfile *profile, IMFPresentationDescriptor **descriptor) {
  CLEAR_OUT(descriptor);
  return E_NOTIMPL;
}
EXPORT HRESULT WINAPI MFCreateASFSplitter(IMFASFSplitter **splitter) {
  CLEAR_OUT(splitter);
  return E_NOTIMPL;
}
EXPORT HRESULT WINAPI MFCreateASFStreamSelector(IMFASFProfile *profile, void **selector) {
  CLEAR_OUT(selector);
  return E_NOTIMPL;
}
EXPORT HRESULT WINAPI MFCreateASFStreamingMediaSink(IMFByteStream *stream, IMFMediaSink **sink) {
  CLEAR_OUT(sink);
  return E_NOTIMPL;
}
EXPORT HRESULT WINAPI MFCreateASFStreamingMediaSinkActivate(IMFActivate *stream_activate, IMFASFContentInfo *info, IMFActivate **activate) {
  CLEAR_OUT(activate);
  return E_NOTIMPL;
}

/* The media sinks that write files */
EXPORT HRESULT WINAPI MFCreate3GPMediaSink(IMFByteStream *stream, IMFMediaType *video, IMFMediaType *audio, IMFMediaSink **sink) {
  CLEAR_OUT(sink);
  return E_NOTIMPL;
}
EXPORT HRESULT WINAPI MFCreateMPEG4MediaSink(IMFByteStream *stream, IMFMediaType *video, IMFMediaType *audio, IMFMediaSink **sink) {
  CLEAR_OUT(sink);
  return E_NOTIMPL;
}
EXPORT HRESULT WINAPI MFCreateFMPEG4MediaSink(IMFByteStream *stream, IMFMediaType *video, IMFMediaType *audio, IMFMediaSink **sink) {
  CLEAR_OUT(sink);
  return E_NOTIMPL;
}
EXPORT HRESULT WINAPI MFCreateMP3MediaSink(IMFByteStream *stream, IMFMediaSink **sink) {
  CLEAR_OUT(sink);
  return E_NOTIMPL;
}
EXPORT HRESULT WINAPI MFCreateAC3MediaSink(IMFByteStream *stream, IMFMediaType *audio, IMFMediaSink **sink) {
  CLEAR_OUT(sink);
  return E_NOTIMPL;
}
EXPORT HRESULT WINAPI MFCreateADTSMediaSink(IMFByteStream *stream, IMFMediaType *audio, IMFMediaSink **sink) {
  CLEAR_OUT(sink);
  return E_NOTIMPL;
}
EXPORT HRESULT WINAPI MFCreateMuxSink(GUID subtype, IMFAttributes *attributes, IMFByteStream *stream, IMFMediaSink **sink) {
  CLEAR_OUT(sink);
  return E_NOTIMPL;
}

/* Transcoding */
EXPORT HRESULT WINAPI MFCreateTranscodeProfile(IMFTranscodeProfile **profile) {
  CLEAR_OUT(profile);
  return E_NOTIMPL;
}
EXPORT HRESULT WINAPI MFCreateTranscodeSinkActivate(IMFActivate **activate) {
  CLEAR_OUT(activate);
  return E_NOTIMPL;
}
EXPORT HRESULT WINAPI MFCreateTranscodeTopology(IMFMediaSource *source, LPCWSTR file, IMFTranscodeProfile *profile, IMFTopology **topology) {
  CLEAR_OUT(topology);
  return E_NOTIMPL;
}
EXPORT HRESULT WINAPI MFCreateTranscodeTopologyFromByteStream(IMFMediaSource *source, IMFByteStream *stream, IMFTranscodeProfile *profile, IMFTopology **topology) {
  CLEAR_OUT(topology);
  return E_NOTIMPL;
}
EXPORT HRESULT WINAPI MFTranscodeGetAudioOutputAvailableTypes(REFGUID subtype, DWORD flags, IMFAttributes *configuration, IMFCollection **types) {
  CLEAR_OUT(types);
  return E_NOTIMPL;
}
EXPORT HRESULT WINAPI MFCreateWMAEncoderActivate(IMFMediaType *type, IPropertyStore *properties, IMFActivate **activate) {
  CLEAR_OUT(activate);
  return E_NOTIMPL;
}
EXPORT HRESULT WINAPI MFCreateWMVEncoderActivate(IMFMediaType *type, IPropertyStore *properties, IMFActivate **activate) {
  CLEAR_OUT(activate);
  return E_NOTIMPL;
}

/* The network */
EXPORT HRESULT WINAPI MFCreateCredentialCache(void **cache) {
  CLEAR_OUT(cache);
  return E_NOTIMPL;
}
EXPORT HRESULT WINAPI MFCreateNetSchemePlugin(REFIID riid, void **handler) {
  CLEAR_OUT(handler);
  return E_NOTIMPL;
}
EXPORT HRESULT WINAPI MFCreateProxyLocator(LPCWSTR protocol, IPropertyStore *configuration, IMFNetProxyLocator **locator) {
  CLEAR_OUT(locator);
  return E_NOTIMPL;
}
EXPORT HRESULT WINAPI MFCreateRemoteDesktopPlugin(IMFRemoteDesktopPlugin **plugin) {
  CLEAR_OUT(plugin);
  return E_NOTIMPL;
}

/* The protected media path. The system and local identifiers name this machine to a licence server: there is nothing here they could truthfully say. */
EXPORT HRESULT WINAPI MFCreatePMPServer(DWORD flags, IMFPMPServer **server) {
  CLEAR_OUT(server);
  return E_NOTIMPL;
}
EXPORT HRESULT WINAPI MFCreateProtectedEnvironmentAccess(void **access) {
  CLEAR_OUT(access);
  return E_NOTIMPL;
}
EXPORT HRESULT WINAPI MFLoadSignedLibrary(LPCWSTR name, void **library) {
  CLEAR_OUT(library);
  return E_NOTIMPL;
}
EXPORT HRESULT WINAPI MFGetSystemId(void **id) {
  CLEAR_OUT(id);
  return E_NOTIMPL;
}
EXPORT HRESULT WINAPI MFGetLocalId(const BYTE *verifier, UINT32 size, LPWSTR *id) {
  CLEAR_OUT(id);
  return E_NOTIMPL;
}
EXPORT HRESULT WINAPI MFCreateEncryptedMediaExtensionsStoreActivate(void *host, IStream *stream, LPCWSTR class_id, IMFActivate **activate) {
  CLEAR_OUT(activate);
  return E_NOTIMPL;
}
