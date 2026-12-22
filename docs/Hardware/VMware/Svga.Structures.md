# VMware SVGA: memory-resident structures

Companion to [Svga.md](Svga.md). Generated from the SVGA device headers in Mesa `src/gallium/drivers/svga/include/` (commit 3a97c266) and
Linux `drivers/gpu/drm/vmwgfx/` (commit 21eda3ea). Offsets and sizes were computed by compiling the headers (the command bodies and most
table structures are declared byte-packed), constants by evaluating them.

## 1. Command buffer header

### SVGACBHeader (64 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | volatile SVGACBStatus | status |
| 4 | 4 | volatile uint32 | errorOffset |
| 8 | 8 | uint64 | id |
| 16 | 4 | SVGACBFlags | flags |
| 20 | 4 | uint32 | length |
| 24 | 8 | union | ptr (union) |
| 24 | 8 | PA | ptr.pa |
| 24 | 8 | struct | ptr.mob (struct) |
| 24 | 4 | SVGAMobId | ptr.mob.mobid |
| 28 | 4 | uint32 | ptr.mob.mobOffset |
| 32 | 4 | uint32 | offset |
| 36 | 4 | uint32 | dxContext |
| 40 | 24 | uint32 | mustBeZero[6] |

## 2. Object tables (OTables)

### SVGAOTableMobEntry (16 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | SVGAMobFormat | ptDepth |
| 4 | 4 | uint32 | sizeInBytes |
| 8 | 8 | PPN64 | base |

### SVGAOTableSurfaceEntry (64 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | SVGA3dSurfaceFormat | format |
| 4 | 4 | SVGA3dSurface1Flags | surface1Flags |
| 8 | 4 | uint32 | numMipLevels |
| 12 | 4 | uint32 | multisampleCount |
| 16 | 4 | SVGA3dTextureFilter | autogenFilter |
| 20 | 12 | SVGA3dSize | size |
| 32 | 4 | SVGAMobId | mobid |
| 36 | 4 | uint32 | arraySize |
| 40 | 4 | uint32 | mobPitch |
| 44 | 4 | SVGA3dSurface2Flags | surface2Flags |
| 48 | 1 | uint8 | multisamplePattern |
| 49 | 1 | uint8 | qualityLevel |
| 50 | 2 | uint16 | bufferByteStride |
| 52 | 4 | float | minLOD |
| 56 | 8 | uint32 | pad0[2] |

### SVGAOTableContextEntry (8 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | uint32 | cid |
| 4 | 4 | SVGAMobId | mobid |

### SVGAOTableShaderEntry (16 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | SVGA3dShaderType | type |
| 4 | 4 | uint32 | sizeInBytes |
| 8 | 4 | uint32 | offsetInBytes |
| 12 | 4 | SVGAMobId | mobid |

### SVGAOTableScreenTargetEntry (64 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 12 | SVGA3dSurfaceImageId | image |
| 12 | 4 | uint32 | width |
| 16 | 4 | uint32 | height |
| 20 | 4 | int32 | xRoot |
| 24 | 4 | int32 | yRoot |
| 28 | 4 | SVGAScreenTargetFlags | flags |
| 32 | 4 | uint32 | dpi |
| 36 | 28 | uint32 | pad[7] |

### SVGAOTableDXContextEntry (8 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | uint32 | cid |
| 4 | 4 | SVGAMobId | mobid |

## 3. DX context object tables (COTables)

### SVGACOTableDXRTViewEntry (32 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | SVGA3dSurfaceId | sid |
| 4 | 4 | SVGA3dSurfaceFormat | format |
| 8 | 4 | SVGA3dResourceType | resourceDimension |
| 12 | 12 | SVGA3dRenderTargetViewDesc | desc |
| 24 | 8 | uint32 | pad[2] |

### SVGACOTableDXDSViewEntry (32 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | SVGA3dSurfaceId | sid |
| 4 | 4 | SVGA3dSurfaceFormat | format |
| 8 | 4 | SVGA3dResourceType | resourceDimension |
| 12 | 4 | uint32 | mipSlice |
| 16 | 4 | uint32 | firstArraySlice |
| 20 | 4 | uint32 | arraySize |
| 24 | 1 | SVGA3DCreateDSViewFlags | flags |
| 25 | 1 | uint8 | pad0 |
| 26 | 2 | uint16 | pad1 |
| 28 | 4 | uint32 | pad2 |

### SVGACOTableDXSRViewEntry (32 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | SVGA3dSurfaceId | sid |
| 4 | 4 | SVGA3dSurfaceFormat | format |
| 8 | 4 | SVGA3dResourceType | resourceDimension |
| 12 | 16 | SVGA3dShaderResourceViewDesc | desc |
| 28 | 4 | uint32 | pad |

### SVGACOTableDXElementLayoutEntry (1024 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | uint32 | elid |
| 4 | 4 | uint32 | numDescs |
| 8 | 768 | SVGA3dInputElementDesc | descs[32] |
| 776 | 248 | uint32 | pad[62] |

### SVGACOTableDXBlendStateEntry (128 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 1 | uint8 | alphaToCoverageEnable |
| 1 | 1 | uint8 | independentBlendEnable |
| 2 | 2 | uint16 | pad0 |
| 4 | 96 | SVGA3dDXBlendStatePerRT | perRT[8] |
| 100 | 28 | uint32 | pad1[7] |

### SVGACOTableDXDepthStencilEntry (16 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 1 | uint8 | depthEnable |
| 1 | 1 | SVGA3dDepthWriteMask | depthWriteMask |
| 2 | 1 | SVGA3dComparisonFunc | depthFunc |
| 3 | 1 | uint8 | stencilEnable |
| 4 | 1 | uint8 | frontEnable |
| 5 | 1 | uint8 | backEnable |
| 6 | 1 | uint8 | stencilReadMask |
| 7 | 1 | uint8 | stencilWriteMask |
| 8 | 1 | uint8 | frontStencilFailOp |
| 9 | 1 | uint8 | frontStencilDepthFailOp |
| 10 | 1 | uint8 | frontStencilPassOp |
| 11 | 1 | SVGA3dComparisonFunc | frontStencilFunc |
| 12 | 1 | uint8 | backStencilFailOp |
| 13 | 1 | uint8 | backStencilDepthFailOp |
| 14 | 1 | uint8 | backStencilPassOp |
| 15 | 1 | SVGA3dComparisonFunc | backStencilFunc |

### SVGACOTableDXRasterizerStateEntry (32 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 1 | uint8 | fillMode |
| 1 | 1 | SVGA3dCullMode | cullMode |
| 2 | 1 | uint8 | frontCounterClockwise |
| 3 | 1 | uint8 | provokingVertexLast |
| 4 | 4 | int32 | depthBias |
| 8 | 4 | float | depthBiasClamp |
| 12 | 4 | float | slopeScaledDepthBias |
| 16 | 1 | uint8 | depthClipEnable |
| 17 | 1 | uint8 | scissorEnable |
| 18 | 1 | SVGA3dMultisampleRastEnable | multisampleEnable |
| 19 | 1 | uint8 | antialiasedLineEnable |
| 20 | 4 | float | lineWidth |
| 24 | 1 | uint8 | lineStippleEnable |
| 25 | 1 | uint8 | lineStippleFactor |
| 26 | 2 | uint16 | lineStipplePattern |
| 28 | 1 | uint8 | forcedSampleCount |
| 29 | 3 | uint8 | mustBeZero[3] |

### SVGACOTableDXSamplerEntry (64 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | SVGA3dFilter | filter |
| 4 | 1 | uint8 | addressU |
| 5 | 1 | uint8 | addressV |
| 6 | 1 | uint8 | addressW |
| 7 | 1 | uint8 | pad0 |
| 8 | 4 | float | mipLODBias |
| 12 | 1 | uint8 | maxAnisotropy |
| 13 | 1 | SVGA3dComparisonFunc | comparisonFunc |
| 14 | 2 | uint16 | pad1 |
| 16 | 16 | SVGA3dRGBAFloat | borderColor |
| 32 | 4 | float | minLOD |
| 36 | 4 | float | maxLOD |
| 40 | 24 | uint32 | pad2[6] |

### SVGACOTableDXStreamOutputEntry (2048 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | uint32 | numOutputStreamEntries |
| 4 | 1024 | SVGA3dStreamOutputDeclarationEntry | decl[64] |
| 1028 | 16 | uint32 | streamOutputStrideInBytes[4] |
| 1044 | 4 | uint32 | rasterizedStream |
| 1048 | 4 | uint32 | numOutputStreamStrides |
| 1052 | 4 | uint32 | mobid |
| 1056 | 4 | uint32 | offsetInBytes |
| 1060 | 1 | uint8 | usesMob |
| 1061 | 1 | uint8 | pad0 |
| 1062 | 2 | uint16 | pad1 |
| 1064 | 984 | uint32 | pad2[246] |

### SVGACOTableDXQueryEntry (16 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 1 | SVGA3dQueryTypeUint8 | type |
| 1 | 2 | uint16 | pad0 |
| 3 | 1 | SVGADXQueryDeviceState | state |
| 4 | 4 | SVGA3dDXQueryFlags | flags |
| 8 | 4 | SVGAMobId | mobid |
| 12 | 4 | uint32 | offset |

### SVGACOTableDXShaderEntry (32 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | SVGA3dShaderType | type |
| 4 | 4 | uint32 | sizeInBytes |
| 8 | 4 | uint32 | offsetInBytes |
| 12 | 4 | SVGAMobId | mobid |
| 16 | 16 | uint32 | pad[4] |

### SVGACOTableDXUAViewEntry (64 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | SVGA3dSurfaceId | sid |
| 4 | 4 | SVGA3dSurfaceFormat | format |
| 8 | 4 | SVGA3dResourceType | resourceDimension |
| 12 | 20 | SVGA3dUAViewDesc | desc |
| 32 | 4 | uint32 | structureCount |
| 36 | 28 | uint32 | pad[7] |

## 4. Context backing store formats

### SVGADXContextMobFormat (8192 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 408 | SVGADXInputAssemblyMobFormat | inputAssembly |
| 408 | 72 | struct | renderState (struct) |
| 408 | 4 | uint32 | renderState.blendStateId |
| 412 | 16 | uint32 | renderState.blendFactor[4] |
| 428 | 4 | uint32 | renderState.sampleMask |
| 432 | 4 | uint32 | renderState.depthStencilStateId |
| 436 | 4 | uint32 | renderState.stencilRef |
| 440 | 4 | uint32 | renderState.rasterizerStateId |
| 444 | 4 | uint32 | renderState.depthStencilViewId |
| 448 | 32 | uint32 | renderState.renderTargetViewIds[8] |
| 480 | 32 | uint32 | pad0[8] |
| 512 | 20 | struct | streamOut (struct) |
| 512 | 16 | uint32 | streamOut.targets[4] |
| 528 | 4 | uint32 | streamOut.soid |
| 532 | 40 | uint32 | pad1[10] |
| 572 | 4 | uint32 | uavSpliceIndex |
| 576 | 1 | uint8 | numViewports |
| 577 | 1 | uint8 | numScissorRects |
| 578 | 2 | uint16 | pad2[1] |
| 580 | 12 | uint32 | pad3[3] |
| 592 | 384 | SVGA3dViewport | viewports[16] |
| 976 | 128 | uint32 | pad4[32] |
| 1104 | 256 | SVGASignedRect | scissorRects[16] |
| 1360 | 256 | uint32 | pad5[64] |
| 1616 | 8 | struct | predication (struct) |
| 1616 | 4 | uint32 | predication.queryID |
| 1620 | 4 | uint32 | predication.value |
| 1624 | 4 | SVGAMobId | shaderIfaceMobid |
| 1628 | 4 | uint32 | shaderIfaceOffset |
| 1632 | 4632 | struct | shaderState[6] (struct) |
| 1632 | 4 | uint32 | shaderState[6].shaderId |
| 1636 | 192 | SVGA3dConstantBufferBinding | shaderState[6].constantBuffers[16] |
| 1828 | 512 | uint32 | shaderState[6].shaderResources[128] |
| 2340 | 64 | uint32 | shaderState[6].samplers[16] |
| 6264 | 104 | uint32 | pad6[26] |
| 6368 | 256 | SVGA3dQueryId | queryID[64] |
| 6624 | 48 | SVGA3dCOTableData | cotables[12] |
| 6672 | 256 | uint32 | pad7[64] |
| 6928 | 256 | uint32 | uaViewIds[64] |
| 7184 | 256 | uint32 | csuaViewIds[64] |
| 7440 | 752 | uint32 | pad8[188] |

`shaderState` has one element per shader type, indexed by type - `SVGA3D_SHADERTYPE_MIN` (VS 0, PS 1, GS 2, HS 3, DS 4, CS 5). The
VMware headers do not say so; the order is the one VirtualBox's device uses when it reads and writes this MOB
(`DevVGA-SVGA3d-dx.cpp`, index = shaderType - `SVGA3D_SHADERTYPE_MIN`), and it matches the order of the type enumeration. No guest
driver reads this MOB. Each element is 772 bytes, so element *t* starts at 1632 + 772 *t*. The offsets of its members above are
those of element 0.

### SVGADXInputAssemblyMobFormat (408 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | uint32 | layoutId |
| 4 | 384 | SVGA3dBufferBinding | vertexBuffers[32] |
| 388 | 4 | uint32 | indexBufferSid |
| 392 | 4 | uint32 | pad |
| 396 | 4 | uint32 | indexBufferOffset |
| 400 | 4 | uint32 | indexBufferFormat |
| 404 | 4 | uint32 | topology |

### SVGADXShaderIfaceMobFormat (16384 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 12312 | struct | shaderIfaceState[6] (struct) |
| 0 | 4 | uint32 | shaderIfaceState[6].numClassInstances |
| 4 | 1024 | uint32 | shaderIfaceState[6].iface[256] |
| 1028 | 1024 | SVGA3dIfaceData | shaderIfaceState[6].data[256] |
| 12312 | 4072 | uint32 | pad0[1018] |

Each `shaderIfaceState` element is 2052 bytes (element *t* at 2052 *t*); member offsets above are those of element 0.

### SVGA3dCOTableData (4 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | uint32 | mobid |

### SVGA3dBufferBinding (12 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | uint32 | bufferId |
| 4 | 4 | uint32 | stride |
| 8 | 4 | uint32 | offset |

### SVGA3dConstantBufferBinding (12 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | uint32 | sid |
| 4 | 4 | uint32 | offsetInBytes |
| 8 | 4 | uint32 | sizeInBytes |

### SVGA3dDXSOState (16 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | uint32 | offset |
| 4 | 4 | uint32 | intOffset |
| 8 | 4 | uint32 | dead1 |
| 12 | 4 | uint32 | dead2 |

### SVGAGBContextData (16384 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 16 | SVGA3dRect | viewport |
| 16 | 16 | SVGA3dRect | scissorRect |
| 32 | 8 | SVGA3dZRange | zRange |
| 40 | 120 | SVGA3dSurfaceImageId | renderTargets[10] |
| 160 | 24 | SVGAGBVertexElement | decl1[4] |
| 184 | 396 | uint32 | renderStates[99] |
| 580 | 108 | SVGAGBVertexElement | decl2[18] |
| 688 | 8 | uint32 | pad0[2] |
| 696 | 72 | struct | material (struct) |
| 696 | 4 | SVGA3dFace | material.face |
| 700 | 68 | SVGA3dMaterial | material.material |
| 768 | 96 | float | clipPlanes[6][4] |
| 864 | 960 | float | matrices[15][16] |
| 1824 | 32 | SVGA3dBool | lightEnabled[8] |
| 1856 | 928 | SVGA3dLightData | lightData[8] |
| 2784 | 8 | uint32 | shaders[2] |
| 2792 | 60 | SVGAGBVertexElement | decl3[10] |
| 2852 | 12 | uint32 | pad1[3] |
| 2864 | 4 | uint32 | occQueryActive |
| 2868 | 4 | uint32 | occQueryValue |
| 2872 | 256 | SVGA3dShaderConstInt | pShaderIValues[16] |
| 3128 | 256 | SVGA3dShaderConstInt | vShaderIValues[16] |
| 3384 | 2 | uint16 | pShaderBValues |
| 3386 | 2 | uint16 | vShaderBValues |
| 3388 | 320 | SVGAGBVertexStream | streams[32] |
| 3708 | 128 | SVGA3dVertexDivisor | divisors[32] |
| 3836 | 4 | uint32 | numVertexDecls |
| 3840 | 4 | uint32 | numVertexStreams |
| 3844 | 4 | uint32 | numVertexDivisors |
| 3848 | 120 | uint32 | pad2[30] |
| 3968 | 128 | uint32 | tsColorKey[32] |
| 4096 | 3968 | uint32 | textureStages[32][31] |
| 8064 | 128 | uint32 | tsColorKeyEnable[32] |
| 8192 | 4096 | SVGA3dShaderConstFloat | pShaderFValues[256] |
| 12288 | 4096 | SVGA3dShaderConstFloat | vShaderFValues[256] |

### SVGAGBVertexElement (6 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 2 | uint16 | streamOffset |
| 2 | 1 | uint8 | stream |
| 3 | 1 | uint8 | type |
| 4 | 1 | uint8 | methodUsage |
| 5 | 1 | uint8 | usageIndex |

### SVGAGBVertexStream (10 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | uint32 | sid |
| 4 | 2 | uint16 | stride |
| 6 | 4 | uint32 | offset |

## 5. Query results

### SVGA3dQueryResult (12 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | uint32 | totalSize |
| 4 | 4 | SVGA3dQueryState | state |
| 8 | 4 | union | (anonymous) (union) |
| 8 | 4 | uint32 | result32 |
| 8 | 4 | uint32 | queryCookie |

### SVGADXOcclusionQueryResult (4 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | uint32 | samplesRendered |

### SVGADXEventQueryResult (4 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | uint32 | passed |

### SVGADXTimestampQueryResult (8 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 8 | uint64 | timestamp |

### SVGADXTimestampDisjointQueryResult (12 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 8 | uint64 | realFrequency |
| 8 | 4 | uint32 | disjoint |

### SVGADXPipelineStatisticsQueryResult (88 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 8 | uint64 | inputAssemblyVertices |
| 8 | 8 | uint64 | inputAssemblyPrimitives |
| 16 | 8 | uint64 | vertexShaderInvocations |
| 24 | 8 | uint64 | geometryShaderInvocations |
| 32 | 8 | uint64 | geometryShaderPrimitives |
| 40 | 8 | uint64 | clipperInvocations |
| 48 | 8 | uint64 | clipperPrimitives |
| 56 | 8 | uint64 | pixelShaderInvocations |
| 64 | 8 | uint64 | hullShaderInvocations |
| 72 | 8 | uint64 | domainShaderInvocations |
| 80 | 8 | uint64 | computeShaderInvocations |

### SVGADXOcclusionPredicateQueryResult (4 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | uint32 | anySamplesRendered |

### SVGADXStreamOutStatisticsQueryResult (16 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 8 | uint64 | numPrimitivesWritten |
| 8 | 8 | uint64 | numPrimitivesRequired |

### SVGADXStreamOutPredicateQueryResult (4 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | uint32 | overflowed |

### SVGADXOcclusion64QueryResult (8 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 8 | uint64 | samplesRendered |

## 6. Shader signature (DX shaders)

### SVGA3dDXShaderSignatureHeader (16 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | uint32 | headerVersion |
| 4 | 4 | uint32 | numInputSignatures |
| 8 | 4 | uint32 | numOutputSignatures |
| 12 | 4 | uint32 | numPatchConstantSignatures |

### SVGA3dDXShaderSignatureEntry (20 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | uint32 | registerIndex |
| 4 | 4 | SVGA3dDXSignatureSemanticName | semanticName |
| 8 | 4 | uint32 | mask |
| 12 | 4 | SVGA3dDXSignatureRegisterComponentType | componentType |
| 16 | 4 | SVGA3dDXSignatureMinPrecision | minPrecision |

## 7. Cursor MOB

### SVGAGBCursorHeader (32 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | SVGAGBCursorType | type |
| 4 | 24 | union | header (union) |
| 4 | 24 | SVGAGBColorCursorHeader | header.colorHeader |
| 4 | 16 | SVGAGBAlphaCursorHeader | header.alphaHeader |
| 4 | 16 | SVGAGBAlpha3dCursorHeader | header.alpha3dHeader |
| 28 | 4 | uint32 | sizeInBytes |

### SVGAGBColorCursorHeader (24 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | uint32 | hotspotX |
| 4 | 4 | uint32 | hotspotY |
| 8 | 4 | uint32 | width |
| 12 | 4 | uint32 | height |
| 16 | 4 | uint32 | andMaskDepth |
| 20 | 4 | uint32 | xorMaskDepth |

### SVGAGBAlphaCursorHeader (16 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | uint32 | hotspotX |
| 4 | 4 | uint32 | hotspotY |
| 8 | 4 | uint32 | width |
| 12 | 4 | uint32 | height |

### SVGAGBAlpha3dCursorHeader (16 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | uint32 | hotspotX |
| 4 | 4 | uint32 | hotspotY |
| 8 | 4 | uint32 | width |
| 12 | 4 | uint32 | height |

### SVGAGBAlpha3dCursorData (20 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | uint32 | srcx |
| 4 | 4 | uint32 | srcy |
| 8 | 4 | uint32 | sid |
| 12 | 4 | uint32 | face |
| 16 | 4 | uint32 | mipmap |

## 8. Screens, overlays and escapes

### SVGAScreenObject (44 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | uint32 | structSize |
| 4 | 4 | uint32 | id |
| 8 | 4 | uint32 | flags |
| 12 | 8 | struct | size (struct) |
| 12 | 4 | uint32 | size.width |
| 16 | 4 | uint32 | size.height |
| 20 | 8 | struct | root (struct) |
| 20 | 4 | int32 | root.x |
| 24 | 4 | int32 | root.y |
| 28 | 12 | SVGAGuestImage | backingStore |
| 40 | 4 | uint32 | cloneCount |

### SVGADisplayTopology (20 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 2 | uint16 | displayId |
| 2 | 2 | uint16 | isPrimary |
| 4 | 4 | uint32 | width |
| 8 | 4 | uint32 | height |
| 12 | 4 | uint32 | positionX |
| 16 | 4 | uint32 | positionY |

### SVGAOverlayUnit (84 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | uint32 | enabled |
| 4 | 4 | uint32 | flags |
| 8 | 4 | uint32 | dataOffset |
| 12 | 4 | uint32 | format |
| 16 | 4 | uint32 | colorKey |
| 20 | 4 | uint32 | size |
| 24 | 4 | uint32 | width |
| 28 | 4 | uint32 | height |
| 32 | 4 | uint32 | srcX |
| 36 | 4 | uint32 | srcY |
| 40 | 4 | uint32 | srcWidth |
| 44 | 4 | uint32 | srcHeight |
| 48 | 4 | int32 | dstX |
| 52 | 4 | int32 | dstY |
| 56 | 4 | uint32 | dstWidth |
| 60 | 4 | uint32 | dstHeight |
| 64 | 12 | uint32 | pitches[3] |
| 76 | 4 | uint32 | dataGMRId |
| 80 | 4 | uint32 | dstScreenId |

### SVGAEscapeVideoSetRegs (16 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 8 | struct | header (struct) |
| 0 | 4 | uint32 | header.cmdType |
| 4 | 4 | uint32 | header.streamId |
| 8 | 8 | struct | items[1] (struct) |
| 8 | 4 | uint32 | items[1].registerId |
| 12 | 4 | uint32 | items[1].value |

`items[1]` is a variable-length array declared with one element: a command carries *n* 8-byte {registerId, value} pairs at
offsets 8, 16, ..., so the escape payload is 8 * (n + 1) bytes ([Svga.md](Svga.md) section 13.1).

### SVGAEscapeVideoFlush (8 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | uint32 | cmdType |
| 4 | 4 | uint32 | streamId |

### SVGAFifoEscapeCmdVideoBase (8 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | uint32 | command |
| 4 | 4 | uint32 | overlay |

### SVGAFifoEscapeCmdVideoSetRegs (16 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 8 | SVGAFifoEscapeCmdVideoBase | videoCmd |
| 8 | 8 | struct | items[1] (struct) |
| 8 | 4 | uint32 | items[1].regId |
| 12 | 4 | uint32 | items[1].value |

As above, `items[]` repeats: *n* 8-byte {regId, value} pairs follow `videoCmd`.

### SVGAEscapeHintFullscreen (16 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | uint32 | command |
| 4 | 4 | uint32 | fullscreen |
| 8 | 8 | struct | monitorPosition (struct) |
| 8 | 4 | int32 | monitorPosition.x |
| 12 | 4 | int32 | monitorPosition.y |

## 9. Capability records

### SVGA3dFifoCapsRecordHeader (8 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | uint32 | length |
| 4 | 4 | SVGA3dFifoCapsRecordType | type |

### SVGA3dDevCapResult (4 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | SVGA3dBool | b |
| 0 | 4 | uint32 | u |
| 0 | 4 | int32 | i |
| 0 | 4 | float | f |

## 10. Surface description

### SVGA3dSurfaceDesc (36 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | SVGA3dSurfaceFormat | format |
| 4 | 4 | SVGA3dBlockDesc | blockDesc |
| 8 | 12 | SVGA3dSize | blockSize |
| 20 | 4 | uint32_t | bytesPerBlock |
| 24 | 4 | uint32_t | pitchBytesPerBlock |
| 28 | 4 | SVGA3dChannelDef | bitDepth |
| 32 | 4 | SVGA3dChannelDef | bitOffset |

### SVGA3dChannelDef (4 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 1 | union | (anonymous) (union) |
| 0 | 1 | uint8_t | blue |
| 0 | 1 | uint8_t | w_bump |
| 0 | 1 | uint8_t | l_bump |
| 0 | 1 | uint8_t | uv_video |
| 0 | 1 | uint8_t | u_video |
| 1 | 1 | union | (anonymous) (union) |
| 1 | 1 | uint8_t | green |
| 1 | 1 | uint8_t | stencil |
| 1 | 1 | uint8_t | v_bump |
| 1 | 1 | uint8_t | v_video |
| 2 | 1 | union | (anonymous) (union) |
| 2 | 1 | uint8_t | red |
| 2 | 1 | uint8_t | u_bump |
| 2 | 1 | uint8_t | luminance |
| 2 | 1 | uint8_t | y_video |
| 2 | 1 | uint8_t | depth |
| 2 | 1 | uint8_t | data |
| 3 | 1 | union | (anonymous) (union) |
| 3 | 1 | uint8_t | alpha |
| 3 | 1 | uint8_t | q_bump |
| 3 | 1 | uint8_t | exp |
