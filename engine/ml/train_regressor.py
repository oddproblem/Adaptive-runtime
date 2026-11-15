#!/usr/bin/env python3
"""
Train the link-weight regressor  (V3, regression only - no scenario labels).

Spec section 3c: the regressor is fed normalized Delay, Loss and Inverse
Bottleneck Bandwidth and outputs the dynamic per-link weight W_link.

So this is a pure regression:
    inputs  = [ delay_ms, loss_ratio, inverse_bottleneck_bw ]   (3, as the spec lists)
    target  = W_link, a COST that is high for a bad link and low for a good one.

The dataset has no ground-truth "link weight", but it does have a measured
quality outcome per scenario: `score` in [0,100] (higher = better). We define
the training target as the complementary cost

    W_link_target = 100 - score            # high score  -> low weight

which is exactly what a routing cost should be: worse links cost more. The
scenario category labels (A_Excellent ...) are NOT used anywhere, so no
classifier exists and none is needed.

Honesty note: `score` is, in this dataset, strongly driven by loss and latency
(r approx -0.98 and -0.94). A regressor on these inputs will therefore fit well;
the value it adds over a hand formula is the learned non-linear interaction
between the three inputs. The reported R2/MAE are on a held-out test split so
they are not inflated by memorisation. All metrics are printed as-is.
"""

import json
import os
import sys

import numpy as np
import pandas as pd
import xgboost as xgb
from sklearn.model_selection import train_test_split
from sklearn.preprocessing import StandardScaler
from sklearn.metrics import r2_score, mean_absolute_error

import argparse
from pathlib import Path

HERE = Path(__file__).resolve().parent                 # engine/ml
ROOT = HERE.parent.parent                              # repository root
EPS = 1e-6

FEATURES = ["delay_ms", "loss_ratio", "inv_bottleneck_bw"]


def parse_args():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--dataset", default=os.environ.get("DATASET", str(ROOT / "network_dataset_raw.csv")))
    ap.add_argument("--outdir", default=os.environ.get("OUTDIR", str(HERE.parent / "models" / "v3")))
    # dataset column names (any dataset with these four quantities works)
    ap.add_argument("--col-delay", default="latency")
    ap.add_argument("--col-loss", default="loss")
    ap.add_argument("--col-throughput", default="throughput")
    ap.add_argument("--col-score", default="score", help="quality in [0,100]; target = 100 - score")
    ap.add_argument("--col-hops", default="avg_hop_count")
    ap.add_argument("--col-bandwidth", default="offered_load_mbps")
    ap.add_argument("--seed", type=int, default=42)
    ap.add_argument("--test-size", type=float, default=0.2)
    ap.add_argument("--n-estimators", type=int, default=400)
    ap.add_argument("--max-depth", type=int, default=5)
    ap.add_argument("--learning-rate", type=float, default=0.05)
    ap.add_argument("--subsample", type=float, default=0.9)
    ap.add_argument("--colsample", type=float, default=0.9)
    ap.add_argument("--reg-lambda", type=float, default=1.0)
    ap.add_argument("--n-jobs", type=int, default=max(1, (os.cpu_count() or 2) // 2))
    return ap.parse_args()


def main():
    a = parse_args()
    CSV, OUT, SEED = a.dataset, a.outdir, a.seed
    os.makedirs(OUT, exist_ok=True)
    df = pd.read_csv(CSV)
    print(f"[data] {CSV}: {df.shape[0]} rows, {df.shape[1]} cols")

    # --- build the 3 spec inputs from measurable columns ---------------------
    delay = df[a.col_delay].to_numpy(float)                     # ms
    loss = df[a.col_loss].to_numpy(float)                       # ratio [0,1]
    # achieved throughput is the realised bottleneck capacity of the scenario;
    # inverse bottleneck bandwidth = 1 / throughput  (low bw -> high cost term)
    thr = df[a.col_throughput].to_numpy(float)
    inv_bw = 1.0 / np.maximum(thr, EPS)

    X = np.column_stack([delay, loss, inv_bw])
    # --- target: cost = 100 - quality score ----------------------------------
    y = 100.0 - df[a.col_score].to_numpy(float)
    print(f"[target] W_link = 100 - score : min={y.min():.2f} max={y.max():.2f} "
          f"mean={y.mean():.2f}")

    X_tr, X_te, y_tr, y_te = train_test_split(X, y, test_size=a.test_size, random_state=SEED)

    scaler = StandardScaler().fit(X_tr)
    X_tr_s = scaler.transform(X_tr)
    X_te_s = scaler.transform(X_te)

    model = xgb.XGBRegressor(
        n_estimators=a.n_estimators, max_depth=a.max_depth, learning_rate=a.learning_rate,
        subsample=a.subsample, colsample_bytree=a.colsample, reg_lambda=a.reg_lambda,
        objective="reg:squarederror", random_state=SEED, n_jobs=a.n_jobs,
    )
    model.fit(X_tr_s, y_tr, eval_set=[(X_te_s, y_te)], verbose=False)

    pred = model.predict(X_te_s)
    r2 = r2_score(y_te, pred)
    mae = mean_absolute_error(y_te, pred)
    print(f"[test] R2={r2:.4f}  MAE={mae:.3f} (W_link units, 0..100)")
    imp = dict(zip(FEATURES, (float(v) for v in model.feature_importances_)))
    print(f"[test] feature importance: {imp}")

    # monotonicity sanity: hold delay & bw at median, sweep loss up -> cost up
    med = np.median(X_tr, axis=0)
    probe = np.array([[med[0], l, med[2]] for l in (0.0, 0.1, 0.3, 0.6)])
    sweep = model.predict(scaler.transform(probe))
    print(f"[sanity] loss 0->0.6 gives W_link {np.round(sweep,2).tolist()} "
          f"({'monotonic up' if np.all(np.diff(sweep) >= -0.5) else 'NOT monotonic'})")

    # --- save artefacts the C++ engine loads ---------------------------------
    booster = model.get_booster()
    booster.save_model(os.path.join(OUT, "regressor.json"))
    with open(os.path.join(OUT, "scaler_regressor.json"), "w") as f:
        json.dump({"features": FEATURES,
                   "mean": scaler.mean_.tolist(),
                   "scale": scaler.scale_.tolist()}, f, indent=2)
    with open(os.path.join(OUT, "features_regressor.txt"), "w") as f:
        f.write("\n".join(FEATURES) + "\n")
    with open(os.path.join(OUT, "regressor_metrics.json"), "w") as f:
        json.dump({"r2": r2, "mae": mae, "n_train": len(y_tr),
                   "n_test": len(y_te), "importance": imp,
                   "target": "100 - score", "inputs": FEATURES}, f, indent=2)
    # --- dataset statistics for z-score normalisation of J(P) and Goodness ---
    def zs(col):
        a = np.asarray(col, float)
        return {"mean": float(a.mean()), "std": float(a.std())}
    norm = {
        "delay_ms": zs(df[a.col_delay]),
        "latency_ms": zs(df[a.col_delay]),
        "loss": zs(df[a.col_loss]),
        "inv_bw": zs(1.0 / np.maximum(df[a.col_throughput], EPS)),
        "hops": zs(df[a.col_hops]),
        "bandwidth_mbps": zs(df[a.col_bandwidth]),
        "throughput_mbps": zs(df[a.col_throughput]),
        "_note": "z-score stats from network_dataset_raw.csv; no scenario labels used",
    }
    with open(os.path.join(OUT, "normalization.json"), "w") as f:
        json.dump(norm, f, indent=2)
    print(f"[save] wrote normalization.json, regressor.json, scaler_regressor.json, "
          f"features_regressor.txt, regressor_metrics.json to {OUT}")


if __name__ == "__main__":
    sys.exit(main())
