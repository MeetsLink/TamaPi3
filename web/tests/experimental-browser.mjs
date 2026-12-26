// Production assets, real WASM tools, simulated serial device. No hardware access.
import assert from 'node:assert/strict'
import {readFileSync,writeFileSync,mkdirSync,existsSync} from 'node:fs'
import {preview} from 'vite'
import {chromium} from 'playwright-core'
import {unzipSync} from 'fflate'
import {BOARD} from '../src/firmware.js'
import {identify,hash} from '../src/packages.js'
import {mockDevice} from './mock-device.mjs'
const out='../build/experiments/experimental-roms/'
mkdirSync(out,{recursive:true})
const server=await preview({base:'/test/',build:{outDir:process.env.TP_WEB_DIST||'dist'},preview:{host:'127.0.0.1',port:5229}})
const browser=await chromium.launch({channel:'chrome',headless:true})
try{
  const page=await browser.newPage({acceptDownloads:true,viewport:{width:390,height:844}})
  const root=server.resolvedUrls.local[0]
  await page.addInitScript(mockDevice,BOARD)
  page.on('requestfailed',r=>console.error('failed',r.url(),r.failure()))
  page.on('pageerror',e=>console.error(e))
  page.on('console',m=>{if(m.type()==='error')console.error(m.text().slice(-240))})
  await page.route('**/*',route=>route.request().url().startsWith(root)?route.continue():route.abort())
  const inputs=process.argv.slice(2)
  for(const source of inputs.length?inputs:['../roms/fw_id2_v050_2011-01-14.bin','../roms/fw_id2_v053_2012-04-30_english.bin']){
    await page.goto(root)
    await page.click('[data-view=build]')
    const data=readFileSync(source)
    const {id,experimental}=identify(data)
    const key=id.slice(0,16)
    console.log('Installing',source,key)
    await page.setInputFiles('#rom',source)
    await page.locator('.rom-row').waitFor()
    assert.equal(await page.isVisible('#experimental-note'),!!experimental)
    assert.ok(await page.evaluate(()=>document.body.scrollWidth<=innerWidth))
    await page.locator('#build').screenshot({path:out+key+'.png'})
    await page.click('#install-usb')
    const started=Date.now()
    const timer=setInterval(async()=>console.log(key,Math.floor((Date.now()-started)/1000),await page.innerText('#usb-note').catch(()=>'')),15000)
    try{
      if(experimental){
        await page.waitForSelector('dialog[open], #install-usb:enabled',{timeout:3600000})
        assert.ok(await page.isVisible('dialog[open]'),await page.innerText('#usb-note'))
        await page.getByRole('button',{name:'安装实验版',exact:true}).click()
      }
      await page.waitForSelector('#install-usb:enabled',{timeout:3600000})
    }finally{clearInterval(timer)}
    assert.equal(await page.evaluate(()=>window.installations),1,await page.innerText('#usb-note'))
    const saved=await page.evaluate(()=>window.saved)
    await page.click('#advanced summary')
    const download=page.waitForEvent('download')
    await page.click('#sd')
    const raw=readFileSync(await (await download).path())
    const files=unzipSync(raw)
    for(const [name,bytes] of Object.entries(files))assert.equal(saved[name],'HASH '+bytes.length+' '+hash(bytes))
    const prefix='games/'+key+'/'
    const m=JSON.parse(new TextDecoder().decode(files[prefix+'manifest.json']))
    assert.equal(m.rom_sha256,id)
    if(experimental){
      assert.equal(m.format,3)
      assert.equal(m.experimental.format,1)
      assert.equal(hash(files[prefix+'boot.rgb'].subarray(100)),m.experimental.frame_sha256)
    }
    const phoneReady=page.waitForEvent('download')
    await page.click('#phone')
    const phone=readFileSync(await (await phoneReady).path())
    assert.equal(phone.subarray(0,4).toString(),'TPG1')
    assert.ok(phone.subarray(28,28+phone.readUInt32LE(4)).equals(files[prefix+'manifest.json']))
    writeFileSync(out+key+'.zip',raw)
    const native=out+prefix+'game.app.elf'
    console.log(key,'ELF',m.files['game.app.elf'].sha256,JSON.stringify(m.experimental))
    if(existsSync(native))assert.equal(hash(readFileSync(native)),m.files['game.app.elf'].sha256)
  }
}finally{await browser.close();server.httpServer.close()}
