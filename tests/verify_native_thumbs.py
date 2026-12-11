import os, subprocess, json, time, urllib.request, urllib.error, sys
from pathlib import Path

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
        p.stdin.write("\n");p.stdin.flush()
        assert p.wait(timeout=8)==0
        print("Native OBS tests green: stale revoked; Studio Preview cleared",flush=True)
    finally:
        if p.poll() is None:
            p.kill()
