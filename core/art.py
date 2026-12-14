"""Home screen art from the game's cover: sce_sys/icon0.png (512x512) and
sce_sys/pic1.png (1920x1080 background while the title is selected)."""
import sys
from PIL import Image, ImageEnhance, ImageFilter, ImageOps

cover = Image.open(sys.argv[1]).convert("RGB")
out = sys.argv[2]

ImageOps.pad(cover, (512, 512), Image.LANCZOS, color=(0, 0, 0)).save(out + "/icon0.png")

back = ImageOps.fit(cover, (1920, 1080), Image.LANCZOS).filter(ImageFilter.GaussianBlur(28))
back = ImageEnhance.Brightness(back).enhance(0.35)
front = ImageOps.contain(cover, (640, 640), Image.LANCZOS)
back.paste(front, (1920 - front.width - 140, (1080 - front.height) // 2))
back.save(out + "/pic1.png")
