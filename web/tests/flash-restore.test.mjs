import assert from 'node:assert/strict'
import test from 'node:test'
import {readFileSync} from 'node:fs'
import {unzipSync} from 'fflate'
import {importImage,validateImage} from '../src/flash-restore.js'
import {hash} from '../src/packages.js'

const bytes=new Uint8Array(16*1048576).fill(0xff)
bytes.set(unzipSync(readFileSync('public/release/launcher.tpfw'))['bootloader.bin'])
const mac='02:ab:cd:12:34:56',sha256=hash(bytes)
const stem='TamaPi3-flash-02abcd123456-2026-10-21T01-00-00Z'
const file=name=>new File([bytes],name)

test('restore accepts a saved flash or a checked download, including duplicate download names',async()=>{
  assert.equal(validateImage(bytes,{mac,sha256}).bytes,bytes)
  for(const suffix of ['.bin',' (1).bin']){
    const result=await importImage(file(stem+'-'+sha256+suffix),[])
    assert.equal(result.mac,mac)
    assert.equal(hash(result.bytes),sha256)
  }
  const old=file(stem+'.bin')
  await assert.rejects(importImage(old,[]),/旧备份/)
  assert.equal((await importImage(old,[{name:old.name,sha256}])).mac,mac)
})
test('reject truncated, renamed, changed, incompatible and corrupt boot images',async()=>{
  await assert.rejects(importImage(new File([bytes.slice(0,10)],stem+'.bin'),[]))
  await assert.rejects(importImage(file('firmware.bin'),[]))
  await assert.rejects(importImage(file(stem+'-'+'0'.repeat(64)+'.bin'),[]),/校验失败/)
  for(const at of [0,12,32,61]){
    const bad=bytes.slice()
    bad[at]^=1
    assert.throws(()=>validateImage(bad,{mac,sha256:hash(bad)}),/引导程序/)
  }
})
