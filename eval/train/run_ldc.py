# Runs the learned item memory study: one job per (task, dimension, seed).
# usage: python3 run_ldc.py <out folder> <task> <epochs> <dims, comma> <seeds, comma> [workers]
import sys, os, json, time
import numpy as np
from multiprocessing import Pool

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import ldc_train as lt

# folder with data_<task>.bin made by eval/board/ecoflex_v05_board/make_data.py
DATA = os.environ.get('HDC_DATA', os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'data'))
LR, GAMMA, BATCH, CLIP, VAL = 0.01, 10.0, 64, 1.0, 0.15


def job(a):
    out, task, epochs, D, seed = a
    t0 = time.time()
    d = lt.load_data(f'{DATA}/data_{task}.bin')
    L, K = d['L'], d['C']
    rng = np.random.default_rng(1000 + seed)
    idx = rng.permutation(len(d['ytr'])); nv = int(len(idx) * VAL)
    tr, va = idx[nv:], idx[:nv]
    m = lt.train(d['xtr'][tr], d['ytr'][tr], L, K, D, seed=seed, epochs=epochs, lr=LR, gamma=GAMMA, batch=BATCH, clipw=CLIP,
                 xval=d['xtr'][va], yval=d['ytr'][va])
    Xtr, Xte = lt.onehot(d['xtr'], L), lt.onehot(d['xte'], L)
    Str, Ste = lt.encode_bipolar(Xtr, m['Fb'], m['Vb']), lt.encode_bipolar(Xte, m['Fb'], m['Vb'])
    test_learned = lt.accuracy(Ste, m['Cb'], d['yte'])
    one, retr = lt.hpu_flow(Str, d['ytr'], Ste, d['yte'], K, epochs=30, seed=seed)
    # the same test accuracy from the packed binary vectors (what the board computes)
    pred = lt.nearest_bits(lt.to_bits(Ste), lt.to_bits(m['Cb']))
    test_bits = float((pred == d['yte']).mean() * 100)
    im = lt.item_memory_image(m['Fb'], m['Vb'])
    im.tofile(f'{out}/im_{task}_d{D}_s{seed}.bin')
    lt.to_bits(m['Cb']).astype('<u4').tofile(f'{out}/cv_{task}_d{D}_s{seed}.bin')
    pred.astype(np.uint8).tofile(f'{out}/pred_{task}_d{D}_s{seed}.bin')
    json.dump(m['hist'], open(f'{out}/hist_{task}_d{D}_s{seed}.json', 'w'))
    return dict(task=task, bits=D, seed=seed, epochs=epochs, best_epoch=m['epoch'], val=m['val'], train=m['train'],
                test_learned=test_learned, test_bits=test_bits, test_onepass=one, test_retrain=retr, seconds=round(time.time() - t0, 1))


if __name__ == '__main__':
    out, task, epochs = sys.argv[1], sys.argv[2], int(sys.argv[3])
    dims = [int(x) for x in sys.argv[4].split(',')]; seeds = [int(x) for x in sys.argv[5].split(',')]
    workers = int(sys.argv[6]) if len(sys.argv) > 6 else 2
    os.makedirs(out, exist_ok=True)
    jobs = [(out, task, epochs, D, s) for D in sorted(dims, reverse=True) for s in seeds]
    rows = []
    with Pool(workers) as p:
        for r in p.imap_unordered(job, jobs):
            rows.append(r)
            print(json.dumps(r), flush=True)
    import csv
    with open(f'{out}/ldc_{task}.csv', 'w', newline='') as f:
        w = csv.DictWriter(f, fieldnames=list(rows[0].keys())); w.writeheader()
        for r in sorted(rows, key=lambda r: (-r['bits'], r['seed'])): w.writerow(r)
    print('done', task, len(rows))
