#!/usr/bin/env python3
"""Unified installer/uninstaller for the ESP32 universal remote.

Handles both the Windows PC agent and the OpenWrt router CGI scripts.
Install or remove, interactively, from one executable.
"""
import getpass
import os
import shutil
import socket
import subprocess
import sys
import winreg

try:
    import paramiko
except Exception as e:
    paramiko = None
    _PARAMIKO_ERR = e

BASE = sys._MEIPASS if getattr(sys, "frozen", False) else os.path.dirname(os.path.abspath(__file__))


def res(name):
    return os.path.join(BASE, name)


def ask(prompt, default=""):
    val = input("%s [%s]: " % (prompt, default)).strip()
    return val if val else default


def pc_install_dir():
    return os.path.join(os.environ.get("LOCALAPPDATA", os.path.expanduser("~")), "ESP32RemoteAgent")


def kill_pc_agent():
    try:
        subprocess.run(["taskkill", "/F", "/IM", "python.exe", "/FI", "WINDOWTITLE eq pc_agent*"],
                       capture_output=True, text=True)
    except Exception:
        pass
    # kill by command line match
    try:
        ps = ("Get-CimInstance Win32_Process -Filter \"Name='python.exe' or Name='pythonw.exe'\" | "
              "Where-Object { $_.CommandLine -like '*pc_agent.py*' } | "
              "ForEach-Object { Stop-Process -Id $_.ProcessId -Force }")
        subprocess.run(["powershell", "-NoProfile", "-NonInteractive", "-Command", ps],
                       capture_output=True, text=True, timeout=15)
    except Exception:
        pass


def pc_install():
    d = ask("PC install folder", pc_install_dir())
    os.makedirs(d, exist_ok=True)
    for name in ("pc_agent.py", "pc_notify.py"):
        src = res(name)
        dst = os.path.join(d, name)
        if os.path.exists(src):
            shutil.copyfile(src, dst)
            print("Copied", name, "->", dst)
        else:
            print("WARNING: bundled", name, "not found")
    # register autostart
    agent = os.path.join(d, "pc_agent.py")
    python = shutil.which("pythonw") or shutil.which("python") or "python"
    cmd = '"%s" "%s"' % (python, agent)
    try:
        key = winreg.OpenKey(winreg.HKEY_CURRENT_USER,
                             r"Software\Microsoft\Windows\CurrentVersion\Run", 0, winreg.KEY_SET_VALUE)
        winreg.SetValueEx(key, "ESP32RemoteAgent", 0, winreg.REG_SZ, cmd)
        winreg.CloseKey(key)
        print("Autostart registered:", cmd)
    except Exception as e:
        print("Autostart register failed:", e)
    # install winrt packages (optional)
    if ask("Install winrt notification packages now? (y/n)", "y").lower().startswith("y"):
        try:
            subprocess.run([python, "-m", "pip", "install", "winrt-Windows.UI.Notifications",
                            "winrt-Windows.UI.Notifications.Management",
                            "winrt-Windows.ApplicationModel"], check=False)
        except Exception as e:
            print("pip install failed:", e)
    if ask("Start the agent now? (y/n)", "y").lower().startswith("y"):
        try:
            subprocess.Popen([python, agent], creationflags=0x00000008)  # DETACHED_PROCESS
            print("Agent started.")
        except Exception as e:
            print("Start failed:", e)
    print("PC install done. Folder:", d)


def pc_remove():
    kill_pc_agent()
    try:
        key = winreg.OpenKey(winreg.HKEY_CURRENT_USER,
                             r"Software\Microsoft\Windows\CurrentVersion\Run", 0, winreg.KEY_SET_VALUE)
        try:
            winreg.DeleteValue(key, "ESP32RemoteAgent")
            print("Autostart entry removed.")
        except FileNotFoundError:
            print("Autostart entry not found.")
        winreg.CloseKey(key)
    except Exception as e:
        print("Registry error:", e)
    d = pc_install_dir()
    if os.path.isdir(d) and ask("Delete PC agent folder %s? (y/n)" % d, "y").lower().startswith("y"):
        try:
            shutil.rmtree(d)
            print("Folder deleted.")
        except Exception as e:
            print("Delete failed:", e)
    print("PC remove done.")


STATUS_SCRIPT = None
ACTION_SCRIPT = None


def load_router_scripts():
    global STATUS_SCRIPT, ACTION_SCRIPT
    # Prefer bundled router/ dir, fallback to embedded? We'll read from resources.
    sp = res(os.path.join("router", "status.sh"))
    ap = res(os.path.join("router", "action.sh"))
    if os.path.exists(sp):
        with open(sp, "r", encoding="utf-8") as f:
            STATUS_SCRIPT = f.read()
    if os.path.exists(ap):
        with open(ap, "r", encoding="utf-8") as f:
            ACTION_SCRIPT = f.read()


def router_connect():
    if paramiko is None:
        raise RuntimeError("paramiko not available: %s" % _PARAMIKO_ERR)
    router = ask("Router IP", "192.168.1.1")
    user = ask("SSH user", "root")
    password = getpass.getpass("SSH password: ")
    print("Connecting to %s@%s ..." % (user, router))
    client = paramiko.SSHClient()
    client.set_missing_host_key_policy(paramiko.AutoAddPolicy())
    client.connect(router, username=user, password=password, timeout=15)
    return client


def router_install():
    load_router_scripts()
    if STATUS_SCRIPT is None or ACTION_SCRIPT is None:
        print("ERROR: router scripts not found in bundle.")
        return
    client = router_connect()
    sftp = None
    try:
        sftp = client.open_sftp()
    except Exception:
        sftp = None
    for name, content in (("status.sh", STATUS_SCRIPT), ("action.sh", ACTION_SCRIPT)):
        remote = "/www/cgi-bin/%s" % name
        if sftp:
            with sftp.open(remote, "w") as f:
                f.write(content)
        else:
            stdin, stdout, stderr = client.exec_command("cat > %s" % remote)
            stdin.write(content)
            stdin.close()
            stdout.read()
        print("Uploaded", name)
    if sftp:
        sftp.close()
    stdin, stdout, stderr = client.exec_command("chmod +x /www/cgi-bin/status.sh /www/cgi-bin/action.sh")
    stdout.read()
    err = stderr.read().decode(errors="replace")
    if err.strip():
        print("chmod warning:", err.strip())
    stdin, stdout, stderr = client.exec_command("ls -l /www/cgi-bin/status.sh /www/cgi-bin/action.sh")
    print(stdout.read().decode(errors="replace").strip())
    client.close()
    print("Router install done.")


def router_remove():
    client = router_connect()
    for name in ("status.sh", "action.sh"):
        stdin, stdout, stderr = client.exec_command("rm -f /www/cgi-bin/%s" % name)
        stdout.read()
        err = stderr.read().decode(errors="replace").strip()
        if err:
            print("warning removing %s: %s" % (name, err))
        else:
            print("Removed", name)
    stdin, stdout, stderr = client.exec_command("rm -f /tmp/status_speed.prev")
    stdout.read()
    print("Removed speed state file")
    client.close()
    print("Router remove done.")


def main():
    while True:
        print()
        print("=== ESP32 Remote: install / remove ===")
        print("1) Install all (PC + router)")
        print("2) Install PC only")
        print("3) Install router only")
        print("4) Remove all (PC + router)")
        print("5) Remove PC only")
        print("6) Remove router only")
        print("0) Exit")
        choice = ask("Choice", "0")
        try:
            if choice == "1":
                pc_install(); router_install()
            elif choice == "2":
                pc_install()
            elif choice == "3":
                router_install()
            elif choice == "4":
                pc_remove(); router_remove()
            elif choice == "5":
                pc_remove()
            elif choice == "6":
                router_remove()
            elif choice == "0":
                break
            else:
                print("Unknown choice.")
        except Exception as e:
            print("ERROR:", e)


if __name__ == "__main__":
    try:
        main()
    except KeyboardInterrupt:
        pass
    except Exception as e:
        print("FATAL:", e)
        sys.exit(1)
    input("Press Enter to exit...")
