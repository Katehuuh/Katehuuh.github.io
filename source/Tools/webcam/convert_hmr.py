"""InstantHMR fit graph (fp16) -> a copy onnxruntime-web's WebGPU runs: fp32 weights and casts, MaxPool ceil_mode 0, Slice axes in order
(the three changes the instanthmr-web copy of the non-commercial medium model documents). Usage: convert_hmr.py <in.onnx> <out.onnx>"""
import sys, numpy as np, onnx
from onnx import numpy_helper, helper, TensorProto
m = onnx.load(sys.argv[1])
g = m.graph
F16, F32 = TensorProto.FLOAT16, TensorProto.FLOAT
inits = {t.name: t for t in g.initializer}
n_init = n_cast = n_const = n_vi = n_pool = n_slice = 0
for t in g.initializer:
    if t.data_type == F16:
        a = numpy_helper.to_array(t).astype(np.float32); t.CopyFrom(numpy_helper.from_array(a, t.name)); n_init += 1
consts = {}
for node in g.node:
    for at in node.attribute:
        if node.op_type == 'Cast' and at.name == 'to' and at.i == F16:
            at.i = F32; n_cast += 1
        if at.type == onnx.AttributeProto.TENSOR and at.t.data_type == F16:
            a = numpy_helper.to_array(at.t).astype(np.float32); at.t.CopyFrom(numpy_helper.from_array(a, at.t.name)); n_const += 1
        if node.op_type == 'MaxPool' and at.name == 'ceil_mode' and at.i == 1:
            at.i = 0; n_pool += 1
    if node.op_type == 'Constant':
        for at in node.attribute:
            if at.name == 'value': consts[node.output[0]] = at
def tensor_of(name):
    if name in inits: return inits[name], 'init'
    if name in consts: return consts[name].t, 'const'
    return None, None
for node in g.node:
    if node.op_type != 'Slice' or len(node.input) < 4: continue
    ax, _ = tensor_of(node.input[3])
    if ax is None: continue
    axes = numpy_helper.to_array(ax)
    if len(axes) < 2 or list(axes) == sorted(axes): continue
    order = np.argsort(axes)
    for k in (1, 2, 3, 4):
        if k >= len(node.input) or not node.input[k]: continue
        t, _ = tensor_of(node.input[k])
        if t is None: raise SystemExit('slice input not constant ' + node.name)
        a = numpy_helper.to_array(t)[order]
        t.CopyFrom(numpy_helper.from_array(a, t.name))
    n_slice += 1
for coll in (g.value_info, g.input, g.output):
    for vi in coll:
        if vi.type.tensor_type.elem_type == F16:
            vi.type.tensor_type.elem_type = F32; n_vi += 1
meta = {p.key: p.value for p in m.metadata_props}
print('initializers', n_init, 'casts', n_cast, 'const tensors', n_const, 'value_info', n_vi, 'maxpool', n_pool, 'slices', n_slice)
print('meta', {k: v[:80] for k, v in meta.items()})
print('inputs', [(i.name, i.type.tensor_type.elem_type, [d.dim_value or d.dim_param for d in i.type.tensor_type.shape.dim]) for i in g.input])
print('outputs', [(o.name, [d.dim_value or d.dim_param for d in o.type.tensor_type.shape.dim]) for o in g.output])
onnx.save(m, sys.argv[2])
