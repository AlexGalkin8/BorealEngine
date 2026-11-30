"""Compose exposure media using actual 1080p captures and GPU histogram readback."""
from pathlib import Path
from PIL import Image,ImageDraw,ImageFont
import numpy as np
import hashlib,json,shutil,math

OUT=Path(__file__).resolve().parent;ROOT=OUT.parents[3];SRC=ROOT/'engine/build/checks'
SOURCES=OUT/'exposure-capture-sources';SOURCES.mkdir(exist_ok=True)
BG='#0d141d';FG='#edf4fb';ACC='#70decf';MUT='#aab9cb';GRID='#28394d'
def ft(n,b=False):return ImageFont.truetype('C:/Windows/Fonts/'+('segoeuib.ttf' if b else 'segoeui.ttf'),n)
def tx(im,xy,s,n=24,c=FG,b=False):ImageDraw.Draw(im).text(xy,s,font=ft(n,b),fill=c)
images={};records=[]
for mode in ['minus2','zero','plus2','auto']:
    data=(SRC/f'media-exposure-{mode}.rgba').read_bytes();assert len(data)==1920*1080*4
    im=Image.frombytes('RGBA',(1920,1080),data).convert('RGB');images[mode]=im
    im.save(SOURCES/f'{mode}-native-1920x1080.png',optimize=True)
    records.append({'mode':mode,'rgba_sha256':hashlib.sha256(data).hexdigest()})

hist_raw=(SRC/'media-exposure-histogram.f32').read_bytes()
hist=np.frombuffer(hist_raw,dtype='<f4').reshape(256,64).sum(axis=0,dtype=np.float64)
gpu_ev=float(np.frombuffer((SRC/'media-exposure-target.f32').read_bytes(),dtype='<f4')[0])
assert np.isfinite(hist).all() and (hist>=0).all()
total=float(hist.sum());assert total==1920*1080
begins=np.cumsum(hist)-hist;ends=np.cumsum(hist)
selected=np.maximum(0,np.minimum(ends,total*.9)-np.maximum(begins,total*.1))
assert abs(float(selected.sum())-total*.8)<.01
bin_centers=-12+(np.arange(64)+.5)*(20/64)
cpu_ev=float(np.clip(math.log2(.18)-(selected*bin_centers).sum()/selected.sum(),-8,8))
assert abs(cpu_ev-gpu_ev)<1e-4,(cpu_ev,gpu_ev)

canvas=Image.new('RGB',(1920,1000),BG)
tx(canvas,(40,24),'BOREALENGINE / EXPOSURE',22,ACC,True)
tx(canvas,(40,63),'Manual exposure / EV sweep',46,b=True)
tx(canvas,(40,127),'Same scene, camera and lighting. Exposure changes before tone mapping.',25,MUT)
for x,mode,label in [(30,'minus2','EV -2'),(665,'zero','EV 0'),(1300,'plus2','EV +2')]:
    tx(canvas,(x,215),label,33,ACC,True)
    canvas.paste(images[mode].resize((590,332),Image.Resampling.LANCZOS),(x,278))
    crop=images[mode].crop((390,370,980,650))
    tx(canvas,(x,642),'Native-resolution detail',23,ACC,True)
    canvas.paste(crop,(x,690))
canvas.save(OUT/'06a-manual-ev-sweep-fresh.png',optimize=True)

canvas=Image.new('RGB',(1920,1200),BG);d=ImageDraw.Draw(canvas)
tx(canvas,(40,24),'BOREALENGINE / GPU EXPOSURE METERING',22,ACC,True)
tx(canvas,(40,64),'The histogram behind Auto exposure',45,b=True)
tx(canvas,(40,130),'Actual GPU readback / 64 log-luminance bins / central 80% of samples retained',25,MUT)
x0,y0,x1,y1=125,310,1035,905
max_count=float(hist.max())*1.1
for i in range(5):
    y=y1-(y1-y0)*i/4
    d.line((x0,y,x1,y),fill=GRID,width=2)
    tx(canvas,(40,y-15),f'{max_count*i/4/1000:.0f}k',22,MUT)
tx(canvas,(125,250),'Pixel count',24,MUT)
for i,count in enumerate(hist):
    left=x0+(x1-x0)*i/64+1;right=x0+(x1-x0)*(i+1)/64-1
    d.rectangle((left,y1-count/max_count*(y1-y0),right,y1),fill='#4b6075')
    if selected[i]>0:
        d.rectangle((left,y1-selected[i]/max_count*(y1-y0),right,y1),fill=ACC)
for value in [-12,-8,-4,0,4,8]:
    x=x0+(value+12)/20*(x1-x0)
    tx(canvas,(x-15,930),f'{value:+d}',22,MUT)
tx(canvas,(380,975),'log2(linear HDR luminance)',24,MUT)
d.rectangle((125,1050,145,1070),fill='#4b6075');tx(canvas,(155,1042),'All samples',23,MUT)
d.rectangle((365,1050,385,1070),fill=ACC);tx(canvas,(395,1042),'Retained 10th–90th percentile counts',23,MUT)
tx(canvas,(1110,250),f'GPU target: {gpu_ev:+.3f} EV',35,ACC,True)
canvas.paste(images['auto'].resize((770,433),Image.Resampling.LANCZOS),(1110,325))
for y,line in [(800,f'{int(total):,} HDR pixels sampled'),(845,f'{int(selected.sum()):,} samples retained'),
               (900,'Target applied immediately'),(945,'No gradual eye adaptation yet')]:
    tx(canvas,(1110,y),line,27,FG)
tx(canvas,(40,1148),'Histogram comes from this capture; it is not synthetic example data.',23,MUT)
tx(canvas,(1590,1148),'BorealEngine | 6/8',23,ACC)
canvas.save(OUT/'06b-gpu-histogram-fresh.png',optimize=True)

canvas=Image.new('RGB',(1920,1200),BG);canvas.paste(images['auto'],(0,0))
tx(canvas,(32,1092),f'Auto exposure / GPU target {gpu_ev:+.3f} EV',35,b=True)
tx(canvas,(32,1143),'Native 1920 x 1080. Immediate target application; temporal eye adaptation is not implemented.',24,MUT)
canvas.save(OUT/'06c-auto-exposure-fresh.png',optimize=True)

shutil.copyfile(SRC/'media-exposure-capture.cpp',SOURCES/'capture.cpp')
shutil.copyfile(SRC/'media-exposure-histogram.f32',SOURCES/'histogram.f32')
shutil.copyfile(SRC/'media-exposure-target.f32',SOURCES/'target-ev.f32')
manifest={'captures':records,'native_size':[1920,1080],'scene':'test_pbr_material',
    'isolated_materials':['ground','mat_brown','mat_green','mat_blue'],'eye':[-.925,.65,-.75],'target':[-.925,.15,.4],
    'fov_degrees':36,'frames':16,'FXAA':True,'TAA':False,'SSR':False,
    'exposure_settings':{'minus2':-2,'zero':0,'plus2':2,'auto':'manual base EV 0 + GPU target EV'},
    'gpu_target_ev':gpu_ev,'cpu_reference_ev':cpu_ev,'histogram_total':total,'retained_samples':float(selected.sum()),
    'gpu_histogram_layout':[256,64],'histogram_log2_range':[-12,8],
    'verification':'GPU target agrees with a CPU resolve of the actual histogram within 1e-4 EV. No temporal-adaptation or performance test.',
    'engine_lib_sha256':hashlib.sha256((ROOT/'engine/build/lib/engine/x64/Debug/engine.lib').read_bytes()).hexdigest(),
    'credit':'PBR Material Test. by ft-lab; CC0 per glTF asset.extras'}
(SOURCES/'manifest.json').write_text(json.dumps(manifest,indent=2),encoding='utf-8')
print(json.dumps({'target_ev':gpu_ev,'reference_ev':cpu_ev,'samples':total,'retained':float(selected.sum())}))
