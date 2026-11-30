"""Build matched AA-off/TAA figures from actual GPU readbacks."""
from PIL import Image, ImageDraw, ImageFont
from pathlib import Path
import hashlib, json, shutil

OUT=Path(__file__).resolve().parent
ROOT=OUT.parents[3]
SRC=ROOT/'engine/build/checks'
BG='#0d141d'; FG='#edf4fb'; ACCENT='#70decf'; MUTED='#aab9cb'

def font(n,bold=False):
    return ImageFont.truetype('C:/Windows/Fonts/'+('segoeuib.ttf' if bold else 'segoeui.ttf'),n)

def text(im,xy,s,n=24,c=FG,b=False):
    ImageDraw.Draw(im).text(xy,s,font=font(n,b),fill=c)

images=[]
manifest={}
(OUT/'aa-sources').mkdir(exist_ok=True)
for mode in ['off','on']:
    raw=(SRC/f'media-aa-{mode}.rgba').read_bytes()
    assert len(raw)==1280*720*4
    im=Image.frombytes('RGBA',(1280,720),raw).convert('RGB')
    im.save(OUT/f'aa-sources/aa-{mode}-native.png')
    images.append(im)
    manifest[f'media-aa-{mode}.rgba']=hashlib.sha256(raw).hexdigest()

def figure(name,rect,scale,detail=False):
    width=(rect[2]-rect[0])*scale
    height=(rect[3]-rect[1])*scale
    im=Image.new('RGB',(1600,1000 if not detail else 740),BG)
    d=ImageDraw.Draw(im)
    text(im,(40,23),'BOREALENGINE  /  ANTI-ALIASING',20,ACCENT,True)
    text(im,(40,58),'AA off vs TAA',46,b=True)
    text(im,(40,121),f'Matched camera and lighting  /  native 1280 x 720  /  {scale}x nearest-neighbor crop',23,MUTED)
    for x,image,label in zip([40,820],images,['AA OFF  /  FXAA off','TAA ON  /  FXAA off']):
        text(im,(x,176),label,26,ACCENT,True)
        crop=image.crop(rect).resize((width,height),Image.Resampling.NEAREST)
        im.paste(crop,(x,222))
    fy=im.height-55
    text(im,(40,fy),'40 fixed-camera frames per mode  /  same scene and render settings',22,MUTED)
    text(im,(1290,fy),'@alexandgalkin',21,MUTED)
    im.save(OUT/name,optimize=True)

figure('02c-aa-object-closeup.png',(460,200,830,540),2)
figure('02d-aa-edge-detail.png',(496,210,681,310),4,True)

# Preserve the capture harness alongside the native images.
shutil.copyfile(SRC/'media-aa-capture.cpp',OUT/'aa-sources/capture.cpp')
manifest['engine.lib']=hashlib.sha256((ROOT/'engine/build/lib/engine/x64/Debug/engine.lib').read_bytes()).hexdigest()
manifest['settings']={'scene':'motion_vectors','width':1280,'height':720,'camera_eye':[2.4,1.7,-4.0],
    'camera_target':[0,0.6,-0.8],'frames_per_mode':40,'fxaa':False,'auto_exposure':False,
    'ssao':False,'directional_shadows':False,'ssr':False,'difference':'TAA enable only; TAA projection jitter follows its enable state'}
(OUT/'aa-sources/capture-manifest.json').write_text(json.dumps(manifest,indent=2),encoding='utf-8')
print('Created matched AA object and edge comparison figures')
