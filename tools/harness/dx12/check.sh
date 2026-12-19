#!/bin/bash
# check.sh [test] [outputs] [game-targets] [decay] [refetch] [draw-batch] [fold] [move] [lowmip] [srv-type] [filter] [present] [shape-keys] [wic-cache] [rename] [rename-uav] [ref]
# Checks the D3D12 shim in the run folder setup.sh makes (default: test decay refetch draw-batch fold
# move lowmip srv-type filter present shape-keys wic-cache rename rename-uav).
# Exits with 1 when one fails.
#   test   matching by hash (case/test.ini): which watched meshes are hidden
#   reshade  test with ReShade injected before the DLL, hooking the same exports
#          of dxgi.dll and d3d12.dll, and with ReShade as the dxgi.dll the
#          harness imports; RESHADE_DLL names a ReShade64.dll
#   outputs  isolated draw failures and depth-sorted MRT captures (requires Graphics Tools)
#   decay  test with the meshes' buffers left to D3D12's state decay (harness.cpp
#          decay): the same meshes hidden, and every index reach worked out
#   refetch  a vb0 override rebinds vb1, and the next check must see it
#   draw-batch  two calls with different branches and index ranges draw the original mesh
#   fold   conditions on targets in a list of a game's draw: which meshes each
#          form leaves hidden
#   move   hashes carried along GPU copies, frame by frame (harness.cpp, move),
#          also with every upload hash deferred (dx12_defer_upload_hash = 2)
#   lowmip a copy of a texture without its top mip level, with
#          track_texture_updates = 1 and match_lower_mip_textures off and on,
#          also with every upload hash deferred
#   filter texture dHash matching, frame analysis and restoration on game draws
#   shape-keys  reuse independent buffer transforms and preserve dynamic parameter reads
#   wic-cache   texture replacement, pixel recovery and shared disk budget
#   present  with 1 and 5 presents frame generation would add (harness.cpp
#          generated=N), [Present] is left out of them, or with bb run again
#          leaving the variables and ini params as the frame did, also a
#          variable written in a custom shader section of [Present]; with two
#          draws a frame (draw-from) every present is still a frame
#   present-gbv  the mod of present without and with bb, run with GPU-based
#          validation (harness.cpp gpu-debug): no debug layer errors, so no
#          resource of ours is used in a state other than the one D3D12 has it
#          in; needs the debug layer (Graphics Tools)
#   present-fg, present-fg-bb, present-fg-var  the pictures of present
#          without bb, with bb, and of the custom shader section's variable,
#          with 1 and 5 generated presents made from a thread of their own,
#          with the scene on a second direct queue, with Reflex PRESENT_START
#          markers, or interleaved with the next frame's draws together with
#          markers (harness.cpp generated_thread, queue2, markers, interleave),
#          are those of no generated presents. Interleaved presents without
#          markers are left out: half a frame's draws before each present
#          cannot be told from a game at twice the frame rate.
#   blend-stream  a custom shader's blend state on game pipelines made from
#          pipeline state streams (harness.cpp stream) gives the picture it
#          gives on pipelines made from descriptions
#   game-targets  copy a bound target, dispatch a tint and composite it
#          before the game draws with its original pipeline
#   bb-scope  a copy of bb in the command list of a game's draw (case/bb-scope.ini)
#          records no barrier the D3D12 debug layer reports; needs the debug
#          layer (Graphics Tools)
#   side   a mod's per-draw copy on lists of a second direct queue whose
#          earlier wait is for a fence only the CPU signals (harness.cpp side)
#          gives the picture it gives on the swap chain's queue
#   rename  the mod's vertex buffer copied whole from a constant buffer at
#          every draw, which a game list still uses from the draw before: the
#          picture has to be that of the mod without the copies, with renames
#   rename-uav  a compute shader writes a texture a game list still reads:
#          the new backing resource must give the same picture as a write
#          without the game list holding the previous resource
#   ref    the pictures of test and of the mod in case/Mods against those of
#          the ref folder (setup.sh ref <older d3d11.dll>)
#          (local, v11.16: also those of mod-tablecbv and mod-tablecbv-side)
#   secondmip  a texture whose second mip comes before its top mip (harness.cpp,
#          secondmip, v11.14): a section for the texture of half the size
#          whose top mip that is (a mod's ...1024 section) matches until the
#          top mip comes, and with one for the top mip's hash too, all along;
#          with dx12_defer_upload_hash 2 and 1
#   tablecbv  a CBV the game creates in every draw's table (harness.cpp,
#          table_cbv, v11.16): the tables the shim copies for a mod have it
#          made from the shim's records, as it is not in the shim's mirror
#   late   test with late=100 (harness.cpp, late_every): pipelines made again in
#          play with pixel shaders of new hashes, all linked to a [ShaderRegex]
#          with handling = skip: every watched mesh ends hidden
#   root-uav  game UAV ranges in root signatures 1.1/1.2, including table gaps
#   srv-type  a declared pixel SRV passes the override condition in DXIL and DXBC with or without RDEF
#   dxil-iniparams  a DXIL patch reads a 1D IniParams texture on a game draw
#   dxil-cache  reuse, invalidate and repair cached DXIL patches across runs
#   dxil-iniparams-no-srv  the same patch on a shader without any SRV declarations
#   dxil-typed-srvs  a DXIL patch reads typed float and uint buffers and a 2D texture array
#   dxil-legacy-atlas  a legacy material patch works on native DXIL, also with different added registers
#   dxil-material  DXIL and DXBC sampler matches, unique and ambiguous material slots
#   dxil-legacy-cutout  a legacy mask discards only with the matching IniParams value and a bound texture
#   ahead  (local change 2026-12-14, v23.1) dx12_resources_ahead: the mods' .dds textures of the prefetch history made
#          before their first draw; cases a-h of ahead_check.py (counts of the report line, no device mismatch, the
#          picture of key 0, no texture file made on use (h, with its delayed-texture control n since 2026-12-17), the
#          history file, the spare-time rule, a section a command list
#          writes, a file missing at the try, other formats); not in the default list
#   dxil-uav-blocked  an ordinary build must refuse a writable DXIL UAV patch
#   dxil-uav-replace-blocked  also refuse a UAV injected only by replacement text
#   dxil-direct-heap-blocked  refuse quoted direct descriptor-heap handles
#   dxil-sampler  add a sampler to a game DXIL shader
#   dxil-texture-sampler  add a 2D SRV and sampler to a game DXIL shader
#   dxil-texture-table  the same with t60 inside the game's table (table=128)
#   dxil-texture-unbound  that patch with nothing bound at t60 leaves the picture as it was
#   dxil-sampler-states  change its sampler state between runs
#   dxil-sampler-switch  change the sampler state between draws in a run
#   dxil-sampler-existing  an unsupported replacement of a game static sampler stays unchanged
#   custom-sampler-restore  a custom shader restores an extra sampler after drawing
#   dxil-failures  reports a failed patch for each affected shader
#   dxil-failed-group  rejects commands belonging to a failed shader patch
#   dxil-matched-group  applies commands after a successful shader patch
#   dxil-existing-uav-blocked  reject writable shader patches using a game UAV
#   dxil-existing-space-uav-blocked  also reject a game UAV outside register space 0
#   dxil-captured-shader  assemble and validate a patch of a captured pixel shader
#   dxbc-converted-pipeline  run a converted DXBC shader with a DXIL vertex shader
#   dxbc-patch-conversion  reassemble a modified DXBC shader and execute its DXIL
#   dxil-legacy  report unsupported legacy assembly patterns once per group
#   direct-heap  the mod draws of case/Mods in a heap without room for a
#          reserve of ours copy tables to the side heap, but not where the root
#          signature lets shaders index the heap directly (harness.cpp
#          direct-heap); with room the flag leaves the picture as it was
#   bundle  test with the state of each draw set by a bundle (harness.cpp
#          bundle), also with the pipeline state given to the bundle's Reset
#          (bundle-initial): the list that executes it goes by what it set
#   bundle-draws  the draws in the bundles too: the draw path leaves them
#          alone, so test.ini changes nothing
#   video  the mod's mesh drawn with a type = Video texture (../video/case/frames.mp4,
#          frame_number clock without loop) shows the colour of the video's last
#          frame by frame 60, as a DDS of that colour does
#   dxil-background  (v13.3; v23.0: his .bin cache files) with dx12_shader_regex_background = 1
#          the shaders no cache file knows (ShaderCache/Shaders/v2/Patched/DX12/*.bin)
#          are patched on the loader's thread: the run ends with the picture of
#          patching at once, and the next run reads them at once from the files
#   framedump-shaders  (local change 2026-12-08, h1) one F8 frame analysis capture
#          (dx12/FrameDump.cpp) of the scene with DXIL shaders, root constants and a CBV
#          in the table (harness.cpp dxil rootconst tablecbv), with hunting on so that
#          the shaders' bytes are kept, and F8 read as held at frame 300 (fake-key):
#          under every draw, log.txt in the FrameAnalysis folder has the root signature
#          line with the FNV-1a 64 of rootsig.bin and where the root signature has each
#          b register of the vs and ps (vs-b0, ps-b0 root CBV parameter 0, ps-b1 root
#          constants parameter 2, ps-b2 table parameter 1 offset 4), and each shader of
#          the frame once, written to <hash>-<stage>.dxil, whose bytes hash to <hash>
#          with the loader's shader hash (util.h fnv_64_buf)
#   compiled-ps-file  (local change 2026-12-09, h2) the scene of custom-sampler-restore
#          (case/sampler-custom.ini on the mod's mesh, dxil) with log_level = info, its
#          two ps = lines pointed at the .dxil files harness.exe compile-ps= made of the
#          HLSL (reflection stripped, as the game's shaders are): every run exits 0, the
#          picture is that of the HLSL and not that of the scene without the ps lines
#          (the game's ps), d3d11_log.txt has "Loaded compiled shader: ..." with
#          "sampler-custom-left.dxil (DXIL," and one with -right, and the logs
#          (d3d11_log.txt and dx12_report.txt) have no *** line that those of the HLSL
#          run have not (distinct lines, hex numbers left out)
#   compiled-dxbc-in-dxil  (local change 2026-12-09, h2) the same scene with the ps =
#          lines pointed at the .dxbc files compile-ps= made: every run exits 0,
#          d3d11_log.txt has "Loaded compiled shader: ..." with
#          "sampler-custom-left.dxbc (DXBC," and one with -right, and the line that
#          refuses a DXBC file in a game of DXIL shaders once for each file (2 in all),
#          the picture is that of the scene without the ps lines, run on its own, and
#          the logs have no *** line that those of that run have not
#   game-skin-ps  (local change 2026-12-09, h2) the game's skin shaders through the
#          loader's own draw path: DX12_GAME_SHADERS names the folder of the game's
#          files af122928234ff1c4-vs.dxil, 854b8644492edace-ps.dxil and the mod's
#          cc3cfeab0aeca88d-ps.dxil, which are copied into run for the runs and removed
#          after them (never into the tree). harness.exe dxil game-vs= game-ps= draws a
#          pipeline of the game's two once a frame; run/Mods is only an ini of the port
#          (a ShaderOverride on each, checktextureoverride = ib, filter_index = 8520, a
#          TextureOverride on the index buffer that runs a CustomShader of the mod's ps
#          when ps == 8520, ps-t7 = ps-t8 in it and ps-t7 = null after it), with
#          dx12_dump_hashes = 1 and log_level = info. OK when the run exits 0 and
#          dx12_report.txt has a "Mod draw: ..." line with "ps cc3cfeab0aeca88d (the
#          mod's)", a "Mod draws with shaders of their own: N made with them" line with
#          N >= 1 and "0 with the game's for want of a pipeline", and neither log has
#          "*** No reflection" or "*** A mod's draw was made with the game's shaders
#          instead". Not in the default list. Three more runs, without ps-t7 = ps-t8,
#          without ps-t7 = null, and with ps-t7 = a texture from a file (test.dds) in
#          place of ps-t7 = ps-t8, print what the report has for t7 of the mod's draw
#          and how many descriptor tables were copied for the mod's views, for (i): t7
#          is in a table of the game's root signature, so a view the mod binds there
#          reaches its draw only through a copy of that table, which the file run shows
#          happening. They do not count for OK; (i) and (ii) get lines of their own.
here="$(cd "$(dirname "$0")" && pwd)"
cd "$here" || exit 1
[ -x run/harness.exe ] || { echo "no run folder: run setup.sh first"; exit 1; }
ok=1

# The state of the watched meshes the harness prints with test, in its order
expect_test="A=hidden B=hidden C=drawn control=drawn texture=hidden"
# track_texture_updates = 0 (the package's d3dx.ini): a texture written after
# it was first filled keeps the hash it had, so it no longer matches
expect_test="$expect_test texture_written=drawn texture_control=drawn"

# frame:state of mesh A with move, for the cases of the comment at move_test in
# harness.cpp, looked at some frames after each: a hash is carried when the
# copying list executes, so draws of the frame of a copy may still go by the
# old one. 1950 and 1980 last that one frame and are told apart with passes=1.
expect_move="550:hidden 650:hidden 750:hidden 850:drawn 950:drawn 1050:hidden 1150:drawn
1250:drawn 1350:drawn 1500:drawn 1630:hidden 1660:drawn 1730:drawn 1830:hidden 1920:drawn"
expect_move_one_pass="1950:hidden 1980:hidden"

# match_lower_mip_textures value:state of the full texture and of its copy
expect_lowmip="0:full=hidden,copy=drawn 1:full=hidden,copy=hidden"

watched() {
	# harness output -> name=state of each watched mesh
	sed -n 's/^  mesh *[0-9]* \(A\|B\|C\|control\|texture matches\|texture written to match\|texture control\) .* \(hidden\|drawn\)$/\1=\2/p' |
		sed 's/^texture matches=/texture=/; s/^texture written to match=/texture_written=/; s/^texture control=/texture_control=/' | tr '\n' ' ' | sed 's/ $//'
}

run_test() {
	cp case/test.ini run/Mods/test.ini
	out=$(cd run && ./harness.exe frames=900 test dump=test.bmp 2>&1); status=$?
	rm -f run/Mods/test.ini
	got=$(echo "$out" | watched)
	if [ $status = 0 ] && [ "$got" = "$expect_test" ]; then
		echo "test: OK ($got)"
	else
		echo "test: FAILED (exit $status)"; echo "  expected: $expect_test"; echo "  got:      $got"
		echo "$out" | grep -v "^  mesh" | head -5 | sed 's/^/  /'
		ok=0
	fi
}

# ReShade64.dll is injected before the DLL. dxgi.dll is the proxy the harness
# imports. Each pass removes the ReShade files it leaves in run.
run_reshade() {
	local name=$1 out status got
	cp "$RESHADE_DLL" "run/$name" || { ok=0; return; }
	cp case/test.ini run/Mods/test.ini
	if [ "$name" = ReShade64.dll ]; then
		# ReShade's loading check refuses a load that is not from its own injector
		out=$(cd run && RESHADE_DISABLE_LOADING_CHECK=1 timeout 60 ./harness.exe frames=900 test \
			preload=$name dump=reshade.bmp 2>&1); status=$?
	else
		out=$(cd run && timeout 60 ./harness.exe frames=900 test dump=reshade.bmp 2>&1); status=$?
	fi
	if ! rm -f run/Mods/test.ini "run/$name" run/ReShade.ini run/ReShade.log run/reshade.bmp; then
		echo "reshade $name: FAILED to clean up run files"
		ok=0
		return 1
	fi
	got=$(echo "$out" | watched)
	if [ $status = 0 ] && [ "$got" = "$expect_test" ]; then
		echo "reshade $name: OK ($got)"
	else
		echo "reshade $name: FAILED (exit $status)"; echo "  expected: $expect_test"; echo "  got:      $got"
		echo "$out" | grep -v "^  mesh" | head -5 | sed 's/^/  /'
		ok=0
	fi
}

run_decay() {
	local out status got reaches known failed
	cp run/d3dx.ini run/d3dx.ini.decay-backup || { ok=0; return; }
	cp case/test.ini run/Mods/test.ini
	# The counts of index reaches are in dx12_report.txt, which only the
	# hash dump writes
	sed -i 's/^;\?dx12_dump_hashes *=.*/dx12_dump_hashes = 1/' run/d3dx.ini
	rm -f run/dx12_report.txt
	out=$(cd run && timeout 60 ./harness.exe frames=900 test decay dump=test-decay.bmp 2>&1); status=$?
	mv run/d3dx.ini.decay-backup run/d3dx.ini
	rm -f run/Mods/test.ini
	got=$(echo "$out" | watched)
	reaches=$(grep -o 'index reach worked out [0-9]*, failed [0-9]*' run/dx12_report.txt 2>/dev/null \
		| awk '{ known += $5; failed += $7 } END { print known + 0, failed + 0 }')
	read known failed <<< "$reaches"
	if [ $status = 0 ] && [ "$got" = "$expect_test" ] && [ "${known:-0}" -gt 0 ] && [ "${failed:-1}" = 0 ]; then
		echo "decay: OK ($known index reaches worked out)"
	else
		echo "decay: FAILED (exit $status, index reaches worked out ${known:-?}, failed ${failed:-?})"
		echo "  expected: $expect_test"; echo "  got:      $got"
		ok=0
	fi
}

# A pipeline made again is looked at before its new pixel shader is linked, as
# its vertex shader is linked already: its filter has to be worked out again
# after the link, and those of the others are kept (DrawPath.cpp,
# filter_holds). One kept that should not be leaves its meshes drawn.
expect_late="A=hidden B=hidden C=hidden control=hidden texture=hidden texture_written=hidden texture_control=hidden"
run_late() {
	cp case/test.ini run/Mods/test.ini
	printf '[ShaderRegexLateSkip]\nshader_model = ps_5_0\nhandling = skip\n' > run/Mods/late.ini
	out=$(cd run && ./harness.exe frames=900 test late=100 dump=late.bmp 2>&1); status=$?
	rm -f run/Mods/test.ini run/Mods/late.ini
	got=$(echo "$out" | watched)
	if [ $status = 0 ] && [ "$got" = "$expect_late" ] && echo "$out" | grep -q "^late: a pipeline made again"; then
		echo "late: OK ($got)"
	else
		echo "late: FAILED (exit $status)"; echo "  expected: $expect_late"; echo "  got:      $got"
		echo "$out" | grep -v "^  mesh" | head -5 | sed 's/^/  /'
		ok=0
	fi
}

check_move_frames() {
	local expected=$1 args=$2 pair frame captures= last=0 out status got
	for pair in $expected; do
		frame=${pair%%:*}
		captures=${captures:+$captures,}$frame
		[ "$frame" -le "$last" ] || last=$frame
	done
	out=$(cd run && ./harness.exe test move frames=$((last + 1)) capture="$captures" $args 2>&1); status=$?
	got=$(echo "$out" | awk '/^capture [0-9]+:$/ { frame=$2; sub(/:$/, "", frame) }
		/^  mesh *[0-9]+ A \(vb matches\) *(hidden|drawn)$/ { print frame ":" $NF }')
	if [ "$status" = 0 ] && [ "$(echo $got)" = "$(echo $expected)" ]; then
		return 0
	fi
	echo "  move${args:+ ($args)}: exit $status"
	echo "  expected: $(echo $expected)"
	echo "  got:      $(echo $got)"
	echo "$out" | grep 'FAILED\|unknown argument\|invalid capture' | head -5 | sed 's/^/  /'
	return 1
}

# Check that unbinding the index buffer hides the game's indexed draw.
run_null_ib() {
	cp case/test.ini run/Mods/test.ini
	sed -i '/hash = 6c953b73/{n;s/handling = skip/ib = null/;}' run/Mods/test.ini
	grep -q '^ib = null$' run/Mods/test.ini || { echo 'null_ib: FAILED to prepare test'; rm -f run/Mods/test.ini; ok=0; return; }
	out=$(cd run && ./harness.exe frames=900 test dump=null_ib.bmp 2>&1); status=$?
	rm -f run/Mods/test.ini
	got=$(echo "$out" | watched)
	if [ $status = 0 ] && [ "$got" = "$expect_test" ]; then
		echo "null_ib: OK ($got)"
	else
		echo "null_ib: FAILED (exit $status)"; echo "  expected: $expect_test"; echo "  got:      $got"
		ok=0
	fi
}

fold_form() {
	# fold_form <name> <hidden|drawn> <lines>: the state of the meshes CommandListSkin
	# hides with <lines> in place of the line of harness.ini that runs it
	local name=$1 state=$2 want out status got
	want="A=$state B=$state C=drawn control=drawn"
	python -I - case/Mods/harness.ini run/Mods/harness.ini "$3" <<'EOF'
import sys
source, target, body = sys.argv[1:]
text = open(source, encoding="utf-8", newline="").read()
assert "run = CommandListSkin" in text
text = text.replace("run = CommandListSkin", body, 1).replace("[Constants]", "[Constants]\nglobal $fold_flip = 0", 1)
common = """
[Present]
$fold_flip = 1

[ResourceFoldCopy]

[ResourceBound]
type = Texture2D
width = 16
height = 16
array = 1
mips = 1
msaa = 1
format = R8G8B8A8_UNORM

[ResourceDepthBound]
type = Texture2D
width = 16
height = 16
array = 1
mips = 1
msaa = 1
format = D32_FLOAT
"""
open(target, "w", encoding="utf-8", newline="").write(text + common)
EOF
	out=$(cd run && ./harness.exe frames=900 test dump=fold.bmp 2>&1); status=$?
	got=$(echo "$out" | watched | cut -d' ' -f1-4)
	if [ $status != 0 ] || [ "$got" != "$want" ]; then
		echo "  $name: exit $status, expected $want, got $got"
		return 1
	fi
}

# Conditions on targets, which a list of a game's draw finds as mods bound them.
# The forms that bind first show that a list does see a bound target.
run_fold() {
	local bad=0
	local skin='run = CommandListSkin'
	local work='ResourceFoldCopy = copy vs-cb0'
	cp case/test.ini run/Mods/test.ini
	fold_form plain hidden "$skin" || bad=1
	fold_form dx12 hidden "if dx12
$skin
endif" || bad=1
	fold_form not_dx12 drawn "if !dx12
$skin
endif" || bad=1
	fold_form sampler_slots drawn "if dll_sampler_slots
$skin
endif" || bad=1
	fold_form unbound_target drawn "if o3 !== null
$skin
endif" || bad=1
	fold_form unbound_is_null hidden "if o3 === null
$skin
endif" || bad=1
	fold_form unbound_depth drawn "if od !== null
$skin
endif" || bad=1
	fold_form unbound_uav drawn "if ps-u1 !== null
$skin
endif" || bad=1
	fold_form else_runs hidden "if o3 !== null
$work
else
$skin
endif" || bad=1
	fold_form elif_runs hidden "if o3 !== null
$work
elif o2 === null
$skin
endif" || bad=1
	fold_form no_match drawn "if od == 924172 && DRAW_TYPE % 2 == 0
$skin
endif" || bad=1
	fold_form not_equal hidden "if od != 924172
$skin
endif" || bad=1
	fold_form or_variable_set drawn "if o3 !== null || \$costume_mods
$work
else
$skin
endif" || bad=1
	fold_form or_variable_clear hidden "if o3 !== null || !\$costume_mods
$work
else
$skin
endif" || bad=1
	fold_form and_variable_set hidden "if o3 === null && \$costume_mods
$skin
else
$work
endif" || bad=1
	fold_form and_variable_clear drawn "if o3 === null && !\$costume_mods
$skin
else
$work
endif" || bad=1
	# The variable changes after the filter was worked out
	fold_form guard_flips hidden "if o3 !== null || \$fold_flip
$work
$skin
endif" || bad=1
	fold_form bound_target hidden "o3 = ResourceBound
if o3 !== null
$skin
endif" || bad=1
	fold_form bound_depth hidden "od = ResourceDepthBound
if od !== null
$skin
endif" || bad=1
	fold_form bound_under_condition hidden "if \$costume_mods
o3 = ResourceBound
endif
if o3 !== null
$skin
endif" || bad=1
	fold_form bound_in_called_list hidden "run = CommandListFoldBind
if o3 !== null
$skin
endif

[CommandListFoldBind]
o3 = ResourceBound" || bad=1
	fold_form bound_other_slot drawn "o2 = ResourceBound
if o3 !== null
$skin
endif" || bad=1
	rm -f run/Mods/test.ini
	cp case/Mods/harness.ini run/Mods/harness.ini
	[ $bad = 0 ] && echo "fold: OK" || { echo "fold: FAILED"; ok=0; }
}

run_refetch() {
	local out status got
	mv run/Mods/harness.ini run/Mods/harness.ini.keep || { ok=0; return; }
	cp case/refetch.ini run/Mods/harness.ini
	out=$(cd run && ./harness.exe frames=900 test dump=refetch.bmp 2>&1); status=$?
	mv run/Mods/harness.ini.keep run/Mods/harness.ini
	got=$(echo "$out" | watched)
	if [ "$status" = 0 ] && [ "$got" = "A=hidden B=hidden C=drawn control=drawn texture=drawn texture_written=drawn texture_control=drawn" ]; then
		echo "refetch: OK ($got)"
	else
		echo "refetch: FAILED (exit $status, got $got)"
		ok=0
	fi
}

run_move() {
	local bad=0
	cp case/test.ini run/Mods/test.ini
	check_move_frames "$expect_move" "" || bad=1
	check_move_frames "$expect_move_one_pass" passes=1 || bad=1
	# Every upload hashed from a GPU copy some frames later, so that copies
	# take ranges whose hash is pending. The one-pass cases need the hash
	# in the frame of the upload, which a deferred hash is not.
	cp run/d3dx.ini run/d3dx.ini.keep
	sed -i 's/^;\?dx12_defer_upload_hash *=.*/dx12_defer_upload_hash = 2/' run/d3dx.ini
	check_move_frames "$expect_move" "" || { echo "  (with dx12_defer_upload_hash = 2)"; bad=1; }
	mv run/d3dx.ini.keep run/d3dx.ini
	rm -f run/Mods/test.ini
	[ $bad = 0 ] && echo "move: OK" || { echo "move: FAILED"; ok=0; }
}

lowmip_at() {
	# state of the lowmip meshes with match_lower_mip_textures = $1 and
	# dx12_defer_upload_hash = $2 (the default when empty)
	cp run/d3dx.ini run/d3dx.ini.keep
	sed -i "s/^track_texture_updates *=.*/track_texture_updates = 1/; s/^match_lower_mip_textures *=.*/match_lower_mip_textures = $1/" run/d3dx.ini
	[ -z "$2" ] || sed -i "s/^;\?dx12_defer_upload_hash *=.*/dx12_defer_upload_hash = $2/" run/d3dx.ini
	(cd run && ./harness.exe test lowmip frames=60 dump=lowmip.bmp 2>&1) |
		sed -n 's/^  mesh *[0-9]* lowmip \(full\|copy\) *\(hidden\|drawn\)$/\1=\2/p' | tr '\n' ',' | sed 's/,$//'
	mv run/d3dx.ini.keep run/d3dx.ini
}

# secondmip (v11.14): the second mip of a texture is uploaded with the scene
# and its top mip only at frame 300, as ZZZ does. case/secondmip.ini has a
# section for the texture of half the size whose top mip that second mip is
# (a mod's ...1024 section): the draws with it are skipped until the top
# mip's hash replaces that one (TextureHash.cpp second_mip_uploaded). With a
# section for the top mip's hash (99de3cc1) as well, as the mods have, they
# are skipped all along, also in the frames the hash changes in.
expect_secondmip="hidden drawn"
expect_secondmip_both="hidden hidden hidden hidden hidden hidden"
secondmip_at() {
	# secondmip_at <defer> <capture frames>: the second-mip mesh at those
	# frames with dx12_defer_upload_hash = <defer>
	cp run/d3dx.ini run/d3dx.ini.keep
	sed -i "s/^;\?dx12_defer_upload_hash *=.*/dx12_defer_upload_hash = $1/" run/d3dx.ini
	(cd run && ./harness.exe test secondmip frames=420 capture=$2 2>&1) |
		sed -n 's/^  mesh *[0-9]* second mip *\(hidden\|drawn\)$/\1/p' | tr '\n' ' ' | sed 's/ $//'
	mv run/d3dx.ini.keep run/d3dx.ini
}

run_secondmip() {
	local bad=0 defer got
	for defer in 2 1; do
		cp case/secondmip.ini run/Mods/secondmip.ini
		got=$(secondmip_at $defer 200,400)
		[ "$got" = "$expect_secondmip" ] || { echo "  dx12_defer_upload_hash = $defer: ${got:-not reported}, expected $expect_secondmip"; bad=1; }
		{ cat case/secondmip.ini; printf '[TextureOverrideTestSecondMipTop]\r\nhash = 99de3cc1\r\nhandling = skip\r\n'; } > run/Mods/secondmip.ini
		got=$(secondmip_at $defer 299,300,301,302,303,400)
		[ "$got" = "$expect_secondmip_both" ] || { echo "  dx12_defer_upload_hash = $defer, with the top mip's hash too: ${got:-not reported}, expected $expect_secondmip_both"; bad=1; }
	done
	rm -f run/Mods/secondmip.ini
	[ $bad = 0 ] && echo "secondmip: OK" || { echo "secondmip: FAILED"; ok=0; }
}

run_lowmip() {
	local bad=0 pair value want got
	grep -q "^match_lower_mip_textures *=" run/d3dx.ini || { echo "lowmip: FAILED, run/d3dx.ini has no match_lower_mip_textures: run setup.sh again"; ok=0; return; }
	cp case/test.ini run/Mods/test.ini
	# The copies of a texture whose hash is pending get it when it comes
	for defer in "" 2; do
		for pair in $expect_lowmip; do
			value=${pair%%:*}; want=${pair#*:}
			got=$(lowmip_at $value $defer)
			[ "$got" = "$want" ] || { echo "  match_lower_mip_textures = $value${defer:+, dx12_defer_upload_hash = $defer}: ${got:-not reported}, expected $want"; bad=1; }
		done
	done
	rm -f run/Mods/test.ini
	[ $bad = 0 ] && echo "lowmip: OK" || { echo "lowmip: FAILED"; ok=0; }
}

picture() {
	# the lines of a run that tell its picture, without the timing; fails when
	# the harness fails or prints no checksum
	local out status
	out=$(cd $1 && ./harness.exe frames=$2 $3 dump=$4 2>&1); status=$?
	echo "$out" | grep -v "draws a frame\|of that\|^other processes"
	[ $status = 0 ] && echo "$out" | grep -q "^picture checksum"
}

run_draw_batch() {
	local whole split
	whole=$(picture run 120 "warmup=30 passes=1" whole.bmp) || { ok=0; return; }
	cp case/draw-batch.ini run/Mods/test.ini || { ok=0; return; }
	split=$(picture run 120 "warmup=30 passes=1" split.bmp) || ok=0
	rm -f run/Mods/test.ini
	if [ "$whole" = "$split" ]; then
		echo "draw-batch: OK ($whole)"
	else
		echo "draw-batch: FAILED, whole [$whole], split [$split]"; ok=0
	fi
}

compare() {
	# compare <name> <frames> <arguments> <dump>: the picture of run against ref
	local a b sa sb
	a=$(picture run $2 "$3" $4); sa=$?
	b=$(picture ref $2 "$3" $4); sb=$?
	if [ $sa != 0 ] || [ $sb != 0 ]; then
		echo "ref $1: FAILED, a run failed or gave no picture"
		echo "$a" | head -3 | sed 's/^/  run: /'; echo "$b" | head -3 | sed 's/^/  ref: /'; ok=0
	elif [ "$a" = "$b" ]; then
		echo "ref $1: same ($(echo "$a" | grep "^picture checksum"))"
	else
		echo "ref $1: DIFFERENT"; echo "$a"; echo "$b"; ok=0
	fi
}

run_root_uav() {
	local signature shader status
	for signature in rootsig11 rootsig12 rootsig11-gap; do
		for shader in game-uav-root game-shader-uav game-shader-uav-space1; do
			(cd run && ./harness.exe nodll dxil gpu-debug "$signature" "$shader" frames=4 >root-uav.log 2>&1); status=$?
			if [ "$status" != 0 ]; then
				echo "root-uav: FAILED ($signature $shader, exit $status)"
				cat run/root-uav.log; ok=0; return
			fi
		done
	done
	echo 'root-uav: OK (9 combinations, GPU validation)'
}

run_srv_type() {
	local args baseline gated expected fixture=run/Mods/srv-type.ini
	for args in '' dxil 'dxil late-pipelines' strip-dxbc-reflection 'dxbc-5.1 strip-dxbc-reflection'; do
		sed 's/^if ps->srv_type.*$/if 0/' case/srv-type.ini > "$fixture" || { ok=0; return; }
		baseline=$(cd run && ./harness.exe $args frames=8 meshes=70 passes=1 dump=srv-type-base.bmp 2>&1) || { ok=0; echo "$baseline"; rm -f "$fixture"; return; }
		cp case/srv-type.ini "$fixture" || { ok=0; rm -f "$fixture"; return; }
		gated=$(cd run && ./harness.exe $args frames=8 meshes=70 passes=1 dump=srv-type-gated.bmp 2>&1) || { ok=0; echo "$gated"; rm -f "$fixture"; return; }
		sed -i 's/^if ps->srv_type.*$/if 1/' "$fixture" || { ok=0; rm -f "$fixture"; return; }
		expected=$(cd run && ./harness.exe $args frames=8 meshes=70 passes=1 dump=srv-type-expected.bmp 2>&1) || { ok=0; echo "$expected"; rm -f "$fixture"; return; }
		rm -f "$fixture"
		if [[ "$gated" == *'picture checksum '* && "$expected" == "$gated" && "$baseline" != "$gated" ]]; then
			echo "srv-type: OK (${args:-dxbc})"
		else
			echo "srv-type: FAILED (${args:-dxbc}, base [$baseline], gated [$gated], unconditional [$expected])"
			ok=0
		fi
	done
}

run_dxil_red_channel_patch() {
	local a b args="" name=$1 fixture=$1
	if [ "$name" = dxil-iniparams-no-srv ]; then
		fixture=dxil-iniparams
		args=no-srv
	fi
	cp "case/$fixture.ini" "run/Mods/$name.ini" || { ok=0; return; }
	if [ "$args" = no-srv ]; then
		sed -i '/^dx12_match_registers = /d' "run/Mods/$name.ini"
	fi
	(cd run && ./harness.exe dxil $args frames=60 "dump=$name-on.bmp" >"$name.log" 2>&1); a=$?
	rm -f "run/Mods/$name.ini"
	(cd run && ./harness.exe dxil $args frames=60 "dump=$name-off.bmp" >/dev/null 2>&1); b=$?
	if [ "$a" = 0 ] && [ "$b" = 0 ] && python check_dxil_iniparams.py "run/$name-on.bmp" "run/$name-off.bmp"; then
		echo "$name: OK"
	else
		echo "$name: FAILED (exit $a, $b)"; ok=0
	fi
}

run_material() {
	local mode fixture=run/Mods/material.ini
	for mode in original physical mapped ambiguous; do
		case "$mode" in
			original) : > "$fixture" ;;
			physical) sed 's/ps-t4/ps-t0/g; s/ps-t5/ps-t1/g' case/material.ini > "$fixture" ;;
			mapped) cp case/material.ini "$fixture" ;;
			ambiguous) sed 's/ && ps-t4->format == 28//' case/material.ini > "$fixture" ;;
		esac || return 1
		(cd run && ./harness.exe "$@" late-pipelines frames=8 meshes=70 passes=1 "dump=material-$mode.bmp" >"material-$mode.log" 2>&1) ||
			{ echo "dxil-material: FAILED (${*:-dxbc} $mode)"; rm -f "$fixture"; return 1; }
	done
	rm -f "$fixture"
	if cmp -s run/material-physical.bmp run/material-mapped.bmp && cmp -s run/material-original.bmp run/material-ambiguous.bmp &&
	    ! cmp -s run/material-original.bmp run/material-physical.bmp; then
		echo "dxil-material: OK (${*:-dxbc})"
	else
		echo "dxil-material: FAILED (${*:-dxbc})"
		return 1
	fi
}

run_legacy_cutout() {
	local mode fixture=run/Mods/cutout.ini
	for mode in original skipped inactive unbound active; do
		case "$mode" in
			original) : > "$fixture" ;;
			skipped) printf '[ShaderRegexSkip]\nshader_model = ps_5_0\nhandling = skip\n' > "$fixture" ;;
			inactive) sed 's/^x37 = 123$/x37 = 124/' case/legacy-cutout.ini > "$fixture" ;;
			unbound) sed '/^[[:space:]]*ps-t61 = /d' case/legacy-cutout.ini > "$fixture" ;;
			active) cp case/legacy-cutout.ini "$fixture" ;;
		esac || { ok=0; return; }
		(cd run && ./harness.exe dxil frames=12 meshes=70 passes=1 "dump=cut-$mode.bmp" >"cut-$mode.log" 2>&1) ||
			{ echo "dxil-legacy-cutout: FAILED ($mode)"; rm -f "$fixture"; ok=0; return; }
	done
	rm -f "$fixture"
	if cmp -s run/cut-original.bmp run/cut-inactive.bmp && cmp -s run/cut-original.bmp run/cut-unbound.bmp &&
	    cmp -s run/cut-skipped.bmp run/cut-active.bmp && ! cmp -s run/cut-original.bmp run/cut-active.bmp; then
		echo 'dxil-legacy-cutout: OK'
	else
		echo 'dxil-legacy-cutout: FAILED'
		ok=0
	fi
}

run_legacy_atlas() {
	local fixture=run/Mods/legacy-atlas.ini mode baseline checksum
	"${DXC:-dxc.exe}" -nologo -T ps_6_0 -E main -validator-version 1.8 -Fo run/legacy-atlas.dxil case/legacy-atlas.hlsl || { ok=0; return; }
	(cd run && ./harness.exe dxil gpu-debug frames=4 probe-shader=legacy-atlas.dxil >legacy-atlas-off.log 2>&1) || { ok=0; return; }
	baseline=$(awk '/^captured shader output / {print $4}' run/legacy-atlas-off.log)
	for mode in original relocated; do
		cp case/legacy-atlas.ini "$fixture" || { ok=0; return; }
		if [ "$mode" = relocated ]; then
			sed -i 's/AtlasFixture/OtherMaterial/; s/ShaderRegexMaterial/ShaderRegexExample/; s/t4\([1-9]\)\b/t7\1/g' "$fixture"
		fi
		if (cd run && ./harness.exe dxil gpu-debug frames=4 probe-shader=legacy-atlas.dxil >"legacy-atlas-$mode.log" 2>&1); then
			checksum=$(awk '/^captured shader output / {print $4}' "run/legacy-atlas-$mode.log")
			if [ -n "$baseline" ] && [ -n "$checksum" ] && [ "$checksum" != "$baseline" ] &&
			    ! grep -q '^D3D12 debug error:' "run/legacy-atlas-$mode.log"; then
				echo "dxil-legacy-atlas ($mode): OK"
				continue
			fi
		fi
		echo "dxil-legacy-atlas ($mode): FAILED"
		ok=0
	done
	rm -f "$fixture"
}

# local change 2026-12-13 (v23.0): dxil-cache-local and dxil-cross are gone with our own _dxil.dat files
# (his DxilPatchCache.cpp keeps the patched shaders as .bin files; his dxil-cache check tests that).
# "went to the loader's thread, taken at a present, read at once from cache files" of the run's last
# "DXIL patches (v23.0)" report line (DxilReportPatches in DxilPatch.cpp)
dxil_background_counts() {
	grep '^DXIL patches' run/dx12_report.txt | tail -1 \
		| sed -E 's/.*since the start ([0-9]+) game shaders went to the loader.s own thread \(([0-9]+) taken at a present.*\), ([0-9]+) read at once from their cache files.*/\1 \2 \3/'
}

# v13.3 (v23.0: his cache files): with dx12_shader_regex_background = 1 (the DLL's default; setup.sh sets 0) the
# shaders no cache file knows are patched on the loader's thread and draw unpatched until that is done. Long enough
# a run ends with the picture that patching at once gives, shaders went to the thread (report: "N went to the
# loader's own thread"), and the next run reads them at once from his cache files (report: "F read at once",
# F > 0, fewer on the thread than in run 1), patched from its first frame.
run_dxil_background() {
	local a b c first second files q1 f1 q2 f2 cache=run/ShaderCache/Shaders/v2/Patched/DX12
	cp case/dxil-iniparams.ini run/Mods/dxil-iniparams.ini || { ok=0; return; }
	cp run/d3dx.ini run/d3dx.ini.dxil-background-backup || { ok=0; return; }
	mkdir -p run/ShaderCache
	rm -f $cache/*.bin
	(cd run && ./harness.exe dxil frames=3000 dump=dxil-background-at-once.bmp >/dev/null 2>&1); c=$?
	sed -i 's/^dx12_shader_regex_background = 0/dx12_shader_regex_background = 1/' run/d3dx.ini
	if ! grep -q '^dx12_shader_regex_background = 1' run/d3dx.ini; then
		mv run/d3dx.ini.dxil-background-backup run/d3dx.ini; rm -f run/Mods/dxil-iniparams.ini
		echo "dxil-background: FAILED, run/d3dx.ini has no dx12_shader_regex_background = 0 to turn on: run setup.sh again"; ok=0; return
	fi
	rm -f $cache/*.bin
	(cd run && ./harness.exe dxil frames=3000 dump=dxil-background-1.bmp >/dev/null 2>&1); a=$?
	first=$(dxil_background_counts)
	files=$(find $cache -name '*.bin' 2>/dev/null | wc -l)
	(cd run && ./harness.exe dxil frames=3000 dump=dxil-background-2.bmp >/dev/null 2>&1); b=$?
	second=$(dxil_background_counts)
	mv run/d3dx.ini.dxil-background-backup run/d3dx.ini
	rm -f run/Mods/dxil-iniparams.ini
	# counts: went to the thread, taken at a present, read at once from cache files
	read q1 _ f1 <<<"$first"
	read q2 _ f2 <<<"$second"
	if [ "$a$b$c" = 000 ] && [ "$files" -ge 1 ] && [ "${q1:-0}" -gt 0 ] 2>/dev/null && [ "${f1:-1}" = 0 ] \
	    && [ "${f2:-0}" -gt 0 ] 2>/dev/null && [ "${q2:-9999999}" -lt "$q1" ] \
	    && cmp -s run/dxil-background-1.bmp run/dxil-background-at-once.bmp \
	    && cmp -s run/dxil-background-2.bmp run/dxil-background-at-once.bmp; then
		echo "dxil-background: OK ($q1 shaders on the loader's thread, $files cache files; runs (thread, taken, from files): $first / $second; the pictures are the one of patching at once)"
	else
		echo "dxil-background: FAILED (exit $a $b $c; $files cache files; (thread, taken, from files): $first / $second; pictures: $(cmp -s run/dxil-background-1.bmp run/dxil-background-at-once.bmp && echo same || echo differ) $(cmp -s run/dxil-background-2.bmp run/dxil-background-at-once.bmp && echo same || echo differ))"; ok=0
	fi
}

# v13.4 (local, a diagnostic of the loader's): the "Game allocations" lines of dx12_report.txt, what the game
# creates and destroys. With churn=3 heaps=2 the harness makes 3 buffers (placed in one default heap of its own since
# the dev's v2.0.0, committed resources before: allocs_check.py follows that) and 2 heaps a frame
# and lets go of each 3 frames later; allocs_check.py wants exactly that in every line after the first, all of
# it destroyed young, and each "since the start" line to be the sum of the lines up to it. 4500 frames: the
# report has a line every 5 s at most, and two are needed.
run_allocs() {
	local status out
	(cd run && ./harness.exe frames=4500 churn=3 heaps=2 >/dev/null 2>&1); status=$?
	out=$(python "$here/allocs_check.py" run/dx12_report.txt 3 2 2>&1)
	if [ "$status" = 0 ] && [ "${out%%:*}" = OK ]; then
		echo "allocs: $out"
	else
		echo "allocs: FAILED (exit $status; $out)"; ok=0
	fi
}

# v13.5 (local): the game's upload heaps kept and handed back. pages=3 makes 3 upload heaps of 4 MB a frame as the
# game's allocator does (CREATE_NOT_ZEROED, a placed buffer in each, written, copied from, read again 12 frames
# later and let go). A page is held 12 frames, longer than the loader's rest of 6 presents, so that a pool without
# one of its rules hands on a heap that is still held. With the pool (the DLL's default) nearly every one must be a
# kept heap handed back, and the harness must find its data as it wrote it (it exits with 1 if not: a heap handed
# to two holders at once); with dx12_pool_upload_heaps = 0 every one is made anew. The pictures of the two runs
# must be the same.
# With the pool on, three options each prove one thing: pages-early, the last page gives its heap up at once (a
# buffer alive in a heap nobody holds: the count of placed resources protects it); pages-late, the first page gets
# its buffer 8 frames after its heap (a heap held with nothing in it across presents: the reference count protects
# it); pages-gap=6, a heap let go must not come back sooner than 6 frames later (the rest itself). They are only
# for the pool on: its reference keeps the heap, and without it a new heap may land at an old address. Each rule
# of the pool is proven by a mutant build for each rule, see the own-builds README.
run_pool() {
	local a b on off
	(cd run && ./harness.exe frames=4500 pages=3 pages-early pages-late pages-gap=6 dump=pool-on.bmp >/dev/null 2>&1); a=$?
	on=$(python "$here/pool_check.py" run/dx12_report.txt 3 on 2>&1)
	cp run/d3dx.ini run/d3dx.ini.pool-backup || { ok=0; return; }
	sed -i 's/^;dx12_pool_upload_heaps = 1/dx12_pool_upload_heaps = 0/' run/d3dx.ini
	if ! grep -q '^dx12_pool_upload_heaps = 0' run/d3dx.ini; then
		mv run/d3dx.ini.pool-backup run/d3dx.ini
		echo "pool: FAILED, run/d3dx.ini has no ;dx12_pool_upload_heaps = 1 to turn off: run setup.sh again"; ok=0; return
	fi
	(cd run && ./harness.exe frames=4500 pages=3 pages-late dump=pool-off.bmp >/dev/null 2>&1); b=$?
	off=$(python "$here/pool_check.py" run/dx12_report.txt 3 off 2>&1)
	mv run/d3dx.ini.pool-backup run/d3dx.ini
	if [ "$a$b" = 00 ] && [ "${on%%:*}" = OK ] && [ "${off%%:*}" = OK ] && cmp -s run/pool-on.bmp run/pool-off.bmp; then
		echo "pool: $on; $off; the pictures are the same"
	else
		echo "pool: FAILED (exit $a $b; on: $on; off: $off; pictures: $(cmp -s run/pool-on.bmp run/pool-off.bmp && echo same || echo differ))"; ok=0
	fi
}

# v16.5 (2026-12-05, local): the tricks and the trial of Dx12Common.h. Seven runs of the default scene (five until v18.1), all with
# XH_CORE=-1: the harness then leaves its frame thread at normal priority (common/isolate.h makes it time-critical
# otherwise, and neither trick touches a thread that is high already).
#   trial  dx12_trial = mmcss, dx12_trial_seconds = 4, 14 s: tricks_check.py asks for a "Tricks (v16.5)" line at 5 s
#          and at 10 s, the trial named, both of its turns seen in them (ON from 4 s to 8 s, off from 8 s to 12 s; with
#          turns of 2 s or 3 s both lines fall into the same turn), "mmcss" in the "on:" list exactly when the turn is
#          ON, 2 or more switches by the last line, and a note that the thread joined or left its task
#   boost  dx12_trial = boost, the same: the note says "priority N -> M" or "priority back to N"
#   bad    dx12_trial = mmcss with a task that does not exist, 8 s: the turn must read "failed" after the first try,
#          nothing on, the note names the error
#   versus dx12_trick = boost, dx12_trial = mmcss, 4 s turns, 14 s (v18.1, 2026-12-06): an ON turn has mmcss alone on
#          and boost put back to 0, an off turn BOOST alone raised 0 -> 1 after mmcss left (v18.0 and older kept boost
#          off for the whole trial: they fail it), and mmcss joined at priority 0 (boost put back first)
#   versus-bad the same with a task that does not exist, 8 s (v18.1): the trial "failed" and BOOST on (a failed mmcss
#          no longer holds boost off; v18.0 fails it)
#   both   dx12_trick = mmcss, boost, 9000 frames: only mmcss on (never both), boost's note says why, nothing on trial
#   none   no key, 9000 frames: no "Tricks" line at all
# The mmcss runs with dx12_mmcss_task = Playback: a task every Windows has ("Games" cannot be joined on the PC this was
# written on, see Dx12Common.h). The picture of the "both" run must be that of the "none" run (a trick changes no pixel).
run_tricks() {
	local a b c d e f g trial boost bad versus versusbad both none
	cp run/d3dx.ini run/d3dx.ini.tricks-backup || { ok=0; return; }
	sed -i -e 's/^;dx12_trial =/dx12_trial = mmcss/' -e 's/^;dx12_trial_seconds = 300/dx12_trial_seconds = 4/' \
		-e 's/^;dx12_mmcss_task = Games/dx12_mmcss_task = Playback/' run/d3dx.ini
	if ! grep -q '^dx12_trial = mmcss' run/d3dx.ini || ! grep -q '^dx12_trial_seconds = 4' run/d3dx.ini \
	   || ! grep -q '^dx12_mmcss_task = Playback' run/d3dx.ini; then
		mv run/d3dx.ini.tricks-backup run/d3dx.ini
		echo "tricks: FAILED, run/d3dx.ini has no ;dx12_trial = / ;dx12_trial_seconds = 300 / ;dx12_mmcss_task = Games to set: run setup.sh again"; ok=0; return
	fi
	(cd run && XH_CORE=-1 ./harness.exe min-ms=14000 >/dev/null 2>&1); a=$?
	trial=$(python "$here/tricks_check.py" run/dx12_report.txt trial 2>&1)
	sed -i 's/^dx12_trial = mmcss/dx12_trial = boost/' run/d3dx.ini
	(cd run && XH_CORE=-1 ./harness.exe min-ms=14000 >/dev/null 2>&1); e=$?
	boost=$(python "$here/tricks_check.py" run/dx12_report.txt boost 2>&1)
	sed -i -e 's/^dx12_trial = boost/dx12_trial = mmcss/' -e 's/^dx12_mmcss_task = Playback/dx12_mmcss_task = No Such Task/' run/d3dx.ini
	(cd run && XH_CORE=-1 ./harness.exe min-ms=8000 >/dev/null 2>&1); d=$?
	bad=$(python "$here/tricks_check.py" run/dx12_report.txt bad 2>&1)
	cp run/d3dx.ini.tricks-backup run/d3dx.ini
	sed -i -e 's/^;dx12_trick =/dx12_trick = boost/' -e 's/^;dx12_trial =/dx12_trial = mmcss/' \
		-e 's/^;dx12_trial_seconds = 300/dx12_trial_seconds = 4/' -e 's/^;dx12_mmcss_task = Games/dx12_mmcss_task = Playback/' run/d3dx.ini
	if ! grep -q '^dx12_trick = boost' run/d3dx.ini || ! grep -q '^dx12_trial = mmcss' run/d3dx.ini \
	   || ! grep -q '^dx12_trial_seconds = 4' run/d3dx.ini || ! grep -q '^dx12_mmcss_task = Playback' run/d3dx.ini; then
		mv run/d3dx.ini.tricks-backup run/d3dx.ini
		echo "tricks: FAILED, run/d3dx.ini has no ;dx12_trick = / ;dx12_trial = / ;dx12_trial_seconds = 300 / ;dx12_mmcss_task = Games to set: run setup.sh again"; ok=0; return
	fi
	(cd run && XH_CORE=-1 ./harness.exe min-ms=14000 >/dev/null 2>&1); f=$?
	versus=$(python "$here/tricks_check.py" run/dx12_report.txt versus 2>&1)
	sed -i 's/^dx12_mmcss_task = Playback/dx12_mmcss_task = No Such Task/' run/d3dx.ini
	(cd run && XH_CORE=-1 ./harness.exe min-ms=8000 >/dev/null 2>&1); g=$?
	versusbad=$(python "$here/tricks_check.py" run/dx12_report.txt versus-bad 2>&1)
	cp run/d3dx.ini.tricks-backup run/d3dx.ini
	sed -i -e 's/^;dx12_trick =/dx12_trick = mmcss, boost/' -e 's/^;dx12_mmcss_task = Games/dx12_mmcss_task = Playback/' run/d3dx.ini
	if ! grep -q '^dx12_trick = mmcss, boost' run/d3dx.ini || ! grep -q '^dx12_mmcss_task = Playback' run/d3dx.ini; then
		mv run/d3dx.ini.tricks-backup run/d3dx.ini
		echo "tricks: FAILED, run/d3dx.ini has no ;dx12_trick = to set: run setup.sh again"; ok=0; return
	fi
	(cd run && XH_CORE=-1 ./harness.exe frames=9000 dump=tricks-both.bmp >/dev/null 2>&1); b=$?
	both=$(python "$here/tricks_check.py" run/dx12_report.txt both 2>&1)
	mv run/d3dx.ini.tricks-backup run/d3dx.ini
	(cd run && XH_CORE=-1 ./harness.exe frames=9000 dump=tricks-none.bmp >/dev/null 2>&1); c=$?
	none=$(python "$here/tricks_check.py" run/dx12_report.txt none 2>&1)
	if [ "$a$b$c$d$e$f$g" = 0000000 ] && [ "${trial%%:*}" = OK ] && [ "${boost%%:*}" = OK ] && [ "${bad%%:*}" = OK ] \
	   && [ "${versus%%:*}" = OK ] && [ "${versusbad%%:*}" = OK ] && [ "${both%%:*}" = OK ] && [ "${none%%:*}" = OK ] \
	   && cmp -s run/tricks-both.bmp run/tricks-none.bmp; then
		echo "tricks: mmcss on trial: $trial; boost on trial: $boost; a task that is not there: $bad; boost kept, mmcss on trial: $versus; the same with a task that is not there: $versusbad; both named: $both; none: $none; the pictures are the same"
	else
		echo "tricks: FAILED (exit $a $b $c $d $e $f $g; trial: $trial; boost: $boost; bad: $bad; versus: $versus; versus-bad: $versusbad; both: $both; none: $none; pictures: $(cmp -s run/tricks-both.bmp run/tricks-none.bmp && echo same || echo differ))"; ok=0
	fi
}

# v16.4 (2026-12-05, local): [Logging] spike_log_light, the cheap mode of the spike log (profiling.h: only the
# measurements met a few times a frame stay on). Two runs of the default scene for 12 s with spike_log_threshold = 25:
# one with spike_log_light = 1, one without. spike_check.py asks of the light run: the log is there, its head says
# "Light", it has summaries, no measurement of a summary runs more than 20 times a frame (on the render thread or on
# another), the Present call is in it once a frame, no "Per frame:" counts, and a slow frame's remainder is named
# "outside the measured parts"; of the full run: a measurement that runs more than 20 times a frame IS there (else the
# first test proves nothing) and the remainder is named "outside 3DMigoto". What light costs is not asked here (a time):
# bench.sh with the key in run/d3dx.ini and not in ref/d3dx.ini says it (the own-builds README has the numbers).
# v23.0 (2026-12-14, local): both runs with pause=200,300 (the harness sleeps 300 ms before frame 200), so each log
# has a slow frame to check. Before, the check needed one to happen by itself in 12 s: on v23.0 none did and the
# check FAILED with nothing wrong (the same runs with the pause passed: v23-facts\spike-light-forced.txt).
run_spike_light() {
	local a b light full
	cp run/d3dx.ini run/d3dx.ini.spike-backup || { ok=0; return; }
	sed -i -e 's/^spike_log_threshold = 0/spike_log_threshold = 25/' -e 's/^spike_log_light = 0/spike_log_light = 1/' run/d3dx.ini
	if ! grep -q '^spike_log_threshold = 25' run/d3dx.ini || ! grep -q '^spike_log_light = 1' run/d3dx.ini; then
		mv run/d3dx.ini.spike-backup run/d3dx.ini
		echo "spike-light: FAILED, run/d3dx.ini has no spike_log_threshold = 0 / spike_log_light = 0 to set: run setup.sh again"; ok=0; return
	fi
	rm -f run/d3d11_spike_log.txt
	(cd run && ./harness.exe min-ms=12000 pause=200,300 >/dev/null 2>&1); a=$?
	light=$(python "$here/spike_check.py" run/d3d11_spike_log.txt light 2>&1)
	sed -i 's/^spike_log_light = 1/spike_log_light = 0/' run/d3dx.ini
	rm -f run/d3d11_spike_log.txt
	# v18.0 (2026-12-06): with a time limit (exit 124 = ended after 300 s). The full log hooks wait functions of
	# kernelbase, and on the dev's v2.1.0 one of them hung this run for 35 minutes (WaitTiming.cpp,
	# shares_page_with_virtual_protect).
	(cd run && timeout 300 ./harness.exe min-ms=12000 pause=200,300 >/dev/null 2>&1); b=$?
	full=$(python "$here/spike_check.py" run/d3d11_spike_log.txt full 2>&1)
	mv run/d3dx.ini.spike-backup run/d3dx.ini
	rm -f run/d3d11_spike_log.txt
	if [ "$a$b" = 00 ] && [ "${light%%:*}" = OK ] && [ "${full%%:*}" = OK ]; then
		echo "spike-light: light: $light; full: $full"
	else
		echo "spike-light: FAILED (exit $a $b; light: $light; full: $full)"; ok=0
	fi
}

# v17.1 (2026-12-05, local): the CPU line of the spike log (profiling.cpp: how long the render thread and the whole
# process ran on a processor in a frame). Three runs of 12 s with spike_log_threshold = 25 and spike_log_light = 1
# (the full log is not run here: the line is written by the same code in both modes): one
# with pause=200,300 (the harness sleeps 300 ms before frame 200: the render thread must have run under 20% of that
# frame, and the process under 50%), one with burn=200,300 (it spins for 300 ms: over 80%) and one with pause=200,300
# pause-spin (it sleeps while another thread of the harness spins: the render thread under 20%, the process over
# 80%, which tells the thread's number from the process's). spike_cpu_check.py asks of each: the slow frame of 300 ms
# or more has a CPU line, the thread's number is never over 1.1 times the frame's, every summary has its CPU line.
run_spike_cpu() {
	local a b c paused burned other
	cp run/d3dx.ini run/d3dx.ini.spike-cpu-backup || { ok=0; return; }
	sed -i -e 's/^spike_log_threshold = 0/spike_log_threshold = 25/' -e 's/^spike_log_light = 0/spike_log_light = 1/' run/d3dx.ini
	if ! grep -q '^spike_log_threshold = 25' run/d3dx.ini || ! grep -q '^spike_log_light = 1' run/d3dx.ini; then
		mv run/d3dx.ini.spike-cpu-backup run/d3dx.ini
		echo "spike-cpu: FAILED, run/d3dx.ini has no spike_log_threshold = 0 / spike_log_light = 0 to set: run setup.sh again"; ok=0; return
	fi
	rm -f run/d3d11_spike_log.txt
	(cd run && ./harness.exe min-ms=12000 pause=200,300 >/dev/null 2>&1); a=$?
	paused=$(python "$here/spike_cpu_check.py" run/d3d11_spike_log.txt pause 2>&1)
	rm -f run/d3d11_spike_log.txt
	(cd run && ./harness.exe min-ms=12000 burn=200,300 >/dev/null 2>&1); b=$?
	burned=$(python "$here/spike_cpu_check.py" run/d3d11_spike_log.txt burn 2>&1)
	rm -f run/d3d11_spike_log.txt
	(cd run && ./harness.exe min-ms=12000 pause=200,300 pause-spin >/dev/null 2>&1); c=$?
	other=$(python "$here/spike_cpu_check.py" run/d3d11_spike_log.txt other 2>&1)
	mv run/d3dx.ini.spike-cpu-backup run/d3dx.ini
	rm -f run/d3d11_spike_log.txt
	if [ "$a$b$c" = 000 ] && [ "${paused%%:*}" = OK ] && [ "${burned%%:*}" = OK ] && [ "${other%%:*}" = OK ]; then
		echo "spike-cpu: pause: $paused; burn: $burned; other thread: $other"
	else
		echo "spike-cpu: FAILED (exit $a $b $c; pause: $paused; burn: $burned; other thread: $other)"; ok=0
	fi
}

# v16.3 (2026-12-05, local): the report's "Frame times (v16.3)" line, the loader's own count of long frames (see
# FRAME_LIMITS_MS in ResourceTracker.cpp). Two runs of 1500 frames that each make one zeroed 64 MB upload heap a frame
# (pool-zero's run B): with the pool on a frame takes about 7 ms on this PC, with dx12_pool_upload_heaps = 0 about
# 27 ms. frames_check.py asks of both: a line about every 5 s, their frames add up to the presents, each count within
# the one before it, the times in order; of the pool-on run (mode fast) that under 1 frame in 10 is over 20 ms; of the
# pool-off run (mode slow) that over 8 in 10 are, and that what the game spent making heaps in the frames over 25 ms
# is above 0 (it makes one in each). Pipelines: at least one made in the run (the harness makes its own at the start).
# The numbers are this PC's: on a much faster or slower one the two shares may not hold.
run_frames() {
	local a b on off
	(cd run && ./harness.exe frames=1500 pages=1 pages-zeroed pages-mb=64 >/dev/null 2>&1); a=$?
	on=$(python "$here/frames_check.py" run/dx12_report.txt fast 2>&1)
	cp run/d3dx.ini run/d3dx.ini.frames-backup || { ok=0; return; }
	sed -i 's/^;dx12_pool_upload_heaps = 1/dx12_pool_upload_heaps = 0/' run/d3dx.ini
	if ! grep -q '^dx12_pool_upload_heaps = 0' run/d3dx.ini; then
		mv run/d3dx.ini.frames-backup run/d3dx.ini
		echo "frames: FAILED, run/d3dx.ini has no ;dx12_pool_upload_heaps = 1 to turn off: run setup.sh again"; ok=0; return
	fi
	(cd run && ./harness.exe frames=1500 pages=1 pages-zeroed pages-mb=64 >/dev/null 2>&1); b=$?
	off=$(python "$here/frames_check.py" run/dx12_report.txt slow 2>&1)
	mv run/d3dx.ini.frames-backup run/d3dx.ini
	if [ "$a$b" = 00 ] && [ "${on%%:*}" = OK ] && [ "${off%%:*}" = OK ]; then
		echo "frames: pool on: $on; pool off: $off"
	else
		echo "frames: FAILED (exit $a $b; pool on: $on; pool off: $off)"; ok=0
	fi
}

# v16.1 (2026-12-04): the heap pool also follows the upload heaps made WITHOUT CREATE_NOT_ZEROED (the game 3.4's) and
# hands one back only after a job of the loader's has zeroed the whole heap. Two runs of the harness with pages-zeroed
# (heaps made with flags 0; each holder writes a stamp near the start, the middle and the end of its heap; a heap
# CreateHeap returns is read back before anything is written into it: the first, middle and last 256 bytes and every
# stamp's place must be zero, else "FAILED page zero"; a fresh heap from the system is zero, so the check also passes
# with the pool off). Three runs, each with the pool on and with dx12_pool_upload_heaps = 0:
#   A  = 4 MB heaps, ONE a frame (frames=4500 pages=1 pages-late pages-gap=6): what one zeroing job a present keeps
#        up with, so pool_check asks that at least 8 in 10 requests are served by a hand-back (mode zeroed-steady),
#        and the gap check holds (no heap is destroyed, so no address comes back by itself);
#   A2 = 4 MB heaps, THREE a frame with pages-early and pages-late and NO gap check: the overload on purpose. The
#        requests come faster than the jobs, the pool fills to its caps, the heaps after that are not followed and
#        Windows gives their addresses out again (which a gap check would read as "came back too soon": the first
#        run of this check, 2026-12-04 07:24, failed on exactly that); a buffer alive in a heap the game let go
#        (pages-early) must stop the zeroing as it stops a hand-back (else "FAILED page data");
#   B  = the game's shape, 64 MB heaps (frames=1500, a fixed count: the picture depends on the number of frames, so
#        min-ms, which draws frames until a time has passed, cannot be used where pictures are compared; 1500 frames
#        take about 10 s with the pool on, enough for a report line, and about 40 s with it off: a zeroed 64 MB heap
#        a frame costs about 20 ms here, 27 ms a frame against 7). The loader's "too much unused" stop bounds the
#        memory: the 12 heaps the harness holds and the pool's unused ones.
# The pool-off runs leave out pages-early and pages-gap (they are for the pool on only). The pictures of
# on and off the same, no "FAILED page" line, and pool_check.py (mode zeroed on the reports of the pool-on runs: heaps
# zeroed and handed back zeroed, no zeroing failed; mode zeroed-off on the pool-off runs: no zeroing line).
# v16.2: pool_check.py asks of the pool-on runs as well that heaps were MADE AHEAD (the loader's rule 5: when the game
# had to make a heap of the zeroed kind itself, a job makes more of that description; the line "Game heap pool made
# ahead (v16.2)") and that none could not be made, and of the pool-off runs that there is no such line. Not checked
# here: v16.2's other change, that the first GB of unused heaps is not let go after 10 minutes (no run is that long).
run_pool_zero() {
	local a a2 b c c2 d on_a on_a2 on_b off_a off_a2 off_b bad
	rm -f run/pool-zero-*.log
	(cd run && ./harness.exe frames=4500 pages=1 pages-zeroed pages-late pages-gap=6 dump=pool-zero-a-on.bmp >pool-zero-a-on.log 2>&1); a=$?
	on_a=$(python "$here/pool_check.py" run/dx12_report.txt 1 zeroed-steady 2>&1)
	(cd run && ./harness.exe frames=1500 pages=3 pages-zeroed pages-early pages-late dump=pool-zero-a2-on.bmp >pool-zero-a2-on.log 2>&1); a2=$?
	on_a2=$(python "$here/pool_check.py" run/dx12_report.txt 3 zeroed 2>&1)
	(cd run && ./harness.exe frames=1500 pages=1 pages-zeroed pages-mb=64 dump=pool-zero-b-on.bmp >pool-zero-b-on.log 2>&1); b=$?
	on_b=$(python "$here/pool_check.py" run/dx12_report.txt 1 zeroed 2>&1)
	cp run/d3dx.ini run/d3dx.ini.pool-backup || { ok=0; return; }
	sed -i 's/^;dx12_pool_upload_heaps = 1/dx12_pool_upload_heaps = 0/' run/d3dx.ini
	if ! grep -q '^dx12_pool_upload_heaps = 0' run/d3dx.ini; then
		mv run/d3dx.ini.pool-backup run/d3dx.ini
		echo "pool-zero: FAILED, run/d3dx.ini has no ;dx12_pool_upload_heaps = 1 to turn off: run setup.sh again"; ok=0; return
	fi
	(cd run && ./harness.exe frames=4500 pages=1 pages-zeroed pages-late dump=pool-zero-a-off.bmp >pool-zero-a-off.log 2>&1); c=$?
	off_a=$(python "$here/pool_check.py" run/dx12_report.txt 1 zeroed-off 2>&1)
	(cd run && ./harness.exe frames=1500 pages=3 pages-zeroed pages-late dump=pool-zero-a2-off.bmp >pool-zero-a2-off.log 2>&1); c2=$?
	off_a2=$(python "$here/pool_check.py" run/dx12_report.txt 3 zeroed-off 2>&1)
	(cd run && ./harness.exe frames=1500 pages=1 pages-zeroed pages-mb=64 dump=pool-zero-b-off.bmp >pool-zero-b-off.log 2>&1); d=$?
	off_b=$(python "$here/pool_check.py" run/dx12_report.txt 1 zeroed-off 2>&1)
	mv run/d3dx.ini.pool-backup run/d3dx.ini
	bad=$(grep -h '^FAILED page' run/pool-zero-*.log | head -1)
	if [ "$a$a2$b$c$c2$d" = 000000 ] && [ -z "$bad" ] && [ "${on_a%%:*}" = OK ] && [ "${on_a2%%:*}" = OK ] && [ "${on_b%%:*}" = OK ] \
	   && [ "${off_a%%:*}" = OK ] && [ "${off_a2%%:*}" = OK ] && [ "${off_b%%:*}" = OK ] \
	   && cmp -s run/pool-zero-a-on.bmp run/pool-zero-a-off.bmp && cmp -s run/pool-zero-a2-on.bmp run/pool-zero-a2-off.bmp \
	   && cmp -s run/pool-zero-b-on.bmp run/pool-zero-b-off.bmp; then
		echo "pool-zero: A (4 MB, one a frame): $on_a; A2 (4 MB, three a frame): $on_a2; B (64 MB): $on_b; pool off: no zeroing line in the three; the pictures are the same"
	else
		echo "pool-zero: FAILED (exit $a $a2 $b $c $c2 $d; $bad; A on: $on_a; A2 on: $on_a2; B on: $on_b; A off: $off_a; A2 off: $off_a2; B off: $off_b; pictures: $(cmp -s run/pool-zero-a-on.bmp run/pool-zero-a-off.bmp && cmp -s run/pool-zero-a2-on.bmp run/pool-zero-a2-off.bmp && cmp -s run/pool-zero-b-on.bmp run/pool-zero-b-off.bmp && echo same || echo differ))"; ok=0
	fi
}

# v23.1 (2026-12-14, local): dx12_resources_ahead, the mods' texture files made before their first draw (see
# ahead_check.py for its cases, h's control n added 2026-12-17 (v23.4): runs of the harness with generated 8 MB .dds files and a prepared history file,
# read from the report line, the logs, the pictures and the history file after the run). Prints one line,
# "ahead: OK (...)" or "ahead: FAILED (<case>: why)". The files are made in run/Mods/ahead and removed after.
run_ahead() {
	local out
	out=$(python "$here/ahead_check.py" run 2>&1)
	echo "$out"
	case $out in "ahead: OK"*) ;; *) ok=0 ;; esac
}

run_dxil_failures() {
	local status count
	cp run/d3dx.ini run/d3dx.ini.dxil-failures-backup || { ok=0; return; }
	sed -i 's/^;dx12_dump_hashes = 1/dx12_dump_hashes = 1/' run/d3dx.ini
	cp case/dxil-failure.ini run/Mods/dxil-failure.ini
	(cd run && ./harness.exe dxil frames=60 >/dev/null 2>&1); status=$?
	rm -f run/Mods/dxil-failure.ini
	mv run/d3dx.ini.dxil-failures-backup run/d3dx.ini
	count=$(grep -c '^DXIL ShaderRegex patch failed for ' run/dx12_report.txt || true)
	if [ "$status" = 0 ] && [ "$count" -ge 2 ]; then
		echo "dxil-failures: OK ($count shaders reported)"
	else
		echo "dxil-failures: FAILED (exit $status, $count shaders reported)"; ok=0
	fi
}

run_dxil_failed_group() {
	local a b
	cp case/dxil-failure.ini run/Mods/dxil-failure.ini || { ok=0; return; }
	sed -i '/^dx12_match_registers = /a handling = skip' run/Mods/dxil-failure.ini
	(cd run && ./harness.exe dxil frames=4 dump=dxil-failed-group-on.bmp >/dev/null 2>&1); a=$?
	rm -f run/Mods/dxil-failure.ini
	(cd run && ./harness.exe dxil frames=4 dump=dxil-failed-group-off.bmp >/dev/null 2>&1); b=$?
	if [ "$a" = 0 ] && [ "$b" = 0 ] && cmp -s run/dxil-failed-group-on.bmp run/dxil-failed-group-off.bmp; then
		echo 'dxil-failed-group: OK'
	else
		echo "dxil-failed-group: FAILED (exit $a, $b)"; ok=0
	fi
}

run_dxil_matched_group() {
	local a b
	cp case/dxil-iniparams.ini run/Mods/dxil-iniparams.ini || { ok=0; return; }
	sed -i '/^dx12_match_registers = /a handling = skip' run/Mods/dxil-iniparams.ini
	sed -i 's/^x172 = 0.5$/x172 = 0/' run/Mods/dxil-iniparams.ini
	(cd run && ./harness.exe dxil frames=4 dump=dxil-matched-group-on.bmp >/dev/null 2>&1); a=$?
	rm -f run/Mods/dxil-iniparams.ini
	(cd run && ./harness.exe dxil frames=4 dump=dxil-matched-group-off.bmp >/dev/null 2>&1); b=$?
	if [ "$a" = 0 ] && [ "$b" = 0 ] && ! cmp -s run/dxil-matched-group-on.bmp run/dxil-matched-group-off.bmp; then
		echo 'dxil-matched-group: OK'
	else
		echo "dxil-matched-group: FAILED (exit $a, $b)"; ok=0
	fi
}

run_dxil_captured_shader() {
	local status baseline on_sum off_sum report=run/dx12_report.txt
	[ -n "${DX12_PROBE_SHADER:-}" ] && [ -f "$DX12_PROBE_SHADER" ] || { echo 'dxil-captured-shader: set DX12_PROBE_SHADER'; ok=0; return; }
	cp run/d3dx.ini run/d3dx.ini.probe-backup || { ok=0; return; }
	sed -i 's/^;dx12_dump_hashes = 1/dx12_dump_hashes = 1/' run/d3dx.ini
	cp "$DX12_PROBE_SHADER" run/probe-ps.dxil
	cp case/dxil-iniparams.ini run/Mods/dxil-iniparams.ini
	# Match the supplied shader's entry regardless of its name.
	sed -i 's/@ps/@[^ (]+/' run/Mods/dxil-iniparams.ini
	(cd run && ./harness.exe dxil gpu-debug frames=4 probe-shader=probe-ps.dxil >dxil-probe.log 2>&1); status=$?
	cp "$report" run/dxil-probe-report.txt
	rm -f run/Mods/dxil-iniparams.ini
	(cd run && ./harness.exe dxil gpu-debug frames=4 probe-shader=probe-ps.dxil >dxil-probe-baseline.log 2>&1); baseline=$?
	on_sum=$(awk '/^captured shader output / {print $4}' run/dxil-probe.log)
	off_sum=$(awk '/^captured shader output / {print $4}' run/dxil-probe-baseline.log)
	rm -f run/probe-ps.dxil
	mv run/d3dx.ini.probe-backup run/d3dx.ini
	if [ "$status" = 0 ] && [ "$baseline" = 0 ] && [ -n "$on_sum" ] && [ -n "$off_sum" ] && [ "$on_sum" != "$off_sum" ] \
	   && grep -Eq 'DXIL ShaderRegex patch succeeded for [[:xdigit:]]{16}' run/dxil-probe-report.txt; then
		echo "dxil-captured-shader: OK"
	else
		echo "dxil-captured-shader: FAILED (exit $status, $baseline; output $on_sum, $off_sum)"; ok=0
		grep -E 'FAILED|D3D12 debug error' run/dxil-probe.log | head -5
		grep 'DXIL ShaderRegex patch failed for ' run/dxil-probe-report.txt | head -1
	fi
}

run_dxbc_converted_pipeline() {
	local probe status
	(cd run && ./harness.exe probe-dxbc-conversion >dxbc-conversion.log 2>&1); probe=$?
	(cd run && ./harness.exe converted-ps gpu-debug frames=4 dump=dxbc-converted.bmp >>dxbc-conversion.log 2>&1); status=$?
	if [ "$probe" = 0 ] && [ "$status" = 0 ] && grep -q '^DXBC converted to DXIL container' run/dxbc-conversion.log && [ -s run/dxbc-converted.bmp ]; then
		echo 'dxbc-converted-pipeline: OK'
	else
		echo "dxbc-converted-pipeline: FAILED (exit $probe, $status)"; ok=0
		grep -E 'FAILED|D3D12 debug error|invalid|unavailable' run/dxbc-conversion.log | head -5
	fi
}

run_dxbc_patch_conversion() {
	local a b c d
	[ -x bin/probe_assemble.exe ] || { echo 'dxbc-patch-conversion: run build-dxbc-probe.bat first'; ok=0; return; }
	cp bin/probe_assemble.exe run/probe_assemble.exe
	(cd run && ./harness.exe probe-dxbc-conversion >dxbc-patch.log 2>&1); a=$?
	(cd run && ./probe_assemble.exe >>dxbc-patch.log 2>&1); b=$?
	(cd run && ./harness.exe converted-ps-file=probe-dxbc-patched.bin gpu-debug frames=4 dump=dxbc-patch-on.bmp >>dxbc-patch.log 2>&1); c=$?
	(cd run && ./harness.exe converted-ps-file=probe-dxbc.bin gpu-debug frames=4 dump=dxbc-patch-off.bmp >>dxbc-patch.log 2>&1); d=$?
	if [ "$a" = 0 ] && [ "$b" = 0 ] && [ "$c" = 0 ] && [ "$d" = 0 ] \
	   && python check_dxil_iniparams.py run/dxbc-patch-on.bmp run/dxbc-patch-off.bmp; then
		echo 'dxbc-patch-conversion: OK'
	else
		echo "dxbc-patch-conversion: FAILED (exit $a, $b, $c, $d)"; ok=0
		grep -E 'FAILED|D3D12 debug error|missing|unavailable' run/dxbc-patch.log | head -5
	fi
}

run_dxil_legacy() {
	local status count
	cp run/d3dx.ini run/d3dx.ini.legacy-backup || { ok=0; return; }
	sed -i 's/^;dx12_dump_hashes = 1/dx12_dump_hashes = 1/' run/d3dx.ini
	cp case/dxil-legacy.ini run/Mods/dxil-legacy.ini
	(cd run && ./harness.exe dxil frames=60 >/dev/null 2>&1); status=$?
	rm -f run/Mods/dxil-legacy.ini
	mv run/d3dx.ini.legacy-backup run/d3dx.ini
	count=$(grep -ic '^No DXIL translation or projection for legacy Pattern/Replace in .*LegacyDiagnostic' run/dx12_report.txt || true)
	if [ "$status" = 0 ] && [ "$count" = 1 ]; then
		echo 'dxil-legacy: OK'
	else
		echo "dxil-legacy: FAILED (exit $status, $count reports)"; ok=0
	fi
}

run_dxil_uav_blocked() {
	local a b
	cp run/d3dx.ini run/d3dx.ini.uav-blocked-backup || { ok=0; return; }
	sed -i 's/^;dx12_dump_hashes = 1/dx12_dump_hashes = 1/' run/d3dx.ini
	cp case/dxil-uav.ini run/Mods/dxil-uav.ini
	sed -i '/^dx12_match_registers = /a handling = skip' run/Mods/dxil-uav.ini
	(cd run && ./harness.exe dxil game-uav-root frames=60 dump=dxil-uav-blocked.bmp >dxil-uav-blocked.log 2>&1); a=$?
	cp run/dx12_report.txt run/dxil-uav-blocked-report.txt
	rm -f run/Mods/dxil-uav.ini
	(cd run && ./harness.exe dxil game-uav-root frames=60 dump=dxil-uav-plain.bmp >>dxil-uav-blocked.log 2>&1); b=$?
	mv run/d3dx.ini.uav-blocked-backup run/d3dx.ini
	if [ "$a" = 0 ] && [ "$b" = 0 ] && cmp -s run/dxil-uav-blocked.bmp run/dxil-uav-plain.bmp \
	   && grep -q 'writable DXIL UAVs are not enabled in this build' run/dxil-uav-blocked-report.txt; then
		echo 'dxil-uav-blocked: OK'
	else
		echo "dxil-uav-blocked: FAILED (exit $a, $b)"; ok=0
	fi
}

run_dxil_unsafe_replace_blocked() {
	local name=$1 fixture=$2 expected=$3 a b mod=run/Mods/mod/mod.ini
	cp run/d3dx.ini run/d3dx.ini.unsafe-replace-backup || { ok=0; return; }
	sed -i 's/^;dx12_dump_hashes = 1/dx12_dump_hashes = 1/' run/d3dx.ini
	mv "$mod" "$mod.unsafe-replace-backup" || { ok=0; return; }
	cp "case/$fixture" "run/Mods/$fixture" || {
		mv "$mod.unsafe-replace-backup" "$mod"; mv run/d3dx.ini.unsafe-replace-backup run/d3dx.ini; ok=0; return;
	}
	(cd run && ./harness.exe dxil frames=4 dump="$name-on.bmp" >"$name.log" 2>&1); a=$?
	cp run/dx12_report.txt "run/$name-report.txt"
	rm -f "run/Mods/$fixture"
	(cd run && ./harness.exe dxil frames=4 dump="$name-off.bmp" >>"$name.log" 2>&1); b=$?
	mv "$mod.unsafe-replace-backup" "$mod"
	mv run/d3dx.ini.unsafe-replace-backup run/d3dx.ini
	if [ "$a" = 0 ] && [ "$b" = 0 ] && cmp -s "run/$name-on.bmp" "run/$name-off.bmp" \
	   && grep -q "$expected" "run/$name-report.txt"; then
		echo "$name: OK"
	else
		echo "$name: FAILED (exit $a, $b)"; ok=0
		grep 'DXIL ShaderRegex patch failed' "run/$name-report.txt" | head -2
	fi
}

run_dxil_existing_uav_blocked() {
	local a b
	cp run/d3dx.ini run/d3dx.ini.existing-uav-backup || { ok=0; return; }
	sed -i 's/^;dx12_dump_hashes = 1/dx12_dump_hashes = 1/' run/d3dx.ini
	cp case/dxil-iniparams.ini run/Mods/dxil-iniparams.ini
	(cd run && ./harness.exe dxil game-shader-uav frames=4 dump=dxil-existing-uav-on.bmp >dxil-existing-uav.log 2>&1); a=$?
	cp run/dx12_report.txt run/dxil-existing-uav-report.txt
	rm -f run/Mods/dxil-iniparams.ini
	(cd run && ./harness.exe dxil game-shader-uav frames=4 dump=dxil-existing-uav-off.bmp >>dxil-existing-uav.log 2>&1); b=$?
	mv run/d3dx.ini.existing-uav-backup run/d3dx.ini
	if [ "$a" = 0 ] && [ "$b" = 0 ] && cmp -s run/dxil-existing-uav-on.bmp run/dxil-existing-uav-off.bmp \
	   && grep -q 'writable DXIL UAVs are not enabled in this build' run/dxil-existing-uav-report.txt; then
		echo 'dxil-existing-uav-blocked: OK'
	else
		echo "dxil-existing-uav-blocked: FAILED (exit $a, $b)"; ok=0
	fi
}

run_dxil_existing_space_uav_blocked() {
	local a b
	cp run/d3dx.ini run/d3dx.ini.existing-space-uav-backup || { ok=0; return; }
	sed -i 's/^;dx12_dump_hashes = 1/dx12_dump_hashes = 1/' run/d3dx.ini
	cp case/dxil-iniparams.ini run/Mods/dxil-iniparams.ini
	(cd run && ./harness.exe dxil game-shader-uav-space1 frames=4 dump=dxil-existing-space-uav-on.bmp >dxil-existing-space-uav.log 2>&1); a=$?
	cp run/dx12_report.txt run/dxil-existing-space-uav-report.txt
	rm -f run/Mods/dxil-iniparams.ini
	(cd run && ./harness.exe dxil game-shader-uav-space1 frames=4 dump=dxil-existing-space-uav-off.bmp >>dxil-existing-space-uav.log 2>&1); b=$?
	mv run/d3dx.ini.existing-space-uav-backup run/d3dx.ini
	if [ "$a" = 0 ] && [ "$b" = 0 ] && cmp -s run/dxil-existing-space-uav-on.bmp run/dxil-existing-space-uav-off.bmp \
	   && grep -q 'writable DXIL UAVs are not enabled in this build' run/dxil-existing-space-uav-report.txt; then
		echo 'dxil-existing-space-uav-blocked: OK'
	else
		echo "dxil-existing-space-uav-blocked: FAILED (exit $a, $b)"; ok=0
	fi
}

run_direct_heap() {
	local run args status=() copies=() same differ i=0 n
	cp run/d3dx.ini run/d3dx.ini.direct-heap-backup || { ok=0; return; }
	# The mod draws and the notes are in dx12_report.txt
	sed -i 's/^;\?dx12_dump_hashes *=.*/dx12_dump_hashes = 1/' run/d3dx.ini
	# side: no reserve fits, so the side heap; reserve: the flag with a heap
	# that has room for the reserve; direct: the flag without
	for run in side reserve direct; do
		case $run in
		side) args="rootsig11 heap=1000000" ;;
		reserve) args="direct-heap" ;;
		direct) args="direct-heap heap=1000000" ;;
		esac
		rm -f run/dx12_report.txt
		(cd run && timeout 35 ./harness.exe $args frames=60 dump=direct-heap-$run.bmp >direct-heap-$run.log 2>&1)
		status[$i]=$?
		n=$(grep -c 'tables in our heap' run/dx12_report.txt 2>/dev/null)
		copies[$i]=${n:-0}
		rm -f run/direct-heap-$run-report.txt
		cp run/dx12_report.txt run/direct-heap-$run-report.txt 2>/dev/null
		i=$((i + 1))
	done
	mv run/d3dx.ini.direct-heap-backup run/d3dx.ini
	cmp -s run/direct-heap-side.bmp run/direct-heap-reserve.bmp; same=$?
	cmp -s run/direct-heap-side.bmp run/direct-heap-direct.bmp; differ=$?
	if [ "${status[*]}" = "0 0 0" ] && [ "${copies[0]}" -gt 0 ] && [ "${copies[2]}" = 0 ] && [ $same = 0 ] && [ $differ = 1 ] \
	   && grep -q 'index the descriptor heap directly' run/direct-heap-direct-report.txt; then
		echo "direct-heap: OK (${copies[0]} mod draws with tables in the side heap without the flag, none with it)"
	else
		echo "direct-heap: FAILED (exit ${status[*]}; mod draws with tables in the side heap ${copies[*]}; reserve picture $same, flagged picture $differ)"; ok=0
	fi
}

run_bundle() {
	local out status got mode
	cp case/test.ini run/Mods/test.ini
	for mode in bundle bundle-initial; do
		out=$(cd run && timeout 50 ./harness.exe frames=900 test $mode dump=test-$mode.bmp 2>&1); status=$?
		got=$(echo "$out" | watched)
		if [ $status = 0 ] && [ "$got" = "$expect_test" ]; then
			echo "$mode: OK ($got)"
		else
			echo "$mode: FAILED (exit $status)"; echo "  expected: $expect_test"; echo "  got:      $got"; ok=0
		fi
	done
	rm -f run/Mods/test.ini
}

run_bundle_draws() {
	local a b
	cp case/test.ini run/Mods/test.ini
	(cd run && timeout 55 ./harness.exe frames=900 test bundle-draws dump=bundle-draws-on.bmp >bundle-draws.log 2>&1); a=$?
	rm -f run/Mods/test.ini
	(cd run && timeout 55 ./harness.exe frames=900 test bundle-draws dump=bundle-draws-off.bmp >>bundle-draws.log 2>&1); b=$?
	if [ "$a$b" = 00 ] && cmp -s run/bundle-draws-on.bmp run/bundle-draws-off.bmp; then
		echo "bundle-draws: OK"
	else
		echo "bundle-draws: FAILED (exit $a, $b)"; ok=0
	fi
}

run_dxil_sampler() {
	local a b same debug="" frames=60 args="" name="dxil-${1:+$1-}sampler"
	[ "${DX12_DEBUG:-0}" = 1 ] && debug=debug
	if [ "${DX12_GPU_DEBUG:-0}" = 1 ]; then debug=gpu-debug; frames=4; fi
	[ "${DX12_ROOTSIG11:-0}" = 1 ] && args=rootsig11
	[ "${DX12_ROOTSIG_GAP:-0}" = 1 ] && args=rootsig11-gap
	[ "${DX12_ROOTSIG12:-0}" = 1 ] && args=rootsig12
	[ "${DX12_HEAP_FULL:-0}" = 1 ] && args="$args heap=1000000"
	cp case/dxil-sampler.ini run/Mods/dxil-sampler.ini || { ok=0; return; }
	if [ -n "$1" ]; then
		[ "$1" = unbound ] || sed -i '/^dx12_match_registers = /a ps-t60 = ResourceDxilTexture' run/Mods/dxil-sampler.ini
		sed -i '/^dcl_sampler s15, mode_default$/a dcl_resource_texture2d (float,float,float,float) t60' run/Mods/dxil-sampler.ini
		sed -i '/^%zz_sample = /s/${texture}/%zz_d3dmigoto_t60/' run/Mods/dxil-sampler.ini
		printf '\n[ResourceDxilTexture]\nfilename = mod/test.dds\n' >> run/Mods/dxil-sampler.ini
	fi
	# The game's table then covers t60 and has textures of its own there; a
	# heap that holds a frame of such tables before the harness reuses them
	if [ "$1" = table ] || [ "$1" = unbound ]; then
		args="table=128 heap=262144 $args"
		name="dxil-texture-$1"
	fi
	(cd run && ./harness.exe dxil $debug $args frames=$frames dump=dxil-sampler-on.bmp >dxil-sampler-debug.log 2>&1); a=$?
	rm -f run/Mods/dxil-sampler.ini
	(cd run && ./harness.exe dxil $debug $args frames=$frames dump=dxil-sampler-off.bmp >>dxil-sampler-debug.log 2>&1); b=$?
	if [ "$1" = unbound ]; then
		cmp -s run/dxil-sampler-on.bmp run/dxil-sampler-off.bmp; same=$?
	else
		python check_dxil_iniparams.py run/dxil-sampler-on.bmp run/dxil-sampler-off.bmp; same=$?
	fi
	if [ "$a" = 0 ] && [ "$b" = 0 ] && [ "$same" = 0 ]; then
		echo "$name: OK"
	else
		echo "$name: FAILED (exit $a, $b)"; ok=0
		grep '^D3D12 debug error:' run/dxil-sampler-debug.log | head -5
	fi
}

run_dxil_sampler_states() {
	local a b debug="" frames=60
	if [ "${DX12_GPU_DEBUG:-0}" = 1 ]; then debug=gpu-debug; frames=4; fi
	cp case/dxil-sampler.ini run/Mods/dxil-sampler.ini || { ok=0; return; }
	sed -i '/^dx12_match_registers = /a ps-s15 = ResourceDxilSampler' run/Mods/dxil-sampler.ini
	printf '\n[ResourceDxilSampler]\ntype = SamplerState\nfilter = point\naddress = wrap\n' >> run/Mods/dxil-sampler.ini
	if [ "$1" = switch ]; then
		printf '\n[ResourceDxilSamplerLinear]\ntype = SamplerState\nfilter = linear\naddress = clamp\n\n[Constants]\nglobal $sampler_test_toggle = 0\n' >> run/Mods/dxil-sampler.ini
	fi
	(cd run && ./harness.exe dxil $debug frames=$frames dump=dxil-sampler-point.bmp >dxil-sampler-states.log 2>&1); a=$?
	if [ "$1" = switch ]; then
		sed -i '/^ps-s15 = ResourceDxilSampler$/c\if $sampler_test_toggle == 0\nps-s15 = ResourceDxilSampler\nelse\nps-s15 = ResourceDxilSamplerLinear\nendif\n$sampler_test_toggle = 1 - $sampler_test_toggle' run/Mods/dxil-sampler.ini
	else
		sed -i 's/^filter = point$/filter = linear/; s/^address = wrap$/address = clamp/' run/Mods/dxil-sampler.ini
	fi
	(cd run && ./harness.exe dxil $debug frames=$frames dump=dxil-sampler-linear.bmp >>dxil-sampler-states.log 2>&1); b=$?
	rm -f run/Mods/dxil-sampler.ini
	if [ "$a" = 0 ] && [ "$b" = 0 ] && python check_sampler_difference.py run/dxil-sampler-point.bmp run/dxil-sampler-linear.bmp; then
		echo "dxil-sampler-${1:-states}: OK"
	else
		echo "dxil-sampler-${1:-states}: FAILED (exit $a, $b)"; ok=0
		grep '^D3D12 debug error:' run/dxil-sampler-states.log | head -5
	fi
}

run_dxil_sampler_existing() {
	local a b debug="" frames=60
	if [ "${DX12_GPU_DEBUG:-0}" = 1 ]; then debug=gpu-debug; frames=4; fi
	cp case/dxil-sampler.ini run/Mods/dxil-sampler.ini || { ok=0; return; }
	(cd run && ./harness.exe dxil $debug frames=$frames dump=dxil-sampler-existing-off.bmp >dxil-sampler-existing.log 2>&1); a=$?
	sed -i '/^dx12_match_registers = /a ps-s0 = ResourceDxilSampler' run/Mods/dxil-sampler.ini
	printf '\n[ResourceDxilSampler]\ntype = SamplerState\nfilter = linear\naddress = clamp\n' >> run/Mods/dxil-sampler.ini
	(cd run && ./harness.exe dxil $debug frames=$frames dump=dxil-sampler-existing-on.bmp >>dxil-sampler-existing.log 2>&1); b=$?
	rm -f run/Mods/dxil-sampler.ini
	if [ "$a" = 0 ] && [ "$b" = 0 ] && cmp -s run/dxil-sampler-existing-off.bmp run/dxil-sampler-existing-on.bmp; then
		echo 'dxil-sampler-existing: OK'
	else
		echo "dxil-sampler-existing: FAILED (exit $a, $b)"; ok=0
		grep '^D3D12 debug error:' run/dxil-sampler-existing.log | head -5
	fi
}

run_custom_sampler_restore() {
	local mod=run/Mods/mod/mod.ini a b debug="" frames=60
	if [ "${DX12_GPU_DEBUG:-0}" = 1 ]; then debug=gpu-debug; frames=4; fi
	cp "$mod" "$mod.sampler-custom-backup" || { ok=0; return; }
	sed -i '/^\[TextureOverrideMesh100\]/,/^\[/{ /^ps-t0 = ResourceModDiffuse$/d; s/^drawindexed = auto$/run = CommandListSamplerCustom/; }' "$mod"
	cat case/sampler-custom.ini >> "$mod"
	cp case/sampler-custom-*.hlsl run/Mods/mod/
	(cd run && ./harness.exe dxil $debug frames=$frames dump=sampler-custom-explicit.bmp >sampler-custom.log 2>&1); a=$?
	sed -i '/^ps-s15 = ResourceSamplerLinear$/d' "$mod"
	(cd run && ./harness.exe dxil $debug frames=$frames dump=sampler-custom-restored.bmp >>sampler-custom.log 2>&1); b=$?
	mv "$mod.sampler-custom-backup" "$mod"
	rm -f run/Mods/mod/sampler-custom-*.hlsl
	if [ "$a" = 0 ] && [ "$b" = 0 ] && cmp -s run/sampler-custom-explicit.bmp run/sampler-custom-restored.bmp; then
		echo 'custom-sampler-restore: OK'
	else
		echo "custom-sampler-restore: FAILED (exit $a, $b)"; ok=0
		grep '^D3D12 debug error:' run/sampler-custom.log | head -5
	fi
}

blend_picture() {
	# blend_picture <name> <harness arguments>: the picture checksum, or
	# "exit N" (124 when it did not finish in time)
	local status
	(cd run && timeout 60 ./harness.exe "${@:2}" dump=blend-$1.bmp >blend-$1.out 2>&1); status=$?
	[ $status = 0 ] || { echo "exit $status"; return; }
	sed -n 's/^picture checksum //p' run/blend-$1.out
}

run_blend_stream() {
	local mod=run/Mods/mod/mod.ini frames=200 plain splain blend sblend red merged smerged explicit
	cp "$mod" "$mod.blend-backup" || { ok=0; return; }
	plain=$(blend_picture plain frames=$frames)
	splain=$(blend_picture stream-plain frames=$frames stream)
	red=$(blend_picture red frames=$frames red-only)
	sed -i '/^\[TextureOverrideMesh100\]/,/^\[/{ s/^drawindexed = auto$/run = CustomShaderBlendTest/; }' "$mod"
	printf '\n[CustomShaderBlendTest]\nblend = ADD BLEND_FACTOR INV_BLEND_FACTOR\nblend_factor[0] = 0.5\nblend_factor[1] = 0.5\nblend_factor[2] = 0.5\nblend_factor[3] = 1\ndrawindexed = auto\n' >> "$mod"
	blend=$(blend_picture blend frames=$frames)
	sblend=$(blend_picture stream-blend frames=$frames stream)
	printf '\nblend_state_merge = true\n' >> "$mod"
	merged=$(blend_picture merged frames=$frames red-only)
	smerged=$(blend_picture stream-merged frames=$frames red-only stream)
	printf '\nmask = 1\n' >> "$mod"
	explicit=$(blend_picture explicit frames=$frames red-only)
	mv "$mod.blend-backup" "$mod"
	if [[ "$merged" =~ ^[0-9a-f]+$ && "$red" =~ ^[0-9a-f]+$ ]] && [ "$merged" = "$smerged" ] && [ "$merged" = "$explicit" ] && [ "$merged" != "$red" ]; then
		echo "blend-merge: OK"
	else
		echo "blend-merge: FAILED (red $red, explicit $explicit, descriptor $merged, stream $smerged)"; ok=0
	fi
	if [[ "$plain" =~ ^[0-9a-f]+$ && "$blend" =~ ^[0-9a-f]+$ ]] && [ "$plain" = "$splain" ] && [ "$blend" = "$sblend" ] && [ "$blend" != "$plain" ]; then
		echo "blend-stream: OK"
	else
		echo "blend-stream: FAILED (description: $plain, blended $blend; stream: $splain, blended $sblend)"; ok=0
	fi
}

run_game_targets() {
	local name status=0
	for name in plain composite; do
		if [ "$name" = composite ]; then
			cp case/game-targets.ini case/game-targets.hlsl run/Mods/ || { ok=0; return; }
		fi
		(cd run && ./harness.exe frames=6 meshes=4 passes=1 gpu-debug dump="targets-$name.bmp") || status=1
	done
	rm -f run/Mods/game-targets.ini run/Mods/game-targets.hlsl
	if [ "$status" != 0 ]; then
		ok=0
		return
	fi
	python -I - <<'EOF' || ok=0
from pathlib import Path
from struct import unpack_from

def pixels(name):
    bmp = Path(f"run/targets-{name}.bmp").read_bytes()
    return bmp[unpack_from("<I", bmp, 10)[0]:]

plain, composite = pixels("plain"), pixels("composite")
assert len(plain) == len(composite) == 640 * 360 * 4
assert composite[0::4] == plain[0::4] and composite[1::4] == plain[1::4], "scene copy or game draw changed"
assert plain[2] != 255 and composite[2] == 255, "background was not tinted"
assert any(r != 255 and r == before and before != plain[2] for r, before in zip(composite[2::4], plain[2::4])), "game draw missing"
print("game-targets: OK")
EOF
}

run_bb_scope() {
	local status errors
	cp run/d3dx.ini run/d3dx.ini.keep || { ok=0; return; }
	cp case/bb-scope.ini run/Mods/bb-scope.ini || { ok=0; return; }
	sed -i 's/^;\?dx12_debug_layer *=.*/dx12_debug_layer = 1/; s/^log_level *=.*/log_level = info/' run/d3dx.ini
	rm -f run/d3d11_log.txt
	(cd run && timeout 60 ./harness.exe frames=300 dump=bb-scope.bmp >bb-scope.out 2>&1); status=$?
	cp run/d3d11_log.txt run/bb-scope.log 2>/dev/null
	rm -f run/Mods/bb-scope.ini
	mv run/d3dx.ini.keep run/d3dx.ini
	if [ $status != 0 ]; then
		echo "bb-scope: FAILED (exit $status)"; ok=0; return
	fi
	if ! grep -q 'dx12_debug_layer: debug layer enabled' run/bb-scope.log 2>/dev/null; then
		echo "bb-scope: FAILED, the D3D12 debug layer is not available (install Graphics Tools)"; ok=0; return
	fi
	errors=$(grep -c 'debug layer \(corruption\|error\)' run/bb-scope.log)
	if [ "$errors" = 0 ]; then
		echo "bb-scope: OK"
	else
		echo "bb-scope: FAILED ($errors debug layer errors or corruption messages, see run/bb-scope.log)"; ok=0
	fi
}

run_side() {
	local mod=run/Mods/mod/mod.ini name status one side nomod
	cp "$mod" "$mod.side-backup" || { ok=0; return; }
	sed -i '/^\[TextureOverrideMesh100\]/,/^\[/{ s/^ps-t0 = ResourceModDiffuse$/ResourceSideDiffuse = copy ResourceModDiffuse\nps-t0 = ResourceSideDiffuse/; }' "$mod"
	printf '\n[ResourceSideDiffuse]\n' >> "$mod"
	# nomod: the mesh left to the game, which the other pictures must not be
	for name in one side nomod; do
		[ $name = nomod ] && sed -i '/^\[TextureOverrideMesh100\]/,/^\[/{ s/^hash = .*/hash = 00000000/; }' "$mod"
		(cd run && timeout 60 ./harness.exe frames=600 $([ $name = side ] && echo side) dump=side-$name.bmp >side-$name.out 2>&1)
		status=$?
		if [ $status != 0 ]; then
			mv "$mod.side-backup" "$mod"; echo "side: FAILED ($name: exit $status)"; ok=0; return
		fi
		printf -v "$name" '%s' "$(sed -n 's/^picture checksum //p' run/side-$name.out)"
	done
	mv "$mod.side-backup" "$mod"
	if [[ "$one" =~ ^[0-9a-f]+$ && "$side" =~ ^[0-9a-f]+$ && "$nomod" =~ ^[0-9a-f]+$ ]] \
	   && [ "$one" = "$side" ] && [ "$one" != "$nomod" ]; then
		echo "side: OK"
	else
		echo "side: FAILED (one queue: $one, second queue: $side, without the mod: $nomod)"; ok=0
	fi
}

run_rename() {
	local mod=run/Mods/mod/mod.ini name status renamed one rename nomod
	cp "$mod" "$mod.rename-backup" || { ok=0; return; }
	for name in one rename nomod; do
		if [ $name = rename ]; then
			# The source has its contents in CPU memory (a constant buffer),
			# the copy a D3D12 resource. One copy line, run again after the
			# draw: it writes the buffer the game's list uses for that draw.
			sed -n '/^\[ResourceModPositions\]/,/^$/p' "$mod" | sed '/^$/d; s/^\[ResourceModPositions\]/[ResourceRenameSource]/' >> "$mod"
			printf 'bind_flags = vertex_buffer constant_buffer\n\n[ResourceRenamed]\nbind_flags = vertex_buffer\n\n' >> "$mod"
			printf '[CommandListRename]\nResourceRenamed = copy ResourceRenameSource\n' >> "$mod"
			sed -i 's/^vb0 = ResourceModPositions$/run = CommandListRename\nvb0 = ResourceRenamed/; s/^drawindexed = auto$/drawindexed = auto\nrun = CommandListRename/' "$mod"
		fi
		[ $name = nomod ] && sed -i 's/^hash = .*/hash = 00000000/' "$mod"
		# The count of renames is in dx12_report.txt, which only the hash
		# dump writes
		if [ $name = rename ]; then
			cp run/d3dx.ini run/d3dx.ini.rename-backup || { mv "$mod.rename-backup" "$mod"; ok=0; return; }
			sed -i 's/^;\?dx12_dump_hashes *=.*/dx12_dump_hashes = 1/' run/d3dx.ini
			rm -f run/dx12_report.txt
		fi
		(cd run && timeout 60 ./harness.exe frames=600 dump=rename-$name.bmp >rename-$name.out 2>&1)
		status=$?
		[ $name = rename ] && mv run/d3dx.ini.rename-backup run/d3dx.ini
		if [ $status != 0 ]; then
			mv "$mod.rename-backup" "$mod"; echo "rename: FAILED ($name: exit $status)"; ok=0; return
		fi
		printf -v "$name" '%s' "$(sed -n 's/^picture checksum //p' run/rename-$name.out)"
		[ $name = rename ] && renamed=$(grep -o '[0-9]* times a resource of a mod' run/dx12_report.txt 2>/dev/null \
			| awk '{ n += $1 } END { print n + 0 }')
	done
	mv "$mod.rename-backup" "$mod"
	if [[ "$one" =~ ^[0-9a-f]+$ && "$nomod" =~ ^[0-9a-f]+$ ]] && [ "$one" = "$rename" ] && [ "$one" != "$nomod" ] \
	   && [ "${renamed:-0}" -gt 0 ]; then
		echo "rename: OK ($renamed renames)"
	elif [ "${renamed:-0}" = 0 ]; then
		echo "rename: FAILED, nothing renamed (pictures: mod $one, with the copies $rename, without the mod $nomod)"; ok=0
	else
		echo "rename: FAILED (mod: $one, with the copies: $rename, without the mod: $nomod, $renamed renames)"; ok=0
	fi
}

run_rename_uav() {
	local mod=run/Mods/mod/mod.ini ini=run/d3dx.ini shader=run/Mods/mod/rename-uav.hlsl
	local name status renamed expected actual
	cp "$mod" "$mod.rename-uav-backup" || { ok=0; return; }
	if ! cp "$ini" "$ini.rename-uav-backup"; then
		rm "$mod.rename-uav-backup"
		ok=0
		return
	fi
	if sed -i '/^\[TextureOverrideMesh100\]/,/^\[/{ /^ps-t0 = ResourceModDiffuse$/d; s/^drawindexed = auto$/run = CommandListRenameUavDraw/; }' "$mod" \
		&& cat case/rename-uav.ini >> "$mod" \
		&& cp case/rename-uav.hlsl "$shader" \
		&& sed -i 's/^;\?dx12_dump_hashes *=.*/dx12_dump_hashes = 1/' "$ini"; then
		for name in expected actual; do
			if [ "$name" = actual ]; then
				sed -i 's/^global \$rename_uav_pin = 0$/global $rename_uav_pin = 1/' "$mod" || break
			fi
			rm -f run/dx12_report.txt
			(cd run && timeout 60 ./harness.exe frames=330 meshes=101 draw-from=100 passes=1 dump=rename-uav-$name.bmp >rename-uav-$name.out 2>&1)
			status=$?
			[ "$status" = 0 ] || { echo "rename-uav: $name exited $status"; break; }
			printf -v "$name" '%s' "$(sed -n 's/^picture checksum //p' "run/rename-uav-$name.out")"
		done
		renamed=$(grep -o '[0-9]* times a resource of a mod' run/dx12_report.txt 2>/dev/null \
			| awk '{ n += $1 } END { print n + 0 }')
	fi
	mv "$mod.rename-uav-backup" "$mod"
	mv "$ini.rename-uav-backup" "$ini"
	rm -f "$shader"
	if [[ "$expected" =~ ^[0-9a-f]+$ && "$expected" = "$actual" && "${renamed:-0}" -gt 0 ]]; then
		echo "rename-uav: OK ($renamed renames)"
	else
		echo "rename-uav: FAILED (without pin: ${expected:-?}, with pin: ${actual:-?}, ${renamed:-0} renames)"; ok=0
	fi
}

present_prepare() {
	# The mod of case/present.ini on the mesh, the log on for the counts,
	# fake_nvapi for markers=1
	local mod=run/Mods/mod/mod.ini
	[ -f bin/fake_nvapi/nvapi64.dll ] || { echo "no bin/fake_nvapi/nvapi64.dll: run build.bat first"; return 1; }
	mkdir -p run/fake_nvapi && cp bin/fake_nvapi/nvapi64.dll run/fake_nvapi/ || return 1
	cp "$mod" "$mod.present-backup" || return 1
	cp run/d3dx.ini run/d3dx.ini.present-backup || return 1
	sed -i '/^\[TextureOverrideMesh100\]/,/^\[/{ s/^ps-t0 = ResourceModDiffuse$/ps-t0 = ResourcePresentSum/; }' "$mod"
	cat case/present.ini >> "$mod"
	cp case/present-tint.hlsl case/present-sum.hlsl case/present-count.hlsl run/Mods/mod/
	sed -i 's/^log_level = disabled$/log_level = info/' run/d3dx.ini
}

present_restore() {
	local mod=run/Mods/mod/mod.ini
	mv "$mod.present-backup" "$mod"
	mv run/d3dx.ini.present-backup run/d3dx.ini
	rm -f run/Mods/mod/present-tint.hlsl run/Mods/mod/present-sum.hlsl run/Mods/mod/present-count.hlsl
}

present_mode() {
	# present_mode sum|bb|var: the texture the mesh shows
	#   sum  how often the compute shaders ran ($present_bb = 0)
	#   bb   the colour made of the frame count of [Present] ($present_bb = 1)
	#   var  the colour made of the count of CustomShaderPresentCount ($present_bb = 1)
	local bb=1 texture=Tint
	case $1 in sum) bb=0; texture=Sum ;; var) texture=Count ;; esac
	sed -i "s/^global \\\$present_bb = [01]\$/global \$present_bb = $bb/; s/^ps-t0 = ResourcePresent[A-Za-z]*\$/ps-t0 = ResourcePresent$texture/" run/Mods/mod/mod.ini
}

present_picture() {
	# present_picture <name> <harness arguments>: the picture checksum, or
	# "exit N" (124 when it did not finish in time); the output and the log
	# of the run go to run/present-<name>.*
	local status
	rm -f run/d3d11_log.txt
	(cd run && timeout 60 ./harness.exe "${@:2}" dump=present-$1.bmp >present-$1.out 2>&1); status=$?
	cp run/d3d11_log.txt run/present-$1.log 2>/dev/null
	[ $status = 0 ] || { echo "exit $status"; return; }
	sed -n 's/^picture checksum //p' run/present-$1.out
}

present_counts() {
	# present_counts <name>: the presents frame generation added that left
	# [Present] out and that ran it again, from the report of the first 5 s
	sed -n 's/.*Frame generation presents: \([0-9]*\) left \[Present\] out, \([0-9]*\) ran it again$/\1 \2/p' run/present-$1.log 2>/dev/null | head -1
}

run_present() {
	local frames=400 fail="" s0 s1 s5 snext l0 lnext b0 b1 b5 v0 v1 v5 skips reruns bskips breruns
	present_prepare || { present_restore 2>/dev/null; echo "present: FAILED to prepare the mod"; ok=0; return; }

	# The mesh shows how often the compute shaders ran
	present_mode sum
	s0=$(present_picture 0 frames=$frames)
	s1=$(present_picture 1 frames=$frames generated=1)
	s5=$(present_picture 5 frames=$frames generated=5)
	snext=$(present_picture next frames=$((frames + 1)))
	# Two draws a frame, the mod's mesh among them: every present is a frame
	l0=$(present_picture low frames=$frames meshes=101 draw-from=99 passes=1)
	lnext=$(present_picture lownext frames=$((frames + 1)) meshes=101 draw-from=99 passes=1)
	# Long enough for the report of the first 5 s
	present_picture long frames=4000 min-ms=6000 generated=1 >/dev/null
	read skips reruns <<< "$(present_counts long)"
	# Using the swap chain's buffer has repeats run [Present] again, which
	# leaves the variables and ini params as the frame did: the mesh shows
	# the colour made of the frame count
	present_mode bb
	b0=$(present_picture bb0 frames=$frames)
	b1=$(present_picture bb1 frames=$frames generated=1)
	b5=$(present_picture bb5 frames=$frames generated=5)
	present_picture bblong frames=4000 min-ms=6000 generated=1 >/dev/null
	read bskips breruns <<< "$(present_counts bblong)"
	# The same for a variable written in a custom shader section of [Present]
	present_mode var
	v0=$(present_picture var0 frames=$frames)
	v1=$(present_picture var1 frames=$frames generated=1)
	v5=$(present_picture var5 frames=$frames generated=5)

	present_restore

	for sum in "$s0" "$s1" "$s5" "$snext" "$l0" "$lnext" "$b0" "$b1" "$b5" "$v0" "$v1" "$v5"; do
		case $sum in ""|exit*) fail="$fail a run failed ($sum);" ;; esac
	done
	[ "$s0" != "$snext" ] || fail="$fail the picture does not show one frame more;"
	[ "$l0" != "$lnext" ] || fail="$fail with two draws a frame the picture does not show one frame more;"
	[ "$s0" = "$s1" ] && [ "$s0" = "$s5" ] || fail="$fail repeats ran the compute shaders again;"
	[ "$b0" = "$b1" ] && [ "$b0" = "$b5" ] || fail="$fail repeats that ran [Present] again changed what the frame left;"
	[ "$v0" = "$v1" ] && [ "$v0" = "$v5" ] || fail="$fail repeats that ran [Present] again changed a variable of its custom shader section;"
	if [ -z "$skips" ] || [ "$skips" -lt 100 ] || [ "$reruns" -gt 0 ]; then
		fail="$fail without bb: left out ${skips:-?}, ran again ${reruns:-?};"
	fi
	if [ -z "$breruns" ] || [ "$breruns" -lt 100 ] || [ "$bskips" -gt 0 ]; then
		fail="$fail with bb: left out ${bskips:-?}, ran again ${breruns:-?};"
	fi
	if [ -z "$fail" ]; then
		echo "present: OK (left out $skips times, with bb ran again $breruns times)"
	else
		echo "present: FAILED:$fail"; ok=0
	fi
}

run_present_gbv() {
	local m status errors fail=""
	present_prepare || { present_restore 2>/dev/null; echo "present-gbv: FAILED to prepare the mod"; ok=0; return; }
	sed -i 's/^log_level = info$/log_level = disabled/' run/d3dx.ini
	for m in sum bb; do
		present_mode $m
		(cd run && timeout 60 ./harness.exe gpu-debug frames=120 >present-gbv-$m.out 2>&1); status=$?
		errors=$(grep -c 'D3D12 debug error' run/present-gbv-$m.out)
		if [ "$errors" != 0 ]; then
			fail="$fail $m: $errors debug layer errors, see run/present-gbv-$m.out;"
		elif [ $status != 0 ]; then
			fail="$fail $m: exit $status, see run/present-gbv-$m.out (the debug layer needs Graphics Tools);"
		fi
	done
	present_restore
	if [ -z "$fail" ]; then
		echo "present-gbv: OK"
	else
		echo "present-gbv: FAILED:$fail"; ok=0
	fi
}

run_present_fg() {
	# run_present_fg <check name> sum|bb|var: the pictures of present_mode
	# with generated=1 and 5 made the ways frame generation makes them
	# (harness.cpp generated_thread, interleave, queue2, markers), each
	# against the picture of generated=0
	local check=$1 mode=$2 frames=400 fail="" base option option_list g name sum args part
	present_prepare || { present_restore 2>/dev/null; echo "$check: FAILED to prepare the mod"; ok=0; return; }
	present_mode $mode
	base=$(present_picture fg-$mode-0 frames=$frames)
	case $base in ""|exit*) fail="$fail generated=0 failed ($base);"; option_list="" ;; *) option_list="generated_thread queue2 markers interleave+markers generated_thread+markers" ;; esac
	for option in $option_list; do
		for g in 1 5; do
			name=fg-$mode-${option//+/-}-$g
			args=()
			for part in ${option//+/ }; do args+=("$part=1"); done
			sum=$(present_picture $name frames=$frames generated=$g "${args[@]}")
			case $sum in
			""|exit*) fail="$fail $option generated=$g failed ($sum);" ;;
			"$base") ;;
			*) fail="$fail $option generated=$g gives another picture;" ;;
			esac
			grep -q '^frame .* drew to back buffer' run/present-$name.out &&
				fail="$fail $option generated=$g presented another buffer than it drew to;"
			if [[ $option == *markers* ]] && ! grep -q "^  markers: $frames PRESENT_START markers of $frames frames reached" run/present-$name.out; then
				fail="$fail markers=1 generated=$g: $(sed -n 's/^  markers: //p' run/present-$name.out | head -1);"
			fi
		done
	done
	present_restore
	if [ -z "$fail" ]; then
		echo "$check: OK"
	else
		echo "$check: FAILED:$fail"; ok=0
	fi
}

run_ref() {
	[ -x ref/harness.exe ] && [ -f ref/d3d11.dll ] || { echo "ref: FAILED, no ref folder: setup.sh ref <older d3d11.dll>"; ok=0; return; }
	for dir in run ref; do
		cp case/test.ini $dir/Mods/test.ini
	done
	compare test 900 test test.bmp
	rm -f run/Mods/test.ini ref/Mods/test.ini
	compare mod 1300 "" mod.bmp
	# v11.16: with a CBV in every draw's table (harness.cpp, table_cbv),
	# which the tables copied for the mod get from the shim's records
	compare mod-tablecbv 1300 tablecbv mod-tablecbv.bmp
	# The same with a heap of the size ZZZ makes, which leaves no room for
	# a reserve: the copies go to the side heap, the game's tables as well
	compare mod-tablecbv-side 1300 "tablecbv heap=1000000" mod-tablecbv-side.bmp
}

run_tablecbv() {
	# v11.16: the CBV in every draw's table (harness.cpp, table_cbv) shows
	# in the picture of the mod in case/Mods, and the tables copied for the
	# mod have it made from the shim's records rather than its mirror (the
	# dx12_report line, which needs dx12_dump_hashes). ref compares that
	# picture with the ref folder's.
	local plain cbv made
	plain=$(cd run && ./harness.exe frames=1300 dump=mod-plain.bmp 2>&1 | grep "^picture checksum")
	cp run/d3dx.ini run/d3dx.ini.keep
	sed -i "s/^;\?dx12_dump_hashes *=.*/dx12_dump_hashes = 1/" run/d3dx.ini
	cbv=$(cd run && ./harness.exe frames=1300 tablecbv dump=mod-tablecbv.bmp 2>&1 | grep "^picture checksum")
	mv run/d3dx.ini.keep run/d3dx.ini
	made=$(grep -o "([0-9]* of them CBVs made from their records)" run/dx12_report.txt | tr -dc '0-9\n' | sort -n | tail -1)
	if [ -n "$plain" ] && [ -n "$cbv" ] && [ "$plain" != "$cbv" ] && [ "${made:-0}" -gt 0 ]; then
		echo "tablecbv: OK ($made CBVs made from records in 300 frames; $cbv)"
	else
		echo "tablecbv: FAILED (plain [$plain], tablecbv [$cbv], CBVs made from records: ${made:-none})"; ok=0
	fi
}

filter_picture() {
	# filter_picture <name> <lines>: the picture checksum of test with <lines>
	# in place of the skip of the meshes drawn with texture 40
	python -I - case/test.ini run/Mods/test.ini "$2" <<'EOF'
import sys
source, target, body = sys.argv[1:]
text = open(source, encoding="utf-8").read()
old = "hash = b090e28e\nhandling = skip\n"
assert old in text
text = text.replace(old, "hash = b090e28e\n" + body, 1)
text += "\n[ResourceFilterTex]\nfilename = mod/test.dds\n\n[FilterTest]\nmatch_dhash = 1042084108210420\n\n[FilterTexture40]\nmatch_format = R8G8B8A8_UNORM\nmatch_confidence = 1\nmatch_dhash = 000100ff003fffff\n"
open(target, "w", encoding="utf-8").write(text)
EOF
	[ $? = 0 ] || return
	(cd run && ./harness.exe frames=${3:-900} test ${4:-} dump=filter-$1.bmp 2>&1) | grep "^picture checksum"
	rm -f run/Mods/test.ini
}

video_picture() {
	# video_picture <name> <resource>: the picture of frame 60 with the mod's
	# mesh drawn with that texture, to run/video-<name>.bmp
	local status debug=""
	[ "${DX12_DEBUG:-0}" = 1 ] && debug=debug
	sed -i "/^\[TextureOverrideMesh100\]/,/^\[/{ s/^ps-t0 = Resource[A-Za-z]*\$/ps-t0 = $2/; }" run/Mods/mod/mod.ini
	rm -f run/d3d11_log.txt
	(cd run && timeout 60 ./harness.exe frames=60 dump=video-$1.bmp $debug >video-$1.out 2>&1); status=$?
	cp run/d3d11_log.txt run/video-$1.log 2>/dev/null
	return $status
}

run_video() {
	local mod=run/Mods/mod/mod.ini fail="" result
	cp "$mod" "$mod.video-backup" || { echo "video: FAILED to prepare the mod"; ok=0; return; }
	cp ../video/case/frames.mp4 run/Mods/mod/ && python -I check_video.py dds run/Mods/mod || fail="the files could not be made"
	cat >> "$mod" <<'EOF2'

[ResourceVideoFrames]
type = Video
filename = frames.mp4
clock = frame_number
loop = 0
sync = 1
color_space = Linear

[ResourceVideoLast]
filename = video-last.dds

[ResourceVideoFirst]
filename = video-first.dds
EOF2
	if [ -z "$fail" ]; then
		video_picture video ResourceVideoFrames && video_picture last ResourceVideoLast \
			&& video_picture first ResourceVideoFirst || fail="a run failed, see run/video-*.out"
	fi
	[ -z "$fail" ] && { result=$(python -I check_video.py compare run/video-video.bmp run/video-last.bmp run/video-first.bmp) || fail="$result"; }
	mv "$mod.video-backup" "$mod"
	rm -f run/Mods/mod/frames.mp4 run/Mods/mod/video-last.dds run/Mods/mod/video-first.dds
	if [ -z "$fail" ]; then
		echo "video: OK ($result)"
	else
		echo "video: FAILED, $fail"; ok=0
	fi
}

run_filter() {
	local base leak got
	base=$(filter_picture base "")
	leak=$(filter_picture leak "ps-t0 = ResourceFilterTex
")
	if [ -z "$base" ] || [ "$base" = "$leak" ]; then
		echo "filter: FAILED, no difference to tell: base [$base] leak [$leak]"; ok=0; return
	fi
	local direct original mode fixture
	for mode in "" queue2=1; do
		direct=$(filter_picture direct "ps-t0 = ResourceFilterTex
" 240 "$mode")
		original=$(filter_picture original "" 240 "$mode")
		got=$(filter_picture dhash "if ps-t0->HammingDistance(FilterTexture40) == 0
    ps-t[FilterTexture40] = ref ResourceFilterTex
endif
" 240 "$mode")
		if [ -n "$original" ] && [ -n "$direct" ] && [ "$got" = "$direct" ] && [ "$got" != "$original" ]; then
			echo "filter: OK (matched texture 40, ${mode:-single queue})"
		else
			echo "filter: FAILED, texture 40 $mode: want [$direct], got [$got]"; ok=0
		fi
	done
	local ini=run/d3dx.ini
	cp "$ini" "$ini.dhash" || { ok=0; return; }
	sed -i '/^\[Rendering\]/a dhash_allow_rehash = 1' "$ini"
	for fixture in bc5-clamp bc5-streamed dhash-rt dhash-uav dhash-uav-mip bc5-tiles bc5-mip bc7-mip bc5-refresh bc5-placed; do
		local digest=3c3c3c3c3c3c3c3c
		case "$fixture" in
			bc7-mip) digest=000700010000ffff ;;
			bc5-tiles|bc5-refresh) digest=000000000000ffff ;;
			dhash-rt|dhash-uav|dhash-uav-mip) digest=ffff00000000ffff ;;
		esac
		local matched=$(filter_picture "$fixture-match" "if ps-t1->HammingDistance(FilterExpected) == 0
    ps-t0 = ResourceFilterTex
endif

[FilterExpected]
match_dhash = $digest
" 240 "$fixture")
		local replaced=$(filter_picture "$fixture-replaced" "ps-t0 = ResourceFilterTex
" 240 "$fixture")
		local original=$(filter_picture "$fixture-original" "" 240 "$fixture")
		if [ -n "$original" ] && [ "$matched" = "$replaced" ] && [ "$original" != "$replaced" ]; then
			echo "filter: OK ($fixture)"
		else
			echo "filter: FAILED, $fixture original [$original], want [$replaced], got [$matched]"; ok=0
		fi
	done
	for fixture in bc5-region-partial bc5-partial bc5-copy-partial bc5-split bc5-alias bc5-overwrite; do
		local partial=$(filter_picture partial "if ps-t1->HammingDistance(FilterTest) == -1
    ps-t0 = ResourceFilterTex
endif
" 240 "$fixture")
		local partial_direct=$(filter_picture partial-direct "ps-t0 = ResourceFilterTex
" 240 "$fixture")
		if [ -n "$partial" ] && [ "$partial" = "$partial_direct" ]; then
			echo "filter: OK ($fixture has unknown distance)"
		else
			echo "filter: FAILED, $fixture: want [$partial_direct], got [$partial]"; ok=0
		fi
	done
	mv "$ini.dhash" "$ini"
	python -I - <<'EOF' || ok=0
from pathlib import Path
import shutil
import subprocess
import tempfile

with tempfile.TemporaryDirectory(dir="run") as folder:
    root = Path(folder).resolve()
    for file in ("harness.exe", "d3d11.dll", "d3dcompiler_47.dll", "dxcompiler.dll", "dxil.dll", "SPIRV-Tools-shared.dll"):
        shutil.copyfile(Path("run") / file, root / file)
    (root / "d3dx.ini").write_text("""[System]
check_foreground_window = 0
[Hunting]
hunting = 1
analyse_frame = NO_VK_F24
""", encoding="utf-8")
    subprocess.run([root / "harness.exe", "frames=30", "meshes=64", "passes=2", "test", "bc5-between-draws"],
                   cwd=root, check=True, timeout=60)
    logs = list(root.glob("FrameAnalysis-*/log.txt"))
    assert logs, "missing frame analysis"
    for log in logs:
        lines = log.read_text().splitlines()
        assert any("ps-t0=b090e28e " in line and "dhash=000100ff003fffff" in line for line in lines), "texture 40 dHash"
        before, after, next_list_t1, next_list_t0 = [line for line in lines if "8x8 format=83 " in line]
        assert "ps-t1=" in before and "dhash=" not in before, before
        for line in (after, next_list_t1, next_list_t0):
            assert "dhash=000000000000ffff" in line, line
    print("filter: OK (frame analysis across a texture overwrite without a texture dump)")
EOF
	got=$(filter_picture restore "run = SnapshotInitialTextures
ps-t0 = ResourceFilterTex
ps-t[FilterTest] = ref ResourceFilterTex
run = RestoreInitialTextures
")
	if [ "$got" = "$base" ]; then
		echo "filter: OK (restore shows the game's texture)"
	else
		echo "filter: FAILED, restore: want [$base], got [$got]"; ok=0
	fi
}

# local change 2026-12-08 (h1): framedump-shaders, see the head of this file. The harness keeps the
# FrameAnalysis folder in run until the next run of this check.
run_framedump_shaders() {
	local status got
	cp run/d3dx.ini run/d3dx.ini.framedump-backup || { ok=0; return; }
	sed -i 's/^hunting = 0$/hunting = 1/' run/d3dx.ini
	if ! grep -q '^hunting = 1$' run/d3dx.ini || ! grep -q '^analyse_frame = no_modifiers VK_F8$' run/d3dx.ini; then
		mv run/d3dx.ini.framedump-backup run/d3dx.ini
		echo "framedump-shaders: FAILED, run/d3dx.ini has no hunting = 0 / analyse_frame = no_modifiers VK_F8 to use: run setup.sh again"; ok=0; return
	fi
	rm -rf run/FrameAnalysis-* run/rootsig.bin
	(cd run && ./harness.exe dxil rootconst tablecbv frames=600 fake-key=0x77 keyframe=300 >framedump-shaders.log 2>&1); status=$?
	mv run/d3dx.ini.framedump-backup run/d3dx.ini
	got=$(python - run 2>&1 <<'EOF'
import glob, os, re, sys

def fnv1a_64(data):	# FNV-1a 64, of the root signature
	h = 0xcbf29ce484222325
	for c in data:
		h = ((h ^ c) * 0x100000001b3) & 0xffffffffffffffff
	return h

def fnv_64_buf(data):	# util.h: FNV-1 from 0, the loader's shader hash
	h = 0
	for c in data:
		h = ((h * 0x100000001b3) & 0xffffffffffffffff) ^ c
	return h

run = sys.argv[1]
folders = glob.glob(os.path.join(run, 'FrameAnalysis-*'))
if len(folders) != 1 or not os.path.isfile(os.path.join(run, 'rootsig.bin')):
	sys.exit('%u FrameAnalysis folders in run (one wanted), rootsig.bin %s' % (len(folders),
		'there' if os.path.isfile(os.path.join(run, 'rootsig.bin')) else 'missing'))
folder = folders[0]
signature = 'root signature %016x' % fnv1a_64(open(os.path.join(run, 'rootsig.bin'), 'rb').read())
want_b = ['ps-b0: root CBV, parameter 0', 'ps-b1: root constants, parameter 2', 'ps-b2: table, parameter 1, offset 4',
	'vs-b0: root CBV, parameter 0']
draws, draw = [], None
for line in open(os.path.join(folder, 'log.txt'), encoding='ascii', errors='replace').read().splitlines():
	if re.match(r'\d{6} Draw', line):
		draw = [line[:6]]
		draws.append(draw)
	elif draw is not None and line.startswith('       '):
		draw.append(line.strip())
	else:
		draw = None
problems, files, seen = [], {}, {}
for draw in draws:
	number, lines = draw[0], draw[1:]
	if [l for l in lines if l.startswith('root signature')] != [signature]:
		problems.append('%s: %s' % (number, [l for l in lines if l.startswith('root signature')] or 'no root signature line'))
	got_b = sorted(l for l in lines if re.match(r'(vs|ps)-b\d+:', l))
	if got_b != want_b:
		problems.append('%s: b registers %s' % (number, got_b))
	for l in lines:
		m = re.fullmatch(r'(vs|hs|ds|gs|ps)=([0-9a-f]{16}) (written to (\S+)|not kept \(no bytes\))', l)
		if not m:
			continue
		if m.group(2) in seen:
			problems.append('%s: %s again (first at %s)' % (number, m.group(2), seen[m.group(2)]))
		seen[m.group(2)] = number
		if not m.group(4):
			problems.append('%s: %s' % (number, l))
		elif m.group(4) != '%s-%s.dxil' % (m.group(2), m.group(1)):
			problems.append('%s: %s is not %s-%s.dxil' % (number, m.group(4), m.group(2), m.group(1)))
		else:
			files[m.group(4)] = m.group(2)
	for stage, shader in re.findall(r'(vs|hs|ds|gs|ps)=([0-9a-f]{16})', next((l for l in lines if re.fullmatch(r'(\w\w=[0-9a-f]{16}-?)+', l)), '')):
		if shader not in seen:
			problems.append('%s: %s=%s not written before' % (number, stage, shader))
for name, shader in files.items():
	path = os.path.join(folder, name)
	data = open(path, 'rb').read() if os.path.isfile(path) else None
	if data is None or fnv_64_buf(data) != int(shader, 16) or data[:4] != b'DXBC' or b'DXIL' not in data:
		problems.append('%s: %s' % (name, 'missing' if data is None else 'not the DXIL of that hash'))
on_disk = sorted(f for f in os.listdir(folder) if re.fullmatch(r'[0-9a-f]{16}-\w\w\.dx(il|bc)', f))
if on_disk != sorted(files):
	problems.append('shader files on disk %u, written lines %u' % (len(on_disk), len(files)))
ps = sum(name.endswith('-ps.dxil') for name in files)
vs = sum(name.endswith('-vs.dxil') for name in files)
if not draws or not ps or not vs:
	problems.append('%u draws, %u ps and %u vs files' % (len(draws), ps, vs))
if problems:
	sys.exit('%u problems, the first: %s' % (len(problems), '; '.join(problems[:4])))
print('OK: %u draws, %u shader files (%u ps, %u vs) each hashing to its name, %s (FNV-1a 64 of rootsig.bin) and %s under every draw'
	% (len(draws), len(files), ps, vs, signature, '; '.join(want_b)))
EOF
)
	if [ $status = 0 ] && [ "${got%%:*}" = OK ]; then
		echo "framedump-shaders: $got"
	else
		echo "framedump-shaders: FAILED (exit $status) $got"; ok=0
	fi
}

# local change 2026-12-09 (h2): compiled-ps-file and compiled-dxbc-in-dxil, see the head of this file.
# compiled_prepare: the scene of custom-sampler-restore in run/Mods/mod/mod.ini, with log_level = info in
# run/d3dx.ini; both files are backed up first, and compiled_restore puts them back and removes the
# sampler-custom-* files of run/Mods/mod (the HLSL and the compiled files; since v23, on his v3.2.0, the
# loader caches compiled HLSL under ShaderCache\Shaders\v2, not as .bin files next to it).
# The pictures, outputs and logs of the runs stay in run as compiled-<name>.*, as other checks leave theirs.
compiled_prepare() {
	local mod=run/Mods/mod/mod.ini
	cp "$mod" "$mod.compiled-backup" && cp run/d3dx.ini run/d3dx.ini.compiled-backup || return 1
	sed -i '/^\[TextureOverrideMesh100\]/,/^\[/{ /^ps-t0 = ResourceModDiffuse$/d; s/^drawindexed = auto$/run = CommandListSamplerCustom/; }' "$mod"
	cat case/sampler-custom.ini >> "$mod"
	cp case/sampler-custom-*.hlsl run/Mods/mod/ || return 1
	sed -i 's/^log_level = disabled$/log_level = info/' run/d3dx.ini
	grep -q '^log_level = info$' run/d3dx.ini
}

compiled_restore() {
	local mod=run/Mods/mod/mod.ini
	[ -f "$mod.compiled-backup" ] && mv "$mod.compiled-backup" "$mod"
	[ -f run/d3dx.ini.compiled-backup ] && mv run/d3dx.ini.compiled-backup run/d3dx.ini
	rm -f run/Mods/mod/sampler-custom-*
}

compiled_compile() {
	# harness.exe compile-ps= for both pixel shaders of the scene: sampler-custom-left/right.dxil and .dxbc
	# next to the HLSL; prints the exit status, the output goes to run/compiled-compile.out
	(cd run && timeout 60 ./harness.exe compile-ps=Mods/mod/sampler-custom-left.hlsl \
		&& timeout 60 ./harness.exe compile-ps=Mods/mod/sampler-custom-right.hlsl) >run/compiled-compile.out 2>&1
	echo $?
}

compiled_run() {
	# compiled_run <name>: the scene as mod.ini has it now, its picture run/compiled-<name>.bmp; the
	# loader's log and dx12_report.txt of the run kept as run/compiled-<name>.log and .report (the
	# picture, log and report of an earlier run removed first); prints the exit status
	local status
	rm -f run/d3d11_log.txt run/dx12_report.txt run/compiled-$1.bmp run/compiled-$1.log run/compiled-$1.report
	(cd run && timeout 60 ./harness.exe dxil frames=60 dump=compiled-$1.bmp >compiled-$1.out 2>&1); status=$?
	cp run/d3d11_log.txt run/compiled-$1.log 2>/dev/null
	cp run/dx12_report.txt run/compiled-$1.report 2>/dev/null
	echo $status
}

compiled_stars() {
	# compiled_stars <name>: the distinct *** lines of run <name>'s log and report, with hex numbers (0x...
	# and runs of 8 or more hex digits: pointers, hashes) written as #
	cat run/compiled-$1.log run/compiled-$1.report 2>/dev/null | tr -d '\r' | grep -a '\*\*\*' |
		sed -E 's/0x[0-9a-fA-F]+/0x#/g; s/[0-9a-fA-F]{8,}/#/g' | sort -u
}

run_compiled_ps_file() {
	local mod=run/Mods/mod/mod.ini a b c compile side fail="" new
	compiled_prepare || { compiled_restore; echo "compiled-ps-file: FAILED to prepare the scene"; ok=0; return; }
	a=$(compiled_run hlsl)
	compile=$(compiled_compile)
	sed -i 's/^ps = \(sampler-custom-[a-z]*\)\.hlsl$/ps = \1.dxil/' "$mod"
	b=$(compiled_run dxil)
	sed -i '/^ps = sampler-custom-[a-z]*\.dxil$/d' "$mod"
	c=$(compiled_run game-ps)
	compiled_restore
	[ "$a$compile$b$c" = 0000 ] || fail="$fail exit: hlsl $a, compile-ps $compile, dxil $b, without ps $c;"
	[ -f run/compiled-hlsl.log ] || fail="$fail the HLSL run wrote no d3d11_log.txt;"
	cmp -s run/compiled-hlsl.bmp run/compiled-dxil.bmp || fail="$fail the picture of the .dxil files is not that of the HLSL;"
	cmp -s run/compiled-hlsl.bmp run/compiled-game-ps.bmp && fail="$fail the picture of the HLSL is that of the game's ps;"
	for side in left right; do
		grep -a -q "Loaded compiled shader: .*sampler-custom-$side\.dxil (DXIL, [0-9]* bytes)" run/compiled-dxil.log 2>/dev/null ||
			fail="$fail no Loaded compiled shader line for sampler-custom-$side.dxil;"
	done
	new=$(comm -13 <(compiled_stars hlsl) <(compiled_stars dxil))
	[ -z "$new" ] || fail="$fail *** lines the HLSL run has not: $(echo "$new" | head -3 | tr '\n' '|');"
	if [ -z "$fail" ]; then
		echo "compiled-ps-file: OK (the .dxil files draw the picture of the HLSL, which is not that of the game's ps; $(sed -n 's/.*Loaded compiled shader: .*\(sampler-custom-[a-z]*\.dxil (DXIL, [0-9]* bytes)\).*/\1/p' run/compiled-dxil.log | tr -d '\r' | sort -u | tr '\n' ' ')loaded; no *** line the HLSL run has not)"
	else
		echo "compiled-ps-file: FAILED:$fail"; ok=0
	fi
}

run_compiled_dxbc_in_dxil() {
	local mod=run/Mods/mod/mod.ini d c compile side count refused fail="" new
	compiled_prepare || { compiled_restore; echo "compiled-dxbc-in-dxil: FAILED to prepare the scene"; ok=0; return; }
	compile=$(compiled_compile)
	sed -i 's/^ps = \(sampler-custom-[a-z]*\)\.hlsl$/ps = \1.dxbc/' "$mod"
	d=$(compiled_run dxbc)
	sed -i '/^ps = sampler-custom-[a-z]*\.dxbc$/d' "$mod"
	c=$(compiled_run dxbc-game-ps)
	compiled_restore
	[ "$compile$d$c" = 000 ] || fail="$fail exit: compile-ps $compile, dxbc $d, without ps $c;"
	[ -f run/compiled-dxbc-game-ps.log ] || fail="$fail the run without ps wrote no d3d11_log.txt;"
	refused=$(grep -a -c "is DXBC, which cannot share a pipeline with the game's DXIL shaders" run/compiled-dxbc.log 2>/dev/null)
	for side in left right; do
		grep -a -q "Loaded compiled shader: .*sampler-custom-$side\.dxbc (DXBC, [0-9]* bytes)" run/compiled-dxbc.log 2>/dev/null ||
			fail="$fail no Loaded compiled shader line for sampler-custom-$side.dxbc;"
		count=$(grep -a -c "^Compiled shader .*sampler-custom-$side\.dxbc is DXBC, which cannot share a pipeline with the game's DXIL shaders: the draw keeps the game's ps" run/compiled-dxbc.log 2>/dev/null)
		[ "$count" = 1 ] || fail="$fail the refusal of sampler-custom-$side.dxbc ${count:-0} times (once wanted);"
	done
	[ "$refused" = 2 ] || fail="$fail ${refused:-0} refusal lines (2 wanted);"
	cmp -s run/compiled-dxbc.bmp run/compiled-dxbc-game-ps.bmp || fail="$fail the picture is not that of the game's ps;"
	new=$(comm -13 <(compiled_stars dxbc-game-ps) <(compiled_stars dxbc))
	[ -z "$new" ] || fail="$fail *** lines the run without ps has not: $(echo "$new" | head -3 | tr '\n' '|');"
	if [ -z "$fail" ]; then
		echo "compiled-dxbc-in-dxil: OK (both .dxbc files loaded as DXBC and each refused once, the picture is that of the game's ps, no *** line the run without ps has not)"
	else
		echo "compiled-dxbc-in-dxil: FAILED:$fail"; ok=0
	fi
}

# local change 2026-12-09 (h2): game-skin-ps, see the head of this file. game_skin_ini <t7> <null> writes the
# port's ini to run/Mods/game-skin/game-skin.ini. In the CustomShader, <t7> 1 gives the line ps-t7 = ps-t8 (the
# port), f gives ps-t7 = a texture from the file test.dds (the control that the mod's own views reach its draw), and
# 0 no t7 line; <null> 1 gives ps-t7 = null after its run. The index buffer's hash is the one harness.cpp forges for
# it (GAME_IB_HASH).
game_skin_ini() {
	{
		printf '[ShaderOverrideGameVs]\nhash = af122928234ff1c4\nchecktextureoverride = ib\n\n'
		printf '[ShaderOverrideGamePs]\nhash = 854b8644492edace\nfilter_index = 8520\n\n'
		printf '[TextureOverrideGameIb]\nhash = 5ca1ab1e\nif ps == 8520\n\trun = CustomShaderGameSkin\n'
		[ "$2" = 1 ] && printf '\tps-t7 = null\n'
		printf 'endif\n\n[CustomShaderGameSkin]\nps = cc3cfeab0aeca88d-ps.dxil\n'
		[ "$1" = 1 ] && printf 'ps-t7 = ps-t8\n'
		[ "$1" = f ] && printf 'ps-t7 = ResourceGameSkinFile\n'
		printf 'drawindexed = auto\n'
		[ "$1" = f ] && printf '\n[ResourceGameSkinFile]\nfilename = test.dds\n'
	} > run/Mods/game-skin/game-skin.ini
}

# game_skin_run <name>: harness.exe dxil game-vs= game-ps= for 320 frames (the report's counts lines come every
# 300); its output, log and report kept as run/game-skin-<name>.out, .log and .report; prints the exit status
game_skin_run() {
	local status
	rm -f run/d3d11_log.txt run/dx12_report.txt run/game-skin-$1.out run/game-skin-$1.log run/game-skin-$1.report
	(cd run && timeout 120 ./harness.exe dxil frames=320 game-vs=af122928234ff1c4-vs.dxil \
		game-ps=854b8644492edace-ps.dxil >game-skin-$1.out 2>&1); status=$?
	cp run/d3d11_log.txt run/game-skin-$1.log 2>/dev/null
	cp run/dx12_report.txt run/game-skin-$1.report 2>/dev/null
	echo $status
}

# game_skin_t7 <name>: what the report of run <name> has for t7 of the mod's draws, from the "ps textures" line
# after each "Mod draw" line with the mod's ps (the view the mod bound there, not what the GPU read), and the
# registers the "Mod draw" line lists as the mod's
game_skin_t7() {
	tr -d '\r' < run/game-skin-$1.report | grep -a -A1 'Mod draw: .* ps cc3cfeab0aeca88d (the mod.s)' |
		sed -n 's/.*\(Textures of the mod at ps-t.*\)/\1/p; s/.*ps textures of .*\( t7 [^,]*\),.*/t7:\1/p' | sort -u | tr '\n' ';'
}

# game_skin_tables <name>: the descriptor tables the report of run <name> says were copied for views of the mods
# (its last "Descriptor tables copied:" line: those in the game's reserve plus those in the side heap for mods)
game_skin_tables() {
	tr -d '\r' < run/game-skin-$1.report | grep -a 'Descriptor tables copied:' | tail -1 |
		sed -n 's/.*Descriptor tables copied: \([0-9]*\) in the game.s reserve, \([0-9]*\) in the side heap for mods.*/\1 \2/p' |
		awk '{ print $1 + $2 }'
}

run_game_skin_ps() {
	local dir="${DX12_GAME_SHADERS:-}" f status counts made want stars fail='' full copy null tables tables_none tables_file
	for f in af122928234ff1c4-vs.dxil 854b8644492edace-ps.dxil cc3cfeab0aeca88d-ps.dxil; do
		[ -n "$dir" ] && [ -f "$dir/$f" ] || { echo 'game-skin-ps: set DX12_GAME_SHADERS'; ok=0; return; }
	done
	[ ! -e run/Mods.game-skin-backup ] || { echo 'game-skin-ps: FAILED: run/Mods.game-skin-backup is left from a run before'; ok=0; return; }
	mv run/Mods run/Mods.game-skin-backup && mkdir -p run/Mods/game-skin && cp run/d3dx.ini run/d3dx.ini.game-skin-backup || { ok=0; return; }
	cp "$dir/af122928234ff1c4-vs.dxil" "$dir/854b8644492edace-ps.dxil" run/
	cp "$dir/cc3cfeab0aeca88d-ps.dxil" case/Mods/mod/test.dds run/Mods/game-skin/
	sed -i 's/^;dx12_dump_hashes = 1/dx12_dump_hashes = 1/; s/^log_level = disabled$/log_level = info/' run/d3dx.ini

	game_skin_ini 1 1; status=$(game_skin_run port)
	game_skin_ini 0 1; game_skin_run no-copy >/dev/null
	game_skin_ini 1 0; game_skin_run no-null >/dev/null
	game_skin_ini f 1; game_skin_run file >/dev/null

	rm -f run/af122928234ff1c4-vs.dxil run/854b8644492edace-ps.dxil
	rm -rf run/Mods
	mv run/Mods.game-skin-backup run/Mods
	mv run/d3dx.ini.game-skin-backup run/d3dx.ini

	counts=$(tr -d '\r' < run/game-skin-port.report | grep -a 'Mod draws with shaders of their own:' | tail -1)
	made=$(echo "$counts" | sed -n 's/.*of their own: \([0-9]*\) made with them.*/\1/p')
	want=$(echo "$counts" | sed -n 's/.*, \([0-9]*\) with the game.s for want of a pipeline.*/\1/p')
	stars=$(cat run/game-skin-port.log run/game-skin-port.report 2>/dev/null | tr -d '\r' |
		grep -a -e '\*\*\* No reflection' -e "\*\*\* A mod's draw was made with the game's shaders instead" | sort -u)
	[ "$status" = 0 ] || fail="$fail exit $status;"
	grep -aq '^game pipeline made: vs af122928234ff1c4 ps 854b8644492edace ' run/game-skin-port.out || fail="$fail no game pipeline line with the two hashes;"
	grep -aq 'Mod draw: .* ps cc3cfeab0aeca88d (the mod.s)' run/game-skin-port.report || fail="$fail no Mod draw line with ps cc3cfeab0aeca88d (the mod's);"
	[ -n "$made" ] && [ "$made" -ge 1 ] && [ "$want" = 0 ] || fail="$fail counts: ${counts:-no counts line};"
	[ -z "$stars" ] || fail="$fail$(echo "$stars" | head -3 | tr '\n' '|');"
	full=$(game_skin_t7 port); copy=$(game_skin_t7 no-copy); null=$(game_skin_t7 no-null)
	tr -d '\r' < run/game-skin-port.out | grep -a '^game ps s\|^game pipeline made'
	echo "game-skin-ps: ${counts# }"
	echo "game-skin-ps: t7 of the mod's draw: as the port [$full] without ps-t7 = ps-t8 [$copy] without ps-t7 = null [$null]"
	# That line is what the mod bound, not what its draw reads. t7 is in a table of the game's root signature, so a
	# view the mod binds there reaches its draw only through a copy of that table (DrawPath.cpp
	# apply_shader_resource -> table_descriptor), which the report counts; the file run is the control that a view
	# of the mod's own does reach it.
	tables=$(game_skin_tables port); tables_none=$(game_skin_tables no-copy); tables_file=$(game_skin_tables file)
	echo "game-skin-ps: descriptor tables copied for the mod's views: as the port [$tables] without ps-t7 = ps-t8 [$tables_none] with a texture from a file at t7 instead [$tables_file]"
	if [ -z "$tables" ] || [ -z "$tables_none" ] || [ -z "$tables_file" ] || [ "$tables_file" = 0 ]; then
		echo "game-skin-ps: (i) not shown: a run has no table count, or the texture from a file reached no draw either"
	elif [ "$tables" = "$tables_none" ]; then
		echo "game-skin-ps: (i) FAILED: ps-t7 = ps-t8 reaches no draw of the mod (as many tables copied as without it), so the mod's ps reads the game's own t7 there (DrawPath.cpp apply_shader_resource leaves out a view of a texture of the game's)"
	else
		echo "game-skin-ps: (i) OK: ps-t7 = ps-t8 reaches the mod's draws ($tables tables copied, $tables_none without it)"
	fi
	if [ -z "$full" ] || [ -z "$null" ]; then echo "game-skin-ps: (ii) not shown: a run has no line for the mod's draw"
	elif [ "$full" != "$null" ]; then echo "game-skin-ps: (ii) the mod's binding at t7 changes without ps-t7 = null (binding only: what the draw reads is not shown)"
	else echo "game-skin-ps: (ii) not shown: the report's line is the same without ps-t7 = null (the report has no line for the game's own draw)"; fi
	if [ -z "$fail" ]; then
		echo "game-skin-ps: OK (the mod's compiled ps drawn with a pipeline of its own; (i) and (ii) are the lines above)"
	else
		echo "game-skin-ps: FAILED:$fail"; ok=0
		tr -d '\r' < run/game-skin-port.out | grep -av '^game ps s\|^game pipeline made' | tail -5
		cat run/game-skin-port.log run/game-skin-port.report 2>/dev/null | tr -d '\r' | grep -a '\*\*\*' | sort -u | head -8
	fi
}

for what in ${@:-test decay refetch draw-batch fold move lowmip srv-type filter present shape-keys wic-cache rename rename-uav}; do
	case $what in
	test) run_test; run_null_ib ;;
	reshade)
		# The harness imports a dxgi.dll in run in either case
		if [ ! -f "$RESHADE_DLL" ]; then
			echo "reshade: FAILED (RESHADE_DLL must name a ReShade64.dll)"; ok=0
		elif [ -e run/ReShade64.dll ] || [ -e run/dxgi.dll ]; then
			echo "reshade: FAILED (run has a ReShade64.dll or dxgi.dll, move it away first)"; ok=0
		else
			run_reshade ReShade64.dll && run_reshade dxgi.dll
		fi ;;
	decay) run_decay ;;
	refetch) run_refetch ;;
	draw-batch) run_draw_batch ;;
	late) run_late ;;
	fold) run_fold ;;
	move) run_move ;;
	lowmip) run_lowmip ;;
	secondmip) run_secondmip ;;
	tablecbv) run_tablecbv ;;
	filter) run_filter ;;
	present) run_present ;;
	shape-keys) python check_shape_keys.py run || ok=0 ;;
	wic-cache) python check_wic_cache.py run || ok=0 ;;
	present-gbv) run_present_gbv ;;
	present-fg) run_present_fg $what sum ;;
	present-fg-bb) run_present_fg $what bb ;;
	present-fg-var) run_present_fg $what var ;;
	blend-stream) run_blend_stream ;;
	game-targets) run_game_targets ;;
	outputs) python check_outputs.py run || ok=0 ;;
	bb-scope) run_bb_scope ;;
	side) run_side ;;
	rename) run_rename ;;
	rename-uav) run_rename_uav ;;
	ref) run_ref ;;
	root-uav) run_root_uav ;;
	srv-type) run_srv_type ;;
	dxil-iniparams|dxil-iniparams-no-srv|dxil-typed-srvs) run_dxil_red_channel_patch "$what" ;;
	dxil-cache) python check_dxil_cache.py run || ok=0 ;;
	dxil-legacy-atlas) run_legacy_atlas ;;
	dxil-legacy-cutout) run_legacy_cutout ;;
	dxil-material)
		run_material dxil || ok=0
		run_material || ok=0
		run_material dxbc-5.1 strip-dxbc-reflection || ok=0 ;;
	dxil-background) run_dxil_background ;;
	allocs) run_allocs ;;
	pool) run_pool ;;
	pool-zero) run_pool_zero ;;
	ahead) run_ahead ;;	# local change 2026-12-14 (v23.1)
	frames) run_frames ;;
	spike-light) run_spike_light ;;
	spike-cpu) run_spike_cpu ;;
	tricks) run_tricks ;;
	dxil-failures) run_dxil_failures ;;
	dxil-failed-group) run_dxil_failed_group ;;
	dxil-matched-group) run_dxil_matched_group ;;
	dxil-captured-shader) run_dxil_captured_shader ;;
	dxbc-converted-pipeline) run_dxbc_converted_pipeline ;;
	dxbc-patch-conversion) run_dxbc_patch_conversion ;;
	dxil-legacy) run_dxil_legacy ;;
	dxil-uav-blocked) run_dxil_uav_blocked ;;
	dxil-uav-replace-blocked) run_dxil_unsafe_replace_blocked "$what" dxil-uav-replace.ini 'patched shader has a writable UAV' ;;
	dxil-direct-heap-blocked) run_dxil_unsafe_replace_blocked "$what" dxil-direct-heap-replace.ini 'directly indexed DXIL descriptor heaps' ;;
	dxil-existing-uav-blocked) run_dxil_existing_uav_blocked ;;
	dxil-existing-space-uav-blocked) run_dxil_existing_space_uav_blocked ;;
	dxil-sampler) run_dxil_sampler '' ;;
	dxil-texture-sampler) run_dxil_sampler texture ;;
	dxil-texture-table) run_dxil_sampler table ;;
	dxil-texture-unbound) run_dxil_sampler unbound ;;
	dxil-sampler-states) run_dxil_sampler_states '' ;;
	dxil-sampler-switch) run_dxil_sampler_states switch ;;
	dxil-sampler-existing) run_dxil_sampler_existing ;;
	custom-sampler-restore) run_custom_sampler_restore ;;
	direct-heap) run_direct_heap ;;
	bundle) run_bundle ;;
	bundle-draws) run_bundle_draws ;;
	video) run_video ;;
	framedump-shaders) run_framedump_shaders ;;
	compiled-ps-file) run_compiled_ps_file ;;	# local change 2026-12-09 (h2)
	compiled-dxbc-in-dxil) run_compiled_dxbc_in_dxil ;;	# local change 2026-12-09 (h2)
	game-skin-ps) run_game_skin_ps ;;	# local change 2026-12-09 (h2)
	*) sed -n '2,/^[^#]/{ /^[^#]/!p; }' "$here/check.sh"; exit 1 ;;
	esac
done
[ $ok = 1 ] && echo "CHECK OK" || { echo "CHECK FAILED"; exit 1; }
