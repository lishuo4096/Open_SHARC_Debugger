"""Archive official public ADI documentation with URLs and SHA256 hashes."""
import datetime,hashlib,json,urllib.request
from pathlib import Path

root=Path(__file__).resolve().parents[1]/'docs'/'reference'
root.mkdir(parents=True,exist_ok=True)
base='https://www.analog.com/media/en/'
sources={
    'ICE_1000_2000_User_Guide.pdf':base+'dsp-documentation/evaluation-kit-manuals/ice_emu_1000_2000_rev_manual.pdf',
    'EE_68_JTAG_Reference.pdf':base+'technical-documentation/application-notes/ee-68.pdf',
    'EE_356_Troubleshooting.pdf':base+'technical-documentation/application-notes/ee356.pdf',
    'EE_175_VisualDSP_Troubleshooting.pdf':base+'technical-documentation/application-notes/ee-175.pdf',
}
rows=[]
for name,url in sources.items():
    try:
        for attempt in range(3):
            try:
                request=urllib.request.Request(url,headers={'User-Agent':'Mozilla/5.0'})
                with urllib.request.urlopen(request,timeout=25) as response:
                    data=response.read(); final_url=response.url
                break
            except Exception:
                if attempt==2: raise
        if not data.startswith(b'%PDF-'): raise ValueError('Response is not a PDF')
        (root/name).write_bytes(data)
        row=dict(file=name,url=url,final_url=final_url,bytes=len(data),sha256=hashlib.sha256(data).hexdigest())
    except Exception as error:
        row=dict(file=name,url=url,error=str(error))
    rows.append(row); print(json.dumps(row),flush=True)
(root/'sources.json').write_text(json.dumps(dict(fetched_utc=datetime.datetime.now(datetime.timezone.utc).isoformat(),documents=rows),indent=2),encoding='utf-8')
