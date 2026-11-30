"""Compose documentary rendering figures from saved engine captures."""
from pathlib import Path
from PIL import Image, ImageDraw, ImageFont, ImageOps
import hashlib, json, textwrap, zipfile

ROOT = Path(__file__).resolve().parents[4]
SRC = ROOT / 'engine/build/checks'
OUT = Path(__file__).resolve().parent
W, H = 1600, 1000
BG, PANEL, INK, MUTED, ACCENT = '#0d141d', '#172331', '#edf4fb', '#aab9cb', '#70decf'
FONT = 'C:/Windows/Fonts/segoeui.ttf'
BOLD = 'C:/Windows/Fonts/segoeuib.ttf'
used = {}
outputs = []

def font(size, bold=False):
    return ImageFont.truetype(BOLD if bold else FONT, size)

def source(name):
    path = SRC / name
    data = path.read_bytes()
    used[name] = {'sha256': hashlib.sha256(data).hexdigest(), 'bytes': len(data)}
    if path.suffix == '.rgba':
        assert len(data) == 1280 * 720 * 4, name
        return Image.frombytes('RGBA', (1280, 720), data).convert('RGB')
    return Image.open(path).convert('RGB')

def text(im, pos, value, size=24, color=INK, bold=False):
    ImageDraw.Draw(im).text(pos, value, font=font(size, bold), fill=color)

def base(number, title, subtitle, diagram=False):
    im = Image.new('RGB', (W, H), BG)
    d = ImageDraw.Draw(im)
    text(im, (40, 23), 'BOREALENGINE  /  DEVELOPMENT UPDATE', 20, ACCENT, True)
    text(im, (40, 55), title, 46, bold=True)
    text(im, (40, 117), subtitle, 23, MUTED)
    d.line((40, 157, 1560, 157), fill='#2b3b4e', width=2)
    d.line((40, 936, 1560, 936), fill='#2b3b4e', width=2)
    text(im, (40, 953), 'Architecture diagram' if diagram else 'Saved development captures', 20, MUTED)
    text(im, (1115, 953), f'@alexandgalkin   |   {number}/8', 20, MUTED)
    return im

def panel(im, picture, box, label=None):
    x, y, width, height = box
    if label:
        text(im, (x, y), label, 23, ACCENT, True)
        y += 38
        height -= 38
    fit = ImageOps.contain(picture, (width, height), Image.Resampling.LANCZOS)
    ImageDraw.Draw(im).rectangle((x, y, x+width, y+height), fill=PANEL)
    im.paste(fit, (x+(width-fit.width)//2, y+(height-fit.height)//2))

def save(im, name, kind='capture figure'):
    path = OUT / name
    im.save(path, optimize=True)
    outputs.append({'file': name, 'kind': kind, 'dimensions': list(im.size)})

# 1: overview. No generative imagery or reconstructed scene content.
im = base(1, 'Rendering progress', 'Materials, shadows, temporal AA and a broader asset pipeline')
panel(im, source('csm-village.png'), (40, 180, 1520, 700))
text(im, (40, 891), 'Street test scene  /  directional cascaded shadows', 23, MUTED)
save(im, '01-overview.png')

# 2 is composed as an implementation diagram below. The saved TAA comparison
# is visually too weak to serve as public evidence of improvement.

# 3: separate material implementation snapshots, not a controlled A/B pair.
im = base(3, 'Material support', 'Separate snapshots from the glTF material test scene')
for name, label, x, y in [
    ('pbr-alpha-gradient.png', 'Alpha-blended materials', 40, 180),
    ('pbr-emissive.png', 'Emissive materials', 820, 180),
    ('pbr-unlit.png', 'Unlit materials', 40, 550),
    ('pbr-texture-transform.png', 'Texture transforms', 820, 550),
]:
    panel(im, source(name).crop((160, 180, 1120, 720)), (x, y, 740, 345), label)
save(im, '03-materials.png')

# 4: PCSS probe's known input pair. Crop matches pcss-compare.cjs.
im = base(4, 'Contact-hardening shadows', 'PCF / PCSS  /  saved fixed-camera comparison')
a = source('pcss-test_pbr_material-pcf.rgba')
b = source('pcss-test_pbr_material-pcss.rgba')
for x, image, label in [(40, a, 'PCF'), (820, b, 'PCSS')]:
    panel(im, image, (x, 180, 740, 456), label)
    panel(im, image.crop((260, 450, 775, 610)), (x, 660, 740, 230), 'Shadow detail  /  enlarged')
save(im, '04-pcf-pcss.png')
im = base(4, 'Directional shadow coverage', 'Saved single-map / cascaded-shadow comparison')
panel(im, source('csm-village-single.png'), (40, 180, 740, 650), 'Single shadow map')
panel(im, source('csm-village.png'), (820, 180, 740, 650), 'Three cascades')
text(im, (40, 867), 'A fixed scene view for inspecting near and distant shadow detail.', 25, MUTED)
save(im, '04b-cascaded-shadows.png')

# 5: retain conservative labels for saved snapshots with different revisions.
im = base(5, 'SSAO filtering', 'AO visibility  /  white = unoccluded, darker = more occluded')
panel(im, source('raster-ssao-before-filter.rgba'), (40, 180, 740, 650), 'Earlier AO capture')
panel(im, source('raster-ssao-after-filter.rgba'), (820, 180, 740, 650), 'Filtered AO capture')
text(im, (40, 866), 'Shared sampling and depth/normal-aware filtering for raster and compute paths.', 24, MUTED)
save(im, '05-ssao-filter.png')

def card(im, box, label, lines, accent=False):
    x, y, width, height = box
    d = ImageDraw.Draw(im)
    d.rounded_rectangle((x, y, x+width, y+height), 16, fill=PANEL,
                        outline=ACCENT if accent else '#34465b', width=2)
    text(im, (x+25, y+20), label, 29, ACCENT, True)
    for i, line in enumerate(lines):
        text(im, (x+25, y+76+i*34), line, 23)

def arrow(im, a, b):
    d = ImageDraw.Draw(im)
    d.line((*a, *b), fill=ACCENT, width=4)
    x, y = b
    d.polygon([(x, y), (x-14, y-9), (x-14, y+9)], fill=ACCENT)

im = base(2, 'Temporal anti-aliasing', 'Motion vectors connect the current frame to color history', diagram=True)
card(im, (40, 210, 450, 250), 'Current frame', ['Jittered projection', 'HDR scene color', 'Depth and motion vectors'])
card(im, (575, 210, 450, 250), 'History reprojection', ['Map into the previous frame', 'Sample stored color and depth', 'Account for projection jitter'])
card(im, (1110, 210, 450, 250), 'Temporal resolve', ['Test history depth agreement', 'Clamp history to local colors', 'Blend current and valid history'])
arrow(im, (495, 335), (565, 335)); arrow(im, (1030, 335), (1100, 335))
card(im, (40, 540, 740, 245), 'Implementation', ['Raster and compute resolve paths', 'Color and depth history buffers', 'Debug views for motion and history'], True)
card(im, (820, 540, 740, 245), 'Also available: FXAA', ['Spatial filtering of the current frame', 'No temporal history required', 'Enabled by default in the sample'])
text(im, (40, 857), 'Implementation overview  /  visual AA comparisons require matched moving captures', 23, MUTED)
save(im, '02-taa-pipeline.png', 'implementation diagram')

# 6: actual pipeline diagram; no fabricated histogram or exposure results.
im = base(6, 'GPU exposure metering', 'Current implementation  /  automatic mode', diagram=True)
card(im, (40, 230, 450, 235), 'HDR scene color', ['Compute luminance', 'Convert to log luminance', 'Accumulate 64 histogram bins'])
card(im, (575, 230, 450, 235), 'Percentile resolve', ['Keep the 10th–90th percentiles', 'Compute mean log luminance', 'Derive EV and clamp to [-8, +8]'])
card(im, (1110, 230, 450, 235), 'Tone mapping', ['Read target EV from the GPU', 'Apply target immediately', 'Convert HDR to display output'])
arrow(im, (495, 345), (565, 345)); arrow(im, (1030, 345), (1100, 345))
card(im, (40, 540, 740, 240), 'Available now', ['GPU histogram and target-EV resolve', 'Manual exposure remains the default', 'Automatic metering is optional'], True)
card(im, (820, 540, 740, 240), 'Still pending', ['Gradual temporal eye adaptation', 'A smooth dark-to-bright transition', 'Broader metering controls'])
text(im, (40, 859), 'Pipeline overview  /  not a measured histogram or an adaptation recording', 24, MUTED)
save(im, '06-exposure-pipeline.png', 'implementation diagram')

# 7: source name identifies the Assimp capture; do not claim FBX was tested.
im = base(7, 'Model import via Assimp', 'Saved glTF material-test capture from the Assimp import path')
panel(im, source('assimp-test-pbr-material.png'), (40, 180, 1520, 700))
text(im, (40, 891), 'This image demonstrates glTF import; it is not an OBJ / FBX compatibility test.', 23, MUTED)
save(im, '07-assimp-import.png')

# 8: distinguish tooling architecture from an actual debugger screenshot.
im = base(8, 'Rendering development tools', 'Controls, profiling and GPU frame inspection', diagram=True)
card(im, (40, 220, 740, 260), 'Dear ImGui', ['Per-pass settings and enable controls', 'Lighting and buffer debug views', 'Ordered CPU / GPU timing trees'], True)
card(im, (820, 220, 740, 260), 'GPU event markers', ['WinPixEventRuntime integration', 'Named GPU execution regions', 'Pass-level frame navigation'], True)
card(im, (40, 540, 740, 260), 'RenderDoc', ['Existing frame-capture integration', 'Inspect passes, resources and bindings', 'Use the captured frame as evidence'])
card(im, (820, 540, 740, 260), 'PIX on Windows', ['GPU frame-capture integration', 'Inspect named GPU events', 'Investigate rendering and frame cost'])
text(im, (40, 861), 'Tooling overview  /  no synthetic timing values or profiler screenshots', 24, MUTED)
save(im, '08-tooling-overview.png', 'implementation diagram')

# Animated comparison uses only saved frames, at an explicitly illustrative speed.
frames = []
for i in range(10):
    im = Image.new('RGB', (1200, 440), BG)
    text(im, (20, 12), 'TAA development comparison  /  captured frame sequence', 26, bold=True)
    for x, version, label in [(20, 'before', 'Earlier TAA'), (610, 'after', 'Updated TAA')]:
        text(im, (x, 58), label, 22, ACCENT)
        pic = source(f'village-taa-{version}/{i:02}.rgba')
        im.paste(pic.resize((570, 321), Image.Resampling.LANCZOS), (x, 94))
    text(im, (20, 418), '10 saved frames / slowed playback / not a performance measurement', 15, MUTED)
    frames.append(im.quantize(colors=192))
frames[0].save(OUT/'02b-taa-saved-sequence.gif', save_all=True, append_images=frames[1:], duration=220, loop=0, optimize=True)
# Keep the GIF as a local review artifact; its visual difference is too weak
# for the recommended upload package.

(OUT/'sources.json').write_text(json.dumps({'source_root': str(SRC), 'capture_revision': 'not established', 'sources': used, 'outputs': outputs}, indent=2), encoding='utf-8')

# Contact sheet for visual QA.
sheet = Image.new('RGB', (1600, 250 * 3), BG)
for i, item in enumerate(outputs):
    if not item['file'].endswith('.png'): continue
    pic = Image.open(OUT/item['file']); pic.thumbnail((510, 220))
    x, y = (i%3)*533, (i//3)*250
    sheet.paste(pic, (x, y)); text(sheet, (x+8, y+223), item['file'], 18)
sheet.save(OUT/'contact-sheet.jpg', quality=92)
print(json.dumps(outputs, indent=2))
