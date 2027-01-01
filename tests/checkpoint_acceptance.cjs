'use strict';
const assert = require('node:assert/strict');
const {spawn, spawnSync} = require('node:child_process');
const fs = require('node:fs');
const path = require('node:path');
const os = require('node:os');
const exe = path.resolve(process.argv[2]);
const dir = fs.mkdtempSync(path.join(os.tmpdir(),'scopedfs-record-'));
const file = path.join(dir,'checkpoints.bin');
const win = process.platform === 'win32';
function run(op, slot=0, data='', success=true) {
    const x = spawnSync(exe,[dir,op,String(slot),data],{encoding:'utf8'});
    assert.ifError(x.error);
    assert.equal(x.status===0,success,op+' '+slot+' status='+x.status+' '+x.stderr);
}
function race(slot) {
    return new Promise((resolve,reject) => {
        const child = spawn(exe,[dir,'write-crash',String(slot),'winner']);
        child.on('error',reject); child.on('exit',resolve);
    });
}
(async () => {
    try {
        run('state',0,'0',false);
        run('init'); run('init',0,'',false);
        run('memread'); run('mem',0,'initial'); run('mem',0,'replacement');
        run('memread',0,'replacement'); run('mem'); run('memread'); run('memlimit');
        run('state',0,'0'); run('write-crash',0,'saved'); run('state',0,'2'); run('read',0,'saved');
        run('readlimit'); run('commit',0,'altered',false); run('revoke');
        run('claim-crash',1); run('state',1,'1'); run('claim-crash',1,'',false);
        run('commit',1,'after-crash',false); run('read',1,'',false);
        run('write-crash',1024,'invalid',false);
        assert.equal((await Promise.all(Array.from({length:8},()=>race(2)))).filter(x=>x===0).length,1);
        run('read',2,'winner');
        run('two-owners',3,'only-the-winner');
        run('read',3,'only-the-winner');
        // A published payload whose length still matches must pass its checksum.
        const contents = fs.readFileSync(file);
        const byte = contents.indexOf('only-the-winner');
        assert.notEqual(byte,-1);
        const fd = fs.openSync(file,'r+');
        try { fs.writeSync(fd,Buffer.from('X'),0,1,byte); } finally { fs.closeSync(fd); }
        run('read',3,'Xnly-the-winner',false);
        const sibling = path.join(dir,'hardlink');
        fs.linkSync(file,sibling);
        run('state',0,'2',false); fs.unlinkSync(sibling);
        if (!win) {
            fs.renameSync(file,sibling); fs.symlinkSync(sibling,file);
            run('state',0,'2',false); run('init',0,'',false);
            fs.unlinkSync(file); fs.renameSync(sibling,file);
        }
        // Truncating one record cannot turn its already reserved slot into a fresh grant.
        fs.truncateSync(file,2048);
        run('state',0,'0',false); run('claim-crash',0,'',false);
        console.log('Passed durable checkpoint crash, race, revocation, bounds, links, memory, and truncation checks.');
    } finally { fs.rmSync(dir,{recursive:true,force:true}); }
})().catch(err=>{console.error(err);process.exitCode=1;});
