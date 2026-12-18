#!/usr/bin/env python3
import getpass
import sys

import paramiko


def ask(prompt, default=""):
    val = input(f"{prompt} [{default}]: ").strip()
    return val if val else default


def main():
    print("=== Remove OpenWrt monitoring scripts ===")
    router = ask("Router IP", "192.168.1.1")
    user = ask("SSH user", "root")
    password = getpass.getpass("SSH password: ")

    print(f"Connecting to {user}@{router} ...")
    client = paramiko.SSHClient()
    client.set_missing_host_key_policy(paramiko.AutoAddPolicy())
    client.connect(router, username=user, password=password, timeout=15)

    for name in ("status.sh", "action.sh"):
        stdin, stdout, stderr = client.exec_command(f"rm -f /www/cgi-bin/{name}")
        stdout.read()
        err = stderr.read().decode(errors="replace").strip()
        if err:
            print(f"warning removing {name}: {err}")
        else:
            print(f"Removed {name}")

    stdin, stdout, stderr = client.exec_command("rm -f /tmp/status_speed.prev")
    stdout.read()
    print("Removed speed state file")

    client.close()
    print("Done.")


if __name__ == "__main__":
    try:
        main()
    except Exception as e:
        print("ERROR:", e)
        sys.exit(1)