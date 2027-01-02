// Funções comuns aos relatórios: números, DOM, cartões e gráficos. Embutidas no HTML por plot_xva.py
const css = v => `var(${v})`;

// ---- texto e números ----------------------------------------------------------
const nf = (d) => new Intl.NumberFormat("pt-BR",{minimumFractionDigits:d,maximumFractionDigits:d});
const fmt = x => x==null||!isFinite(x) ? "–" : nf(Math.abs(x)>=1000||x===0?0:Math.abs(x)>=10?1:Math.abs(x)>=0.01?2:5).format(x).replace(/^-(0(,0+)?)$/,"$1");
// Percentil do PFE: vem do resultado. Resultados sem o campo são de quando o padrão era 97,5%
const pctile = q => new Intl.NumberFormat("pt-BR",{maximumFractionDigits:2}).format(100*(q??0.975))+"%";
const compact = x => { const a=Math.abs(x); const s=(d,v)=>new Intl.NumberFormat("pt-BR",{maximumFractionDigits:d}).format(v);return a>=1e6?s(2,x/1e6)+" mi":a>=1e4?s(1,x/1e3)+" mil":fmt(x); };
const tick = (x,step,big) => { const top=big||Math.max(Math.abs(x),step); if(x===0) return "0";
  const [k,u]=step>=1e6||top>=1e6?[1e6," mi"]:top>=1e4?[1e3," mil"]:[1,""];
  let d=0;while(d<6&&Math.abs(step/k*10**d-Math.round(step/k*10**d))>1e-6)d++;return nf(d).format(x/k)+u; };
const secs = s => s>=60?nf(1).format(s/60)+" min":s>=1?nf(2).format(s)+" s":nf(s<.1?1:0).format(s*1000)+" ms";
const yr = t => nf(2).format(t)+" anos";
const sci = x => x===0?"0":x.toExponential(1).replace(".",",");

// ---- DOM ------------------------------------------------------------------------
const el=(tag,attrs={},...kids)=>{const e=document.createElement(tag);for(const k in attrs)k==="class"?e.className=attrs[k]:k.startsWith("on")?e.addEventListener(k.slice(2),attrs[k]):e.setAttribute(k,attrs[k]);e.append(...kids.filter(k=>k!=null));return e;};
const NS="http://www.w3.org/2000/svg";
const sv=(tag,attrs={},text)=>{const e=document.createElementNS(NS,tag);for(const k in attrs)k==="fill"||k==="stroke"?e.style[k]=attrs[k]:e.setAttribute(k,attrs[k]);if(text!=null)e.textContent=text;return e;};
const tip=document.getElementById("tip");
function showTip(x,y,head,rows){
  tip.replaceChildren(el("div",{class:"t"},head),...rows.map(([c,n,v])=>{const i=el("i");i.style.background=c||"transparent";return el("div",{class:"r"},i,el("b",{},v),el("span",{},n));}));
  tip.style.display="block";const b=tip.getBoundingClientRect();
  tip.style.left=Math.max(4,x+14+b.width>innerWidth?x-b.width-14:x+14)+"px";tip.style.top=Math.max(4,Math.min(y+12,innerHeight-b.height-6))+"px";
}
const hideTip=()=>tip.style.display="none";
// No toque, a leitura fica até tocar em outro lugar ou rolar a página
let touch=false;addEventListener("pointerdown",e=>{touch=e.pointerType==="touch";},true);addEventListener("scroll",()=>{if(touch)hideTip();},{capture:true,passive:true});
const hover=(node,head,rows,label)=>{node.classList.add("mark");node.setAttribute("tabindex","0");node.setAttribute("role","img");node.setAttribute("aria-label",label||head+": "+rows.map(r=>r[1]+" "+r[2]).join(", "));
  node.addEventListener("pointermove",e=>showTip(e.clientX,e.clientY,head,rows));node.addEventListener("pointerleave",()=>{if(!touch)hideTip();});node.addEventListener("click",e=>{if(e.detail)showTip(e.clientX,e.clientY,head,rows);});
  node.addEventListener("focus",()=>{const b=node.getBoundingClientRect();showTip(b.right,b.top,head,rows);});node.addEventListener("blur",hideTip);};
const table=(cols,rows)=>el("div",{class:"scroll",tabindex:"0"},el("table",{},el("thead",{},el("tr",{},...cols.map(c=>el("th",{},c)))),el("tbody",{},...rows.map(r=>el("tr",{},...r.map(c=>el("td",{},typeof c==="number"?fmt(c):c==null?"–":c)))))));
const legend=items=>el("div",{class:"legend"},...items.map(([n,c,line])=>{const i=el("i",line?{class:"line"}:{});i.style.background=c;return el("span",{},i,n);}));

// Cartão: gráfico e, no botão, a mesma informação em tabela
function card(title,sub,chart,tab,opt={}){
  const body=el("div");let asTable=false;
  const draw=()=>body.replaceChildren(...(asTable?[table(...tab)]:[].concat(chart())));
  const btn=tab&&chart?el("button",{type:"button",onclick:()=>{asTable=!asTable;btn.textContent=asTable?"Gráfico":"Tabela";draw();}},"Tabela"):null;
  if(!chart){body.append(table(...tab));}else draw();
  return el("section",{class:"card"+(opt.wide?" wide":"")},el("div",{class:"head"},el("div",{},el("h2",{},title),sub?el("p",{class:"sub"},sub):null),btn),body,opt.note?el("p",{class:"note"},opt.note):null);
}

// ---- largura da tela -----------------------------------------------------------------
// O gráfico nasce na largura em que vai aparecer: encolher um desenho largo deixaria os textos ilegíveis
const screenW=()=>document.documentElement.clientWidth,phone=()=>screenW()<700,fit=w=>Math.min(w,Math.max(240,screenW()-(phone()?50:74)));
const sized=make=>{const n=make();n.setAttribute("data-sized","");n.remake=()=>sized(make);return n;};
let drawnW=screenW(),waiting;addEventListener("resize",()=>{clearTimeout(waiting);waiting=setTimeout(()=>{if(screenW()===drawnW)return;drawnW=screenW();hideTip();document.querySelectorAll("[data-sized]").forEach(n=>n.replaceWith(n.remake()));},150);});
// Filtros: numa linha; no celular, recolhidos num botão que mostra o que está escolhido
let filtersOpen=false;
const filterBar=(...items)=>{items=items.filter(Boolean);return sized(()=>{if(!phone())return el("div",{class:"filters"},...items);
  const now=items.map(l=>{const v=l.querySelector("select").selectedOptions[0].textContent.replace(/ \(.*/,"");return/^(Tod[oa]s?|o início)$/.test(v)?l.firstChild.textContent+": "+v:v;}).join(" · ");
  const d=el("details",{class:"filters"},el("summary",{},el("b",{},"Filtros"),el("span",{},now)),el("div",{},...items));d.open=filtersOpen;d.addEventListener("toggle",()=>{filtersOpen=d.open;});return d;});};
// Menu e abas que rolam de lado: deixa o item atual à vista
const reveal=e=>{if(e){const p=e.parentElement;p.scrollLeft=e.offsetLeft-p.offsetLeft-(p.clientWidth-e.offsetWidth)/2;}};
reveal(document.querySelector(".site a[aria-current]"));

// ---- eixos ------------------------------------------------------------------------
function scale(lo,hi,n=5){
  if(!(hi>lo)){hi=lo+1;}
  const raw=(hi-lo)/n,p=10**Math.floor(Math.log10(raw)),step=[1,2,2.5,5,10].map(k=>k*p).find(k=>k>=raw*0.999);
  const a=Math.floor(lo/step+1e-9)*step,b=Math.ceil(hi/step-1e-9)*step,t=[];for(let k=0;a+k*step<=b+step/2;k++)t.push(Math.abs(a+k*step)<step*1e-9?0:a+k*step);
  return {lo:a,hi:b,step,ticks:t};
}
const extent=vs=>{let a=0,b=0;for(const v of vs)for(const x of v)if(x!=null){if(x<a)a=x;if(x>b)b=x;}return[a,b];};
function frame(W,H,L,y,yLabel){
  const s=sv("svg",{viewBox:`0 0 ${W} ${H}`});const Y=v=>L.t+(y.hi-v)/(y.hi-y.lo)*(H-L.t-L.b);
  for(const t of y.ticks){s.append(sv("line",{x1:L.l,x2:W-L.r,y1:Y(t),y2:Y(t),stroke:css(t===0?"--axis":"--grid"),"stroke-width":1}),sv("text",{x:L.l-6,y:Y(t)+4,"text-anchor":"end"},tick(t,y.step,Math.max(Math.abs(y.lo),Math.abs(y.hi)))));}
  if(yLabel)s.append(sv("text",{x:L.l,y:10},yLabel));
  return{s,Y};
}
// Linhas com mira: a leitura lista todas as séries na data mais próxima
const lines=o=>sized(()=>drawLines(o));
function drawLines(o){  // {x, series:[{name,color,y,x?}], refs, range, xFmt, unit, h}
  const ph=phone(),W=fit(o.w||560),H=o.h||250,L={l:ph?54:62,r:ph?12:o.pad||74,t:18,b:24},[a,b]=o.range||extent([...o.series.map(s=>s.y),(o.refs||[]).map(r=>r.v)]);
  const base=o.free?(()=>{let lo=Infinity,hi=-Infinity;for(const s of o.series)for(const v of s.y){lo=Math.min(lo,v);hi=Math.max(hi,v);}return[lo,hi];})():[a,b];
  const y=scale(base[0],base[1]),{s,Y}=frame(W,H,L,y,o.unit),x0=0,x1=Math.max(...o.series.map(q=>(q.x||o.x).at(-1)),1e-9),X=v=>L.l+(v-x0)/(x1-x0)*(W-L.l-L.r);
  const xt=scale(0,x1,ph?4:6);for(const t of xt.ticks)if(t<=x1+1e-9)s.append(sv("text",{x:X(t),y:H-6,"text-anchor":"middle"},nf(xt.step<1?(xt.step*10%1?2:1):0).format(t)));
  s.append(ph?sv("text",{x:W-L.r,y:10,"text-anchor":"end"},"eixo em anos"):sv("text",{x:W-L.r+8,y:H-6},"anos"));
  for(const r of o.refs||[]){if(r.v>y.hi||r.v<y.lo)continue;s.append(sv("line",{x1:L.l,x2:W-L.r,y1:Y(r.v),y2:Y(r.v),stroke:css("--ink2"),"stroke-width":1.5,"stroke-dasharray":"6 4"}));}
  const ends=[];
  for(const q of o.series){const x=q.x||o.x;let d="";
    q.y.forEach((v,i)=>{const px=X(x[i]).toFixed(1),py=Y(v).toFixed(1);d+=i===0?`M${px} ${py}`:q.step?`H${px}V${py}`:`L${px} ${py}`;});
    if(q.area)s.append(sv("path",{d:d+`L${X(x.at(-1))} ${Y(0)}L${X(x[0])} ${Y(0)}Z`,fill:q.color,opacity:.1}));
    s.append(sv("path",{d,fill:"none",stroke:q.color,"stroke-width":2,"stroke-linejoin":"round","stroke-linecap":"round"}));
    ends.push([Y(q.y.at(-1)),q.name]);}
  ends.sort((p,q)=>p[0]-q[0]);
  const named=!ph&&o.labels!==false&&ends.every((e,i)=>!i||e[0]-ends[i-1][0]>13);if(named)for(const e of ends)s.append(sv("text",{x:W-L.r+6,y:e[0]+4,class:"strong"},e[1]));
  // nome da referencia na margem direita, longe das linhas
  if(ph)for(const r of o.refs||[]){if(r.v<=y.hi&&r.v>=y.lo)s.append(sv("text",{x:W-L.r,y:Y(r.v)-4,"text-anchor":"end"},r.name));}
  else for(const r of o.refs||[])if(r.v<=y.hi&&(!named||ends.every(e=>Math.abs(e[0]-Y(r.v))>20)))r.name.split(/ (.*)/).filter(Boolean).forEach((w,i)=>s.append(sv("text",{x:W-L.r+6,y:Y(r.v)+(i?14:1)},w)));
  const cross=sv("line",{y1:L.t,y2:H-L.b,stroke:css("--ink2"),"stroke-width":1,visibility:"hidden"}),dots=o.series.map(q=>sv("circle",{r:4,fill:q.color,stroke:css("--surface"),"stroke-width":2,visibility:"hidden"}));
  const grid=o.series.reduce((p,q)=>(q.x||o.x).length>p.length?(q.x||o.x):p,o.x||[]);
  const near=(x,v)=>{let lo=0,hi=x.length-1;while(hi-lo>1){const m=(lo+hi)>>1;x[m]>v?hi=m:lo=m;}return Math.abs(x[lo]-v)<=Math.abs(x[hi]-v)?lo:hi;};
  let at=0;const show=(i,cx,cy)=>{at=i;const t=grid[i];cross.setAttribute("x1",X(t));cross.setAttribute("x2",X(t));cross.setAttribute("visibility","visible");
    const rows=[];o.series.forEach((q,k)=>{const x=q.x||o.x,j=near(x,t),ok=Math.abs(x[j]-t)<(q.x?x[1]-x[0]:1e-9)*.51+1e-9;dots[k].setAttribute("visibility",ok?"visible":"hidden");if(ok){dots[k].setAttribute("cx",X(x[j]));dots[k].setAttribute("cy",Y(q.y[j]));rows.push([q.color,q.name,(o.val||fmt)(q.y[j])]);}});
    for(const r of o.refs||[])rows.push(["",r.name,fmt(r.v)]);
    if(o.extra)rows.push(...o.extra(i));showTip(cx,cy,yr(t),rows);};
  const off=()=>{cross.setAttribute("visibility","hidden");dots.forEach(d=>d.setAttribute("visibility","hidden"));hideTip();};
  const hit=sv("rect",{x:L.l,y:L.t,width:W-L.l-L.r,height:H-L.t-L.b,fill:"transparent",tabindex:0,role:"img","aria-label":(o.series.map(q=>q.name).join(", "))+". Use as setas para percorrer as datas."});
  hit.style.touchAction="pan-y";for(const ev of["pointermove","click"])hit.addEventListener(ev,e=>{const b=s.getBoundingClientRect(),v=x0+((e.clientX-b.left)/b.width*W-L.l)/(W-L.l-L.r)*(x1-x0);show(near(grid,v),e.clientX,e.clientY);});
  hit.addEventListener("pointerleave",()=>{if(!touch)off();});hit.addEventListener("blur",off);
  hit.addEventListener("keydown",e=>{const k={ArrowRight:1,ArrowLeft:-1}[e.key];if(!k)return;e.preventDefault();const b=s.getBoundingClientRect(),i=Math.max(0,Math.min(grid.length-1,at+k));show(i,b.left+X(grid[i])/W*b.width,b.top+30);});
  s.append(cross,...dots,hit);
  return s;
}
// Barra com a ponta arredondada e a base reta
const barPath=(x,w,y0,y1)=>{const r=Math.min(4,w/2,Math.abs(y1-y0)),d=y1<y0?1:-1;return`M${x} ${y0}V${y1+d*r}Q${x} ${y1} ${x+r} ${y1}H${x+w-r}Q${x+w} ${y1} ${x+w} ${y1+d*r}V${y0}Z`;};
// Barras deitadas, para o celular: nome em cima, valor à direita. items = [{name, bars:[{a,b,color,text,se}], head, rows}]
const layPath=(y,h,x0,x1)=>{const r=Math.min(4,h/2,Math.abs(x1-x0)),d=x1<x0?1:-1;return`M${x0} ${y}H${x1+d*r}Q${x1} ${y} ${x1} ${y+r}V${y+h-r}Q${x1} ${y+h} ${x1+d*r} ${y+h}H${x0}Z`;};
function across(W,items,range,unit){
  const R=74,[lo,hi]=range,T=unit?16:2,step=items.map(q=>q.bars.length*15+24),H=T+step.reduce((a,x)=>a+x,0),s=sv("svg",{viewBox:`0 0 ${W} ${H}`}),X=v=>2+(v-lo)/(hi-lo||1)*(W-R-4);
  if(unit)s.append(sv("text",{x:W,y:10,"text-anchor":"end"},unit));let y=T;
  items.forEach((q,i)=>{const g=sv("g");g.append(sv("rect",{x:0,y,width:W,height:step[i],fill:"transparent"}));s.append(sv("text",{x:2,y:y+11,class:q.total?"strong":""},q.name));
    s.append(sv("line",{x1:X(0),x2:X(0),y1:y+14,y2:y+step[i]-6,stroke:css("--axis"),"stroke-width":1}));
    q.bars.forEach((b,j)=>{const t=y+16+j*15;if(b.a!==b.b)g.append(sv("path",{d:layPath(t,12,X(b.a),X(b.b)),fill:b.color}));if(b.se)g.append(sv("line",{x1:X(b.b-2*b.se),x2:X(b.b+2*b.se),y1:t+6,y2:t+6,stroke:css("--ink"),"stroke-width":1.5}));s.append(sv("text",{x:W,y:t+10,"text-anchor":"end",class:"strong"},b.text));});
    hover(g,q.head||q.name,q.rows);s.append(g);y+=step[i];});
  return s;
}
const bars=o=>sized(()=>drawBars(o));
function drawBars(o){  // {cats, series:[{name,color,y}], range, unit, h, every}
  const n=o.cats.length,k=o.series.length,ink=(q,v)=>typeof q.color==="function"?q.color(v):q.color;
  if(phone()&&n&&(o.every===1||o.tilt)&&Math.max(...o.cats.map(c=>c.length))*6.4+6>(fit(o.w||560)-74)/n)
    return across(fit(o.w||560),o.cats.map((c,i)=>({name:c,head:(o.prefix||"")+(o.full?o.full[i]:c),bars:o.series.map(q=>({a:0,b:q.y[i]||0,color:ink(q,q.y[i]),text:q.y[i]==null?"–":compact(q.y[i]),se:q.se&&q.se[i]})),rows:o.series.map(q=>[ink(q,q.y[i]),q.name,fmt(q.y[i])]).concat(o.extra?o.extra(i):[])})),o.range||extent(o.series.map(s=>s.y)),o.unit);
  const L={l:62,r:12,t:18,b:o.tilt?58:26},W=Math.max(fit(o.w||560),L.l+L.r+n*(k>1?k*8+6:6)),H=(o.h||240)+(o.tilt?32:0);
  const y=scale(...(o.range||extent(o.series.map(s=>s.y)))),{s,Y}=frame(W,H,L,y,o.unit),band=(W-L.l-L.r)/n,gap=2,bw=Math.min(24,Math.max(2,Math.min(band-gap,(band*.78-gap*(k-1))/k)));
  const every=o.every||Math.ceil(n/Math.floor((W-L.l-L.r)/(Math.max(...o.cats.map(c=>c.length))*6.4+10)));
  o.cats.forEach((c,i)=>{const cx=L.l+band*(i+.5);
    if(o.tilt)s.append(sv("text",{x:cx,y:H-L.b+14,"text-anchor":"end",transform:`rotate(-40 ${cx} ${H-L.b+14})`},c));else if(i%every===0)s.append(sv("text",{x:cx,y:H-8,"text-anchor":"middle"},c));
    const rows=o.series.map(q=>[typeof q.color==="function"?q.color(q.y[i]):q.color,q.name,fmt(q.y[i])]).concat(o.extra?o.extra(i):[]),g=sv("g");
    g.append(sv("rect",{x:L.l+band*i,y:L.t,width:band,height:H-L.t-L.b,fill:"transparent"}));
    o.series.forEach((q,j)=>{const v=q.y[i];if(!v)return;g.append(sv("path",{d:barPath(cx-(k*bw+gap*(k-1))/2+j*(bw+gap),bw,Y(0),Y(v)),fill:typeof q.color==="function"?q.color(v):q.color}));
      if(q.se){const x=cx-(k*bw+gap*(k-1))/2+j*(bw+gap)+bw/2;g.append(sv("line",{x1:x,x2:x,y1:Y(v-2*q.se[i]),y2:Y(v+2*q.se[i]),stroke:css("--ink"),"stroke-width":1.5}));}});
    hover(g,(o.prefix||"")+(o.full?o.full[i]:c),rows);s.append(g);});
  if(W<=fit(o.w||560))return s;s.style.width=W+"px";return el("div",{class:"scroll"},s);
}
// Cascata que parte do zero: steps = [[nome, valor]]
function cascade(steps,total,note,names=["Aumenta o ajuste","Reduz o ajuste"]){
  let c=0;const cum=[0];for(const[,v]of steps)cum.push(c+=v);
  const key=legend([[names[0],css("--pos")],[names[1],css("--neg")],["Total",css("--ink2")]]);
  return[key,sized(()=>phone()?across(fit(1100),[...steps,[total,c]].map(([name,v],i)=>{const tot=i===steps.length;return{name,total:tot,bars:[{a:tot?0:cum[i],b:tot?v:cum[i+1],color:css(tot?"--ink2":v>=0?"--pos":"--neg"),text:compact(v)}],rows:[["",tot?note:"acumulado "+fmt(cum[i+1]),fmt(v)]]};}),[Math.min(...cum),Math.max(...cum)],"R$"):drawCascade(steps,total,note,c,cum))];
}
function drawCascade(steps,total,note,c,cum){
  const n=steps.length+1,W=fit(1100),H=280,L={l:70,r:14,t:20,b:28},lo=Math.min(...cum),hi=Math.max(...cum),pad=(hi-lo)*.06,y=scale(lo<0?lo-pad:lo,hi>0?hi+pad:hi),{s,Y}=frame(W,H,L,y,"R$"),band=(W-L.l-L.r)/n,bw=Math.min(53,band*.62);let at=0;
  [...steps,[total,c]].forEach(([name,v],i)=>{const tot=i===n-1,a=tot?0:at,b=tot?v:at+v,x=L.l+band*(i+.5)-bw/2,g=sv("g");
    g.append(sv("rect",{x:L.l+band*i,y:L.t,width:band,height:H-L.t-L.b,fill:"transparent"}));
    if(v)g.append(sv("path",{d:barPath(x,bw,Y(a),Y(b)),fill:css(tot?"--ink2":v>=0?"--pos":"--neg")}));
    s.append(sv("text",{x:x+bw/2,y:H-8,"text-anchor":"middle"},name),sv("text",{x:x+bw/2,y:Math.min(Y(a),Y(b))-6,"text-anchor":"middle",class:"strong"},compact(v)));
    if(!tot)s.append(sv("line",{x1:x+bw,x2:x+band,y1:Y(b),y2:Y(b),stroke:css("--axis"),"stroke-width":1}));
    hover(g,name,[["",tot?note:"acumulado "+fmt(b),fmt(v)]]);s.append(g);at=b;});
  return s;
}
// Linha por data (categorias igualmente espaçadas); o eixo não parte do zero
// Escada do salto do dólar no default: linhas [salto, CVA, perda se quebrar hoje, 1 no salto oficial], em ordem. `point`: CVA por 1 ponto
// a mais de salto, entre os dois saltos vizinhos do oficial. Positivo é wrong-way: o cliente nos deve mais justo quando quebra
function jumpView(J){
  if(!J||J.length<2)return null;
  const now=J.find(r=>r[3]),none=J.find(r=>r[0]===0),up=J.findIndex(r=>r[0]>now[0]),i=up<0?J.length-2:Math.max(0,up-1),a=J[i],b=J[i+1],point=(b[1]-a[1])/((b[0]-a[0])*100);
  return{now,none,point,charge:now[1]-none[1],at:x=>J.find(r=>Math.abs(r[0]-x)<1e-9),dir:Math.abs(point)<1e-9*Math.max(1,Math.abs(now[1]))?"neutro":point>0?"wrong-way":"right-way"};
}
// Capital: os números vêm com custo de 10% ao ano e capital de 8% do RWA, e são proporcionais aos dois
const capitalScale=(cost,ratio)=>{const c=+String(cost).replace(",","."),r=+String(ratio).replace(",",".");return c>=0&&c<=100&&r>0&&r<=100&&String(cost).trim()!==""?{kva:c/10*r/8,k:r/8,rwa:100/r}:null;};
const CAPITAL_BASE=["10","8"],capitalWhy=w=>[["media","média"],["razao","razão"],["credito","crédito"],["regulatoria","regulatória"]].reduce((s,[a,b])=>s.replace(a,b),w);
const capitalNote="Pesos do padrão de Basileia para empresas, a confirmar com a área de capital. O KVA não entra no XVA total: é custo econômico, e não ajuste contábil.";
const jumpName=x=>x===0?"sem salto":(x>0?"+":"−")+nf(Number.isInteger(Math.round(x*1e6)/1e4)?0:1).format(Math.abs(x)*100)+"%";
const dateLines=o=>sized(()=>drawDates(o));
function drawDates(o){  // {dates, series:[{name,color,y}], at, unit}
  const ph=phone(),W=fit(o.w||1100),H=o.h||230,L={l:ph?54:70,r:ph?62:90,t:18,b:26},v=o.series.flatMap(q=>q.y).filter(x=>x!=null),n=o.dates.length;
  const lo=Math.min(...v),hi=Math.max(...v),pad=(hi-lo||Math.abs(hi)||1)*.08,y=scale(lo-pad,hi+pad),{s,Y}=frame(W,H,L,y,o.unit),X=i=>L.l+(W-L.l-L.r)*(n>1?i/(n-1):.5),every=Math.ceil(n/Math.max(2,Math.min(16,Math.floor((W-L.l-L.r)/46))));
  if(o.at!=null)s.append(sv("line",{x1:X(o.at),x2:X(o.at),y1:L.t,y2:H-L.b,stroke:css("--axis"),"stroke-width":1}));
  for(const q of o.series){let d="",pen=false;q.y.forEach((a,i)=>{if(a==null){pen=false;return;}d+=(pen?"L":"M")+X(i).toFixed(1)+" "+Y(a).toFixed(1);pen=true;});
    s.append(sv("path",{d,fill:"none",stroke:q.color,"stroke-width":2,"stroke-linejoin":"round"}));const e=q.y.at(-1);if(e!=null)s.append(sv("text",{x:W-L.r+8,y:Y(e)+4,class:"strong"},compact(e)));}
  o.dates.forEach((t,i)=>{if(i%every===0)s.append(sv("text",{x:X(i),y:H-8,"text-anchor":"middle"},dm(t)));
    const g=sv("g"),bw=(W-L.l-L.r)/Math.max(n-1,1);g.append(sv("rect",{x:X(i)-bw/2,y:L.t,width:bw,height:H-L.t-L.b,fill:"transparent"}));
    for(const q of o.series)if(q.y[i]!=null)g.append(sv("circle",{cx:X(i),cy:Y(q.y[i]),r:i===o.at?5:4,fill:q.color,stroke:css("--surface"),"stroke-width":2}));
    hover(g,dm(t,1),o.series.filter(q=>q.y[i]!=null).map(q=>[q.color,q.name,fmt(q.y[i])]));if(o.onpick){g.style.cursor="pointer";g.addEventListener("click",()=>{hideTip();o.onpick(t);});}s.append(g);});
  return s;
}
const dm=(d,full)=>{const[a,m,q]=d.split("-");return full?`${q}/${m}/${a}`:`${q}/${m}`;};
// Tabela com fundo proporcional ao valor. cols: [{name, get(row), plain}]; scale "col" compara dentro da coluna, "all" em tudo
function matrix(first,rows,cols,o={}){
  const val=rows.map(r=>cols.map(c=>c.get(r))),use=rows.map((r,i)=>!r.total),heat=cols.map((c,j)=>c.plain?0:Math.max(...val.map((v,i)=>use[i]?Math.abs(v[j]||0):0))),all=Math.max(...heat);
  const cell=(v,j,r)=>{const t=el("td",{},v==null?"–":typeof v==="number"?(v===0?"·":(o.fmt||compact)(v)):v),m=o.scale==="all"?all:heat[j];
    if(typeof v==="number"&&!cols[j].plain&&!r.total&&m)t.style.background=`color-mix(in srgb, ${css(v>0?"--pos":"--neg")} ${(Math.abs(v)/m*42).toFixed(0)}%, transparent)`;return t;};
  return el("div",{class:"scroll",tabindex:"0"},el("table",{class:"matrix"},el("thead",{},el("tr",{},el("th",{},first),...cols.map(c=>el("th",{},c.name)))),
    el("tbody",{},...rows.map((r,i)=>{const h=el("td",{},r.pick?el("button",{type:"button",class:"link",onclick:r.pick},r.name):r.name),t=el("tr",r.total?{class:"total"}:{},h,...val[i].map((v,j)=>cell(v,j,r)));return t;}))));
}
// Tela ao vivo (xva_dashboards.py --serve): o período fica no endereço, e trocá-lo busca de novo no banco
function periodSelect(live,last){
  if(!live)return null;
  const o=[[22,"1 mês"],[65,"3 meses"],[250,"1 ano"],[0,"Tudo"]];if(!o.some(q=>q[0]===last))o.unshift([last,last+" datas"]);
  return el("label",{},"Período",el("select",{onchange:e=>{location.search="?last="+e.target.value;}},...o.map(([v,t])=>{const n=el("option",{value:String(v)},t);if(v===last)n.selected=true;return n;})));
}
// Link para uma data fora do período: recarrega com tudo. true = recarregando
function outOfPeriod(live,last,date,dates){if(!live||!last||!/^\d{4}-\d\d-\d\d$/.test(date)||!(date<dates[0]))return false;location.search="?last=0";return true;}
