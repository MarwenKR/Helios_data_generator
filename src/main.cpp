/**
 * Soybean / weed multispectral dataset generator (Helios, native C++).
 * =====================================================================
 *
 * Renders super-realistic synthetic multispectral images of soybean fields that
 * contain weeds, together with the ground-truth labels needed to train a
 * weed-detection neural network:
 *
 *   - RGB.jpeg                 tone-mapped colour image (human-viewable)
 *   - band_<name>.exr          per-band 32-bit float radiance (blue..NIR)
 *   - <name>.png               per-band normalised 8-bit preview
 *   - semantic.png             per-pixel class map (soil / soybean / weed)
 *   - instances_coco.json      COCO instance-segmentation masks
 *   - <img>.txt + classes.txt  YOLO/COCO bounding boxes
 *   - depth.exr / depth_norm    depth map
 *   - camera metadata JSON      intrinsics/extrinsics
 *   - manifest.csv              one row per sample with every parameter used
 *
 * Realism comes from: real measured soybean/bindweed leaf reflectance &
 * transmittance, real soil reflectance, the ASTM-G173 solar spectrum, a finite
 * sun disk (soft shadows), ray-traced multiple scattering, and procedurally
 * grown 3-D plant architecture. Batch mode adds domain randomization
 * (sun angle, growth stage, weed density, camera pose, sky, soil) so a network
 * trained on the data generalises to real fields.
 *
 * Usage
 * -----
 *   weed_dataset_generator --config config/default.cfg
 *   weed_dataset_generator --config my.cfg --out runs/exp1 --samples 200
 *   weed_dataset_generator --write-default-config config/default.cfg
 *
 * The Python GUI (gui/control_panel.py) is just a friendly front-end that edits
 * a config file and launches this executable.
 *
 * Build: see CMakeLists.txt and README.md (CMake + the Helios build system).
 */

#include "Context.h"
#include "PlantArchitecture.h"
#include "Config.h"
#include "Scene.h"
#include "Capture.h"
#include "Interactive.h"

#include <filesystem>
#include <fstream>
#include <iostream>
#include <iomanip>
#include <random>
#include <sstream>
#include <string>

namespace fs = std::filesystem;
using namespace helios;

// ---------------------------------------------------------------------------
// Command-line parsing (thin: most configuration lives in the config file).
// ---------------------------------------------------------------------------
struct CliOptions {
    std::string config_path;
    std::string out_override;
    int samples_override = -1;
    std::string write_default;     // if set, dump defaults here and exit
    bool preview = false;
    bool preview3d = false;        // fast OpenGL 3-D preview window (no radiation)
    std::string preview3d_save;    // if set, save one preview frame here and exit
    bool interactive = false;      // real-time interactive viewer with live params
};

static CliOptions parseCli(int argc, char **argv) {
    CliOptions o;
    for (int i = 1; i < argc; i++) {
        std::string a = argv[i];
        auto next = [&](std::string &dst) { if (i + 1 < argc) dst = argv[++i]; };
        if (a == "--config") next(o.config_path);
        else if (a == "--out") next(o.out_override);
        else if (a == "--samples") { std::string s; next(s); if (!s.empty()) o.samples_override = std::stoi(s); }
        else if (a == "--write-default-config") next(o.write_default);
        else if (a == "--preview") o.preview = true;
        else if (a == "--preview3d") o.preview3d = true;
        else if (a == "--preview3d-save") next(o.preview3d_save);
        else if (a == "--interactive") o.interactive = true;
        else std::cerr << "[cli] unknown argument: " << a << std::endl;
    }
    return o;
}

// ---------------------------------------------------------------------------
// The OpenGL Visualizer loads some of its own textures (background, nav gizmo)
// via paths that are relative to the CURRENT WORKING DIRECTORY (e.g.
// "plugins/visualizer/textures/gradient_background.jpg") rather than through the
// HELIOS_BUILD-aware resolver. They only exist under the build tree, so before
// opening any viewer we switch the working directory there. Viewer modes never
// write a dataset, so changing cwd is safe; capture mode is left untouched.
// ---------------------------------------------------------------------------
static void chdirToAssetTree(const char *argv0) {
    auto hasPlugins = [](const fs::path &p) {
        std::error_code ec;
        return fs::exists(p / "plugins", ec);
    };
    // 1. HELIOS_BUILD (set by run.ps1/run.sh and the GUI).
    if (const char *hb = std::getenv("HELIOS_BUILD")) {
        fs::path p(hb);
        if (hasPlugins(p)) { fs::current_path(p); return; }
    }
    // 2. Fall back to the directory the executable lives in (the build dir).
    try {
        fs::path exeDir = fs::weakly_canonical(fs::path(argv0)).parent_path();
        if (hasPlugins(exeDir)) { fs::current_path(exeDir); return; }
    } catch (...) {}
    std::cerr << "[viewer] warning: could not locate the build asset tree; the "
                 "Visualizer's textures may fail to load.\n  Set HELIOS_BUILD to "
                 "your build directory (the one containing 'plugins/')." << std::endl;
}

// ---------------------------------------------------------------------------
// Domain randomization: derive a per-sample config from the base config.
// Only active in batch mode; a single sample uses the fixed values verbatim.
// ---------------------------------------------------------------------------
static Config randomizeSample(const Config &base, std::mt19937 &rng) {
    Config c = base;
    auto U = [&](float lo, float hi) {
        return std::uniform_real_distribution<float>(lo, hi)(rng);
    };
    if (base.rand_sun) {
        c.sun_elevation = U(base.sun_elev_min, base.sun_elev_max);
        c.sun_azimuth   = U(base.sun_azim_min, base.sun_azim_max);
    }
    if (base.rand_crop_age)
        c.crop_age = U(base.crop_age_min, base.crop_age_max);
    if (base.rand_weed_density)
        c.weed_density = U(base.weed_density_min, base.weed_density_max);
    if (base.rand_camera) {
        c.camera_height = U(base.cam_height_min, base.cam_height_max);
        c.camera_tilt   = U(base.cam_tilt_min, base.cam_tilt_max);
    }
    if (base.rand_diffuse)
        c.diffuse_integral = U(base.diffuse_min, base.diffuse_max);
    if (base.rand_soil) {
        int k = std::uniform_int_distribution<int>(0, 3)(rng);
        c.soil_spectrum = "soil_reflectivity_000" + std::to_string(k);
    }
    return c;
}

// ---------------------------------------------------------------------------
// Manifest helpers
// ---------------------------------------------------------------------------
static std::string weedCountsToStr(const std::map<std::string, int> &m) {
    std::string s;
    for (auto &kv : m) {
        if (!s.empty()) s += "|";
        s += kv.first + ":" + std::to_string(kv.second);
    }
    return s.empty() ? "none" : s;
}

static void writeManifestHeader(std::ofstream &mf) {
    mf << "sample,seed,crop_age,rows,plants_per_row,crop_spacing,row_spacing,"
          "germination,weed_density,n_soybean,n_weed,weed_counts,"
          "sun_elevation,sun_azimuth,diffuse_integral,soil_spectrum,"
          "camera_height,camera_tilt,hfov,width,height,primitives\n";
}

static void writeManifestRow(std::ofstream &mf, int sample, int seed,
                             const Config &c, const scene::SceneStats &s) {
    mf << sample << ',' << seed << ',' << c.crop_age << ',' << c.rows << ','
       << c.plants_per_row << ',' << c.crop_spacing << ',' << c.row_spacing << ','
       << c.germination_rate << ',' << c.weed_density << ',' << s.n_soybean << ','
       << s.n_weed << ',' << weedCountsToStr(s.weed_counts) << ','
       << c.sun_elevation << ',' << c.sun_azimuth << ',' << c.diffuse_integral << ','
       << c.soil_spectrum << ',' << c.camera_height << ',' << c.camera_tilt << ','
       << c.hfov << ',' << c.img_width << ',' << c.img_height << ',' << s.primitives
       << '\n';
}

// ---------------------------------------------------------------------------
int main(int argc, char **argv) {
    CliOptions cli = parseCli(argc, argv);

    // Mode 1: just emit a fully-documented default config and exit.
    if (!cli.write_default.empty()) {
        Config def;
        fs::create_directories(fs::path(cli.write_default).parent_path());
        if (def.save(cli.write_default)) {
            std::cout << "Wrote default config to " << cli.write_default << std::endl;
            return 0;
        }
        return 1;
    }

    // Load configuration (defaults if no --config given).
    Config cfg;
    if (!cli.config_path.empty()) {
        if (!cfg.load(cli.config_path)) return 1;
    } else {
        std::cout << "[info] no --config given; using built-in defaults.\n";
    }
    if (!cli.out_override.empty()) cfg.out_dir = cli.out_override;
    if (cli.samples_override > 0)  cfg.num_samples = cli.samples_override;
    if (cli.preview)               cfg.save_preview = true;

    // The OpenGL viewer modes below throw on graphics-init failure. MSVC does
    // NOT print the message of an uncaught exception, so we catch and print it
    // explicitly - otherwise the process would just vanish with no explanation.
    auto reportGraphicsError = [](const std::exception &e) {
        std::cerr << "\n[error] 3-D viewer could not start: " << e.what() << "\n"
                  << "  This step needs working OpenGL on an interactive desktop.\n"
                  << "  Tips: run it directly in a terminal (not piped); update your GPU\n"
                  << "  driver; ensure you are on a real desktop session (not RDP/SSH)."
                  << std::endl;
    };

    // Mode 1b: real-time interactive viewer (live parameter editing, no radiation).
    if (cli.interactive) {
        try {
            chdirToAssetTree(argv[0]);   // so the Visualizer finds its textures
            interactive::run(cfg);
        } catch (const std::exception &e) {
            reportGraphicsError(e);
            return 1;
        }
        return 0;
    }

    // Mode 2: fast 3-D preview - build one scene and show/save it with the
    // OpenGL Visualizer, skipping the radiation pass and all dataset output.
    if (cli.preview3d || !cli.preview3d_save.empty()) {
        try {
            chdirToAssetTree(argv[0]);   // so the Visualizer finds its textures
            std::cout << "[preview] building scene for 3-D preview (no radiation)...\n";
            Context context;
            context.seedRandomGenerator(uint(cfg.seed));
            std::mt19937 sceneRng{uint(cfg.seed)};
            PlantArchitecture plantarch(&context);
            scene::SceneStats stats = scene::buildScene(context, plantarch, cfg, sceneRng);
            std::cout << "[preview] scene: " << stats.n_soybean << " soybean, "
                      << stats.n_weed << " weeds, " << stats.primitives
                      << " primitives" << std::endl;
            capture::previewScene3D(context, cfg, stats, cli.preview3d_save);
        } catch (const std::exception &e) {
            reportGraphicsError(e);
            return 1;
        }
        return 0;
    }

    // Prepare the output directory and save the resolved config + manifest.
    fs::create_directories(cfg.out_dir);
    cfg.save(cfg.out_dir + "/dataset_config.cfg");
    std::ofstream manifest(cfg.out_dir + "/manifest.csv");
    writeManifestHeader(manifest);

    std::cout << "=== Soybean/weed multispectral capture ===\n"
              << "  output : " << cfg.out_dir << "\n"
              << "  samples: " << cfg.num_samples << "\n"
              << "  base seed: " << cfg.seed << "\n" << std::endl;

    // RNG that drives per-sample parameter draws (reproducible from base seed).
    std::mt19937 paramRng(uint(cfg.seed));

    for (int i = 0; i < cfg.num_samples; i++) {
        const bool batch = cfg.num_samples > 1;
        Config c = batch ? randomizeSample(cfg, paramRng) : cfg;
        int sampleSeed = cfg.seed + i;          // reproducible scene layout
        c.seed = sampleSeed;

        std::ostringstream name;
        name << "sample_" << std::setw(5) << std::setfill('0') << i;
        std::string dir = cfg.out_dir + "/" + name.str() + "/";
        fs::create_directories(dir);

        std::cout << "[" << (i + 1) << "/" << cfg.num_samples << "] " << name.str()
                  << "  age=" << c.crop_age << "d  weeds/m2=" << c.weed_density
                  << "  sun(elev=" << c.sun_elevation << ",azim=" << c.sun_azimuth << ")"
                  << "  cam_h=" << c.camera_height << "m" << std::endl;

        // Fresh Context per sample so geometry never accumulates across samples.
        scene::SceneStats stats;
        try {
            Context context;
            context.seedRandomGenerator(uint(sampleSeed)); // reproducible plant shapes
            std::mt19937 sceneRng{uint(sampleSeed)};        // brace-init avoids most-vexing-parse

            PlantArchitecture plantarch(&context);
            stats = scene::buildScene(context, plantarch, c, sceneRng);

            std::cout << "    scene: " << stats.n_soybean << " soybean, "
                      << stats.n_weed << " weeds ("
                      << weedCountsToStr(stats.weed_counts) << "), "
                      << stats.primitives << " primitives" << std::endl;

            capture::runCapture(context, c, stats, dir);

            if (c.save_preview && cfg.num_samples == 1)
                capture::previewScene3D(context, c, stats);
        } catch (const std::exception &e) {
            std::cerr << "    [error] sample " << i << " failed: " << e.what()
                      << " (skipping)" << std::endl;
            continue;
        }

        writeManifestRow(manifest, i, sampleSeed, c, stats);
        manifest.flush();
    }

    manifest.close();
    std::cout << "\nDone. Dataset written to " << fs::absolute(cfg.out_dir).string()
              << "\n  manifest: " << cfg.out_dir << "/manifest.csv" << std::endl;
    return 0;
}
