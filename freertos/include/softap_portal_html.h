#pragma once

namespace garadget_rtos {

inline constexpr char kSoftApPortalHtml[] = R"HTML(<!doctype html>
<html lang="en">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>Garadget Wi-Fi Setup</title>
<style>
:root{--bg:#0f172a;--card:#1e293b;--card2:#0b1220;--fg:#f1f5f9;--muted:#94a3b8;--accent:#22c55e;--danger:#ef4444;--border:#334155}
@media(prefers-color-scheme:light){:root{--bg:#f1f5f9;--card:#fff;--card2:#f8fafc;--fg:#0f172a;--muted:#475569;--accent:#16a34a;--border:#cbd5e1}}
*{box-sizing:border-box;margin:0;padding:0;font-family:system-ui,-apple-system,sans-serif}
body{background:var(--bg);color:var(--fg);min-height:100vh;padding:18px 14px;display:flex;justify-content:center}
.wrap{width:100%;max-width:440px}
.hdr{text-align:center;margin-bottom:16px}
.hdr h1{font-size:1.35rem;font-weight:700}
.hdr p{color:var(--muted);font-size:.85rem;margin-top:4px}
.card{background:var(--card);border:1px solid var(--border);border-radius:14px;padding:16px;margin-bottom:14px}
.card h2{font-size:.95rem;margin-bottom:12px;display:flex;justify-content:space-between;align-items:center}
.field{margin-bottom:12px}
label{display:block;font-size:.82rem;color:var(--muted);margin-bottom:5px}
input{width:100%;padding:10px 12px;border-radius:9px;border:1px solid var(--border);background:var(--card2);color:var(--fg);font-size:.95rem}
small{display:block;font-size:.76rem;color:var(--muted);margin-top:4px}
.net-list{max-height:210px;overflow-y:auto;border:1px solid var(--border);border-radius:10px;background:var(--card2);margin-bottom:12px}
.net{display:flex;justify-content:space-between;align-items:center;padding:10px 12px;border-bottom:1px solid var(--border);cursor:pointer;font-size:.88rem}
.net:last-child{border-bottom:none}
.net:hover,.net.sel{background:rgba(34,197,94,.16)}
.meta{color:var(--muted);font-size:.76rem}
.btn{width:100%;padding:11px;border:none;border-radius:10px;background:var(--accent);color:#fff;font-weight:700;font-size:.95rem;cursor:pointer}
.btn:disabled{opacity:.55;cursor:default}
.btn-sm{padding:6px 10px;font-size:.78rem;width:auto;background:transparent;color:var(--fg);border:1px solid var(--border)}
.btn-ghost{background:transparent;color:var(--muted);border:1px solid var(--border);margin-top:8px}
.msg{padding:10px 12px;border-radius:9px;font-size:.85rem;margin-bottom:12px;display:none}
.msg.err{display:block;background:rgba(239,68,68,.15);border:1px solid var(--danger);color:var(--fg)}
.msg.ok{display:block;background:rgba(34,197,94,.15);border:1px solid var(--accent);color:var(--fg)}
</style>
</head>
<body>
<div class="wrap">
  <div class="hdr">
    <h1>Garadget Local Setup</h1>
    <p id="devInfo">Connecting to device...</p>
  </div>
  <div id="msg" class="msg"></div>
  <div class="card">
    <h2>2.4 GHz Wi-Fi Network <button class="btn btn-sm" id="scanBtn" onclick="loadScan(true)">Rescan</button></h2>
    <div id="netList" class="net-list"><div class="net"><span class="meta">Loading nearby networks...</span></div></div>
    <div class="field">
      <label>Network Name (SSID)</label>
      <input id="ssid" maxlength="32" placeholder="Select above or type SSID">
      <small id="savedHint"></small>
    </div>
    <div class="field">
      <label>Wi-Fi Password</label>
      <input id="pass" type="password" maxlength="63" placeholder="Leave blank for open network">
    </div>
  </div>
  <div class="card">
    <h2>Web Admin Password</h2>
    <div class="field">
      <label id="apassLbl">Admin Password (8&ndash;31 ASCII characters)</label>
      <input id="apass" type="password" maxlength="31" placeholder="Enter new admin password">
      <small id="apassHint">Protects the local HTTPS/HTTP dashboard and OTA updates.</small>
    </div>
    <button class="btn" id="saveBtn" onclick="saveSetup()">Save &amp; Connect</button>
    <button class="btn btn-ghost" id="exitBtn" onclick="exitSetup()" style="display:none">Cancel &amp; Reboot to Wi-Fi</button>
  </div>
</div>
<script>
const $=id=>document.getElementById(id);
let info={hasPass:false,savedSsid:''};
function showMsg(txt,ok){const m=$('msg');m.textContent=txt;m.className='msg '+(ok?'ok':'err');}
async function loadScan(rescan){
  $('scanBtn').disabled=true;
  try{
    const r=await fetch(rescan?'/api/softap/rescan':'/api/softap/scan');
    const d=await r.json();
    info=d;
    $('devInfo').textContent=(d.apSsid||'Garadget')+' • v'+(d.ver||'?')+' • ID '+(d.id||'').slice(-8);
    if(d.savedSsid){
      $('savedHint').textContent='Currently saved: '+d.savedSsid+' (leave SSID blank to keep it)';
      $('exitBtn').style.display='block';
    }
    if(d.hasPass){
      $('apassLbl').textContent='Reset Web Admin Password (optional)';
      $('apass').placeholder='Leave blank to keep existing password';
    }else{
      $('apassLbl').textContent='Set Web Admin Password (required, 8-31 chars)';
    }
    const list=$('netList');
    if(!d.aps||!d.aps.length){
      list.innerHTML='<div class="net"><span class="meta">No 2.4 GHz networks cached — enter SSID below</span></div>';
    }else{
      list.innerHTML='';
      d.aps.forEach(a=>{
        if(!a.s)return;
        const row=document.createElement('div');
        row.className='net';
        const nm=document.createElement('span');nm.textContent=a.s;
        const mt=document.createElement('span');mt.className='meta';
        mt.textContent=a.sec+' • '+a.r+' dBm';
        row.appendChild(nm);row.appendChild(mt);
        row.onclick=()=>{
          document.querySelectorAll('.net').forEach(x=>x.classList.remove('sel'));
          row.classList.add('sel');
          $('ssid').value=a.s;
          $('pass').focus();
        };
        list.appendChild(row);
      });
    }
  }catch(e){showMsg('Failed to read scan list from device',false);}
  $('scanBtn').disabled=false;
}
async function saveSetup(){
  const ssid=$('ssid').value.trim();
  const pass=$('pass').value;
  const apass=$('apass').value;
  if(!ssid&&!info.savedSsid){showMsg('Please select or enter a Wi-Fi SSID.',false);return;}
  if(ssid&&pass.length>0&&pass.length<8){showMsg('WPA2 Wi-Fi password must be 8-63 characters (or empty for open).',false);return;}
  if(!info.hasPass&&apass.length<8){showMsg('Please set an 8-31 character Web Admin Password.',false);return;}
  if(apass.length>0&&!/^[\x20-\x7E]{8,31}$/.test(apass)){showMsg('Admin password must be 8-31 printable ASCII characters.',false);return;}
  $('saveBtn').disabled=true;
  showMsg('Saving configuration...',true);
  try{
    const r=await fetch('/api/softap/configure',{
      method:'POST',
      headers:{'Content-Type':'application/json'},
      body:JSON.stringify({ssid,pass,apass})
    });
    const d=await r.json();
    if(r.ok&&d.ok){
      showMsg('Saved! Garadget is rebooting and connecting to '+(ssid||info.savedSsid)+'. You can reconnect to your normal Wi-Fi now.',true);
    }else{
      showMsg('Error: '+(d.error||('HTTP '+r.status)),false);
      $('saveBtn').disabled=false;
    }
  }catch(e){
    showMsg('Connection lost while saving — check if Garadget rebooted onto your Wi-Fi.',false);
    $('saveBtn').disabled=false;
  }
}
async function exitSetup(){
  $('exitBtn').disabled=true;
  try{await fetch('/api/softap/exit',{method:'POST',headers:{'Content-Type':'application/json'},body:'{}'});}catch(e){}
  showMsg('Exiting setup mode and rebooting back to saved Wi-Fi...',true);
}
loadScan(false);
</script>
</body>
</html>)HTML";

}  // namespace garadget_rtos
