"""ahead_check.py <run folder> - for check.sh ahead (local, 2026-12-14, v23.1: dx12_resources_ahead).

Runs the harness with a prepared prefetch history (d3dx_resource_prefetch.txt) and generated .dds files (8 MB,
solid colours, made into run/Mods/ahead each time: nothing is kept in the tree) and reads the loader's report line
"Mod resources made ahead (v23.1): N made (...), Q waiting, D dropped as too large, U used since, R made again for
other flags, E failed; of the frames that made one F ended over 20 ms; first uses that still made a texture from a
file: X (Y ms); left to their first use by the video-memory limit of L MB (v23.2): C", the log, the spike log, the picture and the history file after the run. The mod (case/ahead.ini)
draws three meshes from frame 40 on, each with a texture of its own (a, b, e); a fourth file (f) is in a section
nothing draws. Files a, b, e, f are all in the history unless said:
  b  key 0: no report line, the first uses of a, b, e make their textures (the spike log's "on use" row, none "ahead")
  a  key 2: 4 made ahead, 3 used since, none of the first uses made a texture (X = 0), no "Device mismatch" in the
     log, the picture is that of b; h: the made-ahead work under the "ahead" row, 0 texture files made on use
     (report count + no .dds under the broad "on use" row, which also times buffers and views)
  n  as a with ahead-e.dds out of the history (made at its first use): h must reject it
  g  after a: the history file lists a, b, e as used (age 0) and not f (made ahead, never drawn: age 1)
  c  key 1 (the spare-time rule) and no frame limiter in the harness (Present is short): none made ahead; same picture
  i  key 1 and a Present that waits (harness present-interval=4: four vertical blanks inside the call, as a frame
     limiter's sleep is): 4 made ahead, 3 used, no first use made a texture, same picture
  j  key 2 under the D3D12 debug layer with GPU-based validation and frame ends by latency marker (harness gpu-debug
     markers=1): 4 made ahead, no debug error
  d  case/ahead-written.ini, key 2: a section a command list assigns into (written_by_command_list) with its file in
     the history is not made ahead (1 made, 1 first use made a texture), same picture as with key 0
  e  as a, with ahead-e.dds holding 8 MB of nothing a texture loader can read until frame 20 (harness sync=20): the
     try at a present fails (1 failed, a, b and f made), the section is put back as it was, and the same file, a real
     texture by its first use, is made at first use (X = 1): the picture is that of b
  k  as a, with ahead-f.dds (the section nothing draws) not on disk: it is not tried (1 failed, 3 made) and the log
     has no "Failed to load custom" line, as there is none without this feature
  f  case/ahead-formats.ini, history = a .png and a .buf, key 2: none made ahead
  m  (v23.2) key 2 with dx12_resources_ahead_mb = 20, history a, b, f, e with e 4 MB (same colour): a and b made
     (16 MB), f (8 MB, never drawn) left by the limit (C = 1, L = 20), e (4 MB) behind it still made (16 + 4 = 20),
     so the limit skips a file and does not stop; no first use made a texture; the picture is that of b. Every other
     case runs with the default limit (8% of the card's budget): C = 0, and in a the limit L is 100 MB or more
Not covered offline (the check says so): a first use with other bind flags (no harness mod does that), a reload with the queue half done.
Prints "ahead: OK (...)" or "ahead: FAILED (<case>: why)", exits 0 or 1.
"""
import os
import re
import shutil
import struct
import subprocess
import sys
import zlib
from pathlib import Path

here = Path(__file__).resolve().parent
run = Path(sys.argv[1]).resolve()
ahead = run / 'Mods' / 'ahead'
ini_path = run / 'd3dx.ini'
history_path = run / 'd3dx_resource_prefetch.txt'
FRAMES = 500
LINE = re.compile(r"^Mod resources made ahead \(v23\.1\): (\d+) made \(([\d.]+) MB, ([\d.]+) ms in all, the longest ([\d.]+) ms\),"
                  r" (\d+) waiting, (\d+) dropped as too large, (\d+) used since, (\d+) made again for other flags, (\d+) failed;"
                  r" of the frames that made one (\d+) ended over 20 ms; first uses that still made a texture from a file:"
                  r" (\d+) \(([\d.]+) ms\); left to their first use by the video-memory limit of (\d+) MB \(v23\.2\): (\d+)$")
FIELDS = ('made', 'mb', 'ms', 'longest', 'waiting', 'dropped', 'used', 'again', 'failed', 'over20', 'on_use', 'on_use_ms',
          'cap_mb', 'capped')
AHEAD_ROW = 'creating mod resources ahead of their first use'
ON_USE_ROW = 'creating mod resources and views on use'


def fail(case, why):
    print('ahead: FAILED (%s: %s)' % (case, why))
    sys.exit(1)


def dds(color, height=1024):
    """2048 x height, R8G8B8A8, one mip: 8 MiB of one colour (4 MiB with height 512), with a DX10 header"""
    width = 2048
    header = b'DDS ' + struct.pack('<7I', 124, 0x1007, height, width, width * 4, 0, 1) + b'\0' * 44
    header += struct.pack('<8I', 32, 4, 0x30315844, 0, 0, 0, 0, 0)	# pixel format: fourcc "DX10"
    header += struct.pack('<5I', 0x1000, 0, 0, 0, 0)	# caps, caps2, caps3, caps4, reserved
    header += struct.pack('<5I', 28, 3, 0, 1, 0)	# DX10: R8G8B8A8_UNORM, 2D, no flags, one, no alpha mode
    assert len(header) == 148, len(header)
    return header + bytes(color) * (width * height)


def chunk(tag, data):
    return struct.pack('>I', len(data)) + tag + data + struct.pack('>I', zlib.crc32(tag + data))


def png(color):
    rows = (b'\0' + bytes(color) * 64) * 64
    return (b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', 64, 64, 8, 6, 0, 0, 0))
            + chunk(b'IDAT', zlib.compress(rows)) + chunk(b'IEND', b''))


FILES = {
    'ahead-a.dds': lambda: dds((255, 0, 0, 255)),
    'ahead-b.dds': lambda: dds((0, 255, 0, 255)),
    'ahead-c.dds': lambda: dds((255, 255, 0, 255)),
    'ahead-e.dds': lambda: dds((0, 0, 255, 255)),
    'ahead-f.dds': lambda: dds((255, 0, 255, 255)),
    'ahead-g.png': lambda: png((0, 255, 255, 255)),
    'ahead-h.buf': lambda: struct.pack('<12f', -0.65, 0.35, 0.5, -0.35, 0.35, 0.5, -0.65, 0.65, 0.5, -0.35, 0.65, 0.5),
}


def set_ini(settings):
    """settings: {(section, key): value}; a key in its section, commented out or not, is replaced in place"""
    lines = ini_path.read_bytes().decode('utf-8').split('\n')
    for (section, key), value in settings.items():
        current, done = None, False
        for i, line in enumerate(lines):
            text = line.strip()
            if text.startswith('['):
                current = text.strip('[]').lower()
            elif current == section.lower() and re.match(r'^;?\s*%s\s*=' % re.escape(key), text):
                lines[i] = '%s = %s' % (key, value) + ('\r' if line.endswith('\r') else '')
                done = True
                break
        if not done:
            sys.exit('ahead: FAILED (run/d3dx.ini has no %s.%s to set: run setup.sh again)' % (section, key))
    ini_path.write_bytes('\n'.join(lines).encode('utf-8'))


def prepare(ini, files, history, key, spike=False, cap_mb=0):
    shutil.rmtree(ahead, ignore_errors=True)
    ahead.mkdir(parents=True)
    shutil.copy(here / 'case' / ini, ahead / 'ahead.ini')
    for name in files:
        (ahead / name).write_bytes(FILES[name]())
    # a name = a file in run/Mods/ahead, a Path as it is
    history_path.write_bytes(''.join('0\t%s\n' % (ahead / name if isinstance(name, str) else name) for name in history).encode('utf-8'))
    for stale in ('dx12_report.txt', 'd3d11_log.txt', 'd3d11_spike_log.txt'):
        (run / stale).unlink(missing_ok=True)
    set_ini({('Rendering', 'dx12_resources_ahead'): key, ('Rendering', 'dx12_resources_ahead_mb'): cap_mb, ('Logging', 'log_level'): 'info',
             ('Logging', 'spike_log_threshold'): 2 if spike else 0, ('Logging', 'spike_log_light'): 1 if spike else 0})


def harness(case, bmp, sync_action=None, extra=()):
    command = [str(run / 'harness.exe'), 'frames=%d' % FRAMES, 'dump=' + bmp] + list(extra)
    if sync_action:
        command.append('sync=20')
    try:
        with subprocess.Popen(command, cwd=run, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.STDOUT) as process:
            if sync_action:
                for line in process.stdout:
                    if line.strip() == b'sync':
                        break
                else:
                    fail(case, 'the harness ended before frame 20')
                sync_action()
                process.stdin.write(b'\n')
                process.stdin.flush()
            out = process.communicate(timeout=240)[0]
            if process.returncode:
                fail(case, 'the harness exited %d: %s' % (process.returncode, out.decode(errors='replace')[-200:]))
            return out.decode(errors='replace')
    except subprocess.TimeoutExpired:
        fail(case, 'the harness ran over 240 s')


def report(capped_ok=False):
    """the last report line as a dict, None for no line"""
    last = None
    path = run / 'dx12_report.txt'
    if path.exists():
        for text in path.read_text(encoding='utf-8', errors='replace').splitlines():
            if text.startswith('Mod resources made ahead (v23.1): '):
                match = LINE.match(text)
                if not match:
                    fail('report', 'a line the check cannot read: ' + text)
                last = dict(zip(FIELDS, (float(v) if '.' in v else int(v) for v in match.groups())))
    # v23.2: with the default limit (8% of a real card's budget, hundreds of MB) no harness case may meet it
    if last is not None and last['capped'] and not capped_ok:
        fail('report', 'the video-memory limit left %d files to their first use with the default limit (%d MB)'
             % (last['capped'], last['cap_mb']))
    return last


def picture(bmp):
    data = (run / bmp).read_bytes()
    if len(data) < 1000:
        fail('picture', bmp + ' is empty')
    return data


def spike_rows():
    """names of the spike log's measurement rows (summaries and slow frames), the ahead row and on-use row counts"""
    path = run / 'd3d11_spike_log.txt'
    text = path.read_text(encoding='utf-8-sig', errors='replace') if path.exists() else ''
    return text.count(AHEAD_ROW), text.count(ON_USE_ROW), text


def h_reason(text, r):
    """Check h (rewritten 2026-12-17): the reason a key-2 run's texture attribution is wrong, None when right.

    The spike log's "on use" row is broad: CustomResource::Substantiate and CreateCompatibleView time every
    first-use creation under it, the inline Buffer sections and views of case/ahead.ini included. Proven by
    probe_attrib.py (kit gh-build-v23.3, probe-ci.txt / probe-local.txt, both DLLs, threshold 0.5): frame 40
    of the full-history run = x7 and 4 created with 0 texture files; ahead-e.dds really made at its first use
    = x8, 5 created, and a row naming ahead-e.dds. So a row there is no fault: whether frame 40 is written
    at all depends on the PC's load (2 ms threshold). The texture-specific signals are (1) the report's count
    of first uses that still made a texture from a file (ResourcesAheadNoteOnUse: file textures only, not
    speculative), which case n proves counts a really delayed texture, and (2) no on-use detail line names
    a .dds. And the made-ahead work must be under its own row."""
    if AHEAD_ROW not in text:
        return 'no "ahead" row in the spike log'
    if r is None or r['on_use']:
        return 'the report counts %s texture files made at their first use' % (None if r is None else r['on_use'])
    named = sorted({line.rsplit('\\', 1)[-1] for line in text.splitlines()
                    if ON_USE_ROW + ': ' in line and line.lower().rstrip().endswith('.dds')})
    if named:
        return 'texture files under the "on use" row: %s' % ', '.join(named)
    return None


def history_ages():
    ages = {}
    for text in history_path.read_text(encoding='utf-8', errors='replace').splitlines():
        age, _, path = text.partition('\t')
        if path:
            name = Path(path).name
            ages[name] = min(int(age), ages.get(name, 99))
    return ages


def same(case, bmp, base, why='the picture differs from that of the key 0 run (b)'):
    if picture(bmp) != picture(base):
        fail(case, why)


def main():
    if not (run / 'harness.exe').exists():
        sys.exit('ahead: FAILED (no run folder: run setup.sh first)')
    backup = ini_path.read_bytes()
    # The package's mod draws two textures from file from frame 0 (test.dds): its first uses would count in the line
    aside = run / 'mod-aside-for-ahead'
    shutil.rmtree(aside, ignore_errors=True)
    if (run / 'Mods' / 'mod').exists():
        shutil.move(str(run / 'Mods' / 'mod'), str(aside))
    saved_history = history_path.read_bytes() if history_path.exists() else None
    everything = ['ahead-a.dds', 'ahead-b.dds', 'ahead-e.dds', 'ahead-f.dds']
    parts = []
    try:
        # b: the loader's own work off
        prepare('ahead.ini', everything, everything, 0, spike=True)
        harness('b', 'ahead-b.bmp')
        r = report()
        ahead_rows, on_use_rows, _ = spike_rows()
        if r is not None:
            fail('b', 'key 0 wrote a report line: %s' % r)
        if ahead_rows or not on_use_rows:
            fail('b', 'spike log rows: %d "ahead", %d "on use" (wanted none and some)' % (ahead_rows, on_use_rows))
        parts.append('b key 0: none made ahead, no report line, first uses in the spike log')

        # a, g, h: everything in the history, key 2
        prepare('ahead.ini', everything, everything, 2, spike=True)
        harness('a', 'ahead-a.bmp')
        r = report()
        ahead_rows, on_use_rows, spike = spike_rows()
        log = (run / 'd3d11_log.txt').read_text(encoding='utf-8', errors='replace') if (run / 'd3d11_log.txt').exists() else ''
        if r is None:
            fail('a', 'no report line')
        if r['made'] != 4 or r['used'] != 3 or r['failed'] or r['dropped'] or r['again'] or r['on_use']:
            fail('a', 'wanted 4 made, 3 used, 0 failed / dropped / made again, 0 first uses that made a texture; the line says %s' % r)
        if 'Device mismatch' in log:
            fail('a', '"Device mismatch" in the log')
        same('a', 'ahead-a.bmp', 'ahead-b.bmp')
        if r['cap_mb'] < 100:
            fail('a', 'the default video-memory limit (8%% of the budget) is %d MB (wanted 100 or more)' % r['cap_mb'])
        parts.append('a key 2: %d made ahead (%.0f MB, %.1f ms), %d used, no first use made a texture, the picture is that of key 0;'
                     ' the default video-memory limit here %d MB' % (r['made'], r['mb'], r['ms'], r['used'], r['cap_mb']))
        why = h_reason(spike, r)
        if why:
            fail('h', why)
        parts.append('h attribution: the made-ahead work under "ahead" (%d rows), 0 texture files on use (report and'
                     ' spike log; %d broad "on use" rows = buffers and views, not judged)' % (ahead_rows, on_use_rows))

        # n (2026-12-17): the negative control of h with a REAL delayed texture: ahead-e.dds left out of the
        # history, so the loader makes it at its first use; h must reject this run
        prepare('ahead.ini', everything, ['ahead-a.dds', 'ahead-b.dds', 'ahead-f.dds'], 2, spike=True)
        harness('n', 'ahead-n.bmp')
        r = report()
        ahead_rows, on_use_rows, spike = spike_rows()
        if r is None or r['made'] != 3 or r['on_use'] != 1:
            fail('n', 'wanted 3 made, 1 first use that made a texture (e); the line says %s' % r)
        why = h_reason(spike, r)
        if not why:
            fail('n', 'check h accepted a run with a texture made at its first use')
        named = h_reason(spike, dict(r, on_use=0))	# the spike half alone (frame 40 is written only over 2 ms)
        same('n', 'ahead-n.bmp', 'ahead-b.bmp')
        parts.append('n h control, e delayed: 3 made, 1 made on use, h rejects it (%s; spike log alone: %s)'
                     % (why, named or 'frame 40 not written'))
        ages = history_ages()
        if ages.get('ahead-f.dds', 99) < 1 or not all(ages.get(n, 99) == 0 for n in ('ahead-a.dds', 'ahead-b.dds', 'ahead-e.dds')):
            fail('g', 'history ages after the run: %s (wanted a, b, e = 0 and f above 0)' % ages)
        parts.append('g history: drawn files age 0, the one made ahead and never drawn is not')

        # c: the spare-time rule, no limiter here
        prepare('ahead.ini', everything, everything, 1)
        harness('c', 'ahead-c.bmp')
        r = report()
        if r is not None and r['made']:
            fail('c', 'key 1 made %d ahead with no frame limiter (the spare-time rule)' % r['made'])
        same('c', 'ahead-c.bmp', 'ahead-b.bmp')
        parts.append('c key 1, no limiter: none made ahead')

        # i: the spare-time rule met: Present waits four vertical blanks
        prepare('ahead.ini', everything, everything, 1)
        harness('i', 'ahead-i.bmp', extra=['present-interval=4'])
        r = report()
        if r is None:
            fail('i', 'key 1 with a Present that waits: no report line (none made ahead)')
        if r['made'] != 4 or r['used'] != 3 or r['failed'] or r['dropped'] or r['again'] or r['on_use']:
            fail('i', 'wanted 4 made, 3 used, 0 failed / dropped / made again, 0 first uses that made a texture; the line says %s' % r)
        same('i', 'ahead-i.bmp', 'ahead-b.bmp')
        parts.append('i key 1, Present waits: %d made ahead (the longest %.1f ms), %d frames of them over 20 ms' % (r['made'], r['longest'], r['over20']))

        # j: the D3D12 debug layer (with GPU-based validation) and the frame ends by latency marker, as in the game
        prepare('ahead.ini', everything, everything, 2)
        out = harness('j', 'ahead-j.bmp', extra=['gpu-debug', 'markers=1'])
        r = report()
        errors = out.count('D3D12 debug error')
        if errors or r is None or r['made'] != 4 or r['used'] != 3 or r['on_use']:
            fail('j', 'debug layer + markers: %d debug errors, the line says %s' % (errors, r))
        parts.append('j debug layer + markers: 4 made ahead, 0 debug errors')

        # d: a section a command list assigns into
        written = ['ahead-a.dds', 'ahead-c.dds']
        prepare('ahead-written.ini', written, written, 0)
        harness('d0', 'ahead-d0.bmp')
        prepare('ahead-written.ini', written, written, 2)
        harness('d', 'ahead-d.bmp')
        r = report()
        if r is None:
            fail('d', 'no report line')
        if r['made'] != 1 or r['used'] != 1 or r['on_use'] != 1:
            fail('d', 'wanted 1 made (the control), 1 used, 1 first use that made a texture (the written one); the line says %s' % r)
        same('d', 'ahead-d.bmp', 'ahead-d0.bmp', 'the picture differs from that of the same mod with key 0')
        parts.append('d written by a command list: not made ahead (1 made of 2)')

        # e: a file no loader can read when the pump tries it, a real texture by its first use
        prepare('ahead.ini', everything, everything, 2)
        broken = ahead / 'ahead-e.dds'
        broken.write_bytes(b'not a texture ' * (len(FILES['ahead-e.dds']()) // 14))
        harness('e', 'ahead-e.bmp', sync_action=lambda: broken.write_bytes(FILES['ahead-e.dds']()))
        r = report()
        if r is None:
            fail('e', 'no report line')
        if r['failed'] != 1 or r['made'] != 3 or r['used'] != 2 or r['on_use'] != 1:
            fail('e', 'wanted 1 failed, 3 made, 2 used, 1 first use that made a texture (the one unreadable at the try); the line says %s' % r)
        same('e', 'ahead-e.bmp', 'ahead-b.bmp', 'the picture differs from that of key 0: the file readable at first use was not made')
        parts.append('e unreadable at the try: 1 failed, made at first use, the picture is that of key 0')

        # k: a file of the history that is not on disk, in a section nothing draws
        # (a file not there when the ini is parsed is looked for in the run folder: ResolveConfigFilePath falls
        # back to the loader's directory, so that is the path the section and the history's line have)
        (run / 'ahead-f.dds').unlink(missing_ok=True)
        prepare('ahead.ini', [n for n in everything if n != 'ahead-f.dds'],
                [run / 'ahead-f.dds' if n == 'ahead-f.dds' else n for n in everything], 2)
        harness('k', 'ahead-k.bmp')
        r = report()
        log = (run / 'd3d11_log.txt').read_text(encoding='utf-8', errors='replace') if (run / 'd3d11_log.txt').exists() else ''
        if r is None or r['failed'] != 1 or r['made'] != 3 or r['used'] != 3 or r['on_use']:
            fail('k', 'wanted 1 failed (not tried), 3 made, 3 used, 0 first uses that made a texture; the line says %s' % r)
        if 'Failed to load custom' in log:
            fail('k', 'a "Failed to load custom" warning for a file nothing draws')
        same('k', 'ahead-k.bmp', 'ahead-b.bmp')
        parts.append('k not on disk, never drawn: not tried, no warning')

        # f: other formats
        formats = ['ahead-g.png', 'ahead-h.buf']
        prepare('ahead-formats.ini', formats, formats, 2)
        harness('f', 'ahead-f.bmp')
        r = report()
        if r is not None and (r['made'] or r['failed'] or r['dropped']):
            fail('f', 'a .png and a .buf were tried: %s' % r)
        parts.append('f .png and .buf: none made ahead')

        # m (v23.2): the video-memory limit, set low by the key: 20 MB; f (8 MB, never drawn) does not fit after
        # a and b, e (4 MB) behind it does
        prepare('ahead.ini', everything, ['ahead-a.dds', 'ahead-b.dds', 'ahead-f.dds', 'ahead-e.dds'], 2, cap_mb=20)
        (ahead / 'ahead-e.dds').write_bytes(dds((0, 0, 255, 255), height=512))
        harness('m', 'ahead-m.bmp')
        r = report(capped_ok=True)
        if r is None or r['made'] != 3 or r['capped'] != 1 or r['cap_mb'] != 20 or r['mb'] > 20 or r['on_use'] or r['failed']:
            fail('m', 'wanted 3 made (20 MB), 1 left by the limit of 20 MB, 0 first uses that made a texture; the line says %s' % r)
        same('m', 'ahead-m.bmp', 'ahead-b.bmp')
        parts.append('m limit 20 MB: 3 made (a, b and the 4 MB e behind the capped f), 1 left to its first use, the picture is that of key 0')
    finally:
        if aside.exists():
            shutil.move(str(aside), str(run / 'Mods' / 'mod'))
        ini_path.write_bytes(backup)
        shutil.rmtree(ahead, ignore_errors=True)
        if saved_history is not None:
            history_path.write_bytes(saved_history)
        else:
            history_path.unlink(missing_ok=True)
    print('ahead: OK (' + '; '.join(parts) + '; not covered: a first use with other bind flags, a reload with the queue half done)')


main()
