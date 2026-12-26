// Run only the selected input ROM. This tool never opens a real save directory.
#define _POSIX_C_SOURCE 200809L
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include "session.h"
#include "boot_frame.h"

void tp_observe_instruction(Emu *e,uint32_t pc,int slot) { (void)e; (void)pc; (void)slot; }
void tp_observe_successor(Emu *e) { (void)e; }
void tp_tamago_run(Emu *e,uint8_t buttons,int16_t *samples);
static void *allocate(size_t bytes,bool fast) { (void)fast; return malloc(bytes); }
static void run(Emu *e,uint64_t until)
{
    while (!e->stopped && e->cycles<until)
        if (tp_prepare(e,until)) tp_reference_step(e);
}

int main(int argc,char **argv)
{
    TpMachineProfile profile;
    if (argc!=5 || !tp_machine_profile_parse(argv[3],&profile)) return 2;
    char dir[]="/tmp/tp-boot-XXXXXX";
    if (!mkdtemp(dir)) return 2;
    TpSession *s=tp_session_open_profile(argv[1],dir,argv[2],profile,(TpMemory){allocate,free});
    bool ok=s!=NULL;
    for (unsigned ms=0;ok && ms<tp_boot_frame_ms(profile);++ms)
        ok=profile==TP_MACHINE_TAMAGO ? tp_session_tamago_millisecond(s,tp_tamago_run,0)
                                    : tp_session_millisecond(s,run,0);
    static uint16_t pixels[128*128];
    ok=ok && tp_session_preview(s,pixels);
    tp_session_close(s);
    rmdir(dir);
    if (!ok) return 3;
    FILE *out=fopen(argv[4],"wb");
    if (!out) return 4;
    ok=fwrite(pixels,1,sizeof pixels,out)==sizeof pixels;
    return fclose(out) || !ok;
}
