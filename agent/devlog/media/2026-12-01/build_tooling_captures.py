from pathlib import Path
from PIL import Image,ImageDraw,ImageFont
import csv,json,hashlib,shutil,zipfile
out=Path('agent/devlog/media/2026-12-01');src=Path('engine/build/checks');dest=out/'tooling-capture-sources';dest.mkdir(exist_ok=True)
def font(n,b=False):return ImageFont.truetype('C:/Windows/Fonts/'+('segoeuib.ttf' if b else 'segoeui.ttf'),n)
def text(im,pos,s,n=25,col='#edf4fb',b=False):ImageDraw.Draw(im).text(pos,s,font=font(n,b),fill=col)
raw=(src/'media-tooling.rgba').read_bytes();assert len(raw)==1920*1080*4
native=Image.frombytes('RGBA',(1920,1080),raw).convert('RGB');native.save(dest/'imgui-native-1920x1080.png')
im=Image.new('RGB',(1920,1200),'#0d141d');im.paste(native,(0,0));text(im,(30,1090),'BOREALENGINE / DEBUG INTERFACE',31,'#70decf',True);text(im,(30,1140),'Live CPU/GPU timings + per-pass controls / Debug harness capture, not a benchmark',26);im.save(out/'08a-debug-interface-fresh.png',optimize=True)
rows=[{k.strip():v.strip() for k,v in r.items()} for r in csv.DictReader((src/'pix-runtime-validation-events.csv').open(encoding='utf-8-sig'))]
names=['Depth prepass','G-buffer','DirectionalShadow','Raster SSAO','DeferredLighting','Sky','Postprocess','FXAA'];passes=[r for r in rows if r['Name'] in names and r['Parent']=='-1'];assert len(passes)==8
im=Image.new('RGB',(1600,1000),'#0d141d');d=ImageDraw.Draw(im)
text(im,(45,30),'BOREALENGINE / GPU DEBUG MARKERS',24,'#70decf',True);text(im,(45,78),'Inside a captured frame',46,b=True);text(im,(45,149),'Visualization of an actual PIX event CSV export / not a PIX UI screenshot',25,'#aab9cb')
for i,r in enumerate(passes):
 y=245+i*73;d.rounded_rectangle((50,y,710,y+57),10,fill='#1d2b3b');text(im,(72,y+10),r['Name'],27,b=True);text(im,(490,y+13),'Queue ID '+r['Queue ID'],22,'#aab9cb')
text(im,(800,245),'G-buffer event group',32,'#70decf',True)
group=[r for r in rows if r['Parent']=='240']; commands=['OMSetRenderTargets','SetPipelineState','SetGraphicsRootDescriptorTable','DrawIndexedInstanced']
for i,name in enumerate(commands):
 assert any(r['Name']==name for r in group),name
 text(im,(830,330+i*73),name,26)
text(im,(800,675),'Selected child commands, in recorded order.',22,'#aab9cb');text(im,(800,720),'Named pass groups make frame captures',24);text(im,(800,758),'easier to navigate and inspect.',24)
text(im,(45,920),'Saved integration capture / scene and revision not established / no performance claim',22,'#aab9cb');im.save(out/'08b-pix-capture-events.png',optimize=True)
for name in ['media-tooling-capture.cpp','media-debugmenu.cpp','run-media-tooling-capture.bat','pix-runtime-validation-events.csv']:shutil.copy2(src/name,dest/name)
manifest={'native_resolution':[1920,1080],'frames':40,'readback_sha256':hashlib.sha256(raw).hexdigest(),'engine_library_sha256':hashlib.sha256(Path('engine/build/lib/engine/x64/Debug/engine.lib').read_bytes()).hexdigest(),'capture_notes':'Actual ImGuiBackend and DebugMenu draw code. Capture-only DebugMenu copy forces timing trees open; window layout and font scale set in harness. Timings measured live, include startup and synchronization, not a benchmark. Frame delta supplied to ImGui is fixed; recorded frame time is harness wall time. Production code and scene files unchanged. Material test artwork ft-lab CC0.','pix_notes':'Figure composed from saved real pix-runtime-validation-events.csv; not a UI screenshot or current runtime snapshot. Original capture revision not established. Selected child commands shown, repeated calls omitted.','pix_csv_sha256':hashlib.sha256((src/'pix-runtime-validation-events.csv').read_bytes()).hexdigest()}
(dest/'manifest.json').write_text(json.dumps(manifest,indent=2)+'\n')
post='8/8 A look at the tools behind the renders: ImGui pass controls, ordered CPU/GPU timing trees, and PIX/RenderDoc frame capture.\n\nNamed GPU events make individual passes easier to inspect.\n\nCode: https://github.com/AlexGalkin8/BorealEngine'
assert len(post)<280
p=Path('agent/devlog/2026-12-01-rendering-progress.md');s=p.read_text(encoding='utf-8');a=s.index('8/8 Debugging');b=s.index('## Next step',a);s=s[:a]+post+'\n\nMedia: 08a-debug-interface-fresh.png and 08b-pix-capture-events.png. The first is a fresh real ImGui capture from a temporary Debug harness, with timing trees forced open in a local copy of DebugMenu. The second is an explicitly labeled visualization of a saved real PIX CSV export, not a PIX UI screenshot. Timings demonstrate tooling, not performance. Sources and hashes: media/2026-12-01/tooling-capture-sources/.\n\n'+s[b:];p.write_text(s,encoding='utf-8')
p=out/'README.md';s=p.read_text(encoding='utf-8').replace('| 8 | 08-tooling-overview.png | An actual ImGui/PIX screenshot, if captured |','| 8 | 08a-debug-interface-fresh.png | 08b-pix-capture-events.png |').replace('- Post 8 is an implementation diagram, explicitly labeled as such. It contains no fabricated UI, timing values or profiler screenshot.','- Post 8 now uses a fresh actual ImGui Debug capture with expanded CPU/GPU timing trees and SSAO controls. Capture-only harness settings select the panel, arrange windows, scale the font and force trees open in a local DebugMenu copy. Timing values are live measurements, include startup and harness synchronization, and must not be treated as a benchmark. A second figure visualizes eight named GPU groups and selected G-buffer commands from a saved real PIX CSV export. It is explicitly labeled as a visualization, not a PIX UI screenshot; its original scene/revision is not established. Native capture, harness, local DebugMenu copy, CSV, settings and hashes are preserved in tooling-capture-sources/. The earlier 08-tooling-overview.png is superseded and excluded from the ZIP.');p.write_text(s,encoding='utf-8')
archive=out/'borealengine-thread-media.zip'
with zipfile.ZipFile(archive) as z: contents={n:z.read(n) for n in z.namelist() if n not in ['08-tooling-overview.png','README.md']}
with zipfile.ZipFile(archive,'w',zipfile.ZIP_DEFLATED) as z:
 for n,data in contents.items():z.writestr(n,data)
 for n in ['08a-debug-interface-fresh.png','08b-pix-capture-events.png','README.md']:z.write(out/n,n)
print('Post characters:',len(post));print('Completed media and ZIP')
