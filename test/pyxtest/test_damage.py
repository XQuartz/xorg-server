# SPDX-License-Identifier: MIT
#
# Tests for DAMAGE extension - ported from test/damage/primitives.c

import struct

import pytest
from proto import damage, x11
from xclient import Extension


@pytest.fixture
def damage_xclient(xclient):
    """Provide an xclient with DAMAGE extension initialized."""
    ext = xclient.query_extension(Extension.DAMAGE)
    if not ext:
        pytest.skip("DAMAGE extension not available")

    req = damage.QueryVersionRequest(opcode=ext.opcode)
    xclient.send_request(req)
    xclient.recv_response(timeout=5.0)

    return xclient


class DamageTestHarness:
    """
    Harness for testing damage reporting on drawing primitives.

    Ported from test/damage/primitives.c, see commit 89901e14d2f9.
    Creates a pixmap with initial contents, tracks damage, performs a drawing
    operation, and verifies that all modified pixels were reported in the
    damage events.
    """

    def __init__(self, xclient, width=32, height=32):
        self.conn = xclient
        self.width = width
        self.height = height
        self.ext = xclient.query_extension(Extension.DAMAGE)
        self.all_responses = []  # Collect all responses/events during test

        # Get screen info for white/black pixels
        # In a real implementation, we'd parse the screen info, but for
        # testing we can just use common values
        self.white_pixel = 0xFFFFFFFF
        self.black_pixel = 0x00000000

        # Create the start pixmap with defined contents
        self.start_pixmap = self._create_start_pixmap()
        self.start_contents = self._get_image(self.start_pixmap, save_events=False)

    def _create_start_pixmap(self):
        """Create a pixmap with initial test pattern."""
        pixmap = self.conn.create_pixmap(self.width, self.height)

        # Create a GC for filling with white
        fill_gc = self.conn.alloc_id()
        req = x11.CreateGCRequest(
            cid=fill_gc,
            drawable=self.conn.root_window,
            values={x11.CreateGCRequest.GCForeground: self.white_pixel},
        )
        self.conn.send_request(req)

        # Fill the pixmap with white
        req = x11.PolyFillRectangleRequest(
            drawable=pixmap,
            gc=fill_gc,
            rectangles=[(0, 0, self.width, self.height)],
        )
        self.conn.send_request(req)

        # Free the fill GC
        req = x11.FreeGCRequest(gc=fill_gc)
        self.conn.send_request(req)

        # Create a GC for drawing a rectangle
        draw_gc = self.conn.alloc_id()
        req = x11.CreateGCRequest(
            cid=draw_gc,
            drawable=self.conn.root_window,
            values={x11.CreateGCRequest.GCForeground: 0xAAAAAAAA},
        )
        self.conn.send_request(req)

        # Draw a rectangle outline
        req = x11.PolyRectangleRequest(
            drawable=pixmap, gc=draw_gc, rectangles=[(5, 5, 10, 15)]
        )
        self.conn.send_request(req)

        # Free the draw GC
        req = x11.FreeGCRequest(gc=draw_gc)
        self.conn.send_request(req)

        # Flush to ensure operations complete
        self.conn.flush_responses(timeout=0.5)

        return pixmap

    def _get_image(self, drawable: int, save_events: bool = True) -> list[int] | None:
        """Get the image contents of a drawable."""
        req = x11.GetImageRequest(
            format=x11.ZPixmap,
            drawable=drawable,
            x=0,
            y=0,
            width=self.width,
            height=self.height,
            plane_mask=0xFFFFFFFF,
        )
        self.conn.send_request(req)

        # Keep reading responses until we get the GetImage reply
        # Save any events we encounter along the way
        resp = None
        max_attempts = 100
        for _ in range(max_attempts):
            r = self.conn.recv_response(timeout=5.0)
            if r is None:
                break

            # Check if this is a reply (response_type == 1)
            if getattr(r, "response_type", 0) == 1:
                resp = r
                break
            else:
                # This is an event or error, save it
                if save_events:
                    self.all_responses.append(r)

        if resp is None or len(resp.data) < 32:
            return None

        # Parse the GetImage reply
        # GetImage reply format:
        #   CARD8   reply type (1)
        #   CARD8   depth
        #   CARD16  sequence
        #   CARD32  length (in 4-byte units)
        #   CARD32  visual
        #   20 bytes unused
        #   Data follows
        depth = resp.data[1]
        assert depth == 24, f"Expected depth 24, got {depth}"

        # Extract pixel data (starts at byte 32)
        pixel_data = resp.data[32:]
        expected_len = 4 * self.width * self.height
        assert len(pixel_data) >= expected_len, (
            f"Expected {expected_len} bytes, got {len(pixel_data)}"
        )

        # Convert to list of uint32 values
        pixels = []
        for i in range(self.width * self.height):
            offset = i * 4
            pixel = struct.unpack_from("<I", pixel_data, offset)[0]
            pixels.append(pixel)

        return pixels

    def _compute_expected_damage(self, test_pixmap) -> set[tuple[int, int]]:
        """
        Compare the test pixmap to the start pixmap to find modified pixels.
        Returns a set of (x, y) coordinates of modified pixels.
        """
        test_contents = self._get_image(test_pixmap)
        if test_contents is None:
            return set()

        assert self.start_contents is not None

        modified_pixels = set()
        for i in range(self.width * self.height):
            if test_contents[i] != self.start_contents[i]:
                x = i % self.width
                y = i // self.width
                modified_pixels.add((x, y))

        assert len(modified_pixels) > 0, "Test must modify at least one pixel"
        return modified_pixels

    def _collect_damage_events(self) -> set[tuple[int, int]]:
        """
        Collect all damage events from saved responses.
        Returns a set of (x, y) coordinates of damaged pixels.
        """
        damaged_pixels = set()

        for resp in self.all_responses:
            if len(getattr(resp, "data", [])) < 32:
                continue

            data = resp.data
            event_type = data[0] & 0x7F

            # DamageNotify event
            if event_type == self.ext.first_event:
                event = damage.NotifyEvent.from_bytes(data)

                # Mark all pixels in the damaged rectangle
                for y in range(event.area.y, event.area.y + event.area.height):
                    for x in range(event.area.x, event.area.x + event.area.width):
                        if x < self.width and y < self.height:
                            damaged_pixels.add((x, y))

        return damaged_pixels

    def run_test(self, test_func, test_name):
        """
        Run a damage test for a specific drawing primitive.

        1. Create a test pixmap with initial contents
        2. Attach damage tracking
        3. Run the test function to perform drawing
        4. Verify all modified pixels were reported
        """
        # Create test pixmap and copy initial contents
        test_pixmap = self.conn.create_pixmap(self.width, self.height)

        gc = self.conn.alloc_id()
        req = x11.CreateGCRequest(
            cid=gc,
            drawable=self.conn.root_window,
            values={x11.CreateGCRequest.GCForeground: self.black_pixel},
        )
        self.conn.send_request(req)

        # Copy start contents to test pixmap
        req = x11.CopyAreaRequest(
            src_drawable=self.start_pixmap,
            dst_drawable=test_pixmap,
            gc=gc,
            src_x=0,
            src_y=0,
            dst_x=0,
            dst_y=0,
            width=self.width,
            height=self.height,
        )
        self.conn.send_request(req)

        # Create damage tracking
        damage_id = self.conn.alloc_id()
        req = damage.CreateRequest(
            opcode=self.ext.opcode,
            damage=damage_id,
            drawable=test_pixmap,
            level=damage.DamageReportRawRectangles,
        )
        self.conn.send_request(req)

        # Run the test function
        test_func(test_pixmap, gc)

        # Compute expected damage
        expected_pixels = self._compute_expected_damage(test_pixmap)

        # Clean up damage tracking
        req = damage.DestroyRequest(opcode=self.ext.opcode, damage=damage_id)
        self.conn.send_request(req)

        req = x11.FreeGCRequest(gc=gc)
        self.conn.send_request(req)

        req = x11.FreePixmapRequest(pixmap=test_pixmap)
        self.conn.send_request(req)

        # Collect any remaining responses/events
        # This ensures we get all damage events that were sent
        remaining = self.conn.flush_responses(timeout=1.0)
        self.all_responses.extend(remaining)

        # Collect damage events from all saved responses
        damaged_pixels = self._collect_damage_events()

        # Verify all expected pixels were reported
        missing = expected_pixels - damaged_pixels
        assert len(missing) == 0, (
            f"{test_name}: Damage report missed {len(missing)} pixels: {sorted(list(missing)[:10])}"
        )


class TestDamagePrimitives:
    """Tests for damage reporting on various drawing primitives."""

    def test_poly_point_origin(self, xserver, damage_xclient):
        """Test damage reporting for PolyPoint with CoordModeOrigin."""
        harness = DamageTestHarness(damage_xclient)

        def test_func(pixmap, gc):
            req = x11.PolyPointRequest(
                coord_mode=x11.CoordModeOrigin,
                drawable=pixmap,
                gc=gc,
                points=[(1, 2), (3, 4)],
            )
            damage_xclient.send_request(req)
            # Don't flush here - let the test harness handle it

        harness.run_test(test_func, "test_poly_point_origin")

    def test_poly_point_previous(self, xserver, damage_xclient):
        """Test damage reporting for PolyPoint with CoordModePrevious."""
        harness = DamageTestHarness(damage_xclient)

        def test_func(pixmap, gc):
            req = x11.PolyPointRequest(
                coord_mode=x11.CoordModePrevious,
                drawable=pixmap,
                gc=gc,
                points=[(1, 2), (3, 4)],
            )
            damage_xclient.send_request(req)

        harness.run_test(test_func, "test_poly_point_previous")

    def test_poly_line_origin(self, xserver, damage_xclient):
        """Test damage reporting for PolyLine with CoordModeOrigin."""
        harness = DamageTestHarness(damage_xclient)

        def test_func(pixmap, gc):
            req = x11.PolyLineRequest(
                coord_mode=x11.CoordModeOrigin,
                drawable=pixmap,
                gc=gc,
                points=[(1, 2), (3, 4), (5, 6)],
            )
            damage_xclient.send_request(req)

        harness.run_test(test_func, "test_poly_line_origin")

    def test_poly_line_previous(self, xserver, damage_xclient):
        """Test damage reporting for PolyLine with CoordModePrevious."""
        harness = DamageTestHarness(damage_xclient)

        def test_func(pixmap, gc):
            req = x11.PolyLineRequest(
                coord_mode=x11.CoordModePrevious,
                drawable=pixmap,
                gc=gc,
                points=[(1, 2), (3, 4), (5, 6)],
            )
            damage_xclient.send_request(req)

        harness.run_test(test_func, "test_poly_line_previous")

    def test_poly_fill_rectangle(self, xserver, damage_xclient):
        """Test damage reporting for PolyFillRectangle."""
        harness = DamageTestHarness(damage_xclient)

        def test_func(pixmap, gc):
            req = x11.PolyFillRectangleRequest(
                drawable=pixmap, gc=gc, rectangles=[(1, 2, 3, 4), (5, 6, 7, 8)]
            )
            damage_xclient.send_request(req)

        harness.run_test(test_func, "test_poly_fill_rectangle")

    def test_poly_rectangle(self, xserver, damage_xclient):
        """Test damage reporting for PolyRectangle."""
        harness = DamageTestHarness(damage_xclient)

        def test_func(pixmap, gc):
            req = x11.PolyRectangleRequest(
                drawable=pixmap, gc=gc, rectangles=[(1, 2, 3, 4), (5, 6, 7, 8)]
            )
            damage_xclient.send_request(req)

        harness.run_test(test_func, "test_poly_rectangle")

    def test_poly_segment(self, xserver, damage_xclient):
        """Test damage reporting for PolySegment."""
        harness = DamageTestHarness(damage_xclient)

        def test_func(pixmap, gc):
            req = x11.PolySegmentRequest(
                drawable=pixmap, gc=gc, segments=[(1, 2, 3, 4), (5, 6, 7, 8)]
            )
            damage_xclient.send_request(req)

        harness.run_test(test_func, "test_poly_segment")
