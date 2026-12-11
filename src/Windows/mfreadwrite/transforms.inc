/* mfreadwrite.dll: the transforms between a stream and its reader or writer. Included by mfreadwrite.c.
 *
 * A chain is a list of stages, each one transform (IMFTransform) with one input and one output stream; a sample put into a stage goes through it and
 * every stage after it, and what leaves the last stage is handed to the chain's owner (ChainSink). The loop is the documented one: ProcessInput, then
 * ProcessOutput until MF_E_TRANSFORM_NEED_MORE_INPUT; MF_E_NOTACCEPTING on input means the output must be taken first; MF_E_TRANSFORM_STREAM_CHANGE on
 * output means the transform has a new output type, which is agreed on (with the next stage, or with the owner) before the output is asked for again.
 * At the end of a stream each stage is told (MFT_MESSAGE_NOTIFY_END_OF_STREAM), drained (MFT_MESSAGE_COMMAND_DRAIN) and emptied, first to last.
 *
 * An asynchronous transform (MF_TRANSFORM_ASYNC: a hardware codec, found only when hardware transforms are asked for) says with events when it wants
 * input (METransformNeedInput) and has output (METransformHaveOutput); the chain unlocks it and waits for those events where it would have called a
 * synchronous one, so the callers see no difference.
 *
 * Transforms are found with MFTEnumEx by category and by the major types and subtypes they turn into each other, the process's local registrations
 * included; the best match first, as the enumeration sorts them. */

typedef struct Stage {
  IMFTransform *transform;
  IMFActivate *activate;      /* what made it (shut down with it), or NULL for a transform the program gave */
  GUID category;
  BOOL added;      /* by the program (IMFSourceReaderEx::AddTransformForStream) */
  IMFMediaEventGenerator *events;      /* an asynchronous transform's */
  UINT32 need_input;      /* its METransformNeedInput events not yet answered with input */
} Stage;
typedef struct Chain {
  Stage *stages;
  UINT32 count;
} Chain;
/* Where the output of a chain goes: a sample that left the last stage, and a new output type of the last stage (FALSE: the owner cannot take it). */
typedef struct ChainSink {
  HRESULT (*output)(void *owner, IMFSample *sample);
  HRESULT (*type_changed)(void *owner, IMFMediaType *type);
  void *owner;
} ChainSink;

/* What a reader or writer was told about the transforms it may use (its attributes). */
typedef struct TransformPolicy {
  BOOL hardware;      /* MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS */
  BOOL converters;      /* not MF_READWRITE_DISABLE_CONVERTERS */
  BOOL video_processing;      /* MF_SOURCE_READER_ENABLE_VIDEO_PROCESSING or ..._ADVANCED_VIDEO_PROCESSING (a writer always converts) */
  BOOL low_latency;      /* MF_LOW_LATENCY */
  IUnknown *d3d_manager;      /* MF_SOURCE_READER_D3D_MANAGER / MF_SINK_WRITER_D3D_MANAGER, unless MF_SOURCE_READER_DISABLE_DXVA */
} TransformPolicy;

static HRESULT chain_push(Chain *chain, UINT32 first, IMFSample *sample, const ChainSink *sink);

static void stage_release(Stage *stage) {
  if (stage->events) IMFMediaEventGenerator_Release(stage->events);
  if (stage->transform) IMFTransform_Release(stage->transform);
  if (stage->activate) {
    IMFActivate_ShutdownObject(stage->activate);
    IMFActivate_Release(stage->activate);
  }
  memset(stage, 0, sizeof *stage);
}
/* Takes the stages from `from` on out of the chain. */
static void chain_truncate(Chain *chain, UINT32 from) {
  while (chain->count > from) stage_release(&chain->stages[--chain->count]);
  if (!chain->count) {
    mf_free(chain->stages);
    chain->stages = NULL;
  }
}
static void chain_clear(Chain *chain) { chain_truncate(chain, 0); }
/* Appends a stage (the chain takes it over; on failure it is released). */
static HRESULT chain_append(Chain *chain, Stage *stage) {
  Stage *grown = mf_realloc_array(chain->stages, (SIZE_T)chain->count + 1, sizeof *grown);
  if (!grown) {
    stage_release(stage);
    return E_OUTOFMEMORY;
  }
  chain->stages = grown;
  chain->stages[chain->count++] = *stage;
  memset(stage, 0, sizeof *stage);
  return S_OK;
}
static void chain_message(Chain *chain, MFT_MESSAGE_TYPE message) {
  for (UINT32 i = 0; i < chain->count; ++i) IMFTransform_ProcessMessage(chain->stages[i].transform, message, 0);
}
/* What was put in and not yet taken out is thrown away. */
static void chain_flush(Chain *chain) {
  for (UINT32 i = 0; i < chain->count; ++i) {
    Stage *stage = &chain->stages[i];
    IMFTransform_ProcessMessage(stage->transform, MFT_MESSAGE_COMMAND_FLUSH, 0);
    /* (an asynchronous transform asks for input anew after a flush once it is told that streaming starts) */
    if (stage->events) {
      IMFMediaEvent *event = NULL;
      stage->need_input = 0;
      while (SUCCEEDED(IMFMediaEventGenerator_GetEvent(stage->events, MF_EVENT_FLAG_NO_WAIT, &event)) && event) {
        IMFMediaEvent_Release(event);
        event = NULL;
      }
      IMFTransform_ProcessMessage(stage->transform, MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0);
    }
  }
}
static void chain_start(Chain *chain) {
  chain_message(chain, MFT_MESSAGE_NOTIFY_BEGIN_STREAMING);
  chain_message(chain, MFT_MESSAGE_NOTIFY_START_OF_STREAM);
}

/* The output type of a stage, as the transform has it. */
static HRESULT stage_output_type(const Stage *stage, IMFMediaType **type) {
  *type = NULL;
  return IMFTransform_GetOutputCurrentType(stage->transform, 0, type);
}

/* The transform has a new output type (MF_E_TRANSFORM_STREAM_CHANGE): the first type it offers with the subtype it had (else the first it will take) is
 * set, and whoever comes next is given it as its input. */
static HRESULT stage_change_output(Chain *chain, UINT32 index, const ChainSink *sink) {
  Stage *stage = &chain->stages[index];
  IMFMediaType *old = NULL, *chosen = NULL;
  GUID old_subtype = GUID_NULL;
  HRESULT hr = MF_E_INVALIDMEDIATYPE;
  if (SUCCEEDED(IMFTransform_GetOutputCurrentType(stage->transform, 0, &old)) && old) {
    type_subtype(old, &old_subtype);
    IMFMediaType_Release(old);
  }
  for (int pass = 0; pass < 2 && !chosen; ++pass) {
    for (DWORD i = 0;; ++i) {
      IMFMediaType *offered = NULL;
      GUID subtype = GUID_NULL;
      if (FAILED(IMFTransform_GetOutputAvailableType(stage->transform, 0, i, &offered)) || !offered) break;
      type_subtype(offered, &subtype);
      if ((pass == 1 || guid_equal(&subtype, &old_subtype)) && SUCCEEDED(hr = IMFTransform_SetOutputType(stage->transform, 0, offered, 0))) {
        chosen = offered;
        break;
      }
      IMFMediaType_Release(offered);
    }
  }
  if (!chosen) return FAILED(hr) ? hr : MF_E_INVALIDMEDIATYPE;
  if (index + 1 < chain->count) hr = IMFTransform_SetInputType(chain->stages[index + 1].transform, 0, chosen, 0);
  else hr = sink->type_changed(sink->owner, chosen);
  IMFMediaType_Release(chosen);
  return hr;
}

/* Asks a stage for one output sample and sends it on. S_OK: one was sent on, or - `*changed` - the output type changed and the sample is still to be
 * asked for; S_FALSE: the stage has none. */
static HRESULT stage_output(Chain *chain, UINT32 index, const ChainSink *sink, BOOL *changed) {
  Stage *stage = &chain->stages[index];
  MFT_OUTPUT_STREAM_INFO info;
  MFT_OUTPUT_DATA_BUFFER output;
  DWORD status = 0;
  HRESULT hr;
  *changed = FALSE;
  memset(&info, 0, sizeof info);
  memset(&output, 0, sizeof output);
  if (FAILED(hr = IMFTransform_GetOutputStreamInfo(stage->transform, 0, &info))) return hr;
  if (!(info.dwFlags & (MFT_OUTPUT_STREAM_PROVIDES_SAMPLES | MFT_OUTPUT_STREAM_CAN_PROVIDE_SAMPLES))) {
    /* (the caller's sample: of the size and alignment the transform asks for; a transform that names no size gets a block that holds most frames) */
    IMFMediaBuffer *buffer = NULL;
    const DWORD bytes = info.cbSize ? info.cbSize : 0x10000;
    if (info.cbAlignment > 1) hr = MFCreateAlignedMemoryBuffer(bytes, info.cbAlignment - 1, &buffer);
    else hr = MFCreateMemoryBuffer(bytes, &buffer);
    if (SUCCEEDED(hr) && SUCCEEDED(hr = MFCreateSample(&output.pSample))) hr = IMFSample_AddBuffer(output.pSample, buffer);
    if (buffer) IMFMediaBuffer_Release(buffer);
    if (FAILED(hr)) {
      if (output.pSample) IMFSample_Release(output.pSample);
      return hr;
    }
  }
  hr = IMFTransform_ProcessOutput(stage->transform, 0, 1, &output, &status);
  if (output.pEvents) IMFCollection_Release(output.pEvents);
  if (hr == MF_E_TRANSFORM_STREAM_CHANGE) {
    if (SUCCEEDED(hr = stage_change_output(chain, index, sink))) {
      *changed = TRUE;
      hr = S_OK;
    }
  } else if (hr == MF_E_TRANSFORM_NEED_MORE_INPUT) hr = S_FALSE;
  else if (SUCCEEDED(hr)) {
    if (!output.pSample || (output.dwStatus & MFT_OUTPUT_DATA_BUFFER_NO_SAMPLE)) hr = S_FALSE;
    else if (SUCCEEDED(hr = chain_push(chain, index + 1, output.pSample, sink))) hr = S_OK;
  }
  if (output.pSample) IMFSample_Release(output.pSample);
  return hr;
}
/* Everything a synchronous stage has ready. */
static HRESULT stage_pull(Chain *chain, UINT32 index, const ChainSink *sink) {
  BOOL changed;
  HRESULT hr;
  while ((hr = stage_output(chain, index, sink, &changed)) == S_OK) {}
  return FAILED(hr) ? hr : S_OK;
}
/* One event of an asynchronous stage, waited for or not. S_FALSE: there was none (not waiting). `*drained` is set by METransformDrainComplete. */
static HRESULT stage_event(Chain *chain, UINT32 index, const ChainSink *sink, BOOL wait, BOOL *drained) {
  Stage *stage = &chain->stages[index];
  IMFMediaEvent *event = NULL;
  MediaEventType type = MEUnknown;
  HRESULT status = S_OK;
  HRESULT hr = IMFMediaEventGenerator_GetEvent(stage->events, wait ? 0 : MF_EVENT_FLAG_NO_WAIT, &event);
  if (hr == MF_E_NO_EVENTS_AVAILABLE) return S_FALSE;
  if (FAILED(hr)) return hr;
  IMFMediaEvent_GetType(event, &type);
  IMFMediaEvent_GetStatus(event, &status);
  IMFMediaEvent_Release(event);
  if (type == METransformNeedInput) ++stage->need_input;
  else if (type == METransformHaveOutput) {
    /* (the one output it announced: after a change of the output type it is still to be taken) */
    BOOL changed = FALSE;
    hr = stage_output(chain, index, sink, &changed);
    if (hr == S_OK && changed) hr = stage_output(chain, index, sink, &changed);
    return FAILED(hr) ? hr : S_OK;
  } else if (type == METransformDrainComplete) {
    if (drained) *drained = TRUE;
  } else if (type == MEError) return FAILED(status) ? status : E_FAIL;
  return S_OK;
}

/* Puts a sample into stage `first` (past the last stage: hands it to the owner) and sends on what comes out. */
static HRESULT chain_push(Chain *chain, UINT32 first, IMFSample *sample, const ChainSink *sink) {
  HRESULT hr;
  if (first >= chain->count) return sink->output(sink->owner, sample);
  Stage *stage = &chain->stages[first];
  if (stage->events) {
    /* Asynchronous: wait until it asks for input, give it, then take whatever it has announced by now. */
    while (!stage->need_input)
      if (FAILED(hr = stage_event(chain, first, sink, TRUE, NULL))) return hr;
    --stage->need_input;
    if (FAILED(hr = IMFTransform_ProcessInput(stage->transform, 0, sample, 0))) return hr;
    while ((hr = stage_event(chain, first, sink, FALSE, NULL)) == S_OK) {}
    return FAILED(hr) ? hr : S_OK;
  }
  hr = IMFTransform_ProcessInput(stage->transform, 0, sample, 0);
  if (hr == MF_E_NOTACCEPTING) {
    /* (it is full: its output first, then the sample again) */
    if (FAILED(hr = stage_pull(chain, first, sink))) return hr;
    hr = IMFTransform_ProcessInput(stage->transform, 0, sample, 0);
  }
  if (FAILED(hr)) return hr;
  return stage_pull(chain, first, sink);
}
/* The end of the stream (or of a segment): every stage gives what it still holds, first to last. A drained stage takes input again afterwards. */
static HRESULT chain_drain(Chain *chain, const ChainSink *sink) {
  HRESULT hr = S_OK;
  for (UINT32 i = 0; i < chain->count && SUCCEEDED(hr); ++i) {
    Stage *stage = &chain->stages[i];
    IMFTransform_ProcessMessage(stage->transform, MFT_MESSAGE_NOTIFY_END_OF_STREAM, 0);
    if (FAILED(hr = IMFTransform_ProcessMessage(stage->transform, MFT_MESSAGE_COMMAND_DRAIN, 0))) break;
    if (stage->events) {
      BOOL drained = FALSE;
      while (!drained && SUCCEEDED(hr)) hr = stage_event(chain, i, sink, TRUE, &drained);
    } else hr = stage_pull(chain, i, sink);
    if (SUCCEEDED(hr)) IMFTransform_ProcessMessage(stage->transform, MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0);
  }
  return hr;
}

/* ---- Finding transforms and agreeing on types ---- */

/* A stage of a transform (the stage takes the reference over): it must have one input and one output; an asynchronous one is unlocked; a Direct3D-aware
 * one is given the device manager; MF_LOW_LATENCY is passed on. */
static HRESULT stage_init(Stage *stage, IMFTransform *transform, IMFActivate *activate, const GUID *category, const TransformPolicy *policy) {
  IMFAttributes *attributes = NULL;
  DWORD inputs = 0, outputs = 0;
  memset(stage, 0, sizeof *stage);
  stage->transform = transform;
  if ((stage->activate = activate)) IMFActivate_AddRef(activate);
  stage->category = *category;
  if (FAILED(IMFTransform_GetStreamCount(transform, &inputs, &outputs)) || inputs != 1 || outputs != 1) {
    stage_release(stage);
    return MF_E_INVALIDREQUEST;
  }
  if (SUCCEEDED(IMFTransform_GetAttributes(transform, &attributes)) && attributes) {
    if (attribute_u32(attributes, &MF_TRANSFORM_ASYNC, 0)) {
      if (FAILED(IMFAttributes_SetUINT32(attributes, &MF_TRANSFORM_ASYNC_UNLOCK, 1)) ||
          FAILED(IMFTransform_QueryInterface(transform, &IID_IMFMediaEventGenerator, (void **)&stage->events))) {
        IMFAttributes_Release(attributes);
        stage_release(stage);
        return MF_E_INVALIDREQUEST;
      }
    }
    if (policy->d3d_manager && (attribute_u32(attributes, &MF_SA_D3D_AWARE, 0) || attribute_u32(attributes, &MF_SA_D3D11_AWARE, 0))) {
      IMFTransform_ProcessMessage(transform, MFT_MESSAGE_SET_D3D_MANAGER, (ULONG_PTR)policy->d3d_manager);
    }
    if (policy->low_latency) IMFAttributes_SetUINT32(attributes, &MF_LOW_LATENCY, 1);
    IMFAttributes_Release(attributes);
  }
  return S_OK;
}

/* Sets a transform's output: the first type it offers that `wanted` describes, else `wanted` itself (a complete type the transform did not list).
 * With `wanted` NULL the first offered type it takes. */
static HRESULT transform_set_output(IMFTransform *transform, IMFMediaType *wanted) {
  HRESULT hr = MF_E_INVALIDMEDIATYPE;
  for (DWORD i = 0;; ++i) {
    IMFMediaType *offered = NULL;
    if (FAILED(IMFTransform_GetOutputAvailableType(transform, 0, i, &offered)) || !offered) break;
    const BOOL fits = !wanted || type_within(wanted, offered);
    if (fits) hr = IMFTransform_SetOutputType(transform, 0, offered, 0);
    IMFMediaType_Release(offered);
    if (fits && SUCCEEDED(hr)) return hr;
  }
  if (wanted) hr = IMFTransform_SetOutputType(transform, 0, wanted, 0);
  return FAILED(hr) ? MF_E_INVALIDMEDIATYPE : hr;
}
/* Sets a transform's input: `input` itself, else - with `any` - the first type it offers and takes (a converter before it then makes that). */
static HRESULT transform_set_input(IMFTransform *transform, IMFMediaType *input, BOOL any) {
  HRESULT hr = IMFTransform_SetInputType(transform, 0, input, 0);
  if (SUCCEEDED(hr) || !any) return hr;
  for (DWORD i = 0;; ++i) {
    IMFMediaType *offered = NULL;
    if (FAILED(IMFTransform_GetInputAvailableType(transform, 0, i, &offered)) || !offered) break;
    hr = IMFTransform_SetInputType(transform, 0, offered, 0);
    IMFMediaType_Release(offered);
    if (SUCCEEDED(hr)) return hr;
  }
  return FAILED(hr) ? hr : MF_E_INVALIDMEDIATYPE;
}
/* Connects a transform between `input` and `output` (NULL: any output it offers). Most transforms want their input first; an encoder its output: the
 * order that fails with MF_E_TRANSFORM_TYPE_NOT_SET is tried the other way round. */
static HRESULT transform_connect(IMFTransform *transform, IMFMediaType *input, IMFMediaType *output, BOOL output_first) {
  HRESULT hr;
  for (int attempt = 0; attempt < 2; ++attempt, output_first = !output_first) {
    if (output_first) {
      if (SUCCEEDED(hr = transform_set_output(transform, output))) hr = transform_set_input(transform, input, FALSE);
    } else {
      if (SUCCEEDED(hr = transform_set_input(transform, input, FALSE))) hr = transform_set_output(transform, output);
    }
    if (SUCCEEDED(hr)) return hr;
    /* (undo half an agreement before the other order) */
    IMFTransform_SetInputType(transform, 0, NULL, 0);
    IMFTransform_SetOutputType(transform, 0, NULL, 0);
  }
  return hr;
}

static UINT32 policy_enum_flags(const TransformPolicy *policy) {
  UINT32 flags = MFT_ENUM_FLAG_SYNCMFT | MFT_ENUM_FLAG_LOCALMFT | MFT_ENUM_FLAG_SORTANDFILTER;
  if (policy->hardware) flags |= MFT_ENUM_FLAG_HARDWARE | MFT_ENUM_FLAG_ASYNCMFT;
  return flags;
}
/* The transforms of a category that take `input` and - when `output` is given - make its subtype: tried in order until one connects. The stage is
 * appended to the chain. `*found` says whether the enumeration had any (so that "none" and "none that takes these types" can be told apart). */
static HRESULT chain_add_found(Chain *chain, const GUID *category, IMFMediaType *input, IMFMediaType *output, BOOL output_first, const TransformPolicy *policy,
                               BOOL *found) {
  MFT_REGISTER_TYPE_INFO in_info, out_info;
  IMFActivate **activates = NULL;
  UINT32 count = 0;
  HRESULT hr = MF_E_TOPO_CODEC_NOT_FOUND;
  memset(&in_info, 0, sizeof in_info);
  memset(&out_info, 0, sizeof out_info);
  if (!type_major(input, &in_info.guidMajorType) || !type_subtype(input, &in_info.guidSubtype)) return MF_E_INVALIDMEDIATYPE;
  if (output && (!type_major(output, &out_info.guidMajorType) || !type_subtype(output, &out_info.guidSubtype))) return MF_E_INVALIDMEDIATYPE;
  if (FAILED(MFTEnumEx(*category, policy_enum_flags(policy), &in_info, output ? &out_info : NULL, &activates, &count))) count = 0;
  if (count && found) *found = TRUE;
  for (UINT32 i = 0; i < count; ++i) {
    IMFTransform *transform = NULL;
    Stage stage;
    if (hr != S_OK && SUCCEEDED(IMFActivate_ActivateObject(activates[i], &IID_IMFTransform, (void **)&transform)) && transform) {
      if (SUCCEEDED(stage_init(&stage, transform, activates[i], category, policy))) {
        if (SUCCEEDED(transform_connect(transform, input, output, output_first))) hr = chain_append(chain, &stage);
        else {
          stage_release(&stage);
          hr = MF_E_INVALIDMEDIATYPE;
        }
      }
    }
    IMFActivate_Release(activates[i]);
  }
  CoTaskMemFree(activates);
  return hr;
}
