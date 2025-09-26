#!/usr/bin/env python3
import argparse
import socket
import sys
import threading
import time
import os
import termios
import tty
import select

def recv_loop(sock):
    try:
        while True:
            data = sock.recv(4096)
            if not data:
                print("[disconnected]")
                break
            sys.stdout.write(data.decode(errors='ignore'))
            sys.stdout.flush()
    except OSError:
        pass

def main():
    p = argparse.ArgumentParser(description="Simple TCP client for ESP32-S3 shell")
    p.add_argument("host", nargs="?", help="ESP32 IP address")
    p.add_argument("--host", dest="host_opt", help="ESP32 IP address (optional flag)")
    p.add_argument("-p", "--port", type=int, default=3333, help="Port (default: 3333)")
    p.add_argument("-c", "--command", help="Send a single command before interactive mode")
    p.add_argument("--no-interactive", action="store_true", help="With -c, exit after printing response")
    p.add_argument("-t", "--timeout", type=float, default=0.6, help="Idle timeout to stop reading after -c (seconds)")
    p.add_argument("--line-mode", action="store_true", help="Do not set terminal raw mode; send by lines")
    args = p.parse_args()

    host = args.host_opt or args.host or "192.168.10.6"

    s = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    s.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
    s.connect((host, args.port))

    # Start receiver thread early to show banner promptly
    s.settimeout(None)
    t = threading.Thread(target=recv_loop, args=(s,), daemon=True)
    t.start()

    if args.command:
        s.sendall((args.command + "\r\n").encode())
        if args.no_interactive:
            # Short grace period to flush output then exit
            time.sleep(args.timeout)
            s.close()
            return

    # Interactive mode: raw keystrokes if TTY and not --line-mode, else line mode
    is_tty = sys.stdin.isatty()
    if is_tty and not args.line_mode:
        fd = sys.stdin.fileno()
        old = termios.tcgetattr(fd)
        try:
            tty.setraw(fd)
            while True:
                r, _, _ = select.select([fd], [], [])
                if fd in r:
                    ch = os.read(fd, 32)
                    if not ch:
                        break
                    # Handle exits in raw mode: Ctrl+C (0x03) or Ctrl+D (0x04)
                    if b"\x03" in ch or b"\x04" in ch:
                        # send remaining bytes (excluding exit ctrl codes), then exit
                        to_send = ch.replace(b"\x03", b"").replace(b"\x04", b"")
                        to_send = to_send.replace(b"\n", b"\r")
                        if to_send:
                            s.sendall(to_send)
                        break
                    # Map \n to CR for Enter
                    ch = ch.replace(b"\n", b"\r")
                    s.sendall(ch)
        except KeyboardInterrupt:
            pass
        finally:
            termios.tcsetattr(fd, termios.TCSADRAIN, old)
            s.close()
    else:
        try:
            for line in sys.stdin:
                s.sendall(line.rstrip("\n").encode() + b"\r\n")
        except KeyboardInterrupt:
            pass
        finally:
            s.close()

if __name__ == "__main__":
    main()
