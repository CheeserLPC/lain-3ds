import os
import shutil
import subprocess
import sys
import wave
from pathlib import Path
from PIL import Image, ImageDraw

ROOT = Path(__file__).resolve().parents[1]
ELF = ROOT / "build-3ds" / "lain.elf"
RSF = ROOT / "platform" / "3ds" / "lain.rsf"
ART_DIR = ROOT / "build-3ds" / "cia_art"
OUT_CIA = ROOT / "build-3ds" / "lain.cia"


def find_tool(name: str, env_var: str) -> Path:
    env_path = os.environ.get(env_var)
    if env_path:
        p = Path(env_path)
        if p.exists():
            return p

    found = shutil.which(name)
    if found:
        return Path(found)

    devkitpro = os.environ.get("DEVKITPRO")
    if devkitpro:
        for ext in (".exe", ""):
            candidate = Path(devkitpro) / "tools" / "bin" / f"{name}{ext}"
            if candidate.exists():
                return candidate

    raise FileNotFoundError(
        f"Could not find {name}. Add it to PATH or set {env_var}=/path/to/{name}."
    )


def generate_art(out_dir: Path):
    out_dir.mkdir(parents=True, exist_ok=True)
    icon_png = out_dir / "icon.png"
    banner_png = out_dir / "banner.png"
    banner_wav = out_dir / "banner.wav"

    # Minimal Cyberia/Wired themed 48x48 icon
    im = Image.new("RGBA", (48, 48), (12, 14, 22, 255))
    d = ImageDraw.Draw(im)
    d.rectangle([2, 2, 45, 45], outline=(190, 90, 40, 255), width=2)
    d.line([(24, 6), (24, 41)], fill=(90, 180, 120, 255), width=1)
    d.line([(6, 24), (41, 24)], fill=(90, 180, 120, 255), width=1)
    d.text((12, 18), "LAIN", fill=(235, 235, 240, 255))
    im.save(icon_png)

    # 256x128 HOME Menu banner
    b = Image.new("RGBA", (256, 128), (10, 12, 18, 255))
    bd = ImageDraw.Draw(b)
    bd.rectangle([6, 6, 249, 121], outline=(190, 90, 40, 255), width=2)
    bd.line([(128, 12), (128, 115)], fill=(45, 110, 75, 255), width=1)
    bd.line([(14, 64), (241, 64)], fill=(45, 110, 75, 255), width=1)
    bd.text((54, 46), "SERIAL EXPERIMENTS LAIN", fill=(240, 240, 245, 255))
    bd.text((88, 72), "New 3DS Port", fill=(180, 195, 210, 255))
    b.save(banner_png)

    # 0.5s silent 16-bit stereo WAV
    with wave.open(str(banner_wav), "wb") as w:
        w.setnchannels(2)
        w.setsampwidth(2)
        w.setframerate(32730)
        w.writeframes(bytes(4 * (32730 // 2)))

    return icon_png, banner_png, banner_wav


def main():
    if not ELF.exists():
        print(f"Missing {ELF}; build .3dsx/.elf first.", file=sys.stderr)
        sys.exit(1)

    bannertool = find_tool("bannertool", "BANNERTOOL")
    makerom = find_tool("makerom", "MAKEROM")

    icon_png, banner_png, banner_wav = generate_art(ART_DIR)
    icon_icn = ART_DIR / "icon.icn"
    banner_bnr = ART_DIR / "banner.bnr"

    subprocess.run([str(bannertool), "makebanner", "-i", str(banner_png), "-a", str(banner_wav), "-o", str(banner_bnr)], check=True)
    subprocess.run([
        str(bannertool), "makesmdh",
        "-s", "Serial Experiments Lain",
        "-l", "Serial Experiments Lain (New 3DS)",
        "-p", "CheeserLPC",
        "-i", str(icon_png),
        "-o", str(icon_icn),
    ], check=True)
    subprocess.run([
        str(makerom), "-f", "cia",
        "-o", str(OUT_CIA),
        "-elf", str(ELF),
        "-rsf", str(RSF),
        "-icon", str(icon_icn),
        "-banner", str(banner_bnr),
    ], check=True)
    print(f"Created {OUT_CIA} ({OUT_CIA.stat().st_size} bytes)")


if __name__ == "__main__":
    main()
