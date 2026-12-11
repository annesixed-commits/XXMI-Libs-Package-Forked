# tricks_check.py <dx12_report.txt> trial|boost|bad|versus|versus-bad|both|none - for check.sh tricks (local, 2026-12-05,
# v16.5; versus and versus-bad 2026-12-06, v18.1).
# Reads the loader's "Tricks (v16.5)" lines of a harness run:
#   Tricks (v16.5): at present N: on: <names or none>; trial: <name or none> <ON|off|failed|->[ (switched in this
#   line)], K switches since the start; <notes>
# A line written before the first present's upkeep says "nothing switched yet" with nothing on: it is passed over
# where the mode says so.
#   trial  (dx12_trial = mmcss, dx12_trial_seconds = 4, a run of 14 s): two lines or more, the trial is "mmcss" in
#          each, "mmcss" is in the "on:" list exactly when the turn is ON, both turns are seen, none "failed", the last
#          line has 2 or more switches and a note that the thread joined or left its task
#   boost  (dx12_trial = boost, the same run): as trial, for "boost"; the note: "priority N -> M" or "priority back to N"
#   bad    (the same with a task that does not exist, 8 s): the last line's turn is "failed", nothing is on, its note
#          says that joining failed with an error number
#   both   (dx12_trick = mmcss, boost): a line or more after the first upkeep, each with mmcss on and boost NOT on, no
#          trial, mmcss's note 'joined the task "..."', boost's note "not with mmcss in play"
#   versus (dx12_trick = boost, dx12_trial = mmcss, the trial's run; v18.1, 2026-12-06): after the first upkeep (the
#          line of the first present, "nothing switched yet", is passed over as in "both") two lines or more, the trial
#          "mmcss" in each, none "failed", both turns seen, 2 or more switches; an ON turn has mmcss alone on, boost's
#          note "not with mmcss in play" and "priority back to 0" (boost WAS on and was put back) and, in one ON line at
#          least, mmcss's note that it joined at priority 0 (so boost was put back BEFORE it joined; the harness thread
#          is at normal priority with XH_CORE=-1); an off turn has BOOST alone on with its note "priority 0 -> 1" (so
#          leaving the task gave the normal priority back), and after an ON turn mmcss's note "left its task". v18.0 and
#          older held boost off for the whole trial: their off turns had nothing on, and this mode fails them
#   versus-bad (dx12_trick = boost, dx12_trial = mmcss with a task that does not exist, 8 s; v18.1): after the first
#          upkeep the last line's turn is "failed" with BOOST alone on (a failed mmcss no longer holds boost off; v18.0
#          held it off: nothing on), mmcss's note names the error, boost's note says "priority 0 -> 1"
#   none   no "Tricks" line
# Prints "OK: ..." or "FAILED: ..." (one line), exits 0 or 1.
import re, sys

L = re.compile(r"^Tricks \(v16\.5\): at present (\d+): on: (.*?); trial: (\S+) (ON|off|failed|-)( \(switched in this line\))?,"
               r" (\d+) switches since the start; (.*)$")


def fail(why):
    print('FAILED: ' + why)
    sys.exit(1)


mode = sys.argv[2]
rows, unread = [], 0
for text in open(sys.argv[1], encoding='utf-8', errors='replace'):
    text = text.rstrip('\r\n')
    if text.startswith('Tricks'):
        m = L.match(text)
        if not m:
            unread += 1
        else:
            rows.append((int(m.group(1)), [x.strip() for x in m.group(2).split(',')], m.group(3), m.group(4), bool(m.group(5)),
                         int(m.group(6)), m.group(7)))
if unread:
    fail('%d "Tricks" lines are not in the form this script knows' % unread)
if mode == 'none':
    if rows:
        fail('%d "Tricks" lines though no trick is named' % len(rows))
    print('OK: no line')
    sys.exit(0)
if not rows:
    fail('no "Tricks (v16.5)" line in the report')
if mode in ('trial', 'boost'):
    name = 'mmcss' if mode == 'trial' else 'boost'
    if len(rows) < 2:
        fail('%d line, two are needed (a run of 10 s or more)' % len(rows))
    turns = set()
    for present, on, trial, turn, switched, switches, notes in rows:
        if trial != name:
            fail('at present %d the trial is "%s"' % (present, trial))
        if turn == 'failed':
            fail('at present %d the trial failed: %s' % (present, notes))
        if (turn == 'ON') != (name in on):
            fail('at present %d the turn is %s but the "on:" list is %s (%s)' % (present, turn, on, notes))
        turns.add(turn)
    if turns != {'ON', 'off'}:
        fail('the lines show only the turn %s' % sorted(turns))
    if rows[-1][5] < 2:
        fail('only %d switches by the last line, expected 2 or more at 4 s a turn' % rows[-1][5])
    wanted = (r'mmcss: thread \d+ (joined the task "[^"]+", priority -?\d+ -> -?\d+|left its task)' if mode == 'trial'
              else r'boost: thread \d+: priority (-?\d+ -> -?\d+|back to -?\d+)')
    if not re.search(wanted, rows[-1][6]):
        fail('the note of the last line: %s' % rows[-1][6])
    print('OK: %d lines, %d switches, both turns seen; %s' % (len(rows), rows[-1][5], rows[-1][6]))
elif mode == 'versus':
    # With a trick named for good the loader writes a line at the first present, before the first upkeep ("nothing
    # switched yet", no trial named yet): passed over, as in "both"
    rows = [r for r in rows if r[6] != 'nothing switched yet']
    if len(rows) < 2:
        fail('%d line after the first upkeep, two are needed (a run of 10 s or more)' % len(rows))
    turns, joined_at_normal, seen_on = set(), False, False
    for present, on, trial, turn, switched, switches, notes in rows:
        if trial != 'mmcss':
            fail('at present %d the trial is "%s"' % (present, trial))
        if turn == 'failed':
            fail('at present %d the trial failed: %s' % (present, notes))
        if turn == 'ON':
            seen_on = True
            if on != ['mmcss'] or 'boost: not with mmcss in play' not in notes \
                    or not re.search(r'boost: thread \d+: priority back to 0(;|$)', notes):
                fail('at present %d the turn is ON but the "on:" list is %s, expected mmcss alone, boost held and put back'
                     ' to 0 (%s)' % (present, on, notes))
            if re.search(r'mmcss: thread \d+ joined the task "[^"]+", priority 0 -> -?\d+', notes):
                joined_at_normal = True
        else:
            if on != ['boost'] or not re.search(r'boost: thread \d+: priority 0 -> 1(;|$)', notes):
                fail('at present %d the turn is %s but the "on:" list is %s, expected boost alone, raised from 0 to 1 (%s)'
                     % (present, turn, on, notes))
            if seen_on and not re.search(r'mmcss: thread \d+ left its task(;|$)', notes):
                fail('at present %d, an off turn after an ON turn, mmcss did not leave its task: %s' % (present, notes))
        turns.add(turn)
    if turns != {'ON', 'off'}:
        fail('the lines show only the turn %s' % sorted(turns))
    if rows[-1][5] < 2:
        fail('only %d switches by the last line, expected 2 or more at 4 s a turn' % rows[-1][5])
    if not joined_at_normal:
        fail('no ON line says mmcss joined at priority 0 (boost put back first): %s' % rows[-1][6])
    print('OK: %d lines, %d switches, ON = mmcss alone, off = boost alone; %s' % (len(rows), rows[-1][5], rows[-1][6]))
elif mode == 'versus-bad':
    rows = [r for r in rows if r[6] != 'nothing switched yet']
    if not rows:
        fail('no line after the first upkeep')
    present, on, trial, turn, switched, switches, notes = rows[-1]
    if trial != 'mmcss' or turn != 'failed':
        fail('at present %d: trial %s %s, expected mmcss failed (%s)' % (present, trial, turn, notes))
    if on != ['boost']:
        fail('at present %d the "on:" list is %s, expected boost alone: a failed mmcss must not hold boost off (%s)'
             % (present, on, notes))
    if not re.search(r'mmcss: joining the task "[^"]+" failed, error \d+', notes) \
            or not re.search(r'boost: thread \d+: priority 0 -> 1(;|$)', notes):
        fail('the notes: %s' % notes)
    print('OK: %d lines after the first upkeep, the last: mmcss failed, boost on; %s' % (len(rows), notes))
elif mode == 'bad':
    present, on, trial, turn, switched, switches, notes = rows[-1]
    if trial != 'mmcss' or turn != 'failed':
        fail('at present %d: trial %s %s, expected mmcss failed (%s)' % (present, trial, turn, notes))
    if on != ['none']:
        fail('at present %d something is on: %s' % (present, on))
    if not re.search(r'mmcss: joining the task "[^"]+" failed, error \d+', notes):
        fail('the note: %s' % notes)
    print('OK: %d lines, the last: failed, nothing on; %s' % (len(rows), notes))
else:
    later = [r for r in rows if r[6] != 'nothing switched yet']
    if not later:
        fail('no line after the first upkeep (%d lines)' % len(rows))
    for present, on, trial, turn, switched, switches, notes in later:
        if trial != 'none' or turn != '-':
            fail('at present %d a trial is named: %s %s' % (present, trial, turn))
        if on != ['mmcss']:
            fail('at present %d the "on:" list is %s, expected mmcss alone; %s' % (present, on, notes))
    notes = later[-1][6]
    if not re.search(r'mmcss: thread \d+ joined the task "[^"]+", priority -?\d+ -> -?\d+', notes) \
            or 'boost: not with mmcss in play' not in notes:
        fail('the notes: %s' % notes)
    print('OK: %d lines after the first upkeep, on: mmcss; %s' % (len(later), notes))
