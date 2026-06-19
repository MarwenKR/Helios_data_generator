#!/usr/bin/env python3
"""
Control panel for the soybean/weed multispectral dataset generator.

This is a thin, dependency-free (standard-library Tkinter) front-end. It does
NOT do any rendering itself - the GPU work lives in the compiled C++ Helios
engine (`weed_dataset_generator`). The GUI only:

  1. Exposes every simulation parameter as a widget (grouped into tabs).
  2. Saves/loads the same plain-text ".cfg" files the engine reads.
  3. Launches the engine as a subprocess and streams its log live.
  4. Previews the most recent sample (RGB + semantic map + a spectral band).

Why a separate process instead of an in-engine GUI: Helios's C++ Visualizer
does not expose a public widget API, and its interactive window is a blocking
call. Driving the engine through a config file keeps the GUI responsive, makes
runs reproducible, and is exactly what you want for unattended batch dataset
generation.

Run:
    python gui/control_panel.py

Pillow (PIL) is optional: if installed, the RGB .jpeg preview is shown;
otherwise the GUI falls back to the PNG outputs that Tkinter can display natively.
"""

import os
import sys
import math
import random
import threading
import subprocess
import queue
import glob
import tkinter as tk
from tkinter import ttk, filedialog, messagebox

# Optional, only used to preview the RGB .jpeg (PNG previews work without it).
try:
    from PIL import Image, ImageTk
    HAVE_PIL = True
except Exception:
    HAVE_PIL = False

HERE = os.path.dirname(os.path.abspath(__file__))
PROJECT = os.path.dirname(HERE)

# ---------------------------------------------------------------------------
# Parameter schema. Each entry drives one widget AND one config key, so the GUI
# and the engine can never drift apart. Tuple = (key, kind, default, extra).
#   kind: "int" | "float" | "bool" | "str" | "choice"
#   extra: for "choice", the list of allowed values.
# ---------------------------------------------------------------------------
SOILS = [f"soil_reflectivity_000{k}" for k in range(4)]

# Colours used by the live top-down scene preview.
SOYBEAN_COLOR = "#2f8f2f"
SOIL_COLOR = "#b9935a"
WEED_COLORS = {
    "bindweed": "#e0782d",
    "cheeseweed": "#d9b13a",
    "puncturevine": "#cf5bd0",
    "groundcherryweed": "#8a5cf0",
}

SCHEMA = {
    "Field": [
        ("rows", "int", 4, None),
        ("plants_per_row", "int", 8, None),
        ("crop_spacing", "float", 0.08, None),
        ("row_spacing", "float", 0.45, None),
        ("crop_age", "float", 35, None),
        ("germination_rate", "float", 0.9, None),
    ],
    "Weeds": [
        ("weed_species", "str", "bindweed,cheeseweed", None),
        ("weed_density", "float", 6, None),
        ("weed_age_min", "float", 12, None),
        ("weed_age_max", "float", 28, None),
        ("weeds_in_row", "bool", True, None),
    ],
    "Soil": [
        ("soil_spectrum", "choice", "soil_reflectivity_0000", SOILS),
        ("soil_subdiv", "int", 30, None),
    ],
    "Illumination": [
        ("sun_elevation", "float", 55, None),
        ("sun_azimuth", "float", 150, None),
        ("diffuse_integral", "float", 80, None),
        ("diffuse_extinction", "float", 0.25, None),
    ],
    "Camera": [
        ("camera_height", "float", 1.5, None),
        ("camera_tilt", "float", 0, None),
        ("img_width", "int", 1024, None),
        ("img_height", "int", 1024, None),
        ("hfov", "float", 55, None),
        ("aa_samples", "int", 128, None),
        ("lens_diameter", "float", 0, None),
        ("rgb_camera_response", "str", "", None),
    ],
    "Radiation": [
        ("direct_rays", "int", 300, None),
        ("diffuse_rays", "int", 500, None),
        ("bounces", "int", 4, None),
    ],
    "Output": [
        ("out_dir", "str", "dataset", None),
        ("save_rgb", "bool", True, None),
        ("save_bands_png", "bool", True, None),
        ("save_bands_exr", "bool", True, None),
        ("save_semantic", "bool", True, None),
        ("save_coco", "bool", True, None),
        ("save_bboxes", "bool", True, None),
        ("save_depth", "bool", True, None),
        ("save_preview", "bool", False, None),
    ],
    "Batch": [
        ("num_samples", "int", 1, None),
        ("seed", "int", 1, None),
        ("rand_sun", "bool", True, None),
        ("sun_elev_min", "float", 25, None),
        ("sun_elev_max", "float", 75, None),
        ("sun_azim_min", "float", 0, None),
        ("sun_azim_max", "float", 360, None),
        ("rand_crop_age", "bool", True, None),
        ("crop_age_min", "float", 25, None),
        ("crop_age_max", "float", 55, None),
        ("rand_weed_density", "bool", True, None),
        ("weed_density_min", "float", 1, None),
        ("weed_density_max", "float", 12, None),
        ("rand_camera", "bool", True, None),
        ("cam_height_min", "float", 1.0, None),
        ("cam_height_max", "float", 4.0, None),
        ("cam_tilt_min", "float", 0, None),
        ("cam_tilt_max", "float", 15, None),
        ("rand_diffuse", "bool", True, None),
        ("diffuse_min", "float", 30, None),
        ("diffuse_max", "float", 150, None),
        ("rand_soil", "bool", True, None),
    ],
}

# Default search locations for the compiled engine.
def find_engine():
    names = ["weed_dataset_generator", "weed_dataset_generator.exe"]
    roots = [
        os.path.join(PROJECT, "build"),
        os.path.join(PROJECT, "build", "Release"),
        os.path.join(PROJECT, "build", "Debug"),
        PROJECT,
    ]
    for r in roots:
        for n in names:
            cand = os.path.join(r, n)
            if os.path.isfile(cand):
                return cand
    return ""


def build_dir_for(exe):
    """Helios resolves plugin assets (plant textures, spectral libraries) relative
    to the HELIOS_BUILD directory: the build dir that contains a 'plugins/' tree.
    Find it from the engine path so we can set HELIOS_BUILD when launching."""
    d = os.path.dirname(os.path.abspath(exe))
    if os.path.isdir(os.path.join(d, "plugins")):       # build/engine.exe
        return d
    parent = os.path.dirname(d)
    if os.path.isdir(os.path.join(parent, "plugins")):  # build/Release/engine.exe
        return parent
    return d


class ControlPanel(tk.Tk):
    def __init__(self):
        super().__init__()
        self.title("Helios - Soybean/Weed Spectral Dataset Generator")
        self.geometry("1140x780")

        self.vars = {}          # config key -> tk variable
        self.proc = None        # running capture/dataset subprocess
        self.preview_proc = None  # running 3-D preview subprocess (independent)
        self.log_queue = queue.Queue()
        self._redraw_after = None  # debounce handle for the live scene preview

        self._build_toolbar()
        self._build_tabs()
        self._build_log_and_preview()

        self.engine_path.set(find_engine())
        self._install_traces()   # redraw the live preview whenever a value changes
        self._load_defaults()
        self.after(100, self._drain_log)
        self.after(300, self._redraw_scene)  # first draw once the canvas is sized

    # -- toolbar ----------------------------------------------------------
    def _build_toolbar(self):
        bar = ttk.Frame(self, padding=6)
        bar.pack(side=tk.TOP, fill=tk.X)

        ttk.Label(bar, text="Engine:").pack(side=tk.LEFT)
        self.engine_path = tk.StringVar()
        ttk.Entry(bar, textvariable=self.engine_path, width=48).pack(side=tk.LEFT, padx=4)
        ttk.Button(bar, text="Browse", command=self._browse_engine).pack(side=tk.LEFT)

        ttk.Button(bar, text="Load .cfg", command=self._load_cfg).pack(side=tk.RIGHT, padx=2)
        ttk.Button(bar, text="Save .cfg", command=self._save_cfg).pack(side=tk.RIGHT, padx=2)

    # -- parameter tabs ---------------------------------------------------
    def _build_tabs(self):
        nb = ttk.Notebook(self)
        nb.pack(side=tk.TOP, fill=tk.X, padx=6)
        for section, items in SCHEMA.items():
            frame = ttk.Frame(nb, padding=8)
            nb.add(frame, text=section)
            # two columns of label/widget pairs
            for idx, (key, kind, default, extra) in enumerate(items):
                row, col = idx % 11, (idx // 11) * 2
                ttk.Label(frame, text=key).grid(row=row, column=col,
                                                sticky=tk.W, padx=4, pady=2)
                self.vars[key] = self._make_widget(frame, kind, default, extra,
                                                   row, col + 1)

    def _make_widget(self, parent, kind, default, extra, row, col):
        if kind == "bool":
            var = tk.BooleanVar(value=bool(default))
            ttk.Checkbutton(parent, variable=var).grid(row=row, column=col,
                                                       sticky=tk.W, padx=4)
        elif kind == "choice":
            var = tk.StringVar(value=str(default))
            ttk.Combobox(parent, textvariable=var, values=extra, width=22,
                         state="readonly").grid(row=row, column=col, padx=4)
        else:
            var = tk.StringVar(value=str(default))
            ttk.Entry(parent, textvariable=var, width=18).grid(row=row, column=col, padx=4)
        return var

    # -- run controls, log, preview --------------------------------------
    def _build_log_and_preview(self):
        runbar = ttk.Frame(self, padding=6)
        runbar.pack(side=tk.TOP, fill=tk.X)
        ttk.Button(runbar, text="Interactive (live)",
                   command=self._open_interactive).pack(side=tk.LEFT)
        ttk.Button(runbar, text="Open 3D preview",
                   command=self._open_3d_preview).pack(side=tk.LEFT, padx=4)
        ttk.Separator(runbar, orient=tk.VERTICAL).pack(side=tk.LEFT, fill=tk.Y, padx=8)
        ttk.Button(runbar, text="Capture single",
                   command=lambda: self._run(single=True)).pack(side=tk.LEFT)
        ttk.Button(runbar, text="Generate dataset",
                   command=lambda: self._run(single=False)).pack(side=tk.LEFT, padx=4)
        ttk.Button(runbar, text="Stop", command=self._stop).pack(side=tk.LEFT)
        self.status = tk.StringVar(value="Ready.")
        ttk.Label(runbar, textvariable=self.status).pack(side=tk.LEFT, padx=12)

        body = ttk.Frame(self)
        body.pack(side=tk.TOP, fill=tk.BOTH, expand=True, padx=6, pady=6)

        # Log (left)
        logframe = ttk.LabelFrame(body, text="Engine log")
        logframe.pack(side=tk.LEFT, fill=tk.BOTH, expand=True)
        self.log = tk.Text(logframe, height=18, width=58, bg="#111", fg="#ddd",
                           wrap=tk.NONE)
        self.log.pack(side=tk.LEFT, fill=tk.BOTH, expand=True)
        sb = ttk.Scrollbar(logframe, command=self.log.yview)
        sb.pack(side=tk.RIGHT, fill=tk.Y)
        self.log.config(yscrollcommand=sb.set)

        # Preview (right): a notebook with a live top-down scene and the last render
        right = ttk.Frame(body)
        right.pack(side=tk.RIGHT, fill=tk.Y)
        self.preview_nb = ttk.Notebook(right)
        self.preview_nb.pack(fill=tk.BOTH, expand=True)

        # --- Live scene tab: a schematic that updates as parameters change ---
        live = ttk.Frame(self.preview_nb)
        self.preview_nb.add(live, text="Live scene")
        self.canvas = tk.Canvas(live, width=460, height=460, bg="#20232a",
                                highlightthickness=0)
        self.canvas.pack(fill=tk.BOTH, expand=True, padx=4, pady=4)
        self.canvas.bind("<Configure>", self._schedule_redraw)
        self.scene_info = ttk.Label(live, text="", justify=tk.LEFT, font=("TkDefaultFont", 8))
        self.scene_info.pack(fill=tk.X, padx=6, pady=(0, 4))

        # --- Last render tab: thumbnails of the most recent captured sample ---
        self.render_frame = ttk.Frame(self.preview_nb)
        self.preview_nb.add(self.render_frame, text="Last render")
        self.preview_label = ttk.Label(self.render_frame, text="(run a capture to preview)")
        self.preview_label.pack(padx=6, pady=6)
        self._preview_imgs = []  # keep references so Tk doesn't GC them

    # -- config <-> widgets ----------------------------------------------
    def _collect(self):
        out = {}
        for key, var in self.vars.items():
            v = var.get()
            out[key] = ("true" if v else "false") if isinstance(v, bool) else str(v)
        return out

    def _apply(self, values):
        for key, var in self.vars.items():
            if key not in values:
                continue
            raw = values[key]
            if isinstance(var, tk.BooleanVar):
                var.set(str(raw).strip().lower() in ("1", "true", "yes", "on"))
            else:
                var.set(raw)

    def _write_cfg(self, path):
        with open(path, "w") as f:
            f.write("# Generated by control_panel.py\n")
            for section, items in SCHEMA.items():
                f.write(f"\n[{section.lower()}]\n")
                vals = self._collect()
                for key, *_ in items:
                    f.write(f"{key} = {vals[key]}\n")

    def _read_cfg(self, path):
        values = {}
        with open(path) as f:
            for line in f:
                line = line.split("#", 1)[0].strip()
                if not line or line.startswith("[") or "=" not in line:
                    continue
                k, v = line.split("=", 1)
                values[k.strip()] = v.strip()
        return values

    def _load_defaults(self):
        cfg = os.path.join(PROJECT, "config", "default.cfg")
        if os.path.isfile(cfg):
            self._apply(self._read_cfg(cfg))

    def _load_cfg(self):
        path = filedialog.askopenfilename(initialdir=os.path.join(PROJECT, "config"),
                                          filetypes=[("config", "*.cfg"), ("all", "*.*")])
        if path:
            self._apply(self._read_cfg(path))
            self.status.set(f"Loaded {os.path.basename(path)}")

    def _save_cfg(self):
        path = filedialog.asksaveasfilename(initialdir=os.path.join(PROJECT, "config"),
                                            defaultextension=".cfg",
                                            filetypes=[("config", "*.cfg")])
        if path:
            self._write_cfg(path)
            self.status.set(f"Saved {os.path.basename(path)}")

    def _browse_engine(self):
        path = filedialog.askopenfilename(title="Select weed_dataset_generator executable")
        if path:
            self.engine_path.set(path)

    # -- running the engine ----------------------------------------------
    def _run(self, single):
        if self.proc is not None:
            messagebox.showinfo("Busy", "A run is already in progress.")
            return
        exe = self.engine_path.get().strip()
        if not exe or not os.path.isfile(exe):
            messagebox.showerror("Engine not found",
                                 "Build the C++ engine first (see README), then set its path.")
            return

        # Persist the current settings to a config the engine will read.
        run_cfg = os.path.join(PROJECT, "config", "_gui_run.cfg")
        self._write_cfg(run_cfg)

        out_dir = self.vars["out_dir"].get().strip() or "dataset"
        samples = "1" if single else self.vars["num_samples"].get().strip() or "1"
        cmd = [exe, "--config", run_cfg, "--out", out_dir, "--samples", samples]
        if single and self.vars["save_preview"].get():
            cmd.append("--preview")

        self.log.delete("1.0", tk.END)
        self._append_log("$ " + " ".join(cmd) + "\n")
        self.status.set("Running...")
        self._last_out = out_dir

        # Run in a worker thread so the UI stays responsive; pipe stdout to a queue.
        # Helios finds its plugin assets via HELIOS_BUILD; set it so plant
        # textures and spectral libraries resolve regardless of the cwd.
        env = dict(os.environ)
        env["HELIOS_BUILD"] = build_dir_for(exe)

        def worker():
            try:
                self.proc = subprocess.Popen(
                    cmd, cwd=PROJECT, env=env, stdout=subprocess.PIPE,
                    stderr=subprocess.STDOUT, text=True, bufsize=1)
                for line in self.proc.stdout:
                    self.log_queue.put(line)
                self.proc.wait()
            except Exception as e:
                self.log_queue.put(f"[gui] failed to launch engine: {e}\n")
            finally:
                self.log_queue.put(None)  # sentinel = finished

        threading.Thread(target=worker, daemon=True).start()

    def _stop(self):
        if self.proc and self.proc.poll() is None:
            self.proc.terminate()
            self._append_log("[gui] stop requested.\n")

    def _open_3d_preview(self):
        """Fast 3-D scene render with the OpenGL Visualizer (no radiation),
        framed with the capture camera. Opens an orbit window you then close."""
        self._launch_viewer("--preview3d", "Opening 3D preview window (close it when done)...")

    def _open_interactive(self):
        """Real-time interactive viewer: orbit the scene AND change parameters
        live with hot-keys (printed in the engine log / the window's console).
        The plants regrow and the sun moves in real time. No radiation pass."""
        self._launch_viewer("--interactive",
                            "Interactive viewer open - use the hot-keys (see log). Close window to exit.")

    def _launch_viewer(self, flag, status):
        """Shared launcher for the OpenGL viewer modes. Runs the engine in a
        worker thread (independent of captures) with HELIOS_BUILD set so plant
        textures resolve. Needs a desktop OpenGL session."""
        exe = self.engine_path.get().strip()
        if not exe or not os.path.isfile(exe):
            messagebox.showerror("Engine not found",
                                 "Build the C++ engine first (see README), then set its path.")
            return
        # Close a previous viewer window if one is still open.
        if self.preview_proc is not None and self.preview_proc.poll() is None:
            try:
                self.preview_proc.terminate()
            except Exception:
                pass

        run_cfg = os.path.join(PROJECT, "config", "_gui_run.cfg")
        self._write_cfg(run_cfg)
        env = dict(os.environ)
        env["HELIOS_BUILD"] = build_dir_for(exe)
        cmd = [exe, "--config", run_cfg, flag]

        self._append_log("$ " + " ".join(cmd) + "\n")
        self.status.set(status)

        def worker():
            try:
                self.preview_proc = subprocess.Popen(
                    cmd, cwd=PROJECT, env=env, stdout=subprocess.PIPE,
                    stderr=subprocess.STDOUT, text=True, bufsize=1)
                for line in self.preview_proc.stdout:
                    self.log_queue.put(line)
                self.preview_proc.wait()
                self.log_queue.put("[gui] viewer window closed.\n")
            except Exception as e:
                self.log_queue.put(f"[gui] viewer failed: {e}\n")

        threading.Thread(target=worker, daemon=True).start()

    def _drain_log(self):
        try:
            while True:
                item = self.log_queue.get_nowait()
                if item is None:
                    self.proc = None
                    self.status.set("Done.")
                    self._update_preview()
                else:
                    self._append_log(item)
        except queue.Empty:
            pass
        self.after(120, self._drain_log)

    def _append_log(self, text):
        self.log.insert(tk.END, text)
        self.log.see(tk.END)

    # -- rendered-output preview (after a capture) ------------------------
    def _update_preview(self):
        out_dir = getattr(self, "_last_out", "dataset")
        base = out_dir if os.path.isabs(out_dir) else os.path.join(PROJECT, out_dir)
        samples = sorted(glob.glob(os.path.join(base, "sample_*")))
        if not samples:
            return
        latest = samples[-1]
        self.preview_nb.select(self.render_frame)  # bring the render tab forward
        for w in self.render_frame.winfo_children():
            w.destroy()
        # Engine writes files prefixed with the camera label ("mscam_") as jpeg.
        # Tk's PhotoImage cannot read jpeg, so without Pillow we cannot preview
        # these; show a hint instead. With Pillow we show RGB + NIR + depth.
        candidates = [os.path.join(latest, f) for f in
                      ("mscam_RGB.jpeg", "mscam_nir.jpeg", "mscam_depth_norm.jpeg")]
        if not HAVE_PIL:
            ttk.Label(self.render_frame, justify=tk.LEFT,
                      text="Install Pillow (pip install pillow) to preview .jpeg "
                           f"outputs.\nLatest sample:\n{latest}").pack(padx=6, pady=6)
            return
        self._preview_imgs = []
        shown = 0
        for path in candidates:
            if not os.path.isfile(path):
                continue
            img = self._load_thumb(path, 300)
            if img is None:
                continue
            ttk.Label(self.render_frame, image=img, text=os.path.basename(path),
                      compound=tk.TOP).pack(padx=6, pady=4)
            self._preview_imgs.append(img)
            shown += 1
            if shown >= 2:
                break

    # -- live top-down scene preview --------------------------------------
    def _install_traces(self):
        """Redraw the live scene whenever any parameter value changes."""
        for var in self.vars.values():
            var.trace_add("write", self._schedule_redraw)

    def _schedule_redraw(self, *_):
        # Debounce: coalesce rapid edits (typing / dragging) into one redraw.
        if self._redraw_after is not None:
            try:
                self.after_cancel(self._redraw_after)
            except Exception:
                pass
        self._redraw_after = self.after(120, self._redraw_scene)

    def _gf(self, key, default):
        try:
            return float(self.vars[key].get())
        except (ValueError, KeyError, tk.TclError):
            return default

    def _gi(self, key, default):
        try:
            return int(float(self.vars[key].get()))
        except (ValueError, KeyError, tk.TclError):
            return default

    def _gb(self, key, default):
        try:
            return bool(self.vars[key].get())
        except (KeyError, tk.TclError):
            return default

    def _redraw_scene(self):
        """Draw a top-down schematic of the field that mirrors the engine's
        layout logic (soybean grid with emergence gaps, weed scattering, camera
        footprint, sun direction). Instant, so it tracks parameter edits live."""
        self._redraw_after = None
        c = self.canvas
        cw, ch = c.winfo_width(), c.winfo_height()
        if cw < 20 or ch < 20:                 # canvas not realised yet
            self.after(80, self._redraw_scene)
            return
        c.delete("all")

        # --- read parameters defensively (ignore partial/invalid input) ---
        rows = max(1, self._gi("rows", 4))
        ppr = max(1, self._gi("plants_per_row", 8))
        cs = max(0.01, self._gf("crop_spacing", 0.08))
        rs = max(0.01, self._gf("row_spacing", 0.45))
        crop_age = self._gf("crop_age", 35)
        germ = min(1.0, max(0.0, self._gf("germination_rate", 0.9)))
        wdens = max(0.0, self._gf("weed_density", 6))
        wage0, wage1 = self._gf("weed_age_min", 12), self._gf("weed_age_max", 28)
        in_row = self._gb("weeds_in_row", True)
        species = [s.strip() for s in self.vars["weed_species"].get().split(",")
                   if s.strip()] or ["weed"]
        seed = self._gi("seed", 1)
        cam_h = max(0.05, self._gf("camera_height", 1.5))
        tilt = self._gf("camera_tilt", 0.0)
        hfov = max(1.0, self._gf("hfov", 55))
        imgw = max(1, self._gi("img_width", 1024))
        sun_el = self._gf("sun_elevation", 55)
        sun_az = self._gf("sun_azimuth", 150)

        # --- geometry (metres). Rows run along +y, plants along +x ---
        fx = (ppr - 1) * cs
        fy = (rows - 1) * rs
        cx, cy = fx / 2.0, fy / 2.0
        half = cam_h * math.tan(math.radians(hfov) / 2.0)   # footprint half-width
        dy = cam_h * math.tan(math.radians(tilt))           # oblique look-at shift
        fcx, fcy = cx, cy + dy
        foot = (fcx - half, fcy - half, fcx + half, fcy + half)

        wm = 0.3                                            # weed/world margin
        xmin = min(-wm, foot[0]); xmax = max(fx + wm, foot[2])
        ymin = min(-wm, foot[1]); ymax = max(fy + wm, foot[3])
        ww, wh = max(0.1, xmax - xmin), max(0.1, ymax - ymin)
        pad = 18
        scale = min((cw - 2 * pad) / ww, (ch - 2 * pad) / wh)
        ox = (cw - ww * scale) / 2.0
        oy = (ch - wh * scale) / 2.0

        def SX(x):
            return ox + (x - xmin) * scale

        def SY(y):
            return ch - oy - (y - ymin) * scale             # flip: +y (North) up

        def disk(x, y, r_m, fill, outline):
            r = max(1.5, min(36, r_m * scale))
            c.create_oval(SX(x) - r, SY(y) - r, SX(x) + r, SY(y) + r,
                          fill=fill, outline=outline)

        # --- soil patch + faint crop rows ---
        c.create_rectangle(SX(-wm), SY(fy + wm), SX(fx + wm), SY(-wm),
                           fill=SOIL_COLOR, outline="")
        for i in range(rows):
            c.create_line(SX(-wm * 0.5), SY(i * rs), SX(fx + wm * 0.5), SY(i * rs),
                          fill="#a07d49", dash=(2, 4))

        # --- plants: one seeded RNG, soybean first then weeds (engine order) ---
        rng = random.Random(seed)
        crop_r = 0.03 + (min(70, max(5, crop_age)) - 5) / 65.0 * 0.17
        n_soy = 0
        for i in range(rows):
            for j in range(ppr):
                if rng.random() > germ:                     # emergence gap
                    continue
                jx = rng.uniform(-0.2, 0.2) * cs
                jy = rng.uniform(-0.2, 0.2) * 0.1 * rs
                disk(j * cs + jx, i * rs + jy, crop_r, SOYBEAN_COLOR, "#1f6f1f")
                n_soy += 1

        area = (fx + 2 * wm) * (fy + 2 * wm)
        n_weed = int(round(wdens * area))
        for _ in range(n_weed):
            x = rng.uniform(-wm, fx + wm)
            if in_row or rows < 2:
                y = rng.uniform(-wm, fy + wm)
            else:
                gap = rng.randint(0, rows - 2)
                y = gap * rs + rng.uniform(0.25, 0.75) * rs
            sp = rng.choice(species)
            age = rng.uniform(min(wage0, wage1), max(wage0, wage1))
            wr = 0.02 + (min(40, max(5, age)) - 5) / 35.0 * 0.06
            disk(x, y, wr, WEED_COLORS.get(sp, "#d23f3f"), "#7a2a12")

        # --- camera footprint + centre crosshair ---
        c.create_rectangle(SX(foot[0]), SY(foot[3]), SX(foot[2]), SY(foot[1]),
                           outline="#4aa3ff", width=2, dash=(5, 3))
        c.create_text(SX(fcx), SY(foot[3]) - 8, text="camera footprint",
                      fill="#4aa3ff", font=("TkDefaultFont", 8))
        c.create_line(SX(cx) - 6, SY(cy), SX(cx) + 6, SY(cy), fill="#fff", width=2)
        c.create_line(SX(cx), SY(cy) - 6, SX(cx), SY(cy) + 6, fill="#fff", width=2)

        # --- sun glyph + incoming-light arrow (azimuth clockwise from North) ---
        az = math.radians(sun_az)
        sdx, sdy = math.sin(az), math.cos(az)
        scx, scy = SX(fcx), SY(fcy)
        R = min(cw, ch) * 0.40
        sux = min(cw - 16, max(16, scx + sdx * R))
        suy = min(ch - 16, max(16, scy - sdy * R))
        sun_r = 7 + (90 - min(90, max(0, sun_el))) / 90.0 * 6   # low sun -> larger
        c.create_oval(sux - sun_r, suy - sun_r, sux + sun_r, suy + sun_r,
                      fill="#ffd23f", outline="#caa400")
        c.create_line(sux, suy, scx + sdx * R * 0.45, scy - sdy * R * 0.45,
                      fill="#ffd23f", width=2, arrow=tk.LAST)
        c.create_text(sux, suy + sun_r + 9, fill="#ffd23f", font=("TkDefaultFont", 8),
                      text=f"sun el {sun_el:.0f} az {sun_az:.0f}")

        # --- info line ---
        gsd = (2 * half) / imgw * 100.0                     # cm per pixel
        view = "nadir" if abs(tilt) < 0.5 else f"oblique {tilt:.0f}deg"
        self.scene_info.config(
            text=(f"field {fx:.2f} x {fy:.2f} m   footprint {2 * half:.2f} m   "
                  f"GSD {gsd:.2f} cm/px\n"
                  f"~{n_soy} soybean, ~{n_weed} weeds   {view}   "
                  f"(schematic preview, seed {seed})"))

    def _load_thumb(self, path, max_px):
        try:
            if HAVE_PIL:
                im = Image.open(path)
                im.thumbnail((max_px, max_px))
                return ImageTk.PhotoImage(im)
            # Tk-native PNG/GIF only; subsample to roughly max_px.
            img = tk.PhotoImage(file=path)
            w = img.width()
            factor = max(1, w // max_px)
            return img.subsample(factor, factor)
        except Exception as e:
            self._append_log(f"[gui] preview failed for {os.path.basename(path)}: {e}\n")
            return None


if __name__ == "__main__":
    ControlPanel().mainloop()
