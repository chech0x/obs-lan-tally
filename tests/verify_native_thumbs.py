import os, subprocess, json, time, urllib.request, urllib.error, sys
from pathlib import Path
from urllib.parse import urlsplit
from base64 import b64encode
import socket, struct

root = Path(sys.argv[1]).resolve()
obs = Path(sys.argv[2]).resolve()
exe = root / ".lab" / "thumbs-fixture.exe"
env = dict(os.environ, OBS_TALLY_LOOPBACK_TEST="1")
http = urllib.request.build_opener(urllib.request.ProxyHandler({}))
with subprocess.Popen([str(exe),str(obs / "libobs-d3d11.dll")], cwd=obs, env=env, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                      stderr=subprocess.STDOUT, text=True, encoding="utf8", errors="replace", bufsize=1) as p:
    def marker(prefix):
        recent=[]
        while line := p.stdout.readline():
            recent.append(line)
            if line.startswith(prefix):
                return line[len(prefix):].strip()
        raise AssertionError("Native fixture exited without " + prefix + ":\n" + "".join(recent[-10:]))
    def jpeg(role, revision, auth=True):
        return http.open(f"{endpoint}thumb/{role}/{revision}" + (f"?key={key}" if auth else ""), timeout=1)
    def expect_error(role,rev,status,auth=True):
        try:
            with jpeg(role,rev,auth):
                pass
        except urllib.error.HTTPError as exc:
            assert exc.code == status, (exc.code,status,role)
            return
        raise AssertionError((role,rev,status))
    def image(role,rev, dominant):
        until = time.monotonic()+5
        while True:
            try:
                with jpeg(role,rev) as reply:
                    assert reply.headers["Content-Type"]=="image/jpeg"
                    assert "no-store" in reply.headers["Cache-Control"]
                    data=reply.read()
                break
            except urllib.error.HTTPError as exc:
                if exc.code!=404 or time.monotonic()>until: raise
                time.sleep(.050)
        pixels=subprocess.run(["ffmpeg.exe","-hide_banner","-v","error","-i","pipe:0","-vf","scale=1:1",
                    "-pix_fmt","rgb24","-f","rawvideo","pipe:1"], input=data,capture_output=True,check=True,timeout=6).stdout
        assert len(pixels)==3 and pixels[dominant]>120 and max(x for i,x in enumerate(pixels) if i!=dominant)<55,(role,list(pixels))
        print(f"{role}: verified libOBS JPEG, bytes={len(data)}, mean RGB={list(pixels)}",flush=True)
    try:
        endpoint,key = marker("TEST_LINK ").split("#")
        pr,pv = [int(i) for i in marker("TEST_REVISIONS ").split()]
        expect_error("program",pr,403,False)
        image("program",pr,0)
        image("preview",pv,1)
        p.stdin.write("\n");p.stdin.flush()
        pr2,pv2 = [int(i) for i in marker("TEST_REVISIONS ").split()]
        expect_error("program",pr,404)
        expect_error("preview",pv,404)
        image("program",pr2,1)
        image("preview",pv2,0)
        p.stdin.write("\n");p.stdin.flush()
        pr3,pv3 = [int(i) for i in marker("TEST_REVISIONS ").split()]
        assert pr3==0 and pv3>pv2
        expect_error("preview",pv2,404)
        expect_error("preview",pv3,404)
        parsed = urlsplit(endpoint)
        with socket.create_connection((parsed.hostname,parsed.port),timeout=3) as peer:
            request = (f"GET /tally?key={key} HTTP/1.1\r\nHost: {parsed.netloc}\r\n"
                       f"Origin: {parsed.scheme}://{parsed.netloc}\r\nUpgrade: websocket\r\n"
                       "Connection: Upgrade\r\nSec-WebSocket-Version: 13\r\n"
                       f"Sec-WebSocket-Key: {b64encode(os.urandom(16)).decode()}\r\n\r\n")
            peer.sendall(request.encode("ascii"))
            with peer.makefile("rb") as stream:
                assert stream.readline().startswith(b"HTTP/1.1 101")
                for _ in range(32):
                    header=stream.readline()
                    if header==b"\r\n":break
                    assert header, "unexpected EOF in upgrade response"
                else:raise AssertionError("too many upgrade response headers")
                def frame():
                    first,n=stream.read(2)
                    assert not n&128
                    n=n if n<126 else int.from_bytes(stream.read(2 if n==126 else 8),"big")
                    return first&15,stream.read(n)
                op,body=frame()
                assert op==1 # actual authenticated initial scene snapshot
                initial=json.loads(body)
                assert initial["producer_ok"] and initial["program"]
                # No more frontend sample: active TCP must not keep an old scene shown live.
                stale=False
                until=time.monotonic()+5
                while time.monotonic()<until:
                    op,body=frame()
                    assert op==1
                    snapshot=json.loads(body)
                    if not snapshot["producer_ok"]:
                        assert snapshot["program"] is None and snapshot["preview"] is None
                        stale=True
                        break
                assert stale
                started=time.monotonic()
                p.stdin.write("\n");p.stdin.flush()
                code,message=frame()
                while code==1 and time.monotonic()-started<1:code,message=frame()
                assert code==8 and struct.unpack("!H",message[:2])[0]==1001
                assert p.wait(timeout=8)==0
                assert time.monotonic()-started<2
        with socket.socket() as replacement:
            replacement.bind((parsed.hostname,parsed.port))
        print("Native OBS tests green: stale revoked; Preview cleared; OBS exit delivered WebSocket close 1001 and released port.",flush=True)
    finally:
        if p.poll() is None:
            p.kill()
