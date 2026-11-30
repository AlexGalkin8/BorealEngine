"""Export fresh full-resolution material captures; preserve every render pixel."""
from pathlib import Path
from PIL import Image, ImageDraw, ImageFont
import json, hashlib, shutil

OUT=Path(__file__).resolve().parent
ROOT=OUT.parents[3]
SRC=ROOT/'engine/build/checks'
SOURCES=OUT/'material-capture-sources'
SOURCES.mkdir(exist_ok=True)
specs=[
 ('alpha','03d-alpha-fresh.png','Alpha blending','Transparent spheres with the background grid visible through their surfaces.'),
 ('vertex','03e-vertex-colors-fresh.png','Vertex colors','Opaque color gradient on the left; alpha-blended vertex-color mesh on the right.'),
 ('unlit','03f-lit-unlit-fresh.png','Lit / unlit materials','Left: lit material. Right: KHR_materials_unlit, independent of scene lighting.'),
 ('emissive','03g-emissive-fresh.png','Emissive materials','Imported emissive contribution. This capture does not demonstrate bloom or light emission onto other objects.'),
]
def font(n,b=False):
    return ImageFont.truetype('C:/Windows/Fonts/'+('segoeuib.ttf' if b else 'segoeui.ttf'),n)
records=[]
for mode,name,title,subtitle in specs:
    data=(SRC/f'media-material-{mode}.rgba').read_bytes()
    assert len(data)==1920*1080*4
    image=Image.frombytes('RGBA',(1920,1080),data).convert('RGB')
    image.save(SOURCES/f'{mode}-native-1920x1080.png',optimize=True)
    canvas=Image.new('RGB',(1920,1200),'#0d141d')
    canvas.paste(image,(0,0))
    draw=ImageDraw.Draw(canvas)
    draw.text((32,1092),title,font=font(35,True),fill='#edf4fb')
    draw.text((32,1143),subtitle,font=font(24),fill='#aab9cb')
    draw.text((1530,1100),'BorealEngine  |  3/8',font=font(24),fill='#70decf')
    canvas.save(OUT/name,optimize=True)
    records.append({'mode':mode,'file':name,'render_size':[1920,1080],'export_size':[1920,1200],
        'rgba_sha256':hashlib.sha256(data).hexdigest(),'resampling':'none; caption appended below native render'})
shutil.copyfile(SRC/'media-material-capture.cpp',SOURCES/'capture.cpp')
manifest={'captures':records,'scene':'test_pbr_material','importer':'Assimp','frames_per_capture':16,
    'FXAA':True,'TAA':False,'SSR':False,'exposure_ev':1.0,
    'scene_isolation':'Per-shot mesh slots filtered in memory to the target materials and ground. No scene files modified.',
    'capture_setup':'Each final shot used a fresh process; existing Debug engine library and current shaders.',
    'engine_lib_sha256':hashlib.sha256((ROOT/'engine/build/lib/engine/x64/Debug/engine.lib').read_bytes()).hexdigest(),
    'asset_credit':{'title':'PBR Material Test.','author':'ft-lab','license':'CC0 (Public domain)',
        'evidence':'asset.extras in the imported glTF JSON chunk'}}
(SOURCES/'manifest.json').write_text(json.dumps(manifest,indent=2),encoding='utf-8')
print('Exported four fresh 1920x1080 captures with captions, without image scaling')
