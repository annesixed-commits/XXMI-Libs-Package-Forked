# pool_check.py <dx12_report.txt> <pages> on|off - for check.sh pool (local, 2026-11-23, v13.6).
# Reads the loader's "Game allocations" and "Game heap pool" lines of a harness run made with pages=<pages>: that
# many upload heaps a frame, made as the game's allocator makes them (4 MB, CREATE_NOT_ZEROED, a placed buffer in
# each) and let go 12 frames later. The pool line reads:
#   Game heap pool (v13.6): at present N: K upload heaps followed (M MB), U of them unused (UM MB); since the last
#   line handed back H times and T taken up, the youngest buffer destroyed in one was Y ms old; since the start
#   handed back H2 times, T2 taken up, L let go, the youngest buffer Y2 ms old
# (Y and Y2 are -1 for none).
#   on   (the default, dx12_pool_upload_heaps = 1): the first two lines are warm-up (pages are held 12 frames and
#        rest 6 more). In every line after them the heaps really made plus the times a kept heap was handed back
#        must be exactly pages a present, nearly all of it handed back (at least 9 in 10), at most pages * 8 heaps
#        made anew, and at most pages * 28 heaps followed in all
#   off  (dx12_pool_upload_heaps = 0): every one is made anew, exactly pages a present, and the pool has no line
#   zeroed, zeroed-off (v16.1, for check.sh pool-zero, harness runs with pages-zeroed: heaps made with flags 0, zeroed
#        kind only): reads the LAST "Game heap pool zeroing (v16.1)" line (pages is not used). zeroed (pool on): since
#        the start zeroed > 0, handed back zeroed > 0, zeroings failed == 0, and the v13.6 line's "handed back"
#        since the start equals handed back zeroed; no ratio is asked (one zeroing job at a time cannot keep up with a
#        heap asked every frame of about a millisecond). zeroed-steady: the same, and at least 8 in 10 of the
#        requests (handed back zeroed + asked while none was clean, since the start) were served by a hand-back:
#        for a run that asks one heap a frame. zeroed-off: the line must be absent
#        v16.2: the three modes read the LAST "Game heap pool made ahead (v16.2)" line as well: pool on, at least
#        one heap made ahead since the start (the first heap the run makes itself orders some) and
#        none that could not be made; pool off, no such line
# Prints "OK: ..." or "FAILED: ..." (one line), exits 0 or 1.
import re, sys

A = re.compile(r"^Game allocations \(v13\.4\): at present (\d+), in ([\d.]+) s: heaps (\d+) made \(upload (\d+),")
P = re.compile(r"^Game heap pool \(v13\.6\): at present (\d+): (\d+) upload heaps followed \((\d+) MB\), (\d+) of them unused \((\d+) MB\);"
               r" since the last line handed back (\d+) times and (\d+) taken up, the youngest buffer destroyed in one was (-?\d+) ms old;"
               r" since the start handed back (\d+) times, (\d+) taken up, (\d+) let go, the youngest buffer (-?\d+) ms old$")
# v16.1: the line for the heaps made without CREATE_NOT_ZEROED (printed whenever a since-the-last-line count is not 0)
Z = re.compile(r"^Game heap pool zeroing \(v16\.1\): at present (\d+): since the last line (\d+) heaps zeroed \(([\d.]+) MB;"
               r" setup ([\d.]+) ms, memset ([\d.]+) ms, the longest job ([\d.]+) ms\), (\d+) handed back zeroed,"
               r" (\d+) asked while none was clean \((\d+) resting, (\d+) waiting for or in a zeroing, (\d+) none kept\);"
               r" since the start (\d+) zeroed \(([\d.]+) MB\), (\d+) handed back zeroed, (\d+) asked while none was clean,"
               r" (\d+) zeroings failed$")


# v16.2: the heaps the pool made ahead (printed when one was made or could not be made since the last line)
M = re.compile(r"^Game heap pool made ahead \(v16\.2\): at present (\d+): since the last line (\d+) heaps made ahead \(([\d.]+) MB;"
               r" CreateHeap ([\d.]+) ms, the longest ([\d.]+) ms\); since the start (\d+) made ahead \(([\d.]+) MB\),"
               r" (\d+) could not be made$")


def fail(why):
    print('FAILED: ' + why)
    sys.exit(1)


pages, mode = int(sys.argv[2]), sys.argv[3]
if mode in ('zeroed', 'zeroed-steady', 'zeroed-off'):
    # v16.1: only the lines of the zeroing and the v13.6 pool line are read here
    zlast, zlines, pool_handed, unread = None, 0, None, 0
    mlast, mlines = None, 0
    for text in open(sys.argv[1], encoding='utf-8', errors='replace'):
        text = text.rstrip('\r\n')
        if text.startswith('Game heap pool zeroing'):
            zlines += 1
            z = Z.match(text)
            if not z:
                unread += 1
            else:
                zlast = z.groups()
        elif text.startswith('Game heap pool made ahead'):
            mlines += 1
            m = M.match(text)
            if not m:
                unread += 1
            else:
                mlast = m.groups()
        elif text.startswith('Game heap pool ('):
            p = P.match(text)
            if p:
                pool_handed = int(p.group(9))
    if unread:
        fail('%d "Game heap pool zeroing" / "made ahead" lines are not in the form this script knows' % unread)
    if mode == 'zeroed-off':
        if zlines:
            fail('pool off: %d "Game heap pool zeroing" lines, there must be none' % zlines)
        if mlines:
            fail('pool off: %d "Game heap pool made ahead" lines, there must be none' % mlines)
        print('OK: pool off: no zeroing line, no made ahead line')
        sys.exit(0)
    if not zlast:
        fail('no "Game heap pool zeroing" line in the report (the run was too short for one, or the pool does not follow the heaps)')
    zeroed, zeroed_mb, handed, asked, failed = int(zlast[11]), float(zlast[12]), int(zlast[13]), int(zlast[14]), int(zlast[15])
    resting, waiting, nonekept = int(zlast[8]), int(zlast[9]), int(zlast[10])
    if handed > zeroed:
        fail('at present %s: %d handed back zeroed but only %d heaps zeroed (a clean heap is handed back once per zeroing)'
             % (zlast[0], handed, zeroed))
    if zeroed <= 0:
        fail('at present %s: no heap zeroed since the start' % zlast[0])
    if handed <= 0:
        fail('at present %s: %d heaps zeroed but none handed back zeroed' % (zlast[0], zeroed))
    if failed:
        fail('at present %s: %d zeroings failed' % (zlast[0], failed))
    # zeroed-steady (a run that asks no faster than one job a present cleans): most requests are served
    if mode == 'zeroed-steady' and handed < 0.8 * (handed + asked):
        fail('at present %s: only %d of %d requests served by a hand-back (%d asked while none was clean), under 8 in 10'
             % (zlast[0], handed, handed + asked, asked))
    if pool_handed is None or pool_handed != handed:
        fail('at present %s: %d handed back zeroed, but the "Game heap pool" line says %s handed back since the start'
             % (zlast[0], handed, pool_handed))
    # v16.2: heaps made ahead
    if not mlast:
        fail('no "Game heap pool made ahead (v16.2)" line: a request that found no clean heap ordered none')
    ahead, ahead_mb, ahead_failed = int(mlast[5]), float(mlast[6]), int(mlast[7])
    if ahead <= 0:
        fail('at present %s: no heap made ahead since the start' % mlast[0])
    if ahead_failed:
        fail('at present %s: %d heaps could not be made ahead' % (mlast[0], ahead_failed))
    # the three parts of "asked" are counted since the last line only: their sum is shown, not compared with the total
    print('OK: %d heaps zeroed (%.1f MB), %d handed back zeroed, %d asked while none was clean (last line: %d = %d resting'
          ' + %d waiting for or in a zeroing + %d none kept), jobs: setup %s ms, memset %s ms, longest %s ms (last line);'
          ' %d made ahead (%.1f MB)'
          % (zeroed, zeroed_mb, handed, asked, resting + waiting + nonekept, resting, waiting, nonekept,
             zlast[3], zlast[4], zlast[5], ahead, ahead_mb))
    sys.exit(0)
made, pool, unread = {}, {}, 0
order = []
for text in open(sys.argv[1], encoding='utf-8', errors='replace'):
    text = text.rstrip('\r\n')
    a = A.match(text)
    if a:
        made[int(a.group(1))] = (int(a.group(3)), int(a.group(4)))
        order.append(int(a.group(1)))
        continue
    if text.startswith('Game heap pool ('):
        p = P.match(text)
        if not p:
            unread += 1
            continue
        pool[int(p.group(1))] = [int(x) for x in p.groups()[1:]]
if unread:
    fail('%d "Game heap pool" lines are not in the form this script knows' % unread)
if len(order) < 2:
    fail('%d "Game allocations" lines: two are needed (a run of 10 s or more)' % len(order))

handed_all = taken_all = 0
for i, present in enumerate(order):
    heaps, upload = made[present]
    line = pool.get(present)
    if mode == 'off':
        if line and (line[4] or line[7]):
            fail('at present %d the pool handed heaps back (%d) though it is off' % (present, line[4]))
        if i and (heaps != pages * (present - order[i - 1]) or upload != heaps):
            fail('at present %d: %d heaps made (%d upload) in %d presents, expected %d'
                 % (present, heaps, upload, present - order[i - 1], pages * (present - order[i - 1])))
        continue
    if not line:
        # The first line can come before anything is followed: the loader takes heaps up only once presents come
        # (and the harness starts its pages with the second frame)
        # v17: "no UPLOAD heap" (was: no heap). Since the dev's v2.0.0 the harness makes one default heap of its
        # own before its first frame (his d646e418: the heap its churn buffers are placed in), and the pool
        # follows upload heaps only.
        if not i and not upload:
            continue
        fail('no "Game heap pool" line at present %d' % present)
    kept, megabytes, unused, unused_mb, handed, taken, young, handed_total, taken_total, let_go, young_total = line
    handed_all += handed
    taken_all += taken
    if (handed_total, taken_total) != (handed_all, taken_all):
        fail('at present %d: since the start %d handed back and %d taken up, the lines add up to %d and %d'
             % (present, handed_total, taken_total, handed_all, taken_all))
    if taken != upload:     # v17: the upload heaps (see above)
        fail('at present %d: %d upload heaps made but %d taken up by the pool' % (present, upload, taken))
    if i < 2:
        continue
    presents = present - order[i - 1]
    if upload + handed != pages * presents:
        fail('at present %d: %d heaps made + %d handed back in %d presents, expected %d in all'
             % (present, upload, handed, presents, pages * presents))
    if handed < pages * presents * 9 // 10:
        fail('at present %d: only %d handed back in %d presents, expected at least %d'
             % (present, handed, presents, pages * presents * 9 // 10))
    if upload > pages * 8:
        fail('at present %d: %d heaps were made anew in a line of %d presents: the pool hands too few back'
             % (present, upload, presents))
    if kept > pages * 28 or megabytes != kept * 4:
        fail('at present %d: %d heaps kept (%d MB), expected at most %d of 4 MB' % (present, kept, megabytes, pages * 28))
if mode == 'off':
    print('OK: pool off: every heap made anew, %d a present' % pages)
else:
    last = pool[order[-1]]
    print('OK: pool on: %d times a kept heap handed back, %d heaps made in all (%d kept at the end, %d MB), youngest buffer %d ms old'
          % (last[7], last[8], last[0], last[1], last[10]))
