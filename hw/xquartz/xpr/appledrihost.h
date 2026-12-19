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
 * Server side of the AppleDRI layer hosting transport that does not need X types: the functions of libXplugin that host
 * a layer of a client in a window.  The server looks them up at run time, because it must run with a libXplugin that
 * does not have them.  The interface uses plain C types only, like appledriiosurface.h.
 */

#ifndef APPLEDRIHOST_H
#define APPLEDRIHOST_H

#include <stdbool.h>
#include <stdint.h>

/* A region of a window in window-local points of the window server, origin top left.  The layout is that of xp_box. */
typedef struct {
    int16_t x1, y1, x2, y2;
} AppleDRIHostBox;

/* Look up the functions of libXplugin.  Call this once at startup.  Return true if the server can host layers. */
bool
AppleDRIHostInit(void);

/* Return true if libXplugin has the functions and reports that the system can host layers. */
bool
AppleDRIHostSupported(void);

/*
 * Host the layer that the hosting token names (an xpc object) in the libXplugin window, and return the id of the layer.
 * libXplugin does not consume the token and keeps its own reference in the layer, so the caller keeps the token, can
 * pass it again to host the layer in another window, and releases it when the layer is gone.  The three functions
 * return 0 on success, or the error code of libXplugin.
 */
int
AppleDRIHostAttach(uint32_t window, void *token, const AppleDRIHostBox *box, uint32_t *layer);

int
AppleDRIHostSetBox(uint32_t window, uint32_t layer, const AppleDRIHostBox *box);

int
AppleDRIHostDetach(uint32_t window, uint32_t layer);

#endif /* APPLEDRIHOST_H */
