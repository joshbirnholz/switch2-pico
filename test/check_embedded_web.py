"""Check the final firmware image, catching linker/optimizer removal of the UI."""
from pathlib import Path
import sys
import zlib

GZIP = b"\x1f\x8b\x08"
page = Path(__file__).resolve().parents[1] / "web" / "index.html"
image = Path(sys.argv[1])
expected = page.read_bytes()
data = image.read_bytes()


def embedded_size():
    """Size of the gzip data in the image that unpacks to the page, or None."""
    at = data.find(GZIP)
    while at >= 0:
        unpack = zlib.decompressobj(wbits=31)
        try:
            if unpack.decompress(data[at:]) == expected and unpack.eof:
                return len(data) - at - len(unpack.unused_data)
        except zlib.error:
            pass
        at = data.find(GZIP, at + 1)
    return None


size = embedded_size()
if size is None:
    raise SystemExit(f"{image}: embedded configuration page is missing or outdated")
print(f"{image}: embedded web page verified ({len(expected)} bytes, {size} compressed)")
