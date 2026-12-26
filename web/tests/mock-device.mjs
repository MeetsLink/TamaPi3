// Inject with Playwright's addInitScript. Only the board is simulated.
export function mockDevice(board){
  const wireless=board.bluetooth
  board=board.board||board
  const info={product:'TamaPi3',board,module_abi:1,protocol:2,flash_bytes:16777216,partition_layout:1,
    version:'0.3.30',sd_free_bytes:30000000,sd_ready:true,capabilities:['uploadz','boot-frame','experimental-rom-v1'],mac:'test'}
  const saved=window.saved={}
  const games=[]
  window.emptyCard=()=>{
    games.length=0
    for(const path of Object.keys(saved))delete saved[path]
  }
  window.requests=0
  window.installations=0
  let rx,job,started=false
  const send=s=>rx.enqueue(new TextEncoder().encode(s+'\r\n'))
  async function write(bytes){
    if(job){
      job.body.set(bytes.subarray(12),job.at)
      job.at+=bytes.length-12
      send('ACK '+job.at)
      if(job.at===job.body.length){
        let raw=job.body
        if(job.compressed){
          const stream=new Blob([raw]).stream().pipeThrough(new DecompressionStream('deflate'))
          raw=new Uint8Array(await new Response(stream).arrayBuffer())
        }
        const digest=await crypto.subtle.digest('SHA-256',raw)
        const sha=Array.from(new Uint8Array(digest),b=>b.toString(16).padStart(2,'0')).join('')
        saved[job.path]='HASH '+raw.length+' '+sha
        if(job.path.endsWith('/manifest.json')){
          const m=JSON.parse(new TextDecoder().decode(raw))
          games.push({name:m.name,identity:m.rom_sha256,module_bytes:m.files['game.app.elf'].size})
        }
        job=null
        send('UPLOAD SAVED')
      }
      return
    }
    const cmd=new TextDecoder().decode(bytes).trim()
    const [op,path,...args]=cmd.split(' ')
    if(cmd==='INFO')return send('INFO '+JSON.stringify(info))
    if(cmd==='LIST')return send('LIST '+JSON.stringify({games}))
    if(cmd==='INSTALL BEGIN'){
      if(window.failAt===window.installations+1){window.failAt=0;return send('ERROR save failed')}
      window.installations++
      started=true
      return send('INSTALL READY')
    }
    if(cmd==='INSTALL END'){started=false;return send('INSTALLED '+games.length)}
    if(op==='HASH')return send(saved[path]||'HASH MISSING')
    if(started&&(op==='UPLOAD'||op==='UPLOADZ')){
      job={path,at:0,body:new Uint8Array(+args.at(-2)),compressed:op==='UPLOADZ'}
      return send('UPLOAD READY')
    }
    throw Error('Unexpected command '+cmd)
  }
  const port={async open(){
    port.readable=new ReadableStream({start(c){rx=c}})
    port.writable=new WritableStream({write})
  },async setSignals(){},async close(){}}
  if(wireless){
    const device=new EventTarget(),ch=new EventTarget()
    ch.properties={writeWithoutResponse:true}
    const init=()=>window.attachPeer(ch,async(bytes,respond)=>{
      const replies=[]
      rx={enqueue:data=>replies.push(data)}
      await write(bytes)
      for(const reply of replies)await respond(reply)
    },182,(code,confirm)=>{window.code=code;window.approve=confirm})
    device.gatt={async connect(){init();this.connected=true;return this},
      async getPrimaryService(){return this},async getCharacteristic(){return ch},
      disconnect(){this.connected=false;device.dispatchEvent(new Event('gattserverdisconnected'))}}
    Object.defineProperty(navigator,'bluetooth',{value:{async requestDevice(){
      window.requests++
      return device
    }}})
    return
  }
  Object.defineProperty(navigator,'serial',{value:{requestPort:async()=>{window.requests++;return port},addEventListener(){}}})
}
