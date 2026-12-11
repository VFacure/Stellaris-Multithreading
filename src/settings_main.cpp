// smt_settings: writes the stellaris_mt.ini the loader reads, with one build's release defaults (release_defaults.hpp).
//
//     smt_settings BUILD_ID [OUTPUT]
//     smt_settings BUILD_ID OUTPUT --bench
//     smt_settings BUILD_ID --mask
//
// Every feature the build offers is listed, on or off as the release starts it; the injector-only diagnostics are not
// listed, because the settings reader refuses them. Without OUTPUT the file goes to standard output. `--bench` turns on
// what the benchmark runs instead: the release defaults, the features still waiting for evidence and the subsystem
// clock (the suite's whole-start test starts them together, tools/test.ps1). `--mask` prints the two mask words of the
// release defaults instead (`0xFIRST,0xSECOND`), the words `smt_inject PID DLL defaults` starts. Exit 0 when written,
// 2 for a usage error, 3 for an unknown build id, 4 when OUTPUT cannot be written.
#include "release_defaults.hpp"
#include "settings_file.hpp"
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <io.h>
#include <string>

#define SMT_STRINGIZE2(x) #x
#define SMT_STRINGIZE(x) SMT_STRINGIZE2(x)
#ifndef SMT_VERSION
#error "SMT_VERSION must be defined by the build (the VERSION file)"
#endif

int main(int argc, char** argv) {
    const bool bench=argc==4 && std::strcmp(argv[3],"--bench")==0;
    if(argc<2 || argc>4 || (argc==4 && !bench)) {
        std::fprintf(stderr,"usage: smt_settings BUILD_ID [OUTPUT [--bench]|--mask]\nWrites stellaris_mt.ini with the build's release defaults.\n");
        return 2;
    }
    const smt::BuildAdapter* build=smt::find_build_id(argv[1]);
    if(!build) { std::fprintf(stderr,"Unknown build id '%s'.\n",argv[1]); return 3; }
    const auto offered=smt::offered_features(*build);
    const auto release=smt::release_features(*build);
    if(argc==3 && std::strcmp(argv[2],"--mask")==0) {
        std::printf("0x%llx,0x%llx\n",static_cast<unsigned long long>(release.first),static_cast<unsigned long long>(release.second));
        return 0;
    }
    const auto enabled=bench?release|(offered&(smt::evidence_gated_features|smt::profile_features)):release;
    const std::string text=smt::render_settings(offered,enabled,SMT_STRINGIZE(SMT_VERSION));
    if(argc==2) _setmode(_fileno(stdout),_O_BINARY);  // the file keeps its CRLF lines
    FILE* output=argc>=3?std::fopen(argv[2],"wb"):stdout;
    if(!output) { std::fprintf(stderr,"Cannot write '%s'.\n",argv[2]); return 4; }
    const bool written=std::fwrite(text.data(),1,text.size(),output)==text.size();
    if(argc>=3 && std::fclose(output)!=0) return 4;
    return written?0:4;
}
