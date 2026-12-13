#!/usr/bin/env python3
"""Reads a PS Vita crash dump of the game (ux0:data/psp2core-*-eboot.bin.psp2dmp): each thread's stop reason, where it
was, and the return addresses on its stack, as functions and lines of the build that crashed.

    curl -o crash.psp2dmp "ftp://$VITA_IP:1337/ux0:/data/psp2core-....psp2dmp"
    tools/vita_dump.py crash.psp2dmp [--elf out/vita/kf4]

The ELF must be the build that crashed (out/vita/kf4, not stripped). The stack is scanned for words that point into the
program's code, so a caller listed may be left from an earlier call. docs/port/VITA.md, "Crash dumps".
"""
import argparse
import gzip
import os
import struct
import subprocess

STOPS = {0x30002: "undefined instruction", 0x30003: "prefetch abort", 0x30004: "data abort", 0x60080: "division by zero"}
LINK_BASE = 0x81000000  # where the linker puts the code; the Vita loads the module elsewhere


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("dump")
    ap.add_argument("--elf", default=os.path.join(os.path.dirname(__file__), "..", "out", "vita", "kf4"))
    ap.add_argument("--callers", type=int, default=16, help="return addresses listed for a stopped thread")
    args = ap.parse_args()

    data = open(args.dump, "rb").read()
    if data[:2] == b"\x1f\x8b":
        data = gzip.decompress(data)
    phoff = struct.unpack_from("<I", data, 0x1C)[0]
    phentsize, phnum = struct.unpack_from("<HH", data, 0x2A)
    notes, loads = {}, []
    for i in range(phnum):
        p_type, offset, vaddr, _, filesz = struct.unpack_from("<5I", data, phoff + i * phentsize)
        if p_type == 1:
            loads.append((vaddr, filesz, offset))
        elif p_type == 4:
            at = offset
            while at < offset + filesz:
                namesz, descsz, _ = struct.unpack_from("<3I", data, at)
                at += 12
                name = data[at:at + namesz].rstrip(b"\0").decode()
                at += (namesz + 3) & ~3
                notes[name] = data[at:at + descsz]
                at += (descsz + 3) & ~3

    # the game's module: where its code was loaded
    modules = notes["MODULE_INFO"]
    at = modules.find(b"kf4\0")
    if at < 0:
        raise SystemExit("the dump has no module named kf4: not the game's")
    words = struct.unpack_from("<14I", modules, (at + 28 + 3) & ~3)
    text, text_size = words[6], words[7]

    def memory(address, size):
        for vaddr, filesz, offset in loads:
            if vaddr <= address and address + size <= vaddr + filesz:
                return data[offset + address - vaddr:offset + address - vaddr + size]
        return None

    def where(address):
        if not text <= address < text + text_size:
            return ""
        out = subprocess.run(["arm-vita-eabi-addr2line", "-f", "-C", "-e", args.elf, hex((address & ~1) - text + LINK_BASE)],
                             capture_output=True, text=True).stdout.split("\n")
        return "%s (%s)" % (out[0], out[1].split("/")[-1]) if len(out) > 1 else ""

    info = notes["THREAD_INFO"]
    count = struct.unpack_from("<I", info, 4)[0]
    size = (len(info) - 8) // count
    threads = {}
    for i in range(count):
        entry = info[8 + i * size:8 + (i + 1) * size]
        fields = struct.unpack_from("<%dI" % ((size - 40) // 4), entry, 40)
        threads[struct.unpack_from("<I", entry, 4)[0]] = (entry[8:40].split(b"\0")[0].decode(errors="replace"), fields[19])

    regs = notes["THREAD_REG_INFO"]
    count = struct.unpack_from("<I", regs, 4)[0]
    size = (len(regs) - 8) // count
    print("the game's code at %08x" % text)
    for i in range(count):
        w = struct.unpack_from("<18I", regs, 8 + i * size)
        name, stop = threads.get(w[1], ("?", 0))
        if name.startswith("Sce"):
            continue
        print("%s: %s" % (name, "stopped: %s" % STOPS.get(stop, hex(stop)) if stop else "running"))
        print("  pc %08x %s" % (w[17], where(w[17])))
        print("  lr %08x %s" % (w[16], where(w[16])))
        print("  r0-r12 " + " ".join("%08x" % x for x in w[2:15]))
        stack = memory(w[15], 0x800) or memory(w[15], 0x200) or b""
        listed = 0
        for at in range(0, len(stack) - 3, 4):
            value = struct.unpack_from("<I", stack, at)[0]
            if value & 1 and where(value):
                print("  sp+%03x %08x %s" % (at, value, where(value)))
                listed += 1
                if listed >= (args.callers if stop else 4):
                    break


if __name__ == "__main__":
    main()
