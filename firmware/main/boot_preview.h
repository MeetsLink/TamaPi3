#pragma once
#include <cstdio>
#include <cstring>
#include <cstdint>
extern "C" {
#include "boot_frame.h"
#include "session.h"
}

// Owned by the loading task until the LCD has taken a copy. Never write a
// checkpoint from this staging area. The optional cache is outside manifest.json.
struct BootPreview {
    uint16_t pixels[128*128];
    // Only the short audible lead-in is queued. The longest measured lead-in
    // is 118 ms (Tama-Go). Never run past the buffer if a new ROM differs.
    int16_t audio[128][48];
    unsigned blocks,elapsed;

    template<class Digest>
    bool read(const char *directory,const char *identity,Digest verify) {
        char path[224];
        if (snprintf(path,sizeof path,"%s/boot.rgb",directory)>=int(sizeof path)) return false;
        FILE *file=fopen(path,"rb");
        if (!file) return false;
        uint8_t header[100];
        bool ok=fread(header,1,sizeof header,file)==sizeof header &&
            !memcmp(header,"TPB1",4) && !memcmp(header+4,identity,64) &&
            fread(pixels,1,sizeof pixels,file)==sizeof pixels && fgetc(file)==EOF && !ferror(file);
        fclose(file);
        return ok && verify(reinterpret_cast<const uint8_t*>(pixels),sizeof pixels,header+68);
    }

    // Without a cached image (old cards or TPG1), stop on the same complete
    // screen as the web tool. With a cache, spend only spare ribbon time here.
    template<class Run,class Budget>
    bool prepare(TpSession *s,bool cached,Run step,Budget withinBudget) {
        elapsed=blocks=0;
        const unsigned target=tp_boot_frame_ms(tp_session_profile(s));
        while (elapsed<target && blocks<128 && (!cached || withinBudget())) {
            if (!step()) return false;
            ++elapsed;
            const int16_t *pcm=tp_session_pcm(s);
            bool audible=blocks!=0;
            for (int i=0;!audible && i<48;++i) audible=pcm[i]!=0;
            if (audible) {
                memcpy(audio[blocks++],pcm,sizeof audio[0]);
                if (cached) break;
            }
        }
        return cached || tp_session_preview(s,pixels);
    }
};
