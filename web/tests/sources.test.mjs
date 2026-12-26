import test from 'node:test'
import assert from 'node:assert/strict'
import {readFileSync as read} from 'node:fs'
import {unzipSync} from 'fflate'
import {safePath,checkPrivate,sdkDocs,firmwareDocs} from '../tools/sources.mjs'

test('reject local paths, path traversal and secrets without logging the value',()=>{
  for(const path of ['../escape','a/../b','a\\rom','/test','sd/a','web/.env','roms/x','backups/x','x/.git/config'])
    assert.throws(()=>safePath(path))
  for(const value of ['/ho'+'me/demo/file','/m'+'nt/d/foo','C:'+'\\Users\\example','github_'+'pat_'+'f'.repeat(44),
    '-----BEGIN '+'PRIVATE KEY-----','password'+'="example text"']){
    assert.throws(()=>checkPrivate('sample',Buffer.from(value)),/private path or credentials/)
  }
  checkPrivate('runtime',Buffer.from('/home/'+'web_user/tmp'))
})
test('reviewed source list includes rebuild inputs without local games or archives',()=>{
  const names=read('tools/release-files.txt','utf8').trim().split(/\r?\n/)
  assert.equal(new Set(names).size,names.length)
  for(const n of names){
    safePath(n)
    assert.doesNotMatch(n,/^(build|manager|artifacts|roms|sd|backups|\.git)\//)
    assert.doesNotMatch(n,/\.(?:zip|tpgame|elf|rom|tpfw|dat|pyc)$/)
  }
  for(const name of ['REBUILD.md','COPYING','tools/build-launcher.py','firmware/sdkconfig','firmware/dependencies.lock',
    'web/tools/gnu/build.sh','web/tools/release-inputs.py','web/package-lock.json','web/src/lto.js',
    'cleanroom/tamago/implementation/cpu.c','runtime/tamago_session.h','converter/tamago.py','third_party/paramix/core/tc_cpu.c','tools/boot_frame.c','runtime/session.c'])
    assert.ok(names.includes(name),name)
})
test('notices cover the firmware and dual licensed pako',()=>{
  const root='public/release/'
  const page=read('index.html','utf8')
  const pako=read(root+'licenses/pako.txt','utf8')
  assert.match(pako,/Permission is hereby granted/)
  assert.match(pako,/Jean-loup Gailly and Mark Adler/)
  assert.match(pako,/This notice may not be removed or altered/)
  assert.match(page,/pyodide\/pyodide\/tree\/0\.27\.7/)
  const bundle=unzipSync(read(root+'launcher.tpfw'))
  const body=new TextDecoder().decode(bundle['THIRD-PARTY-NOTICES.txt'])
  assert.equal(new TextDecoder().decode(bundle.COPYING),read('../COPYING','utf8'))
  for(const dep of firmwareDocs){
    assert.ok(body.includes(read(root+'licenses/'+dep+'.txt','utf8')),dep)
    assert.ok(page.includes('licenses/'+dep+'.txt'),dep)
  }
  for(const dep of sdkDocs)assert.ok(firmwareDocs.includes(dep))
  assert.match(body,/Apache Mynewt NimBLE/)
  assert.match(body,/0x10000 tamapi3\.bin/)
})
