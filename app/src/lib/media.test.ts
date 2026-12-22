import { describe, expect, it } from 'vitest';
import { kindOf, mediaPaths, shrink } from './media';

describe('media', () => {
  it('knows what it can show', () => {
    expect(kindOf('a/Cat.PNG')).toBe('image');
    expect(kindOf('C:\\art\\hero.glb')).toBe('model');
    expect(kindOf('notes.md')).toBeUndefined();
    expect(kindOf('png')).toBeUndefined();
  });

  it('finds the files a message names', () => {
    const t = [
      'Saved to `art/red fox.png`, and the sound to audio/step.wav.',
      'Here it is: ![the fox](art/fox%20two.webp) and [the model](<models/fox.glb>)',
      '/home/me/x/video.mp4, C:\\game\\shot.jpg',
      'See https://example.com/logo.png and [this](https://example.com/b.png); `*.png` files, version 1.2.png? src/main.ts',
      'again art/red.png and art/red.png',
    ].join('\n');
    expect(mediaPaths(t)).toEqual(['art/red fox.png', 'audio/step.wav', 'art/fox two.webp', 'models/fox.glb', '/home/me/x/video.mp4', 'C:\\game\\shot.jpg', '1.2.png', 'art/red.png']);
  });

  it('keeps the shape of small pictures', () => {
    expect(shrink(2000, 1000, 360)).toEqual([360, 180]);
    expect(shrink(100, 50, 360)).toEqual([100, 50]);
  });
});
