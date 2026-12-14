#!/usr/bin/env python3
"""Remote control for the PS4 (GoldHEN FTP + klog + the app's control port).

  ps4.py ping | quit
  ps4.py shot out.png [step]
  ps4.py press cross,up [frames]
  ps4.py put local /data/recompdev/...      ps4.py get /remote local
  ps4.py ls /data/recompdev                 ps4.py klog [seconds]
  ps4.py prof seconds [elf]

Console address: env PS4_IP (default 192.168.0.209)."""
import ftplib, os, socket, struct, sys, time, zlib

IP = os.environ.get("PS4_IP", "192.168.0.209")
PORT = int(os.environ.get("PS4_PORT", "9502"))   # the port of a snes2ps4recomp app
BUTTONS = {"l3": 2, "r3": 4, "options": 8, "up": 0x10, "right": 0x20, "down": 0x40, "left": 0x80,
           "l2": 0x100, "r2": 0x200, "l1": 0x400, "r1": 0x800, "triangle": 0x1000,
           "circle": 0x2000, "cross": 0x4000, "square": 0x8000, "touch": 0x100000}


def agent(cmd, timeout=15):
    with socket.create_connection((IP, PORT), timeout=timeout) as s:
        s.sendall(cmd.encode() + b"\n")
        out = bytearray()
        while True:
            b = s.recv(1 << 16)
            if not b:
                return bytes(out)
            out += b


def ftp():
    f = ftplib.FTP()
    f.connect(IP, 2121, timeout=15)
    f.login()
    return f


def put(local, remote):
    f = ftp()
    with open(local, "rb") as fh:
        f.storbinary("STOR " + remote, fh)
    f.quit()


def png(path, w, h, bgra):
    rows = bytearray()
    for y in range(h):
        line = bgra[y * w * 4:(y + 1) * w * 4]
        rgb = bytearray(w * 3)
        rgb[0::3], rgb[1::3], rgb[2::3] = line[2::4], line[1::4], line[0::4]
        rows += b"\0" + rgb

    def chunk(t, d):
        return struct.pack(">I", len(d)) + t + d + struct.pack(">I", zlib.crc32(t + d))

    with open(path, "wb") as fh:
        fh.write(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0))
                 + chunk(b"IDAT", zlib.compress(bytes(rows), 6)) + chunk(b"IEND", b""))


def prof(ms, elf):
    """Sample the running app and list the functions the samples fall into."""
    import bisect, collections, subprocess
    data = agent("prof %d" % ms, timeout=120)
    head, body = data.split(b"\n", 1)
    _, count, anchor = head.split()
    count, anchor = int(count), int(anchor, 16)
    if not count:
        sys.exit("no samples")
    nm = os.path.expanduser("~/.local/share/retcomm/toolchains/cmake-clang-v1/1.0.14/bin/llvm-nm")
    syms = []
    for line in subprocess.run([nm, "-n", "--defined-only", elf], capture_output=True, text=True).stdout.splitlines():
        p = line.split(" ", 2)
        if len(p) == 3 and p[1] in "tTwW":
            syms.append((int(p[0], 16), p[2]))
    addrs = [x for x, _ in syms]
    base = anchor - next(x for x, n in syms if n == "orbis_video_anchor")
    lo, hi = base + addrs[0], base + addrs[-1]
    q = struct.unpack("<%dQ" % (len(body) // 8), body)
    # the slot of the context that holds the instruction pointer: nearly always code
    share = [sum(lo <= q[s * 64 + i] < hi for s in range(count)) / count for i in range(64)]
    slot = max(range(64), key=lambda i: (share[i], len({q[s * 64 + i] for s in range(count)})))
    hits = collections.Counter()
    def name_of(a):
        return syms[bisect.bisect_right(addrs, a - base) - 1][1]
    for s in range(count):
        pc = q[s * 64 + slot]
        if lo <= pc < hi:
            hits[name_of(pc)] += 1
            continue
        # in a system library: the first return address on the stack says who called
        caller = next((a for a in q[s * 64 + 48:s * 64 + 64] if lo <= a < hi), None)
        hits["(system, called from %s)" % name_of(caller) if caller else "(system)"] += 1
    print("samples %d, context slot %d (%.0f%% code)" % (count, slot, share[slot] * 100))
    for name, n in hits.most_common(30):
        print("%5.1f%%  %s" % (100.0 * n / count, name))


def main(a):
    cmd = a[0]
    if cmd in ("ping", "quit"):
        sys.stdout.write(agent(cmd).decode(errors="replace"))
    elif cmd == "shot":
        data = agent("shot %s" % (a[2] if len(a) > 2 else 2), timeout=60)
        head, body = data.split(b"\n", 1)
        w, h = map(int, head.split()[1:])
        png(a[1], w, h, body)
        print(a[1], w, h)
    elif cmd == "prof":                          # prof seconds [elf]
        elf = a[2] if len(a) > 2 else os.path.join(os.path.dirname(os.path.abspath(__file__)), "../work/alttp/game.elf")
        prof(int(float(a[1]) * 1000), elf)
    elif cmd == "press":
        mask = 0
        for n in a[1].split(","):
            mask |= BUTTONS[n]
        print(agent("press %x %s" % (mask, a[2] if len(a) > 2 else 6)).decode().strip())
    elif cmd == "put":
        put(a[1], a[2])
    elif cmd == "get":
        f = ftp()
        with open(a[2], "wb") as fh:
            f.retrbinary("RETR " + a[1], fh.write)
        f.quit()
    elif cmd == "ls":
        f = ftp()
        f.cwd(a[1])
        f.retrlines("LIST")
        f.quit()
    elif cmd == "klog":
        end = time.time() + float(a[1] if len(a) > 1 else 5)
        with socket.create_connection((IP, 3232), timeout=5) as s:
            s.settimeout(1)
            while time.time() < end:
                try:
                    b = s.recv(4096)
                    if not b:
                        break
                    sys.stdout.write(b.decode(errors="replace"))
                except socket.timeout:
                    pass
    else:
        sys.exit(__doc__)


if __name__ == "__main__":
    main(sys.argv[1:] or ["help"])
