"""Finite 32KiB USB3 UHSIF capture, using the U3 skill's installed CH375 driver.

--mode bulk/hid switches the USBSS personality through the USBHS management
pipe. This never changes the IAP. Reset restores the normal SHARC USB3 HID.
Sample format is uint32 LE; bit mapping is a PORT16-based hypothesis verified
by independent pad stimuli, not the original U3's 16-bit connector mapping.
"""
import argparse, json, struct, sys, time
from pathlib import Path
from sharc_usb import Device
from uhsif_probe import FIELDS
PINS={0:'EMU_N',1:'TMS',2:'TRST_N',16:'TCK',17:'TDO',18:'TDI'}
def main():
    ap=argparse.ArgumentParser()
    ap.add_argument('--mode',choices=['bulk','hid'])
    ap.add_argument('--out',type=Path)
    ap.add_argument('--stimulus',type=int,choices=range(64),default=1)
    ap.add_argument('--sys',type=lambda s:int(s,0),choices=[9,24],default=24)
    ap.add_argument('--timeout',type=float,default=4.0)
    a=ap.parse_args()
    if a.mode:
        d=Device()
        try:d.command(14,int(a.mode=='bulk'))
        finally:d.close()
        print('USBSS mode:',a.mode)
        return
    if not a.out:ap.error('capture requires --out PREFIX')
    raw_path=Path(str(a.out)+'.bin');meta_path=Path(str(a.out)+'.meta.json')
    if raw_path.exists() or meta_path.exists():raise FileExistsError('Use a fresh prefix')
    sys.path.insert(0,str(Path.home()/'.codex/skills/u3-logic-analyzer/scripts'))
    import la
    meta={'kind':'finite UHSIF DMA / USB3 Bulk via U3 CH375 transport','bits':32,
          'sys':a.sys,'rate_hz':la.RATES[a.sys],'rate_calibrated':False,
          'stimulus':a.stimulus,'expected_bytes':32768,'losslessness':'unverified',
          'errors':[],'capture_finished':False,'stop_sent':False}
    dev=None;raw=bytearray()
    try:
        dev=la.Device(read_timeout_ms=100);an=la.Analyzer(dev)
        if dev.usbid()!=('1A86','5537'):raise RuntimeError('Wrong device')
        meta['version']=an.version()
        if an.set_para(32,a.sys)!=b'\xb0\x01\x00':raise RuntimeError('SET_PARA rejected')
        if an.command(0xaf,bytes([a.stimulus]))!=b'\xbf\x01\x00':raise RuntimeError('Stimulus rejected')
        meta['parameters']=an.get_para()
        if (meta['parameters']['bits'],meta['parameters']['sys'])!=(32,a.sys):raise RuntimeError('Parameter mismatch')
        an.start();deadline=time.monotonic()+a.timeout
        while len(raw)<32768 and time.monotonic()<deadline:
            z=dev.read_ep(2,32768-len(raw))
            if z:raw.extend(z)
        an.stop();meta['stop_sent']=True
        if len(raw)!=32768:raise RuntimeError(f'Short capture: {len(raw)} bytes')
        meta['capture_finished']=True
    except Exception as e:
        meta['errors'].append(str(e));raise
    finally:
        if dev:
            try:
                if not meta['stop_sent']:la.Analyzer(dev).stop();meta['stop_sent']=True
            except Exception as e:
                meta['errors'].append('cleanup STOP: '+str(e))
            finally:dev.close()
        meta['bytes']=len(raw);meta['sample_alignment_ok']=len(raw)%4==0
        raw_path.parent.mkdir(parents=True,exist_ok=True);raw_path.write_bytes(raw)
        if len(raw) and len(raw)%4==0:
            words=struct.unpack('<'+'I'*(len(raw)//4),raw)
            meta['channels']={name:la.analyze_channel(bytes((v>>bit)&1 for v in words),meta['rate_hz'],name) for bit,name in PINS.items()}
            # Project named pads to six low bits only for U3's 16-bit VCD writer.
            # Preserve the complete uint32 input above; record the transformation.
            projected=b''.join(struct.pack('<H',sum(((v>>b)&1)<<i for i,b in enumerate(PINS))) for v in words)
            vcd=Path(str(a.out)+'.vcd');la.write_vcd(vcd,projected,16,meta['rate_hz'])
            meta['vcd_projection']={f'D{i}':name for i,name in enumerate(PINS.values())}
        try:
            d=Device()
            try:meta['device_status']=dict(zip(FIELDS,struct.unpack('<14I',d.command(13))))
            finally:d.close()
        except Exception as e:
            meta['errors'].append('status: '+str(e))
        meta_path.write_text(json.dumps(meta,indent=2),encoding='utf-8')
    print(json.dumps({'bytes':len(raw),'channels':{k:v['edges'] for k,v in meta['channels'].items()}},indent=2))
if __name__=='__main__':main()
