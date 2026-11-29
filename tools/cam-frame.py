#!/usr/bin/env python3
"""Grab one MJPEG frame from a V4L2 webcam with mmap streaming (no ffmpeg, no numpy).

Used to watch the phone screen from the host: point an external camera at the panel and
read the saved JPEG. Select the capture node with --dev (each UVC camera exposes a capture
and a metadata node; the metadata one has no VIDEO_CAPTURE device cap).

    tools/cam-frame.py [--dev /dev/video0] [--out /tmp/opencode/cam.jpg] [--size 1280x720] [--secs 5]
"""
import argparse
import ctypes
import fcntl
import mmap
import os
import select
import struct
import sys
import time

VIDIOC_QUERYCAP = 0x80685600
VIDIOC_S_FMT = 0xC0D05605
VIDIOC_REQBUFS = 0xC0145608
VIDIOC_QUERYBUF = 0xC0585609
VIDIOC_QBUF = 0xC058560F
VIDIOC_DQBUF = 0xC0585611
VIDIOC_STREAMON = 0x40045612
VIDIOC_STREAMOFF = 0x40045613

BUF_TYPE = 1          # V4L2_BUF_TYPE_VIDEO_CAPTURE
MEM_MMAP = 1          # V4L2_MEMORY_MMAP


class Cap(ctypes.Structure):
    _fields_ = [("driver", ctypes.c_char * 16), ("card", ctypes.c_char * 32),
                ("bus", ctypes.c_char * 32), ("version", ctypes.c_uint32),
                ("caps", ctypes.c_uint32), ("devcaps", ctypes.c_uint32),
                ("reserved", ctypes.c_uint32 * 3)]


class Pix(ctypes.Structure):
    _fields_ = [("width", ctypes.c_uint32), ("height", ctypes.c_uint32),
                ("pixelformat", ctypes.c_uint32), ("field", ctypes.c_uint32),
                ("bytesperline", ctypes.c_uint32), ("sizeimage", ctypes.c_uint32),
                ("colorspace", ctypes.c_uint32), ("priv", ctypes.c_uint32),
                ("flags", ctypes.c_uint32), ("ycbcr_enc", ctypes.c_uint32),
                ("quantization", ctypes.c_uint32), ("xfer_func", ctypes.c_uint32)]


class FmtUnion(ctypes.Union):
    _fields_ = [("pix", Pix), ("raw", ctypes.c_uint8 * 204)]


class Fmt(ctypes.Structure):
    _fields_ = [("type", ctypes.c_uint32), ("fmt", FmtUnion)]


class ReqBufs(ctypes.Structure):
    _fields_ = [("count", ctypes.c_uint32), ("type", ctypes.c_uint32),
                ("memory", ctypes.c_uint32), ("capabilities", ctypes.c_uint32),
                ("reserved", ctypes.c_uint32 * 1)]


class Timeval(ctypes.Structure):
    _fields_ = [("tv_sec", ctypes.c_long), ("tv_usec", ctypes.c_long)]


class Timecode(ctypes.Structure):
    _fields_ = [("type", ctypes.c_uint32), ("flags", ctypes.c_uint32),
                ("frames", ctypes.c_uint8), ("seconds", ctypes.c_uint8),
                ("minutes", ctypes.c_uint8), ("hours", ctypes.c_uint8),
                ("userbits", ctypes.c_uint8 * 4)]


class Buf(ctypes.Structure):
    _fields_ = [("index", ctypes.c_uint32), ("type", ctypes.c_uint32),
                ("bytesused", ctypes.c_uint32), ("flags", ctypes.c_uint32),
                ("field", ctypes.c_uint32), ("timestamp", Timeval),
                ("timecode", Timecode), ("sequence", ctypes.c_uint32),
                ("memory", ctypes.c_uint32), ("m", ctypes.c_ulong),
                ("length", ctypes.c_uint32), ("reserved2", ctypes.c_uint32),
                ("request_fd", ctypes.c_int32)]


def fourcc(s):
    return struct.unpack("<I", s.encode())[0]


def fourcc_str(v):
    return struct.pack("<I", v).decode(errors="replace")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--dev", default="/dev/video0")
    ap.add_argument("--out", default="/tmp/opencode/cam.jpg")
    ap.add_argument("--size", default="1280x720")
    ap.add_argument("--secs", type=float, default=5.0)
    a = ap.parse_args()

    fd = os.open(a.dev, os.O_RDWR | os.O_NONBLOCK)
    cap = Cap()
    fcntl.ioctl(fd, VIDIOC_QUERYCAP, cap)
    print("driver=%s card=%s" % (cap.driver.decode(errors="replace"),
                                 cap.card.decode(errors="replace")))

    w, h = (int(v) for v in a.size.lower().split("x"))
    fmt = Fmt()
    fmt.type = BUF_TYPE
    fmt.fmt.pix.width = w
    fmt.fmt.pix.height = h
    fmt.fmt.pix.pixelformat = fourcc("MJPG")
    fmt.fmt.pix.field = 1
    fcntl.ioctl(fd, VIDIOC_S_FMT, fmt)
    print("format %ux%u %s sizeimage=%u" % (fmt.fmt.pix.width, fmt.fmt.pix.height,
                                            fourcc_str(fmt.fmt.pix.pixelformat),
                                            fmt.fmt.pix.sizeimage))

    req = ReqBufs()
    req.count = 4
    req.type = BUF_TYPE
    req.memory = MEM_MMAP
    fcntl.ioctl(fd, VIDIOC_REQBUFS, req)
    print("buffers=%u" % req.count)
    if req.count == 0:
        return 2

    maps = []
    for i in range(req.count):
        b = Buf()
        b.type = BUF_TYPE
        b.memory = MEM_MMAP
        b.index = i
        fcntl.ioctl(fd, VIDIOC_QUERYBUF, b)
        m = mmap.mmap(fd, b.length, mmap.MAP_SHARED, mmap.PROT_READ | mmap.PROT_WRITE,
                      offset=b.m)
        maps.append((b.length, m))
        fcntl.ioctl(fd, VIDIOC_QBUF, b)

    fcntl.ioctl(fd, VIDIOC_STREAMON, struct.pack("<I", BUF_TYPE))
    deadline = time.time() + a.secs
    rc = 1
    try:
        while time.time() < deadline:
            r, _, _ = select.select([fd], [], [], 0.5)
            if not r:
                continue
            b = Buf()
            b.type = BUF_TYPE
            b.memory = MEM_MMAP
            fcntl.ioctl(fd, VIDIOC_DQBUF, b)
            data = maps[b.index][1][:b.bytesused]
            fcntl.ioctl(fd, VIDIOC_QBUF, b)
            start = data.find(b"\xff\xd8")
            if start >= 0 and data.rfind(b"\xff\xd9") > start and len(data) > 5000:
                os.makedirs(os.path.dirname(a.out) or ".", exist_ok=True)
                with open(a.out, "wb") as f:
                    f.write(data[start:data.rfind(b"\xff\xd9") + 2])
                print("saved %s (%d bytes, bytesused=%u seq=%u)" % (
                    a.out, os.path.getsize(a.out), b.bytesused, b.sequence))
                rc = 0
                break
    finally:
        try:
            fcntl.ioctl(fd, VIDIOC_STREAMOFF, struct.pack("<I", BUF_TYPE))
        except OSError:   # lint-silent: expected the stream is already off when the camera or the fd went away during the capture (we close fd right after)
            pass
        for _, m in maps:
            m.close()
        os.close(fd)
    if rc:
        print("no frame in %.1fs" % a.secs)
    return rc


if __name__ == "__main__":
    sys.exit(main())
