"""Decode recovery's grayscale PNG font without external image libraries."""
import struct
import zlib

def font_header(png, out):
    data=png.read_bytes(); pos=8; packed=b''
    while pos<len(data):
        size=struct.unpack('>I',data[pos:pos+4])[0]
        kind=data[pos+4:pos+8]; chunk=data[pos+8:pos+8+size];pos+=size+12
        if kind==b'IHDR': w,h,depth,color,comp,filt,inter=struct.unpack('>IIBBBBB',chunk)
        if kind==b'IDAT': packed+=chunk
    assert (depth,color,inter)==(8,0,0) and w%96==0 and h%2==0
    raw=zlib.decompress(packed); rows=[]; previous=bytearray(w); pos=0
    for y in range(h):
        mode=raw[pos];pos+=1;row=bytearray(raw[pos:pos+w]);pos+=w
        for x in range(w):
            a=row[x-1] if x else 0;b=previous[x];c=previous[x-1] if x else 0
            if mode==1: predictor=a
            elif mode==2: predictor=b
            elif mode==3: predictor=(a+b)//2
            elif mode==4:
                p=a+b-c; ds=[abs(p-a),abs(p-b),abs(p-c)];predictor=[a,b,c][ds.index(min(ds))]
            else: assert mode==0;predictor=0
            row[x]=(row[x]+predictor)&255
        rows.append(row);previous=row
    gw,gh=w//96,h//2
    assert gw<=16
    values=[sum((1<<x) for x in range(gw) if rows[y][glyph*gw+x]>=128) for glyph in range(96) for y in range(gh)]
    out.write_text(f'#define FONT_W {gw}\n#define FONT_H {gh}\nstatic const unsigned short font[96][FONT_H]={{\n'+',\n'.join('{'+','.join(str(v) for v in values[g*gh:(g+1)*gh])+'}' for g in range(96))+'\n};\n')
