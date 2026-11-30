"""Create individually labeled material-feature figures from saved captures."""
from pathlib import Path
from PIL import Image, ImageDraw, ImageFont, ImageOps
import hashlib, json

OUT=Path(__file__).resolve().parent
ROOT=OUT.parents[3]
SRC=ROOT/'engine/build/checks'
BG='#0d141d'; FG='#edf4fb'; ACCENT='#70decf'; MUTED='#aab9cb'
def f(n,b=False): return ImageFont.truetype('C:/Windows/Fonts/'+('segoeuib.ttf' if b else 'segoeui.ttf'),n)
def t(im,xy,s,n=24,c=FG,b=False): ImageDraw.Draw(im).text(xy,s,font=f(n,b),fill=c)

specs=[
 ('03a-alpha-blending.png','Alpha blending','The floor remains visible through the translucent spheres.',
  'pbr-alpha-gradient.png',(380,360,550,445),4,
  ['Look at the spheres in the marked area.', 'The background grid shows through their surfaces.']),
 ('03b-vertex-colors.png','Vertex colors','A color gradient interpolated across the mesh.',
  'assimp-test-pbr-material.png',(765,375,945,490),4,
  ['Look at the tilted colored plane.', 'The vertex-color gradient is part of the imported mesh.']),
 ('03c-texture-transforms.png','Texture transforms','glTF KHR_texture_transform support.',
  'pbr-texture-transform.png',(490,485,800,605),2,
  ['Look at the textured rings in the marked area.', 'This is a feature close-up, not an off/on comparison.']),
]
manifest=[]
for name,title,subtitle,src,crop,scale,notes in specs:
    original=Image.open(SRC/src).convert('RGB')
    im=Image.new('RGB',(1600,900),BG); d=ImageDraw.Draw(im)
    t(im,(40,22),'BOREALENGINE  /  MATERIAL SUPPORT',20,ACCENT,True)
    t(im,(40,58),title,48,b=True)
    t(im,(40,126),subtitle,25,MUTED)
    d.line((40,175,1560,175),fill='#34465b',width=2)
    t(im,(40,210),'LOCATION IN THE TEST SCENE',21,ACCENT,True)
    thumb=original.resize((600,338),Image.Resampling.LANCZOS)
    im.paste(thumb,(40,255))
    x0,y0,x1,y1=crop
    rect=(40+x0*600/1280,255+y0*338/720,40+x1*600/1280,255+y1*338/720)
    d.rectangle(rect,outline=ACCENT,width=4)
    t(im,(730,210),f'FEATURE DETAIL  /  {scale}x pixel crop',23,ACCENT,True)
    detail=original.crop(crop).resize(((x1-x0)*scale,(y1-y0)*scale),Image.Resampling.NEAREST)
    d.rounded_rectangle((700,250,1560,740),15,fill='#172331')
    im.paste(detail,(700+(860-detail.width)//2,250+(490-detail.height)//2))
    d.line((rect[2]+8,(rect[1]+rect[3])/2,684,495),fill=ACCENT,width=3)
    d.polygon([(693,495),(678,484),(678,506)],fill=ACCENT)
    for j,note in enumerate(notes): t(im,(40,645+j*38),note,23,MUTED)
    d.line((40,815,1560,815),fill='#34465b',width=2)
    t(im,(40,843),'Saved engine capture  /  identical source pixels in the overview and detail',20,MUTED)
    t(im,(1280,843),'@alexandgalkin',20,MUTED)
    im.save(OUT/name,optimize=True)
    manifest.append({'file':name,'source':src,'source_sha256':hashlib.sha256((SRC/src).read_bytes()).hexdigest(),'crop':crop,'scale':scale,'resize':'nearest-neighbor'})
(OUT/'material-details-sources.json').write_text(json.dumps(manifest,indent=2),encoding='utf-8')
print('Created three material feature close-ups')
