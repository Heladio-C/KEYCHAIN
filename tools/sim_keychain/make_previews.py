"""Turn the simulator's frames (PPM) into PNGs and one contact sheet.
    python tools/sim_keychain/make_previews.py build/frames"""
import glob, os, sys
from PIL import Image, ImageDraw

folder = sys.argv[1] if len(sys.argv) > 1 else "build/frames"
paths = sorted(glob.glob(os.path.join(folder, "*.ppm")))
for p in paths:
    Image.open(p).save(p[:-4] + ".png")
cols, scale, pad = 3, 2, 24
tiles = [Image.open(p).resize((320 * scale, 170 * scale), Image.NEAREST) for p in paths]
rows = (len(tiles) + cols - 1) // cols
sheet = Image.new("RGB", (cols * (320 * scale + 12) + 12, rows * (170 * scale + pad + 12) + 12), (40, 40, 44))
d = ImageDraw.Draw(sheet)
for i, (t, p) in enumerate(zip(tiles, paths)):
    x = 12 + (i % cols) * (320 * scale + 12)
    y = 12 + (i // cols) * (170 * scale + pad + 12)
    d.text((x, y), os.path.basename(p)[:-4], fill=(200, 200, 200))
    sheet.paste(t, (x, y + pad))
sheet.save(os.path.join(folder, "contact_sheet.png"))
print(len(paths), "frames ->", os.path.join(folder, "contact_sheet.png"))
