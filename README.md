# X to Image · Telegram bot

Send a public X or Twitter post link to your bot. It replies with a 1080 px wide card, the original link and an **Open original post** button. Use `/file` for a lossless PNG or `/video` to play a clip inside the card.

<p align="center">
  <img src="docs/examples/image-rich-light.png" alt="Light card with a photo, a video preview and a quoted post" width="49%">
  <img src="docs/examples/reply-dark.png" alt="Dark card with the replied-to post above the reply" width="49%">
</p>
<p align="center">
  <img src="docs/examples/text-only-dark.png" alt="Dark text card with mixed-script text" width="70%">
</p>

These are fictional examples. Run `make demo` to regenerate them offline.

The bot is written in [Blood](https://github.com/anomalyco/blood). It uses the Telegram Bot API directly over libcurl and draws cards with Pango and Cairo. No browser, Python runtime, database, inbound port or webhook is required. Blood is pre-alpha; the project pins **0.0.23**. The bot uses the system TLS stack through libcurl, not Blood’s experimental TLS implementation.

## Build and run

On Linux, install [Blood 0.0.23](https://github.com/anomalyco/blood/releases/tag/v0.0.23) and put `blood` on `PATH`. Keep the extracted `std-store` beside the compiler. You also need Clang 16+, Make, pkg-config, libcurl 7.85+, Pango 1.50+, Cairo, libpng, libjpeg-turbo, libwebp and giflib. For example, on Ubuntu 24.04:

```sh
sudo apt install build-essential clang pkg-config ca-certificates libcurl4-openssl-dev \
  libpango1.0-dev libcairo2-dev libpng-dev libjpeg-turbo8-dev libwebp-dev libgif-dev \
  fonts-noto-core fonts-noto-color-emoji fonts-noto-cjk ffmpeg
make
```

For faster high-quality image downscaling, install `libstb-dev` **before building** on systems that ship `stb/stb_image_resize2.h` (e.g. Debian 13). The build uses its separable Catmull–Rom filter when available and otherwise keeps Cairo’s best filter. Run `make clean` if you change headers after building.

The executable is `build/xtoimage-bot`. Keep the shared libraries and fonts installed on the target host. `ffmpeg` with libx264 and AAC is optional; without it the bot explains that `/video` is unavailable.

1. Create a bot with [@BotFather](https://t.me/BotFather). Keep the token private.
2. Copy `.env.example` to `.env`, run `chmod 600 .env` and set `TELEGRAM_BOT_TOKEN`.
3. Set `ALLOWED_USER_IDS` to your numeric Telegram ID. If you don’t know it, start the bot, send `/id`, then set the ID and restart. **An empty list admits anyone in private chats.**
4. Run as an unprivileged user. The bot reads environment variables, not `.env` itself. For a trusted shell-compatible file:

```sh
(set -a; . ./.env; exec ./build/xtoimage-bot)
```

Run only one poller per token. Startup checks for an existing webhook and refuses to remove it. If migrating, stop the old bot first. Existing environment settings still work; `CHROMIUM_EXECUTABLE_PATH` is no longer needed.

### systemd

The [example service](xtoimage-bot.service) runs as a dynamic user with a private temporary directory, no capabilities and a read-only system. Install the executable and your **filled-in** environment file:

```sh
sudo install -m 0755 build/xtoimage-bot /usr/local/bin/xtoimage-bot
sudo install -o root -g root -m 0600 .env /etc/xtoimage-bot.env
sudo install -m 0644 xtoimage-bot.service /etc/systemd/system/
sudo systemctl daemon-reload
sudo systemctl enable --now xtoimage-bot.service
sudo journalctl -u xtoimage-bot.service -f
```

Use plain `KEY=value` assignments for `EnvironmentFile`. Restart the service after changing settings. For file-based secrets, use systemd `LoadCredential=` and set the appropriate `_FILE` variable to `%d/<credential-name>` with `Environment=` in the unit, not in the environment file. Leave the corresponding token value empty.

## Commands

| Command | Result |
| --- | --- |
| A link or `/image <URL>` | Photo, falling back to a document for large or rejected images |
| `/file <URL>` | Original PNG without Telegram photo compression |
| `/video <URL>` | Video or looping silent GIF animation inside the card |
| `/theme light` or `/theme dark` | Your theme until restart |
| `/id` | Your Telegram user ID, even before you’re on the allowlist |
| `/privacy` | How links and results are handled |
| `/help`, `/start` | Usage and limits |

Send one literal `x.com` or `twitter.com` status URL, including mobile, `www`, `/i/status/` and `/i/web/status/` forms. Cards show the author, avatar, text, timestamp, reply/repost/like counts, up to four photos or video previews, one quote and the direct parent of a reply. A missing attachment becomes a placeholder. Longer threads, polls, articles, link previews and nested quotes aren’t fully reproduced. The caption notes omissions. Posts over 12,000 characters or cards taller than 6,000 px are rejected rather than cropped.

Media rows follow the images’ display aspect ratios, including EXIF rotation. Paired images share a height and divide the row proportionally. Very tall images get a narrower, centered frame. If the card would exceed 6,000 px, the renderer tries smaller rows before rejecting it. For small text in screenshots, use `/file` to avoid Telegram’s photo compression.

`/video` chooses the first playable video or GIF in the main post, then the quote, then the parent. The playing tile uses the downloaded clip’s display proportions, including rotation and non-square pixels, even if the thumbnail is missing or cropped. If probing is unavailable, the renderer falls back to the thumbnail or a default slot. Other clips stay still.

The bot prefers the best MP4 up to 2.5 Mbit/s that fits the download budget. Downloads are capped at 40 MB. Lanczos scaling and H.264 CRF 20 preserve detail within the 4 Mbit/s video rate limit. Videos keep their sound; GIFs are muted. The output is limited to 60 seconds and 1920 px tall. The caption notes trimming when duration metadata is available.

## Providers and settings

The default [FxEmbed v2 status API](https://docs.fxembed.com/api/twitter/operations/2statusid/) needs no X account. It’s an unofficial service with its own rate limits and uptime. Replies trigger one extra lookup. If that fails, the reply still renders. The bot prefers display text over hidden media and quote URLs.

For the official API, set `POST_PROVIDER=x_api` and `X_BEARER_TOKEN` using your own [X developer access](https://docs.x.com/x-api/introduction). This uses the referenced-post expansion for replies. The adapter accepts current and legacy response shapes and never falls back to FxEmbed. It’s tested with fixtures, not live credentials.

| Variable | Default | Meaning |
| --- | --- | --- |
| `TELEGRAM_BOT_TOKEN` or `TELEGRAM_BOT_TOKEN_FILE` | required | Bot token or path to a file containing it, not both |
| `POST_PROVIDER` | `fxtwitter` | `fxtwitter` or `x_api` |
| `X_BEARER_TOKEN` or `X_BEARER_TOKEN_FILE` | empty | Required for `x_api` |
| `ALLOWED_USER_IDS` | empty | Comma-separated positive Telegram IDs |
| `PRIVATE_CHATS_ONLY` | `true` | Set to `false` to allow groups |
| `DEFAULT_THEME` | `light` | `light` or `dark` |
| `USER_COOLDOWN_SECONDS` | `10` | Per-user conversion interval, 1–3600 |
| `MAX_CONCURRENCY` | `2` | Legacy ceiling, validated as 1–4. As before, the poller processes one update at a time. |
| `FFMPEG_EXECUTABLE_PATH` | `ffmpeg` on `PATH` | Optional override for `/video` |

## Privacy and limits

- Submitted links are parsed for IDs, never opened. Only the selected provider receives the ID. Media must come from `pbs.twimg.com` or, for clips, `video.twimg.com` over HTTPS. Redirects are disabled. libcurl respects `HTTPS_PROXY` and `ALL_PROXY`.
- Provider responses are capped at 2 MB, images at 8 MB and 16 megapixels. The decoder accepts JPEG, PNG, WebP and GIF. Only pixels and plain text are drawn, not markup or source metadata. Keep system codecs updated.
- Polls request up to 32 updates. Within a conversion, transfers share a connection pool and duplicate media URLs are fetched once. Requests have a 20-second budget (60 for MP4 downloads). The conversion budget is 90 seconds for images and 240 for videos.
- ffmpeg only reads local files with explicit input formats. A private workspace holds the card, mask, clip and result temporarily and is removed after encoding. Private temporary directories may still be disk-backed.
- A repeat in the same chat can reuse a Telegram file ID. The bot still checks the provider and downloads the media each time. It keeps up to 32 file IDs, delivery metadata and SHA-256 fingerprints of the chat, theme, mode, post and asset inputs in memory until eviction or restart. It does not cache the media or post text. A changed input triggers a fresh render.
- No image archive or public gallery is kept. Themes and cooldowns are each capped at 10,000 users in memory. Logs omit tokens, URLs, message text and raw service errors. Results travel through Telegram; upstream services have their own retention policies.

Only share content you have permission to reuse, and keep attribution. Snapshots don’t track edits or deletions. See X’s [display requirements](https://docs.x.com/developer-terms/display-requirements), [developer guidelines](https://docs.x.com/developer-terms/developer-policy) and [terms](https://x.com/en/tos). Inspired by the link-to-image flow at xtoimage.com; this implementation is independent of that site, Telegram, X and FxEmbed.

## Development and performance

```sh
make check   # Blood checks and lint
make test    # native decoder tests and Blood release tests; ffmpeg tests run if installed
make demo    # regenerate the three README cards
make bench   # median warm render time for each card
make bench-video  # 3 compositions per synthetic 6-second video/GIF (requires ffmpeg)
```

`main.blood` connects polling and delivery (`telegram.blood`), command and access checks (`commands.blood`, `urls.blood`, `config.blood`), provider normalization (`providers.blood`), downloads (`network.blood`, `http.blood`), layout (`render.blood`) and compositing (`video.blood`). `native/` binds libcurl, drawing primitives and codecs. Tests use a fake transport, local fixtures and synthetic clips; no credentials or external requests are needed.

On a Ryzen 7 7735H running Linux, these were the median times for 20 renders after one warmup per card, compared with the Chromium renderer at `fe2194a`:

| Fixture | Before | Blood |
| --- | ---: | ---: |
| Text only, dark | 50.1 ms | 6.5 ms |
| Reply with image, dark | 50.2 ms | 17.4 ms |
| Images and quote, light | 50.5 ms | 67.6 ms |

These historical results use Cairo’s highest-quality downscaling filter. The benchmark starts with the same fictional posts and in-memory PNG artwork and ends with an encoded card. It excludes process startup, disk I/O, network traffic, Telegram delivery and video encoding. Fonts and hardware affect the results.

`make bench-video` measures a fresh `/video` composition with landscape and portrait clips with audio, then a silent animation beside an image. It includes probing, card and cover rendering, temporary files, encoding and reading the MP4, not input generation, network traffic or Telegram file reuse.
