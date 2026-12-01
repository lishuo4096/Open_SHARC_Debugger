"""Run native ICE Test while exchanging reports on the separate USBSS HID."""
import json,subprocess,sys,time
from pathlib import Path
from sharc_usb import Device

def main():
    root=Path(__file__).resolve().parents[1]
    ui=Path(__file__).with_name('ice_window.py')
    subprocess.run([sys.executable,str(ui),'open'],check=True)
    ss=Device(superspeed=True)
    try:
        p=subprocess.Popen([sys.executable,str(ui),'start','--seconds','25'],
                           stdout=subprocess.PIPE,stderr=subprocess.STDOUT,text=True,encoding='utf-8')
        first=p.stdout.readline()
        if not first.startswith('WM_COMMAND/BN_CLICKED'):
            raise RuntimeError('ICE Test was not started: '+first+p.stdout.read())
        started=time.monotonic()
        for i in range(256):
            payload=bytes([i])+bytes(range(53))
            if ss.command(8,data=payload)[:54]!=payload:
                raise RuntimeError('USBSS echo mismatch while ICE Test was running')
        elapsed=time.monotonic()-started
        rest=p.communicate(timeout=30)[0]
        if p.returncode: raise RuntimeError(rest)
        (root/'build/devkit_uhsif/cces_concurrent_usb3_20261127.txt').write_text(first+rest,encoding='utf-8')
        state=json.loads(rest)
        result={'usbss_echo_reports':256,'seconds':elapsed,
                'ice_message':[c['title'] for c in state['controls'] if c['id']==1059],
                'ui_method':'WM_COMMAND/BN_CLICKED; no mouse input'}
        (root/'build/devkit_uhsif/cces_concurrent_usb3_20261127.json').write_text(json.dumps(result,indent=2),encoding='utf-8')
        print(json.dumps(result,indent=2))
    finally: ss.close()

if __name__=='__main__': main()
