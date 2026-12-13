// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// Measurement tool for the protection levels of docs/KAALM-LEVELS.md, run by hand: not a test and not built by CMake.
// Times 16 kbit/s payload layouts that are not profiles yet. Two threads.
//   thr axisBits kb carriers fading(0/1) trials              C/N (in the channel width) at which a superframe decodes
//   acq axisBits kb carriers core snr fading(0/1) trials     how well the first `core` carriers of the preamble are found
#include "dect2/kaalm/generator.h"
#include "dect2/kaalm/receiver.h"
#include "tests/kaalm/hf_channel.h"
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <algorithm>
#include <numeric>
#include <thread>
using namespace dect2::kaalm; using namespace kaalmtest;
template<class F> void par(int n,F f){std::atomic<int> k{0};auto w=[&]{int j;while((j=k++)<n)f(j);};std::thread a(w);w();a.join();}
BroadcastProfile cand(int a,int kb,int K){auto p=profileWithFamily(widthProfileId(1,3,SignalVariant::Strong),CodeFamily::Strong);p.levels[0]={a,kb};p.numCarriers=K;p.firstCarrier=13;p.pilotDx=16;p.sampleRate=variantSampleRate(K);p.shaped64=a==3&&kb>=17;return p;}
int main(int ac,char**av){ auto p=cand(atoi(av[2]),atoi(av[3]),atoi(av[4]));auto c=ofdmConfigFor(p);double band=p.channelHz();OfdmModulator mod(c);MultilevelMapper m(p,0);size_t ib=computeBudget(p).slots[0].infoBytes;
 auto sig=[&](int t,std::vector<uint8_t>&inf){Rng r(5000+t);inf.resize(ib);for(auto&x:inf)x=(uint8_t)(r.next()>>20);std::vector<uint8_t> b(mod.layout().bitsPerFrame(),0);m.encode({inf},b);return mod.modulateFrame(b);};
 if(!strcmp(av[1],"thr")){int fd=atoi(av[5]),N=atoi(av[6]);OfdmReceiver rx(c);std::vector<double> T(N);
  par(N,[&](int t){std::vector<uint8_t> inf;auto x=sig(t,inf);double e=0;for(float v:x)e+=(double)v*v;e/=x.size();const int pad=4096;std::vector<float> y(pad,0.f);y.insert(y.end(),x.begin(),x.end());y.insert(y.end(),pad,0.f);
   Watterson w;w.fs=c.fs;w.fading=fd;Rng q(90000+t);y=applyChannel(y,w,200,band,q,e);std::vector<float> g(y.size());Rng ng(777+t);for(auto&v:g)v=(float)ng.gauss();
   auto ok=[&](double s){auto z0=y;double sd=std::sqrt(e*(c.fs/2/band)/std::pow(10,s/10));for(size_t i=0;i<y.size();i++)z0[i]+=(float)sd*g[i];auto z=analyticSignal(z0.data(),z0.size());auto fr=rx.demodulateFrame(z,pad,0);SlotDecodeOptions o;auto d=decodeSlotLevels(m,fr,1,o,[&](const OfdmAid&a){return rx.demodulateFrameAided(z,pad,0,a);});return d.ok[0]&&d.lv[0].infoBytes==inf;};
   double lo=-4,hi=fd?42:26;while(hi-lo>0.1){double md=(lo+hi)/2;(ok(md)?hi:lo)=md;}T[t]=(lo+hi)/2;});
  std::sort(T.begin(),T.end());printf("%db kb%d K%d %.2f kHz %s N%d: median %.2f, 90%% %.2f, 95%% %.2f dB C/N\n",c.bitsPerCell,p.levels[0].kb,p.numCarriers,band/1e3,fd?"fading+echo":"noise",N,T[N/2],T[N*9/10],T[N*19/20]);
 } else {int core=atoi(av[5]);double snr=atof(av[6]);int fd=atoi(av[7]),N=atoi(av[8]);auto cc=c;cc.numCarriers=core;cc.centerHz=(p.firstCarrier+core*.5)*c.fs/c.fftSize;OfdmReceiver rx(cc);std::vector<double> R(N);std::atomic<int> right{0};
  par(N,[&](int t){std::vector<uint8_t> inf,i2;auto a=sig(t,inf),b=sig(t+9999,i2);double e=0;for(float v:a)e+=(double)v*v;e/=a.size();size_t half=a.size()*3/5;std::vector<float> y(a.end()-half,a.end());y.insert(y.end(),b.begin(),b.begin()+half);
   Watterson w;w.fs=c.fs;w.fading=fd;Rng q(90000+t);y=applyChannel(y,w,snr,band,q,e);auto z=analyticSignal(y.data(),y.size());auto r=rx.acquire(z);R[t]=r.rank;if(r.found&&std::labs((long)r.frameStart-(long)half)<c.cpLen&&std::fabs(r.cfoHz)<12)right++;});
  std::sort(R.begin(),R.end());printf("preamble %d of K%d at %.1f dB %s: right place %d/%d, rank 5%% %.1f median %.1f, above 4.5: %d\n",core,p.numCarriers,snr,fd?"fading+echo":"noise",(int)right,N,R[N/20],R[N/2],(int)std::count_if(R.begin(),R.end(),[](double v){return v>=4.5;}));}
}
