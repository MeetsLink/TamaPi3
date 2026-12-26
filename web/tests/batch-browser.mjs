// Use the real browser build for both a monochrome and a color game.
// Only the USB or Bluetooth device is mocked. No data goes to a physical board.
import assert from 'node:assert/strict'
import {readFileSync,readdirSync,mkdirSync,existsSync} from 'node:fs'
import {preview} from 'vite'
import {chromium} from 'playwright-core'
import {unzipSync} from 'fflate'
import {hash,models,validBootCache} from '../src/packages.js'
import references from '../src/references.json' with {type:'json'}
import {BOARD} from '../src/firmware.js'
import {peerScript} from './ble-peer.mjs'
import {mockDevice} from './mock-device.mjs'

const server=await preview({base:'/TamaPi3/',preview:{host:'127.0.0.1',port:5197}})
const browser=await chromium.launch({channel:'chrome',headless:true})
const dest='../build/experiments/web-installer'
const dir='../sd/games/'
const go='197d9aa7c5f0bea2',color='e3054306795f50ce'
const path=id=>dir+id.slice(0,16)+'/rom.dat'
const figures='../roms/tama_go/figures rom/'
mkdirSync(dest,{recursive:true})
try{
  const page=await browser.newPage({viewport:{width:1280,height:940},acceptDownloads:true})
  const errors=[]
  page.on('pageerror',e=>errors.push(e.message))
  page.on('request',r=>{
    if(r.method()!=='GET'||!r.url().startsWith(server.resolvedUrls.local[0]))errors.push('non-local request')
  })
  const wireless=process.argv.includes('--bluetooth')
  if(wireless)await page.addInitScript({content:peerScript})
  await page.addInitScript(mockDevice,wireless?{board:BOARD,bluetooth:true}:BOARD)
  await page.goto(server.resolvedUrls.local[0])
  await page.click('[data-view=build]')
  async function pair(){
    await page.click('#build [data-ble]')
    await page.click('#bt-choose')
    await page.locator('#bt-compare').waitFor()
    assert.equal((await page.innerText('#bt-number')).replace(' ',''),await page.evaluate(()=>window.code))
    await page.evaluate(()=>window.approve())
    await page.locator('#connection.online:enabled').waitFor()
  }
  if(wireless)await pair()
  const rows=page.locator('.rom-row')
  assert.ok(await page.locator('#rom').evaluate(el=>el.multiple))
  await page.setInputFiles('#rom',Object.keys(models).map(path))
  await rows.nth(6).waitFor()
  assert.equal(await rows.count(),7)
  await page.click('#clear-roms')
  assert.ok(await page.isDisabled('#install-usb'))
  await page.setInputFiles('#rom',[path(go),path(color)])
  await rows.nth(1).waitFor()
  await page.setInputFiles('#chips',figures+readdirSync(figures).find(n=>/\.(bin|rom)$/i.test(n)))
  await page.evaluate(()=>{
    const input=document.createElement('input')
    input.id='drag-files'
    input.type='file'
    input.multiple=input.hidden=true
    document.body.append(input)
  })
  await page.setInputFiles('#drag-files',[path(go),path('1d6ffd9390286533'),path('d24de38bac50a981')])
  await page.evaluate(()=>{
    const transfer=new DataTransfer()
    for(const file of document.querySelector('#drag-files').files)transfer.items.add(file)
    transfer.items.add(new File(['x'],'invalid.rom'))
    document.querySelector('#drop').dispatchEvent(new DragEvent('drop',{dataTransfer:transfer}))
  })
  await rows.nth(3).waitFor()
  assert.equal(await rows.count(),4)
  assert.match(await page.innerText('#file-notice'),/invalid.rom.*重复游戏.*Tama-Go/)
  assert.equal(await page.locator('#chips').evaluate(el=>el.files.length),1)
  await page.locator('#build').screenshot({path:dest+'/batch-selection.png'})
  await rows.last().getByRole('button',{name:/移除/}).click()
  await rows.last().getByRole('button',{name:/移除/}).click()
  assert.equal(await rows.count(),2)
  await page.setViewportSize({width:390,height:844})
  assert.ok(await page.evaluate(()=>document.body.scrollWidth<=innerWidth))
  await page.locator('#build').screenshot({path:dest+'/batch-mobile.png'})
  await page.setViewportSize({width:1280,height:940})
  if(!process.argv.includes('--selection')){
    const done=()=>page.locator('#install-usb:enabled').waitFor({timeout:600000})
    await page.click('#install-usb')
    await page.waitForSelector('#cancel:visible')
    await page.click('#cancel')
    await done()
    assert.equal(await page.evaluate(()=>window.installations),0)
    await page.click('#install-usb')
    const timer=setInterval(async()=>console.log(await page.innerText('#usb-note').catch(()=>'')),30000)
    try{await done()}finally{clearInterval(timer)}
    assert.match(await page.innerText('#usb-note'),/已安装 2 款/)
    assert.deepEqual(await page.locator('.rom-status').allTextContents(),['已安装','已安装'])
    assert.deepEqual(await page.evaluate(()=>[window.requests,window.installations]),[1,2])
    const saved=await page.evaluate(()=>window.saved)
    for(const id of [go,color]){
      const current=dest+'/current/'+id+'/'
      const native=process.env.TP_NATIVE?process.env.TP_NATIVE+'/'+id+'/':existsSync(current)?current:dir+id+'/'
      const full=Object.keys(references).find(key=>key.startsWith(id))
      for(const name of ['rom.dat','game.app.elf']){
        const bytes=readFileSync(native+name)
        assert.equal(hash(bytes),name==='rom.dat'?full:references[full].elf)
        assert.equal(saved['games/'+id+'/'+name],'HASH '+bytes.length+' '+hash(bytes))
      }
    }
    assert.ok(saved['games/'+go+'/figures.dat']&&!saved['games/'+color+'/figures.dat'])
    await page.locator('#build').screenshot({path:dest+'/batch-installed.png'})
    await page.click('#install-usb')
    for(const title of [/Tama-Go/,/Plus Color/]){
      await page.waitForSelector('dialog[open]')
      assert.match(await page.innerText('dialog[open] h2'),title)
      await page.getByText('跳过这款',{exact:true}).click()
    }
    await done()
    assert.equal(await page.evaluate(()=>window.installations),2)
    await page.click('#advanced summary')
    async function archive(id){
      const ready=page.waitForEvent('download')
      await page.click(id)
      const file=await ready
      return unzipSync(readFileSync(await file.path()))
    }
    const sd=await archive('#sd'),phone=await archive('#phone')
    assert.equal(Object.keys(sd).length,13)
    for (const id of [go,color]) {
      const full=Object.keys(models).find(key=>key.startsWith(id))
      assert.ok(validBootCache(full,sd['games/'+id+'/boot.rgb']))
    }
    for(const name of Object.keys(sd))assert.equal(saved[name],'HASH '+sd[name].length+' '+hash(sd[name]))
    assert.deepEqual(Object.keys(phone),['Tama-Go.tpgame','Plus Color 中文版.tpgame'])
    for(const bytes of Object.values(phone))assert.equal(new TextDecoder().decode(bytes.subarray(0,4)),'TPG1')
    // An interrupted second install must leave the first row confirmed and skip it on retry.
    await page.evaluate(()=>{window.emptyCard();window.failAt=4})
    await page.click('#install-usb')
    await done()
    assert.deepEqual(await page.locator('.rom-status').allTextContents(),['已安装','安装失败'])
    assert.match(await page.innerText('#install-usb'),/剩余 1 款/)
    if(wireless)await pair()
    await page.click('#install-usb')
    await done()
    assert.equal(await page.evaluate(()=>window.installations),4)
    assert.deepEqual(await page.evaluate(()=>window.saved),saved)
    console.log('Two games verified, one port selection, per-game confirmation, scoped chips, both archives and retry')
  }
  await page.getByRole('button',{name:'移除 Tama-Go'}).click()
  assert.ok(await page.locator('#chiprow').isHidden())
  assert.equal(await page.locator('#chips').evaluate(el=>el.files.length),0)
  assert.deepEqual(errors,[])
  console.log('Selection, drag/drop, append, duplicate and invalid files, removal and responsive layout passed')
}finally{await browser.close();await server.close()}
