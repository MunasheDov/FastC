"""Integration check: run after make fastc."""
import os, re, subprocess, sys, tempfile, time
from pathlib import Path

with tempfile.TemporaryDirectory() as tmp:
    root = Path(tmp) / 'source tree'
    root.mkdir()
    src = root / 'test.c'
    src.write_text('abc')
    big = root / 'search.c'
    big_text = 'alpha\nbeta\nalpha\n' + ('0123456789abcdef\n' * 150) + 'omega\n'
    big.write_text(big_text)
    for run in range(2):
        run_env = dict(os.environ, XDG_STATE_HOME=tmp+'/state', XDG_CONFIG_HOME=tmp+'/config')
        with subprocess.Popen(['bin/fastc','--app','apps/managerc','--stdio','--headless','--no-watch',
                               '--status-out',tmp+'/status'], env=run_env,
                              text=True, stdin=subprocess.PIPE, stdout=subprocess.PIPE) as p:
            def cmd(line, expected='OK'):
                print(line,file=p.stdin,flush=True)
                result = ''
                for reply in p.stdout:
                    if reply == 'END\n': break
                    result += reply
                assert result.startswith(expected), (line,result)
                return result
            def state_fields():
                return dict(re.findall(r'(\w+) = (-?\d+)', cmd('dump state')))
            def chord(key, shift=False):
                cmd('input keydown ctrl')
                if shift: cmd('input keydown shift')
                cmd('input key ' + key)
                cmd('step 1')
                if shift: cmd('input keyup shift')
                cmd('input keyup ctrl')
                cmd('step 1')
            try:
                if not run:
                    cmd('project open '+str(root))
                    cmd('project select test.c')
                cmd('step 1')
                before = cmd('project status')
                assert 'selected=test.c' in before and str(root) in before
                if not run:
                    assert 'open_result=1' in before
                    cmd('project open '+str(src), 'ERR')
                    cmd('step 1')
                    failed = cmd('project status')
                    assert 'open_result=-1' in failed and 'root='+str(root)+'\n' in failed
                    assert 'selected=test.c' in failed and 'bytes=3' in failed

                    def complete(query):
                        cmd('project complete '+query)
                        cmd('step 1')
                        status = cmd('project status')
                        assert 'open_result=0' in status, status
                        return status

                    def state():
                        return {f: f.stat().st_mtime_ns for f in (Path(tmp)/'state').rglob('*')}

                    saved = state()
                    complete('')
                    assert 'suggestions=0 first=' in complete(str(root)+'/test')
                    for i in reversed(range(10)):
                        (root / ('dir%d' % i)).mkdir()
                    assert 'suggestions=8 first='+str(root)+'/dir0/' in complete(str(root)+'/dir')
                    before = complete(str(root)+'/dir4')
                    assert 'suggestions=1 first='+str(root)+'/dir4/' in before
                    assert state() == saved
                    cursor = cmd('pause').split('cursor=')[1].split()[0]
                    before = cmd('project status')
                    (root / 'dir4').rmdir()
                    new = root / 'save'
                    new.write_text('longer')
                    new.replace(src)
                    cmd('resume')
                    time.sleep(.3)
                    after = cmd('project status')
                    assert 'bytes=6' in after and 'bytes=3' in before
                    cmd('rewind '+cursor)
                    assert cmd('project status') == before
                    cmd('replay')
                    assert cmd('project status') == after
                    cmd('resume')

                    # Exercise ManagerC find bar (in Source pane), text selection, copy (>1 KiB), and split drag + undo.
                    cmd('project select search.c')
                    cmd('step 1')
                    assert ('bytes=%d' % len(big_text)) in cmd('project status')
                    cmd('input click-widget p0_view')
                    cmd('step 1')
                    cmd('input click-widget p0_view:Source')
                    cmd('step 1')
                    chord('f')
                    st = state_fields()
                    assert st['finding'] == '1' and st['source_focus'] == '1', st
                    cmd('input text alpha')
                    cmd('step 1')
                    st = state_fields()
                    assert (st['anchor'], st['caret']) == ('0', '5'), st
                    cmd('input key enter')
                    cmd('step 1')
                    st = state_fields()
                    assert (st['anchor'], st['caret']) == ('11', '16'), st
                    cmd('input keydown shift')
                    cmd('input key enter')
                    cmd('step 1')
                    cmd('input keyup shift')
                    cmd('step 1')
                    st = state_fields()
                    assert (st['anchor'], st['caret']) == ('0', '5'), st
                    cmd('input key esc')
                    cmd('step 1')
                    assert state_fields()['finding'] == '0'

                    # Select all + Ctrl+C on >2 KiB file, then mouse drag selection.
                    chord('a')
                    st = state_fields()
                    assert st['anchor'] == '0' and int(st['caret']) == len(big_text), st
                    chord('c')
                    inp = dict(re.findall(r'(\w+) = (-?\d+)', cmd('dump input')))
                    win_w = int(inp.get('screen_w', '1160'))
                    default_split = min(280, win_w // 4)
                    src_x1 = 10 + default_split + 8 + 70
                    src_x2 = src_x1 + 50
                    src_y = 47 + 32 + 10
                    cmd(f'input mousedown {src_x1} {src_y}')
                    cmd('step 1')
                    cmd(f'input mousedown {src_x2} {src_y}')
                    cmd('step 1')
                    cmd(f'input mouseup {src_x2} {src_y}')
                    cmd('step 1')
                    st = state_fields()
                    assert st['anchor'] != st['caret'] and 0 <= int(st['anchor']) < int(st['caret']) < len(big_text), st

                    # Drag split divider and undo/redo the resize.
                    div_x = 10 + default_split + 2
                    cmd(f'input mousedown {div_x} 120')
                    cmd('step 1')
                    cmd(f'input mousedown {div_x + 60} 120')
                    cmd('step 1')
                    cmd(f'input mouseup {div_x + 60} 120')
                    cmd('step 1')
                    assert int(state_fields()['split']) == default_split + 60
                    chord('z')
                    assert int(state_fields()['split']) == 0
                    chord('y')
                    assert int(state_fields()['split']) == default_split + 60

                    # Restore test.c as persisted selection for run 1 after vertical-slice tokenizer test.
                    tok_file = root / 'sample.c'
                    tok_file.write_text('#include <stdio.h>\n/* comment */\nint main(void) { return 42; }\n"hi"\n')
                    cmd('project select sample.c')
                    cmd('step 1')
                    st_v1 = state_fields()
                    assert st_v1['tok_preproc'] == '1', st_v1
                    assert st_v1['tok_comments'] == '1', st_v1
                    assert st_v1['tok_keywords'] == '3', st_v1  # int, void, return
                    assert st_v1['tok_idents'] == '1', st_v1    # main
                    assert st_v1['tok_numbers'] == '1', st_v1   # 42
                    assert st_v1['tok_strings'] == '1', st_v1   # "hi"
                    assert int(st_v1['tok_total']) > 8, st_v1
                    tok_keys = ('tok_revision','tok_total','tok_keywords','tok_idents','tok_numbers','tok_strings','tok_comments','tok_preproc')
                    snap_v1 = {k: st_v1[k] for k in tok_keys}

                    tok_cursor = cmd('pause').split('cursor=')[1].split()[0]
                    tmp_tok = root / 'sample.tmp'
                    tmp_tok.write_text(
                        '#include <stdio.h>\n/* comment */\nint main(void) { return 42; }\n"hi"\n'
                        'static const char *msg = "world"; // trailing\n'
                    )
                    tmp_tok.replace(tok_file)
                    cmd('resume')
                    time.sleep(.3)
                    cmd('step 1')
                    st_v2 = state_fields()
                    snap_v2 = {k: st_v2[k] for k in tok_keys}
                    assert int(snap_v2['tok_revision']) > int(snap_v1['tok_revision']), (snap_v1, snap_v2)
                    assert snap_v2['tok_keywords'] == '6', snap_v2  # + static, const, char
                    assert snap_v2['tok_idents'] == '2', snap_v2    # + msg
                    assert snap_v2['tok_strings'] == '2', snap_v2   # + "world"
                    assert snap_v2['tok_comments'] == '2', snap_v2  # + // trailing

                    # Rewind reproduces exact v1 token stats; replay & guest_restart reproduce exact v2.
                    cmd('rewind ' + tok_cursor)
                    insp_v1 = dict(re.findall(r'(\w+) = (-?\d+)', cmd('inspect state')))
                    assert {k: insp_v1[k] for k in tok_keys} == snap_v1, (insp_v1, snap_v1)
                    cmd('replay')
                    insp_v2 = dict(re.findall(r'(\w+) = (-?\d+)', cmd('inspect state')))
                    assert {k: insp_v2[k] for k in tok_keys} == snap_v2, (insp_v2, snap_v2)
                    cmd('resume')
                    cmd('guest_restart')
                    after_restart = state_fields()
                    assert {k: after_restart[k] for k in tok_keys} == snap_v2, (after_restart, snap_v2)

                    # Exercise recursive treemap metrics, binary exclusion in text modes,
                    # dot-dir skipping (.git), live-preview dropdown, and Source toggle.
                    (root / '.git').mkdir(exist_ok=True)
                    (root / '.git' / 'HEAD').write_text('ref: refs/heads/main\n')
                    sub = root / 'sub'
                    sub.mkdir(exist_ok=True)
                    (sub / 'notes.md').write_text('# Architecture\n\nHigh level notes.\n')
                    (sub / 'mod.c').write_text('int f(int x) {\n  if (x > 0) return x;\n  for (int i = 0; i < 3; i++) x++;\n  return x;\n}\n')
                    (sub / 'blob.bin').write_bytes(b'\x00\x01\x02\x03' * 128)
                    time.sleep(.3)
                    cmd('step 1')
                    tree_info = cmd('project tree')
                    assert 'truncated=0' in tree_info, tree_info
                    # Switch back to default single Treemap pane via view switcher.
                    cmd('input click-widget p0_view')
                    cmd('step 1')
                    cmd('input click-widget p0_view:Treemap')
                    cmd('step 1')
                    # Default metric = Code lines (1): includes text files (.c, .md) and excludes binary.
                    tiles_code = int(state_fields()['treemap_tiles'])
                    assert tiles_code > 0 and state_fields()['metric'] == '1', state_fields()
                    # Open metric dropdown and hover Bytes -> live preview includes blob.bin without committing.
                    cmd('input click-widget metric')
                    cmd('step 1')
                    cmd('input hover-widget metric:Bytes')
                    cmd('step 1')
                    st_bprev = state_fields()
                    assert st_bprev['metric'] == '1' and st_bprev['preview_metric'] == '3', st_bprev
                    tiles_bytes = int(st_bprev['treemap_tiles'])
                    assert tiles_bytes > tiles_code, (tiles_bytes, tiles_code)
                    # Escape cancels dropdown and reverts preview cleanly back to Code lines.
                    cmd('input key esc')
                    cmd('step 1')
                    st_esc = state_fields()
                    assert st_esc['metric'] == '1' and st_esc['preview_metric'] == '1', st_esc
                    assert int(st_esc['treemap_tiles']) == tiles_code, st_esc
                    # Re-open and commit Bytes, verify undo/redo.
                    cmd('input click-widget metric')
                    cmd('step 1')
                    cmd('input click-widget metric:Bytes')
                    cmd('step 1')
                    assert state_fields()['metric'] == '3'
                    chord('z')
                    assert state_fields()['metric'] == '1'
                    chord('y')
                    assert state_fields()['metric'] == '3'
                    # Click a tile inside treemap canvas -> verifies hover + click interactivity.
                    widgets = cmd('dump layout widgets')
                    m = re.search(r'WIDGET "tm_canvas" x=(\d+) y=(\d+) w=(\d+) h=(\d+)', widgets)
                    assert m, widgets
                    cx, cy = int(m.group(1)) + 30, int(m.group(2)) + 30
                    cmd(f'input move {cx} {cy}')
                    cmd('step 1')
                    assert int(state_fields()['treemap_hover']) >= 0, state_fields()
                    # Click folder header of "sub" to zoom in, then test mouse Back/Forward nav history.
                    layout_txt = cmd('dump layout text')
                    sm = re.search(r'TEXT (\d+) (\d+) font=1 "sub(?:  |")', layout_txt)
                    assert sm, layout_txt
                    sub_x, sub_y = int(sm.group(1)) + 10, int(sm.group(2)) + 6
                    cmd(f'input click {sub_x} {sub_y}')
                    cmd('step 1')
                    sub_zoom = int(state_fields()['treemap_zoom'])
                    assert sub_zoom > 0 and state_fields()['nav_pos'] == '1', state_fields()
                    # Mouse Back (button 8 / Alt+Left) returns to root; Forward returns to sub/.
                    cmd('input nav back')
                    cmd('step 1')
                    assert int(state_fields()['treemap_zoom']) == 0 and state_fields()['nav_pos'] == '0', state_fields()
                    cmd('input nav forward')
                    cmd('step 1')
                    assert int(state_fields()['treemap_zoom']) == sub_zoom and state_fields()['nav_pos'] == '1', state_fields()
                    cmd('input click-widget tm_crumb_root')
                    cmd('step 1')
                    assert int(state_fields()['treemap_zoom']) == 0, state_fields()

                    # Live-preview Color dropdown: hover Directory updates preview_color without committing.
                    cmd('input click-widget color_mode')
                    cmd('step 1')
                    cmd('input hover-widget color_mode:Directory')
                    cmd('step 1')
                    st_cp = state_fields()
                    assert st_cp['color_mode'] == '0' and st_cp['preview_color'] == '1', st_cp
                    cmd('input key esc')
                    cmd('step 1')
                    st_ce = state_fields()
                    assert st_ce['color_mode'] == '0' and st_ce['preview_color'] == '0', st_ce
                    cmd('input click-widget color_mode')
                    cmd('step 1')
                    cmd('input click-widget color_mode:Directory')
                    cmd('step 1')
                    assert state_fields()['color_mode'] == '1', state_fields()

                    # Right-click "sub/" folder header opens context menu; Hide hides it; Hidden (N) popover -> Show all restores it.
                    tiles_before_hide = int(state_fields()['treemap_tiles'])
                    cmd(f'input rclick {sub_x} {sub_y}')
                    cmd('step 1')
                    assert 'WIDGET "tm_ctx_hide"' in cmd('dump layout widgets')
                    cmd('input click-widget tm_ctx_hide')
                    cmd('step 1')
                    assert state_fields()['hidden_count'] == '1', state_fields()
                    assert int(state_fields()['treemap_tiles']) < tiles_before_hide, state_fields()
                    cmd('input click-widget tm_hidden_btn')
                    cmd('step 1')
                    cmd('input click-widget tm_show_all')
                    cmd('step 1')
                    assert state_fields()['hidden_count'] == '0', state_fields()

                    # Right-click a single file ("search.c") opens context menu; Hide hides just that file; Show all restores it.
                    layout_txt2 = cmd('dump layout text')
                    fm = re.search(r'TEXT (\d+) (\d+) font=\d+ "search\.c"', layout_txt2)
                    assert fm, layout_txt2
                    cmd(f'input rclick {int(fm.group(1)) + 8} {int(fm.group(2)) + 6}')
                    cmd('step 1')
                    cmd('input click-widget tm_ctx_hide')
                    cmd('step 1')
                    assert state_fields()['hidden_count'] == '1', state_fields()
                    assert int(state_fields()['treemap_tiles']) == tiles_before_hide - 1, state_fields()
                    cmd('input click-widget tm_hidden_btn')
                    cmd('step 1')
                    cmd('input click-widget tm_show_all')
                    cmd('step 1')
                    assert state_fields()['hidden_count'] == '0', state_fields()

                    # Hide binaries toggle excludes blob.bin even while metric == Bytes (3).
                    tiles_with_bin = int(state_fields()['treemap_tiles'])
                    cmd('input click-widget binaries_toggle')
                    cmd('step 1')
                    assert state_fields()['hide_binaries'] == '1', state_fields()
                    assert int(state_fields()['treemap_tiles']) < tiles_with_bin, state_fields()
                    chord('z')
                    assert state_fields()['hide_binaries'] == '0', state_fields()

                    # Project-local .managerc_colors overrides and adds filetype Oklch hues live.
                    (root / '.managerc_colors').write_text('# custom hues\n.c = 15\n.zig = 125 0.14\n')
                    time.sleep(.3)
                    cmd('step 1')
                    colors = cmd('project colors')
                    assert 'HUE .c 15.0' in colors and 'HUE .zig 125.0 0.140' in colors, colors

                    # Leave distinct treemap preferences saved and verify persistence in run 1.
                    cmd(f'input rclick {sub_x} {sub_y}')
                    cmd('step 1')
                    cmd('input click-widget tm_ctx_hide')
                    cmd('step 1')
                    cmd('input click-widget binaries_toggle')
                    cmd('step 1')
                    cmd('input click-widget wrappers_toggle')
                    cmd('step 1')
                    cmd('step 1')
                    cmd('input click-widget color_mode')
                    cmd('step 1')
                    cmd('input hover-widget color_mode:Repetition')
                    cmd('step 1')
                    preview = state_fields()
                    assert preview['preview_color'] == '7' and preview['color_mode'] == '1', preview
                    cmd('input click-widget color_mode:Repetition')
                    cmd('step 2')
                    prefs_info = cmd('project prefs')
                    assert 'loaded=1 metric=3 color_mode=7 hide_wrappers=1 hide_binaries=1 hidden=1' in prefs_info, prefs_info
                    assert 'HIDDEN sub\n' in prefs_info, prefs_info

                    cmd('project select test.c')
                    cmd('step 1')
                    assert 'window.event_driven=1' in cmd('dump settings')
                    idle_before = re.search(r'committed_tick=(\d+)', cmd('status')).group(1)
                    time.sleep(.25)
                    idle_after = re.search(r'committed_tick=(\d+)', cmd('status')).group(1)
                    assert idle_after == idle_before, (idle_before, idle_after)
                else:
                    restored = state_fields()
                    assert restored['metric'] == '3' and restored['color_mode'] == '7', restored
                    assert restored['hide_wrappers'] == '1' and restored['hide_binaries'] == '1', restored
                    assert restored['hidden_count'] == '1', restored
                    src.unlink()
                    time.sleep(.3)
                    assert 'unavailable' in cmd('project status')

                    # Import a real snapshot and reject stale union coverage on rescan.
                    clones = Path(tmp) / 'clones'
                    folder = clones / 'lib'
                    folder.mkdir(parents=True)
                    body = 'int f(int x) { ' + ''.join(f'x += {i}; ' for i in range(12)) + 'return x; }'
                    peer = folder / 'second file.c'
                    (folder / 'first.c').write_text(body)
                    peer.write_text('\n' + body)
                    subprocess.run([str(Path(__file__).resolve().parents[1] / 'bin' / 'repetition'), 'scan', clones], check=True)

                    def repetition(path=''):
                        info = cmd(('project repetition ' + path).rstrip())
                        return {k: int(v) for k, v in re.findall(r'(\w+)=(-?\d+)', info)}

                    cmd('project open ' + str(clones))
                    cmd('step 2')
                    first = repetition('lib/first.c')
                    assert first['repeat_kind'] == 2 and first['repeat_tokens'] == first['repeat_total'] > 0, first
                    assert first['repeat_peer'] == repetition('lib/second file.c')['index'], first
                    assert (first['repeat_line'], first['repeat_peer_line']) == (1, 2), first
                    assert repetition('lib')['repeat_tokens'] == repetition()['repeat_total'] == 2 * first['repeat_total']
                    peer.write_text('int changed;')
                    cmd('project open ' + str(clones))
                    cmd('step 1')
                    assert repetition('lib/first.c')['repeat_kind'] == 0
                    peer.unlink()
                    cmd('project open ' + str(clones))
                    cmd('step 1')
                    assert repetition()['repeat_tokens'] == 0

                    # Exercise Git metadata service and live-preview Git color lenses on a real repository.
                    git_root = Path(tmp) / 'git repo'
                    git_root.mkdir()
                    git_env = dict(os.environ,
                                   GIT_AUTHOR_NAME='Alice', GIT_AUTHOR_EMAIL='alice@example.com',
                                   GIT_COMMITTER_NAME='Alice', GIT_COMMITTER_EMAIL='alice@example.com')
                    def git(*args):
                        subprocess.run(['git', '-C', str(git_root), *args], check=True,
                                       env=git_env, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
                    git('init')
                    (git_root / 'util.h').write_text('int util_add(int a, int b);\n' * 10)
                    (git_root / 'hot.c').write_text('#include "util.h"\nint hot(void) {\n  return 1;\n}\n' * 8)
                    (git_root / 'cold.c').write_text('#include "util.h"\nint cold(void) {\n  return 0;\n}\n' * 8)
                    git('add', 'util.h', 'hot.c', 'cold.c')
                    git('commit', '-m', 'Initial commit')
                    (git_root / 'hot.c').write_text('#include "util.h"\nint hot(void) {\n  return 2;\n}\n' * 12)
                    git('add', 'hot.c')
                    git('commit', '-m', 'Second change')
                    pkg = git_root / 'engine'
                    pkg.mkdir()
                    (pkg / 'renderer.c').write_text('#include "../util.h"\nvoid draw_scene(void) {}\n' * 6)
                    tp = git_root / 'third_party'
                    tp.mkdir()
                    (tp / 'vendor.c').write_text('#include <unistd.h>\nlong legacy_fn(int32_t x) { return (long)x; }\n' * 6)
                    git('add', 'engine/renderer.c', 'third_party/vendor.c')
                    git('commit', '-m', 'Add engine renderer and vendored file')
                    # Leave 1 modified, 1 staged new, and 1 untracked file.
                    (git_root / 'hot.c').write_text('#include "util.h"\nint hot(void) {\n  return 3;\n}\n' * 14)
                    (git_root / 'staged.c').write_text('int staged(void) {\n  return 4;\n}\n' * 10)
                    git('add', 'staged.c')
                    (git_root / 'scratch.c').write_text('int scratch(void) {\n  return 5;\n}\n' * 10)

                    cmd('project open ' + str(git_root))
                    cmd('project git-sync')
                    cmd('step 1')
                    tree_info = cmd('project tree')
                    assert 'max_fan_in=3 max_fan_out=1' in tree_info, tree_info
                    assert any(p.name.startswith('metrics-') and p.name.endswith('.bin')
                               for p in (Path(tmp) / 'state' / 'managerc').iterdir())
                    git_info = cmd('project git')
                    assert 'available=1 scanning=0' in git_info, git_info
                    assert 'max_commits=2 modified=1 added=1 untracked=1 conflicts=0 authors=1' in git_info, git_info

                    # Exercise Host async git diff service (modified, untracked, and repo-wide).
                    cmd('project diff hot.c')
                    cmd('project diff-sync')
                    cmd('step 1')
                    hot_diff = cmd('project diff-status')
                    assert 'scanning=0' in hot_diff and 'target=hot.c' in hot_diff, hot_diff
                    assert 'return 3;' in hot_diff and 'return 2;' in hot_diff, hot_diff
                    cmd('project diff scratch.c')
                    cmd('project diff-sync')
                    cmd('step 1')
                    untracked_diff = cmd('project diff-status')
                    assert 'new file (untracked)' in untracked_diff and '+int scratch(void)' in untracked_diff, untracked_diff
                    cmd('project diff')
                    cmd('project diff-sync')
                    cmd('step 1')
                    repo_diff = cmd('project diff-status')
                    assert 'target=\n' in repo_diff and 'hot.c' in repo_diff and 'staged.c' in repo_diff, repo_diff

                    # Live-preview Activity heat (2), Recency (3), Git diff (4), Coupling (5) and Esc revert.
                    cmd('input click-widget color_mode')
                    cmd('step 1')
                    cmd('input hover-widget color_mode:Activity heat')
                    cmd('step 1')
                    assert state_fields()['preview_color'] == '2', state_fields()
                    assert 'commits' in cmd('dump layout text')
                    cmd('input hover-widget color_mode:Recency')
                    cmd('step 1')
                    assert state_fields()['preview_color'] == '3', state_fields()
                    cmd('input hover-widget color_mode:Git diff')
                    cmd('step 1')
                    assert state_fields()['preview_color'] == '4', state_fields()
                    diff_txt = cmd('dump layout text')
                    assert '+20 / -12' in diff_txt and '+30 / -0' in diff_txt, diff_txt
                    cmd('input hover-widget color_mode:Coupling')
                    cmd('step 1')
                    assert state_fields()['preview_color'] == '5', state_fields()
                    coupling_txt = cmd('dump layout text')
                    assert '3 in' in coupling_txt and '1 out' in coupling_txt, coupling_txt
                    cmd('input hover-widget color_mode:Linter')
                    cmd('step 1')
                    assert state_fields()['preview_color'] == '6', state_fields()
                    lint_txt = cmd('dump layout text')
                    # Clean tiles must not emit needless "clean" subtitle non-data ink.
                    assert '"clean"' not in lint_txt, lint_txt
                    lint_summary = cmd('project lint')
                    assert 'OK total=' in lint_summary and 'posix_includes=0' in lint_summary, lint_summary
                    cmd('input click-widget color_mode:Linter')
                    cmd('step 1')
                    # Hovering an excluded file (third_party/vendor.c) reports exclusion & config filepath.
                    lint_layout = cmd('dump layout text')
                    m_vendor = re.search(r'TEXT (\d+) (\d+) font=\d+ "vendor\.c"', lint_layout)
                    assert m_vendor, lint_layout
                    cmd(f'input move {int(m_vendor.group(1)) + 8} {int(m_vendor.group(2)) + 4}')
                    cmd('step 1')
                    hover_txt = cmd('dump layout text')
                    assert 'excluded by style_check' in hover_txt, hover_txt
                    cmd('input click-widget color_mode')
                    cmd('step 1')
                    cmd('input hover-widget color_mode:Activity heat')
                    cmd('step 1')
                    cmd('input key esc')
                    cmd('step 1')
                    assert state_fields()['preview_color'] == state_fields()['color_mode']
                    cmd('input click-widget color_mode')
                    cmd('step 1')
                    cmd('input click-widget color_mode:Git diff')
                    cmd('step 1')
                    assert state_fields()['color_mode'] == '4', state_fields()

                    # Exercise Ctrl+P Quick-Jump: fuzzy file jump (opens via lens verb) + folder zoom + '>' switch to commands.
                    chord('p')
                    assert state_fields()['modal'] == '2', state_fields()
                    cmd('input text rend')
                    cmd('step 1')
                    assert int(state_fields()['palette_matches']) >= 1, state_fields()
                    cmd('input key enter')
                    cmd('step 1')
                    cmd('step 1')
                    assert state_fields()['modal'] == '0'
                    assert 'selected=engine/renderer.c' in cmd('project status')
                    # Return from Git Diff back to Treemap view via Back before folder zoom test.
                    cmd('input click-widget p0_nav_back')
                    cmd('step 2')

                    # Quick-Jump to directory zooms treemap into engine/.
                    chord('p')
                    cmd('input text engine')
                    cmd('step 1')
                    cmd('input key enter')
                    cmd('step 2')
                    assert int(state_fields()['treemap_zoom']) > 0, state_fields()
                    cmd('input click-widget tm_crumb_root')
                    cmd('step 1')

                    # Exercise multi-pane split tree, live-preview View switcher, side-by-side Treemaps,
                    # Git Diff view, and sortable Metrics Table view.
                    def state_array(name):
                        out = cmd('dump state ' + name)
                        m = re.search(r'=\s*[\{\[]([^}\]]*)[\}\]]', out)
                        assert m, (name, out)
                        return [x.strip() for x in m.group(1).split(',')]

                    assert state_fields()['pane_leaf_count'] == '1', state_fields()
                    # Verify lens & metric controls live inside the treemap pane (y >= 47), not the outer toolbar.
                    tm_widgets = cmd('dump layout widgets')
                    m_cm = re.search(r'WIDGET "color_mode" x=\d+ y=(\d+)', tm_widgets)
                    m_mt = re.search(r'WIDGET "metric" x=\d+ y=(\d+)', tm_widgets)
                    assert m_cm and int(m_cm.group(1)) >= 47, tm_widgets
                    assert m_mt and int(m_mt.group(1)) >= 47, tm_widgets

                    # Milestone 3: Direct file-click & middle-click in Git diff lens open Git Diff viewer
                    # (with Back/Forward restoring prior treemap zoom); non-Git lenses open Source viewer.
                    chord('p')
                    cmd('input text engine')
                    cmd('step 1')
                    cmd('input key enter')
                    cmd('step 1')
                    eng_zoom = int(state_fields()['treemap_zoom'])
                    assert eng_zoom > 0, state_fields()
                    eng_txt = cmd('dump layout text')
                    m_rend = re.search(r'TEXT (\d+) (\d+) font=0 "renderer\.c"', eng_txt)
                    assert m_rend, eng_txt
                    # Currently in Git diff lens (color_mode == 4):
                    # Clean (unmodified) file engine/renderer.c opens Source text view (view 0), NOT an empty diff.
                    cmd(f'input click {int(m_rend.group(1)) + 8} {int(m_rend.group(2)) + 6}')
                    cmd('step 2')
                    assert state_array('pane_view')[0] == '0', state_array('pane_view')
                    assert 'selected=engine/renderer.c' in cmd('project status'), cmd('project status')
                    assert 'WIDGET "p0_nav_back"' in cmd('dump layout widgets'), cmd('dump layout widgets')
                    # Back returns to Treemap zoomed right back to engine/!
                    cmd('input click-widget p0_nav_back')
                    cmd('step 2')
                    assert state_array('pane_view')[0] == '5', state_array('pane_view')
                    assert int(state_fields()['treemap_zoom']) == eng_zoom, state_fields()
                    # Forward re-enters Source on engine/renderer.c; Back returns to engine/.
                    cmd('input nav forward')
                    cmd('step 2')
                    assert state_array('pane_view')[0] == '0', state_array('pane_view')
                    cmd('input nav back')
                    cmd('step 2')
                    assert state_array('pane_view')[0] == '5' and int(state_fields()['treemap_zoom']) == eng_zoom, state_fields()
                    cmd('input click-widget tm_crumb_root')
                    cmd('step 1')
                    assert int(state_fields()['treemap_zoom']) == 0, state_fields()

                    # Modified file (hot.c) in Git diff lens: left-click enters Git Diff viewer (view 1)
                    # and middle-click opens a new Git Diff tab in the current pane.
                    root_txt = cmd('dump layout text')
                    m_hot_mc = re.search(r'TEXT (\d+) (\d+) font=0 "hot\.c"', root_txt)
                    assert m_hot_mc, root_txt
                    cmd(f'input click {int(m_hot_mc.group(1)) + 8} {int(m_hot_mc.group(2)) + 6}')
                    cmd('step 2')
                    assert state_array('pane_view')[0] == '1', state_array('pane_view')
                    assert 'selected=hot.c' in cmd('project status'), cmd('project status')
                    cmd('input click-widget p0_nav_back')
                    cmd('step 2')
                    assert state_array('pane_view')[0] == '5', state_array('pane_view')
                    cmd(f'input mclick {int(m_hot_mc.group(1)) + 8} {int(m_hot_mc.group(2)) + 6}')
                    cmd('step 2')
                    assert state_fields()['pane_leaf_count'] == '1', state_fields()
                    assert state_array('pane_view')[0] == '1', state_array('pane_view')
                    assert 'selected=hot.c' in cmd('project status'), cmd('project status')
                    tab_w = cmd('dump layout widgets')
                    assert 'WIDGET "p0_tablbl_' in tab_w and 'Diff: hot.c' in tab_w, tab_w
                    # Middle-clicking the active Git Diff tab closes it and returns cleanly to Treemap.
                    m_diff_tab = re.search(r'WIDGET "(p0_tablbl_\d+)" x=\d+ y=\d+ w=\d+ h=\d+ cx=(\d+) cy=(\d+) label="Diff: hot\.c"', tab_w)
                    assert m_diff_tab, tab_w
                    cmd(f'input mclick {m_diff_tab.group(2)} {m_diff_tab.group(3)}')
                    cmd('step 1')
                    assert state_array('pane_view')[0] == '5', state_array('pane_view')
                    assert 'WIDGET "p0_tablbl_' not in cmd('dump layout widgets')

                    # In File type lens, left-click enters Source in-place and middle-click opens a new Source tab.
                    cmd('input click-widget color_mode')
                    cmd('step 1')
                    cmd('input click-widget "color_mode:File type"')
                    cmd('step 1')
                    cmd(f'input click {int(m_hot_mc.group(1)) + 8} {int(m_hot_mc.group(2)) + 6}')
                    cmd('step 2')
                    assert state_array('pane_view')[0] == '0', state_array('pane_view')
                    assert 'WIDGET "p0_nav_back"' in cmd('dump layout widgets'), cmd('dump layout widgets')
                    cmd('input click-widget p0_nav_back')
                    cmd('step 2')
                    assert state_array('pane_view')[0] == '5', state_array('pane_view')
                    cmd(f'input mclick {int(m_hot_mc.group(1)) + 8} {int(m_hot_mc.group(2)) + 6}')
                    cmd('step 2')
                    assert state_fields()['pane_leaf_count'] == '1', state_fields()
                    assert state_array('pane_view')[0] == '0', state_array('pane_view')
                    src_tab_w = cmd('dump layout widgets')
                    assert 'label="hot.c"' in src_tab_w and 'WIDGET "p0_float"' in src_tab_w, src_tab_w

                    # Keyboard tab cycling (Ctrl+Tab) switches between Treemap and hot.c tabs.
                    cmd('input keydown ctrl')
                    cmd('input key tab')
                    cmd('step 1')
                    cmd('input keyup ctrl')
                    cmd('step 1')
                    assert state_array('pane_view')[0] == '5', state_array('pane_view')
                    cmd('input keydown ctrl')
                    cmd('input key tab')
                    cmd('step 1')
                    cmd('input keyup ctrl')
                    cmd('step 1')
                    assert state_array('pane_view')[0] == '0', state_array('pane_view')

                    # Tear off active Source tab into a floating pane (p0_float -> p1 floating), then dock and close.
                    cmd('input click-widget p0_float')
                    cmd('step 1')
                    assert state_fields()['pane_leaf_count'] == '2', state_fields()
                    assert state_array('pane_kind')[1] == '4', state_array('pane_kind')
                    assert 'WIDGET "p1_dock"' in cmd('dump layout widgets')
                    assert 'OK issues=0' in cmd('audit layout'), cmd('audit layout')
                    # Dock floating pane back into tiled split, then close it via Ctrl+W.
                    cmd('input click-widget p1_dock')
                    cmd('step 1')
                    assert state_array('pane_kind')[1] == '1', state_array('pane_kind')
                    assert 'OK issues=0' in cmd('audit layout'), cmd('audit layout')
                    chord('w')
                    assert state_fields()['pane_leaf_count'] == '1', state_fields()
                    assert state_array('pane_view')[0] == '5', state_array('pane_view')

                    # Panel Chrome Workshop A/B in Options drawer (live preview + commit + INI sync).
                    cmd('input click-widget options_toggle')
                    cmd('step 1')
                    cmd('input click-widget opt_panel_chrome')
                    cmd('step 1')
                    cmd('input hover-widget "opt_panel_chrome:Minimal hairline"')
                    cmd('step 1')
                    assert 'OK issues=0' in cmd('audit layout'), cmd('audit layout')
                    cmd('input click-widget "opt_panel_chrome:Minimal hairline"')
                    cmd('step 1')
                    assert state_fields()['opt_panel_chrome'] == '2', state_fields()
                    cmd('input click-widget opt_panel_chrome')
                    cmd('step 1')
                    cmd('input click-widget "opt_panel_chrome:Oklab wrapper"')
                    cmd('step 1')
                    assert state_fields()['opt_panel_chrome'] == '1', state_fields()
                    cmd('input key esc')
                    cmd('step 1')

                    cmd('input click-widget color_mode')
                    cmd('step 1')
                    cmd('input click-widget "color_mode:Git diff"')
                    cmd('step 1')

                    cmd('input click-widget p0_view')
                    cmd('step 1')
                    cmd('input hover-widget p0_view:Git Diff')
                    cmd('step 1')
                    assert state_array('pane_preview_view')[0] == '1', state_array('pane_preview_view')
                    cmd('input hover-widget p0_view:Metrics Table')
                    cmd('step 1')
                    assert state_array('pane_preview_view')[0] == '2', state_array('pane_preview_view')
                    tbl_preview = cmd('dump layout text')
                    assert 'sorted by Lines' in tbl_preview, tbl_preview
                    cmd('input key esc')
                    cmd('step 1')
                    assert state_array('pane_preview_view')[0] == '5', state_array('pane_preview_view')

                    # Split right -> clones parent Treemap panel (same view, lens, metric, zoom).
                    cmd('input click-widget p0_split_h')
                    cmd('step 1')
                    assert state_fields()['pane_leaf_count'] == '2', state_fields()
                    assert state_array('pane_color')[0] == '4' and state_array('pane_color')[2] == '4', state_array('pane_color')
                    assert state_array('pane_metric')[0] == state_array('pane_metric')[2], state_array('pane_metric')
                    # Secondary Treemap switches Color and Metric independently via its own inline live-preview dropdowns.
                    cmd('input click-widget p2_color')
                    cmd('step 1')
                    cmd('input click-widget p2_color:Coupling')
                    cmd('step 1')
                    assert state_array('pane_color')[0] == '4' and state_array('pane_color')[2] == '5', state_array('pane_color')
                    cmd('input click-widget p2_metric')
                    cmd('step 1')
                    cmd('input click-widget p2_metric:Code lines')
                    cmd('step 1')
                    assert state_array('pane_metric')[0] == '3' and state_array('pane_metric')[2] == '1', state_array('pane_metric')
                    # Switch right pane (slot 2) to Metrics Table and sort by Fan-In (column 3).
                    cmd('input click-widget p2_view')
                    cmd('step 1')
                    cmd('input click-widget p2_view:Metrics Table')
                    cmd('step 1')
                    assert state_array('pane_view')[2] == '2', state_array('pane_view')
                    cmd('input click-widget p2_col_3')
                    cmd('step 1')
                    assert state_array('pane_sort_col')[2] == '3', state_array('pane_sort_col')
                    assert 'sorted by In' in cmd('dump layout text')
                    # Split right pane vertically -> clones parent Metrics Table (view + sort col), then switch to Git Diff.
                    cmd('input click-widget p2_split_v')
                    cmd('step 1')
                    assert state_fields()['pane_leaf_count'] == '3', state_fields()
                    assert state_array('pane_view')[4] == '2' and state_array('pane_sort_col')[4] == '3', (
                        state_array('pane_view'), state_array('pane_sort_col')
                    )
                    cmd('input click-widget p4_view')
                    cmd('step 1')
                    cmd('input click-widget p4_view:Git Diff')
                    cmd('step 1')
                    cmd('project select hot.c')
                    cmd('project diff-sync')
                    cmd('step 1')
                    diff_ui = cmd('dump layout text')
                    assert 'diff --git a/hot.c b/hot.c' in diff_ui and '+  return 3;' in diff_ui and '-  return 2;' in diff_ui, diff_ui
                    # Close the bottom-right pane and undo it back.
                    cmd('input click-widget p4_close')
                    cmd('step 1')
                    assert state_fields()['pane_leaf_count'] == '2', state_fields()
                    chord('z')
                    assert state_fields()['pane_leaf_count'] == '3', state_fields()

                    # Typing '>' in Quick-Jump switches to Command Palette; live preview + Esc revert + Enter commit + Undo.
                    chord('p')
                    cmd('input text >recency')
                    cmd('step 1')
                    st_cp = state_fields()
                    assert st_cp['modal'] == '3' and st_cp['color_mode'] == '4' and st_cp['preview_color'] == '3', st_cp
                    cmd('input key esc')
                    cmd('step 1')
                    st_esc = state_fields()
                    assert st_esc['modal'] == '0' and st_esc['color_mode'] == '4' and st_esc['preview_color'] == '4', st_esc

                    # Ctrl+Shift+P Command Palette commits Zoom to Project Root and Metric: Code lines (with undo).
                    chord('p', shift=True)
                    assert state_fields()['modal'] == '3', state_fields()
                    cmd('input text zoom root')
                    cmd('step 1')
                    cmd('input key enter')
                    cmd('step 1')
                    assert state_fields()['treemap_zoom'] == '0', state_fields()

                    chord('p', shift=True)
                    cmd('input text code lines')
                    cmd('step 1')
                    st_mp = state_fields()
                    assert st_mp['preview_metric'] == '1' and st_mp['metric'] != '1', st_mp
                    cmd('input key enter')
                    cmd('step 1')
                    assert state_fields()['metric'] == '1', state_fields()
                    chord('z')
                    assert state_fields()['metric'] != '1', state_fields()

                    # Exercise tooltip dwell, narrow pane header overflow, and dynamic visible-line source gutter.
                    cmd('input hover-widget open')
                    cmd('step 2 250')
                    tip = cmd('dump tooltip')
                    assert 'Open a project folder' in tip, tip

                    long_file = git_root / 'long_lines.c'
                    long_file.write_text(''.join(f'int line_var_{i} = {i};\n' for i in range(1, 1205)))
                    cmd('project select long_lines.c')
                    cmd('step 2')
                    cmd('input click-widget p2_view')
                    cmd('step 1')
                    cmd('input click-widget p2_view:Source')
                    cmd('step 2')
                    # Click inside source pane to give it keyboard focus for Home/End.
                    src_widgets = cmd('dump layout widgets')
                    m_p2 = re.search(r'WIDGET "p2_view" x=(\d+) y=(\d+)', src_widgets)
                    assert m_p2, src_widgets
                    src_x = int(m_p2.group(1)) + 40
                    src_y = int(m_p2.group(2)) + 60
                    cmd(f'input click {src_x} {src_y}')
                    cmd('step 1')

                    def source_gutter_span():
                        txt = cmd('dump layout text')
                        rows = {}
                        for ln in txt.splitlines():
                            m = re.match(r'TEXT (\d+) (\d+) font=5 "([^"]*)"', ln)
                            if not m:
                                continue
                            rx, ry, label = int(m.group(1)), int(m.group(2)), m.group(3)
                            if rx >= int(m_p2.group(1)) - 12:
                                rows.setdefault(ry, []).append((rx, label))
                        for ry in sorted(rows):
                            items = sorted(rows[ry])
                            if len(items) >= 2 and items[0][1].strip().isdigit() and 'int ' in items[1][1]:
                                return items[1][0] - items[0][0], int(items[0][1].strip())
                        raise AssertionError(f'no source line row found: {rows}')

                    cmd('input key home')
                    cmd('step 2')
                    span_top, line_top = source_gutter_span()
                    assert line_top < 100 and span_top == 40, (span_top, line_top)

                    cmd('input key end')
                    cmd('step 2')
                    span_bot, line_bot = source_gutter_span()
                    assert line_bot >= 1000 and span_bot == 58, (span_bot, line_bot)

                    cmd('input key home')
                    cmd('step 2')
                    span_back, line_back = source_gutter_span()
                    assert line_back < 100 and span_back == 40, (span_back, line_back)

                    # Split the source pane horizontally twice -> narrow panes collapse splits into overflow '⋯'.
                    cmd('input click-widget p2_split_h')
                    cmd('step 2')
                    cmd('input click-widget p2_split_h')
                    cmd('step 2')
                    ov_widgets = cmd('dump layout widgets')
                    assert 'WIDGET "p2_more"' in ov_widgets and 'WIDGET "p8_more"' in ov_widgets, ov_widgets
                    cmd('input click-widget p2_more')
                    cmd('step 1')
                    ov_menu = cmd('dump layout widgets')
                    assert 'WIDGET "p2_ov_split_h"' in ov_menu and 'WIDGET "p2_ov_split_v"' in ov_menu, ov_menu
                    cmd('input key esc')
                    cmd('step 1')

                    # Exercise Decision & Assumption Inbox: extraction, live-preview filter,
                    # Accept / Lock (.managerc_contracts) / Redirect note, Checkpoint, and persistence.
                    dec_file = git_root / 'limits.c'
                    dec_file.write_text('#define ITEM_MAX 128\nvoid push(int n) {\n  (void)n;\n}\n')
                    subprocess.run(['git', '-C', str(git_root), 'add', 'limits.c'], check=True, stdout=subprocess.DEVNULL)
                    subprocess.run(['git', '-C', str(git_root), '-c', 'user.name=Test', '-c', 'user.email=test@example.com',
                                    'commit', '-m', 'Add baseline limit'], check=True, stdout=subprocess.DEVNULL)
                    dec_file.write_text('#define ITEM_MAX 256\nvoid push(int n) {\n  if (n >= ITEM_MAX) return;\n}\n')
                    subprocess.run(['git', '-C', str(git_root), 'add', 'limits.c'], check=True, stdout=subprocess.DEVNULL)
                    subprocess.run(['git', '-C', str(git_root), '-c', 'user.name=Test', '-c', 'user.email=test@example.com',
                                    'commit', '-m', 'Raise item cap\n\nTradeoff: Fixed cap avoids allocator in hot loop'],
                                   check=True, stdout=subprocess.DEVNULL)
                    (git_root / '.managerc_decisions').write_text(
                        'footprint | limits.c:1 | Uses static scratch | Keep memory bounded\n'
                    )
                    cmd('project decision-scope 1')
                    cmd('project decision-sync')
                    cmd('step 2')
                    dec_out = cmd('project decisions')
                    assert 'Limit changed: ITEM_MAX' in dec_out, dec_out
                    assert 'Silent drop/truncation' in dec_out, dec_out
                    assert 'Tradeoff: Fixed cap avoids allocator' in dec_out, dec_out
                    assert 'Uses static scratch' in dec_out, dec_out

                    cmd('input click-widget decisions_toggle')
                    cmd('step 2')
                    dec_widgets = cmd('dump layout widgets')
                    m_dec_filt = re.search(r'WIDGET "(p\d+_dec_filt)"', dec_widgets)
                    assert m_dec_filt, dec_widgets
                    filt_key = m_dec_filt.group(1)

                    # Live-preview Filter dropdown: hover 'Caps' previews without committing, Esc reverts.
                    cmd(f'input click-widget {filt_key}')
                    cmd('step 1')
                    cmd(f'input hover-widget {filt_key}:Caps')
                    cmd('step 1')
                    st_df = state_fields()
                    assert st_df['decision_filter'] == '0' and st_df['decision_preview_filter'] == '2', st_df
                    cmd('input key esc')
                    cmd('step 1')
                    st_df2 = state_fields()
                    assert st_df2['decision_filter'] == '0' and st_df2['decision_preview_filter'] == '0', st_df2

                    # Keyboard triage: Accept ('a'), Lock ('l'), Redirect ('r' + text + Enter).
                    cmd('input key a')
                    cmd('step 2')
                    dec_after_a = cmd('project decisions')
                    assert 'accepted=1' in dec_after_a, dec_after_a

                    cmd('input key l')
                    cmd('step 2')
                    dec_after_l = cmd('project decisions')
                    assert 'locked=1' in dec_after_l, dec_after_l
                    contracts_file = git_root / '.managerc_contracts'
                    assert contracts_file.exists() and 'lock ' in contracts_file.read_text(), contracts_file

                    cmd('input key r')
                    cmd('step 1')
                    cmd('input text Make growable')
                    cmd('step 1')
                    cmd('input key enter')
                    cmd('step 2')
                    dec_after_r = cmd('project decisions')
                    assert 'rejected=1' in dec_after_r and 'Make growable' in dec_after_r, dec_after_r

                    # Explain ('e') marks the remaining pending card as an agent question.
                    cmd('input key e')
                    cmd('step 2')
                    redir_reply = cmd('project redirects')
                    assert 'redirects=1 explain=1 locked=1' in redir_reply, redir_reply
                    assert 'REDIRECT ' in redir_reply and 'EXPLAIN ' in redir_reply, redir_reply

                    # Standalone CLI `./bin/fastc redirects <repo> --check` reads persisted feedback & contracts.
                    cli_res = subprocess.run(['./bin/fastc', 'redirects', str(git_root), '--check'],
                                             env=dict(os.environ, XDG_STATE_HOME=tmp + '/state'),
                                             capture_output=True, text=True)
                    assert cli_res.returncode == 1, (cli_res.returncode, cli_res.stdout)
                    assert '## Redirects' in cli_res.stdout and 'Make growable' in cli_res.stdout, cli_res.stdout
                    assert '## Explain' in cli_res.stdout and '## Locked Contracts' in cli_res.stdout, cli_res.stdout

                    # Switch filter to All, verify multi-select keeps dec_canvas stationary (0px shift),
                    # and clicking away deselects both mask and focused row (Win32 semantics).
                    cmd(f'input click-widget {filt_key}')
                    cmd('step 1')
                    cmd(f'input click-widget {filt_key}:All')
                    cmd('step 1')
                    dec_prefix = filt_key.split('_')[0]
                    m_cv_before = re.search(rf'WIDGET "{dec_prefix}_dec_canvas" x=\d+ y=(\d+) ', cmd('dump layout widgets'))
                    assert m_cv_before, cmd('dump layout widgets')
                    chord('a')
                    cmd('step 1')
                    assert int(state_fields()['decision_sel_mask']) > 0, state_fields()
                    w_multi = cmd('dump layout widgets')
                    assert f'WIDGET "{dec_prefix}_dec_bacc"' in w_multi, w_multi
                    m_cv_after = re.search(rf'WIDGET "{dec_prefix}_dec_canvas" x=\d+ y=(\d+) ', w_multi)
                    assert m_cv_after and m_cv_after.group(1) == m_cv_before.group(1), (m_cv_before.group(1), m_cv_after)
                    # Click away (left Files pane footer) -> Win32 click-away deselects Decisions.
                    cmd('input click 40 770')
                    cmd('step 1')
                    st_away = state_fields()
                    assert st_away['decision_sel_mask'] == '0' and st_away['decision_selected'] == '-1', st_away

                    cmd('project decision-checkpoint')
                    cmd('step 1')
                    dec_cp = cmd('project decisions')
                    assert 'checkpoint=none' not in dec_cp, dec_cp

                    # Reopen project and verify triage + checkpoint persisted on disk.
                    cmd('project open ' + str(git_root))
                    cmd('project decision-sync')
                    cmd('step 2')
                    dec_reloaded = cmd('project decisions')
                    assert 'accepted=1' in dec_reloaded and 'locked=1' in dec_reloaded and 'rejected=1' in dec_reloaded and 'explain=1' in dec_reloaded, dec_reloaded
                    assert 'checkpoint=none' not in dec_reloaded, dec_reloaded

                    # Verify DEP card in decision_scanner plugin (README sentence + line/byte stats).
                    dep_dir = git_root / 'third_party' / 'minijson'
                    dep_dir.mkdir(parents=True)
                    (dep_dir / 'README.md').write_text('# minijson\n\nTiny zero-allocation JSON parser for embedded C. More info.\n')
                    (dep_dir / 'minijson.h').write_text('/* minijson header */\nint mj_parse(const char *s);\n')
                    subprocess.run(['git', '-C', str(git_root), 'add', 'third_party/minijson'], check=True, stdout=subprocess.DEVNULL)
                    subprocess.run(['git', '-C', str(git_root), '-c', 'user.name=Test', '-c', 'user.email=test@example.com',
                                    'commit', '-m', 'Add minijson'], check=True, stdout=subprocess.DEVNULL)
                    cmd('project decision-scope 1')
                    cmd('project decision-sync')
                    cmd('step 2')
                    dec_dep_out = cmd('project decisions')
                    assert 'Dependency added: third_party/minijson (' in dec_dep_out, dec_dep_out
                    assert 'Tiny zero-allocation JSON parser for embedded C.' in dec_dep_out, dec_dep_out
                    dec_dep_text = cmd('dump layout text')
                    assert 'TEXT ' in dec_dep_text and '"DEP"' in dec_dep_text, dec_dep_text
                    assert 'Dependency added: third_party/' in dec_dep_text, dec_dep_text
                    assert 'Tiny zero-allocation JSON parser' in dec_dep_text, dec_dep_text

                    # Verify Treemap Win32 click-away deselection, large-diff fallback tooltip (hot.c),
                    # and small-diff highlighted tooltip (cold.c, 1-line edit).
                    cmd('input click-widget decisions_toggle')
                    cmd('step 2')
                    (git_root / 'cold.c').write_text((git_root / 'cold.c').read_text() + '\nint cold_tip_marker = 7;\n')
                    cmd('project open ' + str(git_root))
                    cmd('project git-sync')
                    cmd('project decision-scope 0')
                    cmd('project decision-sync')
                    cmd('step 2')
                    tm_txt = cmd('dump layout text')
                    m_hot = re.search(r'TEXT (\d+) (\d+) font=0 "hot\.c"', tm_txt)
                    m_cold = re.search(r'TEXT (\d+) (\d+) font=0 "cold\.c"', tm_txt)
                    assert m_hot and m_cold, tm_txt
                    hx, hy = int(m_hot.group(1)) + 8, int(m_hot.group(2)) + 6
                    cx, cy = int(m_cold.group(1)) + 8, int(m_cold.group(2)) + 6
                    # Hover hot.c -> readout shows hot.c; move away -> readout clears (no selection semantics).
                    cmd(f'input move {hx} {hy}')
                    cmd('step 1')
                    assert 'hot.c   \u00b7' in cmd('dump layout text'), cmd('dump layout text')
                    cmd('input click 20 790')
                    cmd('step 1')
                    assert 'hot.c   \u00b7' not in cmd('dump layout text'), cmd('dump layout text')
                    # Hover large-diff hot.c -> falls back to Host tooltip noting diff size.
                    cmd(f'input move {hx} {hy}')
                    cmd('step 28 20')
                    hot_tip = cmd('dump tooltip')
                    assert 'for Git Diff' in hot_tip, hot_tip
                    # Hover small-diff cold.c -> rich highlighted diff tooltip renders added line
                    # right over the treemap (x < 780) and suppresses plain Host tooltip.
                    cmd(f'input move {cx} {cy}')
                    cmd('step 28 20')
                    tip_txt = cmd('dump layout text')
                    m_tip_line = re.search(r'TEXT (\d+) \d+ font=5 "\+int cold_tip_marker = 7;"', tip_txt)
                    assert m_tip_line and int(m_tip_line.group(1)) < 780, tip_txt
                    assert 'OK tooltip=""' in cmd('dump tooltip'), cmd('dump tooltip')

                    # Verify relative Git diff line counts (numstat), Prospero-style managerc.ini sync,
                    # external live reload with comment preservation + non-fatal diagnostics, and live Options drawer.
                    git_stat = cmd('project git')
                    assert 'max_diff_lines=' in git_stat and 'max_diff_lines=0' not in git_stat, git_stat
                    cmd('input click-widget color_mode')
                    cmd('step 1')
                    cmd('input click-widget "color_mode:Git diff"')
                    cmd('step 2')
                    # Main Options Drawer (global Interface settings + jump to Treemap options).
                    cmd('input click-widget options_toggle')
                    cmd('step 1')
                    opt_audit = cmd('audit layout')
                    assert 'issues=0' in opt_audit, opt_audit
                    opt_drawer_w = cmd('dump layout widgets')
                    assert 'WIDGET "opt_panel_chrome"' in opt_drawer_w, opt_drawer_w
                    assert 'WIDGET "opt_open_tm"' in opt_drawer_w, opt_drawer_w
                    # Jump from global Options Drawer directly into Treemap Options Popover.
                    cmd('input click-widget opt_open_tm')
                    cmd('step 1')
                    tm_pop_w = cmd('dump layout widgets')
                    assert 'WIDGET "opt_git_style"' in tm_pop_w, tm_pop_w
                    assert 'WIDGET "opt_hue_ext"' in tm_pop_w, tm_pop_w
                    assert 'WIDGET "opt_wrap"' in tm_pop_w, tm_pop_w
                    assert 'WIDGET "opt_bins"' in tm_pop_w, tm_pop_w
                    # Escape layering: open dropdown -> Esc closes dropdown only -> popover stays open.
                    cmd('input click-widget opt_git_style')
                    cmd('step 1')
                    assert 'issues=0' in cmd('audit layout')
                    cmd('input key esc')
                    cmd('step 1')
                    assert 'WIDGET "opt_git_style"' in cmd('dump layout widgets')
                    # Switching git_diff style visibly changes DrawStream hash and writes managerc.ini.
                    cmd('project opt git_diff style intensity')
                    cmd('step 2')
                    h_int = cmd('dump layout hash')
                    cmd('project opt git_diff style magnitude')
                    cmd('step 2')
                    h_mag = cmd('dump layout hash')
                    cmd('project opt git_diff style diverging')
                    cmd('step 2')
                    h_div = cmd('dump layout hash')
                    assert h_int != h_mag and h_mag != h_div, (h_int, h_mag, h_div)
                    # Filetype hue override via [colors] updates project colors live.
                    cmd('project opt colors .c 185.0')
                    cmd('step 1')
                    assert 'HUE .c 185.0' in cmd('project colors'), cmd('project colors')
                    # Verify managerc.ini comment preservation + external edit live reload + non-fatal diag.
                    ini_file = Path(run_env['XDG_CONFIG_HOME']) / 'managerc' / 'managerc.ini'
                    assert ini_file.is_file(), ini_file
                    ini_text = ini_file.read_text()
                    assert '# managerc.ini: settings for ManagerC' in ini_text, ini_text
                    assert 'style = diverging' in ini_text, ini_text
                    assert '.c = 185.0' in ini_text, ini_text
                    ini_file.write_text(
                        ini_text.replace('style = diverging', '# custom user comment\nstyle = magnitude\nunknown_knob = 42')
                    )
                    # Touch mtime slightly forward if same second, then trigger poll via project open.
                    os.utime(ini_file, (time.time() + 2, time.time() + 2))
                    cmd('project open ' + str(git_root))
                    cmd('step 2')
                    opt_out = cmd('project options')
                    assert 'style=1' in opt_out, opt_out
                    assert 'diag=none' not in opt_out and 'unknown_knob' in opt_out, opt_out
                    cmd('project opt git_diff intensity 1.25')
                    cmd('step 1')
                    ini_after = ini_file.read_text()
                    assert '# custom user comment' in ini_after, ini_after
                    assert 'intensity = 1.25' in ini_after, ini_after
                    cmd('project opt-reset')
                    cmd('step 2')
                    opt_reset = cmd('project options')
                    assert 'style=0' in opt_reset and 'intensity=1.00' in opt_reset and 'diag=none' in opt_reset, opt_reset
                    # Floating dropdown extending below Treemap Options popover must not hover/click Decisions underneath.
                    cmd('input click-widget decisions_toggle')
                    cmd('step 2')
                    cmd('input click-widget p0_tm_more')
                    cmd('step 2')
                    cmd('input click-widget opt_hue_ext')
                    cmd('step 2')
                    cmd('input hover-widget opt_hue_ext:.md')
                    cmd('step 2')
                    drop_txt = cmd('dump layout text')
                    assert '"Accept"' not in drop_txt and '"Redirect"' not in drop_txt, drop_txt
                    cmd('input click-widget opt_hue_ext:.md')
                    cmd('step 2')
                    assert state_fields()['decision_selected'] == '-1', state_fields()
                    cmd('input click-widget decisions_toggle')
                    cmd('step 1')
                    cmd('input key esc')
                    cmd('step 1')
                    assert 'WIDGET "opt_git_style"' not in cmd('dump layout widgets')

                    # Phase 5C verification: Confirm modal for irreversible opt_reset, unified Decisions Ctrl+Z/Ctrl+Y undo,
                    # View URI navigation (miller:// + diff://?scope=all), and collapsible Ctrl+B file rail.
                    cmd('input click-widget options_toggle')
                    cmd('step 1')
                    cmd('input click-widget opt_reset')
                    cmd('step 1')
                    assert state_fields()['modal'] == '4', state_fields()
                    assert 'OK issues=0' in cmd('audit layout'), cmd('audit layout')
                    cmd('input click-widget confirm_cancel')
                    cmd('step 1')
                    assert state_fields()['modal'] == '0', state_fields()

                    # Decisions unified Ctrl+Z / Ctrl+Y undo via decision_tx + decision-goto.
                    cmd('input click-widget decisions_toggle')
                    cmd('step 2')
                    dec_before = cmd('project decisions')
                    assert 'explain=1' in dec_before and 'accepted=0' in dec_before, dec_before
                    tx_before = int(state_fields()['decision_tx'])
                    cmd('input key down')
                    cmd('step 1')
                    cmd('input key a')
                    cmd('step 3')
                    tx_after = int(state_fields()['decision_tx'])
                    assert tx_after > tx_before, (tx_before, tx_after)
                    dec_after = cmd('project decisions')
                    assert 'accepted=1' in dec_after and 'explain=0' in dec_after, dec_after
                    chord('z')
                    cmd('step 2')
                    assert int(state_fields()['decision_tx']) == tx_before, state_fields()
                    dec_undone = cmd('project decisions')
                    assert 'explain=1' in dec_undone and 'accepted=0' in dec_undone, dec_undone
                    chord('y')
                    cmd('step 2')
                    assert int(state_fields()['decision_tx']) == tx_after, state_fields()
                    dec_redone = cmd('project decisions')
                    assert 'accepted=1' in dec_redone and 'explain=0' in dec_redone, dec_redone
                    chord('z')
                    cmd('step 2')
                    cmd('input click-widget decisions_toggle')
                    cmd('step 1')

                    # Collapsible left file rail (Ctrl+B) with undo + View URI Omnibar (miller://).
                    chord('b')
                    assert state_fields()['hide_file_rail'] == '1', state_fields()
                    assert 'OK issues=0' in cmd('audit layout'), cmd('audit layout')
                    chord('z')
                    assert state_fields()['hide_file_rail'] == '0', state_fields()

                    chord('p')
                    cmd('input text miller://')
                    cmd('step 1')
                    cmd('input key enter')
                    cmd('step 2')
                    assert state_fields()['files_miller_mode'] == '1', state_fields()
                    assert 'OK issues=0' in cmd('audit layout'), cmd('audit layout')
                    cmd('input keydown alt')
                    cmd('input key left')
                    cmd('step 1')
                    cmd('input keyup alt')
                    cmd('step 1')

                    # Phase 5D verification: Ctrl+T / Ctrl+W / Ctrl+Shift+T closed-tab reopen & unified Omnibar (@project + open tabs).
                    cmd('input keydown ctrl')
                    cmd('input key t')
                    cmd('step 1')
                    cmd('input keyup ctrl')
                    cmd('step 1')
                    cmd('input keydown ctrl')
                    cmd('input key w')
                    cmd('step 1')
                    cmd('input keyup ctrl')
                    cmd('step 1')
                    assert int(state_fields()['closed_tab_count']) >= 1, state_fields()
                    closed_before = int(state_fields()['closed_tab_count'])
                    cmd('input keydown ctrl')
                    cmd('input keydown shift')
                    cmd('input key t')
                    cmd('step 1')
                    cmd('input keyup shift')
                    cmd('input keyup ctrl')
                    cmd('step 1')
                    assert int(state_fields()['closed_tab_count']) == closed_before - 1, state_fields()
                    assert 'OK issues=0' in cmd('audit layout'), cmd('audit layout')
                    cmd('input keydown ctrl')
                    cmd('input key w')
                    cmd('step 1')
                    cmd('input keyup ctrl')
                    cmd('step 1')

                    chord('p')
                    cmd('input text @')
                    cmd('step 1')
                    assert 'OK issues=0' in cmd('audit layout'), cmd('audit layout')
                    cmd('input key esc')
                    cmd('step 1')

                    # Verify ManagerC co-loads treemap + decision_scanner + hotspots + graph plugins and hot-reloads live.
                    plist = cmd('plugins')
                    assert 'name=treemap' in plist and 'draw_pane' in plist and 'query' in plist, plist
                    assert 'name=decision_scanner' in plist and 'query' in plist, plist
                    assert 'name=hotspots' in plist and 'draw_pane' in plist, plist
                    assert 'name=graph' in plist and 'draw_pane' in plist, plist
                    rel_tm = cmd('reload plugin treemap')
                    assert 'OK plugin=treemap' in rel_tm and 'state_migrated=1' in rel_tm, rel_tm
                    # Verify Host commit-size history and Horizon Graph plugin (All vs Hide deps).
                    cmd('project history-sync')
                    cmd('step 2')
                    hist_out = cmd('project history')
                    assert 'available=1 scanning=0' in hist_out and 'points=' in hist_out, hist_out
                    assert 'total=' in hist_out and 'own=' in hist_out, hist_out
                    cmd('input click-widget p0_view')
                    cmd('step 1')
                    cmd('input click-widget p0_view:Graph')
                    cmd('step 2')
                    assert 'issues=0' in cmd('audit layout')
                    g_all_txt = cmd('dump layout text')
                    assert '"Total codebase"' in g_all_txt, g_all_txt
                    h_gr_all = cmd('dump layout hash')
                    cmd('input click-widget gr_hide_deps')
                    cmd('step 2')
                    g_own_txt = cmd('dump layout text')
                    assert '"Own code"' in g_own_txt and '"Total codebase"' not in g_own_txt, g_own_txt
                    assert cmd('dump layout hash') != h_gr_all
                    cmd('input click-widget gr_xmode')
                    cmd('step 1')
                    assert '"By time"' in cmd('dump layout text')
                    cmd('input click-widget gr_style')
                    cmd('step 1')
                    cmd('input click-widget gr_style:Linear')
                    cmd('step 2')
                    assert 'issues=0' in cmd('audit layout')
                    cmd('input click-widget gr_style')
                    cmd('step 1')
                    cmd('input click-widget gr_style:Layered')
                    cmd('step 2')
                    assert 'issues=0' in cmd('audit layout')
                    lay_txt = cmd('dump layout text')
                    assert '"Layered"' in lay_txt and ('(root)' in lay_txt or 'engine' in lay_txt), lay_txt
                    rel_gr = cmd('reload plugin graph')
                    assert 'OK plugin=graph' in rel_gr and 'state_migrated=1' in rel_gr, rel_gr
                    rel_ds = cmd('reload plugin decision_scanner')
                    assert 'OK plugin=decision_scanner' in rel_ds and 'state_migrated=1' in rel_ds, rel_ds
                    rel_hs = cmd('reload plugin hotspots')
                    assert 'OK plugin=hotspots' in rel_hs and 'state_migrated=1' in rel_hs, rel_hs
                    cmd('step 1')

                    # Exercise Treemap panel-specific Ctrl+F (unique match opens directly; multi-match escalates to Quick-Jump).
                    cmd('input click-widget p0_view')
                    cmd('step 1')
                    cmd('input click-widget p0_view:Treemap')
                    cmd('step 2')
                    chord('f')
                    assert 'WIDGET "tm_find_close"' in cmd('dump layout widgets'), cmd('dump layout widgets')
                    cmd('input text renderer.c')
                    cmd('step 1')
                    cmd('input key enter')
                    cmd('step 2')
                    assert 'selected=engine/renderer.c' in cmd('project status'), cmd('project status')
                    # Return to Treemap if lens verb switched pane view.
                    cmd('input click-widget p0_view')
                    cmd('step 1')
                    cmd('input click-widget p0_view:Treemap')
                    cmd('step 2')
                    # Multi-match query escalates to Quick-Jump palette (modal == 2); Tab + Enter opens match.
                    chord('f')
                    cmd('input text .c')
                    cmd('step 1')
                    cmd('input key enter')
                    cmd('step 2')
                    assert state_fields()['modal'] == '2', state_fields()
                    cmd('input key tab')
                    cmd('step 1')
                    cmd('input key enter')
                    cmd('step 2')
                    assert state_fields()['modal'] == '0', state_fields()

                    # Exercise unified Command Palette inline settings (Ctrl+Shift+P -> font -> mc_pal__sl*).
                    chord('p', shift=True)
                    assert state_fields()['modal'] == '3', state_fields()
                    cmd('input text font')
                    cmd('step 1')
                    pal_w = cmd('dump layout widgets')
                    assert 'WIDGET "mc_pal__sl' in pal_w, pal_w
                    cmd('input key esc')
                    cmd('step 1')
                    assert state_fields()['modal'] == '0', state_fields()

                    # Milestone 6: capability-ranked right-click context menu on a Treemap directory.
                    cmd('input click-widget p0_view')
                    cmd('step 1')
                    cmd('input click-widget p0_view:Treemap')
                    cmd('step 2')
                    cmd('input click-widget color_mode')
                    cmd('step 1')
                    cmd('input click-widget "color_mode:File type"')
                    cmd('step 2')
                    cmd('input click-widget p0_tm_more')
                    cmd('step 1')
                    if state_fields()['hide_wrappers'] == '1':
                        cmd('input click-widget opt_wrap')
                        cmd('step 1')
                    cmd('input key esc')
                    cmd('step 1')
                    # Hide long_lines.c (90% of root treemap bytes) so engine/ folder tile is labeled.
                    tm_pre_txt = cmd('dump layout text')
                    m_long = re.search(r'TEXT (\d+) (\d+) font=0 "long_lines\.c"', tm_pre_txt)
                    if m_long:
                        cmd(f'input rclick {int(m_long.group(1)) + 8} {int(m_long.group(2)) + 6}')
                        cmd('step 2')
                        cmd('input click-widget tm_ctx_hide')
                        cmd('step 2')
                    tm_m6_txt = cmd('dump layout text')
                    m_eng = re.search(r'TEXT (\d+) (\d+) font=1 "engine(?:  |")', tm_m6_txt)
                    assert m_eng, tm_m6_txt
                    cmd(f'input rclick {int(m_eng.group(1)) + 8} {int(m_eng.group(2)) + 4}')
                    cmd('step 2')
                    ctx_w = cmd('dump layout widgets')
                    assert 'WIDGET "tm_ctx_zoom"' in ctx_w, ctx_w
                    assert 'WIDGET "tm_ctx_alt_1"' in ctx_w and 'label="Open in Miller Columns"' in ctx_w, ctx_w
                    assert 'WIDGET "tm_ctx_alt_2"' in ctx_w and 'label="Open in Metrics Table"' in ctx_w, ctx_w
                    cmd('input click-widget tm_ctx_alt_1')
                    cmd('step 2')
                    assert state_fields()['files_miller_mode'] == '1', state_fields()
                    assert state_array('pane_view')[0] == '3', state_array('pane_view')

                    # Milestone 6: [viewers] INI extension override opens .c files in Git Diff even in File type lens.
                    cmd('input click-widget p0_view')
                    cmd('step 1')
                    cmd('input click-widget p0_view:Treemap')
                    cmd('step 2')
                    ini_text_m6 = ini_file.read_text()
                    ini_file.write_text(ini_text_m6 + '\n[viewers]\n.c = diff\n')
                    os.utime(ini_file, (time.time() + 4, time.time() + 4))
                    cmd('project open ' + str(git_root))
                    cmd('step 3')
                    tm_ini_txt = cmd('dump layout text')
                    m_cfile = re.search(r'TEXT (\d+) (\d+) font=0 "(?:hot|renderer)\.c"', tm_ini_txt)
                    assert m_cfile, tm_ini_txt
                    cmd(f'input click {int(m_cfile.group(1)) + 8} {int(m_cfile.group(2)) + 6}')
                    cmd('step 2')
                    assert state_array('pane_view')[0] == '1', state_array('pane_view')

                    # Exercise two-phase SPMD background metric scan (>32 uncached files).
                    batch_root = Path(tmp) / 'batch project'
                    batch_root.mkdir()
                    for idx in range(48):
                        (batch_root / f'mod_{idx:02d}.c').write_text(f'int f{idx}(void) {{\n  return {idx};\n}}\n')
                    cmd('project open ' + str(batch_root))
                    cmd('project tree-sync')
                    cmd('step 1')
                    batch_tree = cmd('project tree')
                    assert 'tree_count=49 truncated=0 scanning=0' in batch_tree, batch_tree
                    assert 'lines=144 code_lines=144 statements=48' in batch_tree, batch_tree
            finally:
                p.terminate()
                p.wait(timeout=4)
print('ManagerC projects: PASS')
