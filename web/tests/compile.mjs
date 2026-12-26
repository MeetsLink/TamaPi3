import {chromium} from 'playwright-core'
import {readFileSync,writeFileSync,readdirSync} from 'node:fs'
import {createServer} from 'vite'
const srv=await createServer({server:{host:'127.0.0.1',port:5184}})
await srv.listen()
const browser=await chromium.launch({channel:'chrome',headless:true})
try{
 const page=await browser.newPage()
 page.on('console',msg=>{if(msg.type()==='error'||msg.text().startsWith('stage'))console.log(msg.text().slice(0,300))})
 await page.goto(srv.resolvedUrls.local[0]+'release/index.json')
 const front=process.env.TP_FRONTEND==="1"
 const paths=process.argv.slice(2)
 for(const path of paths.length?paths:['../roms/tamago.bin','../roms/'+readdirSync('../roms').find(n=>n.includes('v054'))]){
  const start=Date.now()
  const result=await page.evaluate(({b64,front})=>new Promise((resolve,reject)=>{
    const w=new Worker(front?'/tests/frontend.worker.js':'/src/build.worker.js',{type:'module'})
    const timer=setTimeout(()=>{w.terminate(); reject(Error('timeout'))},7200000)
    w.onerror=e=>reject(Error(e.message))
    w.onmessage=({data})=>{
      if(data.error){w.terminate();reject(Error(data.error))}
      if(data.value)console.log('stage '+data.value+' '+data.message)
      if(data.result){
        clearTimeout(timer)
        if(front){w.terminate();resolve(data.result);return}
        const {sd,phone,name}=data.result
        w.terminate()
        let s=''
        for(let i=0;i<sd.length;i+=32768)s+=String.fromCharCode(...sd.subarray(i,i+32768))
        resolve({name,len:phone.length,sd:btoa(s)})
      }
    }
    w.postMessage({root:location.origin+'/release/',rom:Uint8Array.from(atob(b64),x=>x.charCodeAt(0)),chips:[]})
  }),{front,b64:readFileSync(path).toString('base64')})
  if(front){console.log('translated',path,result.count,Object.keys(result.files).length,(Date.now()-start)/1000);writeFileSync('../build/experiments/web-installer/'+result.trace.slice(0,16)+'.json',JSON.stringify(result));continue}
  console.log(result.name,result.len,(Date.now()-start)/1000)
  writeFileSync('../build/experiments/web-installer/'+result.name+'.zip',Buffer.from(result.sd,'base64'))
 }
}finally{await browser.close();await srv.close()}
