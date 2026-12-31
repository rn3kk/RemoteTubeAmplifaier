from pathlib import Path
import re,subprocess,tempfile
root=Path(__file__).resolve().parent.parent
s=(root/'esp32-backend/esp32-backend.ino').read_text()
m=re.search(r'(?m)^\s*void\s+handleProtectionReset\s*\([^;]*?\)\s*\{',s)
start=s.find('{',m.start(),m.end()); d=0; state='c'; i=start
while i<len(s):
 c=s[i]; n=s[i+1] if i+1<len(s) else ''
 if state=='c':
  if c=='"': state='s'
  elif c=="'": state='q'
  elif c=='/' and n=='/': state='l'
  elif c=='/' and n=='*': state='b'; i+=1
  elif c=='{': d+=1
  elif c=='}':
   d-=1
   if d==0: fn=s[m.start():i+1]; break
 elif state in ('s','q'):
  if c=='\\': i+=1
  elif (state=='s' and c=='"') or (state=='q' and c=="'"): state='c'
 elif state=='l' and c=='\n': state='c'
 elif state=='b' and c=='*' and n=='/': state='c'; i+=1
 i+=1
fn=s[s.index("bool pttReleasedForResetLocked() {"):s.index("bool setRelay(int pin, bool on) {")]+fn
pre=r"""
#include <cassert>
#include <cstdint>
#include <cstdio>
#define BIT(x) (1u<<(x))
#define LOW 0
#define HIGH 1
const int PTT_MONITOR_PIN=17;
bool restoringHvAfterReset=false,pttMonitorReady=true,pttCommandActive=false;
int injectPtt=0;
struct Mux{}; Mux protectionMux;
volatile uint64_t firstTripUs=0;
struct PeakMock { bool cleared=false; void clear(){cleared=true;} } protectionPeaks;
namespace ProtectionTask {
bool failed = false, ready = true;
bool resetReadyLocked(uint32_t) { return ready; }
void resetPeaksLocked() { protectionPeaks.clear(); }
}

uint32_t protectionGeneration=3, nowMs=1000; volatile uint8_t pendingProtectionIsrReasons=0, protectionIsrReasons=1;
bool protectionInterruptsReady=true,protectionLatched=true,criticalUnknown=false;
uint16_t criticalCauses=1;
int protectionInterruptCore=0, core=0, level16=HIGH;
const int INA_CRITICAL_PIN=16,RELAY_3000V_TO_TUBE_PIN=42,RELAY_PTT_AVAILABLE_PIN=15;
struct G{uint32_t status=0,in=~0u;struct{uint32_t val=0,in1=~0u;}status1; struct{uint32_t val=~0u;}in1;}GPIO;
enum AmpState{AMP_OFF,AMP_SOFTSTART,AMP_WARMUP,AMP_READY,AMP_COOLING}; AmpState ampState=AMP_READY;
bool relayHv=false,relayPttAvailable=false; int errors=0,on=0,lastStatus=0,enterCount=0,injectEnter=0; bool injectOnRestore=false; const char*lastError=0;
void sendError(int status,const char*x){errors++;lastStatus=status;lastError=x;} void sendState(){} void appLogPrintf(const char*,...){}
int xPortGetCoreID(){return core;} uint32_t millis(){return nowMs;} int digitalRead(int p){assert(p==16);return level16;}
struct MeasurementValue{float value;bool valid;uint32_t sampledAt;};
struct Meas{MeasurementValue a{100,true,1000},s{10,true,1000};bool ar=true,sr=true;
 MeasurementValue anode()const{return a;} MeasurementValue screenRaw()const{return s;}
 bool anodeLimitReady()const{return ar;}bool screenLimitReady()const{return sr;}} measurements;
struct Cal{float anodeOffset=0,screenOffset=0,screenIdle=0;uint32_t idleValid=1;}measurementCalibration;
void portENTER_CRITICAL(Mux*){++enterCount;if(enterCount==injectPtt)GPIO.in&=~BIT(17);if(enterCount==injectEnter){++protectionGeneration;pendingProtectionIsrReasons=1;}} void portEXIT_CRITICAL(Mux*){}
bool setRelay(int p,bool v){if(p==42&&v){on++;if(injectOnRestore){++protectionGeneration;pendingProtectionIsrReasons=1;GPIO.status|=BIT(16);injectOnRestore=false;}}if(p==15)relayPttAvailable=v;return true;}
void updatePtt(){setRelay(15,true);}
"""
tests=r"""
void reset(){injectPtt=0;pttMonitorReady=true;pttCommandActive=false;protectionPeaks.cleared=false;protectionInterruptsReady=true;protectionLatched=true;criticalUnknown=false;
 protectionGeneration=3;pendingProtectionIsrReasons=0;protectionIsrReasons=1;criticalCauses=1;
 level16=HIGH;core=protectionInterruptCore=0;nowMs=1000;GPIO=G{};ampState=AMP_READY;relayHv=false;on=errors=lastStatus=enterCount=injectEnter=0;injectOnRestore=false;
 measurements.a={100,true,1000};measurements.s={10,true,1000};measurements.ar=measurements.sr=true;measurementCalibration={0,0,0,1};}
void reject(){handleProtectionReset();assert(errors==1&&protectionLatched&&on==0);}
int main(){
 reset();protectionLatched=false;protectionIsrReasons=0;criticalCauses=0;
 handleProtectionReset();
 assert(errors==1&&lastStatus==409&&on==0&&!relayHv&&!relayPttAvailable);
 reset();protectionLatched=false;protectionIsrReasons=0;criticalCauses=0;relayHv=true;
 handleProtectionReset();
 assert(errors==1&&lastStatus==409&&on==0&&relayHv&&!relayPttAvailable);
 assert(!protectionPeaks.cleared); firstTripUs=123;
 reset();GPIO.in&=~BIT(17);reject();assert(lastStatus==409&&!protectionPeaks.cleared);
 reset();GPIO.status=BIT(17);reject();
 reset();pttMonitorReady=false;reject();
 reset();pttCommandActive=true;reject();
 reset();injectPtt=2;reject();
 reset();injectPtt=3;handleProtectionReset();
 assert(lastStatus==409 && !relayHv && !relayPttAvailable && protectionLatched);
 assert(criticalCauses==1 && firstTripUs==123 && !protectionPeaks.cleared);
 reset(); ProtectionTask::failed=true; reject(); assert(lastStatus==503 && !protectionPeaks.cleared);
 ProtectionTask::failed=false;
 reset(); ProtectionTask::ready=false; reject(); assert(!protectionPeaks.cleared);
 ProtectionTask::ready=true;
 reset();measurements.a.sampledAt=500;measurements.s.sampledAt=500;handleProtectionReset();assert(!protectionLatched&&relayHv);
 assert(protectionPeaks.cleared&&firstTripUs==0);
 reset();measurements.a.sampledAt=499;reject();
 reset();measurements.s.sampledAt=499;reject();
 reset();measurements.a.valid=false;reject();reset();measurements.ar=false;reject();
 reset();measurements.s.valid=false;reject();reset();measurements.sr=false;reject();
 reset();measurementCalibration.idleValid=0;measurements.s.valid=false;measurements.sr=false;handleProtectionReset();assert(!protectionLatched);
 reset();measurements.a.value=900;measurements.s.value=69.999f;handleProtectionReset();assert(!protectionLatched);
 reset();measurements.a.value=900.01f;reject();
 reset();measurements.s.value=70;reject();
 reset();measurementCalibration.screenIdle=30;measurements.s.value=100;reject();
 reset();measurements.s.value=80;reject();
 reset();level16=LOW;reject();
 reset();pendingProtectionIsrReasons=1;reject();reset();core=1;reject();
 reset();ampState=AMP_WARMUP;handleProtectionReset();assert(!protectionLatched&&!relayHv&&on==0);
 reset();criticalCauses=0;measurementCalibration.idleValid=0;measurements.ar=false;measurements.a.valid=false;
 reject();
 reset();injectEnter=2;handleProtectionReset();
 assert(errors==1&&lastStatus==409&&protectionLatched&&criticalCauses==1&&pendingProtectionIsrReasons==1&&on==0);
 reset();injectOnRestore=true;handleProtectionReset();
 assert(errors==1&&lastStatus==409&&protectionLatched&&!relayHv&&relayPttAvailable==false);
 assert(pendingProtectionIsrReasons==1&&GPIO.status==BIT(16)&&on==1);
 puts("Stage 05 reset checks passed, including pre-clear and post-restore event races");
}
"""
with tempfile.TemporaryDirectory(prefix='stage05-') as directory:
 f=Path(directory)/'stage05.cpp'
 binary=Path(directory)/'stage05'
 f.write_text(pre+fn+'\n'+tests)
 subprocess.run(['g++','-std=c++17','-Wall','-Wextra','-Werror',str(f),'-o',str(binary)],check=True)
 subprocess.run([str(binary)],check=True)
