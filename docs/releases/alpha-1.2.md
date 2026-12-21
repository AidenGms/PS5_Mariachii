![Mariachii](../artwork/mariachii.webp)

# Mariachii Alpha 1.2

**PS5 and PS5 Pro · Prerelease · 01.000.003** &nbsp; · &nbsp; [Français](#français) &nbsp; · &nbsp; [Previous release notes](alpha-1.1.md)

- **Adaptive Frame Generation (MihawkGen & LSFG 4).** Smooth gameplay up to **120 / 144 FPS** with **MihawkGen**, Mariachii’s built-in open-source neural frame generator, or use your own Steam **LSFG 4** (`Lossless.dll`) via **Settings → Graphics & Display → LSFG 4 Setup (User DLL)**. Native rendering (`Off`) is always one toggle away.
- **Per-profile System & Game Language.** Each player can now pick from **18 system and game languages** under **Settings → System/Game Language**, independent of the **20-language Home Interface Language**.
- **Graphics accuracy fixes.** Compute-baked multi-layer 2D-Array textures (up to 128 layers) now promote and route per-slice cleanly — eliminating projected square shadow artifacts while preserving soft contact shadows. Truthful GPU→CPU feedback synchronization stops full-resolution auto-exposure brightness flickering without reducing resolution.
- **Locked 60 FPS pacing & Base PS5 headroom.** Restored Stage-1/Stage-2 parallel overlap on demanding multi-pass 3D workloads, added a fast GPU linear-blit path for 60 FPS title/intro scenes, and tightened Direct Memory reclamation for both standard PS5 and PS5 Pro.
- **Mariachii Sans controller glyphs & UI polish.** Original vector controller markings built into Mariachii Sans, expanded translations across all 20 interface languages, and upgraded Performance Overlay telemetry.

---

## What’s New in Alpha 1.2

### Adaptive Frame Generation
- **MihawkGen (built-in default):** Trained neural optical-flow & interpolation compute shaders (`framegen/network.fgw`, GPL v3) targeting **60, 75, 90, 120, or 144 FPS** dynamically on 60 Hz and 120 Hz displays with no external files required.
- **Optional LSFG 4 support (User DLL):** Copy your own PC Steam `Lossless.dll` (Lossless Scaling 3.3+) into `/data/mariachii/framegen/Lossless.dll`. Open **Settings → Graphics & Display → LSFG 4 Setup (User DLL)** for step-by-step setup and live verification. `Lossless.dll` is never distributed with Mariachii and is loaded strictly at runtime.
- **Clean native toggle:** Switch between **Off (Native)**, **MihawkGen**, and **LSFG 4** at any time in **Settings → Graphics & Display**.

### System & Game Language (Per Profile)
- **Settings → Interface Language** controls Home menus and available library titles across **20 languages**.
- **Settings → System/Game Language** lets each of up to 8 profiles pick from **18 in-game languages** independently. Mariachii negotiates supported languages at launch (titles with their own in-game language menu may override this preference).

### Graphics & Rendering Fixes
- **Compute-baked 2D-Array shadows & decals:** Single-slice compute volumes targeting multi-layer 2D-Array surfaces (up to 128 layers) now promote into unified `vol_pool_` arrays with multi-mip copy migration, safe in-frame compute rebinding, and on-demand sub-slice views — fixing solid rectangular shadow-box glitches across both single-object and busy multi-object scenes.
- **Full-resolution, flicker-free exposure synchronization:** Automatic period-2 feedback oscillation protection locks CPU-read luminance/exposure SSBOs to truthful GPU completion while ignoring signed physics and particle buffers — eliminating bright/dark exposure pumping at full native resolution with zero visual compromises.
- **Mesh & texture accuracy:** Improved atomic mesh-distribution compute dispatches, image-registry surface matching, and Vulkan validation coverage across captured frames and headless `.nro` conformance suites.

### Performance & Memory (PS5 and PS5 Pro)
- **Stage-1/Stage-2 parallel overlap:** Heavy multi-pass 3D workloads maintain locked **60 FPS** by overlapping Stage-1 command parsing with Stage-2 4-worker command recording and eliminating false sync stalls.
- **60 FPS title/intro fast path:** Hardware linear-blit acceleration replaces expensive image-enhance stalls on intro and title screens (`< 1 ms` GPU).
- **Direct Memory & residency:** Improved Direct Memory accounting, packed slab compaction, and base-PS5 memory budgeting verified under simulated 10.8 GiB / Fat & Slim PS5 constraints alongside PS5 Pro.

### Interface & Typography
- **Mariachii Sans** (`titles-latin.zst`, SIL OFL 1.1) embeds crisp original PlayStation controller symbols directly alongside Noto Sans Medium.
- Updated localized strings for Frame Generation and System/Game Language across all 20 supported interface languages.

![](../artwork/tram-line.svg)

## Before installing

Back up each profile’s saves. This is experimental software. Performance and compatibility vary. No games are included. Use only software and additional content you are authorized to run and copy. Packages may combine local content automatically. Mariachii cannot verify purchases.

On a PS5 already configured for homebrew, extract **PPSA99021.zip** and copy the entire `PPSA99021` folder to `/data/homebrew/`. Keep `/data/mariachii/` intact so your saves, profiles, and shader caches stay in place. On a new profile, downloads are enabled by default. Providers can see your IP address and the files requested. An image request can identify a game you have never opened. See [Downloads and local data](../../DOWNLOADS.md).

## Français

- **Génération d’images adaptative (MihawkGen & LSFG 4).** Profitez d’une fluidité jusqu’à **120 / 144 FPS** grâce à **MihawkGen**, le générateur d’images neuronal open source intégré à Mariachii, ou utilisez votre propre fichier Steam **LSFG 4** (`Lossless.dll`) via **Paramètres → Graphismes et affichage → Configuration LSFG 4**. Le rendu natif (`Désactivé`) reste accessible à tout moment.
- **Langue du système et des jeux par profil.** Chaque joueur peut choisir parmi **18 langues de système et de jeu** dans **Paramètres → Langue du système et des jeux**, indépendamment des **20 langues de l’interface d’accueil**.
- **Corrections graphiques majeures.** Les textures 2D-Array calculées couche par couche par compute shader (jusqu’à 128 couches) sont désormais promues et routées par sous-tranche, supprimant les carrés sombres projetés sous les ombres tout en préservant les ombres de contact douces. La synchronisation GPU→CPU des tampons d’exposition supprime le scintillement lumineux en pleine résolution native.
- **Fluidité 60 FPS et mémoire optimisée (PS5 & PS5 Pro).** Rétablissement du chevauchement parallèle Stage-1/Stage-2 sur les scènes 3D chargées, accélération matérielle des écrans titre à 60 FPS et meilleure gestion de la mémoire directe sur PS5 standard comme sur PS5 Pro.
- **Police Mariachii Sans et interface.** Nouveaux symboles de manette vectoriels intégrés à Mariachii Sans, traductions mises à jour dans les 20 langues d’interface et suivi des performances enrichi.

Sauvegardez les données de chaque profil avant l’installation. Copiez le dossier `PPSA99021` extrait dans `/data/homebrew/` sans effacer `/data/mariachii/`. Aucun jeu n’est fourni. Utilisez uniquement des logiciels et contenus que vous êtes autorisé à exécuter et à copier. Les téléchargements sont activés par défaut sur les nouveaux profils. Une demande d’image peut révéler un jeu de votre bibliothèque. Consultez le [guide des données locales](../../DOWNLOADS.md#français).

## Source and credits · Sources et crédits

Download **Mariachii-Source.tar.gz** beside **PPSA99021.zip** for the matching code and relinking instructions. Mariachii uses [FFmpeg](https://ffmpeg.org/), © 2000–2026 the FFmpeg developers, under the [GNU LGPL v2.1 or later](../../LICENSES/LGPL-2.1.txt). Its source and relinking instructions are included in [Mariachii-Source.tar.gz](https://github.com/mihawk-99/PS5_Mariachii/releases/download/01.000.003/Mariachii-Source.tar.gz).

Mariachii is an independent Switch 2 emulator for PS5 and PS5 Pro. Its high-level emulation provides system services without guest firmware, a BIOS or game decryption keys. The CPU translator, kernel, memory manager, parallel renderer and built-in **PS5_MihawkGen** neural frame generator were built for this project. The shader compiler, texture helpers and related code include work by PS5_Lichii, Eden, the yuzu Emulator Project and other contributors.

The gamepad adapts [PS5 Controller](https://sketchfab.com/3d-models/ps5-controller-b7bb9c5102a04cb0b1966c6d02bad7d6) by [Taohid Animation](https://sketchfab.com/taohidanimation) under [CC BY 4.0](https://creativecommons.org/licenses/by/4.0/), with changes to geometry, materials, markings, articulation and lighting. Mariachii Sans extends Noto Sans Medium under the SIL Open Font License 1.1.

This product includes software developed by the University of California, Berkeley and its contributors. This product includes software developed by the NetBSD Foundation, Inc. and its contributors. This product includes software developed by Chris Provenzano. This product includes software developed by HD Associates, Inc and Jukka Antero Ukkonen.

## Downloads · Téléchargements

- [PPSA99021.zip](https://github.com/mihawk-99/PS5_Mariachii/releases/download/01.000.003/PPSA99021.zip) · PS5 / PS5 Pro
- [Mariachii-Source.tar.gz](https://github.com/mihawk-99/PS5_Mariachii/releases/download/01.000.003/Mariachii-Source.tar.gz) · Complete build source for this ZIP · Sources de cette version
- [SHA256SUMS](https://github.com/mihawk-99/PS5_Mariachii/releases/download/01.000.003/SHA256SUMS) · File checksums · Sommes de contrôle
- [Rebuild and relink · Recompiler et refaire l’édition de liens](../releasing.md) · [Credits · Crédits](../../NOTICE.md) · [Previous release (Alpha 1.1)](alpha-1.1.md)

**— [Mihawk](https://github.com/mihawk-99)** &nbsp; · &nbsp; [@Mihawk9_9](https://x.com/Mihawk9_9)

[GPL v3](../../LICENSE) · Independent of Sony Interactive Entertainment and Nintendo. Projet indépendant sans affiliation à Sony Interactive Entertainment ni à Nintendo.
