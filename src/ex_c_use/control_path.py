"""Minimal local IPC dependency, shared with the stdio tool server."""

import os
import stat
import tempfile
from contextlib import contextmanager
import sys
from pathlib import Path


def socket_path(port):
    directory = Path.home() / ".ex-c-use"
    if sys.platform == "win32":
        directory.mkdir(parents=True, exist_ok=True)
        return directory / f"control-{port}.json"
    directory.mkdir(mode=0o700, exist_ok=True)
    info = directory.stat()
    if info.st_uid == os.getuid() and info.st_mode & 0o077 and not info.st_mode & 0o022:
        # Made earlier under the default umask: others could read it but never
        # write to it, so nothing can have been planted and tightening is safe.
        directory.chmod(0o700)
        info = directory.stat()
    if info.st_uid != os.getuid() or info.st_mode & 0o077:
        raise PermissionError("~/.ex-c-use must be private (0700)")
    return directory / f"control-{port}.sock"


@contextmanager
def published_endpoint(path, port, *, attached):
    """The app may need a different port. Bind a private hint to this socket's lifetime."""
    if not attached or sys.platform == "win32":
        yield
        return
    marker = path.parent / "app-endpoint"
    value = f"{port} {path.stat().st_ino}"
    with tempfile.NamedTemporaryFile("w", dir=path.parent, delete=False) as f:
        f.write(value)
    try:
        os.replace(f.name, marker)
    finally:
        Path(f.name).unlink(missing_ok=True)
    try:
        yield
    finally:
        # A new app instance may already have replaced this one.
        try:
            if marker.read_text() == value:
                marker.unlink()
        except OSError:
            pass


def active_socket():
    """An explicit CLI port wins. Never follow an arbitrary path from the marker."""
    selected = os.getenv("EX_C_USE_PORT")
    if selected is not None:
        return socket_path(int(selected))
    default = socket_path(18765)
    if sys.platform == "win32":
        return default
    marker = default.parent / "app-endpoint"
    try:
        st = marker.lstat()
        if not stat.S_ISREG(st.st_mode) or st.st_uid != os.getuid() or st.st_size > 64:
            raise PermissionError("invalid Ex C-use app endpoint")
        port, inode = map(int, marker.read_text(encoding="ascii").split())
        if not 1 <= port <= 65535:
            raise ValueError("invalid Ex C-use app port")
        candidate = default.with_name(f"control-{port}.sock")
        sock = candidate.lstat()
        if stat.S_ISSOCK(sock.st_mode) and sock.st_uid == os.getuid() and sock.st_ino == inode:
            return candidate
        raise ConnectionRefusedError("Ex C-use endpoint changed. Please reconnect.")
    except FileNotFoundError:
        return default
