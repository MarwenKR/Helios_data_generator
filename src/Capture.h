/**
 * Capture.h - Multispectral rendering and dataset output for one scene.
 *
 * Given a fully-built, labelled Context, this:
 *   1. Sets up the RadiationModel with a spectral sun (ASTM G173) + diffuse sky.
 *   2. Defines five radiation bands matching a typical agricultural multispectral
 *      sensor: blue, green, red, red-edge, NIR. These are exactly the bands a
 *      weed-detection model benefits from (NDVI/NDRE separate vegetation from
 *      soil; red-edge/NIR expose subtle crop-vs-weed differences).
 *   3. Adds a nadir (or oblique) camera above the field centre.
 *   4. Ray-traces the bands with multiple scattering.
 *   5. Writes the full training-ready output set into one per-sample folder.
 *
 * Output order matters: raw per-band images (EXR/PNG) and the depth/label maps
 * are written BEFORE applyCameraImageCorrections(), because that call tone-maps
 * the visible bands in place for the human-viewable RGB. Writing raw first keeps
 * the spectral data physically meaningful for the network.
 */
#ifndef WEED_SIM_CAPTURE_H
#define WEED_SIM_CAPTURE_H

#include "RadiationModel.h"
#include "Visualizer.h"
#include "Config.h"
#include "Scene.h"

#include <string>
#include <vector>
#include <cmath>

namespace capture {

using namespace helios;

//! One multispectral band: a label and the wavelength window (nm) it integrates.
struct Band {
    std::string name;
    float wmin, wmax;
};

//! Five bands approximating common UAV multispectral cameras (e.g. MicaSense /
//! Parrot Sequoia regions). The visible bands MUST be named red/green/blue so
//! applyCameraImageCorrections() can build the RGB preview from them.
inline std::vector<Band> multispectralBands() {
    return {
        {"blue",    450.f, 515.f},
        {"green",   515.f, 600.f},
        {"red",     600.f, 690.f},
        {"rededge", 700.f, 740.f},
        {"nir",     770.f, 880.f},
    };
}

//! Run the radiation pass and write all outputs into `dir` (must end with '/').
//! Returns the path of the RGB image (empty if RGB was not written).
inline std::string runCapture(Context &context, const Config &cfg,
                              const scene::SceneStats &stats, const std::string &dir) {
    // Load the MEASURED leaf & soil spectral libraries into the Context's global
    // data. The RadiationModel resolves a primitive's "reflectivity_spectrum"/
    // "transmissivity_spectrum" label against Context global data; if it is not
    // present the surface silently falls back to reflectivity 0 (renders black).
    // Source spectra (e.g. the solar spectrum) load automatically, but these
    // surface spectra do not - so we load them explicitly here.
    context.loadXML(resolvePluginAsset("radiation",
        "spectral_data/leaf_surface_spectral_library.xml").string().c_str(), true);
    context.loadXML(resolvePluginAsset("radiation",
        "spectral_data/soil_surface_spectral_library.xml").string().c_str(), true);

    RadiationModel radiation(&context);

    const std::vector<Band> bands = multispectralBands();
    std::vector<std::string> bandLabels;
    for (const Band &b : bands) bandLabels.push_back(b.name);

    // --- Light sources --------------------------------------------------
    // Direct sun: a finite-size sphere source (soft shadows) with the real
    // solar spectrum, so each band's direct irradiance is physically weighted.
    SphericalCoord sunDir =
        make_SphericalCoord(deg2rad(cfg.sun_elevation), deg2rad(cfg.sun_azimuth));
    uint sunID = radiation.addSunSphereRadiationSource(sunDir);
    radiation.setSourceSpectrum(sunID, "solar_spectrum_ASTMG173");

    // Diffuse sky: same spectral shape, scaled to a configurable irradiance.
    // Set BEFORE adding bands so the integral is inherited by each band.
    radiation.setDiffuseSpectrum("solar_spectrum_ASTMG173");
    radiation.setDiffuseSpectrumIntegral(cfg.diffuse_integral);

    // --- Bands ----------------------------------------------------------
    for (const Band &b : bands) {
        radiation.addRadiationBand(b.name, b.wmin, b.wmax);
        radiation.disableEmission(b.name);                 // no thermal emission in VIS/NIR
        radiation.setScatteringDepth(b.name, cfg.bounces); // multiple scattering
        // Slight forward-scattering of the diffuse sky toward the sun.
        radiation.setDiffuseRadiationExtinctionCoeff(b.name, cfg.diffuse_extinction, sunDir);
    }

    // --- Camera ---------------------------------------------------------
    CameraProperties cam;
    cam.camera_resolution = make_int2(cfg.img_width, cfg.img_height);
    cam.HFOV = cfg.hfov;
    cam.lens_diameter = cfg.lens_diameter;              // 0 = pinhole, all in focus
    cam.focal_plane_distance = cfg.camera_height;       // working distance
    cam.exposure = "auto";                              // per-band auto-exposure

    float cx = stats.ext.cx();
    float cy = stats.ext.cy();
    vec3 camPos = make_vec3(cx, cy, cfg.camera_height);
    // Nadir by default; a tilt slides the look-at point along +y (oblique view).
    float dy = cfg.camera_height * std::tan(deg2rad(cfg.camera_tilt));
    vec3 camLook = make_vec3(cx, cy + dy, 0.f);

    const std::string camLabel = "mscam";
    radiation.addRadiationCamera(camLabel, bandLabels, camPos, camLook, cam,
                                 uint(cfg.aa_samples));
    radiation.enableCameraMetadata(camLabel); // writes a camera JSON alongside images

    // --- Solve ----------------------------------------------------------
    radiation.updateGeometry();
    radiation.runBand(bandLabels);

    // --- Raw spectral outputs (BEFORE tone-mapping) ---------------------
    if (cfg.save_bands_exr) {
        // 32-bit float per band: the true (radiometric) signal for the network.
        radiation.writeCameraImageDataEXR(camLabel, bandLabels, "band", dir);
    }
    if (cfg.save_bands_png) {
        // 8-bit normalised preview of each band individually.
        for (const std::string &b : bandLabels)
            radiation.writeNormCameraImage(camLabel, {b}, b, dir);
    }

    // --- Ground-truth label maps (independent of pixel intensities) -----
    if (cfg.save_semantic) {
        // Per-pixel semantic map: 0=background/sky, 1=soil, 2=soybean, 3=weed.
        radiation.writePrimitiveDataLabelMap(camLabel, "class_id", "semantic", dir,
                                             -1, float(scene::CLASS_BACKGROUND));
    }
    if (cfg.save_depth) {
        radiation.writeDepthImageDataEXR(camLabel, "depth", dir);
        radiation.writeNormDepthImage(camLabel, "depth_norm",
                                      cfg.camera_height, dir);
    }

    // --- Human-viewable RGB (tone-mapped) -------------------------------
    std::string rgbPath;
    if (cfg.save_rgb) {
        // Tone-map / white-balance the visible bands in place, then save.
        radiation.applyCameraImageCorrections(camLabel, "red", "green", "blue",
                                              1.2f, 1.0f, 1.0f);
        rgbPath = radiation.writeCameraImage(camLabel, {"red", "green", "blue"},
                                             "RGB", dir);
    }

    // --- Detection / instance-segmentation annotations ------------------
    // These need a reference image for dimensions; use the RGB if available,
    // otherwise fall back to a freshly written one.
    std::string refImage = rgbPath;
    if (refImage.empty() && (cfg.save_bboxes || cfg.save_coco))
        refImage = radiation.writeNormCameraImage(camLabel, {"red"}, "ref", dir);

    if (cfg.save_bboxes && !refImage.empty()) {
        // YOLO/COCO bounding boxes for the two object classes + classes.txt.
        radiation.writeImageBoundingBoxes(
            camLabel, {"soybean", "weed"},
            {scene::DET_SOYBEAN, scene::DET_WEED},
            refImage, "classes.txt", dir);
    }
    if (cfg.save_coco && !refImage.empty()) {
        // COCO-format instance segmentation masks.
        radiation.writeImageSegmentationMasks(
            camLabel, {"soybean", "weed"},
            {scene::DET_SOYBEAN, scene::DET_WEED},
            dir + "instances_coco.json", refImage);
    }

    return rgbPath;
}

//! Fast 3-D preview with the OpenGL Visualizer (NO radiation pass).
//!
//! Builds the geometry, frames it with the same camera as the capture, and
//! lights it from the sun direction with shadows. This is the "what does my
//! scene look like" view for tuning parameters - it renders in well under a
//! second versus the full spectral capture.
//!
//! If `savePath` is empty an interactive orbit window opens (blocking until the
//! user closes it). Otherwise one frame is rendered off-screen and written to
//! `savePath`, then the function returns (used for headless thumbnails/tests).
inline void previewScene3D(Context &context, const Config &cfg,
                           const scene::SceneStats &stats,
                           const std::string &savePath = "") {
    // The Visualizer needs an interactive desktop OpenGL session. If one is not
    // available (e.g. a headless/non-interactive shell) it cannot create a
    // window; catch the failure and explain rather than dying silently.
    try {
        Visualizer vis(std::min<uint>(cfg.img_width, 1280u));
        vis.buildContextGeometry(&context);
        vis.setLightingModel(Visualizer::LIGHTING_PHONG_SHADOWED);
        vis.setBackgroundColor(make_RGBcolor(0.62f, 0.74f, 0.88f)); // sky

        // Light from the sun (shadows match the configured time of day).
        SphericalCoord sunDir =
            make_SphericalCoord(deg2rad(cfg.sun_elevation), deg2rad(cfg.sun_azimuth));
        vis.setLightDirection(sphere2cart(sunDir));

        // Frame the scene with the same camera as the spectral capture.
        float cx = stats.ext.cx();
        float cy = stats.ext.cy();
        float dy = cfg.camera_height * std::tan(deg2rad(cfg.camera_tilt));
        vis.setCameraPosition(make_vec3(cx, cy, cfg.camera_height),
                              make_vec3(cx, cy + dy, 0.f));

        if (savePath.empty()) {
            std::cout << "[preview] opening 3-D window; close it to return." << std::endl;
            vis.plotInteractive();             // interactive orbit window
        } else {
            vis.plotUpdate(true);              // render one frame, window hidden
            vis.printWindow(savePath.c_str()); // save it
            std::cout << "[preview] saved 3-D preview frame to " << savePath << std::endl;
        }
    } catch (const std::exception &e) {
        std::cerr << "[preview] 3-D preview unavailable: " << e.what()
                  << "\n  The OpenGL Visualizer needs an interactive desktop session."
                  << std::endl;
    }
}

} // namespace capture

#endif // WEED_SIM_CAPTURE_H
