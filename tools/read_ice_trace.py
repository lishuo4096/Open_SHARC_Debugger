import json,struct,argparse
from pathlib import Path
from sharc_usb import Device
p=argparse.ArgumentParser(); p.add_argument('output',type=Path); a=p.parse_args()
d=Device()
try:
    b=d.command(9); count,size,start=struct.unpack_from('<III',b)
    if size!=40 or count>256: raise RuntimeError(f'Unsupported trace format {count}/{size}')
    rows=[]
    for i in range(count):
        b=d.command(9,i); seq,cmd,n,got=struct.unpack_from('<4I',b,12)
        prefix=b[28:44]; response,taken=struct.unpack_from('<II',b,44)
        row=dict(seq=seq,command=cmd,count=n,received=got,prefix=prefix.hex(),opcode=prefix[2] if got>=3 else None,response=response,taken=taken)
        rows.append(row); print(row)
    a.output.write_text(json.dumps(rows,indent=2),encoding='utf-8')
finally: d.close()
