// Domain: http-api
#pragma once
#include "backend/web_ui.hpp"
#include "local_control/settings.hpp"

namespace excubitor::backend::ui {
inline LocalResponse settings_page() {
    auto out=page(200,R"HTML(
<style>
.panel{display:grid;grid-template-columns:2fr 3fr auto;gap:.8rem;align-items:end}
.panel label,.kv label{font-weight:600;display:grid;gap:.25rem;min-width:0}
.panel button{margin:0}.panel input,.kv input{min-width:0;width:100%;box-sizing:border-box}
.kv{display:grid;grid-template-columns:1fr 1fr auto;gap:1rem;align-items:center;padding:1rem 0;border-top:1px solid #d7e5e3}
.kv strong{font:600 .94rem monospace;overflow-wrap:anywhere}.kv small{display:block}.kv span{font-size:.9rem}
.ok{color:#00675e}.missing{color:#a33222}.badge{display:inline-block;background:#e4f3f0;border-radius:.3rem;padding:.15rem .5rem}
#notice{font-weight:600}section{min-width:0}h1{margin:.35rem 0}
@media(max-width:720px){.kv,.panel{grid-template-columns:1fr;gap:.55rem}main,nav{padding:1rem}button,input{min-height:46px}.kv button{width:100%}}
</style>
<small>サービス管理　/　起動設定</small><h1>Vault</h1>
<p>サービスを指定すると、必須項目と登録状況を確認できます。保存した設定は次回の起動時に反映されます。</p>
<article>
<form class="panel" id="open" autocomplete="off">
<label>サービスコード<input id="service" required maxlength="96" pattern="[a-z0-9\-]+" placeholder="concordia"></label>
<label>本人用の短命認可<input id="grant" required type="password" autocomplete="off" placeholder="有効期限は最長 5 分"></label>
<button>設定を表示</button></form>
<p id="notice" role="status" aria-live="polite"></p>
<section id="workspace" hidden>
<div class="panel"><label>項目を検索<input type="search" id="filter" placeholder="キー名・説明"></label>
<label>表示<select id="mode"><option value="all">すべての項目</option><option value="missing">必須の不足のみ</option></select></label>
<button id="close" class="stop">閉じる</button></div>
<div id="groups"></div></section></article>
<small>AI が変更できるのは許可された表示ラベルだけです。権限・経路は本人限定です。秘密値は再表示されません。</small>
<script src="/ui/vault.js"></script>)HTML");
    return out;
}
inline LocalResponse settings_script() {
    return {200,"text/javascript; charset=utf-8",R"JS(
'use strict';
const el=id=>document.getElementById(id);
let token='',service='',rows=[],expiry,epoch=0;
const types={
 label:['表示設定','表示ラベル ・ 許可された候補のみ'],
 authority:['権限設定','本人限定 ・ 操作権限を変更する項目'],
 routing:['経路・環境','本人限定 ・ 信頼するプロキシ'],
 environment:['経路・環境','本人限定 ・ 環境名'],
 port:['経路・環境','ポート番号 ・ catalog で予約済みの番号'],
 loopback:['経路・環境','ホスト ・ ループバック限定'],
 https:['経路・環境','公開 URL ・ 許可された HTTPS オリジン'],
 ephemeral:['実行ごとの資格','Cc から起動時に受領 ・ 保存不可'],
 secret:['秘密設定','文字列 ・ 本人のみ登録可能']};
function label(field){
 if(field.type==='secret'){
  if(/WEBAUTHN/.test(field.name))return ['認証・鍵','WebAuthn の認証設定 ・ Vault に保存'];
  if(/DATABASE|REDIS|_DB_/.test(field.name))return ['データベース','接続先と認証情報 ・ Vault に保存'];
  if(/KEY|SECRET|CERT/.test(field.name))return ['認証・鍵','鍵または証明書 ・ Vault に保存'];
 }
 return types[field.type];
}
function message(text,error=false){el('notice').textContent=text;el('notice').className=error?'missing':'ok'}
function clear(){
 epoch++;token='';service='';rows=[];clearTimeout(expiry);
 el('grant').value='';el('workspace').hidden=true;el('groups').replaceChildren();message('');
}
window.addEventListener('pagehide',clear);
el('close').onclick=clear;el('service').oninput=clear;
el('grant').onfocus=()=>{if(token)clear()};
async function send(body){
 const generation=epoch;
 const res=await fetch('/api/v1/settings',{method:'POST',credentials:'omit',cache:'no-store',
 headers:{Authorization:'Bearer '+token,'Content-Type':'application/json'},body:JSON.stringify({...body,service})});
 if(!res.ok)throw Error();
 const json=await res.json();if(generation!==epoch)throw Error();return json.result;
}
function node(parent,tag,text,cls){const n=document.createElement(tag);n.textContent=text;if(cls)n.className=cls;parent.append(n);return n}
const missing=f=>f.required&&f.effective===false;
const sources={local:'ローカル',project:'プロジェクト',peer:'本社ピア（未照会）','local-override':'ローカル上書き',runtime:'実行時',settings:'サービス設定',catalog:'catalog'};
function render(){
 const target=el('groups');target.replaceChildren();const groups=new Map();
 for(const f of rows){
  const [group,hint]=label(f);
  if(el('mode').value==='missing'&&!missing(f))continue;
  if(!(f.name+' '+group+hint).toLowerCase().includes(el('filter').value.toLowerCase()))continue;
  if(!groups.has(group)){const section=node(target,'section','');node(section,'h2',group);groups.set(group,section)}
  const row=node(groups.get(group),'form','','kv');const info=node(row,'div','');node(info,'strong',f.name);
  node(info,'small',hint);
  const state=f.registered===null?'登録未確認':f.registered?'保存済み':f.source==='catalog'&&f.effective?'既定値':'未保存';
  const binding=f.effective===null?'起動時に確認':f.effective?'実効 binding あり':f.bound?'紐付け済み・値不足':'紐付けなし';
  const applied=f.applied===true?'適用済み':f.applied===false?'未適用':'適用未確認';
  node(info,'span',(f.required?'必須':'任意')+'　'+sources[f.source]+' ・ '+state,missing(f)?'missing':'ok');
  const decrypt=f.decryptable===true?' ・ 復号可能':f.registered&&f.bound&&f.decryptable===false?' ・ 復号不可':'';
  node(info,'small',binding+decrypt+' ・ '+applied);
  if(!f.editable){node(row,'small','変更対象外');continue}
  const secret=f.type==='secret'||f.type==='authority';
  const input=node(node(row,'label',secret?'新しい秘密値':'新しい公開値'),'input','');
  input.type=secret?'password':f.type==='https'?'url':'text';input.required=true;input.autocomplete='off';
  input.maxLength=secret?16384:256;input.spellcheck=false;
  const save=node(row,'button',f.registered?'更新':'登録');
  row.onsubmit=async e=>{
   e.preventDefault();if(f.registered&&!confirm(f.name+' を更新しますか？'))return;
   const body={op:secret?'set-secret':'set-public',name:f.name,value:input.value};
   if(secret)body.revision=f.revision;
   input.value='';save.disabled=true;
   try{await send(body);await refresh(f.name+' を保存しました。')}
   catch{message('保存結果を確認できません。権限・入力・更新競合を確認し、再読込してください。',true)}
   finally{save.disabled=false}
  };
 }
 if(!groups.size)node(target,'p','該当する項目はありません。');
}
async function refresh(prefix=''){
 const result=await send({op:'describe'});rows=result.fields;el('workspace').hidden=false;
 message(prefix+service+'　必須の不足 '+rows.filter(missing).length+' 件　／　全 '+rows.length+' 項目'+(result.missing.length?'　不足名：'+result.missing.join('、'):''));
 render();
}
el('filter').oninput=render;el('mode').onchange=render;
el('open').onsubmit=async e=>{
 e.preventDefault();const grant=el('grant').value;clear();token=grant;service=el('service').value;
 expiry=setTimeout(clear,300000);try{await refresh()}catch{clear();message('設定を表示できません。サービスと認可の有効期限を確認してください。',true)}
};
)JS"};
}
inline LocalResponse settings_route(const LocalRequest& r,std::string_view body,std::string_view token) {
    if (r.method=="GET" && !r.has_body && r.path=="/ui/vault") return settings_page();
    if (r.method=="GET" && !r.has_body && r.path=="/ui/vault.js") return settings_script();
    if (r.path=="/api/v1/settings" && r.method=="POST" && r.json_media && body.size()<=32768 &&
        token.size()<=8192 && (!r.origin || r.fetch_site=="same-origin")) {
        try {
            auto input=lapilli::json::parse(body,{32768,512,6});
            if (!input.is_object() || input.contains("token") || !input.contains("service")) throw std::runtime_error("invalid");
            if (!input.contains("op") || (input.at("op")!="describe" && input.at("op")!="set-public" &&
                input.at("op")!="set-secret" && input.at("op")!="bind-concordia-mode" &&
                input.at("op")!="authorize-concordia-mode")) throw std::runtime_error("invalid");
            input["token"]=token;
            auto out=local_control::service_settings(input);
            return {out.at("status").get<int>(),"application/json",out.dump()};
        } catch (...) {}
    }
    return {403,"application/json",R"({"error":"denied"})"};
}
}
