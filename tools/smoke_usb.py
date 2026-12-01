"""Run the USB-only IAP -> APP -> IAP acceptance test. Optional --flash first."""
import argparse,json,struct,time
from pathlib import Path
from sharc_usb import Device,raw_app
import usb.core,usb.util

def wait_mode(mode,timeout=25):
    end=time.monotonic()+timeout; last='not enumerated'
    while time.monotonic()<end:
        d=None
        try:
            d=Device(); info=d.describe()
            if info['mode']==mode: print(info,flush=True); return d
            last=str(info)
        except Exception as e: last=str(e)
        if d is not None: d.close()
        time.sleep(0.25)
    raise RuntimeError(f'{mode} timeout: {last}')

def management_echo(d):
    payload=bytes(range(54))
    if d.command(8,data=payload)[:54]!=payload: raise RuntimeError('Management report echo mismatch')

def iap_cdc():
    import serial,serial.tools.list_ports
    ports=[p.device for p in serial.tools.list_ports.comports() if p.vid==0x1209 and p.pid==0xD417]
    if len(ports)!=1: raise RuntimeError(f'Expected one IAP CDC port: {ports}')
    payload=b'SHARC_IAP_CDC_SMOKE\r\n'
    with serial.Serial(ports[0],115200,timeout=0.2,write_timeout=2) as s:
        s.read(2048); s.reset_input_buffer(); s.write(payload); s.flush()
        data=b''; end=time.monotonic()+3
        while payload not in data and time.monotonic()<end: data+=s.read(512)
        if payload not in data: raise RuntimeError('IAP CDC echo mismatch')
    return ports[0]

def app_pipes():
    d=raw_app()
    if d is None: raise RuntimeError('APP WinUSB not found')
    try:
        for i in range(4): usb.util.claim_interface(d,i)
        d.write(0x02,struct.pack('<III',4,0,4),timeout=3000)
        d.write(0x02,b'\0\0\1\0',timeout=3000)
        d.write(0x02,struct.pack('<III',2,0,2),timeout=3000)
        fw=bytes(d.read(0x81,2,timeout=3000))
        if fw!=b'\2\1': raise RuntimeError(f'ADI firmware reply: {fw.hex()}')
        d.ctrl_transfer(0x21,0x22,3,2,b'',timeout=2000)
        # Logs share this pipe. Match a unique reply instead of intentionally
        # timing out an empty WinUSB read before submitting the echo request.
        payload=b'SHARC_APP_CDC_SMOKE\r\n'; d.write(0x04,payload,timeout=2000)
        data=b''; end=time.monotonic()+3
        while payload not in data and time.monotonic()<end:
            try: data+=bytes(d.read(0x84,512,timeout=300))
            except usb.core.USBTimeoutError: pass
        if payload not in data: raise RuntimeError(f'APP CDC raw-pipe echo mismatch: {data!r}')
        return fw.hex()
    finally:
        try: d.ctrl_transfer(0x21,0x22,0,2,b'',timeout=1000)
        finally: usb.util.dispose_resources(d)

def main():
    p=argparse.ArgumentParser(); p.add_argument('--flash',type=Path); p.add_argument('--result',type=Path,default=Path(__file__).resolve().parents[1]/'build/devkit/usb_smoke_result.json'); a=p.parse_args()
    results={}; d=wait_mode('IAP'); d.command(7); management_echo(d); d.close()
    results['iap_hid_echo']='PASS'; results['iap_cdc_port']=iap_cdc()
    if a.flash:
        import subprocess,sys
        subprocess.run([sys.executable,str(Path(__file__).with_name('sharc_usb.py')),'flash',str(a.flash)],check=True)
        results['usb_download_crc_commit']='PASS'
    d=wait_mode('IAP'); info=d.describe()
    if not info['valid_app']: d.close(); raise RuntimeError('No valid APP; use --flash build/devkit/sharc_app.bin')
    d.command(5); d.close(); d=wait_mode('APP'); management_echo(d)
    results['app_management_transport']=d.info['transport']; d.close()
    results['adi_fw_reply']=app_pipes(); results['app_cdc_pipe_echo']='PASS'
    d=wait_mode('APP'); d.command(6); d.close(); d=wait_mode('IAP'); d.command(7); management_echo(d); d.close()
    results['usb_round_trip']='PASS'; results['final_mode']='IAP held'
    a.result.write_text(json.dumps(results,indent=2),encoding='utf-8'); print(json.dumps(results,indent=2))
if __name__=='__main__': main()
