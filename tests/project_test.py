"""Integration check: run after make fastc."""
import os, subprocess, tempfile, time
from pathlib import Path

with tempfile.TemporaryDirectory() as tmp:
    root = Path(tmp) / 'source tree'
    root.mkdir()
    src = root / 'test.c'
    src.write_text('abc')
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
                else:
                    src.unlink()
                    time.sleep(.3)
                    assert 'unavailable' in cmd('project status')
            finally:
                p.terminate()
                p.wait(timeout=4)
print('ManagerC projects: PASS')
