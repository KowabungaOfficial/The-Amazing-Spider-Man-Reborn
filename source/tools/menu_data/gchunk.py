# Goliath scene chunk tree: {u32 type, u16 version, u16 flags, u32 size (payload, header excluded)}
# flags&1 = payload is a list of child chunks
import struct
class Chunk:
    __slots__=('off','type','ver','flags','size','children','parent')
    def __init__(s,off,t,v,f,z,p): s.off,s.type,s.ver,s.flags,s.size,s.parent=off,t,v,f,z,p; s.children=[]
    @property
    def end(s): return s.off+12+s.size
    @property
    def pay(s): return s.off+12
def parse(d, off=0, end=None, parent=None):
    if end is None: end=len(d)
    res=[]
    while off+12<=end:
        t,v,f,z=struct.unpack_from('<IHHI',d,off)
        if off+12+z>end: break
        c=Chunk(off,t,v,f,z,parent)
        if f&1: c.children=parse(d,off+12,off+12+z,c)
        res.append(c); off+=12+z
    return res
def walk(chunks):
    for c in chunks:
        yield c
        yield from walk(c.children)
def obj_name(d,c):
    for k in c.children:
        if k.type==0x138e:
            return d[k.off+0x24:k.off+0x24+64].split(b'\0')[0].decode('latin1')
    return None
