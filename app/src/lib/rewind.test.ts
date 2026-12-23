import { expect, test } from 'vitest';
import { draftOf } from './rewind';

const item = (o: object) => ({ id: 'm', kind: 'user' as const, time: 0, ...o });

test('a message goes back to the draft it was', () => {
  const image = 'data:image/png;base64,AA==';
  const files = [{ name: 'a.png', mime: 'image/png', image, comment: 'this one' }, { name: 'src/a b.ts', uri: 'file:///w/app/src/a%20b.ts' }, { name: 'x', uri: 'file:///elsewhere/x' }];
  expect(draftOf(item({ text: 'fix it', files }), '/w/app')).toEqual({ text: 'fix it', files: [{ name: 'a.png', mime: 'image/png', data: image, comment: 'this one' }, { name: 'src/a b.ts', path: 'src/a b.ts' }] });
  // read back from an engine that keeps files by name, in the text
  expect(draftOf(item({ text: 'fix it\n\nFiles attached by the user: /w/app/a.ts, /w/app/b.ts' }), '/w/app')).toEqual({ text: 'fix it', files: [{ name: 'a.ts', path: 'a.ts' }, { name: 'b.ts', path: 'b.ts' }] });
  expect(draftOf(item({ text: 'a.png', files: [files[0]] }), '/w/app').text).toBe('');
  expect(draftOf(item({ text: 'x', files: [{ name: 'c.ts', uri: 'file:///C:/Work/app/c.ts' }] }), 'c:\\Work\\app').files).toEqual([{ name: 'c.ts', path: 'c.ts' }]);
});
