/* Append-once durable records inside one owner-provisioned ledger. No caller
 * supplies a filename. Locks cover the checks, payload writes and publication. */
#ifndef _WIN32
#define _GNU_SOURCE
#endif
#include "scoped_native.h"
#include "checkpoint_format.h"
#include <string.h>
#include <stdint.h>
#include <limits.h>
#define RECORD_COUNT SF_CHECKPOINT_COUNT
#define RECORD_BYTES SF_CHECKPOINT_PAYLOAD
#define RECORD_STRIDE SF_CHECKPOINT_STRIDE
#define MEMORY_BYTES SF_CHECKPOINT_MEMORY
#define MEMORY_BASE 2048u
#define DATA_BASE SF_CHECKPOINT_DATA_BASE
#define HEADER "SCOPEDFS-CHECKPOINT-V1\n"
#define HEADER_BYTES (sizeof(HEADER)-1u)
#define STORE_COUNT 64u
#define CLAIMED 0x51
#define PUBLISHED 0xa2

#ifdef _WIN32
#include <winternl.h>
typedef HANDLE ledger_fd;
#define INVALID_LEDGER INVALID_HANDLE_VALUE
static SRWLOCK stores_mutex = SRWLOCK_INIT;
static void enter(void) { AcquireSRWLockExclusive(&stores_mutex); }
static void leave(void) { ReleaseSRWLockExclusive(&stores_mutex); }
static void close_ledger(ledger_fd fd) { CloseHandle(fd); }
static int flush_file(ledger_fd fd) { return FlushFileBuffers(fd) != 0; }
static int valid_file(ledger_fd fd) {
    BY_HANDLE_FILE_INFORMATION info;
    return GetFileType(fd) == FILE_TYPE_DISK && GetFileInformationByHandle(fd,&info) &&
        !(info.dwFileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY)) &&
        info.nNumberOfLinks == 1 && info.nFileSizeHigh == 0 &&
        info.nFileSizeLow <= DATA_BASE + RECORD_COUNT * RECORD_STRIDE;
}
static ledger_fd open_ledger(sf_dir dir, int creating) {
    typedef NTSTATUS (NTAPI *create_fn)(PHANDLE, ACCESS_MASK, POBJECT_ATTRIBUTES, PIO_STATUS_BLOCK,
        PLARGE_INTEGER, ULONG, ULONG, ULONG, ULONG, PVOID, ULONG);
    create_fn open_relative = (create_fn)(void *)GetProcAddress(GetModuleHandleW(L"ntdll.dll"),"NtCreateFile");
    WCHAR leaf[] = L"checkpoints.bin";
    UNICODE_STRING name = {sizeof(leaf)-sizeof(WCHAR), sizeof(leaf), leaf};
    OBJECT_ATTRIBUTES oa;
    IO_STATUS_BLOCK io;
    HANDLE fd = INVALID_LEDGER;
    InitializeObjectAttributes(&oa,&name,OBJ_CASE_INSENSITIVE,dir,NULL);
    if (!open_relative || open_relative(&fd,FILE_READ_DATA | FILE_WRITE_DATA | FILE_READ_ATTRIBUTES | SYNCHRONIZE,
        &oa,&io,NULL,FILE_ATTRIBUTE_NORMAL,FILE_SHARE_READ | FILE_SHARE_WRITE,creating ? FILE_CREATE : FILE_OPEN,
        FILE_NON_DIRECTORY_FILE | FILE_OPEN_REPARSE_POINT | FILE_SYNCHRONOUS_IO_NONALERT,
        NULL,0) < 0) return INVALID_LEDGER;
    return fd;
}
int sf_sync_checkpoint_dir(sf_dir dir) {
    // Reopen the exact pinned directory object. No pathname is resolved.
    typedef NTSTATUS (NTAPI *create_fn)(PHANDLE,ACCESS_MASK,POBJECT_ATTRIBUTES,PIO_STATUS_BLOCK,
        PLARGE_INTEGER,ULONG,ULONG,ULONG,ULONG,PVOID,ULONG);
    create_fn open_relative = (create_fn)(void *)GetProcAddress(GetModuleHandleW(L"ntdll.dll"),"NtCreateFile");
    WCHAR empty[] = L"";
    UNICODE_STRING name = {0,sizeof(WCHAR),empty};
    OBJECT_ATTRIBUTES attributes;
    IO_STATUS_BLOCK io;
    HANDLE writable = INVALID_HANDLE_VALUE;
    InitializeObjectAttributes(&attributes,&name,OBJ_CASE_INSENSITIVE,dir,NULL);
    if (!open_relative || open_relative(&writable,GENERIC_READ|GENERIC_WRITE|SYNCHRONIZE,&attributes,&io,NULL,0,
        FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,FILE_OPEN,
        FILE_OPEN_REPARSE_POINT|FILE_DIRECTORY_FILE|FILE_SYNCHRONOUS_IO_NONALERT,NULL,0) < 0) return 0;
    BY_HANDLE_FILE_INFORMATION old_info, new_info;
    int ok = GetFileInformationByHandle(dir,&old_info) && GetFileInformationByHandle(writable,&new_info) &&
        old_info.dwVolumeSerialNumber == new_info.dwVolumeSerialNumber &&
        old_info.nFileIndexHigh == new_info.nFileIndexHigh && old_info.nFileIndexLow == new_info.nFileIndexLow &&
        (new_info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY|FILE_ATTRIBUTE_REPARSE_POINT)) == FILE_ATTRIBUTE_DIRECTORY &&
        flush_file(writable);
    CloseHandle(writable);
    return ok;
}
static int lock_file(ledger_fd fd) {
    OVERLAPPED lock = {0};
    // Reserve a byte outside the data extent so independently opened handles
    // can validate the immutable header while another process changes a record.
    lock.Offset = UINT32_MAX - 1;
    return LockFileEx(fd,LOCKFILE_EXCLUSIVE_LOCK | LOCKFILE_FAIL_IMMEDIATELY,0,1,0,&lock) != 0;
}
static void unlock_file(ledger_fd fd) {
    OVERLAPPED lock = {0};
    lock.Offset = UINT32_MAX - 1;
    UnlockFileEx(fd,0,1,0,&lock);
}
static int transfer(ledger_fd fd, uint64_t off, void *buf, uint32_t len, int writing) {
    LARGE_INTEGER pos;
    DWORD done = 0;
    pos.QuadPart = (LONGLONG)off;
    if (!SetFilePointerEx(fd,pos,NULL,FILE_BEGIN)) return -1;
    BOOL ok = writing ? WriteFile(fd,buf,len,&done,NULL) : ReadFile(fd,buf,len,&done,NULL);
    if (!ok) return (!writing && GetLastError() == ERROR_HANDLE_EOF) ? 0 : -1;
    return (int)done;
}
#else
#include <errno.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/file.h>
#include <sys/vfs.h>
#include <linux/magic.h>
#include <stdio.h>
#include <unistd.h>
#include <pthread.h>
typedef int ledger_fd;
#define INVALID_LEDGER (-1)
static pthread_mutex_t stores_mutex = PTHREAD_MUTEX_INITIALIZER;
static void enter(void) { pthread_mutex_lock(&stores_mutex); }
static void leave(void) { pthread_mutex_unlock(&stores_mutex); }
static void close_ledger(ledger_fd fd) { close(fd); }
static int flush_file(ledger_fd fd) {
    int r;
    do { r = fsync(fd); } while (r < 0 && errno == EINTR);
    return r == 0;
}
static int valid_file(ledger_fd fd) {
    struct stat st;
    return fstat(fd,&st) == 0 && S_ISREG(st.st_mode) && st.st_nlink == 1 &&
        st.st_uid == geteuid() && (st.st_mode & 077) == 0 &&
        st.st_size >= 0 && (uint64_t)st.st_size <= DATA_BASE + RECORD_COUNT * RECORD_STRIDE;
}
static ledger_fd open_ledger(sf_dir dir, int creating) {
    struct stat st;
    if (fstat(dir,&st) != 0 || st.st_uid != geteuid() || (st.st_mode & 077) != 0) return INVALID_LEDGER;
    if (creating) return openat(dir,"checkpoints.bin",O_RDWR|O_CLOEXEC|O_NOFOLLOW|O_NONBLOCK|O_NOCTTY|O_CREAT|O_EXCL,0600);
    // Inspect without opening devices or FIFOs for I/O. Upgrade the pinned
    // regular object through Linux procfs and verify identity again.
    int pinned = openat(dir,"checkpoints.bin",O_PATH|O_NOFOLLOW|O_CLOEXEC);
    if (pinned < 0) return INVALID_LEDGER;
    int fd = INVALID_LEDGER;
    struct stat before, after;
    if (valid_file(pinned) && fstat(pinned,&before) == 0) {
        int proc = open("/proc/self/fd",O_RDONLY|O_DIRECTORY|O_CLOEXEC);
        struct statfs type;
        if (proc >= 0) {
            if (fstatfs(proc,&type) == 0 && type.f_type == PROC_SUPER_MAGIC) {
                char number[32];
                snprintf(number,sizeof(number),"%d",pinned);
                fd = openat(proc,number,O_RDWR|O_CLOEXEC|O_NONBLOCK|O_NOCTTY);
                if (fd >= 0 && (fstat(fd,&after) || before.st_dev != after.st_dev || before.st_ino != after.st_ino)) {
                    close(fd);
                    fd = INVALID_LEDGER;
                }
            }
            close(proc);
        }
    }
    close(pinned);
    return fd;
}
int sf_sync_checkpoint_dir(sf_dir dir) { return flush_file(dir); }
static int lock_file(ledger_fd fd) { return flock(fd,LOCK_EX | LOCK_NB) == 0; }
static void unlock_file(ledger_fd fd) { flock(fd,LOCK_UN); }
static int transfer(ledger_fd fd, uint64_t off, void *buf, uint32_t len, int writing) {
    ssize_t n;
    do {
        n = writing ? pwrite(fd,buf,len,(off_t)off) : pread(fd,buf,len,(off_t)off);
    } while (n < 0 && errno == EINTR);
    return (int)n;
}
#endif

typedef struct {
    uint64_t id, root;
    ledger_fd fd;
    uint8_t owns_claim[RECORD_COUNT];
} ledger_store;
static ledger_store stores[STORE_COUNT];
static uint64_t next_id = 1;

static int full_io(ledger_fd fd, uint64_t off, void *buf, uint32_t len, int writing) {
    uint32_t done = 0;
    while (done < len) {
        int n = transfer(fd,off+done,(uint8_t *)buf+done,len-done,writing);
        if (n <= 0) return 0;
        done += (uint32_t)n;
    }
    return 1;
}

static uint32_t checksum(const uint8_t *p, uint32_t n) {
    uint32_t crc = UINT32_MAX;
    for (uint32_t i = 0; i < n; ++i) {
        crc ^= p[i];
        for (unsigned b = 0; b < 8; ++b) crc = (crc >> 1) ^ ((crc & 1) ? 0xedb88320u : 0);
    }
    return ~crc;
}
static void encode32(uint8_t *dst, uint32_t n) {
    for (unsigned i = 0; i < 4; ++i) dst[i] = (uint8_t)(n >> (8*i));
}
static uint32_t decode32(const uint8_t *src) {
    uint32_t n = 0;
    for (unsigned i = 0; i < 4; ++i) n |= (uint32_t)src[i] << (8*i);
    return n;
}
static int ledger_header(ledger_fd fd) {
    uint8_t magic[HEADER_BYTES], seal = 0;
    return full_io(fd,0,magic,HEADER_BYTES,0) && !memcmp(magic,HEADER,HEADER_BYTES) &&
        full_io(fd,HEADER_BYTES+RECORD_COUNT+1,&seal,1,0) && seal == 0x97;
}
static uint64_t acquire_store(uint64_t root, int creating) {
    sf_dir dir;
    if (!sf_borrow_root(root,&dir)) return 0;
    ledger_fd fd = open_ledger(dir,creating);
    int provisioned = 1;
    if (fd != INVALID_LEDGER && creating) {
        uint8_t prefix[HEADER_BYTES + RECORD_COUNT + 2u] = {0};
        memcpy(prefix,HEADER,HEADER_BYTES);
        prefix[sizeof(prefix)-1] = 0x97;
        provisioned = valid_file(fd) && full_io(fd,0,prefix,sizeof(prefix),1) && flush_file(fd) && sf_sync_checkpoint_dir(dir);
    } else if (fd != INVALID_LEDGER) { provisioned = sf_sync_checkpoint_dir(dir); }
    sf_close_dir(dir);
    if (fd == INVALID_LEDGER) return 0;
    uint64_t id = 0;
    enter();
    if (provisioned && valid_file(fd) && ledger_header(fd) && next_id) {
        for (unsigned i = 0; i < STORE_COUNT; ++i) {
            if (stores[i].id) continue;
            id = next_id++;
            stores[i].id = id;
            stores[i].root = root;
            stores[i].fd = fd;
            break;
        }
    }
    leave();
    if (!id) close_ledger(fd);
    return id;
}

uint64_t sf_checkpoint_open(uint64_t root) { return acquire_store(root,0); }
uint64_t sf_checkpoint_initialize(uint64_t root) { return acquire_store(root,1); }

void sf_checkpoint_close(uint64_t id) {
    if (!id) return;
    enter();
    for (unsigned i = 0; i < STORE_COUNT; ++i) {
        if (stores[i].id != id) continue;
        close_ledger(stores[i].fd);
        memset(&stores[i],0,sizeof(stores[i]));
        break;
    }
    leave();
}

enum operation { PROBE, RESERVE, COMMIT, READ_RECORD, READ_MEMORY, WRITE_MEMORY };
static int32_t record_op(uint64_t id, uint64_t slot, enum operation op, uint8_t *bytes, uint64_t size) {
    if (!id || slot >= RECORD_COUNT || size > RECORD_BYTES || (size && !bytes)) return -1;
    int result = -1;
    enter();
    ledger_store *s = NULL;
    for (unsigned i = 0; i < STORE_COUNT; ++i) {
        if (stores[i].id == id) { s = &stores[i]; break; }
    }
    if (!s) goto leave_store;
    sf_dir live_root;
    if (!sf_borrow_root(s->root,&live_root)) goto leave_store;
    sf_close_dir(live_root);
    if (!lock_file(s->fd)) goto leave_store;
    if (!valid_file(s->fd) || !ledger_header(s->fd)) goto unlock;
    if (op == READ_MEMORY || op == WRITE_MEMORY) {
        uint8_t active;
        if (size > MEMORY_BYTES || !full_io(s->fd,HEADER_BYTES,&active,1,0) ||
            (active && active != CLAIMED && active != PUBLISHED)) goto unlock;
        uint8_t selected = op == WRITE_MEMORY ? (active == CLAIMED ? PUBLISHED : CLAIMED) : active;
        uint64_t bank = MEMORY_BASE + (selected == PUBLISHED ? MEMORY_BYTES + 8u : 0u);
        uint8_t info[8];
        if (op == WRITE_MEMORY) {
            encode32(info,(uint32_t)size); encode32(info+4,checksum(bytes,(uint32_t)size));
            if (full_io(s->fd,bank,info,8,1) && full_io(s->fd,bank+8,bytes,(uint32_t)size,1) &&
                flush_file(s->fd) && full_io(s->fd,HEADER_BYTES,&selected,1,1) && flush_file(s->fd)) result = 1;
        } else if (!active) { result = 0; }
        else if (full_io(s->fd,bank,info,8,0)) {
            uint32_t length = decode32(info);
            if (length <= size && full_io(s->fd,bank+8,bytes,length,0) &&
                checksum(bytes,length) == decode32(info+4) && flush_file(s->fd)) result = (int32_t)length;
        }
        goto unlock;
    }
    uint64_t offset = DATA_BASE + slot * RECORD_STRIDE;
    uint64_t mirror_offset = HEADER_BYTES + 1u + slot;
    uint8_t state = 0;
    if (transfer(s->fd,offset,&state,1,0) < 0) goto unlock;
    uint8_t mirror;
    if (!full_io(s->fd,mirror_offset,&mirror,1,0) || mirror != state) goto unlock;
    if (state && state != CLAIMED && state != PUBLISHED) goto unlock;
    if (op == PROBE) {
        if (flush_file(s->fd)) result = !state ? 0 : state == CLAIMED ? 1 : 2;
    } else if (op == RESERVE && !state) {
        state = CLAIMED;
        if (full_io(s->fd,mirror_offset,&state,1,1) && full_io(s->fd,offset,&state,1,1) && flush_file(s->fd)) {
            s->owns_claim[slot] = 1;
            result = 1;
        }
    } else if (op == COMMIT && state == CLAIMED && s->owns_claim[slot]) {
        uint8_t length[8];
        encode32(length,(uint32_t)size);
        encode32(length+4,checksum(bytes,(uint32_t)size));
        if (!full_io(s->fd,offset+1,length,8,1) || !full_io(s->fd,offset+12,bytes,(uint32_t)size,1) ||
            !flush_file(s->fd)) goto unlock;
        state = PUBLISHED;
        if (full_io(s->fd,mirror_offset,&state,1,1) && full_io(s->fd,offset,&state,1,1) && flush_file(s->fd)) result = 1;
        s->owns_claim[slot] = 0;
    } else if (op == READ_RECORD && state == PUBLISHED) {
        uint8_t length[8];
        if (!full_io(s->fd,offset+1,length,8,0)) goto unlock;
        uint32_t n = decode32(length);
        if (n <= size && full_io(s->fd,offset+12,bytes,n,0) && checksum(bytes,n) == decode32(length+4) && flush_file(s->fd)) result = (int32_t)n;
    }
unlock:
    unlock_file(s->fd);
leave_store:
    leave();
    return result;
}
int32_t sf_checkpoint_state(uint64_t id,uint64_t slot) { return record_op(id,slot,PROBE,NULL,0); }
int32_t sf_checkpoint_claim(uint64_t id,uint64_t slot) { return record_op(id,slot,RESERVE,NULL,0); }
int32_t sf_checkpoint_commit(uint64_t id,uint64_t slot,const uint8_t *p,uint64_t n) { return record_op(id,slot,COMMIT,(uint8_t *)p,n); }
int32_t sf_checkpoint_read(uint64_t id,uint64_t slot,uint8_t *p,uint64_t n) { return record_op(id,slot,READ_RECORD,p,n); }
int32_t sf_checkpoint_memory_read(uint64_t id,uint8_t *p,uint64_t n) { return record_op(id,0,READ_MEMORY,p,n); }
int32_t sf_checkpoint_memory_replace(uint64_t id,const uint8_t *p,uint64_t n) { return record_op(id,0,WRITE_MEMORY,(uint8_t *)p,n); }
