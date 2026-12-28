declare name "MagdaPianoforteResonance";
declare author "viceverser (https://github.com/viceverser)";
declare copyright "Copyright (c) 2026 viceverser. Engine MIT; tuning calibration CC BY 3.0.";
declare license "MIT engine; tuning calibration CC-BY-3.0";
declare version "2.0";
declare description "Shared stereo sympathetic strings and soundboard response. Runs once over the summed voices of magda_pianoforte.dsp.";

// Shared processor for magda_pianoforte.dsp.
// Input is the summed stereo piano output. No per-key MIDI state reaches a
// Faust insert, so it models an undamped string field when Pedal is down,
// not individual freely vibrating held keys when Pedal is up.
// Calibration: Alexander Holm, Salamander Grand Piano v3 (CC BY 3.0):
// https://github.com/sfzinstruments/SalamanderGrandPiano
// https://creativecommons.org/licenses/by/3.0/
// Original resonance-engine DSP is MIT licensed, Copyright (c) 2026 viceverser.
//
// Permission is hereby granted, free of charge, to any person obtaining a
// copy of this software and associated documentation files (the "Software"),
// to deal in the Software without restriction, including without limitation
// the rights to use, copy, modify, merge, publish, distribute, sublicense,
// and/or sell copies of the Software, and to permit persons to whom the
// Software is furnished to do so, subject to the following conditions:
//
// The above copyright notice and this permission notice shall be included in
// all copies or substantial portions of the Software.
//
// THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
// IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
// FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL
// THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR
// OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE,
// ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR
// OTHER DEALINGS IN THE SOFTWARE.
//
// MAGDA port: the controls share the voice's slots. Soundboard, Duplex and
// Width are scaled so the voice's defaults land on this stage's own.

import("stdfaust.lib");

pedal = hslider("Sustain [idx:0]",0,0,1,0.01);
stiffness = hslider("Stiffness [idx:6]",1,0.45,1.75,0.01);
stretch = hslider("Stretch [idx:7]",0.65,0,1,0.01);
duplex = hslider("Duplex [idx:10]",0.24,0,1,0.01) * (0.20/0.24);
boardAmount = hslider("Soundboard [idx:11]",0.40,0,1,0.01) * (0.23/0.40);
width = min(1, hslider("Width [idx:12]",0.62,0,1,0.01) * (0.68/0.62));
sympathetic = hslider("Sympathetic [idx:14]",0.45,0,1,0.01);

clip(a,b,x) = max(a,min(b,x));
lerp(a,b,t) = a+(b-a)*t;
openPedal = pedal : si.smooth(exp(-1/(0.012*ma.SR)));
sym = sympathetic : si.smoo;
body = boardAmount : si.smoo;
dup = duplex : si.smoo;
nToF(n) = 440*pow(2,(n-69)/12);
keyLookup(w,n) = lerp(rdtable(w,a),rdtable(w,min(29,a+1)),p-a)
with {p=clip(0,29,(n-21)/3.0);a=int(p);};
tuned(n) = nToF(n)*pow(2,stretch*keyLookup(stretchTable,n)/1200.0);
inharmonic(n) = exp(keyLookup(logBTable,n))*stiffness;

pan(p) = _ <: *(sqrt(0.5*(1-p))),*(sqrt(0.5*(1+p)));
position(n,offset) = clip(-.92,.92,width*((n-64)/52.0+offset));

// Complex resonator excited by the actual mix: normalized on-resonance gain,
// smooth pedal damping, and robust numerical behavior for A0's small angle.
resonator(f,t60Open,t60Closed,damp) = rot ~ (_,_) : _,!
with {
    omg = 2*ma.PI*min(.46*ma.SR,f)/ma.SR;
    rOpen = exp(-6.907755/(ma.SR*t60Open));
    rClosed = exp(-6.907755/(ma.SR*t60Closed));
    r = lerp(rOpen,rClosed,damp);
    a = r*cos(omg);
    b = r*sin(omg);
    norm = 2*(1-rOpen)*clip(0,1,(.475*ma.SR-f)/(.045*ma.SR));
    rot(x,y,input) = a*x-b*y+norm*input, b*x+a*y;
};

damper(n) = (1-openPedal)*(1-clip(0,1,(n-87)/3));
T(n) = 1.1+3.3*pow(65/max(65,nToF(n)),.45);
string(n) = resonator(tuned(n),T(n),.085,damper(n)) :
           *(0.15*sym*clip(.35,1,1.25-nToF(n)/6500)) : pan(position(n,0));
second(n) = resonator(tuned(n)*2*sqrt((1+4*inharmonic(n))/(1+inharmonic(n))),
                     .76*T(n),.063,damper(n)) :
           *(0.062*sym) : pan(position(n,.095));
duplexMode(n) = resonator(tuned(n)*3.006*sqrt(1+9*inharmonic(n)),
                         1.1,.30,0) :
                *(0.030*dup) : pan(position(n,-.12));
resonanceField = _ <: par(i,88,string(i+21)),
                       par(i,44,second(21+2*i)),
                       par(i,16,duplexMode(54+3*i)) :> _,_;

// Broad, low-gain acoustic board response. Since the dry piano is calibrated
// to close-mic recordings, this only adds shared/diffuse radiation.
boardMode(i) = resonator(f,.045+.006*i,.045+.006*i,0)
               : *(body*(.060-.003*i)) : pan(width*.38*sin(1.37*i))
with {f=rdtable(waveform{88.0,112.0,146.0,193.0,246.0,316.0,425.0,590.0,830.0,1220.0},i);};
boardField = _ <: par(i,10,boardMode(i)) :> _,_;
wet = _,_ : + : *(0.5) : fi.highpass(1,24) : fi.lowpass(1,11600)
      <: resonanceField,boardField :> _,_
      : par(i,2,fi.highpass(1,18));

process = _,_ <: _,_,wet :> _,_;

logBTable = waveform{
  -8.1531935,-8.3054201,-8.5754936,-9.1455231,-9.3729662,-9.2725079,-9.2425715,-9.2932292,-9.2623195,-9.1210926,-8.9607231,-8.6802827,-8.4261210,-8.1512001,-7.9054476,-7.6116257,
  -7.3752811,-7.1110872,-6.8549257,-6.6341233,-6.3617577,-6.1064341,-5.7990979,-5.5065488,-5.2165531,-5.1672100,-4.9739416,-4.5941481,-4.3308337,-4.1288900
};
stretchTable = waveform{
  -25.4166,-23.5126,-18.1354,-12.4745,-9.3299,-8.6955,-7.2931,-5.6744,-4.5949,-4.8400,-4.6486,-4.3152,-2.6055,-1.8084,-1.7806,-1.7900,
  0.0000,1.6079,2.4593,3.8297,5.9055,7.7999,9.6584,11.5112,13.2780,17.7154,19.8061,22.3222,23.6982,23.8366
};
