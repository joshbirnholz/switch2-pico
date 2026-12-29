// Keep every firmware identity reachable from WebUSB and the Linux udev rules.
import {readFileSync} from 'node:fs';
import vm from 'node:vm';
import assert from 'node:assert/strict';

const read=path=>readFileSync(new URL(path,import.meta.url),'utf8');
const html=read('../web/index.html');
const firmware=read('../core/src/usb_mode.c');
const rules=read('../tools/70-switch2-pico.rules');
const key=(v,p)=>`${Number(v).toString(16).padStart(4,'0')}:${Number(p).toString(16).padStart(4,'0')}`;
const table=firmware.match(/IDENTITIES\[USB_MODE_COUNT\]\s*=\s*\{([\s\S]*?)\n\};/);
assert(table);
const identities=[...table[1].matchAll(/\[USB_MODE_\w+\]\s*=\s*\{\s*(0x[\da-f]+),\s*(0x[\da-f]+)/gi)];
assert(identities.length>0);
assert.equal(identities.length,[...table[1].matchAll(/\[USB_MODE_\w+\]\s*=/g)].length);
const config=firmware.match(/CONFIG_ONLY\s*=\s*\{\s*(0x[\da-f]+),\s*(0x[\da-f]+)/i);
assert(config);
const firmwareIds=new Set([...identities,config].map(m=>key(m[1],m[2])));
const idsSource=html.match(/const USB_IDS = (\[[^;]+\]);/);
assert(idsSource);
const ids=vm.runInNewContext(idsSource[1]);
const webIds=new Set(ids.map(([v,p])=>key(v,p)));
assert.equal(webIds.size,ids.length,'USB_IDS must not contain duplicates');
const permissionIds=new Set(),wakeIds=new Set();
for(const line of rules.split('\n')){
  if(!line.includes('SUBSYSTEM=="usb"'))continue;
  const pair=line.match(/ATTRS?\{idVendor\}=="([\da-f]+)".*ATTRS?\{idProduct\}=="([\da-f]+)"/i);
  if(!pair)continue;
  const id=key(`0x${pair[1]}`,`0x${pair[2]}`);
  if(line.includes('TAG+="uaccess"'))permissionIds.add(id);
  if(line.includes('ENV{SWITCH2_PICO_WAKE}="1"'))wakeIds.add(id);
}
// Older firmware IDs may remain supported, but no current mode may be missing.
for(const id of firmwareIds)assert(webIds.has(id),`${id} is missing from USB_IDS`);
for(const id of new Set([...firmwareIds,...webIds])){
  assert(permissionIds.has(id),`${id} is missing from udev USB permissions`);
  assert(wakeIds.has(id),`${id} is missing from udev wake-up rules`);
}

// Exercise the actual page function without a browser or USB hardware.
const openSource=html.match(/async function usbOpen\(dev\)\{[\s\S]*?\n\}/);
assert(openSource);
function fixture(interfaces,vendorId=0x057e,productId=0x2069,configured=true){
  const calls=[];
  const dev={vendorId,productId,configuration:configured?{interfaces}:null,
    async open(){calls.push('open')},
    async selectConfiguration(n){calls.push(['select',n]);this.configuration={interfaces}},
    async close(){calls.push('close')},
    async claimInterface(n){calls.push(['claim',n])}};
  const ctx=vm.createContext({
    setOnline:on=>calls.push(['online',on]),
    loadSettings:()=>calls.push('settings'),loadLog:()=>calls.push('log')
  });
  vm.runInContext('let usbDev=null,usbEpIn=2,usbEpOut=2;'+openSource[0]+
    ';globalThis.state=()=>({dev:usbDev,in:usbEpIn,out:usbEpOut});',ctx);
  return {dev,calls,ctx};
}
function intf(number,name,subclass=0){
  return {interfaceNumber:number,alternates:[{interfaceClass:0xff,interfaceSubclass:subclass,
    interfaceName:name,endpoints:[{direction:'in',endpointNumber:5},{direction:'out',endpointNumber:6}]}]};
}
assert(webIds.has('057e:2069'));
for(const configured of [false,true]){
  const selected=configured?[]:[['select',1]];
  const dongle=fixture([intf(1,'Command'),intf(2,'Switch2-Pico Config'),intf(3,'Other')],0x057e,0x2069,configured);
  await dongle.ctx.usbOpen(dongle.dev);
  assert.deepEqual(dongle.calls,['open',...selected,['claim',2],['online',true],'settings','log']);
  assert.equal(dongle.ctx.state().dev,dongle.dev);
  assert.equal(dongle.ctx.state().in,5);
  assert.equal(dongle.ctx.state().out,6);
  for(const interfaces of [[],[intf(1,'Command')],[intf(2,'Switch2-Pico Config',0x5d)]]){
    const real=fixture(interfaces,0x057e,0x2069,configured);
    await assert.rejects(real.ctx.usbOpen(real.dev),/This is a real Switch 2 Pro Controller/);
    assert.deepEqual(real.calls,['open',...selected,'close']);
    assert.equal(real.ctx.state().dev,null);
    assert.equal(real.ctx.state().in,2);
    assert.equal(real.ctx.state().out,2);
  }
}
for(const [vendorId,productId] of ids){
  if(vendorId===0x057e&&productId===0x2069)continue;
  const legacy=fixture([intf(1,null)],vendorId,productId);
  await legacy.ctx.usbOpen(legacy.dev);
  assert.deepEqual(legacy.calls,['open',['claim',1],['online',true],'settings','log']);
}
console.log('USB identities: firmware/WebUSB/udev coverage, named configuration interface, real-controller rejection and legacy fallback passed');
