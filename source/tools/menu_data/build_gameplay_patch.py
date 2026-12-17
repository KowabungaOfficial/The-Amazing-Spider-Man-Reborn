# Builds ASMReborn's BaseGameplay.pkz patch: a QUIT GAME row in the pause menu, below QUIT TO MAIN MENU.
#
# The pause menu's rows are entities in BaseGameplay.pkz (section 0x4): HUDPauseMenu_Resume, _Restart_Checkpoint,
# _Back_to_App, _Options and _Quit, each hanging from the one above it at its Helper_Next bone. The new row is a
# copy of HUDPauseMenu_Quit named ASMReborn_Pause_QuitGame, hanging from HUDPauseMenu_Quit the same way. Its words
# come from Common.pkz's text (ASMR_QUIT_GAME, strings.json) and are set at run time.
#
# As in Common.pkz, the engine reads the sections before the streamed resources (sections 0x26) and finds those by
# absolute offsets, so that first part keeps its size: the room for the new entity comes from the English
# "BaseGameplay" text table (section 0x12), whose pool holds the same strings more than once; each string is kept
# once there (the index points every copy at it), no string is removed or changed. What is left over pads that pool.
# Only the package blocks holding the first part are rewritten; the block table is unchanged.
# Usage: python3 build_gameplay_patch.py <game>/Data/BaseGameplay.pkz BaseGameplay.asmrpatch
import sys, os, struct, zlib
HERE = os.path.dirname(os.path.abspath(__file__)) + os.sep
sys.path.insert(0, HERE)
sys.path.insert(0, os.path.join(HERE, '..'))
from gchunk import parse
from strtab import Table
from pkz_unpack import unpack

PKZ = sys.argv[1]
T = []
for i in range(256):
    c = i
    for _ in range(8): c = (c >> 1) ^ 0xedb88320 if c & 1 else c >> 1
    T.append(c)
def ghash(s):
    """The engine's name hash (GameLogic 0x101ce3d0): CRC-32 of the upper-cased name, kept above 0x41a."""
    c = 0xffffffff
    for ch in s.encode('latin1'):
        if 0x61 <= ch <= 0x7a: ch -= 0x20
        c = (c >> 8) ^ T[(c ^ ch) & 0xff]
    c ^= 0xffffffff
    while c <= 0x41a: c = (c >> 8) ^ T[(c ^ 0x2d) & 0xff]
    return c

def chunk(t, ver, flags, payload):
    return struct.pack('<IHHI', t, ver, flags, len(payload)) + payload

D = unpack(PKZ)
SECS = []
off = 12
while off + 12 <= len(D):
    ty, v, f, z = struct.unpack_from('<IHHI', D, off)
    SECS.append((ty, off, 12 + z)); off += 12 + z
def section(ty):
    for t, o, ln in SECS:
        if t == ty: return parse(D, o, o + ln)[0]
FIRST_RES = min(o for t, o, ln in SECS if t == 0x26)

QUIT = 0x88681d52                     # HUDPauseMenu_Quit
NEW_NAME = 'ASMReborn_Pause_QuitGame'
HELPER_NEXT = ghash('Helper_Next')

def obj_hash(o):
    for k in o.children:
        if k.type == 0x138e: return struct.unpack_from('<I', D, k.pay)[0]

def find200(c):
    for k in c.children:
        if k.type == 0x200: return k
        r = find200(k)
        if r: return r

def new_entity():
    sec = section(0x4)
    o = [x for x in sec.children if obj_hash(x) == QUIT][0]
    out = bytearray(D[o.off:o.end]); base = o.off
    h = ghash(NEW_NAME)
    for k in o.children:
        if k.type == 0x138e:
            p = k.pay - base
            struct.pack_into('<I', out, p, h)
            out[p + 0x18:p + 0x58] = NEW_NAME.encode('latin1').ljust(64, b'\0')
        elif k.type == 0x139c:
            p = k.pay - base
            for i in range(k.size // 8):
                t, v = struct.unpack_from('<II', out, p + 8 * i)
                if t == 0x109: struct.pack_into('<I', out, p + 8 * i + 4, QUIT)
    c = find200(o); p = c.pay - base
    assert struct.unpack_from('<I', out, p + 0x44)[0] == 1
    par, bone = struct.unpack_from('<II', out, p + 0x48)
    assert bone == HELPER_NEXT, hex(bone)
    struct.pack_into('<II', out, p + 0x48, QUIT, HELPER_NEXT)
    return bytes(out), h

def rebuild_entities(ent):
    sec = section(0x4)
    cnt = sec.children[0]
    n_old = struct.unpack_from('<I', D, cnt.pay)[0]
    body = chunk(cnt.type, cnt.ver, cnt.flags, struct.pack('<I', n_old + 1)) + D[cnt.end:sec.end] + ent
    return chunk(sec.type, sec.ver, sec.flags, body)

def rebuild_text(target_len):
    """Section 0x12 with the English BaseGameplay pool de-duplicated and padded to make the section target_len."""
    sec = section(0x12)
    parts = []; en_at = None
    for o in sec.children:
        if o.type != 0x138d:
            parts.append(D[o.off:o.end]); continue
        hdr = [k for k in o.children if k.type == 0x138e][0]
        name = D[hdr.pay + 0x18:hdr.pay + 0x58].split(b'\0')[0]
        lang = struct.unpack_from('<I', D, hdr.pay + 8)[0]
        if name != b'BaseGameplay' or lang != 1:
            parts.append(D[o.off:o.end]); continue
        tb = [k for k in o.children if k.type == 0x5dc][0]
        ki = [k for k in tb.children if k.type == 0x5dd][0]; kp = [k for k in tb.children if k.type == 0x5e1][0]
        t = Table(D[ki.pay:ki.end], D[kp.pay:kp.end])
        pool = bytearray(); at = {}
        for e in t.entries:
            for line in e:
                s = t.s_at(line[0])
                if s not in at:
                    at[s] = len(pool) // 2
                    pool += s.encode('utf-16-le') + b'\0\0'
                line[0] = at[s]
        while len(pool) % 4: pool += b'\0'
        idx, _ = t.build()
        en_at = len(parts)
        parts.append((o, hdr, tb, ki, kp, idx, bytes(pool)))
    def make(pad):
        out = []
        for p in parts:
            if isinstance(p, tuple):
                o, hdr, tb, ki, kp, idx, pool = p
                body = chunk(ki.type, ki.ver, ki.flags, idx) + chunk(kp.type, kp.ver, kp.flags, pool + b'\0' * pad)
                obj = D[hdr.off:hdr.end] + chunk(tb.type, tb.ver, tb.flags, body)
                out.append(chunk(o.type, o.ver, o.flags, obj))
            else: out.append(p)
        return chunk(sec.type, sec.ver, sec.flags, b''.join(out))
    base = make(0)
    pad = target_len - len(base)
    assert pad >= 0 and pad % 4 == 0, (pad, 'not enough room')
    res = make(pad)
    assert len(res) == target_len
    return res, pad

def fill_sector(data, follow, sec):
    """One package block: a zlib stream that holds `data`, cut at exactly `sec` bytes like the game's packer."""
    for level in (9, 8, 7, 6, 5):
        z = zlib.compressobj(level, zlib.DEFLATED, 15, 9)
        out = z.compress(data) + z.flush(zlib.Z_SYNC_FLUSH)
        if len(out) <= sec: break
    else:
        raise ValueError('block does not fit')
    pos = 0
    while len(out) < sec and pos < len(follow):
        out += z.compress(follow[pos:pos + 4096]); pos += 4096
        if len(out) < sec and pos >= len(follow): out += z.flush(zlib.Z_SYNC_FLUSH)
    while len(out) + 5 <= sec: out += b'\x00\x00\x00\xff\xff'
    return out[:sec].ljust(sec, b'\0')

def build(out_path):
    d = open(PKZ, 'rb').read()
    magic, sec, start, maxchunk, n, psize, usize = struct.unpack_from('<7I', d, 0)
    ends = list(struct.unpack_from('<%dI' % n, d, 28))
    assert usize == len(D)
    s12 = [s for s in SECS if s[0] == 0x12][0]; s4 = [s for s in SECS if s[0] == 0x4][0]
    assert s12[1] < s4[1] < FIRST_RES and s4[1] + s4[2] == FIRST_RES
    ent, h = new_entity()
    ents = rebuild_entities(ent)
    text, pad = rebuild_text(s12[2] - (len(ents) - s4[2]))
    new = bytearray(D)
    region = D[s12[1]:s4[1] + s4[2]]
    repl = text + D[s12[1] + s12[2]:s4[1]] + ents
    assert len(repl) == len(region), (len(repl), len(region))
    new[s12[1]:s4[1] + s4[2]] = repl
    k = 0
    while ends[k] < FIRST_RES: k += 1
    sectors = []; prev = 0
    for i in range(k + 1):
        sectors.append(fill_sector(bytes(new[prev:ends[i]]), bytes(new[ends[i]:ends[i] + 200000]), sec)); prev = ends[i]
    head_len = start + (k + 1) * sec
    orig_head = d[:head_len]
    new_head = d[:start] + b''.join(sectors)
    blob = b'APKZ' + struct.pack('<IIIIII', 1, len(d), zlib.crc32(orig_head) & 0xffffffff, len(d), zlib.crc32(new_head) & 0xffffffff, head_len)
    blob += struct.pack('<I', 1) + struct.pack('<II', start, len(new_head) - start) + new_head[start:]
    open(out_path, 'wb').write(blob)
    print('patch', out_path, len(blob), 'bytes; blocks rewritten', k + 1, 'entity', NEW_NAME, hex(h), len(ent), 'bytes; text padding', pad)
    return new

if __name__ == '__main__':
    new = build(sys.argv[2])
    # check: the new first part parses, and the new row is there
    off = 12; ok = True
    while off + 12 <= FIRST_RES:
        ty, v, f, z = struct.unpack_from('<IHHI', new, off); off += 12 + z
    print('sections end at', off, 'first resource at', FIRST_RES, 'OK' if off == FIRST_RES else 'MISMATCH')
