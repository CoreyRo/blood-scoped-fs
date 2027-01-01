#ifndef _WIN32
#define _GNU_SOURCE
#endif
#ifdef _WIN32
#define _CRT_RAND_S
#endif
#include "scoped_native.h"
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <winternl.h>
static int valid_directory(sf_dir dir) {
    BY_HANDLE_FILE_INFORMATION st;
    return GetFileType(dir) == FILE_TYPE_DISK && GetFileInformationByHandle(dir, &st)
        && (st.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
        && !(st.dwFileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DEVICE));
}
static int create_record(sf_dir dir, const char *name, const unsigned char *data, size_t len) {
    unsigned int random[4];
    for (size_t i = 0; i < 4; ++i) if (rand_s(&random[i]) != 0) return 0;
    wchar_t staging[41] = L".sf-";
    const wchar_t hex[] = L"0123456789abcdef";
    for (unsigned int i = 0; i < 32; ++i)
        staging[4+i] = hex[(random[i/8] >> (4*(i%8))) & 15];
    memcpy(staging+36, L".tmp", 5*sizeof(wchar_t));
    UNICODE_STRING leaf = {40 * sizeof(wchar_t), sizeof(staging), staging};
    OBJECT_ATTRIBUTES attr;
    InitializeObjectAttributes(&attr, &leaf, OBJ_CASE_INSENSITIVE, dir, NULL);
    typedef NTSTATUS (NTAPI *create_fn)(PHANDLE, ACCESS_MASK, POBJECT_ATTRIBUTES,
        PIO_STATUS_BLOCK, PLARGE_INTEGER, ULONG, ULONG, ULONG, ULONG, PVOID, ULONG);
    typedef NTSTATUS (NTAPI *set_fn)(HANDLE, PIO_STATUS_BLOCK, PVOID, ULONG, FILE_INFORMATION_CLASS);
    HMODULE nt = GetModuleHandleW(L"ntdll.dll");
    create_fn create = (create_fn)GetProcAddress(nt, "NtCreateFile");
    set_fn set = (set_fn)GetProcAddress(nt, "NtSetInformationFile");
    if (!create || !set) return 0;
    HANDLE file;
    IO_STATUS_BLOCK status;
    if (create(&file, FILE_WRITE_DATA | DELETE | SYNCHRONIZE, &attr, &status, NULL, FILE_ATTRIBUTE_NORMAL,
        0, FILE_CREATE, FILE_NON_DIRECTORY_FILE | FILE_OPEN_REPARSE_POINT | FILE_SYNCHRONOUS_IO_NONALERT,
        NULL, 0) < 0) return 0;
    DWORD n = 0;
    int ok = WriteFile(file, data, (DWORD)len, &n, NULL) && n == len && FlushFileBuffers(file);
    if (ok) {
        struct { BOOLEAN replace; HANDLE root; ULONG len; WCHAR path[71]; } rename = {0};
        rename.root = dir;
        rename.len = sizeof(rename.path);
        for (size_t i = 0; i < 71; ++i) rename.path[i] = (unsigned char)name[i];
        ok = set(file, &status, &rename, sizeof(rename), (FILE_INFORMATION_CLASS)10) >= 0;
    }
    if (!ok) {
        FILE_DISPOSITION_INFO disposition = { TRUE };
        SetFileInformationByHandle(file, FileDispositionInfo, &disposition, sizeof(disposition));
    }
    return CloseHandle(file) && ok;
}
#else
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <sys/stat.h>
#include <sys/random.h>
#include <unistd.h>
static int valid_directory(sf_dir dir) {
    struct stat st;
    return fstat(dir, &st) == 0 && S_ISDIR(st.st_mode) && st.st_uid == geteuid() && !(st.st_mode & 077);
}
static int create_record(sf_dir dir, const char *name, const unsigned char *data, size_t len) {
    char temp[64] = {0};
    int file = openat(dir, ".", O_TMPFILE | O_WRONLY | O_CLOEXEC, 0600);
    if (file < 0) {
        // Filesystems without unnamed inodes use a private exclusive scratch name.
        unsigned long long nonce[2];
        ssize_t n;
        do { n = getrandom(nonce, sizeof(nonce), 0); } while (n < 0 && errno == EINTR);
        if (n != sizeof(nonce)) return 0;
        snprintf(temp, sizeof(temp), ".sf-%016llx%016llx.tmp", nonce[0], nonce[1]);
        file = openat(dir, temp, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
        if (file < 0) return 0;
    }
    size_t off = 0;
    while (off < len) {
        ssize_t n = write(file, data + off, len - off);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        off += (size_t)n;
    }
    int ok = off == len && fsync(file) == 0;
    if (ok && linkat(file, "", dir, name, AT_EMPTY_PATH) < 0) {
        // Unprivileged kernels can disallow AT_EMPTY_PATH. /proc/self/fd
        // still names our live inode and the target remains descriptor-relative.
        char proc[64];
        int n = snprintf(proc, sizeof(proc), "/proc/self/fd/%d", file);
        ok = n > 0 && (size_t)n < sizeof(proc) &&
            linkat(AT_FDCWD, proc, dir, name, AT_SYMLINK_FOLLOW) == 0;
    }
    if (temp[0]) {
        struct stat owned, named;
        if (fstat(file, &owned) == 0 && fstatat(dir, temp, &named, AT_SYMLINK_NOFOLLOW) == 0 &&
            owned.st_dev == named.st_dev && owned.st_ino == named.st_ino) unlinkat(dir, temp, 0);
    }
    if (ok) ok = fsync(dir) == 0;
    return close(file) == 0 && ok;
}
#endif

int32_t sf_index_private(uint64_t token) {
    sf_dir root;
    if (!sf_borrow_root(token, &root)) return 0;
    int ok = valid_directory(root);
    sf_close_dir(root);
    return ok;
}

int32_t sf_index_publish(uint64_t token, const unsigned char *digest, size_t n,
                         uint64_t slot, const unsigned char *data, size_t len) {
    if (!digest || n != 64 || slot >= 4 || !data || !len || len > 1048576) return 0;
    char name[72];
    for (size_t i = 0; i < 64; ++i) {
        unsigned char c = digest[i];
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return 0;
        name[i] = (char)c;
    }
    name[64] = '-';
    name[65] = '0' + (char)slot;
    memcpy(name + 66, ".json", 6);
    sf_dir dir;
    if (!sf_borrow_root(token, &dir)) return 0;
    int ok = valid_directory(dir) && create_record(dir, name, data, len);
    sf_close_dir(dir);
    return ok;
}

#ifdef _WIN32
static wchar_t *canonical_path(HANDLE dir, DWORD *length) {
    DWORD flags = FILE_NAME_NORMALIZED | VOLUME_NAME_GUID;
    DWORD size = GetFinalPathNameByHandleW(dir, NULL, 0, flags);
    if (!size || size > 32768) return NULL;
    wchar_t *result = malloc((size_t)size * sizeof(wchar_t));
    if (!result) return NULL;
    DWORD count = GetFinalPathNameByHandleW(dir, result, size, flags);
    if (!count || count >= size) { free(result); return NULL; }
    while (count > 0 && result[count-1] == L'\\') --count;
    *length = count;
    return result;
}
static int disjoint_dirs(sf_dir index, sf_dir corpus) {
    DWORD a_len = 0, b_len = 0;
    wchar_t *a = canonical_path(index, &a_len), *b = canonical_path(corpus, &b_len);
    int ok = 0;
    if (a && b && a_len && b_len) {
        DWORD n = a_len < b_len ? a_len : b_len;
        int comparison = CompareStringOrdinal(a, (int)n, b, (int)n, TRUE);
        ok = comparison && (comparison != CSTR_EQUAL ||
            (a_len != b_len && (a_len < b_len ? b[n] : a[n]) != L'\\'));
    }
    free(a);
    free(b);
    return ok;
}
#else
/* Return success only after we reach the root of the mount namespace. */
static int excludes_ancestor(sf_dir child, const struct stat *ancestor) {
    int current = fcntl(child, F_DUPFD_CLOEXEC, 0);
    if (current < 0) return 0;
    int ok = 0;
    for (unsigned int depth = 0; depth < 1024; ++depth) {
        struct stat here, up;
        if (fstat(current, &here) < 0 ||
            (here.st_dev == ancestor->st_dev && here.st_ino == ancestor->st_ino)) break;
        int parent = openat(current, "..", O_PATH | O_DIRECTORY | O_CLOEXEC);
        if (parent < 0) break;
        int inspected = fstat(parent, &up) == 0;
        close(current);
        current = parent;
        if (!inspected) break;
        if (here.st_dev == up.st_dev && here.st_ino == up.st_ino) { ok = 1; break; }
    }
    close(current);
    return ok;
}
static int disjoint_dirs(sf_dir index, sf_dir corpus) {
    struct stat a, b;
    return fstat(index,&a) == 0 && fstat(corpus,&b) == 0 &&
        excludes_ancestor(index,&b) && excludes_ancestor(corpus,&a);
}
#endif

int32_t sf_index_separate(uint64_t index, uint64_t corpus) {
    sf_dir a, b;
    if (!sf_borrow_root(index,&a)) return 0;
    if (!sf_borrow_root(corpus,&b)) { sf_close_dir(a); return 0; }
    int ok = valid_directory(a) && disjoint_dirs(a,b);
    sf_close_dir(b);
    sf_close_dir(a);
    return ok;
}
