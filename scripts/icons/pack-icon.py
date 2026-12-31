#!/usr/bin/env python3
"""Pack the sizes that generate-icon.swift draws into the macOS bundle icon, the
Windows icon and the snap icon, on macOS, with the system iconutil tool."""

from pathlib import Path
import shutil
import struct
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[2]
ICONS = ROOT / "assets/icons/app"
# Finder, and the Dock while OpenSCP is closed, show macOS's default style.
BUNDLE_STYLE = "macos-light"
# The sizes an iconset holds, each of them also at twice the size.
ICONSET_SIZES = (16, 32, 128, 256, 512)
# Explorer and the taskbar show the standard style; an .ico holds at most
# 256 pixels.
WINDOWS_ICON_SIZES = (16, 24, 32, 48, 64, 128, 256)


def write_windows_icon(output):
    """Pack the standard PNG sizes into an .ico. Windows Vista and later read
    PNG-compressed icon images, so the files go in unchanged."""
    images = [
        (ICONS / f"standard/openscp-{size}.png").read_bytes()
        for size in WINDOWS_ICON_SIZES
    ]
    header = struct.pack("<HHH", 0, 1, len(images))
    entries = b""
    offset = len(header) + 16 * len(images)
    for size, image in zip(WINDOWS_ICON_SIZES, images):
        # A width or height of 0 means 256 pixels.
        dimension = size % 256
        entries += struct.pack("<BBBBHHII", dimension, dimension, 0, 0, 1, 32,
                               len(image), offset)
        offset += len(image)
    output.write_bytes(header + entries + b"".join(images))


def main():
    with tempfile.TemporaryDirectory() as directory:
        iconset = Path(directory) / "OpenSCP.iconset"
        iconset.mkdir()
        for size in ICONSET_SIZES:
            for scale, suffix in ((1, ""), (2, "@2x")):
                shutil.copyfile(
                    ICONS / BUNDLE_STYLE / f"openscp-{scale * size}.png",
                    iconset / f"icon_{size}x{size}{suffix}.png",
                )
        subprocess.run(
            ["iconutil", "-c", "icns", str(iconset),
             "-o", str(ROOT / "assets/macos/OpenSCP.icns")],
            check=True,
        )

    write_windows_icon(ROOT / "assets/windows/OpenSCP.ico")

    # snapcraft reads the icon from the snap project's folder.
    shutil.copyfile(ICONS / "standard/openscp-256.png", ROOT / "packaging/snap/icon.png")


if __name__ == "__main__":
    main()
