# SPDX-License-Identifier: MIT
#
# Tests for BIG-REQUESTS extension vulnerabilities.

import struct

import pytest
from proto.bigrequests import BigRequestsEnableRequest
from xclient import Extension, X11Error, X11Errors

XI_SELECT_EVENTS = 46


@pytest.fixture
def bigreq_xclient(xclient):
    """Provide an xclient with BIG-REQUESTS enabled."""
    ext = xclient.query_extension(Extension.BIG_REQUESTS)
    if not ext:
        pytest.skip("BIG-REQUESTS extension not available")

    req = BigRequestsEnableRequest(opcode=ext.opcode)
    xclient.send_request(req)
    resp = xclient.recv_response(timeout=5.0)
    assert resp is not None, "BIG-REQUESTS Enable failed"

    return xclient


class TestBigReqLength:
    def test_bigreq_zero_length_with_xinput(self, xserver, bigreq_xclient):
        """
        Test that a BIG-REQUESTS request with length_bigreq=0 disconnects
        the client rather than processing the request.

        This test sends a manually-crafted XISelectEvents request with:
        - length field = 0 (triggers BIG-REQUESTS handling)
        - length_bigreq field = 0 (invalid, should cause disconnect)
        - num_masks = 0 (would trigger BadValue if processed)

        Without the fix, the server processes the malformed request and
        returns a BadValue error.

        With the fix, the server detects the invalid length_bigreq=0 and
        disconnects the client.

        This is a port of test/bigreq/request-length.c.
        """
        conn = bigreq_xclient

        xi_ext = conn.query_extension(Extension.XI)
        if not xi_ext:
            pytest.skip("XInput extension not available")

        # Manually craft a malformed XISelectEvents request
        # struct layout:
        #   uint8_t  extension;       // XInput major opcode
        #   uint8_t  opcode;          // XI_SELECT_EVENTS (46)
        #   uint16_t length;          // 0 (triggers BIG-REQUESTS)
        #   uint32_t length_bigreq;   // 0 (THIS IS THE BUG)
        #   uint32_t win;             // window (0 is fine for this test)
        #   int32_t  num_masks;       // 0 (would trigger BadValue if processed)
        #   uint16_t pad;
        malformed_req = struct.pack(
            "<BBHIII H",
            xi_ext.opcode,  # extension
            XI_SELECT_EVENTS,  # opcode
            0,  # length (0 triggers BIG-REQUESTS)
            0,  # length_bigreq (0 is invalid)
            0,  # win
            0,  # num_masks
            0,  # pad
        )

        conn.send_request(malformed_req)

        resp = conn.recv_response(timeout=5.0)

        # With the fix: server disconnects us, recv_response returns None
        # Without the fix: server processes the request and returns BadValue
        if resp is None:
            # Server disconnected us - this is the correct behavior
            assert not conn.is_connected(), (
                "recv_response returned None but connection still alive"
            )
            return

        # If we got a response, the server processed our malformed request
        assert isinstance(resp, X11Error), (
            f"Expected disconnect (None) or error, got reply: {resp}"
        )

        # The bug is that the server processed the request at all.
        # If we're here, check if it's the expected BadValue from num_masks=0
        if resp == X11Errors.BadValue:
            pytest.fail(
                "Server processed malformed BIG-REQUESTS with length_bigreq=0 "
                "and returned BadValue - should have disconnected client instead"
            )

        # Some other error occurred - this shouldn't happen
        pytest.fail(
            f"Unexpected error response: {resp} - expected disconnect for "
            "malformed BIG-REQUESTS with length_bigreq=0"
        )
