"""Test Video controls and AVI audio playback on the host."""
from contextlib import chdir
from pathlib import Path
import tempfile
from host_build import ROOT, run


with tempfile.TemporaryDirectory(prefix='s3media-video-controls-') as directory:
    media = ROOT / 'components/media/src'
    ui = ROOT / 'components/ui/src'
    run(Path(directory), 'controls',
        [ROOT / 'tests/test_video_controls.c', ui / 'ui_video_keys.c',
         media / 'media_controls.c'],
        ['tests/host_stubs', 'components/board/include', 'components/media/include',
         'components/camera/include', 'components/media/src', 'components/ui/src'])
    print('PASS video chords, volume admission and playback/pause volume updates')
    with chdir(directory):
        run(Path(directory), 'avi_audio',
            [ROOT / 'tests/test_avi_audio.c', media / 'audio_dec.c', media / 'audio_codecs_impl.c'],
            ['tests/host_stubs', 'components/media/src', 'components/media/third_party'])
    print('PASS AVI MP3 frame draining and speaker handoff')
