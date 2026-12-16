#!/usr/bin/env python3
"""Runs the assembled Xtensa ChaCha20 kernel (fa_chacha_xtensa.S) on a small
instruction-set simulator and checks it against a ChaCha20 reference.

The kernel is assembled and linked at a fixed address by the toolchain; this
script reads the toolchain's disassembly (objdump -d) and the linked bytes
(objdump -s, for the literal the long-loop set-up loads) and executes the
instructions the kernel uses: the windowed entry/return of a leaf function,
32-bit loads and stores, ADD/ADDI/XOR/MOVI, SSAI/SRC, BEQZ/BNEZ, and the
zero-overhead LOOP with its LBEG/LEND/LCOUNT registers (including the
assembler's long-loop expansion). Any other instruction stops the run.

The simulator has no interrupts, so it checks the frame discipline that
interrupts rely on instead: the windowed ABI reserves the top SPILL_RESERVED
bytes of the frame for register-window spills (base save area of the caller's
caller and the function's extra save area), which an interrupt may overwrite
at any moment. Every load and store of the kernel must stay out of them; a
kernel that keeps a local there fails here even though its output is right.

usage: xtensa_kernel_sim.py <objdump -d output> <objdump -s output>
"""
import random
import re
import struct
import sys

M32 = 0xFFFFFFFF
SPILL_RESERVED = 48  # base save area 16 + extra save area of a call12 frame 32


def chacha_ref(st, nblocks, data):
    def rotl(v, n):
        return ((v << n) | (v >> (32 - n))) & M32

    def qr(x, a, b, c, d):
        x[a] = (x[a] + x[b]) & M32; x[d] = rotl(x[d] ^ x[a], 16)
        x[c] = (x[c] + x[d]) & M32; x[b] = rotl(x[b] ^ x[c], 12)
        x[a] = (x[a] + x[b]) & M32; x[d] = rotl(x[d] ^ x[a], 8)
        x[c] = (x[c] + x[d]) & M32; x[b] = rotl(x[b] ^ x[c], 7)

    st = list(st)
    out = bytearray()
    for blk in range(nblocks):
        x = list(st)
        for _ in range(10):
            qr(x, 0, 4, 8, 12); qr(x, 1, 5, 9, 13); qr(x, 2, 6, 10, 14); qr(x, 3, 7, 11, 15)
            qr(x, 0, 5, 10, 15); qr(x, 1, 6, 11, 12); qr(x, 2, 7, 8, 13); qr(x, 3, 4, 9, 14)
        ks = struct.pack("<16I", *[(x[i] + st[i]) & M32 for i in range(16)])
        chunk = data[64 * blk:64 * blk + 64]
        out += bytes(a ^ b for a, b in zip(chunk, ks))
        st[12] = (st[12] + 1) & M32
    return st, bytes(out)


def parse(dis_path, dump_path):
    insns = {}
    order = []
    rx = re.compile(r"^\s*([0-9a-f]+):\s+([0-9a-f]+)\s+(\S+)\s*(.*)$")
    for line in open(dis_path):
        m = rx.match(line)
        if not m:
            continue
        addr = int(m.group(1), 16)
        size = len(m.group(2)) // 2
        ops = [o.strip() for o in m.group(4).split(",")] if m.group(4) else []
        insns[addr] = (m.group(3), ops, size)
        order.append(addr)
    mem = {}
    rd = re.compile(r"^ ([0-9a-f]{8}) ((?:[0-9a-f]{2,8} ?){1,4})")
    for line in open(dump_path):
        m = rd.match(line)
        if not m:
            continue
        base = int(m.group(1), 16)
        hexs = m.group(2).replace(" ", "")
        for i in range(0, len(hexs), 2):
            mem[base + i // 2] = int(hexs[i:i + 2], 16)
    return insns, order, mem


class Cpu:
    def __init__(self, insns, mem):
        self.insns = insns
        self.mem = dict(mem)
        self.a = [0] * 16
        self.sar = 0
        self.lbeg = self.lend = self.lcount = 0
        self.steps = 0
        self.writable = None  # [(lo, hi)]: stores outside these fail the run
        self.reserved = None  # (lo, hi): loads or stores inside fail the run
        self.frame = 0        # frame size of the ENTRY instruction

    def r(self, name):
        assert name[0] == "a", name
        return self.a[int(name[1:])]

    def w(self, name, v):
        self.a[int(name[1:])] = v & M32

    def ld(self, addr):
        assert addr % 4 == 0, "unaligned load %x" % addr
        if self.reserved is not None:
            assert not (self.reserved[0] <= addr < self.reserved[1]), \
                "load from the window spill area at the top of the frame: %x" % addr
        return sum(self.mem.get(addr + i, 0) << (8 * i) for i in range(4))

    def st(self, addr, v):
        assert addr % 4 == 0, "unaligned store %x" % addr
        if self.reserved is not None:
            assert not (self.reserved[0] <= addr < self.reserved[1]), \
                "store into the window spill area at the top of the frame: %x" % addr
        if self.writable is not None:
            assert any(lo <= addr and addr + 4 <= hi for lo, hi in self.writable), \
                "store outside the frame, the output and the state: %x" % addr
        for i in range(4):
            self.mem[addr + i] = (v >> (8 * i)) & 0xFF

    def run(self, pc, args, sp):
        self.a[0] = 0xDEADBEEF  # return address
        self.a[1] = sp
        for i, v in enumerate(args):
            self.a[2 + i] = v
        while True:
            op, o, size = self.insns[pc]
            npc = pc + size
            self.steps += 1
            if op == "entry":
                self.frame = int(o[1], 0)
                assert self.frame % 16 == 0, "frame size %d not 16-byte aligned" % self.frame
                assert self.frame >= SPILL_RESERVED, "frame smaller than the spill area"
                self.w("a1", self.r("a1") - self.frame)
            elif op in ("retw", "retw.n"):
                assert self.a[0] == 0xDEADBEEF, "a0 not restored"
                return
            elif op in ("l32i", "l32i.n"):
                self.w(o[0], self.ld((self.r(o[1]) + int(o[2], 0)) & M32))
            elif op in ("s32i", "s32i.n"):
                self.st((self.r(o[1]) + int(o[2], 0)) & M32, self.r(o[0]))
            elif op == "l32r":
                self.w(o[0], self.ld(int(o[1].split()[0], 16)))
            elif op in ("add", "add.n"):
                self.w(o[0], self.r(o[1]) + self.r(o[2]))
            elif op in ("addi", "addi.n"):
                self.w(o[0], self.r(o[1]) + int(o[2], 0))
            elif op == "xor":
                self.w(o[0], self.r(o[1]) ^ self.r(o[2]))
            elif op in ("movi", "movi.n"):
                self.w(o[0], int(o[1], 0))
            elif op == "ssai":
                self.sar = int(o[0], 0)
            elif op == "src":
                self.w(o[0], ((self.r(o[1]) << 32) | self.r(o[2])) >> self.sar)
            elif op in ("beqz", "beqz.n", "bnez", "bnez.n"):
                z = self.r(o[0]) == 0
                if z == op.startswith("beqz"):
                    npc = int(o[1].split()[0], 16)
            elif op == "loop":
                self.lcount = (self.r(o[0]) - 1) & M32
                self.lbeg = npc
                self.lend = int(o[1].split()[0], 16)
            elif op == "rsr.lend":
                self.w(o[0], self.lend)
            elif op == "rsr.lcount":
                self.w(o[0], self.lcount)
            elif op == "wsr.lbeg":
                self.lbeg = self.r(o[0])
            elif op == "wsr.lend":
                self.lend = self.r(o[0])
            elif op in ("isync", "nop", "nop.n"):
                pass
            else:
                raise RuntimeError("unsupported instruction %s at %x" % (op, pc))
            if npc == self.lend and self.lcount != 0 and npc != 0:
                self.lcount -= 1
                npc = self.lbeg
            pc = npc


def main():
    insns, order, mem = parse(sys.argv[1], sys.argv[2])
    entry = next(a for a in order if insns[a][0] == "entry")
    rng = random.Random(1)
    fails = 0
    ST, IN, OUT, SP = 0x3FFB0000, 0x3FFB1000, 0x3FFB3000, 0x3FFBF000

    cases = []
    # RFC 8439 2.3.2
    key = list(struct.unpack("<8I", bytes(range(32))))
    nonce = list(struct.unpack("<3I", bytes([0, 0, 0, 9, 0, 0, 0, 0x4a, 0, 0, 0, 0])))
    cases.append(([0x61707865, 0x3320646E, 0x79622D32, 0x6B206574] + key + [1] + nonce, 1, bytes(64), False))
    for n in (1, 2, 3, 5, 8, 17):
        st = [rng.getrandbits(32) for _ in range(16)]
        if n == 3:
            st[12] = M32 - 1
        cases.append((st, n, bytes(rng.getrandbits(8) for _ in range(64 * n)), n % 2 == 0))
    cases.append((cases[1][0], 0, b"", False))
    # the guard's call (fa_chacha_guard.h): keystream into a zeroed buffer, in place
    for n in (1, 2):
        cases.append(([rng.getrandbits(32) for _ in range(16)], n, bytes(64 * n), True))

    expect_232 = bytes.fromhex(
        "10f1e7e4d13b5915500fdd1fa32071c4c7d1f4c733c068030422aa9ac3d46c4e"
        "d2826446079faa0914c2d705d98b02a2b5129cd1de164eb9cbd083e8a2503c4e")
    for idx, (st, n, data, inplace) in enumerate(cases):
        cpu = Cpu(insns, mem)
        frame = int(insns[entry][1][1], 0)
        for i, v in enumerate(st):
            cpu.st(ST + 4 * i, v)
        for i, b in enumerate(data):
            cpu.mem[IN + i] = b
        out = IN if inplace else OUT
        # the kernel may write the part of its frame below the spill area,
        # the output blocks and the counter word of the state, nothing else;
        # it may not touch the spill area at the top of its frame at all
        cpu.writable = [(SP - frame, SP - SPILL_RESERVED), (out, out + 64 * n), (ST + 48, ST + 52)]
        cpu.reserved = (SP - SPILL_RESERVED, SP)
        try:
            cpu.run(entry, [ST, out, IN, n], SP)
        except AssertionError as e:
            print("case %d: FAIL: %s" % (idx, e))
            fails += 1
            continue
        got = bytes(cpu.mem.get(out + i, 0) for i in range(64 * n))
        got_st = [cpu.ld(ST + 4 * i) for i in range(16)]
        ref_st, ref = chacha_ref(st, n, data)
        ok = got == ref and got_st == ref_st
        if idx == 0:
            ok = ok and got == expect_232
        # the slots that held state words (J, S8, S10, S12..S15) are wiped
        wiped = [cpu.mem.get(a, 0) for a in range(SP - frame, SP - frame + 88)]
        ok = ok and (n == 0 or not any(wiped))
        print("case %d: %d block(s)%s: %s (%d instructions)" %
              (idx, n, " in place" if inplace else "", "ok" if ok else "FAIL", cpu.steps))
        fails += not ok
    print("%d failure(s)" % fails)
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
