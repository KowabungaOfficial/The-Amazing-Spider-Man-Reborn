import struct
class Table:
    """Goliath text table: chunk 0x5dd = {n, hash[n], total_lines, n x {count, count x {u32 char_off, f32 t0, f32 t1}}},
    chunk 0x5e1 = UTF-16 pool (0-terminated strings)."""
    def __init__(s, idx: bytes, pool: bytes):
        w=struct.unpack_from('<%dI'%(len(idx)//4),idx)
        n=w[0]; s.hashes=list(w[1:1+n]); s.total=w[1+n]
        s.entries=[]; i=2+n
        for k in range(n):
            c=w[i]; i+=1; lines=[]
            for j in range(c):
                off=w[i]; t0,t1=struct.unpack_from('<2f',idx,4*(i+1)); lines.append([off,t0,t1]); i+=3
            s.entries.append(lines)
        assert i==len(w), (i,len(w))
        s.pool=pool
    def s_at(s,off):
        out=[]; i=off*2; p=s.pool
        while i+1<len(p):
            ch=p[i]|(p[i+1]<<8)
            if ch==0: break
            out.append(chr(ch)); i+=2
        return ''.join(out)
    def text(s,h):
        if h not in s.hashes: return None
        return [s.s_at(l[0]) for l in s.entries[s.hashes.index(h)]]
    def build(s):
        idx=[struct.pack('<I',len(s.hashes))]+[struct.pack('<I',h) for h in s.hashes]
        idx.append(struct.pack('<I',sum(len(e) for e in s.entries)))
        for e in s.entries:
            idx.append(struct.pack('<I',len(e)))
            for off,t0,t1 in e: idx.append(struct.pack('<Iff',off,t0,t1))
        return b''.join(idx), s.pool
    def add(s,h,text):
        # append a one-line string
        off=len(s.pool)//2
        s.pool+= text.encode('utf-16-le')+b'\0\0'
        s.hashes.append(h); s.entries.append([[off,0.0,-1.0]])
