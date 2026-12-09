"""/video: play a post's clip inside its rendered card, composited by a local ffmpeg.

ffmpeg only ever reads two local temporary files: the PNG card we rendered and an MP4
downloaded from X's video CDN. The MP4 demuxer is forced (no format probing, so no HLS
playlists or other protocols) and only the `file` protocol is allowed.
"""

from __future__ import annotations

import asyncio
import os
import shutil
import tempfile
from collections.abc import Callable
from contextlib import suppress
from dataclasses import dataclass
from pathlib import Path
from typing import Any

from .models import Frame, Media, Post, UserError
from .render import LiveSection, LiveSlot

MAX_SECONDS = 60
MAX_OUTPUT_HEIGHT = 1920
MAX_OUTPUT_BYTES = 48_000_000
FFMPEG_TIMEOUT_SECONDS = 150
FPS = 30
_FAILED = "I couldn’t make a video from this post. Try again, or send the link alone for an image."


@dataclass(frozen=True)
class LiveMedia:
    slot: LiveSlot
    media: Media


@dataclass(frozen=True)
class Video:
    data: bytes
    width: int
    height: int


def find_live_media(post: Post) -> LiveMedia | None:
    """The first video or GIF: in the post itself, then its quoted post, then its parent.

    One with a downloadable MP4 wins; otherwise the first one is returned so the caller
    can explain that it can't be played.
    """
    sections: tuple[tuple[LiveSection, Post | None], ...] = (
        ("post", post),
        ("quote", post.quote),
        ("parent", post.parent),
    )
    found = [
        LiveMedia((section, index), media)
        for section, item in sections
        if item is not None
        for index, media in enumerate(item.media[:4])
        if media.kind == "video"
    ]
    return next((live for live in found if live.media.video_url), found[0] if found else None)


def count_videos(post: Post) -> int:
    return sum(
        1
        for item in (post, post.quote, post.parent)
        if item is not None
        for media in item.media[:4]
        if media.kind == "video"
    )


def _even(value: float) -> int:
    return max(2, int(value) // 2 * 2)


def ffmpeg_arguments(
    frame: Frame, card: str, cover: str, source: str, output: str, *, audio: bool
) -> list[str]:
    """Build the ffmpeg command line. Every value in it is a number we computed.

    Card and cover are decoded and scaled once in YUV before looping, so ffmpeg never
    re-decodes PNGs or re-scales the full card on every frame.
    """
    slot, region = frame.slot, frame.region
    scale = min(1.0, MAX_OUTPUT_HEIGHT / frame.height)
    width, height = _even(frame.width * scale), _even(frame.height * scale)
    sx, sy = width / frame.width, height / frame.height
    slot_x = max(0, min(width - 2, round(slot.x * sx)))
    slot_y = max(0, min(height - 2, round(slot.y * sy)))
    slot_w = max(2, min(width - slot_x, round(slot.width * sx)))
    slot_h = max(2, min(height - slot_y, round(slot.height * sy)))
    reg_x = max(0, min(width - 1, round(region.x * sx)))
    reg_y = max(0, min(height - 1, round(region.y * sy)))
    reg_w = max(1, min(width - reg_x, round(region.width * sx)))
    reg_h = max(1, min(height - reg_y, round(region.height * sy)))
    graph = (
        f"[0:v]scale={width}:{height}:flags=lanczos,setsar=1,format=yuv420p,"
        f"loop=loop=-1:size=1:start=0,fps={FPS}[bg];"
        f"[1:v]fps={FPS},scale=w={slot_w}:h={slot_h}"
        ":force_original_aspect_ratio=decrease:flags=bilinear,setsar=1,format=yuv420p[clip];"
        f"[bg][clip]overlay=x={slot_x}+({slot_w}-w)/2:y={slot_y}+({slot_h}-h)/2"
        ":shortest=1:eof_action=endall:format=yuv420[playing];"
        # The cover is a single pre-scaled frame; overlay repeats it for the whole clip.
        f"[2:v]scale={reg_w}:{reg_h}:flags=lanczos,format=yuva420p[cov];"
        f"[playing][cov]overlay=x={reg_x}:y={reg_y}:eof_action=repeat:format=yuv420[out]"
    )
    arguments = [
        "-nostdin",
        "-hide_banner",
        "-loglevel",
        "error",
        "-y",
        # Input 0: the rendered card, decoded once and looped in memory in the filter graph.
        "-protocol_whitelist",
        "file",
        "-f",
        "image2",
        "-i",
        card,
        # Input 1: the downloaded clip, trimmed to MAX_SECONDS.
        "-protocol_whitelist",
        "file",
        "-f",
        "mov",
        "-t",
        str(MAX_SECONDS),
        "-i",
        source,
        # Input 2: the cover, one frame.
        "-protocol_whitelist",
        "file",
        "-f",
        "image2",
        "-i",
        cover,
        "-filter_complex",
        graph,
        "-map",
        "[out]",
    ]
    if audio:
        arguments += ["-map", "1:a:0?", "-c:a", "aac", "-b:a", "128k", "-ac", "2"]
    else:
        arguments += ["-an"]
    arguments += [
        "-c:v",
        "libx264",
        "-preset",
        "veryfast",
        "-x264-params",
        "bframes=0",
        "-crf",
        "23",
        # Caps the size: 60 s at 4 Mbit/s plus audio stays well under Telegram's 50 MB.
        "-maxrate",
        "4M",
        "-bufsize",
        "8M",
        "-r",
        str(FPS),
        "-t",
        str(MAX_SECONDS),
        "-threads",
        "2",
        "-movflags",
        "+faststart",
        "-map_metadata",
        "-1",
        "-f",
        "mp4",
        output,
    ]
    return arguments


def _write_inputs(card: Path, cover: Path, clip: Path, frame: Frame, source: bytes) -> None:
    card.write_bytes(frame.png)
    cover.write_bytes(frame.cover)
    clip.write_bytes(source)


def _read_output(output: Path) -> bytes:
    try:
        size = output.stat().st_size
    except OSError:
        raise UserError(_FAILED) from None
    if size == 0:
        raise UserError(_FAILED)
    if size > MAX_OUTPUT_BYTES:
        raise UserError("This video is too large to send. Try /image instead.")
    return output.read_bytes()


async def _run_in_thread[T](func: Callable[..., T], *args: Any) -> T:
    """Run a blocking file op in a thread and wait for it before leaving the temp dir."""
    loop = asyncio.get_running_loop()
    future = loop.run_in_executor(None, func, *args)
    cancelled: asyncio.CancelledError | None = None
    while True:
        try:
            result = await asyncio.shield(future)
        except asyncio.CancelledError as exc:
            cancelled = exc
            continue
        except Exception:
            if cancelled is not None:
                raise cancelled from None
            raise
        if cancelled is not None:
            raise cancelled
        return result


class VideoComposer:
    """Runs one ffmpeg job at a time; temporary files are deleted after each job."""

    def __init__(self, executable_path: str | None = None) -> None:
        configured = executable_path or os.getenv("FFMPEG_EXECUTABLE_PATH") or None
        self.executable = configured or shutil.which("ffmpeg")
        self._slots = asyncio.Semaphore(1)

    @property
    def available(self) -> bool:
        return bool(self.executable)

    async def compose(self, frame: Frame, source: bytes, *, audio: bool = True) -> Video:
        if not self.executable:
            raise UserError("Video rendering isn’t set up on this bot.")
        async with self._slots:
            with tempfile.TemporaryDirectory(prefix="xtoimage-") as directory:
                folder = Path(directory)
                card, cover = folder / "card.png", folder / "cover.png"
                clip, output = folder / "in.mp4", folder / "out.mp4"
                await _run_in_thread(_write_inputs, card, cover, clip, frame, source)
                arguments = ffmpeg_arguments(
                    frame, str(card), str(cover), str(clip), str(output), audio=audio
                )
                await self._run(arguments)
                data = await _run_in_thread(_read_output, output)
        scale = min(1.0, MAX_OUTPUT_HEIGHT / frame.height)
        return Video(data, _even(frame.width * scale), _even(frame.height * scale))

    async def _run(self, arguments: list[str]) -> None:
        assert self.executable is not None
        process = await asyncio.create_subprocess_exec(
            self.executable,
            *arguments,
            stdin=asyncio.subprocess.DEVNULL,
            stdout=asyncio.subprocess.DEVNULL,
            # Never logged: ffmpeg errors can echo file names and stream metadata.
            stderr=asyncio.subprocess.DEVNULL,
        )
        try:
            async with asyncio.timeout(FFMPEG_TIMEOUT_SECONDS):
                code = await process.wait()
        except TimeoutError:
            with suppress(ProcessLookupError):
                process.kill()
            await process.wait()
            raise UserError("This video took too long to prepare. Please try again.") from None
        except asyncio.CancelledError:
            with suppress(ProcessLookupError):
                process.kill()
            with suppress(Exception):
                await asyncio.shield(process.wait())
            raise
        if code != 0:
            raise UserError(_FAILED)
