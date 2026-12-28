/* SPDX-License-Identifier: MIT
 *
 * Standalone unit tests for pseudoramiX/pseudoramiX.c.
 */

#undef NDEBUG

#ifdef HAVE_DIX_CONFIG_H
#include <dix-config.h>
#endif

#include <assert.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "dix.h"
#include "dixstruct.h"
#include "extnsionst.h"
#include "globals.h"
#include "nonsdk_extinit.h"
#include "os.h"
#include "pseudoramiX.h"
#include "windowstr.h"
#include <X11/extensions/panoramiXproto.h>

/* Globals and minimal stubs required by pseudoramiX.c */
Bool noRRXineramaExtension = FALSE;
unsigned long serverGeneration = 1;

static int gAddExtensionCalls = 0;
static ExtensionEntry gFakeExtEntry;
static uint8_t gWritten[512];
static size_t gWrittenLen = 0;

ExtensionEntry *
AddExtension(const char *name, int NumEvents, int NumErrors,
             int (*MainProc)(ClientPtr), int (*SwappedMainProc)(ClientPtr),
             void (*CloseDownProc)(ExtensionEntry *),
             unsigned short (*MinorOpcodeProc)(ClientPtr))
{
    (void)name; (void)NumEvents; (void)NumErrors;
    (void)MainProc; (void)SwappedMainProc;
    (void)CloseDownProc; (void)MinorOpcodeProc;
    gAddExtensionCalls++;
    return &gFakeExtEntry;
}

int
WriteToClient(ClientPtr who, int count, const void *buf)
{
    (void)who;
    assert(gWrittenLen + (size_t)count <= sizeof(gWritten));
    memcpy(gWritten + gWrittenLen, buf, (size_t)count);
    gWrittenLen += (size_t)count;
    return count;
}

int
dixLookupWindow(WindowPtr *result, XID id, ClientPtr client, Mask access_mode)
{
    static WindowRec fakeWin;
    (void)id; (void)client; (void)access_mode;
    *result = &fakeWin;
    return Success;
}

int ProcPanoramiXQueryVersion(ClientPtr client);

int
ProcPanoramiXQueryVersion(ClientPtr client)
{
    (void)client;
    return Success;
}

void
ErrorF(const char *f, ...)
{
    (void)f;
}

void
LogMessageVerb(MessageType type, int verb, const char *format, ...)
{
    (void)type; (void)verb; (void)format;
}

unsigned short
StandardMinorOpcode(ClientPtr client)
{
    (void)client;
    return 0;
}

void *
xreallocarray(void *optr, size_t nmemb, size_t size)
{
    return realloc(optr, nmemb * size);
}

/* Include implementation directly to exercise static reply procs and state. */
#include "../pseudoramiX.c"

static void
poison_stack(void)
{
    volatile uint8_t junk[512];
    memset((void *)junk, 0xA5, sizeof(junk));
    (void)junk[0];
}

static void
test_add_and_reset_screens(void)
{
    noPseudoramiXExtension = FALSE;
    PseudoramiXResetScreens();
    assert(pseudoramiXNumScreens == 0);

    for (int i = 0; i < 20; i++)
        PseudoramiXAddScreen(i * 100, 0, 100, 200);

    assert(pseudoramiXNumScreens == 20);
    assert(pseudoramiXScreens[19].x == 1900);
    assert(pseudoramiXScreens[19].w == 100);
    assert(pseudoramiXScreens[19].h == 200);

    PseudoramiXResetScreens();
    assert(pseudoramiXNumScreens == 0);
}

static void
test_double_init_keeps_rrxinerama_disabled(void)
{
    noPseudoramiXExtension = FALSE;
    noRRXineramaExtension = FALSE;
    gAddExtensionCalls = 0;
    serverGeneration = 7;

    PseudoramiXExtensionInit();
    assert(gAddExtensionCalls == 1);
    assert(noRRXineramaExtension == TRUE);

    /* Second init in the same generation must be a no-op. */
    PseudoramiXExtensionInit();
    assert(gAddExtensionCalls == 1);
    assert(noRRXineramaExtension == TRUE);
}

static void
test_query_screens_clamps_and_zero_inits_replies(void)
{
    ClientRec client = { 0 };
    xXineramaQueryScreensReq req = { 0 };
    req.length = bytes_to_int32(sizeof(req));
    client.requestBuffer = &req;
    client.req_len = req.length;
    client.sequence = 42;

    noPseudoramiXExtension = FALSE;
    PseudoramiXResetScreens();
    PseudoramiXAddScreen(-50000, 50000, -10, 80000);

    gWrittenLen = 0;
    memset(gWritten, 0xCC, sizeof(gWritten));
    poison_stack();
    assert(ProcPseudoramiXQueryScreens(&client) == Success);
    assert(gWrittenLen == sizeof(xXineramaQueryScreensReply) + sz_XineramaScreenInfo);

    const xXineramaQueryScreensReply *rep = (const xXineramaQueryScreensReply *)gWritten;
    assert(rep->number == 1);
    assert(rep->pad1 == 0 && rep->pad2 == 0 && rep->pad3 == 0 &&
           rep->pad4 == 0 && rep->pad5 == 0 && rep->pad6 == 0);

    const xXineramaScreenInfo *info =
        (const xXineramaScreenInfo *)(gWritten + sizeof(xXineramaQueryScreensReply));
    assert(info->x_org == INT16_MIN);
    assert(info->y_org == INT16_MAX);
    assert(info->width == 0);
    assert(info->height == UINT16_MAX);

    /* Verify GetState reply padding is zeroed (not stack junk 0xA5). */
    xPanoramiXGetStateReq stateReq = { 0 };
    stateReq.length = bytes_to_int32(sizeof(stateReq));
    client.requestBuffer = &stateReq;
    client.req_len = stateReq.length;
    gWrittenLen = 0;
    poison_stack();
    assert(ProcPseudoramiXGetState(&client) == Success);
    assert(gWrittenLen == sizeof(xPanoramiXGetStateReply));
    const xPanoramiXGetStateReply *srep = (const xPanoramiXGetStateReply *)gWritten;
    assert(srep->state == 1);
    assert(srep->pad1 == 0 && srep->pad2 == 0 && srep->pad3 == 0);
}

static void
test_swapped_non_swapping_opcodes_dispatch_directly(void)
{
    ClientRec client = { 0 };
    xXineramaIsActiveReq req = { 0 };
    req.reqType = 128;
    req.panoramiXReqType = X_XineramaIsActive;
    req.length = bytes_to_int32(sizeof(req));
    client.requestBuffer = &req;
    client.req_len = req.length;
    client.swapped = TRUE;

    noPseudoramiXExtension = FALSE;
    gWrittenLen = 0;
    assert(SProcPseudoramiXDispatch(&client) == Success);
    assert(gWrittenLen == sizeof(xXineramaIsActiveReply));
}

int
main(void)
{
    test_add_and_reset_screens();
    test_double_init_keeps_rrxinerama_disabled();
    test_query_screens_clamps_and_zero_inits_replies();
    test_swapped_non_swapping_opcodes_dispatch_directly();
    return 0;
}
