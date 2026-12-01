"""Bounded UHSIF DMA capture through SHARC USB3; reuse U3 offline analysis.

32-bit raw words are retained unchanged. Bit identities must be established by
stimulus; GPIO phase snapshots are never substituted for DMA samples.
"""
import argparse, json, struct, sys
from pathlib import Path
from sharc_usb import Device

FIELDS='magic bits divider bytes line0_count line1_count line0_irqs line1_irqs error gpioc gpiod afio width_code library_version'.split()
def status(d): return dict(zip(FIELDS,struct.unpack('<14I',d.command(13))))
def main():
    ap=argparse.ArgumentParser()
    ap.add_argument('--out',type=Path,required=True)
    ap.add_argument('--divider',type=int,default=64)
    ap.add_argument('--steady',action='store_true')
    ap.add_argument('--stimulus',type=int,choices=range(7),default=1)
    ap.add_argument('--hs',action='store_true')
    a=ap.parse_args()
    if not 1<=a.divider<=64: ap.error('divider must be 1..64')
    raw_path=Path(str(a.out)+'.bin'); meta_path=Path(str(a.out)+'.meta.json')
    if raw_path.exists() or meta_path.exists(): raise FileExistsError('Use a fresh output prefix')
    d=Device(superspeed=not a.hs)
    meta={'kind':'UHSIF DMA 32-bit capture','stimulus':0 if a.steady else a.stimulus,'rate_calibrated':False,
          'losslessness':'unverified','transport':'USBHS' if a.hs else 'USBSS HID'}
    try:
        b=d.command(13,1,bytes([a.divider-1,0 if a.steady else a.stimulus]))
        meta['status']=dict(zip(FIELDS,struct.unpack('<14I',b)))
        count=meta['status']['bytes']
        raw=b''.join(d.command(13,0x10000+off)[:min(56,count-off)] for off in range(0,count,56))
        raw_path.parent.mkdir(parents=True,exist_ok=True); raw_path.write_bytes(raw)
        meta['sample_alignment_ok']=len(raw)%4==0
        meta['nominal_rate_hz']=400_000_000/a.divider
        meta['raw_file']=str(raw_path.resolve())
        if raw:
            words=struct.unpack('<'+'I'*(len(raw)//4),raw)
            sys.path.insert(0,str(Path.home()/'.codex/skills/u3-logic-analyzer/scripts'))
            import la
            meta['channels']=[la.analyze_channel(bytes((w>>bit)&1 for w in words),meta['nominal_rate_hz'],f'bit{bit}') for bit in range(32)]
            meta['distinct_words']=[hex(v) for v in sorted(set(words))[:64]]
        print(json.dumps(meta,indent=2))
    finally:
        d.close(); meta_path.parent.mkdir(parents=True,exist_ok=True)
        meta_path.write_text(json.dumps(meta,indent=2),encoding='utf-8')
if __name__=='__main__': main()
