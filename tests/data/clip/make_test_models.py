# Tiny stand-in "CLIP" models with the same inputs/outputs as Xenova/clip-vit-base-patch32 (ONNX), for tests only:
# the image embedding is the mean normalised RGB, the text embedding sums per-token vectors in which only the
# tokens for "red", "green" and "blue" carry a colour direction.
import numpy as np, onnx, sys
from onnx import helper, TensorProto, numpy_helper
out = sys.argv[1] if len(sys.argv) > 1 else '.'
W = np.zeros((3, 4), np.float32); W[0,0] = W[1,1] = W[2,2] = 1
v = helper.make_graph(
    [helper.make_node('ReduceMean', ['pixel_values'], ['m'], axes=[2,3], keepdims=0),
     helper.make_node('MatMul', ['m', 'W'], ['image_embeds']),
     helper.make_node('Identity', ['pixel_values'], ['last_hidden_state'])],
    'vision', [helper.make_tensor_value_info('pixel_values', TensorProto.FLOAT, ['batch', 3, 224, 224])],
    [helper.make_tensor_value_info('last_hidden_state', TensorProto.FLOAT, ['batch', 3, 224, 224]),
     helper.make_tensor_value_info('image_embeds', TensorProto.FLOAT, ['batch', 4])],
    [numpy_helper.from_array(W, 'W')])
mv = helper.make_model(v, opset_imports=[helper.make_opsetid('', 13)]); mv.ir_version = 8
onnx.checker.check_model(mv); onnx.save(mv, out + '/vision_model_quantized.onnx')
T = np.zeros((49408, 4), np.float32)
T[736] = [1, -.5, -.5, 0]; T[1901] = [-.5, 1, -.5, 0]; T[1746] = [-.5, -.5, 1, 0]
t = helper.make_graph(
    [helper.make_node('Gather', ['T', 'input_ids'], ['g'], axis=0),
     helper.make_node('ReduceSum', ['g', 'ax'], ['text_embeds'], keepdims=0)],
    'text', [helper.make_tensor_value_info('input_ids', TensorProto.INT64, ['batch', 'seq']),
             helper.make_tensor_value_info('attention_mask', TensorProto.INT64, ['batch', 'seq'])],
    [helper.make_tensor_value_info('text_embeds', TensorProto.FLOAT, ['batch', 4])],
    [numpy_helper.from_array(T, 'T'), numpy_helper.from_array(np.array([1], np.int64), 'ax')])
mt = helper.make_model(t, opset_imports=[helper.make_opsetid('', 13)]); mt.ir_version = 8
onnx.checker.check_model(mt); onnx.save(mt, out + '/text_model_quantized.onnx')
print('ok')
