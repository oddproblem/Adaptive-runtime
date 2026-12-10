#!/usr/bin/env python3
"""Short-horizon link forecaster trained on the testbed's own telemetry.

Question: can the engine see congestion coming a few seconds early, from the
per-link telemetry it already collects (EMA delay, one-way loss and port-counter
utilisation sampled about every 2 s into results/<run>/timeline.json)?

For every link and every sample at time t, predict the value of delay_ms, loss
and util at t + HORIZON seconds. Models compared:

  * last value   - persistence (what the engine effectively assumes today)
  * EWMA         - exponentially weighted mean of past samples
  * trend        - last value + recent slope * horizon (clipped to valid range)
  * ridge        - linear model on the link's recent history (levels, 1- and
                   3-step deltas, EWMA) of all three signals, closed-form ridge

Evaluation (no shuffling anywhere):
  * leave-one-run-out: train on every other run, test on the held-out run
  * chronological: per run, the first TRAIN_FRAC of samples train, the rest test
MAE is reported on all test points and on "transition" points only, where the
target moves away from the current value by more than a threshold. Transitions
are what a proactive reroute needs; flat stretches flatter every model.

Also reported: lead time on the engine's loss trigger (trigger_loss = 0.03):
how many seconds before the observed link loss crosses the trigger the forecast
crosses it, in the held-out run.

Honest scope: the repo holds two runs (congestion, loss) with one event each on
the same link, so these numbers are a smoke test of the method, not evidence.
The script reads every results/*/timeline.json, so each new testbed run adds
data without code changes. The forecaster is NOT wired into swap decisions.

Usage: python engine/ml/forecast_link.py --results results [--out metrics.json]
"""
import argparse
import glob
import json
import os
import sys

import numpy as np

SIGNALS = ["delay_ms", "loss", "util"]
HORIZON_S = 10.0          # predict ~5 samples ahead at the 2 s telemetry period
MAX_GAP_FACTOR = 1.5      # drop pairs whose real gap is > 1.5 x horizon (tournament pauses)
EWMA_ALPHA = 0.3
RIDGE_LAMBDA = 1.0
TRAIN_FRAC = 0.6
TRIGGER_LOSS = 0.03
TRANSITION = {"delay_ms": 2.0, "loss": 0.02, "util": 0.15}
CLIP = {"delay_ms": (0.0, None), "loss": (0.0, 1.0), "util": (0.0, 1.0)}


def load_runs(results_dir):
    runs = {}
    for path in sorted(glob.glob(os.path.join(results_dir, "*", "timeline.json"))):
        name = os.path.basename(os.path.dirname(path))
        with open(path) as f:
            tl = json.load(f)
        # the engine repeats its last status while a tournament runs (frozen
        # engine_t); keep one sample per time stamp
        tl = [e for k, e in enumerate(tl) if k == 0 or e["engine_t"] != tl[k - 1]["engine_t"]]
        if not tl:
            continue
        t = np.array([e["engine_t"] for e in tl], dtype=float)
        links = sorted(tl[0]["links"].keys())
        series = {}
        for ln in links:
            arr = np.array([[e["links"].get(ln, {}).get(s, np.nan) for s in SIGNALS] for e in tl], dtype=float)
            series[ln] = arr
        runs[name] = (t, series)
    return runs


def ewma(x, alpha):
    out = np.empty_like(x)
    acc = x[0]
    for i, v in enumerate(x):
        acc = alpha * v + (1 - alpha) * acc
        out[i] = acc
    return out


def build_rows(t, arr, require_target=True):
    """Feature rows, targets and baseline predictions for one link of one run.

    require_target=False keeps every sample (target NaN when there is no sample
    HORIZON_S later), so a forecast exists at every time step for lead-time checks."""
    n = len(t)
    ew = np.stack([ewma(arr[:, k], EWMA_ALPHA) for k in range(len(SIGNALS))], axis=1)
    rows, ys, cur, base_ew, base_tr, times = [], [], [], [], [], []
    for i in range(3, n):
        # target index: first sample at least HORIZON_S later
        j = np.searchsorted(t, t[i] + HORIZON_S)
        has_target = j < n and (t[j] - t[i]) <= MAX_GAP_FACTOR * HORIZON_S and np.all(np.isfinite(arr[j]))
        if require_target and not has_target:
            continue
        x = arr[i]
        if np.any(~np.isfinite(x)) or np.any(~np.isfinite(arr[i - 3])):
            continue
        t_target = t[j] if has_target else t[i] + HORIZON_S
        d1 = arr[i] - arr[i - 1]
        d3 = arr[i] - arr[i - 3]
        rows.append(np.concatenate([x, d1, d3, ew[i]]))
        ys.append(arr[j] if has_target else np.full(len(SIGNALS), np.nan))
        cur.append(x)
        base_ew.append(ew[i])
        dt3 = max(t[i] - t[i - 3], 1e-6)
        base_tr.append(x + d3 / dt3 * (t_target - t[i]))
        times.append(t[i])
    if not rows:
        return None
    return dict(X=np.array(rows), y=np.array(ys), cur=np.array(cur), ew=np.array(base_ew),
                tr=np.array(base_tr), t=np.array(times))


def clip(pred):
    out = pred.copy()
    for k, s in enumerate(SIGNALS):
        lo, hi = CLIP[s]
        out[:, k] = np.clip(out[:, k], lo, hi if hi is not None else np.inf)
    return out


def fit_ridge(X, Y):
    mu, sd = X.mean(0), X.std(0)
    sd[sd < 1e-9] = 1.0
    Z = np.hstack([(X - mu) / sd, np.ones((len(X), 1))])
    A = Z.T @ Z + RIDGE_LAMBDA * np.eye(Z.shape[1])
    A[-1, -1] -= RIDGE_LAMBDA          # do not shrink the intercept
    W = np.linalg.solve(A, Z.T @ Y)
    return lambda Xn: np.hstack([(Xn - mu) / sd, np.ones((len(Xn), 1))]) @ W


def concat(parts):
    keys = parts[0].keys()
    return {k: np.concatenate([p[k] for p in parts]) for k in keys}


def score(test, preds):
    res = {}
    for name, p in preds.items():
        p = clip(p)
        res[name] = {}
        for k, s in enumerate(SIGNALS):
            err = np.abs(p[:, k] - test["y"][:, k])
            moving = np.abs(test["y"][:, k] - test["cur"][:, k]) > TRANSITION[s]
            res[name][s] = {
                "mae_all": float(err.mean()),
                "mae_transitions": float(err[moving].mean()) if moving.any() else None,
                "n_all": int(len(err)),
                "n_transitions": int(moving.sum()),
            }
    return res


def lead_time(t, arr, predictor):
    """Lead time on TRIGGER_LOSS, with false alarms counted.

    lead_s: seconds by which the first *true* forecast alarm precedes the first
    observed crossing. A forecast alarm at time t is true if the observed loss
    actually exceeds the trigger somewhere in (t, t + HORIZON_S]; otherwise it
    is a false alarm. Without this check an early spurious spike would show up
    as a large positive "lead".
    """
    d = build_rows(t, arr, require_target=False)
    if d is None:
        return None
    loss_k = SIGNALS.index("loss")
    tt = d["t"]
    obs = d["cur"][:, loss_k]
    pred = clip(predictor(d))[:, loss_k]
    alarms = np.where(pred > TRIGGER_LOSS)[0]
    true_alarm, false_alarms = [], 0
    for i in alarms:
        window = (tt > tt[i]) & (tt <= tt[i] + HORIZON_S)
        if obs[i] > TRIGGER_LOSS or (window.any() and (obs[window] > TRIGGER_LOSS).any()):
            true_alarm.append(i)
        else:
            false_alarms += 1
    obs_cross = np.where(obs > TRIGGER_LOSS)[0]
    out = {"alarms": int(len(alarms)), "false_alarms": int(false_alarms),
           "observed_cross_t": None, "first_true_alarm_t": None, "lead_s": None}
    if len(obs_cross):
        t_obs = tt[obs_cross[0]]
        out["observed_cross_t"] = float(t_obs)
        if true_alarm:
            t_fc = tt[true_alarm[0]]
            out["first_true_alarm_t"] = float(t_fc)
            out["lead_s"] = float(t_obs - t_fc)
    return out


def evaluate(train_parts, test_parts):
    tr, te = concat(train_parts), concat(test_parts)
    ridge = fit_ridge(tr["X"], tr["y"])
    preds = {"last_value": te["cur"], "ewma": te["ew"], "trend": te["tr"], "ridge": ridge(te["X"])}
    return score(te, preds), ridge


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--results", default="results")
    ap.add_argument("--out", default=None, help="write metrics JSON here")
    args = ap.parse_args()

    runs = load_runs(args.results)
    if not runs:
        sys.exit(f"no results/*/timeline.json under {args.results}")
    per_run = {}
    for name, (t, series) in runs.items():
        per_run[name] = [r for r in (build_rows(t, a) for a in series.values()) if r is not None]
    n_rows = sum(len(p["y"]) for parts in per_run.values() for p in parts)
    report = {
        "horizon_s": HORIZON_S, "runs": sorted(runs), "samples": int(n_rows),
        "caveat": ("Only %d run(s), one injected event each; treat as a smoke test of the method, "
                   "not as evidence that forecasting beats persistence." % len(runs)),
        "leave_one_run_out": {}, "chronological": None, "loss_trigger_lead_time": {},
    }

    if len(runs) >= 2:
        for held in runs:
            train = [p for n, parts in per_run.items() if n != held for p in parts]
            test = per_run[held]
            res, ridge = evaluate(train, test)
            report["leave_one_run_out"][held] = res
            t, series = runs[held]
            for ln, arr in series.items():
                lt = {
                    "ridge": lead_time(t, arr, lambda d: ridge(d["X"])),
                    "trend": lead_time(t, arr, lambda d: d["tr"]),
                    "last_value": lead_time(t, arr, lambda d: d["cur"]),
                }
                if lt["last_value"] is not None and (
                        lt["last_value"]["observed_cross_t"] is not None
                        or any(v and v["alarms"] for v in lt.values())):
                    report["loss_trigger_lead_time"][f"{held}/{ln}"] = lt

    train, test = [], []
    for parts in per_run.values():
        for p in parts:
            cut = int(len(p["y"]) * TRAIN_FRAC)
            if cut == 0 or cut == len(p["y"]):
                continue
            train.append({k: v[:cut] for k, v in p.items()})
            test.append({k: v[cut:] for k, v in p.items()})
    if train and test:
        report["chronological"], _ = evaluate(train, test)

    # ---- print ----------------------------------------------------------
    print(f"runs: {', '.join(report['runs'])} | {n_rows} (link, time) samples | horizon {HORIZON_S:.0f} s")
    print("CAVEAT:", report["caveat"])

    def table(title, res):
        print(f"\n{title}")
        print(f"{'model':<11}" + "".join(f"{s + ' all':>14}{s + ' trans':>16}" for s in SIGNALS))
        for m, r in res.items():
            cells = ""
            for s in SIGNALS:
                a, tr_ = r[s]["mae_all"], r[s]["mae_transitions"]
                cells += f"{a:>14.4f}" + (f"{tr_:>16.4f}" if tr_ is not None else f"{'-':>16}")
            print(f"{m:<11}{cells}")
        any_s = next(iter(res.values()))
        print("n transitions: " + ", ".join(f"{s}={any_s[s]['n_transitions']}/{any_s[s]['n_all']}" for s in SIGNALS))

    for held, res in report["leave_one_run_out"].items():
        table(f"MAE, leave-one-run-out, test run = {held}", res)
    if report["chronological"]:
        table(f"MAE, chronological split (first {int(TRAIN_FRAC * 100)}% of each run trains)", report["chronological"])
    if report["loss_trigger_lead_time"]:
        print(f"\nloss trigger (> {TRIGGER_LOSS}) on the held-out run: lead of the first TRUE alarm "
              f"(observed loss crosses within {HORIZON_S:.0f} s), and false alarms / all alarms")
        tot = {}
        for key, lt in report["loss_trigger_lead_time"].items():
            parts = []
            for m, v in lt.items():
                if v is None:
                    parts.append(f"{m}: -")
                    continue
                lead = "no event" if v["observed_cross_t"] is None else (
                    "missed" if v["lead_s"] is None else f"{v['lead_s']:+.1f} s")
                parts.append(f"{m}: {lead}, FA {v['false_alarms']}/{v['alarms']}")
                a = tot.setdefault(m, [0, 0])
                a[0] += v["false_alarms"]; a[1] += v["alarms"]
            print(f"  {key:<26} " + " | ".join(parts))
        print("  total false alarms / alarms: " + ", ".join(f"{m} {a[0]}/{a[1]}" for m, a in tot.items()))
        report["false_alarm_totals"] = tot

    if args.out:
        with open(args.out, "w") as f:
            json.dump(report, f, indent=2)
        print(f"\nwrote {args.out}")


if __name__ == "__main__":
    main()
