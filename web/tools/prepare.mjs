// Build-time only. Everything written here is served as static files.
import {readFileSync as read, writeFileSync as write, mkdirSync, copyFileSync, existsSync} from 'node:fs'
import {createHash} from 'node:crypto'
import {gzipSync} from 'node:zlib'
import {zipSync} from 'fflate'
import {fileURLToPath} from 'node:url'
import {join} from 'node:path'
import {makeSources,sdkDocs,firmwareDocs} from './sources.mjs'
process.chdir(fileURLToPath(new URL('..',import.meta.url)))
const hash=data=>createHash('sha256').update(data).digest('hex')
const dest='public/release/'
mkdirSync(dest+'python',{recursive:true})
const folder=process.env.TAMAPI_WASM || '../build/wasm'
const stableZip=files=>zipSync(files,{mtime:new Date(2000,0,1)})
const tools=process.argv.includes('--trace-only')?['trace','boot']:['trace','boot','cc1','lto1','as-new','ld-new','strip-new']
const digests={}
for(const name of tools){
  const raw=read(join(folder,name+'.wasm'))
  digests[name]=hash(raw)
  write(dest+name+'.wasm.gz',gzipSync(raw,{level:9}))
  copyFileSync(join(folder,name+'.mjs'),dest+name+'.mjs')
}
write(dest+'tools.json',JSON.stringify(digests))
for(const name of ['pyodide.mjs','pyodide.asm.js','pyodide.asm.wasm','python_stdlib.zip','pyodide-lock.json'])
  copyFileSync('node_modules/pyodide/'+name,dest+'python/'+name)

const code={'translate.py':read('tools/translate.py')}
for(const name of ['__init__','generate','isa','color_models','menu','plus_color','profiles','scan','translation','tamago'])
  code['converter/'+name+'.py']=read('../converter/'+name+'.py')
write(dest+'translate.zip',stableZip(code))

if(!process.argv.includes('--trace-only'))copyFileSync(join(folder,'sysroot.zip'),dest+'sysroot.zip')
copyFileSync('../COPYING',dest+'COPYING')
mkdirSync(dest+'licenses',{recursive:true})
// Upstream LICENSE files from pyodide/pyodide tag 0.27.7 and python/cpython tag v3.12.7.
for(const name of ['Pyodide','CPython','TLSF','WASM-runtime','Flasher-stub','Changes','Installation',...sdkDocs])
  copyFileSync('tools/licenses/'+name+'.txt',dest+'licenses/'+name+'.txt')
const py=JSON.parse(read('node_modules/pyodide/pyodide-lock.json')).info
if(py.version!=='0.27.7'||py.python!=='3.12.7')throw Error('Review Python notices before upgrading')
copyFileSync('../third_party/es8311/LICENSE',dest+'licenses/ES8311.txt')
for(const dep of ['fflate','@noble/hashes','lucide','esptool-js','atob-lite'])
  copyFileSync('node_modules/'+dep+'/LICENSE'+(dep==='atob-lite'?'.md':''),dest+'licenses/'+dep.replace('/','-')+'.txt')
const pako='node_modules/pako/'
const zlib=read(pako+'lib/zlib/inflate.js','utf8').match(/^\/\/ \(C\) 1995-2013[\s\S]*?from any source distribution\./m)
if(!zlib||JSON.parse(read(pako+'package.json')).license!=='(MIT AND Zlib)')throw Error('Review pako notices')
write(dest+'licenses/pako.txt',read(pako+'LICENSE','utf8')+'\n\nZlib · pako/lib/zlib/inflate.js\n\n'+zlib[0].replace(/^\/\/ ?/gm,'')+'\n')
if (!process.argv.includes('--trace-only')){
  for(const name of ['GCC-Runtime','LGPL-3.0','Emscripten','Emscripten-Authors'])
    copyFileSync(join(folder,'licenses',name+'.txt'),dest+'licenses/'+name+'.txt')
}
copyFileSync('../third_party/paramix/core/LICENSE-tamaemu',dest+'licenses/Paramix.txt')
const app=read('../artifacts/launcher/tamapi3.bin')
const version=app.subarray(48,80).toString().split('\0')[0]
if(!/^\d+\.\d+\.\d+$/.test(version))throw Error('Invalid launcher version')
const fw={format:1,product:'TamaPi3',target:'esp32s3',board:'waveshare-esp32-s3-touch-lcd-1.54',version,
  flash_bytes:16777216,module_abi:1,partition_layout:1,files:{}}
const bundle={}
for(const [name,offset] of Object.entries({'bootloader.bin':0,'partition-table.bin':32768,'ota_data_initial.bin':57344,'tamapi3.bin':65536})){
  const raw=read('../artifacts/launcher/'+name)
  fw.files[name]={offset,bytes:raw.length,sha256:hash(raw)}
  bundle[name]=raw
}
bundle['firmware.json']=Buffer.from(JSON.stringify(fw))
for(const [path,name] of [['menu-font/Unifont-OFL.txt','Unifont-OFL.txt'],['menu-font/ShanWeiZhouHei-OFL.txt','ShanWeiZhouHei-OFL.txt'],['qrcodegen/LICENSE','qrcodegen-MIT.txt']]){
  bundle[name]=read('../third_party/'+path)
  write(dest+name,bundle[name])
}
bundle['COPYING']=read('../COPYING')
bundle['THIRD-PARTY-NOTICES.txt']=Buffer.from(firmwareDocs.map(name=>
  '===== '+name+' =====\n\n'+read(dest+'licenses/'+name+'.txt','utf8')).join('\n\n'))
const packed=stableZip(bundle)
write(dest+'launcher.tpfw',packed)
const sources=!process.argv.includes('--trace-only')&&existsSync('../build/release-inputs/firmware.json')
  ?makeSources(fw,digests):undefined
write(dest+'index.json',JSON.stringify({version,sha256:hash(packed),bytes:packed.length,sources}))
console.log(version,packed.length,'bytes')
