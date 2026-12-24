#!/usr/bin/env python3
# Copyright (C) 2026 gahingwoo <gahing@gahingwoo.com>
# SPDX-License-Identifier: GPL-2.0-only
"""Run the tessellator's machine code for a Mali G610 without a Mali.

    run-valhall.py DUMP

DUMP is what BIFROST_MESA_DEBUG=shaders,internal prints on the emulated G610,
with tests/gl/panfrost-print-constants.patch in Mesa. The three steps (count,
sum, write) run here instruction by instruction on patches of many levels, and
the triangles have to cover each patch exactly once.

llvmpipe runs the same steps, but compiled by LLVM: what Mesa's own compiler
does to them (spilled registers, for one) shows only here. A load or store
outside of every buffer stops the run, as a page fault does the GPU, and so
does a register that is read before the wait for its load.
"""
import copy
import re
import struct
import sys

M32 = 0xffffffff
TLS = 0x7f_4000_0000
POSITIONS = 0x7e_0000_0000
VIEWPORT = {(0, 0): 0x3f800000, (0, 1): 0, (1, 0): 0x3f800000, (1, 1): 0, (2, 0): 0}
STRIDE = 8192  # POLY_TES_PATCH_ID_STRIDE


class Fault(Exception):
    pass


def s32(v):
    return v - (1 << 32) if v & 0x80000000 else v


def f32(v):
    return struct.unpack('<f', struct.pack('<I', v))[0]


def b32(f):
    try:
        return struct.unpack('<I', struct.pack('<f', f))[0]
    except OverflowError:
        return 0x7f800000 if f > 0 else 0xff800000


def half(v):
    return b32(struct.unpack('<e', struct.pack('<H', v))[0])


class Memory:
    def __init__(self):
        self.buffers = []

    def add(self, address, size_or_data):
        data = bytearray(size_or_data)
        self.buffers.append((address, address + len(data), data))
        return data

    def find(self, address, size):
        for first, end, data in self.buffers:
            if first <= address and address + size <= end:
                return data, address - first
        raise Fault(f'access of {size} bytes at 0x{address:x}, outside of every buffer')

    def load(self, address, size):
        data, i = self.find(address, size)
        return data[i:i + size]

    def store(self, address, value):
        data, i = self.find(address, len(value))
        data[i:i + len(value)] = value


class Operand:
    """One source, read as 32 bits"""

    def __init__(self, text, constants):
        self.neg = self.abs = self.inv = False
        self.lanes = None
        m = re.fullmatch(r'\[r(\d+)\^?:r(\d+)\^?\]', text)
        if m:
            self.kind, self.value = 'pair', int(m[1])
            return
        m = re.fullmatch(r'u(\d+)', text)
        if m:
            i = int(m[1])
            self.kind = 'const64'
            self.value = constants[(i, 0)] | constants[(i, 1)] << 32
            return
        parts = text.replace('^', '').split('.')
        base, rest = parts[0], parts[1:]
        if base == 'thread_local_pointer':
            self.kind = 'const'
            self.value = TLS >> 32 if rest[0] == 'w1' else TLS & M32
            self.whole = TLS
            rest = rest[1:]
        elif re.fullmatch(r'r\d+', base):
            self.kind, self.value = 'reg', int(base[1:])
        elif re.fullmatch(r'u\d+', base):
            self.kind = 'const'
            word = int(base[1:]), int(rest[0][1:])
            # The viewport: x and y, each scale and offset, then the depth
            self.value = constants.get(word, VIEWPORT.get(word))
            if self.value is None:
                raise NotImplementedError(f'uniform {text}')
            rest = rest[1:]
        else:
            self.kind, self.value = 'const', int(base, 16)
        for x in rest:
            if x == 'neg':
                self.neg = True
            elif x == 'abs':
                self.abs = True
            elif x == 'not':
                self.inv = True
            elif re.fullmatch(r'[hb]\d+', x):
                self.lanes = x
            else:
                raise NotImplementedError(f'operand {text}')


# Comparisons and what the name of an operation says of its type
COMPARE = {
    'eq': lambda a, b: a == b, 'ne': lambda a, b: a != b, 'lt': lambda a, b: a < b,
    'le': lambda a, b: a <= b, 'gt': lambda a, b: a > b, 'ge': lambda a, b: a >= b,
}
FLOW = re.compile(r'slot(\d)|wait(\d*)|end|reconverge|return|force|unsigned')


class Shader:
    def __init__(self, name, lines, constants):
        self.name, self.code, self.patch_outputs = name, [], 0
        for text in lines:
            self.code.append(self.decode(text, constants))

    def decode(self, text, constants):
        head, _, tail = text.strip().partition(' ')
        parts = head.split('.')
        slot, wait, end, mods = None, (), False, []
        for x in parts[1:]:
            m = FLOW.fullmatch(x)
            if not m:
                mods.append(x)
            elif m[1]:
                slot = int(m[1])
            elif m[2] is not None:
                wait = tuple(int(c) for c in m[2])
            elif x == 'end':
                end = True
        args = [a.strip() for a in tail.split(',')] if tail else []
        imm, dest, staging, srcs = None, None, [], []
        for i, a in enumerate(args):
            if a.startswith('@'):
                staging.append([int(r[1:]) for r in a[1:].split(':')])
            elif a.startswith('#'):
                imm = int(a[1:], 16)
            elif re.match(r'(offset|shift|table|index):', a):
                imm = int(a.split(':')[1], 0)
            elif i == 0 and parts[0] not in ('BRANCHZ', 'NOP'):
                m = re.fullmatch(r'\[?r(\d+)(?::r\d+\])?', a)
                if not m:
                    raise NotImplementedError(text)
                dest = int(m[1])
            else:
                srcs.append(Operand(a, constants))
        op = getattr(type(self), 'op_' + parts[0], None)
        if not op:
            raise NotImplementedError(text)
        return op, mods, dest, staging, srcs, imm, slot, wait, end, text.strip()

    # ---- registers

    def reg(self, r):
        if r in self.pending:
            raise Fault(f'r{r} is read before its load is waited for')
        return self.r[r]

    def put(self, r, value):
        if r in self.pending:
            raise Fault(f'r{r} is written before its load is waited for')
        self.r[r] = value & M32

    def raw(self, o):
        v = self.reg(o.value) if o.kind == 'reg' else o.value
        return v

    def int32(self, o, signed=False):
        """A half or a byte is widened to the 32 bits"""
        v = self.raw(o)
        if o.lanes:
            n = int(o.lanes[1])
            if o.lanes[0] == 'h':
                v = v >> 16 * n & 0xffff
                if signed and v & 0x8000:
                    v |= 0xffff0000
            else:
                v = v >> 8 * n & 0xff
                if signed and v & 0x80:
                    v |= 0xffffff00
        return v ^ M32 if o.inv else v

    def float32(self, o):
        v = self.raw(o)
        if o.lanes:
            v = half(v >> 16 * int(o.lanes[1]) & 0xffff)
        v = f32(v)
        if o.abs:
            v = abs(v)
        return -v if o.neg else v

    def lanes(self, o, bits):
        """The value as a list of lanes"""
        v = self.raw(o)
        n = 32 // bits
        if o.lanes:
            pick = [int(c) for c in o.lanes[1:]]
            if len(set(pick)) == 1:
                pick = pick[:1] * n
            if len(pick) != n:
                raise NotImplementedError(o.lanes)
        else:
            pick = range(n)
        mask = (1 << bits) - 1
        out = [v >> bits * i & mask for i in pick]
        return [x ^ mask for x in out] if o.inv else out

    def wide(self, o):
        if o.kind == 'pair':
            return self.reg(o.value) | self.reg(o.value + 1) << 32
        if o.kind == 'const64':
            return o.value
        return o.whole if hasattr(o, 'whole') else self.int32(o)

    # ---- operations: (mods, dest, staging, srcs, imm, slot)

    def op_NOP(self, *_):
        pass

    def op_MOV(self, mods, d, st, s, imm, slot):
        self.put(d, self.int32(s[0]))

    def op_IADD_IMM(self, mods, d, st, s, imm, slot):
        assert mods == ['i32']
        self.put(d, self.int32(s[0]) + imm)

    def op_FADD_IMM(self, mods, d, st, s, imm, slot):
        self.put(d, b32(self.float32(s[0]) + f32(imm)))

    def add(self, mods, d, s, sign):
        t = mods[0]
        if t in ('s32', 'u32', 'i32'):
            v = self.int32(s[0], t == 's32') + sign * self.int32(s[1], t == 's32')
            if 'saturate' in mods:
                assert t == 'u32'
                v = min(max(v, 0), M32)
            self.put(d, v)
        elif t in ('v2u16', 'v2s16'):
            a, b = self.lanes(s[0], 16), self.lanes(s[1], 16)
            assert 'saturate' not in mods
            self.put(d, sum((x + sign * y & 0xffff) << 16 * i for i, (x, y) in enumerate(zip(a, b))))
        else:
            raise NotImplementedError(t)

    def op_IADD(self, mods, d, st, s, imm, slot):
        self.add(mods, d, s, 1)

    def op_ISUB(self, mods, d, st, s, imm, slot):
        self.add(mods, d, s, -1)

    def op_IMUL(self, mods, d, st, s, imm, slot):
        assert mods == ['i32']
        self.put(d, self.int32(s[0]) * self.int32(s[1]))

    def op_IABS(self, mods, d, st, s, imm, slot):
        assert mods == ['s32']
        self.put(d, abs(s32(self.int32(s[0], True))))

    def op_SHADDX(self, mods, d, st, s, imm, slot):
        assert mods == ['s64']
        a = self.wide(s[0])
        b = self.wide(s[1])
        if s[1].kind in ('reg', 'const') and b & 0x80000000 and not hasattr(s[1], 'whole'):
            b |= 0xffffffff00000000
        v = a + (b << imm)
        self.put(d, v)
        self.put(d + 1, v >> 32)

    def shift(self, mods, d, s, shift, combine):
        t = mods[0]
        if t == 'i32':
            v = combine(shift(self.int32(s[0]), self.int32(s[1]) & 31, 32) & M32, self.int32(s[2]))
        elif t in ('v4i8', 'v2i16'):
            bits = 8 if t == 'v4i8' else 16
            by = self.lanes(s[1], bits)
            v = 0
            for i, (a, c) in enumerate(zip(self.lanes(s[0], bits), self.lanes(s[2], bits))):
                x = shift(a, by[i] & bits - 1, bits)
                v |= (combine(x, c) & (1 << bits) - 1) << bits * i
        else:
            raise NotImplementedError(t)
        self.put(d, v)

    @staticmethod
    def left(a, n, bits):
        return a << n

    @staticmethod
    def right(a, n, bits):
        return a >> n

    @staticmethod
    def arithmetic(a, n, bits):
        return (a - (1 << bits) if a >> bits - 1 else a) >> n

    def op_LSHIFT_OR(self, mods, d, st, s, imm, slot):
        self.shift(mods, d, s, self.left, lambda a, b: a | b)

    def op_LSHIFT_AND(self, mods, d, st, s, imm, slot):
        self.shift(mods, d, s, self.left, lambda a, b: a & b)

    def op_LSHIFT_XOR(self, mods, d, st, s, imm, slot):
        self.shift(mods, d, s, self.left, lambda a, b: a ^ b)

    def op_RSHIFT_OR(self, mods, d, st, s, imm, slot):
        self.shift(mods, d, s, self.right, lambda a, b: a | b)

    def op_RSHIFT_AND(self, mods, d, st, s, imm, slot):
        self.shift(mods, d, s, self.right, lambda a, b: a & b)

    def op_RSHIFT_XOR(self, mods, d, st, s, imm, slot):
        self.shift(mods, d, s, self.right, lambda a, b: a ^ b)

    def op_ARSHIFT_OR(self, mods, d, st, s, imm, slot):
        self.shift(mods, d, s, self.arithmetic, lambda a, b: a | b)

    def compare(self, mods, d, s, combine):
        t, how, true = mods[0], COMPARE[mods[1]], mods[2]
        if t == 'f32':
            hit = how(self.float32(s[0]), self.float32(s[1]))
            v = {'m1': M32, 'i1': 1, 'f1': 0x3f800000}[true] if hit else 0
            v = combine(v, self.int32(s[2]))
        elif t in ('u32', 's32'):
            a, b = self.int32(s[0], t == 's32'), self.int32(s[1], t == 's32')
            if t == 's32':
                a, b = s32(a), s32(b)
            v = {'m1': M32, 'i1': 1}[true] if how(a, b) else 0
            v = combine(v, self.int32(s[2]))
        elif t in ('v4u8', 'v2u16'):
            bits = 8 if t == 'v4u8' else 16
            one = {'m1': (1 << bits) - 1, 'i1': 1}[true]
            v = 0
            for i, (a, b, c) in enumerate(zip(*(self.lanes(x, bits) for x in s))):
                v |= combine(one if how(a, b) else 0, c) << bits * i
        else:
            raise NotImplementedError(t)
        self.put(d, v)

    def op_ICMP_OR(self, mods, d, st, s, imm, slot):
        self.compare(mods, d, s, lambda a, b: a | b)

    def op_ICMP_AND(self, mods, d, st, s, imm, slot):
        self.compare(mods, d, s, lambda a, b: a & b)

    op_FCMP_OR, op_FCMP_AND = op_ICMP_OR, op_ICMP_AND

    def op_CSEL(self, mods, d, st, s, imm, slot):
        t, how = mods[0], COMPARE[mods[1]]
        if t == 'f32':
            a, b = self.float32(s[0]), self.float32(s[1])
        elif t in ('u32', 's32'):
            a, b = self.int32(s[0]), self.int32(s[1])
            if t == 's32':
                a, b = s32(a), s32(b)
        else:
            raise NotImplementedError(t)
        self.put(d, self.int32(s[2]) if how(a, b) else self.int32(s[3]))

    def op_CLZ(self, mods, d, st, s, imm, slot):
        assert mods == ['u32']
        self.put(d, 32 - self.int32(s[0]).bit_length())

    def op_POPCOUNT(self, mods, d, st, s, imm, slot):
        self.put(d, bin(self.int32(s[0])).count('1'))

    def op_MKVEC(self, mods, d, st, s, imm, slot):
        if mods == ['v2i16']:
            v = self.int32(s[0]) & 0xffff | (self.int32(s[1]) & 0xffff) << 16
        elif mods == ['v2i8']:
            v = self.int32(s[0]) & 0xff | (self.int32(s[1]) & 0xff) << 8 | (self.int32(s[2]) & 0xffff) << 16
        else:
            raise NotImplementedError(mods)
        self.put(d, v)

    def widen(self, d, s, signed):
        self.put(d, self.int32(s[0], signed))

    def op_U8_TO_U32(self, mods, d, st, s, imm, slot):
        self.widen(d, s, False)

    def op_S8_TO_S32(self, mods, d, st, s, imm, slot):
        self.widen(d, s, True)

    op_U16_TO_U32, op_S16_TO_S32 = op_U8_TO_U32, op_S8_TO_S32

    def op_S32_TO_F32(self, mods, d, st, s, imm, slot):
        self.put(d, b32(s32(self.int32(s[0]))))

    def op_U32_TO_F32(self, mods, d, st, s, imm, slot):
        self.put(d, b32(self.int32(s[0])))

    op_U16_TO_F32 = op_U32_TO_F32

    def to_int(self, d, s, low, high):
        v = self.float32(s[0])
        self.put(d, 0 if v != v else int(min(max(v, low), high)))

    def op_F32_TO_S32(self, mods, d, st, s, imm, slot):
        assert mods == ['rtz']
        self.to_int(d, s, -(1 << 31), (1 << 31) - 1)

    def op_F32_TO_U32(self, mods, d, st, s, imm, slot):
        assert mods == ['rtz']
        self.to_int(d, s, 0, M32)

    def op_FMA(self, mods, d, st, s, imm, slot):
        assert mods == ['f32']
        a, b, c = (self.float32(x) for x in s)
        self.put(d, b32(a * b + c))

    def op_FADD(self, mods, d, st, s, imm, slot):
        assert mods == ['f32']
        self.put(d, b32(self.float32(s[0]) + self.float32(s[1])))

    def pick(self, d, s, f):
        a, b = self.float32(s[0]), self.float32(s[1])
        self.put(d, b32(b if a != a else a if b != b else f(a, b)))

    def op_FMAX(self, mods, d, st, s, imm, slot):
        self.pick(d, s, max)

    def op_FMIN(self, mods, d, st, s, imm, slot):
        self.pick(d, s, min)

    def op_FRCP(self, mods, d, st, s, imm, slot):
        v = self.float32(s[0])
        self.put(d, b32(1 / v) if v else 0x7f800000)

    def op_FROUND(self, mods, d, st, s, imm, slot):
        assert mods == ['f32', 'rtp']
        v = self.float32(s[0])
        self.put(d, b32(float(-(-v // 1))))

    SIZE = {'i8': 1, 'i16': 2, 'i32': 4, 'i64': 8, 'i96': 12, 'i128': 16}

    def loaded(self, regs, data, slot):
        for i, r in enumerate(regs):
            self.put(r, int.from_bytes(data[4 * i:4 * i + 4], 'little'))
        for r in regs:
            self.pending[r] = slot

    def op_LOAD(self, mods, d, st, s, imm, slot):
        a = self.wide(s[0]) + imm
        n = self.SIZE[mods[0]]
        if TLS <= a < TLS + 0x10000 and a % 16 + n > 16:
            raise Fault('a load from the stack crosses 16 bytes')
        self.loaded(st[0], self.memory.load(a, n), slot)

    def op_STORE(self, mods, d, st, s, imm, slot):
        a = self.wide(s[0]) + imm
        n = self.SIZE[mods[0]]
        if TLS <= a < TLS + 0x10000 and a % 16 + n > 16:
            raise Fault('a store to the stack crosses 16 bytes')
        self.memory.store(a, b''.join(self.reg(r).to_bytes(4, 'little') for r in st[0])[:n])

    def op_LD_PKA(self, mods, d, st, s, imm, slot):
        offset, handle = self.int32(s[0]), self.int32(s[1])
        n = self.SIZE[mods[0]]
        if handle not in (UBO, UBO + 1):  # one further on in a vertex shader
            raise Fault(f'uniform buffer {handle}')
        self.loaded(st[0], self.ubo[offset:offset + n], slot)

    def op_ATOM_RETURN(self, mods, d, st, s, imm, slot):
        assert mods == ['i32', 'aadd']
        a = self.wide(s[0]) + imm
        old = self.memory.load(a, 4)
        self.memory.store(a, (int.from_bytes(old, 'little') + self.reg(st[1][0]) & M32).to_bytes(4, 'little'))
        self.loaded(st[0], old, slot)

    def op_ATOM1_RETURN(self, mods, d, st, s, imm, slot):
        raise NotImplementedError('ATOM1_RETURN')

    def op_LEA_BUF_IMM(self, mods, d, st, s, imm, slot):
        """The position of a vertex, by its number in the draw"""
        a = POSITIONS + 16 * self.int32(s[0])
        self.loaded(st[0], a.to_bytes(8, 'little'), slot)

    def op_BARRIER(self, *_):
        pass

    def run(self, memory, ubo, x):
        self.run_group(memory, ubo, (x, 0), 1)

    def run_group(self, memory, ubo, group, size):
        """A compute workgroup, each thread as far as the next barrier"""
        threads = []
        for i in range(size):
            t = copy.copy(self)
            threads.append(t.thread(memory, ubo, {55: i, 56: 0, 57: group[0], 58: group[1], 59: 0,
                                                  60: group[0] * size + i, 61: group[1], 62: 0}))
        while threads:
            threads = [t for t in threads if next(t, None)]

    def thread(self, memory, ubo, preloaded):
        self.memory, self.ubo = memory, ubo
        self.r = [0xbad00000 | i for i in range(64)]  # nothing starts as zero on a GPU
        for r, v in preloaded.items():
            self.r[r] = v
        self.pending = {}
        pc, steps = 0, 0
        while pc < len(self.code):
            if self.code[pc][0].__name__ == 'op_BARRIER':
                pc += 1
                yield True
                continue
            op, mods, d, st, s, imm, slot, wait, end, text = self.code[pc]
            steps += 1
            if steps > 4000000:
                raise Fault('it does not end')
            try:
                if op.__name__ == 'op_BRANCHZ':
                    taken = (self.int32(s[0]) == 0) == ('eq' in mods)
                    pc += imm + 1 if taken else 1
                else:
                    op(self, mods, d, st, s, imm, slot)
                    pc += 1
            except Fault as e:
                raise Fault(f'{self.name}, instruction {pc}: {text}: {e}') from None
            if wait:
                self.pending = {r: n for r, n in self.pending.items() if n not in wait}
            if end:
                break

    def op_BRANCHZ(self, *_):
        pass


UBO = 16
PARTITIONS = {'odd': 0, 'even': 1, 'equal': 2}


def pipeline(shaders, name, levels_of, partition):
    """A patch of the quad program 'name', from gl_VertexID to the positions of
    its triangles, with the machine code of every stage"""
    m = Memory()
    a = {n: 0x61_0000_0000 + (i << 32) for i, n in enumerate(
        ('vertices', 'vparams', 'tcs', 'counts', 'allocs', 'draw', 'index', 'coords', 'heap', 'params'))}
    out = m.add(a['vertices'], b'\xa5' * 64)
    m.add(a['vparams'], struct.pack('<QIII6IIQQ', 0, 0, 0, 4, 4, 1, 1, 4, 1, 1, 0, a['vertices'], 1))
    patch = m.add(a['tcs'], b'\xa5' * 4096)
    counts = m.add(a['counts'], 4)
    m.add(a['allocs'], 4)
    m.add(a['draw'], 20)
    index = m.add(a['index'], 4 * 24576)
    m.add(a['coords'], 8 * 24576)
    m.add(a['heap'], struct.pack('<QII', a['coords'], 0, M32))
    text = shaders[f'control {name}']
    constants = text.patch_outputs
    stride = 6 + 4 * constants + 16
    m.add(a['params'], struct.pack('<8QQ6f10I', a['heap'], a['coords'], a['allocs'], a['draw'], a['tcs'],
                                   a['counts'], a['index'], 0, 1, *[0.0] * 6, 4, 4, constants, 1, stride, 1,
                                   PARTITIONS[partition], 0, 0, 0))
    m.add(TLS, b'\xa5' * 4096)
    ubo = bytearray(4096)
    ubo[0:8], ubo[16:24] = struct.pack('<Q', a['vparams']), struct.pack('<Q', a['params'])
    for i in range(4):
        shaders[f'vertex {name}'].run(m, ubo, i)
    points = struct.unpack('<16f', out)
    points = [points[4 * i:4 * i + 2] for i in range(4)]
    if points != [(-0.5, -0.5), (0.5, -0.5), (-0.5, 0.5), (0.5, 0.5)]:
        raise Fault(f'the vertex shader made {points}')
    text.run_group(m, ubo, (0, 0), 4)
    levels = struct.unpack('<6f', patch[:24])
    if any(abs(x - y) > 1e-6 for x, y in zip(levels, levels_of)):
        raise Fault(f'the control shader made the levels {levels}')
    held = struct.unpack('<16f', patch[4 * (stride - 16):4 * stride])
    held = [held[4 * i:4 * i + 2] for i in range(4)]
    if held != points:
        raise Fault(f'the control shader made {held} of {points}')
    shaders['tessellator quads count'].run(m, ubo, 0)
    shaders['tess sum'].run(m, ubo, 0)
    shaders['tessellator quads write'].run(m, ubo, 0)
    n = struct.unpack('<I', counts)[0]
    made = m.add(POSITIONS, 16 * 8192)
    corners = []
    for k in struct.unpack(f'<{n}I', index[:4 * n]):
        t = copy.copy(shaders[f'evaluation {name}']).thread(m, ubo, {59: k, 60: k, 61: 0, 62: 0})
        for _ in t:
            pass
        corners.append(struct.unpack('<2f', made[16 * k:16 * k + 8]))
    return corners


def tessellate(shaders, domain, partition, levels):
    """Every patch of levels, as (points, indices)"""
    m = Memory()
    n = len(levels)
    worst = 64 * 64 * 6 * n
    a = {name: 0x51_0000_0000 + (i << 32) for i, name in enumerate(
        ('tcs', 'counts', 'allocs', 'draw', 'index', 'coords', 'heap', 'params'))}
    stride = 8
    m.add(a['tcs'], b''.join(struct.pack('<8f', *(list(l) + [0] * 8)[:8]) for l in levels))
    counts = m.add(a['counts'], 4 * n)
    allocs = m.add(a['allocs'], 4 * n)
    draw = m.add(a['draw'], 20)
    index = m.add(a['index'], 4 * worst)
    coords = m.add(a['coords'], 8 * worst)
    heap = m.add(a['heap'], struct.pack('<QII', a['coords'], 0, M32))
    m.add(a['params'], struct.pack('<8QQ6f10I', a['heap'], a['coords'], a['allocs'], a['draw'], a['tcs'],
                                   a['counts'], a['index'], 0, 0, *[0.0] * 6, 4, 4, 0, n, stride, n,
                                   PARTITIONS[partition], 0, 0, 0))
    m.add(TLS, b'\xa5' * 4096)
    ubo = bytearray(4096)
    ubo[16:24] = struct.pack('<Q', a['params'])
    for i in range(n):
        shaders[f'tessellator {domain} count'].run(m, ubo, i)
    shaders['tess sum'].run(m, ubo, 0)
    for i in range(n):
        shaders[f'tessellator {domain} write'].run(m, ubo, i)

    ends = struct.unpack(f'<{n}I', counts)
    starts = struct.unpack(f'<{n}I', allocs)
    if struct.unpack('<5I', draw)[:2] != (ends[-1], 1):
        raise Fault(f'the draw is {struct.unpack("<5I", draw)}, the sum {ends[-1]}')
    used = struct.unpack('<QII', heap)[1] // 8
    points = struct.unpack(f'<{used * 2}I', coords[:used * 8])
    out, first = [], 0
    for i, end in enumerate(ends):
        ids = struct.unpack(f'<{end - first}I', index[4 * first:4 * end])
        if any(k // STRIDE != i for k in ids):
            raise Fault(f'patch {i}: an index of another patch')
        last = min([s for s in starts if s > starts[i]] + [used]) - starts[i]
        if ids and max(ids) % STRIDE >= last:
            raise Fault(f'patch {i}: index {max(ids) % STRIDE} of {last} points')
        out.append([tuple(points[2 * (starts[i] + k % STRIDE) + c] / 65536 for c in (0, 1)) for k in ids])
        first = end
    return out


def check(corners, area, what):
    """Which winding is the caller's choice, but all have the same"""
    total, sides = 0.0, [0, 0]
    for i in range(0, len(corners), 3):
        (ax, ay), (bx, by), (cx, cy) = corners[i:i + 3]
        t = ((bx - ax) * (cy - ay) - (by - ay) * (cx - ax)) / 2
        total += t
        if abs(t) > 1e-7:
            sides[t < 0] += 1
    if all(sides):
        return f'{what}: {sides[0]} triangles are turned one way, {sides[1]} the other'
    if abs(abs(total) - area) > 1e-3:
        return f'{what}: the {len(corners) // 3} triangles have an area of {abs(total):.6g}, expected {area}'
    return None


def parse(path):
    text = open(path, errors='replace').read()
    shaders = {}
    for part in re.split(r'\n(?=shader: MESA_SHADER)', text):
        m = re.search(r'^name: (\S.*)$', part, re.M)
        if not m:
            continue
        name = m[1]
        if not name.startswith('tess'):
            # A program with an evaluation shader: its stages, the first of each
            stage = re.match(r'(?:.*\n)?shader: MESA_SHADER_(\w+)', part)
            before = re.search(r'^prev_stage: MESA_SHADER_(\w+)', part, re.M)
            after = re.search(r'^next_stage: MESA_SHADER_(\w+)', part, re.M)
            stage, before, after = (x[1] if x else '' for x in (stage, before, after))
            which = {('COMPUTE', '', 'TESS_CTRL'): 'vertex', ('COMPUTE', 'VERTEX', 'TESS_EVAL'): 'control',
                     ('VERTEX', 'TESS_CTRL', 'FRAGMENT'): 'evaluation'}.get((stage, before, after))
            if not which:
                continue
            name = f'{which} {name}'
        if name in shaders:
            continue
        lines = part.split('\n')
        last = max(i for i, l in enumerate(lines) if l.startswith('}'))
        code = [l for l in lines[last:] if re.match(r'   [A-Z]', l)]
        constants = {(int(u), int(w)): int(v, 16) for u, w, v in
                     re.findall(r'^constant u(\d+)\.w(\d) = 0x(\w+)$', part, re.M)}
        if not code:
            continue
        try:
            shaders[name] = Shader(name, code, constants)
        except (NotImplementedError, KeyError) as e:
            if name.startswith('tess'):
                raise
            shaders[name] = e  # a shader of a test that is not run here
    return shaders


QUADS = [(4, 4, 4, 4, 4, 4), (1, 1, 1, 1, 1, 1), (2.3, 5.7, 3.1, 7.9, 4.2, 6.6), (5, 3, 4, 7, 6, 2),
         (1, 1, 1, 1, 9, 3), (3, 1, 2, 1, 2, 9), (0, 1, 1, 1, 1, 1), (17.5, 64, 33, 1, 11, 12), (64,) * 6]
# gl40test.cpp: t_tess_cover() with a patch output, dump_all() without
PROGRAMS = [('uneven', (2.3, 5.7, 3.1, 7.9, 4.2, 6.6)), ('even', (4.0,) * 6)]
TRIANGLES = [(3, 3, 3, 0, 3, 0), (1, 1, 1, 0, 1, 0), (5, 5, 5, 0, 5, 0), (2.3, 5.7, 7.9, 0, 4.2, 0),
             (1, 1, 1, 0, 8, 0), (0, 1, 1, 0, 1, 0), (23.5, 23.5, 23.5, 0, 23.5, 0), (64, 64, 64, 0, 64, 0)]


def main():
    shaders = parse(sys.argv[1])
    bad = 0
    for domain, levels, area in (('quads', QUADS, 1.0), ('triangles', TRIANGLES, 0.5)):
        for step in ('count', 'write'):
            if f'tessellator {domain} {step}' not in shaders:
                sys.exit(f'{sys.argv[1]} has no "tessellator {domain} {step}": {sorted(shaders)}')
        for partition in PARTITIONS:
            what = f'{domain}, {partition}'
            try:
                patches = tessellate(shaders, domain, partition, levels)
                edges = 4 if domain == 'quads' else 3
                errors = [check(p, 0.0 if 0 in l[:edges] else area, f'{what}, levels {l}')
                          for p, l in zip(patches, levels)]
                errors = [e for e in errors if e]
            except Fault as e:
                errors = [f'{what}: {e}']
            print(f'{"FAIL" if errors else "PASS"} {what}: {len(levels)} patches')
            for e in errors:
                print('  ', e)
            bad += bool(errors)

    # Vertex to evaluation shader, for the programs of quads whose levels are known
    ran = 0
    for name, levels in PROGRAMS:
        wanted = [n for n in shaders if n.startswith('evaluation ')]
        for w in wanted:
            program = w.split(' ', 1)[1]
            stages = [shaders.get(f'{x} {program}') for x in ('vertex', 'control', 'evaluation')]
            if not all(isinstance(x, Shader) for x in stages):
                continue
            stages[1].patch_outputs = name == 'uneven'
            try:
                corners = pipeline(shaders, program, levels, 'equal')
            except Fault as e:
                if 'the levels' in str(e):
                    continue  # another program
                corners, error = [], str(e)
            else:
                error = check(corners, 1.0, 'the triangles')
            print(f'{"FAIL" if error else "PASS"} whole pipeline, {name} levels, {program}: {len(corners) // 3} triangles')
            if error:
                print('  ', error)
            bad += bool(error)
            ran += 1
            break
    if not ran:
        sys.exit('no program of quads was found in the dump')
    sys.exit(bad != 0)


if __name__ == '__main__':
    main()
