"""Forward a room's UDP traffic independently of the website event loop."""

import os
import select
import socket
import sys
import time

PING = b"MFPING"


def forward(sock: socket.socket, max_clients: int = 2) -> None:
    max_clients = max(2, min(4, int(max_clients)))
    clients: dict[tuple, bytes] = {}
    next_report = 0.0

    def send(packet: bytes, address: tuple) -> None:
        try:
            sock.sendto(packet, address)
        except OSError:
            # UDP delivery is best-effort. A full send queue must not delay
            # newer inputs or stop forwarding to the other client.
            pass

    while True:
        ready, _, _ = select.select([sock, sys.stdin], [], [])
        if sys.stdin in ready:
            return  # the parent closes the room or exits
        for _ in range(64):
            try:
                packet, address = sock.recvfrom(65535)
            except BlockingIOError:
                break
            if packet.startswith(PING) and len(packet) <= 64:
                # Launchers time this echo to show ping. A probe is neither
                # a client nor game traffic, so it never takes a seat.
                send(packet, address)
                continue
            if address not in clients:
                if len(clients) >= max_clients:
                    continue
                for previous in clients.values():
                    if previous:
                        send(previous, address)
                clients[address] = b""
            if len(packet) <= 4096:
                clients[address] = packet
            for other in clients:
                if other != address:
                    send(packet, other)
            now = time.monotonic()
            if now >= next_report:
                # Room expiry uses activity reports. Never wait for the
                # parent to consume them before forwarding more traffic.
                try:
                    os.write(sys.stdout.fileno(), b".")
                except BlockingIOError:
                    pass
                except BrokenPipeError:
                    return
                next_report = now + 10


if __name__ == "__main__":
    os.set_blocking(sys.stdout.fileno(), False)
    slots = int(sys.argv[2]) if len(sys.argv) > 2 else 2
    with socket.socket(fileno=int(sys.argv[1])) as inherited:
        inherited.setblocking(False)
        forward(inherited, slots)
