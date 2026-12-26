import {discover,translate} from './aot.js'
onmessage=async({data:{root,rom,model,digests}})=>{
  try{
    const trace=await discover(root,rom,model,digests.trace)
    postMessage({stage:model.profile==='tama-go'?'正在检查游戏文件':'正在静态翻译完整程序'})
    const {plan,sources}=await translate(root,rom,trace)
    postMessage({plan,sources},Object.values(sources).map(s=>s.buffer))
  }catch(e){postMessage({error:String(e.message||e)})}
}
