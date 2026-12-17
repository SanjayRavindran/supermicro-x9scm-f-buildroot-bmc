#!/usr/bin/env python3
import errno
import os
import select
import signal
import socket
import termios
import time
import tty

DEV = os.environ.get("UART_DEV", "/dev/ttyUSB0")
BAUD = termios.B115200
HOST = "127.0.0.1"
PORT = 4500
BASE_DIR = os.path.expanduser("~/x9scm-f")
LOG_PATH = os.path.join(BASE_DIR, "uart_capture.log")
AUTO_ESC_FLAG = os.path.join(BASE_DIR, "uart_auto_esc")
PID_PATH = os.path.join(BASE_DIR, "uart_bridge.pid")

running = True


def handle_sig(_signum, _frame):
    global running
    running = False


def configure_uart(fd):
    tty.setraw(fd)
    attrs = termios.tcgetattr(fd)
    attrs[0] &= ~(termios.IXON | termios.IXOFF | termios.IXANY | termios.ICRNL | termios.INLCR)
    attrs[1] &= ~termios.OPOST
    attrs[2] &= ~(termios.PARENB | termios.CSTOPB | termios.CSIZE | termios.CRTSCTS)
    attrs[2] |= (termios.CS8 | termios.CREAD | termios.CLOCAL)
    attrs[3] &= ~(termios.ICANON | termios.ECHO | termios.ECHOE | termios.ISIG)
    attrs[4] = BAUD
    attrs[5] = BAUD
    attrs[6][termios.VMIN] = 0
    attrs[6][termios.VTIME] = 0
    termios.tcsetattr(fd, termios.TCSANOW, attrs)


def open_uart(dev):
    fd = None
    try:
        fd = os.open(dev, os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK)
        configure_uart(fd)
        return fd
    except OSError:
        if fd is not None:
            try:
                os.close(fd)
            except OSError:
                pass
        return None


def broadcast(clients, logf, msg_bytes):
    logf.write(msg_bytes)
    logf.flush()
    dead = []
    for c in clients:
        try:
            c.sendall(msg_bytes)
        except OSError:
            dead.append(c)
    for c in dead:
        if c in clients:
            clients.remove(c)
        try:
            c.close()
        except OSError:
            pass


def main():
    signal.signal(signal.SIGTERM, handle_sig)
    signal.signal(signal.SIGINT, handle_sig)

    srv = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    srv.bind((HOST, PORT))
    srv.listen(8)
    srv.setblocking(False)

    logf = open(LOG_PATH, "ab", buffering=0)
    ts = time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime())
    logf.write(f"\n--- UART bridge ready on {DEV} @ 115200 8N1 ({ts}) ---\n".encode())
    logf.flush()

    with open(PID_PATH, "w") as pf:
        pf.write(f"{os.getpid()}\n")

    uart_fd = open_uart(DEV)
    last_open_attempt = time.monotonic()
    clients = []
    ring = bytearray()
    last_esc = 0.0

    def disconnect_uart():
        nonlocal uart_fd, last_open_attempt
        if uart_fd is not None:
            try:
                os.close(uart_fd)
            except OSError:
                pass
            uart_fd = None
        last_open_attempt = time.monotonic()
        ring.clear()
        broadcast(clients, logf, f"\r\n[bridge: UART disconnected, waiting for {DEV}...]\r\n".encode())

    try:
        while running:
            if uart_fd is None:
                now = time.monotonic()
                if now - last_open_attempt >= 0.5:
                    last_open_attempt = now
                    uart_fd = open_uart(DEV)
                    if uart_fd is not None:
                        ring.clear()
                        broadcast(clients, logf, f"\r\n[bridge: UART connected on {DEV}]\r\n".encode())

            rlist = ([uart_fd] if uart_fd is not None else []) + [srv] + clients
            try:
                readable, _, _ = select.select(rlist, [], [], 0.25)
            except InterruptedError:
                continue
            except OSError:
                if uart_fd is not None:
                    disconnect_uart()
                continue

            for src in readable:
                if src == srv:
                    try:
                        conn, _ = srv.accept()
                        conn.setblocking(False)
                        clients.append(conn)
                    except OSError:
                        pass
                elif uart_fd is not None and src == uart_fd:
                    try:
                        data = os.read(uart_fd, 4096)
                    except OSError as e:
                        if e.errno in (errno.EAGAIN, errno.EWOULDBLOCK):
                            continue
                        disconnect_uart()
                        continue
                    if not data:
                        disconnect_uart()
                        continue

                    broadcast(clients, logf, data)

                    ring.extend(data)
                    if len(ring) > 128:
                        del ring[:-128]
                    if b"Press ESC" in ring and os.path.exists(AUTO_ESC_FLAG):
                        now = time.monotonic()
                        if now - last_esc > 2.0 and uart_fd is not None:
                            try:
                                os.write(uart_fd, b"\x1b\x1b\x1b")
                                last_esc = now
                                ring.clear()
                                logf.write(b"\n[bridge: sent auto-ESC]\n")
                                logf.flush()
                            except OSError as e:
                                if e.errno not in (errno.EAGAIN, errno.EWOULDBLOCK):
                                    disconnect_uart()
                else:
                    if src not in clients:
                        continue
                    try:
                        tx = src.recv(4096)
                    except OSError as e:
                        if e.errno in (errno.EAGAIN, errno.EWOULDBLOCK):
                            continue
                        tx = b""
                    if not tx:
                        if src in clients:
                            clients.remove(src)
                        try:
                            src.close()
                        except OSError:
                            pass
                    elif uart_fd is not None:
                        off = 0
                        while off < len(tx) and uart_fd is not None:
                            try:
                                off += os.write(uart_fd, tx[off:])
                            except OSError as e:
                                if e.errno in (errno.EAGAIN, errno.EWOULDBLOCK):
                                    time.sleep(0.005)
                                    continue
                                disconnect_uart()
                                break
    finally:
        for c in clients:
            try:
                c.close()
            except OSError:
                pass
        try:
            srv.close()
        except OSError:
            pass
        if uart_fd is not None:
            try:
                os.close(uart_fd)
            except OSError:
                pass
        logf.close()


if __name__ == "__main__":
    main()