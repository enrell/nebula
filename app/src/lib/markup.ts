// Marks on an image before it goes to an agent: arrows, boxes, strokes, words, parts hidden, and a crop. They are kept
// apart from the image until it is drawn, so each can be undone; what is sent is the drawn picture alone.

export type Point = [number, number];
export interface Rect {
  x: number;
  y: number;
  w: number;
  h: number;
}
export type Mark =
  | { kind: 'arrow' | 'box'; from: Point; to: Point; color: string }
  | { kind: 'pen'; points: Point[]; color: string }
  | { kind: 'text'; at: Point; text: string; color: string }
  | { kind: 'hide'; from: Point; to: Point };
export type Tool = Mark['kind'] | 'crop';

/** an image's marks, over the image as it came */
export interface Edit {
  source: string;
  marks: Mark[];
  crop: Rect | null;
}

export const COLORS = [
  { id: '#ff3b30', name: 'Red' },
  { id: '#ffcc00', name: 'Yellow' },
  { id: '#0a84ff', name: 'Blue' },
  { id: '#ffffff', name: 'White' },
];

export const rectOf = (a: Point, b: Point): Rect => ({ x: Math.min(a[0], b[0]), y: Math.min(a[1], b[1]), w: Math.abs(a[0] - b[0]), h: Math.abs(a[1] - b[1]) });

/** inside the picture, in whole pixels, never thinner than one */
export function within(r: Rect, w: number, h: number): Rect {
  const x = Math.max(0, Math.min(w - 1, Math.round(r.x)));
  const y = Math.max(0, Math.min(h - 1, Math.round(r.y)));
  return { x, y, w: Math.max(1, Math.min(w - x, Math.round(r.x + r.w) - x)), h: Math.max(1, Math.min(h - y, Math.round(r.y + r.h) - y)) };
}

/** a corner of the crop moved, or (no corner) all of it, without leaving the picture */
export function moved(r: Rect, corner: string, dx: number, dy: number, w: number, h: number): Rect {
  if (!corner) return { ...r, x: Math.max(0, Math.min(w - r.w, r.x + dx)), y: Math.max(0, Math.min(h - r.h, r.y + dy)) };
  const a: Point = [corner.includes('w') ? r.x + dx : r.x, corner.includes('n') ? r.y + dy : r.y];
  const b: Point = [corner.includes('e') ? r.x + r.w + dx : r.x + r.w, corner.includes('s') ? r.y + r.h + dy : r.y + r.h];
  return within(rectOf(a, b), w, h);
}

/** how thick a line is and how tall words are, in a picture of this size: about the same on screen for any */
export const strokeOf = (w: number, h: number) => Math.max(2, Math.hypot(w, h) / 380);
export const fontOf = (w: number, h: number) => Math.max(12, Math.hypot(w, h) / 62);
export const FONT = '600 {}px system-ui, sans-serif';

/** a mark too small to be meant: a click that did not move */
export const slip = (m: Mark, w: number, h: number) => (m.kind === 'pen' ? m.points.length < 2 : m.kind === 'text' ? !m.text.trim() : Math.hypot(m.from[0] - m.to[0], m.from[1] - m.to[1]) < strokeOf(w, h) * 1.5);

export function draw(c: CanvasRenderingContext2D, m: Mark, w: number, h: number) {
  const line = strokeOf(w, h);
  c.save();
  c.lineCap = c.lineJoin = 'round';
  if (m.kind === 'hide') {
    // painted over, not blurred: a blur can be undone
    const r = rectOf(m.from, m.to);
    c.fillStyle = '#111';
    c.fillRect(r.x, r.y, r.w, r.h);
    return c.restore();
  }
  // a dark edge, so a mark shows on a picture of its own color
  const path = new Path2D();
  if (m.kind === 'text') {
    const size = fontOf(w, h);
    c.font = FONT.replace('{}', String(size));
    c.textBaseline = 'top';
    c.lineWidth = size / 5;
    c.strokeStyle = 'rgba(0, 0, 0, 0.75)';
    c.fillStyle = m.color;
    m.text.split('\n').forEach((t, i) => {
      c.strokeText(t, m.at[0], m.at[1] + i * size * 1.25);
      c.fillText(t, m.at[0], m.at[1] + i * size * 1.25);
    });
    return c.restore();
  }
  if (m.kind === 'pen') m.points.forEach(([x, y], i) => (i ? path.lineTo(x, y) : path.moveTo(x, y)));
  else if (m.kind === 'box') {
    const r = rectOf(m.from, m.to);
    path.rect(r.x, r.y, r.w, r.h);
  } else {
    const [x, y] = m.to;
    const at = Math.atan2(y - m.from[1], x - m.from[0]);
    const head = Math.min(line * 6, Math.hypot(x - m.from[0], y - m.from[1]) * 0.6);
    path.moveTo(...m.from);
    path.lineTo(x, y);
    for (const side of [-1, 1]) {
      path.moveTo(x, y);
      path.lineTo(x - head * Math.cos(at + side * 0.5), y - head * Math.sin(at + side * 0.5));
    }
  }
  c.strokeStyle = 'rgba(0, 0, 0, 0.45)';
  c.lineWidth = line * 1.7;
  c.stroke(path);
  c.strokeStyle = m.color;
  c.lineWidth = line;
  c.stroke(path);
  c.restore();
}

/** the picture with its marks on a canvas; `crop`: only that part of it */
export function paint(canvas: HTMLCanvasElement, img: HTMLImageElement, marks: Mark[], crop: Rect | null) {
  const [w, h] = [img.naturalWidth, img.naturalHeight];
  const r = crop ?? { x: 0, y: 0, w, h };
  if (canvas.width !== r.w) canvas.width = r.w;
  if (canvas.height !== r.h) canvas.height = r.h;
  const c = canvas.getContext('2d')!;
  c.setTransform(1, 0, 0, 1, 0, 0);
  c.clearRect(0, 0, r.w, r.h);
  c.translate(-r.x, -r.y);
  c.drawImage(img, 0, 0);
  for (const m of marks) draw(c, m, w, h);
}

export async function load(src: string): Promise<HTMLImageElement> {
  const img = new Image();
  img.src = src;
  await img.decode();
  return img;
}

/** as large as an image goes in one piece (the conversation shows up to this too, core/src/timeline.rs), and the longest
 *  side models read before they shrink it themselves */
const MOST = 2_900_000;
const SIDE = 2576;

function encode(canvas: HTMLCanvasElement, mime: string): { data: string; mime: string } {
  const type = /jpe?g/.test(mime) ? 'image/jpeg' : 'image/png';
  let data = canvas.toDataURL(type, 0.92);
  if (data.length <= MOST) return { data, mime: type };
  const k = Math.min(1, SIDE / Math.max(canvas.width, canvas.height));
  const small = document.createElement('canvas');
  small.width = Math.round(canvas.width * k);
  small.height = Math.round(canvas.height * k);
  const c = small.getContext('2d')!;
  c.imageSmoothingQuality = 'high';
  // JPEG has no transparency: what was see-through is white, not black
  c.fillStyle = '#fff';
  c.fillRect(0, 0, small.width, small.height);
  c.drawImage(canvas, 0, 0, small.width, small.height);
  for (const q of [0.92, 0.8, 0.6]) if ((data = small.toDataURL('image/jpeg', q)).length <= MOST) break;
  return { data, mime: 'image/jpeg' };
}

/** the picture as it is sent: drawn with its marks and cropped */
export async function render(e: Edit, mime: string): Promise<{ data: string; mime: string }> {
  const canvas = document.createElement('canvas');
  paint(canvas, await load(e.source), e.marks, e.crop);
  return encode(canvas, mime);
}

/** an image too large to go as it is, made smaller; any other, and an animation, as it came */
export async function fit(data: string, mime: string): Promise<{ data: string; mime: string }> {
  if (data.length <= MOST || !/png|jpe?g|webp|bmp/.test(mime)) return { data, mime };
  try {
    const canvas = document.createElement('canvas');
    paint(canvas, await load(data), [], null);
    return encode(canvas, mime);
  } catch {
    return { data, mime };
  }
}

/** a file made of a data: address is named by what it is now */
export const named = (name: string, mime: string) => (mime === 'image/jpeg' && !/\.jpe?g$/i.test(name) ? `${name.replace(/\.[a-z0-9]{2,4}$/i, '')}.jpg` : name);
