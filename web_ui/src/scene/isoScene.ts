/**
 * Isometric 3D scene ported from web_ui/HelioGate-Smart-Datalogger-v14.html (buildDiagram and helpers).
 * The geometry is constant (no backend data is interpolated), so the string is safe to inject with v-html.
 * Only the PV + grid + load + battery layout is kept; the EV charger, diesel set and simulation code are not ported.
 */
type P = [number, number]
type P3 = [number, number, number]
const CC = 0.866
const OX = 580
const OY = 100
export const W = (X: number, Y: number, Z = 0): P => [OX + (X - Y) * CC, OY + (X + Y) * 0.5 - Z]
const pts = (a: P[]) => a.map((p) => p[0].toFixed(1) + ',' + p[1].toFixed(1)).join(' ')
const poly = (a: P[], f: string, ex = '') => `<polygon points="${pts(a)}" fill="${f}" ${ex}/>`
const ln = (a: P3, b: P3, st: string, w: number, ex = '') => {
  const p = W(...a), q = W(...b)
  return `<line x1="${p[0].toFixed(1)}" y1="${p[1].toFixed(1)}" x2="${q[0].toFixed(1)}" y2="${q[1].toFixed(1)}" stroke="${st}" stroke-width="${w}" stroke-linecap="round" ${ex}/>`
}
function sh(hex: string, a: number): string {
  const n = parseInt(hex.slice(1), 16)
  const c = [n >> 16, (n >> 8) & 255, n & 255].map((v) => Math.round(a < 0 ? v * (1 + a) : v + (255 - v) * a))
  return '#' + c.map((v) => Math.max(0, Math.min(255, v)).toString(16).padStart(2, '0')).join('')
}
interface BoxOpts { top?: string; l?: string; r?: string; edge?: boolean }
function box3(X: number, Y: number, Z: number, w: number, d: number, h: number, base: string, o: BoxOpts = {}): string {
  const p = (x: number, y: number, z: number) => W(X + x, Y + y, Z + z)
  const T = o.top ?? sh(base, 0.12), L = o.l ?? sh(base, -0.05), R = o.r ?? sh(base, -0.17)
  let s = poly([p(w, 0, 0), p(w, d, 0), p(w, d, h), p(w, 0, h)], R) + poly([p(0, d, 0), p(w, d, 0), p(w, d, h), p(0, d, h)], L) + poly([p(0, 0, h), p(w, 0, h), p(w, d, h), p(0, d, h)], T)
  if (o.edge !== false) s += `<polyline points="${pts([p(0, d, h), p(w, d, h), p(w, 0, h)])}" fill="none" stroke="rgba(255,255,255,.75)" stroke-width="1"/>` + ln([X + w, Y + d, Z], [X + w, Y + d, Z + h], 'rgba(255,255,255,.4)', 1)
  return s
}
const fy = (Yf: number, x0: number, x1: number, z0: number, z1: number, f: string, ex = '') => poly([W(x0, Yf, z0), W(x1, Yf, z0), W(x1, Yf, z1), W(x0, Yf, z1)], f, ex)
const fx = (Xf: number, y0: number, y1: number, z0: number, z1: number, f: string, ex = '') => poly([W(Xf, y0, z0), W(Xf, y1, z0), W(Xf, y1, z1), W(Xf, y0, z1)], f, ex)
const ao = (X: number, Y: number, w: number, d: number, h: number) => {
  const s = Math.min(h * 0.45, 55)
  return poly([W(X - 4, Y - 4), W(X + w + s, Y - 4), W(X + w + s, Y + d + 6), W(X - 4, Y + d + 6)], 'var(--ao)', 'filter="url(#soft)"')
}
function plate(): string {
  const x0 = 0, x1 = 900, y0 = 100, y1 = 640, t = 24
  let s = `<polygon points="${pts([W(x0 + 30, y1 + 10, -t), W(x1 + 10, y1 + 10, -t), W(x1 + 10, y0 + 30, -t), W(x1 + 40, y0 + 40, -t - 6), W(x1 + 40, y1 + 40, -t - 6), W(x0 + 40, y1 + 40, -t - 6)])}" fill="var(--plate-sh)" filter="url(#plateSh)"/>`
  s += poly([W(x0, y1, 0), W(x1, y1, 0), W(x1, y1, -t), W(x0, y1, -t)], 'var(--plate-l)') + poly([W(x1, y0, 0), W(x1, y1, 0), W(x1, y1, -t), W(x1, y0, -t)], 'var(--plate-r)')
  s += `<polyline points="${pts([W(x0, y1, -t), W(x1, y1, -t), W(x1, y0, -t)])}" fill="none" stroke="var(--plate-edge)" stroke-width="1.2"/>` + ln([x1, y1, 0], [x1, y1, -t], 'var(--plate-edge)', 1)
  s += poly([W(x0, y0), W(x1, y0), W(x1, y1), W(x0, y1)], 'var(--plate)', 'stroke="var(--plate-edge)" stroke-width="1.2" stroke-linejoin="round"')
  for (let x = x0 + 60; x < x1; x += 60) s += ln([x, y0, 0], [x, y1, 0], 'var(--plate-grid)', 1)
  for (let y = y0 + 60; y < y1; y += 60) s += ln([x0, y, 0], [x1, y, 0], 'var(--plate-grid)', 1)
  s += `<polyline points="${pts([W(x0, y1), W(x1, y1), W(x1, y0)])}" fill="none" stroke="var(--plate-hl)" stroke-width="1.6"/>`
  return s
}

const GRID = { x: 84, rearY: 150, frontY: 237, base: 4, scale: 0.75 }
const TOWER_ARMS: [number, number][] = [[150, 42], [176, 30]]
function tower(X: number, Y: number): string {
  const { scale, base } = GRID, halfBase = 22 * scale
  const p = (x: number, y: number, z: number) => W(X + x * scale, Y + y * scale, base + z * scale)
  const L = (a: P, b: P) => `<line x1="${a[0].toFixed(1)}" y1="${a[1].toFixed(1)}" x2="${b[0].toFixed(1)}" y2="${b[1].toFixed(1)}"/>`
  let o = box3(X - halfBase, Y - halfBase, 0, 2 * halfBase, 2 * halfBase, base, '#C6CED9')
  o += '<g stroke="var(--tower)" stroke-width="1.5" stroke-linecap="round">'
  const lv = [0, 40, 80, 115, 145, 170, 195]
  const wA = (z: number) => 18 - 12 * (z / 195)
  const c = (z: number): P[] => { const w = wA(z); return [p(-w, -w, z), p(w, -w, z), p(w, w, z), p(-w, w, z)] }
  for (let i = 0; i < lv.length - 1; i++) {
    const a = c(lv[i]!), b = c(lv[i + 1]!)
    for (let k = 0; k < 4; k++) { o += L(a[k]!, b[k]!); o += L(a[k]!, b[(k + 1) % 4]!); o += L(a[(k + 1) % 4]!, b[k]!) }
    for (let k = 0; k < 4; k++) o += L(b[k]!, b[(k + 1) % 4]!)
  }
  TOWER_ARMS.forEach(([z, w]) => {
    o += L(p(-w, 0, z), p(w, 0, z)); o += L(p(-w, 0, z), p(-6, 0, z + 10)); o += L(p(w, 0, z), p(6, 0, z + 10))
    ;[-w, -w / 2, w / 2, w].forEach((x) => { o += L(p(x, 0, z), p(x, 0, z - 12)) })
  })
  o += L(p(-6, -6, 195), p(0, 0, 214)); o += L(p(6, 6, 195), p(0, 0, 214))
  return o + '</g>'
}
function gridTowers(): string {
  const { x, rearY, frontY, base, scale } = GRID
  const sag = (frontY - rearY) * 0.12
  let s = ''
  TOWER_ARMS.forEach(([z, w]) => {
    ;[-w, w].forEach((offset) => {
      const armX = x + offset * scale, armZ = base + (z - 12) * scale
      const a = W(armX, rearY, armZ), b = W(armX, frontY, armZ)
      s += `<path d="M${a[0]} ${a[1]} Q ${(a[0] + b[0]) / 2} ${(a[1] + b[1]) / 2 + sag} ${b[0]} ${b[1]}" fill="none" stroke="var(--tower)" stroke-width="1" opacity=".7"/>`
    })
  })
  return s + tower(x, rearY) + tower(x, frontY)
}
function factory(): string {
  let s = ''
  const base = '#E8ECF1'
  ;([[246, 150, 150], [246, 178, 124]] as const).forEach(([x, y, hh]) => {
    s += box3(x, y, 0, 12, 12, hh, '#CDD4DE')
    for (let i = 0; i < 3; i++) { const z = hh - 10 - i * 14; s += `<polyline points="${pts([W(x, y + 12, z), W(x + 12, y + 12, z), W(x + 12, y, z)])}" fill="none" stroke="#C98B78" stroke-width="3" opacity=".75"/>` }
  })
  s += box3(270, 140, 0, 170, 130, 56, base)
  for (let i = 0; i < 6; i++) s += fy(270, 282 + i * 26, 298 + i * 26, 16, 36, '#A8BED1')
  s += fx(440, 160, 196, 0, 36, '#C4CCD7'); for (let k = 1; k < 6; k++) s += ln([440, 160, k * 6], [440, 196, k * 6], '#AEB7C4', 1)
  for (let k = 0; k < 5; k++) {
    const x0 = 270 + k * 34, x1 = x0 + 34, Y0 = 140, Y1 = 270
    s += poly([W(x0, Y0, 56), W(x1, Y0, 74), W(x1, Y1, 74), W(x0, Y1, 56)], sh(base, 0.14))
    s += poly([W(x1, Y0, 56), W(x1, Y1, 56), W(x1, Y1, 74), W(x1, Y0, 74)], '#9DB4C9')
    s += poly([W(x0, Y1, 56), W(x1, Y1, 56), W(x1, Y1, 74)], sh(base, -0.06))
    s += ln([x0, Y1, 56], [x1, Y1, 74], 'rgba(255,255,255,.7)', 1)
  }
  s += box3(440, 200, 0, 62, 70, 38, '#EEF1F5')
  for (let i = 0; i < 3; i++) s += fy(270, 450 + i * 17, 462 + i * 17, 12, 28, '#A8BED1')
  for (let i = 0; i < 3; i++) s += fx(502, 208 + i * 20, 222 + i * 20, 12, 28, '#9DB4C9')
  return s
}
const BESS = { x: 690, y: 516, scale: 0.86, depth: 64, height: 104, cabinetWidth: 44, cabinetPitch: 46 }
const BESS_WIDTH = 3 * BESS.cabinetPitch + BESS.cabinetWidth
function bess(): string {
  const { x: X0, y: Y0, scale, depth, height, cabinetWidth, cabinetPitch } = BESS
  const [x, y] = W(X0, Y0)
  const front = Y0 + depth
  let s = box3(X0, Y0, 0, cabinetWidth, depth, height, '#E9ECF0', { top: '#5A6879' })
  s += fy(front, X0 + 8, X0 + 36, 62, 86, '#2E3746'); s += fy(front, X0 + 10, X0 + 34, 66, 70, 'var(--flow)')
  for (let k = 0; k < 4; k++) s += fy(front, X0 + 8, X0 + 36, 14 + k * 8, 17 + k * 8, '#C8CFD9')
  for (let i = 1; i <= 3; i++) {
    const X = X0 + i * cabinetPitch
    s += box3(X, Y0, 0, cabinetWidth, depth, height, '#EDF0F3', { top: '#56657A' })
    for (let k = 0; k < 2; k++) { const a = X + 4 + k * 19; s += fy(front, a, a + 17, 6, 98, 'none', 'stroke="#C5CCD6" stroke-width="1"') }
    s += fy(front, X + 15, X + 17, 44, 58, '#9AA4B2'); s += fy(front, X + 27, X + 29, 44, 58, '#9AA4B2')
    s += fy(front, X + 6, X + 19, 84, 90, 'color-mix(in srgb,var(--bat) 75%,#fff)')
  }
  return `<g class="obj" data-dev="bess" transform="translate(${x} ${y}) scale(${scale}) translate(${-x} ${-y})">${s}</g>`
}
const PV_ORIGIN = { x: 420, y: 480 }
function pvArray(): string {
  const { x: X0, y: Y0 } = PV_ORIGIN, Ys = [Y0, Y0 + 55], w = 48, d = 44
  const list: [number, number][] = []
  Ys.forEach((y) => { for (let c = 0; c < 4; c++) list.push([X0 + c * 52, y]) })
  list.sort((a, b) => a[0] + a[1] - (b[0] + b[1]))
  let s = ''
  list.forEach(([x, y]) => {
    ;([[4, d - 4, 13], [w - 4, d - 4, 13], [4, 4, 33], [w - 4, 4, 33]] as const).forEach(([a, b, z]) => { s += ln([x + a, y + b, 0], [x + a, y + b, z], '#7F8A9A', 2.2) })
    s += ln([x + 4, y + 4, 20], [x + 4, y + d - 4, 8], '#8E99A8', 1.6) + ln([x + w - 4, y + 4, 20], [x + w - 4, y + d - 4, 8], '#8E99A8', 1.6)
    s += poly([W(x, y + d, 12), W(x + w, y + d, 12), W(x + w, y + d, 9), W(x, y + d, 9)], '#A3AEBD')
    s += poly([W(x + w, y, 34), W(x + w, y + d, 12), W(x + w, y + d, 9), W(x + w, y, 31)], '#8A96A7')
    s += poly([W(x, y, 34), W(x + w, y, 34), W(x + w, y + d, 12), W(x, y + d, 12)], 'url(#pvg)', 'stroke="#E3EAF4" stroke-width="1.4"')
    for (let k = 1; k < 4; k++) s += ln([x + (k * w) / 4, y, 34], [x + (k * w) / 4, y + d, 12], 'rgba(255,255,255,.45)', 0.8)
    for (let k = 1; k < 3; k++) { const yy = y + (k * d) / 3, z = 34 - (k * 22) / 3; s += ln([x, yy, z], [x + w, yy, z], 'rgba(255,255,255,.45)', 0.8) }
    s += poly([W(x + 2, y + 2, 33), W(x + w * 0.45, y + 2, 33), W(x + w * 0.2, y + d * 0.5, 23), W(x + 2, y + d * 0.5, 23)], 'rgba(255,255,255,.12)')
  })
  return s
}
const BUS_Y = 344
const BUS_START: P = [160, BUS_Y]
const GRID_FEED: P = [GRID.x, (GRID.rearY + GRID.frontY) / 2]
const GRID_EXIT_X = GRID.x + 36
const J: Record<string, P> = { ev: [198, BUS_Y], load: [344, BUS_Y], pv: [458, BUS_Y], dg: [608, BUS_Y], bess: [BESS.x + 8, BUS_Y + 26] }
/** Branch cables; the ids match the f-/d- ids toggled by the component. */
const FP: Record<string, P[]> = {
  grid: [GRID_FEED, [GRID_EXIT_X, GRID_FEED[1]], [GRID_EXIT_X, BUS_Y], BUS_START],
  b1: [BUS_START, J.ev!], b2: [J.ev!, J.load!], b3: [J.load!, J.pv!], b4: [J.pv!, J.dg!],
  b5: [J.dg!, [J.bess![0], BUS_Y], J.bess!],
  load: [J.load!, [J.load![0], 264]], pv: [J.pv!, [J.pv![0], 484]], bess: [J.bess!, [J.bess![0], BESS.y + 4]]
}
export const FLOW_IDS = Object.keys(FP)
function cablePath(route: P[]): string {
  const points = route.map(([x, y]) => W(x, y, 1))
  const coords = (p: number[]) => p.map((v) => v.toFixed(1)).join(' ')
  let d = `M${coords(points[0]!)}`
  for (let i = 1; i < points.length - 1; i++) {
    const [x, y] = points[i]!
    const nearCorner = ([nx, ny]: P) => { const dx = nx - x, dy = ny - y, t = Math.min(12 / Math.hypot(dx, dy), 0.5); return coords([x + dx * t, y + dy * t]) }
    d += ` L${nearCorner(points[i - 1]!)} Q${coords(points[i]!)} ${nearCorner(points[i + 1]!)}`
  }
  return `${d} L${coords(points[points.length - 1]!)}`
}

const SOLAR = { x: 386, y: 480 }
const shiftG = (dx: number, dy: number, inner: string) => `<g transform="translate(${((dx - dy) * CC).toFixed(1)} ${((dx + dy) * 0.5).toFixed(1)})">${inner}</g>`

/** Static scene: ground plate, shadows, cables (with flow overlays), junctions and the four objects. */
export function sceneSvg(): string {
  let s = `<defs><filter id="soft" x="-20%" y="-20%" width="140%" height="140%"><feGaussianBlur stdDeviation="5"/></filter><filter id="plateSh" x="-10%" y="-10%" width="120%" height="130%"><feGaussianBlur stdDeviation="14"/></filter>
   <filter id="cardsh" x="-10%" y="-10%" width="120%" height="140%"><feDropShadow dx="0" dy="4" stdDeviation="6" flood-color="#1b2a44" flood-opacity=".09"/></filter>
   <linearGradient id="pvg" x1="0" y1="0" x2="1" y2="1"><stop offset="0" stop-color="#6E9BD8"/><stop offset="1" stop-color="#3E679F"/></linearGradient></defs>`
  s += plate()
  s += '<g transform="translate(0 -30)">'
  s += ao(270, 140, 232, 130, 70) + ao(246, 150, 12, 40, 140)
  s += ao(SOLAR.x, SOLAR.y, 204, 100, 30)
  s += ao(BESS.x, BESS.y, BESS_WIDTH * BESS.scale, BESS.depth * BESS.scale, BESS.height * BESS.scale)
  const paths = Object.entries(FP).map(([k, route]) => [k, cablePath(route)] as const)
  paths.forEach(([, d]) => { s += `<path class="cable-sh" d="${d}" transform="translate(1.5 3)"/>` })
  paths.forEach(([, d]) => { s += `<path class="cable" d="${d}"/>` })
  paths.forEach(([k, d]) => { s += `<path class="flow" id="f-${k}" d="${d}"/><path class="fdots" id="d-${k}" d="${d}"/><path class="cable-hl" d="${d}" transform="translate(0 -1.4)" opacity=".5"/>` })
  ;[GRID_FEED, J.load!, J.pv!].forEach(([x, y]) => { const p = W(x, y, 1); s += `<ellipse cx="${p[0]}" cy="${p[1]}" rx="6" ry="3.6" fill="var(--wire)" stroke="var(--surface)" stroke-width="1.5"/>` })
  s += `<g class="obj" data-dev="grid">${gridTowers()}</g>`
  s += `<g class="obj" data-dev="load">${factory()}</g>`
  s += `<g class="obj" data-dev="pv">${shiftG(SOLAR.x - PV_ORIGIN.x, SOLAR.y - PV_ORIGIN.y, pvArray())}</g>`
  s += bess()
  return s + '</g>'
}

export type CardKey = 'pv' | 'pcc' | 'load' | 'bess'
export interface CardSpec { key: CardKey; x: number; y: number; w: number; h: number; color: string; ax: number; ay: number; cx: number; cy: number; soc: boolean }
/** Callout cards (positions from the mockup); anchor/connector coordinates are computed here, values are rendered by Vue. */
export function cardSpecs(): CardSpec[] {
  const defs: { key: CardKey; x: number; y: number; color: string; anchor: P; soc?: boolean }[] = [
    { key: 'pcc', x: 206, y: 132, color: 'var(--grid)', anchor: W(GRID.x, GRID.frontY, GRID.base + 90 * GRID.scale) },
    { key: 'load', x: 795, y: 194, color: 'var(--load)', anchor: W(380, 200, 74) },
    { key: 'bess', x: 952, y: 654, color: 'var(--bat)', anchor: W(BESS.x + BESS_WIDTH * BESS.scale, BESS.y, BESS.height * BESS.scale), soc: true },
    { key: 'pv', x: 240, y: 650, color: 'var(--pv)', anchor: W(SOLAR.x + 22, SOLAR.y + 97, 13) }
  ]
  return defs.map((d) => {
    const w = 184, h = 74 - 22 + (d.soc ? 22 + 18 : 0) // no Q row (no reactive-power data): title, value, status (+ SOC bar)
    const [ax, ay] = d.anchor
    return { key: d.key, x: d.x, y: d.y, w, h, color: d.color, ax, ay, cx: Math.max(d.x, Math.min(ax, d.x + w)), cy: Math.max(d.y, Math.min(ay, d.y + h)), soc: !!d.soc }
  })
}
