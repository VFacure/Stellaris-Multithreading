// smt_settings: writes the stellaris_mt.ini the loader reads, with one build's release defaults (release_defaults.hpp).
//
//     smt_settings BUILD_ID [OUTPUT]
//
// Every feature the build offers is listed, on or off as the release starts it; the injector-only diagnostics are not
// listed, because the settings reader refuses them. Without OUTPUT the file goes to standard output. Exit 0 when
// written, 2 for a usage error, 3 for an unknown build id, 4 when OUTPUT cannot be written.
#include "release_defaults.hpp"
#include "settings_file.hpp"
#include <cstdio>
#include <fcntl.h>
#include <io.h>
#include <string>

#define SMT_STRINGIZE2(x) #x
#define SMT_STRINGIZE(x) SMT_STRINGIZE2(x)
#ifndef SMT_VERSION
#error "SMT_VERSION must be defined by the build (the VERSION file)"
#endif

int main(int argc, char** argv) {
    if(argc<2 || argc>3) {
        std::fprintf(stderr,"usage: smt_settings BUILD_ID [OUTPUT]\nWrites stellaris_mt.ini with the build's release defaults.\n");
        return 2;
    }
    const smt::BuildAdapter* build=smt::find_build_id(argv[1]);
    if(!build) { std::fprintf(stderr,"Unknown build id '%s'.\n",argv[1]); return 3; }
    const std::string text=smt::render_settings(smt::offered_features(*build),smt::release_features(*build),SMT_STRINGIZE(SMT_VERSION));
    if(argc==2) _setmode(_fileno(stdout),_O_BINARY);  // the file keeps its CRLF lines
    FILE* output=argc==3?std::fopen(argv[2],"wb"):stdout;
    if(!output) { std::fprintf(stderr,"Cannot write '%s'.\n",argv[2]); return 4; }
    const bool written=std::fwrite(text.data(),1,text.size(),output)==text.size();
    if(argc==3 && std::fclose(output)!=0) return 4;
    return written?0:4;
}
