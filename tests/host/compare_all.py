"""EastOS four-area cross-branch measurements with identical workloads."""
import argparse
import csv
from datetime import datetime, timezone
import hashlib
import json
from pathlib import Path
import re
from statistics import median
import tarfile

from qemu_session import run_command

V = ('main', 'try1', 'prev', 'opt', 'try2')
ELFS = ('cmphot.elf','cmpseq.elf','cmprand.elf','cmpfs.elf','cmpfsext.elf',
        'proccommon.elf','procmini.elf','procyield.elf','proccpu.elf')
RUNS = {
    'memory': ('run cmphot.elf','run cmpseq.elf','run cmprand.elf'),
    'process': ('run proccommon.elf',),
    'filesystem': ('run cmpfs.elf','run cmpfsext.elf'),
    'disk': ('cmpdisk seq','cmpdisk rand','cmpdisk mix'),
}
FIELDS = ('round','variant','area','metric','phase','kind','n','bytes','ticks',
          'value','unit','min_ticks','max_ticks','p99_lo','p99_hi','p999_lo','p999_hi','detail',
          'elf_sha256','kernel_sha256')
WIN = tuple(f'mix{i:02}' for i in range(1,9))
CHK = {'seq':(1048576,15722179962359653157),'rand':(1048576,16521537671805674277),
       'mix':(3969024,3688248351318279973)}


def readouts(lines, prefix, schema):
    results=[]
    for line in lines:
        if not line.startswith(prefix+' '):
            continue
        suffix=line[len(prefix)+1:].split()
        fields=[v.split('=',1) for v in suffix]
        if any(len(x)!=2 for x in fields) or tuple(x[0] for x in fields)!=schema:
            raise ValueError(f'记录格式不一致：{line}')
        vals={k:(v if k in ('case','phase','op','mode') else int(v)) for k,v in fields}
        if any(v<0 for v in vals.values() if isinstance(v,int)):
            raise ValueError(f'出现负计数：{line}')
        results.append(vals)
    return results


def unique(rows,key):
    ans={key(r):r for r in rows}
    if len(ans)!=len(rows): raise ValueError('报告含重复记录')
    return ans


def metric(key,n,ticks,size=0,*,phase='',mode='wall',kind='summary',detail='',bounds=None):
    if min(n,ticks)<=0: raise ValueError(f'空计时或样本：{key}')
    scale,unit={'wall':(0.0001,'ms'),'mean':(0.1/n,'us/op'),
                'rate':(1e7*n/(ticks*ticks),'ops/s')}[mode]
    return dict(metric=key,phase=phase,kind=kind,n=n,bytes=size,ticks=ticks,
                value=ticks*scale,unit=unit,detail=detail,**(bounds or {}))


def compare_guest(cmd,lines):
    if [l for l in lines if l.startswith('[run]')]!=['[run] result=37']:
        raise ValueError('来宾内容/退出验证未通过')
    rows=readouts(lines,'[compare]',('case','n','bytes','ticks'))
    req={'cmphot.elf':{'mem_hot':(16384,131072)},'cmpseq.elf':{'mem_seq':(1536,12288)},
         'cmprand.elf':{'mem_rand':(1536,12288)},'cmpfs.elf':{'fs_write':(512,524288),'fs_read':(512,524288)}}[cmd]
    if {k:(r['n'],r['bytes']) for k,r in unique(rows,lambda r:r['case']).items()}!=req:
        raise ValueError('负载次数或字节数不符')
    native=[l for l in lines if l.startswith('[paging] ')]
    return [metric(r['case'],r['n'],r['ticks'],r['bytes'],detail=native[0] if native and r['case'].startswith('mem_') else '')
            for r in rows]


def filesystem(lines):
    if lines.count('[cmpfs-ext] PASS')!=1 or lines.count('[run] result=37')!=1:
        raise ValueError('混合文件/元数据未通过')
    base=unique(readouts([l for l in lines if l != '[cmpfs-ext] PASS'],'[cmpfs-ext]',('phase','n','bytes','ticks')),lambda r:r['phase'])
    req={'create':(8,0),'openhit':(512,0),'openmiss':(512,0),'mixed':(512,278528)}
    # PASS is a separate terminator, not an operation row.
    if {k:(v['n'],v['bytes']) for k,v in base.items()}!=req:
        raise ValueError('文件负载次数或字节数不符')
    ops=unique(readouts(lines,'[cmpfs-ext-op]',('phase','op','n','bytes','ticks','min','max')),lambda r:r['op'])
    if {k:(r['n'],r['bytes']) for k,r in ops.items()}!={'read64':(192,12288),'read1024':(192,196608),
            'write64':(64,4096),'write1024':(64,65536)}: raise ValueError('混合比例不符')
    if sum(r['ticks'] for r in ops.values())>base['mixed']['ticks']: raise ValueError('分项时间超过混合全窗')
    result=[metric('fs_'+k,r['n'],r['ticks'],r['bytes'],mode='rate') for k,r in base.items()]
    for k,r in ops.items():
        if r['phase']!='mixed' or not r['n']*r['min']<=r['ticks']<=r['n']*r['max']:
            raise ValueError('文件延迟计数不符')
        result.append(metric('fs_mixed_'+k,r['n'],r['ticks'],r['bytes'],mode='mean',kind='detail',
                      bounds={'min_ticks':r['min'],'max_ticks':r['max']}))
    return result


def process(lines):
    if lines.count('[proc-common] PASS')!=1 or lines.count('[run] result=37')!=1:
        raise ValueError('进程用例未通过')
    life=unique(readouts(lines,'[proc-common-life]',('children','done','ticks','spawn_min','spawn_total',
        'spawn_max','wait_min','wait_total','wait_max')),lambda r:r['children'])
    y=readouts(lines,'[proc-common-yield]',('children','done','yields','ticks'))
    cpu=unique(readouts(lines,'[proc-common-cpu]',('epoch','children','done','ticks')),lambda r:r['epoch'])
    child=unique(readouts(lines,'[proc-common-child]',('mode','epoch','worker','ticks','maxgap')),
                 lambda r:(r['mode'],r['epoch'],r['worker']))
    pressure=readouts(lines,'[proc-common-pressure]',('peak','denied','recovered','ticks','recovery_ticks'))
    if {k:r['done'] for k,r in life.items()}!={1:8,3:24,7:56}: raise ValueError('生命周期样本数不符')
    if set(cpu)!={1,2,3} or len(y)!=1 or y[0]['yields']!=896 or any(r['children']!=7 or r['done']!=7
                 for r in [*cpu.values(),*y]): raise ValueError('主动让出或 CPU 负载不完整')
    if set(child)!={(m,e,w) for m,es in [('yield',(1,)),('cpu',(1,2,3))] for e in es for w in range(1,8)}:
        raise ValueError('逐进程数据缺失')
    if len(pressure)!=1 or tuple(pressure[0][k] for k in ('peak','denied','recovered'))!=(8,4,2):
        raise ValueError('峰值任务槽或恢复结果不一致')
    ans=[]
    for n,r in life.items():
        ans.append(metric(f'proc_batch{n}',r['done'],r['ticks']))
        for m in ('spawn','wait'):
            lo,hi,t=r[m+'_min'],r[m+'_max'],r[m+'_total']
            if not r['done']*lo<=t<=r['done']*hi or t>r['ticks']: raise ValueError('进程计时不符')
            ans.append(metric(f'proc_{m}{n}',r['done'],t,mode='mean',bounds={'min_ticks':lo,'max_ticks':hi}))
    ans.append(metric('proc_yield',896,y[0]['ticks']))
    ans.append(metric('proc_cpu',21,sum(r['ticks'] for r in cpu.values())))
    for (m,e,w),r in child.items():
        if not 0<r['maxgap']<=r['ticks']: raise ValueError('进程运行间隔不符')
        ans.append(metric(f'proc_{m}_child',1,r['ticks'],phase=f'{e}/{w}',kind='detail',
                          bounds={'max_ticks':r['maxgap']}))
    for e,r in cpu.items():
        ans.append(metric('proc_cpu_epoch',7,r['ticks'],phase=str(e),kind='detail'))
    r=pressure[0]
    ans.extend([metric('proc_pressure',7,r['ticks'],detail='peak=8; denied=4'),
                metric('proc_recovery',2,r['recovery_ticks'],detail='recovered=2')])
    return ans


def disk(case,lines):
    expected_status=f'[diskbench] PASS case={case} qd=1 sector=65536 sectors=65536'
    if [l for l in lines if l.startswith('[diskbench]')]!=[expected_status]:
        raise ValueError('临时盘防误写检查或磁盘用例未通过')
    checks=readouts(lines,'[diskbench-verify]',('bytes','checksum'))
    if len(checks)!=1 or (checks[0]['bytes'],checks[0]['checksum'])!=CHK[case]:
        raise ValueError('校验字节数或确定性校验摘要不符')
    walls=unique(readouts(lines,'[diskbench-phase]',('phase','ticks')),lambda r:r['phase'])
    ds=('phase','op','n','bytes','ticks','min','max','sum','p99_lo','p99_hi','p999_lo','p999_hi')
    ops=unique(readouts(lines,'[diskbench-op]',ds),lambda r:(r['phase'],r['op']))
    names=(*WIN,'mixall') if case=='mix' else (case,)
    if set(walls)!=set(names) or set(ops)!={(p,d) for p in names for d in ('read','write')}:
        raise ValueError('磁盘窗口或方向数量不符')
    ans=[]
    for p in names:
        a,b=(ops[p,d] for d in ('read','write'))
        n=(768,256) if p in WIN else (6144,2048) if p=='mixall' else (2048,2048)
        wall=walls[p]['ticks']
        if (a['n'],b['n'])!=n or a['sum']+b['sum']>wall:
            raise ValueError('磁盘窗口样本数或时钟不符')
        kind='detail' if p in WIN else 'summary'
        ans.append(metric(f'disk_{case}_all',sum(n),wall,sum(n)*512,phase=p,mode='rate',kind=kind,
                   detail=json.dumps(checks[0]) if kind=='summary' else ''))
        for r in (a,b):
            c,m,x,t=r['n'],r['min'],r['max'],r['ticks']
            if not (r['bytes']==c*512 and r['sum']==t and c*m<=t<=c*x and
                    m<=r['p99_lo']<=r['p99_hi']<=x and m<=r['p999_lo']<=r['p999_hi']<=x):
                raise ValueError('磁盘请求延迟或字节不一致')
            bounds={k:r[k] for k in ('p99_lo','p99_hi','p999_lo','p999_hi')}
            bounds.update(min_ticks=m,max_ticks=x)
            ans.append(metric(f'disk_{case}_{r["op"]}',c,t,r['bytes'],phase=p,mode='rate',kind=kind,bounds=bounds))
    if case=='mix':
        if walls['mixall']['ticks']!=sum(walls[p]['ticks'] for p in WIN):
            raise ValueError('混合汇总时间不等于分窗时间之和')
        for d in ('read','write'):
            if ops['mixall',d]['sum']!=sum(ops[p,d]['sum'] for p in WIN):
                raise ValueError('混合请求累计时间不符')
    return ans


def parse(cmd,output):
    lines=output.splitlines()
    if cmd.startswith('cmpdisk '): return disk(cmd.split()[1],lines)
    elf=cmd.split()[1]
    if elf=='proccommon.elf': return process(lines)
    if elf=="cmpfsext.elf": return filesystem(lines)
    return compare_guest(elf,lines)


def identity(kernel):
    with tarfile.open(kernel.with_name('boot.tar'),'r:') as t:
        elfs={}
        for name in ELFS:
            members=[m for m in t.getmembers() if m.name==name and m.isfile()]
            if len(members)!=1: raise ValueError(f'找不到唯一的共同 ELF：{name}')
            with t.extractfile(members[0]) as f: elfs[name]=hashlib.sha256(f.read()).hexdigest()
    return hashlib.sha256(kernel.read_bytes()).hexdigest(),elfs


def target(s):
    v,sep,p=s.partition('=')
    if v not in V or not sep or not p:
        raise argparse.ArgumentTypeError('用 main=路径、try1=路径、prev=路径、opt=路径或 try2=路径')
    return v,Path(p).resolve()


def main():
    a=argparse.ArgumentParser(description=__doc__)
    a.add_argument('--qemu',default='qemu-system-riscv64')
    a.add_argument('--target',action='append',type=target,required=True)
    a.add_argument('--repeat',type=int,default=5)
    a.add_argument('--area',action='append',choices=RUNS)
    a.add_argument('--csv',type=Path)
    arg=a.parse_args()
    targets=dict(arg.target)
    if len(targets)!=len(arg.target) or arg.repeat<1: a.error('标签不能重复，至少一轮')
    try: ids={v:identity(p) for v,p in targets.items()}
    except (OSError,ValueError,tarfile.TarError) as e: a.error(str(e))
    if len({x[0] for x in ids.values()})!=len(ids) or not all(x[1]==next(iter(ids.values()))[1] for x in ids.values()):
        a.error('内核不得重复；同名用户 ELF 必须逐字节一致')
    area=arg.area or list(RUNS)
    stamp=datetime.now(timezone.utc).strftime('%Y%m%dT%H%M%S%fZ')
    path=arg.csv or next(iter(targets.values())).parent/f'all-compare-{stamp}.csv'
    series={}
    print(f'逐轮 CSV：{path}',flush=True)
    order=tuple(v for v in V if v in targets)
    try:
        with path.open('x',encoding='utf-8-sig',newline='') as f:
            writer=csv.DictWriter(f,fieldnames=FIELDS); writer.writeheader()
            for r in range(1,arg.repeat+1):
                at=(r-1)%len(order); versions=order[at:]+order[:at]
                for m in area:
                    cases=RUNS[m] if r%2 else RUNS[m][::-1]
                    for cmd in cases:
                        for v in versions:
                            print(f'[进行中] {r}/{arg.repeat} {v} {m}: {cmd}',flush=True)
                            results=run_command(arg.qemu,targets[v],cmd,lambda output:parse(cmd,output),
                                                timeout=90,disk_bench=m=='disk')
                            ksha,elfs=ids[v]; e=elfs.get(cmd.split()[1],'')
                            for row in results:
                                writer.writerow(dict(round=r,variant=v,area=m,kernel_sha256=ksha,elf_sha256=e,**row))
                                if row['kind']=='summary':
                                    series.setdefault((m,row['metric'],v),[]).append(row['value'])
                            f.flush()
                            print(f'[通过] {v} {cmd}',flush=True)
    except (OSError,RuntimeError) as e:
        print(f'[失败] {e}；已完成用例仍保留在 {path}',flush=True)
        return 1
    for m in area:
        for key in dict.fromkeys(key for family,key,_ in series if family==m):
            vals={v:median(series[m,key,v]) for v in order}
            print(m,key,', '.join(f'{v}={x:.3f}' for v,x in vals.items()),flush=True)
    return 0

if __name__=='__main__':
    raise SystemExit(main())
