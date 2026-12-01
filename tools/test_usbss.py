"""Verify simultaneous independent USBHS/USBSS management channels."""
import json,struct,time
from pathlib import Path
from sharc_usb import Device

def main():
    hs=Device()
    try:
        stats=struct.unpack('<14I',hs.command(12))
        print('USBSS status:',stats,flush=True)
        deadline=time.monotonic()+30
        while True:
            try:
                ss=Device(superspeed=True); break
            except RuntimeError:
                if time.monotonic()>=deadline: raise
                time.sleep(0.25)
        try:
            hs_info=hs.describe(); ss_info=ss.describe()
            for i in range(32):
                for d,tag in [(hs,0x48),(ss,0x53)]:
                    p=bytes([tag,i])+bytes(range(52))
                    if d.command(8,data=p)[:54]!=p:
                        raise RuntimeError('Independent channel echo mismatch')
            out={'hs':hs_info,'ss':ss_info,'interleaved_echo_rounds':32,
                 'ss_state':struct.unpack('<14I',hs.command(12))}
            if hasattr(ss.handle,'get_report_descriptor'):
                out['ss_report_descriptor']=bytes(ss.handle.get_report_descriptor()).hex()
            Path('build/devkit_uhsif/usb_dual_20261127.json').write_text(json.dumps(out,indent=2),encoding='utf-8')
            print(json.dumps(out,indent=2))
        finally: ss.close()
    finally: hs.close()

if __name__=='__main__': main()
