#!/usr/bin/env python3
"""Send one notification from the Windows PC to the ESP32 display.

Usage:
  python pc_notify.py 192.168.1.50 "Telegram" "New message"
  python pc_notify.py 192.168.1.50 "Title" "Text" --src PC
"""
import argparse
import urllib.parse
import urllib.request


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("esp32")
    ap.add_argument("title")
    ap.add_argument("msg", nargs="?", default="")
    ap.add_argument("--src", default="PC")
    args = ap.parse_args()
    data = urllib.parse.urlencode(
        {"title": args.title, "msg": args.msg, "src": args.src}
    ).encode()
    req = urllib.request.Request("http://%s/notify" % args.esp32, data=data)
    with urllib.request.urlopen(req, timeout=5) as r:
        print(r.read().decode(errors="replace"))


if __name__ == "__main__":
    main()
