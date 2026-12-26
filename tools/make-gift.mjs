// Draw indexed pixel art at the menu's 2x pixel scale. No fonts, artwork,
// ROM data or browser required. Run with node tools/make-gift.mjs.
import {writeFileSync} from 'node:fs'

const grid=120, frames=120
// Ink, wrapping paper (edge, shade, print, base, highlight), ribbon
// (edge, shadow, base, light, glint), fold, underside, shadow and crease.
const themes=[
  '45253f b87251 e49b63 f4bf78 ffdf98 fff4ca 7c2847 b83050 e74958 ff7970 ffb49b df925f fff2c6 a65a52 ffcc81',
  '39264b 7764a5 9681c6 c2aaea ddc5fc fce6ff 513173 7547ad 9c58d1 c682ef ffd6ff 9571b5 f4ddfb 644578 d4b7ff',
  '402442 438184 73b9b2 a4dbcb cff5df fffbe3 7a2845 b42d53 e95365 ff8480 ffc4a8 71b6a4 fff6cf 5f6874 b7efda',
  '302946 7282b5 96addd b2d2f8 d7e9ff fffefa 313876 4453a5 5674df 76a6ff b4ddff 8cadd5 e9faff 5d5c8d cde3fd'
]
const palette=Buffer.alloc(themes.length*16*2)
themes.forEach((theme,t)=>{
  const colors=theme.split(' ')
  if(colors.length!==15)throw Error('palette')
  colors.forEach((s,i)=>{
    const n=parseInt(s,16)
    palette.writeUInt16LE(((n>>8)&0xf800)|((n>>5)&0x7e0)|((n>>3)&31),(t*16+i+1)*2)
  })
})
const canvas=new Uint8Array(grid*grid)
function pixel(x,y,color){
  x=Math.round(x)+60;y=Math.round(y)+51
  if(x>=0&&y>=0&&x<grid&&y<grid)canvas[y*grid+x]=color
}
const clamp=t=>Math.max(0,Math.min(1,t))
function ease(f,from,to){
  const u=clamp((f-from)/(to-from))
  return u*u*(3-2*u)
}

// Sample the print in paper coordinates so each check moves with the sheet.
function printAt(x,y){
  const u=Math.max(x,-x-1),v=Math.max(y,-y-1),r=Math.max(u,v)
  if(u>35||v>35||(u===35&&v===35))return 0
  if(r===35)return 1
  if(v>u&&y>=32)return y===32?2:3
  if(r===34)return (u>=v?x:y)<0?6:3
  if(u===v)return 12
  if(u===v+1)return 6
  const dx=(x+36)&7,dy=(y+36)&7
  if((dx===3||dx===4)&&(dy===3||dy===4))return 4
  return ((x+36)^(y+36))&8?5:15
}

// A square sheet, rotated 45 degrees. Its four points fold onto the
// centre of the box along x = +/-36 and y = +/-36. Bit 4 marks runs behind
// the card so the entire flat sheet can slide under a stationary game.
const rear=0x10
const sizes=Buffer.alloc(frames,128)
const half=36
function lining(x,y){
  const edge=2*half-Math.abs(x)-Math.abs(y)
  if(edge<1.4)return 1
  if(edge<3)return y>0?2:6
  if(edge<5)return y>0?3:15
  const crease=Math.min(Math.abs(Math.abs(x)-half),Math.abs(Math.abs(y)-half))
  if(crease<.72)return 4
  if(crease<1.5)return 6
  const dot=(z)=>Math.abs(z-8*Math.round(z/8))<1
  return dot(x)&&dot(y)?15:13
}

// Project a rigid triangular flap rotating about its base. As it turns
// edge-on, its patterned outer face gives way to the inside of the sheet.
function hinge(progress){
  const angle=Math.PI*(.75*progress+.25*ease(progress,0,1))
  const cos=Math.cos(angle),perspective=Math.sin(angle)/240
  const front=cos>half*perspective
  const tip=half*(1-cos)/(1-half*perspective)
  return (axis,cross,vertical)=>{
    const normal=Math.abs(axis)
    if(front ? normal>=half||normal<tip : normal<half||normal>tip)return 0
    const r=(half-normal)/(cos-normal*perspective)
    const tangent=cross*(1-r*perspective)
    if(r+Math.abs(tangent)>half)return 0
    if(!front){
      const unfolded=Math.sign(axis)*(half+r)
      const inside=vertical?lining(tangent,unfolded):lining(unfolded,tangent)
      // The shadow at the hinge recedes as the paper lies down.
      const shadow=half*(1-ease(progress,.46,.86))
      return rear|(r<shadow && inside===13?15:inside)
    }
    const edge=half-r-Math.abs(tangent)
    if(r<1.1)return 1
    if(edge<1.2)return 12
    if(edge<2.5)return 6
    const a=Math.floor(Math.sign(axis)*(half-r)),b=Math.floor(tangent)
    return vertical?printAt(b,a):printAt(a,b)
  }
}

function paper(f){
  if(f<=48){
    for(let y=-36;y<36;y++)for(let x=-36;x<36;x++)pixel(x,y,printAt(x,y))
    return
  }
  const sides=clamp((f-48)/20), ends=clamp((f-68)/20)
  const side=hinge(sides),end=hinge(ends)
  // Frame the whole diamond, hold it flat briefly, then draw it straight down.
  const zoom=1-ease(f,48,66)*2/9
  const drop=Math.round(119*ease(f,94,115))
  sizes[f]=Math.round(64*(zoom+(1-zoom)*ease(f,105,119)))*2
  if(drop>=116)return
  for(let j=0;j<grid;j++)for(let i=0;i<grid;i++){
    const x=(i+.5-60)/zoom, y=(j+.5-60-drop)/zoom
    const u=Math.abs(x),v=Math.abs(y)
    const base=u<half&&v<half
    let color=base?rear|lining(x,y):0
    if(ends===1){
      if(u+v<=2*half)color=rear|lining(x,y)
    }else{
      color=end(y,x,true)||color
      color=side(x,y,false)||color
    }
    canvas[j*grid+i]=color
  }
  // A physical edge can project to less than a pixel near the upright
  // position. Ink its silhouette in screen space, retaining its layer.
  if(ends<1)for(let i=grid;i<canvas.length-grid;i++){
    const colour=canvas[i]
    if(!colour)continue
    const layer=colour&rear
    const boundary=other=>!other||(!layer&&(other&rear))
    if(boundary(canvas[i-1])||boundary(canvas[i+1])||
       boundary(canvas[i-grid])||boundary(canvas[i+grid]))canvas[i]=layer|1
  }
}

// Hand-pixelled half of the bow, its tails and the center knot.
// 1 outline, 7/8 deepest folds, 9 base, a/b light.
const loop=[
 '...........111111...',
 '.........1199aaba1..',
 '.......119aabbbbaa1.',
 '.....119aabaa9999a1.',
 '....19aab999999999a1',
 '..119aa9999999988991',
 '.19a9999999888877891',
 '19999999888777777891',
 '19899888777888887891',
 '18888877889999998891',
 '1788778899999aa99891',
 '.17788999aaaaaaa991.',
 '..17889999999999981.',
 '...118888888888881..',
 '.....117777777711...',
 '.......11111111.....'
]
const tail=[
 '....111111.',
 '...18899991',
 '...189999a1',
 '..188999aa1',
 '..189999a1.',
 '.1889999a1.',
 '.189999a1..',
 '1889999a1..',
 '118999a1...',
 '..1199a1...',
 '....19a1...',
 '.....1a1...',
 '......11...'
]
const knot=[
 '..111111..',
 '.1abbaa91.',
 '189aa99991',
 '1899999991',
 '1899999981',
 '1789999881',
 '.17888881.',
 '..111111..'
]
function sprite(tile,x,y,flip=1,w=tile[0].length,h=tile.length){
  for(let j=0;j<h;j++){
    const row=tile[Math.floor(j*tile.length/h)]
    for(let i=0;i<w;i++){
      const c=row[Math.floor(i*row.length/w)]
      if(c!=='.')pixel(x+i*flip,y+j,parseInt(c,16))
    }
  }
}

function ribbons(f){
  // Two loose ends unthread, then the vertical band slides off the parcel.
  for(let side of [-1,1]){
    for(let vertical of [true,false]){
      const at=(vertical?26:17)+(side>0?2:0)
      const t=ease(f,at,at+19), length=vertical?69:60
      const start=Math.round(length*t)
      const curve=(vertical?9:7)*Math.sin(t*Math.PI)
      for(let r=start;r<36+start;r++){
        const offset=Math.round(curve*Math.sin((r-start)*.15+f*.22)*side)
        for(let u=-5;u<5;u++){
          const d=r-start
          if(t&&d<Math.floor((5-Math.abs(u+.5))*.65))continue
          const v=side<0?-r-1:r
          const color=(d===35&&!start)||u===-5||u===4?1:
            d===34&&!start?7:u===-4?11:u===-3?10:u===3?8:9
          pixel(vertical?u+offset:v,vertical?v:u+offset,color)
        }
      }
    }
  }
  const tug=ease(f,0,8)-ease(f,8,14), untie=ease(f,10,23)
  const lift=Math.round(4*tug+5*untie)
  for(const sign of [-1,1]){
    const pull=ease(f,9+(sign===1?2:0),23)
    const dist=Math.round(3*tug+pull*19)
    const w=Math.round(11*(1-pull)),h=Math.round(13*(1-pull))
    sprite(tail,(sign>0?13:-14)+sign*dist,2-lift+Math.round(pull*5),-sign,w,h)
    const width=Math.round(20*(1+.12*tug)*(1-pull))
    const height=Math.round(16*(1+.15*tug)*(1-pull))
    sprite(loop,sign>0?2:-3,-height+5-lift,sign,width,height)
  }
  const k=1-ease(f,16,24)
  sprite(knot,-Math.round(5*k),-Math.round(4*k)-lift,1,Math.round(10*k),Math.round(8*k))
}

// Palette, card widths, row offsets and [length, layer | colour] pairs.
// Zero skips transparent pixels. No game imagery is included.
const offsets=Buffer.alloc((grid*frames+1)*4),runs=[]
const base=palette.length+sizes.length+offsets.length
for(let f=0;f<frames;f++){
  canvas.fill(0)
  paper(f)
  if(f<48)ribbons(f)
  for(let y=0;y<grid;y++){
    offsets.writeUInt32LE(base+runs.length,(f*grid+y)*4)
    let start=0, color=canvas[y*grid]
    for(let x=1;x<grid;x++){
      const next=canvas[y*grid+x]
      if(color!==next){runs.push(x-start,color);start=x;color=next}
    }
    if(color)runs.push(grid-start,color)
  }
}
offsets.writeUInt32LE(base+runs.length,grid*frames*4)
const data=Buffer.concat([palette,sizes,offsets,Buffer.from(runs)])
writeFileSync(new URL('../firmware/main/gift.bin',import.meta.url),data)
console.log('Pixel wrapping:',frames,'frames,',data.length,'bytes')

