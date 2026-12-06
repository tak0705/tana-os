#!/usr/bin/env python3
"""tana-OS shell test: drive the serial console over unix sockets."""
import os
import socket
import subprocess
import sys
import time

os.chdir("/home/takna/my-os")
for f in ("build/ser.sock", "build/mon.sock"):
    try:
        os.unlink(f)
    except FileNotFoundError:
        pass

q = subprocess.Popen([
    "qemu-system-aarch64", "-M", "raspi3b",
    "-kernel", "build/kernel8.img",
    "-display", "none",
    "-serial", "unix:build/ser.sock,server,nowait",
    "-monitor", "unix:build/mon.sock,server,nowait",
    "-drive", "file=build/sd.img,format=raw,if=sd",
])
time.sleep(1.5)

ser = socket.socket(socket.AF_UNIX)
ser.connect("build/ser.sock")
ser.settimeout(0.4)
buf = b""


def drain(sec):
    global buf
    end = time.time() + sec
    while time.time() < end:
        try:
            d = ser.recv(4096)
            if d:
                buf += d
        except socket.timeout:
            pass


def send(s):
    ser.sendall(s.encode())


drain(5)               # boot log + prompt
send("help\r")
drain(1.5)
send("temp\r")
drain(1.5)
send("tick\r")
drain(1.0)
send("seed\r")
drain(1.0)
send("cores\r")
drain(1.0)
send("mem\r")
drain(1.0)
send("tasks\r")
drain(2.0)
send("tasks\r")
drain(1.0)
send("memtest\r")
drain(1.5)
send("mem\r")
drain(1.0)
send("peek 0\r")
drain(1.5)
send("peek 2048\r")
drain(1.5)
send("ls\r")
drain(1.5)
send("cat HELLO.TXT\r")
drain(1.5)
send("boots\r")
drain(1.0)
send("cat BOOTCNT.TXT\r")
drain(1.0)
send("run RUN.ELF\r")
drain(1.5)
send("irq\r")
drain(1.0)
send("bogus\r")
drain(1.5)

mon = socket.socket(socket.AF_UNIX)
mon.connect("build/mon.sock")
mon.settimeout(2)
try:
    mon.recv(4096)
except socket.timeout:
    pass
mon.sendall(b"screendump build/shell.ppm\n")
time.sleep(1.2)

send("panic\r")
drain(2.5)
mon.sendall(b"screendump build/shell-panic.ppm\n")
time.sleep(1.2)
mon.sendall(b"quit\n")
try:
    q.wait(timeout=10)
except subprocess.TimeoutExpired:
    q.kill()

sys.stdout.write(buf.decode(errors="replace"))
print("\n[test done]")
