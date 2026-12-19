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

#include "appledrihost.h"

#include <dlfcn.h>
#include <stddef.h>

/* XP_BadImplementation of Xplugin.h.  Xplugin.h is not included, so its declarations do not clash with the pointers. */
#define XP_BAD_IMPLEMENTATION 17

typedef int (*SupportedFunction)(void);
typedef int (*AttachFunction)(uint32_t window, void *token, const AppleDRIHostBox *box, uint32_t *layer);
typedef int (*SetBoxFunction)(uint32_t window, uint32_t layer, const AppleDRIHostBox *box);
typedef int (*DetachFunction)(uint32_t window, uint32_t layer);

static SupportedFunction host_supported;
static AttachFunction host_attach;
static SetBoxFunction host_set_box;
static DetachFunction host_detach;

bool
AppleDRIHostInit(void)
{
    host_supported = (SupportedFunction)dlsym(RTLD_DEFAULT, "xp_iosurface_path_supported");
    host_attach = (AttachFunction)dlsym(RTLD_DEFAULT, "xp_window_attach_remote_layer");
    host_set_box = (SetBoxFunction)dlsym(RTLD_DEFAULT, "xp_window_set_remote_layer_box");
    host_detach = (DetachFunction)dlsym(RTLD_DEFAULT, "xp_window_detach_remote_layer");

    return AppleDRIHostSupported();
}

bool
AppleDRIHostSupported(void)
{
    return host_supported != NULL && host_attach != NULL && host_set_box != NULL && host_detach != NULL &&
           host_supported() != 0;
}

int
AppleDRIHostAttach(uint32_t window, void *token, const AppleDRIHostBox *box, uint32_t *layer)
{
    if (host_attach == NULL)
        return XP_BAD_IMPLEMENTATION;
    return host_attach(window, token, box, layer);
}

int
AppleDRIHostSetBox(uint32_t window, uint32_t layer, const AppleDRIHostBox *box)
{
    if (host_set_box == NULL)
        return XP_BAD_IMPLEMENTATION;
    return host_set_box(window, layer, box);
}

int
AppleDRIHostDetach(uint32_t window, uint32_t layer)
{
    if (host_detach == NULL)
        return XP_BAD_IMPLEMENTATION;
    return host_detach(window, layer);
}
