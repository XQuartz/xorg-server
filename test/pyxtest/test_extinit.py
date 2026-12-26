# SPDX-License-Identifier: MIT
#
# Tests that RandR and GLX initialize and handle queries safely when
# no compatible screens exist at startup (so screens added later can use them).

import os
import select
import shutil
import struct
import subprocess
import time
from pathlib import Path

import pytest
from proto import glx, randr
from xclient import Extension, RawX11Connection, X11Reply
from xserver import XServerProcess

# Additional RandR minor opcodes not in proto.randr
RRSelectInput = 4
RRGetScreenInfo = 5
RRGetScreenSizeRange = 6
RRSetScreenSize = 7
RRSetOutputPrimary = 30
RRGetOutputPrimary = 31
RRGetProviders = 32
RRGetMonitors = 42
RRSetMonitor = 43
RRDeleteMonitor = 44


def _find_binary(env_var, rel_path, name):
    if os.environ.get(env_var):
        p = Path(os.environ[env_var])
        if p.is_file() and os.access(p, os.X_OK):
            return p
    builddir = os.environ.get("XSERVER_BUILDDIR")
    if builddir:
        p = Path(builddir) / rel_path
        if p.is_file() and os.access(p, os.X_OK):
            return p
    found = shutil.which(name)
    return Path(found) if found else None


def _start_with_displayfd(cmd, timeout=10):
    read_fd, write_fd = os.pipe()
    proc = subprocess.Popen(
        [str(cmd[0]), *cmd[1:], "-displayfd", str(write_fd)],
        stderr=subprocess.PIPE,
        pass_fds=(write_fd,),
    )
    os.close(write_fd)
    data = b""
    try:
        while b"\n" not in data:
            if proc.poll() is not None:
                stderr = proc.stderr.read().decode(errors="replace")
                raise RuntimeError(
                    f"{cmd[0]} exited with {proc.returncode} before reporting display:\n{stderr}"
                )
            ready, _, _ = select.select([read_fd], [], [], timeout)
            if not ready:
                proc.terminate()
                proc.wait(timeout=5)
                raise RuntimeError(f"Timed out waiting for display from {cmd[0]}")
            chunk = os.read(read_fd, 64)
            if not chunk:
                break
            data += chunk
        return proc, int(data.strip())
    finally:
        os.close(read_fd)


def _stop_proc(proc):
    if proc is None:
        return
    if proc.poll() is None:
        proc.terminate()
        try:
            proc.wait(timeout=5)
        except subprocess.TimeoutExpired:
            proc.kill()
            proc.wait(timeout=5)


def _send_and_drain(conn, payload):
    conn.send_request(payload)
    conn.flush_responses(timeout=0.3)


class TestExtensionInitWithoutCompatibleScreens:
    def test_randr_initialized_on_xnest(self, request):
        """
        Xnest creates a screen without calling RRScreenInit(). RandR should
        still initialize so dynamically added screens could use it, and
        reachable RandR requests (including after reset) must not crash.
        """
        server_type = (request.config.getoption("--server-type") or ["xvfb"])[0]
        if server_type != "xvfb":
            pytest.skip("Xnest RandR test runs under Xvfb")

        xnest_bin = _find_binary("XNEST_PATH", "hw/xnest/Xnest", "Xnest")
        if not xnest_bin:
            pytest.skip("Xnest binary not available")

        parent = XServerProcess(server_type="xvfb")
        parent_num = parent.start(timeout=10)
        xnest_proc = None
        conn = None
        try:
            xnest_proc, xnest_num = _start_with_displayfd(
                [xnest_bin, "-display", f":{parent_num}"]
            )
            conn = RawX11Connection.connect(xnest_num)
            ext = conn.query_extension(Extension.RANDR)
            assert ext is not None, (
                "RANDR extension should be initialized even with no RandR screens"
            )
            op = ext.opcode
            root = conn.root_window

            conn.send_request(randr.QueryVersionRequest(opcode=op))
            resp = conn.recv_response(timeout=5.0)
            assert isinstance(resp, X11Reply), f"RRQueryVersion failed: {resp}"

            # Exercise reachable window-based RandR requests with pScrPriv == NULL.
            _send_and_drain(conn, struct.pack("<BBHI", op, RRGetScreenInfo, 2, root))
            _send_and_drain(conn, struct.pack("<BBHI", op, RRGetScreenSizeRange, 2, root))
            _send_and_drain(conn, struct.pack("<BBHI", op, randr.RRGetScreenResources, 2, root))
            _send_and_drain(conn, struct.pack("<BBHI", op, randr.RRGetScreenResourcesCurrent, 2, root))
            _send_and_drain(conn, struct.pack("<BBHI", op, RRGetOutputPrimary, 2, root))
            _send_and_drain(conn, struct.pack("<BBHI", op, RRGetProviders, 2, root))
            _send_and_drain(conn, struct.pack("<BBHIBxxx", op, RRGetMonitors, 3, root, 1))
            _send_and_drain(
                conn,
                struct.pack("<BBHIIIHHH", op, randr.RRSetScreenConfig, 6, root, 0, 0, 0, 1, 0) + b"\x00\x00",
            )
            _send_and_drain(conn, struct.pack("<BBHIHH", op, RRSelectInput, 3, root, 0x7F, 0))
            _send_and_drain(conn, struct.pack("<BBHIHHII", op, RRSetScreenSize, 5, root, 800, 600, 200, 150))
            _send_and_drain(conn, struct.pack("<BBHII", op, RRSetOutputPrimary, 3, root, 0))
            mon_atom = conn.intern_atom("_TEST_MON")
            _send_and_drain(conn, struct.pack("<BBHII", op, RRDeleteMonitor, 3, root, mon_atom))
            _send_and_drain(
                conn,
                struct.pack("<BBHIIBBHHHHHHI", op, RRSetMonitor, 8, root, mon_atom, 0, 0, 0, 0, 0, 800, 600, 200, 150),
            )

            conn.sync()
            conn.close()
            conn = None

            # Reconnect after server reset (generation 2) and re-query RandR.
            time.sleep(0.2)
            conn = RawX11Connection.connect(xnest_num)
            ext2 = conn.query_extension(Extension.RANDR)
            assert ext2 is not None, "RANDR missing after Xnest reset"
            conn.send_request(randr.QueryVersionRequest(opcode=ext2.opcode))
            resp2 = conn.recv_response(timeout=5.0)
            assert isinstance(resp2, X11Reply), f"RRQueryVersion failed after reset: {resp2}"
            conn.sync()
            assert xnest_proc.poll() is None, "Xnest crashed handling RandR requests"
        finally:
            if conn:
                conn.close()
            _stop_proc(xnest_proc)
            parent.stop()

    def test_glx_8bit_screen_does_not_crash(self, request):
        """
        With an 8-bit screen (no TrueColor/DirectColor visual > 12 planes),
        Xvfb must handle client connect/disconnect, server reset (generation 2),
        and GLX queries cleanly whether or not a GLX vendor (e.g. swrast) is present.
        """
        server_type = (request.config.getoption("--server-type") or ["xvfb"])[0]
        if server_type != "xvfb":
            pytest.skip("8-bit Xvfb GLX test runs under Xvfb")

        xvfb_bin = _find_binary("XVFB_PATH", "hw/vfb/Xvfb", "Xvfb")
        if not xvfb_bin:
            pytest.skip("Xvfb binary not available")

        proc = None
        conn = None
        try:
            # Omit -noreset so disconnecting the last client exercises generation 2.
            proc, display_num = _start_with_displayfd(
                [xvfb_bin, "-screen", "0", "800x600x8"]
            )
            conn = RawX11Connection.connect(display_num)
            conn.query_extension(Extension.GLX)
            conn.sync()
            conn.close()
            conn = None

            time.sleep(0.2)
            conn = RawX11Connection.connect(display_num)
            conn.query_extension(Extension.GLX)
            conn.sync()
            assert proc.poll() is None, "Xvfb crashed with 8-bit screen and GLX"
        finally:
            if conn:
                conn.close()
            _stop_proc(proc)

    def test_glx_mixed_depth_screens_does_not_crash(self, request):
        """
        With screen 0 at 8-bit (incompatible) and screen 1 at 24-bit
        (compatible), per-screen GLX visual checks must skip screen 0 without
        crashing and still advertise GLX when a GL vendor (e.g. swrast) exists.
        """
        server_type = (request.config.getoption("--server-type") or ["xvfb"])[0]
        if server_type != "xvfb":
            pytest.skip("mixed-depth Xvfb GLX test runs under Xvfb")

        xvfb_bin = _find_binary("XVFB_PATH", "hw/vfb/Xvfb", "Xvfb")
        if not xvfb_bin:
            pytest.skip("Xvfb binary not available")

        proc = None
        conn = None
        try:
            proc, display_num = _start_with_displayfd(
                [
                    xvfb_bin,
                    "-screen",
                    "0",
                    "800x600x8",
                    "-screen",
                    "1",
                    "800x600x24",
                    "-noreset",
                ]
            )
            conn = RawX11Connection.connect(display_num)
            ext = conn.query_extension(Extension.GLX)
            if ext is not None:
                conn.send_request(glx.QueryVersionRequest(opcode=ext.opcode))
                resp = conn.recv_response(timeout=5.0)
                assert isinstance(resp, X11Reply), f"GLXQueryVersion failed: {resp}"
            conn.sync()
            assert proc.poll() is None, "Xvfb crashed with mixed 8-bit/24-bit screens"
        finally:
            if conn:
                conn.close()
            _stop_proc(proc)

    def test_glx_advertised_when_swrast_available(self, request):
        """
        When a software GL vendor (e.g. swrast) is available on a 24-bit Xvfb
        screen, verify GLX is advertised and answers GLXQueryVersion. Skips
        when the build has no GL vendor (e.g. macOS without swrast).
        """
        server_type = (request.config.getoption("--server-type") or ["xvfb"])[0]
        if server_type != "xvfb":
            pytest.skip("Xvfb GLX vendor test runs under Xvfb")

        xvfb_bin = _find_binary("XVFB_PATH", "hw/vfb/Xvfb", "Xvfb")
        if not xvfb_bin:
            pytest.skip("Xvfb binary not available")

        proc = None
        conn = None
        try:
            proc, display_num = _start_with_displayfd(
                [xvfb_bin, "-screen", "scrn", "800x600x24", "-noreset"]
            )
            conn = RawX11Connection.connect(display_num)
            ext = conn.query_extension(Extension.GLX)
            if ext is None:
                pytest.skip("GLX vendor (e.g. swrast) not available in this build")

            conn.send_request(glx.QueryVersionRequest(opcode=ext.opcode))
            resp = conn.recv_response(timeout=5.0)
            assert isinstance(resp, X11Reply), f"GLXQueryVersion failed: {resp}"
            conn.sync()
            assert proc.poll() is None, "Xvfb crashed handling GLXQueryVersion"
        finally:
            if conn:
                conn.close()
            _stop_proc(proc)
