// An agent's text as HTML: Markdown, sanitized (it comes from a model, and a model reads untrusted pages)

import { marked } from 'marked';
import DOMPurify from 'dompurify';

marked.setOptions({ gfm: true, breaks: false });

const cache = new Map<string, string>();

export function markdown(text: string): string {
  const hit = cache.get(text);
  if (hit !== undefined) return hit;
  const html = DOMPurify.sanitize(marked.parse(text, { async: false }) as string, {
    FORBID_TAGS: ['style', 'iframe', 'form', 'input', 'img'],
    FORBID_ATTR: ['style'],
  });
  if (cache.size > 400) cache.delete(cache.keys().next().value as string);
  cache.set(text, html);
  return html;
}
