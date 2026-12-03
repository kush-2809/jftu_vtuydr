import React,{useEffect,useState} from 'react';
import {createRoot} from 'react-dom/client';
import {createClient} from '@supabase/supabase-js';
import './style.css';

const url=import.meta.env.VITE_SUPABASE_URL||'';
const key=import.meta.env.VITE_SUPABASE_PUBLISHABLE_KEY||'';
const supabase=url&&key?createClient(url,key):null;
const shortClock=seconds=>{
 if(!Number.isFinite(seconds))return '—';
 return String(Math.floor(seconds/60)).padStart(2,'0')+':'+
        String(Math.floor(seconds%60)).padStart(2,'0');
};
const formatTime=seconds=>{
 if(!Number.isFinite(seconds))return '—';
 const h=Math.floor(seconds/3600),m=Math.floor((seconds%3600)/60);
 return h? h+'h '+m+'m' : m+'m';
};
function App(){
 const [session,setSession]=useState(null);
 const [email,setEmail]=useState(''),[password,setPassword]=useState('');
 const [devices,setDevices]=useState([]),[selected,setSelected]=useState('');
 const [rows,setRows]=useState([]);
 const [message,setMessage]=useState(''),[busy,setBusy]=useState(false);
 const [provision,setProvision]=useState(null);
 const [command,setCommand]=useState(null);
 const [deviceName,setDeviceName]=useState('SmartTank');
 useEffect(()=>{
  if(!supabase)return;
  let alive=true;
  supabase.auth.getSession().then(({data})=>{if(alive)setSession(data.session)});
  const {data:sub}=supabase.auth.onAuthStateChange((_e,s)=>setSession(s));
  return ()=>{alive=false;sub.subscription.unsubscribe()};
 },[]);
 async function invoke(body) {
  if(!supabase)throw Error('Configure Supabase environment variables first.');
  const {data,error}=await supabase.functions.invoke('smarttank-iot',{body});
  if(error){
   let detail=error.message;
   try{const ctx=await error.context?.json();if(ctx?.error)detail=ctx.error}catch{}
   throw Error(detail);
  }
  if(data?.error)throw Error(data.error);
  return data;
 }
 async function reload(){
  if(!session)return;
  try{
   const res=await invoke({action:'list'});
   setDevices(res.devices||[]);
   if(!selected && res.devices?.length)setSelected(res.devices[0].id);
  }catch(e){setMessage(e.message)}
 }
 useEffect(()=>{if(session)reload();else {setDevices([]);setRows([])}},[session]);
 useEffect(()=>{
  if(!session)return;
  const timer=setInterval(()=>reload(),15000);
  return ()=>clearInterval(timer);
 },[session,selected]);
 useEffect(()=>{
  if(!selected||!session)return;
  let cancelled=false;
  async function telemetry(){
   const {data,error}=await supabase.from('smarttank_telemetry')
    .select('sampled_at,level_percent,volume_litres,pump_on,sensor_valid')
    .eq('device_id',selected).order('sampled_at',{ascending:false}).limit(80);
   if(!cancelled&&!error)setRows(data||[]);
  }
  telemetry();
  const timer=setInterval(telemetry,15000);
  return ()=>{cancelled=true;clearInterval(timer)};
 },[selected,session]);
 useEffect(()=>{
  if(!command||!session)return;
  let stopped=false;
  const timer=setInterval(async()=>{
   try{
    const r=await invoke({action:'command-status',deviceId:command.deviceId,commandId:command.id});
    if(stopped)return;
    const st=r.command.status;
    setCommand(c=>c?{...c,status:st,reason:r.command.response}:c);
    if(['applied','rejected','expired'].includes(st)){
      clearInterval(timer);
      setMessage(st==='applied'?'ESP32 confirmed: '+(r.command.response||'Command applied'):
        st==='rejected'?'ESP32 rejected the command: '+(r.command.response||st):
        'Command expired WITHOUT confirmation. It may still have executed; check the reported pump state.');
    }
   }catch(e){if(!stopped)setMessage(e.message)}
  },3000);
  return ()=>{stopped=true;clearInterval(timer)};
 },[command?.id,session]);
 const device=devices.find(d=>d.id===selected);
 const latest=rows[0];
 const online=Boolean(device?.last_seen_at&&Date.now()-Date.parse(device.last_seen_at)<30000);
 const fresh=latest?.sampled_at&&Date.now()-Date.parse(latest.sampled_at)<120000;
 const chart=rows.slice(0,42).reverse();
 async function auth(e){
  e.preventDefault();setBusy(true);setMessage('');
  try{const {error}=await supabase.auth.signInWithPassword({email,password});
      if(error)throw error;setPassword('')}
  catch(e){setMessage(e.message)}finally{setBusy(false)}
 }
 async function signup(){
  if(!email||password.length<10){setMessage('Enter an email and a password of at least 10 characters.');return}
  setBusy(true);
  try{
   const {error}=await supabase.auth.signUp({email,password});
   if(error)throw error;
   setMessage('Signup submitted. Check your email for confirmation if required, then sign in.');
  }catch(e){setMessage(e.message)}finally{setBusy(false)}
 }
 async function register(e){
  e.preventDefault();setBusy(true);setMessage('');
  try{
   const p=await invoke({action:'register',name:deviceName});
   setProvision(p);setSelected(p.deviceId);await reload();
  }catch(e){setMessage(e.message)}finally{setBusy(false)}
 }
 async function changeCloudGate(value){
  if(!device)return;
  if(value&&!confirm('Allow your authenticated account to queue timed remote manual commands? The ESP32 must also be locally armed.'))return;
  setBusy(true);
  try{await invoke({action:'enable-remote',deviceId:device.id,enabled:value});await reload();
      setMessage(value?'Cloud gate enabled; arm your ESP32 locally as well.':'Remote cloud gate disabled.')}
  catch(e){setMessage(e.message)}finally{setBusy(false)}
 }
 async function submitCommand(action){
  if(!device||!online)return;
  if(action==='manual_start'&&!confirm('Request a timed manual pump start? Your ESP32 may refuse based on safety checks.'))return;
  setBusy(true);setMessage('');
  try{
   const res=await invoke({action:'command',deviceId:device.id,command:action});
   setCommand({id:res.commandId,deviceId:device.id,status:'pending',reason:''});
   setMessage('Command queued. Awaiting ESP32 acknowledgement — not yet confirmed.');
  }catch(e){setMessage(e.message)}finally{setBusy(false)}
 }
 if(!supabase)return <main className="shell"><h1>SmartTank Cloud</h1><p>Set the Supabase environment variables to run this portal.</p></main>;
 if(!session)return <main className="authShell">
  <div className="authCard"><span className="eyebrow">SMARTTANK · SECURE CLOUD</span><h1>Welcome back</h1>
  <p>Sign in using your Supabase Auth account to monitor and request timed manual pump control.</p>
  <form onSubmit={auth}><label>Email<input type="email" value={email} onChange={e=>setEmail(e.target.value)} required/></label>
  <label>Password<input type="password" value={password} onChange={e=>setPassword(e.target.value)} required/></label>
  <button disabled={busy}>Sign in</button><button className="secondary" type="button" disabled={busy} onClick={signup}>Create project user</button></form>
  {message&&<p className="notice">{message}</p>}<small>Account signup and password recovery are managed in Supabase Auth. Never enter the ESP32 device token here.</small></div>
 </main>;
 return <main className="shell">
  <header><div><span className="eyebrow">SMART HOME · WATER MANAGEMENT</span><h1>SmartTank Cloud</h1><p>Worldwide monitoring through Supabase</p></div>
  <button className="secondary" onClick={()=>supabase.auth.signOut()}>Sign out</button></header>
  <nav><strong>My devices</strong><select value={selected} onChange={e=>{setSelected(e.target.value);setCommand(null)}}><option value="">Choose device</option>
   {devices.map(d=><option key={d.id} value={d.id}>{d.display_name}</option>)}</select><button className="secondary" onClick={reload}>Refresh</button></nav>
  <section className="grid">
   <article className="panel span2"><h2>Device provisioning</h2>
    <p>Register your ESP32 here, then copy the credentials once into the local SmartTank <strong>Configuration → Supabase cloud connection</strong> panel.</p>
    <form className="inlineForm" onSubmit={register}><input maxLength={32} value={deviceName} onChange={e=>setDeviceName(e.target.value)} placeholder="Device name"/><button disabled={busy}>Register device</button></form>
    {provision&&<div className="secret"><strong>One-time credentials — copy now</strong>
     <p>Device ID</p><code>{provision.deviceId}</code><p>Device token (never share publicly)</p><code>{provision.deviceToken}</code>
     <button className="secondary" onClick={()=>setProvision(null)}>I saved these credentials</button></div>}
   </article>
   {device&&<><article className="panel span2"><div className="inline"><div><span className="eyebrow">DEVICE STATUS</span><h2>{device.display_name}</h2></div><span className={'pill '+(online?'on':'off')}>{online?'Connected':'Offline'}</span></div>
    <div className="metrics">
     <div><small>Water level (heartbeat)</small><h3>{online&&device.current_level_percent!==null?device.current_level_percent+'%':'Unavailable'}</h3></div>
     <div><small>Pump (heartbeat)</small><h3>{online?device.pump_on?'ON':'OFF':'Unknown'}</h3></div>
     <div><small>Manual remaining</small><h3>{online&&device.manual_running?shortClock(device.manual_remaining_seconds):'—'}</h3></div>
     <div><small>Volume (last sample)</small><h3>{fresh&&latest.sensor_valid?latest.volume_litres+' L':'—'}</h3></div>
    </div>
    <small>Heartbeat: {device.last_seen_at?new Date(device.last_seen_at).toLocaleString():'Never connected'} · State is not a real-time safety signal.</small>
    </article>
    <article className="panel span2"><div className="inline"><div><span className="eyebrow">REMOTE CONTROL</span><h2>Timed manual pump</h2></div><span className={'pill '+(device.remoteEnabled?'on':'off')}>{device.remoteEnabled?'Cloud enabled':'Cloud disabled'}</span></div>
     <p>The ESP32 must also be locally armed after every reboot. Every start request is checked against water level, LoRa sensor, dry-run retry and pump operating mode.</p>
     <p className="fine">ESP32 local safety switch: <strong>{device.remote_armed?'Armed':'Disarmed'}</strong>. Local arm requires the device administrator password and resets on reboot.</p>
     <div className="buttons"><button className="secondary" disabled={busy} onClick={()=>changeCloudGate(!device.remoteEnabled)}>{device.remoteEnabled?'Disable remote access':'Enable remote access'}</button>
      <button disabled={!online||!device.remoteEnabled||!device.remote_armed||busy} onClick={()=>submitCommand('manual_start')}>Request manual start</button>
      <button className="danger" disabled={!online||!device.remoteEnabled||!device.remote_armed||busy} onClick={()=>submitCommand('manual_stop')}>Request manual stop</button></div>
     {command&&<p className="notice">Command: <strong>{command.status}</strong>{command.reason?' · '+command.reason:''}</p>}
     <p className="fine">Commands expire after 20 seconds. Start is limited to 10 minutes or the configured shorter override limit. A queued request does not mean the SSR switched.</p>
    </article>
    <article className="panel span2"><h2>Recent water history</h2>
     <p className="fine">Your database retains up to 60 days once cleanup is scheduled; this preview shows recent samples.</p>
     {chart.length?<div className="chart">{chart.map((r,i)=><div key={i} title={new Date(r.sampled_at).toLocaleString()+' · '+(r.level_percent??'?')+'%'} style={{height:(r.sensor_valid?Math.max(2,r.level_percent):2)+'%',opacity:r.sensor_valid?1:.2}}/>)}</div>:<p>No telemetry received yet.</p>}
     <small>Historical forecasting from the last 10 days will be added after the ingestion path is validated.</small>
    </article></>}
  </section>
  {message&&<div className="toast" role="status">{message}</div>}
 </main>;
}
createRoot(document.getElementById('root')).render(<App/>);
