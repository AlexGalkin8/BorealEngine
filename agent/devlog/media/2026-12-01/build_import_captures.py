"""Label real Assimp capture readbacks without resizing the rendered images."""
from pathlib import Path
from PIL import Image, ImageDraw, ImageFont
import hashlib, json, shutil, zipfile

OUT = Path(__file__).resolve().parent
ROOT = OUT.parents[3]
SRC = ROOT / 'engine/build/checks'
DEST = OUT / 'import-capture-sources'
DEST.mkdir(exist_ok=True)
paths = json.loads((SRC / 'media-import-data/paths.json').read_text())
records = []
labels = {
    'glb': ('07a-assimp-glb-fresh.png', 'GLB / PBR material test', 'PBR Material Test. by ft-lab / CC0'),
    'obj': ('07b-assimp-obj-fresh.png', 'OBJ / textured mesh', 'Generated torus fixture / OBJ + MTL + checker texture'),
    'fbx': ('07c-assimp-fbx-fresh.png', 'FBX / static mesh', 'Assimp test fixture: phong_cube.fbx / static geometry check'),
}
for mode, (filename, title, credit) in labels.items():
    raw = (SRC / f'media-import-{mode}.rgba').read_bytes()
    assert len(raw) == 1920 * 1080 * 4
    native = Image.frombytes('RGBA', (1920, 1080), raw).convert('RGB')
    native.save(DEST / f'{mode}-native-1920x1080.png', optimize=True)
    stats = json.loads((SRC / f'media-import-{mode}.json').read_text())
    canvas = Image.new('RGB', (1920, 1200), '#0d141d')
    canvas.paste(native, (0, 0))
    draw = ImageDraw.Draw(canvas)
    draw.text((32, 1090), 'BOREALENGINE / ASSIMP / ' + title,
              font=ImageFont.truetype('C:/Windows/Fonts/segoeuib.ttf', 30), fill='#70decf')
    detail = f"{stats['triangles']:,} triangles / {stats['instances']} mesh instances / {credit}"
    draw.text((32, 1143), detail,
              font=ImageFont.truetype('C:/Windows/Fonts/segoeui.ttf', 24), fill='#edf4fb')
    canvas.save(OUT / filename, optimize=True)
    asset = Path(paths[mode])
    records.append(dict(stats, source=str(asset.relative_to(ROOT)),
                        source_sha256=hashlib.sha256(asset.read_bytes()).hexdigest(),
                        readback_sha256=hashlib.sha256(raw).hexdigest(), output=filename))
shutil.copy2(SRC / 'media-import-capture.cpp', DEST / 'capture.cpp')
shutil.copy2(SRC / 'run-media-import-capture.bat', DEST / 'build-and-run.bat')
for filename in ['torus.obj', 'torus.mtl', 'checker.png']:
    shutil.copy2(SRC / 'media-import-data/models' / filename, DEST / filename)
(DEST / 'manifest.json').write_text(json.dumps({
    'captures': records, 'native_resolution': [1920, 1080],
    'settings': {'warmup_frames': 16, 'fxaa': True, 'taa': False,
                 'ssr': False, 'directional_shadows': False, 'auto_exposure': False,
                 'manual_ev': 0, 'fov_degrees': 40},
    'engine_library_sha256': hashlib.sha256((ROOT / 'engine/build/lib/engine/x64/Debug/engine.lib').read_bytes()).hexdigest(),
    'scope': 'Three static asset smoke tests; no full format, animation or material compatibility claim.'
}, indent=2) + '\n', encoding='utf-8')

draft = ROOT / 'agent/devlog/2026-12-01-rendering-progress.md'
text = draft.read_text(encoding='utf-8')
start = text.index('7/8 Assimp')
end = text.index('### Post 8', start)
post = "7/8 Assimp is now BorealEngine's default model importer for glTF/GLB, OBJ, and FBX.\n\nMeshes, materials and node transforms are converted into engine asset data before GPU resource creation.\n\nThree static import tests below. TinyGLTF remains an optional glTF backend."
assert len(post) <= 280
text = text[:start] + post + '\n\nMedia: 07a-assimp-glb-fresh.png, 07b-assimp-obj-fresh.png and 07c-assimp-fbx-fresh.png, in that order. Fresh native 1920 x 1080 renders with a caption strip appended, no render enlargement. GLB material test by ft-lab (CC0), generated textured OBJ torus, and Assimp phong_cube.fbx static fixture. Sources, harness, settings and hashes are in media/2026-12-01/import-capture-sources/. These are individual static import tests, not full format compatibility verification.\n\n' + text[end:]
draft.write_text(text, encoding='utf-8')
readme = OUT / 'README.md'
text = readme.read_text(encoding='utf-8').replace('| 7 | 07-assimp-import.png | An actually tested OBJ/FBX capture, if available |', '| 7 | 07a-assimp-glb-fresh.png; 07b-assimp-obj-fresh.png | 07c-assimp-fbx-fresh.png |')
text = text.replace('- Post 7 shows the material-test glTF asset imported via Assimp. It is not evidence of complete OBJ or FBX compatibility.', '- Post 7 now uses three fresh native 1920 x 1080 Assimp captures: GLB material test (52 instances, 8,134 triangles), textured OBJ torus (1 instance, 3,072 triangles), and FBX cube (1 instance, 12 triangles). Each image appends a caption strip without resizing the render. All three capture processes completed and images were inspected. The GLB is PBR Material Test. by ft-lab, CC0; the OBJ is a generated fixture; the FBX is Assimp test/models/FBX/phong_cube.fbx. Native images, source hashes, fixture and capture harness are in import-capture-sources/. These demonstrate individual static imports, not complete material or animation compatibility. The old 07-assimp-import.png is superseded and excluded from the ZIP.')
readme.write_text(text, encoding='utf-8')
skip = {'03-materials.png','04-pcf-pcss.png','04b-cascaded-shadows.png','05-ssao-filter.png','07-assimp-import.png'}
files = [OUT / x['file'] for x in json.loads((OUT / 'sources.json').read_text())['outputs'] if x['file'].endswith('.png') and x['file'] not in skip]
for pattern in ['02c-*.png','02d-*.png','03d-*.png','03e-*.png','03f-*.png','03g-*.png','04c-*.png','04d-*.png','04e-*.png','04f-*.png','05a-*.png','05b-*.png','06a-*.png','06b-*.png','06c-*.png','07a-*.png','07b-*.png','07c-*.png']:
    files.extend(OUT.glob(pattern))
with zipfile.ZipFile(OUT / 'borealengine-thread-media.zip', 'w', zipfile.ZIP_DEFLATED) as archive:
    for path in sorted(set(files)):
        with Image.open(path) as im: im.verify()
        archive.write(path, path.name)
    archive.write(readme, 'README.md')
print(f'Post: {len(post)} characters; ZIP: {len(set(files))} PNGs')
