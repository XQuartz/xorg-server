/*
 * Reads window properties that clients control
 *
 * Copyright (c) 2026 Apple Inc. All rights reserved.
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
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL
 * THE ABOVE LISTED COPYRIGHT HOLDER(S) BE LIABLE FOR ANY CLAIM, DAMAGES OR
 * OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE,
 * ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER
 * DEALINGS IN THE SOFTWARE.
 *
 * Except as contained in this notice, the name(s) of the above copyright
 * holders shall not be used in advertising or otherwise to promote the sale,
 * use or other dealings in this Software without prior written authorization.
 */

#ifndef QUARTZ_PROPERTY_H
#define QUARTZ_PROPERTY_H 1

#include "window.h"
#include "propertyst.h"

/* A window manager can list many atoms in a property such as _NET_SUPPORTED, so the list has a limit. */
#define QUARTZ_MAX_ATOMS 256

/* An atom list read from a property. count is 0 if the property is absent or malformed. */
typedef struct {
    Atom atoms[QUARTZ_MAX_ATOMS];
    int count;
} QuartzAtomList;

/* Reads a property that a client controls. Returns NULL if the property is absent, is empty, or fails the type and
 * format check. A type of None accepts any type.
 */
PropertyPtr
QuartzReadProperty(WindowPtr pWin, Atom name, Atom type, int format);

/* Reads the first value of a format 32 property. Returns FALSE if QuartzReadProperty fails. */
Bool
QuartzReadCard32(WindowPtr pWin, Atom name, Atom type, CARD32 *value);

/* Reads a property of type ATOM. Keeps at most QUARTZ_MAX_ATOMS atoms. */
void
QuartzReadAtoms(WindowPtr pWin, Atom name, QuartzAtomList *list);

Bool
QuartzHasAtom(const QuartzAtomList *list, Atom atom);

#endif /* QUARTZ_PROPERTY_H */
