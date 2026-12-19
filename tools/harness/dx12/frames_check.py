# frames_check.py <dx12_report.txt> fast|slow - for check.sh frames (local, 2026-12-05, v16.3).
# Reads the loader's "Frame times (v16.3)" lines of a harness run:
#   Frame times (v16.3): at present N, in S s: F frames, over 20 ms A, over 25 ms B, over 33.4 ms C, over 50 ms D,
#   over 100 ms E, the longest L ms; the frames over 25 ms took T ms in all, and in them the game spent H ms making
#   heaps and resources and P ms making pipelines (any thread) and Q ms in Present; pipelines made M (X ms, the
#   longest Y ms)
# Both modes: at least two lines; each line's counts in order (F >= A >= B >= C >= D >= E), the longest frame not
# under the highest limit that has a count, T at least 25 ms a frame over 25 ms and not above the line's seconds (plus
# one frame), Q not above T (one Present a frame, inside it); the frames of all lines = the last line's present - 1 (the first frame end has no
# frame before it); at least one pipeline made in the run.
#   fast  under 1 frame in 10 over 20 ms, counted from the second line on (the first holds the start-up)
#   slow  over 8 frames in 10 over 20 ms from the second line on, and H above 0 in those lines
# Prints "OK: ..." or "FAILED: ..." (one line), exits 0 or 1.
import re, sys

L = re.compile(r"^Frame times \(v16\.3\): at present (\d+), in ([\d.]+) s: (\d+) frames, over 20 ms (\d+), over 25 ms (\d+),"
               r" over 33\.4 ms (\d+), over 50 ms (\d+), over 100 ms (\d+), the longest ([\d.]+) ms; the frames over 25 ms took"
               r" ([\d.]+) ms in all, and in them the game spent ([\d.]+) ms making heaps and resources and ([\d.]+) ms making"
               r" pipelines \(any thread\) and ([\d.]+) ms in Present; pipelines made (\d+) \(([\d.]+) ms, the longest ([\d.]+) ms\)$")
LIMITS = (20, 25, 33.4, 50, 100)


def fail(why):
    print('FAILED: ' + why)
    sys.exit(1)


mode = sys.argv[2]
rows, unread = [], 0
for text in open(sys.argv[1], encoding='utf-8', errors='replace'):
    text = text.rstrip('\r\n')
    if text.startswith('Frame times'):
        m = L.match(text)
        if not m:
            unread += 1
        else:
            g = m.groups()
            rows.append((int(g[0]), float(g[1]), [int(x) for x in g[2:8]], float(g[8]), float(g[9]), float(g[10]),
                         float(g[11]), float(g[12]), int(g[13]), float(g[14]), float(g[15])))
if unread:
    fail('%d "Frame times" lines are not in the form this script knows' % unread)
if len(rows) < 2:
    fail('%d "Frame times" lines: two are needed (a run of 10 s or more)' % len(rows))
frames_all = pipelines = 0
late_frames = late_over20 = 0
late_heaps_ms = 0.0
for i, (present, secs, counts, longest, took, heaps_ms, pipes_ms, present_ms, made, made_ms, made_worst) in enumerate(rows):
    frames_all += counts[0]
    pipelines += made
    if any(counts[k] < counts[k + 1] for k in range(5)):
        fail('at present %d: the counts are not in order: %s' % (present, counts))
    for k in range(5, 0, -1):
        if counts[k] and longest <= LIMITS[k - 1] - 0.05:
            fail('at present %d: %d frames over %s ms but the longest is %.1f ms' % (present, counts[k], LIMITS[k - 1], longest))
    if took < counts[2] * 25 - 0.5 or took > secs * 1000 + longest + 100:
        fail('at present %d: the %d frames over 25 ms took %.1f ms in all, in a line of %.1f s' % (present, counts[2], took, secs))
    if not counts[2] and (took or heaps_ms or pipes_ms or present_ms):
        fail('at present %d: no frame over 25 ms, but %.1f / %.1f / %.1f / %.1f ms counted for them'
             % (present, took, heaps_ms, pipes_ms, present_ms))
    if present_ms > took + 0.2:
        fail('at present %d: %.1f ms in Present in the frames over 25 ms, which took %.1f ms in all' % (present, present_ms, took))
    if i:
        late_frames += counts[0]
        late_over20 += counts[1]
        late_heaps_ms += heaps_ms
if frames_all != rows[-1][0] - 1:
    fail('the lines hold %d frames, the last line is at present %d: expected %d' % (frames_all, rows[-1][0], rows[-1][0] - 1))
if not pipelines:
    fail('no pipeline counted in the run (the harness makes its own at the start)')
if not late_frames:
    fail('no frame after the first line')
share = late_over20 / late_frames
if mode == 'fast' and share >= 0.1:
    fail('%d of %d frames over 20 ms after the first line (%.0f%%), expected under 1 in 10' % (late_over20, late_frames, 100 * share))
if mode == 'slow':
    if share <= 0.8:
        fail('only %d of %d frames over 20 ms after the first line (%.0f%%), expected over 8 in 10' % (late_over20, late_frames, 100 * share))
    if late_heaps_ms <= 0:
        fail('the frames over 25 ms hold no time of the game making heaps, though it makes one a frame')
print('OK: %d lines, %d frames, after the first line %d of %d over 20 ms (%.0f%%), the longest %.1f ms, %.0f ms of heap and'
      ' resource making in the frames over 25 ms, %d pipelines made in the run'
      % (len(rows), frames_all, late_over20, late_frames, 100 * share, max(r[3] for r in rows), late_heaps_ms, pipelines))
