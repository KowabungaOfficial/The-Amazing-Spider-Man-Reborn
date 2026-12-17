# Builds ASMReborn's Common.pkz patch: the Settings screen's VIDEO, GRAPHICS and CONTROLLER tabs (titles, rows,
# words).
#
# The engine reads a package's sections from the start up to its streamed resources (sections 0x26), which
# are found by absolute offsets. So everything is done inside that first part without changing its size:
#  - text (section 0x12): each language's "Common" table gets the new strings; room comes from text that
#    only the console versions use (PlayStation Eye / Move calibration, Xbox 360 and PS3 storage messages,
#    Wii System Memory and Wii Remote messages);
#  - entities (section 0x4): the new objects: a row and options parts (copies of the game's IN-WORLD MARKERS
#    row) and three tab titles (copies of CONTROLS); the tab titles below GAME sit a little closer together
#    (tab_lift_z in rows.json) so the sixth clears the bottom of the main menu's frame;
#  - the space left over is kept as padding at the end of the English text pool, so every byte after the
#    entity section stays where it was.
# Only the package blocks that hold this first part are rewritten; the block table is unchanged.
# Usage: python3 build_patch.py <game>/Data/Common.pkz Common.asmrpatch
import sys, os, struct, zlib, json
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

def sections():
    off = 12; out = []
    while off + 12 <= len(D):
        ty, v, f, z = struct.unpack_from('<IHHI', D, off)
        out.append((ty, off, 12 + z)); off += 12 + z
    return out
SECS = sections()
def section(ty):
    for t, off, ln in SECS:
        if t == ty: return parse(D, off, off + ln)[0]
FIRST_RES = min(off for t, off, ln in SECS if t == 0x26)

def obj_hash(o):
    for k in o.children:
        if k.type == 0x138e: return struct.unpack_from('<I', D, k.pay)[0]

# ------------------------------------------------------------------ text
STRINGS = json.load(open(HERE + 'strings.json', encoding='utf-8'))
REMOVE = [int(x, 16) for x in json.load(open(HERE + 'remove_strings.json'))]
LANG_OF = {1: 'en', 2: 'fr', 0x10: 'de', 8: 'it', 0x20: 'ru', 4: 'es'}

def rebuild_text(pad_en):
    sec = section(0x12)
    out = []
    for o in sec.children:
        if o.type != 0x138d:
            out.append(D[o.off:o.end]); continue
        hdr = [k for k in o.children if k.type == 0x138e][0]
        name = D[hdr.pay + 0x18:hdr.pay + 0x58].split(b'\0')[0]
        lang = struct.unpack_from('<I', D, hdr.pay + 8)[0]
        if name != b'Common':
            out.append(D[o.off:o.end]); continue
        tb = [k for k in o.children if k.type == 0x5dc][0]
        ki = [k for k in tb.children if k.type == 0x5dd][0]; kp = [k for k in tb.children if k.type == 0x5e1][0]
        t = Table(D[ki.pay:ki.end], D[kp.pay:kp.end])
        # rebuild the pool from the strings kept (compact), then add ours
        keep = [(h, e) for h, e in zip(t.hashes, t.entries) if h not in REMOVE]
        pool = bytearray(); hashes = []; entries = []
        for h, e in keep:
            ne = []
            for off, t0, t1 in e:
                s = t.s_at(off)
                ne.append([len(pool) // 2, t0, t1]); pool += s.encode('utf-16-le') + b'\0\0'
            hashes.append(h); entries.append(ne)
        for key, tr in STRINGS.items():
            s = tr.get(LANG_OF[lang]) or tr['en']
            hashes.append(ghash(key)); entries.append([[len(pool) // 2, 0.0, -1.0]])
            pool += s.encode('utf-16-le') + b'\0\0'
        t.hashes, t.entries, t.pool = hashes, entries, bytes(pool)
        idx, pool = t.build()
        while len(pool) % 4: pool += b'\0'
        if lang == 1: pool += b'\0' * pad_en
        body = chunk(ki.type, ki.ver, ki.flags, idx) + chunk(kp.type, kp.ver, kp.flags, pool)
        obj = D[hdr.off:hdr.end] + chunk(tb.type, tb.ver, tb.flags, body)
        out.append(chunk(o.type, o.ver, o.flags, obj))
    return chunk(sec.type, sec.ver, sec.flags, b''.join(out))

# ------------------------------------------------------------------ entities
def find_ent(h):
    sec = section(0x4)
    for o in sec.children:
        if obj_hash(o) == h: return o
    raise KeyError(hex(h))

def find200(c):
    for k in c.children:
        if k.type == 0x200: return k
        r = find200(k)
        if r: return r

def entity_copy(src_hash, name, parent_hash, bone_hash, z=0.0, x=0.0):
    o = find_ent(src_hash)
    out = bytearray(D[o.off:o.end]); base = o.off
    new_hash = ghash(name)
    for k in o.children:
        if k.type == 0x138e:
            p = k.pay - base
            struct.pack_into('<I', out, p, new_hash)
            out[p + 0x18:p + 0x58] = name.encode('latin1').ljust(64, b'\0')
        elif k.type == 0x139c:
            p = k.pay - base
            for i in range(k.size // 8):
                t, v = struct.unpack_from('<II', out, p + 8 * i)
                if t == 0x109: struct.pack_into('<I', out, p + 8 * i + 4, parent_hash)
    c = find200(o); p = c.pay - base
    assert struct.unpack_from('<I', out, p + 0x44)[0] == 1
    struct.pack_into('<II', out, p + 0x48, parent_hash, bone_hash)
    struct.pack_into('<f', out, p + 4 + 4 * 12, x)       # local translation (4x4 matrix, row 3): x
    struct.pack_into('<f', out, p + 4 + 4 * 14, z)       # and z (up)
    return bytes(out), new_hash

CONF = json.load(open(HERE + 'rows.json'))
ROWS = CONF['rows']
def patch_matrix(rest, base, h, fn):
    c = find200(find_ent(h)); p = c.pay - base
    m = list(struct.unpack_from('<16f', rest, p + 4))
    fn(m)
    struct.pack_into('<16f', rest, p + 4, *m)

def rebuild_entities():
    sec = section(0x4)
    cnt = sec.children[0]
    n_old = struct.unpack_from('<I', D, cnt.pay)[0]
    new = []; names = {}
    prev_label = 0xd2609bfb                 # HUDSettingMenu_Brightness, the GAME tab's last row
    for i, row in enumerate(ROWS):
        lab, hl = entity_copy(0x0b978de1, row['label'], prev_label, ghash('Helper_Next'))
        # like the game's rows, the options part hangs from the tab's hierarchy, here from the IN-WORLD MARKERS
        # helper moved down by two and three rows (ADJUST BRIGHTNESS has no options)
        opt, ho = entity_copy(0x22f17b79, row['options'], 0x6bedc426, ghash('Helper_Marker_Options'), -0.75 * (i + 2))
        new += [lab, opt]; prev_label = hl
        names[row['label']] = hl; names[row['options']] = ho
    # an options part for the ADJUST BRIGHTNESS row, so the VIDEO and GRAPHICS pages have values on all seven rows
    opt, ho = entity_copy(0x22f17b79, CONF['row4_options'], 0x6bedc426, ghash('Helper_Marker_Options'), -0.75)
    new.append(opt); names[CONF['row4_options']] = ho
    # two more tab titles below CONTROLS (each title hangs from the one above it)
    # (each title hangs from the one above it; with six tabs they sit a little closer together, tab_lift_z
    # higher than the game's spacing each, so the last one clears the bottom of the main menu's frame)
    lift = CONF.get('tab_lift_z', 0.0)
    parent = 0x6e7b9135                     # HUDSettingMenu_Controls_Title
    for t in CONF['titles']:
        e, h = entity_copy(0x6e7b9135, t, parent, ghash('Helper_Next'), lift)
        new.append(e); names[t] = h; parent = h
    body = chunk(cnt.type, cnt.ver, cnt.flags, struct.pack('<I', n_old + len(new)))
    rest = bytearray(D[cnt.end:sec.end])
    # the panel behind the rows (HUDSettingMenu_Menu_Settings_BG) is made taller for the two extra rows
    def bg(m): m[10] *= CONF['bg_scale_z']; m[14] += CONF['bg_offset_z']
    patch_matrix(rest, cnt.end, 0x3645cd8b, bg)
    # the whole Settings screen (HUDSettingMenu_Settings_HIERARCHY) is raised so the taller panel stays clear
    # of the screen's bottom and of the button prompts
    def up(m): m[14] += CONF['settings_raise_z']
    patch_matrix(rest, cnt.end, 0x347aad94, up)
    # the game's AUDIO and CONTROLS titles get the same lift as the new ones (see above)
    def tab(m): m[14] += lift
    for h in (0x37b34e20, 0x6e7b9135):      # HUDSettingMenu_Audio_Title, HUDSettingMenu_Controls_Title
        patch_matrix(rest, cnt.end, h, tab)
    body += bytes(rest) + b''.join(new)
    return chunk(sec.type, sec.ver, sec.flags, body), names

# ------------------------------------------------------------------ package
def fill_sector(data, follow, sec):
    """One package block: a zlib stream that holds `data`, cut at exactly `sec` bytes like the game's packer.
    After the data it goes on with the bytes that follow (never read: a block ends at its data size)."""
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
    ents, names = rebuild_entities()
    text0 = rebuild_text(0)
    slack = (s12[2] + s4[2]) - (len(text0) + len(ents))
    assert slack >= 0 and slack % 4 == 0, slack
    text = rebuild_text(slack)
    new = bytearray(D)
    region = D[s12[1]:s4[1] + s4[2]]
    repl = text + D[s12[1] + s12[2]:s4[1]] + ents
    assert len(repl) == len(region), (len(repl), len(region))
    new[s12[1]:s4[1] + s4[2]] = repl
    # blocks to rewrite: every block that holds a changed byte
    last = FIRST_RES
    k = 0
    while ends[k] < last: k += 1
    sectors = []
    prev = 0
    for i in range(k + 1):
        sectors.append(fill_sector(bytes(new[prev:ends[i]]), bytes(new[ends[i]:ends[i] + 200000]), sec)); prev = ends[i]
    head_len = start + (k + 1) * sec
    orig_head = d[:head_len]
    new_head = d[:start] + b''.join(sectors)
    blob = b'APKZ' + struct.pack('<IIIIII', 1, len(d), zlib.crc32(orig_head) & 0xffffffff, len(d), zlib.crc32(new_head) & 0xffffffff, head_len)
    blob += struct.pack('<I', 1) + struct.pack('<II', start, len(new_head) - start) + new_head[start:]
    open(out_path, 'wb').write(blob)
    print('patch', out_path, len(blob), 'bytes; blocks rewritten', k + 1, 'slack', slack, 'entities +', len(ents) - s4[2] + slack)
    return names, d, start, new_head

if __name__ == '__main__':
    names, d, start, new_head = build(sys.argv[2])
    print({k: hex(v) for k, v in names.items()})
