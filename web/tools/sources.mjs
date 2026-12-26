import {releaseVersion} from '../src/version.js'
// Run from web/. Only explicitly reviewed inputs may enter a source snapshot.
import assert from 'node:assert/strict'
import {createHash} from 'node:crypto'
import {readFileSync as read,writeFileSync as write,realpathSync,mkdirSync,lstatSync} from 'node:fs'
import {resolve} from 'node:path'
import {zipSync,unzipSync} from 'fflate'

export const sha=data=>createHash('sha256').update(data).digest('hex')
const json=path=>JSON.parse(read(path,'utf8'))
const staged='../build/release-inputs/'
const options={mtime:new Date(2000,0,1),level:6}
const paths=()=>read('tools/release-files.txt','utf8').trim().split(/\r?\n/)
const lock=()=>json('tools/release-lock.json')
const sorted=a=>Object.keys(a).sort()
export const sdkDocs=['ESP-IDF','elf_loader','FreeRTOS','lwIP','cJSON','http-parser','MbedTLS',
  'WPA','FatFs','NimBLE','Newlib','SDK-credits']
export const firmwareDocs=[...sdkDocs,'TLSF','ES8311','Changes','Installation','Paramix','GCC-Runtime']
export function safePath(name){
  assert.ok(/^[a-zA-Z0-9_@.+-]+(\/[a-zA-Z0-9_@.+-]+)*$/.test(name)&&
    !/(^|\/)(?:\.{1,2}|\.git|\.env.*|roms?|sd|backups?|saves?|node_modules|\.aws|\.codex|__pycache__)(\/|$)/i.test(name),name)
}
export function checkPrivate(name,bytes){
  const raw=Buffer.from(bytes.buffer,bytes.byteOffset,bytes.byteLength).toString('latin1')
  assert.ok(!/(?:[A-Z]:[\\/]+Users[\\/]+|\/mnt\/[a-z]\/|\/home\/(?!web_user\b|pyodide\b)[\w.-]+\/|-----BEGIN (?:OPENSSH |EC |RSA )?PRIVATE KEY-----|(?:github_pat_|gh[pousr]_)[\da-zA-Z_]{30,}|(?:password|api_key|auth_token|wifi_ssid)\s*=\s*["'][^"'\r\n]{6,}["'])/i.test(raw)&&
    !/\b(?:AKIA|ASIA)[A-Z0-9]{16}\b/.test(raw),
    'Review private path or credentials in '+name)
}
function checked(base,name){
  safePath(name)
  const path=resolve(base,name)
  assert.ok(lstatSync(path).isFile()&&realpathSync(path)===path,'Unexpected link '+name)
  return new Uint8Array(read(path))
}
function inputs(){
  const files={},pins=lock().assets
  for(const name of paths()){
    assert.ok(!Object.hasOwn(files,name),'Duplicate file '+name)
    const data=checked(name.startsWith('fonts/')?staged:'..',name)
    if(Object.hasOwn(pins,name))assert.equal(sha(data),pins[name],name)
    else{
      assert.ok(!/\.(?:bin|elf|rom|tpgame|dat|map|zip|a|o|pem|key|gz|ttf|rgb|pages|tpfw)$/i.test(name),name)
      assert.ok(data.length<2000000&&!data.includes(0),'Unexpected data '+name)
      new TextDecoder('utf8',{fatal:true}).decode(data)
      checkPrivate(name,data)
    }
    files[name]=data
  }
  for(const name of sorted(pins))assert.ok(Object.hasOwn(files,name),name)
  return files
}
function gnuInputs(){
  const files={}
  for(const [,name,hash] of read('tools/gnu/build.sh','utf8').matchAll(/^fetch ([\w.-]+) https:\/\/\S+ ([a-f0-9]{64}) /gm)){
    const data=checked(staged+'gnu',name)
    assert.equal(sha(data),hash,name)
    files[name]=data
  }
  assert.equal(sorted(files).length,6)
  return files
}
export function checkLinks(firmware){
  const meta=json(staged+'firmware.json')
  assert.equal(meta.version,firmware.version)
  const {images,sdkconfig,dependencies,version,...linked}=meta
  assert.deepEqual(linked,lock().linked,'Review linked libraries and update third-party notices')
  assert.equal(sdkconfig,sha(read('../firmware/sdkconfig')))
  assert.equal(dependencies,sha(read('../firmware/dependencies.lock')))
  assert.deepEqual(images,Object.fromEntries(Object.entries(firmware.files).map(([n,v])=>[n,v.sha256])))
  for(const name of sdkDocs){
    const path='licenses/'+name+'.txt'
    assert.equal(sha(checked(staged,path)),lock().licenses[name],'Review SDK license '+name)
    assert.equal(sha(checked('tools',path)),lock().licenses[name],'Update notice '+name)
  }
  return meta
}
function snapshot(firmware,tools){
  const meta=checkLinks(firmware)
  const project=inputs(),gnu=gnuInputs()
  const hashes=files=>Object.fromEntries(sorted(files).map(k=>[k,sha(files[k])]))
  const manifest={...meta,tools,gnu:hashes(gnu),project:hashes(project)}
  project['BUILD.json']=Buffer.from(JSON.stringify(manifest,null,2)+'\n')
  return {project,gnu}
}
const sourceDir='../build/release-sources/'
export function makeSources(firmware,tools){
  const releases={}
  mkdirSync(sourceDir,{recursive:true})
  for(const [type,content] of Object.entries(snapshot(firmware,tools))){
    const file='TamaPi3-'+releaseVersion(firmware.version)+'-'+type+'-source.zip'
    const data=zipSync(content,{...options,level:type==='gnu'?0:6})
    write(sourceDir+file,data)
    releases[type]={file,bytes:data.length,sha256:sha(data)}
  }
  return releases
}
export function verifySources(release,firmware,tools){
  const files={}
  for(const [type,expected] of Object.entries(snapshot(firmware,tools))){
    const {file,bytes,sha256}=release.sources[type]
    assert.equal(file,'TamaPi3-'+releaseVersion(release.version)+'-'+type+'-source.zip')
    const raw=files[file]=checked(sourceDir,file)
    assert.equal(raw.length,bytes)
    assert.equal(sha(raw),sha256)
    const archive=unzipSync(raw)
    assert.deepEqual(sorted(archive),sorted(expected))
    for(const name of sorted(archive))assert.equal(sha(archive[name]),sha(expected[name]),name)
  }
  return files
}
