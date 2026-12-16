#!/usr/bin/env python3
"""Make the data files of hdc_bench (format "HDCDATA1") from the public data sets.

  UCIHAR  Human Activity Recognition Using Smartphones (UCI id 240):
          X_train.txt, y_train.txt, X_test.txt, y_test.txt (561 features, 6 classes,
          the train/test split of the data set)
  CARDIO  Cardiotocography (UCI id 193): the raw data sheet of CTG.xls saved as CSV
          (21 features, 3 classes NSP). AC, FM, UC, DL, DS, DP are divided by the
          length of the record (e - b), as in the UCI description (per second).
          A random 80 % of the records is the train set (fixed seed).
  EMG     dataset.mat of https://github.com/abbas-rahimi/HDC-EMG (4 channels, 5 classes,
          5 subjects). A sample is a window of 3 successive readings with one label;
          the windows do not overlap. The first 25 % of the windows of each subject
          and class is the train set (as learningFrac = 0.25 in that repository).

Levels: UCIHAR and CARDIO: each feature is scaled with the minimum and maximum of the
train set and cut into L equal steps. EMG: the reading rounded to an integer, 0 to 21
(as in that repository).

usage: make_data.py [--ucihar DIR] [--ctg FILE.csv] [--emg dataset.mat] [--out DIR]
                    [--levels L] [--quantile] [--emg-stride S] [--emg-step D]
                    [--emg-subjects 1,2,3,4,5] [--suffix TEXT]
"""
import argparse
import csv
import hashlib
import os
import struct

import numpy as np


def write(path, name, F, T, L, C, ytr, xtr, yte, xte):
    xtr = np.ascontiguousarray(xtr, dtype=np.uint8)
    xte = np.ascontiguousarray(xte, dtype=np.uint8)
    ytr = np.ascontiguousarray(ytr, dtype=np.uint8)
    yte = np.ascontiguousarray(yte, dtype=np.uint8)
    E = F * max(T, 1)
    assert xtr.shape == (len(ytr), E) and xte.shape == (len(yte), E)
    assert xtr.max() < L and xte.max() < L and ytr.max() < C and yte.max() < C
    blob = b"HDCDATA1" + struct.pack("<6I", F, T, L, C, len(ytr), len(yte)) + name.encode().ljust(32, b"\0")[:32]
    blob += ytr.tobytes() + xtr.tobytes() + yte.tobytes() + xte.tobytes()
    with open(path, "wb") as f:
        f.write(blob)
    counts = np.bincount(ytr, minlength=C).tolist()
    print("%s: %s, %d features, %d time steps, %d levels, %d classes, train %d %s, test %d, %d bytes, sha256 %s" % (
        os.path.basename(path), name, F, T, L, C, len(ytr), counts, len(yte), len(blob), hashlib.sha256(blob).hexdigest()[:16]))


def levels(xtr, xte, L, quantile=False):
    if quantile:
        # level borders at the quantiles of the train set (equal numbers of train values per level)
        qtr = np.empty(xtr.shape, dtype=np.uint8)
        qte = np.empty(xte.shape, dtype=np.uint8)
        for j in range(xtr.shape[1]):
            edges = np.unique(np.quantile(xtr[:, j], np.arange(1, L) / L))
            qtr[:, j] = np.searchsorted(edges, xtr[:, j], side="right")
            qte[:, j] = np.searchsorted(edges, xte[:, j], side="right")
        return qtr, qte
    lo = xtr.min(axis=0)
    span = xtr.max(axis=0) - lo
    span[span == 0] = 1.0
    q = lambda x: np.clip(np.floor((x - lo) / span * L), 0, L - 1).astype(np.uint8)
    return q(xtr), q(xte)


def ucihar(d, out, L, suffix, quantile):
    xtr = np.loadtxt(os.path.join(d, "X_train.txt"), dtype=np.float32)
    xte = np.loadtxt(os.path.join(d, "X_test.txt"), dtype=np.float32)
    ytr = np.loadtxt(os.path.join(d, "y_train.txt"), dtype=np.int64) - 1
    yte = np.loadtxt(os.path.join(d, "y_test.txt"), dtype=np.int64) - 1
    qtr, qte = levels(xtr, xte, L, quantile)
    write(os.path.join(out, "data_ucihar%s.bin" % suffix), "ucihar", 561, 0, L, 6, ytr, qtr, yte, qte)


def cardio(path, out, L, suffix, quantile):
    with open(path, newline="", encoding="utf-8", errors="replace") as f:
        rows = list(csv.reader(f))
    head = rows[0]
    col = {n: head.index(n) for n in head}
    feats = ["LB", "AC", "FM", "UC", "DL", "DS", "DP", "ASTV", "MSTV", "ALTV", "MLTV", "Width", "Min", "Max", "Nmax", "Nzeros",
             "Mode", "Mean", "Median", "Variance", "Tendency"]
    x, y = [], []
    for r in rows[1:]:
        if len(r) <= col["NSP"] or r[col["NSP"]] not in ("1", "2", "3"):
            continue
        sec = float(r[col["e"]]) - float(r[col["b"]])
        v = [float(r[col[n]]) for n in feats]
        for n in ("AC", "FM", "UC", "DL", "DS", "DP"):
            v[feats.index(n)] /= sec
        x.append(v)
        y.append(int(r[col["NSP"]]) - 1)
    x = np.array(x, dtype=np.float64)
    y = np.array(y)
    order = np.random.RandomState(2026).permutation(len(y))
    ntr = int(round(0.8 * len(y)))
    tr, te = order[:ntr], order[ntr:]
    qtr, qte = levels(x[tr], x[te], L, quantile)
    write(os.path.join(out, "data_cardio%s.bin" % suffix), "cardio", 21, 0, L, 3, y[tr], qtr, y[te], qte)


def emg(path, out, stride, suffix, step, subjects):
    import scipy.io
    m = scipy.io.loadmat(path)
    xtr, ytr, xte, yte = [], [], [], []
    for s in subjects:
        d = np.clip(np.rint(m["COMPLETE_%d" % s]), 0, 21).astype(np.uint8)
        lab = m["LABEL_%d" % s].ravel().astype(np.int64) - 1
        n = (len(lab) - 2 * step - 1) // stride + 1
        idx = np.arange(n) * stride
        same = (lab[idx] == lab[idx + step]) & (lab[idx] == lab[idx + 2 * step])
        idx = idx[same]
        win = np.stack([d[idx], d[idx + step], d[idx + 2 * step]], axis=1).reshape(len(idx), 12)  # element j = feature j % 4 of time step j // 4
        wl = lab[idx]
        for c in range(5):
            k = np.flatnonzero(wl == c)
            cut = len(k) // 4
            xtr.append(win[k[:cut]]); ytr.append(wl[k[:cut]])
            xte.append(win[k[cut:]]); yte.append(wl[k[cut:]])
    xtr, ytr, xte, yte = np.concatenate(xtr), np.concatenate(ytr), np.concatenate(xte), np.concatenate(yte)
    # the train set in a fixed random order (the labels are not grouped)
    p = np.random.RandomState(2026).permutation(len(ytr))
    write(os.path.join(out, "data_emg%s.bin" % suffix), "emg", 4, 3, 22, 5, ytr[p], xtr[p], yte, xte)


if __name__ == "__main__":
    ap = argparse.ArgumentParser()
    ap.add_argument("--ucihar")
    ap.add_argument("--ctg")
    ap.add_argument("--emg")
    ap.add_argument("--out", default=".")
    ap.add_argument("--levels", type=int, default=16)
    ap.add_argument("--emg-stride", type=int, default=3)
    ap.add_argument("--suffix", default="")
    ap.add_argument("--quantile", action="store_true", help="level borders at the quantiles of the train set")
    ap.add_argument("--emg-step", type=int, default=1, help="distance of the 3 readings of a window")
    ap.add_argument("--emg-subjects", default="1,2,3,4,5")
    a = ap.parse_args()
    os.makedirs(a.out, exist_ok=True)
    if a.ucihar:
        ucihar(a.ucihar, a.out, a.levels, a.suffix, a.quantile)
    if a.ctg:
        cardio(a.ctg, a.out, a.levels, a.suffix, a.quantile)
    if a.emg:
        emg(a.emg, a.out, a.emg_stride, a.suffix, a.emg_step, [int(t) for t in a.emg_subjects.split(",")])
