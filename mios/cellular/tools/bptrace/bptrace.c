// bptrace PID HITS ADDR...: hardware breakpoints (up to 6) in a running process; on each hit print x0-x8, lr, sp,
// and a frame-pointer backtrace, then disarm that breakpoint on that thread (one shot per thread). Exits after HITS
// hits or 60 s. Addresses are runtime addresses (slide already added). For debugging CommCenter on the phone.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <time.h>
#include <mach/mach.h>
extern kern_return_t mach_vm_read_overwrite(vm_map_t, mach_vm_address_t, mach_vm_size_t, mach_vm_address_t, mach_vm_size_t *);
static task_t T; static int nb; static uint64_t bp[6]; static int done[6];
static int rd(uint64_t a, void *b, size_t n) { mach_vm_size_t g = 0; return mach_vm_read_overwrite(T, a, n, (mach_vm_address_t)b, &g) || g != n; }
static void arm_thread(thread_t th, int on) {
	arm_debug_state64_t ds; memset(&ds, 0, sizeof ds);
	if (on) for (int i = 0; i < nb; i++) if (!done[i]) { ds.__bvr[i] = bp[i]; ds.__bcr[i] = (0xFu << 5) | (2u << 1) | 1u; }
	thread_set_state(th, ARM_DEBUG_STATE64, (thread_state_t)&ds, ARM_DEBUG_STATE64_COUNT);
}
static void arm_all(int on) {
	thread_act_array_t th; mach_msg_type_number_t n;
	if (task_threads(T, &th, &n)) return;
	for (unsigned i = 0; i < n; i++) { arm_thread(th[i], on); mach_port_deallocate(mach_task_self(), th[i]); }
	vm_deallocate(mach_task_self(), (vm_address_t)th, n * sizeof(th[0]));
}
#pragma pack(4)
typedef struct { mach_msg_header_t h; mach_msg_body_t b; mach_msg_port_descriptor_t thread, task; NDR_record_t ndr; exception_type_t exc; mach_msg_type_number_t cnt; int64_t code[2]; char pad[512]; } req_t;
typedef struct { mach_msg_header_t h; NDR_record_t ndr; kern_return_t ret; } rep_t;
#pragma pack()
int main(int argc, char **argv) {
	if (argc < 4) { fprintf(stderr, "usage: bptrace PID HITS ADDR...\n"); return 2; }
	if (task_for_pid(mach_task_self(), atoi(argv[1]), &T)) { printf("task_for_pid failed\n"); return 1; }
	int hits = atoi(argv[2]);
	for (int i = 3; i < argc && nb < 6; i++) bp[nb++] = strtoull(argv[i], 0, 0);
	mach_port_t port; mach_port_allocate(mach_task_self(), MACH_PORT_RIGHT_RECEIVE, &port);
	mach_port_insert_right(mach_task_self(), port, port, MACH_MSG_TYPE_MAKE_SEND);
	exception_mask_t om[16]; mach_msg_type_number_t oc = 16; mach_port_t op[16]; exception_behavior_t ob[16]; thread_state_flavor_t of[16];
	task_get_exception_ports(T, EXC_MASK_BREAKPOINT, om, &oc, op, ob, of);
	if (task_set_exception_ports(T, EXC_MASK_BREAKPOINT, port, EXCEPTION_DEFAULT | MACH_EXCEPTION_CODES, ARM_THREAD_STATE64)) { printf("set exception port failed\n"); return 1; }
	arm_all(1); printf("armed %d breakpoints\n", nb); fflush(stdout);
	time_t start = time(0); int got = 0;
	while (got < hits && time(0) - start < 60) {
		int left = 0; for (int i = 0; i < nb; i++) left += !done[i]; if (!left) break;
		req_t r; memset(&r, 0, sizeof r);
		kern_return_t kr = mach_msg(&r.h, MACH_RCV_MSG | MACH_RCV_TIMEOUT, 0, sizeof r, port, 200, MACH_PORT_NULL);
		if (kr == MACH_RCV_TIMED_OUT) { arm_all(1); continue; }   // threads started since: arm them too
		if (kr) break;
		thread_t th = r.thread.name;
		arm_thread_state64_t s; mach_msg_type_number_t c = ARM_THREAD_STATE64_COUNT;
		thread_get_state(th, ARM_THREAD_STATE64, (thread_state_t)&s, &c);
		uint64_t pc = __darwin_arm_thread_state64_get_pc(s), lr = __darwin_arm_thread_state64_get_lr(s), fp = __darwin_arm_thread_state64_get_fp(s);
		printf("HIT pc %llx thread %x\n", pc, th);
		for (int i = 0; i < 9; i++) printf(" x%d=%llx", i, s.__x[i]);
		printf("\n x19=%llx x20=%llx x21=%llx x22=%llx x23=%llx lr=%llx sp=%llx\n bt:", s.__x[19], s.__x[20], s.__x[21], s.__x[22], s.__x[23], lr, __darwin_arm_thread_state64_get_sp(s));
		for (int i = 0; i < 16 && fp; i++) { uint64_t fr[2]; if (rd(fp, fr, 16)) break; printf(" %llx", fr[1]); fp = fr[0]; }
		printf("\n"); fflush(stdout);
		for (int i = 0; i < nb; i++) if (bp[i] == pc) done[i] = 1;   // each address reported once; the rest stay armed
		arm_thread(th, 1);
		rep_t rep; memset(&rep, 0, sizeof rep);
		rep.h.msgh_bits = MACH_MSGH_BITS(MACH_MSGH_BITS_REMOTE(r.h.msgh_bits), 0); rep.h.msgh_remote_port = r.h.msgh_remote_port;
		rep.h.msgh_size = sizeof rep; rep.h.msgh_id = r.h.msgh_id + 100; rep.ndr = NDR_record; rep.ret = KERN_SUCCESS;
		mach_msg(&rep.h, MACH_SEND_MSG, sizeof rep, 0, MACH_PORT_NULL, 0, MACH_PORT_NULL);
		got++;
	}
	arm_all(0);
	for (unsigned i = 0; i < oc; i++) task_set_exception_ports(T, om[i], op[i], ob[i], of[i]);
	printf("done, %d hits\n", got); return 0;
}
