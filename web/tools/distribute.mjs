import {releaseVersion} from '../src/version.js'
// Run after tests/browser.mjs --all against this build. No native game data
// is read or embedded here. Reports remain separate from the public site.
import {readFileSync as read,writeFileSync as write,readdirSync,statSync,mkdirSync} from 'node:fs'
import {fileURLToPath} from 'node:url'
import assert from 'node:assert/strict'
import {gunzipSync} from 'node:zlib'
import {unzipSync,zipSync} from 'fflate'
import {hash} from '../src/packages.js'
import {validateBundle} from '../src/firmware.js'
import {safePath,checkPrivate,verifySources,sha,firmwareDocs} from './sources.mjs'
import references from '../src/references.json' with {type:'json'}

process.chdir(fileURLToPath(new URL('..',import.meta.url)))
const root='dist/'
const review=process.argv.includes('--review')
const questions=json('tools/review.json')
const open=Object.values(questions).filter(row=>!row.resolution?.trim())
if(open.length&&!review&&!process.argv.includes('--check')){
  console.error('公开发布前需核对以下事项。仅在本机检查可运行 npm run check:release。\n'+open.map(x=>x.question).join('\n'))
  process.exit(1)
}
function json(path){return JSON.parse(read(path,'utf8'))}
const files={}
const release=json(root+'release/index.json')
assert.ok(release.sources?.project&&release.sources?.gnu,'Run python3 web/tools/release-inputs.py and rebuild')
const docs=[...read('index.html','utf8').matchAll(/<details data-src="([^"]+)"/g)].map(m=>m[1])
const guidePhotos=['guide/back.png','guide/front.png','guide/ports.png']
const permitted=new Set(['index.html','device.svg','mark.svg',...guidePhotos,...docs.map(n=>'release/'+n),
  ...['index.json','tools.json','launcher.tpfw','sysroot.zip','translate.zip'].map(n=>'release/'+n)])
const python=['pyodide.mjs','pyodide.asm.js','pyodide.asm.wasm','python_stdlib.zip','pyodide-lock.json']
for(const name of python)permitted.add('release/python/'+name)
const toolNames=['trace','boot','cc1','lto1','as-new','ld-new','strip-new']
for(const name of toolNames)for(const suffix of ['.mjs','.wasm.gz'])permitted.add('release/'+name+suffix)
function collect(dir){
  for(const f of readdirSync(root+dir,{withFileTypes:true}).sort((a,b)=>a.name.localeCompare(b.name))){
    const name=dir+f.name
    safePath(name)
    if(f.isDirectory()){collect(name+'/');continue}
    assert.ok(f.isFile()&&(permitted.has(name)||/^assets\/(?:index|lib|[\w-]+\.worker|esp[\w-]+)-[\w-]+\.(?:js|css)$/.test(name)),'Unexpected public file '+name)
    const data=read(root+name)
    // Pyodide contains CPython's sample Windows paths. Match those files
    // against reviewed upstream digests instead of scanning them as project text.
    if(!/\.(zip|tpfw|gz)$/.test(name)&&!name.startsWith('release/python/'))checkPrivate(name,data)
    files[name]=new Uint8Array(data.buffer,data.byteOffset,data.byteLength)
  }
}
collect('')
for(const name of permitted)assert.ok(files[name]?.length,'Missing '+name)
const pins=json('tools/release-lock.json')
for(const path of guidePhotos)assert.equal(sha(files[path]),pins.assets['web/public/'+path],path)
for(const name of python)assert.equal(sha(files['release/python/'+name]),pins.pyodide[name],name)
for(const path of docs)assert.equal(sha(files['release/'+path]),sha(read('public/release/'+path)),path)
const systemHeaders=pins.sysroot
const monoSources=new Set(['cleanroom/tamago/interface/tg.h',
  ...['clock.c','core.h','cpu.c','machine.c','serial.c','snapshot.c'].map(n=>'cleanroom/tamago/implementation/'+n)])
for(const archive of ['sysroot','translate']){
  const items=unzipSync(files['release/'+archive+'.zip'])
  if(archive==='sysroot')for(const path of monoSources)assert.ok(items[path],'Missing interpreter source '+path)
  if(archive==='sysroot')assert.deepEqual(Object.keys(items).filter(n=>n.startsWith('system/')||n==='libgcc.a').sort(),Object.keys(systemHeaders).sort())
  for(const name of Object.keys(items)){
    safePath(name)
    assert.ok(!/(?:^|\/)(?:tc_cpu\.c|page_[a-f\d]+\.c|game\.c|.*\.(?:bin|dat|elf|rom|o|pages))$/i.test(name),name)
    if(archive==='translate')assert.match(name,/^(translate|converter\/\w+)\.py$/)
    else assert.ok(monoSources.has(name)||Object.hasOwn(systemHeaders,name)||/^(include|runtime|third_party\/paramix\/core)\/[\w.-]+\.(c|h|inc)$/.test(name),name)
    const expected=systemHeaders[name]||sha(read(name==='translate.py'?'tools/translate.py':'../'+name))
    assert.equal(sha(items[name]),expected,'Source mismatch '+name)
  }
}
const tools=json(root+'release/tools.json')
for(const n of toolNames){
  const wasm=gunzipSync(files['release/'+n+'.wasm.gz'])
  checkPrivate(n,wasm)
  assert.equal(hash(wasm),tools[n],n)
}
const firmware=validateBundle(files['release/launcher.tpfw'],release.sha256)
assert.equal(firmware.version,release.version)
const payload=unzipSync(files['release/launcher.tpfw'])
const manifest=JSON.parse(new TextDecoder().decode(payload['firmware.json']))
const notice=firmwareDocs.map(n=>'===== '+n+' =====\n\n'+read(root+'release/licenses/'+n+'.txt','utf8')).join('\n\n')
assert.equal(sha(payload['THIRD-PARTY-NOTICES.txt']),sha(notice))
assert.deepEqual(Object.keys(payload).sort(),['firmware.json','tamapi3.bin','bootloader.bin','partition-table.bin','ota_data_initial.bin',
  'THIRD-PARTY-NOTICES.txt','COPYING','Unifont-OFL.txt','ShanWeiZhouHei-OFL.txt','qrcodegen-MIT.txt'].sort())
for(const [name,data] of Object.entries(payload))checkPrivate(name,data)
for(const name of ['bootloader.bin','partition-table.bin','ota_data_initial.bin','tamapi3.bin'])
  assert.equal(sha(payload[name]),sha(read('../artifacts/launcher/'+name)),name)
for(const name of ['COPYING','Unifont-OFL.txt','ShanWeiZhouHei-OFL.txt','qrcodegen-MIT.txt'])
  assert.equal(sha(payload[name]),sha(files['release/'+name]),name)
const archives=verifySources(release,manifest,tools)
console.log('Verified sources, notices, firmware and public asset list.',open.length,'open review items.')
if(process.argv.includes('--check'))process.exit(0)
const built=Math.max(...Object.keys(files).map(n=>statSync(root+n).mtimeMs))
const matches=[]
for(const [rom,expected] of Object.entries(references)){
  const id=rom.slice(0,16)
  const path='../build/experiments/web-installer/match-'+id+'.json'
  const passed=statSync(path,{throwIfNoEntry:false})
  assert.ok(passed&&passed.mtimeMs>=built,'Missing or stale verification. Run node tests/browser.mjs '+id)
  const match=json(path)
  assert.equal(match.id,id)
  assert.equal(match.sha256,expected.elf)
  assert.equal(match.bytes,expected.bytes)
  assert.equal(match.contents['rom.dat'],rom)
  assert.equal(match.contents['manifest.json'],expected.manifest)
  assert.equal(match.contents['game.app.elf'],expected.elf)
  assert.equal(Object.keys(match.contents).length,match.files)
  matches.push({name:expected.name,...match})
}
const version=releaseVersion(firmware.version)
const output=review?'../artifacts/review-'+version:'../artifacts'
const prefix=output+'/TamaPi3-web-'+version
mkdirSync(output,{recursive:true})
for(const [name,data] of Object.entries(archives))write(output+'/'+name,data)
write(output+'/TamaPi3-firmware-'+version+'.tpfw',files['release/launcher.tpfw'])
const zip=zipSync(files,{level:6,mtime:new Date(2000,0,1)})
write(prefix+'-static.zip',zip)
const sums=[...Object.entries(archives),['TamaPi3-firmware-'+version+'.tpfw',files['release/launcher.tpfw']],
  ['TamaPi3-web-'+version+'-static.zip',zip]].map(([name,bytes])=>sha(bytes)+'  '+name)
write(output+'/TamaPi3-'+version+'-SHA256SUMS.txt',sums.join('\n')+'\n')
const report={version,firmware:firmware.version,firmwareSha256:release.sha256,siteSha256:hash(zip),
  sources:release.sources,review,open,tools,matches}
write(prefix+'-verification.json',JSON.stringify(report,null,2)+'\n')
console.log(matches.length+' verified games, '+zip.length+' bytes, SHA-256 '+report.siteSha256)
