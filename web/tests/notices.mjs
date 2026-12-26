import {releaseVersion} from '../src/version.js'
import {preview} from 'vite'
import {chromium} from 'playwright-core'
import {existsSync,mkdirSync,readFileSync,readdirSync} from 'node:fs'
import assert from 'node:assert/strict'
import {createHash} from 'node:crypto'
import {createReadStream} from 'node:fs'
import {createServer} from 'node:http'

const server=await preview({base:'/TamaPi3/',preview:{host:'127.0.0.1',port:5193}})
const browser=await chromium.launch({channel:'chrome',headless:true})
const url=server.resolvedUrls.local[0]
const release=JSON.parse(readFileSync('dist/release/index.json'))
const version=releaseVersion(release.version)
// Stream the large GNU archive over loopback instead of copying it into CDP.
const assets=createServer((req,res)=>{
  const file=Object.values(release.sources||{}).find(f=>req.url==='/'+f.file)
  if(!file){res.writeHead(404);res.end();return}
  res.writeHead(200,{'Content-Disposition':'attachment; filename="'+file.file+'"',
    'Content-Type':'application/zip','Content-Length':file.bytes})
  createReadStream('../build/release-sources/'+file.file).pipe(res)
})
await new Promise(resolve=>assets.listen(0,'127.0.0.1',resolve))
const origin='http://127.0.0.1:'+assets.address().port+'/'
const dest='../build/experiments/web-installer'
mkdirSync(dest,{recursive:true})
try{
  const page=await browser.newPage({viewport:{width:1280,height:900}})
  page.setDefaultTimeout(12000)
  const errors=[],requests=[]
  page.on('pageerror',e=>errors.push(e.message))
  page.on('request',r=>requests.push(r.url()))
  const fits=async()=>assert.ok(await page.evaluate(()=>document.body.scrollWidth<=innerWidth))
  const notices=page.locator('#notices')
  const items=notices.locator('details')
  const search=notices.getByRole('searchbox')
  await page.goto(url)
  await page.click('[data-view="build"]')
  const rom=(process.env.TP_NATIVE||'../sd/games')+'/197d9aa7c5f0bea2/rom.dat'
  if(existsSync(rom)){
    await page.setInputFiles('#rom',rom)
    await page.locator('#chiprow').waitFor()
    await page.setInputFiles('#chips',{name:'test.bin',mimeType:'application/octet-stream',buffer:Buffer.alloc(12)})
  }
  await page.click('footer a')
  await notices.waitFor()
  assert.equal(page.url(),url+'#notices')
  assert.equal(browser.contexts()[0].pages().length,1)
  assert.equal(await notices.locator('h1').innerText(),'开源说明')
  if(release.sources){
    assert.equal(await notices.locator('#source-version').innerText(),version)
    assert.ok(!requests.some(u=>u.includes('/sources/')))
    for(const [type,meta] of Object.entries(release.sources)){
      const link=notices.locator('#source-'+type)
      const href='https://github.com/MeetsLink/TamaPi3/releases/download/v'+version+'/'+meta.file
      assert.equal(await link.getAttribute('href'),href)
      // Test actual downloads with staged release assets. Never contact GitHub during local verification.
      await page.route(href,route=>route.fulfill({status:302,headers:{location:origin+meta.file}}))
      const [download]=await Promise.all([page.waitForEvent('download',{timeout:30000}),link.click()])
      assert.equal(download.suggestedFilename(),meta.file)
      const hash=createHash('sha256')
      for await(const block of createReadStream(await download.path()))hash.update(block)
      assert.equal(hash.digest('hex'),meta.sha256)
      await download.delete()
    }
  }
  assert.equal(await page.evaluate(()=>scrollY),0)
  assert.ok(!requests.some(u=>u.includes('/licenses/')||u.endsWith('/COPYING')))
  await page.screenshot({path:dest+'/notices-desktop.png'})
  await search.fill('MIT')
  assert.ok(await notices.locator('details:visible').count()>=4)
  await search.fill('扇尾')
  assert.equal(await notices.locator('details:visible').count(),1)
  await search.fill('Zlib')
  assert.match(await notices.locator('details:visible').allTextContents().then(v=>v.join('')),/pako/)
  await search.fill('NimBLE')
  assert.equal(await notices.locator('details:visible').count(),1)
  await search.fill('无此组件')
  assert.ok(await page.isVisible('#no-notices'))
  await search.fill('')
  await page.click('#back-to-tools')
  await page.locator('#build').waitFor()
  assert.equal(page.url(),url)
  if(existsSync(rom)){
    assert.ok(await page.locator('#install-usb').isEnabled())
      assert.match(await page.innerText('#rom-list'),/rom\.dat/)
    assert.equal(await page.locator('#chips').evaluate(el=>el.files[0].name),'test.bin')
  }
  await page.goForward()
  await notices.waitFor()
  await page.goBack()
  await page.locator('#build').waitFor()
  await page.setViewportSize({width:390,height:844})
  await page.goto(url+'#notices')
  await page.reload()
  await notices.waitFor()
  await fits()
  await page.screenshot({path:dest+'/notices-mobile.png'})
  await page.route(url+'release/COPYING',route=>route.fulfill({contentType:'text/html',body:'<html>fallback</html>'}),{times:1})
  const first=items.first().locator('summary')
  await first.click()
  await items.first().getByText(/读取失败/).waitFor()
  await first.click()
  const docs=new Set()
  const count=await items.count()
  for(let i=0;i<count;i++){
    const row=items.nth(i),summary=row.locator('summary')
    const path=await row.getAttribute('data-src')
    docs.add(path)
    await summary.click()
    const pre=row.locator('pre:not([data-failed])')
    await pre.filter({hasNotText:'正在读取'}).waitFor()
    const body=await pre.textContent()
    assert.ok(body===readFileSync('dist/release/'+path,'utf8'),path)
    assert.ok(body.length>300&&!body.includes('�'),path)
    await fits()
    if(i===0)await page.screenshot({path:dest+'/notices-open.png'})
    await summary.click()
  }
  for(const path of readdirSync('dist/release/licenses'))assert.ok(docs.has('licenses/'+path),path)
  for(const path of readdirSync('dist/release').filter(n=>n.endsWith('.txt')||n==='COPYING'))assert.ok(docs.has(path),path)
  const allowed=new Set(Object.values(release.sources||{}).map(f=>'https://github.com/MeetsLink/TamaPi3/releases/download/v'+version+'/'+f.file))
  assert.ok(requests.every(u=>allowed.has(u)||u.startsWith(origin)||(u.startsWith(url)&&!u.endsWith('/notices.txt'))))
  assert.deepEqual(errors,[])
  await page.click('#back-to-tools')
  await page.locator('#flash').waitFor()
  assert.equal(page.url(),url)
  console.log('Notices OK',count,'entries,',docs.size,'verified documents')
}finally{await browser.close();server.httpServer.close();assets.close()}
