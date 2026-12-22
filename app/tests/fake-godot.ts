// A stand-in for the game engine, for the board's playtest: --write-movie draws numbered frames and a sound as Godot
// does; without it the "game" stays open until it is closed
import { writeFileSync } from 'node:fs';
import { picture, sound } from './make-media';

const at = process.argv.indexOf('--write-movie');
if (at > 0) {
  const out = process.argv[at + 1];
  for (let i = 0; i < 12; i++) writeFileSync(out.replace(/\.png$/, `${String(i).padStart(8, '0')}.png`), picture(i / 11));
  writeFileSync(out.replace(/\.png$/, '.wav'), sound());
  console.log('Godot Engine (a stand-in)\n12 frames');
} else setInterval(() => {}, 1000);
