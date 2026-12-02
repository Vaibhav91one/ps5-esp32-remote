#!/usr/bin/env python3
"""Print the Bluetooth address of a DualSense plugged in by USB.

Works on macOS, Linux and Windows, and does not pair the controller with your computer.
  uv run --with hidapi tools/dualsense_mac.py
  (or: pip install hidapi && python3 tools/dualsense_mac.py)
"""
import sys
import hid  # pip package "hidapi"

SONY = 0x054C
DEVICES = {0x0CE6: "DualSense", 0x0DF2: "DualSense Edge"}

found = [d for d in hid.enumerate(SONY, 0) if d["product_id"] in DEVICES]
if not found:
    sys.exit("No DualSense found. Plug it in with a USB data cable (not a charge-only cable).")

for info in found:
    dev = hid.device()
    dev.open_path(info["path"])
    data = dev.get_feature_report(0x09, 20)  # pairing info report: bytes 1..6 = address, little-endian
    dev.close()
    mac = ":".join(f"{b:02X}" for b in reversed(data[1:7]))
    print(f"{DEVICES[info['product_id']]}: {mac}")
