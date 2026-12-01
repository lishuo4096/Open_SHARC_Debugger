"""Targeted Win32 controls, without foreground activation or mouse/keyboard input."""
import argparse,json,time,ctypes,struct,zlib
import win32gui,win32con,win32process

u=ctypes.WinDLL('user32',use_last_error=True)
try:
    u.SetProcessDpiAwarenessContext(ctypes.c_void_p(-4))
except AttributeError:
    u.SetProcessDPIAware()
u.SendMessageTimeoutW.argtypes=[ctypes.c_void_p,ctypes.c_uint,ctypes.c_size_t,
                              ctypes.c_ssize_t,ctypes.c_uint,ctypes.c_uint,
                              ctypes.POINTER(ctypes.c_size_t)]
u.SendMessageTimeoutW.restype=ctypes.c_void_p
TARGET_HWND=None
def send(h,msg,wparam=0,lparam=0):
    result=ctypes.c_size_t()
    if not u.SendMessageTimeoutW(h,msg,wparam,lparam,3,1500,ctypes.byref(result)):
        raise RuntimeError(f'Window {h} did not respond to message {msg:#x}')
    return result.value

def control_text(h):
    n=send(h,win32con.WM_GETTEXTLENGTH)
    if n>65536: raise RuntimeError('Unexpected control text length')
    buf=ctypes.create_unicode_buffer(max(n+1,1024))
    send(h,win32con.WM_GETTEXT,len(buf),ctypes.addressof(buf))
    return buf.value

def describe(h):
    return dict(hwnd=h,title=control_text(h),cls=win32gui.GetClassName(h),
                id=win32gui.GetDlgCtrlID(h),visible=bool(win32gui.IsWindowVisible(h)),
                enabled=bool(win32gui.IsWindowEnabled(h)),pid=win32process.GetWindowThreadProcessId(h)[1])

def windows():
    found=[]
    win32gui.EnumWindows(lambda h,_: found.append(describe(h)) if win32gui.GetWindowText(h) in ['ICE Test','Target Configurator'] else None,None)
    return found

def children(h):
    found=[]; win32gui.EnumChildWindows(h,lambda c,_:found.append(describe(c)),None); return found

def find_window(title):
    ws=[w for w in windows() if w['title']==title and w['visible']]
    if TARGET_HWND is not None: ws=[w for w in ws if w['hwnd']==TARGET_HWND]
    if len(ws)!=1: raise RuntimeError(f'Expected one visible {title}: {ws}')
    if ws[0]['cls']!='#32770': raise RuntimeError('Expected native dialog class')
    return ws[0]

def click(title,label):
    w=find_window(title)
    if not w['enabled']: raise RuntimeError('Parent dialog is disabled by another modal window')
    controls=[c for c in children(w['hwnd']) if c['cls'].lower()=='button' and c['title'].replace('&','').strip()==label and c['visible'] and c['enabled']]
    if len(controls)!=1: raise RuntimeError(f'Button {label!r} not unique/enabled: {controls}')
    c=controls[0]; print('WM_COMMAND/BN_CLICKED',json.dumps(c),flush=True)
    if c['pid']!=w['pid'] or win32gui.GetParent(c['hwnd'])!=w['hwnd']:
        raise RuntimeError('Button does not belong to target dialog')
    # Notify the validated parent directly; BM_CLICK can fail on an inactive
    # dialog. Neither foreground activation nor a mouse event is needed.
    win32gui.PostMessage(w['hwnd'],win32con.WM_COMMAND,c['id']&65535,c['hwnd'])

def main():
    global TARGET_HWND
    p=argparse.ArgumentParser(); p.add_argument('action',choices=['inspect','open','start','exit','status','snapshot','voltage','freq']); p.add_argument('--seconds',type=float,default=25); p.add_argument('--out'); p.add_argument('--hwnd',type=int); p.add_argument('--value'); a=p.parse_args(); TARGET_HWND=a.hwnd
    if a.action=='inspect':
        for w in windows(): print(json.dumps(dict(window=w,controls=children(w['hwnd'])),ensure_ascii=False,indent=2))
        return
    if a.action=='open':
        existing=[w for w in windows() if w['title']=='ICE Test' and w['visible']]
        if existing: print('Already open:',json.dumps(existing)); return
        click('Target Configurator','Test...'); deadline=time.monotonic()+5
        while time.monotonic()<deadline:
            if any(w['title']=='ICE Test' and w['visible'] for w in windows()): break
            time.sleep(0.1)
    if a.action=='snapshot':
        if not a.out: p.error('snapshot requires --out')
        import win32ui
        w=find_window('ICE Test'); h=w['hwnd']; rect=win32gui.GetWindowRect(h); width,height=rect[2]-rect[0],rect[3]-rect[1]
        dc=win32gui.GetWindowDC(h); source=win32ui.CreateDCFromHandle(dc); dest=source.CreateCompatibleDC()
        bitmap=win32ui.CreateBitmap(); bitmap.CreateCompatibleBitmap(source,width,height); dest.SelectObject(bitmap)
        try:
            u.PrintWindow.argtypes=[ctypes.c_void_p,ctypes.c_void_p,ctypes.c_uint]
            if not u.PrintWindow(h,dest.GetSafeHdc(),2): raise RuntimeError('PrintWindow failed')
            raw=bitmap.GetBitmapBits(True); rgb=bytearray(width*height*3)
            rgb[0::3]=raw[2::4]; rgb[1::3]=raw[1::4]; rgb[2::3]=raw[0::4]
            def chunk(kind,data): return struct.pack('>I',len(data))+kind+data+struct.pack('>I',zlib.crc32(kind+data))
            scan=b''.join(b'\0'+rgb[y*width*3:(y+1)*width*3] for y in range(height))
            png=b'\x89PNG\r\n\x1a\n'+chunk(b'IHDR',struct.pack('>IIBBBBB',width,height,8,2,0,0,0))+chunk(b'IDAT',zlib.compress(scan))+chunk(b'IEND',b'')
            with open(a.out,'wb') as f: f.write(png)
            print(a.out)
        finally:
            win32gui.DeleteObject(bitmap.GetHandle()); dest.DeleteDC(); source.DeleteDC(); win32gui.ReleaseDC(h,dc)
        return
    if a.action=='exit': click('ICE Test','Exit')
    if a.action=='voltage':
        if not a.value: p.error('voltage requires --value')
        w=find_window('ICE Test')
        if not w['enabled']: raise RuntimeError('ICE Test dialog is disabled')
        cs=children(w['hwnd'])
        if [c['title'] for c in cs if c['id']==1068 and c['cls']=='ComboBox']!=['ICE-2000']:
            raise RuntimeError('Expected initialized ICE-2000 dialog')
        matches=[c for c in cs if c['id']==1078 and c['cls']=='ComboBox' and c['enabled'] and c['visible']]
        if len(matches)!=1: raise RuntimeError('Voltage combobox is not available')
        c=matches[0]; value=ctypes.create_unicode_buffer(a.value)
        index=send(c['hwnd'],win32con.CB_FINDSTRINGEXACT,ctypes.c_size_t(-1).value,ctypes.addressof(value))
        if index>=send(c['hwnd'],win32con.CB_GETCOUNT): raise RuntimeError('Voltage not offered by dialog')
        send(c['hwnd'],win32con.CB_SETCURSEL,index)
        send(w['hwnd'],win32con.WM_COMMAND,(win32con.CBN_SELCHANGE<<16)|(c['id']&65535),c['hwnd'])
        if control_text(c['hwnd'])!=a.value: raise RuntimeError('Voltage selection did not stick')
        print('Selected JTAG I/O Voltage:',a.value)
    if a.action=='freq':
        if not a.value: p.error('freq requires --value (e.g. 1, 2, 5, 9, 15, 23, 46)')
        w=find_window('ICE Test')
        if not w['enabled']: raise RuntimeError('ICE Test dialog is disabled')
        cs=children(w['hwnd'])
        if [c['title'] for c in cs if c['id']==1068 and c['cls']=='ComboBox']!=['ICE-2000']:
            raise RuntimeError('Expected initialized ICE-2000 dialog')
        matches=[c for c in cs if c['id']==1079 and c['cls']=='ComboBox' and c['enabled'] and c['visible']]
        if len(matches)!=1: raise RuntimeError('Frequency combobox is not available')
        c=matches[0]; value=ctypes.create_unicode_buffer(a.value)
        index=send(c['hwnd'],win32con.CB_FINDSTRINGEXACT,ctypes.c_size_t(-1).value,ctypes.addressof(value))
        if index>=send(c['hwnd'],win32con.CB_GETCOUNT): raise RuntimeError(f'Frequency {a.value} not offered by dialog')
        send(c['hwnd'],win32con.CB_SETCURSEL,index)
        send(w['hwnd'],win32con.WM_COMMAND,(win32con.CBN_SELCHANGE<<16)|(c['id']&65535),c['hwnd'])
        if control_text(c['hwnd'])!=a.value: raise RuntimeError('Frequency selection did not stick')
        print('Selected JTAG TCLK Frequency:',a.value)
    if a.action=='start':
        w=find_window('ICE Test')
        types=[c['title'] for c in children(w['hwnd']) if c['id']==1068 and c['cls']=='ComboBox']
        if types!=['ICE-2000']: raise RuntimeError(f'Expected initialized ICE-2000 dialog, got {types}')
        click('ICE Test','Start'); time.sleep(0.4); deadline=time.monotonic()+a.seconds
        while time.monotonic()<deadline:
            cs=children(find_window('ICE Test')['hwnd'])
            if any(c['cls'].lower()=='button' and c['title'].replace('&','')=='Start' and c['enabled'] for c in cs): break
            time.sleep(0.2)
        else: raise TimeoutError('ICE Test has not re-enabled Start within the requested time')
    if a.action in ['start','status']:
        w=find_window('ICE Test'); print(json.dumps(dict(window=w,controls=children(w['hwnd'])),ensure_ascii=False,indent=2))
if __name__=='__main__': main()
