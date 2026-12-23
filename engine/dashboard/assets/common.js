"use strict";
// Shared by index.html and live.html. No library, no build step.
const $ = (id) => document.getElementById(id);
const SVGNS = "http://www.w3.org/2000/svg";
const has = (v) => v !== null && v !== undefined && !Number.isNaN(v);
const fmt = (v, d = 1) => !has(v) ? "–" : typeof v === "number" ? v.toFixed(d).replace(/^-(?=0(\.0*)?$)/, "").replace("-", "−") : String(v);
const pct = (v, d = 1) => has(v) ? fmt(100 * v, d) + "%" : "–";
const num = (v) => has(v) ? Number(v).toLocaleString("en-GB") : "–";
const signed = (v, d = 1, unit = "") => has(v) ? (v > 0 && Number(v.toFixed(d)) !== 0 ? "+" : "") + fmt(v, d) + unit : "–";
const pval = (p) => !has(p) ? "–" : p === 0 ? "0" : p < 1e-4 ? p.toExponential(1).replace(/e([+-])(\d+)/, (_, g, n) => " × 10" + (g === "-" ? "⁻" : "") + [...n].map((c) => "⁰¹²³⁴⁵⁶⁷⁸⁹"[c]).join("")) : p.toFixed(4);
const esc = (s) => String(s ?? "").replace(/[&<>"]/g, (c) => ({ "&": "&amp;", "<": "&lt;", ">": "&gt;", '"': "&quot;" }[c]));
const route = (p) => p && p.length ? p.map((x) => x === "pc" ? "this PC" : x).join("–") : "–";
const routeHtml = (p) => `<span class="path">${esc(route(p))}</span>`;
const same = (a, b) => (a || []).join() === (b || []).join();
const calm = matchMedia("(prefers-reduced-motion: reduce)");

function svgEl(tag, attrs, parent, text) {
  const e = document.createElementNS(SVGNS, tag);
  for (const k in attrs) e.setAttribute(k, attrs[k]);
  if (text !== undefined) e.textContent = text;
  if (parent) parent.appendChild(e);
  return e;
}

function toast(msg, ms = 5000) {
  const t = $("toast"); t.textContent = msg; t.hidden = false;
  clearTimeout(toast.timer); toast.timer = setTimeout(() => (t.hidden = true), ms);
}

// Only same-origin pages can read the token, and every POST must carry it.
let csrfToken = null;
class ServerDown extends Error {}
async function api(path, opts = {}) {
  const post = opts.method === "POST";
  let r;
  try {
    if (post && !csrfToken) csrfToken = (await (await fetch("/api/token")).json()).token;
    if (post) opts.headers = { "Content-Type": "application/json", "X-ARE-Token": csrfToken };
    r = await fetch(path, opts);
  } catch (e) { throw new ServerDown(e.message); }
  const j = await r.json();
  if (!r.ok) { if (post) csrfToken = null; throw new Error(j.error || r.statusText); }
  return j;
}
const send = (run, body) => api(`/api/control/${run}`, { method: "POST", body: JSON.stringify(body) });

let lastAnswer = null;
function serverState(ok) {
  const box = $("serverDown");
  if (ok) { lastAnswer = new Date(); box.hidden = true; return; }
  box.innerHTML = `<b>The dashboard server is not answering.</b> ` +
    (lastAnswer ? `What you see is from ${lastAnswer.toLocaleTimeString()} and is not updating. ` : "Nothing could be loaded. ") +
    `Start it with <b>start.bat</b>, entry 7. This page keeps retrying.`;
  box.hidden = false;
}

// ---------------------------------------------------------- tournaments --
// Decision settings come from the engine's own config file.
const rules = (cfg) => { const d = (cfg && cfg.decision) || {};
  return { eta: d.w_eta ?? 0.4, ci: d.w_ci ?? 0.35, g: d.w_g ?? 0.25, need: d.threshold ?? 0.7,
           alpha: d.alpha ?? 0.05, loss: d.loss_budget ?? 0.03, dwell: d.dwell_s ?? 30 }; };
const lostShare = (a) => a && a.sent ? 1 - a.recv / a.sent : null;
const algosOf = (label) => String(label || "").replace("[inc] ", "").split("+").join(", ");
const armOfTest = (t, x) => (t.arms || []).find((a) => a.label === x.challenger) || {};
const heldArm = (t) => (t.arms || []).find((a) => a.incumbent) || (t.arms || [])[0];
function keyTest(t) {      // the test that decided: the winner's, or the best loser's
  const ts = t.tests || [];
  return (t.swap && ts.find((x) => same(armOfTest(t, x).path, t.swap.path))) ||
    ts.slice().sort((a, b) => b.confidence.C - a.confidence.C)[0];
}
const lostText = (a) => { const l = lostShare(a); return l === null ? "–" : l === 0 ? "none" : pct(l); };
function speedText(x) {    // rtt_ratio = challenger / path in use
  const r = x.rtt_ratio;
  if (!has(r)) return "could not be compared";
  if (r <= 0.5) return `answered ${fmt(1 / r)} times faster`;
  if (r >= 2) return `was ${fmt(r)} times slower`;
  return r < 1 ? `was ${fmt(100 * (1 - r), 0)}% faster` : `was ${fmt(100 * (r - 1), 0)}% slower`;
}
function reason(t, w, name = routeHtml) {
  if (!t.arms || !(t.tests || []).length)
    return !t.arms && /^all algorithms chose|same path/i.test(t.result || "")
      ? "All four algorithms chose the path already in use, so there was nothing to test." : esc(t.result);
  const x = keyTest(t), c = x.confidence, a = armOfTest(t, x), held = heldArm(t);
  if (t.swap) return (lostShare(held) > w.loss
    ? `${name(held.path)} lost ${lostText(held)} of its test probes. ${name(a.path)} lost ${lostText(a)} ${x.rtt_ratio > 1 ? "but" : "and"} ${speedText(x)}.${x.rtt_ratio > 1 ? " Being over the loss limit counts for more." : ""}`
    : `${name(a.path)} ${speedText(x)} than ${name(held.path)}.`) + ` Confidence ${fmt(c.C, 2)}, needs over ${fmt(w.need, 2)}.`;
  if (/dwell/.test(t.result)) return `${name(a.path)} qualified, but the engine waits ${w.dwell} s after a move before moving again.`;
  if (c.passes) return esc(t.result);     // e.g. the switches refused the new rules
  let s;
  if (c.constraint === "violates") s = `${name(a.path)} is over the ${pct(w.loss, 0)} loss or round-trip limit: it lost ${lostText(a)} of its probes.`;
  else if (!c.significant) s = `The difference between ${name(a.path)} and the path in use was not statistically significant.`;
  else if (x.rtt_ratio < 1 && a.bottleneck_bw_mbps < held.bottleneck_bw_mbps)
    s = `${name(a.path)} ${speedText(x)}, but has ${fmt(a.bottleneck_bw_mbps, 0)} Mb/s of usable bandwidth against ${fmt(held.bottleneck_bw_mbps, 0)}.`;
  else s = `${name(a.path)} ${speedText(x)}.`;
  return s + ` Confidence ${fmt(c.C, 2)}, needs over ${fmt(w.need, 2)}.`;
}

// Confidence as a running sum: each row starts where the one above ended.
function confidenceChart(x, w) {
  const c = x.confidence, W = 400, L = 150, R = 44, row = 21, H = row * 4 + 20;
  const parts = [["Size of difference", w.eta, c.s_eta], ["RTT interval", w.ci, c.s_ci], ["Goodness", w.g, c.s_g]];
  let acc = 0, lo = 0;
  parts.forEach(([, k, s]) => { acc += k * s; lo = Math.min(lo, acc); });
  lo = Math.min(lo, acc) < 0 ? -1 : 0;
  const sx = (v) => L + ((v - lo) / (1 - lo)) * (W - L - R);
  const bar = (a, b, y, fill) => `<rect x="${Math.min(sx(a), sx(b))}" y="${y + 4}" width="${Math.max(1.5, Math.abs(sx(b) - sx(a)))}" height="11" fill="${fill}"/>`;
  let s = "", run = 0;
  parts.forEach(([n, k, v], i) => {
    const y = i * row, next = run + k * v;
    s += `<text x="0" y="${y + 14}" font-size="13">${n}</text>` + bar(run, next, y, k * v < 0 ? "var(--fault)" : "var(--track)") +
      `<text x="${W}" y="${y + 14}" font-size="13" text-anchor="end">${signed(k * v, 2)}</text>`;
    run = next;
  });
  s += `<text x="0" y="${3 * row + 14}" font-size="13" font-weight="700">Confidence</text>` +
    bar(0, c.C, 3 * row, c.passes ? "var(--route)" : "var(--ink)") +
    `<text x="${W}" y="${3 * row + 14}" font-size="13" font-weight="700" text-anchor="end">${fmt(c.C, 2)}</text>` +
    `<line x1="${sx(w.need)}" x2="${sx(w.need)}" y1="0" y2="${4 * row}" stroke="var(--ink)" stroke-width="1.5" stroke-dasharray="3 3"/>` +
    `<text x="${sx(w.need)}" y="${H - 3}" font-size="13" class="q" text-anchor="middle">needs over ${fmt(w.need, 2)}</text>`;
  return `<svg viewBox="0 0 ${W} ${H}" width="100%" style="max-width:480px;display:block;margin-top:6px" role="img" aria-label="Confidence ${fmt(c.C, 2)} built from three parts, needs over ${fmt(w.need, 2)}">${s}</svg>`;
}

// Mean round-trip time of each path in every probing round.
function roundsChart(arms, perArm, total, names) {
  const vals = perArm.flat().map((f) => f.rtt_ms).filter(has);
  if (!vals.length) return "";
  const W = 440, H = 176, L = 34, R = 8, T = 26, B = 24, n = Math.max(total || 0, ...perArm.map((a) => a.length), 2);
  const top = niceMax(Math.max(...vals) * 1.05);
  const sx = (r) => L + ((r - 0.5) / n) * (W - L - R), sy = (v) => H - B - (v / top) * (H - T - B);
  let s = `<text x="0" y="12" font-size="13" class="q">Round trip, ms</text>`;
  [0, 0.5, 1].forEach((k) => { const v = top * k;
    s += `<line x1="${L}" x2="${W - R}" y1="${sy(v)}" y2="${sy(v)}" stroke="var(--rule)"/><text x="${L - 7}" y="${sy(v) + 4.5}" font-size="13" class="q" text-anchor="end">${+v.toFixed(1)}</text>`; });
  for (let r = 1; r <= n; r++) s += `<text x="${sx(r)}" y="${H - 6}" font-size="13" class="q" text-anchor="middle">${r}</text>`;
  const cols = ["var(--route)", "var(--test)", "var(--ink)", "var(--track)"], order = arms.map((a, i) => i);
  order.forEach((i) => {
    const fr = perArm[i].filter((f) => has(f.rtt_ms)), col = cols[i % 4];
    if (!fr.length) return;
    s += `<polyline points="${fr.map((f) => `${sx(f.round)},${sy(f.rtt_ms)}`).join(" ")}" fill="none" stroke="${col}" stroke-width="1.5"/>`;
    fr.forEach((f) => { const x = sx(f.round), y = sy(f.rtt_ms);
      s += i % 2 ? `<rect x="${x - 4}" y="${y - 4}" width="8" height="8" fill="${col}"/>` : `<circle cx="${x}" cy="${y}" r="4.5" fill="${col}"/>`; });
  });
  const key = arms.map((a, i) => `<span style="color:${cols[i % 4]};font-weight:700">${i % 2 ? "■" : "●"} ${esc(names ? names(a) : route(a.path))}</span>`).join(" &nbsp; ");
  return `<figure><figcaption class="small">${key}</figcaption><svg viewBox="0 0 ${W} ${H}" width="100%" style="max-width:560px;display:block;margin-top:4px" role="img" aria-label="Round-trip time of each path in every probing round">${s}</svg><p class="small quiet">Each mark is one probing round. The paths take turns, so both see the same conditions.</p></figure>`;
}
function niceMax(v) {
  const p = Math.pow(10, Math.floor(Math.log10(v || 1)));
  return p * [1, 1.5, 2, 3, 4, 5, 6, 8, 10].find((k) => k * p >= v);
}
const framesOf = (t) => t.arms.map((a) => (a.frame_log10_rtt || []).map((v, i) => ({ round: i + 1, rtt_ms: v === null ? null : Math.pow(10, v) })));

function gate(name, text, verdict) {
  return `<div><dt>${name}</dt><dd class="small">${text}</dd><dd class="verdict">${verdict}</dd></div>`;
}
function gates(t, w) {
  const x = keyTest(t); if (!x) return "";
  const c = x.confidence, held = heldArm(t), a = armOfTest(t, x), dwell = /dwell/.test(t.result || "");
  const repair = c.constraint === "repair";
  return `<dl class="gates">` +
    gate("Loss within the limit", `The new path lost ${lostText(a)} of ${a.sent} probes; the path in use lost ${lostText(held)}. The limit is ${pct(w.loss, 0)}` +
      (repair ? `, so the engine must leave a path that is over it.` : `.`), c.constraint === "violates" ? "Not met" : "Met") +
    gate("The difference is real", `Repeated-measures ANOVA on the round-trip times, F(${x.df1}, ${x.df2}) = ${fmt(x.F, 0)}. Corrected p = ${pval(x.p_holm)}, needs below ${w.alpha}.` +
      (repair && !(x.p_holm < w.alpha) ? " The loss difference counts as the evidence here." : ""), c.significant ? "Met" : "Not met") +
    gate(`Confidence over ${fmt(w.need, 2)}`, confidenceChart(x, w), c.C > w.need ? "Met" : "Not met") +
    gate(`No move in the last ${w.dwell} s`, t.swap ? "The waiting time had passed." : dwell ? esc(t.result) : "Only checked once everything above is met.",
      t.swap ? "Met" : dwell ? "Not met" : "Not checked") + `</dl>`;
}
