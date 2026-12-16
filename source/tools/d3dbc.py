#!/usr/bin/env python3
"""Minimal Direct3D 9 shader bytecode (SM2/SM3) disassembler with constant table names."""
import struct, sys

OPS = {0:'nop',1:'mov',2:'add',3:'sub',4:'mad',5:'mul',6:'rcp',7:'rsq',8:'dp3',9:'dp4',10:'min',11:'max',12:'slt',13:'sge',
       14:'exp',15:'log',16:'lit',17:'dst',18:'lrp',19:'frc',20:'m4x4',21:'m4x3',22:'m3x4',23:'m3x3',24:'m3x2',25:'call',
       26:'callnz',27:'loop',28:'ret',29:'endloop',30:'label',31:'dcl',32:'pow',33:'crs',34:'sgn',35:'abs',36:'nrm',
       37:'sincos',38:'rep',39:'endrep',40:'if',41:'ifc',42:'else',43:'endif',44:'break',45:'breakc',46:'mova',47:'defb',
       48:'defi',0x40:'texcoord',0x41:'texkill',0x42:'texld',0x4e:'expp',0x4f:'logp',0x50:'cnd',0x51:'def',0x58:'cmp',
       0x59:'bem',0x5a:'dp2add',0x5b:'dsx',0x5c:'dsy',0x5d:'texldd',0x5e:'setp',0x5f:'texldl',0x60:'breakp'}
REG = {0:'r',1:'v',2:'c',3:'a',4:'oPos',5:'oD',6:'o',7:'i',8:'oC',9:'oDepth',10:'s',11:'c',12:'c',13:'c',14:'b',15:'aL',
       16:'h',17:'misc',18:'l',19:'p'}
CMP = {1:'gt',2:'eq',3:'ge',4:'lt',5:'ne',6:'le'}
USAGE = {0:'position',1:'blendweight',2:'blendindices',3:'normal',4:'psize',5:'texcoord',6:'tangent',7:'binormal',
         8:'tessfactor',9:'positiont',10:'color',11:'fog',12:'depth',13:'sample'}

def regtype(t): return ((t >> 28) & 7) | (((t >> 11) & 3) << 3)

def ctab(words):
    names = {}
    for i in range(1, len(words)):
        t = words[i]
        if t & 0xffff == 0xfffe and i + 1 < len(words) and words[i+1] == 0x42415443:
            n = t >> 16
            blob = struct.pack('<%dI' % (n-1), *words[i+2:i+1+n])
            cnt, info = struct.unpack_from('<II', blob, 12)
            for c in range(cnt):
                no, rs, ri, rc = struct.unpack_from('<IHHH', blob, info + c*20)
                name = blob[no:blob.index(b'\0', no)].decode('latin1')
                pre = 'bicx'[rs] if rs < 3 else 's'
                pre = {0:'b',1:'i',2:'c',3:'s'}[rs]
                for k in range(rc):
                    names[(pre, ri + k)] = name + ('' if rc == 1 else '[%d]' % k)
            break
    return names

def disasm(words, names):
    out = []
    ver = words[0]
    ps = (ver >> 16) == 0xffff
    out.append('%s_%d_%d' % ('ps' if ps else 'vs', (ver >> 8) & 0xff, ver & 0xff))
    i = 1; ind = 0
    def rname(t, n):
        rt = regtype(t)
        base = REG.get(rt, '?%d' % rt)
        num = t & 0x7ff
        if rt in (11,): num += 2048
        if rt in (12,): num += 4096
        if rt in (13,): num += 6144
        s = '%s%d' % (base, num)
        if rt == 17: s = ['vPos', 'vFace'][num] if num < 2 else s
        key = {2:'c',11:'c',12:'c',13:'c',14:'b',7:'i',10:'s'}.get(rt)
        if key and (key, num) in names: s += '{%s}' % names[(key, num)]
        return s
    def dst(t):
        s = rname(t, 0)
        m = (t >> 16) & 0xf
        if m != 0xf: s += '.' + ''.join('xyzw'[k] for k in range(4) if m >> k & 1)
        mod = (t >> 20) & 0xf
        pre = ('_sat' if mod & 1 else '') + ('_pp' if mod & 2 else '') + ('_centroid' if mod & 4 else '')
        return s, pre
    def src(t):
        s = rname(t, 0)
        sw = (t >> 16) & 0xff
        if sw != 0xe4:
            c = ''.join('xyzw'[(sw >> (2*k)) & 3] for k in range(4))
            if len(set(c)) == 1: c = c[0]
            s += '.' + c
        mod = (t >> 24) & 0xf
        if mod == 1: s = '-' + s
        elif mod == 11: s = 'abs(%s)' % s
        elif mod == 12: s = '-abs(%s)' % s
        elif mod == 13: s = '!' + s
        elif mod: s = '%s_m%d' % (s, mod)
        return s
    while i < len(words):
        t = words[i]
        if t == 0x0000ffff: break
        op = t & 0xffff
        if op == 0xfffe: i += 1 + (t >> 16); continue
        ln = (t >> 24) & 0xf
        args = words[i+1:i+1+ln]
        name = OPS.get(op, 'op%d' % op)
        ctl = (t >> 16) & 0xff
        if name in ('else', 'endif', 'endloop', 'endrep'): ind -= 1
        line = '  ' * max(ind, 0)
        if name == 'dcl':
            u = args[0]; d, pre = dst(args[1])
            if regtype(args[1]) == 10: line += 'dcl_%s %s' % (['?', '?', '2d', 'cube', 'volume'][(u >> 27) & 0xf], d)
            else: line += 'dcl_%s%d %s' % (USAGE.get(u & 0x1f, '?'), (u >> 16) & 0xf, d)
        elif name == 'def':
            d, _ = dst(args[0]); f = struct.unpack('<4f', struct.pack('<4I', *args[1:5]))
            line += 'def %s, %s' % (d, ', '.join('%g' % x for x in f))
        elif name == 'defi':
            d, _ = dst(args[0]); line += 'defi %s, %s' % (d, ', '.join(str(struct.unpack('<i', struct.pack('<I', x))[0]) for x in args[1:5]))
        elif name == 'defb':
            d, _ = dst(args[0]); line += 'defb %s, %d' % (d, args[1])
        else:
            nm = name
            if name in ('ifc', 'breakc', 'setp'): nm += '_' + CMP.get(ctl, str(ctl))
            if name == 'texld' and ctl: nm = {1: 'texldp', 2: 'texldb'}.get(ctl, nm)
            nodst = name in ('if', 'ifc', 'rep', 'loop', 'callnz', 'call', 'breakc', 'texkill', 'label', 'breakp')
            ops = []
            pre = ''
            for k, a in enumerate(args):
                if k == 0 and not nodst and ln: d, pre = dst(a); ops.append(d)
                else: ops.append(src(a))
            pred = ''
            line += pred + nm + pre + ' ' + ', '.join(ops)
        out.append(line)
        if name in ('if', 'ifc', 'loop', 'rep', 'else'): ind += 1
        i += 1 + ln
    return out

if __name__ == '__main__':
    data = open(sys.argv[1], 'rb').read()
    words = list(struct.unpack('<%dI' % (len(data)//4), data))
    names = ctab(words)
    for (k, r), n in sorted(names.items()): pass
    print('\n'.join(disasm(words, names)))
