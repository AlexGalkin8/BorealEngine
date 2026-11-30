"""Compose SSAO evidence from fresh matched 1080p GPU captures."""
from pathlib import Path
from PIL import Image,ImageDraw,ImageFont
import json,hashlib,shutil

OUT=Path(__file__).resolve().parent;ROOT=OUT.parents[3];SRC=ROOT/'engine/build/checks'
SOURCES=OUT/'ssao-capture-sources';SOURCES.mkdir(exist_ok=True)
BG='#0d141d';FG='#edf4fb';ACC='#70decf';MUT='#aab9cb'
def ft(n,b=False):return ImageFont.truetype('C:/Windows/Fonts/'+('segoeuib.ttf' if b else 'segoeui.ttf'),n)
def tx(im,xy,s,n=24,c=FG,b=False):ImageDraw.Draw(im).text(xy,s,font=ft(n,b),fill=c)
images={};records=[]
for mode in ['off','on','raw','filtered']:
    data=(SRC/f'media-ssao-{mode}.rgba').read_bytes();assert len(data)==1920*1080*4
    im=Image.frombytes('RGBA',(1920,1080),data).convert('RGB');images[mode]=im
    im.save(SOURCES/f'{mode}-native-1920x1080.png',optimize=True)
    records.append({'mode':mode,'rgba_sha256':hashlib.sha256(data).hexdigest()})
for name,title,subtitle,modes,labels in [
 ('05a-ssao-mask-comparison-fresh.png','SSAO / raw and filtered visibility','Compute path / shared 32-sample kernel / white = unoccluded',
  ['raw','filtered'],['Raw AO mask','Depth/normal-aware filtered AO']),
 ('05b-ssao-off-on-fresh.png','SSAO / contribution to the final image','Matched camera / IBL-only lighting / no direct lights or directional shadows',
  ['off','on'],['SSAO off','Filtered SSAO on']),
]:
    canvas=Image.new('RGB',(1920,1200),BG)
    tx(canvas,(40,20),'BOREALENGINE / AMBIENT OCCLUSION',22,ACC,True)
    tx(canvas,(40,57),title,41,b=True);tx(canvas,(40,116),subtitle,23,MUT)
    for x,mode,label in zip([40,980],modes,labels):
        tx(canvas,(x,175),label,27,ACC,True)
        canvas.paste(images[mode].resize((900,506),Image.Resampling.LANCZOS),(x,222))
        tx(canvas,(x,750),'Native-resolution contact detail / no enlargement',23,ACC,True)
        canvas.paste(images[mode].crop((540,720,1380,1040)),(x+30,795))
    tx(canvas,(40,1153),'Fresh 1920 x 1080 renders / AO radius 0.22 / power 1.0 / no artificial contrast adjustment',23,MUT)
    tx(canvas,(1640,1160),'@alexandgalkin',19,ACC)
    canvas.save(OUT/name,optimize=True)
shutil.copyfile(SRC/'media-ssao-capture.cpp',SOURCES/'capture.cpp')
manifest={'captures':records,'native_size':[1920,1080],'scene':'test_pbr_material','isolated_materials':['ground','mat_torus'],
    'eye':[-.2,.5,-2.5],'target':[-.2,.075,-1.875],'fov_degrees':38,'frames':16,'AO':'Compute',
    'radius':.22,'power':1,'exposure_ev':1,'auto_exposure':False,'TAA':False,'directional_shadows':False,'SSR':False,
    'FXAA':'on for both final-color frames; off for both AO debug frames','directional_light_enabled':False,
    'comparison':'raw/filtered differ only in AO filtering. off/on differ only in AO enable.',
    'engine_lib_sha256':hashlib.sha256((ROOT/'engine/build/lib/engine/x64/Debug/engine.lib').read_bytes()).hexdigest(),
    'credit':'PBR Material Test. by ft-lab; CC0 per glTF asset.extras'}
(SOURCES/'manifest.json').write_text(json.dumps(manifest,indent=2),encoding='utf-8')
print('Exported two fresh SSAO comparison figures')
