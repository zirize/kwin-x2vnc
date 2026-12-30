import ctypes as C, os, sys, time
from gi.repository import Gio, GLib
L=C.CDLL("libei.so.1"); P=C.c_void_p
def f(n,r,*a): x=getattr(L,n); x.restype=r; x.argtypes=list(a); return x
new_s=f("ei_new_sender",P,P); new_r=f("ei_new_receiver",P,P); name=f("ei_configure_name",None,P,C.c_char_p)
setup=f("ei_setup_backend_fd",C.c_int,P,C.c_int); disp=f("ei_dispatch",None,P); getev=f("ei_get_event",P,P)
typ=f("ei_event_get_type",C.c_int,P); seat=f("ei_event_get_seat",P,P); dev=f("ei_event_get_device",P,P)
hascap=f("ei_device_has_capability",C.c_bool,P,C.c_int); start=f("ei_device_start_emulating",None,P,C.c_uint32)
frame=f("ei_device_frame",None,P,C.c_uint64); now=f("ei_now",C.c_uint64,P)
mot=f("ei_device_pointer_motion",None,P,C.c_double,C.c_double); key=f("ei_device_keyboard_key",None,P,C.c_uint32,C.c_bool)
dx=f("ei_event_pointer_get_dx",C.c_double,P); dy=f("ei_event_pointer_get_dy",C.c_double,P)
kk=f("ei_event_keyboard_get_key",C.c_uint32,P); bind=L.ei_seat_bind_capabilities; ref=f("ei_device_ref",P,P)
bus=Gio.bus_get_sync(Gio.BusType.SESSION); K="org.kde.KWin"
def call(path,iface,m,sig=None,*a):
    r,fds=bus.call_with_unix_fd_list_sync(K,path,iface,m,GLib.Variant(sig,a) if sig else None,None,0,3000,None,None)
    return r.unpack(), (fds.get(0) if fds and fds.get_length() else None)
unref=f("ei_event_unref",P,P)
class Ei:
    def __init__(s,ctx,fd): s.c=ctx; name(ctx,b"probe"); assert setup(ctx,fd)==0; s.d=[]; s.log=[]
    def pump(s):
        disp(s.c)
        while e:=getev(s.c):
            t=typ(e); s.seen=getattr(s,"seen",[])+[t]
            if t==3: bind(P(seat(e)),1,4,16,32,P(None))
            elif t==8: s.d.append(ref(dev(e)))
            elif t==300: s.log.append(("motion",dx(e),dy(e)))
            elif t==700: s.log.append(("key",kk(e)))
            elif t==200: s.log.append("START")
            elif t==201: s.log.append("STOP")
            unref(e)
r,fd=call("/org/kde/KWin/EIS/RemoteDesktop","org.kde.KWin.EIS.RemoteDesktop","connectToEIS","(i)",3)
inj=Ei(new_s(None),fd)
M="/org/kde/KWin/EIS/InputCapture"; I="org.kde.KWin.EIS.InputCapture"
(cap,),_=call(M,I+"Manager","addInputCapture","(u)",3); print("no prompt, capture =",cap)
_,fd=call(cap,I,"connectToEIS"); rec=Ei(new_r(None),fd); sig=[]
bus.signal_subscribe(K,I,None,cap,None,0,lambda *a: sig.append((a[4],a[5].unpack())))
def spin(t):
    e=time.monotonic()+t
    while time.monotonic()<e:
        inj.pump(); rec.pump()
        while GLib.MainContext.default().iteration(False): pass
        time.sleep(.005)
spin(1.5); print("inj events",inj.seen,"rec events",rec.seen)
ptr=[d for d in inj.d if hascap(d,1)][0]; kbd=[d for d in inj.d if hascap(d,4)][0]
for d in(ptr,kbd): start(d,1)
def mv(x,y): mot(ptr,x,y); frame(ptr,now(inj.c)); spin(.03)
def reset(): sig.clear(); rec.log.clear()
W,H=int(sys.argv[1]),int(sys.argv[2]); B="(a((ii)(ii)))"
def enable(*b): call(cap,I,"enable",B,list(b))
def report(t): print(t,"| signals",sig,"| events",rec.log[:6]); reset()
corner=((0,H-1),(3,H-1)); full=((0,H-1),(W-1,H-1))
enable(corner); mv(-9000,-9000); mv(W/2,0); mv(0,9000); mv(0,20); mv(0,20); report("1 bottom edge middle, corner barrier")
mv(-9000,0); mv(0,20); mv(0,20); mv(7,-5); key(kbd,30,True); frame(kbd,now(inj.c)); key(kbd,30,False); frame(kbd,now(inj.c)); spin(.05)
report("2 pushed into corner")
call(cap,I,"release","((dd)b)",(300.0,300.0),True); spin(.05); mv(5,5); report("3 released (no more events expected)")
enable(); mv(-9000,9000); mv(-3,3); report("4 disarmed, resting in corner"); enable(full); mv(0,4); mv(2,-2); report("5 full edge armed while already in corner, then pushed")
call(cap,I,"release","((dd)b)",(300.0,300.0),True); call(M,I+"Manager","removeInputCapture","(o)",cap)
