"""Integration check: run after make fastc."""
import os, re, subprocess, tempfile, time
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
        with subprocess.Popen(['bin/fastc','--app','apps/managerc','--stdio','--headless','--no-watch',
                               '--status-out',tmp+'/status'], env=dict(os.environ, XDG_STATE_HOME=tmp+'/state'),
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

                    # Exercise ManagerC find bar, text selection, copy (>1 KiB), and split drag + undo.
                    cmd('project select search.c')
                    cmd('step 1')
                    assert ('bytes=%d' % len(big_text)) in cmd('project status')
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
                    default_split = min(332, win_w // 3)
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

                    cmd('project select test.c')
                    cmd('step 1')
                else:
                    src.unlink()
                    time.sleep(.3)
                    assert 'unavailable' in cmd('project status')
            finally:
                p.terminate()
                p.wait(timeout=4)
print('ManagerC projects: PASS')
