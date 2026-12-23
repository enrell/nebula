// A message brought back to the draft it came from, to be said another way
import type { Attachment, Item } from './types';

const ATTACHED = /(?:^|\n+)Files attached by the user: ([^\n]+)$/;

/** a file's place in the folder, from its address or its whole path; nothing for one outside of it */
function inside(at: string, dir: string): string | undefined {
  let path = at;
  if (at.startsWith('file:')) {
    try {
      path = decodeURIComponent(new URL(at).pathname).replace(/^\/([a-z]:)/i, '$1');
    } catch {
      return;
    }
  }
  const [p, d] = [path, dir].map((x) => x.replace(/\\/g, '/').replace(/\/$/, ''));
  const same = /^[a-z]:/i.test(d) ? p.toLowerCase().startsWith(`${d.toLowerCase()}/`) : p.startsWith(`${d}/`);
  return same ? p.slice(d.length + 1) : undefined;
}

export function draftOf(item: Item, dir: string): { text: string; files: Attachment[] } {
  const named = ATTACHED.exec(item.text ?? '');
  const text = (item.text ?? '').replace(ATTACHED, '');
  const files: Attachment[] = [];
  const add = (path?: string) => path && !files.some((f) => f.path === path) && files.push({ name: path, path });
  for (const f of item.files ?? []) {
    const path = f.uri && inside(f.uri, dir);
    if (path) add(path);
    else if (f.image) files.push({ name: f.name, mime: f.mime, data: f.image, comment: f.comment });
  }
  for (const p of named?.[1].split(', ') ?? []) add(inside(p, dir));
  // one sent with files and no words is shown by their names
  const only = files.length > 0 && text === (item.files ?? []).map((f) => f.name).join(', ');
  return { text: only ? '' : text, files };
}
