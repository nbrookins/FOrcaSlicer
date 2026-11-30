"""Apply FOrca's patches to Snapmaker's flutter_web main.dart.js (idempotent): patch_main_dart.py FILE [VERSION].

The patch table is picked by VERSION, or else by the bundle's version.json (next to FILE). Every replacement must match
exactly once; light mode keeps Snapmaker's original colours. "@D" stands for the dark-mode flag.
Minified names change with every Connect release: re-find each site by its asset paths, literal
numbers and colour values (see the colour notes), not by name.
"""
import json
import os
import sys

path = sys.argv[1]
s = open(path, encoding='utf-8').read()
version = sys.argv[2] if len(sys.argv) > 2 else \
    json.load(open(os.path.join(os.path.dirname(path), 'version.json'), encoding='utf-8'))['version']

FLAG = 'self.fosDark=/dark_model=1/.test(self.location.search);\n'
D = 'self.fosDark'

# Colours: #C9C9C9 light text/icon, #333333 dark text, #747A82 / #666666 separator, #23282D dark tab,
# #4379FC brand blue, #163A6C navy, #4B5057 dark track, #E0E0E0 light track, #E8E8E8 light header,
# #3D4145 dark panel, #F5F6FA light fill, #595E66 / #31363B dark button border / fill, #FAFAFA light fill.
TABLES = {
    '1.8.5': [
        ('m=m.length===0?null:A.bLM(m,0)', 'm=m.length===0?null:A.bLM(m,a<m.length?a:0)'),
        ('new A.JS(r,new A.b58(),o,n,B.brf,m,l,k.d,!1,p,q,null)',
         'new A.JS(r,new A.b58(),o,n,@D?B.brg:B.brf,m,l,k.d,!1,p,q,null)'),
        ('s($,"cGh","cb1",()=>B.am2.apB(B.h6))', 's($,"cGh","cb1",()=>B.am2.apB(B.acq))'),
        ('A.R(s.c,r,r,r,r,r,A.b2(r,r,B.dR,r,r,r,r,r,r,r,r,14,',
         'A.R(s.c,r,r,r,r,r,A.b2(r,r,@D?B.CJ:B.dR,r,r,r,r,r,r,r,r,14,'),
        ('A.R("|",r,r,r,r,r,A.b2(r,r,B.oi,', 'A.R("|",r,r,r,r,r,A.b2(r,r,@D?B.o8:B.oi,'),
        ('o=p?B.ahr:B.dV\np=p?B.n:B.v', 'o=p?B.ahr:B.dV\np=p?(@D?B.uo:B.n):B.v'),
        ('B.am2=new A.rS(B.acc,', 'B.am2=new A.rS(B.dQ,'),
        ('A.aZM(B.h7,B.a5d,', 'A.aZM(@D?B.act:B.h7,B.a5d,'),
        ('return A.a5(s,A.as(p,B.k,B.c5,B.l,0),B.f,s,s,new A.aC(B.oa,s,s,r,q,s,s,B.z),s,s,s,s,B.is,s,s,s)}}',
         'return A.a5(s,A.as(p,B.k,B.c5,B.l,0),B.f,s,s,new A.aC(@D?B.acq:B.oa,s,s,r,q,s,s,B.z),s,s,s,s,B.is,s,s,s)}}'),
        ('h=i?B.oa:B.h7\nh=A.dL(h,-1,m.x)\ns=i?B.n:B.us',
         'h=i?(@D?B.CV:B.oa):(@D?B.act:B.h7)\nh=A.dL(h,-1,m.x)\ns=i?(@D?B.Cj:B.n):(@D?B.uo:B.us)'),
        ('B.al7=new A.eF("assets/svgs/device/pause.svg",32,32,B.I,null,',
         'B.al7=new A.eF("assets/svgs/device/pause.svg",32,32,B.I,@D?new A.J(1,0.788235294117647,0.788235294117647,0.788235294117647,B.i):null,'),
        ('B.al9=new A.eF("assets/svgs/device/play.svg",32,32,B.I,null,',
         'B.al9=new A.eF("assets/svgs/device/play.svg",32,32,B.I,@D?new A.J(1,0.788235294117647,0.788235294117647,0.788235294117647,B.i):null,'),
        ('"assets/svgs/device/extruderBackground.svg",null,null,B.cA,',
         '@D?"assets/svgs/device/extruderBackground_dark.svg":"assets/svgs/device/extruderBackground.svg",null,null,B.cA,'),
    ],
    '1.10.5': [
        # Print dialog: check each file filament against its own head's nozzle (Snapmaker used nozzle_info[0]
        # for every filament, which blocks mixed-nozzle-size printers).
        ('m=m.length===0?null:A.bTO(m,0)', 'm=m.length===0?null:A.bTO(m,a<m.length?a:0)'),
        # App theme mode: Snapmaker hardcodes light; follow FOrca's dark_model URL parameter.
        ('new A.LJ(r,new A.b9Q(),o,n,B.bwk,m,l,k.d,!1,p,q,null)',
         'new A.LJ(r,new A.b9Q(),o,n,@D?B.bwl:B.bwk,m,l,k.d,!1,p,q,null)'),
        # Dark token set: the header/background slot was forced to light #E8E8E8 for both themes.
        ('s($,"cSz","cl_",()=>B.apK.asl(B.hI))', 's($,"cSz","cl_",()=>B.apK.asl(B.afm))'),
        # Panel header widget (A.arZ): title text, "|" separator, active tab background.
        ('A.I(s.c,r,r,r,r,r,r,A.aA(r,r,B.dX,r,r,r,r,r,r,r,r,14,',
         'A.I(s.c,r,r,r,r,r,r,A.aA(r,r,@D?B.Eh:B.dX,r,r,r,r,r,r,r,r,14,'),
        ('A.I("|",r,r,r,r,r,r,A.aA(r,r,B.mo,', 'A.I("|",r,r,r,r,r,r,A.aA(r,r,@D?B.me:B.mo,'),
        ('o=p?B.FO:B.dk\np=p?B.n:B.v', 'o=p?B.FO:B.dk\np=p?(@D?B.vA:B.n):B.v'),
        # Dark primary (progress fill/percent, highlights) was navy #163A6C; use the brand blue #4379FC.
        ('B.apK=new A.tO(B.af4,', 'B.apK=new A.tO(B.br,'),
        # Print progress bar track.
        ('A.b30(B.hJ,B.a7K,', 'A.b30(@D?B.E1:B.hJ,B.a7K,'),
        # Segmented selectors (Tool1-4, 10/1/0.1 mm): container fill showed as a bright ring.
        ('return A.Y(s,A.ak(p,B.k,B.cc,B.l,0,s),B.f,s,s,new A.ar(B.p_,s,s,r,q,s,s,B.y),s,s,s,s,B.hX,s,s,s)}}',
         'return A.Y(s,A.ak(p,B.k,B.cc,B.l,0,s),B.f,s,s,new A.ar(@D?B.afm:B.p_,s,s,r,q,s,s,B.y),s,s,s,s,B.hX,s,s,s)}}'),
        # Pick/Park Extruder button: border and fill.
        ('h=i?B.p_:B.hJ\nh=A.d8(h,-1,m.x)\ns=i?B.n:B.vF',
         'h=i?(@D?B.Ev:B.p_):(@D?B.E1:B.hJ)\nh=A.d8(h,-1,m.x)\ns=i?(@D?B.DS:B.n):(@D?B.vA:B.vF)'),
        # Print pause / resume icons are #333333 SVGs: tint them #C9C9C9 (the stop icon stays red). These
        # constants are created before the colour constant exists, so the colour is spelled out.
        ('B.ap1=new A.f0("assets/svgs/device/pause.svg",32,32,B.B,null,',
         'B.ap1=new A.f0("assets/svgs/device/pause.svg",32,32,B.B,@D?new A.G(1,0.788235294117647,0.788235294117647,0.788235294117647,B.h):null,'),
        ('B.aoN=new A.f0("assets/svgs/device/play.svg",32,32,B.B,null,',
         'B.aoN=new A.f0("assets/svgs/device/play.svg",32,32,B.B,@D?new A.G(1,0.788235294117647,0.788235294117647,0.788235294117647,B.h):null,'),
        # Toolhead filament cards: dark variant of the toolhead drawing (written by dark_assets.py).
        ('"assets/svgs/device/extruderBackground.svg",null,null,B.b9,',
         '@D?"assets/svgs/device/extruderBackground_dark.svg":"assets/svgs/device/extruderBackground.svg",null,null,B.b9,'),
        # Light placeholder pictures (dark variants written by dark_assets.py): idle Printing Task panel,
        # offline Camera / Printing Task panels, offline Control panel.
        ('B.aoM=new A.f0("assets/images/printtaskDefault.png",',
         'B.aoM=new A.f0(@D?"assets/images/printtaskDefault_dark.png":"assets/images/printtaskDefault.png",'),
        ('B.H9=new A.f0("assets/images/deviceNotConnected.webp",',
         'B.H9=new A.f0(@D?"assets/images/deviceNotConnected_dark.png":"assets/images/deviceNotConnected.webp",'),
        ('B.aoY=new A.f0("assets/images/controlDefault.png",',
         'B.aoY=new A.f0(@D?"assets/images/controlDefault_dark.png":"assets/images/controlDefault.png",'),
    ],
}

if version not in TABLES:
    sys.exit(f'no patch table for Connect {version}; port the sites (see the notes at the top)')
if not s.startswith(FLAG):
    s = FLAG + s
for old, new in TABLES[version]:
    new = new.replace('@D', D)
    if s.count(new) == 1:
        continue
    n = s.count(old)
    assert n == 1, f'{n} matches for {old[:60]!r}'
    s = s.replace(old, new)
open(path, 'w', encoding='utf-8').write(s)
print('patched', path, 'for Connect', version)
