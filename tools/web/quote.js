const DATA = /*DATA*/null;
const ROLE = document.body.dataset.role, KEY = new URLSearchParams(location.hash.slice(1)).get("k") || "";
async function api(path, body){
  const r = await fetch(`/api/${ROLE}/${path}`, {method: body ? "POST" : "GET", headers: {"X-Key": KEY, ...(body ? {"Content-Type": "application/json"} : {})}, body: body ? JSON.stringify(body) : undefined});
  const d = await r.json(); if(!r.ok) throw new Error(d.error || "falha"); return d;
}
const PROD={cds:"CDS",swap:"Swap com fluxos",pre_cdi:"Pré x CDI",real_cdi:"Real x CDI",usd_cdi:"USD x CDI",sofr_cdi:"SOFR x CDI",ndf_usd:"NDF USD",call_eq:"Call EQ1",put_eq:"Put EQ1",ndf_usd_asian:"NDF USD asiático",call_usd_asian:"Call USD asiática",put_usd_asian:"Put USD asiática",ndf_usd_asian_float:"NDF USD, strike = média",call_usd_asian_float:"Call USD, strike = média",put_usd_asian_float:"Put USD, strike = média",cap_cdi:"Cap de CDI",floor_cdi:"Floor de CDI",cap_sofr:"Cap de SOFR",floor_sofr:"Floor de SOFR",call_usd:"Call USD",put_usd:"Put USD",collar_usd:"Collar USD",call_spread_usd:"Call spread USD",put_spread_usd:"Put spread USD",digital_call_usd:"Digital USD, paga se subir",digital_put_usd:"Digital USD, paga se cair",call_out_usd:"Call knock-out USD",put_out_usd:"Put knock-out USD",call_in_usd:"Call knock-in USD",put_in_usd:"Put knock-in USD",american_call_usd:"Call americana USD",american_put_usd:"Put americana USD",lookback_call_usd:"Call lookback USD",lookback_put_usd:"Put lookback USD",lookback_call_usd_float:"Call lookback USD, strike = mínimo",lookback_put_usd_float:"Put lookback USD, strike = máximo"};
const twoStrikes=p=>p==="collar_usd"||p.includes("_spread_"),isDigital=p=>p.startsWith("digital_"),isBarrier=p=>/_(in|out)_usd$/.test(p),isLookback=p=>p.startsWith("lookback_");
const WATCH=[["continuous","a qualquer momento"],["daily","só no fixing de cada dia"]],barrierText=t=>t.monitoring?`${t.barrier?`, barreira ${nf(4).format(t.barrier)}`:""} (${t.monitoring==="daily"?"fixing diário":"contínua"})`:"",touchChance=b=>nf(0).format(100*(1-b.survival))+"%";
// Commodity: `pair` diz qual; a quantidade vem na unidade dela
const isCmd=p=>p.includes("_cmd"),isQuanto=p=>p.includes("_cmdq"),inUsd=p=>p.includes("_cmdus")||isQuanto(p),cmdOf=pair=>U.commodities.find(c=>c.pair===pair)||{name:ccy(pair),unit:"unidade",last_quote:Infinity},plural=(u,n)=>Math.abs(n)<2||u.endsWith("s")?u:u.endsWith("il")?u.slice(0,-2)+"is":u.endsWith("l")?u.slice(0,-1)+"is":/[rz]$/.test(u)?u+"es":u+"s";
// Nome sem os números do contrato: (ndf|call|put)_(cmd|cmdus|cmdq)[_asian[_last]]
const cmdName=(p,pair)=>{const a=p.includes("_asian"),o=p[0]!=="n";return(o?p[0]==="c"?"Call":"Put":a?"NDF asiático":"Termo")+(o&&a?" asiática":"")+(isQuanto(p)?" quanto":"")+" de "+(pair?cmdOf(pair).name:"commodity")+", strike em "+(inUsd(p)?"US$":"R$")+(p.endsWith("_last")?", PTAX final":"");};
const farCds=(c,T)=>T>c.last_quote+.02?`O CDS de ${c.name} é cotado até ${yrs(c.last_quote)}. O trade vai a ${yrs(T)}: daí em diante a chance de quebra é extrapolada.`:null;
const quantity=(t,r)=>`${compact(r.quantity)} ${plural(cmdOf(r.pair).unit,r.quantity)}, ${compact(t.notional)}`;
const farFuture=(c,T)=>T>c.last_quote+.02?`A curva futura de ${c.name} é cotada até ${yrs(c.last_quote)}. O trade vai a ${yrs(T)}: daí em diante o preço é extrapolado.`:null;
const ST={pricing:"calculando",pending:"aguarda o trader",approved:"aprovada",expired:"vencida",rejected:"recusada",won:"fechada",lost:"perdida",error:"erro"};
// Moedas: `pair` vazio e o dolar. O nome do produto troca o USD pela moeda
const ccy=p=>(p||"USDBRL").slice(0,-3),isCds=p=>p==="cds",bps=x=>nf(1).format(x*1e4)+" bp",creditOf=n=>U.credits.find(c=>c.name===n),inCcy=p=>p==="usd_cdi"||p.includes("_usd"),prod=(p,pair)=>isCds(p)?PROD.cds+(pair?" de "+pair:""):isCmd(p)?cmdName(p,pair):inCcy(p)?PROD[p].replace("USD",ccy(pair)):PROD[p];
const SOURCE={curva:"curva própria",termo_brl:"termo contra o real",termo_usd:"termo contra o dólar",premissa:"premissa"},yrs=x=>nf(1).format(x)+" ano"+(x>=2?"s":"");
// O que avisar sobre a taxa da moeda: {bad, text} ou null. `T`: prazo do trade em anos
function origin(c,T){
  const n=ccy(c.pair);if(c.source==="curva")return null;
  if(c.source==="premissa")return{bad:true,text:`A taxa de ${n} é premissa, não cotação: diferença suposta sobre a curva do dólar. A aprovação pede justificativa.`};
  const far=T>c.last_quote+.02;return{bad:far,text:`A taxa de ${n} sai do ${SOURCE[c.source]}, cotado até ${yrs(c.last_quote)}.`+(far?` O trade vai a ${yrs(T)}: daí em diante a taxa é extrapolada.`:"")};
}
const jumpNote=pairs=>pairs.length?`O salto no default é só do dólar: ${pairs.map(ccy).join(" e ")} não salta${pairs.length>1?"m":""}, e o risco de o câmbio disparar junto com o default fica de fora.`:null;
const subtitle=who=>`${who} · curvas ${U.market==="B3"?"da B3":"inventadas"} de ${dm(U.date,1)} · carteiras sintéticas`+(U.currencies_file?` · moedas de ${U.currencies_file}`:"")+(U.commodities_file?` · commodities de ${U.commodities_file}`:"")+(U.cds_file?` · CDS de ${U.cds_file}`:"")+(U.smile_file?` · smile de ${U.smile_file}`:"");
const MARGIN={daily:"diária",weekly:"semanal",biweekly:"quinzenal",monthly:"mensal"};
// Termos do CSA em uma linha. "mta" e o atalho antigo dos pedidos gravados
function csaText(c){
  if(!c||c==="none")return"Sem CSA";const who=c.posts||"both";if(c==="mta")c={threshold_cpty:0,threshold_own:0,mta_cpty:5e5,mta_own:5e5,mpor_days:10,reuse:true};
  const two=(a,b)=>a===b?compact(a):`${compact(a)} do cliente e ${compact(b)} nosso`;
  return`Com CSA ${who==="both"?"bilateral":who==="client"?"unilateral, só o cliente entrega":"unilateral, só nós entregamos"}: threshold ${who==="both"?two(c.threshold_cpty,c.threshold_own):compact(who==="client"?c.threshold_cpty:c.threshold_own)}, MTA ${two(c.mta_cpty,c.mta_own)}, MPOR de ${c.mpor_days} dia${c.mpor_days===1?" útil":"s úteis"}${c.margin?`, margem ${MARGIN[c.margin]}`:""}${c.reuse||who==="own"?"":", colateral recebido segregado"}`;
}
// Premissas da página Configuração. `mpor_days` nulo: o de cada CSA
const configText=c=>`${c.mpor_days==null?"MPOR de cada CSA":`MPOR de ${c.mpor_days} dia${c.mpor_days===1?" útil":"s úteis"} em todos os CSAs`}, ${nf(0).format(c.paths)} cenários, PFE no percentil ${String(c.pfe_quantile).replace(".",",")}% com o câmbio ${c.pfe_fx_drift==="zero"?"parado em média":"andando pelos juros"}`,sameConfig=(a,b)=>Object.keys(b).every(k=>a[k]===b[k]);
const pill=s=>el("span",{class:"pill "+s},ST[s]);
const isRateOption=p=>/^(cap|floor)_/.test(p),isRate=p=>p.endsWith("cdi")||isRateOption(p),PAYMENT=[["1M","mensal"],["3M","trimestral"],["6M","semestral"],["12M","anual"],["end","um só, no vencimento"]];
const isOption=p=>/^(call|put|cap|floor|collar|digital|lookback|american)_/.test(p),isAsian=p=>p.includes("_asian"),isFloating=p=>p.endsWith("_float");
const sideName=(p,s,pair)=>isCds(p)?(s>0?"compra proteção":"vende proteção"):p==="collar_usd"?(s>0?"compra a call, vende a put":"vende a call, compra a put"):p.startsWith("ndf_")||isOption(p)?(s>0?"compra":"venda"):(s>0?"recebe":"paga")+(p==="usd_cdi"?" "+ccy(pair):p==="sofr_cdi"?" SOFR":p==="real_cdi"?" real":" pré");
const level=(p,x)=>isCds(p)?(x==null?"a mercado":bps(x)):isLookback(p)&&isFloating(p)?(p.includes("_call_")?"o mínimo":"o máximo"):isFloating(p)?"a média":isCmd(p)&&x!=null?(inUsd(p)?"US$ ":"R$ ")+nf(x<1?6:x<1000?4:2).format(x):x==null?"ao par":isRate(p)?nf(4).format(x*100)+"% a.a.":nf(4).format(x);
const LEG={cdi:"CDI",pre:"Pré",ipca:"IPCA+",ipca_reset:"IPCA+ reset",usd:"USD fixo",sofr:"SOFR"},TENOR=[["1D","1D (diária)"],["1M","Term 1M"],["3M","Term 3M"],["6M","Term 6M"],["12M","Term 12M"]];
const legName=(l,pair)=>l.kind==="usd"?ccy(pair)+" fixo":l.kind==="sofr"?(l.tenor==="1D"?"SOFR 1D":"Term SOFR "+l.tenor):l.kind==="cdi"&&l.leverage!==1?nf(0).format(l.leverage*100)+"% CDI":LEG[l.kind];
const legRate=(l,x)=>{const r=l.rate??x;return r==null?"ao par":nf(4).format(r*100)+"% a.a."+(l.rate==null?" (ao par)":"");};
const br=d=>d.split("-").reverse().join("/");
// Linhas da tabela de trades: uma por trade; no swap, uma por perna
const tradeRows=(q,T)=>T.flatMap((t,i)=>{const r=q.trades[i];return r.legs?r.legs.map((l,k)=>[k?"":t.product,(l.side>0?"recebe ":"paga ")+legName(l,r.pair),k?"":compact(t.notional),`${nf(2).format(t.maturity)} anos, ${l.flows.length} fluxos`,legRate(l,t.solved_leg===k?t.level:null)]):[[t.product,sideName(r.product,t.side,r.pair),r.quantity?quantity(t,r):compact(t.notional),nf(2).format(t.maturity)+" anos",level(r.product,t.level)+(t.level2?` e ${level(r.product,t.level2)}`:"")+barrierText(t)]];});
// As operações, com os fluxos de cada perna fechados: um swap longo tem dezenas de linhas
const flowRows=(t,l)=>{let n=t.notional;return l.flows.map(f=>[br(f[0]),f[1],Math.max(0,n-=f[1])<0.005?0:n]);};
const tradesCard=(q,T,sub)=>el("section",{class:"card"},el("div",{class:"head"},el("div",{},el("h2",{},q.trades.length>1?"Operações":"Operação"),sub?el("p",{class:"sub"},sub):null)),
  table(["Produto","Nós","Notional","Prazo","Taxa, spread ou strike"],tradeRows(q,T)),
  ...q.trades.filter(t=>t.legs).flatMap(t=>t.legs.map(l=>el("details",{class:"flows"},el("summary",{},`Fluxos: ${l.side>0?"recebe":"paga"} ${legName(l,t.pair)} · ${l.flows.length} pagamento${l.flows.length>1?"s":""}`),
    el("p",{class:"sub"},`Início em ${br(l.start)}. Saldo depois do pagamento, em R$`),table(["Pagamento","Amortização","Saldo"],flowRows(t,l))))));
// ---- tempo de cálculo ----
const tookText=t=>t?`Calculada em ${secs(t.took)}, com ${nf(0).format(t.n_paths)} cenários`+(t.wait>=.05?`, depois de ${secs(t.wait)} na fila`:"")+".":null;
const begun={};  // desde quando esta tela espera cada versão
function pricingClock(q){
  const k=q.id+"/"+q.version,t0=begun[k]??=performance.now(),p=el("p",{class:"sub",role:"status"}),tick=()=>{const w=quote&&quote.id===q.id&&quote.queue||q.queue||{};p.textContent=`${w.calculators===0?"Na fila, sem nenhuma calculadora ligada…":w.ahead!=null?`Na fila${w.ahead?`, ${w.ahead} na frente`:""}…`:"Calculando…"} ${nf(1).format((performance.now()-t0)/1000)} s`;if(quote&&quote.id===q.id&&quote.version===q.version&&quote.status==="pricing")setTimeout(tick,100);};
  tick();return p;
}
const pname1=t=>t.legs?[...t.legs].sort((a,b)=>b.side-a.side).map(l=>legName(l,t.pair)).join(" x "):t.product==="sofr_cdi"?(t.tenor&&t.tenor!=="1D"?`Term SOFR ${t.tenor} x CDI`:"SOFR 1D x CDI"):t.product.endsWith("_sofr")?prod(t.product).replace("SOFR",t.tenor==="1D"?"SOFR 1D":"Term SOFR "+t.tenor):prod(t.product,t.pair);
const hhmm=t=>new Date(t).toLocaleTimeString("pt-BR",{hour:"2-digit",minute:"2-digit"});
const summary=q=>q.trades.length===1?`${pname1(q.trades[0])}, ${compact(q.trades[0].notional)}`:`${q.trades.length} trades, ${compact(q.trades.reduce((a,t)=>a+t.notional,0))}`;
const basisName=b=>b==="mean"?"média":b==="manual"?"manual":"P"+b.slice(1).replace(".",",");
const client=q=>q.set||`Cliente novo ${q.rating}${q.csa&&q.csa!=="none"?" com CSA":""}`;
const tile=(l,v,d,h)=>el("div",{class:"tile"+(h?" hero":"")},el("div",{class:"l"},l),el("div",{class:"v"},v),el("div",{class:"d"},d||""));
// Valor dos trades para nós, sem nenhum ajuste. Na taxa ao par é zero, e a tela diz isso em vez de esconder
const mtmTile=x=>tile("MtM dos trades",Math.abs(x)<1?"0":compact(x),Math.abs(x)<1?"ao par: a taxa zera o valor":x>0?"a nosso favor, antes dos ajustes":"contra nós, antes dos ajustes");
const field=(label,input)=>el("label",{},label,input);
const options=(sel,opts,value)=>{sel.replaceChildren(...opts.map(([v,t])=>{const o=el("option",{value:v},t);if(v===value)o.selected=true;return o;}));return sel;};
const user=()=>{const i=el("input",{maxlength:"60",size:"16",value:sessionStorage["user-"+ROLE]||"",oninput:e=>sessionStorage["user-"+ROLE]=e.target.value});return i;};
// Número em pt-BR: vírgula decimal, ponto só como milhar. `dots`=false recusa o ponto: "5.600" seria 5,6 ou 5600?
function parse(s,name,dots=true){
  const t=String(s??"").trim().replace("−","-");if(t==="")return null;
  if(!(dots?/^[+-]?(\d+|\d{1,3}(\.\d{3})+)(,\d+)?$/:/^[+-]?\d+(,\d+)?$/).test(t))throw new Error(`${name}: “${t}” não é válido. Use vírgula para decimais${dots?" e ponto só para milhar":", sem ponto"}.`);
  return Number(t.replace(/\./g,"").replace(",","."));
}
const perBp=(x,q)=>nf(1).format(x/q.bp_value)+" bp a.a.";
let shownStress=null,soon=null,list=[],current=null,quote=null,shown="",problem=null,refused=null;
const $=id=>document.getElementById(id);
const sidebar=()=>el("div",{class:"list"},...(list.length?list.map(q=>el("button",{type:"button",class:"item","aria-current":String(q.id===current),onclick:()=>open_(q.id)},el("div",{},el("b",{},q.id),pill(q.status)),el("p",{},client(q)+" · "+summary(q)),el("p",{},q.sales+", "+hhmm(q.at)))):[el("p",{class:"sub"},"Nenhuma cotação hoje.")]));
// Com uma coluna só, a cotação fica abaixo da dobra: leva até ela
const narrow=()=>screenW()<=900;
async function open_(id){current=id;quote=null;shown="";await refresh();if(narrow()&&quote)$("detail").scrollIntoView({block:"start"});}
async function refresh(){
  try{const was=list,has=l=>l.some(q=>q.id===current);list=await api("quotes");if(current&&has(was)&&!has(list)){refused=`A cotação ${current} foi excluída pelo admin.`;current=null;}if(ROLE==="trader"&&!current)current=(list.find(q=>q.status==="pending")||list[0]||{}).id||null;quote=current?await api("quotes/"+current):null;problem=null;}
  catch(e){problem=e instanceof TypeError?"Sem conexão com o servidor.":e.message;}
  $("side").replaceChildren(sidebar());alerts();
  // só redesenha quando a cotação muda: não apaga o que o usuário está digitando
  const key=quote?[quote.id,quote.version,quote.status].join():"";const late=quote&&quote.stress?quote.stress.state:null;if(key===shown&&late!==shownStress&&late&&typeof stressArrived==="function")stressArrived(quote);shownStress=late;
  if(key!==shown){shown=key;$("detail").style.minHeight=narrow()&&quote&&quote.status==="pricing"?"90vh":"";$("detail").replaceChildren(...(quote?detail(quote).filter(Boolean):[]));}
  if(quote&&(quote.status==="pricing"||quote.stress&&quote.stress.state==="waiting")&&!soon)soon=setTimeout(()=>{soon=null;refresh();},400);  // o resultado aparece assim que sai
}
// `problem`: conexão, some quando volta. `refused`: a última ação recusada, fica até a próxima ação.
const alerts=()=>$("problem").replaceChildren(...[refused,problem].filter(Boolean).map(m=>el("p",{class:"msg",role:"alert"},m)));
// `body` é uma função: um número inválido na tela vira mensagem, como uma recusa do servidor
async function act(btn,path,body){btn.disabled=true;refused=null;try{const r=await api(path,body());shown="";await refresh();return r;}catch(e){refused=e.message;alerts();$("problem").scrollIntoView({block:"nearest"});}finally{btn.disabled=false;alerts();}}
