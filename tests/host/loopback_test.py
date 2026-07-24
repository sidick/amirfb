#!/usr/bin/env python3
"""Loopback interop test: drive the RFB server core with a real client.

Spawns loopback_server (path in argv[1]), then acts as an RFB client over
TCP for each supported protocol version, verifying the handshake, the
ServerInit contents, and the pixel bytes of a Raw rectangle update against
the server's synthetic pattern: pixel(x, y) = (x + 3*y) & 0xFFFF, big-endian.

Stdlib only — no external RFB client dependency.
"""
import socket
import struct
import subprocess
import sys

FB_W, FB_H = 800, 600


def recv_exact(sock, n):
    buf = b""
    while len(buf) < n:
        chunk = sock.recv(n - len(buf))
        if not chunk:
            raise ConnectionError(f"EOF after {len(buf)}/{n} bytes")
        buf += chunk
    return buf


def check(cond, what):
    if not cond:
        raise AssertionError(what)


def handshake(sock, client_version):
    greeting = recv_exact(sock, 12)
    check(greeting == b"RFB 003.008\n", f"greeting {greeting!r}")
    sock.sendall(client_version)

    if client_version == b"RFB 003.003\n":
        sectype = struct.unpack(">I", recv_exact(sock, 4))[0]
        check(sectype == 1, f"3.3 security type {sectype}")
    else:
        ntypes = recv_exact(sock, 1)[0]
        types = recv_exact(sock, ntypes)
        check(1 in types, f"security list {types!r}")
        sock.sendall(bytes([1]))  # None
        if client_version != b"RFB 003.007\n":
            # 3.8 semantics, including 3.889-style clients
            result = struct.unpack(">I", recv_exact(sock, 4))[0]
            check(result == 0, f"SecurityResult {result}")

    sock.sendall(bytes([1]))  # ClientInit: shared

    w, h = struct.unpack(">HH", recv_exact(sock, 4))
    pf = recv_exact(sock, 16)
    namelen = struct.unpack(">I", recv_exact(sock, 4))[0]
    name = recv_exact(sock, namelen)
    check((w, h) == (FB_W, FB_H), f"ServerInit geometry {w}x{h}")
    check(pf[0] == 16 and pf[2] == 1 and pf[3] == 1, f"pixfmt {pf.hex()}")
    check(struct.unpack(">H", pf[4:6])[0] == 31, "red max")
    check(name == b"AmiRFB loopback", f"name {name!r}")


def request_and_verify_rect(sock, x, y, w, h):
    # SetEncodings: Raw only
    sock.sendall(struct.pack(">BBH", 2, 0, 1) + struct.pack(">i", 0))
    # FramebufferUpdateRequest, non-incremental
    sock.sendall(struct.pack(">BBHHHH", 3, 0, x, y, w, h))

    msg_type, _, nrects = struct.unpack(">BBH", recv_exact(sock, 4))
    check(msg_type == 0, f"update msg type {msg_type}")
    check(nrects == 1, f"nrects {nrects}")

    rx, ry, rw, rh, enc = struct.unpack(">HHHHi", recv_exact(sock, 12))
    check((rx, ry, rw, rh) == (x, y, w, h), f"rect {rx},{ry} {rw}x{rh}")
    check(enc == 0, f"encoding {enc}")

    data = recv_exact(sock, rw * rh * 2)
    for row in range(rh):
        for col in range(rw):
            off = (row * rw + col) * 2
            got = struct.unpack(">H", data[off:off + 2])[0]
            want = ((x + col) + 3 * (y + row)) & 0xFFFF
            check(got == want,
                  f"pixel ({x+col},{y+row}): got {got:#x} want {want:#x}")


def run_client(port, version, with_pixels):
    with socket.create_connection(("127.0.0.1", port), timeout=10) as sock:
        handshake(sock, version)
        if with_pixels:
            request_and_verify_rect(sock, 10, 20, 8, 5)
            request_and_verify_rect(sock, 0, 0, FB_W, 2)


def main():
    server = subprocess.Popen([sys.argv[1]], stdout=subprocess.PIPE)
    try:
        line = server.stdout.readline().decode()
        if not line.startswith("PORT "):
            raise RuntimeError(f"unexpected server output: {line!r}")
        port = int(line.split()[1])

        run_client(port, b"RFB 003.008\n", with_pixels=True)
        run_client(port, b"RFB 003.007\n", with_pixels=True)
        run_client(port, b"RFB 003.003\n", with_pixels=True)
        run_client(port, b"RFB 003.889\n", with_pixels=True)  # Apple-style

        print("loopback interop test passed (3.8, 3.7, 3.3, 3.889)")
    finally:
        server.terminate()
        server.wait()


if __name__ == "__main__":
    main()
