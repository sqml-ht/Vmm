#include "guest.h"

#define STACK_SIZE 8192

enum { T_FREE, T_READY, T_RUNNING, T_DONE };

struct task {
    uint64_t rsp;               // saved stack pointer while not running
    int      state;
    char     name[12];
    uint32_t runs;              // how many times the scheduler gave it the CPU
    uint64_t work;              // work units done (used by the demo tasks)
    void   (*fn)(void *);
    void    *arg;
};

static struct task tasks[MAX_TASKS];
static uint8_t stacks[MAX_TASKS][STACK_SIZE] __attribute__((aligned(16)));
static int cur;

// void ctx_switch(uint64_t *save_old_rsp, uint64_t new_rsp)
__asm__(
    ".text\n"
    ".globl ctx_switch\n"
    "ctx_switch:\n"
    "    pushq %rbp\n    pushq %rbx\n    pushq %r12\n    pushq %r13\n    pushq %r14\n    pushq %r15\n"
    "    movq  %rsp, (%rdi)\n"      // remember where this task stopped
    "    movq  %rsi, %rsp\n"        // switch to the other task's stack
    "    popq  %r15\n    popq  %r14\n    popq  %r13\n    popq  %r12\n    popq  %rbx\n    popq  %rbp\n"
    "    ret\n"                     // resumes the other task right after its own ctx_switch call
);
void ctx_switch(uint64_t *save_old_rsp, uint64_t new_rsp);

void sched_init(void) {
    memset(tasks, 0, sizeof tasks);
    tasks[0].state = T_RUNNING;                 // the shell
    tasks[0].runs = 1;
    memcpy(tasks[0].name, "shell", 6);
    cur = 0;
}

void yield(void) {
    int old = cur, next = -1;
    for (int i = 1; i < MAX_TASKS; i++) {       // round robin: first READY task after us
        int n = (old + i) % MAX_TASKS;
        if (tasks[n].state == T_READY) { next = n; break; }
    }
    if (next < 0) return;                       // nobody else wants the CPU
    if (tasks[old].state == T_RUNNING) tasks[old].state = T_READY;
    tasks[next].state = T_RUNNING;
    tasks[next].runs++;
    cur = next;
    ctx_switch(&tasks[old].rsp, tasks[next].rsp);
}

// First code a new task runs: call its function, then retire.
static void task_trampoline(void) {
    struct task *t = &tasks[cur];
    t->fn(t->arg);
    t->state = T_DONE;
    for (;;) yield();                           // never scheduled again
}

int task_create(const char *name, void (*fn)(void *), void *arg) {
    int id = -1;
    for (int i = 1; i < MAX_TASKS; i++)
        if (tasks[i].state == T_FREE || tasks[i].state == T_DONE) { id = i; break; }
    if (id < 0) return -1;

    struct task *t = &tasks[id];
    memset(t, 0, sizeof *t);
    for (int i = 0; i < 11 && name[i]; i++) t->name[i] = name[i];
    t->fn = fn;
    t->arg = arg;

    // Build the stack so that the first ctx_switch "returns" into task_trampoline.
    uint64_t *sp = (uint64_t *)(stacks[id] + STACK_SIZE);
    sp -= 2;                                    // keeps rsp 8 mod 16 at function entry, like a real call
    sp[0] = (uint64_t)(uintptr_t)task_trampoline;
    sp -= 6;                                    // room for the 6 registers ctx_switch pops
    for (int i = 0; i < 6; i++) sp[i] = 0;
    t->rsp = (uint64_t)(uintptr_t)sp;
    t->state = T_READY;
    return id;
}

int task_kill(int id) {
    if (id <= 0 || id >= MAX_TASKS || id == cur) return -1;
    if (tasks[id].state != T_READY) return -1;
    tasks[id].state = T_DONE;
    return 0;
}

int task_state(int id) { return (id > 0 && id < MAX_TASKS) ? tasks[id].state : T_FREE; }
int task_alive(int id) { int s = task_state(id); return s == T_READY || s == T_RUNNING; }
int task_current(void) { return cur; }
void task_add_work(void) { tasks[cur].work++; }

static void pad(const char *s, int width) {
    print("%s", s);
    for (int n = (int)strlen(s); n < width; n++) putc_serial(' ');
}

void tasks_print(void) {
    print("ID  NAME         STATE    RUNS      WORK\n");
    for (int i = 0; i < MAX_TASKS; i++) {
        struct task *t = &tasks[i];
        if (t->state == T_FREE) continue;
        char id[4] = { (char)('0' + i), 0 };
        pad(id, 4);
        pad(t->name, 13);
        pad(t->state == T_RUNNING ? "running" : t->state == T_READY ? "ready" : "done", 9);
        char num[24];
        int k = 0; uint32_t v = t->runs; char rev[12]; int r = 0;
        if (!v) rev[r++] = '0';
        while (v) { rev[r++] = (char)('0' + v % 10); v /= 10; }
        while (r) num[k++] = rev[--r];
        num[k] = 0;
        pad(num, 10);
        print("%lu\n", t->work);
    }
}
