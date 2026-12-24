"""Build and test the real Audio command and page policy."""
from pathlib import Path
import tempfile
from host_build import ROOT, run


with tempfile.TemporaryDirectory(prefix='s3media-audio-page-tests-') as directory:
    run(Path(directory), 'audio',
        [ROOT / 'tests/test_audio_policy.c', ROOT / 'components/media/src/media_audio_policy.c'],
        ['tests/host_stubs', 'components/media/include', 'components/camera/include',
         'components/media/src'])
