#include "dashboard_assets.h"

const char* dashboardIndexHtml() {
    return R"HTML(<!doctype html>
<html lang="en">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>Barn water monitor</title>
<style>
:root{color-scheme:dark;--bg:#101820;--panel:#1b2933;--muted:#a9bac5;--green:#47d7a0;--blue:#69b9ff;--amber:#ffc857;--red:#ff6677}
*{box-sizing:border-box}body{margin:0;background:var(--bg);color:#f4f8fa;font:16px system-ui,sans-serif}
main{max-width:1100px;margin:auto;padding:28px 20px 48px}header{display:flex;justify-content:space-between;align-items:center;gap:12px}
h1{font-size:clamp(1.5rem,4vw,2.4rem);margin:0}small,.muted{color:var(--muted)}
.banner{margin:24px 0;padding:16px 20px;border-radius:12px;background:#183c34;font-size:1.15rem;font-weight:700}
.banner.flowing{background:#493b18}.banner.alert{background:#512630}
.hero,.cards{display:grid;gap:14px}.hero{grid-template-columns:1fr 1fr}.cards{grid-template-columns:repeat(3,1fr);margin:16px 0}
.card{background:var(--panel);padding:20px;border-radius:14px;min-width:0}.hero .value{font-size:clamp(2rem,7vw,4rem);font-weight:750;line-height:1.1;margin:8px 0}
.cards .value{font-size:1.45rem;font-weight:700;margin-top:8px;overflow-wrap:anywhere}
#sdError{display:block;min-height:2.4em;margin-top:8px;font-size:.8rem}
section{background:var(--panel);padding:20px;border-radius:14px;margin-top:16px}section h2{margin:0 0 16px;font-size:1.1rem}
#flowChart{display:block;width:100%;height:230px}.days{display:grid;grid-template-columns:repeat(7,1fr);gap:8px}.day{padding:10px;background:#263743;border-radius:8px}.day b{display:block;margin-top:5px}
footer{margin-top:16px;color:var(--muted);font-size:.9rem}
@media(max-width:680px){main{padding:20px 14px}.hero{grid-template-columns:1fr}.cards{grid-template-columns:repeat(2,1fr)}.days{grid-template-columns:repeat(2,1fr)}}
</style>
</head>
<body><main>
<header><h1>Barn water monitor</h1><label><small>Refresh every
 <select id="refreshInterval" aria-label="Dashboard refresh interval">
  <option value="2000" selected>2 seconds</option>
  <option value="4000">4 seconds</option>
 </select>
</small></label></header>
<div id="banner" class="banner">Connecting to monitor…</div>
<div class="hero">
 <article class="card"><div class="muted">CURRENT FLOW</div><div id="flow" class="value">--</div><div class="muted">liters per minute</div><small id="flowSensorState" role="status"></small></article>
 <article class="card"><div class="muted">PRESSURE</div><div id="pressure" class="value">--</div><div class="muted">PSI</div><small id="pressureRaw" role="status"></small><small id="pressureError" role="status"></small></article>
 <article class="card"><div class="muted">TODAY'S TOTAL</div><div id="today" class="value">--</div><div class="muted">liters</div></article>
</div>
<div class="cards">
 <article class="card"><div class="muted">LIFETIME</div><div id="lifetime" class="value">--</div><div class="muted">liters</div></article>
 <article class="card"><div class="muted">LAST SAMPLE</div><div id="updated" class="value">--</div></article>
 <article class="card"><div class="muted">NETWORK</div><div id="wifi" class="value">--</div></article>
 <article class="card"><div class="muted">SD CARD</div><div id="sd" class="value">--</div><small id="sdError" role="status"></small></article>
 <article class="card"><div class="muted">UPTIME / BOOT</div><div id="uptime" class="value">--</div></article>
</div>
<section><h2>Flow history <select id="range" aria-label="History range"><option value="1h">Last hour</option><option value="24h">Last 24 hours</option><option value="14d">Last 14 days</option></select></h2><small id="historyError" role="status"></small><canvas id="flowChart" aria-label="Water flow history"></canvas></section>
<section><h2>Daily totals · 14 days</h2><div id="days" class="days"></div></section>
<footer>Firmware <span id="firmware">--</span></footer>
</main>
<script src="/chart.js"></script>
<script>
const measurement=n=>{if(n===null||n===undefined||n==='')return'--';const v=Number(n);return Number.isFinite(v)?Number(v.toFixed(3)).toString():'--'};
async function getData(apiPath,previewPath){let r=await fetch(apiPath);if(r.status===404)r=await fetch(previewPath);if(!r.ok)throw Error('dashboard request failed');return r.json()}
let statusRefreshInProgress=false;
let historyRefreshInProgress=false;
let refreshTimer;
async function refreshHistory(){if(historyRefreshInProgress)return;historyRefreshInProgress=true;const range=document.querySelector('#range').value;try{
 const preview=range==='1h'?'/history-1h.json':range==='24h'?'/history-24h.json':'/history.json';
 const h=await getData('/api/history?range='+range,preview);
 if(range!==document.querySelector('#range').value)return;
 document.querySelector('#historyError').textContent='';
 WaterChart.draw(document.querySelector('#flowChart'),h?(h.points||[]):[]);
 document.querySelector('#days').innerHTML=h?(h.daily_totals||[]).map(d=>'<div class="day">'+d.date+'<b>'+measurement(d.volume_l)+ ' L</b></div>').join(''):'';
 }catch(_){document.querySelector('#historyError').textContent='Flow history unavailable — check SD card or reconnect the monitor';}finally{historyRefreshInProgress=false;}}
async function refreshStatus(){if(statusRefreshInProgress)return;statusRefreshInProgress=true;try{
 const s=await getData('/api/status','/status.json');
 document.querySelector('#flow').textContent=measurement(s.flow_rate_lpm);
 document.querySelector('#flowSensorState').textContent=s.sensor_error||(s.sensor_status==='not_detected'?'No pulses yet — sensor presence unconfirmed':s.sensor_status==='detected'?'Flow pulses detected since startup':'');
 document.querySelector('#pressure').textContent=s.pressure_status==='fault'?'FAULT':measurement(s.pressure_psi);
 document.querySelector('#pressureRaw').textContent=s.pressure_adc_raw===null?'':`ADC raw: ${measurement(s.pressure_adc_raw)} / 4095`;
 document.querySelector('#pressureError').textContent=s.pressure_error||'';
 document.querySelector('#today').textContent=measurement(s.today_liters);
 document.querySelector('#lifetime').textContent=measurement(s.lifetime_liters);
 document.querySelector('#updated').textContent=s.last_updated||'not available';
 document.querySelector('#wifi').textContent=s.wifi_status||'not reported';
 document.querySelector('#sd').textContent=s.sd_status||'unknown';
 document.querySelector('#sdError').textContent=s.sd_error||s.sd_message||'';
 document.querySelector('#uptime').textContent=measurement(s.uptime_seconds)+'s / '+measurement(s.boot_count);
 document.querySelector('#firmware').textContent=s.firmware_version;
 const b=document.querySelector('#banner'); b.className='banner'+(s.sensor_status==='unavailable'||s.sensor_status==='not_detected'||s.pressure_status==='fault'?' alert':s.leak_alert?' alert':s.flow_rate_lpm>0?' flowing':'');
 b.textContent=s.sensor_status==='unavailable'?'FLOW INPUT UNAVAILABLE — check sensor wiring':s.sensor_status==='not_detected'?'NO FLOW PULSES DETECTED — run water to verify the flow sensor':s.pressure_status==='fault'?'PRESSURE SENSOR FAULT — check sensor and divider wiring':s.leak_alert?'LEAK ALERT — sustained flow detected':s.flow_rate_lpm>0?'FLOWING — water use detected':'NORMAL — no flow detected';
 }catch(_){document.querySelector('#banner').textContent='Monitor unavailable — retrying';}finally{statusRefreshInProgress=false;}}
function setRefreshInterval(){if(refreshTimer)clearInterval(refreshTimer);const interval=Number(document.querySelector('#refreshInterval').value);refreshStatus();refreshHistory();refreshTimer=setInterval(()=>{refreshStatus();refreshHistory()},interval)}
document.querySelector('#range').addEventListener('change',refreshHistory);document.querySelector('#refreshInterval').addEventListener('change',setRefreshInterval);setRefreshInterval();
</script></body></html>)HTML";
}

const char* dashboardChartJs() {
    return R"JS(/* BarnWaterChart 1.0.0 — local, pinned SVG-free canvas renderer. */
window.WaterChart={draw(canvas,points){
 const ratio=window.devicePixelRatio||1,box=canvas.getBoundingClientRect(),w=Math.max(1,box.width),h=Math.max(1,box.height);
 canvas.width=w*ratio;canvas.height=h*ratio;const c=canvas.getContext('2d');c.scale(ratio,ratio);
 const pad={l:48,r:12,t:12,b:28},cw=w-pad.l-pad.r,ch=h-pad.t-pad.b;
 const vals=points.map(p=>Number(p.flow_lpm)||0),max=Math.max(1,...vals),color=getComputedStyle(document.documentElement).getPropertyValue('--blue').trim()||'#69b9ff';
 c.font='12px system-ui';c.strokeStyle='#40515c';c.fillStyle='#a9bac5';c.lineWidth=1;
 for(let i=0;i<=4;i++){const y=pad.t+ch*i/4;c.beginPath();c.moveTo(pad.l,y);c.lineTo(w-pad.r,y);c.stroke();c.fillText(Number((max*(1-i/4)).toFixed(3)).toString(),4,y+4)}
 if(!vals.length)return;c.strokeStyle=color;c.lineWidth=2.5;c.beginPath();
 vals.forEach((v,i)=>{const x=pad.l+(vals.length===1?cw/2:i*cw/(vals.length-1)),y=pad.t+ch*(1-v/max);if(i===0)c.moveTo(x,y);else c.lineTo(x,y)});c.stroke();
 c.fillStyle='#a9bac5';c.fillText(points[0].timestamp||'',pad.l,h-5);const last=points[points.length-1];const label=(last.timestamp||'');c.fillText(label,w-pad.r-c.measureText(label).width,h-5)
}};
)JS";
}
