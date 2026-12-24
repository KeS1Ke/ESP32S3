"""Host tests for actual HTTP guard/dispatch functions; no ESP compilation."""
from pathlib import Path
import os
import subprocess
import tempfile
from host_build import ROOT, run


def main():
    # cJSON source: CJSON_SRC=<dir with cJSON.c> wins, else ESP-IDF's bundled copy.
    cjson_dir = os.environ.get("CJSON_SRC")
    if not cjson_dir:
        if not os.environ.get("IDF_PATH"):
            raise SystemExit("Set IDF_PATH (or CJSON_SRC) so the tests can compile the cJSON source.")
        cjson_dir = Path(os.environ["IDF_PATH"]) / 'components/json/cJSON'
    cjson_dir = Path(cjson_dir)
    with tempfile.TemporaryDirectory(prefix='s3media-remote-tests-') as directory:
        work=Path(directory)
        protocol=ROOT/'components/remote_control/src/remote_protocol.cpp'
        run(work,'protocol',[ROOT/'tests/test_remote_protocol.c',protocol],['components/remote_control/src'])
        components = ("remote_control", "media", "camera", "resource_guard", "voice_control")
        server_includes = ["tests/host_stubs", "components/remote_control/src", str(cjson_dir)]
        server_includes += [f"components/{component}/include" for component in components]
        run(work,'server',[ROOT/'tests/test_remote_server.c',protocol,cjson_dir/'cJSON.c'],server_includes)
        html=(ROOT/'components/remote_control/web/remote.html').read_text(encoding='utf-8')
        script=work/'remote.js';script.write_text(html.split('<script>')[1].split('</script>')[0],encoding='utf-8')
        subprocess.run(['node','--check',str(script)],check=True)
        subprocess.run(['node',str(ROOT/'tests/test_remote_web.cjs'),str(script)],check=True)

if __name__=='__main__':main()
