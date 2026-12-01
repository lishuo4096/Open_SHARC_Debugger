"""Transparent UHSIF+USB3 (CH375) capture driven by Win32-automated CCES ICE Test.

Workflow:
1. Ensure USBSS is in 1A86:5537 CH375 Bulk personality (release USBHS handle before CCES!).
2. Pre-arm UHSIF transparent trigger via USB3 CH375 EP1 (stimulus 7=1st scan, 8=2nd scan).
3. Start background USB3 Bulk EP2 reader thread.
4. Launch/locate WmIceCfg.exe and trigger ICE Test via Win32 WM_COMMAND/BN_CLICKED.
5. Save 32-bit raw .bin, .meta.json, .vcd, ICE Test dialog result JSON and PNG snapshot.
"""
import argparse, json, struct, subprocess, sys, threading, time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
TOOLS = Path(__file__).resolve().parent
sys.path.insert(0, str(TOOLS))

PINS = {0: 'EMU_N', 1: 'TMS', 2: 'TRST_N', 16: 'TCK', 17: 'TDO', 18: 'TDI'}
WMICECFG_CANDIDATES = [
    Path(r'C:\analog\cces\3.1.0\System\WmIceCfg.exe'),
    Path(r'C:\analog\cces\3.1.0\WmIceCfg.exe'),
]


def import_la():
    for rel in [
        Path.home() / '.codex/skills/u3-logic-analyzer/scripts',
        Path.home() / '.gemini/config/plugins/embedded-hardware-kit/skills/u3-logic-analyzer/scripts',
    ]:
        if (rel / 'la.py').exists():
            sys.path.insert(0, str(rel))
            import la
            return la
    raise RuntimeError('u3-logic-analyzer la.py not found')


def try_open_u3(la, timeout_s=8.0):
    deadline = time.monotonic() + timeout_s
    last_err = None
    while time.monotonic() < deadline:
        try:
            dev = la.Device(read_timeout_ms=150)
            if dev.usbid() == ('1A86', '5537'):
                return dev
            dev.close()
        except Exception as e:
            last_err = e
        time.sleep(0.25)
    raise RuntimeError(f'1A86:5537 CH375 device not ready: {last_err}')


def ensure_bulk_mode(la):
    try:
        dev = la.Device(read_timeout_ms=150)
        if dev.usbid() == ('1A86', '5537'):
            return dev
        dev.close()
    except Exception:
        pass
    from sharc_usb import Device
    d = Device()
    try:
        d.command(14, 1)
    finally:
        d.close()
    time.sleep(0.8)
    return try_open_u3(la, timeout_s=10.0)


def ensure_ice_test_window():
    ice_win = TOOLS / 'ice_window.py'
    res = subprocess.run([sys.executable, str(ice_win), 'inspect'], capture_output=True, text=True, timeout=10)
    if 'ICE Test' not in res.stdout and 'Target Configurator' not in res.stdout:
        exe = next((p for p in WMICECFG_CANDIDATES if p.exists()), None)
        if exe is None:
            raise RuntimeError(f'WmIceCfg.exe not found in {WMICECFG_CANDIDATES}')
        subprocess.Popen([str(exe)], cwd=str(exe.parent))
        deadline = time.monotonic() + 10.0
        while time.monotonic() < deadline:
            res = subprocess.run([sys.executable, str(ice_win), 'inspect'], capture_output=True, text=True, timeout=10)
            if 'Target Configurator' in res.stdout or 'ICE Test' in res.stdout:
                break
            time.sleep(0.3)
        else:
            raise RuntimeError('Timed out waiting for WmIceCfg Target Configurator window')
    subprocess.run([sys.executable, str(ice_win), 'open'], check=True, timeout=15)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--out', type=Path, required=True, help='Output prefix (fresh)')
    ap.add_argument('--scan', type=int, choices=range(1, 58), default=1, help='1=first raw scan (reset vector), 2=second (scan path), 3+=Step 5 high-speed scans')
    ap.add_argument('--sys', type=lambda s: int(s, 0), choices=[9, 24], default=24)
    ap.add_argument('--timeout', type=float, default=25.0)
    ap.add_argument('--voltage', choices=['1.8', '2.5', '3.3'])
    ap.add_argument('--freq', help='JTAG TCLK Frequency selection (e.g. 1, 2, 5, 9, 15, 23, 46)')
    ap.add_argument('--restore-hid', action='store_true', help='Switch USBSS back to HID after capture')
    a = ap.parse_args()

    raw_path = Path(str(a.out) + '.bin')
    meta_path = Path(str(a.out) + '.meta.json')
    if raw_path.exists() or meta_path.exists():
        raise FileExistsError('Use a fresh --out prefix')

    la = import_la()
    stimulus = 6 + a.scan  # 7 = 1st scan, 8 = 2nd scan

    # 1. Switch USB3 to CH375 Bulk and release USBHS BEFORE CCES opens ICE-2000.
    dev = ensure_bulk_mode(la)
    an = la.Analyzer(dev)

    meta = {
        'kind': 'transparent UHSIF DMA / USB3 Bulk (CH375) triggered by CCES ICE Test',
        'bits': 32,
        'sys': a.sys,
        'rate_hz': la.RATES[a.sys],
        'rate_calibrated': False,
        'scan_index': a.scan,
        'stimulus': stimulus,
        'expected_bytes': 32768,
        'losslessness': 'unverified',
        'errors': [],
        'capture_finished': False,
        'stop_sent': False,
    }

    raw = bytearray()
    reader_err = []

    def reader_worker():
        try:
            deadline = time.monotonic() + a.timeout
            while len(raw) < 32768 and time.monotonic() < deadline:
                z = dev.read_ep(2, 32768 - len(raw))
                if z:
                    raw.extend(z)
        except Exception as e:
            reader_err.append(str(e))

    ice_win = TOOLS / 'ice_window.py'
    try:
        meta['version'] = an.version()
        if an.set_para(32, a.sys) != b'\xb0\x01\x00':
            raise RuntimeError('SET_PARA rejected')
        if an.command(0xaf, bytes([stimulus])) != b'\xbf\x01\x00':
            raise RuntimeError(f'Stimulus {stimulus} rejected')
        meta['parameters'] = an.get_para()

        # 2. Ensure ICE Test dialog is open & ready before pre-arming.
        ensure_ice_test_window()
        if a.voltage:
            subprocess.run([sys.executable, str(ice_win), 'voltage', '--value', a.voltage], check=True, timeout=10)
        if a.freq:
            subprocess.run([sys.executable, str(ice_win), 'freq', '--value', a.freq], check=True, timeout=10)

        # 3. Pre-arm UHSIF transparent trigger (returns immediately, zero JTAG mutation).
        an.start()
        t = threading.Thread(target=reader_worker, daemon=True)
        t.start()
        time.sleep(0.15)

        # 4. Trigger CCES ICE Test via Win32 WM_COMMAND/BN_CLICKED.
        t0 = time.monotonic()
        p = subprocess.run(
            [sys.executable, str(ice_win), 'start', '--seconds', str(int(a.timeout))],
            capture_output=True, text=True, encoding='utf-8', timeout=a.timeout + 10
        )
        meta['cces_elapsed_s'] = round(time.monotonic() - t0, 3)
        meta['cces_returncode'] = p.returncode
        meta['cces_stderr'] = p.stderr.strip()
        lines = p.stdout.splitlines()
        json_text = '\n'.join(lines[1:]) if lines and lines[0].startswith('WM_COMMAND/BN_CLICKED') else p.stdout
        try:
            state = json.loads(json_text)
            meta['cces_messages'] = [c['title'] for c in state.get('controls', []) if c.get('title') and c.get('cls') in ('Static', 'Edit', 'ListBox')]
            Path(str(a.out) + '.cces.json').write_text(json.dumps(state, ensure_ascii=False, indent=2), encoding='utf-8')
        except Exception as e:
            meta['errors'].append(f'parse cces stdout: {e}')
            Path(str(a.out) + '.cces.txt').write_text(p.stdout, encoding='utf-8')

        # Snapshot ICE Test dialog
        snap_path = Path(str(a.out) + '.cces.png')
        try:
            subprocess.run([sys.executable, str(ice_win), 'snapshot', '--out', str(snap_path)], check=True, timeout=10)
            meta['cces_snapshot'] = str(snap_path)
        except Exception as e:
            meta['errors'].append(f'snapshot: {e}')

        # 5. Join background USB3 Bulk reader
        t.join(timeout=max(2.0, a.timeout - (time.monotonic() - t0)))
        if reader_err:
            meta['errors'].extend(reader_err)
        an.stop()
        meta['stop_sent'] = True
        if len(raw) == 32768:
            meta['capture_finished'] = True
        else:
            meta['errors'].append(f'Short capture: {len(raw)} bytes')
    except Exception as e:
        meta['errors'].append(str(e))
        raise
    finally:
        try:
            if not meta['stop_sent']:
                an.stop()
                meta['stop_sent'] = True
        except Exception as e:
            meta['errors'].append('cleanup STOP: ' + str(e))
        finally:
            dev.close()

        meta['bytes'] = len(raw)
        meta['sample_alignment_ok'] = (len(raw) % 4 == 0)
        raw_path.parent.mkdir(parents=True, exist_ok=True)
        raw_path.write_bytes(raw)
        if len(raw) and len(raw) % 4 == 0:
            words = struct.unpack('<' + 'I' * (len(raw) // 4), raw)
            meta['channels'] = {
                name: la.analyze_channel(bytes((v >> bit) & 1 for v in words), meta['rate_hz'], name)
                for bit, name in PINS.items()
            }
            projected = b''.join(
                struct.pack('<H', sum(((v >> b) & 1) << i for i, b in enumerate(PINS)))
                for v in words
            )
            vcd = Path(str(a.out) + '.vcd')
            la.write_vcd(vcd, projected, 16, meta['rate_hz'])
            meta['vcd_projection'] = {f'D{i}': name for i, name in enumerate(PINS.values())}

        # Read firmware UHSIF status (only after CCES ICE Test finishes; may skip if CCES still holds WinUSB)
        try:
            from sharc_usb import Device
            from uhsif_probe import FIELDS
            d = Device()
            try:
                meta['device_status'] = dict(zip(FIELDS, struct.unpack('<14I', d.command(13))))
                if a.restore_hid:
                    d.command(14, 0)
                    meta['restored_hid'] = True
            finally:
                d.close()
        except Exception as e:
            meta['errors'].append(f'post-status: {e}')

        meta_path.write_text(json.dumps(meta, ensure_ascii=False, indent=2), encoding='utf-8')

    summary = {
        'bytes': len(raw),
        'capture_finished': meta['capture_finished'],
        'cces_elapsed_s': meta.get('cces_elapsed_s'),
        'channels_edges': {k: v['edges'] for k, v in meta.get('channels', {}).items()},
        'errors': meta['errors'],
    }
    print(json.dumps(summary, ensure_ascii=False, indent=2))


if __name__ == '__main__':
    main()
