#include "WaterAnalytics.h"
#include "SmartTankState.h"
#include <math.h>
#include <limits.h>

// Short-term, device-local predictor; historical 10-day analytics is a
// separate server-side responsibility. No changes to pump decision logic.
namespace {
constexpr uint32_t SAMPLE_PERIOD_MS = 30000UL;
constexpr uint32_t MIN_WINDOW_MS = 5UL * 60UL * 1000UL;
constexpr uint32_t MAX_VALID_GAP_MS = 90000UL;
constexpr size_t MAX_SAMPLES = 24;  // 12 minutes at 30-second sampling
struct Sample { uint32_t atMs; float level; };
Sample samples[MAX_SAMPLES];
size_t head = 0, count = 0;
uint32_t lastSampleMs = 0;
bool lastFilling = false;
bool stateKnown = false;

void resetSamples() { head=0; count=0; lastSampleMs=0; }
void record(float value, uint32_t now) {
  samples[head] = {now,value};
  head=(head+1)%MAX_SAMPLES;
  if(count<MAX_SAMPLES)++count;
}
Sample ordered(size_t index) {
  const size_t begin=(head+MAX_SAMPLES-count)%MAX_SAMPLES;
  return samples[(begin+index)%MAX_SAMPLES];
}
WaterEstimate estimateTo(float target, bool filling) {
  WaterEstimate out={false,0.0f,0,0,0};
  if (!stateKnown || lastFilling != filling || count<2 ||
      !sensorReadingValid || !remoteConnected || !waterLevelValid ||
      !isfinite(waterLevelPercent) || !isfinite(tankCapacityLitres) ||
      tankCapacityLitres<=0.0f) return out;
  const Sample first=ordered(0), last=ordered(count-1);
  const uint32_t elapsed=last.atMs-first.atMs;
  if(elapsed<MIN_WINDOW_MS)return out;
  // Sample least-squares linear trend to reduce ultrasonic jitter.
  const double center=(double)elapsed/2000.0;
  double sumX=0,sumY=0,sumXX=0,sumXY=0;
  for(size_t i=0;i<count;i++){
    const Sample sample=ordered(i);
    const double x=(double)(uint32_t)(sample.atMs-first.atMs)/1000.0-center;
    const double y=(double)sample.level;
    sumX+=x;sumY+=y;sumXX+=x*x;sumXY+=x*y;
  }
  const double denom=(double)count*sumXX-sumX*sumX;
  if(denom<1.0)return out;
  const double slopePctPerSec=((double)count*sumXY-sumX*sumY)/denom;
  // Both the trend and the net observed level must agree on direction.
  const float actualChange=last.level-first.level;
  if(filling ? (slopePctPerSec<=0||actualChange<0.25f)
             : (slopePctPerSec>=0||actualChange> -0.25f))return out;
  const double litresPerHour=fabs(slopePctPerSec)*36.0*(double)tankCapacityLitres;
  if(litresPerHour<0.5 || litresPerHour>tankCapacityLitres*10.0)return out;
  const double neededLitres=filling?
    (target-waterLevelPercent)*(double)tankCapacityLitres/100.0:
    (waterLevelPercent-target)*(double)tankCapacityLitres/100.0;
  if(neededLitres<=0)return out;
  const double seconds=neededLitres*3600.0/litresPerHour;
  if(!isfinite(seconds)||seconds>30.0*86400.0)return out;
  out.valid=true;out.litresPerHour=(float)litresPerHour;
  out.secondsRemaining=(uint32_t)ceil(seconds);
  out.observationSeconds=elapsed/1000UL;
  out.observations=(uint16_t)count;
  return out;
}
}
void waterAnalyticsInit() { resetSamples(); stateKnown=false; }
void waterAnalyticsTick() {
  const uint32_t now=millis();
  const bool filling=manualPumpState;
  const bool valid=remoteConnected && sensorReadingValid && waterLevelValid &&
      isfinite(waterLevelPercent) && waterLevelPercent>=0 && waterLevelPercent<=100;
  if(!valid) {resetSamples();stateKnown=false;return;}
  if(!stateKnown || filling!=lastFilling ||
      (lastSampleMs && (uint32_t)(now-lastSampleMs)>MAX_VALID_GAP_MS)){
    resetSamples();lastFilling=filling;stateKnown=true;
  }
  if(count>0 && (uint32_t)(now-lastSampleMs)<SAMPLE_PERIOD_MS)return;
  record(waterLevelPercent,now);lastSampleMs=now;
}
WaterEstimate waterFillingEstimate() {
  return estimateTo(pumpAutoOffLevel,true);
}
WaterEstimate waterDischargeEstimate() {
  return estimateTo(pumpAutoOnLevel,false);
}
WaterEstimate waterEmptyEstimate() {
  return estimateTo(0.0f,false);
}
