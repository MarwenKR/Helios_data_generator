/**
 * Config.h - Parameters for the soybean/weed spectral-capture simulation.
 *
 * Everything that controls a capture lives in the `Config` struct below. The
 * struct is loaded from / saved to a plain-text `key = value` file (see
 * config/default.cfg), which is also exactly what the Python GUI reads and
 * writes. Keeping the format dependency-free (no JSON/YAML library) means the
 * C++ engine builds with nothing beyond Helios + the STL.
 *
 * Design notes
 * ------------
 *  - Every field has a sane default, so a missing key in the file is fine.
 *  - Fields are grouped: field/canopy, weeds, soil, illumination, camera,
 *    radiation quality, outputs, and batch/domain-randomization ranges.
 *  - The "*_min / *_max" fields are only used in batch mode: for each sample
 *    the engine draws a value in [min,max] when the matching `rand_*` flag is
 *    on, otherwise it uses the single fixed value above.
 *
 * Units: lengths in metres, angles in degrees, fluxes in W/m^2, ages in days.
 * Helios is z-up; +z points to the sky.
 */
#ifndef WEED_SIM_CONFIG_H
#define WEED_SIM_CONFIG_H

#include <string>
#include <vector>
#include <map>
#include <sstream>
#include <fstream>
#include <iostream>
#include <algorithm>

// ---------------------------------------------------------------------------
// Parameter container
// ---------------------------------------------------------------------------
struct Config {
    // --- Field / crop canopy ------------------------------------------------
    int   rows            = 4;       // number of crop rows
    int   plants_per_row  = 8;       // soybean plants per row
    float crop_spacing    = 0.08f;   // within-row spacing (m); ~8 cm is typical
    float row_spacing     = 0.45f;   // between-row spacing (m); ~45 cm soybean
    float crop_age        = 35.0f;   // soybean age (days) -> canopy size
    float germination_rate= 0.9f;    // fraction of grid positions that emerge
                                     // (<1 leaves realistic stand gaps)

    // --- Weeds --------------------------------------------------------------
    // Comma-separated species drawn from the PlantArchitecture library.
    // Available broadleaf weeds: bindweed, cheeseweed, puncturevine,
    // groundcherryweed. Each placed plant picks one at random.
    std::string weed_species = "bindweed,cheeseweed";
    float weed_density   = 6.0f;     // target weeds per square metre of field
    float weed_age_min   = 12.0f;    // weed age range (days) - weeds vary a lot
    float weed_age_max   = 28.0f;
    bool  weeds_in_row   = true;     // allow weeds inside crop rows (harder/realistic)

    // --- Soil ---------------------------------------------------------------
    // Measured soil reflectance spectrum label (soil_reflectivity_0000..0003).
    std::string soil_spectrum = "soil_reflectivity_0000";
    int   soil_subdiv     = 30;      // ground tile subdivisions (per side)

    // --- Illumination (sun + sky) ------------------------------------------
    float sun_elevation  = 55.0f;    // degrees above the horizon
    float sun_azimuth    = 150.0f;   // degrees clockwise from North
    float diffuse_integral = 80.0f;  // sky (diffuse) irradiance W/m^2 over 400-900nm
    float diffuse_extinction = 0.25f;// sky anisotropy near the sun (0=isotropic)

    // --- Camera (multispectral, UAV/proximal nadir by default) -------------
    float camera_height  = 1.5f;     // height above ground (m)
    float camera_tilt    = 0.0f;     // 0 = straight-down (nadir); >0 = oblique deg
    int   img_width      = 1024;
    int   img_height     = 1024;
    float hfov           = 55.0f;    // horizontal field of view (deg)
    int   aa_samples     = 128;      // rays per pixel (antialiasing/quality)
    float lens_diameter  = 0.0f;     // 0 = pinhole (everything in focus)
    // Optional: name of a library RGB camera response for the visible bands
    // ("" = flat/uniform per-band response). e.g. "iPhone12ProMAX", "NikonD700".
    std::string rgb_camera_response = "";

    // --- Radiation solver quality ------------------------------------------
    int   direct_rays    = 300;      // (kept for parity; camera AA dominates)
    int   diffuse_rays   = 500;
    int   bounces        = 4;        // scattering depth (multiple scattering)

    // --- Outputs (what to write per sample) --------------------------------
    std::string out_dir  = "dataset";
    bool  save_rgb       = true;     // tone-mapped RGB jpeg (human-viewable)
    bool  save_bands_png = true;     // per-band 8-bit PNG (normalised)
    bool  save_bands_exr = true;     // per-band 32-bit float EXR (raw radiance)
    bool  save_semantic  = true;     // semantic label map (soil/crop/weed)
    bool  save_coco      = true;     // COCO instance segmentation masks (json)
    bool  save_bboxes    = true;     // YOLO/COCO bounding boxes + classes.txt
    bool  save_depth     = true;     // depth map (EXR + normalised PNG)
    bool  save_preview   = false;    // also open an interactive 3D window

    // --- Batch / domain randomization --------------------------------------
    int   num_samples    = 1;        // >1 enables batch dataset generation
    int   seed           = 1;        // base RNG seed (sample i uses seed+i)

    bool  rand_sun       = true;
    float sun_elev_min   = 25.0f, sun_elev_max = 75.0f;
    float sun_azim_min   = 0.0f,  sun_azim_max = 360.0f;

    bool  rand_crop_age  = true;
    float crop_age_min   = 25.0f, crop_age_max = 55.0f;

    bool  rand_weed_density = true;
    float weed_density_min  = 1.0f, weed_density_max = 12.0f;

    bool  rand_camera    = true;
    float cam_height_min = 1.0f, cam_height_max = 4.0f;
    float cam_tilt_min   = 0.0f, cam_tilt_max   = 15.0f;

    bool  rand_diffuse   = true;
    float diffuse_min    = 30.0f, diffuse_max = 150.0f;

    bool  rand_soil      = true;     // randomly pick soil_reflectivity_0000..0003

    // -----------------------------------------------------------------------
    // Loading / saving
    // -----------------------------------------------------------------------

    //! Load configuration from a `key = value` text file. Unknown keys are
    //! ignored with a warning; missing keys keep their default.
    bool load(const std::string &path);

    //! Write the current configuration to a `key = value` text file with the
    //! same grouping/comments as config/default.cfg.
    bool save(const std::string &path) const;

    //! Parse a single "key = value" assignment into this struct.
    void assign(const std::string &key, const std::string &value);
};

// ---------------------------------------------------------------------------
// Small parsing helpers (header-only; included once by main.cpp)
// ---------------------------------------------------------------------------
namespace cfgutil {

inline std::string trim(const std::string &s) {
    size_t a = s.find_first_not_of(" \t\r\n");
    if (a == std::string::npos) return "";
    size_t b = s.find_last_not_of(" \t\r\n");
    return s.substr(a, b - a + 1);
}

inline bool toBool(const std::string &v) {
    std::string s = v;
    std::transform(s.begin(), s.end(), s.begin(), ::tolower);
    return (s == "1" || s == "true" || s == "yes" || s == "on");
}

//! Split "a,b,c" into {"a","b","c"} (trimmed, empties dropped).
inline std::vector<std::string> splitCSV(const std::string &s) {
    std::vector<std::string> out;
    std::stringstream ss(s);
    std::string item;
    while (std::getline(ss, item, ',')) {
        item = trim(item);
        if (!item.empty()) out.push_back(item);
    }
    return out;
}

} // namespace cfgutil

// ---------------------------------------------------------------------------
// Implementation
// ---------------------------------------------------------------------------
inline void Config::assign(const std::string &key, const std::string &value) {
    using cfgutil::toBool;
    auto F = [&](float &dst){ dst = std::stof(value); };
    auto I = [&](int &dst){ dst = std::stoi(value); };
    auto B = [&](bool &dst){ dst = toBool(value); };
    auto S = [&](std::string &dst){ dst = value; };

    if      (key == "rows") I(rows);
    else if (key == "plants_per_row") I(plants_per_row);
    else if (key == "crop_spacing") F(crop_spacing);
    else if (key == "row_spacing") F(row_spacing);
    else if (key == "crop_age") F(crop_age);
    else if (key == "germination_rate") F(germination_rate);

    else if (key == "weed_species") S(weed_species);
    else if (key == "weed_density") F(weed_density);
    else if (key == "weed_age_min") F(weed_age_min);
    else if (key == "weed_age_max") F(weed_age_max);
    else if (key == "weeds_in_row") B(weeds_in_row);

    else if (key == "soil_spectrum") S(soil_spectrum);
    else if (key == "soil_subdiv") I(soil_subdiv);

    else if (key == "sun_elevation") F(sun_elevation);
    else if (key == "sun_azimuth") F(sun_azimuth);
    else if (key == "diffuse_integral") F(diffuse_integral);
    else if (key == "diffuse_extinction") F(diffuse_extinction);

    else if (key == "camera_height") F(camera_height);
    else if (key == "camera_tilt") F(camera_tilt);
    else if (key == "img_width") I(img_width);
    else if (key == "img_height") I(img_height);
    else if (key == "hfov") F(hfov);
    else if (key == "aa_samples") I(aa_samples);
    else if (key == "lens_diameter") F(lens_diameter);
    else if (key == "rgb_camera_response") S(rgb_camera_response);

    else if (key == "direct_rays") I(direct_rays);
    else if (key == "diffuse_rays") I(diffuse_rays);
    else if (key == "bounces") I(bounces);

    else if (key == "out_dir") S(out_dir);
    else if (key == "save_rgb") B(save_rgb);
    else if (key == "save_bands_png") B(save_bands_png);
    else if (key == "save_bands_exr") B(save_bands_exr);
    else if (key == "save_semantic") B(save_semantic);
    else if (key == "save_coco") B(save_coco);
    else if (key == "save_bboxes") B(save_bboxes);
    else if (key == "save_depth") B(save_depth);
    else if (key == "save_preview") B(save_preview);

    else if (key == "num_samples") I(num_samples);
    else if (key == "seed") I(seed);

    else if (key == "rand_sun") B(rand_sun);
    else if (key == "sun_elev_min") F(sun_elev_min);
    else if (key == "sun_elev_max") F(sun_elev_max);
    else if (key == "sun_azim_min") F(sun_azim_min);
    else if (key == "sun_azim_max") F(sun_azim_max);

    else if (key == "rand_crop_age") B(rand_crop_age);
    else if (key == "crop_age_min") F(crop_age_min);
    else if (key == "crop_age_max") F(crop_age_max);

    else if (key == "rand_weed_density") B(rand_weed_density);
    else if (key == "weed_density_min") F(weed_density_min);
    else if (key == "weed_density_max") F(weed_density_max);

    else if (key == "rand_camera") B(rand_camera);
    else if (key == "cam_height_min") F(cam_height_min);
    else if (key == "cam_height_max") F(cam_height_max);
    else if (key == "cam_tilt_min") F(cam_tilt_min);
    else if (key == "cam_tilt_max") F(cam_tilt_max);

    else if (key == "rand_diffuse") B(rand_diffuse);
    else if (key == "diffuse_min") F(diffuse_min);
    else if (key == "diffuse_max") F(diffuse_max);

    else if (key == "rand_soil") B(rand_soil);

    else std::cerr << "[config] ignoring unknown key: " << key << std::endl;
}

inline bool Config::load(const std::string &path) {
    std::ifstream in(path);
    if (!in) {
        std::cerr << "[config] could not open " << path << std::endl;
        return false;
    }
    std::string line;
    int n = 0;
    while (std::getline(in, line)) {
        // strip inline comments and whitespace
        size_t hash = line.find('#');
        if (hash != std::string::npos) line = line.substr(0, hash);
        line = cfgutil::trim(line);
        if (line.empty()) continue;
        size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        std::string key = cfgutil::trim(line.substr(0, eq));
        std::string val = cfgutil::trim(line.substr(eq + 1));
        if (key.empty()) continue;
        try {
            assign(key, val);
            n++;
        } catch (const std::exception &e) {
            std::cerr << "[config] bad value for '" << key << "': " << val
                      << " (" << e.what() << ")" << std::endl;
        }
    }
    std::cout << "[config] loaded " << n << " keys from " << path << std::endl;
    return true;
}

inline bool Config::save(const std::string &path) const {
    std::ofstream o(path);
    if (!o) { std::cerr << "[config] cannot write " << path << std::endl; return false; }
    auto B = [](bool b){ return b ? "true" : "false"; };
    o << "# Soybean/weed spectral-capture configuration\n";
    o << "# Lengths in m, angles in degrees, fluxes in W/m^2, ages in days.\n\n";
    o << "[field]\n";
    o << "rows = " << rows << "\n";
    o << "plants_per_row = " << plants_per_row << "\n";
    o << "crop_spacing = " << crop_spacing << "\n";
    o << "row_spacing = " << row_spacing << "\n";
    o << "crop_age = " << crop_age << "\n";
    o << "germination_rate = " << germination_rate << "\n\n";
    o << "[weeds]\n";
    o << "weed_species = " << weed_species << "\n";
    o << "weed_density = " << weed_density << "\n";
    o << "weed_age_min = " << weed_age_min << "\n";
    o << "weed_age_max = " << weed_age_max << "\n";
    o << "weeds_in_row = " << B(weeds_in_row) << "\n\n";
    o << "[soil]\n";
    o << "soil_spectrum = " << soil_spectrum << "\n";
    o << "soil_subdiv = " << soil_subdiv << "\n\n";
    o << "[illumination]\n";
    o << "sun_elevation = " << sun_elevation << "\n";
    o << "sun_azimuth = " << sun_azimuth << "\n";
    o << "diffuse_integral = " << diffuse_integral << "\n";
    o << "diffuse_extinction = " << diffuse_extinction << "\n\n";
    o << "[camera]\n";
    o << "camera_height = " << camera_height << "\n";
    o << "camera_tilt = " << camera_tilt << "\n";
    o << "img_width = " << img_width << "\n";
    o << "img_height = " << img_height << "\n";
    o << "hfov = " << hfov << "\n";
    o << "aa_samples = " << aa_samples << "\n";
    o << "lens_diameter = " << lens_diameter << "\n";
    o << "rgb_camera_response = " << rgb_camera_response << "\n\n";
    o << "[radiation]\n";
    o << "direct_rays = " << direct_rays << "\n";
    o << "diffuse_rays = " << diffuse_rays << "\n";
    o << "bounces = " << bounces << "\n\n";
    o << "[output]\n";
    o << "out_dir = " << out_dir << "\n";
    o << "save_rgb = " << B(save_rgb) << "\n";
    o << "save_bands_png = " << B(save_bands_png) << "\n";
    o << "save_bands_exr = " << B(save_bands_exr) << "\n";
    o << "save_semantic = " << B(save_semantic) << "\n";
    o << "save_coco = " << B(save_coco) << "\n";
    o << "save_bboxes = " << B(save_bboxes) << "\n";
    o << "save_depth = " << B(save_depth) << "\n";
    o << "save_preview = " << B(save_preview) << "\n\n";
    o << "[batch]\n";
    o << "num_samples = " << num_samples << "\n";
    o << "seed = " << seed << "\n";
    o << "rand_sun = " << B(rand_sun) << "\n";
    o << "sun_elev_min = " << sun_elev_min << "\n";
    o << "sun_elev_max = " << sun_elev_max << "\n";
    o << "sun_azim_min = " << sun_azim_min << "\n";
    o << "sun_azim_max = " << sun_azim_max << "\n";
    o << "rand_crop_age = " << B(rand_crop_age) << "\n";
    o << "crop_age_min = " << crop_age_min << "\n";
    o << "crop_age_max = " << crop_age_max << "\n";
    o << "rand_weed_density = " << B(rand_weed_density) << "\n";
    o << "weed_density_min = " << weed_density_min << "\n";
    o << "weed_density_max = " << weed_density_max << "\n";
    o << "rand_camera = " << B(rand_camera) << "\n";
    o << "cam_height_min = " << cam_height_min << "\n";
    o << "cam_height_max = " << cam_height_max << "\n";
    o << "cam_tilt_min = " << cam_tilt_min << "\n";
    o << "cam_tilt_max = " << cam_tilt_max << "\n";
    o << "rand_diffuse = " << B(rand_diffuse) << "\n";
    o << "diffuse_min = " << diffuse_min << "\n";
    o << "diffuse_max = " << diffuse_max << "\n";
    o << "rand_soil = " << B(rand_soil) << "\n";
    return true;
}

#endif // WEED_SIM_CONFIG_H
