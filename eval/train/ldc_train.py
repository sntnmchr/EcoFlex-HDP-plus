# Learned item memory for the record-based encoding of the HPU (software only).
#
# Model (bipolar form of what the HPU computes; bit 1 <-> -1, XOR <-> product):
#   P[n] = sum_i  F[i] * V[q[n, i]]          F: feature vectors, V: level vectors, D bits each
#   S[n] = sign(P[n])                        (0 -> +1, i.e. a tie gives bit 0, as in the HPU)
#   class = argmax_k  S[n] . C[k]            (the nearest class vector in Hamming distance)
# F, V and C are trained together as in the low-dimensional computing classifier of Duan et al.
# (2022): real-valued copies of the vectors, sign() in the forward pass, gradients passed
# through sign() where the argument is small (straight-through estimator), cross-entropy loss,
# Adam. Here the level vectors are a free table (one vector per level of the data file).
import numpy as np
import scipy.sparse as sp

MAGIC = b"HDCDATA1"


def load_data(path):
    raw = open(path, "rb").read()
    assert raw[:8] == MAGIC, "not a data file of hdc_bench"
    F, T, L, C, ntr, nte = np.frombuffer(raw, dtype="<u4", count=6, offset=8)
    F, T, L, C, ntr, nte = int(F), int(T), int(L), int(C), int(ntr), int(nte)
    name = raw[32:64].split(b"\0")[0].decode()
    E = F * max(T, 1)
    o = 64
    ytr = np.frombuffer(raw, dtype=np.uint8, count=ntr, offset=o); o += ntr
    xtr = np.frombuffer(raw, dtype=np.uint8, count=ntr * E, offset=o).reshape(ntr, E); o += ntr * E
    yte = np.frombuffer(raw, dtype=np.uint8, count=nte, offset=o); o += nte
    xte = np.frombuffer(raw, dtype=np.uint8, count=nte * E, offset=o).reshape(nte, E); o += nte * E
    assert o == len(raw)
    return dict(name=name, F=F, T=T, L=L, C=C, xtr=xtr, ytr=ytr, xte=xte, yte=yte)


def onehot(x, L):
    """sparse N x (F*L) matrix with a 1 at column i*L + x[n, i]"""
    n, F = x.shape
    cols = (np.arange(F, dtype=np.int64)[None, :] * L + x.astype(np.int64)).ravel()
    indptr = np.arange(0, n * F + 1, F, dtype=np.int64)
    return sp.csr_matrix((np.ones(n * F, dtype=np.float32), cols, indptr), shape=(n, F * L))


def sgn(a):
    return np.where(a >= 0, 1.0, -1.0).astype(np.float32)


class Adam:
    def __init__(self, shape, lr):
        self.m = np.zeros(shape, np.float32); self.v = np.zeros(shape, np.float32); self.t = 0; self.lr = lr

    def step(self, w, g):
        self.t += 1
        self.m = 0.9 * self.m + 0.1 * g
        self.v = 0.999 * self.v + 0.001 * g * g
        mh = self.m / (1 - 0.9 ** self.t); vh = self.v / (1 - 0.999 ** self.t)
        w -= self.lr * mh / (np.sqrt(vh) + 1e-8)
        np.clip(w, -1.0, 1.0, out=w)


def encode_bipolar(X, Fb, Vb):
    F, D = Fb.shape; L = Vb.shape[0]
    W = (Fb[:, None, :] * Vb[None, :, :]).reshape(F * L, D)
    return sgn(X @ W)


def accuracy(S, Cb, y):
    # the nearest class vector; the first one wins a tie, as in the search of hdc_bench
    return float((np.argmax(S @ Cb.T, axis=1) == y).mean() * 100.0)


def train(x, y, L, K, D, seed, epochs, lr=0.01, gamma=10.0, batch=64, clipw=1.0, xval=None, yval=None, log=None):
    """returns the binary model with the best validation accuracy: dict(Fb, Vb, Cb, epoch, val, hist)"""
    rng = np.random.default_rng(seed)
    n, F = x.shape
    Fr = rng.uniform(-1, 1, (F, D)).astype(np.float32)
    Vr = rng.uniform(-1, 1, (L, D)).astype(np.float32)
    Cr = rng.uniform(-1, 1, (K, D)).astype(np.float32)
    oF, oV, oC = Adam(Fr.shape, lr), Adam(Vr.shape, lr), Adam(Cr.shape, lr)
    X = onehot(x, L)
    Xv = onehot(xval, L) if xval is not None else None
    Y = np.eye(K, dtype=np.float32)[y]
    sF = np.float32(np.sqrt(F))
    best = None; hist = []
    for ep in range(1, epochs + 1):
        perm = rng.permutation(n)
        tot = 0.0
        for s in range(0, n, batch):
            idx = perm[s:s + batch]
            Xb = X[idx]; Yb = Y[idx]; nb = len(idx)
            Fb, Vb, Cb = sgn(Fr), sgn(Vr), sgn(Cr)
            W = (Fb[:, None, :] * Vb[None, :, :]).reshape(F * L, D)
            h = (Xb @ W) / sF
            S = sgn(h)
            z = gamma * (S @ Cb.T) / D
            z -= z.max(axis=1, keepdims=True)
            p = np.exp(z); p /= p.sum(axis=1, keepdims=True)
            tot += float(-np.log(np.maximum(p[np.arange(nb), y[idx]], 1e-12)).sum())
            dz = (p - Yb) / nb
            dC = (gamma / D) * (dz.T @ S)
            dS = (gamma / D) * (dz @ Cb)
            dP = (dS * (np.abs(h) <= clipw)) / sF
            dW = (Xb.T @ dP).reshape(F, L, D)
            dF = np.einsum("ild,ld->id", dW, Vb, optimize=True)
            dV = np.einsum("ild,id->ld", dW, Fb, optimize=True)
            oF.step(Fr, dF.astype(np.float32)); oV.step(Vr, dV.astype(np.float32)); oC.step(Cr, dC.astype(np.float32))
        Fb, Vb, Cb = sgn(Fr), sgn(Vr), sgn(Cr)
        tr = accuracy(encode_bipolar(X, Fb, Vb), Cb, y)
        va = accuracy(encode_bipolar(Xv, Fb, Vb), Cb, yval) if Xv is not None else tr
        hist.append((ep, tot / n, tr, va))
        if best is None or va > best["val"]:
            best = dict(Fb=Fb.copy(), Vb=Vb.copy(), Cb=Cb.copy(), epoch=ep, val=va, train=tr)
        if log:
            log(ep, tot / n, tr, va)
    best["hist"] = hist
    return best


# ---- binary form, as the HPU and hdc_v05.h hold it ------------------------------------------
def to_bits(b):
    """bipolar (+1 / -1) rows -> uint32 words; bit j of word w is dimension 32 * w + j; -1 <-> bit 1"""
    bits = (b < 0).astype(np.uint8)
    n, D = bits.shape
    return np.packbits(bits.reshape(n, D // 32, 32), axis=2, bitorder="little").view("<u4").reshape(n, D // 32)


def item_memory_image(Fb, Vb, items=1024):
    """items x (D / 32) words: feature vectors from item 0, level vectors at the top (as v5_init places them)"""
    F, D = Fb.shape; L = Vb.shape[0]
    im = np.zeros((items, D // 32), dtype="<u4")
    im[:F] = to_bits(Fb)
    im[items - L:] = to_bits(Vb)
    return im


def popcount32(a):
    a = a - ((a >> 1) & 0x55555555)
    a = (a & 0x33333333) + ((a >> 2) & 0x33333333)
    a = (a + (a >> 4)) & 0x0F0F0F0F
    return (a * 0x01010101 & 0xFFFFFFFF) >> 24


def nearest_bits(Sw, Cw):
    """Hamming search on packed words; the first class wins a tie"""
    d = np.stack([popcount32(Sw ^ Cw[k][None, :]).sum(axis=1) for k in range(Cw.shape[0])], axis=1)
    return np.argmin(d, axis=1)


def majority_bits(vecs_pm):
    """class vector as the HPU bundles it: bit 1 where more than half of the vectors have a 1"""
    ones = (vecs_pm < 0).sum(axis=0)
    return np.where(2 * ones > vecs_pm.shape[0], -1.0, 1.0).astype(np.float32)


def hpu_flow(Str, ytr, Ste, yte, K, epochs=30, seed=0):
    """class vectors made as on the HPU: one pass (majority), then retraining on the CPU
    (the rule of acc_study.c, mode 0). Returns (one pass test %, retrained test % at the best train epoch)"""
    D = Str.shape[1]
    ones_tr = (Str < 0).astype(np.int32)
    cnt = np.zeros((K, D), np.int32); num = np.zeros(K, np.int32)
    for k in range(K):
        cnt[k] = ones_tr[ytr == k].sum(axis=0); num[k] = int((ytr == k).sum())
    Cb = np.where(2 * cnt > num[:, None], -1.0, 1.0).astype(np.float32)
    one = accuracy(Ste, Cb, yte)
    best_tr, best_te = accuracy(Str, Cb, ytr), one
    for ep in range(epochs):
        for s in range(Str.shape[0]):
            p = int(np.argmax(Str[s] @ Cb.T)); t = int(ytr[s])
            if p != t:
                cnt[t] += ones_tr[s]; num[t] += 1; cnt[p] -= ones_tr[s]; num[p] -= 1
                Cb[t] = np.where(2 * cnt[t] > num[t], -1.0, 1.0); Cb[p] = np.where(2 * cnt[p] > num[p], -1.0, 1.0)
        tr = accuracy(Str, Cb, ytr)
        if tr > best_tr:
            best_tr, best_te = tr, accuracy(Ste, Cb, yte)
    return one, best_te
