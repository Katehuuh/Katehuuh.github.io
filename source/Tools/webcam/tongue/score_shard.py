"""GPU job: networks' logits for the faces of one shard. python -I score_shard.py <shard stem> <net name> [<net name>...] -> W/nets/<shard>__<net>.npz"""
import sys as _s, pathlib as _p; _s.path.insert(0, str(_p.Path(__file__).resolve().parent)); from paths import *
import sys, time; from pathlib import Path; sys.path.insert(0, str(Path(__file__).parent)); T0 = time.time()
from tlib import *
f = W / 'gen' / f'{sys.argv[1]}.npz'; q = np.load(f if f.exists() else W / 'pool' / 'faces' / f'{sys.argv[1]}.npz'); X = torch.from_numpy(q['crop'])
for name in sys.argv[2:]:
    d = torch.load(W / 'nets' / f'{name}.pt'); net = Net(d['kind']); net.load_state_dict({k: v.float() if v.dtype.is_floating_point else v for k, v in d['net'].items()}); net.cuda().eval(); z = []
    with torch.no_grad(), torch.autocast('cuda', torch.bfloat16):
        for k in range(0, len(X), 512): v = view(X[k:k + 512].cuda()); z.append(((net(v) + net(v.flip(3))) / 2).float().cpu())
    np.savez(W / 'nets' / f'{sys.argv[1]}__{name}.npz', z=torch.cat(z).numpy()); print(sys.argv[1], name, len(X), f'{time.time() - T0:.0f} s', flush=True)
