"""The mean of several trainings' weights as one network: the shipped file is e39 and f39 (python -I avg.py m39 e39 f39, then tongue_net.py export nets/m39.pt <folder>).
They must come from one another (f39 started from e39), or the mean is no network. Light. python -I avg.py <out> <net> <net> [<net>...]      nets/<out>.pt; with --check it only compares"""
import sys as _s, pathlib as _p; _s.path.insert(0, str(_p.Path(__file__).resolve().parent)); from paths import *
import sys, torch
o, *L = [a for a in sys.argv[1:] if a != '--check']; O = WORK / 'nets'; S = [torch.load(O / f'{n}.pt', map_location='cpu') for n in L]; assert len({s['kind'] for s in S}) == 1, 'networks of two kinds'
M = {k: torch.stack([s['net'][k].float() for s in S]).mean(0).half() if v.dtype.is_floating_point else v for k, v in S[0]['net'].items()}
if '--check' in sys.argv:
    H = torch.load(O / f'{o}.pt', map_location='cpu')['net']; print(o, 'is' if M.keys() == H.keys() and all(torch.equal(M[k], H[k]) for k in M) else 'IS NOT', 'the mean of', L, f'({len(M)} tensors)')
else: torch.save(dict(net=M, kind=S[0]['kind']), O / f'{o}.pt'); print(o, '= the mean of', L)
