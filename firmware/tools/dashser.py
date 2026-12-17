#!/usr/bin/env python3
"""Talk to the dashboard over the CH343 UART without resetting it.

  dashser.py log [secs]            read the log
  dashser.py cmd "<command>" [secs] send a console command, print the reply
  dashser.py shot out.png          capture the frame buffer as PNG
  dashser.py reset [secs]          hardware reset (EN pulse) and read the boot log
  dashser.py boot [secs]           emulate a BOOT key press (IO0 low via DTR) e.g. to wake from deep sleep
Auto-reset wiring (CH343 DTR/RTS -> cross-coupled transistors -> EN/IO0, esptool convention):
DTR==RTS idle (we keep both True = the Linux default on open, so opening never resets);
DTR=False,RTS=True -> EN low (reset); DTR=True,RTS=False -> IO0 low (BOOT key).
"""
import base64, struct, sys, time
import serial

import glob, os
# DASH_PORT, else the first CH343 UART (the board's USB-serial chip)
PORT = os.environ.get("DASH_PORT") or next(iter(sorted(glob.glob("/dev/serial/by-id/usb-1a86_USB_Single_Serial_*-if00"))), "/dev/ttyACM0")


def open_port():
    import subprocess
    subprocess.run(["stty", "-F", PORT, "-hupcl"], check=False)  # don't drop DTR/RTS on close
    s = serial.Serial()
    s.port, s.baudrate, s.timeout = PORT, 115200, 0.2
    s.dtr = True  # both asserted = idle; pyserial sets DTR before RTS, so never pass through DTR=0,RTS=1
    s.rts = True
    s.open()
    return s


def read_for(s, secs, until=None):
    end, buf = time.time() + secs, b""
    while time.time() < end:
        buf += s.read(65536)
        if until and until in buf:
            break
    return buf


def write_png(path, w, h, rgb):
    import zlib
    raw = b"".join(b"\x00" + rgb[y * w * 3:(y + 1) * w * 3] for y in range(h))
    def chunk(t, d):
        return struct.pack(">I", len(d)) + t + d + struct.pack(">I", zlib.crc32(t + d) & 0xFFFFFFFF)
    with open(path, "wb") as f:
        f.write(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0))
                + chunk(b"IDAT", zlib.compress(raw, 6)) + chunk(b"IEND", b""))


def main():
    a = sys.argv[1:]
    s = open_port()
    if a[0] == "log":
        sys.stdout.write(read_for(s, float(a[1]) if len(a) > 1 else 5).decode("utf-8", "replace"))
    elif a[0] == "reset":
        s.dtr = False; time.sleep(0.1); s.dtr = True
        sys.stdout.write(read_for(s, float(a[1]) if len(a) > 1 else 8).decode("utf-8", "replace"))
    elif a[0] == "boot":
        s.rts = False; time.sleep(0.3); s.rts = True
        sys.stdout.write(read_for(s, float(a[1]) if len(a) > 1 else 6).decode("utf-8", "replace"))
    elif a[0] == "cmd":
        s.read(65536)
        s.write(b"\r\n"); time.sleep(0.2); s.read(65536)
        s.write(a[1].encode() + b"\r\n")
        sys.stdout.write(read_for(s, float(a[2]) if len(a) > 2 else 2).decode("utf-8", "replace"))
    elif a[0] == "shot":
        s.read(65536)
        s.write(b"\r\n"); time.sleep(0.2); s.read(65536)
        s.write(b"shot\r\n")
        raw = read_for(s, 180, until=b"-----SHOT END-----")
        txt = raw.decode("ascii", "replace")
        i, j = txt.find("-----SHOT BEGIN"), txt.find("-----SHOT END-----")
        if i < 0 or j < 0:
            sys.exit("no shot markers in output:\n" + txt[-500:])
        head, body = txt[i:].split("\n", 1)
        import re
        w, h = map(int, re.search(r"SHOT BEGIN (\d+) (\d+)", head).groups())
        b64 = "".join(l.strip() for l in body[: j - i - len(head) - 1].splitlines() if l.strip() and not l.startswith("-----"))
        data = base64.b64decode(b64)
        px = bytearray()
        for k in range(0, len(data) - 3, 4):
            run, v = struct.unpack_from("<HH", data, k)
            r, g, bb = (v >> 11) << 3, ((v >> 5) & 63) << 2, (v & 31) << 3
            px += bytes((r, g, bb)) * run
        write_png(a[1], w, h, bytes(px[: w * h * 3]))
        print(f"saved {a[1]} ({len(data)} RLE bytes)")
    s.close()


if __name__ == "__main__":
    main()
