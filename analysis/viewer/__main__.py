"""PC stats viewer (PC_STATS_VIEWER_PLAN.md D15, D16, D20)::

    python3 analysis/viewer [BATCH ...]                      # the Tk window (needs DISPLAY)
    python3 analysis/viewer --save BATCH [BATCH ...] [--levels 1-4] [--difficulty High]

``--save`` writes the default view (plots by class, colors by subclass, no zoom) of every
stat in ``METRICS``, one PNG each:

  · one batch:       experiments/<batch>/analysis/hists[_tag]/NN_<stat>.png
  · several batches: experiments/<last>/analysis/hists_vs_<others>[_tag]/NN_<stat>.png

``NN`` is the stat's 1-based place in ``METRICS``; ``_tag`` is e.g. ``_L1-4_High``.
Without ``--save`` it opens the window on the batches named (default: the last by name),
which ``viewer.sh`` shows over noVNC. Like every project tool, run it in the container.
"""

from __future__ import annotations

import argparse
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))

import matplotlib  # noqa: E402
matplotlib.use("Agg")

import records  # noqa: E402
from metrics import METRICS  # noqa: E402
from viewer.render import SAVE_DPI, render  # noqa: E402
from viewer.view import View, batch_name, load  # noqa: E402


def parse_filters(args) -> tuple[dict, list]:
    filters, tag = {}, []
    if args.levels:
        lo, _, hi = args.levels.partition("-")
        lo, hi = int(lo), int(hi or lo)
        filters["party_level"] = set(range(lo, hi + 1))
        tag.append(f"L{lo}-{hi}" if hi != lo else f"L{lo}")
    if args.difficulty:
        filters["difficulty"] = {args.difficulty}
        tag.append(args.difficulty)
    return filters, tag


def save_dir(batches, tag) -> str:
    *others, last = [batch_name(b) for b in batches]
    name = "hists" + ("_vs_" + "_".join(others) if others else "")
    name += "_" + "_".join(tag) if tag else ""
    return os.path.join(records.out_dir(batches[-1]), name)


def main() -> None:
    ap = argparse.ArgumentParser(description="PC stats viewer")
    ap.add_argument("--save", nargs="+", metavar="BATCH",
                    help="write the default view of every stat as PNGs (up to 4 batches)")
    ap.add_argument("batches", nargs="*", metavar="BATCH",
                    help="batches ticked when the window opens (up to 4)")
    ap.add_argument("--levels", help="party level range, e.g. 5 or 1-4")
    ap.add_argument("--difficulty", choices=["Low", "Moderate", "High"])
    args = ap.parse_args()
    if not args.save:
        if args.levels or args.difficulty:
            sys.exit("--levels and --difficulty go with --save; the window has its own filters")
        from viewer.app import run
        run(args.batches)
        return
    if len(args.save) > 4:
        sys.exit("at most 4 batches (one line style each)")

    filters, tag = parse_filters(args)
    data = load(args.save)
    out = save_dir(args.save, tag)
    os.makedirs(out, exist_ok=True)
    for i, stat in enumerate(METRICS, 1):
        fig = render(data, View(stat=stat, filters=filters, batches=tuple(args.save)))
        fig.savefig(os.path.join(out, f"{i:02d}_{stat}.png"), dpi=SAVE_DPI)
    print(f"{len(METRICS)} figures -> {out}")


if __name__ == "__main__":
    main()
