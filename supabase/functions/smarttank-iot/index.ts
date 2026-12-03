// Supabase Edge Function: authenticated homeowner requests + authenticated
// outbound ESP32 polling. Deploy with --no-verify-jwt because device requests
// use a separate 256-bit token; this function verifies ALL requests itself.
import { createClient } from "npm:@supabase/supabase-js@2";

const url = Deno.env.get("SUPABASE_URL") || "";
const secret = Deno.env.get("SUPABASE_SERVICE_ROLE_KEY") || "";
if (!url || !secret) throw new Error("Missing server-side Supabase configuration");
const admin = createClient(url, secret, {
  auth: { autoRefreshToken:false, persistSession:false }
});
const allowedOrigin = Deno.env.get("SMARTTANK_WEB_ORIGIN") || "";
const JSON_HEADERS = {"Content-Type":"application/json; charset=utf-8","Cache-Control":"no-store"};
function response(body: unknown, code=200, origin="") {
  const headers = {...JSON_HEADERS};
  if (allowedOrigin && origin===allowedOrigin) {
    Object.assign(headers, {
      "Access-Control-Allow-Origin":allowedOrigin,
      "Access-Control-Allow-Headers":"authorization, apikey, content-type, x-client-info, x-supabase-api-version, x-device-token, x-device-id",
      "Access-Control-Allow-Methods":"POST, OPTIONS",
      "Vary":"Origin"
    });
  }
  return new Response(JSON.stringify(body),{status:code,headers});
}
function hex(bytes: Uint8Array) {
  return Array.from(bytes,b=>b.toString(16).padStart(2,"0")).join("");
}
async function hash(value:string){
  return hex(new Uint8Array(await crypto.subtle.digest("SHA-256",new TextEncoder().encode(value))));
}
function uuid(v:unknown):v is string {
  return typeof v==="string"&&/^[0-9a-f]{8}-[0-9a-f]{4}-[1-8][0-9a-f]{3}-[89ab][0-9a-f]{3}-[0-9a-f]{12}$/i.test(v);
}
function shortText(v:unknown,n=100) {
  return typeof v==="string" ? v.slice(0,n) : "";
}
async function ownerId(req:Request):Promise<string|null> {
  const header=req.headers.get("authorization")||"";
  if(!header.startsWith("Bearer "))return null;
  const token=header.slice(7);
  const {data,error}=await admin.auth.getUser(token);
  return error?null:data.user?.id||null;
}
async function ownerDevice(owner:string,id:string) {
  const {data}=await admin.from("smarttank_devices")
    .select("id,display_name,last_seen_at,remote_armed,pump_on,manual_running,manual_remaining_seconds,current_level_percent")
    .eq("id",id).eq("owner_id",owner).maybeSingle();
  return data;
}
Deno.serve(async req=>{
  const origin=req.headers.get("origin")||"";
  if(req.method==="OPTIONS")
    return response({},allowedOrigin&&origin===allowedOrigin?200:403,origin);
  if(req.method!=="POST")return response({error:"POST required"},405,origin);
  if(origin && (!allowedOrigin || origin!==allowedOrigin))
    return response({error:"Origin not allowed"},403,origin);
  const raw=await req.text();
  if(raw.length>2048)return response({error:"Payload too large"},413,origin);
  let body:Record<string,unknown>;
  try {body=JSON.parse(raw);if(!body||typeof body!=="object")throw Error();}
  catch{return response({error:"Invalid JSON"},400,origin);}
  const action=body.action;
  try{
    // Device-to-cloud HTTPS messages use a separately provisioned high-entropy
    // token; NO browser/anon credential can perform these operations.
    if(action==="device-poll"||action==="device-ack"){
      const id=req.headers.get("x-device-id")||"";
      const token=req.headers.get("x-device-token")||"";
      if(!uuid(id)||!/^[0-9a-f]{64}$/i.test(token))
        return response({error:"Invalid device identity"},401,origin);
      const {data:device,error:credentialError}=await admin
        .from("smarttank_device_secrets")
        .select("device_id,remote_requested_enabled,token_hash")
        .eq("device_id",id).eq("token_hash",await hash(token))
        .maybeSingle();
      if(credentialError||!device)return response({error:"Unauthorized device"},401,origin);
      if(action==="device-ack"){
        if(!uuid(body.commandId)||!["applied","rejected"].includes(String(body.result)))
          return response({error:"Invalid acknowledgement"},400,origin);
        const {data,error}=await admin.from("smarttank_commands")
          .update({status:body.result,completed_at:new Date().toISOString(),
                   response:shortText(body.message,140)})
          .eq("id",body.commandId).eq("device_id",id).eq("status","delivered")
          .gt("expires_at",new Date().toISOString())
          .select("id").maybeSingle();
        return error||!data?response({error:"Unknown, expired, or completed command"},409,origin)
                          :response({ok:true},200,origin);
      }
      // Only a small, explicitly typed sensor snapshot can be uploaded.
      const valid=body.sensorValid===true;
      const lvl=typeof body.levelPercent==="number"?body.levelPercent:null;
      const volume=typeof body.volumeLitres==="number"?body.volumeLitres:null;
      if(valid && (lvl===null||volume===null||!Number.isFinite(lvl)||
         !Number.isFinite(volume)||lvl<0||lvl>100||volume<0||volume>1000000))
        return response({error:"Invalid level data"},400,origin);
      if(body.pumpOn!==true&&body.pumpOn!==false)
        return response({error:"Invalid pump state"},400,origin);
      const running=body.manualOn===true;
      const remaining=Number(body.manualRemainingSeconds);
      if(!Number.isInteger(remaining)||remaining<0||remaining>7200)
        return response({error:"Invalid manual countdown"},400,origin);
      await admin.from("smarttank_devices").update({
        last_seen_at:new Date().toISOString(),remote_armed:body.remoteArmed===true,
        pump_on:body.pumpOn,manual_running:running,
        manual_remaining_seconds:running?remaining:0,
        current_level_percent:valid?lvl:null
      }).eq("id",id);
      // Best-effort ingestion every >=60s; preserve local operation on error.
      if(body.sendTelemetry===true){
        const {error:ingestError}=await admin.from("smarttank_telemetry").insert({
          device_id:id,sampled_at:new Date().toISOString(),
          level_percent:valid?lvl:null,volume_litres:valid?volume:null,
          pump_on:body.pumpOn,sensor_valid:valid,source:"esp32"
        });
        if(ingestError){
          console.error("Telemetry insert failed",ingestError.message);
          return response({error:"Telemetry ingestion temporarily unavailable"},503,origin);
        }
      }
      // Server remote enable and physical local arm are independent gates.
      if(!device.remote_requested_enabled)
        return response({ok:true,remoteEnabled:false,command:null,telemetryStored:body.sendTelemetry===true},200,origin);
      const {data,error}=await admin.rpc("smarttank_claim_command",{p_device_id:id});
      if(error)return response({error:"Command retrieval failed"},503,origin);
      const item=Array.isArray(data)?data[0]:null;
      return response({ok:true,remoteEnabled:true,telemetryStored:body.sendTelemetry===true,
        command:item?{id:item.command_id,action:item.command_action,
                      expiresAt:item.command_expires_at}:null},200,origin);
    }

    const owner=await ownerId(req);
    if(!owner)return response({error:"Please sign in"},401,origin);

    if(action==="register"){
      const {count:alreadyOwned}=await admin.from("smarttank_devices")
        .select("*",{count:"exact",head:true}).eq("owner_id",owner);
      if((alreadyOwned||0)>=5)
        return response({error:"Maximum five devices per account"},429,origin);
      const displayName=shortText(body.name,32).trim()||"SmartTank";
      const {data:created,error}=await admin.from("smarttank_devices")
        .insert({owner_id:owner,display_name:displayName})
        .select("id").single();
      if(error||!created)return response({error:"Cannot register device"},500,origin);
      const bytes=new Uint8Array(32);crypto.getRandomValues(bytes);
      const deviceToken=hex(bytes);
      const {error:secretError}=await admin.from("smarttank_device_secrets")
        .insert({device_id:created.id,token_hash:await hash(deviceToken)});
      if(secretError){
        await admin.from("smarttank_devices").delete().eq("id",created.id);
        return response({error:"Cannot provision device"},500,origin);
      }
      return response({deviceId:created.id,deviceToken,
        warning:"Save the token now; it will not be shown again."},201,origin);
    }
    if(action==="list"){
      const {data,error}=await admin.from("smarttank_devices")
        .select("id,display_name,last_seen_at,remote_armed,pump_on,manual_running,manual_remaining_seconds,current_level_percent").eq("owner_id",owner)
        .order("created_at",{ascending:true});
      if(error)return response({error:"Cannot list devices"},500,origin);
      const ids=(data||[]).map(d=>d.id);
      const {data:gates}=ids.length?
        await admin.from("smarttank_device_secrets")
          .select("device_id,remote_requested_enabled").in("device_id",ids):
        {data:[]};
      const gateMap=new Map((gates||[]).map(g=>[g.device_id,g.remote_requested_enabled]));
      return response({devices:(data||[]).map(d=>({
        ...d,remoteEnabled:gateMap.get(d.id)===true
      }))},200,origin);
    }
    if(!uuid(body.deviceId))return response({error:"Invalid device ID"},400,origin);
    const device=await ownerDevice(owner,body.deviceId);
    if(!device)return response({error:"Not your device"},403,origin);

    if(action==="enable-remote"){
      // This only enables the CLOUD gate; the ESP32 physical/local arm must
      // still be enabled by an admin locally.
      if(body.enabled!==true && body.enabled!==false)
        return response({error:"Specify boolean enabled"},400,origin);
      const {error}=await admin.from("smarttank_device_secrets")
        .update({remote_requested_enabled:body.enabled})
        .eq("device_id",device.id);
      return error?response({error:"Unable to change cloud gate"},500,origin)
                  :response({ok:true,remoteEnabled:body.enabled},200,origin);
    }
    if(action==="command"){
      if(!["manual_start","manual_stop"].includes(String(body.command)))
        return response({error:"Only timed manual start/stop supported"},400,origin);
      const {data:gate}=await admin.from("smarttank_device_secrets")
        .select("remote_requested_enabled").eq("device_id",device.id).single();
      if(!gate?.remote_requested_enabled)
        return response({error:"Enable remote control explicitly first"},409,origin);
      if(!device.remote_armed)
        return response({error:"ESP32 remote control is disarmed; unlock local Configuration to arm it"},409,origin);
      const seen=Date.parse(device.last_seen_at||"");
      if(!Number.isFinite(seen)||Date.now()-seen>30000)
        return response({error:"Device offline or telemetry stale"},409,origin);
      const {count}=await admin.from("smarttank_commands")
        .select("*",{count:"exact",head:true})
        .eq("device_id",device.id).in("status",["pending","delivered"])
        .gt("expires_at",new Date().toISOString());
      if((count||0)>0)return response({error:"Previous command still pending"},409,origin);
      const {data:cmd,error}=await admin.from("smarttank_commands")
        .insert({device_id:device.id,requested_by:owner,action:body.command,
                 expires_at:new Date(Date.now()+20000).toISOString()})
        .select("id,expires_at").single();
      return error?response({error:"Could not queue command"},500,origin):
         response({ok:true,commandId:cmd.id,expiresAt:cmd.expires_at,
                   status:"pending"},202,origin);
    }
    if(action==="command-status"){
      if(!uuid(body.commandId))return response({error:"Invalid command ID"},400,origin);
      await admin.from("smarttank_commands")
        .update({status:"expired",completed_at:new Date().toISOString(),
                 response:"Command expired before controller acknowledgement"})
        .eq("id",body.commandId).eq("device_id",device.id)
        .in("status",["pending","delivered"])
        .lt("expires_at",new Date().toISOString());
      const {data,error}=await admin.from("smarttank_commands")
        .select("id,action,status,response,created_at,completed_at")
        .eq("id",body.commandId).eq("device_id",device.id).maybeSingle();
      return error||!data?response({error:"Command not found"},404,origin)
                      :response({command:data},200,origin);
    }
    return response({error:"Unknown action"},400,origin);
  }catch(e){
    console.error("smarttank-iot request failed",e);
    return response({error:"Service unavailable"},503,origin);
  }
});
