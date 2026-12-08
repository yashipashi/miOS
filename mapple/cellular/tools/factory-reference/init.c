/* Factory-kernel reference boot. Bound the test duration even if a module
 * loader or USB driver stalls. No block device is opened by PID 1. */
typedef unsigned long u64;
static long syscall4(long nr,long a,long b,long c,long d) {
    register long x8 __asm__("x8")=nr, x0 __asm__("x0")=a;
    register long x1 __asm__("x1")=b, x2 __asm__("x2")=c, x3 __asm__("x3")=d;
    __asm__ volatile("svc 0":"+r"(x0):"r"(x8),"r"(x1),"r"(x2),"r"(x3):"memory");
    return x0;
}
__attribute__((noreturn)) void _start(void) {
    if (syscall4(220,17,0,0,0)==0) {
        char *argv[]={"/factory/busybox","sh","/factory/reference.sh",0};
        char *env[]={"PATH=/factory/bin:/bin",0};
        syscall4(221,(long)argv[0],(long)argv,(long)env,0);
        syscall4(93,127,0,0,0);
    }
    struct {long sec,nsec;} period={100,0},left;
    while (syscall4(101,(long)&period,(long)&left,0,0)==-4) period=left;
    syscall4(142,0xfee1dead,672274793,0xa1b2c3d4,(long)"bootloader");
    for(;;) syscall4(106,0,0,0,0);
}
