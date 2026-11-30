"""Compose shadow figures from fresh matched native-resolution captures."""
from pathlib import Path
from PIL import Image, ImageDraw, ImageFont
import json,hashlib,shutil

OUT=Path(__file__).resolve().parent; ROOT=OUT.parents[3]; SRC=ROOT/'engine/build/checks'
SOURCES=OUT/'shadow-capture-sources';SOURCES.mkdir(exist_ok=True)
BG='#0d141d'; FG='#edf4fb'; ACC='#70decf'; MUT='#aab9cb'
def ft(n,b=False): return ImageFont.truetype('C:/Windows/Fonts/'+('segoeuib.ttf' if b else 'segoeui.ttf'),n)
def tx(im,xy,s,n=24,c=FG,b=False): ImageDraw.Draw(im).text(xy,s,font=ft(n,b),fill=c)
images={};records=[]
for mode in ['pcf','pcss','cascades']:
    data=(SRC/f'media-shadow-{mode}.rgba').read_bytes(); assert len(data)==1920*1080*4
    image=Image.frombytes('RGBA',(1920,1080),data).convert('RGB'); images[mode]=image
    image.save(SOURCES/f'{mode}-native.png',optimize=True)
    records.append({'mode':mode,'rgba_sha256':hashlib.sha256(data).hexdigest()})

for mode,name,title,subtitle in [
    ('pcf','04c-pcf-fresh.png','Directional shadows / PCF','Native 1920 x 1080. Same camera and lighting as the PCSS capture.'),
    ('pcss','04d-pcss-fresh.png','Directional shadows / PCSS','Contact-hardening filter. Source angular radius: 5 degrees (demonstration setting).'),
]:
    canvas=Image.new('RGB',(1920,1200),BG);canvas.paste(images[mode],(0,0))
    tx(canvas,(32,1090),title,35,b=True);tx(canvas,(32,1143),subtitle,24,MUT)
    tx(canvas,(1530,1100),'BorealEngine | 4/8',24,ACC)
    canvas.save(OUT/name,optimize=True)

canvas=Image.new('RGB',(1920,1200),BG);canvas.paste(images['cascades'],(0,0));d=ImageDraw.Draw(canvas)
d.line((960,0,960,1080),fill=ACC,width=3);d.line((0,540,1920,540),fill=ACC,width=3)
for x,y,label in [(20,20,'Cascade 1 / near'),(980,20,'Cascade 2 / middle'),(20,560,'Cascade 3 / far'),(980,560,'Unused atlas tile')]:
    d.rounded_rectangle((x,y,x+340,y+54),8,fill=BG)
    tx(canvas,(x+12,y+8),label,26,ACC,True)
tx(canvas,(32,1092),'Three-cascade shadow atlas',35,b=True)
tx(canvas,(32,1143),'Actual depth debug view with tile boundaries annotated. Cascaded shadow distance: 20 scene units.',24,MUT)
canvas.save(OUT/'04e-cascade-atlas-fresh.png',optimize=True)

canvas=Image.new('RGB',(1920,1200),BG)
tx(canvas,(40,22),'BOREALENGINE / DIRECTIONAL SHADOWS',22,ACC,True)
tx(canvas,(40,60),'PCF vs PCSS',44,b=True)
tx(canvas,(40,121),'Matched camera and light / fresh 1920 x 1080 renders / PCSS source angular radius: 5 degrees',24,MUT)
for x,mode in [(40,'pcf'),(980,'pcss')]:
    tx(canvas,(x,180),mode.upper(),28,ACC,True)
    canvas.paste(images[mode].resize((900,506),Image.Resampling.LANCZOS),(x,230))
    tx(canvas,(x,760),'Native-resolution shadow detail / no enlargement',23,ACC,True)
    detail=images[mode].crop((900,420,1740,740))
    canvas.paste(detail,(x+30,810))
tx(canvas,(40,1155),'PCF: fixed filtering. PCSS: filter width varies with blocker/receiver separation.',23,MUT)
canvas.save(OUT/'04f-pcf-pcss-comparison-fresh.png',optimize=True)

shutil.copyfile(SRC/'media-shadow-capture.cpp',SOURCES/'capture.cpp')
manifest={'captures':records,'scene':'directional_shadows','native_size':[1920,1080],'frames':16,'FXAA':True,
    'TAA':False,'SSAO':False,'SSR':False,'auto_exposure':False,'eye':[2.7,2.8,-4.2],'target':[0,.25,0],
    'light_angular_radius_degrees':5,'shadow_width':5,'shadow_depth_bias':.005,'shadow_normal_bias':.005,
    'filter_comparison':'Only PCF/PCSS mode differs between the two color captures; cascade distance is zero in both.',
    'atlas_capture':'Separate depth debug view with cascade distance 20, not a PCF/PCSS comparison.',
    'engine_lib_sha256':hashlib.sha256((ROOT/'engine/build/lib/engine/x64/Debug/engine.lib').read_bytes()).hexdigest()}
(SOURCES/'manifest.json').write_text(json.dumps(manifest,indent=2),encoding='utf-8')
print('Created four fresh shadow media assets')
