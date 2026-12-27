#include "log.hpp"

#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>

#include <cstdarg>
#include <cstdio>

namespace viewer {
namespace {

SceUID sFile = -1;

}  // namespace

void openLog() {
    sceIoMkdir("ux0:data", 0777);
    sceIoMkdir(DataFolder, 0777);
    char path[128];
    std::snprintf(path, sizeof path, "%s/scene_viewer.log", DataFolder);
    sFile = sceIoOpen(path, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0666);
}

void log(const char* format, ...) {
    char line[1024];
    va_list args;
    va_start(args, format);
    int length = std::vsnprintf(line, sizeof line - 1, format, args);
    va_end(args);
    if (length < 0 || sFile < 0) {
        return;
    }
    if (length > int(sizeof line) - 2) {
        length = int(sizeof line) - 2;
    }
    line[length++] = '\n';
    sceIoWrite(sFile, line, SceSize(length));
    sceIoSyncByFd(sFile, 0);
}

bool check(int result, const char* what) {
    if (result < 0) {
        log("ERROR %s: 0x%08x", what, unsigned(result));
        return false;
    }
    return true;
}

}  // namespace viewer
