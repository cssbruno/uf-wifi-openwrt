"""Create a deterministic, RAM-only OpenWrt layer for UF-WIFI stock 4.0.4."""
import gzip, hashlib, io, os, re, subprocess, tarfile, tempfile
from pathlib import Path

HERE=Path(__file__).resolve().parent
WORK=HERE.parents[1]/'work'
OUT=HERE/'UF-WIFI-hybrid-RAM.tar.gz'
SOURCE=WORK/'uf-wifi-build'/'userspace.tar.gz'
EPOCH=1797619815
def check(b,msg):
    if not b: raise ValueError(msg)
def sha(data):return hashlib.sha256(data).hexdigest()

def layer():
    check(sha(SOURCE.read_bytes())=='75a54f56931936fafe0763f653f014a57ff49cefb47b5be1258e0cf9fae88ff9','OpenWrt archive')
    items={}
    def add(name,body,mode=0o644):
        items[name]=(body,mode)
    for sub in ('dev','tmp','run','etc/config','var/run/ubus','usr/share/acl.d'):
        add('root/'+sub,None,0o755)
    keep=set(('bin/busybox bin/ubus sbin/uci usr/bin/ucode lib/libc.so lib/ld-musl-mips-sf.so.1 '
              'usr/lib/ucode/fs.so usr/lib/ucode/uloop.so usr/lib/ucode/ubus.so usr/lib/ucode/uci.so '
              'etc/openwrt_release').split())
    with tarfile.open(SOURCE) as source:
        for m in source:
            path=m.name.removeprefix('./')
            if path not in keep and not re.fullmatch(r'(lib/lib(ubox|ubus|uci|blobmsg_json|json_script|gcc_s)|usr/lib/lib(json-c|ucode))\.so\.[\d.]+',path): continue
            if m.issym():
                check('/' not in m.linkname and m.linkname not in ('.','..'),'unsafe link')
                add('root/'+path,m.linkname,0o777)
            else:
                check(m.isfile(),path)
                data=source.extractfile(m).read()
                if path=='etc/openwrt_release':
                    data=data.replace(b'malta/be',b'realtek/rtl960x').replace(b"DISTRIB_TAINTS=''",b"DISTRIB_TAINTS='hybrid-ram'")
                add('root/'+path,data,m.mode&0o755)
    for p in keep:check('root/'+p in items,p)
    for cmd in ('sh','ash','cat','echo','id','uname','sleep','mkdir','rm','touch','ls'):
        add('root/bin/'+cmd,'busybox',0o777)
    add('root/etc/passwd',b'nobody:x:65534:65534:OpenWrt:/tmp:/bin/false\n')
    add('root/etc/group',b'nogroup:x:65534:\n')
    add('root/etc/config/ufiber',b"config hardware 'board'\n option model 'UF-WIFI'\n option mode 'stock-gpon-openwrt-ram'\n")
    add('root/usr/share/acl.d/ufiber.json',b'{"user":"nobody","publish":["ufiber"],"access":{"ufiber":{"methods":["status"]}}}\n')
    for src,dst in [('uf','uf'),('uf-init','root/uf-init'),('uf-service.uc','root/uf-service.uc')]:
        add(dst,(HERE/src).read_bytes(),0o755)
    add('isolate',(WORK/'hybrid'/'isolate').read_bytes(),0o755)
    add('root/sbin/ubusd',(WORK/'hybrid'/'ubusd').read_bytes(),0o755)
    for path in list(items):
        for p in Path(path).parents:
            if str(p)!='.':items.setdefault(str(p),(None,0o755))
    # Check every ELF dependency before sending anything to the device.
    with tempfile.TemporaryDirectory() as d:
        obj=Path(d)/'payload'
        for name,(data,mode) in items.items():
            if isinstance(data,str):
                check(str(Path(name).parent/data) in items,'dangling link '+name)
            if not isinstance(data,bytes) or not data.startswith(b'\x7fELF'):continue
            check(data[4:6]==b'\1\2' and data[18:20]==b'\0\x08','not MIPS BE '+name)
            obj.write_bytes(data)
            deps=subprocess.check_output(['readelf','-d',obj],text=True,env=dict(os.environ,LC_ALL='C'))
            for dep in re.findall(r'\(NEEDED\).*?\[(.*?)\]',deps):
                check(any(prefix+dep in items for prefix in ('root/lib/','root/usr/lib/')),dep)
    buf=io.BytesIO()
    with tarfile.open(fileobj=buf,mode='w',format=tarfile.USTAR_FORMAT) as archive:
        for name,(data,mode) in sorted(items.items()):
            meta=tarfile.TarInfo(name)
            meta.mode=mode
            meta.mtime=EPOCH
            if data is None:meta.type=tarfile.DIRTYPE
            elif isinstance(data,str):meta.type,meta.linkname=tarfile.SYMTYPE,data
            else:meta.size=len(data)
            archive.addfile(meta,io.BytesIO(data) if isinstance(data,bytes) else None)
    return gzip.compress(buf.getvalue(),compresslevel=9,mtime=0)

if __name__=='__main__':
    for target in ('uf','uf-init'):subprocess.run(['sh','-n',HERE/target],check=True)
    subprocess.run(['bash',HERE/'compile.sh','receive','isolate'],check=True)
    subprocess.run(['bash',HERE/'ubusd.sh'],check=True)
    payload=layer()
    check(0<len(payload)<2*1024*1024,'unexpected layer size')
    OUT.write_bytes(payload)
    (HERE/'receive-mips').write_bytes((WORK/'hybrid/receive').read_bytes())
    (HERE/'SHA256SUMS').write_text(''.join(f'{sha(i.read_bytes())}  {i.name}\n' for i in (OUT,HERE/'receive-mips')))
    print(len(payload),'bytes',sha(payload))
