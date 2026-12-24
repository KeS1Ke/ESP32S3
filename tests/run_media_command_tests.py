"""Run the production media FIFO contract tests."""
from pathlib import Path
import tempfile
from host_build import ROOT, run

if __name__ == "__main__":
    with tempfile.TemporaryDirectory(prefix="s3media-media-commands-") as directory:
        media = ROOT / "components/media/src"
        run(Path(directory), "media_command_queue", [
            ROOT / "tests/test_media_command_queue.c",
            media / "media_command_queue.c",
        ], [media])
        print("PASS media FIFO contracts (10)")
