// POSIX host test of the launcher's USB commands. All writes are in a private
// temporary directory. Optional arguments are read-only real slot pairs.
#include <cassert>
#include <cinttypes>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>
#include "first_play.h"
#include "save_store.h"
extern "C" bool tp_session_valid_slot(const char *,const char *,unsigned);

namespace fs=std::filesystem;
char saveRoot[]="/tmp/tamapi-save-XXXXXX";
struct Package { std::string name; const char *identity; } packages[1];
unsigned packageCount=1;
char menuStatus[96];
bool packageTransfer=false;
bool beginMaintenance(bool a,bool b) {return packageTransfer=a&&b;}
void redrawMenu(){}
void scanPackages(){}
void vTaskDelay(int){}
namespace switcher {void receiving(bool){} void receiveProgress(int){}}
static uint32_t esp_rom_crc32_le(uint32_t crc,const uint8_t *data,size_t bytes) {
    crc=~crc;
    while (bytes--) {
        crc^=*data++;
        for (int bit=0;bit<8;bit++) crc=(crc>>1)^((crc&1)?0xedb88320:0);
    }
    return ~crc;
}
static std::string input;
static bool uploadFile(const char *arg,bool compressed,const char *path) {
    assert(!compressed && *arg>='0' && *arg<='3');
    std::ofstream f(path,std::ios::binary); f<<input;
    return f.good();
}
#include "save_control.h"
std::string read(const fs::path &file){
    std::ifstream f(file,std::ios::binary);
    assert(f);
    return {std::istreambuf_iterator<char>(f),{}};
}
void exercise(std::string s0,std::string s1) {
    const auto id=s0.substr(8,64);
    packages[0].identity=id.c_str();
    saveStore::Directory dir;
    assert(!dir.init(saveRoot,"../") && dir.init(saveRoot,id.c_str()));
    auto live=fs::path(dir.current);
    assert(fs::create_directory(live));
    auto file=live/"session-0.dat";
    std::ofstream(file,std::ios::binary)<<s0;
    std::ofstream(live/"session-1.dat",std::ios::binary)<<s1;
    std::ofstream(live/"opened.tag").close();
    auto cmd=[](std::string s){saveCommand(("SAVES "+s).c_str());};
    auto begin=[&](){cmd("BEGIN "+id);assert(packageTransfer);};
    auto get=[&](){for(int i=0;i<4;++i)cmd("GET "+std::to_string(i));};
    auto put=[&](std::string bytes,int i){
        input=bytes;
        cmd("PUT "+std::to_string(i)+" "+std::to_string(bytes.size())+" "+std::string(64,'0'));
    };
    cmd("BEGIN ../../"); assert(!packageTransfer);
    begin(); cmd("RESET GIFT"); assert(!saveTransfer.committed && read(file)==s0);
    cmd("WRAP"); cmd("END");
    assert(firstPlay::rewrapped(saveRoot,id.c_str()) && read(file)==s0);
    begin(); get(); put(s0,0); cmd("RESTORE 3"); assert(!saveTransfer.committed);
    finishSaves(); // cable unplugged
    assert(!fs::exists(dir.stage) && read(file)==s0);
    begin(); get(); auto bad=s0; bad.back()^=1; put(bad,0); cmd("RESTORE 1");
    assert(!saveTransfer.committed); cmd("END"); assert(read(file)==s0);
    begin(); get(); cmd("RESET GIFT"); assert(saveTransfer.committed); cmd("END");
    assert(!fs::exists(file) && firstPlay::unopened(saveRoot,id.c_str()));
    begin(); get(); put(s0,0); put(s1,1); cmd("RESTORE 3");
    assert(saveTransfer.committed); cmd("END");
    assert(read(file)==s0 && read(live/"session-1.dat")==s1 && !firstPlay::unopened(saveRoot,id.c_str()));
    fs::rename(live,dir.prior);
    assert(dir.recover() && read(file)==s0);
    std::ofstream(live/"unrelated.dat")<<"keep";
    begin(); get(); cmd("RESET PLAIN"); assert(!saveTransfer.committed); cmd("END");
    assert(read(file)==s0 && read(live/"unrelated.dat")=="keep");
    fs::remove(live/"unrelated.dat");
    begin(); get(); cmd("RESET PLAIN"); assert(saveTransfer.committed); cmd("END");
    assert(!fs::exists(file) && !firstPlay::unopened(saveRoot,id.c_str()));
    assert(saveStore::Directory::clear(dir.current));
}
int main(int argc,char **argv) {
    assert(mkdtemp(saveRoot));
    assert(freopen("/dev/null","w",stdout));
    for (int i=1;i<argc;i++) {
        auto path=fs::path(argv[i]);
        exercise(read(path/"session-0.dat"),read(path/"session-1.dat"));
    }
    assert(argc>1 && !rmdir(saveRoot));
    fprintf(stderr,"%d games: rewrap, early reset refusal, interruption, corrupt restore, reset modes, restore, rollback, unrelated files passed\n",argc-1);
}
