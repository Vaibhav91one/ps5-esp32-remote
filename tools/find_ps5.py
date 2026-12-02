#!/usr/bin/env python3
"""Find PS5 consoles on your LAN (Remote Play discovery, UDP 9302). Needs no install.

Prints the PS5's IP, name and state: "200 Ok" = awake, "620 Server Standby" = rest mode.
A console that is fully off does not answer.  Run: python3 tools/find_ps5.py
"""
import socket, time

MSG = b"SRCH * HTTP/1.1\ndevice-discovery-protocol-version:00030010\n"
s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
s.setsockopt(socket.SOL_SOCKET, socket.SO_BROADCAST, 1)
s.settimeout(1.0)
s.bind(("", 0))
s.sendto(MSG, ("255.255.255.255", 9302))
seen, end = set(), time.time() + 4
while time.time() < end:
    try:
        data, (ip, _) = s.recvfrom(2048)
    except socket.timeout:
        continue
    if ip in seen:
        continue
    seen.add(ip)
    text = data.decode(errors="replace")
    state = "awake" if " 200" in text.split("\n")[0] else "rest mode" if " 620" in text.split("\n")[0] else "?"
    name = next((l.split(":", 1)[1] for l in text.split("\n") if l.startswith("host-name")), "?")
    print(f"{ip}  {name}  {state}")
if not seen:
    print("No PS5 answered. Is it on or in rest mode, and are you on the same network?")
