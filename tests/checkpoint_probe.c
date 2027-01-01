/* Native diagnostic for process-crash/racing tests. Runs only in test harness. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
uint64_t sf_root_open(const unsigned char*,size_t);
void sf_root_close(uint64_t);
uint64_t sf_checkpoint_open(uint64_t);
uint64_t sf_checkpoint_initialize(uint64_t);
void sf_checkpoint_close(uint64_t);
int32_t sf_checkpoint_state(uint64_t,uint64_t);
int32_t sf_checkpoint_claim(uint64_t,uint64_t);
int32_t sf_checkpoint_commit(uint64_t,uint64_t,const uint8_t*,uint64_t);
int32_t sf_checkpoint_read(uint64_t,uint64_t,uint8_t*,uint64_t);
int32_t sf_checkpoint_memory_read(uint64_t,uint8_t*,uint64_t);
int32_t sf_checkpoint_memory_replace(uint64_t,const uint8_t*,uint64_t);
int main(int argc, char **argv) {
    if (argc != 5) return 2;
    const char *root = argv[1], *op = argv[2], *data = argv[4];
    uint64_t slot = strtoull(argv[3],NULL,10);
    uint64_t r = sf_root_open((const unsigned char*)root,strlen(root));
    if (!r) return 3;
    uint64_t s = !strcmp(op,"init") ? sf_checkpoint_initialize(r) : sf_checkpoint_open(r);
    if (!s) return 4;
    int ok = 0;
    uint8_t buf[131072];
    if (!strcmp(op,"init")) ok=1;
    else if (!strcmp(op,"claim-crash")) { if(sf_checkpoint_claim(s,slot)==1) _Exit(0); }
    else if (!strcmp(op,"write-crash")) {
        if(sf_checkpoint_claim(s,slot)==1 && sf_checkpoint_commit(s,slot,(const uint8_t*)data,strlen(data))==1) _Exit(0);
    }
    else if (!strcmp(op,"commit")) ok=sf_checkpoint_commit(s,slot,(const uint8_t*)data,strlen(data))==1;
    else if (!strcmp(op,"two-owners")) {
        uint64_t other = sf_checkpoint_open(r);
        ok = other && sf_checkpoint_claim(s,slot) == 1 &&
            sf_checkpoint_claim(other,slot) < 0 &&
            sf_checkpoint_commit(other,slot,(const uint8_t*)data,strlen(data)) < 0 &&
            sf_checkpoint_commit(s,slot,(const uint8_t*)data,strlen(data)) == 1;
        sf_checkpoint_close(other);
    }
    else if (!strcmp(op,"state")) ok=sf_checkpoint_state(s,slot)==atoi(data);
    else if (!strcmp(op,"revoke")) { sf_root_close(r); ok=sf_checkpoint_state(s,slot)<0; r=0; }
    else if (!strcmp(op,"mem")) ok=sf_checkpoint_memory_replace(s,(const uint8_t*)data,strlen(data))==1;
    else if (!strcmp(op,"memlimit")) ok=sf_checkpoint_memory_replace(s,buf,65537)<0;
    else if (!strcmp(op,"readlimit")) ok=sf_checkpoint_read(s,slot,buf,1)<0;
    else if (!strcmp(op,"read") || !strcmp(op,"memread")) {
        int n = !strcmp(op,"read") ? sf_checkpoint_read(s,slot,buf,sizeof(buf)) : sf_checkpoint_memory_read(s,buf,65536);
        ok = n >= 0 && (size_t)n==strlen(data) && !memcmp(buf,data,(size_t)n);
    }
    sf_checkpoint_close(s);
    if (r) sf_root_close(r);
    return ok ? 0 : 5;
}
