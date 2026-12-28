r"""PC editor regression suite with isolated state and short, synthetic videos.

Run after tools\build-pc.cmd. Does not require the user's recordings, a microphone or a paired phone.
"""
import argparse
import ctypes
from ctypes import wintypes
import json
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import time

import numpy as np

from tool_paths import find_media_tool

ROOT = Path(__file__).resolve().parents[1]
BUILD = ROOT / 'pc/build'
APP = BUILD / 'RelWithDebInfo/WirelessCam.exe'
FF = find_media_tool('ffmpeg')
PROBE = find_media_tool('ffprobe')


def run(*args):
    return subprocess.run(args, check=True, stdout=subprocess.PIPE, timeout=240).stdout


def ff(*args):
    return run(FF, '-nostdin', '-v', 'error', *args)


def videos(folder):
    main, tall, rot = (folder / name for name in ('横屏.mp4', '竖屏.mp4', '旋转.mp4'))
    for enc in ('h264_nvenc', 'libopenh264', 'h264_mf'):
        try:
            codec = ('-c:v', enc, '-b:v', '3M', '-bf', '0', '-g', '30', '-pix_fmt', 'yuv420p')
            ff('-y', '-f', 'lavfi', '-i', 'testsrc2=size=640x360:rate=60:duration=3',
               '-f', 'lavfi', '-i', 'anullsrc=r=48000:cl=stereo:d=3',
               '-f', 'lavfi', '-i', 'anoisesrc=r=48000:d=3:a=0.12:seed=10',
               '-map', '0:v', '-map', '1:a', '-map', '2:a', *codec, '-c:a', 'aac',
               '-disposition:a:0', 'default', main)
            ff('-y', '-f', 'lavfi', '-i', 'testsrc2=size=288x512:rate=30:duration=1', *codec, tall)
            break
        except subprocess.CalledProcessError:
            if enc == 'h264_mf':
                raise
    ff('-display_rotation:v:0', '90', '-i', tall, '-map', '0', '-c', 'copy', rot)
    return main, tall, rot


def frame(path, time):
    raw = ff('-ss', str(time), '-i', path, '-frames:v', '1', '-vf',
             'scale=640:360:force_original_aspect_ratio=decrease,pad=640:360:(ow-iw)/2:(oh-ih)/2',
             '-pix_fmt', 'gray', '-f', 'rawvideo', '-')
    return np.frombuffer(raw, np.uint8).reshape(360, 640).astype(float)


def check_export(folder, main, tall, rot):
    out = folder / 'mixed.mp4'
    run(APP, '--export', out, f'{main}:0:1', f'{tall}:0:1', f'{rot}:0:1')
    meta = json.loads(run(PROBE, '-v', 'error', '-select_streams', 'v:0', '-show_streams', '-of', 'json', out))['streams'][0]
    assert (meta['width'], meta['height'], int(meta['nb_frames'])) == (640, 360, 120), meta
    assert abs(float(meta['duration']) - 3) < .005
    ff('-xerror', '-i', out, '-f', 'null', '-')
    for n, src in enumerate([main, tall, rot]):
        expected = frame(src, 0.5)
        actual = frame(out, n + 0.5)
        error = float(np.abs(actual - expected).mean())
        print(f'clip {n+1} mean luma error {error:.2f}', flush=True)
        assert error < 7, 'wrong orientation, padding, or scale'
    old = main.read_bytes()
    assert subprocess.run([APP, '--export', main, f'{main}:0:1'], timeout=60).returncode == 1
    assert main.read_bytes() == old
    print('PASS  mixed resolution, rotation, frame count, source protection', flush=True)


def ui(folder, name, commands, data='project', after_open=None):
    out = folder / name
    out.mkdir()
    script = out / 'test.txt'
    script.write_text('size 1280 720\nwait 700\n' + commands.strip() + '\nquit\n', encoding='utf8')
    env = {**os.environ, 'WCAM_EXPORT_TO': str(out / 'export.mp4')}
    args = [APP, '--offline', '--media-dir', folder, '--data-dir', folder / data,
            '--script', script, '--out', out]
    with subprocess.Popen(args, cwd=ROOT, env=env) as r:
        try:
            if after_open:
                after_open(out, r)
            r.wait(timeout=300)
        finally:
            if r.poll() is None:
                r.kill()
    log = (out / 'script.log').read_text(encoding='utf8')
    if r.returncode or 'SCRIPT_DONE failures=0' not in log:
        raise RuntimeError(f'{name} exit={r.returncode}\n{log}')
    print('PASS ', name, flush=True)
    return out


def check_busy_state(folder):
    # Hold the same zero-sharing file handle as a running editor, without two visible windows.
    state = folder / 'busy'
    state.mkdir()
    script = state / 'test.txt'
    script.write_text('quit\n', encoding='utf8')
    lock = state / '.session.lock'
    kernel = ctypes.WinDLL('kernel32', use_last_error=True)
    kernel.CreateFileW.argtypes = [wintypes.LPCWSTR, wintypes.DWORD, wintypes.DWORD,
                                   ctypes.c_void_p, wintypes.DWORD, wintypes.DWORD, wintypes.HANDLE]
    kernel.CreateFileW.restype = wintypes.HANDLE
    kernel.CloseHandle.argtypes = [wintypes.HANDLE]
    handle = kernel.CreateFileW(str(lock), 0xC0000000, 0, None, 4, 2, None)
    if handle == wintypes.HANDLE(-1).value:
        raise ctypes.WinError(ctypes.get_last_error())
    try:
        args = [APP, '--offline', '--data-dir', 'busy', '--media-dir', '.', '--script', script, '--out', state]
        assert subprocess.run(args, cwd=folder, timeout=30).returncode == 4
        assert not (state / 'timeline.json').exists()
    finally:
        kernel.CloseHandle(handle)
    subprocess.run(args, cwd=folder, timeout=60, check=True)
    print('PASS  simultaneous project access and reopening after close', flush=True)


def check_ui(folder, main):
    # 1280x720 DIP. Check real 60 fps stepping and 1-second jumps, switch to the second
    # audio stream, mute the second part, then verify the AAC samples, not just the UI.
    out = ui(folder, 'edit', f'''
video {main}
wait-wave 1
expect ready1 1
expect wave1 1
expect length 3 0.001
key END
key LEFT
expect playhead 2.983333 0.0001
key HOME
key shift+RIGHT
expect playhead 1 0.0001
key RIGHT
expect playhead 1.016667 0.0001
key LEFT
expect playhead 1 0.0001
aim 0.54 所选片段的回放和导出声音
expect audio1 1
key S
expect selected 2
expect in2 1 0.0001
aim 0.85 所选片段的回放和导出声音
expect audio2 2
key M
ime New marker
key ENTER
expect markers 1
wait-thumbnails 10
wait 250
shot 01-edited
tap 按时间线的片段顺序和声音设置导出
wait-export
''')
    samples = np.frombuffer(ff('-i', out / 'export.mp4', '-map', '0:a:0', '-ac', '1', '-ar', '48000',
                               '-f', 'f32le', '-'), dtype='<f4')
    assert len(samples) >= 143000
    loud = np.sqrt(np.mean(samples[4800:43200] ** 2))
    quiet = np.max(np.abs(samples[52800:134400]))
    print(f'second stream RMS {loud:.4f}, muted peak {quiet:.6f}', flush=True)
    assert loud > .01 and quiet < .001
    state_path = folder / 'project/timeline.json'
    state = json.loads(state_path.read_text(encoding='utf8'))
    assert state['takes'][1]['markers'][0]['text'] == 'New marker'
    ui(folder, 'restart', '''
wait-wave 2
expect playhead 1 0.00001
expect markers 1
expect takes 2
expect selected 2
expect audio1 1
expect audio2 2
expect ready2 1
expect wave2 1
''')
    # Missing paths and legacy state are created exclusively inside the temporary test project.
    original = state_path.read_bytes()
    (folder / 'project/timeline.json.bak').write_bytes(original)
    state_path.write_text('{"takes":[', encoding='utf8')
    ui(folder, 'backup', 'wait-wave 1\nexpect takes 2\nexpect markers 1\nexpect ready2 1')
    for t in state['takes']:
        t['path'] = str(folder / 'missing.mp4')
    state_path.write_text(json.dumps(state), encoding='utf8')
    ui(folder, 'relink', f'''
expect takes 2
expect missing1 1
expect missing2 1
relink {main}
expect ready1 1
expect ready2 1
expect markers 1
key ctrl+Z
expect missing2 1
key ctrl+Y
expect ready2 1
''')
    legacy = {'takes': [dict(path=str(main), file=main.name, length=3, srcLength=3)]}
    state_path.write_text(json.dumps(legacy), encoding='utf8')
    ui(folder, 'legacy', '''
wait-wave 1
expect takes 1
expect ready1 1
expect audio1 0
expect length 3 0.001
expect markers 0
''')


def check_clip(folder, main):
    # Click real controls at 1280x720 DIP, including both one-frame range adjustments.
    out = ui(folder, 'clip', f'''
video {main}
wait-wave 1
aim 0.54 所选片段的回放和导出声音
key shift+RIGHT
key S
expect selected 2
expect audio2 1
expect volume2 100
tap 入点推迟一帧
expect in2 1.016666667 0.0001
expect len2 1.983333333 0.0001
tap 出点提前一帧
expect len2 1.966666667 0.0001
tap 入点提前一帧
expect in2 1 0.0001
expect len2 1.983333333 0.0001
tap 出点推迟一帧
expect len2 2 0.0001
tap 从源文件的第一帧到最后一帧
expect in2 0 0.0001
expect len2 3 0.0001
key ctrl+Z
expect len2 2 0.0001
click 1208 262
expect playhead 2.983333 0.0001
click 1090 262
expect playhead 1 0.0001
click 1178 48
expect selected 1
expect playhead 0 0.0001
click 1239 48
expect selected 2
expect playhead 1 0.0001
aim 0.265 调整该片段回放和导出的音量
expect volume1 100
expect volume2 50
key ctrl+Z
expect volume2 100
key ctrl+Y
expect volume2 50
key M
ime 第二段
key ENTER
move 980 260
wait-thumbnails 10
wait 250
shot 01-clip
tap 按本段的入点、出点和音量导出
wait-export
''', 'clip-state')
    result = out / 'export.mp4'
    got = np.frombuffer(ff('-i', result, '-map', '0:a:0', '-ac', '1', '-ar', '48000',
                           '-f', 'f32le', '-'), dtype='<f4')
    ref = np.frombuffer(ff('-i', main, '-map', '0:a:1', '-ac', '1', '-ar', '48000',
                           '-f', 'f32le', '-'), dtype='<f4')
    assert 96000 <= len(got) < 97024, len(got)
    ratio = np.sqrt(np.mean(got[4800:91200] ** 2) / np.mean(ref[52800:139200] ** 2))
    print(f'selected clip: {len(got)} samples, output/input amplitude {ratio:.4f}', flush=True)
    assert .41 < ratio < .56
    ui(folder, 'clip-restart', '''
wait-wave 2
expect selected 2
expect volume1 100
expect volume2 50
expect markers 1
key ctrl+D
expect volume3 50
expect markers 2
''', 'clip-state')


def check_delivery(folder, main, tall, rot):
    out = ui(folder, 'deliver', f'''
drop {main}|{tall}|{rot}
wait-import
wait-wave 1
expect takes 3
expect selected 1
expect page 3
key shift+2
expect page 3
key ctrl+G
type 00:03.25
key ENTER
expect playhead 3.25 0.04
click 1239 48
expect selected 2
key shift+5
expect page 5
expect layout 11
aim 0.75 输出范围
wait 500
shot 01-selection
tap 按渲染设置选择位置并导出视频
wait-export
expect exporting 0
key shift+3
expect page 3
expect selected 2
expect takes 3
''', 'delivery-state')
    result = out / 'export.mp4'
    meta = json.loads(run(PROBE, '-v', 'error', '-select_streams', 'v:0', '-show_streams', '-of', 'json', result))['streams'][0]
    assert (meta['width'], meta['height'], int(meta['nb_frames'])) == (288, 512, 30), meta
    assert abs(float(meta['duration']) - 1) < .005
    ff('-xerror', '-i', result, '-f', 'null', '-')
    print('PASS  delivery workspace rendered just the selected portrait clip', flush=True)


def check_batch(folder, main, tall):
    broken = folder / '不可读.mp4'
    broken.write_bytes(b'not a video')
    draft = folder / '提词稿.txt'
    draft.write_text('第一段\n第二段\n第三段\n', encoding='utf8')
    ui(folder, 'batch', f'''
drop {main}|{broken}|{tall}
wait-import
expect takes 2
expect selected 1
expect len1 3 0.0001
expect len2 1 0.0001
expect length 4 0.0001
expect playhead 0 0.0001
key ctrl+Z
expect takes 0
key ctrl+Y
expect takes 2
drop {draft}
expect paragraphs 3
key ctrl+S
''', 'batch-state')
    state = json.loads((folder / 'batch-state/timeline.json').read_text(encoding='utf8'))
    assert [Path(t['path']).name for t in state['takes']] == [main.name, tall.name]
    assert draft.read_text(encoding='utf8') == '第一段\n第二段\n第三段\n'


def check_source(folder, main, tall, rot):
    # Put one silent photo and one 60 fps video in an otherwise empty recording folder.
    root = folder / '源监看器'
    root.mkdir()
    picture = root / '照片.png'
    ff('-i', tall, '-frames:v', '1', '-threads', '1', picture)
    os.utime(picture, (1600000000, 1600000000))
    shutil.copyfile(main, root / '源片.mp4')
    out = ui(root, 'monitor', '''key shift+1
wait-source
expect page 1
expect pool 2
expect sourcePhoto 0
expect sourceOut 3 0.00001
expect takes 0
key shift+RIGHT
key I
key shift+RIGHT
key O
expect sourceIn 1 0.00001
expect sourceOut 2.016667 0.00001
expect sourceHead 2 0.00001
expect playhead 0
shot 01-source
key shift+3
expect takes 0
key shift+1
expect sourceHead 2 0.00001
expect sourceIn 1 0.00001
key ENTER
wait-wave 1
expect page 3
expect takes 1
expect in1 1 0.00001
expect len1 1.016667 0.00001
key RIGHT
expect playhead 0.016667 0.00001
key shift+1
key X
expect sourceIn 0
expect sourceOut 3
key HOME
key SPACE
wait 240
expect sourcePlaying 1
key SPACE
expect sourcePlaying 0
expect playhead 0.016667 0.00001
key S
key Q
key W
key ctrl+D
key M
expect dialog 0
expect page 1
expect takes 1
expect in1 1 0.00001
expect len1 1.016667 0.00001
expect playhead 0.016667 0.00001
key DELETE
expect takes 1
click 190 137
wait-source
expect selectedFile 2
expect sourcePhoto 1
wait 600
shot 02-photo
key ENTER
expect takes 1
click 63 129
wait-source
expect sourcePhoto 0
key shift+3
expect playhead 0.016667 0.00001
key ctrl+Z
expect takes 0
key ctrl+Y
expect takes 1
expect in1 1 0.00001
expect len1 1.016667 0.00001
key ctrl+S''')
    assert (out / '01-source.png').exists()
    ui(root, 'timeline-restored', '''wait-ready 1
expect takes 1
expect in1 1 0.00001
expect len1 1.016667 0.00001''')


def check_pool_drag(folder, main, tall, rot):
    # At 1280 x 720 the timeline starts at x=120 with 1006 DIP of media.
    # Check an aborted insertion, the inclusive source range, and an
    # asynchronous full-length insertion from a different page.
    root = folder / '素材拖入'
    root.mkdir()
    shutil.copyfile(main, root / '源片.mp4')
    ui(root, 'drag', '''key shift+1
wait-source
key shift+RIGHT
key I
key shift+RIGHT
key O
down 57 129
move 345 576
shot 01-insert
key ESC
up 345 576
expect takes 0
expect page 1
drag 60 131 300 240
expect takes 0
drag 60 131 197 578
wait-wave 1
expect takes 1
expect page 3
expect in1 1 0.00001
expect len1 1.016667 0.00001
drag 60 131 170 553
wait-import
expect takes 2
expect in1 0
expect len1 3
expect in2 1
expect selected 1
expect playhead 0
key shift+1
wait-source
expect sourceIn 1
drag 60 131 874 580
wait 250
expect takes 3
expect selected 2
expect playhead 3
expect in2 1 0.00001
expect len2 1.016667 0.00001
key ctrl+Z
expect takes 2
expect selected 1
expect playhead 0
key ctrl+Y
expect takes 3
expect selected 2
expect playhead 3
key ctrl+S''')


def check_media_import(folder, main, tall, rot):
    root = folder / '媒体池导入'
    root.mkdir()
    assets = root / '外部'
    assets.mkdir()
    video, photo = assets / '视频.mov', assets / '照片.jpg'
    shutil.copyfile(main, video)
    ff('-i', tall, '-frames:v', '1', '-threads', '1', photo)
    ui(root, 'add', f"""key shift+1
drop {video}|{photo}|{video}
wait-source
expect external 2
expect takes 0
expect sourcePhoto 0
key ctrl+Z
wait 400
expect external 0
expect takes 0
key ctrl+Y
wait 400
wait-source
expect external 2
expect sourcePhoto 0
expect sourceOut 3 0.00001
key ctrl+S""")
    state = json.loads((root / 'project/timeline.json').read_text(encoding='utf8'))
    assert state['media'] == [str(video), str(photo)] and not state['takes']
    ui(root, 'remove', """expect external 2
key shift+1
wait-source
key shift+RIGHT
key I
key ENTER
wait-wave 1
expect in1 1 0.0001
expect takes 1
key shift+1
wait-source
key DELETE
wait 300
expect takes 1
expect external 2
click 193 135
wait-source
expect sourcePhoto 1
tap 移除导入的引用
wait 300
expect external 1
expect takes 1
key ctrl+Z
wait 300
expect external 2
key ctrl+Y
wait 350
expect external 1
key ctrl+S""")
    state = json.loads((root / 'project/timeline.json').read_text(encoding='utf8'))
    assert state['media'] == [str(video)]
    assert video.read_bytes() == main.read_bytes() and photo.is_file()


def check_pool(folder, main, tall, rot):
    a = folder / '机位一' / '片段.m4v'
    b = folder / '机位二' / '片段.m4v'
    for source, target in [(main, a), (tall, b)]:
        target.parent.mkdir()
        shutil.copyfile(source, target)
    ui(folder, 'pool', f'''drop {a}|{b}
wait-import
wait 350
expect external 2
expect takes 2
key ctrl+D
key F5
wait 350
expect takes 3
expect external 2
key ctrl+Z
key ctrl+Z
wait 350
expect takes 0
expect external 0
key ctrl+Y
wait 350
expect external 2
expect takes 2
key ctrl+S''', 'pool-state')
    a.rename(a.with_suffix('.away'))
    ui(folder, 'pool-missing', '''wait-ready 2
expect external 2
expect missing1 1
expect ready2 1
expect takes 2''', 'pool-state')
    # Simulate reattaching a drive while the same editor window remains open.
    def reattach(out, proc):
        until = time.monotonic() + 30
        while not (out / 'missing.png').is_file():
            assert proc.poll() is None and time.monotonic() < until
            time.sleep(0.04)
        a.with_suffix('.away').rename(a)

    ui(folder, 'pool-restored', '''wait-ready 2
expect missing1 1
shot missing
wait 1200
key F5
wait-wave 1
wait 350
expect external 2
expect ready1 1
expect ready2 1
expect length 4 0.001''', 'pool-state', after_open=reattach)


def check_prompt(folder):
    ui(folder, 'draft', '''
click 116 16
expect layout 1111
expect promptOverlay 0
tap 在录制预览上叠加文稿
expect promptOverlay 1
expect promptOverlayVisible 0
tap 字大一点
expect fontSize 23
tap 直接输入或粘贴文稿
expect draft 1
key ctrl+A
ime 第一句。第二句？第三句！
key ENTER
key ENTER
ime 第二段放大到1.25倍
key ctrl+S
ime ，未点完成
''', 'draft-state')
    path = folder / 'draft-state/prompt.json'
    draft = json.loads(path.read_text(encoding='utf8'))
    assert draft['editing'] and draft['fontSize'] == 23
    assert draft['overlay'] and draft['overlayY'] == 0
    assert draft['documents'][0].splitlines() == ['第一句。第二句？第三句！', '', '第二段放大到1.25倍，未点完成'], draft
    ui(folder, 'restore-draft', '''
expect draft 1
expect promptOverlay 1
expect promptOverlayVisible 0
expect fontSize 23
expect paragraphs 2
key ESC
expect draft 0
expect paragraphs 2
key ctrl+S
''', 'draft-state')
    saved = json.loads(path.read_text(encoding='utf8'))
    assert not saved['editing']
    assert saved['documents'] == draft['documents'], 'Reading layout must never rewrite the draft'
    assert not (folder / 'draft-state/jobs.json').exists()
    assert not (folder / 'draft-state/state.json').exists()


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--native', action='store_true', help='also run the WirelessCamChecks C++ integration tests')
    parser.add_argument('--exe', type=Path, default=APP, help='path to the Windows app to test')
    options = parser.parse_args()
    APP = options.exe.resolve(strict=True)
    work = Path(tempfile.mkdtemp(prefix='editor-', dir=BUILD))
    print('Test directory', work, flush=True)
    sources = videos(work)
    if options.native:
        subprocess.run([APP.with_name('WirelessCamChecks.exe'), sources[0], work / 'native'], check=True, timeout=90)
    check_export(work, *sources)
    check_busy_state(work)
    check_ui(work, sources[0])
    check_clip(work, sources[0])
    check_delivery(work, *sources)
    check_batch(work, sources[0], sources[1])
    check_pool(work, *sources)
    check_source(work, *sources)
    check_media_import(work, *sources)
    check_pool_drag(work, *sources)
    check_prompt(work)
    print('CHECK ok')
