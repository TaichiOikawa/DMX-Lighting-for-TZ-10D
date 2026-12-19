#pragma once

static const char DASHBOARD_HTML[] PROGMEM = R"rawliteral(<!DOCTYPE html>
<html lang="ja"><head>
<meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1">
<title>Lighting Controller</title>
<style>
*{box-sizing:border-box}
body{margin:0;padding:12px;background:#14161a;color:#e6e8eb;font:14px/1.6 system-ui,sans-serif}
h1{font-size:18px;margin:4px 0 12px}
h2{font-size:14px;margin:0 0 8px;color:#9aa4b2;font-weight:600}
.card{background:#1d2026;border:1px solid #2c313a;border-radius:8px;padding:12px;margin-bottom:12px;max-width:640px}
table{width:100%;border-collapse:collapse}
td{padding:2px 0}td:first-child{color:#9aa4b2;width:40%}
input{background:#14161a;border:1px solid #3a414d;color:#e6e8eb;border-radius:5px;padding:7px 9px;width:100%;font:inherit}
label{display:block;margin-bottom:8px}
label span{display:block;color:#9aa4b2;font-size:12px;margin-bottom:3px}
button{background:#2f6feb;border:0;color:#fff;border-radius:5px;padding:8px 14px;font:inherit;cursor:pointer}
button.sub{background:#3a414d}
button:disabled{opacity:.5;cursor:default}
.msg{min-height:20px;font-size:12px;margin:8px 0 0}
.ok{color:#4ec97a}.err{color:#ef6f6f}
.row{display:flex;align-items:center;gap:8px;margin-bottom:3px}
.row b{width:74px;font-weight:400;color:#9aa4b2;font-size:12px;flex:none}
.row em{width:34px;text-align:right;font-style:normal;font-variant-numeric:tabular-nums;flex:none}
.bar{flex:1;height:9px;background:#14161a;border-radius:5px;overflow:hidden}
.bar i{display:block;height:100%;background:#2f6feb;transition:width .12s}
.bar i.st{background:#e0a72f}
.note{color:#9aa4b2;font-size:12px;margin:8px 0 0}
#conn{float:right;font-size:12px}
</style></head><body>
<h1>Lighting Controller <span id="conn"></span></h1>

<div class="card"><h2>ステータス</h2>
<table>
<tr><td>運転モード</td><td id="s_devmode">-</td></tr>
<tr><td>接続モード</td><td id="s_net">-</td></tr>
<tr><td>SSID</td><td id="s_ssid">-</td></tr>
<tr><td>IP アドレス</td><td id="s_ip">-</td></tr>
<tr><td>電波強度</td><td id="s_rssi">-</td></tr>
<tr><td>ユニバース</td><td id="s_uni">-</td></tr>
<tr><td>開始アドレス</td><td id="s_start">-</td></tr>
<tr><td>受信 FPS</td><td id="s_in">-</td></tr>
<tr><td>出力 FPS</td><td id="s_out">-</td></tr>
</table></div>

<div class="card"><h2>DMX モニタ</h2><div id="mon"></div></div>

<div class="card"><h2>DMX 設定</h2>
<form id="fdmx">
<label><span>ユニバース (0-32767)</span><input name="universe" type="number" min="0" max="32767" required></label>
<label><span>開始アドレス (1-502)</span><input name="start" type="number" min="1" max="502" required></label>
<button>保存</button>
</form>
<p class="msg" id="mdmx"></p>
<p class="note">保存すると再起動なしで即時反映されます。</p>
</div>

<div class="card"><h2>WiFi 設定</h2>
<form id="fwifi">
<label><span>SSID</span><input name="ssid" maxlength="32" required></label>
<label><span>パスワード</span><input name="password" type="password" maxlength="63" placeholder="変更しない場合は空欄"></label>
<button>保存して再起動</button>
</form>
<p class="msg" id="mwifi"></p>
</div>

<div class="card"><h2>設定用アクセスポイント</h2>
<p id="apstate">-</p>
<button class="sub" id="apon">AP を起動</button>
<button class="sub" id="apoff">AP を停止</button>
<p class="msg" id="map"></p>
<p class="note">AP は Art-Net 受信と無線を共有するため、受信の取りこぼしが増えます。
設定が済んだら停止してください。無操作が続くと自動で停止します。</p>
</div>

<div class="card"><h2>本体</h2>
<button class="sub" id="rb">再起動</button>
<p class="msg" id="mrb"></p>
</div>

<script>
var $=function(s){return document.querySelector(s)};
var apActive=false, primed=false;

function post(url,data,el,okMsg){
  var m=$(el); m.className='msg'; m.textContent='送信中...';
  return fetch(url,{method:'POST',headers:{'Content-Type':'application/x-www-form-urlencoded'},body:data})
    .then(function(r){return r.json().then(function(j){return {ok:r.ok,j:j}})})
    .then(function(res){
      m.className='msg '+(res.ok?'ok':'err');
      m.textContent=res.ok?(okMsg||'保存しました'):(res.j.error||'エラー');
      return res.ok;
    })
    .catch(function(){ m.className='msg err'; m.textContent='通信に失敗しました'; return false; });
}

function bars(d){
  var mon=$('#mon'), n=d.ch.length;
  if(mon.children.length!==n){
    var h='';
    for(var i=0;i<n;i++){
      var last=(i===n-1);
      h+='<div class="row"><b>'+(last?'ストロボ':'CH '+(i+1))+'</b>'
       + '<div class="bar"><i class="'+(last?'st':'')+'"></i></div><em></em></div>';
    }
    mon.innerHTML=h;
  }
  for(var k=0;k<n;k++){
    var row=mon.children[k];
    row.querySelector('b').textContent=(k===n-1?'ストロボ':'CH '+(k+1))+' ('+(d.start+k)+')';
    row.querySelector('i').style.width=(d.ch[k]*100/255)+'%';
    row.querySelector('em').textContent=d.ch[k];
  }
}

function render(d){
  $('#conn').textContent='';
  $('#s_devmode').textContent=(d.mode==='usb'?'1: USB-DMX（AP で設定）':'2: Art-Net');
  $('#s_net').textContent=(d.net==='ap'?'AP':'ルーターに接続');
  $('#s_ssid').textContent=d.ssid;
  $('#s_ip').textContent=d.ip;
  $('#s_rssi').textContent=(d.net==='ap'?'-':d.rssi+' dBm');
  $('#s_uni').textContent=d.universe;
  $('#s_start').textContent=d.start;
  $('#s_in').textContent=d.in_fps;
  $('#s_out').textContent=d.out_fps;
  bars(d);
  // 入力欄は初回ポーリング時だけ現在値を流し込む。以降は 0.5 秒ごとの
  // ポーリングで上書きしない（入力途中の文字とカーソル位置が消えるため）。
  // 保存に成功したときだけ primed を戻して再同期する。
  if(!primed){
    primed=true;
    $('#fdmx').universe.value=d.universe;
    $('#fdmx').start.value=d.start;
    $('#fwifi').ssid.value=d.ssid;
  }
  apActive=d.ap;
  $('#apstate').textContent=d.ap?('起動中 — http://'+d.ap_ip+'/  SSID: '+d.ap_ssid):'停止中';
  $('#apon').disabled=d.ap; $('#apoff').disabled=(!d.ap||d.mode==='usb');
}

function poll(){
  fetch('/api/status',{cache:'no-store'})
    .then(function(r){return r.json()})
    .then(render)
    .catch(function(){ $('#conn').textContent='● 切断'; $('#conn').className='err'; })
    .then(function(){ setTimeout(poll,500) });
}

$('#fdmx').addEventListener('submit',function(e){
  e.preventDefault();
  var b='universe='+encodeURIComponent(this.universe.value)+'&start='+encodeURIComponent(this.start.value);
  post('/api/dmx',b,'#mdmx','保存しました（即時反映）')
    .then(function(ok){ if(ok) primed=false; });
});
$('#fwifi').addEventListener('submit',function(e){
  e.preventDefault();
  var b='ssid='+encodeURIComponent(this.ssid.value)+'&password='+encodeURIComponent(this.password.value);
  post('/api/wifi',b,'#mwifi','保存しました。まもなく再起動します');
});
$('#apon').addEventListener('click',function(){ post('/api/ap','enable=1','#map','AP を起動しました'); });
$('#apoff').addEventListener('click',function(){ post('/api/ap','enable=0','#map','AP を停止しました'); });
$('#rb').addEventListener('click',function(){ post('/api/reboot','','#mrb','再起動します'); });

poll();
</script></body></html>)rawliteral";
