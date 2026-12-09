import base64
from io import BytesIO

import httpx
import pytest
from PIL import Image

from xtoimage_bot.media import (
    MAX_AVATAR_DIMENSION,
    MAX_MEDIA_DIMENSION,
    MediaLoader,
    sanitize_image,
)
from xtoimage_bot.models import Media, Post, UserError
from xtoimage_bot.network import API_HOSTS, fetch_bytes, fetch_json, validate_remote_url


@pytest.mark.parametrize(
    "url",
    [
        "http://pbs.twimg.com/a.jpg",
        "https://pbs.twimg.com.evil/a",
        "https://pbs.twimg.com:443/a",
        "https://a@pbs.twimg.com/a",
        "https://localhost/a",
        "https://[::1]/a",
    ],
)
def test_media_ssrf_rejected(url):
    with pytest.raises(UserError):
        validate_remote_url(url, frozenset({"pbs.twimg.com"}))


@pytest.mark.parametrize("status", [301, 302, 307, 401, 403, 404, 429, 500])
async def test_bad_status_and_redirects_never_followed(status):
    requests = []

    def handler(request):
        requests.append(str(request.url))
        return httpx.Response(status, headers={"location": "http://127.0.0.1/secret"})

    async with httpx.AsyncClient(transport=httpx.MockTransport(handler)) as client:
        with pytest.raises(UserError):
            await fetch_json(client, "https://api.fxtwitter.com/2/status/20")
    assert len(requests) == 1


async def test_json_invalid_and_oversized():
    async with httpx.AsyncClient(
        transport=httpx.MockTransport(lambda request: httpx.Response(200, content=b"not json"))
    ) as client:
        with pytest.raises(UserError, match="unreadable"):
            await fetch_json(client, "https://api.x.com/2/tweets/20")
    async with httpx.AsyncClient(
        transport=httpx.MockTransport(lambda request: httpx.Response(200, content=b"x" * 101))
    ) as client:
        with pytest.raises(UserError, match="large"):
            await fetch_bytes(client, "https://api.x.com/2/tweets/20", hosts=API_HOSTS, limit=100)


async def test_network_error_redacts_url():
    def handler(request):
        raise httpx.ConnectError("SECRET-TOKEN https://private.example", request=request)

    async with httpx.AsyncClient(transport=httpx.MockTransport(handler)) as client:
        with pytest.raises(UserError) as error:
            await fetch_json(client, "https://api.x.com/2/tweets/20")
        assert "SECRET" not in str(error.value)


def test_sanitize_png_removes_metadata_and_resizes():
    source = BytesIO()
    Image.new("RGB", (2000, 1000), "coral").save(source, format="PNG")
    result = sanitize_image(source.getvalue())
    assert result.startswith("data:image/png;base64,")
    with pytest.raises(UserError):
        sanitize_image(b'<svg onload="alert(1)">')


async def test_partial_media_failure_preserves_slots():
    source = BytesIO()
    Image.new("RGB", (10, 10), "coral").save(source, format="PNG")

    def handler(request):
        return httpx.Response(200, content=source.getvalue())

    async with httpx.AsyncClient(transport=httpx.MockTransport(handler)) as client:
        post = Post(
            "20",
            "https://x.com/jack/status/20",
            "Jack",
            "jack",
            "Hi",
            media=(Media("https://evil.org/one"), Media("https://pbs.twimg.com/two")),
        )
        assets = await MediaLoader(client).load(post)
        assert assets.media[0] == "" and assets.media[1].startswith("data:image/png;")
        assert len(assets.warnings) == 1


async def test_parent_media_loaded_into_parent_slots():
    source = BytesIO()
    Image.new("RGB", (10, 10), "coral").save(source, format="PNG")
    requested = []

    def handler(request):
        requested.append(request.url.path)
        return httpx.Response(200, content=source.getvalue())

    async with httpx.AsyncClient(transport=httpx.MockTransport(handler)) as client:
        parent = Post(
            "19",
            "https://x.com/a/status/19",
            "A",
            "a",
            "Parent",
            avatar_url="https://pbs.twimg.com/parent-avatar",
            media=(Media("https://pbs.twimg.com/parent-one"), Media("https://evil.org/x")),
        )
        post = Post("20", "https://x.com/jack/status/20", "Jack", "jack", "Hi", parent=parent)
        assets = await MediaLoader(client).load(post)
    assert assets.parent_avatar.startswith("data:image/png;")
    assert assets.parent_media[0].startswith("data:image/png;") and assets.parent_media[1] == ""
    assert assets.media == () and assets.quote_media == ()
    assert "/parent-one" in requested and len(assets.warnings) == 1


def test_sanitize_jpeg_draft_preserves_exif_orientation_and_strips_exif():
    img = Image.new("RGB", (2048, 1024), "white")
    img.paste((255, 0, 0), (0, 0, 200, 200))
    exif = img.getexif()
    exif[274] = 6  # Rotate 90 degrees CW
    buf = BytesIO()
    img.save(buf, format="JPEG", exif=exif, quality=90)

    uri = sanitize_image(buf.getvalue())
    raw = base64.b64decode(uri.split(",", 1)[1])
    with Image.open(BytesIO(raw)) as out:
        assert out.size == (480, MAX_MEDIA_DIMENSION)
        assert out.getpixel((out.width - 5, 5))[0] > 200
        assert not out.getexif()


async def test_media_loader_deduplicates_urls_and_caps_avatar_size():
    photo = BytesIO()
    Image.new("RGB", (1200, 1200), "teal").save(photo, format="PNG")
    raw = photo.getvalue()
    requested: list[str] = []

    def handler(request: httpx.Request) -> httpx.Response:
        requested.append(request.url.path)
        return httpx.Response(200, content=raw)

    avatar_url = "https://pbs.twimg.com/avatar.png"
    media_url = "https://pbs.twimg.com/photo.png"
    parent = Post("19", "https://x.com/a/status/19", "A", "a", "P", avatar_url=avatar_url)
    post = Post(
        "20",
        "https://x.com/a/status/20",
        "A",
        "a",
        "Hi",
        avatar_url=avatar_url,
        media=(Media(media_url),),
        parent=parent,
    )
    async with httpx.AsyncClient(transport=httpx.MockTransport(handler)) as client:
        assets = await MediaLoader(client).load(post)

    assert requested.count("/avatar.png") == 1
    assert requested.count("/photo.png") == 1
    assert assets.avatar == assets.parent_avatar
    with Image.open(BytesIO(base64.b64decode(assets.avatar.split(",", 1)[1]))) as av:
        assert max(av.size) == MAX_AVATAR_DIMENSION
    with Image.open(BytesIO(base64.b64decode(assets.media[0].split(",", 1)[1]))) as med:
        assert max(med.size) == MAX_MEDIA_DIMENSION


@pytest.mark.parametrize("mode", ["RGB", "L", "P"])
def test_sanitize_preserves_png_trns_transparency(mode):
    if mode == "RGB":
        img = Image.new("RGB", (64, 64), (255, 0, 255))
        transparency = (255, 0, 255)
    elif mode == "L":
        img = Image.new("L", (64, 64), 128)
        transparency = 128
    else:
        img = Image.new("P", (64, 64), 0)
        img.putpalette([255, 0, 0, 0, 255, 0] + [0] * 762)
        transparency = 0
    buf = BytesIO()
    img.save(buf, format="PNG", transparency=transparency)

    uri = sanitize_image(buf.getvalue())
    with Image.open(BytesIO(base64.b64decode(uri.split(",", 1)[1]))) as out:
        assert out.mode == "RGBA"
        assert out.getpixel((0, 0))[3] == 0


async def test_media_loader_holds_permit_until_decoder_exits_on_cancel(monkeypatch):
    import asyncio
    import threading

    import xtoimage_bot.media as media_mod

    loop = asyncio.get_running_loop()
    started = asyncio.Event()
    release = threading.Event()

    def slow_sanitize(raw: bytes, *, max_dimension: int = MAX_MEDIA_DIMENSION) -> str:
        loop.call_soon_threadsafe(started.set)
        release.wait(timeout=5)
        return "data:image/png;base64,AAAA"

    monkeypatch.setattr(media_mod, "sanitize_image", slow_sanitize)
    client = httpx.AsyncClient(
        transport=httpx.MockTransport(lambda req: httpx.Response(200, content=b"img"))
    )
    async with client:
        loader = MediaLoader(client)
        loader._slots = asyncio.Semaphore(1)
        post = Post(
            "20",
            "https://x.com/a/status/20",
            "A",
            "a",
            "Hi",
            media=(Media("https://pbs.twimg.com/a.jpg"),),
        )
        task = asyncio.create_task(loader.load(post))
        await started.wait()
        task.cancel()
        with pytest.raises(asyncio.CancelledError):
            await task
        # Permit stays held while the worker thread is still inside sanitize_image.
        assert loader._slots.locked()
        release.set()
        async with asyncio.timeout(2):
            await loader._slots.acquire()
            loader._slots.release()
