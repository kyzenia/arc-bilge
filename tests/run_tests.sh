#!/bin/bash
# Bilge test suite: bash tests/run_tests.sh
# It builds tests/driver.c (a small test-only program around the engine in
# bilge_core.c) and checks it against tests/reference.py, an independent
# Python model of the format. Needs gcc (or CC=...) and Python 3 with
# argon2-cffi (pip install argon2-cffi).
# For a quick run, use a lighter Argon2id (the same for both sides):
#   KDF_T=1 KDF_M=1024 bash tests/run_tests.sh
HERE="$(cd "$(dirname "$0")" && pwd)"
SRC=${SRC:-$HERE/../bilge_core.c}
KDF_T=${KDF_T:-2}; KDF_M=${KDF_M:-262144}; export KDF_T KDF_M
REF="python3 -I $HERE/reference.py"
W=$(mktemp -d); cd $W
A=$HERE/../argon2
${CC:-gcc} -O2 -Wall -Wextra -DBILGE_KDF_PASSES=$KDF_T -DBILGE_KDF_MEMORY_KIB=$KDF_M -DARGON2_NO_THREADS \
  -I$HERE/.. -I$A -o driver $HERE/driver.c $SRC \
  $A/argon2.c $A/core.c $A/ref.c $A/thread.c $A/encoding.c $A/blake2/blake2b.c 2> build.log || { cat build.log; exit 1; }
D=$W/driver
pass=0; fail=0
ok(){ if [ "$1" = 0 ]; then pass=$((pass+1)); else fail=$((fail+1)); echo "FAIL: $2"; fi; }
# run 1|2 SEED KEY: encrypt (1) or decrypt (2) text.txt in place, only on
# success, like the old menu did; the result line goes to out.log.
run(){ "$D" $([ "$1" = 1 ] && echo e || echo d) "$2" "$3" text.txt out.tmp > out.log 2>&1 && mv out.tmp text.txt; rm -f out.tmp; return 0; }
python3 -I -c "
import re,random
src=open('$SRC',encoding='utf-8').read()
b=re.search(r'ALPHABET_RANGES\[\]\[2\] = \{(.*?)\};',src,re.S).group(1)
A=[chr(c) for a,z in re.findall(r'\{0x([0-9A-F]+), 0x([0-9A-F]+)\}',b) for c in range(int(a,16),int(z,16)+1)]
r=random.Random(3)
open('orig.txt','w',encoding='utf-8',newline='').write('Merhaba Dünya! İğneli “çuval” \$5 €3\nПривет мир, Γειά σου, שלום, مرحبا, 你好世界, こんにちは, 안녕하세요, नमस्ते, สวัสดี\n👨‍👩‍👧‍👦 👍🏽 🇹🇷 ❤️ é 𝐛𝐨𝐥𝐝\t*_~\n'+''.join(r.choice(A) for _ in range(2000)).replace('\r','x'))"
# safe.txt: every packer code (marker + safe char) and every safe char, shuffled;
# decrypting it by mistake and encrypting again must give it back exactly.
python3 -I -c "
import re,random
src=open('$SRC',encoding='utf-8').read()
rg=lambda name:[chr(c) for a,z in re.findall(r'\{0x([0-9A-F]+), 0x([0-9A-F]+)\}',re.search(name+r'_RANGES\[\]\[2\] = \{(.*?)\};',src,re.S).group(1)) for c in range(int(a,16),int(z,16)+1)]
A=rg('ALPHABET'); F=set(rg('FRAGILE')); mk=chr(0x203B)
S=[c for c in A if c not in F]; toks=[mk+S[j] for j in range(len(F)+1)]+[c for c in S if c!=mk]
random.Random(5).shuffle(toks); open('safe.txt','w',encoding='utf-8').write(''.join(toks))"
# change one encrypted character to another valid one (not a marker or the character after one)
poke(){ python3 -I -c "
import sys; t=open(sys.argv[1],encoding='utf-8').read(); i=int(sys.argv[2])%len(t); m=chr(0x203B)
while t[i]==m or t[i-1]==m: i-=1
open('text.txt','w',encoding='utf-8',newline='').write(t[:i]+('中' if t[i]!='中' else '文')+t[i+1:])" "$1" "$2"; }
# 0 generator still gives the frozen tables in bilge.c
python3 -I $HERE/../gen_alphabets.py > gen.inc; python3 -I -c "
import sys; s=open('$SRC',encoding='utf-8').read(); g=open('gen.inc',encoding='utf-8').read().split('\n\n')
sys.exit(0 if all(b.strip() in s for b in g if b.strip()) else 1)"; ok $? "gen_alphabets.py matches bilge.c"
# 1 reference model (slow in Python, so a few cases)
for args in "0 7" "007 7" "-9223372036854775808 987.1.242.43.67" "42 0.0.7" "-83749201837465019283746501928374000111222333 999999999999999999.3"; do
  set -- $args
  cp orig.txt text.txt; run 1 $1 $2; $REF e $1 $2 orig.txt $SRC > exp.txt
  cmp -s text.txt exp.txt; ok $? "enc ref $args"
  cp text.txt enc; $REF d $1 $2 enc $SRC > exp2.txt; run 2 $1 $2
  cmp -s text.txt exp2.txt; ok $? "dec ref $args"; cmp -s text.txt orig.txt; ok $? "roundtrip $args"
done
# 2 round trips + revive trick + mistaken decrypt, many seeds/keys
for seed in 0 1 -1 42 9223372036854775807 123456789012345678901234567890123456789; do
 for key in 0 7 2026 2.0.2.6 987.1.242.43.67 999999999999999999 1.1.1.1.1.1.1.1.1.2; do
  cp orig.txt text.txt; run 1 $seed $key; cp text.txt enc; ! cmp -s enc orig.txt; ok $? "encrypted $seed $key"
  run 2 $seed $key; cmp -s text.txt orig.txt; ok $? "roundtrip $seed $key"
  cp enc text.txt; run 2 ${seed}9 3.$key; grep -qx ok out.log; ok $? "wrong key no error"
  run 1 ${seed}9 3.$key; cmp -s text.txt enc; ok $? "revive $seed $key"
  cp orig.txt text.txt; run 2 $seed $key; cmp -s text.txt orig.txt; ok $? "decrypting plain text refused $seed $key"
  cp safe.txt text.txt; run 2 $seed $key; run 1 $seed $key; cmp -s text.txt safe.txt; ok $? "mistaken decrypt undone $seed $key"
 done
done
# seed rules: leading zeros, sign, -0, long seeds differing in last digit
same(){ cp orig.txt text.txt; run 1 "$1" 7; cp text.txt a; cp orig.txt text.txt; run 1 "$2" 7; cmp -s a text.txt; }
! same 0007 7; ok $? "seed 0007 != 7"; ! same 0 00; ok $? "seed 0 != 00"; same +7 7; ok $? "seed +7 == 7"; ! same -0 0; ok $? "seed -0 != 0"
! same -5 5; ok $? "seed -5 != 5"
! same 1234567890123456789012345678901234567890 1234567890123456789012345678901234567891; ok $? "long seeds differ"
! same 123456789012345678 1234567890123456780; ok $? "chunk boundary differs"
LONG=$(python3 -I -c "print('9'*4000)"); cp orig.txt text.txt; run 1 $LONG 7; run 2 $LONG 7; cmp -s text.txt orig.txt; ok $? "4000-digit seed"
L4001=$(python3 -I -c "print('9'*4001)"); [ "$($D seed $L4001)" = BAD_SEED ]; ok $? "4001-digit seed rejected"
[ "$($D seed "+$LONG"$'\r\n')" = ok ]; ok $? "+4000 digits with CRLF accepted"
for s in "" - + 1-2 12a "1 2" "--5" "5-" "1.5" "٣" ; do [ "$($D seed "$s")" = BAD_SEED ]; ok $? "bad seed [$s] rejected"; done
same " 5 " 5; ok $? "spaces around the seed ignored"; same 5 $'5\r\n'; ok $? "newline after the seed ignored"
# diffusion: one changed letter changes (almost) everything, both ways
diff(){ python3 -I -c "
import sys
import re
a=open(sys.argv[1],encoding='utf-8').read(); b=open(sys.argv[2],encoding='utf-8').read()
if len(sys.argv)>3: a,b=(re.findall(chr(0x203B)+'.|.',t,re.S) for t in (a,b))   # compare packed tokens
d=sum(x!=y for x,y in zip(a,b)); print(d, len(a)); sys.exit(0 if len(a)==len(b) and d>=0.99*len(a)-2 else 1)" "$@"; }
python3 -I -c "t=open('orig.txt',encoding='utf-8').read(); i=len(t)//2; open('orig2.txt','w',encoding='utf-8',newline='').write(t[:i]+('b' if t[i]!='b' else 'c')+t[i+1:])"
cp orig.txt text.txt; run 1 77 4.5.6; cp text.txt e1; cp orig2.txt text.txt; run 1 77 4.5.6; cp text.txt e2
diff e1 e2 packed; ok $? "one plain change -> whole output changes"
poke e1 5
run 2 77 4.5.6; cp text.txt d1; diff d1 orig.txt; ok $? "one cipher change -> whole decrypt changes"
poke e1 -1
run 2 77 4.5.6; cp text.txt d2; diff d2 orig.txt; ok $? "last cipher char change -> whole decrypt changes"
python3 -I -c "t=open('orig.txt',encoding='utf-8').read(); open('orig3.txt','w',encoding='utf-8',newline='').write(('b' if t[0]!='b' else 'c')+t[1:])"
cp orig3.txt text.txt; run 1 77 4.5.6; diff text.txt e1 packed; ok $? "first plain char change -> whole output changes"
python3 -I -c "open('text.txt','w',encoding='utf-8').write('a'*500)"; run 1 77 1; python3 -I -c "
import sys; t=open('text.txt',encoding='utf-8').read(); sys.exit(0 if len(set(t))>450 else 1)"; ok $? "repeated letters look random"
# 3 chaining: enc A, enc B, enc C, then dec C, dec B, dec A; and out of order (dec A first fails? no - must undo in reverse)
cp orig.txt text.txt; run 1 1 11; run 1 2 22; run 1 3 33; run 2 3 33; run 2 2 22; run 2 1 11; cmp -s text.txt orig.txt; ok $? "chain 3"
cp orig.txt text.txt; for i in $(seq 1 10); do run 1 $i 5$i; done; for i in $(seq 10 -1 1); do run 2 $i 5$i; done; cmp -s text.txt orig.txt; ok $? "chain 10"
# key 7 vs 07 differ; same seed different key -> different
cp orig.txt text.txt; run 1 5 2026; cp text.txt a; cp orig.txt text.txt; run 1 5 2.0.2.6; ! cmp -s a text.txt; ok $? "2026 != 2.0.2.6"
cp orig.txt text.txt; run 1 5 1.2; cp text.txt a; cp orig.txt text.txt; run 1 5 1.2.1.2; ! cmp -s a text.txt; ok $? "1.2 != 1.2.1.2"
cp orig.txt text.txt; run 1 5 07; cp text.txt a; cp orig.txt text.txt; run 1 5 7; cmp -s a text.txt; ok $? "07 == 7 (numbers)"
K=$(python3 -I -c "print('.'.join(str(i*7919) for i in range(256)))"); cp orig.txt text.txt; run 1 9 $K; run 2 9 $K; cmp -s text.txt orig.txt; ok $? "256-part key"
for k in "" . 1..2 1. .1 1a 1234567890123456789 "$K.1" "1 .2" "-1" "+1" "1,2"; do [ "$($D key "$k")" = BAD_KEY ]; ok $? "bad key [${k:0:20}] rejected"; done
cp orig.txt text.txt; run 1 5 7; cp text.txt a; cp orig.txt text.txt; run 1 5 $' 7\n'; cmp -s a text.txt; ok $? "spaces around the key ignored"
# 4 unsupported characters
for bad in 'old italic \U00010300' 'ctl \x01' 'private \uE000' 'mid\uFEFFbom'; do
 python3 -I -c "import sys;open('text.txt','w',encoding='utf-8').write(sys.argv[1].encode().decode('unicode_escape'))" "$bad"; cp text.txt before
 run 1 3 123; cmp -s text.txt before; ok $? "enc untouched [$bad]"; grep -q "^BAD_CHAR " out.log; ok $? "enc msg"
 run 2 3 123; cmp -s text.txt before; ok $? "dec untouched [$bad]"; grep -q "^NOT_PACKED " out.log; ok $? "dec msg"
done
python3 -I -c "open('text.txt','w',encoding='utf-8').write('ok\\nab\\U00010300')"; run 1 3 1; grep -qx "BAD_CHAR line=2 column=3 char=U+10300" out.log; ok $? "position"
# 4b packer: output is one line of safe characters, about 7% longer; decrypt
# ignores spaces around it, refuses them inside, and refuses broken markers
cp orig.txt text.txt; run 1 4 2.4; cp text.txt e4; python3 -I -c "
import re,sys
src=open('$SRC',encoding='utf-8').read()
F={chr(c) for a,z in re.findall(r'\{0x([0-9A-F]+), 0x([0-9A-F]+)\}',re.search(r'FRAGILE_RANGES\[\]\[2\] = \{(.*?)\};',src,re.S).group(1)) for c in range(int(a,16),int(z,16)+1)}
e=open('e4',encoding='utf-8').read(); o=open('orig.txt',encoding='utf-8').read()
print(len(e)/len(o)); sys.exit(0 if not (set(e)&F) and e.count(chr(0x203B))>0 and len(e)<1.12*len(o) else 1)"; ok $? "packed output is all safe"
python3 -I -c "e=open('e4',encoding='utf-8').read(); open('text.txt','w',encoding='utf-8',newline='').write('\ufeff \r\n\t'+e+'\n \u3000\n')"; run 2 4 2.4
cmp -s text.txt orig.txt; ok $? "spaces around ignored"
COL=$(python3 -I -c "e=open('e4',encoding='utf-8').read(); m=chr(0x203B); i=7
while e[i-1]==m: i+=1
open('text.txt','w',encoding='utf-8',newline='').write(e[:i]+'\n'+e[i:]); print(i+1)"); cp text.txt before; run 2 4 2.4
cmp -s text.txt before; ok $? "newline inside refused"; grep -qx "NOT_PACKED line=1 column=$COL char=U+000A" out.log; ok $? "newline position"
python3 -I -c "e=open('e4',encoding='utf-8').read(); open('text.txt','w',encoding='utf-8').write(e+chr(0x203B))"; cp text.txt before; run 2 4 2.4
cmp -s text.txt before; ok $? "dangling marker refused"; grep -q "^DAMAGED line=1 " out.log; ok $? "damaged msg"
python3 -I -c "e=open('e4',encoding='utf-8').read(); open('text.txt','w',encoding='utf-8').write(chr(0x203B)+'中'+e)"; run 2 4 2.4; grep -qx "DAMAGED line=1 column=1" out.log; ok $? "marker + too-high code refused"
python3 -I -c "e=open('e4',encoding='utf-8').read(); open('text.txt','w',encoding='utf-8').write(e[:3]+'*'+e[3:])"; run 2 4 2.4; grep -qx "NOT_PACKED line=1 column=4 char=U+002A" out.log; ok $? "asterisk refused"
cp e4 text.txt; run 2 5 2.5; run 1 5 2.5; cmp -s text.txt e4; ok $? "revive through packer"
# 5 BOM + CRLF, empty, invalid utf8, missing file
printf '\xef\xbb\xbfa\r\nb\rc\n' > text.txt; run 1 3 9; run 2 3 9; printf 'a\nb\nc\n' | cmp -s - text.txt; ok $? "BOM+CRLF"
: > text.txt; run 1 3 9; [ ! -s text.txt ]; ok $? "empty"
printf 'abc\xff' > text.txt; cp text.txt before; run 1 3 1; cmp -s text.txt before; ok $? "bad utf8"; grep -qx "BAD_UTF8 line=1" out.log; ok $? "utf8 msg"
printf 'ok\n\xc3\xa7\n\xe2\x82' > text.txt; run 1 3 1; grep -qx "BAD_UTF8 line=3" out.log; ok $? "utf8 line"
# 6 big file
python3 -I -c "open('big.txt','w',encoding='utf-8').write(('Merhaba Dünya! Привет 你好 👍🏽\n')*40000)"; cp big.txt text.txt; run 1 8 31415; run 2 8 31415; cmp -s text.txt big.txt; ok $? "big"
# 7 known answers: the README example must never change (v3 format frozen)
printf 'Merhaba D\xc3\xbcnya!\nNas\xc4\xb1ls\xc4\xb1n?' > text.txt; run 1 13526743148362 219.478.420.578
if [ "$KDF_T.$KDF_M" = 2.262144 ]; then
  [ "$(cat text.txt)" = "Ῥ줮黶뉚鿉풿㖳Ꞥ※ᗊ먦醏恪ꎇ혧烥៚蕿䍚圮ꝝ솫埏ᔏ撋" ]; ok $? "README example (frozen format)"
elif [ "$KDF_T.$KDF_M" = 1.1024 ]; then
  [ "$(cat text.txt)" = "🔰🙑𝘴筸ቸ𝙿ഋ쯃䀃囑잏㱚ꆸ생乂䍑※ཛꖨ壀椸㗬䇐𝒉䔎" ]; ok $? "README example, quick Argon2id (frozen format)"
fi
# 8 the engine on its own: wipes, no leaks, no crashes on odd input
printf '\xef\xbb\xbf' > text.txt; run 1 1 1; [ ! -s text.txt ] && grep -qx ok out.log; ok $? "BOM only"
printf '\r\n\r\n' > text.txt; run 1 1 1; run 2 1 1; printf '\n\n' | cmp -s - text.txt; ok $? "CRLF only"
printf ' \t\n' > text.txt; run 2 1 1; [ ! -s text.txt ] && grep -qx ok out.log; ok $? "decrypt spaces only"
printf '\xe2\x80\xbb' > text.txt; run 2 1 1; grep -qx "DAMAGED line=1 column=1" out.log; ok $? "lone marker"
printf 'a\x00b' > text.txt; run 1 1 1; grep -qx "BAD_CHAR line=1 column=2 char=U+0000" out.log; ok $? "NUL refused"
printf '\xed\xa0\x80' > text.txt; run 1 1 1; grep -qx "BAD_UTF8 line=1" out.log; ok $? "surrogate refused"
printf '\xc0\xaf' > text.txt; run 1 1 1; grep -qx "BAD_UTF8 line=1" out.log; ok $? "overlong refused"
printf '\xf4\x90\x80\x80' > text.txt; run 1 1 1; grep -qx "BAD_UTF8 line=1" out.log; ok $? "past U+10FFFF refused"
echo "pass=$pass fail=$fail"
[ "$fail" = 0 ]    # exit status: 0 only if every check passed
