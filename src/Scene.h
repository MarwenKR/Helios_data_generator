/**
 * Scene.h - Build the soybean + weed field and attach all ground-truth labels.
 *
 * Responsibilities
 * ----------------
 *  1. Lay out a soybean stand on a regular row/plant grid (with realistic
 *     emergence gaps), built as INDIVIDUAL plant instances so every plant can
 *     carry its own instance ID for segmentation/detection.
 *  2. Scatter weeds of one or more species between/within the rows.
 *  3. Add a textured-spectrum ground tile.
 *  4. Attach the two things the radiation model and the label writers need:
 *       - physically-measured reflectance/transmittance spectra
 *         ("reflectivity_spectrum"/"transmissivity_spectrum") per material, so
 *         the rendered bands are spectrally correct and soybean vs weed vs soil
 *         are genuinely separable; and
 *       - label primitive-data:
 *           * "class_id"  -> semantic class for the per-pixel label map
 *           * "soybean" / "weed" -> per-instance IDs for COCO masks & bboxes.
 *
 * Why measured spectra are the core realism lever: the whole point of the
 * dataset is to teach a network the spectral/structural difference between the
 * crop and the weeds. Helios ships real leaf reflectance/transmittance for
 * soybean and bindweed and several soils; wiring those in is what makes the
 * NIR/red-edge bands meaningful rather than decorative.
 */
#ifndef WEED_SIM_SCENE_H
#define WEED_SIM_SCENE_H

#include "Context.h"
#include "PlantArchitecture.h"
#include "Config.h"

#include <random>
#include <map>
#include <string>
#include <vector>

namespace scene {

using namespace helios;

// Semantic class IDs used in the per-pixel label map.
// 0 is reserved for "background/sky" (the label-map pad value).
enum SemanticClass : uint {
    CLASS_BACKGROUND = 0,
    CLASS_SOIL       = 1,
    CLASS_SOYBEAN    = 2,
    CLASS_WEED       = 3
};

// Object-detection class IDs (the things we actually want to detect).
enum DetClass : uint {
    DET_SOYBEAN = 0,
    DET_WEED    = 1
};

//! Ground footprint of the planted area (metres), plus its centre.
struct FieldExtent {
    float xmin, xmax, ymin, ymax;
    float cx() const { return 0.5f * (xmin + xmax); }
    float cy() const { return 0.5f * (ymin + ymax); }
    float width()  const { return xmax - xmin; }
    float length() const { return ymax - ymin; }
};

//! Per-scene statistics, also written to the dataset manifest.
struct SceneStats {
    FieldExtent ext;
    int n_soybean = 0;
    int n_weed = 0;
    std::map<std::string, int> weed_counts;
    size_t primitives = 0;
};

// ---------------------------------------------------------------------------
// Material spectra
// ---------------------------------------------------------------------------

//! Map a PlantArchitecture species name to measured leaf reflectance and
//! transmittance spectrum labels from Helios's leaf_surface_spectral_library.
//!
//! Only soybean and bindweed have dedicated measured spectra in the library,
//! so the other broadleaf weeds reuse the bindweed measurement as a proxy.
//! This keeps a clean, physically-grounded "crop vs weed" spectral contrast.
//! To increase spectral diversity, drop real per-species spectra here later.
inline void speciesSpectrum(const std::string &species,
                            std::string &refl, std::string &trans) {
    if (species == "soybean") {
        refl  = "soybean_leaf_reflectivity_0000";
        trans = "soybean_leaf_transmissivity_0000";
    } else { // bindweed, cheeseweed, puncturevine, groundcherryweed, ...
        refl  = "bindweed_leaf_reflectivity_0000";
        trans = "bindweed_leaf_transmissivity_0000";
    }
}

//! Tag a plant's primitives with its leaf spectra and its labels.
inline void labelPlant(Context &context, const std::vector<uint> &uuids,
                       const std::string &species, uint semanticClass,
                       const std::string &detLabel, uint instanceID) {
    if (uuids.empty()) return;
    std::string refl, trans;
    speciesSpectrum(species, refl, trans);
    // Physically-based spectral optics (read by the RadiationModel).
    context.setPrimitiveData(uuids, "reflectivity_spectrum", refl);
    context.setPrimitiveData(uuids, "transmissivity_spectrum", trans);
    // Ground truth.
    context.setPrimitiveData(uuids, "class_id", semanticClass);
    // setPrimitiveData's label argument is a const char*, so pass c_str().
    context.setPrimitiveData(uuids, detLabel.c_str(), instanceID);
}

// ---------------------------------------------------------------------------
// Ground
// ---------------------------------------------------------------------------
inline void buildGround(Context &context, const Config &cfg, const FieldExtent &ext) {
    // Make the tile comfortably larger than the planted area so the camera
    // never sees its edge.
    float margin = 0.5f;
    vec3 center = make_vec3(ext.cx(), ext.cy(), 0.0f);
    vec2 size = make_vec2(ext.width() + 2.0f * margin + 1.0f,
                          ext.length() + 2.0f * margin + 1.0f);
    // The RGBcolor is only used by the OpenGL Visualizer (3-D preview / interactive
    // viewer); the physically-based radiation pass ignores it and uses the
    // reflectivity_spectrum set below. Brown keeps the preview looking like soil.
    std::vector<uint> soil =
        context.addTile(center, size, make_SphericalCoord(0, 0),
                        make_int2(cfg.soil_subdiv, cfg.soil_subdiv),
                        make_RGBcolor(0.45f, 0.33f, 0.22f));
    // Soil is opaque and only lit from above.
    context.setPrimitiveData(soil, "twosided_flag", uint(0));
    context.setPrimitiveData(soil, "reflectivity_spectrum", cfg.soil_spectrum);
    context.setPrimitiveData(soil, "class_id", uint(CLASS_SOIL));
}

// ---------------------------------------------------------------------------
// Soybean stand (individual instances on a grid, with emergence gaps)
// ---------------------------------------------------------------------------
inline FieldExtent buildSoybean(Context &context, PlantArchitecture &pa,
                                const Config &cfg, std::mt19937 &rng,
                                SceneStats &stats) {
    std::uniform_real_distribution<float> u01(0.f, 1.f);
    std::uniform_real_distribution<float> jitter(-0.2f, 0.2f); // position jitter (fraction of spacing)

    FieldExtent ext;
    ext.xmin = 0.f;
    ext.xmax = (cfg.plants_per_row - 1) * cfg.crop_spacing;
    ext.ymin = 0.f;
    ext.ymax = (cfg.rows - 1) * cfg.row_spacing;

    pa.loadPlantModelFromLibrary("soybean");

    uint instance = 0;
    for (int i = 0; i < cfg.rows; i++) {
        for (int j = 0; j < cfg.plants_per_row; j++) {
            if (u01(rng) > cfg.germination_rate) continue; // stand gap
            float x = j * cfg.crop_spacing + jitter(rng) * cfg.crop_spacing;
            float y = i * cfg.row_spacing + jitter(rng) * 0.1f * cfg.row_spacing;
            uint plantID = pa.buildPlantInstanceFromLibrary(make_vec3(x, y, 0.f), cfg.crop_age);
            std::vector<uint> uuids = pa.getAllPlantUUIDs(plantID);
            labelPlant(context, uuids, "soybean", CLASS_SOYBEAN, "soybean", instance++);
            stats.n_soybean++;
        }
    }
    return ext;
}

// ---------------------------------------------------------------------------
// Weeds (random placement, multiple species)
// ---------------------------------------------------------------------------
inline void buildWeeds(Context &context, PlantArchitecture &pa, const Config &cfg,
                       std::mt19937 &rng, const FieldExtent &ext, SceneStats &stats) {
    std::vector<std::string> species = cfgutil::splitCSV(cfg.weed_species);
    if (species.empty()) return;

    // Number of weeds from target density over the field footprint (+margin).
    float margin = 0.3f;
    float area = (ext.width() + 2 * margin) * (ext.length() + 2 * margin);
    int n_weeds = std::max(0, int(std::round(cfg.weed_density * area)));
    if (n_weeds == 0) return;

    std::uniform_real_distribution<float> u01(0.f, 1.f);
    std::uniform_int_distribution<int> pickSpecies(0, int(species.size()) - 1);
    std::uniform_real_distribution<float> ageDist(cfg.weed_age_min, cfg.weed_age_max);
    std::uniform_real_distribution<float> ux(ext.xmin - margin, ext.xmax + margin);

    // Plan placements first, grouped by species so each model loads only once.
    struct Placement { vec3 pos; float age; };
    std::map<std::string, std::vector<Placement>> bySpecies;

    for (int k = 0; k < n_weeds; k++) {
        float x = ux(rng);
        float y;
        if (cfg.weeds_in_row || cfg.rows < 2) {
            std::uniform_real_distribution<float> uy(ext.ymin - margin, ext.ymax + margin);
            y = uy(rng);
        } else {
            // Bias to the gap between two adjacent crop rows (common in fields).
            int gap = std::uniform_int_distribution<int>(0, cfg.rows - 2)(rng);
            float frac = std::uniform_real_distribution<float>(0.25f, 0.75f)(rng);
            y = gap * cfg.row_spacing + frac * cfg.row_spacing;
        }
        std::string sp = species[pickSpecies(rng)];
        bySpecies[sp].push_back({make_vec3(x, y, 0.f), ageDist(rng)});
    }

    uint instance = 0;
    for (auto &kv : bySpecies) {
        const std::string &sp = kv.first;
        pa.loadPlantModelFromLibrary(sp);
        for (const Placement &pl : kv.second) {
            uint plantID = pa.buildPlantInstanceFromLibrary(pl.pos, pl.age);
            std::vector<uint> uuids = pa.getAllPlantUUIDs(plantID);
            labelPlant(context, uuids, sp, CLASS_WEED, "weed", instance++);
            stats.n_weed++;
            stats.weed_counts[sp]++;
        }
    }
}

// ---------------------------------------------------------------------------
// Top-level scene assembly
// ---------------------------------------------------------------------------
inline SceneStats buildScene(Context &context, PlantArchitecture &pa,
                             const Config &cfg, std::mt19937 &rng) {
    SceneStats stats;
    stats.ext = buildSoybean(context, pa, cfg, rng, stats);
    buildWeeds(context, pa, cfg, rng, stats.ext, stats);
    buildGround(context, cfg, stats.ext);
    stats.primitives = context.getPrimitiveCount();
    return stats;
}

} // namespace scene

#endif // WEED_SIM_SCENE_H
