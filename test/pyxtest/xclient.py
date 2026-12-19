# SPDX-License-Identifier: MIT
#
# X11 client connection utilities

import select
import socket
import struct
import time
from dataclasses import dataclass, field
from enum import Enum, StrEnum
from typing import Protocol, Self, runtime_checkable

import proto.x11
from proto import xkb
from proto.bigrequests import BigRequestsEnableRequest
from proto.x11 import (
    ChangeKeyboardMappingRequest,
    CreatePixmapRequest,
    CreateWindowRequest,
    InternAtomRequest,
    QueryExtensionRequest,
)


class X11ConnectionError(Exception):
    """Raised when the X11 connection fails."""


# --- Connection setup dataclasses ---
#
# These represent the structures returned by the X server in the
# connection setup response (see X11 protocol spec, section 8).


@dataclass
class Visual:
    """An X11 visual type from the connection setup."""

    visual_id: int
    visual_class: int
    bits_per_rgb: int
    colormap_entries: int
    red_mask: int
    green_mask: int
    blue_mask: int

    # Visual class constants
    STATIC_GRAY = 0
    GRAY_SCALE = 1
    STATIC_COLOR = 2
    PSEUDO_COLOR = 3
    TRUE_COLOR = 4
    DIRECT_COLOR = 5

    @classmethod
    def from_bytes(cls, data: bytes, offset: int, byte_order: str) -> tuple[Self, int]:
        """Parse a VISUALTYPE from wire data.

        Each VISUALTYPE is 24 bytes:
          visual-id: CARD32
          class: CARD8
          bits-per-rgb-value: CARD8
          colormap-entries: CARD16
          red-mask: CARD32
          green-mask: CARD32
          blue-mask: CARD32

        Returns the parsed Visual and the new offset.
        """
        (
            visual_id,
            visual_class,
            bits_per_rgb,
            colormap_entries,
            red_mask,
            green_mask,
            blue_mask,
        ) = struct.unpack_from(f"{byte_order}IBBHIII", data, offset)
        return cls(
            visual_id=visual_id,
            visual_class=visual_class,
            bits_per_rgb=bits_per_rgb,
            colormap_entries=colormap_entries,
            red_mask=red_mask,
            green_mask=green_mask,
            blue_mask=blue_mask,
        ), offset + 24


@dataclass
class Depth:
    """A depth level and its associated visuals from the connection setup."""

    depth: int
    visuals: list[Visual]

    @classmethod
    def from_bytes(cls, data: bytes, offset: int, byte_order: str) -> tuple[Self, int]:
        """Parse a DEPTH from wire data.

        Fixed part is 8 bytes:
          depth: CARD8
          unused: CARD8
          number-of-visuals: CARD16
          unused: 4 bytes

        Followed by ``number-of-visuals`` VISUALTYPE entries (24 bytes each).

        Returns the parsed Depth and the new offset.
        """
        depth, _, num_visuals = struct.unpack_from(f"{byte_order}BBH", data, offset)
        offset += 8  # skip fixed part (including 4 bytes unused)

        visuals: list[Visual] = []
        for _ in range(num_visuals):
            visual, offset = Visual.from_bytes(data, offset, byte_order)
            visuals.append(visual)

        return cls(depth=depth, visuals=visuals), offset


@dataclass
class Screen:
    """An X11 screen from the connection setup."""

    root: int
    default_colormap: int
    white_pixel: int
    black_pixel: int
    current_input_masks: int
    width_in_pixels: int
    height_in_pixels: int
    width_in_mm: int
    height_in_mm: int
    min_installed_maps: int
    max_installed_maps: int
    root_visual: int
    backing_stores: int
    save_unders: int
    root_depth: int
    depths: list[Depth]

    @classmethod
    def from_bytes(cls, data: bytes, offset: int, byte_order: str) -> tuple[Self, int]:
        """Parse a SCREEN from wire data.

        Fixed part is 40 bytes:
          root: WINDOW (4)
          default-colormap: COLORMAP (4)
          white-pixel: CARD32 (4)
          black-pixel: CARD32 (4)
          current-input-masks: SETofEVENT (4)
          width-in-pixels: CARD16 (2)
          height-in-pixels: CARD16 (2)
          width-in-millimeters: CARD16 (2)
          height-in-millimeters: CARD16 (2)
          min-installed-maps: CARD16 (2)
          max-installed-maps: CARD16 (2)
          root-visual: VISUALID (4)
          backing-stores: BYTE (1)
          save-unders: BOOL (1)
          root-depth: CARD8 (1)
          number-of-allowed-depths: CARD8 (1)

        Followed by ``number-of-allowed-depths`` DEPTH entries.

        Returns the parsed Screen and the new offset.
        """
        (
            root,
            default_colormap,
            white_pixel,
            black_pixel,
            current_input_masks,
            width_in_pixels,
            height_in_pixels,
            width_in_mm,
            height_in_mm,
            min_installed_maps,
            max_installed_maps,
            root_visual,
            backing_stores,
            save_unders,
            root_depth,
            num_depths,
        ) = struct.unpack_from(f"{byte_order}IIIIIHHHHHHI BBBB", data, offset)
        offset += 40

        depths: list[Depth] = []
        for _ in range(num_depths):
            depth, offset = Depth.from_bytes(data, offset, byte_order)
            depths.append(depth)

        return cls(
            root=root,
            default_colormap=default_colormap,
            white_pixel=white_pixel,
            black_pixel=black_pixel,
            current_input_masks=current_input_masks,
            width_in_pixels=width_in_pixels,
            height_in_pixels=height_in_pixels,
            width_in_mm=width_in_mm,
            height_in_mm=height_in_mm,
            min_installed_maps=min_installed_maps,
            max_installed_maps=max_installed_maps,
            root_visual=root_visual,
            backing_stores=backing_stores,
            save_unders=save_unders,
            root_depth=root_depth,
            depths=depths,
        ), offset


@dataclass
class PixmapFormat:
    """A pixmap format from the connection setup."""

    depth: int
    bits_per_pixel: int
    scanline_pad: int

    @classmethod
    def from_bytes(cls, data: bytes, offset: int, byte_order: str) -> tuple[Self, int]:
        """Parse a FORMAT from wire data.

        Each FORMAT is 8 bytes:
          depth: CARD8
          bits-per-pixel: CARD8
          scanline-pad: CARD8
          unused: 5 bytes

        Returns the parsed PixmapFormat and the new offset.
        """
        depth, bpp, pad = struct.unpack_from("BBB", data, offset)
        return cls(depth=depth, bits_per_pixel=bpp, scanline_pad=pad), offset + 8


@dataclass
class XExtensionData:
    """Cached result of a QueryExtension reply."""

    opcode: int
    first_event: int
    first_error: int


@runtime_checkable
class X11Request(Protocol):
    """Protocol for X11 request objects that can be serialized to wire format.

    All ``@dataclass`` request builders in ``proto/`` satisfy this protocol.
    """

    def to_bytes(self, byte_order: str = "<") -> bytes: ...


class Extension(StrEnum):
    """X11 extension wire names as used in QueryExtension requests."""

    BIG_REQUESTS = "BIG-REQUESTS"
    COMPOSITE = "Composite"
    DAMAGE = "DAMAGE"
    DBE = "DOUBLE-BUFFER"
    DPMS = "DPMS"
    DRI2 = "DRI2"
    DRI3 = "DRI3"
    GENERIC_EVENT = "Generic Event Extension"
    GLX = "GLX"
    MIT_SCREEN_SAVER = "MIT-SCREEN-SAVER"
    MIT_SHM = "MIT-SHM"
    PRESENT = "Present"
    RANDR = "RANDR"
    RECORD = "RECORD"
    RENDER = "RENDER"
    SECURITY = "SECURITY"
    SHAPE = "SHAPE"
    SYNC = "SYNC"
    XC_MISC = "XC-MISC"
    XF86BIGFONT = "XFree86-Bigfont"
    XF86DGA = "XFree86-DGA"
    XF86VIDMODE = "XFree86-VidModeExtension"
    XFIXES = "XFIXES"
    XI = "XInputExtension"
    XRES = "X-Resource"
    XINERAMA = "XINERAMA"
    XKB = "XKEYBOARD"
    XTEST = "XTEST"
    XVIDEO = "XVideo"
    XVIDEO_MC = "XVideo-MotionCompensation"


@dataclass(eq=False)
class X11Error:
    """An X11 error reply from the server.

    Supports comparing directly against an response from the server
    and against an integer value. Each X11 error code has an equivalent
    constant in :class:`X11Errors`, e.g. ``X11Errors.BadAlloc``:

    .. code-block::

        assert resp == X11Errors.BadAlloc
        assert resp == x11.BadAlloc
        assert resp == 11
    """

    response_type: int
    error_code: int
    sequence: int
    resource_id: int
    minor_code: int
    major_code: int

    @classmethod
    def from_data(cls, data: bytes, byte_order: str = "<") -> "X11Error":
        if len(data) < 32:
            data = data + b"\x00" * (32 - len(data))
        response_type, error_code, sequence, resource_id, minor_code, major_code = (
            struct.unpack_from(f"{byte_order}BBHIHB", data)
        )
        return cls(
            response_type, error_code, sequence, resource_id, minor_code, major_code
        )

    @property
    def error_name(self) -> str:
        """Human-readable name for the error code ("extension-N" for unknown)."""
        for member in X11Errors:
            if member.value.error_code == self.error_code:
                return member.name
        return f"extension-{self.error_code}"

    def __repr__(self):
        return (
            f"<X11Error {self.error_name} ({self.error_code}) "
            f"seq={self.sequence} major={self.major_code} "
            f"minor={self.minor_code} "
            f"resource_id=0x{self.resource_id:x}>"
        )

    def __eq__(self, other):
        # Note: check for an Enum with an X11Error value rather than
        # naming X11Errors directly -- during X11Errors' own class
        # creation (Python 3.15 checks values for duplicates via ==),
        # the name is not bound yet.
        if isinstance(other, Enum) and isinstance(other.value, X11Error):
            # Comparing against an X11Errors member, e.g.
            # resp == X11Errors.BadAlloc: only the code matters.
            return self.error_code == other.value.error_code
        if isinstance(other, X11Error):
            return (
                self.response_type,
                self.error_code,
                self.minor_code,
                self.major_code,
            ) == (
                other.response_type,
                other.error_code,
                other.minor_code,
                other.major_code,
            )
        if isinstance(other, int):
            # Compare against a raw error code, e.g. resp == BadAlloc
            return self.error_code == int(other)
        return NotImplemented

    def __hash__(self):
        return hash(
            (
                self.response_type,
                self.error_code,
                self.minor_code,
                self.major_code,
            )
        )


class X11Errors(Enum):
    """X11 core protocol error codes.

    Each member's value is an ``X11Error`` constant, so tests can write
    ``assert resp == X11Errors.BadAlloc`` (``X11Error.__eq__`` unwraps
    the member and compares ``error_code`` only).
    """

    def __repr__(self):
        return f"<X11Error {self.name} ({self.value.error_code})>"

    BadRequest = X11Error(0, proto.x11.BadRequest, 0, 0, 0, 0)
    BadValue = X11Error(0, proto.x11.BadValue, 0, 0, 0, 0)
    BadWindow = X11Error(0, proto.x11.BadWindow, 0, 0, 0, 0)
    BadPixmap = X11Error(0, proto.x11.BadPixmap, 0, 0, 0, 0)
    BadAtom = X11Error(0, proto.x11.BadAtom, 0, 0, 0, 0)
    BadCursor = X11Error(0, proto.x11.BadCursor, 0, 0, 0, 0)
    BadFont = X11Error(0, proto.x11.BadFont, 0, 0, 0, 0)
    BadMatch = X11Error(0, proto.x11.BadMatch, 0, 0, 0, 0)
    BadDrawable = X11Error(0, proto.x11.BadDrawable, 0, 0, 0, 0)
    BadAccess = X11Error(0, proto.x11.BadAccess, 0, 0, 0, 0)
    BadAlloc = X11Error(0, proto.x11.BadAlloc, 0, 0, 0, 0)
    BadColor = X11Error(0, proto.x11.BadColor, 0, 0, 0, 0)
    BadGC = X11Error(0, proto.x11.BadGC, 0, 0, 0, 0)
    BadIDChoice = X11Error(0, proto.x11.BadIDChoice, 0, 0, 0, 0)
    BadName = X11Error(0, proto.x11.BadName, 0, 0, 0, 0)
    BadLength = X11Error(0, proto.x11.BadLength, 0, 0, 0, 0)
    BadImplementation = X11Error(0, proto.x11.BadImplementation, 0, 0, 0, 0)


@dataclass
class X11Reply:
    """An X11 reply from the server."""

    data: bytes
    response_type: int
    sequence: int
    length: int

    @classmethod
    def from_data(cls, data: bytes, byte_order: str = "<") -> "X11Reply":
        if len(data) >= 8:
            response_type = data[0]
            sequence = struct.unpack_from(f"{byte_order}H", data, 2)[0]
            length = struct.unpack_from(f"{byte_order}I", data, 4)[0]
        else:
            response_type = sequence = length = 0
        return cls(data, response_type, sequence, length)

    def __repr__(self):
        return (
            f"<X11Reply seq={self.sequence} "
            f"extra_len={self.length} total={len(self.data)}>"
        )


def _do_handshake(sock: socket.socket, swapped: bool, byte_order: str) -> bytes:
    """Perform the X11 connection handshake and return the setup data.

    Sends the connection setup request and reads the server's response.
    On success, returns the raw setup data bytes (everything after the
    8-byte header).  On failure, raises :class:`X11ConnectionError`.
    """
    byte_order_byte = 0x42 if swapped else 0x6C
    setup = struct.pack(f"{byte_order}BxHHHHxx", byte_order_byte, 11, 0, 0, 0)
    sock.sendall(setup)

    header = _recv_exact(sock, 8)
    status = header[0]

    if status == 0:
        reason_len = header[1]
        extra_len = struct.unpack_from(f"{byte_order}H", header, 6)[0]
        extra = _recv_exact(sock, extra_len * 4)
        reason = extra[:reason_len].decode("ascii", errors="replace")
        raise X11ConnectionError(f"X server refused connection: {reason}")

    if status == 2:
        raise X11ConnectionError("X server requires authentication")
    if status != 1:
        raise X11ConnectionError(f"Unexpected setup status: {status}")

    extra_len = struct.unpack_from(f"{byte_order}H", header, 6)[0]
    return _recv_exact(sock, extra_len * 4)


def _recv_exact(sock: socket.socket, nbytes: int, timeout: float = 10.0) -> bytes:
    """Read exactly *nbytes* from *sock*, raising on timeout or close."""
    data = b""
    deadline = time.monotonic() + timeout
    while len(data) < nbytes:
        remaining = deadline - time.monotonic()
        if remaining <= 0:
            raise X11ConnectionError(f"Timeout reading ({len(data)}/{nbytes} bytes)")
        ready = select.select([sock], [], [], min(remaining, 1.0))
        if ready[0]:
            chunk = sock.recv(nbytes - len(data))
            if not chunk:
                raise X11ConnectionError(
                    f"Connection closed ({len(data)}/{nbytes} bytes)"
                )
            data += chunk
    return data


@dataclass
class RawX11Connection:
    """
    Minimal X11 connection for sending raw (possibly malformed) requests.

    Use the :meth:`connect` classmethod to create a connection::

        conn = RawX11Connection.connect(display_num)
        conn = RawX11Connection.connect(display_num, swapped=True)
    """

    display_num: int
    swapped: bool
    sock: socket.socket
    seq: int
    root_window: int
    root_visual: int
    root_depth: int
    screens: list[Screen]
    pixmap_formats: list[PixmapFormat]
    vendor: str
    image_byte_order: int
    bitmap_format_bit_order: int
    bitmap_format_scanline_unit: int
    bitmap_format_scanline_pad: int
    min_keycode: int
    max_keycode: int
    max_request_length: int
    _resource_id_base: int
    _resource_id_mask: int
    _next_resource_id: int = field(default=1)
    _extensions: dict[str, XExtensionData] = field(default_factory=dict)
    _byte_order: str = field(default="<")

    @classmethod
    def connect(cls, display_num: int, swapped: bool = False) -> "RawX11Connection":
        """Connect to the X server and return a fully initialized connection.

        This performs the Unix socket connection and X11 handshake, parsing
        the complete setup response including all screens, depths, visuals,
        and pixmap formats.
        """
        byte_order_str = ">" if swapped else "<"
        sock = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        path = f"/tmp/.X11-unix/X{display_num}"
        try:
            sock.connect(path)
        except (ConnectionRefusedError, FileNotFoundError) as e:
            sock.close()
            raise X11ConnectionError(f"Cannot connect to {path}: {e}")
        try:
            data = _do_handshake(sock, swapped, byte_order_str)
        except Exception:
            sock.close()
            raise

        bo = byte_order_str

        # Parse the fixed 32-byte connection setup header.
        #
        # Layout (offsets in bytes):
        #   0  release-number:              CARD32
        #   4  resource-id-base:            CARD32
        #   8  resource-id-mask:            CARD32
        #  12  motion-buffer-size:          CARD32
        #  16  length-of-vendor:            CARD16
        #  18  maximum-request-length:      CARD16
        #  20  number-of-SCREENs:           CARD8
        #  21  number-of-FORMATs:           CARD8
        #  22  image-byte-order:            CARD8
        #  23  bitmap-format-bit-order:     CARD8
        #  24  bitmap-format-scanline-unit: CARD8
        #  25  bitmap-format-scanline-pad:  CARD8
        #  26  min-keycode:                 KEYCODE (CARD8)
        #  27  max-keycode:                 KEYCODE (CARD8)
        #  28  unused:                      4 bytes
        (
            _release,
            res_base,
            res_mask,
            _motion_buffer_size,
            vendor_len,
            max_request_length,
            num_screens,
            num_formats,
            image_byte_order,
            bitmap_format_bit_order,
            bitmap_format_scanline_unit,
            bitmap_format_scanline_pad,
            min_keycode,
            max_keycode,
        ) = struct.unpack_from(f"{bo}IIIIHH BBBBBBBB", data, 0)

        # Vendor string (padded to 4-byte boundary)
        vendor = data[32 : 32 + vendor_len].decode("ascii", errors="replace")
        offset = 32 + ((vendor_len + 3) & ~3)

        # Pixmap formats
        pixmap_formats: list[PixmapFormat] = []
        for _ in range(num_formats):
            fmt, offset = PixmapFormat.from_bytes(data, offset, bo)
            pixmap_formats.append(fmt)

        # Screens (each contains depths, which contain visuals)
        screens: list[Screen] = []
        for _ in range(num_screens):
            screen, offset = Screen.from_bytes(data, offset, bo)
            screens.append(screen)

        root_window = screens[0].root if screens else 0
        root_visual = screens[0].root_visual if screens else 0
        root_depth = screens[0].root_depth if screens else 0

        return cls(
            display_num=display_num,
            swapped=swapped,
            sock=sock,
            seq=0,
            root_window=root_window,
            root_visual=root_visual,
            root_depth=root_depth,
            screens=screens,
            pixmap_formats=pixmap_formats,
            vendor=vendor,
            image_byte_order=image_byte_order,
            bitmap_format_bit_order=bitmap_format_bit_order,
            bitmap_format_scanline_unit=bitmap_format_scanline_unit,
            bitmap_format_scanline_pad=bitmap_format_scanline_pad,
            min_keycode=min_keycode,
            max_keycode=max_keycode,
            max_request_length=max_request_length,
            _resource_id_base=res_base,
            _resource_id_mask=res_mask,
            _byte_order=byte_order_str,
        )

    # --- Core protocol helpers ---

    def alloc_id(self) -> int:
        xid = self._resource_id_base | self._next_resource_id
        self._next_resource_id += 1
        return xid

    def send_request(self, data: bytes | X11Request) -> int:
        """Send a raw or structured X11 request.

        *data* may be a ``bytes`` object (sent as-is) or any object that
        implements :class:`X11Request` (i.e. has a ``to_bytes(byte_order)``
        method).  In the latter case ``to_bytes`` is called automatically
        with the connection's byte order.
        """
        if isinstance(data, X11Request):
            data = data.to_bytes(self._byte_order)
        self.seq += 1
        assert self.sock
        self.sock.sendall(data)
        return self.seq

    def recv_response(self, timeout: float = 5.0) -> X11Error | X11Reply | None:
        ready = select.select([self.sock], [], [], timeout)
        if not ready[0]:
            return None
        try:
            header = self._recv_exact(32, timeout=timeout)
        except (ConnectionResetError, BrokenPipeError, OSError, X11ConnectionError):
            return None
        if not header:
            return None

        rtype = header[0]
        bo = self._byte_order
        if rtype == 0:
            return X11Error.from_data(header, bo)
        elif rtype == 1:
            extra_len = struct.unpack_from(f"{bo}I", header, 4)[0]
            if extra_len > 0:
                try:
                    extra = self._recv_exact(extra_len * 4, timeout=timeout)
                    return X11Reply.from_data(header + extra, bo)
                except (
                    ConnectionResetError,
                    BrokenPipeError,
                    OSError,
                    X11ConnectionError,
                ):
                    return X11Reply.from_data(header, bo)
            return X11Reply.from_data(header, bo)
        else:
            return X11Reply.from_data(header, bo)

    def sync(self, timeout: float = 5.0) -> X11Reply | X11Error | None:
        """Synchronize with the server via a GetInputFocus round-trip.

        Sends a GetInputFocus request (opcode 43) and waits for the
        reply.  Because the X server processes requests in order, this
        guarantees that all prior requests have been fully processed
        before the method returns.

        Returns the reply, an X11 error (if a prior void request
        generated one), or ``None`` if the connection is dead.
        """
        # GetInputFocus: opcode 43, length 1 (4 bytes), no payload.
        req = struct.pack(f"{self._byte_order}BBH", 43, 0, 1)
        self.send_request(req)
        return self.recv_response(timeout=timeout)

    def flush_responses(self, timeout: float = 0.5) -> list[X11Error | X11Reply]:
        responses: list[X11Error | X11Reply] = []
        while True:
            resp = self.recv_response(timeout=timeout)
            if resp is None:
                break
            responses.append(resp)
        return responses

    def is_connected(self) -> bool:
        assert self.sock
        try:
            ready = select.select([self.sock], [], [], 0)
            if ready[0]:
                data = self.sock.recv(1, socket.MSG_PEEK)
                return len(data) > 0
            return True
        except (ConnectionResetError, BrokenPipeError, OSError):
            return False

    def wait_for_disconnect(self, timeout: float = 5.0) -> bool:
        assert self.sock
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            remaining = deadline - time.monotonic()
            if remaining <= 0:
                break
            ready = select.select([self.sock], [], [], min(remaining, 0.5))
            if ready[0]:
                try:
                    data = self.sock.recv(4096)
                    if not data:
                        return True
                except (ConnectionResetError, BrokenPipeError, OSError):
                    return True
        return False

    # --- Extension negotiation ---

    def query_extension(self, name: str) -> XExtensionData | None:
        if name in self._extensions:
            return self._extensions[name]

        req = QueryExtensionRequest(name=name)
        self.send_request(req)
        resp = self.recv_response(timeout=5.0)
        if resp is None or isinstance(resp, X11Error):
            return None

        if len(resp.data) >= 12:
            present, major, first_event, first_error = struct.unpack_from(
                "BBBB", resp.data, 8
            )
            if present:
                result = XExtensionData(major, first_event, first_error)
                self._extensions[name] = result
                return result
        return None

    def xkb_use_extension(self, major_version: int = 1, minor_version: int = 0) -> int:
        ext = self.query_extension(Extension.XKB)
        if not ext:
            raise X11ConnectionError("XKB extension not available")

        req = xkb.UseExtensionRequest(
            opcode=ext.opcode,
            major=major_version,
            minor=minor_version,
        )
        self.send_request(req)

        resp = self.recv_response(timeout=5.0)
        if isinstance(resp, X11Error):
            raise X11ConnectionError(f"XkbUseExtension failed: error {resp.error_code}")
        return ext.opcode

    def enable_big_requests(self) -> int:
        ext = self.query_extension(Extension.BIG_REQUESTS)
        if not ext:
            raise X11ConnectionError("BIG-REQUESTS not available")

        req = BigRequestsEnableRequest(opcode=ext.opcode)
        self.send_request(req)

        resp = self.recv_response(timeout=5.0)
        if isinstance(resp, X11Error):
            raise X11ConnectionError("BigRequestsEnable failed")
        if resp and len(resp.data) >= 12:
            return struct.unpack_from(f"{self._byte_order}I", resp.data, 8)[0]
        return 0

    # --- Resource creation helpers ---

    def create_window(
        self,
        width: int = 100,
        height: int = 100,
        depth: int | None = None,
        parent: int | None = None,
        x: int = 0,
        y: int = 0,
    ) -> int:
        wid = self.alloc_id()
        if parent is None:
            parent = self.root_window
        if depth is None:
            depth = self.root_depth

        assert parent is not None
        assert depth is not None

        req = CreateWindowRequest(
            wid=wid,
            parent=parent,
            x=x,
            y=y,
            width=width,
            height=height,
            depth=depth,
        )
        self.send_request(req)
        self.sync()
        return wid

    def create_pixmap(
        self,
        width: int = 100,
        height: int = 100,
        depth: int | None = None,
        drawable: int | None = None,
    ) -> int:
        pid = self.alloc_id()
        if drawable is None:
            drawable = self.root_window
        if depth is None:
            depth = self.root_depth

        assert drawable is not None
        assert depth is not None

        req = CreatePixmapRequest(
            pid=pid,
            drawable=drawable,
            width=width,
            height=height,
            depth=depth,
        )
        self.send_request(req)
        self.sync()
        return pid

    def intern_atom(self, name: str, only_if_exists: bool = False) -> int:
        req = InternAtomRequest(name=name, only_if_exists=only_if_exists)
        self.send_request(req)

        resp = self.recv_response(timeout=5.0)
        if isinstance(resp, X11Error) or resp is None:
            return 0
        if len(resp.data) >= 12:
            return struct.unpack_from(f"{self._byte_order}I", resp.data, 8)[0]
        return 0

    def xkb_get_map(
        self, opcode: int, full: int = 0, partial: int = 0, **kwargs
    ) -> xkb.GetMapReply | None:
        """Send XkbGetMap and return the parsed reply."""
        req = xkb.GetMapRequest(opcode=opcode, full=full, partial=partial, **kwargs)
        self.send_request(req.to_bytes(self._byte_order))
        resp = self.recv_response(timeout=5.0)
        if isinstance(resp, X11Error) or resp is None:
            return None
        # resp.data is the full reply: 32 standard header + extra
        header_data = resp.data[:32]
        extra_data = resp.data[32:]
        return xkb.GetMapReply.from_bytes(header_data, extra_data)

    def change_keyboard_mapping(
        self,
        first_keycode: int,
        keysyms_per_keycode: int,
        keycodes: int = 1,
        keysyms: list[int] | None = None,
    ) -> None:
        """Send ChangeKeyboardMapping request."""
        req = ChangeKeyboardMappingRequest(
            first_keycode=first_keycode,
            keysyms_per_keycode=keysyms_per_keycode,
            keycodes=keycodes,
            keysyms=keysyms,
        )
        self.send_request(req.to_bytes(self._byte_order))

    def get_fd(self) -> int:
        assert self.sock
        return self.sock.fileno()

    def close(self) -> None:
        if self.sock:
            try:
                self.sock.close()
            except OSError:
                pass
            self.sock = None

    # --- Visual / depth lookup helpers ---

    def find_visual(self, visual_id: int) -> Visual | None:
        """Find a visual by ID across all screens and depths."""
        for screen in self.screens:
            for depth in screen.depths:
                for visual in depth.visuals:
                    if visual.visual_id == visual_id:
                        return visual
        return None

    def visuals_for_depth(self, depth: int, screen_idx: int = 0) -> list[Visual]:
        """Return all visuals at the given depth on the specified screen."""
        for d in self.screens[screen_idx].depths:
            if d.depth == depth:
                return list(d.visuals)
        return []

    # --- Internal helpers ---

    def _recv_exact(self, nbytes: int, timeout: float = 10.0) -> bytes:
        assert self.sock
        return _recv_exact(self.sock, nbytes, timeout)

    def __enter__(self) -> Self:
        return self

    def __exit__(self, *args) -> bool:
        self.close()
        return False

    def __del__(self) -> None:
        self.close()


class XlibConnection:
    """python-xlib based connection for higher-level X operations."""

    def __init__(self, display_num):
        from Xlib import display as xlib_display

        self.display_num = display_num
        self.display = xlib_display.Display(f":{display_num}")
        self.screen = self.display.screen()
        self.root = self.screen.root

    def get_fd(self):
        return self.display.fileno()

    def create_window(self, width=100, height=100, x=0, y=0):
        from Xlib import X

        window = self.root.create_window(
            x,
            y,
            width,
            height,
            0,
            self.screen.root_depth,
            X.InputOutput,
            X.CopyFromParent,
        )
        self.display.sync()
        return window

    def flush(self):
        self.display.flush()

    def sync(self):
        self.display.sync()

    def close(self):
        try:
            self.display.close()
        except OSError:
            # Display may already be closed (e.g. server gone).
            pass

    def __enter__(self) -> Self:
        return self

    def __exit__(self, *args):
        self.close()
        return False
