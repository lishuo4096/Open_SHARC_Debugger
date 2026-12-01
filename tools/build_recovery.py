"""Build the independent IAP and relocated dual-core APP with MounRiver GCC12.
No IDE settings, old build outputs or original link scripts are overwritten.
"""
import argparse, json, struct, subprocess, zlib
from pathlib import Path

ROOT=Path(__file__).resolve().parents[1]
TOOL=Path(r'C:\MounRiver\MounRiver_Studio2\resources\app\resources\win32\components\WCH\Toolchain\RISC-V Embedded GCC12\bin')
ARCH=['-march=rv32imacxw','-mabi=ilp32']
COMMON=['Common/Core/core_riscv.c','Common/Debug/debug.c','Common/Recovery/main.c',
        'Common/Recovery/recovery.c','Common/Recovery/descriptors.c','Common/Recovery/composite_usb.c',
        'Common/Recovery/boot_controls.c']
PERIPH=['rcc','gpio','flash','pwr','hsem','spi','usart','exti']
OUTPUT='release_v1'
DEVKIT=False
SCOPE_TOGGLE=False
ENABLE_UHSIF=False

def run(args):
    subprocess.run([str(x) for x in args],check=True,cwd=ROOT)

def ihex(data,base):
    lines=[]; old=None
    def record(addr,kind,p):
        b=bytes([len(p)])+struct.pack('>H',addr)+bytes([kind])+p
        return ':'+(b+bytes([-sum(b)&255])).hex().upper()
    for off in range(0,len(data),16):
        a=base+off; high=a>>16
        if high!=old: lines.append(record(0,4,struct.pack('>H',high))); old=high
        lines.append(record(a&65535,0,data[off:off+16]))
    return '\n'.join(lines+[':00000001FF'])+'\n'

def build(name,core,ld,iap=False):
    out=ROOT/OUTPUT/name; out.mkdir(parents=True,exist_ok=True)
    src=COMMON+[f'Common/Peripheral/src/ch32h417_{n}.c' for n in PERIPH]
    src += [f'{core}/User/system_ch32h417.c',f'{core}/User/ch32h417_it.c']
    if not iap:
        src += ['Common/Recovery/cdc_debug.c','Common/Recovery/ws2812_led.c','Common/Common/jtag_spi.c','Common/Common/ice2000_proto.c','Common/Common/usb_glue.c']
        if ENABLE_UHSIF: src += ['Common/Recovery/usbss_trace.c','Common/Recovery/uhsif_capture.c']
    inc=[ROOT/p for p in ['Common/Core','Common/Debug','Common/Peripheral/inc','Common/Common','Common/Recovery',f'{core}/User']]
    flags=ARCH+['-Os','-g','-std=gnu99','-ffunction-sections','-fdata-sections','-fno-common','-Wall','-Wextra','-Wno-unused-parameter','-Wno-comment','-msmall-data-limit=8','-msave-restore',f'-DCore_{core}']
    flags += ['-I'+str(p) for p in inc]
    if DEVKIT: flags+=['-DICE_DEVKIT_KEYS=1']
    if ENABLE_UHSIF: flags+=['-DICE_ENABLE_USBSS_UHSIF=1']
    if SCOPE_TOGGLE and not iap: flags+=['-DICE_SCOPE_TOGGLE=1']
    if iap: flags+=['-DICE_IAP=1']
    else: flags+=['-DICE_APP=1']
    objects=[]
    for i,s in enumerate([f'Common/Startup/startup_ch32h417_{core.lower()}.S']+src):
        obj=out/f'{i:02}_{Path(s).stem}.o'; run([TOOL/'riscv-wch-elf-gcc.exe',*flags,'-c',ROOT/s,'-o',obj]); objects.append(obj)
    if not iap and core=='V5F' and ENABLE_UHSIF: objects.append(ROOT/'Common/Vendor/UHSIF/ch32h417_uhsif_it.o')
    elf=out/(name+'.elf')
    run([TOOL/'riscv-wch-elf-gcc.exe',*ARCH,'-T',ROOT/ld,'-nostartfiles','-Wl,--gc-sections',f'-Wl,-Map={out/name}.map','-Wl,--print-memory-usage',*objects,'--specs=nano.specs','--specs=nosys.specs','-lc','-lm','-o',elf])
    for fmt,suffix in [('binary','bin'),('ihex','hex')]: run([TOOL/'riscv-wch-elf-objcopy.exe','-O',fmt,elf,out/(name+'.'+suffix)])
    run([TOOL/'riscv-wch-elf-size.exe',elf]); return (out/(name+'.bin')).read_bytes()

def main():
    global OUTPUT,DEVKIT,SCOPE_TOGGLE,ENABLE_UHSIF
    ap=argparse.ArgumentParser(); ap.add_argument('--only',choices=['iap','app','all'],default='all')
    ap.add_argument('--board',choices=['analyzer','devkit'],default='analyzer')
    ap.add_argument('--enable-uhsif',action='store_true',help='Enable USB3.0 trace and UHSIF 100MS/s capture (disabled in V1.0 release)')
    ap.add_argument('--scope-toggle',action='store_true',help='All six disconnected JTAG pads become 1kHz GPIO outputs')
    a=ap.parse_args()
    if a.scope_toggle and (a.board!='devkit' or a.only!='app'): ap.error('--scope-toggle requires --board devkit --only app')
    SCOPE_TOGGLE=a.scope_toggle
    ENABLE_UHSIF=a.enable_uhsif
    DEVKIT=a.board=='devkit'
    if DEVKIT: OUTPUT='release_devkit_v1'
    if SCOPE_TOGGLE: OUTPUT='release_scope_toggle_20261129'
    if a.only in ['iap','all']: build('sharc_iap','V3F','IAP/Ld/Link_iap.ld',True)
    if a.only in ['app','all']:
        v3=build('sharc_app_v3f','V3F','V3F/Ld/Link_app_v3f.ld')
        v5=build('sharc_app_v5f','V5F','V5F/Ld/Link_app_v5f.ld')
        assert len(v3)<=0x10000 and len(v5)<=0x20000
        image=bytearray(b'\xff'*(0x10000+len(v5))); image[:len(v3)]=v3; image[0x10000:]=v5
        image+=b'\xff'*((-len(image))%4)
        out=ROOT/OUTPUT; (out/'sharc_app.bin').write_bytes(image)
        (out/'sharc_app.hex').write_text(ihex(image,0x10000),encoding='ascii')
        header=struct.pack('<6I',0x50414853,1,len(image),zlib.crc32(image),0x10000,0x20000)
        manifest=header+struct.pack('<2I',zlib.crc32(header),0x314B4F56)
        (out/'manifest.bin').write_bytes(manifest)
        (out/'manifest.hex').write_text(ihex(manifest,0x76000),encoding='ascii')
        (out/'image.json').write_text(json.dumps({'length':len(image),'crc32':f'{zlib.crc32(image):08x}','v3f':0x10000,'v5f':0x20000},indent=2))
        print('APP package:',len(image),'bytes CRC32',f'{zlib.crc32(image):08x}')
if __name__=='__main__': main()
