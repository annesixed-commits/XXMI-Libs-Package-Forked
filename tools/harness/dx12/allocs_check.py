# allocs_check.py <dx12_report.txt> <churn> <heaps> - for check.sh allocs (local, 2026-11-23, v13.4).
# Reads the loader's "Game allocations" lines of a harness run made with churn=<churn> heaps=<heaps>: that many
# buffers and heaps are made each frame and let go of BACK_BUFFERS frames later, all on the thread that presents.
# v17: since the dev's v2.0.0 (his d646e418) the buffers are PLACED resources in one default heap the harness makes
# once, at its first frame; up to v16.5 they were committed resources. So between two lines with p presents between
# them exactly churn * p placed resources and heaps * p heaps were made and as many destroyed, every one under 2 s
# old, and no committed one; and each "since the start" line is the sum of the lines up to it.
# Prints "OK: ..." or "FAILED: ..." (one line), exits 0 or 1.
import re, sys

A = re.compile(r"^Game allocations \(v13\.4\): at present (\d+), in ([\d.]+) s: heaps (\d+) made \(upload (\d+), default (\d+),"
               r" other (\d+); ([\d.]+) MB; ([\d.]+) ms in the calls, the longest ([\d.]+) ms; (\d+) on the present's thread\)"
               r" and (\d+) destroyed \((\d+) under 2 s old\); committed (\d+) \(upload (\d+), default (\d+), other (\d+);"
               r" buffers ([\d.]+) MB; ([\d.]+) ms, the longest ([\d.]+) ms; (\d+) on the present's thread\); placed (\d+)"
               r" \(.*?\); reserved (\d+); resources destroyed (\d+) \((\d+) under 2 s old\); made most: (.*)"
               r" \((\d+) of other shapes\)$")
B = re.compile(r"^Game allocations since the start \(v13\.4\): at present (\d+): heaps (\d+) made and (\d+) destroyed \((\d+)"
               r" under 2 s old\), committed (\d+), placed (\d+), reserved (\d+), resources destroyed (\d+) \((\d+) under 2 s"
               r" old\)$")


def fail(why):
    print('FAILED: ' + why)
    sys.exit(1)


churn, heaps = int(sys.argv[2]), int(sys.argv[3])
lines, totals, unread = [], [], 0
for text in open(sys.argv[1], encoding='utf-8', errors='replace'):
    text = text.rstrip('\r\n')
    if not text.startswith('Game allocations'):
        continue
    a, b = A.match(text), B.match(text)
    if a:
        g = a.groups()
        lines.append(dict(present=int(g[0]), heaps=int(g[2]), heaps_upload=int(g[3]), heaps_thread=int(g[9]),
                          heaps_gone=int(g[10]), heaps_young=int(g[11]), committed=int(g[12]), committed_default=int(g[14]),
                          committed_thread=int(g[19]), placed=int(g[20]), reserved=int(g[21]), gone=int(g[22]),
                          young=int(g[23]), most=g[24]))
    elif b:
        totals.append([int(x) for x in b.groups()])
    else:
        unread += 1
if unread:
    fail('%d "Game allocations" lines are not in the form this script knows' % unread)
if len(lines) < 2 or len(totals) != len(lines):
    fail('%d lines and %d "since the start" lines: two of each are needed (a run of 10 s or more)' % (len(lines), len(totals)))

sums = dict(heaps=0, heaps_gone=0, heaps_young=0, committed=0, placed=0, reserved=0, gone=0, young=0)
for i, line in enumerate(lines):
    for key in sums:
        sums[key] += line[key]
    t = totals[i]
    want = [line['present'], sums['heaps'], sums['heaps_gone'], sums['heaps_young'], sums['committed'], sums['placed'],
            sums['reserved'], sums['gone'], sums['young']]
    if t != want:
        fail('line %d: "since the start" says %s, the lines add up to %s' % (i + 1, t, want))
    if not i:
        continue    # the first line has what the harness makes before its first frame in it
    p = line['present'] - lines[i - 1]['present']
    where = 'line %d (%d presents)' % (i + 1, p)
    if line['heaps'] != heaps * p or line['heaps_upload'] != line['heaps'] or line['heaps_thread'] != line['heaps']:
        fail('%s: %d heaps made (%d upload, %d on the present\'s thread), expected %d of each'
             % (where, line['heaps'], line['heaps_upload'], line['heaps_thread'], heaps * p))
    # The first frames have nothing to let go of yet (BACK_BUFFERS = 3 of them at most): the second line may be
    # that much short of what was made, the later ones not
    slack = 3 if i == 1 else 0
    if not heaps * (p - slack) <= line['heaps_gone'] <= heaps * p or line['heaps_young'] != line['heaps_gone']:
        fail('%s: %d heaps destroyed, %d of them young, expected %d of each'
             % (where, line['heaps_gone'], line['heaps_young'], heaps * p))
    if line['placed'] != churn * p or line['committed']:
        fail('%s: %d placed and %d committed resources made, expected %d placed and no committed'
             % (where, line['placed'], line['committed'], churn * p))
    if not churn * (p - slack) <= line['gone'] <= churn * p or line['young'] != line['gone']:
        fail('%s: %d resources destroyed, %d of them young, expected %d of each' % (where, line['gone'], line['young'], churn * p))
    if line['reserved']:
        fail('%s: %d reserved resources, the harness makes none' % (where, line['reserved']))
    if heaps and not re.search(r'\d+ x heap upload (65536|131072) B flags 0xc0', line['most']):
        fail('%s: the heaps are not among "made most": %s' % (where, line['most']))
    if churn and not re.search(r'\d+ x placed[a-z -]* buffer \d+ B', line['most']):
        fail('%s: the buffers are not among "made most": %s' % (where, line['most']))
last = lines[-1]
print('OK: %d lines; in each %d heaps and %d placed buffers a present made and destroyed, all young; since the start'
      ' %d heaps and %d placed (%s)' % (len(lines), heaps, churn, sums['heaps'], sums['placed'], last['most']))
