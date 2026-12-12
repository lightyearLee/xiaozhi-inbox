"""Generate the desktop's four indexed landscapes and small transparent symbols."""
from math import hypot, sin, cos, pi
from pathlib import Path
from struct import pack

# Zenith, sky, horizon, three ridges, evergreen silhouette, sky accents.
SCENES = (
    (0x293968,0x714966,0xffb56e,0xb46365,0x6a4763,0x333756,0x171f39,0xffe6aa),
    (0x05365d,0x075674,0x63d3ce,0x268e99,0x136278,0x0b4452,0x052a36,0xb2ecff),
    (0x301f55,0x713259,0xff9269,0xac4c61,0x673459,0x392745,0x1b1534,0xffcb8b),
    (0x031124,0x062b46,0x117489,0x095366,0x09394d,0x052638,0x021528,0xffda87),
)


def blend(a, b, weight):
    return sum(round((a >> k & 255) * (1-weight) + (b >> k & 255)*weight) << k for k in (0,8,16))


def landscape(index):
    top, mid, light, far, near, front, pine, accent = SCENES[index]
    palette = []
    data = bytearray(240 * 240)

    def ink(color):
        if color not in palette:
            palette.append(color)
        return palette.index(color)

    def pixel(x, y, color):
        if 0 <= x < 240 and 0 <= y < 240:
            data[y * 240 + x] = ink(color)

    for y in range(240):
        color = blend(top, mid, y/212) if y < 212 else blend(mid, light, min(1,(y-212)/14))
        data[240*y:240*y+240] = bytes([ink(color)]) * 240
    if index == 3:
        for x,y,r in [(12,41,3),(37,32,1),(225,42,3),(204,35,1),(48,44,1),(4,95,1),
                      (237,103,1),(6,143,1),(231,128,1),(33,46,1)]:
            for i in range(-r,r+1):
                c = blend(top,accent,1-abs(i)/(r+1))
                pixel(x,y+i,c)
                pixel(x+i,y,c)
        for y in range(29,46):
            for x in range(17,35):
                if hypot(x-25,y-37)<7.6 and hypot(x-28,y-34)>7.1:
                    pixel(x,y,0xffefbf)
    else:
        for x,y,w in [(4,39,33),(210,43,34),(231,35,18),(22,46,17)]:
            for u in range(w):
                h = round(max(0, sin(u*pi/w)*3, 5-abs(u-w*.62)*.68, 4-abs(u-w*.34)*.8))
                for v in range(h):
                    pixel(x+u,y-v,blend(top,accent,0.30 if v else 0.19))
        for x in range(240):
            for y in range(214,232):
                d = hypot(x-119,y-228)
                if d < 24:
                    pixel(x,y,accent if d < 9 else blend(light,mid,round((d-9)*.45)/8))
    def tree(x,y,h,color):
        for i in range(h):
            width = max(0,round(min(i*.34,h*.09+i*.13) - (i%max(2,h//4))*.24))
            if i>h*.87:
                width=0
            for u in range(x-width,x+width+1):
                pixel(u,y-h+i,color)
    for layer,color in enumerate((far,near,front)):
        for x in range(240):
            y = int(221+layer*6+4*sin(x*.049+layer*1.8)+2*sin(x*.087+layer)-6*(abs(x-120)/120)**3)
            for v in range(y,240):
                pixel(x,v,color)
            if layer and x%4==0:
                tree(x,y+3,4+(x*19%7),color)
    for x,h in [(0,33),(8,46),(18,28),(31,20),(46,13),(77,9),(153,11),(187,12),(203,21),(216,30),(230,49),(239,32)]:
        tree(x,241,h,pine)
    # Pad the RGB565 palette to a fixed size for direct random access by time slot.
    assert len(palette) <= 256
    colors = b''.join(pack('<H', ((c>>8)&0xf800)|((c>>5)&0x7e0)|((c>>3)&31)) for c in palette)
    return colors.ljust(512,b'\0') + data


def symbol(kind, x, y):
    if kind == 'charge':
        if 3 < y < 12 and 15-y*.55 < x < 16-y*.21: return 0xffcb55
        if 10 <= y < 20 and 12-y*.19 < x < 22-y*.61: return 0xffcb55
        return None
    if kind == 'fog':
        if any(abs(y-v)<1.1 and start<x<end for v,start,end in [(6,4,19),(11,1,21),(16,4,22)]):
            return 0xbde5f4
        return None
    if kind in ('rain','snow','storm'):
        for i in (6,12,18):
            if kind=='rain' and 16<y<21 and abs(x-i+(y-18)*.4)<1: return 0x66ceff
            if kind=='snow' and (abs(x-i)+abs(y-18)<2 or hypot(x-i,y-18)<1.5): return 0xffffff
        if kind=='storm' and 14<y<22 and abs(x-(12-(y-18)*.58+(2 if y>17 else -1)))<1.6:
            return 0xffce42
    if kind!='sun':
        v=y+(2 if kind in ('rain','storm','snow') else -2 if kind=='part' else 0)
        if min(hypot(x-6,v-13)-4.4,hypot(x-12,v-10)-6.3,hypot(x-18,v-13)-4.3)<0 or (6<x<18 and 10<v<17.3):
            return blend(0xffffff,0x9ccaf1,min(1,max(0,(v-6)/13)))
    if kind in ('sun','part'):
        x,y=(x-12,y-12) if kind=='sun' else (x-8,y-8)
        f=1 if kind=='sun' else .74
        if hypot(x,y)<6.6*f: return 0xffca36
        for i in range(8):
            a=pi*i/4
            if 8*f < x*cos(a)+y*sin(a) < 11.6*f and abs(x*sin(a)-y*cos(a))<1: return 0xffdf64
    return None


def icon(kind):
    data = bytearray()
    for y in range(24):
        for x in range(24):
            colors=[symbol(kind,x+(i+.5)/3,y+(j+.5)/3) for i in range(3) for j in range(3)]
            valid=[c for c in colors if c is not None]
            data.extend(sum(c>>s&255 for c in valid)//max(1,len(valid)) for s in (0,8,16))
            data.append(round(len(valid)*255/9))
    return data


def generate(path):
    art=b''.join(landscape(i) for i in range(4))
    art+=b''.join(icon(k) for k in ('sun','part','cloud','fog','rain','snow','storm','charge'))
    assert len(art)==250880
    Path(path).write_bytes(art)

