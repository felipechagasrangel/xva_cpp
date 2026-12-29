// Claro ou escuro: no <head>, antes de a página aparecer, para não piscar. A escolha fica neste navegador
(()=>{
  const root=document.documentElement,system=matchMedia("(prefers-color-scheme:dark)"),ICON={
    light:'<circle cx="12" cy="12" r="4"/><path d="M12 2v2M12 20v2M2 12h2M20 12h2M4.9 4.9l1.4 1.4M17.7 17.7l1.4 1.4M4.9 19.1l1.4-1.4M17.7 6.3l1.4-1.4"/>',
    dark:'<path d="M20.5 14.5A8.5 8.5 0 0 1 9.5 3.5a8.5 8.5 0 1 0 11 11z"/>'};
  const read=()=>{try{const t=localStorage.getItem("xva-theme");return t==="light"||t==="dark"?t:null;}catch{return null;}};
  let chosen=read(),button=null;
  const now=()=>chosen||(system.matches?"dark":"light"),show=()=>{
    if(chosen)root.dataset.theme=chosen;else delete root.dataset.theme;
    if(!button)return;const to=now()==="dark"?"light":"dark",text=to==="light"?"Mudar para o modo claro":"Mudar para o modo escuro";
    button.innerHTML=`<svg viewBox="0 0 24 24" aria-hidden="true">${ICON[to]}</svg>`;button.title=text;button.setAttribute("aria-label",text);};
  show();system.addEventListener("change",show);
  addEventListener("storage",e=>{if(e.key==="xva-theme"||e.key===null){chosen=read();show();}});  // outra aba trocou
  addEventListener("DOMContentLoaded",()=>{
    button=document.createElement("button");button.type="button";button.className="theme";
    button.onclick=()=>{chosen=now()==="dark"?"light":"dark";try{localStorage.setItem("xva-theme",chosen);}catch{}show();};
    show();const menu=document.querySelector(".site>div"),head=document.querySelector("header");if(menu)menu.append(button);else if(head)head.prepend(button);
    // Submenus: um aberto por vez; fecham ao clicar fora, num item ou com Esc
    const subs=[...document.querySelectorAll(".site details")];
    for(const d of subs)d.addEventListener("toggle",()=>{if(d.open)for(const o of subs)if(o!==d)o.open=false;});
    addEventListener("click",e=>{for(const d of subs)if(!d.contains(e.target)||e.target.closest("a"))d.open=false;});
    addEventListener("keydown",e=>{if(e.key==="Escape")for(const d of subs)if(d.open){d.open=false;d.querySelector("summary").focus();}});
  });
})();
