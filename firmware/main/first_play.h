#pragma once
#include <cerrno>
#include <cstdio>
#include <sys/stat.h>

// A saved game may have no thumbnail (e.g. an LCD-off save). Never infer
// first play from the preview cache, or from the mere presence of a directory.
namespace firstPlay {
// An explicit rewrap is independent of the two checkpoint slots. Only an
// empty tag owned by the launcher can override an existing game's preview.
inline bool rewrapped(const char *root,const char *identity) {
    char path[192];
    if (snprintf(path,sizeof path,"%s/%s/rewrap.tag",root,identity)>=int(sizeof path)) return false;
    struct stat info;
    return !stat(path,&info) && S_ISREG(info.st_mode) && info.st_size==0;
}
inline bool unopened(const char *root,const char *identity) {
    if (rewrapped(root,identity)) return true;
    const char *files[]={"opened.tag","session-0.dat","session-1.dat"};
    for (const char *file:files) {
        char path[192];
        if (snprintf(path,sizeof path,"%s/%s/%s",root,identity,file)>=int(sizeof path)) return false;
        struct stat info;
        if (!stat(path,&info) || errno!=ENOENT) return false;
    }
    return true;
}
inline bool rewrap(const char *root,const char *identity) {
    if (unopened(root,identity)) return true;
    char path[192];
    if (snprintf(path,sizeof path,"%s/%s/rewrap.tag",root,identity)>=int(sizeof path)) return false;
    FILE *file=fopen(path,"ab");
    return file && !fclose(file) && rewrapped(root,identity);
}
inline bool record(const char *root,const char *identity) {
    char path[192];
    if (rewrapped(root,identity)) {
        snprintf(path,sizeof path,"%s/%s/rewrap.tag",root,identity);
        return !remove(path);
    }
    if (snprintf(path,sizeof path,"%s/%s/opened.tag",root,identity)>=int(sizeof path)) return false;
    // The session already created its directory. An empty file is sufficient
    // and survives both a reboot before autosave and an in-place game update.
    FILE *file=fopen(path,"ab");
    return file && !fclose(file);
}
}
