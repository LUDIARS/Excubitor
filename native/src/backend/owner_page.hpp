// Domain: local-control
#pragma once
#include <string>
namespace excubitor::backend {
inline std::string owner_page(const std::string& nonce,const std::string& cr,const std::string& site,
                              const std::string& origin) {
    return R"HTML(<!doctype html><html lang="ja"><meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1"><title>Excubitor | 親の初回設定</title>
<style nonce=")HTML"+nonce+R"HTML(">
body{font:17px/1.7 system-ui;color:#183641;background:#eff5f5;margin:0}
main{max-width:34rem;margin:9vh auto;padding:1.6rem}h1{font-size:1.65rem;line-height:1.4}
strong{color:#126e63}bdi{overflow-wrap:anywhere}button{font:inherit;color:white;background:#116155;
border:0;border-radius:.6rem;padding:.7rem 1.1rem;cursor:pointer}button:disabled{background:#45656d}
</style><main><strong>Excubitor</strong><h1>親 Concordia の初回設定</h1>
<p>拠点 <bdi>)HTML"+site+R"HTML(</bdi> で org を登録します。親の設定はローカル優先になります。</p>
<p>本人確認先 <bdi>)HTML"+cr+R"HTML(</bdi></p>
<button id="open" disabled>本人確認を始める</button>
<p role="status" id="state">本人確認画面で2回の承認が必要です。自動起動は行いません。</p></main>
<script nonce=")HTML"+nonce+R"HTML(">
'use strict';
(()=>{
const site=')HTML"+site+"',cr='"+cr+"',origin='"+origin+R"HTML(';
const button=document.getElementById('open'),state=document.getElementById('state');
if(self!==top||window.opener||!isSecureContext||location.href!==origin+'/approval')return;
let popup,port,flow,first,timer,request,phase='idle';
const uuid=x=>typeof x==='string'&&/^[a-f0-9]{8}-[a-f0-9]{4}-4[a-f0-9]{3}-[89ab][a-f0-9]{3}-[a-f0-9]{12}$/.test(x);
function end(ok=false){
 phase='closed';clearTimeout(timer);request?.abort();port?.close();port=null;
 state.textContent=ok?'保存を確認しました。親は起動しません。':'停止しました。再送せず監査記録を確認してください。';
}
function timeout(ms){clearTimeout(timer);timer=setTimeout(()=>end(),ms)}
window.addEventListener('pagehide',()=>end());
window.addEventListener('message',e=>{
 if(!popup||popup.closed||e.source!==popup||e.origin!==cr||phase!=='waiting')return;
 const d=e.data;
 if(e.ports.length!==1||d?.type!=='cernere.concordia.connect'||d.site!==site||!uuid(d.id)||Object.keys(d).length!==3)return end();
 flow=d.id;port=e.ports[0];phase='authorize-concordia-mode';timeout(120000);
 port.onmessageerror=()=>end();
 port.onmessage=async event=>{
   try{
     const data=event.data,op=phase;
     if(popup.closed||event.ports.length||!['authorize-concordia-mode','bind-concordia-mode'].includes(op)||
        data?.type!=='cernere.concordia.grant'||Object.keys(data).length!==5||data.site!==site||data.op!==op||
        !uuid(data.id)||data.id===flow||data.id===first||typeof data.token!=='string'||data.token.length>8192||
        !/^v4\.public\.[A-Za-z0-9_-]+(?:\.[A-Za-z0-9_-]+)?$/.test(data.token))return end();
     const id=data.id;
     phase='sending';timeout(12000);request=new AbortController();
     const response=fetch('/approval',{method:'POST',mode:'same-origin',credentials:'same-origin',cache:'no-store',
       redirect:'error',referrerPolicy:'no-referrer',signal:request.signal,
       headers:{'Content-Type':'application/json',Authorization:'Bearer '+data.token},
       body:JSON.stringify({op,site,flow,id})});
     data.token=null;
     const r=await response;
     const ack=await r.json();
     if(phase!=='sending'||popup.closed)return end();
     const initial=op==='authorize-concordia-mode';
     const ok=r.status===200&&ack.status===200&&(initial?ack.result?.authorized===true:
         ack.result?.bound===true&&ack.result?.saved===true);
     const result=ok?(initial?{authorized:true}:{bound:true,saved:true}):{};
     port.postMessage({type:'result',site,id,op,status:r.status,result});
     if(!ok||!initial)return end(ok);
     first=id;phase='bind-concordia-mode';timeout(120000);
     state.textContent='事前認可を確認しました。本人確認画面で保存を承認してください。';
   }catch{end()}
 };
 port.postMessage({type:'ready',id:flow,site});
});
button.disabled=false;
button.onclick=e=>{
 if(!e.isTrusted||phase!=='idle')return;
 button.disabled=true;phase='waiting';timeout(180000);
 popup=window.open(cr+'/settings/concordia-approval','_blank');
 if(!popup)end();
};
})();
</script></html>)HTML";
}
}
