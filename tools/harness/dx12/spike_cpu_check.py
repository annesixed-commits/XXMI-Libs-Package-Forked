# spike_cpu_check.py <d3d11_spike_log.txt> pause|burn|other - for check.sh spike-cpu (local, 2026-12-05, v17.1).
# Reads the spike log of a harness run with spike_log_threshold = 25. A slow frame is
#   "[time] frame N: X ms (recent average Y ms)"
#   "  CPU: the render thread ran A ms of the frame's X ms, all threads of the process B ms (C cores)"
# and a summary (every 5 s) has "  CPU: ..." directly after its first line.
#   pause  the harness slept 300 ms in one frame: a frame of 300 ms or more has a CPU line in which the render thread
#          ran under 20% of the frame and the process under 50% (nothing else of the harness is busy then)
#   burn   the harness spun for 300 ms in one frame: such a frame has a CPU line with the render thread over 80%
#   other  the harness slept 300 ms in one frame while another of its threads spun: the render thread under 20% of the
#          frame and the process over 80% (the process's number is not the thread's)
# All three: the thread's number is never more than 1.1 times the frame's (in a slow frame or in the summaries' slow frames),
# the process's is at least what the thread ran (within 10%), and every summary has its CPU line (and at least one
# summary says what the render thread ran).
# Prints "OK: ..." or "FAILED: ..." (one line), exits 0 or 1.
import io, re, sys

HEAD = re.compile(r"^\[[\d:.]+\] frame (\d+): ([\d.]+)ms \(recent average")
SLOW = re.compile(r"^  CPU: the render thread ran ([\d.]+)ms of the frame's ([\d.]+)ms, all threads of the process ([\d.]+)ms \(([\d.]+) cores\)$")
SUMMARY = re.compile(r"^  CPU: the render thread ran ([\d.]+)ms a frame \((\d+)% of the time\), all threads of the process ([\d.]+) cores; "
                     r"in the (\d+) slow frames the render thread ran ([\d.]+)ms of their ([\d.]+)ms, the process ([\d.]+)ms$")


def fail(why):
    print('FAILED: ' + why)
    sys.exit(1)


mode = sys.argv[2]
if mode not in ('pause', 'burn', 'other'):
    fail('unknown mode %s' % mode)
try:
    lines = io.open(sys.argv[1], encoding='utf-8-sig', errors='replace').read().splitlines()
except OSError as e:
    fail('no spike log: %s' % e)

frames = []		# (frame number, ms, CPU match or None)
summaries = measured = 0
for i, l in enumerate(lines):
    m = HEAD.match(l)
    if m:
        nxt = SLOW.match(lines[i + 1]) if i + 1 < len(lines) else None
        frames.append((int(m.group(1)), float(m.group(2)), nxt))
    elif '] summary of ' in l:
        summaries += 1
        nxt = lines[i + 1] if i + 1 < len(lines) else ''
        if not nxt.startswith('  CPU: '):
            fail('a summary without its CPU line: "%s"' % l[:80])
        s = SUMMARY.match(nxt)
        if s:
            measured += 1
            if float(s.group(5)) > 1.1 * float(s.group(6)) + 0.01 or float(s.group(5)) > 1.1 * float(s.group(7)) + 0.01:
                fail('a summary says the render thread ran %sms of the slow frames\' %sms, the process %sms' % (s.group(5), s.group(6), s.group(7)))
        elif 'not known' not in nxt:
            fail('a summary CPU line that is none of the two forms: "%s"' % nxt[:100])
if not summaries:
    fail('no summary in the log (%d lines)' % len(lines))
if not measured:
    fail('no summary says what the render thread ran')
if not frames:
    fail('no slow frame in the log')

for no, ms, m in frames:
    if m is None:
        continue
    thread, frame, process = float(m.group(1)), float(m.group(2)), float(m.group(3))
    if abs(frame - ms) > 0.011:
        fail('frame %d: the head says %.2fms, its CPU line %.2fms' % (no, ms, frame))
    if thread > 1.1 * frame:
        fail('frame %d: the render thread ran %.2fms of a %.2fms frame' % (no, thread, frame))
    if process < 0.9 * thread:
        fail('frame %d: the process ran %.2fms, less than the render thread\'s %.2fms' % (no, process, thread))

long_frames = [f for f in frames if f[1] >= 300]
if not long_frames:
    fail('no slow frame of 300 ms or more (the slowest: %.1fms)' % max(f[1] for f in frames))
with_line = [f for f in long_frames if f[2]]
if not with_line:
    fail('%d slow frames of 300 ms or more, none with a CPU line' % len(long_frames))
shares = [(float(f[2].group(1)) / f[1], f) for f in with_line]
process_share = lambda s: float(s[1][2].group(3)) / s[1][1]
if mode == 'pause':
    good = [s for s in shares if s[0] < 0.2 and process_share(s) < 0.5]
elif mode == 'other':
    good = [s for s in shares if s[0] < 0.2 and process_share(s) > 0.8]
else:
    good = [s for s in shares if s[0] > 0.8]
if not good:
    fail('%s: no frame of 300 ms or more fits; the render thread ran %s of them, the process %s'
         % (mode, ', '.join('%.0f%%' % (100 * s[0]) for s in shares), ', '.join('%.0f%%' % (100 * process_share(s)) for s in shares)))
share, (no, ms, m) = max(good, key=lambda s: s[1][1])
print('OK: %s: frame %d of %.1fms, the render thread ran %.2fms (%.0f%%), the process %.2fms (%s cores); %d summaries, %d with the numbers, %d slow frames'
      % (mode, no, ms, float(m.group(1)), 100 * share, float(m.group(3)), m.group(4), summaries, measured, len(frames)))
