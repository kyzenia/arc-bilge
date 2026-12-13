# Independent Python model of the Bilge v3 format, used only for testing.
# It re-implements everything (alphabet, Argon2id, xoshiro, tables, 35 rounds,
# packer)
# separately from bilge.c, so if both give the same output, both are right.
# Usage: reference.py e|d seed key infile bilge.c   (slow: ~10 s per run)
import sys, re
mode,seedtxt,key,inp,srcp=sys.argv[1:6]
src=open(srcp,encoding='utf-8').read()
b=re.search(r'ALPHABET_RANGES\[\]\[2\] = \{(.*?)\};',src,re.S).group(1)
A=[chr(c) for a,z in re.findall(r'\{0x([0-9A-F]+), 0x([0-9A-F]+)\}',b) for c in range(int(a,16),int(z,16)+1)]
N=len(A); AI={c:i for i,c in enumerate(A)}
# packer: fragile characters (and the marker) become marker + safe[code]
f=re.search(r'FRAGILE_RANGES\[\]\[2\] = \{(.*?)\};',src,re.S).group(1)
FR=[chr(c) for a,z in re.findall(r'\{0x([0-9A-F]+), 0x([0-9A-F]+)\}',f) for c in range(int(a,16),int(z,16)+1)]
MK=chr(int(re.search(r'#define PACK_MARKER 0x([0-9A-F]+)',src).group(1),16))
ESC=FR+[MK]; EI={c:i for i,c in enumerate(ESC)}
SAFE=[c for c in A if c not in set(FR)]; SI={c:i for i,c in enumerate(SAFE)}
def pack(t): return ''.join(MK+SAFE[EI[c]] if c in EI else c for c in t)
def unpack(t):
    t=t.strip(' \t\n\r\xa0\u1680\u2000\u2001\u2002\u2003\u2004\u2005\u2006\u2007\u2008\u2009\u200a\u200b\u2028\u2029\u202f\u205f\u3000\ufeff')
    out=[]; i=0
    while i<len(t):
        c=t[i]
        if c not in SI: sys.exit('not packed')
        if c!=MK: out.append(c); i+=1; continue
        if i+1>=len(t) or t[i+1] not in SI or SI[t[i+1]]>=len(ESC): sys.exit('damaged')
        out.append(ESC[SI[t[i+1]]]); i+=2
    return ''.join(out)
M=2**64-1
def sm(x):  # returns (new_state, output)
    x=(x+0x9E3779B97F4A7C15)&M; z=x
    z=((z^(z>>30))*0xBF58476D1CE4E5B9)&M
    z=((z^(z>>27))*0x94D049BB133111EB)&M
    return x, z^(z>>31)
def rotl(x,k): return ((x<<k)|(x>>(64-k)))&M
class Rng:
    def __init__(s,st): s.s=list(st)
    def next(s):
        a=s.s; r=(rotl((a[1]*5)&M,7)*9)&M; t=(a[1]<<17)&M
        a[2]^=a[0]; a[3]^=a[1]; a[1]^=a[2]; a[0]^=a[3]; a[2]^=t; a[3]=rotl(a[3],45); return r
    def below(s,n):
        lim=M-(M%n)
        while True:
            x=s.next()
            if x<lim: return x%n
def absorb(l,v):
    for j in range(4):
        x=l[j]^v; _,l[j]=sm(x)
def rng_from(l,tag,n):
    st=[]
    for j in range(4):
        x=((l[j]^tag)+n)&M; _,o=sm(x); st.append(o)
    if not any(st): st[0]=1
    return Rng(st)
# seed + key -> Argon2id -> 4 lanes
import os
from argon2.low_level import hash_secret_raw, Type
neg = seedtxt.startswith('-'); d=seedtxt.lstrip('+-')
parts=[int(x) for x in key.split('.')]
pw=('-' if neg else '+')+d+':'+'.'.join(str(p_) for p_ in parts)
h=hash_secret_raw(pw.encode(), b'Bilge v3.0.0 KDF', int(os.environ.get('KDF_T','2')), int(os.environ.get('KDF_M',str(256*1024))), 1, 32, Type.ID)
L=[int.from_bytes(h[8*j:8*j+8],'little') for j in range(4)]
def table(r):
    p=list(range(N))
    for j in range(N-1,0,-1):
        k=r.below(j+1); p[j],p[k]=p[k],p[j]
    return p
uniq={n:table(rng_from(L,0xD1B54A32D192ED03,n)) for n in dict.fromkeys(parts)}
K=[uniq[n] for n in parts]
r=rng_from(L,0x8CB92BA72F3D8DD7,0); S=[table(r) for _ in range(100)]
CH=[table(rng_from(L,0x3C6EF372FE94F82B,i)) for i in range(4)]
L2=list(L)
for p_ in parts: absorb(L2,p_+1)
absorb(L2,len(parts))
text=open(inp,'rb').read().decode('utf-8')
if mode=='d':
    text=unpack(text)
else:
    if text.startswith('\ufeff'): text=text[1:]
    text=text.replace('\r\n','\n').replace('\r','\n')
x=[AI[c] for c in text]; n=len(x); R=35
if mode=='d':
    Ki=[[0]*N for _ in K]; Si=[[0]*N for _ in S]
    for t,ti in zip(K+S,Ki+Si):
        for j,v in enumerate(t): ti[v]=j
def shuf(x,dice,dec):
    if dec: return [Ki[i%len(parts)][Si[dice.below(100)][x[i]]] for i in range(n)]
    return [S[dice.below(100)][K[i%len(parts)][x[i]]] for i in range(n)]
def fwd(x,st,T,undo):
    p=st
    for i in range(n):
        c=x[i]
        if undo: x[i]=(c-T[p])%N; p=c
        else: x[i]=(c+T[p])%N; p=x[i]
def bwd(x,st,T,undo):
    p=st
    for i in range(n-1,-1,-1):
        c=x[i]
        if undo: x[i]=(c-T[p])%N; p=c
        else: x[i]=(c+T[p])%N; p=x[i]
for k in range(R):
    rnd = R-1-k if mode=='d' else k
    st=rng_from(L2,0x6A09E667F3BCC909,3*rnd); dA=rng_from(L2,0x6A09E667F3BCC909,3*rnd+1); dB=rng_from(L2,0x6A09E667F3BCC909,3*rnd+2)
    sv=[st.below(N) for _ in range(4)]
    if mode=='e':
        x=shuf(x,dA,0); fwd(x,sv[0],CH[0],0); bwd(x,sv[1],CH[1],0)
        x=shuf(x,dB,0); fwd(x,sv[2],CH[2],1); bwd(x,sv[3],CH[3],1)
    else:
        bwd(x,sv[3],CH[3],0); fwd(x,sv[2],CH[2],0); x=shuf(x,dB,1)
        bwd(x,sv[1],CH[1],1); fwd(x,sv[0],CH[0],1); x=shuf(x,dA,1)
out=''.join(A[v] for v in x)
sys.stdout.write(out if mode=='d' else pack(out))
