// Included inside the launcher's private namespace. One management transaction owns
// one installed game. No path supplied by the client reaches the filesystem.
struct SaveTransfer {
    char id[65];
    saveStore::Directory dir;
    unsigned read, written;
    bool staged, committed;
} saveTransfer{};

void finishSaves()
{
    if (saveTransfer.staged) saveStore::Directory::clear(saveTransfer.dir.stage);
    saveTransfer={};
    packageTransfer=false;
    scanPackages();
    strcpy(menuStatus,"");
    redrawMenu();
    switcher::receiving(false);
}

void sendSavePart(unsigned part)
{
    char path[160];
    snprintf(path,sizeof path,"%.127s/%s",saveTransfer.dir.current,saveStore::files[part]);
    struct stat info;
    if (stat(path,&info)) {
        if (errno!=ENOENT) { replyLine("ERROR save stat"); return; }
        replyf("SAVEFILE %u none\n",part);
        saveTransfer.read|=1u<<part;
        return;
    }
    if (!S_ISREG(info.st_mode) || info.st_size<=0 ||
        size_t(info.st_size)>(part<2 ? saveStore::maxSession : saveStore::previewBytes)) {
        replyLine("ERROR invalid save size"); return;
    }
    FILE *file=fopen(path,"rb");
    if (!file) { replyLine("ERROR save read"); return; }
    setvbuf(file,nullptr,_IOFBF,8192);
    replyf("SAVEFILE %u %ld\n",part,long(info.st_size));
    uint8_t data[256];
    char row[513];
    constexpr char hex[]="0123456789abcdef";
    unsigned total=0;
    uint32_t crc=0;
    while (size_t n=fread(data,1,sizeof data,file)) {
        crc=esp_rom_crc32_le(crc,data,n);
        for (size_t i=0;i<n;++i) { row[2*i]=hex[data[i]>>4]; row[2*i+1]=hex[data[i]&15]; }
        row[2*n]=0;
        if (wirelessReply && tp_mgr_state(nullptr)!=TP_MGR_ONLINE) break;
        replyLine(row);
        total+=n;
        if (!(total%16384)) {
            switcher::receiveProgress(int(100u*total/info.st_size));
            vTaskDelay(1);
        }
    }
    bool ok=!ferror(file) && total==unsigned(info.st_size);
    if (fclose(file) || !ok) { replyLine("ERROR save read"); return; }
    replyf("END-SAVEFILE %08" PRIx32 "\n",crc);
    saveTransfer.read|=1u<<part;
}

void saveCommand(const char *line)
{
    auto &tx=saveTransfer;
    if (!tx.id[0]) {
        if (strncmp(line,"SAVES BEGIN ",12)) { replyLine("ERROR no save transfer"); return; }
        const char *id=line+12;
        unsigned i=0;
        while (i<packageCount && strcmp(packages[i].identity,id)) ++i;
        if (i==packageCount || !tx.dir.init(saveRoot,id)) { replyLine("ERROR game not found"); return; }
        if ((mkdir(saveRoot,0755) && errno!=EEXIST) || !tx.dir.recover()) {
            replyLine("ERROR save directory"); return;
        }
        if (!beginMaintenance(true,true)) return;
        strcpy(tx.id,id);
        replyf("SAVES READY %s\n",id);
        return;
    }
    if (!strcmp(line,"SAVES END")) {
        finishSaves();
        replyLine("SAVES CLOSED"); return;
    }
    if (tx.committed) { replyLine("ERROR save already committed"); return; }
    unsigned part,bytes;
    char extra,hash[65];
    if (sscanf(line,"SAVES GET %u %c",&part,&extra)==1 && part<4) {
        sendSavePart(part); return;
    }
    if (!strcmp(line,"SAVES WRAP") && !tx.staged) {
        tx.committed=firstPlay::rewrap(saveRoot,tx.id);
        replyLine(tx.committed ? "SAVES WRAPPED" : "ERROR save wrap"); return;
    }
    // Require a complete export (including explicit missing slots) in the
    // same maintenance window before replacing any existing progress.
    if (tx.read!=15) { replyLine("ERROR backup required"); return; }
    if (!strcmp(line,"SAVES RESET GIFT") || !strcmp(line,"SAVES RESET PLAIN")) {
        if (tx.staged || !tx.dir.prepare()) { replyLine("ERROR save staging"); return; }
        tx.staged=true;
        tx.committed=tx.dir.commit(!strcmp(line,"SAVES RESET PLAIN"));
        replyLine(tx.committed ? "SAVES RESET" : "ERROR save commit"); return;
    }
    if (sscanf(line,"SAVES PUT %u %u %64s %c",&part,&bytes,hash,&extra)==3 &&
        part<4 && !(tx.written&(1u<<part)) && strlen(hash)==64 &&
        (part<2 ? bytes>92 && bytes<=saveStore::maxSession : bytes==saveStore::previewBytes)) {
        if (!tx.staged && !tx.dir.prepare()) { replyLine("ERROR save staging"); return; }
        tx.staged=true;
        char path[160];
        snprintf(path,sizeof path,"%.127s/%s",tx.dir.stage,saveStore::files[part]);
        if (uploadFile(line+10,false,path)) tx.written|=1u<<part;
        return;
    }
    unsigned mask;
    if (sscanf(line,"SAVES RESTORE %u %c",&mask,&extra)==1 && (mask&3) && mask==tx.written) {
        for (unsigned slot=0;slot<2;++slot) if (mask&(1u<<slot)) {
            char path[160];
            snprintf(path,sizeof path,"%.127s/%s",tx.dir.stage,saveStore::files[slot]);
            if (!tp_session_valid_slot(path,tx.id,slot)) { replyLine("ERROR invalid save data"); return; }
        }
        tx.committed=tx.dir.commit(true);
        replyLine(tx.committed ? "SAVES RESTORED" : "ERROR save commit"); return;
    }
    replyLine("ERROR invalid save command");
}
