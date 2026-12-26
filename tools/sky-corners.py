#!/usr/bin/env python3
"""Rounded-corner screen mask for the Redmi 12 5G panel (r = 110 px).

Draws four black, input-transparent override-redirect windows in the screen
corners.  Each window is shaped (XShape bounding region) to the area between
the square corner and the quarter-circle of radius SKY_CORNER_RADIUS.
"""
import ctypes
import ctypes.util
import math
import os
import signal
import sys
import time

R = int(os.environ.get("SKY_CORNER_RADIUS", "110"))
D = ctypes.c_void_p
x11 = ctypes.CDLL(ctypes.util.find_library("X11"))
xext = ctypes.CDLL(ctypes.util.find_library("Xext"))


class XRectangle(ctypes.Structure):
    _fields_ = [("x", ctypes.c_short), ("y", ctypes.c_short),
                ("width", ctypes.c_ushort), ("height", ctypes.c_ushort)]


class XSetWindowAttributes(ctypes.Structure):
    _fields_ = [
        ("background_pixmap", ctypes.c_ulong),
        ("background_pixel", ctypes.c_ulong),
        ("border_pixmap", ctypes.c_ulong),
        ("border_pixel", ctypes.c_ulong),
        ("bit_gravity", ctypes.c_int),
        ("win_gravity", ctypes.c_int),
        ("backing_store", ctypes.c_int),
        ("backing_planes", ctypes.c_ulong),
        ("backing_pixel", ctypes.c_ulong),
        ("save_under", ctypes.c_int),
        ("event_mask", ctypes.c_long),
        ("do_not_propagate_mask", ctypes.c_long),
        ("override_redirect", ctypes.c_int),
        ("colormap", ctypes.c_ulong),
        ("cursor", ctypes.c_ulong),
    ]


x11.XOpenDisplay.restype = D
x11.XOpenDisplay.argtypes = [ctypes.c_char_p]
x11.XDefaultRootWindow.restype = ctypes.c_ulong
x11.XDefaultRootWindow.argtypes = [D]
x11.XDisplayWidth.argtypes = [D, ctypes.c_int]
x11.XDisplayHeight.argtypes = [D, ctypes.c_int]
x11.XCreateWindow.restype = ctypes.c_ulong
x11.XCreateWindow.argtypes = [D, ctypes.c_ulong, ctypes.c_int, ctypes.c_int,
                              ctypes.c_uint, ctypes.c_uint, ctypes.c_uint,
                              ctypes.c_int, ctypes.c_uint, ctypes.c_ulong,
                              ctypes.c_ulong, ctypes.POINTER(XSetWindowAttributes)]
x11.XMapWindow.argtypes = [D, ctypes.c_ulong]
x11.XRaiseWindow.argtypes = [D, ctypes.c_ulong]
x11.XDestroyWindow.argtypes = [D, ctypes.c_ulong]
x11.XFlush.argtypes = [D]
x11.XCloseDisplay.argtypes = [D]
xext.XShapeCombineRectangles.argtypes = [D, ctypes.c_ulong, ctypes.c_int,
                                         ctypes.c_int, ctypes.c_int,
                                         ctypes.POINTER(XRectangle), ctypes.c_int,
                                         ctypes.c_int, ctypes.c_int]

SHAPE_BOUNDING, SHAPE_INPUT = 0, 2
SHAPE_SET, UNSORTED = 0, 0
CWBackPixel, CWOverrideRedirect = 1 << 1, 1 << 9
INPUT_OUTPUT = 1


def rects_for_corner(kind):
    out = []
    for y in range(R):
        if kind in ("tl", "bl"):
            dy = (y - R + 0.5) if kind == "tl" else (y + 0.5)
            val = R * R - dy * dy
            if val <= 0:
                continue
            xb = int(R - math.sqrt(val))
            if xb > 0:
                out.append(XRectangle(0, y, xb, 1))
        else:
            dy = (y - R + 0.5) if kind == "tr" else (y + 0.5)
            val = R * R - dy * dy
            if val <= 0:
                continue
            xa = int(math.sqrt(val)) + 1
            if xa < R:
                out.append(XRectangle(xa, y, R - xa, 1))
    return out


def main():
    dpy = x11.XOpenDisplay(None)
    if not dpy:
        sys.exit("sky-corners: cannot open display")
    root = x11.XDefaultRootWindow(dpy)
    w = x11.XDisplayWidth(dpy, 0)
    h = x11.XDisplayHeight(dpy, 0)
    corners = {"tl": (0, 0), "tr": (w - R, 0),
               "bl": (0, h - R), "br": (w - R, h - R)}
    wins = []
    for kind, (x, y) in corners.items():
        attrs = XSetWindowAttributes()
        attrs.background_pixel = 0
        attrs.override_redirect = 1
        win = x11.XCreateWindow(dpy, root, x, y, R, R, 0, 0, INPUT_OUTPUT, 0,
                                CWBackPixel | CWOverrideRedirect,
                                ctypes.byref(attrs))
        rects = rects_for_corner(kind)
        arr = (XRectangle * len(rects))(*rects)
        xext.XShapeCombineRectangles(dpy, win, SHAPE_BOUNDING, 0, 0, arr,
                                     len(rects), SHAPE_SET, UNSORTED)
        xext.XShapeCombineRectangles(dpy, win, SHAPE_INPUT, 0, 0, None, 0,
                                     SHAPE_SET, UNSORTED)
        x11.XMapWindow(dpy, win)
        wins.append(win)
    for win in wins:
        x11.XRaiseWindow(dpy, win)
    x11.XFlush(dpy)

    def stop(*_args):
        for win in wins:
            x11.XDestroyWindow(dpy, win)
        x11.XCloseDisplay(dpy)
        sys.exit(0)

    signal.signal(signal.SIGTERM, stop)
    signal.signal(signal.SIGINT, stop)
    while True:
        time.sleep(1)
        for win in wins:
            x11.XRaiseWindow(dpy, win)
        x11.XFlush(dpy)


if __name__ == "__main__":
    main()
