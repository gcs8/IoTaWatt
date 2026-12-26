#include <sys/wait.h>
#include <sys/mman.h>
#include <random>
bool (*reviewBad)(uint32_t) = nullptr;
int (*reviewWrite)(uint32_t, const uint8_t*) = nullptr;
namespace BadSector {
#include "accept.inc"
}
int main(int argc, char** argv){ setvbuf(stdout,nullptr,_IOLBF,0); UNITY_BEGIN(); Unity.CurrentTestName = "accept"; Unity.TestFile = "accept.inc"; if(argc > 4 && !strcmp(argv[1],"random")){ BadSector::randomMain(atoi(argv[2]),atoi(argv[3])); return 0; } BadSector::acceptMain(argc > 1 ? atoi(argv[1]) : 0,argc > 2 ? atoi(argv[2]) : 1,argc > 3 ? atoi(argv[3]) : 0); return 0; }
