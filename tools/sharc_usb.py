"""HID updater and CDC monitor. Install tools/requirements-usb.txt locally first.
The updater cannot address the IAP partition: offsets are relative to APP only.
"""
import argparse, json, struct, sys, time, zlib
from pathlib import Path
sys.path.insert(0,str(Path(__file__).resolve().parent/'deps'))
IDENTITIES=[(0x1209,0xD417),(0x064B,0x0283)]

def raw_app():
    import os,usb.core,usb.backend.libusb1
    dll=os.environ.get('SHARC_LIBUSB')
    if not dll:
        try:
            import libusb_package
            dll=str(libusb_package.get_library_path())
        except ImportError:
            pass
    backend=usb.backend.libusb1.get_backend(find_library=(lambda _:dll) if dll else None)
    if backend is None: raise RuntimeError('libusb backend missing; set SHARC_LIBUSB to a 64-bit libusb DLL')
    matches=[]
    for d in usb.core.find(find_all=True,idVendor=0x064B,idProduct=0x0283,backend=backend):
        # Do not send our management protocol to an original ADI emulator.
        if d.bDeviceClass!=0xEF or d.bcdDevice!=0x0201: continue
        c=d.get_active_configuration()
        if c.bNumInterfaces==4 and c[(1,0)].bInterfaceClass==3 and c[(3,0)].bInterfaceClass==10: matches.append(d)
    if len(matches)>1: raise RuntimeError('Multiple SHARC APPs connected; select a single test board')
    return matches[0] if matches else None

def report(op,seq,offset=0,data=b''):
    if len(data)>54: raise ValueError('HID payload too large')
    return struct.pack('<2sBBIH',b'SH',op,seq,offset,len(data))+data+bytes(54-len(data))

class Device:
    def __init__(self,path=None,superspeed=False):
        import hid
        self.raw=None
        identities=[(0x1209,0xD419),(0x1209,0xD418)] if superspeed else IDENTITIES
        expected={(0x1209,0xD417):('SHARC IAP',0),
                  (0x064B,0x0283):('SHARC APP',1),
                  (0x1209,0xD418):('SHARC USB3 Trace',0),
                  (0x1209,0xD419):('SHARC USB3 Trace',0)}
        devices=[x for vid,pid in identities for x in hid.enumerate(vid,pid)
                 if x.get('usage_page')==0xFF00
                 and x.get('product_string')==expected[(vid,pid)][0]
                 and x.get('interface_number')==expected[(vid,pid)][1]
                 and x.get('manufacturer_string')=='Open SHARC'
                 and x.get('release_number')==0x0201]
        if path: devices=[x for x in devices if x['path'].decode(errors='replace')==path]
        if not devices and not path and not superspeed:
            # ADI's original INF can bind WinUSB to the composite parent. The
            # HID-class child then does not exist, but its interrupt pipes do.
            import usb.util
            self.raw=raw_app()
            if self.raw is not None:
                usb.util.claim_interface(self.raw,1); self.seq=0
                self.info={'transport':'WinUSB parent, HID interrupt pipes'}
                return
        if len(devices)!=1: raise RuntimeError(f'Expected one SHARC HID, found {len(devices)}: {devices}')
        self.info=devices[0]; self.info['transport']='HIDAPI'; self.handle=hid.device(); self.handle.open_path(self.info['path']); self.seq=0
    def close(self):
        if self.raw is not None:
            import usb.util
            usb.util.dispose_resources(self.raw)
        else: self.handle.close()
    def command(self,op,offset=0,data=b''):
        self.seq=(self.seq+1)&255
        if self.raw is not None:
            n=self.raw.write(0x03,report(op,self.seq,offset,data),timeout=15000)
            if n!=64: raise RuntimeError(f'Short interrupt write: {n}')
            response=bytes(self.raw.read(0x83,64,timeout=15000))
        else:
            n=self.handle.write(b'\0'+report(op,self.seq,offset,data))
            if n!=65: raise RuntimeError(f'Short HID write: {n}')
            response=bytes(self.handle.read(64,15000))
        if len(response)!=64 or response[:4]!=bytes([83,72,op|128,self.seq]):
            raise RuntimeError(f'Unexpected HID response: {response.hex()}')
        status=struct.unpack_from('<I',response,4)[0]
        if status: raise RuntimeError(f'Firmware rejected op {op}: status {status}')
        return response[8:]
    def describe(self):
        b=self.command(1)
        return dict(mode={1:'IAP',2:'APP'}.get(b[0],b[0]),version=b[1],valid_app=bool(b[2]),transport=self.info['transport'],
                    app_base=hex(struct.unpack_from('<I',b,4)[0]),capacity=struct.unpack_from('<I',b,8)[0],
                    received=struct.unpack_from('<I',b,12)[0],image_length=struct.unpack_from('<I',b,16)[0])

def main():
    p=argparse.ArgumentParser(); p.add_argument('action',choices=['list','info','echo','hold','loader','run','flash','monitor','wait-iap','wait-app']); p.add_argument('file',nargs='?'); p.add_argument('--path'); p.add_argument('--port'); p.add_argument('--seconds',type=float,default=20); a=p.parse_args()
    if a.action in ['wait-iap','wait-app']:
        from smoke_usb import wait_mode
        d=wait_mode(a.action[5:].upper(),timeout=a.seconds); d.close(); return
    if a.action=='monitor':
        if a.port:
            import serial
            s=serial.Serial(a.port,115200,timeout=0.2)
            try:
                end=time.monotonic()+a.seconds
                while time.monotonic()<end:
                    b=s.read(512)
                    if b: print(b.decode(errors='replace'),end='',flush=True)
            finally: s.close()
            return
        import usb.core,usb.util
        d=raw_app()
        if d is None: p.error('No WinUSB APP found; for IAP supply --port COMxx from current enumeration')
        usb.util.claim_interface(d,2); usb.util.claim_interface(d,3)
        d.ctrl_transfer(0x21,0x22,3,2,b'',timeout=2000)
        try:
            end=time.monotonic()+a.seconds
            while time.monotonic()<end:
                try: b=bytes(d.read(0x84,512,timeout=200))
                except usb.core.USBTimeoutError: continue
                print(b.decode(errors='replace'),end='',flush=True)
        finally:
            try: d.ctrl_transfer(0x21,0x22,0,2,b'',timeout=2000)
            finally: usb.util.dispose_resources(d)
        return
    if a.action=='list':
        import hid
        for vid,pid in IDENTITIES:
            for row in hid.enumerate(vid,pid): print(json.dumps(row,default=lambda b:b.decode(errors='replace'),ensure_ascii=False))
        return
    d=Device(a.path)
    try:
        if a.action=='info': print(json.dumps(d.describe(),indent=2))
        elif a.action=='echo':
            data=bytes(range(54)); assert d.command(8,data=data)[:54]==data; print('Management echo PASS (54 bytes),',d.info['transport'])
        elif a.action in ['hold','loader','run']:
            op={'hold':7,'loader':6,'run':5}[a.action]; d.command(op); print(a.action,'acknowledged')
        elif a.action=='flash':
            if not a.file: p.error('flash requires build/devkit/sharc_app.bin')
            info=d.describe()
            if info['mode']!='IAP': raise RuntimeError('Use loader first, wait for enumeration, then flash')
            data=Path(a.file).read_bytes()
            if len(data)<0x10004 or len(data)>info['capacity'] or len(data)%4: raise ValueError('Invalid APP image length')
            d.command(7); crc=zlib.crc32(data); d.command(2,len(data),struct.pack('<I',crc))
            for off in range(0,len(data),52):
                chunk=data[off:off+52]; b=d.command(3,off,chunk)
                if struct.unpack_from('<I',b)[0]!=off+len(chunk): raise RuntimeError('Write progress mismatch')
                if off%5200==0: print(f'{off}/{len(data)}',flush=True)
            d.command(4)
            if not d.describe()['valid_app']: raise RuntimeError('Manifest did not validate')
            print(f'WRITE + READBACK + CRC + COMMIT PASS: {len(data)} bytes, CRC32 {crc:08x}')
    finally: d.close()
if __name__=='__main__': main()
