#include "IoTCloud.h"
#include "SmartTankState.h"
#include "PumpController.h"
#include "Management.h"
#include "FeatureControl.h"
#include "TimeService.h"
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <HTTPClient.h>
#include <ArduinoJson.h>
#include <LittleFS.h>
#include <Preferences.h>
#include <time.h>
#include <ctype.h>
#include <stdio.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <freertos/queue.h>
#include <freertos/semphr.h>

namespace {
constexpr uint32_t POLL_MS=5000UL;
constexpr uint32_t TELEMETRY_MS=60000UL;
constexpr uint32_t MAX_REMOTE_MANUAL_MS=10UL*60UL*1000UL;
constexpr char CA_PATH[]="/cloud_root_ca.pem";

SemaphoreHandle_t configLock=nullptr;
QueueHandle_t commandQueue=nullptr,ackQueue=nullptr;
TaskHandle_t taskHandle=nullptr;
String projectUrl, deviceId, deviceToken;
bool cloudEnabled=false, localRemoteArmed=false;
bool caAvailable=false;
bool remoteManualActive=false;
uint32_t remoteManualStart=0;
bool cloudGateKnown=false, cloudRemoteAllowed=false;
portMUX_TYPE sensorMux=portMUX_INITIALIZER_UNLOCKED;
struct Snapshot {
  float level,volume;
  bool sensorValid,pumpOn,manualOn;
  uint32_t manualRemaining;
} snapshot={0,0,false,false,false,0};
struct Command {
  char id[40];
  bool start;
  time_t expires;
};
struct Ack {
  char id[40];
  bool accepted;
  char reason[112];
};
bool uuid(const String& v) {
  if(v.length()!=36)return false;
  for(size_t i=0;i<36;i++){
    const char c=v[i];
    if(i==8||i==13||i==18||i==23){if(c!='-')return false;}
    else if(!isxdigit((unsigned char)c))return false;
  }
  return true;
}
bool tokenValid(const String& token) {
  if(token.length()!=64)return false;
  for(size_t i=0;i<64;i++)if(!isxdigit((unsigned char)token[i]))return false;
  return true;
}
bool endpointValid(String& endpoint) {
  if(endpoint.endsWith("/"))endpoint.remove(endpoint.length()-1);
  if(!endpoint.startsWith("https://")||endpoint.length()>100)return false;
  // Restrict the initial integration to the official hosted domain and
  // prevent device token exfiltration through arbitrary configured URLs.
  const String host=endpoint.substring(8);
  if(!host.endsWith(".supabase.co")||host.indexOf('/')>=0||
     host.indexOf('?')>=0||host.indexOf('#')>=0||
     host.indexOf('@')>=0||host.indexOf(':')>=0)return false;
  return host.length()>12;
}
time_t parseExpiry(const char* iso){
  if(!iso)return 0;
  int y=0,mo=0,d=0,h=0,m=0,s=0;
  if(sscanf(iso,"%d-%d-%dT%d:%d:%d",&y,&mo,&d,&h,&m,&s)!=6)return 0;
  if(y<2026||mo<1||mo>12||d<1||d>31||h<0||h>23||m<0||m>59||s<0||s>60)return 0;
  // Convert UTC ISO8601 date without timegm() (missing in some ESP32
  // PlatformIO toolchains). Howard Hinnant's civil calendar algorithm.
  int year=y-(mo<=2);
  const int era=(year>=0?year:year-399)/400;
  const unsigned yoe=(unsigned)(year-era*400);
  const unsigned monthAdjusted=(unsigned)(mo+(mo>2?-3:9));
  const unsigned doy=(153*monthAdjusted+2)/5+(unsigned)d-1;
  const unsigned doe=yoe*365+yoe/4-yoe/100+doy;
  const int64_t days=(int64_t)era*146097+(int64_t)doe-719468;
  const int64_t seconds=days*86400LL+h*3600LL+m*60LL+s;
  return seconds>0 ? (time_t)seconds : 0;
}
void queueAck(const char* id,bool accepted,const char* reason){
  if(!ackQueue)return;
  Ack a={};
  strlcpy(a.id,id,sizeof(a.id));
  a.accepted=accepted;
  strlcpy(a.reason,reason,sizeof(a.reason));
  xQueueSend(ackQueue,&a,0);
}
bool sendCloud(const String& base,const String& id,const String& token,
               const String& cert,JsonDocument& request,JsonDocument& result){
  if(cert.length()<400)return false;
  WiFiClientSecure client;
  client.setCACert(cert.c_str());
  client.setTimeout(3);
  HTTPClient http;
  if(!http.begin(client,base+"/functions/v1/smarttank-iot"))return false;
  http.setTimeout(3000);
  http.addHeader("Content-Type","application/json");
  http.addHeader("X-Device-ID",id);
  http.addHeader("X-Device-Token",token);
  String payload;serializeJson(request,payload);
  int code=http.POST(payload);
  const String body=code>0?http.getString():String();
  http.end();
  if(code!=200)return false;
  return deserializeJson(result,body)==DeserializationError::Ok;
}
void pollCloud(void*) {
  uint32_t lastTelemetry=0;
  for(;;) {
    String base,id,token;
    bool enabled=false,armed=false;
    if(configLock&&xSemaphoreTake(configLock,pdMS_TO_TICKS(100))==pdTRUE){
      base=projectUrl;id=deviceId;token=deviceToken;
      enabled=cloudEnabled;armed=localRemoteArmed;
      xSemaphoreGive(configLock);
    }
    if(enabled&&base.length()&&uuid(id)&&tokenValid(token)&&
       WiFi.status()==WL_CONNECTED&&timeIsValid()&&caAvailable){
      String cert;
      File file=LittleFS.open(CA_PATH,"r");
      if(file){cert=file.readString();file.close();}
      if(cert.length()>400){
        const bool sendTelemetry = (lastTelemetry==0 ||
          (uint32_t)(millis()-lastTelemetry)>=TELEMETRY_MS);
        Snapshot current;
        portENTER_CRITICAL(&sensorMux);
        current=snapshot;
        portEXIT_CRITICAL(&sensorMux);
        JsonDocument request,response;
        request["action"]="device-poll";
        request["sensorValid"]=current.sensorValid;
        request["levelPercent"]=current.sensorValid?current.level:0;
        request["volumeLitres"]=current.sensorValid?current.volume:0;
        request["pumpOn"]=current.pumpOn;
        request["manualOn"]=current.manualOn;
        request["manualRemainingSeconds"]=current.manualRemaining;
        request["remoteArmed"]=armed;
        request["sendTelemetry"]=sendTelemetry;
        if(sendCloud(base,id,token,cert,request,response)){
          portENTER_CRITICAL(&sensorMux);
          cloudGateKnown=true;
          cloudRemoteAllowed=response["remoteEnabled"].as<bool>();
          portEXIT_CRITICAL(&sensorMux);
          if(sendTelemetry && response["telemetryStored"].as<bool>())lastTelemetry=millis();
          JsonVariant cmd=response["command"];
          // No remote command is queued unless both local and cloud gates
          // are enabled AND the certificate-authenticated response is fresh.
          if(armed&&response["remoteEnabled"].as<bool>()&&!cmd.isNull()){
            const String commandId=cmd["id"].as<String>();
            const String action=cmd["action"].as<String>();
            const time_t expires=parseExpiry(cmd["expiresAt"].as<const char*>());
            if(uuid(commandId)&&
               (action=="manual_start"||action=="manual_stop")&&
               expires>time(nullptr)&&expires-time(nullptr)<=30){
              Command command={};
              strlcpy(command.id,commandId.c_str(),sizeof(command.id));
              command.start=action=="manual_start";
              command.expires=expires;
              if(xQueueSend(commandQueue,&command,0)!=pdTRUE)
                queueAck(command.id,false,"ESP32 command queue busy");
            }
          }
        }
        Ack ack;
        while(xQueueReceive(ackQueue,&ack,0)==pdTRUE){
          JsonDocument msg,reply;
          msg["action"]="device-ack";
          msg["commandId"]=ack.id;
          msg["result"]=ack.accepted?"applied":"rejected";
          msg["message"]=ack.reason;
          sendCloud(base,id,token,cert,msg,reply);
        }
      }
    }
    vTaskDelay(pdMS_TO_TICKS(POLL_MS));
  }
}
} // namespace

void iotCloudInit(){
  configLock=xSemaphoreCreateMutex();
  commandQueue=xQueueCreate(3,sizeof(Command));
  ackQueue=xQueueCreate(5,sizeof(Ack));
  Preferences p;
  if(p.begin("iot-cloud",true)){
    projectUrl=p.getString("url","");
    deviceId=p.getString("id","");
    deviceToken=p.getString("token","");
    cloudEnabled=p.getBool("on",false);
    p.end();
  }
  localRemoteArmed=false; // Always require local re-arm after power/reboot.
  caAvailable=LittleFS.begin(false)&&LittleFS.exists(CA_PATH);
  if(!caAvailable) Serial.println("[IoT] Missing trusted HTTPS CA in LittleFS; cloud disabled.");
  if(!configLock||!commandQueue||!ackQueue){
    Serial.println("[IoT] Queue initialization failed; no cloud task.");
    return;
  }
  if(xTaskCreatePinnedToCore(pollCloud,"iot-cloud",11264,nullptr,1,
       &taskHandle,0)!=pdPASS)
    Serial.println("[IoT] Background task failed to start.");
}
void iotCloudTick(){
  const Snapshot s={waterLevelPercent,waterVolumeLitres,
    remoteConnected&&sensorReadingValid&&waterLevelValid,manualPumpState,
    manualOverrideActive,manualOverrideRemainingSeconds()};
  portENTER_CRITICAL(&sensorMux);
  snapshot=s;
  portEXIT_CRITICAL(&sensorMux);
  // Protect against a remote start lasting longer than 10 minutes even if
  // ordinary manual override duration was configured to 120 minutes.
  if(remoteManualActive){
    bool gateKnown=false,gateAllowed=false;
    portENTER_CRITICAL(&sensorMux);
    gateKnown=cloudGateKnown;gateAllowed=cloudRemoteAllowed;
    portEXIT_CRITICAL(&sensorMux);
    if(!manualOverrideActive||!manualPumpState)remoteManualActive=false;
    else if(!managementAllowsManual()||!featureSsrEnabled()||
            (gateKnown&&!gateAllowed)){
      stopManualOverride("remote mode disabled or owner revoked cloud control");
      remoteManualActive=false;
    }else if((uint32_t)(millis()-remoteManualStart)>=MAX_REMOTE_MANUAL_MS){
      stopManualOverride("10-minute remote run maximum");
      remoteManualActive=false;
    }
  }
  if(!commandQueue)return;
  Command command;
  while(xQueueReceive(commandQueue,&command,0)==pdTRUE){
    if(!iotCloudEnabled()||!iotCloudRemoteArmed()||!timeIsValid()||
       time(nullptr)>=command.expires){
      queueAck(command.id,false,"Remote control disarmed or command expired");
      continue;
    }
    if(!command.start){
      if(manualOverrideActive){
        stopManualOverride("remote owner stop");
        remoteManualActive=false;
        queueAck(command.id,true,"Manual override stopped");
      }else queueAck(command.id,false,"No manual override running");
      continue;
    }
    if(!managementAllowsManual()||!featureSsrEnabled()||
       !remoteConnected||!sensorReadingValid||!waterLevelValid||
       waterLevelPercent>=pumpAutoOffLevel||
       manualOverrideActive||manualPumpState||
       autoPumpState==AUTO_FILLING||autoPumpState==AUTO_RETRY_WAIT){
      queueAck(command.id,false,"Local pump safety interlock refused start");
      continue;
    }
    startManualOverride(); // the unchanged local controller is authoritative
    if(manualOverrideActive&&manualPumpState){
      remoteManualActive=true;
      remoteManualStart=millis();
      queueAck(command.id,true,"Timed manual run started");
    }else queueAck(command.id,false,"Local controller rejected start");
  }
}
bool iotCloudConfigured(){return projectUrl.length()&&uuid(deviceId)&&tokenValid(deviceToken);}
bool iotCloudEnabled(){return cloudEnabled;}
bool iotCloudRemoteArmed(){return localRemoteArmed;}
bool iotCloudCertificateReady(){return caAvailable;}
String iotCloudDeviceId(){return deviceId;}
String iotCloudEndpoint(){return projectUrl;}
bool iotCloudConfigure(const String& url,const String& id,
                       const String& token,bool enabled,bool remoteArmed){
  String base=url;
  if(!endpointValid(base)||!uuid(id))return false;
  String finalToken=token.length()?token:deviceToken;
  if(!tokenValid(finalToken)||!configLock)return false;
  Preferences p;
  if(!p.begin("iot-cloud",false))return false;
  p.putString("url",base);p.putString("id",id);
  if(token.length())p.putString("token",finalToken);
  p.putBool("on",enabled);
  const bool ok=p.getString("url","")==base&&p.getString("id","")==id&&
    p.getString("token","")==finalToken&&p.getBool("on",false)==enabled;
  p.end();
  if(!ok)return false;
  if(xSemaphoreTake(configLock,pdMS_TO_TICKS(500))!=pdTRUE)return false;
  projectUrl=base;deviceId=id;deviceToken=finalToken;
  cloudEnabled=enabled;
  localRemoteArmed=enabled&&remoteArmed&&caAvailable;
  xSemaphoreGive(configLock);
  if(!localRemoteArmed&&remoteManualActive&&manualOverrideActive){
    stopManualOverride("IoT local arm disabled");
    remoteManualActive=false;
  }
  return true;
}
