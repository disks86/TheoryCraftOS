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

/* OpenGL over the D3DKMT services (docs/OpenGLOnDxgkrnl.md section 1): the client hint, the private data and the escape operations that opengl32.dll and
 * libEGL share with the kernel. Everything is little-endian 32-bit words and 64-bit pointers at fixed offsets, like the D3DKMT structures. */
#ifndef TCOS_GL_TRANSPORT_H
#define TCOS_GL_TRANSPORT_H
#include <stddef.h>
#include <stdint.h>

#define TCOS_GL_CLIENTHINT_OPENGL 1u

/* The private driver data of D3DKMTCreateContextVirtual with ClientHint OpenGL (16 bytes): the version, the context flags (the create flags of the old
 * request: 1 core, 2 forward compatible, 4 debug, 8 OpenGL ES) and the dxgk context handle of the context whose objects it shares (0: none). */
typedef struct TcosGlCreateData {
  uint32_t major, minor, flags, share;
} TcosGlCreateData;
enum { TCOS_GL_CREATE_CORE = 1, TCOS_GL_CREATE_FORWARD = 2, TCOS_GL_CREATE_DEBUG = 4, TCOS_GL_CREATE_ES = 8 };

/* D3DKMT_SUBMITCOMMAND on an OpenGL context (56 bytes): a stream of GL commands and the library's kept values, queued on the context for the dxg-worker.
 * Offsets: hContext 0, pCommands 8, CommandLength 16, pKept 24, KeptLength 32, KeptBase 40, Flags 48. */
#define TCOS_GL_SUBMIT_BYTES 56u
#define TCOS_GL_SUBMIT_HCONTEXT 0u
#define TCOS_GL_SUBMIT_PCOMMANDS 8u
#define TCOS_GL_SUBMIT_COMMAND_LENGTH 16u
#define TCOS_GL_SUBMIT_PKEPT 24u
#define TCOS_GL_SUBMIT_KEPT_LENGTH 32u
#define TCOS_GL_SUBMIT_KEPT_BASE 40u
#define TCOS_GL_SUBMIT_FLAGS 48u

/* D3DKMTPresent on an OpenGL context: hContext 0, hWindow 8, the client size at the destination rectangle's first two words (32, 36), Flags (88) is
 * present-flip (4) | TCOS_GL_PRESENT_FLAG; the kernel writes the swap's result (1 shown, 0 the program blits) at 80 (PresentCount). */
#define TCOS_GL_PRESENT_FLAG (1u << 29)
#define TCOS_GL_PRESENT_FLIP 4u
#define TCOS_GL_PRESENT_WIDTH_OFFSET 32u
#define TCOS_GL_PRESENT_HEIGHT_OFFSET 36u
#define TCOS_GL_PRESENT_RESULT_OFFSET 80u

/* D3DKMTEscape (driver-private, type 0) operations of an OpenGL context: the request starts with the operation word. */
typedef enum TcosGlEscapeOp {
  TCOS_GL_OP_EXECUTE = 0x100,        /* a stream the caller waits for; reply: result */
  TCOS_GL_OP_MAKE_CURRENT,           /* context (0: release), window, size, surface flags */
  TCOS_GL_OP_SHARE_LISTS,            /* source, target (dxgk context handles) */
  TCOS_GL_OP_READ_FRONT,             /* window, buffer, size; reply: width, height and pixels */
  TCOS_GL_OP_FLUSHED,                /* window; reply: 2 nothing drawn, 1 shown, 0 blit */
  TCOS_GL_OP_DESTROY_SURFACE,        /* window */
  TCOS_GL_OP_SURFACE_BUFFER,         /* window, back (0 front, 1 back); reply: allocation, sync, width, height, format */
  TCOS_GL_OP_COPY_CONTEXT,           /* source, target (dxgk context handles), mask: wglCopyContext */
  TCOS_GL_OP_LAST
} TcosGlEscapeOp;

typedef struct TcosGlExecute {
  uint32_t op, context, length, reserved;
  uint64_t result;
  uint32_t words[];
} TcosGlExecute;

typedef struct TcosGlMakeCurrent {
  uint32_t op, context, flags, width, height, reserved;
  uint64_t window;
} TcosGlMakeCurrent;

typedef struct TcosGlShareLists {
  uint32_t op, source, target, reserved;
} TcosGlShareLists;

typedef struct TcosGlReadFront {
  uint32_t op, reserved;
  uint64_t window, data;
  uint32_t length;
  int32_t width, height;
  uint32_t reserved2;
} TcosGlReadFront;

typedef struct TcosGlFlushed {
  uint32_t op, result;
  uint64_t window;
  uint32_t width, height, reserved;
} TcosGlFlushed;

typedef struct TcosGlDestroySurface {
  uint32_t op, reserved;
  uint64_t window;
} TcosGlDestroySurface;

/* A surface's device colour allocation (IAccelerator::surface_buffers): in `back` selects the back buffer (0: front), out the allocation handle, the swap fence
 * handle (0: none), size and dxgk::Format number. */
typedef struct TcosGlSurfaceBuffer {
  uint32_t op, back;
  uint64_t window;
  uint32_t allocation, sync, width, height, format;
} TcosGlSurfaceBuffer;

/* wglCopyContext: `mask` is the glPushAttrib bit mask of the state groups the target context takes from the source. */
typedef struct TcosGlCopyContext {
  uint32_t op, source, target, mask;
} TcosGlCopyContext;

#endif
