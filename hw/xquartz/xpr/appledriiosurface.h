/*
 * Copyright (c) 2026 Apple Inc.
 *
 * Permission is hereby granted, free of charge, to any person obtaining a
 * copy of this software and associated documentation files (the "Software"),
 * to deal in the Software without restriction, including without limitation
 * the rights to use, copy, modify, merge, publish, distribute, sublicense,
 * and/or sell copies of the Software, and to permit persons to whom the
 * Software is furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in
 * all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.  IN NO EVENT SHALL
 * THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING
 * FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS
 * IN THE SOFTWARE.
 */

/*
 * Server side of the AppleDRI IOSurface transport that does not need X types: the client of the per-user
 * QuartzDRIRegistry agent, and the set of IOSurfaces that a client shares for one window.  The file that
 * implements this includes CoreFoundation headers, which do not mix with the X headers, so the interface uses
 * plain C types only.
 */

#ifndef APPLEDRIIOSURFACE_H
#define APPLEDRIIOSURFACE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define AppleDRIIOSurfaceCookieSize 16
#define AppleDRIIOSurfaceMaxBuffers 4

typedef struct AppleDRIIOSurfaceSet AppleDRIIOSurfaceSet;

typedef enum {
    AppleDRIIOSurfaceOK = 0,
    AppleDRIIOSurfaceUnavailable,   /* the registry agent is not there, or it did not answer */
    AppleDRIIOSurfaceTimedOut,      /* the registry did not answer in time */
    AppleDRIIOSurfaceRefused,       /* the registry has no entry for the cookie */
    AppleDRIIOSurfaceBadPayload     /* the entry does not match the request */
} AppleDRIIOSurfaceResult;

/* Return a short text for result. */
const char *
AppleDRIIOSurfaceResultString(AppleDRIIOSurfaceResult result);

/* Return true if launchd knows the registry agent.  This does not start the agent, and it does not wait. */
bool
AppleDRIIOSurfaceTransportAvailable(void);

/*
 * Redeem cookie at the registry and check that the entry is an array of nbuffers BGRA8 IOSurfaces of width x height
 * pixels, each with a row size and an allocation size that the server can read.  Wait for the registry for a bounded
 * time.  On success return AppleDRIIOSurfaceOK and a set that the caller owns.
 */
AppleDRIIOSurfaceResult
AppleDRIIOSurfaceSetFetch(const uint8_t cookie[AppleDRIIOSurfaceCookieSize], unsigned int width, unsigned int height,
                          unsigned int nbuffers, AppleDRIIOSurfaceSet **set);

void
AppleDRIIOSurfaceSetFree(AppleDRIIOSurfaceSet *set);

/*
 * Redeem cookie at the registry and return the hosting token of the entry as an opaque xpc object that the caller
 * owns.  Wait for the registry for a bounded time.
 */
AppleDRIIOSurfaceResult
AppleDRIIOSurfaceTokenFetch(const uint8_t cookie[AppleDRIIOSurfaceCookieSize], void **token);

void
AppleDRIIOSurfaceTokenFree(void *token);

/*
 * Lock buffer index for reading by the CPU.  On success return true, the address of the first pixel, and the distance
 * in bytes between two rows.  Every row below the surface height is readable.  Call AppleDRIIOSurfaceSetUnlock when
 * done.
 */
bool
AppleDRIIOSurfaceSetLock(AppleDRIIOSurfaceSet *set, unsigned int index, const void **base, size_t *bytes_per_row);

void
AppleDRIIOSurfaceSetUnlock(AppleDRIIOSurfaceSet *set, unsigned int index);

#endif /* APPLEDRIIOSURFACE_H */
