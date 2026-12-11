import socket, subprocess, sys, time
from pathlib import Path
exe=str(Path(sys.argv[1]).resolve())
subprocess.run([exe,"choices"],check=True,timeout=3)
def fixture(mode):
    p=subprocess.Popen([exe, mode],text=True,stdin=subprocess.PIPE,stdout=subprocess.PIPE,stderr=subprocess.STDOUT)
    s=p.stdout.readline().split()
    assert s[:1]==["TEST_PORT"],s
    return p,int(s[1])
def call(mode,port,pid):
    subprocess.run([exe,mode,str(port),str(pid)],check=True,timeout=4)
def tcp(port):
    with socket.create_connection(("127.0.0.1",port),timeout=.5):pass
def finish(p):
    if p.poll() is None:p.kill()
    p.wait(timeout=3)
legacy,lp=fixture("legacy")
try:
    call("legacy-check",lp,legacy.pid)
    tcp(lp)
finally:finish(legacy)
owner,port=fixture("host")
try:
    call("cancel",port,owner.pid)
    call("wrong-nonce",port,owner.pid)
    call("other-pid",port,owner.pid)
    tcp(port)
    call("stop",port,owner.pid)
    assert owner.stdout.readline().strip()=="OLD_SERVICE_STOPPED_APP_SURVIVES"
    assert owner.poll() is None
    with socket.socket() as new:
        new.bind(("127.0.0.1",port))
        new.listen()
        tcp(port)
    owner.stdin.write("\n")
    owner.stdin.flush()
    assert owner.wait(timeout=3)==0
    print("IPC: rejects legacy owner, wrong token/PID; cancel preserves; verified stop frees port but app survives.")
finally:finish(owner)
