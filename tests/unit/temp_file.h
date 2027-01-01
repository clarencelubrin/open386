// SPDX-License-Identifier: GPL-2.0-or-later
/********************************************* Temporary Files *********************************************
 * @file temp_file.h
 * @author Lubrin, Clarence, U.
 * @details Temporary files for the unit tests, on any host. A name no file has yet in the host's folder
 *          for temporary files, an all zero file of a given size that takes no disk space, and a seek
 *          that reaches every byte of such a file.
 *          The caller removes the file with remove() when the case is done.
 *
 * > Windows - the folder named by TEMP, the size is set on a file marked sparse
 * > Others  - the folder named by TMPDIR or /tmp, the size is set with ftruncate
 */
#ifndef open386_TEMP_FILE_H
#define open386_TEMP_FILE_H

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <winioctl.h>
#undef REG_NONE      // a registry constant there, a CPU register name here
#else
#include <unistd.h>
#endif
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include "types.h"

#define TEMP_PATH_MAX 260       // room for a Windows user's temporary folder and the name

/* Fill path with a name in the temporary folder that no file has yet, tag tells the test files apart */
static inline void temp_path(char path[TEMP_PATH_MAX], const char *tag) {
    static unsigned counter;
    const char *dir = getenv("TMPDIR");
    if(!dir || !dir[0]) dir = getenv("TEMP");
    if(!dir || !dir[0]) dir = getenv("TMP");
    if(!dir || !dir[0]) dir = "/tmp";

    // The time separates one run from the next, the counter one file from the next
    // A name that is taken is skipped, a run that crashed may have left its files behind
    for(;;) {
        snprintf(path, TEMP_PATH_MAX, "%s/open386_%s_%lx_%u", dir, tag, (unsigned long) time(NULL), counter++);
        FILE *f = fopen(path, "rb");
        if(!f) return;
        fclose(f);
    }
}
/* Make an all zero file of bytes bytes under a new name. False with an empty path when the host refuses */
static inline bool temp_sized(char path[TEMP_PATH_MAX], const char *tag, u64 bytes) {
    bool ok = false;
    temp_path(path, tag);
#ifdef _WIN32
    // Marked sparse before it grows, otherwise the whole size is taken from the disk
    HANDLE h = CreateFileA(path, GENERIC_WRITE, 0, NULL, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, NULL);
    if(h != INVALID_HANDLE_VALUE) {
        DWORD returned = 0;
        LARGE_INTEGER size;
        size.QuadPart = (LONGLONG) bytes;
        DeviceIoControl(h, FSCTL_SET_SPARSE, NULL, 0, NULL, 0, &returned, NULL);
        ok = SetFilePointerEx(h, size, NULL, FILE_BEGIN) && SetEndOfFile(h);
        CloseHandle(h);
    }
#else
    FILE *f = fopen(path, "wb");
    if(f) {
        ok = ftruncate(fileno(f), (off_t) bytes) == 0;
        fclose(f);
    }
#endif
    if(!ok) {
        remove(path);
        path[0] = '\0';
    }
    return ok;
}
/* Move to a byte offset that may lie past 2 GiB, where the long that fseek takes is too small on some hosts */
static inline bool temp_seek(FILE *f, u64 offset) {
#ifdef _WIN32
    return _fseeki64(f, (__int64) offset, SEEK_SET) == 0;
#else
    return fseeko(f, (off_t) offset, SEEK_SET) == 0;
#endif
}

#endif  // open386_TEMP_FILE_H
