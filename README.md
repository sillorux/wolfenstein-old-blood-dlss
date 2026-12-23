# Wolfenstein: The Old Blood DLSS mod (DLAA)

This DLSS mod improves the image quality of **Wolfenstein: The Old Blood** and makes the game look better: smoother edges, less
shimmer when you move, and a sharper picture. It adds NVIDIA DLAA, which is DLSS used as anti-aliasing at full resolution, in place
of the game's own MSAA. DLSS upscaling modes are included, but are experimental. It runs as a [ReShade](https://reshade.me) add-on.

It also fixes the distant buildings whose textures flicker and change colour.

**Version 0.6.0.** Tested in the game on one PC (RTX 5070 Ti 16 GB, 2560x1440, Steam version). Other setups are untested.

**[Download TOBDLSS-0.6.0.zip](https://github.com/sillorux/wolfenstein-old-blood-dlss/raw/main/download/TOBDLSS-0.6.0.zip)**

Looking for a DLSS mod for Wolfenstein: The New Order? That is a separate one:
[dlss-addons by Gabarsolon](https://github.com/Gabarsolon/dlss-addons). This mod is only for The Old Blood.

## Requirements

- An NVIDIA RTX graphics card with a current driver
- The Steam version of the game (Windows, 64-bit)
- [ReShade](https://reshade.me) 6.8.0 or newer **with full add-on support**
- `nvngx_dlss.dll` from [NVIDIA's DLSS repository](https://github.com/NVIDIA/DLSS/tree/main/lib/Windows_x86_64/rel) (not included)
- [Microsoft Visual C++ Redistributable x64](https://aka.ms/vs/17/release/vc_redist.x64.exe)

## Install

1. Close the game.
2. Install ReShade with full add-on support for `WolfOldBlood_x64.exe` and choose **OpenGL**. No effects are needed.
3. Put `tobdlss.addon64` (from the ZIP) and `nvngx_dlss.dll` in the folder with `WolfOldBlood_x64.exe`.
4. In the game's video options, set **Anti-Aliasing to Off** and turn **Screen Space Reflections on**. The add-on reads
   the camera from the reflections pass and does nothing without it.
5. Load into gameplay, press **Home** and open **Wolfenstein Old Blood DLSS**. "DLSS: ready" with a rising number means
   it is running.

Do not install it next to the New Order version of the add-on (`wnodlss.addon64`).

To uninstall, first untick **Fix flickering building textures** in the Home menu and quit the game. That puts the game's own texture
settings back. Then delete `tobdlss.addon64`, `tobdlss.ini`, `tobdlss.log` and `base\graphicsprofiles.json.tobdlss-backup`.

## Flickering buildings and video memory

The game has too little room for a level's textures, even on Ultra, so parts of distant buildings kept switching to a blurry copy
with the wrong colour. This is now fixed and also optimized for cards with 6 GB of VRAM and above.

- **Cards with 12 GB or more:** start the game once with the mod, then restart it. The fix uses about 3 GB of VRAM, or 640 MB if you
  set **VT Compress** to **Enabled** in the game's advanced video options.
- **Cards with less than 12 GB:** set **VT Compress** to **Enabled**, play for a moment, then restart the game. The fix then uses about
  640 MB, less than the 768 MB the game normally uses on Ultra. Without VT Compress the fix stays off.

You only need to do this once.

| Memory for building textures | VT Compress Enabled | VT Compress Disabled (part of Ultra) |
|---|---|---|
| Normal size | 160 MB | 768 MB |
| With the fix | 640 MB | 3 GB (12 GB cards and up only) |

## Works with the FPS unlock mod

On its own, this mod does not change the game's 60 fps cap, and it is not a performance mod. If you want more than 60 fps, please
follow this link to [Unofficial PC Patch - High FPS Physics Fix](https://www.nexusmods.com/wolfensteintheoldblood/mods/13) by DK05.
The two were played together at 120 fps.

## Settings

| Setting | Default | What it does |
|---|---|---|
| DLAA (F8) | on | Turns the add-on's anti-aliasing on and off |
| Mode | DLAA | DLAA, or upscaling from 67%, 58%, 50% or 33% |
| DLSS model | K | Leave it here unless you want to compare |
| Sharpening | 0.50 | High values put hard outlines around things |
| Edge smoothing | 0 | Extra smoothing after DLSS; softens the picture |
| Fix flickering building textures | on | See above. Changes apply the next time the game starts |
| Disable depth of field | off | Turns the game's depth of field off |
| Object motion vectors | on | Real motion for characters, hands, weapons and vehicles. Leave it on |
| Enable hotkeys | on | Turns F8 off when unticked |

If something goes wrong, open an issue with `tobdlss.log`, your graphics card, driver and resolution.

## How it works

The game draws with OpenGL and has no temporal anti-aliasing, so everything DLSS needs has to be made:

- **Camera:** read from the constants of the screen-space reflections pass; background motion comes from depth.
- **Object motion:** moving meshes are drawn again with the game's own vertex shaders, once with this frame's constants and
  bones and once with the last frame's.
- **Jitter:** a sub-pixel viewport offset on every scene draw.
- **DLSS:** runs on a private Direct3D 11 device that shares textures with OpenGL (`WGL_NV_DX_interop2`), just before the
  game's colour grading.

What differs from the New Order add-on: Old Blood's grading shader comes in three versions, so passes are recognised by
their content; its bone data is in another slot; and some animated models are posed by the game itself.

No game code is changed. The add-on writes a few engine settings in memory (MSAA, depth of field, render scale) and
redirects the game's `wglDeleteContext` import so that DLSS is shut down before the game closes its graphics. The building fix sets
`vt_pageImageSizeUnique` (and, on cards under 12 GB, `vt_uncompressedPhysicalImages`) in `base\graphicsprofiles.json` and in the game's
settings file in Saved Games, because the game reads them before add-ons load.

## Build it yourself

`build.sh` runs on Linux and downloads its dependencies at fixed versions:

```
sudo apt install clang lld llvm mingw-w64 git
./build.sh
```

With the same tool versions (Ubuntu 24.04: clang 18.1.3, MinGW-w64 GCC 13.2) this gives the same `tobdlss.addon64` as in
the ZIP, so you can compare its SHA-256 with [`download/SHA256SUMS.txt`](download/SHA256SUMS.txt).

## Credits

- Based on [dlss-addons](https://github.com/Gabarsolon/dlss-addons) by Gabarsolon (MIT), whose New Order add-on does most of
  the hard work here.
- [ReShade](https://github.com/crosire/reshade) by crosire, [Dear ImGui](https://github.com/ocornut/imgui) by Omar Cornut.
- The Old Blood version was written with Claude, Anthropic's AI model, and tested in the game by Sillorux.

This software contains source code provided by NVIDIA Corporation. The DLSS SDK keeps its own
[licence](https://github.com/NVIDIA/DLSS/blob/main/LICENSE.txt); the MIT licence covers only the code in this repository.
Not affiliated with MachineGames, Bethesda or NVIDIA. Play offline.
