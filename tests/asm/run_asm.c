#include "asm_fixture.h"

int main(int argc, char **argv) {
    if(argc < 2) {
        printf("usage: run_asm <test.asm>\n");
        return -1;
    }
    log_set_level(LOG_DEBUG);
    fixture_init(MEM_EXTENDED_BASE, argv[1]);
    u32 steps = 0;
    while(!cpu.halted && !cpu.shutdown && steps < 100000) {
        cpu_step(&cpu);
        steps++;
    }
    if(cpu.shutdown) {
        printf("fail \"shutdown (triple fault)\"\n");
        return -1;
    }
    if(!cpu.halted) {
        printf("fail \"did not halt in 100000 steps\"\n");
        return -1;
    }
    if(cpu.eip-1 >= 0x0400 && cpu.eip-1 <= 0x04FF) {
        printf("fail \"unexpected exception <%d-0x400>\"\n", cpu.eip-1);
        return -1;
    }
    u16 n = mem_read16(cpu.mem, 0x7D00);
    for(int i=0; i<n; i++) {
        u16 want = mem_read16(cpu.mem, 0x7D02 + i*4);
        u16 line = mem_read16(cpu.mem, 0x7D04 + i*4);
        u16 got = mem_read16(cpu.mem, 0x0600 + i*2);
        if(got != want) {
            printf("%s:%d got 0x%X, want 0x%X\n", argv[1], line, got, want);
            return -1;
        }
    }
    printf("ok (%d checks)\n", n);
    fixture_destroy();
    return 0;
}