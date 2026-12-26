import {releaseVersion} from '../src/version.js'
import {preview} from 'vite'
import {chromium} from 'playwright-core'
import assert from 'node:assert/strict'
import fs from 'node:fs'
import {unzipSync} from 'fflate'
import {hash,validBootCache} from '../src/packages.js'
import references from '../src/references.json' with {type:'json'}

const server=await preview({base:'/TamaPi3/',build:{outDir:process.env.TP_DIST||'dist'},preview:{host:'127.0.0.1',port:5187}})
const browser=await chromium.launch({channel:'chrome',headless:true})
const dest='../build/experiments/web-installer'
fs.mkdirSync(dest,{recursive:true})
try{
 const errors=[]
 const page=await browser.newPage({viewport:{width:1360,height:900},acceptDownloads:true})
 page.on('pageerror',e=>{errors.push(e);console.error('page',e.message)})
 page.on('console',m=>{if(m.type()==='error')console.error(m.text().slice(0,450))})
 page.on('request',r=>{
   if(!['blob:','data:'].some(p=>r.url().startsWith(p))&&(!r.url().startsWith(server.resolvedUrls.local[0])||r.method()!=='GET'))errors.push(Error('Non-static request '+r.url().slice(0,150)))
 })
 page.on('response',r=>{if(r.status()>=400)errors.push(Error(r.status()+' '+r.url()))})
 await page.goto(server.resolvedUrls.local[0],{waitUntil:'networkidle'})
 const metadata=JSON.parse(fs.readFileSync((process.env.TP_DIST||'dist')+'/release/index.json'))
 assert.equal(await page.locator('#version').innerText(),releaseVersion(metadata.version))
 await page.screenshot({path:dest+'/desktop.png',fullPage:true})
 await page.setViewportSize({width:390,height:844})
 for(const name of ['flash','manage','build']){
  await page.click('[data-view="'+name+'"]')
  assert.ok(await page.locator('#'+name).isVisible())
  assert.ok(await page.evaluate(()=>document.body.scrollWidth<=innerWidth))
  await page.screenshot({path:dest+'/phone-'+name+'.png',fullPage:true})
 }
 await page.setInputFiles('#rom',{name:'bad.bin',mimeType:'application/octet-stream',buffer:Buffer.alloc(655360)})
 await page.locator('#usb-note.bad').waitFor()
 assert.ok(await page.locator('#install-usb').isDisabled())
 assert.ok(await page.locator('#sd').isHidden()&&await page.locator('#phone').isHidden())
 assert.doesNotMatch(await page.locator('body').innerText(),/制作游戏包|编译|转换|下载.*游戏包/)
 const targets=process.argv.includes('--all')?Object.keys(references).map(id=>id.slice(0,16)):process.argv.slice(2)
 for(const id of targets){
  const dir='../sd/games/'+id+'/'
  const current=dest+'/current/'+id+'/'
  const ref=process.env.TP_NATIVE?process.env.TP_NATIVE+'/'+id+'/':fs.existsSync(current)?current:dir
  const expectedId=Object.keys(references).find(full=>full.startsWith(id))
  assert.ok(expectedId&&id.length===16,'Unknown test ROM')
  assert.equal(hash(fs.readFileSync(ref+'game.app.elf')),references[expectedId].elf,'Native fixture differs from validated baseline')
  const start=Date.now()
  if(await page.isVisible('#clear-roms'))await page.click('#clear-roms')
  await page.setInputFiles('#rom',ref+'rom.dat')
  await page.locator('#install-usb:enabled').waitFor()
  if(id.startsWith('197')){
    const f='../roms/tama_go/figures rom/'
    const figures=fs.readdirSync(f).filter(n=>/\.(bin|rom)$/i.test(n)).map(n=>f+n)
    assert.equal(figures.length,12)
    await page.setInputFiles('#chips',figures)
    assert.ok(await page.locator('#sd').isHidden())
    await page.screenshot({path:dest+'/usb-install-mobile.png',fullPage:true})
    await page.setViewportSize({width:1260,height:900})
    await page.locator('#build').screenshot({path:dest+'/usb-install-options.png'})
    await page.setViewportSize({width:390,height:844})
  }
  await page.click('#advanced summary')
  const download=page.waitForEvent('download',{timeout:0})
  await page.click('#sd')
  const status=setInterval(async()=>{
    try{console.log(id,Math.round((Date.now()-start)/1000),await page.locator('#usb-note').textContent())}catch{}
  },30000)
  try{
    await page.locator('#sd:enabled').waitFor({timeout:7200000})
  }finally{clearInterval(status)}
  assert.match(await page.locator('#usb-note').innerText(),/下载已开始/)
  assert.ok(await page.locator('#install-usb').isEnabled())
  assert.ok(await page.locator('#usb-progress').isHidden())
  assert.ok(await page.evaluate(()=>document.body.scrollWidth<=innerWidth))
  const file=await download
  const zip=unzipSync(fs.readFileSync(await file.path()))
  const keys=Object.keys(zip)
  assert.equal(keys.length,id.startsWith('197')?7:6)
  assert.ok(validBootCache(expectedId,zip['games/'+id+'/boot.rgb']))
  for(const name of keys){
    const rel=name.split('/').at(-1)
    assert.equal(name,'games/'+id+'/'+rel)
    if(rel==='boot.rgb')continue
    const expected=fs.readFileSync(ref+rel)
    assert.equal(Buffer.compare(expected,zip[name]),0,rel+' byte mismatch')
  }
  const elf=zip['games/'+id+'/game.app.elf']
  const phone=page.waitForEvent('download')
  await page.click('#phone')
  const body=fs.readFileSync(await (await phone).path())
  await page.click('#advanced summary')
  let offset=28
  for(const [i,name] of ['manifest.json','rom.dat','rom.dat.pages','game.app.elf','game.app.elf.pages','figures.dat'].entries()){
    const length=body.readUInt32LE(4+4*i)
    if(length)assert.equal(Buffer.compare(zip['games/'+id+'/'+name],body.subarray(offset,offset+length)),0)
    offset+=length
  }
  assert.equal(offset,body.length)
  const report={id,bytes:elf.length,sha256:hash(elf),files:keys.length,seconds:(Date.now()-start)/1000,
    contents:Object.fromEntries(keys.map(n=>[n.split('/').at(-1),hash(zip[n])]))}
  fs.writeFileSync(dest+'/match-'+id+'.json',JSON.stringify(report,null,2))
  console.log('MATCH',JSON.stringify(report))
 }
 assert.deepEqual(errors,[])
 console.log('UI OK')
}finally{await browser.close();server.httpServer.close()}
