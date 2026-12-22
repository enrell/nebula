// A conversation as Markdown, for "Copy as Markdown": what was said, the tools with their one-line titles, what came
// back from subagents
import type { Item } from './types';

export function timelineMarkdown(title: string, items: Item[]): string {
  const out: string[] = [`# ${title}`, ''];
  for (const it of items) {
    switch (it.kind) {
      case 'user':
        out.push(`**You:** ${it.text ?? ''}`, '');
        break;
      case 'text':
        out.push(it.text ?? '', '');
        break;
      case 'tool':
      case 'shell':
        out.push(`- \`${it.kind === 'shell' ? 'shell' : it.name}\` ${it.title ?? ''}${it.status === 'error' ? ' (failed)' : ''}`.trimEnd(), '');
        break;
      case 'context':
        out.push(`> ${(it.name ? `${it.name}: ` : '') + (it.text ?? '').split('\n')[0]}`, '');
        break;
      case 'error':
        out.push(`> **Error:** ${it.text ?? ''}`, '');
        break;
    }
  }
  return out.join('\n').replace(/\n{3,}/g, '\n\n').trim() + '\n';
}

export async function copy(text: string): Promise<boolean> {
  try {
    await navigator.clipboard.writeText(text);
    return true;
  } catch {
    return false;
  }
}
