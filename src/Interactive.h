/**
 * Interactive.h - Real-time interactive 3-D viewer with live parameter editing.
 *
 * Opens the Helios OpenGL Visualizer and runs our own render loop so the scene
 * can be *rebuilt live* while the window stays open. You orbit/zoom with the
 * mouse and arrow keys (Helios built-in), and adjust simulation parameters with
 * hot-keys - the plants regrow, the sun moves, etc. in real time. This is the
 * "play with the simulation" view; it does NOT run the radiation pass.
 *
 * Why a hand-rolled loop instead of plotInteractive(): plotInteractive() blocks
 * and owns its own loop, so you cannot change the scene while it is open. Here we
 * drive the Visualizer one frame at a time (plotOnce / plotUpdate) and rebuild
 * the Context between frames when a parameter changes.
 *
 * Controls (also printed at startup, press H to repeat):
 *   mouse drag + arrow keys : orbit      +/- : zoom        (Helios built-in)
 *   [ ]  crop age -/+        , .  weed density -/+
 *   1 2  rows -/+            3 4  plants per row -/+
 *   5 6  germination -/+      T   toggle weeds
 *   J L  sun azimuth -/+      I K sun elevation -/+   (instant, no rebuild)
 *   R    new random seed      0   reset to loaded config
 *   G    print parameters     H   help        ESC / close window : exit
 *
 * Geometry changes (age, weeds, rows, ...) pause briefly to regrow the plants;
 * sun changes are instant because they only move the light.
 *
 * Note: needs an interactive desktop OpenGL session (same as any Helios
 * Visualizer window). It cannot run from a headless/non-interactive shell.
 */
#ifndef WEED_SIM_INTERACTIVE_H
#define WEED_SIM_INTERACTIVE_H

#include "Context.h"
#include "PlantArchitecture.h"
#include "Visualizer.h"   // also brings in <GLFW/glfw3.h>
#include "Config.h"
#include "Scene.h"

#include <memory>
#include <map>
#include <random>
#include <cmath>
#include <algorithm>
#include <iostream>

namespace interactive {

using namespace helios;

inline float wrap360(float a) { while (a < 0.f) a += 360.f; while (a >= 360.f) a -= 360.f; return a; }

inline void printHelp() {
    std::cout <<
        "\n=== Interactive 3-D viewer - live controls ===\n"
        "  mouse drag + arrow keys : orbit       +/- : zoom   (Helios built-in)\n"
        "  [ ]  crop age   -/+        , .  weed density -/+\n"
        "  1 2  rows        -/+        3 4  plants per row -/+\n"
        "  5 6  germination -/+        T    toggle weeds on/off\n"
        "  J L  sun azimuth -/+        I K  sun elevation -/+   (instant)\n"
        "  R    new random seed        0    reset to loaded config\n"
        "  G    print parameters       H    this help\n"
        "  ESC / close window : exit\n"
        "  (geometry changes pause briefly to regrow plants; sun changes are instant)\n"
        << std::endl;
}

inline void printParams(const Config &c, int seed) {
    std::cout << "[params] rows=" << c.rows << " plants/row=" << c.plants_per_row
              << " crop_age=" << c.crop_age << "d germination=" << c.germination_rate
              << " weed_density=" << c.weed_density
              << " sun(elev=" << c.sun_elevation << ",azim=" << c.sun_azimuth << ")"
              << " seed=" << seed << std::endl;
}

//! True once on the rising edge of a key press (so a held key steps once).
inline bool justPressed(GLFWwindow *win, int key, std::map<int, bool> &prev) {
    bool down = glfwGetKey(win, key) == GLFW_PRESS;
    bool was = prev[key];
    prev[key] = down;
    return down && !was;
}

//! Run the interactive viewer until the window is closed.
inline void run(Config cfg) {
    const Config base = cfg;              // snapshot for the reset key
    int seed = cfg.seed;
    float savedWeedDensity = cfg.weed_density > 0.f ? cfg.weed_density : 6.f;

    Visualizer vis(std::min<uint>(cfg.img_width, 1280u));
    vis.setLightingModel(Visualizer::LIGHTING_PHONG_SHADOWED);
    vis.setBackgroundColor(make_RGBcolor(0.62f, 0.74f, 0.88f));

    // The Context/PlantArchitecture are recreated on every geometry change, so
    // they live behind unique_ptrs that we swap in atomically after a rebuild.
    std::unique_ptr<Context> ctx;
    std::unique_ptr<PlantArchitecture> pa;
    scene::SceneStats stats;

    auto applyLight = [&]() {
        SphericalCoord sun = make_SphericalCoord(deg2rad(cfg.sun_elevation), deg2rad(cfg.sun_azimuth));
        vis.setLightDirection(sphere2cart(sun));
    };
    auto frameScene = [&]() {                       // oblique view fitted to the field
        float cx = stats.ext.cx(), cy = stats.ext.cy();
        float span = std::max(stats.ext.width(), stats.ext.length()) + 1.0f;
        vec3 look = make_vec3(cx, cy, 0.15f);
        vec3 eye = look + sphere2cart(make_SphericalCoord(1.6f * span, deg2rad(35.f), deg2rad(225.f)));
        vis.setCameraPosition(eye, look);
    };
    auto rebuild = [&]() {
        std::cout << "[interactive] regrowing scene..." << std::flush;
        auto nctx = std::make_unique<Context>();
        nctx->seedRandomGenerator(uint(seed));
        std::mt19937 rng{uint(seed)};
        auto npa = std::make_unique<PlantArchitecture>(nctx.get());
        scene::SceneStats ns = scene::buildScene(*nctx, *npa, cfg, rng);
        vis.clearContextGeometry();
        vis.buildContextGeometry(nctx.get());
        ctx = std::move(nctx);                      // old Context freed here, after rebind
        pa = std::move(npa);
        stats = ns;
        applyLight();
        std::cout << " done (" << stats.n_soybean << " soybean, " << stats.n_weed
                  << " weeds, " << stats.primitives << " primitives)." << std::endl;
    };

    printHelp();
    try {
        rebuild();
    } catch (const std::exception &e) {
        std::cerr << "[interactive] scene build failed: " << e.what() << std::endl;
        return;
    }
    frameScene();                                   // initial framing (then orbit freely)

    GLFWwindow *win = static_cast<GLFWwindow *>(vis.getWindow());
    if (win == nullptr) {
        std::cerr << "[interactive] no OpenGL window available (needs a desktop session)." << std::endl;
        return;
    }
    glfwShowWindow(win);

    std::map<int, bool> prev;
    bool needTransfer = true;     // first frame (and each rebuild) must upload geometry
    bool running = true;
    while (running) {
        glfwPollEvents();         // single input poll feeds both our keys and camera nav

        bool geomDirty = false, lightDirty = false;
        auto P = [&](int k) { return justPressed(win, k, prev); };

        if (P(GLFW_KEY_RIGHT_BRACKET)) { cfg.crop_age = std::min(90.f, cfg.crop_age + 2.f); geomDirty = true; }
        if (P(GLFW_KEY_LEFT_BRACKET))  { cfg.crop_age = std::max(3.f,  cfg.crop_age - 2.f); geomDirty = true; }
        if (P(GLFW_KEY_PERIOD)) { cfg.weed_density = std::min(40.f, cfg.weed_density + 1.f); savedWeedDensity = cfg.weed_density; geomDirty = true; }
        if (P(GLFW_KEY_COMMA))  { cfg.weed_density = std::max(0.f, cfg.weed_density - 1.f); if (cfg.weed_density > 0.f) savedWeedDensity = cfg.weed_density; geomDirty = true; }
        if (P(GLFW_KEY_2)) { cfg.rows = std::min(12, cfg.rows + 1); geomDirty = true; }
        if (P(GLFW_KEY_1)) { cfg.rows = std::max(1, cfg.rows - 1); geomDirty = true; }
        if (P(GLFW_KEY_4)) { cfg.plants_per_row = std::min(16, cfg.plants_per_row + 1); geomDirty = true; }
        if (P(GLFW_KEY_3)) { cfg.plants_per_row = std::max(1, cfg.plants_per_row - 1); geomDirty = true; }
        if (P(GLFW_KEY_6)) { cfg.germination_rate = std::min(1.f, cfg.germination_rate + 0.05f); geomDirty = true; }
        if (P(GLFW_KEY_5)) { cfg.germination_rate = std::max(0.1f, cfg.germination_rate - 0.05f); geomDirty = true; }
        if (P(GLFW_KEY_T)) { cfg.weed_density = (cfg.weed_density > 0.f ? 0.f : savedWeedDensity); geomDirty = true; }
        if (P(GLFW_KEY_R)) { seed += 1; geomDirty = true; }
        if (P(GLFW_KEY_0)) { cfg = base; seed = base.seed; savedWeedDensity = base.weed_density > 0.f ? base.weed_density : 6.f; geomDirty = true; }
        if (P(GLFW_KEY_L)) { cfg.sun_azimuth = wrap360(cfg.sun_azimuth + 10.f); lightDirty = true; }
        if (P(GLFW_KEY_J)) { cfg.sun_azimuth = wrap360(cfg.sun_azimuth - 10.f); lightDirty = true; }
        if (P(GLFW_KEY_I)) { cfg.sun_elevation = std::min(89.f, cfg.sun_elevation + 5.f); lightDirty = true; }
        if (P(GLFW_KEY_K)) { cfg.sun_elevation = std::max(1.f, cfg.sun_elevation - 5.f); lightDirty = true; }
        if (P(GLFW_KEY_G)) printParams(cfg, seed);
        if (P(GLFW_KEY_H)) printHelp();

        if (geomDirty) {
            try { rebuild(); needTransfer = true; printParams(cfg, seed); }
            catch (const std::exception &e) { std::cerr << "[interactive] rebuild failed: " << e.what() << std::endl; }
        } else if (lightDirty) {
            applyLight();
            printParams(cfg, seed);
        }

        if (needTransfer) {
            vis.plotUpdate();     // upload new geometry + render + present
            needTransfer = false;
        } else {
            vis.plotOnce(true);   // interactive frame: render + mouse/arrow camera nav
            glfwSwapBuffers(win);
        }
        glfwWaitEventsTimeout(1.0 / 30.0);   // cap ~30 fps, sleep when idle

        if (glfwGetKey(win, GLFW_KEY_ESCAPE) == GLFW_PRESS || glfwWindowShouldClose(win) != 0)
            running = false;
    }

    std::cout << "[interactive] window closed. Final parameters:" << std::endl;
    printParams(cfg, seed);
    std::cout << "  (copy these into your .cfg to capture this exact configuration)" << std::endl;
}

} // namespace interactive

#endif // WEED_SIM_INTERACTIVE_H
