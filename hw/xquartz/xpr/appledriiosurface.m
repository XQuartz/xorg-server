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
 * The server fetches the IOSurfaces of a client from the per-user QuartzDRIRegistry agent with libQuartzDRI.  The
 * library owns the wire protocol, the wait for the answer, and the back-off after a lost agent.  This file is
 * Objective-C with ARC, because the library interface is.
 */

#include "appledriiosurface.h"

#import <Foundation/Foundation.h>
#import <IOSurface/IOSurface.h>
#import <QuartzDRI/QDRIIOSurface.h>
#import <QuartzDRI/QDRILayer.h>
#import <QuartzDRI/QDRIRegistry.h>
#import <QuartzDRI/QDRIRegistryErrors.h>

#include <IOKit/IOReturn.h>
#include <mach/mach.h>

/*
 * The main loop of the server waits for the registry for this long and no longer.  The agent is a local process, and
 * launchd starts it on the first message, so a normal answer takes a few milliseconds.  A client that gets no surface
 * falls back to the copy through the X connection.
 */
#define REGISTRY_FETCH_TIMEOUT_SECONDS 0.5

/* kCVPixelFormatType_32BGRA.  The server does not link CoreVideo for one constant. */
#define PIXEL_FORMAT_BGRA 0x42475241u

#define BYTES_PER_PIXEL 4

/*
 * CopyArea reads rows in units of FbBits, which is 8 bytes on a 64 bit build.  A surface with another row size must
 * have tight rows, exactly width * 4 bytes, and the server presents it with PutImage, which reads rows in units of 4
 * bytes.
 */
#define ROW_ALIGNMENT 8

struct AppleDRIIOSurfaceSet {
    unsigned int count;
    unsigned int width, height;
    IOSurfaceRef surfaces[AppleDRIIOSurfaceMaxBuffers];
};

const char *
AppleDRIIOSurfaceResultString(AppleDRIIOSurfaceResult result)
{
    switch (result) {
    case AppleDRIIOSurfaceOK:
        return "ok";
    case AppleDRIIOSurfaceUnavailable:
        return "registry unavailable";
    case AppleDRIIOSurfaceTimedOut:
        return "registry timed out";
    case AppleDRIIOSurfaceRefused:
        return "registry has no entry for the cookie";
    case AppleDRIIOSurfaceBadPayload:
        return "entry does not match the request";
    }
    return "unknown";
}

bool
AppleDRIIOSurfaceTransportAvailable(void)
{
    /* True when launchd knows the agent.  The check does not start the agent. */
    return QDRIRegistry.agentAvailable;
}

static AppleDRIIOSurfaceResult
result_for_error(NSError *error)
{
    if (error == nil || ![error.domain isEqualToString:QDRIRegistryErrorDomain])
        return AppleDRIIOSurfaceUnavailable;

    switch ((QDRIRegistryErrorCode)error.code) {
    case QDRIRegistryErrorTimedOut:
        return AppleDRIIOSurfaceTimedOut;
    case QDRIRegistryErrorUnknownCookie:
        return AppleDRIIOSurfaceRefused;
    case QDRIRegistryErrorBadRequest:
    case QDRIRegistryErrorTooLarge:
        return AppleDRIIOSurfaceBadPayload;
    case QDRIRegistryErrorUnavailable:
    case QDRIRegistryErrorInternal:
    case QDRIRegistryErrorTransport:
    case QDRIRegistryErrorLimitExceeded:
        break;
    }
    return AppleDRIIOSurfaceUnavailable;
}

void
AppleDRIIOSurfaceSetFree(AppleDRIIOSurfaceSet *set)
{
    unsigned int i;

    if (set == NULL)
        return;

    for (i = 0; i < set->count; i++)
        CFRelease(set->surfaces[i]);
    free(set);
}

/* Return true if the server can read every row of surface as a width x height BGRA8 image. */
static bool
surface_matches(IOSurfaceRef surface, unsigned int width, unsigned int height)
{
    size_t row = IOSurfaceGetBytesPerRow(surface);
    size_t needed;

    if (IOSurfaceGetWidth(surface) != width || IOSurfaceGetHeight(surface) != height)
        return false;
    if (IOSurfaceGetPixelFormat(surface) != PIXEL_FORMAT_BGRA ||
        IOSurfaceGetBytesPerElement(surface) != BYTES_PER_PIXEL || IOSurfaceGetPlaneCount(surface) != 0)
        return false;
    if (row < (size_t)width * BYTES_PER_PIXEL)
        return false;
    if (row % ROW_ALIGNMENT != 0 && row != (size_t)width * BYTES_PER_PIXEL)
        return false;
    if (__builtin_mul_overflow(row, (size_t)height, &needed) || needed > IOSurfaceGetAllocSize(surface))
        return false;

    return true;
}

AppleDRIIOSurfaceResult
AppleDRIIOSurfaceSetFetch(const uint8_t cookie[AppleDRIIOSurfaceCookieSize], unsigned int width, unsigned int height,
                          unsigned int nbuffers, AppleDRIIOSurfaceSet **ret)
{
    AppleDRIIOSurfaceSet *set;
    unsigned int i;

    *ret = NULL;

    if (nbuffers == 0 || nbuffers > AppleDRIIOSurfaceMaxBuffers)
        return AppleDRIIOSurfaceBadPayload;

    @autoreleasepool {
        NSError *error = nil;
        NSArray<IOSurface *> *surfaces = [QDRIRegistry.shared fetchIOSurfacesForCookie:QDRICookieMake(cookie)
                                                                               timeout:REGISTRY_FETCH_TIMEOUT_SECONDS
                                                                                 error:&error];

        if (surfaces == nil)
            return result_for_error(error);
        if (surfaces.count != nbuffers)
            return AppleDRIIOSurfaceBadPayload;

        set = calloc(1, sizeof(*set));
        if (set == NULL)
            return AppleDRIIOSurfaceUnavailable;

        set->width = width;
        set->height = height;

        for (i = 0; i < nbuffers; i++) {
            IOSurfaceRef surface = (__bridge IOSurfaceRef)surfaces[i];

            if (!surface_matches(surface, width, height))
                break;
            set->surfaces[set->count++] = (IOSurfaceRef)CFRetain(surface);
        }
    }

    if (set->count != nbuffers) {
        AppleDRIIOSurfaceSetFree(set);
        return AppleDRIIOSurfaceBadPayload;
    }

    *ret = set;
    return AppleDRIIOSurfaceOK;
}

AppleDRIIOSurfaceResult
AppleDRIIOSurfaceTokenFetch(const uint8_t cookie[AppleDRIIOSurfaceCookieSize], void **ret)
{
    *ret = NULL;

    @autoreleasepool {
        NSError *error = nil;
        xpc_object_t token = [QDRIRegistry.shared fetchHostingTokenForCookie:QDRICookieMake(cookie)
                                                                     timeout:REGISTRY_FETCH_TIMEOUT_SECONDS
                                                                       error:&error];

        if (token == nil)
            return result_for_error(error);

        /* The caller owns the reference until AppleDRIIOSurfaceTokenFree. */
        *ret = (__bridge_retained void *)token;
    }

    return AppleDRIIOSurfaceOK;
}

void
AppleDRIIOSurfaceTokenFree(void *token)
{
    if (token != NULL)
        (void)(__bridge_transfer id)token;
}

bool
AppleDRIIOSurfaceSetLock(AppleDRIIOSurfaceSet *set, unsigned int index, const void **base, size_t *bytes_per_row)
{
    IOSurfaceRef surface;

    if (index >= set->count)
        return false;

    surface = set->surfaces[index];
    if (IOSurfaceLock(surface, kIOSurfaceLockReadOnly, NULL) != kIOReturnSuccess)
        return false;

    *base = IOSurfaceGetBaseAddress(surface);
    *bytes_per_row = IOSurfaceGetBytesPerRow(surface);
    if (*base == NULL) {
        IOSurfaceUnlock(surface, kIOSurfaceLockReadOnly, NULL);
        return false;
    }

    return true;
}

void
AppleDRIIOSurfaceSetUnlock(AppleDRIIOSurfaceSet *set, unsigned int index)
{
    if (index < set->count)
        IOSurfaceUnlock(set->surfaces[index], kIOSurfaceLockReadOnly, NULL);
}
