// Link with the host code from tamaconv build --verify-ms-only.
#include <openssl/sha.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "experimental_boot.h"

static void *allocate(size_t n, bool fast) { (void)fast; return malloc(n); }
static bool advance(TpSession *s, uint8_t buttons) {
    return tp_session_millisecond(s, tp_native_run, buttons);
}
static bool digest(TpSession *s, uint8_t *out) {
    uint16_t pixels[128*128];
    return tp_session_preview(s,pixels) && SHA256((const unsigned char *)pixels,sizeof pixels,out);
}
void tp_observe_ram_write(Emu *e, uint32_t a, unsigned n) { (void)e; (void)a; (void)n; }
int main(int argc,char **argv) {
    if (argc!=11 || strlen(argv[5])!=64) return 2;
    TpMachineProfile profile;
    if (!tp_machine_profile_parse(argv[4],&profile)) return 2;
    TpBootProbe expected={0};
    strcpy(expected.frame,argv[5]);
    expected.cycles=strtoul(argv[6],NULL,10);
    expected.pc=strtoul(argv[7],NULL,10);
    expected.writes=strtoul(argv[8],NULL,10);
    expected.gram=strtoul(argv[9],NULL,10);
    expected.pcm=strtoul(argv[10],NULL,10);
    for (int i=0;i<3;++i) {
        TpSession *s=tp_session_open_profile(argv[1],argv[3],argv[2],profile,(TpMemory){allocate,free});
        if (!s) return 2;
        TpBootProbe test=expected;
        if (i==1) test.cycles++;
        if (i==2) test.frame[0]^=1;
        bool result=tp_compare_boot(s,&test,advance,NULL,digest);
        tp_session_close(s);
        if (result!=(i==0)) return 1;
    }
    printf("%.16s: boot matched; rejected cycle and frame mismatches\n",argv[2]);
    return 0;
}
