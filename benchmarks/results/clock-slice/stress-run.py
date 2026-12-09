import sys,csv
from pathlib import Path
sys.path.insert(0, str(Path('base/user/tests/host').resolve()))
from mem_strategies import MARK,RESULT,METRICS
from qemu_session import run_command
def parse(out):
    assert RESULT.findall(out)==['37']
    marks={int(tag):dict(zip(METRICS,map(int,vs))) for tag,pid,*vs in MARK.findall(out)}
    assert set(marks)=={100,101,102}
    return [dict(phase=name,**{k:marks[b][k]-marks[a][k] for k in METRICS}) for name,a,b in [('clean_reuse',100,101),('verify_dirty',101,102)]]
with open('stress.csv','x') as f:
    w=csv.DictWriter(f,fieldnames=['round','variant','phase',*METRICS]);w.writeheader()
    for i in range(1,7):
        for v in (('base','probe') if i%2 else ('probe','base')):
            rows=run_command('qemu-system-riscv64',Path(f'stress-pair/{v}/kernel.elf').resolve(),'memobserve membhot.elf',parse,timeout=60)
            for row in rows:w.writerow(dict(round=i,variant=v,**row))
            f.flush()
