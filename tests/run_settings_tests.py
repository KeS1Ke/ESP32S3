"""Build the production settings units against host NVS and FreeRTOS stubs."""
from pathlib import Path
import tempfile
from host_build import ROOT, run

if __name__ == "__main__":
    with tempfile.TemporaryDirectory(prefix="s3media-settings-") as directory:
        component = ROOT / "components/settings_store"
        run(Path(directory), "settings", [
            ROOT / "tests/test_settings_store.cpp",
            component / "src/settings_store.c",
        ], ["tests/host_stubs", component / "include"])
