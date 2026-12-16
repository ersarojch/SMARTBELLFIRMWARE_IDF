"""Exclusive, explicitly selected Linux serial I/O for the bench tools."""

from contextlib import contextmanager
import datetime as dt
import errno
import fcntl
import json
import os
from pathlib import Path
import select
import stat
import termios
import time


BAUD = 115200
MAX_LINE = 8192


def timestamp():
    return dt.datetime.now(dt.timezone.utc).isoformat(timespec="milliseconds")


def report_path(directory, prefix, suffix=".json"):
    directory.mkdir(parents=True, exist_ok=True)
    return directory / f"{prefix}-{dt.datetime.now(dt.timezone.utc):%Y%m%dT%H%M%S.%fZ}{suffix}"


def save_report(path, report):
    with path.open("x", encoding="utf-8") as output:
        json.dump(report, output, indent=2)
        output.write("\n")


def available_ports():
    root = Path("/dev")
    return sorted({str(port) for pattern in ("ttyUSB*", "ttyACM*", "serial/by-id/*")
                   for port in root.glob(pattern) if port.is_char_device()})


def check_port(path, reset_lines_disconnected):
    port = Path(path).resolve(strict=True)
    if not stat.S_ISCHR(port.stat().st_mode):
        raise ValueError(f"{port} is not a character device")
    pseudo_terminal = port.parent == Path("/dev/pts") and port.name.isdecimal()
    if not pseudo_terminal and not reset_lines_disconnected:
        raise ValueError("Use --reset-lines-disconnected only after verifying DTR and RTS are isolated from EN and GPIO0.")
    device = port.stat().st_rdev
    for process in Path("/proc").iterdir():
        if not process.name.isdecimal():
            continue
        try:
            descriptors = list((process / "fd").iterdir())
        except (FileNotFoundError, PermissionError, ProcessLookupError):
            continue
        for descriptor in descriptors:
            try:
                info = descriptor.stat()
            except (FileNotFoundError, PermissionError, ProcessLookupError):
                continue
            if stat.S_ISCHR(info.st_mode) and info.st_rdev == device:
                raise OSError(errno.EBUSY, f"serial port is in use by PID {process.name}", str(port))
    return port


@contextmanager
def open_port(path, reset_lines_disconnected, *, writable=False):
    port = check_port(path, reset_lines_disconnected)
    fd = os.open(port, (os.O_RDWR if writable else os.O_RDONLY) | os.O_NOCTTY | os.O_NONBLOCK | os.O_CLOEXEC)
    previous = None
    try:
        fcntl.ioctl(fd, termios.TIOCEXCL)
        previous = termios.tcgetattr(fd)
        attrs = termios.tcgetattr(fd)
        attrs[0] = attrs[1] = attrs[3] = 0
        attrs[2] = termios.CS8 | termios.CREAD | termios.CLOCAL
        attrs[4] = attrs[5] = termios.B115200
        attrs[6][termios.VMIN] = attrs[6][termios.VTIME] = 0
        termios.tcsetattr(fd, termios.TCSANOW, attrs)
        yield fd, port
    except termios.error as error:
        raise OSError(*error.args) from error
    finally:
        if previous is not None:
            try:
                termios.tcsetattr(fd, termios.TCSANOW, previous)
            except (OSError, termios.error):
                pass  # Unplugged devices can no longer restore their line settings.
        os.close(fd)


def send_line(fd, line, deadline):
    data = memoryview(line)
    while data:
        _, writable, _ = select.select([], [fd], [], max(0, deadline - time.monotonic()))
        if not writable:
            raise TimeoutError("serial write timed out")
        try:
            sent = os.write(fd, data)
        except BlockingIOError:
            continue
        if sent == 0:
            raise OSError("serial device disconnected during write")
        data = data[sent:]


class LineReader:
    def __init__(self, fd):
        self.fd = fd
        self.buffer = bytearray()
        self.discarding = False

    def read(self, deadline):
        """Return a line, None on idle timeout, and raise on read loss or oversized lines."""
        while True:
            boundary = self.buffer.find(b"\n")
            if boundary >= 0:
                line = bytes(self.buffer[:boundary])
                del self.buffer[:boundary + 1]
                oversized = self.discarding or len(line) > MAX_LINE
                self.discarding = False
                if oversized:
                    raise ValueError("serial line exceeded 8192 bytes")
                return line.rstrip(b"\r")
            if len(self.buffer) > MAX_LINE:
                self.buffer.clear()
                self.discarding = True
            left = deadline - time.monotonic()
            if left <= 0 or not select.select([self.fd], [], [], left)[0]:
                return None
            try:
                data = os.read(self.fd, 4096)
            except BlockingIOError:
                continue
            if not data:
                raise EOFError("serial stream closed")
            self.buffer.extend(data)
