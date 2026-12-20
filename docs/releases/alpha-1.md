![Mariachii](../artwork/mariachii.webp)

# Mariachii Alpha 1

**PS5 · PS5 Pro** &nbsp; · &nbsp; [Releases](https://github.com/mihawk-99/PS5_Mariachii/releases) &nbsp; · &nbsp; [Build from source](../releasing.md)

Welcome to **Mariachii Alpha 1**, the first public release of my independent, open-source NX2 (Switch 2) emulator for PS5 and PS5 Pro.

I built Mariachii from the ground up with its own CPU recompiler, kernel, memory manager and parallel Vulkan renderer. **High-level emulation (HLE)** lets Mariachii handle controller input, audio and saves without guest firmware, a BIOS or decryption keys.

> **Before you play**<br>
> I tested primarily on **PS5 Pro**. Performance can be significantly lower on a standard PS5. Expect stutter or visual glitches in some titles. Others may freeze or fail to start. **Back up your saves before testing.**

The **Performance Overlay** starts in Full mode. Watch the **SHADERS** row to see when Mariachii is preparing graphics for a new scene. You can simplify the overlay or turn it off in Settings.

## Make yourself at home

- **Pass the controller.** Up to **eight players** can share a console while keeping their saves, favorites, settings and button layouts separate.
- **Build your library.** Search by localized title, create collections and let Home find matching logos and backgrounds. Press **R2** on Home to look back through your Play Diary.
- **Make it yours.** Pick from **120 built-in avatars**, seven themes and 20 interface languages. Explore three interactive 3D controller models, test your inputs and remap buttons.
- **Changed your mind?** You have **30 days** to recover a save from Recently Deleted. Each title also gets up to five automatic backups, plus manual and USB backup options.

## First launch

1. Extract `Mariachii-PS5.zip` and copy the entire `PPSA99020` folder to `/data/homebrew/` on a PS5 set up for homebrew.
2. Place your unencrypted `.nup` packages or `.nro` homebrew in `/data/mariachii/roms/` or in `mariachii/roms/` at the root of a USB drive.
3. Launch Mariachii, choose a title and press **Cross**. Use **Touchpad + L1** to return Home.

You can play offline. Name, artwork and event downloads are on by default. To pause them for everyone, turn on **Settings → Graphics & Display → Offline mode**.

## A special thank-you

If you launch a title from USB and find your save right where you left it, you’re using work **[@Vampinity](https://github.com/Vampinity)** helped build.

I merged **12 pull requests** from Vampinity before Alpha 1, covering USB loading, per-title saves, CPU accuracy, graphics synchronization, and memory and thread management. Thank you for taking the time to get those details right.

## Contributing

I accept contributions through [pull requests](https://github.com/mihawk-99/PS5_Mariachii/pulls) only. GitHub Issues are disabled. If you’ve built a fix or improvement, please describe what changed and how you tested it.

**— [Mihawk](https://github.com/mihawk-99)** &nbsp; · &nbsp; [@Mihawk9_9](https://x.com/Mihawk9_9)

![](../artwork/tram-line.svg)

**Source and credits**<br>
Mariachii is released under the [GNU GPL v3](../../LICENSE). It uses code from [FFmpeg](https://ffmpeg.org/) under the [GNU LGPL v2.1 or later](https://www.gnu.org/licenses/old-licenses/lgpl-2.1.html). Use `Mariachii-Source.tar.gz` from the [same release](https://github.com/mihawk-99/PS5_Mariachii/releases) for the matching FFmpeg source and [relinking instructions](../releasing.md). For Lichii, Eden and other open-source contributions, see the [full credits and third-party notices](../../NOTICE.md).

No games are included. Use only software you’re legally authorized to run. Mariachii is independent of Nintendo and Sony Interactive Entertainment.
