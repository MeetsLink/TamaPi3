import {discover,translate} from '../src/aot.js'
import {identify,hash} from '../src/packages.js'
onmessage=async({data:{root,rom}})=>{
 try{
   const digests=await (await fetch(root+'tools.json')).json()
   const trace=await discover(root,rom,identify(rom),digests.trace)
   postMessage({value:10,message:'trace '+hash(trace)})
   const {plan,sources}=await translate(root,rom,trace)
   postMessage({result:{count:plan.count,files:Object.fromEntries(Object.entries(sources).map(([n,s])=>[n,hash(s)])),trace:hash(trace)}})
 }catch(e){postMessage({error:String(e.stack||e)})}
}
