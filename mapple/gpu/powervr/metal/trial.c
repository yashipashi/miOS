// SPDX-License-Identifier: GPL-3.0-or-later
// Trial system Metal with automatic restoration of software rendering on refusal.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <signal.h>
#include <sys/stat.h>
#include <errno.h>
#include <stdint.h>
#include <limits.h>
// libproc's public ABI is available on the phone but absent from the iOS SDK.
struct bsd_short {uint32_t pid,ppid,pgid,status;char comm[16];uint32_t flags,uid,gid,ruid,rgid,svuid,svgid,reserved;};
extern int proc_pidinfo(int,int,uint64_t,void *,int);
static int compositor(unsigned pid) {
    struct bsd_short info={0};
    return pid>1 && proc_pidinfo((int)pid,13,0,&info,sizeof info)==sizeof info &&
        info.pid==pid && info.uid==501 && !strncmp(info.comm,"backboardd",sizeof info.comm);
}
static const char active[]="/System/Library/Extensions/MapplePVRMetal.bundle";
static const char inactive[]="/System/Library/Extensions/MapplePVRMetal.bundle.disabled";
static int read_text(const char *path,char *text,size_t size) {
    FILE *f=fopen(path,"r");if(!f)return 0;
    size_t count=fread(text,1,size-1,f);text[count]=0;fclose(f);return (int)count;
}
// Bundle discovery may still resolve a renamed .bundle.disabled directory. Park its
// executable too, so a restarted client cannot load the plugin through that cached path.
static int executable_path(char out[PATH_MAX],const char *bundle,int parked) {
    int n=snprintf(out,PATH_MAX,"%s/MapplePVRMetal%s",bundle,parked?".parked":"");
    if(n<0||n>=PATH_MAX){errno=ENAMETOOLONG;return -1;}return 0;
}
static int park_bundle(const char *from,const char *to) {
    char executable[PATH_MAX],parked[PATH_MAX];struct stat st;
    if(executable_path(executable,from,0)||executable_path(parked,from,1))return -1;
    if(lstat(parked,&st)==0){errno=EEXIST;return -1;}if(errno!=ENOENT)return -1;
    if(rename(executable,parked))return -1;
    // Even if the directory rename fails, its normal executable is already absent.
    return rename(from,to);
}
static int unpark_bundle(const char *bundle) {
    char executable[PATH_MAX],parked[PATH_MAX];struct stat st;
    if(executable_path(executable,bundle,0)||executable_path(parked,bundle,1))return -1;
    if(lstat(executable,&st)==0){
        if(lstat(parked,&st)==0){errno=EEXIST;return -1;}
        return errno==ENOENT?0:-1;
    }
    if(errno!=ENOENT)return -1;
    return rename(parked,executable);
}
static int restore(void) {
    if(park_bundle(active,inactive)){perror("park GPU plugin executable");return 0;}
    char text[2048];unsigned pid=0;
    if(!read_text("/private/var/tmp/mapple-pvr-metal-501/status-backboardd.txt",text,sizeof text)||sscanf(text,"pid %u backboardd:",&pid)!=1||!compositor(pid)) {
        fputs("GPU executable parked; no current compositor PID found\n",stderr);return 0;
    }
    if(kill((pid_t)pid,SIGTERM)){perror("restart compositor after parking GPU");return 0;}
    return 1;
}
int main(int argc,char **argv) {
    const int watch=argc==3&&!strcmp(argv[2],"--watch");
    if((argc!=2&&!watch) || geteuid()!=0)return 1;
    char *end=NULL;long pid=strtol(argv[1],&end,10);if(!end || *end || pid<=1)return 1;
    if(pid>INT32_MAX||!compositor((unsigned)pid)){fputs("PID is not the mobile compositor\n",stderr);return 1;}
    struct stat st;if(lstat(active,&st)==0 || errno!=ENOENT){fputs("Active bundle must be disabled before the trial\n",stderr);return 1;}
    const char *problem="/private/var/tmp/mapple-pvr-metal-501/last-problem.txt";
    const char *status="/private/var/tmp/mapple-pvr-metal-501/status-backboardd.txt";
    unlink(problem);unlink(status);
    if(unpark_bundle(inactive)){perror("unpark trial executable");return 1;}
    if(rename(inactive,active)){perror("enable trial bundle");return 1;}
    if(kill((pid_t)pid,SIGTERM)){perror("restart compositor");restore();return 1;}
    puts("Metal compositor trial started");fflush(stdout);
    unsigned acceptable=0,slow=0,status_pid=0;int qualified=0;unsigned long long observed=0;
    // A hands-on trial may be idle while its owner returns to the phone. Keep
    // the same failure/latency checks active without treating idle time as a
    // failed performance measurement. The bounded automated trial is unchanged.
    for(unsigned elapsed=0;watch||elapsed<120;++elapsed) {
        char text[16385];
        if(read_text(problem,text,sizeof text)) {
            if(!restore())return 5;puts("Parked GPU executable and restarted compositor after the frontend reported:");
            // Keep each console line below the board's logging truncation limit.
            for(size_t at=0;at<strlen(text);at+=96)printf("problem: %.96s\n",text+at);
            return 2;
        }
        if(read_text(status,text,sizeof text)) {
            unsigned current_pid=0;
            if(sscanf(text,"pid %u backboardd:",&current_pid)!=1||!compositor(current_pid)){sleep(1);continue;}
            if(current_pid!=status_pid){status_pid=current_pid;observed=0;acceptable=0;slow=0;qualified=0;}
            unsigned long long committed=0,failed=0,completed=0,draws=0;
            const char *counts=strstr(text,": c"),*draw=strstr(text," D");
            if(counts)sscanf(counts,": c%llu/%llu d%llu",&committed,&failed,&completed);
            if(draw)sscanf(draw," D%llu",&draws);
            unsigned samples=0;unsigned long long p50=0,p95=0,maximum=0;
            const char *frames=strstr(text," frame_us ");
            if(frames)sscanf(frames," frame_us %u/%llu/%llu/%llu",&samples,&p50,&p95,&maximum);
            if(failed){if(!restore())return 5;puts("Parked GPU executable and restarted compositor after a failed command");return 2;}
            // Count new rendered work, not repeated reads of the same five-second
            // snapshot while the lock screen is idle after one cold pipeline.
            if(elapsed>=15&&committed>=64&&samples>=8&&committed>=observed+8) {
                observed=committed;
                if(p95>66000)++slow;else slow=0;
                if(slow>=4){if(!restore())return 5;printf("Parked GPU executable and restarted compositor: recent command latency p95=%llu us\n",p95);return 4;}
                if(completed>=32&&draws>=32&&p95<=33000)++acceptable;else acceptable=0;
                if(acceptable>=5&&!qualified){qualified=1;puts(text);puts("Recent compositor command latency passed; continuing device-loss/performance guard");fflush(stdout);}
            }
        }
        if(watch&&elapsed==119){puts("Hands-on trial remains guarded; interactive qualification is still reported separately");fflush(stdout);}
        sleep(1);
    }
    if(qualified&&acceptable>=5){puts("Guarded compositor trial passed; Metal remains enabled");return 0;}
    if(!restore())return 5;puts("Parked GPU executable and restarted compositor: interactive target not established");return 3;
}
