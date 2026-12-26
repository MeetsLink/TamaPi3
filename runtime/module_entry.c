#include "module_api.h"
#include "ir_link.h"

#ifdef TP_PROFILE_NATIVE
TpNativeProfile *tp_native_profile;

static void set_profile(TpNativeProfile *profile)
{
    tp_native_profile = profile;
}
#endif

/* Invoked once by the ELF loader. Lifetime is owned by the launcher. */
__attribute__((visibility("default"))) int app_main(int argc, char **argv)
{
    if (argc < 1 || argc > 4 || !argv || !argv[0]) return -1;
    TpModuleLoad *load = (TpModuleLoad *)(void *)argv[0];
    if (load->magic != TP_MODULE_MAGIC || load->abi != TP_MODULE_ABI
        || load->size != sizeof *load || load->machine_size != sizeof(Emu)) return -2;
    const TpModuleOptions *options = argc >= 2 ? (const TpModuleOptions *)(const void *)argv[1] : 0;
    tp_ram_wait = options && options->size == sizeof *options && options->ram_wait
        ? options->ram_wait : tp_ram_wait_core;
#ifdef TP_PROFILE_NATIVE
    TpProfileLoad *profiling = argc >= 3 ? (TpProfileLoad *)(void *)argv[2] : 0;
    if (profiling && profiling->size == sizeof *profiling) profiling->set = set_profile;
#endif
    TpIrLoad *ir = argc == 4 ? (TpIrLoad *)(void *)argv[3] : 0;
    if (ir && ir->size == sizeof *ir) {
        ir->supported = true;
#ifdef TP_IMPORT_STORAGE_CALLBACKS
        ir->bind = tp_ir_bind;
#endif
    }
    load->run = tp_native_run;
    return 0;
}
