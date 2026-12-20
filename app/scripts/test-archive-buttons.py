"""Background click regression on a fresh local AppKit test window. No model or real user app."""
from pathlib import Path
import tempfile, time, subprocess, plistlib, re, sys, uuid
root = Path(__file__).resolve().parents[1]
client = root / ".build/release/ecu-client"

def run(*args):
    subprocess.run(list(map(str, args)),check=True,cwd=root)

def main():
    if sys.platform != "darwin":
        raise SystemExit("Requires macOS")
    run("swift","build","-c","release","--product","ecu-client","-j","4",
        "-Xswiftc","-file-prefix-map","-Xswiftc",str(root)+"=Archive",
        "-Xswiftc","-debug-prefix-map","-Xswiftc",str(root)+"=Archive")
    with tempfile.TemporaryDirectory() as temp:
        folder = Path(temp)
        app=folder / "ControlFixture.app"
        command=app / "Contents/MacOS/ControlFixture"
        command.parent.mkdir(parents=True)
        uid="local.ex-c-use.regression."+uuid.uuid4().hex
        (app/"Contents/Info.plist").write_bytes(plistlib.dumps(dict(
            CFBundleExecutable="ControlFixture", CFBundleIdentifier=uid, CFBundleName="ControlFixture",
            CFBundlePackageType="APPL",LSUIElement=True,NSPrincipalClass="NSApplication")))
        run("swiftc","-O",root/"TestSupport/ControlFixture.swift","-o",command)
        run("/usr/bin/codesign","--force","--sign","-",app)
        log=folder/"fixture.log"
        with log.open("wb") as output:
            process=subprocess.Popen([str(command)],stdout=output,stderr=output)
            try:
                def control(*args):
                    if process.poll() is not None:
                        raise RuntimeError("Fixture exited")
                    return subprocess.run([str(client),*args,"--app",uid],timeout=12,text=True,capture_output=True)
                time.sleep(.6)
                for name in ("standard","custom","nested","pixel","panel","disabled"):
                    location=control("locate","--id",name).stdout.strip()
                    if not re.fullmatch(r"\d+ \d+",location):
                        raise RuntimeError("Grant Accessibility to the test runner to locate the test window")
                    mark=log.stat().st_size
                    result=control("act","--mode","background",*["click "+location]*20)
                    time.sleep(.15)
                    observed=log.read_bytes()[mark:].decode()
                    assert "mode=background target="+uid in result.stdout
                    assert "ERROR disabled" not in observed
                    if name=="disabled":
                        assert "ACK " not in observed and result.stdout.count("element_disabled")==20
                        print("PASS disabled 20/20 refused")
                    else:
                        assert observed.count("ACK ")==observed.count(f"ACK {name} ")==20, (name,observed.count("ACK "))
                        print(f"PASS {name} 20/20 received")
            finally:
                if process.poll() is None:process.terminate()
                process.wait(timeout=5)

if __name__=="__main__":
    main()
