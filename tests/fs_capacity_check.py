#!/usr/bin/env python3
"""EastOS 用户态文件系统综合验收工具。放到 tests/ 后运行 make test-fs-capacity。
退出码：0=选定档全部验收通过，1=功能或容量未达标，2=构建/环境错误，3=启动/模拟器异常，4=超时。

自动 ABI 识别规则（按顺序合并，后者可覆盖前者，绝不盲猜编号）：
1. 自动解析 kernel/include/compat/stubs.h 中 enum syscall_number 已声明的规范常量名：
   - MKDIR   : SYS_MKDIR
   - DIRLIST : SYS_DIRLIST / SYS_LIST_PATH / SYS_LISTDIR
   - RENAME  : SYS_RENAME
   - UNLINK  : SYS_UNLINK
   - SEEK    : SYS_SEEK / SYS_LSEEK
   - APPEND  : SYS_OPEN_APPEND / SYS_APPEND
   - TRUNC   : SYS_OPEN_TRUNC  / SYS_TRUNC
   - EXCL    : SYS_OPEN_EXCL   / SYS_EXCL
2. 编号与语义分开确认。FS_CAPACITY_ABI="MKDIR=auto SEEK=23" 表示调用方已核对
   advanced() 中路径/句柄参数与返回值；auto 使用枚举编号，也可显式覆盖。
   open(path, flags) 使用 APPEND_FLAGS/TRUNC_FLAGS/EXCL_FLAGS 的完整标志字；
   CREATE_FLAGS/LOOKUP_FLAGS 用于普通创建及以已有文件方式打开。RMDIR 支持独立目录删除。
   未配置的新签名不给通过。设置 FS_CAPACITY_REGRESSIONS=1 可另行启动两项既有回归。
   临时 raw 镜像可稀疏；来宾文件始终逐块真实写入并校验。
"""
import argparse
import hashlib
import os
import platform
import re
import selectors
import shlex
import shutil
import struct
import subprocess
import sys
import tarfile
import tempfile
import time
from pathlib import Path

MIB = 1 << 20
GIB = 1 << 30
def target_sizes(stress):
    """唯一的正文长度清单，同时生成来宾 goal() 和宿主验收清单。"""
    sizes = {i: 1024 + (i-1)*173 for i in range(1,25)}
    sizes.update({i: (128 if stress else (1,4,8)[i-100])*MIB
                  for i in range(100,117 if stress else 103)})
    sizes.update({25:4096,800:1024,801:1024})
    return sizes


GUEST = r'''
#include <compat/stubs.h>
typedef unsigned long U;
typedef long S;
typedef unsigned char B;
static B buf[32768] __attribute__((aligned(4096),used));
#if MODE == 10
/* 96 pages (384 KiB) = 3x the 32-page (128 KiB) per-process resident limit, forcing swap I/O. */
static volatile U arena[96 * 512] __attribute__((aligned(4096),used));
#endif
static inline long sc(U n,U x,U y,U z) {
    register U a asm("a0")=x,b asm("a1")=y,c asm("a2")=z,k asm("a7")=n;
    asm volatile("ecall":"+r"(a):"r"(b),"r"(c),"r"(k):"memory");
    return (long)a;
}
static inline U tick(void){ U t; asm volatile("rdtime %0":"=r"(t)::"memory"); return t; }
static inline void emit(const char *tag,long a,long b,long c,U d,U e,U f){
    char s[180], rev[24]; unsigned n=0;
    s[n++]='@'; while(*tag)s[n++]=*tag++;
    U v[]={(U)a,(U)b,(U)c,d,e,f};
    for(unsigned i=0;i<6;i++){
        s[n++]=' '; U x=v[i];
        if(i<3 && (long)x<0){s[n++]='-';x=0-x;}
        unsigned j=0; do{rev[j++]='0'+x%10;x/=10;}while(x);
        while(j)s[n++]=rev[--j];
    }
    s[n++]='\n';sc(SYS_WRITE,1,(U)s,n);
}
static inline long op(unsigned which,const char *p){
    if(which==SYS_OPEN && CREATE_FLAGS>=0)return sc(SYS_OPEN,(U)p,CREATE_FLAGS,0);
    if(which==SYS_OPEN_EXISTING && LOOKUP_FLAGS>=0)return sc(SYS_OPEN,(U)p,LOOKUP_FLAGS,0);
    return sc(which,(U)p,0,0);
}
static inline long closefd(long fd){return sc(SYS_CLOSE,(U)fd,0,0);}
static inline void name(char *p,unsigned id){
    p[0]='/';p[1]='c';
    for(int i=5;i>=2;--i){p[i]='0'+id%10; id/=10;}p[6]=0;
}
/* SplitMix64 keyed by file identity and absolute word offset. */
static inline U pattern(unsigned id,U word){
    U x=SEED+(id+1UL)*0xd1342543de82ef95UL+(word+1)*0x9e3779b97f4a7c15UL;
    x=(x^(x>>30))*0xbf58476d1ce4e5b9UL;
    x=(x^(x>>27))*0x94d049bb133111ebUL;return x^(x>>31);
}
static inline int compare_or_fill(unsigned id,U off,U n,int read,U *hash){
    U word=0;
    for(U i=0;i<n;i++){
        U pos=off+i;
        if(!i || !(pos&7))word=pattern(id,pos>>3);
        B want=word>>((pos&7)*8);
        if(read && buf[i]!=want){emit("BAD",id,pos,want,buf[i],0,0);return 0;}
        if(!read)buf[i]=want;
        if(read)*hash=(*hash^buf[i])*1099511628211UL;
    }
    return 1;
}
static inline U goal(unsigned id){
    /* GENERATED_GOALS */
    return 128UL*1024;
}
#if MODE == 0 || MODE == 1 || MODE == 4
/* Output one actual receipt even on partial success. rc=0 for EOF or completed write.
   Record syscall time separately from pattern generation, hashing and serial output. */
static int transfer(unsigned id,int read,int worker){
    char path[8];name(path,id);
    U start=tick();
    if(STRESS)emit("PROGRESS",id,read,0,goal(id),0,0);
    long fd=op(read?SYS_OPEN_EXISTING:SYS_OPEN,path);
    if(fd<0){emit(read?"MISS":"OPEN",id,fd,0,0,0,0);return 0;}
    U limit=goal(id),n=0,h=14695981039346656037UL,io=0;long rc=0;
    while(n<=limit){
        U size=worker?64:(!n?1024:sizeof(buf));
        if(!read && n==limit)break;
        if(n<limit && size>limit-n)size=limit-n;
        if(n==limit)size=1;
        if(!read)compare_or_fill(id,n,size,0,&h);
        U t=tick();rc=sc(read?SYS_READ:SYS_WRITE,(U)fd,(U)buf,size);io+=tick()-t;
        if(rc<=0)break;
        if((U)rc>size){emit("BAD",id,n,size,(U)rc,0,0);break;}
        if(read && !compare_or_fill(id,n,(U)rc,1,&h))break;
        if(!read)for(long j=0;j<rc;j++)h=(h^buf[j])*1099511628211UL;
        U before=n;
        n+=(U)rc;
        if(STRESS && (n==limit || n/(4UL<<20)!=before/(4UL<<20)))
            emit("PROGRESS",id,read,(long)n,limit,0,0);
        if(worker)sc(SYS_SLEEP,1,0,0);
        if(n>limit){emit("BAD",id,n,limit,0,0,0);break;}
        rc=0;
    }
    long shut=closefd(fd);
    if(shut)emit("BAD",id,0,0,(U)shut,0,0);
    emit(read?"READ":"WRITE",id,(long)n,rc,h,io,tick()-start);
    return 1;
}
#endif

#if MODE == 2
static void edge(void){
    char path[]="/edge"; long a=op(SYS_OPEN,path),b=op(SYS_OPEN,path);
    emit("FDS",a,b,0,0,0,0);
    if(a>=0 && b>=0){
        for(unsigned i=0;i<1024;i++)buf[i]=(i*29+7)&255;
        long r=sc(SYS_WRITE,(U)a,(U)buf,1024);
        emit("INIT",r,0,0,0,0,0);
        r=sc(SYS_READ,(U)b,(U)buf,509);
        long good=(r==509);
        for(int i=0;i<r;i++)good &= buf[i]==(B)(i*29+7);
        emit("OFFSET",r,good,0,0,0,0);
        for(int i=0;i<9;i++)buf[i]=211;
        emit("PATCH",sc(SYS_WRITE,(U)b,(U)buf,9),0,0,0,0,0);
        closefd(a);closefd(b);a=op(SYS_OPEN_EXISTING,path);
        r=sc(SYS_READ,(U)a,(U)buf,1024);good=(r==1024);
        for(int i=0;i<r;i++)good &= buf[i]==(i>=509 && i<518?211:(B)(i*29+7));
        emit("GUARD",r,good,sc(SYS_READ,(U)a,(U)buf,1),0,0,0);
        long closed_fd=a;
        closefd(a);
        emit("EBADF",sc(SYS_READ,(U)-1L,(U)buf,1),sc(SYS_WRITE,99,(U)buf,1),sc(SYS_READ,(U)closed_fd,(U)buf,1),0,0,0);
    } else {
        if(a>=0)closefd(a);
        if(b>=0)closefd(b);
        emit("EBADF",sc(SYS_READ,(U)-1L,(U)buf,1),sc(SYS_WRITE,99,(U)buf,1),sc(SYS_CLOSE,99,0,0),0,0,0);
    }
    emit("INVALID",op(SYS_OPEN,""),op(SYS_OPEN,"/"),op(SYS_OPEN_EXISTING,"/missing"),0,0,0);
    /* Open the SAME existing file: exhausting descriptors cannot exhaust directory slots. */
    long fds[FD_PROBE+1], count=0, last=0, good=1;
    for(int i=0;i<FD_PROBE+1;i++){
        last=op(SYS_OPEN_EXISTING,path);
        if(last<0)break;
        for(int j=0;j<count;j++)if(fds[j]==last)good=0;
        fds[count++]=last;
    }
    for(int i=0;i<count;i++)if(closefd(fds[i])!=0)good=0;
    long reopened=op(SYS_OPEN_EXISTING,path);
    if(reopened<0 || closefd(reopened)!=0)good=0;
    emit("FDCAP",count,last,good,0,0,0);
}
#endif

#if MODE == 7 || MODE == 8 || MODE == 9
/* Optional explicit adapter: path operations take paths, seek(fd,offset,whence);
   dirlist(path) prints one basename or absolute path per line like SYS_LIST.
   append/trunc/excl(path) must return an opened descriptor with that mode. */
static long mode_open(long nr,long flags,const char *path){
    return flags>=0 ? sc(SYS_OPEN,(U)path,(U)flags,0) : op(nr,path);
}
static const char *deep_dir = "/one/two/deep_subdir_segment_03";
static const char *deep_file = "/one/two/deep_subdir_segment_03/long_nested_cfg.bin";
static void advanced(void){
    if(MODE==7){
        if(MKDIR>=0){
            emit("MK1",op(MKDIR,"/one"),0,0,0,0,0);
            long duplicate=op(MKDIR,"/one");emit("MKDUP",duplicate<0,duplicate,0,0,0,0);
            emit("MK2",op(MKDIR,"/one/two"),0,0,0,0,0);
            long a=op(SYS_OPEN,"/one/item"),b=op(SYS_OPEN,"/one/two/item");
            buf[0]=51;long x=a>=0?sc(SYS_WRITE,(U)a,(U)buf,1):a;buf[0]=82;
            long y=b>=0?sc(SYS_WRITE,(U)b,(U)buf,1):b;
            emit("NAMES",x,y,0,0,0,0);
            if(a>=0)closefd(a);
            if(b>=0)closefd(b);
            long md3=op(MKDIR,deep_dir);
            long df=md3==0?op(SYS_OPEN,deep_file):-1;
            buf[0]=0x5a;buf[1]=0xc3;
            long dw=df>=0?sc(SYS_WRITE,(U)df,(U)buf,2):df;
            if(df>=0)closefd(df);
            emit("DEEPW",md3==0 && dw==2,md3,dw,0,0,0);
            if(RMDIR>=0 || UNLINK>=0){
                long rmdir_nonempty=op(RMDIR>=0?RMDIR:UNLINK,"/one");
                long check_child=op(SYS_OPEN_EXISTING,"/one/two/item");
                if(check_child>=0)closefd(check_child);
                emit("RMNONEMPTY",rmdir_nonempty<0 && check_child>=0,rmdir_nonempty,check_child>=0,0,0,0);
            }
        }
        if(RENAME>=0 && MKDIR>=0){
            long cyc=sc(RENAME,(U)"/one",(U)"/one/two/cycle",0);
            emit("CYCLE",cyc<0,cyc,0,0,0,0);
            emit("RENAME",sc(RENAME,(U)"/one/item",(U)"/one/new",0),0,0,0,0,0);
            emit("MOVE",sc(RENAME,(U)"/one/new",(U)"/one/two/moved",0),0,0,0,0,0);
        }
        if(SEEK>=0 || APPEND>=0 || APPEND_FLAGS>=0 || TRUNC>=0 || TRUNC_FLAGS>=0 || EXCL>=0 || EXCL_FLAGS>=0){
            long a=op(SYS_OPEN,"/modes");buf[0]=7;if(a>=0){sc(SYS_WRITE,(U)a,(U)buf,1);closefd(a);}
            if(EXCL>=0 || EXCL_FLAGS>=0){long fresh=mode_open(EXCL,EXCL_FLAGS,"/unique");emit("EXCLUSIVE",fresh>=0,mode_open(EXCL,EXCL_FLAGS,"/unique"),0,0,0,0);if(fresh>=0)closefd(fresh);}
            if(APPEND>=0 || APPEND_FLAGS>=0){a=mode_open(APPEND,APPEND_FLAGS,"/modes");buf[0]=8;long n=a>=0?sc(SYS_WRITE,(U)a,(U)buf,1):a;if(a>=0)closefd(a);
                a=op(SYS_OPEN_EXISTING,"/modes");long k=a>=0?sc(SYS_READ,(U)a,(U)buf,3):a;emit("APPEND",n,k,buf[0]==7 && buf[1]==8,0,0,0);if(a>=0)closefd(a);}
            a=op(SYS_OPEN_EXISTING,"/modes");
            if(SEEK>=0 && a>=0){
                long bad=sc(SEEK,(U)a,(U)-1L,0);
                long end=sc(SEEK,(U)a,0,2),off=sc(SEEK,(U)a,0,0);
                long n=sc(SYS_READ,(U)a,(U)buf,1);
                emit("SEEK",end,off,n==1 && buf[0]==7,0,0,0);
                emit("SEEKBAD",bad<0,bad,0,0,0,0);
            }
            if(a>=0)closefd(a);
            if(SEEK>=0){
                long sb=op(SYS_OPEN,"/seekbig");
                U ign=0;compare_or_fill(777,0,8192,0,&ign);
                long w8=sb>=0?sc(SYS_WRITE,(U)sb,(U)buf,8192):sb;
                long pos=sb>=0?sc(SEEK,(U)sb,4093,0):-1;
                for(unsigned i=0;i<10;i++)buf[i]=(B)(0xe0+i);
                long pw=sb>=0 && pos==4093?sc(SYS_WRITE,(U)sb,(U)buf,10):-1;
                if(sb>=0)closefd(sb);
                emit("SEEKBIGW",w8==8192 && pos==4093 && pw==10,w8,pos,0,0,0);
            }
            if(TRUNC>=0 || TRUNC_FLAGS>=0){a=mode_open(TRUNC,TRUNC_FLAGS,"/modes");emit("TRUNC",a>=0,a>=0?sc(SYS_READ,(U)a,(U)buf,1):a,0,0,0,0);if(a>=0)closefd(a);}
        }
        if(UNLINK>=0){
            /* Delete-while-open: unlinking an open file must not allow a new file to overwrite its blocks before close. */
            long w=op(SYS_OPEN,"/live_open");
            U ign=0;compare_or_fill(555,0,8192,0,&ign);
            long wn=w>=0?sc(SYS_WRITE,(U)w,(U)buf,8192):w;
            if(w>=0)closefd(w);
            long stale=op(SYS_OPEN_EXISTING,"/live_open");
            long keep=op(SYS_OPEN_EXISTING,"/live_open");
            long ul=keep>=0?op(UNLINK,"/live_open"):-1;
            long gone=op(SYS_OPEN_EXISTING,"/live_open");
            if(gone>=0)closefd(gone);
            long comp=op(SYS_OPEN,"/grab_blocks");
            for(unsigned i=0;i<16384;i++)buf[i]=0xa5;
            long cw=comp>=0?sc(SYS_WRITE,(U)comp,(U)buf,16384):comp;
            if(comp>=0)closefd(comp);
            for(unsigned i=0;i<8192;i++)buf[i]=0;
            long rn=keep>=0?sc(SYS_READ,(U)keep,(U)buf,8192):-1;
            U h=0;
            int intact=(rn==8192) && compare_or_fill(555,0,8192,1,&h);
            long stale_write=stale>=0?sc(SYS_WRITE,(U)stale,(U)buf,8192):-1;
            if(stale>=0)closefd(stale);
            comp=op(SYS_OPEN_EXISTING,"/grab_blocks");
            long cn=comp>=0?sc(SYS_READ,(U)comp,(U)buf,16385):-1;
            if(comp>=0)closefd(comp);
            int isolated=cn==16384;
            for(int i=0;isolated && i<16384;i++)isolated=buf[i]==0xa5;
            emit("STALE",stale_write,isolated,cn,0,0,0);
            long kc=keep>=0?closefd(keep):-1;
            emit("LIVEOPEN",wn==8192 && ul==0 && gone==-2 && cw==16384 && intact && kc==0,ul,gone,rn>0?(U)rn:0,(U)intact,0);
        }
    }else if(MODE==8){
        if(MKDIR>=0){
            const char *first=RENAME>=0?"/one/two/moved":"/one/item";
            long a=op(SYS_OPEN_EXISTING,first),b=op(SYS_OPEN_EXISTING,"/one/two/item");
            long n=a>=0?sc(SYS_READ,(U)a,(U)buf,2):-1,one=buf[0];
            long m=b>=0?sc(SYS_READ,(U)b,(U)buf,2):-1;
            emit("DIRDATA",n==1 && one==51,m==1 && buf[0]==82,0,0,0,0);
            if(a>=0)closefd(a);
            if(b>=0)closefd(b);
            long df=op(SYS_OPEN_EXISTING,deep_file);
            buf[0]=0;buf[1]=0;
            long dn=df>=0?sc(SYS_READ,(U)df,(U)buf,3):df;
            if(df>=0)closefd(df);
            emit("DEEPR",dn==2 && buf[0]==0x5a && buf[1]==0xc3,dn,0,0,0,0);
            if(RENAME>=0)emit("OLD",op(SYS_OPEN_EXISTING,"/one/item"),op(SYS_OPEN_EXISTING,"/one/new"),0,0,0,0);
            if(DIRLIST>=0)emit("DIRLIST",op(DIRLIST,"/one/two"),0,0,0,0,0);
        }
        if(SEEK>=0){
            long sb=op(SYS_OPEN_EXISTING,"/seekbig");
            long rn=sb>=0?sc(SYS_READ,(U)sb,(U)buf,8192):sb;
            long eof=sb>=0?sc(SYS_READ,(U)sb,(U)buf+8192,1):-1;
            if(sb>=0)closefd(sb);
            int ok=(rn==8192 && eof==0);
            for(unsigned i=0;ok && i<8192;i++){
                B expect;
                if(i>=4093 && i<4103)expect=(B)(0xe0+(i-4093));
                else expect=(B)(pattern(777,i>>3)>>((i&7)*8));
                if(buf[i]!=expect)ok=0;
            }
            emit("SEEKBIGR",ok,rn,0,0,0,0);
        }
    }else if(MODE==9 && UNLINK>=0){
        char p[8];name(p,FIRST);emit("DELETE",op(UNLINK,p),op(SYS_GETPID,0),0,0,0,0);
        emit("GONE",op(SYS_OPEN_EXISTING,p),0,0,0,0,0);
    }
}
#endif

#if MODE == 10
/* Verify heavy multi-process paging & swap writeback never collides with filesystem blocks. */
static int run_swap_arena(void){
    long pid=sc(SYS_GETPID,0,0,0);
    if(pid<=0)return 0;
    for(U p=0;p<96;p++){
        for(U w=0;w<512;w++){
            U idx=p*512+w;
            if(arena[idx]!=0)return 0;
            arena[idx]=pattern((unsigned)(900+pid),idx);
        }
    }
    sc(SYS_SLEEP,1,0,0);
    for(U p=0;p<96;p++){
        for(U w=0;w<512;w++){
            U idx=p*512+w;
            if(arena[idx]!=pattern((unsigned)(900+pid),idx))return 0;
        }
    }
    return 1;
}
#endif

#if MODE == 11
/* Acknowledged progress while the descriptor is open; host may kill the emulator. */
static void inflight_writer(void){
    long fd=op(SYS_OPEN,"/c0101");
    if(fd<0){emit("STOP",fd,0,0,0,0,0);return;}
    U total=0,h=0;
    for(unsigned i=0;i<256;i++){
        U amount=i==0?512:sizeof(buf);
        compare_or_fill(101,total,amount,0,&h);
        long rc=sc(SYS_WRITE,fd,(U)buf,amount);
        if(rc<=0 || (U)rc>amount){emit("STOP",rc,total,0,0,0,0);break;}
        total+=rc;
        if(!i){
            emit("INFLIGHT",fd,rc,total,amount,0,0);
            sc(SYS_SLEEP,100,0,0);
        }
    }
    closefd(fd);
}
#endif

void _start(void){
#if MODE == 0 || MODE == 1
    for(unsigned id=FIRST;id<=LAST;id++){
        if(!transfer(id,MODE==1,0) && FIRST==200)break;
    }
#elif MODE == 2
    edge();
#elif MODE == 3
    long a=sc(SYS_SPAWN,(U)"wa.elf",0,0),b=sc(SYS_SPAWN,(U)"wb.elf",0,0);
    long ra=a>0?sc(SYS_WAIT,(U)a,0,0):a,rb=b>0?sc(SYS_WAIT,(U)b,0,0):b;
    emit("JOIN",ra,rb,a!=b,0,0,0);
#elif MODE == 4
    U t=tick();transfer(FIRST,0,1);emit("WINDOW",FIRST,0,0,t,tick(),0);
#elif MODE == 5
    long rc=sc(SYS_LIST,0,0,0);emit("LIST",rc,0,0,0,0,0);
#elif MODE == 6
    long fd=op(SYS_OPEN,"/limit");
    U ignored=0;compare_or_fill(999,0,1024,0,&ignored);
    long first=fd>=0?sc(SYS_WRITE,(U)fd,(U)buf,1024):fd;
    long next=fd>=0?sc(SYS_WRITE,(U)fd,(U)buf,1):fd;
    emit("BOUND",first,next,fd>=0?closefd(fd):fd,0,0,0);
#elif MODE == 7 || MODE == 8 || MODE == 9
    advanced();
#elif MODE == 10
    if(FIRST==1){
        sc(SYS_EXIT,run_swap_arena()?37:1,0,0);
        __builtin_unreachable();
    } else {
        long child=sc(SYS_SPAWN,(U)"swapchild.elf",0,0);
        int self_ok=run_swap_arena();
        long child_rc=child>0?sc(SYS_WAIT,(U)child,0,0):child;
        emit("SWAP",self_ok,child_rc==37,child_rc,0,0,0);
    }
#elif MODE == 11
    inflight_writer();
#endif
    sc(SYS_EXIT,37,0,0);__builtin_unreachable();
}
'''

LABELS = {
    "MKDIR": "多级目录和同名文件",
    "DIRLIST": "子目录枚举",
    "RENAME": "重命名与跨目录移动",
    "UNLINK": "删除并回收空间",
    "SEEK": "文件定位",
    "APPEND": "追加打开",
    "TRUNC": "截断打开",
    "EXCL": "排他创建已存在路径",
}

STUB_ALIASES = {
    "SYS_MKDIR": "MKDIR",
    "SYS_DIRLIST": "DIRLIST",
    "SYS_LIST_PATH": "DIRLIST",
    "SYS_LISTDIR": "DIRLIST",
    "SYS_RENAME": "RENAME",
    "SYS_UNLINK": "UNLINK",
    "SYS_SEEK": "SEEK",
    "SYS_LSEEK": "SEEK",
    "SYS_OPEN_APPEND": "APPEND",
    "SYS_APPEND": "APPEND",
    "SYS_OPEN_TRUNC": "TRUNC",
    "SYS_TRUNC": "TRUNC",
    "SYS_OPEN_EXCL": "EXCL",
    "SYS_EXCL": "EXCL",
}


class HarnessError(Exception):
    def __init__(self, code, message):
        super().__init__(message)
        self.code = code


class Receipt:
    def __init__(self, text):
        self.text = text
        self.tags = {}
        for tag, fields in re.findall(r"^@([A-Z0-9]+) ((?:-?\d+ ){5}-?\d+)\r?$", text, re.M):
            self.tags.setdefault(tag, []).append(tuple(map(int, fields.split())))
        m_free = re.search(r"free pages=(\d+),\s*page size=(\d+)", text)
        self.free_pages = int(m_free.group(1)) if m_free else None
        m_page = re.search(
            r"\[paging\]\s+faults=(\d+)\s+page_ins=(\d+)\s+dirty_outs=(\d+)\s+swap_requests=(\d+)",
            text,
        )
        self.paging = tuple(map(int, m_page.groups())) if m_page else None

    def one(self, tag):
        rows = self.tags.get(tag, [])
        return rows[0] if len(rows) == 1 else (None,) * 6


def detect_stubs_abi(stubs_path: Path) -> dict[str, int]:
    """Parse enum syscall_number in compat/stubs.h without guessing undeclared names."""
    detected = {}
    if not stubs_path.is_file():
        return detected
    text = re.sub(r"/\*.*?\*/", "", stubs_path.read_text(encoding="utf-8", errors="replace"), flags=re.S)
    text = re.sub(r"//[^\n]*", "", text)
    m = re.search(r"enum\s+syscall_number\s*\{([^}]*)\}", text, re.S)
    if not m:
        return detected
    current = -1
    for raw_item in m.group(1).split(","):
        item = raw_item.strip()
        if not item:
            continue
        if "=" in item:
            name, val_str = (x.strip() for x in item.split("=", 1))
            val_str = re.sub(r"[uUlL]+$", "", val_str)
            try:
                current = int(val_str, 0)
            except ValueError:
                current = None
                continue
        else:
            name = item
            if current is None:
                continue
            current += 1
        key = STUB_ALIASES.get(name)
        if key and key not in detected and current >= 0:
            detected[key] = current
    return detected


def check_elf_text_limit(elf_path: Path, max_text_bytes: int = 4096):
    """Ensure generated guest ELF PT_LOAD executable segment fits EastOS 4 KiB USER_TEXT."""
    raw = elf_path.read_bytes()
    if raw[:4] != b"\x7fELF":
        raise HarnessError(2, f"无效 ELF：{elf_path}")
    phoff, = struct.unpack_from("<Q", raw, 32)
    phentsize, phnum = struct.unpack_from("<HH", raw, 54)
    for i in range(phnum):
        off = phoff + i * phentsize
        p_type, p_flags, _, p_vaddr, _, _, p_memsz, _ = struct.unpack_from("<IIQQQQQQ", raw, off)
        if p_type == 1 and (p_flags & 1) and p_vaddr == 0x40000000 and p_memsz > max_text_bytes:
            raise HarnessError(2, f"{elf_path.name} 代码段 {p_memsz} B 超过 EastOS 4096 B 上限")


def make_qemu_cmd(args, kernel: Path, image: Path):
    cmd = [args.qemu, "-machine", "virt", "-m", "128M", "-smp", "1",
           "-bios", "none", "-kernel", str(kernel), "-display", "none",
           "-serial", "stdio", "-monitor", "none", "-no-reboot",
           "-global", "virtio-mmio.force-legacy=false"]
    for label, path, flags in [("bootvol", kernel.with_name("boot.tar"), ",readonly=on"),
                               ("eastdata", image, ",cache=writethrough")]:
        cmd += ["-drive", f"if=none,format=raw,id={label},file={str(path).replace(',', ',,')}{flags}",
                "-device", f"virtio-blk-device,drive={label}"]
    return cmd


def boot(args, kernel, image, items, *, interrupt=None):
    """Run monitor commands or guest programs (`@mem` runs monitor `mem`, plain name runs `run <name>.elf`)."""
    cmd = make_qemu_cmd(args, kernel, image)
    try:
        proc = subprocess.Popen(cmd, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                stderr=subprocess.STDOUT, bufsize=0)
    except OSError as exc:
        raise HarnessError(3, f"启动 QEMU：{exc}") from exc
    context = "启动"

    def until(marker, seconds, *, watch=False):
        data = bytearray()
        end = time.monotonic() + seconds
        parsed = 0
        completed = 0
        while marker not in data:
            remaining = end - time.monotonic()
            if remaining <= 0:
                raise HarnessError(4, f"{context} 等待 {marker!r} 超时；串口末尾 {data[-600:]!r}")
            if not poll.select(min(remaining,15)):
                if args.mode=="gib":
                    print(f"[进度] {context} 仍在运行，等待下一条来宾字节回执",flush=True)
                continue
            chunk = os.read(proc.stdout.fileno(), 65536)
            if not chunk:
                raise HarnessError(3, f"QEMU 在{context}提前退出：{data[-600:]!r}")
            data.extend(chunk)
            while True:
                endline=data.find(b"\n",parsed)
                if endline<0: break
                line=data[parsed:endline].strip().decode(errors="replace")
                parsed=endline+1
                if line.startswith("@PROGRESS "):
                    ident,reading,n,goal,_,_=map(int,line.split()[1:])
                    print(f"[进度] {context} {'校验' if reading else '写入'} /c{ident:04} "
                          f"{n}/{goal} B ({100*n/goal:.1f}%)，本程序累计 {completed+n} B",flush=True)
                elif line.startswith(("@WRITE ","@READ ")):
                    completed+=int(line.split()[2])
                if watch and line.startswith("@INFLIGHT "):
                    fd,rc,total,requested,_,_=map(int,line.split()[1:])
                    if fd>=3 and 0<rc<=requested and rc==total:
                        proc.kill()
                        proc.wait(timeout=15)
                        print(f"[进程异常退出模拟] 已确认 write 返回 {rc}，累计 {total} B，再终止 QEMU")
                        return None
        return data.decode(errors="replace")

    def send(line):
        for b in (line + "\n").encode():
            proc.stdin.write(bytes([b]))
            time.sleep(0.012)

    results = []
    try:
        with selectors.DefaultSelector() as poll:
            poll.register(proc.stdout, selectors.EVENT_READ)
            until(b"eastos> ", 45)
            for item in items:
                context = item
                if item == "@mem":
                    send("mem")
                    out = until(b"eastos> ", 15)
                    results.append(Receipt(out))
                else:
                    send("run " + item + ".elf")
                    out = until(b"eastos> ", args.timeout)
                    if not re.search(r"\[run\] result=37\b", out):
                        raise HarnessError(3, f"来宾装载或执行失败 {item}：{out[-700:]}")
                    results.append(Receipt(out))
            if interrupt:
                context=interrupt
                send("run "+interrupt+".elf")
                out=until(b"eastos> ",args.timeout,watch=True)
                if out is None:
                    return results, True
                if not re.search(r"\[run\] result=37\b",out):
                    raise HarnessError(3,f"异常退出负载未正常执行：{out[-500:]}")
                print(f"[未运行] 未确认成功写入，正常关机；返回 {Receipt(out).one('STOP')}")
            context = "正常关机"
            send("halt")
            until(b"[power] shutdown", 15)
            if proc.wait(timeout=15):
                raise HarnessError(3, "QEMU 关机状态异常")
    except subprocess.TimeoutExpired as exc:
        raise HarnessError(4, "等待正常关机超时") from exc
    except BrokenPipeError as exc:
        raise HarnessError(3, f"{context} 串口断开") from exc
    finally:
        if proc.poll() is None:
            proc.kill()
        proc.wait()
        proc.stdin.close()
        proc.stdout.close()
    return (results,False) if interrupt else results


SECTIONS=("容量","空间管理","文件操作","换页共存","恢复兼容","异常退出")
class Audit:
    def __init__(self, seed):
        self.seed=seed
        self.section="容量"
        self.records={name:[] for name in SECTIONS}

    def record(self,status,label,actual):
        print(f"[{self.section} / {status}] {label}：{actual}（seed={self.seed}）",flush=True)
        self.records[self.section].append(status)

    def check(self,label,passed,expected,actual):
        self.record("通过" if passed else "断言失败",label,f"预期 {expected}；实际 {actual}")

    def summary(self):
        complete=True
        for section,items in self.records.items():
            states=set(items) or {"未运行"}
            complete &= states=={"通过"}
            detail="、".join(f"{k} {items.count(k)} 项" for k in sorted(states)) if items else "未运行"
            print(f"[分项结论] {section}：{detail}")
        return complete

    def tag(self, data, tag, expected):
        actual = data.one(tag)[:len(expected)]
        labels = {
            "INIT": "写入初始内容",
            "OFFSET": "第二句柄独立读偏移",
            "PATCH": "跨 512 B 扇区边界覆盖",
            "GUARD": "覆盖前后内容和 EOF",
            "INVALID": "空路径、根路径普通文件创建和不存在的文件",
            "EBADF": "非法与已关闭文件描述符拒绝（-EBADF）",
            "JOIN": "等待两个写入进程",
            "MK1": "创建一级目录",
            "MKDUP": "重复创建同名目录拒绝",
            "MK2": "创建二级目录",
            "NAMES": "不同目录下同名文件",
            "DIRDATA": "重启后目录内文件内容",
            "DEEPW": "超 32 字节深层多级路径创建与写入",
            "DEEPR": "重启后超 32 字节深层多级路径读回",
            "RMNONEMPTY": "拒绝删除非空目录且保护子项",
            "CYCLE": "拒绝将父目录移入自身子目录（防目录环）",
            "RENAME": "同目录改名",
            "MOVE": "跨目录移动",
            "OLD": "旧路径应消失",
            "EXCLUSIVE": "排他创建与重复创建",
            "TRUNC": "截断后读取",
            "APPEND": "追加后读取",
            "SEEK": "定位至末尾并回到开头",
            "SEEKBAD": "拒绝负偏移文件定位",
            "SEEKBIGW": "多块文件跨 4 KiB 块边界定位覆写",
            "SEEKBIGR": "重启后多块文件跨边界定位内容核对",
            "LIVEOPEN": "打开中删除（Delete-while-open）防数据块悬空写穿",
            "DELETE": "删除文件",
            "GONE": "已删除路径应消失",
        }
        self.check(labels.get(tag, tag), actual == expected, expected, actual)


def create_image(work, name, size):
    path = work / (name + ".raw")
    with path.open("xb") as stream:
        stream.truncate(size)
    return path


def validate(audit, label, writers, readers, reboot, goals, listed=None):
    def collect(receipts, tag):
        records = [row for rec in receipts for row in rec.tags.get(tag, [])]
        indexed = {row[0]: row for row in records}
        if len(indexed) != len(records):
            audit.check(label + " 唯一文件记录", False, "无重复", tag)
        return indexed

    written = collect(writers, "WRITE")
    for phase, data in [("写入", writers), ("即时读取", readers), ("重启读取", reboot)]:
        for rec in (data or []):
            for bad in rec.tags.get("BAD", []):
                audit.check(label + phase + " 内容/关闭", False, "无差错", bad)
    verified = 0
    phases = []
    if readers is not None:
        phases.append(("即时读取", readers))
    if reboot is not None:
        phases.append(("重启读取", reboot))
    for phase, receipts in phases:
        rows = collect(receipts, "READ")
        mismatch = []
        target_ids = sorted(set(written) | set(rows))
        for id_ in target_ids:
            w, r = written.get(id_), rows.get(id_)
            if not (w and r and w[1] == r[1] and w[3] == r[3] and r[2] == 0):
                mismatch.append((id_, w, r))
            elif phase == "重启读取":
                verified += r[1]
        audit.check(
            label + phase + "（逐字节、EOF、FNV-1a 64）",
            bool(written) and not mismatch,
            "所有实际写入的文件均与回执匹配（目标长度另验）",
            mismatch[:2] or f"{len(target_ids)} 个文件",
        )
    if listed is not None:
        names = set(re.findall(r"^(/c\d{4})\r?$", listed.text, re.M))
        expect = {f"/c{i:04}" for i in written}
        audit.check(
            label + "重启根目录",
            listed.one("LIST")[0] == 0 and names == expect,
            f"{len(expect)} 个名字",
            f"{len(names)}，差集 {sorted(names ^ expect)[:4]}",
        )
    failures = []
    for i, goal_bytes in goals.items():
        row = written.get(i)
        if not row or row[1] != goal_bytes or row[2] != 0:
            err = next((x[1] for rec in writers for x in rec.tags.get("OPEN", []) if x[0] == i), None)
            failures.append(
                f"/c{i:04} 预期 {goal_bytes} B，实际 "
                + (f"{row[1]} B，write={row[2]}" if row else f"open={err}")
            )
    total = sum(row[1] for row in written.values())
    reboot_result=f"重启逐字节校验 {verified} B" if reboot is not None else "本阶段尚未重启校验"
    print(f"{label}：实际创建 {len(written)} 个文件，正文写入 {total} B，{reboot_result}。")
    return written, failures


def build(args, work, jobs, adapter):
    kernel = work / "kernel.elf"
    shutil.copyfile(args.kernel, kernel)
    source = work / "guest.c"
    sizes=target_sizes(args.mode=="gib")
    cases="switch(id){"+ "".join(f"case {i}:return {n}UL;" for i,n in sizes.items())+"}"
    source.write_text(GUEST.replace("/* GENERATED_GOALS */", cases), encoding="utf-8")
    cc = shlex.split(args.cc)
    with tarfile.open(work / "boot.tar", "w", format=tarfile.USTAR_FORMAT) as archive:
        for name, (mode, first, last) in jobs.items():
            elf = work / (name + ".elf")
            flags = [f"-D{k}={v}" for k, v in adapter.items()] + [f"-DFD_PROBE={args.fd_limit or 16}"]
            cmd = (
                cc
                + shlex.split(args.arch)
                + [
                    "-Os",
                    "-ffreestanding",
                    "-fno-builtin",
                    "-fno-stack-protector",
                    "-fno-pie",
                    "-msmall-data-limit=0",
                    "-nostdlib",
                    "-static",
                    "-no-pie",
                    "-Wall",
                    "-Wextra",
                    "-Werror",
                    "-Ikernel/include",
                    "-Wl,--build-id=none,-T,user/memory.ld",
                    f"-DSEED={args.seed}UL",
                    f"-DMODE={mode}",
                    f"-DFIRST={first}",
                    f"-DLAST={last}",
                    f"-DSTRESS={int(args.mode == 'gib')}",
                ]
                + flags
                + [str(source), "-o", str(elf)]
            )
            subprocess.run(cmd, check=True)
            check_elf_text_limit(elf)
            archive.add(elf, arcname=elf.name, recursive=False)
    return kernel


def run(args, work, adapter, audit):
    stress = args.mode == "gib"
    big_end = 116 if stress else 102
    jobs = {
        "sw": (0, 1, 24),
        "sr": (1, 1, 24),
        "lw": (0, 100, big_end),
        "lr": (1, 100, big_end),
        "wa": (4, 800, 800),
        "wb": (4, 801, 801),
        "pr": (1, 800, 801),
        "parent": (3, 0, 0),
        "edge": (2, 0, 0),
        "list": (5, 0, 0),
        "limit": (6, 0, 0),
        "aw": (7, 0, 0),
        "ar": (8, 0, 0),
        "fill": (0, 200, 799),
        "check": (1, 200, 799),
        "del": (9, 200, 200),
        "replace": (0, 799, 799),
        "recheck": (1, 799, 799),
        "beforefree": (0, 798, 798),
        "one": (0, 100, 100),
        "oneget": (1, 100, 100),
        "swapmix": (10, 0, 0),
        "swapchild": (10, 1, 1),
        "cbasew": (0, 1, 8),
        "cbaser": (1, 1, 8),
        "cpostw": (0, 25, 25),
        "cpostr": (1, 25, 25),
        "inflight": (11, 0, 0),
    }
    kernel = build(args, work, jobs, adapter)

    def session(image, *programs):
        return boot(args, kernel, image, programs)

    # 1. 主盘容量、跨重启持久化、内核内存驻留纪律 + 换页交换区同盘共存
    size = 3 * GIB if stress else 64 * MIB
    main_img = create_image(work, "capacity", size)
    print(f"\n== [1/5] 同盘容量、内存有界性与换页共存验收（{'GiB' if stress else '快测'}），临时盘 {size} B，种子 {args.seed} ==", flush=True)
    audit.section="容量"
    mem_before, small, large, sr, lr, mem_after = session(main_img, "@mem", "sw", "lw", "sr", "lr", "@mem")
    sr2, lr2, listing = session(main_img, "sr", "lr", "list")

    sizes=target_sizes(stress)
    goals = {i: sizes[i] for i in range(1, 25)}
    big = {i: sizes[i] for i in range(100, big_end + 1)}
    goals.update(big)
    written, failures = validate(audit, "主盘", [small, large], [sr, lr], [sr2, lr2], goals, listing)
    audit.check(
        "同盘小文件与多个大文件共存",
        not failures,
        f"{len(goals)} 文件，正文 {sum(goals.values())} B",
        failures[:2] or sum(goals.values()),
    )
    if failures:
        print("大文件首个失败：", next((f for f in failures if f.startswith("/c01")), "无"))

    audit.section="换页共存"
    layout_review(audit)
    swap_rec, mem_after_swap=session(main_img,"swapmix","@mem")
    sr3,lr3=session(main_img,"sr","lr")
    print("空闲页快照（写前、写后、换页结束）：",mem_before.free_pages,mem_after.free_pages,
          mem_after_swap.free_pages,"；未采样运行期峰值，不据此判定泄漏。")
    # 核查多进程大容量换页交换区与文件系统同盘互不踩踏
    swap_tag = swap_rec.one("SWAP")[:3]
    p_stats = swap_rec.paging
    swap_ran = swap_tag[:2] == (1, 1) and p_stats is not None and p_stats[2] > 0 and p_stats[3] > 0
    audit.check(
        "多进程 768 KiB 换页脏写回在同盘正常完成",
        swap_ran,
        "父子进程均校验通过且 dirty_outs > 0",
        f"SWAP={swap_tag}, paging={p_stats}",
    )
    _, post_swap_fail = validate(audit, "换页写盘后再重启主盘", [small, large], None, [sr3, lr3], {})
    audit.section="容量"
    complete_small = [r for r in small.tags.get("WRITE", []) if r[1] == sizes[r[0]] and r[2] == 0]
    if complete_small:
        times = [r[5] / 10 for r in complete_small]
        print(f"小文件创建、写入、校验散列计算和关闭：{len(times)} 样本，平均 {sum(times)/len(times):.1f} µs，范围 {min(times):.1f}–{max(times):.1f} µs")
    for op, data, tag in [("写", large, "WRITE"), ("读", lr, "READ")]:
        rows = [r for r in data.tags.get(tag, []) if r[1] == big.get(r[0]) and r[2] == 0]
        ticks = sum(r[4] for r in rows)
        print("大文件" + op + "吞吐（系统调用累计时间）：" +
              (f"{sum(r[1] for r in rows)*1e7/ticks/MIB:.2f} MiB/s" if ticks else "未测得完整文件"))
    if not stress:
        print("[提示] GiB 级总量压测可显式运行：make test-fs-capacity FS_CAPACITY_MODE=gib")

    # 2. 空盘单文件突破 1 KiB 边界隔离探针
    print("\n== [2/5] 单文件尺寸上限隔离探针 ==", flush=True)
    probe = create_image(work, "limits", (192 if stress else 32) * MIB)
    bound, single, first = session(probe, "limit", "one", "oneget")
    again, = session(probe, "oneget")
    print("独立边界探针（空盘单文件）：write(1024)、再写 1 B、close =", bound.one("BOUND")[:3])
    _, single_fail = validate(audit, "独立大文件", [single], [first], [again], {100: big[100]})
    audit.check("排除槽位用尽后的单文件扩展", not single_fail, big[100], single_fail or big[100])

    audit.section="文件操作"
    # 3. 句柄语义、并发写、8 项扩展 ABI 与目录/打开中删除边界
    print("\n== [3/5] 句柄表、并发交叠、目录树与高级文件语义验收 ==", flush=True)
    ops = create_image(work, "operations", 16 * MIB)
    edge, adv, parent, read = session(ops, "edge", "aw", "parent", "pr")
    dirs, reread = session(ops, "ar", "pr")
    audit.check(
        "重复普通打开获得独立句柄",
        all(isinstance(v, int) and v >= 3 for v in edge.one("FDS")[:2]) and edge.one("FDS")[0] != edge.one("FDS")[1],
        "两个不同的有效 fd",
        edge.one("FDS")[:2],
    )
    for tag, expected in [
        ("INIT", (1024,)),
        ("OFFSET", (509, 1)),
        ("PATCH", (9,)),
        ("GUARD", (1024, 1, 0)),
        ("EBADF", (-9, -9, -9)),
        ("INVALID", (-22, -22, -2)),

    ]:
        audit.tag(edge, tag, expected)

    count, denied, recycled=edge.one("FDCAP")[:3]
    if args.fd_limit:
        audit.check("同一已存在文件打开至团队句柄上限并重开",
                    count==args.fd_limit and denied in (-24,-23,-28) and recycled==1,
                    f"{args.fd_limit} 个独立句柄，再次打开失败，关闭后可重开",(count,denied,recycled))
    else:
        audit.record("ABI 未配置","句柄数约定",f"观测值 {count}；可设置 FS_CAPACITY_FD_LIMIT")
    audit.tag(parent, "JOIN", (37, 37, 1))
    win = parent.tags.get("WINDOW", [])
    audit.check(
        "不同文件的进程操作时间重叠",
        len(win) == 2 and {w[0] for w in win} == {800, 801} and max(w[3] for w in win) < min(w[4] for w in win),
        "两个不同子进程窗口交叠",
        win,
    )
    _, child_fail = validate(audit, "双进程", [parent], [read], [reread], {800: 1024, 801: 1024})
    audit.check("并发文件长度", not child_fail, "各 1024 B", child_fail or "各 1024 B")

    for key, label in LABELS.items():
        if adapter[key] < 0:
            if adapter.get(key+"_FLAGS",-1)<0:
                audit.record("接口未实现" if args.known_legacy and key not in args.detected else "ABI 未配置",
                             label,"未找到已确认的调用签名和返回值")
    if adapter["MKDIR"] >= 0:
        audit.tag(adv, "MK1", (0,))
        audit.tag(adv, "MKDUP", (1,))
        audit.tag(adv, "MK2", (0,))
        audit.tag(adv, "NAMES", (1, 1))
        audit.tag(adv, "DEEPW", (1,))
        audit.tag(dirs, "DIRDATA", (1, 1))
        audit.tag(dirs, "DEEPR", (1,))
        if adapter["UNLINK"] >= 0:
            audit.tag(adv, "RMNONEMPTY", (1,))
    if adapter["RENAME"] >= 0 and adapter["MKDIR"] >= 0:
        audit.tag(adv, "CYCLE", (1,))
        audit.tag(adv, "RENAME", (0,))
        audit.tag(adv, "MOVE", (0,))
        audit.tag(dirs, "OLD", (-2, -2))
    if adapter["DIRLIST"] >= 0 and adapter["MKDIR"] >= 0:
        entries = {line.strip().split("/")[-1] for line in dirs.text.splitlines()}
        expected = {"item", "moved"} if adapter["RENAME"] >= 0 else {"item"}
        audit.check("重启后子目录枚举", dirs.one("DIRLIST")[0] == 0 and expected <= entries, expected, sorted(expected & entries))
    for key, expected in [
        ("SEEK", (2 if max(adapter["APPEND"],adapter["APPEND_FLAGS"]) >= 0 else 1, 0, 1)),
        ("TRUNC", (1, 0)),
        ("APPEND", (1, 2, 1)),
        ("EXCL", (1, -17)),
    ]:
        if max(adapter[key],adapter.get(key+"_FLAGS",-1)) >= 0:
            audit.tag(adv, "EXCLUSIVE" if key == "EXCL" else key, expected)
    if adapter["SEEK"] >= 0:
        audit.tag(adv, "SEEKBAD", (1,))
        audit.tag(adv, "SEEKBIGW", (1,))
        audit.tag(dirs, "SEEKBIGR", (1,))
    if adapter["UNLINK"] >= 0:
        audit.tag(adv, "LIVEOPEN", (1,))
        audit.tag(adv, "STALE", (8192,1,16384))

    audit.section="空间管理"
    # 4. 真实块空间耗尽、大小盘容量对照与 UNLINK 空间回收再分配
    print("\n== [4/5] 磁盘块空间耗尽与 UNLINK 回收再分配验收 ==", flush=True)
    tight = create_image(work, "exhaustion", 16 * MIB)
    fill, read = session(tight, "fill", "check")
    reread, listing = session(tight, "check", "list")
    existing, _ = validate(audit, "小盘耗尽探针", [fill], [read], [reread], {}, listing)
    full = sum(r[1] for r in existing.values())
    errors = [r[1] for r in fill.tags.get("OPEN", [])] + [r[2] for r in existing.values() if r[2]]
    exhausted = bool(existing) and bool(errors) and all(v == -28 for v in errors)
    # A 16-slot or 1 KiB ceiling is not evidence for exhausting disk data blocks.
    block_pressure = bool(exhausted and full and all(r[1] == 128 * 1024 for r in list(existing.values())[:-1]))
    control = create_image(work, "exhaustion-control", 32 * MIB)
    larger, control_read = session(control, "fill","check")
    control_reboot, control_list = session(control,"check","list")
    validate(audit,"32 MiB 对照盘",[larger],[control_read],[control_reboot],{},control_list)
    larger_total = sum(r[1] for r in larger.tags.get("WRITE", []))
    block_pressure = block_pressure and larger_total > full
    print(f"同一负载的较大镜像对照：16 MiB 盘 {full} B，32 MiB 盘 {larger_total} B")
    audit.check(
        "小盘数据空间耗尽（随镜像容量真实扩展，非固定槽数上限）",
        block_pressure,
        "写满 128 KiB 文件组后返回 -28 (ENOSPC) 且 32 MiB 盘容量更大",
        f"正文 {full} B，返回 {sorted(set(errors))}；低占用多为固定槽位/单文件上限",
    )
    if adapter["UNLINK"] >= 0 and existing and block_pressure:
        before, = session(tight,"beforefree")
        insufficient=before.one("WRITE")[1]
        no_room=(before.one("OPEN")[1]==-28 or
                 (insufficient is not None and insufficient<128*1024 and before.one("WRITE")[2]==-28))
        audit.check("释放前无法分配同等正文",no_room,"新路径无法取得 128 KiB",before.tags)
        deleted, new, read = session(tight, "del", "replace", "recheck")
        audit.tag(deleted, "DELETE", (0,))
        audit.tag(deleted, "GONE", (-2,))
        reread, = session(tight, "recheck")
        replaced, fail = validate(audit, "重新分配", [new], [read], [reread], {799: 128 * 1024})
        audit.check(
            "删除后在已满盘重新分配",
            no_room and 799 not in existing and not fail and 799 in replaced,
            "新名字获得释放的 128 KiB 空间并跨重启保留",
            fail or "检查容量和文件身份",
        )

    else:
        audit.record("未运行","删除后复用空间","依赖 unlink 和已证实的数据块耗尽")
    audit.section="异常退出"
    crash_img=create_image(work,"abnormal",(192 if stress else 32)*MIB)
    crash_goals={i:sizes[i] for i in [*range(1,9),100]}
    c_writers=session(crash_img,"cbasew","one")
    _,baseline_fail=validate(audit,"异常退出基线",c_writers,None,None,crash_goals)
    audit.check("异常退出基线目标长度",not baseline_fail,crash_goals,baseline_fail[:2] or "完整")
    if baseline_fail:
        print("当前仅检验已实际写入、关闭的基线字节；完整规模用例未满足。")
    if any(r[1]>0 for rec in c_writers for r in rec.tags.get("WRITE",[])):
        _,killed=boot(args,kernel,crash_img,[],interrupt="inflight")
    else:
        killed=False
    if killed:
        old1,old2,new,read=session(crash_img,"cbaser","oneget","cpostw","cpostr")
        validate(audit,"进程异常退出后原文件",c_writers,None,[old1,old2],{})
        again,=session(crash_img,"cpostr")
        _,fail=validate(audit,"恢复后新写及再次重启",[new],[read],[again],{25:sizes[25]})
        audit.check("恢复后新文件目标长度",not fail,sizes[25],fail or sizes[25])
    else:
        audit.record("未运行","进程异常退出模拟","没有成功基线或没有确认正数写入")
    print("覆盖 QEMU 进程异常退出；物理掉电与精确设备写入时点未经验证。")


def layout_review(audit):
    """只认可逐项审过的双副本分配器，未知分配器交由源码复核。"""
    fs=Path("kernel/fs/ramfs.c").read_text(encoding="utf-8")
    vm=Path("kernel/include/mm/vm.h").read_text(encoding="utf-8")
    proc=Path("kernel/include/proc/process.h").read_text(encoding="utf-8")
    normal=lambda text: re.sub(r"\s+","",text)
    legacy_swap=("#defineSWAP_SECTOR(slot,page)(128UL+((slot)*USER_DATA_PAGES+(page))*8UL)" in normal(vm)
                 and re.search(r"(?m)^#define USER_DATA_PAGES 256\s*$",vm)
                 and re.search(r"(?m)^#define USER_TASK_LIMIT 8\s*$",proc))
    if legacy_swap and hashlib.sha256(fs.rstrip().encode()).hexdigest()=="a43fadbc24faee2a19f2a48a1929963b57785bcc6885b9ef48a3ea57510258a1":
        audit.check("源码布局（双副本地址与恢复点）",True,"互不重叠",
                    "普通 16×6 扇区 0–95，恢复 96–101；8 进程×256 页×8 扇区的交换区 128–16511")
    else:
        audit.record("未运行","静态布局需重新核对","布局或分配实现与已审版本不同；不能用一次换页通过替代源码检查")


def existing_regressions(audit, enabled):
    audit.section="恢复兼容"
    for target in (["test-recovery"],["test","TEST_REPEAT=2"]):
        if not enabled:
            audit.record("未运行","make "+" ".join(target),"可设置 FS_CAPACITY_REGRESSIONS=1 独立执行原有回归")
            continue
        cmd=["make",*target]
        print("执行",*cmd,flush=True)
        rc=subprocess.run(cmd).returncode
        audit.check(" ".join(cmd),rc==0,"原有测试退出 0",rc)


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--mode", choices=("quick", "gib"), default="quick")
    parser.add_argument("--seed", type=lambda s: int(s, 0), default=20261207)
    parser.add_argument("--kernel", type=Path, default=Path("build/kernel.elf"))
    parser.add_argument("--stubs", type=Path, default=Path("kernel/include/compat/stubs.h"),
                        help="自动扫描扩展 syscall 枚举的头文件路径")
    parser.add_argument("--cc", default="riscv64-unknown-elf-gcc")
    parser.add_argument("--arch", default="-march=rv64gc -mabi=lp64 -mcmodel=medany -mno-relax")
    parser.add_argument("--qemu", default="qemu-system-riscv64")
    parser.add_argument("--timeout", type=int, default=None, help="每个来宾程序的墙钟超时（秒）")
    parser.add_argument("--abi", action="append", default=[], metavar="KEY=NR",
                        help="显式指定或覆盖扩展系统调用号（如 --abi MKDIR=16）")
    parser.add_argument("--fd-limit", type=int, default=os.getenv("FS_CAPACITY_FD_LIMIT"))
    parser.add_argument("--regressions",action="store_true",default=os.getenv("FS_CAPACITY_REGRESSIONS")=="1")
    args = parser.parse_args()
    if args.fd_limit is not None and not 1<=args.fd_limit<=128:
        parser.error("句柄验收支持 1..128；过大的探针将超出来宾栈预算")
    proc_header=Path("kernel/include/proc/process.h").read_text(encoding="utf-8")
    if args.fd_limit is None:
        fds=re.search(r"struct file_handle\s+files\[(\d+)\]",proc_header)
        if fds and 1<=int(fds[1])<=128: args.fd_limit=int(fds[1])
    audit=Audit(args.seed)
    if args.timeout is None:
        args.timeout = 21600 if args.mode == "gib" else 300
    if args.timeout <= 0 or not 0 <= args.seed < 2**64:
        parser.error("超时须为正，种子须为 uint64")

    adapter = dict.fromkeys(LABELS, -1)
    auto_abi = detect_stubs_abi(args.stubs)
    args.detected=auto_abi
    # An enum is evidence for a number, not for a parameter or return convention.
    # A manual mapping confirms the signature used by advanced(), including a full
    # open flag word (access/create/exclusive bits as appropriate).
    for key in ("APPEND_FLAGS","TRUNC_FLAGS","EXCL_FLAGS","CREATE_FLAGS","LOOKUP_FLAGS","RMDIR"):
        adapter[key]=-1
    stubs=args.stubs.read_text(encoding="utf-8")
    dispatcher=Path("kernel/proc/process.c").read_text(encoding="utf-8").rstrip()
    args.known_legacy=(not auto_abi and "SYS_OPEN_EXISTING" in stubs and
                       hashlib.sha256(dispatcher.encode()).hexdigest()==
                       "d0d6ed1b2aca3ac1c930b216964485e353ae7f6b5eb9cef4c3737e1fea5a83dd")
    for assignment in [os.getenv("FS_CAPACITY_ABI",""),*args.abi]:
        for token in assignment.split():
            key, sep, n = token.partition("=")
            if not sep or key not in adapter or (n!="auto" and not re.fullmatch(r"(?:0[xX][0-9A-Fa-f]+|[0-9]+)",n)):
                parser.error(f"无效 --abi：{token}")
            if n=="auto" and key not in auto_abi: parser.error(f"没有可确认的自动编号：{key}")
            adapter[key] = auto_abi[key] if n=="auto" else int(n,0)

    try:
        print("环境：", platform.platform(), "QEMU virt RV64 / 128 MiB / 1 hart / writethrough / 10 MHz")
        for command in ([args.qemu, "--version"], shlex.split(args.cc) + ["--version"]):
            print(subprocess.check_output(command, text=True).splitlines()[0])
        print("枚举自动识别（调用约定需确认）：",auto_abi,flush=True)
        declared = [f"{k}={v}" for k, v in adapter.items() if v >= 0]
        missing = [k for k, v in adapter.items() if v < 0]
        print("扩展 ABI 识别结果：",
              (", ".join(declared) if declared else "无已声明扩展接口"),
              (f"（未声明：{', '.join(missing)}）" if missing else "（8 项全部就绪）"),
              flush=True)
        with tempfile.TemporaryDirectory(prefix="eastos-capacity-") as folder:
            required=(3*GIB+192*MIB*2 if args.mode=="gib" else (64+32+32)*MIB)+(16+16+32+8)*MIB
            free=shutil.disk_usage(folder).free
            print(f"主盘 {3*GIB if args.mode=='gib' else 64*MIB} B；全部镜像和来宾预计最多约 {required} B，宿主可用 {free} B",flush=True)
            if free<required: raise HarnessError(2,"宿主临时空间不足")
            run(args, Path(folder), adapter,audit)
        existing_regressions(audit,args.regressions)
        passed=audit.summary()
        print("[总判定]",args.mode,"全项通过" if passed else "存在失败或未验证的必测项")
        return 0 if passed else 1
    except HarnessError as e:
        audit.record("环境失败或超时","运行中止",str(e))
        audit.summary()
        return e.code
    except (OSError, subprocess.CalledProcessError) as e:
        audit.record("环境失败或超时","构建/环境",str(e))
        audit.summary()
        return 2


if __name__ == "__main__":
    sys.exit(main())
