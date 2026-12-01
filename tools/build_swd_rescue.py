"""Build an isolated SWD-release APP; leave the normal recovery images intact."""
import json,zlib
import build_recovery as b
# Entry passed directly to b.build(...)
v3=b.build('swd_rescue_v3f','V3F','V3F/Ld/Link_app_v3f.ld','tools/swd_rescue_main.c')
v5=b.build('swd_rescue_v5f','V5F','V5F/Ld/Link_app_v5f.ld','tools/swd_rescue_main.c')
assert len(v3)<=0x10000 and len(v5)<=0x20000
image=bytearray(b'\xff'*(0x10000+len(v5)))
image[:len(v3)]=v3;image[0x10000:]=v5
image+=b'\xff'*((-len(image))%4)
p=b.ROOT/'build/devkit'/'swd_rescue.bin';p.write_bytes(image)
info={'file':str(p),'length':len(image),'crc32':f'{zlib.crc32(image):08x}'}
p.with_suffix('.json').write_text(json.dumps(info,indent=2),encoding='utf-8')
print(json.dumps(info),flush=True)
