"""The PC stats viewer's Tk window (PC_STATS_VIEWER_PLAN.md D7, D11, D12, D14, D17).

The figure on the left is ``render(data, view)``, drawn at the canvas's own size through
``FigureCanvasTkAgg``; the real Tk widgets on the right build the ``View``. Every change
re-renders the whole figure, and so does a window resize (debounced), because ``render``
lays its title out for the figure height it is given.

"Save PNG" writes the current view at the fixed save size (D18) to
``experiments/<last batch>/analysis/views/<stat>_<short view hash>.png``.
"""

from __future__ import annotations

import hashlib
import os
import tkinter as tk
from tkinter import ttk

import pandas as pd
from matplotlib.backends.backend_tkagg import FigureCanvasTkAgg

import records
from metrics import METRICS
from viewer.render import LINESTYLES, SAVE_DPI, render
from viewer.view import NONE, View, load, options

CATEGORIES = ("offense", "defense", "control", "support", "economy")
CHOOSER_COLUMNS = ("cls", "sub", "role", "party_level", "difficulty", "winner")
CHECKBOX_FILTERS = ("role", "party_level", "difficulty", "winner")
ALL = "(all)"
MAX_BATCHES = len(LINESTYLES)
RESIZE_DELAY_MS = 300


def available_batches() -> list:
    """Batches under experiments/ that have a pc_stats.parquet, sorted."""
    root = os.path.join(records.ROOT, "experiments")
    return sorted(
        d for d in os.listdir(root)
        if os.path.exists(os.path.join(root, d, "analysis", "pc_stats.parquet")))


def stat_choices() -> tuple[list, dict]:
    """Combobox lines grouped by category (D11), and label -> stat for the selectable ones."""
    lines, by_label = [], {}
    for cat in CATEGORIES:
        lines.append(f"── {cat} ──")
        for stat, (group, label, _) in METRICS.items():
            if group == cat:
                lines.append(f"   {label}")
                by_label[f"   {label}"] = stat
    return lines, by_label


def view_hash(view: View) -> str:
    filters = sorted((k, sorted(map(str, v))) for k, v in view.filters.items())
    key = repr((view.stat, view.plots_by, view.colors_by, filters, view.batches, view.zoom))
    return hashlib.sha1(key.encode()).hexdigest()[:8]


class ViewerApp:
    def __init__(self, root: tk.Tk, batches: list):
        self.root = root
        self.cache: dict = {}             # batch -> its loaded rows
        self.all_batches = available_batches()
        self.ticked = [b for b in batches if b in self.all_batches][:MAX_BATCHES] \
            or self.all_batches[-1:]
        self.canvas = None
        self.resize_job = None
        self.last_size = None

        root.title("PC stats viewer")
        self.plot_frame = tk.Frame(root, bg="white")
        self.plot_frame.pack(side="left", fill="both", expand=True)
        self.plot_frame.pack_propagate(False)
        self.plot_frame.bind("<Configure>", self.on_resize)

        side = ttk.Frame(root, padding=8)
        side.pack(side="right", fill="y")
        self.build_controls(side)
        self.refresh_filter_boxes()

    # ── controls ────────────────────────────────────────────────────────────
    def build_controls(self, side) -> None:
        lines, self.stat_by_label = stat_choices()
        self.label_of = {s: lbl for lbl, s in self.stat_by_label.items()}
        self.stat_var = tk.StringVar(value=self.label_of[next(iter(METRICS))])
        self.last_stat_line = self.stat_var.get()
        self.combo(side, "Stat", self.stat_var, lines, self.on_stat, width=34)

        self.plots_var = tk.StringVar(value="cls")
        self.combo(side, "Plots by", self.plots_var, CHOOSER_COLUMNS, self.on_plots_by)
        self.colors_var = tk.StringVar(value="sub")
        self.combo(side, "Colors by", self.colors_var, CHOOSER_COLUMNS, self.redraw)
        self.zoom_var = tk.StringVar(value=ALL)
        self.zoom_box = self.combo(side, "Zoom to", self.zoom_var, [ALL], self.redraw)
        self.cls_var = tk.StringVar(value=ALL)
        self.cls_box = self.combo(side, "Limit to class", self.cls_var, [ALL], self.on_class)

        ttk.Label(side, text=f"Batches (up to {MAX_BATCHES}; line style in tick order)")\
            .pack(anchor="w", pady=(10, 0))
        self.batch_vars = {}
        for b in self.all_batches:
            v = tk.BooleanVar(value=b in self.ticked)
            self.batch_vars[b] = v
            ttk.Checkbutton(side, text=b, variable=v,
                            command=lambda b=b: self.on_batch(b)).pack(anchor="w")
        self.style_label = ttk.Label(side, foreground="#666666")
        self.style_label.pack(anchor="w")

        self.filter_frame = ttk.Frame(side)
        self.filter_frame.pack(fill="x", pady=(10, 0))
        self.filter_vars: dict = {}

        ttk.Button(side, text="Save PNG", command=self.save_png).pack(fill="x", pady=(12, 0))
        self.status = ttk.Label(side, foreground="#666666", wraplength=260, justify="left")
        self.status.pack(anchor="w", pady=(6, 0))

    def combo(self, parent, text, var, values, command, width=20):
        ttk.Label(parent, text=text).pack(anchor="w", pady=(6, 0))
        box = ttk.Combobox(parent, textvariable=var, values=list(values), state="readonly",
                           width=width, height=45)
        box.pack(anchor="w", fill="x")
        box.bind("<<ComboboxSelected>>", lambda _e: command())
        return box

    def refresh_filter_boxes(self) -> None:
        """Rebuild the checkbox sets from the ticked batches' values, keeping old ticks."""
        data = self.data()
        old = {col: {v for v, var in vs.items() if not var.get()}
               for col, vs in self.filter_vars.items()}
        for w in self.filter_frame.winfo_children():
            w.destroy()
        self.filter_vars = {}
        for col in CHECKBOX_FILTERS:
            box = ttk.LabelFrame(self.filter_frame, text=col, padding=(6, 2))
            box.pack(fill="x", pady=2)
            self.filter_vars[col] = {}
            for i, val in enumerate(options(data, col)):
                var = tk.BooleanVar(value=val not in old.get(col, set()))
                self.filter_vars[col][val] = var
                ttk.Checkbutton(box, text=str(val), variable=var, command=self.redraw)\
                    .grid(row=i // 3, column=i % 3, sticky="w", padx=(0, 8))
        self.cls_box["values"] = [ALL] + options(data, "cls")
        if self.cls_var.get() not in self.cls_box["values"]:
            self.cls_var.set(ALL)
        self.refresh_zoom()
        self.style_label["text"] = "  ".join(
            f"{b.split('_')[-1]}: {LINESTYLES[i]}" for i, b in enumerate(self.ticked))

    def refresh_zoom(self) -> None:
        keys = options(self.data(), self.plots_var.get()) if self.ticked else []
        self.zoom_box["values"] = [ALL] + [str(k) for k in keys]
        self.zoom_keys = {str(k): k for k in keys}
        if self.zoom_var.get() not in self.zoom_box["values"]:
            self.zoom_var.set(ALL)

    # ── events ──────────────────────────────────────────────────────────────
    def on_stat(self) -> None:
        if self.stat_var.get() not in self.stat_by_label:    # a category header
            self.stat_var.set(self.last_stat_line)
            return
        self.last_stat_line = self.stat_var.get()
        self.redraw()

    def on_plots_by(self) -> None:
        self.refresh_zoom()
        self.on_class()

    def on_class(self) -> None:
        # One class's subclasses on their own: with plots by class, zoom straight to it.
        if self.plots_var.get() == "cls":
            self.zoom_var.set(self.cls_var.get())
        self.redraw()

    def on_batch(self, b: str) -> None:
        if self.batch_vars[b].get():
            if len(self.ticked) >= MAX_BATCHES:
                self.batch_vars[b].set(False)
                self.status["text"] = f"at most {MAX_BATCHES} batches"
                return
            self.ticked.append(b)
        else:
            self.ticked.remove(b)
        self.refresh_filter_boxes()
        self.redraw()

    def on_resize(self, event) -> None:
        size = (event.width, event.height)
        if size == self.last_size or min(size) < 50:
            return
        self.last_size = size
        if self.resize_job:
            self.root.after_cancel(self.resize_job)
        self.resize_job = self.root.after(RESIZE_DELAY_MS, self.redraw)

    # ── the view and the figure ─────────────────────────────────────────────
    def data(self) -> pd.DataFrame:
        for b in self.ticked:
            if b not in self.cache:
                self.cache[b] = load([b])
        frames = [self.cache[b] for b in self.ticked]
        return pd.concat(frames, ignore_index=True) if frames else pd.DataFrame(
            columns=["batch", *CHOOSER_COLUMNS])

    def view(self) -> View:
        filters = {}
        if self.cls_var.get() != ALL:
            filters["cls"] = {self.cls_var.get()}
        for col, vs in self.filter_vars.items():
            kept = {v for v, var in vs.items() if var.get()}
            if len(kept) < len(vs):
                filters[col] = kept
        zoom = self.zoom_var.get()
        return View(stat=self.stat_by_label[self.stat_var.get()],
                    plots_by=self.plots_var.get(), colors_by=self.colors_var.get(),
                    filters=filters, batches=tuple(self.ticked),
                    zoom=None if zoom == ALL else self.zoom_keys.get(zoom, zoom))

    def redraw(self) -> None:
        self.resize_job = None
        if not self.ticked:
            self.status["text"] = "tick a batch"
            return
        w, h = self.plot_frame.winfo_width(), self.plot_frame.winfo_height()
        if w < 50 or h < 50:
            return
        self.root.config(cursor="watch")
        self.root.update_idletasks()
        try:
            dpi = 100
            fig = render(self.data(), self.view(), figsize=(w / dpi, h / dpi))
            fig.set_dpi(dpi)
        finally:
            self.root.config(cursor="")
        if self.canvas is not None:
            self.canvas.get_tk_widget().destroy()
        self.canvas = FigureCanvasTkAgg(fig, master=self.plot_frame)
        widget = self.canvas.get_tk_widget()
        # The frame's size drives the figure, never the other way round: no resize hook.
        widget.unbind("<Configure>")
        widget.place(x=0, y=0, width=w, height=h)
        self.canvas.draw()

    def save_png(self) -> None:
        if not self.ticked:
            return
        view = self.view()
        out = os.path.join(records.out_dir(self.ticked[-1]), "views")
        os.makedirs(out, exist_ok=True)
        path = os.path.join(out, f"{view.stat}_{view_hash(view)}.png")
        render(self.data(), view).savefig(path, dpi=SAVE_DPI)
        self.status["text"] = f"saved {os.path.relpath(path, records.ROOT)}"


def run(batches: list) -> None:
    root = tk.Tk()
    w, h = root.winfo_screenwidth(), root.winfo_screenheight()
    root.geometry(f"{w}x{h}+0+0")
    ViewerApp(root, batches)
    root.mainloop()
