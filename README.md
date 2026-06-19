# Soybean / Weed Multispectral Dataset Generator (Helios)

Generate **super-realistic synthetic multispectral images of soybean fields that
contain weeds**, together with the pixel-perfect ground-truth labels needed to
train a weed-detection neural network — all from a physically-based 3-D
simulation built on the [Helios](https://github.com/PlantSimulationLab/Helios)
plant/radiative-transfer framework.

The pain point this solves: real annotated weed datasets are expensive, slow to
collect, and biased to a few fields and dates. Here you press a button and get
thousands of labelled images spanning growth stages, weed pressures, sun angles,
soils, and camera poses — with the labels generated automatically and perfectly.

---

## What you get per captured scene

Each sample is written to its own folder `dataset/sample_00000/` (image files are
prefixed with the camera label `mscam_`):

| File | Meaning | Use for |
|------|---------|---------|
| `mscam_RGB.jpeg` | Tone-mapped colour image | Visual check, RGB models |
| `mscam_band.exr` | **Multi-channel** 32-bit float radiance (blue, green, red, rededge, nir) | Spectral / vegetation-index models |
| `mscam_blue/green/red/rededge/nir.jpeg` | Per-band normalised 8-bit preview | Quick inspection |
| `mscam_semantic.txt` | Per-pixel class matrix (0 bg, 1 soil, 2 soybean, 3 weed) — load with `numpy.loadtxt` | Semantic segmentation |
| `instances_coco.json` | COCO instance-segmentation masks | Mask R-CNN / instance seg |
| `mscam_RGB.txt` + `classes.txt` | YOLO bounding boxes (`0 soybean`, `1 weed`) | Object detection (YOLO, etc.) |
| `mscam_depth.exr`, `mscam_depth_norm.jpeg` | Depth map | Height/3-D-aware models, debugging |
| `mscam_*.json` | Per-image camera intrinsics/extrinsics | Geometry, multi-view |
| `manifest.csv` (dataset root) | Every parameter per sample | Reproducibility, stratified splits |

Five bands — **blue, green, red, red-edge, NIR** — are chosen to match common UAV
multispectral sensors and to expose the **NDVI / NDRE** signals that separate
vegetation from soil and crop from weed. (A rendered example shows the expected
vegetation signature: NIR ≫ green > red > blue, with bright crop/weed canopy over
dark soil.)

---

## Why it is realistic

The realism is physical, not cosmetic (details in [docs/DESIGN.md](docs/DESIGN.md)):

- **Measured leaf optics.** Soybean and bindweed leaves use Helios's *measured*
  reflectance & transmittance spectra; soil uses measured soil reflectance. This
  is what makes the crop, the weeds and the soil genuinely *spectrally separable*
  rather than just differently coloured.
- **Real solar spectrum** (ASTM G173) for the sun, plus a configurable diffuse
  sky — so each band's irradiance is weighted correctly.
- **Ray-traced multiple scattering** with a finite-size sun disk → soft shadows,
  leaf-to-leaf and soil-to-leaf inter-reflection, realistic canopy lighting.
- **Procedural 3-D plant architecture** — soybean and four broadleaf weed species
  grown to a chosen age, with emergence gaps and plant-to-plant variation.
- **Domain randomization** in batch mode (sun, growth stage, weed density, camera
  pose, sky, soil) so a trained network generalises to real fields.

---

## Architecture

```
  gui/control_panel.py   ──writes──►   config/*.cfg   ──read by──►  weed_dataset_generator (C++)
   (Tkinter front-end)                (plain text)                  (Helios + OptiX GPU engine)
        ▲                                                                    │
        └───────────────────── previews images ◄───────── dataset/ ◄────────┘
```

- The **C++ engine** (`src/`) does all GPU rendering and label writing. It is
  driven entirely by a config file, so runs are scriptable and reproducible.
- The **Python GUI** (`gui/control_panel.py`) is a thin, standard-library
  front-end: it edits parameters, launches the engine, streams its log, and
  previews the latest sample. (PyHelios is intentionally *not* used: it does not
  expose Helios's spectral-camera API.)

Source layout:

| File | Role |
|------|------|
| `src/Config.h` | All parameters + the `.cfg` reader/writer |
| `src/Scene.h`  | Builds the soybean stand + weeds + ground; attaches spectra & labels |
| `src/Capture.h`| Multispectral camera, radiation solve, all output writers |
| `src/main.cpp` | CLI, single/batch loop, domain randomization, manifest |
| `CMakeLists.txt` | Helios project build file |
| `config/default.cfg` | Documented default parameters |

---

## Build

Prerequisites (already present on the original dev machine):
- An **NVIDIA GPU** (the radiation plugin uses OptiX). A GTX 1650 is enough.
- Visual Studio 2022 + CUDA Toolkit, or the equivalent Linux toolchain.
- The Helios framework checked out as a **sibling** directory: this project
  expects `../Helios` (adjust `BASE_DIRECTORY` in `CMakeLists.txt` otherwise).

```powershell
# from this directory (Helios_claude)
cmake -S . -B build -G "Visual Studio 17 2022" -A x64
cmake --build build --config Release --target weed_dataset_generator
# binary -> build/Release/weed_dataset_generator.exe
```

On Linux/macOS use the default generator and `-DCMAKE_BUILD_TYPE=Release`.

> No GPU? Remove `radiation` from `PLUGINS` in `CMakeLists.txt`. The scene still
> builds and the preview window works, but no spectral images are produced
> (image generation needs the ray tracer).

---

## Run

### From the GUI (recommended)
```powershell
python gui/control_panel.py
```
Buttons: **Open 3D preview**, **Capture single** (one image, deterministic),
**Generate dataset** (batch with domain randomization).

The right-hand panel has two tabs:
- **Live scene** — a top-down schematic that redraws **instantly** as you change
  any parameter (no GPU render needed). It mirrors the engine's own layout logic:
  the soybean grid with emergence gaps, weeds scattered by density and the
  in-row/inter-row rule, the camera footprint (from height, HFOV and tilt), and
  the sun direction. It also reports the ground footprint and GSD (cm/px), so you
  can frame the capture before committing to a full render.
- **Last render** — thumbnails of the most recently captured sample (needs
  Pillow for the `.jpeg` previews).

**Three levels of preview:**
1. The **Live scene** schematic above — instant, for layout/density/framing/sun.
2. **Open 3D preview** — the engine's OpenGL Visualizer on the current parameters:
   a real 3-D render of the actual plants, **skipping the radiation pass**, so it
   opens in well under a second. An orbit window framed with the capture camera.
3. **Interactive (live)** — a real-time 3-D viewer where you **orbit the scene
   AND change parameters live with hot-keys**: the plants regrow, the sun moves,
   weeds appear/disappear, all without closing the window. This is the "play with
   the simulation in real time" view (see hot-keys below).

Both 3-D modes require a desktop OpenGL session (run them from your normal
desktop, not a headless/remote shell). The engine log streams on the left.

**Interactive viewer hot-keys** (printed in the log when it opens, press `H` to repeat):

| Key | Action | | Key | Action |
|-----|--------|-|-----|--------|
| mouse / arrows | orbit | | `+` `-` | zoom |
| `[` `]` | crop age −/+ | | `,` `.` | weed density −/+ |
| `1` `2` | rows −/+ | | `3` `4` | plants per row −/+ |
| `5` `6` | germination −/+ | | `T` | toggle weeds |
| `J` `L` | sun azimuth −/+ | | `I` `K` | sun elevation −/+ (instant) |
| `R` | new random seed | | `0` | reset to loaded config |
| `G` | print parameters | | `H` / `ESC` | help / exit |

Geometry changes (age, weeds, rows…) pause briefly to regrow the plants; sun
changes are instant. On exit it prints the final parameters so you can copy them
into a `.cfg` and run a full spectral capture of exactly what you tuned.

### From the command line

> **Important:** Helios resolves its plugin assets (plant leaf textures, spectral
> libraries) via the `HELIOS_BUILD` environment variable. If it is not set you
> will see errors like *"Could not resolve asset file: SoybeanLeaf.png"*. The
> provided wrappers set it for you — prefer them:

```powershell
# Windows: run.ps1 sets HELIOS_BUILD and forwards all arguments to the engine
./run.ps1 --config config/default.cfg --out dataset --samples 1          # one capture
./run.ps1 --config config/default.cfg --out runs/train --samples 500     # training set
```
```bash
# Linux/macOS
./run.sh --config config/default.cfg --out dataset --samples 1
```

Calling the binary directly works too, as long as you export the variable first:
```powershell
$env:HELIOS_BUILD = "$PWD/build"
build/weed_dataset_generator.exe --config config/default.cfg --out dataset --samples 1
# regenerate a fully-commented default config:
build/weed_dataset_generator.exe --write-default-config config/default.cfg
```

The Python GUI sets `HELIOS_BUILD` automatically.

### 3-D preview / interactive viewer (no radiation pass)
```powershell
./run.ps1 --config config/default.cfg --interactive       # real-time live-editing viewer
./run.ps1 --config config/default.cfg --preview3d         # one-shot orbit window
./run.ps1 --config config/default.cfg --preview3d-save view.jpeg   # save one frame, exit
```
`--interactive` opens the real-time viewer with live hot-key parameter editing
(see the table above). `--preview3d` opens a one-shot orbit window; `--preview3d-save
PATH` renders a single frame off-screen and exits. All three skip the radiation
solve and dataset output. The window modes need a desktop OpenGL session.

---

## Tuning quality vs. speed

- `aa_samples` (rays/pixel) is the main quality/time knob. 32 is fast for
  iteration; 128–256 for final data.
- `bounces` controls multiple-scattering realism (3–4 is a good balance).
- `img_width`/`img_height` scale cost quadratically.
- Batch generation is embarrassingly parallel across samples — run several
  processes over disjoint `--samples` ranges / output dirs if you have the VRAM.

---

## Next steps to get even better results

See [docs/DESIGN.md](docs/DESIGN.md) for the full roadmap (grass weeds, BRDF
soil & specular leaves, texture×spectrum leaves, sensor noise models, weather/
turbid sky, registration to real sensor band centres, and a sim-to-real
fine-tuning recipe).
