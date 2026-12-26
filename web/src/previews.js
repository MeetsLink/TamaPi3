import {hexToBytes} from '@noble/hashes/utils'
import {inflateSync} from 'fflate'
import {crc32} from './firmware.js'
import {supportsSaves} from './saves.js'

export const size=128
export const supportsPreviews=device=>device.capabilities?.includes('preview-rgb565')===true

// PREVIEW is already corrected RGB565. Legacy FRAME is raw controller GRAM,
// written as big-endian hex words, with inversion and red/blue flags.
export function rgba565(bytes,{legacy=false,inverted=false,bgr=false}={}){
  if(bytes.length!==size*size*2)throw Error('画面长度错误')
  const view=new DataView(bytes.buffer,bytes.byteOffset,bytes.length)
  const rgba=new Uint8ClampedArray(size*size*4)
  let lit=false
  for(let i=0;i<bytes.length;i+=2){
    const pixel=view.getUint16(i,!legacy)^(inverted?65535:0)
    if(pixel)lit=true
    const r=bgr?(pixel&31):(pixel>>11),g=(pixel>>5)&63,b=bgr?(pixel>>11):(pixel&31)
    rgba[2*i]=(r<<3)|(r>>2)
    rgba[2*i+1]=(g<<2)|(g>>4)
    rgba[2*i+2]=(b<<3)|(b>>2)
    rgba[2*i+3]=255
  }
  return lit?rgba:null
}

const frameBytes=size*size*2
// PREVIEWZ uses raw DEFLATE and Base64 chunks on the same text console.
// Bound both the payload and the decoded frame, including malformed streams.
async function readPacked({command,line},identity){
  const request='PREVIEWZ '+identity
  const header=await command(request,'PREVIEWZ ',12000)
  if(header===request+' none')return null
  const match=/^PREVIEWZ ([a-f0-9]{64}) (active|save) (deflate|raw) ([1-9]\d{0,4})$/.exec(header)
  if(!match||match[1]!==identity)throw Error('游戏预览标识不匹配')
  const [, ,source,format,count]=match
  const length=Number(count)
  if(length>frameBytes||(format==='raw'&&length!==frameBytes))throw Error('画面长度错误')
  const payload=new Uint8Array(length)
  for(let offset=0;offset<length;offset+=384){
    const row=await line(),expected=Math.min(384,length-offset)
    if(row.length!==4*Math.ceil(expected/3))throw Error('画面传输不完整')
    const chunk=atob(row)
    if(chunk.length!==expected)throw Error('画面传输不完整')
    for(let i=0;i<chunk.length;i++)payload[offset+i]=chunk.charCodeAt(i)
  }
  const end=await line()
  const bytes=format==='raw'?payload:inflateSync(payload,{out:new Uint8Array(frameBytes+1)})
  return checkedFrame(bytes,end,source)
}

function checkedFrame(bytes,end,source,flags){
  if(bytes.length!==frameBytes)throw Error('画面长度错误')
  const expected=flags?.legacy?'END-FRAME':'END-PREVIEW '+crc32(bytes).toString(16).padStart(8,'0')
  if(end!==expected)throw Error('画面校验失败')
  const pixels=rgba565(bytes,flags)
  return pixels?{pixels,source}:null
}

export async function readPreview({command,line},game,legacy=false,packed=false){
  if(!/^[a-f0-9]{64}$/.test(game.identity))throw Error('无效的游戏标识')
  if(packed)return readPacked({command,line},game.identity)
  let source,flags
  if(legacy){
    if(!game.active)return null
    const header=await command('FRAME','FRAME ')
    const match=/^FRAME 128 128 ([01]) ([01]) ([01])$/.exec(header)
    if(!match)throw Error('无效的屏幕参数')
    source=match[1]==='1'?'active':'buffer'
    flags={legacy:true,inverted:match[2]==='1',bgr:match[3]==='1'}
  }else{
    const request='PREVIEW '+game.identity
    const header=await command(request,'PREVIEW ',12000)
    if(header===request+' none')return null
    if(header!==request+' active'&&header!==request+' save')throw Error('游戏预览标识不匹配')
    source=header.slice(request.length+1)
  }
  const bytes=new Uint8Array(frameBytes)
  for(let y=0;y<size;y++){
    const row=await line()
    if(row.length!==size*4)throw Error('画面传输不完整')
    bytes.set(hexToBytes(row),y*size*2)
  }
  return checkedFrame(bytes,await line(),source,flags)
}

function paint(canvas,frame){
  canvas.width=canvas.height=size
  canvas.getContext('2d').putImageData(new ImageData(frame.pixels,size,size),0,0)
}

const labels={active:'最近画面',save:'最近存档',buffer:'屏幕缓存'}
function previewButton(game,frame){
  const button=document.createElement('button')
  button.type='button'
  button.className='thumb'
  button.title='放大查看'+labels[frame.source]
  button.setAttribute('aria-label','放大查看 '+game.name+' 的'+labels[frame.source])
  const canvas=document.createElement('canvas')
  paint(canvas,frame)
  button.append(canvas)
  button.onclick=()=>{
    const dialog=document.querySelector('#game-preview')
    dialog.querySelector('h2').textContent=game.name
    dialog.querySelector('small').textContent=labels[frame.source]+' · 128 × 128'
    paint(dialog.querySelector('canvas'),frame)
    dialog.showModal()
  }
  return button
}

// The cache belongs to the current connection. Keep frames, not DOM nodes,
// so a rename also updates the preview dialog and accessible names.
export function gameList(library,current,manage,{frames,refreshActive}){
  const hint=document.querySelector('#preview-note')
  hint.hidden=true
  library.replaceChildren()
  if(!current||!current.games.length){
    library.textContent=current?(current.sd_ready?'未读到游戏':'请将 SD 卡插入开发板后再连接。'):'用 USB 或蓝牙连接开发板，查看游戏画面、备份或恢复存档，也可以重新包装游戏。'
    return []
  }
  const legacy=!supportsPreviews(current)
  const packed=current.capabilities?.includes('preview-deflate-v1')
  const jobs=[]
  for(const game of current.games){
    const row=document.createElement('div')
    row.className='game-row'
    const thumb=document.createElement('div')
    const title=document.createElement('div')
    const name=document.createElement('strong'),subtitle=document.createElement('small')
    const state=document.createElement('span')
    thumb.className='thumb empty'
    thumb.setAttribute('aria-hidden','true')
    name.textContent=game.name
    state.className=game.active?'pill':'save-state'
    state.textContent=(game.active?'运行中':game.has_save?'有存档':'无存档')+(game.wrapped?' · 已包装':'')
    title.append(name,subtitle)
    row.append(thumb,title,state)
    if(supportsSaves(current)&&manage){
      row.classList.add('manageable')
      const button=document.createElement('button')
      button.className='manage-save'
      button.textContent=current.capabilities.includes('rename')?'管理':'管理存档'
      button.setAttribute('aria-label','管理存档 · '+game.name)
      button.setAttribute('aria-haspopup','dialog')
      button.onclick=()=>manage(game)
      row.append(button)
    }
    library.append(row)
    const available=game.active||(!legacy&&game.has_save)
    if(!available){
      subtitle.textContent=game.has_save?'需更新启动器':'暂无画面'
      continue
    }
    const id=game.identity
    let visible=thumb
    function draw(frame){
      const next=frame?previewButton(game,frame):thumb
      if(visible!==next)visible.replaceWith(next)
      visible=next
      subtitle.textContent=frame?labels[frame.source]:'暂无画面'
      subtitle.classList.toggle('loaded',!!frame)
    }
    if(frames.has(id))draw(frames.get(id))
    if(frames.has(id)&&!(refreshActive&&game.active))continue
    jobs.push({active:game.active,async read(io){
      if(!frames.get(id))subtitle.textContent='读取中…'
      try{
        const frame=await readPreview(io,game,legacy,packed)
        if(!row.isConnected)return
        frames.set(id,frame)
        draw(frame)
      }catch(e){
        if(!row.isConnected)return
        subtitle.classList.remove('loaded')
        subtitle.textContent='画面读取失败'
        // Only a complete response leaves the stream ready for the next game.
        if(!e.message.startsWith('ERROR ')&&e.message!=='画面校验失败')throw e
      }
    }})
  }
  const upgrade=legacy&&current.games.some(g=>!g.active&&g.has_save)
  const help=upgrade?'更新启动器，可查看其他游戏的存档画面。':''
  hint.hidden=!help
  hint.textContent=help
  return jobs.sort((a,b)=>Number(b.active)-Number(a.active))
}
