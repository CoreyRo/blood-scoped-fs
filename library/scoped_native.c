#ifndef _WIN32
#define _GNU_SOURCE
#endif
#include "scoped_native.h"
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <limits.h>

#define SF_MAX_PATH 4096
#define SF_MAX_READ 2097152
#define SF_MAX_ROOTS 128

#ifdef _WIN32
#include <winternl.h>
#define SF_BAD INVALID_HANDLE_VALUE
static SRWLOCK table_lock = SRWLOCK_INIT;
#define LOCK() AcquireSRWLockExclusive(&table_lock)
#define UNLOCK() ReleaseSRWLockExclusive(&table_lock)
void sf_close_dir(sf_dir dir) { CloseHandle(dir); }
static sf_dir duplicate_fd(sf_dir dir) {
    HANDLE dup;
    return DuplicateHandle(GetCurrentProcess(), dir, GetCurrentProcess(), &dup, 0, FALSE, DUPLICATE_SAME_ACCESS) ? dup : SF_BAD;
}
static int checked_info(HANDLE file, int directory, BY_HANDLE_FILE_INFORMATION *info) {
    if (GetFileType(file) != FILE_TYPE_DISK || !GetFileInformationByHandle(file, info)) return 0;
    if ((info->dwFileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DEVICE)) != 0) return 0;
    if (!!(info->dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != directory) return 0;
    return directory || info->nNumberOfLinks == 1;
}
static sf_dir open_anchor(const unsigned char *path, size_t len, size_t *start) {
    if (len < 3 || !((path[0] >= 'A' && path[0] <= 'Z') || (path[0] >= 'a' && path[0] <= 'z')) ||
        path[1] != ':' || (path[2] != '/' && path[2] != '\\')) return SF_BAD;
    wchar_t drive[] = L"X:\\";
    drive[0] = (wchar_t)path[0];
    *start = 3;
    UINT type = GetDriveTypeW(drive);
    if (type != DRIVE_FIXED && type != DRIVE_REMOVABLE && type != DRIVE_RAMDISK) return SF_BAD;
    HANDLE anchor = CreateFileW(drive, FILE_TRAVERSE | FILE_READ_ATTRIBUTES | SYNCHRONIZE,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING,
        FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, NULL);
    if (anchor == SF_BAD) return SF_BAD;
    BY_HANDLE_FILE_INFORMATION info;
    if (checked_info(anchor, 1, &info)) return anchor;
    CloseHandle(anchor);
    return SF_BAD;
}
static sf_dir open_child(sf_dir dir, const unsigned char *part, size_t len, int directory) {
    wchar_t name[256];
    int count = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, (const char *)part, (int)len, name, 255);
    if (count <= 0) return SF_BAD;
    UNICODE_STRING u = {(USHORT)(count * sizeof(wchar_t)), (USHORT)(count * sizeof(wchar_t)), name};
    OBJECT_ATTRIBUTES a;
    InitializeObjectAttributes(&a, &u, 0, dir, NULL);
    IO_STATUS_BLOCK status;
    HANDLE child = SF_BAD;
    typedef NTSTATUS (NTAPI *create_file_fn)(PHANDLE, ACCESS_MASK, POBJECT_ATTRIBUTES,
        PIO_STATUS_BLOCK, PLARGE_INTEGER, ULONG, ULONG, ULONG, ULONG, PVOID, ULONG);
    create_file_fn create = (create_file_fn)GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtCreateFile");
    if (!create) return SF_BAD;
    NTSTATUS result = create(&child, FILE_READ_ATTRIBUTES | SYNCHRONIZE | (directory ? FILE_TRAVERSE : FILE_READ_DATA),
        &a, &status, NULL, FILE_ATTRIBUTE_NORMAL, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        FILE_OPEN, FILE_OPEN_REPARSE_POINT | FILE_SYNCHRONOUS_IO_NONALERT | (directory ? FILE_DIRECTORY_FILE : FILE_NON_DIRECTORY_FILE),
        NULL, 0);
    if (result < 0) return SF_BAD;
    BY_HANDLE_FILE_INFORMATION info;
    if (checked_info(child, directory, &info)) return child;
    CloseHandle(child);
    return SF_BAD;
}
static int bounded_read(sf_dir fd, unsigned char *out, size_t size) {
    BY_HANDLE_FILE_INFORMATION before, after;
    if (!checked_info(fd, 0, &before) || before.nFileSizeHigh || before.nFileSizeLow > size) return -1;
    DWORD n = 0;
    if (!ReadFile(fd, out, before.nFileSizeLow, &n, NULL) || n != before.nFileSizeLow ||
        !checked_info(fd, 0, &after) || after.nFileSizeHigh || after.nFileSizeLow != n) return -1;
    return (int)n;
}
#else
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <sys/vfs.h>
#include <linux/magic.h>
#include <sys/stat.h>
#include <unistd.h>
#define SF_BAD (-1)
static pthread_mutex_t table_lock = PTHREAD_MUTEX_INITIALIZER;
#define LOCK() pthread_mutex_lock(&table_lock)
#define UNLOCK() pthread_mutex_unlock(&table_lock)
void sf_close_dir(sf_dir dir) { close(dir); }
static sf_dir duplicate_fd(sf_dir dir) { return fcntl(dir, F_DUPFD_CLOEXEC, 0); }
static sf_dir open_anchor(const unsigned char *path, size_t len, size_t *start) {
    if (!len || path[0] != '/') return SF_BAD;
    *start = 1;
    return open("/", O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC | O_RDONLY);
}
static sf_dir open_child(sf_dir dir, const unsigned char *part, size_t len, int directory) {
    char name[256];
    memcpy(name, part, len);
    name[len] = 0;
    if (directory) return openat(dir, name, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_DIRECTORY);
    /* Check the object without activating a device first. procfs reopens the
       pinned kernel object, even if its directory entry is replaced. */
    int pinned = openat(dir, name, O_PATH | O_NOFOLLOW | O_CLOEXEC);
    if (pinned < 0) return SF_BAD;
    int fd = SF_BAD;
    struct stat st, reopened;
    if (!fstat(pinned, &st) && S_ISREG(st.st_mode) && st.st_nlink == 1) {
        int proc = open("/proc/self/fd", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
        struct statfs fs;
        if (proc >= 0 && !fstatfs(proc, &fs) && fs.f_type == PROC_SUPER_MAGIC) {
            char number[32];
            snprintf(number, sizeof(number), "%d", pinned);
            fd = openat(proc, number, O_RDONLY | O_CLOEXEC | O_NONBLOCK | O_NOCTTY);
            if (fd >= 0 && (fstat(fd, &reopened) || reopened.st_dev != st.st_dev ||
                reopened.st_ino != st.st_ino || !S_ISREG(reopened.st_mode) || reopened.st_nlink != 1)) {
                close(fd);
                fd = SF_BAD;
            }
        }
        if (proc >= 0) close(proc);
    }
    close(pinned);
    return fd;
}
static int bounded_read(sf_dir fd, unsigned char *out, size_t size) {
    struct stat before, after;
    if (fstat(fd, &before) || !S_ISREG(before.st_mode) || before.st_nlink != 1 ||
        before.st_size < 0 || (uint64_t)before.st_size > size) return -1;
    size_t n = 0;
    while (n < size) {
        ssize_t k = read(fd, out + n, size - n);
        if (k < 0 && errno == EINTR) continue;
        if (k < 0) return -1;
        if (!k) break;
        n += (size_t)k;
    }
    unsigned char extra;
    ssize_t k;
    do { k = read(fd, &extra, 1); } while (k < 0 && errno == EINTR);
    if (k != 0 || fstat(fd, &after) || after.st_nlink != 1 || before.st_size != after.st_size ||
        n != (size_t)after.st_size) return -1;
    return (int)n;
}
#endif

static int component(const unsigned char *p, size_t n) {
    if (!n || n > 255 || p[n-1] == '.' || p[n-1] == ' ') return 0;
    char stem[9] = {0};
    size_t k = 0;
    while (k < n && p[k] != '.' && k < sizeof(stem)-1) {
        unsigned char c = p[k];
        stem[k++] = (char)(c >= 'A' && c <= 'Z' ? c + ('a'-'A') : c);
    }
    if (!strcmp(stem, "con") || !strcmp(stem, "prn") || !strcmp(stem, "aux") ||
        !strcmp(stem, "nul") || !strcmp(stem, "conin$") || !strcmp(stem, "conout$") ||
        (k == 4 && (!memcmp(stem, "com", 3) || !memcmp(stem, "lpt", 3)) && stem[3] >= '0' && stem[3] <= '9')) return 0;
    for (size_t i = 0; i < n; ++i)
        if (p[i] < 32 || p[i] == 127 || strchr(":/*?<>|", p[i]) || p[i] == 34 || p[i] == 92) return 0;
    return 1;
}
static int separator(unsigned char c, int is_root) {
#ifdef _WIN32
    if (is_root && c == '\\') return 1;
#else
    (void)is_root;
#endif
    return c == '/';
}
/* Consumes 'dir'. Never reopen a validated component by path. */
static sf_dir walk(sf_dir dir, const unsigned char *p, size_t n, int is_root) {
    size_t start = 0, depth = 0;
    for (size_t i = 0; i <= n; ++i) {
        if (i < n && !separator(p[i], is_root)) continue;
        if (++depth > 64 || !component(p + start, i - start)) { sf_close_dir(dir); return SF_BAD; }
        sf_dir child = open_child(dir, p + start, i - start, is_root || i < n);
        sf_close_dir(dir);
        if (child == SF_BAD) return SF_BAD;
        dir = child;
        start = i + 1;
    }
    return dir;
}

static struct { uint64_t token; sf_dir root; } slots[SF_MAX_ROOTS];
static uint64_t next_token = 1;

uint64_t sf_root_open(const unsigned char *path, size_t len) {
    if (!path || !len || len > SF_MAX_PATH) return 0;
    size_t start;
    sf_dir root = open_anchor(path, len, &start);
    if (root == SF_BAD) return 0;
    if (start < len) root = walk(root, path + start, len - start, 1);
    if (root == SF_BAD) return 0;
    uint64_t token = 0;
    LOCK();
    for (size_t i = 0; next_token && i < SF_MAX_ROOTS; ++i) {
        if (slots[i].token) continue;
        token = next_token++;
        slots[i].root = root;
        slots[i].token = token;
        break;
    }
    UNLOCK();
    if (!token) sf_close_dir(root);
    return token;
}
int sf_borrow_root(uint64_t token, sf_dir *dup) {
    if (!token || !dup) return 0;
    *dup = SF_BAD;
    LOCK();
    for (size_t i = 0; i < SF_MAX_ROOTS; ++i) {
        if (slots[i].token == token) { *dup = duplicate_fd(slots[i].root); break; }
    }
    UNLOCK();
    return *dup != SF_BAD;
}
void sf_root_close(uint64_t token) {
    if (!token) return;
    LOCK();
    for (size_t i = 0; i < SF_MAX_ROOTS; ++i) {
        if (slots[i].token == token) {
            sf_close_dir(slots[i].root);
            slots[i].token = 0;
            break;
        }
    }
    UNLOCK();
}
int32_t sf_read_exact(uint64_t token, const unsigned char *path, size_t len, unsigned char *out, size_t cap) {
    sf_dir dir;
    if (!path || !len || len > SF_MAX_PATH || !out || !cap || cap > SF_MAX_READ || !sf_borrow_root(token, &dir)) return -1;
    sf_dir file = walk(dir, path, len, 0);
    if (file == SF_BAD) return -1;
    int n = bounded_read(file, out, cap);
    sf_close_dir(file);
    return n;
}
