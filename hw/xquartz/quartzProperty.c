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

#ifdef HAVE_DIX_CONFIG_H
#include <dix-config.h>
#endif

#include <X11/Xatom.h>
#include "dix.h"
#include "dixstruct.h"

#include "quartzProperty.h"

PropertyPtr
xqReadProperty(WindowPtr pWin, Atom name, Atom type, int format)
{
    PropertyPtr pProp;

    if (dixLookupProperty(&pProp, pWin, name, serverClient, DixReadAccess) != Success)
        return NULL;
    if ((type != None && pProp->type != type) || pProp->format != format || pProp->size == 0)
        return NULL;
    return pProp;
}

Bool
xqReadCard32(WindowPtr pWin, Atom name, Atom type, CARD32 *value)
{
    PropertyPtr pProp = xqReadProperty(pWin, name, type, 32);

    if (!pProp)
        return FALSE;
    *value = ((CARD32 *)pProp->data)[0];
    return TRUE;
}

void
xqReadAtoms(WindowPtr pWin, Atom name, xqAtomList *list)
{
    PropertyPtr pProp = xqReadProperty(pWin, name, XA_ATOM, 32);

    list->count = 0;
    if (!pProp)
        return;
    list->count = pProp->size < QUARTZ_MAX_ATOMS ? (int)pProp->size : QUARTZ_MAX_ATOMS;
    for (int i = 0; i < list->count; i++)
        list->atoms[i] = ((CARD32 *)pProp->data)[i];
}

Bool
xqHasAtom(const xqAtomList *list, Atom atom)
{
    for (int i = 0; i < list->count; i++)
        if (list->atoms[i] == atom)
            return TRUE;
    return FALSE;
}
