#ifndef _WIN32
#define _GNU_SOURCE
#endif
#include "scoped_native.h"
#include <stddef.h>
#include <stdio.h>
#include "checkpoint_format.h"
#include <string.h>

#define INV_SLOTS 259
#define INV_LEDGER 258
#define INV_LEDGER_MAX SF_CHECKPOINT_FILE_MAX

/* Parse only canonical decimal names. Distinct spellings cannot name the
 * same slot, even on hosts with case-insensitive directory lookups. */
static int inv_slot(const char *s) {
    if (!strcmp(s, "memory.txt")) return 0;
    if (!strcmp(s, "checkpoints.bin")) return INV_LEDGER;
    int state = !strncmp(s, "state-", 6);
    if (!state && strncmp(s, "claim-", 6)) return -1;
    const char *digit = s + 6;
    if (*digit < '0' || *digit > '9' || (*digit == '0' && digit[1] >= '0' && digit[1] <= '9')) return -1;
    unsigned n = 0;
    while (*digit >= '0' && *digit <= '9') {
        n = n * 10 + (unsigned)(*digit++ - '0');
        if (n > 128) return -1;
    }
    if (state && !strcmp(digit, ".json")) return (int)n + 1;
    return !state && !*digit && n < 128 ? (int)n + 130 : -1;
}
static int inv_size(int slot, uint64_t size) {
    if (slot == 0) return size <= 65536;
    if (slot == INV_LEDGER) return size <= INV_LEDGER_MAX;
    if (slot >= 130) return size == 8;
    return size > 0 && size <= 131072;
}

#ifdef _WIN32
#include <winternl.h>
typedef NTSTATUS (NTAPI *inv_nt_open)(PHANDLE,ACCESS_MASK,POBJECT_ATTRIBUTES,PIO_STATUS_BLOCK,
    PLARGE_INTEGER,ULONG,ULONG,ULONG,ULONG,PVOID,ULONG);

static int inv_entry(HANDLE dir, const FILE_ID_BOTH_DIR_INFO *item, unsigned char *slots) {
    const DWORD len = item->FileNameLength / sizeof(WCHAR);
    char name[32];
    if (item->FileNameLength % sizeof(WCHAR) || len == 0 || len >= sizeof(name)) return 0;
    for (DWORD i=0;i<len;i++) {
        if (!item->FileName[i] || item->FileName[i] > 127) return 0;
        name[i] = (char)item->FileName[i];
    }
    name[len] = 0;
    if (!strcmp(name,".") || !strcmp(name,"..")) return 1;
    int slot = inv_slot(name);
    if (slot < 0 || slots[slot] || item->FileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DEVICE | FILE_ATTRIBUTE_DIRECTORY)) return 0;
    UNICODE_STRING leaf = {(USHORT)item->FileNameLength, (USHORT)item->FileNameLength, (PWSTR)item->FileName};
    OBJECT_ATTRIBUTES attr;
    InitializeObjectAttributes(&attr,&leaf,0,dir,NULL);
    inv_nt_open open_rel = (inv_nt_open)(void *)GetProcAddress(GetModuleHandleW(L"ntdll.dll"),"NtCreateFile");
    HANDLE file;
    IO_STATUS_BLOCK status;
    if (!open_rel || open_rel(&file,FILE_READ_ATTRIBUTES | SYNCHRONIZE,&attr,&status,NULL,0,
        FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,FILE_OPEN,FILE_NON_DIRECTORY_FILE|FILE_OPEN_REPARSE_POINT|FILE_SYNCHRONOUS_IO_NONALERT,NULL,0)<0) return 0;
    BY_HANDLE_FILE_INFORMATION st;
    int ok = GetFileType(file)==FILE_TYPE_DISK && GetFileInformationByHandle(file,&st) &&
        !(st.dwFileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT|FILE_ATTRIBUTE_DEVICE|FILE_ATTRIBUTE_DIRECTORY)) &&
        st.nNumberOfLinks == 1 && ((((uint64_t)st.nFileIndexHigh << 32) | st.nFileIndexLow) == (uint64_t)item->FileId.QuadPart) &&
        inv_size(slot, ((uint64_t)st.nFileSizeHigh << 32) | st.nFileSizeLow);
    CloseHandle(file);
    if (ok) slots[slot]=1;
    return ok;
}
static int inv_scan(sf_dir root, unsigned char *slots) {
    inv_nt_open open_rel = (inv_nt_open)(void *)GetProcAddress(GetModuleHandleW(L"ntdll.dll"),"NtCreateFile");
    WCHAR empty[]=L"";
    UNICODE_STRING leaf={0,sizeof(WCHAR),empty};
    OBJECT_ATTRIBUTES attr;
    InitializeObjectAttributes(&attr,&leaf,0,root,NULL);
    IO_STATUS_BLOCK io;
    HANDLE dir;
    if (!open_rel || open_rel(&dir,FILE_LIST_DIRECTORY|FILE_READ_ATTRIBUTES|SYNCHRONIZE,&attr,&io,NULL,0,
        FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,FILE_OPEN,
        FILE_OPEN_REPARSE_POINT|FILE_DIRECTORY_FILE|FILE_SYNCHRONOUS_IO_NONALERT,NULL,0)<0) return 0;
    FILE_BASIC_INFO before,after;
    int ok=GetFileInformationByHandleEx(dir,FileBasicInfo,&before,sizeof(before)) &&
        (before.FileAttributes&FILE_ATTRIBUTE_DIRECTORY) && !(before.FileAttributes&(FILE_ATTRIBUTE_REPARSE_POINT|FILE_ATTRIBUTE_DEVICE));
    union { uint64_t align; unsigned char data[8192]; } page;
    FILE_INFO_BY_HANDLE_CLASS klass=FileIdBothDirectoryRestartInfo;
    while(ok) {
        if(!GetFileInformationByHandleEx(dir,klass,&page,sizeof(page))) {
            ok = GetLastError() == ERROR_NO_MORE_FILES;
            break;
        }
        klass=FileIdBothDirectoryInfo;
        size_t offset=0;
        for (;;) {
            FILE_ID_BOTH_DIR_INFO *item=(FILE_ID_BOTH_DIR_INFO *)(page.data+offset);
            size_t left=sizeof(page.data)-offset;
            if(left<offsetof(FILE_ID_BOTH_DIR_INFO,FileName) || item->FileNameLength>left - offsetof(FILE_ID_BOTH_DIR_INFO,FileName) || !inv_entry(dir,item,slots)) {ok=0;break;}
            if(!item->NextEntryOffset) break;
            if(item->NextEntryOffset >= left || item->NextEntryOffset % 8) {ok=0;break;}
            offset+=item->NextEntryOffset;
        }
    }
    ok = ok && GetFileInformationByHandleEx(dir,FileBasicInfo,&after,sizeof(after)) &&
        before.ChangeTime.QuadPart==after.ChangeTime.QuadPart;
    CloseHandle(dir);
    return ok;
}
#else
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

static int inv_scan(sf_dir root,unsigned char *slots) {
    /* dup would share the directory cursor, allowing another scan to skip names. */
    int fd=openat(root,".",O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);
    if(fd<0) return 0;
    DIR *dir=fdopendir(fd);
    if(!dir) {close(fd);return 0;}
    struct stat before,after;
    int ok=!fstat(fd,&before) && S_ISDIR(before.st_mode) && before.st_uid==geteuid() && !(before.st_mode&077);
    while(ok) {
        errno=0;
        struct dirent *ent=readdir(dir);
        if(!ent) {ok=errno==0;break;}
        if(!strcmp(ent->d_name,".")||!strcmp(ent->d_name,"..")) continue;
        int slot=inv_slot(ent->d_name);
        struct stat st;
        if(slot<0 || slots[slot] || fstatat(fd,ent->d_name,&st,AT_SYMLINK_NOFOLLOW) ||
            !S_ISREG(st.st_mode) || st.st_uid!=geteuid() || st.st_dev!=before.st_dev ||
            st.st_ino!=ent->d_ino || st.st_nlink!=1 || st.st_size<0 || !inv_size(slot,(uint64_t)st.st_size)) {ok=0;break;}
        slots[slot]=1;
    }
    ok=ok && !fstat(fd,&after) && before.st_ctim.tv_sec==after.st_ctim.tv_sec && before.st_ctim.tv_nsec==after.st_ctim.tv_nsec;
    return !closedir(dir) && ok;
}
#endif

int32_t sf_session_inventory(uint64_t token,unsigned char *dst,size_t size) {
    sf_dir root;
    unsigned char slots[INV_SLOTS]={0};
    if (!dst || size!=sizeof(slots) || !sf_borrow_root(token,&root)) return 0;
    int ok=inv_scan(root,slots);
    sf_close_dir(root);
    if(ok) memcpy(dst,slots,sizeof(slots));
    return ok;
}

/* No loose write may replace an existing object, even if a legacy process
 * wins the race after inventory. Directory durability is required too. */
static int inv_create(sf_dir root, const char *name, const char *data, size_t len) {
    int ok=1;
#ifdef _WIN32
    if(ok) {
        HANDLE dir=root;
        if(ok) {
            WCHAR wide[16];
            size_t n=strlen(name);
            for(size_t i=0;i<n;i++) wide[i]=(WCHAR)name[i];
            UNICODE_STRING leaf={(USHORT)(n*sizeof(WCHAR)),(USHORT)(n*sizeof(WCHAR)),wide};
            OBJECT_ATTRIBUTES attr;
            InitializeObjectAttributes(&attr,&leaf,OBJ_CASE_INSENSITIVE,dir,NULL);
            inv_nt_open open_rel=(inv_nt_open)(void *)GetProcAddress(GetModuleHandleW(L"ntdll.dll"),"NtCreateFile");
            HANDLE file;
            IO_STATUS_BLOCK status;
            ok=open_rel && open_rel(&file,FILE_WRITE_DATA|SYNCHRONIZE,&attr,&status,NULL,FILE_ATTRIBUTE_NORMAL,0,FILE_CREATE,
                FILE_NON_DIRECTORY_FILE|FILE_OPEN_REPARSE_POINT|FILE_SYNCHRONOUS_IO_NONALERT,NULL,0)>=0;
            if(ok) {
                DWORD bytes=0;
                ok=WriteFile(file,data,(DWORD)len,&bytes,NULL) && bytes==len && FlushFileBuffers(file);
                if(!CloseHandle(file)) ok=0;
                ok=ok && sf_sync_checkpoint_dir(dir);
            }

        }
    }
#else
    if(ok) {
        int file=openat(root,name,O_WRONLY|O_CREAT|O_EXCL|O_NOFOLLOW|O_CLOEXEC,0600);
        ok=file>=0;
        if(ok) {
            size_t written=0;
            while(written<len) {
                ssize_t n=write(file,data+written,len-written);
                if(n<0 && errno==EINTR) continue;
                if(n<=0) break;
                written+=(size_t)n;
            }
            ok=written==len && fsync(file)==0;
            if(close(file)) ok=0;
            ok=ok && fsync(root)==0;
        }
    }
#endif
    return ok;
}

int32_t sf_session_reserve_new(uint64_t token) {
    sf_dir root;
    unsigned char slots[INV_SLOTS]={0};
    if(!sf_borrow_root(token,&root)) return 0;
    int ok=inv_scan(root,slots);
    for(size_t i=0;ok && i<INV_SLOTS;i++) ok=slots[i]==0;
    if(ok) ok=inv_create(root,"memory.txt","",0);
    sf_close_dir(root);
    return ok;
}

/* The old runner knows no ledger. Winning exactly its next create-only claim
 * closes the old execution path before the new runner can publish a frontier. */
int32_t sf_session_retire(uint64_t token, uint64_t position) {
    if(position>=128) return 0;
    sf_dir root;
    if(!sf_borrow_root(token,&root)) return 0;
    unsigned char slots[INV_SLOTS]={0};
    int ok=inv_scan(root,slots) && slots[0];
    for(unsigned i=0;ok && i<=128;i++) {
        ok=(slots[1+i]!=0)==(i<=position);
        if(i<128 && ok) ok=(slots[130+i]!=0)==(i<position);
    }
    char name[16];
    snprintf(name,sizeof(name),"claim-%u",(unsigned)position);
    if(ok) ok=inv_create(root,name,"claimed\n",8);
    sf_close_dir(root);
    return ok;
}
