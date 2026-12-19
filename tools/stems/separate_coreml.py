import sys, time, torch, numpy as np, coremltools as ct, soundfile as sf
from demucs.pretrained import get_model
from demucs.apply import apply_model
pkg, src, dst = sys.argv[1:4]
units = {"all":ct.ComputeUnit.ALL,"cpu":ct.ComputeUnit.CPU_ONLY,"gpu":ct.ComputeUnit.CPU_AND_GPU,"ane":ct.ComputeUnit.CPU_AND_NE}[sys.argv[4] if len(sys.argv)>4 else "all"]
m=get_model("htdemucs").models[0].eval()
ml=None if pkg=="torch" else ct.models.MLModel(pkg, compute_units=units)
calls=[0]
def fwd(mix):
    L=mix.shape[-1]; assert L==int(m.segment*m.samplerate)
    z=m._spec(mix); mag=m._magnitude(z)
    o=ml.predict({"mag":mag.numpy().astype(np.float32),"mix":mix.numpy().astype(np.float32)})
    x=torch.from_numpy(o["x"]); xt=torch.from_numpy(o["xt"]); calls[0]+=1
    return m._ispec(m._mask(z,x),L)+xt
if pkg != "torch": m.forward=fwd
wav,sr=sf.read(src,dtype="float32",always_2d=True); assert sr==44100
mix=torch.from_numpy(wav.T.copy())
ref=mix.mean(0); mix_n=(mix-ref.mean())/ref.std()
t=time.time()
with torch.no_grad(): out=apply_model(m,mix_n[None],split=True,overlap=0.25,shifts=0,progress=False)[0]
out=out*ref.std()+ref.mean()
print("coreml separation",round(time.time()-t,1),"s, chunks",calls[0])
v=out[m.sources.index("vocals")].numpy().T
sf.write(dst,v,44100,subtype="PCM_16")
