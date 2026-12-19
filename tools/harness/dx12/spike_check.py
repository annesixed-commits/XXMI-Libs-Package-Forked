# spike_check.py <d3d11_spike_log.txt> light|full - for check.sh spike-light (local, 2026-12-05, v16.4).
# Reads the spike log of a harness run. A summary (every 5 s) lists, for each measurement that ran,
#   "  <ms> (x<count a frame>) <ms> (x<count a frame>)  <name>"   (render thread, other threads)
# and a slow frame its parts and then the remainder, "outside ...".
#   light  the head says "Light (spike_log_light = 1)"; at least one summary; no measurement of any summary runs more
#          than 20 times a frame on either side; "the original Present call" is there at 0.9-1.1 a frame; no
#          "Per frame:" counts line; every slow frame's remainder reads "outside the measured parts", and so does
#          the summaries' remainder line; no wait is timed and no GPU line is written (v17: the dev's v2.0.0 times
#          both, and light must not)
#   full   at least one summary; a measurement that runs more than 20 times a frame is there; no "Light" in the head;
#          a slow frame's remainder and the summaries' read "outside 3DMigoto"; a GPU line is there (so that its
#          absence in the light run is the switch's doing)
# Prints "OK: ..." or "FAILED: ..." (one line), exits 0 or 1.
import io, re, sys

ROW = re.compile(r"^\s+([\d.]+)ms \(x([\d.]+)\s*\)\s+([\d.]+)ms \(x([\d.]+)\s*\)\s+(.+)$")


def fail(why):
    print('FAILED: ' + why)
    sys.exit(1)


mode = sys.argv[2]
try:
    lines = io.open(sys.argv[1], encoding='utf-8-sig', errors='replace').read().splitlines()
except OSError as e:
    fail('no spike log: %s' % e)
head_light = any(l.startswith('Light (spike_log_light = 1)') for l in lines[:30])
summaries = sum(1 for l in lines if '] summary of ' in l)
rows = [ROW.match(l) for l in lines]
rows = [(float(m.group(2)), float(m.group(4)), m.group(5).strip()) for m in rows if m]
per_frame = sum(1 for l in lines if l.startswith('  Per frame: '))
# v17: by the whole wording of each line. Up to v16.5 the first count took any line with "outside the measured parts"
# but three named starts, and the head's own 'inside "outside the measured parts" (hashing ...' was none of them: the
# count was never 0 in a light log.
outside_measured = sum(1 for l in lines if 'outside the measured parts (game, driver, 3DMigoto per draw)' in l)
outside_3dm = sum(1 for l in lines if 'outside 3DMigoto (game, driver)' in l)
summary_measured = sum(1 for l in lines if 'outside the measured parts on the render thread (game, driver, 3DMigoto per draw)' in l)
summary_3dm = sum(1 for l in lines if 'outside 3DMigoto on the render thread (game, driver)' in l)
gpu_lines = sum(1 for l in lines if 'GPU per ' in l or '] GPU of frame ' in l)
if not summaries:
    fail('no summary in the log (%d lines)' % len(lines))
if not rows:
    fail('no measurement row in the log')
busiest = max(rows, key=lambda r: max(r[0], r[1]))
present = [r for r in rows if r[2].startswith('the original Present call')]
if mode == 'light':
    if not head_light:
        fail('the head of the log does not say Light')
    if max(busiest[0], busiest[1]) > 20:
        fail('"%s" runs %.1f / %.1f times a frame: a per-draw measurement is still on' % (busiest[2], busiest[0], busiest[1]))
    if not present or not all(0.9 <= r[0] <= 1.1 for r in present):
        fail('the Present call is not in the summaries once a frame: %s' % [r[0] for r in present][:4])
    if per_frame:
        fail('%d "Per frame:" count lines, there must be none' % per_frame)
    if outside_3dm or not outside_measured:
        fail('the remainder of a slow frame: %d "outside the measured parts", %d "outside 3DMigoto"' % (outside_measured, outside_3dm))
    if summary_3dm or not summary_measured:
        fail('the remainder line of the summaries: %d "outside the measured parts", %d "outside 3DMigoto"' % (summary_measured, summary_3dm))
    waits = sorted(set(r[2] for r in rows if r[2].startswith(('waiting for a D3D12 fence of the game',
                   "waiting on a swap chain's frame latency object", 'other waits on the render thread'))))
    if waits or gpu_lines:
        fail('the dev\'s wait or GPU timing ran in the light log: %d GPU lines, waits %s' % (gpu_lines, waits))
    names = sorted(set(r[2] for r in rows))
    print('OK: %d summaries, %d kinds of measurement, the busiest "%s" at %.1f a frame, %d slow frames with their remainder'
          % (summaries, len(names), busiest[2], max(busiest[0], busiest[1]), outside_measured))
else:
    if head_light:
        fail('the head of the log says Light in the full run')
    if max(busiest[0], busiest[1]) <= 20:
        fail('no measurement runs more than 20 times a frame in the full run (the busiest: "%s" at %.1f): the light test proves nothing'
             % (busiest[2], max(busiest[0], busiest[1])))
    if outside_measured or not outside_3dm:
        fail('the remainder of a slow frame: %d "outside 3DMigoto", %d "outside the measured parts"' % (outside_3dm, outside_measured))
    if summary_measured or not summary_3dm:
        fail('the remainder line of the summaries: %d "outside 3DMigoto", %d "outside the measured parts"' % (summary_3dm, summary_measured))
    if not gpu_lines:
        fail('no GPU line in the full log: the dev\'s GPU timing did not run, so the light run proves nothing about it')
    print('OK: %d summaries, the busiest "%s" at %.1f a frame' % (summaries, busiest[2], max(busiest[0], busiest[1])))
