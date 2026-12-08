#!/usr/bin/env python3
"""A new board's one-time bring-up through the Sidecar's console, for
tools/boot.sh -sc --bringup (tools/boot_sidecar.sh).

It is the capture's reader while it works: everything the Sidecar prints is
passed through to stdout (boot_sidecar.sh's tee and cat_until), and the
commands' replies are read from that same stream. Then it execs `cat <port>`
with the port still open, so the capture goes on with nothing lost (and
cat_until can kill that cat as usual). Steps, each answered by the
Sidecar's console (sidecarApp.cpp's "flash"; mainFlasher.cpp):

  [--erase]   flash erase yes   all of main's flash (testing a "fresh" board)
  flash efuse                   main's flash-voltage eFuse: report
  flash efuse yes               only if it reports it NOT forced (permanent)
  flash main yes                main's bootloader, partition table, otadata,
                                app from the images -sc just staged; main
                                then boots into them

Main's board must be off the Atari (the Sidecar refuses while phi2/D0/D1
move). A failure prints "BRINGUP_FAILED: <why>" (boot_sidecar.sh stops on
it) and hands over to cat all the same.

Usage: tools/sidecar_bringup.py [--erase] <port>
"""
import os
import re
import select
import sys
import time

TIMEOUT_ERASE = 300   # ~1 min measured is a guess: the ROM erases 8 MB, then MD5s it
TIMEOUT_EFUSE = 90
TIMEOUT_FLASH = 300


class Console:
    def __init__(self, port):
        self.port = port
        self.fd = os.open(port, os.O_RDWR | os.O_NOCTTY)
        os.set_inheritable(self.fd, True)   # kept open across the exec of cat
        self.partial = b""
        self.lines = []   # complete lines since the last mark()

    def pump(self, seconds):
        """Read for up to `seconds`, passing everything through."""
        r, _, _ = select.select([self.fd], [], [], seconds)
        if not r:
            return
        data = os.read(self.fd, 4096)
        if not data:
            raise OSError("port closed")
        sys.stdout.buffer.write(data)
        sys.stdout.buffer.flush()
        self.partial += data
        *done, self.partial = self.partial.split(b"\n")
        self.lines += [l.decode(errors="replace").rstrip("\r") for l in done]

    def say(self, text):
        # Our own lines start on a line of their own: the Sidecar's output
        # may be mid-line.
        sys.stdout.buffer.write(("\n" + text + "\n").encode())
        sys.stdout.buffer.flush()

    def wait(self, pattern, seconds):
        """The first line from now on matching pattern, or None."""
        rx = re.compile(pattern)
        deadline = time.monotonic() + seconds
        while True:
            while self.lines:
                line = self.lines.pop(0)
                m = rx.search(line)
                if m:
                    return m
            left = deadline - time.monotonic()
            if left <= 0:
                return None
            self.pump(min(left, 0.5))

    def command(self, cmd, result_ere, seconds):
        """Send cmd (retried until the console echoes it: the first command
        after a boot can be eaten by startup garbage), then wait for its
        result line."""
        for attempt in range(15):
            self.lines.clear()
            os.write(self.fd, (cmd + "\n").encode())
            if self.wait(r"^Sidecar: command '" + re.escape(cmd) + "'", 2):
                break
            os.write(self.fd, b"\n")
        else:
            return None, []
        seen = []
        rx = re.compile(result_ere)
        deadline = time.monotonic() + seconds
        while True:
            while self.lines:
                line = self.lines.pop(0)
                seen.append(line)
                m = rx.search(line)
                if m:
                    return m, seen
            left = deadline - time.monotonic()
            if left <= 0:
                return None, seen
            self.pump(min(left, 0.5))

    def hand_over(self):
        """Become `cat <port>`; self.fd stays open (inherited), so the tty
        isn't closed and nothing in its input queue is dropped."""
        sys.stdout.flush()
        os.execvp("cat", ["cat", self.port])


# The Sidecar's start ends "Sidecar: ready; main released from reset" and
# then, on its main task, releases main's EN and 100 ms later sets main's IO0
# (GPIO9) back to an input: a flash command in that window loses its
# download-mode strap (IO0 let go early) and main's ROM never answers. So:
# that line, then a few seconds' quiet.
SETTLE_S = 3
READY_WAIT_S = 30


def settle(con):
    # Its ready line, or (printed before this reader started: the reset
    # right after -sc's flash) anything its app prints once running.
    if con.wait(r"^(Sidecar: ready; main released from reset|sampler: pin survey|i2slink: |Sidecar net: )",
                READY_WAIT_S):
        con.say(f"BRINGUP: the Sidecar is up; {SETTLE_S} s for it to settle")
    else:
        con.say(f"BRINGUP: no \"Sidecar: ready\" in {READY_WAIT_S} s (it was up already?); going on")
    deadline = time.monotonic() + SETTLE_S
    while time.monotonic() < deadline:
        con.pump(deadline - time.monotonic())


def step(con, cmd, result_ere, seconds):
    """A flash command; once more if main's ROM didn't answer (the
    download-mode entry lost to something else on EN/IO0)."""
    for attempt in range(2):
        m, seen = con.command(cmd, result_ere, seconds)
        if m and m.group(1) == "OK":
            return m, seen
        if attempt == 0 and any("no answer from the main board's ROM" in l for l in seen):
            con.say(f"BRINGUP: {cmd}: main's ROM didn't answer; once more")
            time.sleep(1)
            continue
        if attempt == 0 and any("refusing to" in l and "are active" in l for l in seen):
            # Main's own FAKE_CLOCK (a bench build flashed earlier: the link
            # sweep) moves phi2: held in reset, it stops; an Atari's doesn't,
            # and the check refuses again.
            con.say(f"BRINGUP: {cmd}: bus activity; holding main in reset and trying once more")
            con.command("flash hold", r"^Sidecar: flash hold: ", 10)
            time.sleep(0.5)
            continue
        return m, seen
    return m, seen


def bringup(con, erase):
    settle(con)
    if erase:
        con.say("BRINGUP: flash erase yes (all of main's flash, verified blank)")
        m, _ = step(con, "flash erase yes", r"^Sidecar: flash erase: (.*)", TIMEOUT_ERASE)
        if not m or m.group(1) != "OK":
            return "flash erase: " + (m.group(1) if m else "no result")

    con.say("BRINGUP: flash efuse (report)")
    m, seen = step(con, "flash efuse", r"^Sidecar: flash efuse: (.*)", TIMEOUT_EFUSE)
    if not m or m.group(1) != "OK":
        return "flash efuse: " + (m.group(1) if m else "no result")
    text = "\n".join(seen)
    if "already forced to 3.3 V: ok" in text:
        con.say("BRINGUP: main's flash voltage is already forced to 3.3 V: nothing to burn")
    elif "flash voltage NOT forced" in text:
        con.say("BRINGUP: flash efuse yes (VDD_SPI forced to 3.3 V: permanent)")
        m, seen = step(con, "flash efuse yes", r"^Sidecar: flash efuse: (.*)", TIMEOUT_EFUSE)
        if not m or m.group(1) != "OK":
            return "flash efuse yes: " + (m.group(1) if m else "no result")
        if not any("confirmed after a reset" in l for l in seen):
            return "flash efuse yes: not confirmed after a reset"
    else:
        return "flash efuse: neither burned nor burnable (see its report above)"

    con.say("BRINGUP: flash main yes (main's bootloader, partition table, otadata and app as staged)")
    m, _ = step(con, "flash main yes", r"^Sidecar: flash: (.*)", TIMEOUT_FLASH)
    if not m or m.group(1) != "OK":
        return "flash main: " + (m.group(1) if m else "no result")
    con.say("BRINGUP_DONE: main flashed; it boots now")
    return None


def main():
    args = sys.argv[1:]
    erase = "--erase" in args
    args = [a for a in args if a != "--erase"]
    if len(args) != 1:
        print(__doc__, file=sys.stderr)
        sys.exit(2)
    con = Console(args[0])
    try:
        why = bringup(con, erase)
    except OSError as e:
        why = f"console: {e}"
    if why:
        con.say("BRINGUP_FAILED: " + why)
    con.hand_over()


if __name__ == "__main__":
    main()
