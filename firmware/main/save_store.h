#pragma once
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>

// Paths are built exclusively from an installed ROM identity and fixed names.
// A replacement is assembled beside the live directory, never inside it.
namespace saveStore {
constexpr const char *files[]={"session-0.dat","session-1.dat","preview-0.rgb","preview-1.rgb"};
constexpr unsigned maxSession=9*1024*1024+92, previewBytes=128*128*2+20;
inline bool validId(const char *id) {
    return strlen(id)==64 && strspn(id,"0123456789abcdef")==64;
}
struct Directory {
    char current[128], stage[128], prior[128];
    bool init(const char *root,const char *id) {
        if (!validId(id) || strlen(root)+80>=sizeof current) return false;
        snprintf(current,sizeof current,"%s/%s",root,id);
        snprintf(stage,sizeof stage,"%s/%s.pending",root,id);
        snprintf(prior,sizeof prior,"%s/%s.previous",root,id);
        return true;
    }
    // Only remove files owned by the launcher. Refuse to displace a folder
    // containing user files or unexpected subdirectories.
    static bool managed(const char *dir) {
        DIR *d=opendir(dir);
        if (!d) return errno==ENOENT;
        bool ok=true;
        while (ok) {
            errno=0;
            auto *entry=readdir(d);
            if (!entry) { ok=!errno; break; }
            const char *name=entry->d_name;
            if (!strcmp(name,".") || !strcmp(name,"..")) continue;
            ok=!strcmp(name,"opened.tag") || !strcmp(name,"rewrap.tag") || !strcmp(name,".working.dat");
            for (const char *file:files) {
                size_t n=strlen(file);
                if (!strncmp(name,file,n) && (!name[n] || !strcmp(name+n,".tmp"))) ok=true;
            }
        }
        return !closedir(d) && ok;
    }
    static bool clear(const char *dir) {
        struct stat st;
        if (stat(dir,&st)) return errno==ENOENT;
        if (!S_ISDIR(st.st_mode) || !managed(dir)) return false;
        auto erase=[dir](const char *file,const char *suffix="") {
            char path[160];
            snprintf(path,sizeof path,"%s/%s%s",dir,file,suffix);
            return !unlink(path) || errno==ENOENT;
        };
        for (const char *name:files)
            if (!erase(name) || !erase(name,".tmp")) return false;
        return erase("opened.tag") && erase("rewrap.tag") && erase(".working.dat") && !rmdir(dir);
    }
    // Power lost between two renames: roll back before the launcher can
    // treat the missing current directory as a new game.
    bool recover() const {
        struct stat st;
        if (stat(prior,&st)) return errno==ENOENT;
        if (!S_ISDIR(st.st_mode)) return false;
        if (stat(current,&st)) return errno==ENOENT && !rename(prior,current);
        return S_ISDIR(st.st_mode) && clear(prior);
    }
    bool prepare() const {
        return recover() && clear(stage) && !mkdir(stage,0755);
    }
    bool commit(bool opened) const {
        if (opened) {
            char tag[160];
            snprintf(tag,sizeof tag,"%s/opened.tag",stage);
            FILE *file=fopen(tag,"wb");
            if (!file || fclose(file)) return false;
        }
        struct stat st;
        if (stat(stage,&st) || !S_ISDIR(st.st_mode) || !managed(current)) return false;
        const bool exists=!stat(current,&st);
        if (!exists && errno!=ENOENT) return false;
        if (exists && rename(current,prior)) return false;
        if (rename(stage,current)) {
            if (exists) rename(prior,current);
            return false;
        }
        if (exists) clear(prior); // retry cleanup during the next scan
        return true;
    }
};
}
