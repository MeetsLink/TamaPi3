import {test} from 'node:test'
import assert from 'node:assert/strict'
import {createHash} from 'node:crypto'
import {readFlashImage} from '../src/flash-backup.js'

const MiB=1048576
const sample=Uint8Array.from({length:16*MiB},(_,i)=>(i>>>16)^i)
const digest=bytes=>new Uint8Array(createHash('md5').update(bytes).digest())
function stub(fault){
  let start=0,done=0,len=0,packet=0
  return {
    IS_STUB:true,ESP_READ_FLASH:0xd2,
    async checkCommand(_,op,request){
      assert.equal(op,0xd2)
      const view=new DataView(request.buffer)
      assert.equal(view.getUint32(0,true),start+done)
      start+=done
      done=0
      len=view.getUint32(4,true)
      packet=view.getUint32(8,true)
      assert.equal(view.getUint32(12,true),1)
      return fault==='refused'?1:0
    },
    transport:{
      async read(){
        if(fault==='disconnect')throw Error('USB 已断开')
        if(done===len)return fault==='digest'?new Uint8Array(16):digest(sample.subarray(start,start+len))
        return sample.subarray(start+done,start+done+packet-(fault==='short'?1:0))
      },
      async write(ack){
        done+=packet
        assert.equal(new DataView(ack.buffer).getUint32(0,true),done)
      }
    },
    async flashMd5sum(addr,size){
      assert.equal(addr,0)
      assert.equal(size,sample.length)
      return fault==='whole'?'0'.repeat(32):createHash('md5').update(sample).digest('hex')
    }
  }
}
test('Read the entire device from zero, including all partition boundaries',async()=>{
  let last=0
  const actual=await readFlashImage(stub(),(done,total)=>{
    assert.ok(done>last && done<=total)
    last=done
  })
  assert.equal(last,sample.length)
  assert.deepEqual(actual,sample)
})
for(const [fault,reason] of Object.entries({refused:/拒绝/,short:/不完整/,disconnect:/断开/,digest:/分段校验/,whole:/整片闪存校验/})){
  test('Reject unusable flash backup · '+fault,async()=>{
    await assert.rejects(readFlashImage(stub(fault),()=>{}),reason)
  })
}
