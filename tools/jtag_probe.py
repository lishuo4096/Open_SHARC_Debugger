"""Read JTAG pad levels/IDCODE through the APP management pipe.

No Flash/OTP commands are sent to the DSP. VCD is phase-sampled GPIO
readback in forced bit-bang mode, not continuous UHSIF acquisition.
"""
import argparse, json, struct
from pathlib import Path
from sharc_usb import Device

FIELDS = ['signature','core_hz','levels','pwr_ctlr','afio_pcfr1','spi_ctlr1',
          'spi_statr','spi_errors','force_gpio','half_us','trace_count',
          'voltage_code','gpioc_indr','gpiod_indr']
SIGNALS = ['TCK','TMS','TDI','TDO','TRST_N','EMU_N']

def status(d):
    v=dict(zip(FIELDS,struct.unpack('<14I',d.command(10,0))))
    v['pins']={name:(v['levels']>>i)&1 for i,name in enumerate(SIGNALS)}
    return v

def scan(d):
    tms=[1]*8+[0,1,0,0]+[0]*31+[1,1,0]
    tms += [0]*((-len(tms))%8)
    pairs=bytes(v for off in range(0,len(tms),8)
                for v in (sum(tms[off+i]<<(7-i) for i in range(8)),0))
    b=d.command(10,4,pairs)
    bits=[(b[i//8]>>(7-i%8))&1 for i in range(len(tms))]
    code=sum(bits[12+i]<<i for i in range(32))
    return {'idcode':f'0x{code:08x}','tdo':b[:len(pairs)//2].hex(),
            'manufacturer':(code>>1)&0x7ff,'part':(code>>12)&0xffff,
            'version':code>>28,'structurally_valid':bool(code&1) and code!=0xffffffff}

def dump_trace(d,path):
    meta=status(d); rows=[]
    for start in range(0,meta['trace_count'],6):
        b=d.command(11,start); count,index=struct.unpack_from('<II',b)
        if count!=meta['trace_count'] or index!=start:
            raise RuntimeError('Capture changed while reading; disarm first')
        rows += [struct.unpack_from('<II',b,8+i*8) for i in range(min(6,count-start))]
    result={'kind':'GPIO phase readback, sequential port reads', 'status':meta,'samples':rows}
    path.write_text(json.dumps(result,indent=2),encoding='utf-8')
    vcd=['$comment GPIO phase readback; not continuous UHSIF capture $end',
         '$timescale 1 ns $end','$scope module jtag $end']
    symbols='abcdef'
    vcd += [f'$var wire 1 {symbols[i]} {name} $end' for i,name in enumerate(SIGNALS)]
    vcd += ['$upscope $end','$enddefinitions $end']
    if rows:
        origin=rows[0][0]
        for tick,levels in rows:
            vcd.append('#'+str(((tick-origin)&0xffffffff)*1_000_000_000//meta['core_hz']))
            vcd += [f'{(levels>>i)&1}{symbols[i]}' for i in range(6)]
    path.with_suffix('.vcd').write_text('\n'.join(vcd)+'\n',encoding='ascii')
    return {'samples':len(rows),'json':str(path),'vcd':str(path.with_suffix('.vcd'))}

def main():
    p=argparse.ArgumentParser()
    p.add_argument('action',choices=['status','idcode','scan','config','arm','stop','trace','voltage'])
    p.add_argument('--backend',choices=['gpio','spi'],default='gpio')
    p.add_argument('--half-us',type=int,default=5)
    p.add_argument('--volts',choices=['1.2','1.8','2.5','3.3'],default='3.3')
    p.add_argument('--out',type=Path)
    p.add_argument('--ss',action='store_true',help='use independent 1209:D419 USBSS HID')
    a=p.parse_args(); d=Device(superspeed=a.ss)
    try:
        if d.describe()['mode']!='APP': raise RuntimeError('APP required')
        if a.action=='status': result=status(d)
        elif a.action=='config':
            d.command(10,2,bytes([a.backend=='gpio',a.half_us])); result=status(d)
        elif a.action=='idcode':
            b=d.command(10,1); code,count=struct.unpack_from('<II',b)
            result={'idcode':f'0x{code:08x}','samples':count,'status':status(d)}
        elif a.action=='scan':
            d.command(10,2,bytes([a.backend=='gpio',a.half_us])); result=scan(d)
        elif a.action=='voltage':
            vmap={'1.2':0,'1.8':1,'2.5':2,'3.3':3}
            r=struct.unpack_from('<4I',d.command(10,8,bytes([vmap[a.volts]])))
            result={'volts':a.volts,'pwr_ctlr':f'0x{r[0]:08x}','pwr_csr':f'0x{r[1]:08x}',
                    'afio_pcfr1':f'0x{r[2]:08x}','vio18_hslv':(r[2]>>16)&1,'voltage_code':r[3]}
        elif a.action in ['arm','stop']:
            d.command(10,3,bytes([a.action=='arm'])); result=status(d)
        else:
            if not a.out: p.error('trace requires --out FILE.json')
            d.command(10,3,b'\0'); result=dump_trace(d,a.out)
        print(json.dumps(result,indent=2))
    finally: d.close()

if __name__=='__main__': main()
