# Firefox'u izleyiciyle calistirir: gecici profil, kendi Xvfb ekrani, yerel deneme sayfasi. Kullanicinin profiline dokunmaz.
#   make && python3 firefox.py ETIKET olagan|kucuk SANIYE [kapatilacak,cagrilar]   -> sonuc/ETIKET.txt
#   BASITSES=1: ALSA'nin bos cikisi (karistiricisi SysV semafor ister)
import sys,os,http.server,threading,tempfile,subprocess,shutil,urllib.parse,time
tag,mode,secs=sys.argv[1:4]; deny=sys.argv[4] if len(sys.argv)>4 else ''
H0=os.path.dirname(os.path.abspath(__file__)); W=H0+'/sonuc'; os.makedirs(W,exist_ok=True); T=tempfile.mkdtemp(prefix='ffp-',dir=W); res=[]
class H(http.server.BaseHTTPRequestHandler):
    def do_GET(s):
        if s.path.startswith('/sonuc?'): res.append(urllib.parse.unquote(s.path[7:])); b=b'ok'
        else: b=open(H0+'/firefox.html','rb').read()
        s.send_response(200); s.send_header('Content-Type','text/html; charset=utf-8'); s.send_header('Content-Length',str(len(b))); s.end_headers(); s.wfile.write(b)
    def log_message(*a): pass
srv=http.server.ThreadingHTTPServer(('127.0.0.1',0),H); threading.Thread(target=srv.serve_forever,daemon=True).start()
P={'browser.shell.checkDefaultBrowser':False,'datareporting.policy.dataSubmissionEnabled':False,'toolkit.telemetry.enabled':False,'app.update.enabled':False,'browser.aboutwelcome.enabled':False,
 'media.autoplay.default':0,'media.autoplay.blocking_policy':0,
 # sayfa istekleri kapali bir vekile gider; ad sorgulari (DNS) yine de cikabilir
 'network.proxy.type':1,'network.proxy.http':'127.0.0.1','network.proxy.http_port':9,'network.proxy.ssl':'127.0.0.1','network.proxy.ssl_port':9,'network.proxy.no_proxies_on':'127.0.0.1','network.trr.mode':5}
if mode=='kucuk': P.update({'gfx.webrender.software':True,'layers.acceleration.disabled':True,'layers.gpu-process.enabled':False,'webgl.disabled':True,'fission.autostart':False,'dom.ipc.processCount':1,'dom.ipc.processPrelaunch.enabled':False,'network.process.enabled':False,'extensions.webextensions.remote':False,'security.sandbox.content.level':0})
if os.environ.get('BASITSES'): open(T+'/.asoundrc','w').write('pcm.!default { type null }\nctl.!default { type null }\n')
js=lambda v:'true' if v is True else 'false' if v is False else str(v) if isinstance(v,int) else '"%s"'%v
os.makedirs(T+'/p'); os.makedirs(T+'/run',0o700); open(T+'/p/user.js','w').write(''.join(f'user_pref("{k}", {js(v)});\n' for k,v in P.items()))
env={'PATH':'/usr/bin:/bin','HOME':T,'XDG_RUNTIME_DIR':T+'/run','DISPLAY':':77','LANG':'C.UTF-8','MOZ_CRASHREPORTER_DISABLE':'1','DBUS_SESSION_BUS_ADDRESS':'disabled:','GDK_BACKEND':'x11'}
D=':%d'%(80+os.getpid()%900); env['DISPLAY']=D
x=subprocess.Popen(['Xvfb',D,'-screen','0','1024x768x24','-nolisten','tcp'],stderr=subprocess.DEVNULL); time.sleep(1.5)
r=subprocess.Popen([H0+'/trace','-t',secs,'-o',f'{W}/{tag}.txt']+(['-n',deny] if deny else [])+['/usr/lib/firefox-esr/firefox-esr','--no-remote','--profile',T+'/p',f'http://127.0.0.1:{srv.server_port}/'],env=env,stdout=open(f'{W}/{tag}.err','w'),stderr=subprocess.STDOUT)
end=time.time()+int(secs)+20; done=0
while r.poll() is None and time.time()<end:
    time.sleep(.5)
    if len(res)>=7: done+=1
    if done==8: r.terminate()       # butun sayfa testleri bitti: rapor yazilir
if r.poll() is None: r.terminate(); r.wait()
x.terminate(); x.wait(); time.sleep(1); shutil.rmtree(T,ignore_errors=True)
print('==',tag,'cikis',r.returncode,'|',' | '.join(res) or 'SAYFA ACILMADI',flush=True)
