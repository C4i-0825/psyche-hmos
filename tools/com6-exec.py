#!/usr/bin/env python3
"""Send a command through tools/com6-bridge.ps1 (127.0.0.1:45678) and wait for marker."""
import socket, sys, time

def run(cmd, marker="DONE_X", timeout=15.0, tcp_port=45678):
    s = socket.create_connection(("127.0.0.1", tcp_port), timeout=3)
    s.settimeout(0.3)
    s.sendall(b"\n")
    time.sleep(0.15)
    split = marker[:2] + "''" + marker[2:]
    line = f"{cmd}; echo '{split}'\n".encode()
    s.sendall(line)
    buf = b""
    end = time.time() + timeout
    while time.time() < end:
        try:
            data = s.recv(8192)
            if not data:
                break
            buf += data
            if marker.encode() in buf:
                # wait a little for trailing newline
                time.sleep(0.15)
                try:
                    while True:
                        more = s.recv(8192)
                        if not more:
                            break
                        buf += more
                except socket.timeout:
                    pass
                break
        except socket.timeout:
            continue
    s.close()
    text = buf.decode("utf-8", errors="replace").replace("\r\n", "\n")
    # strip echo of the command (first line) for readability
    lines = text.split("\n")
    if lines and cmd.split(";")[0].strip()[:10] in lines[0]:
        lines = lines[1:]
    return "\n".join(lines).rstrip()

if __name__ == "__main__":
    cmd = sys.argv[1]
    marker = sys.argv[2] if len(sys.argv) > 2 else "DONE_X"
    timeout = float(sys.argv[3]) if len(sys.argv) > 3 else 15.0
    print(run(cmd, marker, timeout))
