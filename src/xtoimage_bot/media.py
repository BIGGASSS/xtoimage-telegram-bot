"""Download allowlisted images and re-encode them before browser rendering."""

import asyncio
import base64
from contextlib import suppress
from functools import partial
from io import BytesIO

import httpx
from PIL import Image, ImageOps, UnidentifiedImageError

from .models import Post, RenderAssets, UserError
from .network import MEDIA_HOSTS, VIDEO_HOSTS, fetch_bytes

MAX_PIXELS = 16_000_000
MAX_BYTES = 8_000_000
MAX_VIDEO_BYTES = 40_000_000
# Card content is 960 px wide and avatars are at most 84 px (2x headroom for crisp scaling).
MAX_MEDIA_DIMENSION = 960
MAX_AVATAR_DIMENSION = 168
_VIDEO_FAILED = "The video could not be downloaded. Please try again later."
_VIDEO_TOO_LARGE = "This video is too large to download. Try /image instead."


def sanitize_image(raw: bytes, *, max_dimension: int = MAX_MEDIA_DIMENSION) -> str:
    try:
        with Image.open(BytesIO(raw)) as source:
            if source.width * source.height > MAX_PIXELS or source.format not in {
                "JPEG",
                "PNG",
                "WEBP",
                "GIF",
            }:
                raise UserError("An attached image is too large or unsupported.")
            source.seek(0)
            if source.format == "JPEG" and max(source.width, source.height) > max_dimension:
                source.draft("RGB", (max_dimension, max_dimension))
            ImageOps.exif_transpose(source, in_place=True)
            if "transparency" in source.info:
                image = source.convert("RGBA")
            elif source.mode == "RGB":
                image = source
            else:
                image = source.convert("RGB")
            if image.width > max_dimension or image.height > max_dimension:
                image.thumbnail(
                    (max_dimension, max_dimension),
                    Image.Resampling.BILINEAR,
                    reducing_gap=2.0,
                )
            image.info.clear()
            output = BytesIO()
            image.save(output, format="PNG", compress_level=1)
            return "data:image/png;base64," + base64.b64encode(output.getvalue()).decode("ascii")
    except (UnidentifiedImageError, OSError, ValueError, Image.DecompressionBombError):
        raise UserError("An attached image could not be decoded safely.") from None


class MediaLoader:
    def __init__(self, client: httpx.AsyncClient) -> None:
        self.client = client
        self._slots = asyncio.Semaphore(8)

    async def load_video(self, url: str) -> bytes:
        """Download one MP4 for /video. ffmpeg decodes it later with its MP4 demuxer only."""
        try:
            raw = await fetch_bytes(
                self.client, url, hosts=VIDEO_HOSTS, limit=MAX_VIDEO_BYTES, time_limit=60
            )
        except UserError as error:
            large = "too large" in str(error)
            raise UserError(_VIDEO_TOO_LARGE if large else _VIDEO_FAILED) from None
        # Every MP4 starts with an `ftyp` box.
        if len(raw) < 12 or raw[4:8] != b"ftyp":
            raise UserError(_VIDEO_FAILED)
        return raw

    async def load(self, post: Post) -> RenderAssets:
        warnings: list[str] = []
        inflight: dict[tuple[str, int], asyncio.Task[str]] = {}

        async def fetch_and_sanitize(url: str, max_dimension: int) -> str:
            await self._slots.acquire()
            released = False
            try:
                raw = await fetch_bytes(self.client, url, hosts=MEDIA_HOSTS, limit=MAX_BYTES)
                loop = asyncio.get_running_loop()
                future = loop.run_in_executor(
                    None, partial(sanitize_image, raw, max_dimension=max_dimension)
                )

                def _release(done: asyncio.Future[str]) -> None:
                    if not done.cancelled():
                        with suppress(Exception):
                            done.exception()
                    self._slots.release()

                future.add_done_callback(_release)
                released = True
                return await asyncio.shield(future)
            finally:
                if not released:
                    self._slots.release()

        async def one(url: str, *, attachment: bool = False) -> str:
            if not url:
                if attachment:
                    warnings.append("Some media could not be loaded; placeholders are shown.")
                return ""
            max_dimension = MAX_MEDIA_DIMENSION if attachment else MAX_AVATAR_DIMENSION
            key = (url, max_dimension)
            task = inflight.get(key)
            if task is None:
                task = asyncio.create_task(fetch_and_sanitize(url, max_dimension))
                inflight[key] = task
            try:
                return await task
            except UserError:
                if attachment:
                    warnings.append("Some media could not be loaded; placeholders are shown.")
                return ""

        quote = post.quote
        parent = post.parent
        tasks = [
            one(post.avatar_url),
            *(one(m.url, attachment=True) for m in post.media),
            one(quote.avatar_url) if quote else _empty(),
            *(one(m.url, attachment=True) for m in (quote.media if quote else ())),
            one(parent.avatar_url) if parent else _empty(),
            *(one(m.url, attachment=True) for m in (parent.media if parent else ())),
        ]
        try:
            results = await asyncio.gather(*tasks)
        except BaseException:
            for task in inflight.values():
                if not task.done():
                    task.cancel()
            for task in inflight.values():
                with suppress(BaseException):
                    await task
            raise

        cursor = 0
        avatar = results[cursor]
        cursor += 1
        media_end = cursor + len(post.media)
        media = tuple(results[cursor:media_end])
        cursor = media_end

        quote_avatar = results[cursor]
        cursor += 1
        quote_len = len(quote.media) if quote else 0
        quote_media = tuple(results[cursor : cursor + quote_len])
        cursor += quote_len

        parent_avatar = results[cursor]
        cursor += 1
        parent_media = tuple(results[cursor:])
        return RenderAssets(
            avatar=avatar,
            media=media,
            quote_avatar=quote_avatar,
            quote_media=quote_media,
            parent_avatar=parent_avatar,
            parent_media=parent_media,
            warnings=tuple(dict.fromkeys(warnings)),
        )


async def _empty() -> str:
    return ""
