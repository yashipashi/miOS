/* autorun/10-gpu: at boot, publish the PowerVR Metal accelerator (pvr-metal-publish), then restart
 * backboardd so it opens the GPU (the first backboardd starts before the accelerator exists). At boot SpringBoard
 * can outlive that restart and stay bound to the old backboardd (tap-to-wake then goes to no client), so it is
 * restarted too if it is still the same process a few seconds later. */
#include <signal.h>
#include <spawn.h>
#include <stdio.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>
extern char **environ;
int proc_listallpids(void *buffer, int buffersize);
int proc_name(int pid, void *buffer, unsigned int buffersize);
static pid_t find(const char *name) {
    static pid_t pids[4096];
    int n = proc_listallpids(pids, sizeof(pids));
    for (int i = 0; i < n; i++) { char b[64] = {0}; if (proc_name(pids[i], b, sizeof(b)) > 0 && !strcmp(b, name)) return pids[i]; }
    return 0;
}
int main(void) {
    const char *pub = "/private/var/root/mapple-dev/pvr-metal-publish";
    char *argv[] = {(char *)pub, NULL};
    pid_t p; int st = -1;
    if (posix_spawn(&p, pub, NULL, NULL, argv, environ) != 0) { printf("gpuboot: cannot run %s\n", pub); return 1; }
    waitpid(p, &st, 0);
    printf("gpuboot: publish exit %d\n", WEXITSTATUS(st));
    pid_t bb = 0;
    for (int i = 0; i < 60 && !(bb = find("backboardd")); i++) sleep(1);   /* launchd may not have started it yet */
    if (!bb) { printf("gpuboot: no backboardd\n"); return 1; }
    kill(bb, SIGTERM);
    printf("gpuboot: backboardd %d restarted to open the GPU\n", bb);
    pid_t sb = find("SpringBoard");
    sleep(5);
    if (sb && find("SpringBoard") == sb) {
        kill(sb, SIGTERM);
        printf("gpuboot: SpringBoard %d restarted with the new backboardd\n", sb);
    }
    return 0;
}
