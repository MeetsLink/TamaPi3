#pragma once
#include "figure_icon.h"
#include <atomic>
#include <cstdint>
extern "C" {
#include "module_loader.h"
}

struct FigureEntry {
    uint32_t id, offset, bytes;
    char name[24];
    uint8_t sha256[32];
};

class TamagoFigures {
public:
    static constexpr unsigned Capacity = 24;
    bool open(const TpPackage &package, TpTamaGoFigureBind bind);
    void readIcons(FigureIcon *icons) const;
    void close();
    bool request(unsigned id);
    void serviceRead();
    bool ready() const { return state.load(std::memory_order_acquire) == Ready; }
    bool commit(uint64_t milliseconds);
    void cancel();
    bool tick(uint64_t milliseconds);
    void suspend() const;
    void resume() const;

    FigureEntry entries[Capacity]{};
    unsigned count = 0, inserted = 0, pending = 0;

private:
    // The preview worker reads and verifies the new chip. Only the owner of
    // the emulation session may change bindings or free the previous chip.
    enum LoadState { Idle, Requested, Ready };
    std::atomic<LoadState> state{Idle};
    const FigureEntry *wanted = nullptr;
    uint8_t *staged = nullptr;
    [[nodiscard]] uint8_t *read(const FigureEntry &entry) const;
    char path[224]{};
    TpTamaGoFigureBind bind = nullptr;
    uint8_t *rom = nullptr;
    unsigned romBytes = 0;
    uint64_t insertAt = 0;
};
