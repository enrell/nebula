// An agent's text as HTML: Markdown, sanitized (it comes from a model, and a model reads untrusted pages)

import { marked } from 'marked';
import DOMPurify from 'dompurify';
import { copy } from './export';

marked.setOptions({ gfm: true, breaks: false });

const cache = new Map<string, string>();

/** `keep`: false for a text still being written, which is never asked for again */
export function markdown(text: string, keep = true): string {
  const hit = cache.get(text);
  if (hit !== undefined) return hit;
  const part = DOMPurify.sanitize(marked.parse(text, { async: false }) as string, {
    FORBID_TAGS: ['style', 'iframe', 'form', 'input', 'img'],
    FORBID_ATTR: ['style'],
    RETURN_DOM_FRAGMENT: true,
  }) as DocumentFragment;
  // code gets a button that copies it; a table wider than the column scrolls by itself
  for (const pre of part.querySelectorAll('pre')) {
    const button = document.createElement('button');
    button.type = 'button';
    button.className = 'copy';
    button.dataset.label = 'Copy';
    button.setAttribute('aria-label', 'Copy the code');
    wrap(pre, 'code-box').prepend(button);
  }
  for (const table of part.querySelectorAll('table')) wrap(table, 'table-box');
  const whole = document.createElement('div');
  whole.append(part);
  const html = whole.innerHTML;
  if (!keep) return html;
  if (cache.size > 400) cache.delete(cache.keys().next().value as string);
  cache.set(text, html);
  return html;
}

function wrap(el: Element, name: string): HTMLElement {
  const box = document.createElement('div');
  box.className = name;
  el.replaceWith(box);
  box.append(el);
  return box;
}

/** `use:` it around Markdown: its copy buttons work */
export function copies(el: HTMLElement) {
  const click = async (e: MouseEvent) => {
    const button = (e.target as Element).closest<HTMLElement>('.code-box > .copy');
    if (!button) return;
    const ok = await copy((button.parentElement!.querySelector('pre')?.textContent ?? '').replace(/\n$/, ''));
    button.dataset.label = ok ? 'Copied' : 'Could not copy';
    setTimeout(() => (button.dataset.label = 'Copy'), 1500);
  };
  el.addEventListener('click', click);
  return { destroy: () => el.removeEventListener('click', click) };
}
