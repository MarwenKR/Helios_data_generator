# Design & Realism Notes

This document explains *why* the simulation is built the way it is, what is and
isn't modelled, and — most importantly — a prioritised list of concrete
improvements to explore for higher fidelity and better downstream weed-detection
accuracy.

---

## 1. The physical pipeline

A capture is a chain of physical models. Each link is a place where realism is
won or lost.

```
 3-D geometry ─► material optics ─► illumination ─► radiative transfer ─► sensor ─► labels
 (plants/soil)   (spectra)          (sun + sky)      (ray tracing)         (camera)  (masks)
```

1. **Geometry.** `PlantArchitecture` grows procedural 3-D soybean and weed
   plants from an organ-level model. Age drives leaf count, leaf area, height
   and branching. Soybean is laid out on a row/plant grid (with realistic
   emergence gaps and position jitter); weeds are scattered at a target density,
   either across the field or biased into the inter-row gaps.

2. **Material optics.** Every surface carries a *spectral* reflectance (and, for
   leaves, transmittance) curve, not a flat RGB colour:
   - soybean leaves → `soybean_leaf_reflectivity_0000` / transmittance,
   - weed leaves → `bindweed_leaf_reflectivity_0000` / transmittance,
   - soil → one of `soil_reflectivity_0000..0003`.
   These are *measured* spectra shipped with Helios. They are the single most
   important realism lever, because they are what make crop, weed and soil
   **spectrally separable** in the NIR/red-edge — exactly the signal a network
   should learn.

3. **Illumination.** The sun is a finite-radius sphere source (→ soft shadows)
   with the **ASTM G173** solar spectrum. A separate diffuse-sky term, also
   spectrally shaped, fills shadows; its strength (`diffuse_integral`) and
   anisotropy (`diffuse_extinction`) are configurable. Sun elevation/azimuth set
   the time-of-day geometry.

4. **Radiative transfer.** The `radiation` plugin ray-traces each band with
   multiple scattering (`bounces`), so the image includes shadows, leaf-to-leaf
   and soil-to-leaf inter-reflection, and partial transmission through thin
   leaves — the things that make real canopy imagery hard.

5. **Sensor.** A pinhole multispectral camera (blue, green, red, red-edge, NIR)
   above the field centre, nadir by default, with auto-exposure per band. The
   visible bands are tone-mapped into a human-viewable RGB; all five bands are
   also saved as raw float radiance.

6. **Labels.** Because the renderer knows which primitive every pixel came from,
   labels are *exact and free*: a per-pixel semantic map, COCO instance masks,
   YOLO/COCO boxes, and a depth map.

---

## 2. Realism levers currently in use

- Measured leaf & soil spectra (crop/weed/soil spectral separability).
- Real solar spectrum + diffuse sky.
- Finite sun disk → soft, realistic shadows.
- Multiple scattering (configurable depth).
- Procedural 3-D architecture with growth-stage control and stand gaps.
- **Domain randomization** across samples: sun angle, growth stage, weed density,
  camera height/tilt, sky brightness, and soil type. This is what prevents a
  network from overfitting to one rendered "look".

---

## 3. Known simplifications (honest limitations)

These are deliberate trade-offs for a first, buildable version:

1. **One weed spectrum.** Only bindweed has a measured leaf spectrum, so all weed
   species reuse it. Real fields have spectrally diverse weeds.
2. **Leaf spectrum applied to whole plant.** Stems/petioles use the leaf
   spectrum. Fine for herbaceous green plants, less so for woody parts.
3. **Lambertian-ish surfaces.** No explicit specular leaf highlights or soil BRDF
   / wetness variation.
4. **Flat soil.** No clods, residue, ruts, or micro-relief.
5. **Spatially uniform per-leaf reflectance.** The measured spectrum is applied
   uniformly; real leaves have venation, chlorosis, and damage texture.
6. **No sensor imperfections.** No shot/read noise, vignetting, lens blur,
   band mis-registration, or motion blur.
7. **Idealised bands.** Bands are flat windows, not real sensor response curves.
8. **Clear-sky only.** No clouds, haze, or canopy wind motion.

Each maps directly to an improvement below.

---

## 4. Roadmap — solutions to explore (prioritised)

Ordered by expected accuracy-per-effort for a weed-detection model.

### Tier 1 — highest impact, low/medium effort
- **Per-species & varied weed spectra.** Add real grass-weed and broadleaf-weed
  leaf spectra (or perturb the measured ones with the `leafoptics`/FLUSPECT
  model by varying chlorophyll, water, dry-matter). Goal: crop and weeds occupy
  *overlapping but distinct* spectral clusters, like reality. *Biggest single win.*
- **Realistic sensor model.** Add Poisson shot noise + Gaussian read noise,
  vignetting, slight defocus, and small per-band mis-registration. Networks that
  never see noise fail on real cameras. (Can be a fast NumPy post-process on the
  EXR bands, or added in `Capture.h`.)
- **Real band response curves.** Replace flat windows with the actual sensor
  spectral responses (`setCameraSpectralResponse` + the camera spectral library)
  so band centres/widths match the *target* hardware (e.g. MicaSense RedEdge-MX,
  Sentinel-2). Train and deploy on matched bands.
- **Grass weeds & monocots.** Add grass-type weeds (very different geometry from
  broadleaf soybean) — often the hardest and most valuable detection target.

### Tier 2 — medium impact/effort
- **Soil realism.** Micro-relief (displaced ground tiles / noise), crop residue,
  wetness gradients, and a soil **BRDF** instead of Lambertian. Soil is most of
  the background; its variety matters for false positives.
- **Texture × spectrum leaves.** Combine the plant leaf *textures* (spatial
  detail: veins, edges) with the measured *spectra* so leaves are both spatially
  and spectrally realistic.
- **Specular leaf highlights.** Set `specular_exponent` on leaves for the glossy
  hotspots real canopies show near the sun.
- **Atmosphere/weather.** Overcast (high diffuse, low direct), hazy, and golden-
  hour conditions; the `solarposition` plugin can drive sun angle from
  date/time/lat-lon for physically consistent diurnal sets.
- **Larger, denser fields & oblique/UAV altitudes.** Sweep ground sampling
  distance (GSD) from proximal (mm/px) to UAV (cm/px).

### Tier 3 — higher effort, situational
- **Canopy motion / wind & motion blur** for UAV-speed capture.
- **Phenology sweeps** beyond age: nutrient/water stress via the nitrogen and
  `planthydraulics`/`photosynthesis` models → chlorotic, stressed plants that
  look like weeds or mask them.
- **Hyperspectral capture** (tens of narrow bands) for spectral-signature
  research, then band-selection studies to pick the best few bands for hardware.
- **Multi-view / stereo** for 3-D-aware detection and height-based weed cues.

### Cross-cutting: closing the sim-to-real gap
- **Validate spectral statistics.** Compare rendered per-class band histograms
  and NDVI/NDRE distributions against a small real field sample; tune spectra and
  exposure until they overlap.
- **Sim-to-real training recipe.** Pre-train on the synthetic set, then
  fine-tune on a *small* real labelled set; or use domain-adaptation / style
  transfer to push rendered images toward the target camera's look.
- **Stratified splits from `manifest.csv`.** Use the per-sample parameters to
  build train/val/test splits that don't leak a growth stage or sun angle.
- **Active loop.** Render hardest cases (low sun, dense weeds, early growth where
  crop≈weed), find where the model fails, and oversample those regions.

---

## 5. Using the outputs to train a model

- **Semantic segmentation** (e.g. U-Net/DeepLab): inputs = the 5 bands (or a
  subset / vegetation indices), target = `semantic.png` (1 soil, 2 soybean,
  3 weed). Stack `band_*.exr` into an N-channel tensor; normalise per band.
- **Object detection** (YOLO): use `RGB.txt` boxes + `classes.txt`
  (0 = soybean, 1 = weed).
- **Instance segmentation** (Mask R-CNN): use `instances_coco.json`.
- **Vegetation indices**: compute NDVI = (NIR−red)/(NIR+red) and
  NDRE = (NIR−rededge)/(NIR+rededge) from the EXR bands as extra channels — often
  a large, cheap accuracy boost for vegetation/soil and crop/weed separation.

The `manifest.csv` lets you analyse model performance *as a function of* the
generating parameters (e.g. "accuracy vs. weed density / sun elevation"), which
is the fastest way to learn where to invest next.
