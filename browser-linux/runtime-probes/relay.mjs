// Real transport-component probe, not browser-guest networking acceptance.
// Run only with the VM stopped: the relay deliberately permits one consumer.
// Uses the real packaged relay and real gvisor DHCP server, no external calls.
const origin = new URL(process.env.STING_BROWSER_URL || 'http://127.0.0.1:8788').origin;
const sessionResponse = await fetch(origin+'/session', {signal: AbortSignal.timeout(5000)});
if (!sessionResponse.ok) throw Error('Session HTTP status '+sessionResponse.status);
const session = await sessionResponse.json();
const endpoint = new URL('/relay', origin);
endpoint.protocol = endpoint.protocol === 'https:' ? 'wss:' : 'ws:';
endpoint.searchParams.set('cap', session.capability);

const mac = Uint8Array.of(2,0,0,0,0,1);
const xid = 0x534e4750;
const options = Uint8Array.of(53,1,1,55,4,1,3,6,51,255);
const bootp = new Uint8Array(Math.max(300,240+options.length));
const b = new DataView(bootp.buffer);
bootp.set([1,1,6,0]); b.setUint32(4,xid); b.setUint16(10,0x8000);
bootp.set(mac,28); b.setUint32(236,0x63825363); bootp.set(options,240);
const frame = new Uint8Array(14+20+8+bootp.length);
const f = new DataView(frame.buffer);
frame.fill(255,0,6); frame.set(mac,6); f.setUint16(12,0x0800);
frame.set([0x45,0],14); f.setUint16(16,20+8+bootp.length);
f.setUint16(18,1); f.setUint16(20,0); frame[22]=64; frame[23]=17;
f.setUint32(26,0); f.setUint32(30,0xffffffff);
let checksum=0;
for(let at=14;at<34;at+=2) checksum+=f.getUint16(at);
while(checksum>>>16) checksum=(checksum&65535)+(checksum>>>16);
f.setUint16(24,(~checksum)&65535);
f.setUint16(34,68); f.setUint16(36,67); f.setUint16(38,8+bootp.length);
f.setUint16(40,0); frame.set(bootp,42);
const packet = new Uint8Array(4+frame.length);
new DataView(packet.buffer).setUint32(0,frame.length); packet.set(frame,4);

const result = await new Promise((resolve,reject)=>{
  let opened=false, received=0, incoming=new Uint8Array();
  const started=performance.now();
  const socket = new WebSocket(endpoint.href, {headers:{Origin:origin}});
  socket.binaryType='arraybuffer';
  const timer=setTimeout(()=>finish(Error('Relay DHCP deadline: opened='+opened+' received_bytes='+received)),10000);
  let settled=false;
  function finish(error, value) {
    if(settled) return; settled=true; clearTimeout(timer); socket.close();
    if(error) reject(error); else resolve(value);
  }
  socket.onopen=()=>{opened=true;socket.send(packet)};
  socket.onerror=()=>finish(Error('Relay WebSocket handshake/transport failed; capability URL intentionally omitted'));
  socket.onclose=event=>finish(Error('Relay closed before DHCP offer: code='+event.code+' reason='+event.reason+' received_bytes='+received));
  socket.onmessage=event=>{
    if(typeof event.data==='string') return finish(Error('Expected binary QEMU stream'));
    const chunk=new Uint8Array(event.data); received+=chunk.length;
    if(incoming.length+chunk.length>65540) return finish(Error('Relay frame buffer exceeded'));
    const next=new Uint8Array(incoming.length+chunk.length);
    next.set(incoming);next.set(chunk,incoming.length);incoming=next;
    while(incoming.length>=4){
      const length=new DataView(incoming.buffer,incoming.byteOffset,4).getUint32(0);
      if(length<14||length>65536) return finish(Error('Invalid QEMU Ethernet frame length '+length));
      if(incoming.length<length+4) break;
      const ethernet=incoming.slice(4,length+4);incoming=incoming.slice(length+4);
      const view=new DataView(ethernet.buffer);
      if(view.getUint16(12)!==0x0800||ethernet.length<42||ethernet[23]!==17) continue;
      const ipLength=(ethernet[14]&15)*4;
      const udp=14+ipLength;
      if(ipLength<20||udp+8+240>ethernet.length||view.getUint16(udp)!==67||view.getUint16(udp+2)!==68) continue;
      const reply=udp+8;
      if(view.getUint32(reply+4)!==xid||view.getUint32(reply+236)!==0x63825363) continue;
      let offer=false;
      for(let at=reply+240;at<ethernet.length;){
        const type=ethernet[at++];if(type===255) break;if(type===0) continue;
        if(at>=ethernet.length) return finish(Error('Truncated DHCP option'));
        const size=ethernet[at++];if(at+size>ethernet.length) return finish(Error('Truncated DHCP option value'));
        if(type===53&&size===1&&ethernet[at]===2) offer=true;
        at+=size;
      }
      if(!offer) continue;
      const address=Array.from(ethernet.subarray(reply+16,reply+20)).join('.');
      if(address!=='192.168.127.3') return finish(Error('Unexpected static DHCP address '+address));
      finish(null,{marker:'STING_RELAY_DHCP_OK',address,received_bytes:received,elapsed_ms:performance.now()-started,scope:'host-relay-component-not-browser-guest-acceptance'});
    }
  };
});
console.log(JSON.stringify(result));
