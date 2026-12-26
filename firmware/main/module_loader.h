#ifndef TAMAPI_MODULE_LOADER_H
#define TAMAPI_MODULE_LOADER_H
#include "esp_err.h"
#include "esp_elf.h"
#include "module_api.h"
#include "ir_link.h"
#include "page_index.h"
#include "experimental_boot.h"

typedef struct TpPackage {
    char directory[192];
    char name[96];
    char identity[65];
    char module_hash[65];
    char rom_index_hash[65];
    char module_index_hash[65];
    char figure_catalog_hash[65];
    uint32_t format;
    uint32_t module_bytes;
    uint32_t rom_bytes;
    uint32_t figure_bytes;
    uint32_t memory_bytes;
    TpMachineProfile profile;
    TpBootProbe probe;
    bool unopened;
} TpPackage;

typedef struct TpLoadedModule {
    esp_elf_t elf;
    TpModuleLoad api;
    TpTamaGoRun tamago_run;
    TpTamaGoFigureBind tamago_figure;
    TpIrBind bind_ir;
    void (*set_profile)(TpNativeProfile *);
    bool initialized;
    TpPageIndex *rom_index;
} TpLoadedModule;

esp_err_t tp_module_loader_begin(void);
bool tp_package_retired(const char *identity, size_t length);
esp_err_t tp_package_read(const char *directory, TpPackage *package);
esp_err_t tp_module_load(const TpPackage *package, TpLoadedModule *module);
void tp_module_unload(TpLoadedModule *module);
#endif
