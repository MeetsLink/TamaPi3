// Run the walkthrough against the production site at a Pages-style subpath.
// Only the serial interface is simulated. Previewing must never request a port.
import assert from 'node:assert/strict'
import {mkdirSync,readFileSync,existsSync} from 'node:fs'
import {preview} from 'vite'
import {chromium} from 'playwright-core'
import {BOARD} from '../src/firmware.js'
import {mockDevice} from './mock-device.mjs'

const server=await preview({base:'/TamaPi3/',preview:{host:'127.0.0.1',port:5199}})
const url=server.resolvedUrls.local[0]
const browser=await chromium.launch({channel:'chrome',headless:true})
const out='../build/experiments/web-installer'
mkdirSync(out,{recursive:true})
try{
  const page=await browser.newPage()
  page.setDefaultTimeout(8000)
  const errors=[]
  page.on('pageerror',e=>errors.push(e.message))
  page.on('request',r=>{if(!r.url().startsWith(url)&&!r.url().startsWith('blob:'))errors.push(r.url())})
  await page.addInitScript(mockDevice,BOARD)
  await page.goto(url)
  assert.ok(await page.isVisible('#connect'))
  assert.ok(await page.isHidden('#flash-panel'))
  assert.equal(await page.locator('button.primary:visible').count(),1)
  await page.click('#panel-open')
  assert.ok(await page.isHidden('.hero'))
  assert.ok(await page.isVisible('#restore-file'))
  await page.click('#flash-panel [data-guide=changes]')
  await page.locator('#guide-changes').waitFor()
  assert.deepEqual(await page.locator('#guide-changes h2').allTextContents(),['TamaPi³ 1.0'])
  assert.doesNotMatch(await page.locator('#guide').textContent(),/\b(?:1\.0|0\.3)\.\d+/)
  await page.keyboard.press('Escape')
  await page.click('#panel-back')
  await page.goto(url+'#tutorial')
  const click=s=>page.click(s)
  const check=async()=>assert.ok(await page.evaluate(()=>{
    const pane=document.querySelector('.guide-body')
    return document.documentElement.scrollWidth<=innerWidth&&pane.scrollWidth<=pane.clientWidth
  }),'horizontal overflow')
  const step=async name=>page.locator('#walk-step').filter({hasText:'· '+name}).waitFor()
  const active=async s=>assert.ok(await page.isVisible(s+'.walk-target'),s)
  const begin=async route=>{
    if(!await page.isVisible('#guide-start'))await click('footer [data-guide=start]')
    await click('[data-begin='+route+']')
  }
  // Both gestures must point at the same physical key, never the printed rear legend.
  const checkButtonPhoto=async selector=>{
    const target=page.locator(selector)
    assert.match(await target.locator('img').getAttribute('src'),/\/guide\/front\.png$/)
    assert.equal(await target.textContent(),'')
    const center=await target.evaluate(el=>{
      const ring=getComputedStyle(el,'::after')
      return [parseFloat(ring.left)/el.clientWidth,parseFloat(ring.top)/el.clientHeight]
    })
    assert.ok(Math.abs(center[0]-.255)<.01&&Math.abs(center[1]-.505)<.01)
  }
  await page.locator('#guide-start').waitFor()
  for(const width of [1200,375,320]){
    await page.setViewportSize({width,height:820})
    if(!await page.isVisible('#guide-start'))await click('footer [data-guide=start]')
    await check()
    await click('#guide [data-guide=rescue]')
    await page.locator('#guide-rescue img').evaluateAll(images=>Promise.all(images.map(el=>el.decode())))
    assert.equal(await page.locator('#guide-rescue img').count(),3)
    await checkButtonPhoto('#guide-rescue [data-photo=boot]')
    await checkButtonPhoto('#guide-rescue [data-photo=release]')
    assert.equal(await page.locator('#guide-rescue [data-photo=usb]').textContent(),'')
    await check()
    await page.locator('#guide').screenshot({path:out+'/rescue-'+width+'.png'})
    await click('#guide-rescue [data-photo=boot]')
    await page.locator('#zoom-image img').evaluate(el=>el.decode())
    await checkButtonPhoto('#zoom-image')
    assert.match(await page.innerText('#zoom-title'),/BOOT/)
    assert.ok(await page.evaluate(()=>document.querySelector('#guide-zoom').scrollWidth<=innerWidth))
    await page.keyboard.press('Escape')
    assert.ok(await page.isVisible('#guide-rescue'))
    await click('#guide [data-guide=start]')
    for(const [route,steps] of Object.entries({new:7,games:3,update:3,saves:3})){
      await begin(route)
      for(let i=1;i<=steps;i++){
        assert.match(await page.innerText('#walk-step'),new RegExp('第 '+i+' / '+steps+' 步'))
        await check()
        for(const selector of ['header','.hero','footer','#backups','#flash-panel','#advanced','.phone-help']){
          assert.ok(await page.isHidden(selector),route+' step '+i+' should hide '+selector)
        }
        if(await page.isVisible('#walk-photo')){
          assert.equal(await page.locator('button.primary:visible').count(),1)
          assert.ok(await page.isHidden('#connect'))
        }
        if(await page.isVisible('#walk-photo')){
          await page.locator('#walk-photo img').evaluate(el=>el.decode())
          assert.equal(await page.locator('#walk-photo').textContent(),'')
          await click('#walk-photo')
          await page.locator('#zoom-image img').evaluate(el=>el.decode())
          assert.match(await page.innerText('#zoom-title'),i===1?/microSD/:/USB-C/)
          await click('#guide-zoom button')
        }
        await click('#walk-next')
      }
      assert.ok(await page.isHidden('#walk'))
      assert.equal(await page.locator('.walk-target').count(),0)
    }
    assert.equal(await page.evaluate(()=>window.requests),0)
  }
  await page.setViewportSize({width:1280,height:870})
  await begin('new')
  await click('#walk-next')
  await click('#walk-next')
  await active('#first')
  await click('#walk-help')
  await page.locator('#guide-rescue').waitFor()
  await page.keyboard.press('Escape')
  await step('首次安装')
  await click('#walk-back')
  await step('接线')
  await click('#walk-exit')
  await begin('update')
  await active('#connect')
  await click('#connect')
  await step('更新')
  await active('#connect')
  await click('#connect')
  await page.click('dialog[open] [value=cancel]')
  await page.waitForSelector('#walk-next:enabled')
  await step('更新')
  await click('#walk-exit')
  const requests=await page.evaluate(()=>window.requests)
  await begin('saves')
  await active('#reload')
  await click('#walk-next')
  await click('#walk-back')
  await click('#walk-exit')
  assert.equal(await page.evaluate(()=>window.requests),requests)
  await begin('games')
  await active('#drop')
  await page.setInputFiles('#rom',{name:'wrong.bin',buffer:Buffer.alloc(16),mimeType:'application/octet-stream'})
  await page.locator('#usb-note.bad').waitFor()
  await step('选游戏')
  await click('#walk-help')
  await page.locator('#guide-compat').waitFor()
  await click('#guide-close')
  if(process.argv.includes('--install')){
    const current=out+'/current'
    const dir=process.env.TP_NATIVE||(existsSync(current+'/197d9aa7c5f0bea2')?current:'../sd/games')
    const buffer=readFileSync(dir+'/197d9aa7c5f0bea2/rom.dat')
    await page.setInputFiles('#rom',{name:'Tama-Go.bin',buffer,mimeType:'application/octet-stream'})
    await step('安装')
    await active('#install-usb')
    await page.evaluate(()=>window.failAt=1)
    await click('#install-usb')
    await page.locator('#usb-note.bad').waitFor({timeout:180000})
    await step('安装')
    await click('#install-usb')
    await page.locator('#walk-step').filter({hasText:'游玩'}).waitFor({timeout:30000})
    assert.equal(await page.evaluate(()=>window.installations),1)
    assert.match(await page.innerText('#usb-note'),/已安装/)
  }
  await click('#walk-exit')
  assert.ok(await page.isVisible('.hero'))
  assert.ok(await page.isVisible('#connect'))
  await click('[data-view=build]')
  assert.ok(await page.isVisible('#drop'))
  assert.equal(await page.locator('#walk-controls>*').count(),0)
  assert.ok(await page.isHidden('#walk'))
  assert.deepEqual(errors,[])
  console.log('Walkthrough OK',process.argv.includes('--install')?'with install failure and retry':'preview only')
}finally{await browser.close();await server.close()}
